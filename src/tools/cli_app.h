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
 * @file cli_app.h
 * @brief Shared CLI11 integration layer for BCSV command-line tools.
 *
 * Builds on cli_common.h (value/format helpers) and the vendored CLI11 parser
 * to standardise argument handling across all tools:
 *   - setupVersionFlag()  — consistent "-V,--version" output (matches printVersion)
 *   - parseHandled()      — uniform --help/--version + parse-error handling with a
 *                           tool-specific error exit code
 *   - addCodecOptions()   — the shared --row-codec/--file-codec/--compression-level/
 *                           --block-size block used by the writer tools
 *
 * Tools include this instead of wiring CLI11 directly. On Windows it also undoes
 * <windows.h> macro pollution pulled in transitively by CLI11.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#  include <unistd.h>
#endif

// CLI11 transitively includes <windows.h> on Windows. Suppress its min/max
// macros before that happens so std::min/std::max in project headers compile.
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#endif

#include <CLI11.hpp>

// <windows.h> (transitively included by CLI11 on Windows) defines a number of
// all-caps macros that collide with ordinary C++ identifiers used in project
// headers (e.g. bcsv::ColumnType::VOID, comparison.h's `enum class CompareMode
// { STRICT, ... }`). CLI11 itself is already fully included above, and what this file
// uses of Win32 needs none of these macros, so it is safe to undo them before
// including any project headers or tool code.
#ifdef _WIN32
#  include <windows.h>   // CLI11 includes only parts of it; here the console is needed, too
#  include <fcntl.h>
#  include <io.h>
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
#endif

#include "cli_common.h"

namespace bcsv_cli {

/// Attach the standard "-V,--version" flag whose output matches printVersion(),
/// and apply shared app conventions: '/path' tokens are positionals rather than
/// Windows-style options, so that Unix-style paths work on Windows too.
inline void setupVersionFlag(CLI::App& app, const std::string& tool) {
    app.allow_windows_style_options(false);
    app.get_formatter()->enable_footer_formatting(false);   // the lines are as they shall be
    app.set_version_flag(
        "-V,--version",
        [tool]() {
            std::ostringstream os;
            printVersion(tool, os);
            std::string s = os.str();
            // printVersion emits a trailing newline; CLI11 adds its own, so trim one.
            if (!s.empty() && s.back() == '\n')
                s.pop_back();
            return s;
        },
        "Show version information and exit");
}

/// On Windows: UTF-8 and colors on the console, and lines that end with \n in files and pipes, as the programs expect
/// that read them. The console goes back to its own code page at the end. That arguments and file names are UTF-8 is the
/// work of utf8.manifest.
inline void setupOutput() {
#ifdef _WIN32
    static const struct CodePage {
        UINT before = GetConsoleOutputCP();
        CodePage() { SetConsoleOutputCP(CP_UTF8); }
        ~CodePage() { SetConsoleOutputCP(before); }
    } restored_at_exit;
    _setmode(_fileno(stdout), _O_BINARY);
    const HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(console, &mode)) SetConsoleMode(console, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif
}

#ifndef _WIN32   // Windows does not remove open files
inline std::array<std::atomic<const char*>, 16> temporary_files{};

inline void removeTemporaryFiles(int signal) {
    for (const auto& file : temporary_files)
        if (const char* name = file) ::unlink(name);
    std::signal(signal, SIG_DFL);
    ::raise(signal);
}

/// Keeps the names of temporary files, so that they are removed if a signal ends the program: Ctrl-C, or the end of `| head`.
inline void watchTemporaryFile(const std::filesystem::path& path, bool exists) {
    static std::mutex mutex;
    static std::array<std::string, std::tuple_size_v<decltype(temporary_files)>> names;
    [[maybe_unused]] static const bool installed = [] {
        for (const int signal : {SIGINT, SIGTERM, SIGHUP, SIGPIPE})
            if (std::signal(signal, removeTemporaryFiles) == SIG_IGN) std::signal(signal, SIG_IGN);   // nohup
        return true;
    }();
    const std::lock_guard lock(mutex);
    for (size_t i = 0; i < names.size(); ++i) {
        if (exists ? temporary_files[i] != nullptr : names[i] != path.string()) continue;
        temporary_files[i] = nullptr;
        names[i] = exists ? path.string() : "";
        if (exists) temporary_files[i] = names[i].c_str();
        return;
    }
}
#endif

/// Run app.parse(); handle --help/--version and parse errors uniformly.
/// On --help/--version this prints the message and returns exit code 0.
/// On a genuine parse error it prints the message and returns `error_code`
/// (tools with a custom error exit code, e.g. bcsvValidate = 2, pass it here).
/// Returns std::nullopt when parsing succeeded and main should continue. Usage:
///     if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;
inline std::optional<int> parseHandled(CLI::App& app, int argc, char** argv,
                                       int error_code) {
    setupOutput();
#ifndef _WIN32
    bcsv::detail::TemporaryFile::watch = watchTemporaryFile;
#endif
    // CLI11 takes a value like [x,y] for a list. This is its own escape for a text that only looks like one.
    std::vector<std::string> arguments(argv + 1, argv + argc);
    for (std::string& argument : arguments) {
        const size_t value = argument.starts_with("--") ? argument.find('=') + 1   // npos + 1 is 0
                           : argument.starts_with('-') ? argument.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", 1) : 0;
        if (value >= argument.size() || argument[value] != '[') continue;
        std::string text = argument.substr(value);
        CLI::detail::handle_secondary_array(text);
        argument.replace(value, std::string::npos, text);
    }
    if (app.get_option_no_throw("--lines")) {   // head -5 is head -n 5
        for (std::string& argument : arguments)
            if (argument.size() > 1 && argument[0] == '-' && argument.find_first_not_of("0123456789", 1) == std::string::npos) argument.insert(1, "n");
    }
    std::reverse(arguments.begin(), arguments.end());   // as parse() expects them
    try {
        app.parse(std::move(arguments));
        return std::nullopt;
    } catch (const CLI::ParseError& e) {
        const int code = app.exit(e);   // help/version -> 0, errors -> non-zero
        return (code == 0) ? 0 : error_code;
    }
}

/// The valid --row-codec values as a vector (for CLI::IsMember).
inline std::vector<std::string> rowCodecChoices() {
    return {std::begin(bcsv::detail::ROW_CODEC_NAMES), std::end(bcsv::detail::ROW_CODEC_NAMES)};
}

/// The valid --file-codec values as a vector (for CLI::IsMember).
inline std::vector<std::string> fileCodecChoices() {
    return {std::begin(bcsv::detail::FILE_CODEC_NAMES), std::end(bcsv::detail::FILE_CODEC_NAMES)};
}

/// Install the standard encoding options shared by the writer tools
/// (csv2bcsv, bcsvGenerator, bcsvSampler): --row-codec, --file-codec,
/// --compression-level, --block-size. Values are validated and defaults
/// are shown in --help. Binds directly to the caller's Config fields.
inline void addCodecOptions(CLI::App&    app,
                            std::string& row_codec,
                            std::string& file_codec,
                            size_t&      compression_level,
                            size_t&      block_size_kb) {
    // take_last(): the legacy linear parser let a repeated codec flag override
    // earlier occurrences (last wins) rather than erroring; preserve that.
    app.add_option("--row-codec", row_codec, "Row codec: delta, delta_sparse, zoh, flat")
        ->check(CLI::IsMember(rowCodecChoices()))
        ->take_last()
        ->capture_default_str();
    app.add_option("--file-codec", file_codec,
                   "File codec: packet_lz4_batch, packet_zstd_batch, packet_lz4, packet, stream_lz4, stream")
        ->check(CLI::IsMember(fileCodecChoices()))
        ->take_last()
        ->capture_default_str();
    app.add_option("--compression-level", compression_level, "Compression level of the file codec (0-9)")
        ->check(CLI::NonNegativeNumber)
        ->take_last()
        ->capture_default_str();
    app.add_option("--block-size", block_size_kb, "Block size in KB")
        ->check(CLI::PositiveNumber)
        ->take_last()
        ->capture_default_str();
}

/// For outputs with the same bytes every time.
inline void addCreationTimeOption(CLI::App& app, std::optional<uint64_t>& seconds) {
    app.add_option("--creation-time", seconds,
                   "Creation time in the header, seconds since 1970, 0 = unknown (default: now)");
}

} // namespace bcsv_cli
