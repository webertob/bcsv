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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>
#include <vector>
#ifndef _WIN32
#  include <sys/wait.h>
#endif

namespace bcsv_test {

inline unsigned long process_id() {
    return bcsv_test_process_id();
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

#ifdef BCSV_TOOL_DIR   // BUILD_TOOLS=ON
/// Path of a command-line tool of this build.
inline std::string tool_path(const std::string& name) {
#ifdef _WIN32
    return (std::filesystem::path(BCSV_TOOL_DIR) / (name + ".exe")).string();
#else
    return (std::filesystem::path(BCSV_TOOL_DIR) / name).string();
#endif
}
#endif

struct ToolResult {
    int exit_code = -1;   ///< -1: did not exit by itself
    std::string out, err;
};

/// Runs a program. Arguments may hold spaces, but no quotes, `$` or `%`.
inline ToolResult run_tool(const std::string& tool, const std::vector<std::string>& args) {
    const ScopedTempDir dir("run_tool");
    const std::string out = (dir.path() / "out").string(), err = (dir.path() / "err").string();
    std::string cmd = "\"" + tool + "\"";
    for (const std::string& arg : args) cmd += " \"" + arg + "\"";
    cmd += " >\"" + out + "\" 2>\"" + err + "\"";
#ifdef _WIN32
    const int code = std::system(("\"" + cmd + "\"").c_str());   // cmd.exe strips one pair of quotes
#else
    const int status = std::system(cmd.c_str());
    const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    const auto text = [](const std::string& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    return {code, text(out), text(err)};
}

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
