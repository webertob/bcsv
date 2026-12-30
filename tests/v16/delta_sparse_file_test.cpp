/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/// @file delta_sparse_file_test.cpp
/// @brief Delta003 in files, with Writer and Reader.
///
/// Damaged rows, rejected rows, crashes and bcsvRepair are tested for all row codecs together:
/// failed_row_test.cpp, format_hardening_test.cpp, unclosed_file_test.cpp, repair_test.cpp.

#include "support/corruption.hpp"
#include "test_temp_utils.h"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;

constexpr size_t FLAGS_OFFSET = 16;

struct FileCodecCase { size_t level; FileFlags flags; };
const FileCodecCase FILE_CODECS[] = {
    {0, FileFlags::NONE}, {1, FileFlags::NONE}, {0, FileFlags::STREAM_MODE}, {1, FileFlags::STREAM_MODE},
#ifdef BCSV_HAS_BATCH_CODEC
    {1, FileFlags::BATCH_COMPRESS},
#endif
#ifdef BCSV_HAS_ZSTD
    {1, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
#endif
};

using StaticLayout = LayoutStatic<int64_t, std::string, double, bool, uint8_t, int16_t>;

template<typename LayoutT>
LayoutT makeLayout() {
    if constexpr (std::is_same_v<LayoutT, Layout>) {
        return Layout({"t", "mode", "x", "on", "gear", "idle"},
                      {ColumnType::INT64, ColumnType::STRING, ColumnType::DOUBLE,
                       ColumnType::BOOL, ColumnType::UINT8, ColumnType::INT16});
    } else {
        return LayoutT({"t", "mode", "x", "on", "gear", "idle"});
    }
}

/// Changes in every row, sometimes (and comes back: a dictionary entry), only late, or never.
struct Cells {
    explicit Cells(size_t i)
        : t(static_cast<int64_t>(i * i)), mode("mode " + std::to_string(i / 7 % 5)), x(i < 500 ? 1.5 : 0.25 * static_cast<double>(i)),
          on(i / 3 % 2 == 0), gear(static_cast<uint8_t>(i / 1000)) {}
    int64_t     t;
    std::string mode;
    double      x;
    bool        on;
    uint8_t     gear;
    int16_t     idle = -7;
};

template<typename WriterT>
void writeRow(WriterT& writer, size_t i) {
    const Cells cells(i);
    writer.row().set(0, cells.t);
    writer.row().set(1, cells.mode);
    writer.row().set(2, cells.x);
    writer.row().set(3, cells.on);
    writer.row().set(4, cells.gear);
    writer.row().set(5, cells.idle);
    writer.writeRow();
}

template<typename RowT>
bool isRow(const RowT& row, size_t i) {
    const Cells cells(i);
    return row.template get<int64_t>(0) == cells.t && row.template get<std::string>(1) == cells.mode &&
           row.template get<double>(2) == cells.x && row.template get<bool>(3) == cells.on &&
           row.template get<uint8_t>(4) == cells.gear && row.template get<int16_t>(5) == cells.idle;
}

/// Writes rows 0 to `rows` - 1 with a flush after every `rowsPerPacket` rows (0: none).
template<typename LayoutT>
void write(const fs::path& path, const FileCodecCase& codec, size_t rows, size_t rowsPerPacket = 0) {
    WriterDeltaSparse<LayoutT> writer(makeLayout<LayoutT>());
    ASSERT_TRUE(writer.open(path, true, codec.level, 64, codec.flags)) << writer.getErrorMsg();
    for (size_t i = 0; i < rows; ++i) {
        writeRow(writer, i);
        if (rowsPerPacket != 0 && (i + 1) % rowsPerPacket == 0) writer.flush();
    }
    writer.close();
}

template<typename LayoutT>
void expectRows(const fs::path& path, size_t rows) {
    Reader<LayoutT> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    for (size_t i = 0; i < rows; ++i) {
        ASSERT_TRUE(reader.readNext()) << "row " << i << ": " << reader.getErrorMsg();
        ASSERT_TRUE(isRow(reader.row(), i)) << "row " << i;
    }
    EXPECT_FALSE(reader.readNext());
    EXPECT_EQ(reader.getErrorMsg(), "");
}

/// The file without its header, which holds the creation time.
Bytes afterHeader(const fs::path& path) {
    Reader<Layout> reader;
    EXPECT_TRUE(reader.open(path)) << reader.getErrorMsg();
    Bytes bytes = readFile(path);
    bytes.erase(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(reader.fileHeader().headerSize()));
    return bytes;
}

class DeltaSparseFileTest : public ::testing::Test {
protected:
    bcsv_test::ScopedTempDir dir_{"delta_sparse_file"};
    const fs::path           path_ = dir_.path() / "a.bcsv";
};

/// Both layouts write the same file, and each reads that of the other.
TEST_F(DeltaSparseFileTest, FlagsAndRowsWithEveryFileCodec) {
    constexpr size_t ROWS = 3000;
    const fs::path static_path = dir_.path() / "static.bcsv";
    for (const FileCodecCase& codec : FILE_CODECS) {
        SCOPED_TRACE("level " + std::to_string(codec.level) + ", flags " + std::to_string(static_cast<unsigned>(codec.flags)));
        write<Layout>(path_, codec, ROWS);
        write<StaticLayout>(static_path, codec, ROWS);

        EXPECT_EQ(loadLE(readFile(path_), FLAGS_OFFSET, 2), static_cast<unsigned>(codec.flags) | 0x0040u);
        EXPECT_EQ(afterHeader(path_), afterHeader(static_path));

        expectRows<Layout>(static_path, ROWS);
        expectRows<StaticLayout>(path_, ROWS);
    }
}

/// Every row starts a packet, so every row is a key row.
TEST_F(DeltaSparseFileTest, FlushAfterEveryRow) {
    constexpr size_t ROWS = 1200;
    for (const FileCodecCase& codec : FILE_CODECS) {
        SCOPED_TRACE("level " + std::to_string(codec.level) + ", flags " + std::to_string(static_cast<unsigned>(codec.flags)));
        write<Layout>(path_, codec, ROWS, 1);
        expectRows<Layout>(path_, ROWS);
    }
}

TEST_F(DeltaSparseFileTest, DirectAccessBackwardAndForward) {
    constexpr size_t ROWS = 1200;
    for (const FileCodecCase& codec : FILE_CODECS) {
        if (detail::hasFlag(codec.flags, FileFlags::STREAM_MODE)) continue;   // no direct access
        SCOPED_TRACE("level " + std::to_string(codec.level) + ", flags " + std::to_string(static_cast<unsigned>(codec.flags)));
        write<Layout>(path_, codec, ROWS, 100);
        ReaderDirectAccess<Layout> reader;
        ASSERT_TRUE(reader.open(path_)) << reader.getErrorMsg();
        const auto check = [&](size_t i) {
            ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
            ASSERT_TRUE(isRow(reader.row(), i)) << "row " << i;
        };
        for (size_t i = ROWS; i-- > 0;) check(i);
        for (size_t i = 0; i < ROWS; i += 7) check(i);
        for (size_t i = 0; i < ROWS; ++i) check(i * 541 % ROWS);   // to and fro between and in the packets
    }
}

/// A stream never resets the codec: what became active stays active.
TEST_F(DeltaSparseFileTest, LongStream) {
    constexpr size_t ROWS = 100'000;
    write<Layout>(path_, {0, FileFlags::STREAM_MODE}, ROWS);
    expectRows<Layout>(path_, ROWS);
}

}  // namespace
