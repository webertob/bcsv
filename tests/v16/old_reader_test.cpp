/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file old_reader_test.cpp  What the released readers say about files of today. */

#include "support/corruption.hpp"
#include "support/old_reader.hpp"

#include <bcsv/bcsv.h>

#include <utility>

namespace {

namespace fs = std::filesystem;
using namespace bcsv_test::corrupt;

constexpr size_t MINOR_VERSION_OFFSET = 13;

fs::path goldenFile() {
    return fs::path(BCSV_GOLDEN_DATA_DIR) / "1.5.26" / "core_delta_batch.bcsv";
}

TEST(OldReader, ReadsAFileOfItsOwnVersion) {
    SKIP_WITHOUT_OLD_READER();
    const auto old = bcsv_test::readWithOldReader("1.5.26", goldenFile());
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
    const auto old = bcsv_test::readWithOldReader("1.5.26", patched);
    EXPECT_FALSE(old.opened);
    EXPECT_EQ(old.open_message, expected);
    EXPECT_EQ(old.rows, 0u);
    EXPECT_FALSE(old.direct_opened);
    EXPECT_EQ(old.direct_message, expected);
}

// K1 and K2 of docs/design/1.6.0/ARCHITECTURE.md: no released reader opens a file of today.
TEST(OldReader, RefusesFilesOfThisVersion) {
    SKIP_WITHOUT_OLD_READER();
    const bcsv_test::ScopedTempDir dir("old_reader_1_6");
    const fs::path file = dir.path() / "current.bcsv";
    struct Mode { size_t level; bcsv::FileFlags flags; };
    using F = bcsv::FileFlags;
    for (const Mode mode : {Mode{6, F::BATCH_COMPRESS}, Mode{0, F::NONE}, Mode{1, F::NO_FILE_INDEX}, Mode{0, F::STREAM_MODE}}) {
        SCOPED_TRACE(static_cast<unsigned>(mode.flags));
        bcsv::Layout layout({{"id", bcsv::ColumnType::INT64}});
        bcsv::Writer<bcsv::Layout> writer(layout);
        ASSERT_TRUE(writer.open(file, true, mode.level, 64, mode.flags)) << writer.getErrorMsg();
        writer.row().set<int64_t>(0, 42);
        writer.writeRow();
        writer.close();

        const std::pair<const char*, std::string> expected[] = {
            {"1.5.26", "Error: Failed to read file header: Invalid magic number in BCSV header"},
            {"1.5.27", "Error: Incompatible file version: 1.6 (Expected: 1.5 or earlier). The file was written by bcsv 1.6."},
        };
        for (const auto& [version, message] : expected) {
            const auto old = bcsv_test::readWithOldReader(version, file);
            EXPECT_FALSE(old.opened) << version;
            EXPECT_EQ(old.open_message.rfind(message, 0), 0u) << version << ": " << old.open_message;
            EXPECT_EQ(old.rows, 0u) << version;
            EXPECT_FALSE(old.direct_opened) << version;
            EXPECT_EQ(old.direct_message.rfind(message, 0), 0u) << version << ": " << old.direct_message;
        }
    }
}

TEST(OldReader, ReportsOtherMessagesUnchanged) {
    SKIP_WITHOUT_OLD_READER();
    const bcsv_test::ScopedTempDir dir("old_reader_cut");
    const fs::path cut = dir.path() / "cut.bcsv";
    writeFile(cut, truncate(readFile(goldenFile()), 10));

    const auto old = bcsv_test::readWithOldReader("1.5.26", cut);
    EXPECT_FALSE(old.opened);
    EXPECT_EQ(old.open_message,
              "Error: Failed to read file header: Failed to read BCSV header from stream");
}

}  // namespace
