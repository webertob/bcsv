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
 * @file old_reader.hpp
 * @brief What a released reader (1.5.0, 1.5.26 or 1.5.27) says about a file, and what
 *        a released bcsvRepair (1.5.25 or 1.5.27) does to it.
 *
 *     SKIP_WITHOUT_OLD_READER();
 *     const auto old = bcsv_test::readWithOldReader("1.5.26", file);
 *     EXPECT_EQ(old.open_message, "Error: Incompatible file version: 1.6 (Expected: 1.5 or earlier)");
 *
 * They run in their own process (tests/compat/), so they cannot clash with
 * the current headers and a crash in one fails the test instead of the run.
 */

#include "run_program.hpp"
#include "test_temp_utils.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#define SKIP_WITHOUT_OLD_READER()                                                        \
    do {                                                                                 \
        if (!bcsv_test::hasOldReader()) {                                                \
            GTEST_SKIP() << "old readers not built: a release tag was not available at " \
                            "configure time (shallow checkout? fetch the tags and "      \
                            "configure again)";                                          \
        }                                                                                \
    } while (false)

namespace bcsv_test {

/// Messages are the old getErrorMsg() or exception text, empty if there was none.
struct OldReading {
    bool        opened = false;        ///< Reader<Layout>::open()
    std::string open_message;          ///< why it did not open
    uint64_t    rows = 0;              ///< rows readNext() delivered
    std::string read_message;          ///< why reading stopped, if not at the end
    bool        direct_opened = false; ///< ReaderDirectAccess<Layout>::open()
    std::string direct_message;        ///< why it did not open
    std::string static_message;        ///< why Reader<LayoutStatic<int64_t>> did not open
    std::string values;                ///< rowText() (compat/row_text.hpp) of each row readNext() delivered
};

inline bool hasOldReader() {
#ifdef BCSV_OLD_PROGRAM_PREFIX
    return true;
#else
    return false;
#endif
}

/// Exit code of a program of tests/compat/. Throws if they are not built (see SKIP_WITHOUT_OLD_READER).
inline int runOldProgram([[maybe_unused]] const std::string& name, [[maybe_unused]] const std::string& args) {
#ifndef BCSV_OLD_PROGRAM_PREFIX
    throw std::logic_error("old programs not built");
#else
    return runProgram(BCSV_OLD_PROGRAM_PREFIX + name + BCSV_OLD_PROGRAM_SUFFIX, args);
#endif
}

/// Exit code of the released bcsvRepair, which repairs `file` in place.
inline int repairWithOldTool(const std::string& version, const std::filesystem::path& file) {
    return runOldProgram("repair_" + version, "-i " + quoted(file) + " --in-place");
}

/// @p version is one of those in tests/compat/CMakeLists.txt. Throws if the reader did not finish.
inline OldReading readWithOldReader(const std::string& version, const std::filesystem::path& file) {
    const ScopedTempDir dir("old_reader");
    const std::filesystem::path result = dir.path() / "result";
    const int status = runOldProgram("reader_" + version, quoted(file) + " " + quoted(result));
    if (status != 0) {
        throw std::runtime_error("old reader failed with status " + std::to_string(status) +
                                 " on " + file.string());
    }

    std::ifstream in(result, std::ios::binary);
    auto field = [&in, &file] {
        std::string s;
        if (!std::getline(in, s, '\0') || in.eof()) {
            throw std::runtime_error("incomplete result of the old reader for " + file.string());
        }
        return s;
    };
    OldReading r;
    r.opened = field() == "1";
    r.open_message = field();
    r.rows = std::stoull(field());
    r.read_message = field();
    r.direct_opened = field() == "1";
    r.direct_message = field();
    r.static_message = field();
    r.values = field();
    return r;
}

}  // namespace bcsv_test
