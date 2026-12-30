/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file old_reader_test.cpp  What released readers and the released bcsvRepair do with files. */

#include "compat/row_text.hpp"
#include "support/corruption.hpp"
#include "support/old_reader.hpp"

#include <utility>

namespace {

namespace fs = std::filesystem;
using namespace bcsv_test::corrupt;

constexpr size_t MINOR_VERSION_OFFSET = 13;

fs::path goldenFile(const char* version = "1.5.26", const char* name = "core_delta_batch.bcsv") {
    return fs::path(BCSV_GOLDEN_DATA_DIR) / version / name;
}

std::string readValues(const fs::path& file) {
    std::string values;
    bcsv::Reader<bcsv::Layout> reader;
    EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
    while (reader.readNext()) values += bcsv_test::rowText(reader.row());
    return values;
}

TEST(OldReader, ReadsAFileOfItsOwnVersion) {
    SKIP_WITHOUT_OLD_READER();
    const auto old = bcsv_test::readWithOldReader("1.5.26", goldenFile());
    EXPECT_TRUE(old.opened) << old.open_message;
    EXPECT_EQ(old.rows, 48u);
    EXPECT_EQ(old.read_message, "");
    EXPECT_TRUE(old.direct_opened) << old.direct_message;
}

TEST(OldReader, ReportsEveryValue) {
    SKIP_WITHOUT_OLD_READER();
    const std::string today = readValues(goldenFile("1.5.0"));
    for (const char* version : {"1.5.0", "1.5.26", "1.5.27"}) {
        const auto old = bcsv_test::readWithOldReader(version, goldenFile("1.5.0"));
        EXPECT_EQ(old.rows, 48u) << version;
        EXPECT_TRUE(old.values == today) << version;
    }

    // One changed cell. In a raw stream file it is one byte and the checksum of its row.
    const Bytes good = readFile(goldenFile("1.5.26", "double1_flat_stream.bcsv"));
    const size_t row = bcsv::FileHeader::FIXED_HEADER_SIZE + 1 + 2 + std::string("value").size() + 1;
    Bytes bad = flipBit(good, row, 0);
    bad = storeLE(bad, row + 8, 4, bcsv::Checksum::compute32(&bad[row], 8));
    const bcsv_test::ScopedTempDir dir("old_reader_cell");
    writeFile(dir.path() / "good.bcsv", good);
    writeFile(dir.path() / "bad.bcsv", bad);
    const auto before = bcsv_test::readWithOldReader("1.5.26", dir.path() / "good.bcsv");
    const auto after  = bcsv_test::readWithOldReader("1.5.26", dir.path() / "bad.bcsv");
    EXPECT_EQ(after.rows, before.rows);
    EXPECT_EQ(after.read_message, "");
    EXPECT_NE(after.values, before.values);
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
    using F = bcsv::FileFlags;
    struct Mode { size_t level; F flags; size_t columns = 1; bool metadata = false; bcsv::ColumnType type = bcsv::ColumnType::INT64; };
    const Mode modes[] = {{6, F::BATCH_COMPRESS}, {0, F::NONE}, {1, F::NO_FILE_INDEX}, {0, F::STREAM_MODE},
                          {1, F::NONE, 50}, {1, F::BATCH_COMPRESS, 1, true}, {0, F::NONE, 50, true},
                          {6, F::BATCH_COMPRESS, 1, false, bcsv::ColumnType::FLOAT16},
                          {0, F::NONE, 1, false, bcsv::ColumnType::FLOAT8_E4M3},
                          {0, F::STREAM_MODE, 1, false, bcsv::ColumnType::FLOAT8_E5M2}};
    for (const Mode& mode : modes) {
        SCOPED_TRACE(&mode - modes);
        bcsv::Layout layout;
        for (size_t i = 0; i < mode.columns; ++i) layout.addColumn({"column_" + std::to_string(i), mode.type});
        bcsv::Writer<bcsv::Layout> writer(layout);
        if (mode.metadata) {
            bcsv::Metadata metadata;
            metadata.setColumn(0, "unit", "m/s");
            writer.setMetadata(metadata);
        }
        ASSERT_TRUE(writer.open(file, true, mode.level, 64, mode.flags)) << writer.getErrorMsg();
        EXPECT_EQ(bcsv::detail::hasFlag(writer.fileFlags(), F::SCHEMA_SECTION), mode.columns > 1);
        EXPECT_EQ(bcsv::detail::hasFlag(writer.fileFlags(), F::HEADER_METADATA), mode.metadata);
        bcsv::visitColumnType(mode.type, [&]<typename T>() {
            if constexpr (!std::is_same_v<T, std::string>) writer.row().set(0, static_cast<T>(42));
        });
        writer.writeRow();
        writer.close();

        const std::pair<const char*, std::string> expected[] = {
            {"1.5.0",  "Failed to read file header"},   // up to 1.5.13 without a reason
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
            EXPECT_EQ(old.static_message.rfind(message, 0), 0u) << version << ": " << old.static_message;
        }

        // The released bcsvRepair refuses the file too, whether or not there is something to repair.
        const Bytes closed = readFile(file);
        for (const Bytes& content : {closed, truncate(closed, closed.size() - 1)}) {
            for (const char* version : {"1.5.25", "1.5.27"}) {
                writeFile(file, content);
                EXPECT_NE(bcsv_test::repairWithOldTool(version, file), 0) << version;
                EXPECT_TRUE(readFile(file) == content) << version;
            }
        }
    }
}

// Without this the test above would pass for a tool that never repairs anything.
TEST(OldReader, ReleasedRepairWorks) {
    SKIP_WITHOUT_OLD_READER();
    const bcsv_test::ScopedTempDir dir("old_repair");
    const fs::path file = dir.path() / "crashed.bcsv";
    for (const char* version : {"1.5.25", "1.5.27"}) {
        const Bytes crashed = readFile(goldenFile("1.5.26", "crash_delta_batch.bcsv"));
        writeFile(file, crashed);
        EXPECT_EQ(bcsv_test::repairWithOldTool(version, file), 0) << version;
        EXPECT_FALSE(readFile(file) == crashed) << version;
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        EXPECT_TRUE(reader.open(file)) << version << ": " << reader.getErrorMsg();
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
