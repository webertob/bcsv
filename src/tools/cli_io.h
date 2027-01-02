/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/**
 * @file cli_io.h
 * @brief "-" for standard input and output, pipes with a name such as those of bash's <(command), and files that are replaced.
 *
 *   - RowInput       — for tools that read from front to back: rows arrive while the other program still writes
 *   - FileInput      — for tools that need a file, to seek or to read twice: a pipe is copied to a temporary file
 *   - openOutput()   — for tools that write from front to back, to a file or to standard output
 *   - FileOutput     — for the others
 *   - writeViaTemp() — writes beside the target, then renames
 *   - EditLock       — for a file that is read and then changed
 */

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <istream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <fcntl.h>
#ifdef _WIN32
#  include <io.h>
#  include <share.h>
#else
#  include <sys/file.h>
#  include <sys/select.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif
#ifdef __linux__
#  include <sys/vfs.h>
#endif

#include <bcsv/bcsv.h>

namespace bcsv_cli {

inline constexpr int STDIN_FD = 0, STDOUT_FD = 1;

inline bool isTerminal(int fd) {
#ifdef _WIN32
    return _isatty(fd) != 0;
#else
    return isatty(fd) != 0;
#endif
}

/// Whether an environment variable is set.
inline bool hasEnvironment(const char* name) {
#ifdef _WIN32
    size_t size = 0;
    return getenv_s(&size, nullptr, 0, name) == 0 && size > 0;
#else
    return std::getenv(name) != nullptr;
#endif
}

/// Whether `path` is "-" or a pipe. A file that is redirected to standard input counts as a pipe.
inline bool isPipe(const std::string& path) {
    std::error_code ec;
    const auto type = path == "-" ? std::filesystem::file_type::fifo : std::filesystem::status(path, ec).type();
    return type == std::filesystem::file_type::fifo || type == std::filesystem::file_type::character ||
           type == std::filesystem::file_type::socket;
}

#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall PeekNamedPipe(void*, void*, unsigned long, unsigned long*, unsigned long*, unsigned long*);
#endif

/// Standard input ("-") or a pipe with a name as bytes, in the pieces in which they arrive. (std::cin waits for full
/// buffers, or reads single bytes.)
class PipeBuffer : public std::streambuf {
public:
    explicit PipeBuffer(const std::string& path) {
#ifdef _WIN32
        if (path != "-" && _sopen_s(&fd_, path.c_str(), _O_RDONLY, _SH_DENYNO, 0) != 0) fd_ = -1;
        if (fd_ >= 0) _setmode(fd_, _O_BINARY);
#else
        if (path != "-") fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
#endif
        if (fd_ < 0) throw std::runtime_error("Cannot open " + path);
    }
    ~PipeBuffer() override {
#ifdef _WIN32
        if (fd_ != STDIN_FD) _close(fd_);
#else
        if (fd_ != STDIN_FD) ::close(fd_);
#endif
    }
    PipeBuffer(const PipeBuffer&) = delete;
    PipeBuffer& operator=(const PipeBuffer&) = delete;

    /// Ends the data here. Another thread that waits for more, such as that of a codec that reads ahead, goes on.
    void stop() { stopped_ = true; }

protected:
    int_type underflow() override {
        while (!stopped_ && !ready()) {}
        if (stopped_) return traits_type::eof();
#ifdef _WIN32
        const int size = _read(fd_, bytes_.data(), static_cast<unsigned>(bytes_.size()));
#else
        ssize_t size;
        do size = ::read(fd_, bytes_.data(), bytes_.size());
        while (size < 0 && errno == EINTR);
#endif
        if (size < 0) throw std::runtime_error("Cannot read from the pipe");
        if (size == 0) return traits_type::eof();
        setg(bytes_.data(), bytes_.data(), bytes_.data() + size);
        return traits_type::to_int_type(bytes_[0]);
    }

private:
    /// Whether a read does not wait: there is data, or the end. Waits for that itself, but only for a moment.
    bool ready() {
#ifdef _WIN32
        unsigned long available = 0;
        void* const pipe = reinterpret_cast<void*>(_get_osfhandle(fd_));
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) || available > 0) return true;   // or it is a file
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return false;
#else
        if (fd_ >= FD_SETSIZE) return true;
        fd_set reading;
        FD_ZERO(&reading);
        FD_SET(fd_, &reading);
        timeval moment{0, 100000};
        return ::select(fd_ + 1, &reading, nullptr, nullptr, &moment) != 0;   // poll() on macOS does not tell of the end of a FIFO
#endif
    }

    int               fd_ = STDIN_FD;
    std::atomic<bool> stopped_{false};
    std::vector<char> bytes_ = std::vector<char>(64 * 1024);
};

/// Copies all bytes. Throws if one of the two sides fails: ostream << streambuf does not tell.
inline void copyAll(std::streambuf& from, std::ostream& to) {
    std::vector<char> block(256 * 1024);
    while (const auto size = from.sgetn(block.data(), static_cast<std::streamsize>(block.size())))
        if (!to.write(block.data(), size)) break;
    if (!to.flush()) throw std::runtime_error("disk full, or the output was closed");
}

/// Sends on what is in the buffer of standard output, five times per second: a tool that waits for more from a pipe
/// would keep the last rows, and sending each row by itself is slow.
class RegularFlush {
public:
    RegularFlush() : thread_([this] {
        std::unique_lock lock(mutex_);
        while (!stop_.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopped_; })) std::fflush(stdout);
    }) {}
    ~RegularFlush() {
        {
            const std::lock_guard lock(mutex_);
            stopped_ = true;
        }
        stop_.notify_one();
        thread_.join();
    }
    RegularFlush(const RegularFlush&) = delete;
    RegularFlush& operator=(const RegularFlush&) = delete;

private:
    std::mutex              mutex_;
    std::condition_variable stop_;
    bool                    stopped_ = false;
    std::thread             thread_;
};

/// Sends on what is left for standard output. Throws if anything that was written there got lost.
inline void flushStdout() {
    if (!std::cout.flush() || std::ferror(stdout)) throw std::runtime_error("I/O failure: cannot write to standard output");
}

/// For BCSV data after an error: what the writer still writes, at least a footer, goes nowhere. So the next program in the
/// pipe sees an interrupted file, and not a complete one.
inline void cutStdout() {
#ifdef _WIN32
    std::FILE* ignored = nullptr;
    freopen_s(&ignored, "NUL", "wb", stdout);
#else
    if (!std::freopen("/dev/null", "wb", stdout)) {}
#endif
}

/// A Reader for a file or a pipe.
class RowInput {
public:
    bcsv::Reader<bcsv::Layout>& reader() { return reader_; }
    bool open(const std::string& path) {
        if (!isPipe(path)) return reader_.open(path);
        flush_.emplace();
        stream_.rdbuf(&buffer_.emplace(path));
        return reader_.open(stream_);
    }
    ~RowInput() {
        if (buffer_) buffer_->stop();   // the reader does not wait for the next packet
    }

private:
    std::optional<PipeBuffer>   buffer_;
    std::istream                stream_{nullptr};
    std::optional<RegularFlush> flush_;
    bcsv::Reader<bcsv::Layout>  reader_;
};

/// A temporary file for the content of a pipe. Only its owner can read it, as others may use the directory, too.
struct PipeCopy : bcsv::detail::TemporaryFile {
    PipeCopy() : bcsv::detail::TemporaryFile(std::filesystem::temp_directory_path() / "bcsv-pipe") {
        using std::filesystem::perms;
        std::filesystem::permissions(path, perms::owner_read | perms::owner_write);
    }
};

/// A file with the content of `path`: the file itself, or a temporary copy of what a pipe delivers.
class FileInput {
public:
    explicit FileInput(const std::string& path) : path_(path) {
        if (!isPipe(path)) return;
        path_ = copy_.emplace().path.string();
        PipeBuffer pipe(path);
        std::ofstream out(path_, std::ios::binary);
        try {
            copyAll(pipe, out);
        } catch (const std::exception& e) {
            throw std::runtime_error("Cannot copy the input to " + path_ + ": " + e.what());
        }
    }
    const std::string& path() const { return path_; }

private:
    std::string             path_;
    std::optional<PipeCopy> copy_;
};

/// Standard output for BCSV data.
inline std::ostream& stdoutForData() {
    if (isTerminal(STDOUT_FD)) {
        throw std::runtime_error("BCSV data is not written to a terminal; give an output file, or use a pipe");
    }
    return std::cout;   // binary also on Windows: setupOutput()
}

/// writer.open() for a file, or for "-".
template<typename Writer>
void openOutput(Writer& writer, const std::string& path, bool overwrite, size_t compression_level,
                size_t block_size_kb, bcsv::FileFlags flags) {
    const bool opened = path == "-" ? writer.open(stdoutForData(), compression_level, block_size_kb, flags)
                                    : writer.open(path, overwrite, compression_level, block_size_kb, flags);
    if (!opened) throw std::runtime_error(writer.getErrorMsg());
}

/// The output of a tool that needs a file to write to: for "-" a temporary one, which deliver() copies to standard output.
class FileOutput {
public:
    explicit FileOutput(const std::string& path) : path_(path) {
        if (path != "-") return;
        stdout_ = &stdoutForData();
        path_ = file_.emplace().path.string();
    }
    const std::string& path() const { return path_; }
    bool isStdout() const { return stdout_ != nullptr; }
    void deliver() {
        if (!stdout_) return;
        std::filebuf file;
        if (!file.open(path_, std::ios::in | std::ios::binary)) throw std::runtime_error("Cannot open " + path_);
        copyAll(file, *stdout_);
    }

private:
    std::string             path_;
    std::ostream*           stdout_ = nullptr;
    std::optional<PipeCopy> file_;
};

/// Throws if `output` is one of the files that are read, or if it exists and is not to be replaced.
inline void checkOutput(const std::string& output, const std::vector<std::string>& inputs, bool overwrite) {
    std::error_code ec;
    if (output.empty() || output == "-" || !std::filesystem::exists(output, ec)) return;
    for (const std::string& input : inputs)
        if (std::filesystem::equivalent(input, output, ec)) throw std::invalid_argument("the output " + output + " is an input file");
    if (!std::filesystem::is_regular_file(output, ec)) throw std::invalid_argument("the output " + output + " is not a file; for a pipe use -");
    if (!overwrite) throw std::invalid_argument(output + " exists; use --overwrite to replace it");
}

// ── Files that are changed ──────────────────────────────────────────

/// Throws if a program has the file open to write to it. If such a file were replaced, a recording would go on in one that
/// has no name any more. Only Linux can tell, and only of files on its own disks. Windows does not replace an open file.
inline void requireNoWriter([[maybe_unused]] const std::filesystem::path& path) {
#ifdef __linux__
    struct statfs system;
    if (::statfs(path.c_str(), &system) != 0) return;
    switch (static_cast<uint32_t>(system.f_type)) {   // of a file on a server (NFS, CIFS) the answer below is always "written"
        case 0xEF53: case 0x58465342: case 0x9123683E: case 0xF2F52010: case 0x01021994: case 0x794C7630: break;   // ext, xfs, btrfs, f2fs, tmpfs, overlay
        default: return;
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ::fcntl(fd, F_SETSIG, SIGURG);   // if a program opens the file just now: the default signal would end this one
    const bool written = ::fcntl(fd, F_SETLEASE, F_RDLCK) != 0 && errno == EAGAIN;
    ::close(fd);
    if (written) throw std::runtime_error("another program is writing to this file");
#endif
}

/// Held while a file is read and then changed, so that two changes at the same time come one after the other (not on Windows).
/// Other programs lock files, too, such as those of .NET while they have them open: so it does not wait for long.
class EditLock {
public:
    explicit EditLock([[maybe_unused]] const std::string& path) {
#ifndef _WIN32
        struct stat locked, named;
        do {   // again if the file was replaced while this waited
            close();
            fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            for (int waits = 0; fd_ >= 0 && ::flock(fd_, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK; ++waits) {
                if (waits == 100) {
                    close();
                    throw std::runtime_error("another program has locked this file");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        } while (fd_ >= 0 && ::fstat(fd_, &locked) == 0 && ::stat(path.c_str(), &named) == 0 &&
                 (locked.st_ino != named.st_ino || locked.st_dev != named.st_dev));
#endif
    }
    ~EditLock() { close(); }
    EditLock(const EditLock&) = delete;
    EditLock& operator=(const EditLock&) = delete;

private:
    void close() {
#ifndef _WIN32
        if (fd_ >= 0) ::close(fd_);
#endif
        fd_ = -1;
    }
    int fd_ = -1;
};

/// Flush and close an output file, so that a full disk shows here and not in the
/// destructor, which would drop it. Returns false if any write failed.
template<typename Stream>
bool closeChecked(Stream& os) {
    os.flush();
    const bool ok = os.good();
    os.close();
    return ok && !os.fail();
}

/// Makes a file of `size` bytes end with `tail` at `offset`, in place. The new bytes are written first and the file is cut to its
/// new length last, so what is in front of `offset` is never at risk; a write that fails (a full disk, when the file has to
/// grow) is undone. Returns an error message, empty on success.
inline std::string replaceTail(const std::string& path, uint64_t size, uint64_t offset, const std::string& tail) {
    try {
        requireNoWriter(path);
    } catch (const std::exception& e) {
        return e.what();
    }
    // The bytes about to be overwritten.
    std::string old(static_cast<size_t>(std::min<uint64_t>(tail.size(), size - offset)), '\0');
    std::error_code ec;
    {
        std::ifstream is(path, std::ios::binary);
        is.seekg(static_cast<std::streamoff>(offset));
        is.read(old.data(), static_cast<std::streamsize>(old.size()));
        if (is.gcount() != static_cast<std::streamsize>(old.size()) || std::filesystem::file_size(path, ec) != size) {
            return "Cannot read the end of the file, or another program changed it. It was not modified.";
        }
    }
    if (size == offset + tail.size() && old == tail) return {};   // nothing to change
    const auto writeAt = [&](const std::string& bytes) {
        std::fstream os(path, std::ios::binary | std::ios::in | std::ios::out);
        if (!os) return false;
        os.seekp(static_cast<std::streamoff>(offset));
        os.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return closeChecked(os);
    };
    if (!std::fstream(path, std::ios::binary | std::ios::in | std::ios::out)) {
        return "Cannot open the file for writing. It was not modified.";
    }
    std::string problem;
    if (!writeAt(tail)) {
        problem = "Cannot write the end of the file (disk full?).";
    } else {
        std::filesystem::resize_file(path, offset + tail.size(), ec);
        if (!ec) return {};
        problem = "Cannot set the length of the file: " + ec.message() + ".";
    }
    const bool restored = writeAt(old);
    std::filesystem::resize_file(path, size, ec);
    return problem + (restored && !ec ? " The file is as it was."
                                      : " Undoing that failed as well; the rows are intact, bcsvRepair writes a new footer.");
}

/// Lets write(temp_path) create a file beside `target`, or beside the file that `target` is a link to, and then renames it.
/// If write() throws or returns false, `target` stays as it was. The new file has the permissions and the owner of the old one.
template<typename Write>
void writeViaTemp(const std::filesystem::path& target, Write&& write) {
    namespace fs = std::filesystem;
    const bool exists = fs::exists(target);
    const fs::path path = exists ? fs::canonical(target) : target;
    if (exists) requireNoWriter(path);
    const bcsv::detail::TemporaryFile temporary(path);
    if constexpr (std::is_void_v<decltype(write(temporary.path))>) write(temporary.path);
    else if (!write(temporary.path)) return;
    if (exists) {
        requireNoWriter(path);
#ifndef _WIN32
        struct stat old;
        if (::stat(path.c_str(), &old) == 0 && ::chown(temporary.path.c_str(), old.st_uid, old.st_gid) != 0 &&
            ::chown(temporary.path.c_str(), static_cast<uid_t>(-1), old.st_gid) != 0) {}   // as far as the user may
#endif
        fs::permissions(temporary.path, fs::status(path).permissions());
    }
    std::error_code error;
    fs::rename(temporary.path, path, error);
#ifdef _WIN32
    constexpr const char* HINT = " (is it open in another program?)";
#else
    constexpr const char* HINT = "";
#endif
    if (error) throw std::runtime_error("cannot replace " + path.string() + ": " + error.message() + HINT);
}

} // namespace bcsv_cli
