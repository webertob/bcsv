/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file run_program.hpp  Runs the CLI tools and the programs of tests/compat/. */

#include <cstdlib>
#include <filesystem>
#include <string>

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace bcsv_test {

inline std::string quoted(const std::filesystem::path& p) { return "\"" + p.string() + "\""; }

/// Exit code of `program args`, -1 if it did not exit by itself. What it prints
/// goes to `output`, or nowhere; error messages go nowhere.
inline int runProgram(const std::filesystem::path& program, const std::string& args,
                      const std::filesystem::path& output = {}) {
#ifdef _WIN32
    const std::string null = "NUL";
#else
    const std::string null = "/dev/null";
#endif
    std::string cmd = quoted(program) + " " + args + " >" + (output.empty() ? null : quoted(output)) + " 2>" + null;
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";   // cmd.exe strips one pair of quotes
    return std::system(cmd.c_str());
#else
    const int status = std::system(cmd.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

#ifdef BCSV_TOOL_DIR   // BUILD_TOOLS=ON
inline std::filesystem::path toolPath(const std::string& name) {
#ifdef _WIN32
    return std::filesystem::path(BCSV_TOOL_DIR) / (name + ".exe");
#else
    return std::filesystem::path(BCSV_TOOL_DIR) / name;
#endif
}

/// runProgram() for a CLI tool of this build.
inline int runTool(const std::string& name, const std::string& args, const std::filesystem::path& output = {}) {
    return runProgram(toolPath(name), args, output);
}
#endif

}  // namespace bcsv_test
