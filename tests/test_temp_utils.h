#ifndef BCSV_TESTS_TEST_TEMP_UTILS_H
#define BCSV_TESTS_TEST_TEMP_UTILS_H

/*
 * Shared, parallel-safe temporary path helpers for tests and examples.
 *
 * Every directory name embeds the process id plus a per-process random/time
 * seed and an atomic counter, so concurrent test processes (e.g. Debug and
 * Release ctest runs, or ctest -j workers) never collide on the same path.
 * The header is usable from both C and C++; C++ adds std::filesystem helpers
 * and RAII cleanup classes.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#  include <direct.h>
#  include <process.h>
#  define BCSV_TEST_GETPID() _getpid()
#  define BCSV_TEST_MKDIR(p) _mkdir(p)
#  define BCSV_TEST_RMDIR(p) _rmdir(p)
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <unistd.h>
#  define BCSV_TEST_GETPID() getpid()
#  define BCSV_TEST_MKDIR(p) mkdir((p), 0755)
#  define BCSV_TEST_RMDIR(p) rmdir(p)
#endif

static inline unsigned long bcsv_test_process_id(void) {
    return (unsigned long)BCSV_TEST_GETPID();
}

/* Create a fresh unique temporary directory and store its path in `out`.
 * Callers may remove it with BCSV_TEST_RMDIR() (after deleting contents) or
 * leave it to a ScopedTempDir in C++. */
static inline void bcsv_test_unique_temp_dir(char* out, size_t cap,
                                             const char* label) {
    const char* base = NULL;
#if defined(_WIN32)
#  if defined(_MSC_VER)
#    pragma warning(push)
#    pragma warning(disable : 4996)   /* getenv() "may be unsafe" */
#  endif
    base = getenv("TEMP");
    if (!base || !*base) base = getenv("TMP");
#  if defined(_MSC_VER)
#    pragma warning(pop)
#  endif
    if (!base || !*base) base = ".";
#else
    base = getenv("TMPDIR");
    if (!base || !*base) base = "/tmp";
#endif
    static unsigned long counter = 0;
    const unsigned long n = counter++;
    const unsigned long seed =
        ((unsigned long)time(NULL) << 8) ^
        (bcsv_test_process_id() * 2654435761UL) ^ 0x5bd1e995UL;
    const char* name = (label && *label) ? label : "test";
    const size_t base_len = strlen(base);
    char sep = 0;
    if (base_len > 0 && base[base_len - 1] != '/' && base[base_len - 1] != '\\') {
#if defined(_WIN32)
        sep = '\\';
#else
        sep = '/';
#endif
    }
    if (sep) {
        snprintf(out, cap, "%s%cbcsv_%s_%lu_%lx_%lu", base, sep, name,
                 bcsv_test_process_id(), seed, n);
    } else {
        snprintf(out, cap, "%sbcsv_%s_%lu_%lx_%lu", base, name,
                 bcsv_test_process_id(), seed, n);
    }
    (void)BCSV_TEST_MKDIR(out);
}

static inline void bcsv_test_path_join(char* out, size_t cap,
                                       const char* dir, const char* name) {
    if (!out || cap == 0) return;
#if defined(_WIN32)
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    const size_t dlen = dir ? strlen(dir) : 0;
    const size_t nlen = name ? strlen(name) : 0;
    size_t pos = 0;
    const size_t copy_dir = dlen < cap - 1 ? dlen : cap - 1;
    if (copy_dir > 0) {
        memcpy(out, dir, copy_dir);
        pos = copy_dir;
    }
    if (pos < cap - 1) {
        out[pos++] = sep;
    }
    const size_t rem = (cap - 1) - pos;
    const size_t copy_name = nlen < rem ? nlen : rem;
    if (copy_name > 0) {
        memcpy(out + pos, name, copy_name);
        pos += copy_name;
    }
    out[pos] = '\0';
}

static inline void bcsv_test_remove_file(const char* path) {
    if (path && *path) (void)remove(path);
}

static inline void bcsv_test_remove_dir(const char* path) {
    if (path && *path) (void)BCSV_TEST_RMDIR(path);
}

/* A build without the batch codec cannot write such files. */
#ifndef BCSV_HAS_BATCH_CODEC
#  ifndef __cplusplus
#    define BCSV_FLAG_BATCH_COMPRESS BCSV_FLAG_NONE
#  endif
#  define SKIP_WITHOUT_BATCH_CODEC() GTEST_SKIP() << "this build has no batch codec"
#else
#  define SKIP_WITHOUT_BATCH_CODEC() (void)0
#endif

#ifdef __cplusplus

#include <atomic>
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
// <windows.h> defines all-caps macros that collide with ordinary C++
// identifiers in project and test headers (e.g. the `ERROR` tokens of
// sampler_tokenizer.h). The harness uses no Win32 macro, so undo the same set
// src/tools/cli_app.h undoes before any project header is seen.
#  undef VOID
#  undef STRICT
#  undef IN
#  undef OUT
#  undef OPTIONAL
#  undef ERROR
#  undef DELETE
#  undef DIFFERENCE
#  undef ABSOLUTE
#  undef RELATIVE
#  undef CONST
#  undef SAME
#else
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/wait.h>
#endif

namespace bcsv_test {

inline unsigned long process_id() {
    return bcsv_test_process_id();
}

/// Directory of the running test executable; empty if it cannot be determined.
inline std::filesystem::path executable_dir() {
#if defined(_WIN32)
    char buf[MAX_PATH];
    const DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= static_cast<DWORD>(MAX_PATH)) return {};
    return std::filesystem::path(std::string(buf, len)).parent_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) return {};
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::canonical(buf.c_str(), ec);
    if (ec) return {};
    return exe.parent_path();
#else
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::canonical("/proc/self/exe", ec);
    if (ec) return {};
    return exe.parent_path();
#endif
}

/// Absolute path of a command-line tool of this build: the directory the build
/// system compiled in (BCSV_TOOL_DIR) or, without that definition, the directory
/// of the test executable. Returns an empty string when neither can be resolved
/// so that tests that need a tool fail instead of running something else.
inline std::string tool_path(const char* name) {
    if (name == nullptr || *name == '\0') return {};
#ifdef BCSV_TOOL_DIR
    const std::filesystem::path dir{BCSV_TOOL_DIR};
#else
    const std::filesystem::path dir = executable_dir();
    if (dir.empty()) return {};
#endif
#if defined(_WIN32)
    return (dir / (std::string(name) + ".exe")).string();
#else
    return (dir / name).string();
#endif
}

/// Exit code and both output streams of a tool run.
struct ToolResult {
    int exit_code = -1;   ///< -1 if the program was not started or did not exit normally
    std::string out;      ///< stdout
    std::string err;      ///< stderr
};

/// The last `limit` bytes of `text`, for assertion messages.
inline std::string output_tail(const std::string& text, size_t limit = 4000) {
    if (text.size() <= limit) return text;
    std::string tail = "...[" + std::to_string(text.size() - limit) +
                       " earlier bytes omitted]...\n";
    tail += text.substr(text.size() - limit);
    return tail;
}

/// Exit code, stdout tail and stderr tail as one message for assertion failures.
inline std::string tool_message(const ToolResult& run, size_t limit = 4000) {
    std::string msg = "\nexit code: " + std::to_string(run.exit_code);
    if (!run.out.empty()) msg += "\nstdout:\n" + output_tail(run.out, limit);
    if (!run.err.empty()) msg += "\nstderr:\n" + output_tail(run.err, limit);
    return msg;
}

namespace process_detail {

#if defined(_WIN32)
inline std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = static_cast<int>(text.size());
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), len, nullptr, 0);
    UINT code_page = CP_UTF8;
    if (n <= 0) {   // not UTF-8: the ACP the std::filesystem paths are in
        code_page = CP_ACP;
        n = MultiByteToWideChar(code_page, 0, text.data(), len, nullptr, 0);
        if (n <= 0) return std::wstring();
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(code_page, 0, text.data(), len, &out[0], n);
    return out;
}

/// Inverse of the CommandLineToArgvW / MSVC CRT parsing rules: quotes an
/// argument so the child reads exactly `arg`. Backslashes are only special in
/// front of a quote or at the end of the argument.
inline std::wstring quote_argument(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring quoted(1, L'"');
    size_t i = 0;
    while (i < arg.size()) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
        } else {
            quoted.append(backslashes, L'\\');
        }
        quoted.push_back(arg[i]);
        ++i;
    }
    quoted.push_back(L'"');
    return quoted;
}

/// A temporary file for one output stream: inheritable by the child, readable
/// by the parent, and deleted when the last handle closes.
inline HANDLE create_output_file() {
    wchar_t dir[1024];
    DWORD len = GetTempPathW(static_cast<DWORD>(sizeof(dir) / sizeof(dir[0])), dir);
    if (len == 0 || len >= static_cast<DWORD>(sizeof(dir) / sizeof(dir[0]))) {
        dir[0] = L'.';
        dir[1] = L'\0';
    }
    static std::atomic<unsigned long long> counter{0};
    const unsigned long long n = counter.fetch_add(1, std::memory_order_relaxed);
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const std::wstring name = std::wstring(dir) + L"bcsv_tool_" +
            std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())) + L"_" +
            std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(n) + L"_" +
            std::to_wstring(attempt) + L".tmp";
        // GENERIC_READ | GENERIC_WRITE | DELETE: 0x00010000 is winnt.h's DELETE
        // access right (the macro is undone at the top of this header).
        HANDLE h = CreateFileW(name.c_str(),
                               GENERIC_READ | GENERIC_WRITE | static_cast<DWORD>(0x00010000L),
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               &sa, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                               nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return INVALID_HANDLE_VALUE;
}

inline std::string read_output_file(HANDLE h) {
    std::string text;
    if (h == INVALID_HANDLE_VALUE) return text;
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) return text;
    char buf[8192];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr) || got == 0) break;
        text.append(buf, got);
    }
    return text;
}
#else
inline int create_output_file() {
    std::string dir = "/tmp";
    std::error_code ec;
    const std::filesystem::path tmp = std::filesystem::temp_directory_path(ec);
    if (!ec && !tmp.empty()) dir = tmp.string();
    static std::atomic<unsigned long long> counter{0};
    const unsigned long long n = counter.fetch_add(1, std::memory_order_relaxed);
    const unsigned long long stamp = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const std::string name = dir + "/bcsv_tool_" +
            std::to_string(static_cast<unsigned long>(::getpid())) + "_" +
            std::to_string(stamp) + "_" + std::to_string(n) + "_" +
            std::to_string(attempt) + ".tmp";
        const int fd = ::open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            ::unlink(name.c_str());   // the fd keeps the file alive
            return fd;
        }
    }
    return -1;
}

inline std::string read_output_file(int fd) {
    std::string text;
    if (fd < 0) return text;
    if (::lseek(fd, 0, SEEK_SET) < 0) return text;
    char buf[8192];
    for (;;) {
        const ssize_t got = ::read(fd, buf, sizeof(buf));
        if (got <= 0) break;
        text.append(buf, static_cast<size_t>(got));
    }
    return text;
}
#endif
} // namespace process_detail

/// Runs `tool` with `args` (argv, no shell) and returns its exit code, stdout
/// and stderr. The streams are redirected to temporary files, so any output
/// (quotes, backslashes, spaces, binary bytes) arrives unchanged. Tools with
/// spaces or quotes in their path or arguments work the same on every platform.
inline ToolResult run_tool(const std::filesystem::path& tool,
                           const std::vector<std::string>& args) {
    ToolResult result;
#if defined(_WIN32)
    const std::wstring exe = tool.native();
    if (exe.empty()) {
        result.err = "run_tool: empty tool path";
        return result;
    }
    std::wstring command_line = process_detail::quote_argument(exe);
    for (const std::string& arg : args) {
        command_line += L" ";
        command_line += process_detail::quote_argument(process_detail::widen(arg));
    }

    HANDLE out_file = process_detail::create_output_file();
    HANDLE err_file = process_detail::create_output_file();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out_file == INVALID_HANDLE_VALUE || err_file == INVALID_HANDLE_VALUE) {
        if (out_file != INVALID_HANDLE_VALUE) CloseHandle(out_file);
        if (err_file != INVALID_HANDLE_VALUE) CloseHandle(err_file);
        if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
        result.err = "run_tool: cannot create temporary output files";
        return result;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul_in;
    si.hStdOutput = out_file;
    si.hStdError = err_file;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd(command_line.begin(), command_line.end());
    cmd.push_back(L'\0');
    // CreateProcessW may modify the command line buffer.
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) {
            result.exit_code = static_cast<int>(code);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        result.out = process_detail::read_output_file(out_file);
        result.err = process_detail::read_output_file(err_file);
    } else {
        result.err = "run_tool: CreateProcessW failed for \"" + tool.string() +
                     "\": error " + std::to_string(static_cast<unsigned long>(GetLastError()));
    }
    CloseHandle(out_file);
    CloseHandle(err_file);
    if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
    return result;
#else
    if (tool.empty()) {
        result.err = "run_tool: empty tool path";
        return result;
    }
    const int out_fd = process_detail::create_output_file();
    const int err_fd = process_detail::create_output_file();
    if (out_fd < 0 || err_fd < 0) {
        if (out_fd >= 0) ::close(out_fd);
        if (err_fd >= 0) ::close(err_fd);
        result.err = "run_tool: cannot create temporary output files";
        return result;
    }

    // Everything the child needs is prepared before fork: between fork and
    // exec only async-signal-safe calls are made.
    std::string executable = tool.string();
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(executable);
    for (const std::string& arg : args) storage.push_back(arg);
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& s : storage) argv.push_back(&s[0]);
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        result.err = "run_tool: fork failed";
        ::close(out_fd);
        ::close(err_fd);
        return result;
    }
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull != STDIN_FILENO && devnull != STDOUT_FILENO && devnull != STDERR_FILENO)
                ::close(devnull);
        }
        ::dup2(out_fd, STDOUT_FILENO);
        ::dup2(err_fd, STDERR_FILENO);
        if (out_fd != STDOUT_FILENO && out_fd != STDERR_FILENO) ::close(out_fd);
        if (err_fd != STDOUT_FILENO && err_fd != STDERR_FILENO && err_fd != out_fd) ::close(err_fd);
        ::execv(executable.c_str(), argv.data());
        ::_exit(127);   // exec failed
    }

    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited == pid) {
        if (WIFEXITED(status)) result.exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) result.exit_code = -WTERMSIG(status);
    } else {
        result.err = "run_tool: waitpid failed";
    }
    result.out = process_detail::read_output_file(out_fd);
    result.err += process_detail::read_output_file(err_fd);
    ::close(out_fd);
    ::close(err_fd);
    return result;
#endif
}

inline std::filesystem::path unique_temp_dir(const std::string& label) {
    namespace fs = std::filesystem;

    static std::atomic<unsigned long long> counter{0};
    static const unsigned long long nonce = [] {
        unsigned long long n = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        try {
            std::random_device rd;
            n ^= (static_cast<unsigned long long>(rd()) << 32) ^
                 static_cast<unsigned long long>(rd());
        } catch (...) {
            // random_device can throw on exotic/restricted platforms; the
            // high-resolution clock and pid still provide a useful seed.
        }
        n ^= static_cast<unsigned long long>(bcsv_test_process_id()) *
             0x9E3779B97F4A7C15ULL;
        return n;
    }();

    std::string safe;
    safe.reserve(label.size());
    for (char ch : label) {
        const bool ok = (ch >= 'a' && ch <= 'z') ||
                        (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        safe.push_back(ok ? ch : '_');
    }
    if (safe.empty()) safe = "test";

    const auto n = counter.fetch_add(1, std::memory_order_relaxed);
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    if (ec) base = fs::current_path(ec);
    if (ec) base = fs::path(".");
    fs::path dir = base /
        ("bcsv_" + safe + "_" + std::to_string(process_id()) + "_" +
         std::to_string(nonce) + "_" + std::to_string(n));
    fs::create_directories(dir, ec);
    if (ec) {
        throw fs::filesystem_error("bcsv_test::unique_temp_dir failed",
                                   dir, ec);
    }
    return dir;
}

/// Owns a unique temporary directory; recursively removed on destruction.
class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& label)
        : path_(unique_temp_dir(label)) {}

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ScopedTempDir(ScopedTempDir&&) = delete;
    ScopedTempDir& operator=(ScopedTempDir&&) = delete;

    const std::filesystem::path& path() const noexcept { return path_; }
    std::string string() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

/// Creates a unique temporary directory and switches the current directory to
/// it for the lifetime of the object, restoring the original directory and
/// removing the temporary tree on destruction. Useful for examples whose
/// output names are relative paths.
class ScopedTempWorkingDir {
public:
    explicit ScopedTempWorkingDir(const std::string& label)
        : original_(std::filesystem::current_path()), dir_(label) {
        std::filesystem::current_path(dir_.path());
    }

    ~ScopedTempWorkingDir() {
        std::error_code ec;
        if (!original_.empty()) {
            std::filesystem::current_path(original_, ec);
        }
    }

    ScopedTempWorkingDir(const ScopedTempWorkingDir&) = delete;
    ScopedTempWorkingDir& operator=(const ScopedTempWorkingDir&) = delete;
    ScopedTempWorkingDir(ScopedTempWorkingDir&&) = delete;
    ScopedTempWorkingDir& operator=(ScopedTempWorkingDir&&) = delete;

    const std::filesystem::path& path() const noexcept { return dir_.path(); }

private:
    std::filesystem::path original_;
    ScopedTempDir dir_;
};

} // namespace bcsv_test

#endif // __cplusplus

#endif // BCSV_TESTS_TEST_TEMP_UTILS_H
