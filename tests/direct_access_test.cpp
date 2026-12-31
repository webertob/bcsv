/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

/**
 * @file direct_access_test.cpp
 * @brief Comprehensive tests for ReaderDirectAccess::read(size_t index).
 *
 * Tests cover:
 *   - Point access (single row lookups)
 *   - Head pattern (first N rows)
 *   - Tail pattern (last N rows)
 *   - Forward slice (range within file)
 *   - Backward slice (reverse iteration)
 *   - Cross-packet boundary access
 *   - Single-row file edge case
 *   - Out-of-range index
 *   - Piecewise sequential (consecutive reads)
 *   - Jump pattern (alternating packets)
 *   - Both compressed (LZ4) and uncompressed codecs
 *   - ZoH-enabled files
 *   - Static layout direct access
 */

#include <gtest/gtest.h>
#include <bcsv/bcsv.h>
#include "test_temp_utils.h"
#include "test_packet_corruption.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#ifndef _WIN32
#  include <sys/resource.h>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

// ============================================================================
// Test fixture
// ============================================================================

class DirectAccessTest : public ::testing::Test {
protected:
    std::unique_ptr<bcsv_test::ScopedTempDir> temp_dir_;
    std::string test_dir_;

    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        temp_dir_ = std::make_unique<bcsv_test::ScopedTempDir>(
            std::string(info->test_suite_name()) + "_" + info->name());
        test_dir_ = temp_dir_->string();
    }

    void TearDown() override {
        temp_dir_.reset();
    }

    std::string testFile(const std::string& name) {
        return (fs::path(test_dir_) / name).string();
    }

    // ── Simple numeric layout ───────────────────────────────────────────
    // 6 columns: time(double), x(float), y(float), id(int32), flag(bool), label(string)
    // ~30 bytes/row → with 64 KB packets, ~2000 rows/packet

    bcsv::Layout createLayout() {
        bcsv::Layout layout;
        layout.addColumn({"time",  bcsv::ColumnType::DOUBLE});
        layout.addColumn({"x",     bcsv::ColumnType::FLOAT});
        layout.addColumn({"y",     bcsv::ColumnType::FLOAT});
        layout.addColumn({"id",    bcsv::ColumnType::INT32});
        layout.addColumn({"flag",  bcsv::ColumnType::BOOL});
        layout.addColumn({"label", bcsv::ColumnType::STRING});
        return layout;
    }

    void populateRow(bcsv::Writer<bcsv::Layout>& writer, size_t i) {
        writer.row().set<double>(0, static_cast<double>(i) * 0.001);   // time
        writer.row().set<float>(1, static_cast<float>(i) * 1.5f);       // x
        writer.row().set<float>(2, static_cast<float>(i) * -0.7f);      // y
        writer.row().set<int32_t>(3, static_cast<int32_t>(i));           // id
        writer.row().set(4, (i % 3 == 0));                               // flag
        writer.row().set(5, std::string("row_") + std::to_string(i));    // label
    }

    void validateRow(const bcsv::Row& row, size_t i) {
        EXPECT_DOUBLE_EQ(row.get<double>(0), static_cast<double>(i) * 0.001) << "row " << i;
        EXPECT_FLOAT_EQ(row.get<float>(1), static_cast<float>(i) * 1.5f) << "row " << i;
        EXPECT_FLOAT_EQ(row.get<float>(2), static_cast<float>(i) * -0.7f) << "row " << i;
        EXPECT_EQ(row.get<int32_t>(3), static_cast<int32_t>(i)) << "row " << i;
        EXPECT_EQ(row.get<bool>(4), (i % 3 == 0)) << "row " << i;
        EXPECT_EQ(row.get<std::string>(5), std::string("row_") + std::to_string(i)) << "row " << i;
    }

    /// Write a test file with N rows.
    /// @param blockSizeKB  Packet size in KB (small = more packets = better test coverage)
    /// @param compression  0 = uncompressed, 1-9 = LZ4
    /// @param flags        Additional file flags (e.g., ZERO_ORDER_HOLD)
    void writeTestFile(const std::string& path, size_t nRows,
                       size_t blockSizeKB = 64, size_t compression = 1,
                       bcsv::FileFlags flags = bcsv::FileFlags::NONE) {
        auto layout = createLayout();
        bcsv::Writer<bcsv::Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true, compression, blockSizeKB, flags))
            << "Failed to open writer: " << writer.getErrorMsg();

        for (size_t i = 0; i < nRows; ++i) {
            populateRow(writer, i);
            writer.writeRow();
        }
        writer.close();
    }

    /// Write a test file using a specific row codec writer type.
    /// WriterType must be WriterFlat<Layout>, WriterZoH<Layout>, or WriterDelta<Layout>.
    template<typename WriterType>
    void writeTestFileWithCodec(const std::string& path, size_t nRows,
                                size_t blockSizeKB = 64, size_t compression = 1,
                                bcsv::FileFlags flags = bcsv::FileFlags::NONE) {
        auto layout = createLayout();
        WriterType writer(layout);
        ASSERT_TRUE(writer.open(path, true, compression, blockSizeKB, flags))
            << "Failed to open writer: " << writer.getErrorMsg();

        for (size_t i = 0; i < nRows; ++i) {
            writer.row().template set<double>(0, static_cast<double>(i) * 0.001);
            writer.row().template set<float>(1, static_cast<float>(i) * 1.5f);
            writer.row().template set<float>(2, static_cast<float>(i) * -0.7f);
            writer.row().template set<int32_t>(3, static_cast<int32_t>(i));
            writer.row().set(4, (i % 3 == 0));
            writer.row().set(5, std::string("row_") + std::to_string(i));
            writer.writeRow();
        }
        writer.close();
    }
};

// ============================================================================
// Basic point access
// ============================================================================

TEST_F(DirectAccessTest, PointAccess_FirstRow) {
    const size_t N = 100;
    auto path = testFile("point_first.bcsv");
    writeTestFile(path, N);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    ASSERT_TRUE(reader.read(0)) << reader.getErrorMsg();
    validateRow(reader.row(), 0);
    EXPECT_EQ(reader.rowPos(), 0u);
    reader.close();
}

TEST_F(DirectAccessTest, PointAccess_LastRow) {
    const size_t N = 100;
    auto path = testFile("point_last.bcsv");
    writeTestFile(path, N);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    ASSERT_TRUE(reader.read(N - 1)) << reader.getErrorMsg();
    validateRow(reader.row(), N - 1);
    reader.close();
}

TEST_F(DirectAccessTest, PointAccess_MiddleRow) {
    const size_t N = 1000;
    auto path = testFile("point_middle.bcsv");
    writeTestFile(path, N);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    ASSERT_TRUE(reader.read(500)) << reader.getErrorMsg();
    validateRow(reader.row(), 500);
    reader.close();
}

TEST_F(DirectAccessTest, PointAccess_OutOfRange) {
    const size_t N = 100;
    auto path = testFile("point_oor.bcsv");
    writeTestFile(path, N);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    EXPECT_FALSE(reader.read(N));       // Exactly at count → out of range
    EXPECT_FALSE(reader.read(N + 100)); // Way out of range
    reader.close();
}

TEST_F(DirectAccessTest, PointAccess_SingleRowFile) {
    auto path = testFile("point_single.bcsv");
    writeTestFile(path, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), 1u);

    ASSERT_TRUE(reader.read(0)) << reader.getErrorMsg();
    validateRow(reader.row(), 0);

    EXPECT_FALSE(reader.read(1));
    reader.close();
}

// ============================================================================
// Head pattern — first N rows
// ============================================================================

TEST_F(DirectAccessTest, HeadPattern) {
    const size_t TOTAL = 5000;
    const size_t HEAD = 50;
    auto path = testFile("head.bcsv");
    writeTestFile(path, TOTAL);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (size_t i = 0; i < HEAD; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Tail pattern — last N rows
// ============================================================================

TEST_F(DirectAccessTest, TailPattern) {
    const size_t TOTAL = 5000;
    const size_t TAIL = 50;
    auto path = testFile("tail.bcsv");
    writeTestFile(path, TOTAL);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (size_t i = TOTAL - TAIL; i < TOTAL; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Slice/range — a range within the file
// ============================================================================

TEST_F(DirectAccessTest, ForwardSlice) {
    const size_t TOTAL = 5000;
    auto path = testFile("slice_fwd.bcsv");
    writeTestFile(path, TOTAL);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Read rows 2000..2100
    for (size_t i = 2000; i <= 2100; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, BackwardSlice) {
    const size_t TOTAL = 5000;
    auto path = testFile("slice_bwd.bcsv");
    writeTestFile(path, TOTAL);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Read rows 2100..2000 in reverse
    for (size_t i = 2100; i >= 2000 && i <= 2100; --i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Cross-packet boundary
// ============================================================================

TEST_F(DirectAccessTest, CrossPacketBoundary) {
    // Force small packets: 64 KB → ~2000 rows/packet.
    // Write 10000 rows → ~5 packets.  Read around boundaries.
    const size_t TOTAL = 10000;
    auto path = testFile("cross_pkt.bcsv");
    writeTestFile(path, TOTAL, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), TOTAL);

    // Determine packet boundaries from the footer
    const auto& index = reader.fileFooter().packetIndex();
    ASSERT_GE(index.size(), 2u) << "Need at least 2 packets for boundary test";

    // Read last row of first packet and first row of second packet
    size_t lastRowPkt0 = static_cast<size_t>(index[1].first_row) - 1;
    size_t firstRowPkt1 = static_cast<size_t>(index[1].first_row);

    ASSERT_TRUE(reader.read(lastRowPkt0)) << reader.getErrorMsg();
    validateRow(reader.row(), lastRowPkt0);

    ASSERT_TRUE(reader.read(firstRowPkt1)) << reader.getErrorMsg();
    validateRow(reader.row(), firstRowPkt1);

    reader.close();
}

// ============================================================================
// Jump pattern — alternating between distant packets
// ============================================================================

TEST_F(DirectAccessTest, JumpPattern) {
    const size_t TOTAL = 10000;
    auto path = testFile("jump.bcsv");
    writeTestFile(path, TOTAL, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Alternate between near-start and near-end rows
    for (int iter = 0; iter < 10; ++iter) {
        size_t near_start = static_cast<size_t>(iter * 10);
        size_t near_end = TOTAL - 1 - static_cast<size_t>(iter * 10);

        ASSERT_TRUE(reader.read(near_start)) << "iter=" << iter << " start: " << reader.getErrorMsg();
        validateRow(reader.row(), near_start);

        ASSERT_TRUE(reader.read(near_end)) << "iter=" << iter << " end: " << reader.getErrorMsg();
        validateRow(reader.row(), near_end);
    }
    reader.close();
}

// ============================================================================
// Full sequential validation via read() — compare against readNext()
// ============================================================================

TEST_F(DirectAccessTest, FullSequentialMatchesReadNext) {
    const size_t TOTAL = 500;
    auto path = testFile("seq_match.bcsv");
    writeTestFile(path, TOTAL, 64, 1);

    // Read all rows sequentially with readNext()
    std::vector<double> times_sequential(TOTAL);
    {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        size_t i = 0;
        while (reader.readNext()) {
            times_sequential[i] = reader.row().get<double>(0);
            i++;
        }
        ASSERT_EQ(i, TOTAL);
        reader.close();
    }

    // Read all rows via read(i) and compare
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        for (size_t i = 0; i < TOTAL; ++i) {
            ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
            EXPECT_DOUBLE_EQ(reader.row().get<double>(0), times_sequential[i])
                << "Mismatch at row " << i;
        }
        reader.close();
    }
}

// ============================================================================
// Uncompressed codec path
// ============================================================================

TEST_F(DirectAccessTest, UncompressedPointAccess) {
    const size_t N = 1000;
    auto path = testFile("uncompressed.bcsv");
    writeTestFile(path, N, 64, 0);  // compressionLevel=0

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    // Point access
    ASSERT_TRUE(reader.read(0)) << reader.getErrorMsg();
    validateRow(reader.row(), 0);

    ASSERT_TRUE(reader.read(N / 2)) << reader.getErrorMsg();
    validateRow(reader.row(), N / 2);

    ASSERT_TRUE(reader.read(N - 1)) << reader.getErrorMsg();
    validateRow(reader.row(), N - 1);

    reader.close();
}

TEST_F(DirectAccessTest, UncompressedForwardSlice) {
    const size_t N = 5000;
    auto path = testFile("uncompr_slice.bcsv");
    writeTestFile(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (size_t i = 2000; i <= 2100; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, UncompressedBackwardSlice) {
    const size_t N = 5000;
    auto path = testFile("uncompr_bwd.bcsv");
    writeTestFile(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Backward read forces cursor re-open within same packet
    for (size_t i = 500; i >= 400 && i <= 500; --i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, UncompressedCrossPacket) {
    const size_t TOTAL = 10000;
    auto path = testFile("uncompr_cross.bcsv");
    writeTestFile(path, TOTAL, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    ASSERT_GE(index.size(), 2u);

    size_t lastRowPkt0 = static_cast<size_t>(index[1].first_row) - 1;
    size_t firstRowPkt1 = static_cast<size_t>(index[1].first_row);

    ASSERT_TRUE(reader.read(lastRowPkt0)) << reader.getErrorMsg();
    validateRow(reader.row(), lastRowPkt0);

    ASSERT_TRUE(reader.read(firstRowPkt1)) << reader.getErrorMsg();
    validateRow(reader.row(), firstRowPkt1);

    reader.close();
}

TEST_F(DirectAccessTest, UncompressedFullSequential) {
    const size_t N = 500;
    auto path = testFile("uncompr_full.bcsv");
    writeTestFile(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path));

    for (size_t i = 0; i < N; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i;
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Multi-packet stress — many packets, verify every row
// ============================================================================

TEST_F(DirectAccessTest, MultiPacket_EveryRow_Compressed) {
    const size_t TOTAL = 10000;
    auto path = testFile("multi_pkt_compr.bcsv");
    writeTestFile(path, TOTAL, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), TOTAL);
    EXPECT_GE(reader.fileFooter().packetIndex().size(), 3u)
        << "Expected multiple packets for comprehensive boundary testing";

    for (size_t i = 0; i < TOTAL; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, MultiPacket_EveryRow_Uncompressed) {
    const size_t TOTAL = 10000;
    auto path = testFile("multi_pkt_uncompr.bcsv");
    writeTestFile(path, TOTAL, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (size_t i = 0; i < TOTAL; ++i) {
        ASSERT_TRUE(reader.read(i)) << "Failed at row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// readNext() still works after open() on ReaderDirectAccess
// ============================================================================

TEST_F(DirectAccessTest, ReadNextStillWorks) {
    const size_t N = 100;
    auto path = testFile("readnext.bcsv");
    writeTestFile(path, N);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // readNext() should still iterate sequentially
    size_t count = 0;
    while (reader.readNext()) {
        validateRow(reader.row(), count);
        count++;
    }
    EXPECT_EQ(count, N);
    reader.close();
}

// ============================================================================
// Interleaved read() and readNext() — stress cache invalidation
// ============================================================================

TEST_F(DirectAccessTest, MixedReadAndReadNext) {
    const size_t N = 500;
    auto path = testFile("mixed.bcsv");
    writeTestFile(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Read first 10 rows via readNext
    for (size_t i = 0; i < 10; ++i) {
        ASSERT_TRUE(reader.readNext());
        validateRow(reader.row(), i);
    }

    // Jump to row 250 via read()
    ASSERT_TRUE(reader.read(250)) << reader.getErrorMsg();
    validateRow(reader.row(), 250);

    reader.close();
}

// ============================================================================
// Static layout direct access
// ============================================================================

using StaticLayout = bcsv::LayoutStatic<double, float, float, int32_t, bool, std::string>;

TEST_F(DirectAccessTest, StaticLayout_PointAccess) {
    const size_t N = 200;
    auto path = testFile("static.bcsv");

    // Write with static layout
    {
        StaticLayout layout({"time", "x", "y", "id", "flag", "label"});
        bcsv::Writer<StaticLayout> writer(layout);
        ASSERT_TRUE(writer.open(path, true));
        for (size_t i = 0; i < N; ++i) {
            writer.row().template set<0>(static_cast<double>(i) * 0.001);
            writer.row().template set<1>(static_cast<float>(i) * 1.5f);
            writer.row().template set<2>(static_cast<float>(i) * -0.7f);
            writer.row().template set<3>(static_cast<int32_t>(i));
            writer.row().template set<4>(i % 3 == 0);
            writer.row().template set<5>(std::string("row_") + std::to_string(i));
            writer.writeRow();
        }
        writer.close();
    }

    // Read with direct access
    bcsv::ReaderDirectAccess<StaticLayout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    ASSERT_TRUE(reader.read(0)) << reader.getErrorMsg();
    EXPECT_DOUBLE_EQ(reader.row().template get<0>(), 0.0);

    ASSERT_TRUE(reader.read(N / 2)) << reader.getErrorMsg();
    EXPECT_DOUBLE_EQ(reader.row().template get<0>(), static_cast<double>(N / 2) * 0.001);

    ASSERT_TRUE(reader.read(N - 1)) << reader.getErrorMsg();

    reader.close();
}

// ============================================================================
// Deterministic packet locality — corrupt one packet's checksum
// ============================================================================
//
// Head, tail and slice access are verified without wall-clock comparisons:
// damage the 8-byte payload checksum of one packet (its header and rows stay
// intact) and prove that direct access reads every other packet and fails
// only in the damaged one. Timing lives in benchmark/src/bench_direct_access.cpp.

namespace {

enum class LocalityFileCodec { Packet, PacketLz4, Batch };
enum class LocalityRowCodec { Flat, Delta };

struct LocalityCodec {
    LocalityFileCodec file;
    LocalityRowCodec row;
};

std::vector<LocalityCodec> localityCodecs() {
    std::vector<LocalityCodec> cases;
#ifdef BCSV_HAS_BATCH_CODEC
    const std::vector<LocalityFileCodec> fileCodecs = {
        LocalityFileCodec::Packet, LocalityFileCodec::PacketLz4, LocalityFileCodec::Batch};
#else
    const std::vector<LocalityFileCodec> fileCodecs = {
        LocalityFileCodec::Packet, LocalityFileCodec::PacketLz4};
#endif
    for (const auto file : fileCodecs) {
        for (const auto row : {LocalityRowCodec::Flat, LocalityRowCodec::Delta}) {
            cases.push_back({file, row});
        }
    }
    return cases;
}

std::string localityCodecName(const ::testing::TestParamInfo<LocalityCodec>& info) {
    std::string name;
    switch (info.param.file) {
        case LocalityFileCodec::Packet:    name = "Packet"; break;
        case LocalityFileCodec::PacketLz4: name = "PacketLz4"; break;
        case LocalityFileCodec::Batch:     name = "Batch"; break;
    }
    name += info.param.row == LocalityRowCodec::Flat ? "_Flat" : "_Delta";
    return name;
}

// First packet whose rows all lie outside [margin, total - margin): the packet
// that a head or tail read must never load.
size_t pickInteriorPacket(const bcsv::PacketIndex& index, size_t total, size_t margin) {
    for (size_t p = 1; p + 1 < index.size(); ++p) {
        const uint64_t start = index[p].first_row;
        const uint64_t end = index[p + 1].first_row;
        if (start >= margin && end <= total - margin && end > start) return p;
    }
    return index.size();
}

} // namespace

class DirectAccessLocalityTest : public DirectAccessTest,
                                 public ::testing::WithParamInterface<LocalityCodec> {
protected:
    static constexpr size_t TOTAL = 20000;
    static constexpr size_t MARGIN = 100;   // head rows; also tail rows

    void writeLocalityFile(const std::string& path) {
        const LocalityCodec codec = GetParam();
        const size_t compression = (codec.file == LocalityFileCodec::Packet) ? 0 : 1;
        const bcsv::FileFlags flags = (codec.file == LocalityFileCodec::Batch)
            ? bcsv::FileFlags::BATCH_COMPRESS : bcsv::FileFlags::NONE;
        if (codec.row == LocalityRowCodec::Flat) {
            writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, TOTAL, 64, compression, flags);
        } else {
            writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, TOTAL, 64, compression, flags);
        }
    }
};

TEST_P(DirectAccessLocalityTest, IntactControlAllRowsValidate) {
    const auto path = testFile("locality_intact.bcsv");
    writeLocalityFile(path);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    ASSERT_EQ(reader.rowCount(), TOTAL);
    ASSERT_GE(reader.fileFooter().packetIndex().size(), 3u)
        << "expected several packets at 64 KB per packet";

    for (size_t i = 0; i < TOTAL; ++i) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();

    // Sequential control: the intact file reads to the end without an error.
    bcsv::Reader<bcsv::Layout> sequential;
    ASSERT_TRUE(sequential.open(path)) << sequential.getErrorMsg();
    size_t seen = 0;
    while (sequential.readNext()) ++seen;
    EXPECT_EQ(seen, TOTAL);
    EXPECT_TRUE(sequential.getErrorMsg().empty()) << sequential.getErrorMsg();
    sequential.close();
}

TEST_P(DirectAccessLocalityTest, CorruptMiddlePacketFailsOnlyThere) {
    const auto path = testFile("locality_middle.bcsv");
    writeLocalityFile(path);

    bcsv::FileFooter footer;
    size_t packetIdx = SIZE_MAX;
    size_t midRow = 0;
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        const auto& index = reader.fileFooter().packetIndex();
        ASSERT_GE(index.size(), 3u);
        packetIdx = pickInteriorPacket(index, TOTAL, MARGIN);
        ASSERT_LT(packetIdx, index.size())
            << "no interior packet in a " << index.size() << "-packet file";
        const size_t first = static_cast<size_t>(index[packetIdx].first_row);
        const size_t next = static_cast<size_t>(index[packetIdx + 1].first_row);
        midRow = first + (next - first) / 2;
        footer = reader.fileFooter();
        reader.close();
    }
    ASSERT_NO_THROW(bcsv_test::corruptPacketChecksumLastByte(path, footer, packetIdx));

    // The footer is intact, so the file opens; the first packet is clean.
    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), TOTAL);

    // Head and tail lie in other packets: they read and validate.
    for (size_t i = 0; i < MARGIN; ++i) {
        ASSERT_TRUE(reader.read(i)) << "head row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    for (size_t i = TOTAL - MARGIN; i < TOTAL; ++i) {
        ASSERT_TRUE(reader.read(i)) << "tail row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }

    // Direct access verifies the checksum before caching: reads fail here.
    EXPECT_FALSE(reader.read(midRow)) << "row " << midRow << " of damaged packet " << packetIdx;
    EXPECT_FALSE(reader.getErrorMsg().empty());
    EXPECT_FALSE(reader.read(static_cast<size_t>(footer.packetIndex()[packetIdx].first_row)))
        << "first row of damaged packet " << packetIdx;
    EXPECT_FALSE(reader.getErrorMsg().empty());
    reader.close();

    // Sequential streaming throws. Row-framed packet codecs deliver the rows of
    // the damaged packet before the checksum is read at its terminator; the
    // batch codec checks the whole packet before serving any of its rows.
    const size_t expectedDelivered =
        (GetParam().file == LocalityFileCodec::Batch)
            ? static_cast<size_t>(footer.packetIndex()[packetIdx].first_row)
            : static_cast<size_t>(footer.packetIndex()[packetIdx + 1].first_row);
    bcsv::Reader<bcsv::Layout> sequential;
    ASSERT_TRUE(sequential.open(path)) << sequential.getErrorMsg();
    size_t delivered = 0;
    bool threw = false;
    std::string error;
    try {
        while (sequential.readNext()) {
            validateRow(sequential.row(), delivered);
            ++delivered;
        }
    } catch (const std::exception& ex) {
        threw = true;
        error = ex.what();
    }
    EXPECT_TRUE(threw) << "sequential read must throw at damaged packet " << packetIdx;
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(delivered, expectedDelivered) << "rows delivered before damaged packet " << packetIdx;
    sequential.close();
}

TEST_P(DirectAccessLocalityTest, CorruptNextPacketKeepsEarlierPacketReadable) {
    const auto path = testFile("locality_next.bcsv");
    writeLocalityFile(path);

    // Corrupt the last packet, whose checksum ends at footerStart - 1.
    bcsv::FileFooter footer;
    size_t lastIdx = 0;
    size_t prevFirst = 0;
    size_t prevLast = 0;
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        const auto& index = reader.fileFooter().packetIndex();
        ASSERT_GE(index.size(), 3u);
        lastIdx = index.size() - 1;
        prevFirst = static_cast<size_t>(index[lastIdx - 1].first_row);
        prevLast = static_cast<size_t>(index[lastIdx].first_row) - 1;
        ASSERT_LE(prevFirst, prevLast);
        footer = reader.fileFooter();
        reader.close();
    }
    ASSERT_NO_THROW(bcsv_test::corruptPacketChecksumLastByte(path, footer, lastIdx));

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.read(prevFirst)) << reader.getErrorMsg();
    validateRow(reader.row(), prevFirst);
    ASSERT_TRUE(reader.read(prevLast)) << reader.getErrorMsg();
    validateRow(reader.row(), prevLast);
    // finishPacketRead() stops at the packet's own checksum: the damaged next
    // packet is never touched by reads of the previous packet.
    EXPECT_FALSE(reader.read(TOTAL - 1));
    EXPECT_FALSE(reader.getErrorMsg().empty());
    reader.close();
}

INSTANTIATE_TEST_SUITE_P(LocalityCodecs, DirectAccessLocalityTest,
                         ::testing::ValuesIn(localityCodecs()), localityCodecName);

// ============================================================================
// Row Codec Matrix — test all row codecs (flat, zoh, delta) with various file
// codecs (packet, packet_lz4, packet_lz4_batch).
//
// These tests validate the LIB-1 and LIB-2 fixes:
//   LIB-1: stateful codecs (zoh/delta) now decode sequentially from packet
//          start via the watermark mechanism.
//   LIB-2: packet_lz4_batch now implements seekToPacket().
// ============================================================================

// --- Flat row-codec (stateless) + all packet file-codecs ---

TEST_F(DirectAccessTest, CodecMatrix_Flat_Packet) {
    const size_t N = 10000;
    auto path = testFile("flat_packet.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);
    EXPECT_GE(reader.fileFooter().packetIndex().size(), 3u);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_Flat_PacketLZ4) {
    const size_t N = 10000;
    auto path = testFile("flat_pktlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_Flat_PacketLZ4Batch) {
    SKIP_WITHOUT_BATCH_CODEC();
    const size_t N = 10000;
    auto path = testFile("flat_batchlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(
        path, N, 64, 1, bcsv::FileFlags::BATCH_COMPRESS);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// --- ZoH row-codec (stateful) + all packet file-codecs ---

TEST_F(DirectAccessTest, CodecMatrix_ZoH_Packet) {
    const size_t N = 10000;
    auto path = testFile("zoh_packet.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_ZoH_PacketLZ4) {
    const size_t N = 10000;
    auto path = testFile("zoh_pktlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_ZoH_PacketLZ4Batch) {
    SKIP_WITHOUT_BATCH_CODEC();
    const size_t N = 10000;
    auto path = testFile("zoh_batchlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(
        path, N, 64, 1, bcsv::FileFlags::BATCH_COMPRESS);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// --- Delta row-codec (highly stateful) + all packet file-codecs ---

TEST_F(DirectAccessTest, CodecMatrix_Delta_Packet) {
    const size_t N = 10000;
    auto path = testFile("delta_packet.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 0);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_Delta_PacketLZ4) {
    const size_t N = 10000;
    auto path = testFile("delta_pktlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CodecMatrix_Delta_PacketLZ4Batch) {
    SKIP_WITHOUT_BATCH_CODEC();
    const size_t N = 10000;
    auto path = testFile("delta_batchlz4.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(
        path, N, 64, 1, bcsv::FileFlags::BATCH_COMPRESS);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; i += 100) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Default codec combination — delta + packet_lz4_batch (the most common combo)
// Full sequential verification: read(i) must match readNext() for every row.
// ============================================================================

TEST_F(DirectAccessTest, DefaultCodec_FullSequentialParity) {
    SKIP_WITHOUT_BATCH_CODEC();
    const size_t N = 5000;
    auto path = testFile("default_seq_parity.bcsv");
    // WriterDelta + BATCH_COMPRESS = default codec combo
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(
        path, N, 64, 1, bcsv::FileFlags::BATCH_COMPRESS);

    // Read all rows sequentially via readNext()
    std::vector<double> seq_times(N);
    std::vector<int32_t> seq_ids(N);
    std::vector<std::string> seq_labels(N);
    {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        size_t cnt = 0;
        while (reader.readNext()) {
            seq_times[cnt]  = reader.row().get<double>(0);
            seq_ids[cnt]    = reader.row().get<int32_t>(3);
            seq_labels[cnt] = reader.row().get<std::string>(5);
            cnt++;
        }
        ASSERT_EQ(cnt, N);
        reader.close();
    }

    // Read all rows via read(i) and compare
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        for (size_t i = 0; i < N; ++i) {
            ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
            EXPECT_DOUBLE_EQ(reader.row().get<double>(0), seq_times[i]) << "time mismatch at row " << i;
            EXPECT_EQ(reader.row().get<int32_t>(3), seq_ids[i]) << "id mismatch at row " << i;
            EXPECT_EQ(reader.row().get<std::string>(5), seq_labels[i]) << "label mismatch at row " << i;
        }
        reader.close();
    }
}

// ============================================================================
// Central 1/3 slice — read rows [N/3 .. 2N/3), skipping first/last thirds.
// Tests the primary use case: skipping artifacts at start/end of measurement.
// ============================================================================

TEST_F(DirectAccessTest, CentralThird_Flat) {
    const size_t N = 10000;
    auto path = testFile("c3_flat.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    size_t start = N / 3, end = 2 * N / 3;
    for (size_t i = start; i < end; ++i) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CentralThird_ZoH) {
    const size_t N = 10000;
    auto path = testFile("c3_zoh.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    size_t start = N / 3, end = 2 * N / 3;
    for (size_t i = start; i < end; ++i) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

TEST_F(DirectAccessTest, CentralThird_Delta) {
    const size_t N = 10000;
    auto path = testFile("c3_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    size_t start = N / 3, end = 2 * N / 3;
    for (size_t i = start; i < end; ++i) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// ============================================================================
// Random access — 10000 rows (5 packets), 1000 random indices.
// Tests worst-case access pattern for stateful codecs.
// ============================================================================

TEST_F(DirectAccessTest, Random_Flat) {
    const size_t N = 10000;
    auto path = testFile("random_flat.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, N, 64, 1);

    std::mt19937 rng(42);
    std::uniform_int_distribution<size_t> dist(0, N - 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (int j = 0; j < 1000; ++j) {
        size_t idx = dist(rng);
        ASSERT_TRUE(reader.read(idx)) << "j=" << j << " idx=" << idx << ": " << reader.getErrorMsg();
        validateRow(reader.row(), idx);
    }
    reader.close();
}

TEST_F(DirectAccessTest, Random_ZoH) {
    const size_t N = 10000;
    auto path = testFile("random_zoh.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    std::mt19937 rng(42);
    std::uniform_int_distribution<size_t> dist(0, N - 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (int j = 0; j < 1000; ++j) {
        size_t idx = dist(rng);
        ASSERT_TRUE(reader.read(idx)) << "j=" << j << " idx=" << idx << ": " << reader.getErrorMsg();
        validateRow(reader.row(), idx);
    }
    reader.close();
}

TEST_F(DirectAccessTest, Random_Delta) {
    const size_t N = 10000;
    auto path = testFile("random_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    std::mt19937 rng(42);
    std::uniform_int_distribution<size_t> dist(0, N - 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (int j = 0; j < 1000; ++j) {
        size_t idx = dist(rng);
        ASSERT_TRUE(reader.read(idx)) << "j=" << j << " idx=" << idx << ": " << reader.getErrorMsg();
        validateRow(reader.row(), idx);
    }
    reader.close();
}

// ============================================================================
// Intra-packet position tests — read the 5th and 16th row within each packet.
// Validates mid-packet decode for stateful codecs.
// ============================================================================

TEST_F(DirectAccessTest, IntraPacket_Row5_Flat) {
    const size_t N = 10000;
    auto path = testFile("intra5_flat.bcsv");
    writeTestFileWithCodec<bcsv::WriterFlat<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    for (size_t p = 0; p < index.size(); ++p) {
        size_t firstRow = static_cast<size_t>(index[p].first_row);
        size_t pktSize = (p + 1 < index.size())
            ? static_cast<size_t>(index[p + 1].first_row) - firstRow
            : reader.rowCount() - firstRow;

        if (pktSize > 5) {
            size_t target = firstRow + 4;  // 5th row (0-indexed)
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
        if (pktSize > 16) {
            size_t target = firstRow + 15;  // 16th row (0-indexed)
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
    }
    reader.close();
}

TEST_F(DirectAccessTest, IntraPacket_Row5_ZoH) {
    const size_t N = 10000;
    auto path = testFile("intra5_zoh.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    for (size_t p = 0; p < index.size(); ++p) {
        size_t firstRow = static_cast<size_t>(index[p].first_row);
        size_t pktSize = (p + 1 < index.size())
            ? static_cast<size_t>(index[p + 1].first_row) - firstRow
            : reader.rowCount() - firstRow;

        if (pktSize > 5) {
            size_t target = firstRow + 4;
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
        if (pktSize > 16) {
            size_t target = firstRow + 15;
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
    }
    reader.close();
}

TEST_F(DirectAccessTest, IntraPacket_Row5_Delta) {
    const size_t N = 10000;
    auto path = testFile("intra5_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    for (size_t p = 0; p < index.size(); ++p) {
        size_t firstRow = static_cast<size_t>(index[p].first_row);
        size_t pktSize = (p + 1 < index.size())
            ? static_cast<size_t>(index[p + 1].first_row) - firstRow
            : reader.rowCount() - firstRow;

        if (pktSize > 5) {
            size_t target = firstRow + 4;
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
        if (pktSize > 16) {
            size_t target = firstRow + 15;
            ASSERT_TRUE(reader.read(target)) << "pkt=" << p << " row=" << target << ": " << reader.getErrorMsg();
            validateRow(reader.row(), target);
        }
    }
    reader.close();
}

// ============================================================================
// Edge cases
// ============================================================================

// First row of every packet — should always work (codec reset at packet boundary)
TEST_F(DirectAccessTest, Edge_FirstRowOfEveryPacket_Delta) {
    const size_t N = 10000;
    auto path = testFile("edge_firstrow.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    for (size_t p = 0; p < index.size(); ++p) {
        size_t firstRow = static_cast<size_t>(index[p].first_row);
        ASSERT_TRUE(reader.read(firstRow)) << "pkt=" << p << ": " << reader.getErrorMsg();
        validateRow(reader.row(), firstRow);
    }
    reader.close();
}

// Last row of every packet
TEST_F(DirectAccessTest, Edge_LastRowOfEveryPacket_Delta) {
    const size_t N = 10000;
    auto path = testFile("edge_lastrow.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    for (size_t p = 0; p < index.size(); ++p) {
        size_t lastRow;
        if (p + 1 < index.size()) {
            lastRow = static_cast<size_t>(index[p + 1].first_row) - 1;
        } else {
            lastRow = reader.rowCount() - 1;
        }
        ASSERT_TRUE(reader.read(lastRow)) << "pkt=" << p << " lastRow=" << lastRow << ": " << reader.getErrorMsg();
        validateRow(reader.row(), lastRow);
    }
    reader.close();
}

// Backward read within a single packet — forces watermark reset
TEST_F(DirectAccessTest, Edge_BackwardWithinPacket_Delta) {
    const size_t N = 10000;
    auto path = testFile("edge_backward.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Read forward to row 500, then backward to row 20
    ASSERT_TRUE(reader.read(500)) << reader.getErrorMsg();
    validateRow(reader.row(), 500);

    ASSERT_TRUE(reader.read(20)) << reader.getErrorMsg();
    validateRow(reader.row(), 20);

    // Forward again to row 100
    ASSERT_TRUE(reader.read(100)) << reader.getErrorMsg();
    validateRow(reader.row(), 100);

    reader.close();
}

// Re-read the same row — must return identical data
TEST_F(DirectAccessTest, Edge_ReReadSameRow_Delta) {
    const size_t N = 5000;
    auto path = testFile("edge_reread.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Read row 1234
    ASSERT_TRUE(reader.read(1234)) << reader.getErrorMsg();
    double t1 = reader.row().get<double>(0);
    int32_t id1 = reader.row().get<int32_t>(3);
    std::string lbl1 = reader.row().get<std::string>(5);

    // Read same row again
    ASSERT_TRUE(reader.read(1234)) << reader.getErrorMsg();
    EXPECT_DOUBLE_EQ(reader.row().get<double>(0), t1);
    EXPECT_EQ(reader.row().get<int32_t>(3), id1);
    EXPECT_EQ(reader.row().get<std::string>(5), lbl1);

    // Read a different row, then re-read 1234
    ASSERT_TRUE(reader.read(1235)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.read(1234)) << reader.getErrorMsg();
    EXPECT_DOUBLE_EQ(reader.row().get<double>(0), t1);
    EXPECT_EQ(reader.row().get<int32_t>(3), id1);
    EXPECT_EQ(reader.row().get<std::string>(5), lbl1);

    reader.close();
}

// Packet boundary exact: last row of packet K then first row of packet K+1
TEST_F(DirectAccessTest, Edge_PacketBoundaryExact_Delta) {
    const size_t N = 10000;
    auto path = testFile("edge_pktbnd.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    const auto& index = reader.fileFooter().packetIndex();
    ASSERT_GE(index.size(), 2u);

    for (size_t p = 0; p + 1 < index.size(); ++p) {
        size_t lastRowPktK = static_cast<size_t>(index[p + 1].first_row) - 1;
        size_t firstRowPktK1 = static_cast<size_t>(index[p + 1].first_row);

        ASSERT_TRUE(reader.read(lastRowPktK)) << "pkt=" << p << ": " << reader.getErrorMsg();
        validateRow(reader.row(), lastRowPktK);

        ASSERT_TRUE(reader.read(firstRowPktK1)) << "pkt=" << p << "→" << p + 1 << ": " << reader.getErrorMsg();
        validateRow(reader.row(), firstRowPktK1);
    }
    reader.close();
}

// Sequential vs Direct access full parity — delta codec (the critical one)
TEST_F(DirectAccessTest, Edge_SequentialParity_Delta) {
    const size_t N = 2000;
    auto path = testFile("edge_parity_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    // Collect all sequential values
    std::vector<double> seq_times(N);
    std::vector<float> seq_x(N);
    std::vector<int32_t> seq_ids(N);
    std::vector<std::string> seq_labels(N);
    {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        size_t cnt = 0;
        while (reader.readNext()) {
            seq_times[cnt]  = reader.row().get<double>(0);
            seq_x[cnt]      = reader.row().get<float>(1);
            seq_ids[cnt]    = reader.row().get<int32_t>(3);
            seq_labels[cnt] = reader.row().get<std::string>(5);
            cnt++;
        }
        ASSERT_EQ(cnt, N);
        reader.close();
    }

    // Compare every row via direct access
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        for (size_t i = 0; i < N; ++i) {
            ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
            EXPECT_DOUBLE_EQ(reader.row().get<double>(0), seq_times[i]) << "time @ row " << i;
            EXPECT_FLOAT_EQ(reader.row().get<float>(1), seq_x[i]) << "x @ row " << i;
            EXPECT_EQ(reader.row().get<int32_t>(3), seq_ids[i]) << "id @ row " << i;
            EXPECT_EQ(reader.row().get<std::string>(5), seq_labels[i]) << "label @ row " << i;
        }
        reader.close();
    }
}

// Sequential vs Direct access parity — ZoH codec
TEST_F(DirectAccessTest, Edge_SequentialParity_ZoH) {
    const size_t N = 2000;
    auto path = testFile("edge_parity_zoh.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    std::vector<double> seq_times(N);
    std::vector<int32_t> seq_ids(N);
    {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        size_t cnt = 0;
        while (reader.readNext()) {
            seq_times[cnt] = reader.row().get<double>(0);
            seq_ids[cnt]   = reader.row().get<int32_t>(3);
            cnt++;
        }
        ASSERT_EQ(cnt, N);
        reader.close();
    }

    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path));
        for (size_t i = 0; i < N; ++i) {
            ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
            EXPECT_DOUBLE_EQ(reader.row().get<double>(0), seq_times[i]) << "time @ row " << i;
            EXPECT_EQ(reader.row().get<int32_t>(3), seq_ids[i]) << "id @ row " << i;
        }
        reader.close();
    }
}

// Jump between distant packets with delta codec
TEST_F(DirectAccessTest, Edge_JumpPattern_Delta) {
    const size_t N = 10000;
    auto path = testFile("edge_jump_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    for (int iter = 0; iter < 20; ++iter) {
        size_t near_start = static_cast<size_t>(iter * 5);
        size_t near_end = N - 1 - static_cast<size_t>(iter * 5);

        ASSERT_TRUE(reader.read(near_start)) << "iter=" << iter << " start: " << reader.getErrorMsg();
        validateRow(reader.row(), near_start);

        ASSERT_TRUE(reader.read(near_end)) << "iter=" << iter << " end: " << reader.getErrorMsg();
        validateRow(reader.row(), near_end);
    }
    reader.close();
}

// Delta + batch LZ4 — the default combo that triggered both bugs
TEST_F(DirectAccessTest, Edge_DefaultCombo_EveryRow) {
    SKIP_WITHOUT_BATCH_CODEC();
    const size_t N = 3000;
    auto path = testFile("edge_default_every.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(
        path, N, 64, 1, bcsv::FileFlags::BATCH_COMPRESS);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), N);

    for (size_t i = 0; i < N; ++i) {
        ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
        validateRow(reader.row(), i);
    }
    reader.close();
}

// Central 30% slice of a delta-encoded file: every row of the slice validates,
// and damage outside the slice leaves the slice readable while damage inside
// the slice fails (deterministic locality, no timing).
TEST_F(DirectAccessTest, CentralSlice_Delta_ReadsCorrectRows) {
    const size_t TOTAL = 20000;
    auto path = testFile("central_slice_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, TOTAL, 64, 1);

    const size_t start = TOTAL * 35 / 100;
    const size_t end   = TOTAL * 65 / 100;
    ASSERT_LT(start, end);

    // Locate a packet outside the slice (after it, not packet 0: the batch
    // codec reads packet 0 during open()) and the packet holding the slice's
    // middle row.
    bcsv::FileFooter footer;
    size_t outsideIdx = SIZE_MAX;
    size_t insideIdx = SIZE_MAX;
    size_t insideRow = (start + end) / 2;
    size_t outsideSliceRow = SIZE_MAX;
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        const auto& index = reader.fileFooter().packetIndex();
        ASSERT_GE(index.size(), 3u);
        for (size_t p = 0; p < index.size(); ++p) {
            const size_t lo = static_cast<size_t>(index[p].first_row);
            const size_t hi = (p + 1 < index.size())
                ? static_cast<size_t>(index[p + 1].first_row) : TOTAL;
            if (hi <= lo) continue;
            if (lo <= insideRow && insideRow < hi) insideIdx = p;
            if (p != 0 && outsideIdx == SIZE_MAX && (hi <= start || lo >= end)) {
                outsideIdx = p;
            }
        }
        ASSERT_LT(outsideIdx, index.size()) << "no non-first packet outside the slice";
        ASSERT_LT(insideIdx, index.size()) << "no packet holds the slice middle row";
        const size_t insideLo = static_cast<size_t>(index[insideIdx].first_row);
        const size_t insideHi = (insideIdx + 1 < index.size())
            ? static_cast<size_t>(index[insideIdx + 1].first_row) : TOTAL;
        // A slice row in another packet: the slice spans several packets.
        if (start < insideLo) {
            outsideSliceRow = start;
        } else if (insideHi < end) {
            outsideSliceRow = insideHi;
        }
        footer = reader.fileFooter();
        reader.close();
    }
    ASSERT_LT(outsideSliceRow, end) << "slice must span more than one packet";

    // Damage the packet outside the slice: every slice row still reads.
    ASSERT_NO_THROW(bcsv_test::corruptPacketChecksumLastByte(path, footer, outsideIdx));
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        for (size_t i = start; i < end; ++i) {
            ASSERT_TRUE(reader.read(i)) << "slice row " << i << ": " << reader.getErrorMsg();
            validateRow(reader.row(), i);
        }
        const size_t damagedRow = static_cast<size_t>(footer.packetIndex()[outsideIdx].first_row);
        EXPECT_FALSE(reader.read(damagedRow)) << "row " << damagedRow << " of damaged packet " << outsideIdx;
        EXPECT_FALSE(reader.getErrorMsg().empty());
        reader.close();
    }

    // Damage the packet inside the slice: slice rows in other packets still
    // read; the damaged row fails.
    ASSERT_NO_THROW(bcsv_test::corruptPacketChecksumLastByte(path, footer, insideIdx));
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        ASSERT_TRUE(reader.read(outsideSliceRow))
            << "slice row " << outsideSliceRow << ": " << reader.getErrorMsg();
        validateRow(reader.row(), outsideSliceRow);
        EXPECT_FALSE(reader.read(insideRow)) << "slice row " << insideRow << " of damaged packet " << insideIdx;
        EXPECT_FALSE(reader.getErrorMsg().empty());
        reader.close();
    }
}

// ============================================================================
// Stream-mode files — ReaderDirectAccess must fail gracefully
// ============================================================================

TEST_F(DirectAccessTest, StreamMode_ReturnsError) {
    // Stream codecs don't support seekToPacket() — DA must report an error.
    const size_t N = 100;
    auto path = testFile("stream_mode.bcsv");
    writeTestFile(path, N, 64, 0, bcsv::FileFlags::STREAM_MODE);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    // open() may fail (no footer for stream files) or succeed with rebuilt footer,
    // but read() must not succeed without seekToPacket support.
    if (reader.open(path, true)) {
        // If open succeeds (via footer rebuild), read must fail
        EXPECT_FALSE(reader.read(0)) << "Stream-mode should not support direct access";
        EXPECT_FALSE(reader.getErrorMsg().empty());
    }
    reader.close();
}

// ============================================================================
// readNext() + read() interleaving — watermark must auto-invalidate
// ============================================================================

TEST_F(DirectAccessTest, Interleave_ReadNextThenRead_Delta) {
    // Verify that read() produces correct results even after readNext()
    // has advanced the base class row_pos_ (stateful delta codec).
    const size_t N = 2000;
    auto path = testFile("interleave_delta.bcsv");
    writeTestFileWithCodec<bcsv::WriterDelta<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Sequential reads via readNext() — advances base row_pos_
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(reader.readNext());
    }
    // row_pos_ is now 5 (rows 0..4 consumed)

    // Direct access to an arbitrary row — must produce correct data
    // even though readNext() modified row_pos_ and row_ state
    ASSERT_TRUE(reader.read(100)) << reader.getErrorMsg();
    validateRow(reader.row(), 100);

    // Backward direct access — must still work after the interleaving
    ASSERT_TRUE(reader.read(50)) << reader.getErrorMsg();
    validateRow(reader.row(), 50);

    // Forward direct access
    ASSERT_TRUE(reader.read(150)) << reader.getErrorMsg();
    validateRow(reader.row(), 150);

    reader.close();
}

TEST_F(DirectAccessTest, Interleave_ReadNextThenRead_ZoH) {
    // Verify that read() produces correct results even after readNext()
    // has advanced the base class row_pos_ (stateful ZoH codec).
    const size_t N = 2000;
    auto path = testFile("interleave_zoh.bcsv");
    writeTestFileWithCodec<bcsv::WriterZoH<bcsv::Layout>>(path, N, 64, 1);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();

    // Sequential reads via readNext()
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(reader.readNext());
    }

    // Direct access after readNext() must still work correctly
    ASSERT_TRUE(reader.read(500)) << reader.getErrorMsg();
    validateRow(reader.row(), 500);

    // Backward access
    ASSERT_TRUE(reader.read(200)) << reader.getErrorMsg();
    validateRow(reader.row(), 200);

    reader.close();
}

// ============================================================================
// NO_FILE_INDEX: minimal footer (rows > 0, empty index), index built on demand
// ============================================================================

TEST_F(DirectAccessTest, NoFileIndex_OpensAndBuildsIndexOnFirstIndexedRead) {
    const size_t N = 6000;   // several 64 KB packets
    struct Config { const char* name; size_t compression; bcsv::FileFlags flags; };
    const std::vector<Config> configs = {
        {"noindex_raw", 0, bcsv::FileFlags::NO_FILE_INDEX},
        {"noindex_lz4", 1, bcsv::FileFlags::NO_FILE_INDEX},
#ifdef BCSV_HAS_BATCH_CODEC
        {"noindex_batch", 1, bcsv::FileFlags::NO_FILE_INDEX | bcsv::FileFlags::BATCH_COMPRESS},
#endif
    };
    for (const auto& cfg : configs) {
        for (const bool rebuildAtOpen : {false, true}) {
            SCOPED_TRACE(std::string(cfg.name) + (rebuildAtOpen ? " rebuildFooter" : ""));
            auto path = testFile(std::string(cfg.name) + ".bcsv");
            writeTestFile(path, N, 64, cfg.compression, cfg.flags);

            // The footer is valid and states the row count: the file opens.
            bcsv::ReaderDirectAccess<bcsv::Layout> reader;
            ASSERT_TRUE(reader.open(path, rebuildAtOpen)) << reader.getErrorMsg();
            EXPECT_TRUE(reader.getErrorMsg().empty()) << reader.getErrorMsg();
            EXPECT_EQ(reader.rowCount(), N);
            EXPECT_EQ(reader.fileFooter().packetIndex().empty(), !rebuildAtOpen);

            // Sequential reading needs no index.
            for (size_t i = 0; i < 10; ++i) {
                ASSERT_TRUE(reader.readNext()) << reader.getErrorMsg();
                validateRow(reader.row(), i);
            }
            EXPECT_EQ(reader.fileFooter().packetIndex().empty(), !rebuildAtOpen);

            // The first indexed read walks the packets.
            for (size_t i : {N / 2, size_t{0}, N - 1, size_t{1}}) {
                ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
                validateRow(reader.row(), i);
            }
            EXPECT_GT(reader.fileFooter().packetIndex().size(), 1u);
            EXPECT_EQ(reader.rowCount(), N);
            EXPECT_FALSE(reader.read(N));
            reader.close();
        }
    }
}

// The index is built from the packets, so it only serves rows if they agree
// with the footer: a file that lost a packet must fail, not return other rows.
TEST_F(DirectAccessTest, NoFileIndex_PacketsDisagreeWithFooter) {
    const size_t N = 6000;
    auto path = testFile("noindex_lost_packet.bcsv");
    writeTestFile(path, N, 64, 0, bcsv::FileFlags::NO_FILE_INDEX);

    // Find the last packet with an indexed read, then cut it out.
    uint64_t lastPacket = 0;
    {
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path, true)) << reader.getErrorMsg();
        ASSERT_GT(reader.fileFooter().packetIndex().size(), 1u);
        lastPacket = reader.fileFooter().packetIndex().back().byte_offset;
        reader.close();
    }
    std::string bytes;
    {
        std::ifstream in(path, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    const size_t footerSize = bcsv::FileFooter({}, N).encodedSize();
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(lastPacket));
        out.write(bytes.data() + bytes.size() - footerSize, static_cast<std::streamsize>(footerSize));
    }

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.readNext());
    validateRow(reader.row(), 0);
    EXPECT_FALSE(reader.read(5));
    EXPECT_NE(reader.getErrorMsg().find("packet index"), std::string::npos) << reader.getErrorMsg();
    ASSERT_TRUE(reader.readNext());      // the failed attempt keeps the sequential position
    validateRow(reader.row(), 1);
    reader.close();
}

// flush() with no row since the previous flush() writes an empty packet with the
// row-framed packet codecs. Every row must stay reachable, by index and in order.
TEST_F(DirectAccessTest, RepeatedFlush_EmptyPacketsStayReadable) {
    const size_t N = 300;
    struct Config { const char* name; size_t compression; bcsv::FileFlags flags; };
    const std::vector<Config> configs = {
        {"raw", 0, bcsv::FileFlags::NONE},
        {"lz4", 1, bcsv::FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
        {"batch", 1, bcsv::FileFlags::BATCH_COMPRESS},
#endif
    };
    for (const auto& cfg : configs) {
        for (const size_t rows : {size_t{0}, N}) {
            SCOPED_TRACE(std::string(cfg.name) + " rows=" + std::to_string(rows));
            auto path = testFile(std::string("reflush_") + cfg.name + ".bcsv");
            {
                bcsv::Writer<bcsv::Layout> writer(createLayout());
                ASSERT_TRUE(writer.open(path, true, cfg.compression, 64, cfg.flags)) << writer.getErrorMsg();
                writer.flush();
                writer.flush();                       // before the first row
                for (size_t i = 0; i < rows; ++i) {
                    populateRow(writer, i);
                    writer.writeRow();
                    if (i % 100 == 50) {
                        writer.flush();
                        writer.flush();
                        writer.flush();               // in the middle
                    }
                }
                writer.flush();
                writer.flush();                       // after the last row
                writer.close();
            }
            bcsv::ReaderDirectAccess<bcsv::Layout> reader;
            ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
            ASSERT_EQ(reader.rowCount(), rows);
            for (size_t i = rows; i-- > 0; ) {
                ASSERT_TRUE(reader.read(i)) << "row " << i << ": " << reader.getErrorMsg();
                validateRow(reader.row(), i);
            }
            reader.close();

            bcsv::Reader<bcsv::Layout> sequential;
            ASSERT_TRUE(sequential.open(path)) << sequential.getErrorMsg();
            size_t i = 0;
            while (sequential.readNext()) {
                validateRow(sequential.row(), i++);
            }
            EXPECT_EQ(i, rows);
            EXPECT_TRUE(sequential.getErrorMsg().empty()) << sequential.getErrorMsg();
            sequential.close();
        }
    }
}

// The end of the file is not an error, also when an earlier call failed.
TEST_F(DirectAccessTest, EndOfFileLeavesNoErrorMessage) {
    auto path = testFile("eof_message.bcsv");
    writeTestFile(path, 5);
    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_FALSE(reader.read(99));
    EXPECT_FALSE(reader.getErrorMsg().empty());
    while (reader.readNext()) {}
    EXPECT_TRUE(reader.getErrorMsg().empty()) << reader.getErrorMsg();
    reader.close();
}

// read() builds the index while the batch codec's background thread reads the
// next packet ahead. 1.5.26 used one stream for both: wrong "packets hold N rows"
// errors, crashes, or memory use without bound. The scenario therefore runs in a
// child process with limits.
#ifndef _WIN32
TEST_F(DirectAccessTest, NoFileIndex_IndexIsBuiltWhileReadingAhead) {
    SKIP_WITHOUT_BATCH_CODEC();
    const auto path = testFile("noindex_ahead.bcsv");
    constexpr int64_t N = 20000;
    {
        bcsv::Layout layout({"id", "text"}, {bcsv::ColumnType::INT64, bcsv::ColumnType::STRING});
        bcsv::WriterDelta<bcsv::Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true, 1, 64, bcsv::FileFlags::BATCH_COMPRESS | bcsv::FileFlags::NO_FILE_INDEX));
        std::mt19937_64 rng(1);
        for (int64_t i = 0; i < N; ++i) {
            writer.row().set(0, i);
            writer.row().set(1, std::to_string(rng()) + std::to_string(rng()));
            writer.writeRow();
        }
        writer.close();
    }
    const auto scenario = [&]() -> int {
        for (int round = 0; round < 200; ++round) {
            bcsv::ReaderDirectAccess<bcsv::Layout> reader;
            if (!reader.open(path)) return 2;
            // Stop right after a packet boundary, where the next packet is being read.
            int64_t row = -1;
            for (int packet = 0; packet < 1 + round % 5; ++packet) {
                for (int64_t n = 0; n < (packet == 0 ? 1300 : 1200); ++n) {
                    if (!reader.readNext() || reader.row().get<int64_t>(0) != ++row) return 3;
                }
            }
            for (int64_t n = 0; n < round * 2; ++n) {
                if (!reader.readNext() || reader.row().get<int64_t>(0) != ++row) return 3;
            }
            if (!reader.read(N - 1) || reader.row().get<int64_t>(0) != N - 1) return 4;
            if (!reader.read(7) || reader.row().get<int64_t>(0) != 7) return 5;
        }
        return 0;
    };
    const auto child = [&] {
        alarm(60);
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !defined(__clang__)
        // Sanitizers need a large address space; they report the race themselves.
        rlimit limit{rlim_t{2} << 30, rlim_t{2} << 30};
        setrlimit(RLIMIT_AS, &limit);
#endif
        std::_Exit(scenario());
    };
    ::testing::FLAGS_gtest_death_test_style = "fast";
    EXPECT_EXIT(child(), ::testing::ExitedWithCode(0), "");
}
#endif

#ifndef _WIN32
// The open file is read, not whatever has its name now.
TEST_F(DirectAccessTest, NoFileIndex_FileRemovedOrReplacedAfterOpen) {
    SKIP_WITHOUT_BATCH_CODEC();
    const auto path = testFile("noindex_gone.bcsv");
    const auto other = testFile("noindex_other.bcsv");
    for (bool replace : {false, true}) {
        for (const auto flags : {bcsv::FileFlags::NONE, bcsv::FileFlags::BATCH_COMPRESS}) {
            writeTestFile(path, 5000, 64, 1, flags | bcsv::FileFlags::NO_FILE_INDEX);
            bcsv::ReaderDirectAccess<bcsv::Layout> reader;
            ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
            for (size_t i = 0; i < 3000; ++i) {
                ASSERT_TRUE(reader.readNext());
                validateRow(reader.row(), i);
            }
            if (replace) {
                writeTestFile(other, 10, 64, 0, bcsv::FileFlags::NO_FILE_INDEX);
                fs::rename(other, path);
            } else {
                fs::remove(path);
            }
            ASSERT_TRUE(reader.read(4999)) << reader.getErrorMsg();
            validateRow(reader.row(), 4999);
            reader.close();
        }
    }
}
#endif

TEST_F(DirectAccessTest, NoFileIndex_EmptyFileAllowedWithoutRebuild) {
    auto path = testFile("noindex_empty.bcsv");
    writeTestFile(path, 0, 64, 0, bcsv::FileFlags::NO_FILE_INDEX);

    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(reader.rowCount(), 0u);
    EXPECT_FALSE(reader.read(0));
    reader.close();
}

/// Its rows have length 0 and are no repeats, see docs/FORMAT.md 6.
TEST_F(DirectAccessTest, FileWithoutColumns) {
    const auto check = [&]<typename WriterType>(WriterType writer) {
        const auto path = testFile("no_columns.bcsv");
        ASSERT_TRUE(writer.open(path, true)) << writer.getErrorMsg();
        for (int i = 0; i < 3; ++i) writer.writeRow();
        writer.close();
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        EXPECT_EQ(reader.rowCount(), 3u);
        for (size_t r : {2u, 0u, 1u}) EXPECT_TRUE(reader.read(r)) << reader.getErrorMsg();
    };
    check(bcsv::WriterFlat<bcsv::Layout>(bcsv::Layout()));
    check(bcsv::WriterZoH<bcsv::Layout>(bcsv::Layout()));
    check(bcsv::WriterDelta<bcsv::Layout>(bcsv::Layout()));
}
