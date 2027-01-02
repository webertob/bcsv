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
 * @brief "-" for standard input and output, and pipes with a name such as those of bash's <(command).
 *
 *   - PipeInput  — for tools that read from front to back: rows arrive while the other program still writes
 *   - FileInput  — for tools that need a file, to seek or to read twice: a pipe is copied to a temporary file
 *   - openOutput() — for tools that write from front to back, to a file or to standard output
 *   - FileOutput — for the others
 */

#include <cerrno>
#include <chrono>
#include <condition_variable>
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
#include <vector>

#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#else
#  include <unistd.h>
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

/// Standard input as bytes, in the pieces in which they arrive. (std::cin waits for full buffers, or reads single bytes.)
class StdinBuffer : public std::streambuf {
public:
    StdinBuffer() {
#ifdef _WIN32
        _setmode(STDIN_FD, _O_BINARY);
#endif
    }

protected:
    int_type underflow() override {
#ifdef _WIN32
        const int size = _read(STDIN_FD, bytes_.data(), static_cast<unsigned>(bytes_.size()));
#else
        ssize_t size;
        do size = read(STDIN_FD, bytes_.data(), bytes_.size());
        while (size < 0 && errno == EINTR);
#endif
        if (size < 0) throw std::runtime_error("Cannot read standard input");
        if (size == 0) return traits_type::eof();
        setg(bytes_.data(), bytes_.data(), bytes_.data() + size);
        return traits_type::to_int_type(bytes_[0]);
    }

private:
    std::vector<char> bytes_ = std::vector<char>(64 * 1024);
};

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

/// Opens a Reader for a file or a pipe. Must live longer than the reader is open.
class PipeInput {
public:
    bool open(bcsv::Reader<bcsv::Layout>& reader, const std::string& path) {
        if (!isPipe(path)) return reader.open(path);
        flush_.emplace();
        if (path == "-") stream_ = std::make_unique<std::istream>(&stdin_.emplace());
        else             stream_ = std::make_unique<std::ifstream>(path, std::ios::binary);
        return reader.open(*stream_);
    }

private:
    std::optional<StdinBuffer>    stdin_;
    std::unique_ptr<std::istream> stream_;
    std::optional<RegularFlush>   flush_;
};

/// A file with the content of `path`: the file itself, or a temporary copy of what a pipe delivers.
class FileInput {
public:
    explicit FileInput(const std::string& path) : path_(path) {
        if (!isPipe(path)) return;
        copy_.emplace(std::filesystem::temp_directory_path() / "bcsv-pipe");
        path_ = copy_->path.string();
        using std::filesystem::perms;
        std::filesystem::permissions(path_, perms::owner_read | perms::owner_write);   // others may use the directory, too
        std::ofstream out(path_, std::ios::binary);
        if (path == "-") {
            StdinBuffer input;
            out << &input;
        } else {
            out << std::ifstream(path, std::ios::binary).rdbuf();
        }
        out.clear(out.rdstate() & ~std::ios::failbit);   // set if the pipe was empty
        if (!out.flush()) throw std::runtime_error("Cannot copy the input to " + path_ + " (disk full?)");
    }
    const std::string& path() const { return path_; }

private:
    std::string path_;
    std::optional<bcsv::detail::TemporaryFile> copy_;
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
        file_.emplace(std::filesystem::temp_directory_path() / "bcsv-pipe");
        path_ = file_->path.string();
    }
    const std::string& path() const { return path_; }
    bool isStdout() const { return stdout_ != nullptr; }
    void deliver() {
        if (stdout_ && !(*stdout_ << std::ifstream(path_, std::ios::binary).rdbuf()).flush()) {
            throw std::runtime_error("Cannot write to standard output");
        }
    }

private:
    std::string   path_;
    std::ostream* stdout_ = nullptr;
    std::optional<bcsv::detail::TemporaryFile> file_;
};

} // namespace bcsv_cli
