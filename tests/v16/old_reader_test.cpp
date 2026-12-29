/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file old_reader_test.cpp  Tests the harness for the released 1.5.26 reader. */

#include "support/corruption.hpp"
#include "support/old_reader.hpp"

namespace {

namespace fs = std::filesystem;
using namespace bcsv_test::corrupt;

constexpr size_t MINOR_VERSION_OFFSET = 13;

fs::path goldenFile() {
    return fs::path(BCSV_GOLDEN_DATA_DIR) / "1.5.26" / "core_delta_batch.bcsv";
}

TEST(OldReader, ReadsAFileOfItsOwnVersion) {
    SKIP_WITHOUT_OLD_READER();
    const auto old = bcsv_test::readWithOldReader(goldenFile());
    EXPECT_TRUE(old.opened) << old.open_message;
    EXPECT_EQ(old.rows, 48u);
    EXPECT_EQ(old.read_message, "");
    EXPECT_TRUE(old.direct_opened) << old.direct_message;
}

TEST(OldReader, RejectsAHigherMinorVersionWithItsMessage) {
    SKIP_WITHOUT_OLD_READER();
    const Bytes good = readFile(goldenFile());
    ASSERT_EQ(loadLE(good, MINOR_VERSION_OFFSET, 1), 5u);
    const bcsv_test::ScopedTempDir dir("old_reader_minor");
    const fs::path patched = dir.path() / "minor6.bcsv";
    writeFile(patched, storeLE(good, MINOR_VERSION_OFFSET, 1, 6));

    const std::string expected = "Error: Incompatible file version: 1.6 (Expected: 1.5 or earlier)";
    const auto old = bcsv_test::readWithOldReader(patched);
    EXPECT_FALSE(old.opened);
    EXPECT_EQ(old.open_message, expected);
    EXPECT_EQ(old.rows, 0u);
    EXPECT_FALSE(old.direct_opened);
    EXPECT_EQ(old.direct_message, expected);
}

TEST(OldReader, ReportsOtherMessagesUnchanged) {
    SKIP_WITHOUT_OLD_READER();
    const bcsv_test::ScopedTempDir dir("old_reader_cut");
    const fs::path cut = dir.path() / "cut.bcsv";
    writeFile(cut, truncate(readFile(goldenFile()), 10));

    const auto old = bcsv_test::readWithOldReader(cut);
    EXPECT_FALSE(old.opened);
    EXPECT_EQ(old.open_message,
              "Error: Failed to read file header: Failed to read BCSV header from stream");
}

}  // namespace
