/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file repair_test.cpp
 * @brief Comprehensive tests for bcsvRepair tool
 *
 * Tests cover the file codecs x row codecs with realistic parameters:
 *   - 72-column schema (6 per type: bool, int/uint 8/16/32/64, float, double, string)
 *   - 8 MB packet size (library default = 8192 KB)
 *   - Enough rows to fill 3+ valid packets, plus 1-2 damaged
 *
 * Corruption scenarios: truncation, missing footer, corrupt checksums.
 * Repair modes: dry-run, copy, in-place.
 */

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <array>
#include <sstream>
#include <string>
#include <vector>
#include <bcsv/bcsv.h>
#include <bcsv/vle.hpp>
#include "test_temp_utils.h"

using namespace bcsv;
namespace fs = std::filesystem;

// ============================================================================
// Codec enum for unified write helper
// ============================================================================

enum class RowCodec { Flat, ZoH, Delta, DeltaSparse };

// ============================================================================
// Test fixture
// ============================================================================

class RepairTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        test_dir_ = bcsv_test::unique_temp_dir(
            std::string("repair_test_") + info->test_suite_name() + "_" +
            info->name()).string();

        repair_binary_ = bcsv_test::tool_path("bcsvRepair");
        ASSERT_FALSE(repair_binary_.empty())
            << "bcsvRepair path not found (BCSV_TOOL_DIR / test executable dir)";
        ASSERT_TRUE(fs::exists(repair_binary_))
            << "bcsvRepair binary not found at: " << repair_binary_;
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    std::string testFile(const std::string& name) {
        return test_dir_ + "/" + name;
    }

    // -- 72-column layout (6 per type) ----------------------------------------

    Layout makeLayout() {
        Layout layout;
        const char* prefixes[] = {"b","u8","u16","u32","u64","i8","i16","i32","i64","f","d","s"};
        ColumnType types[] = {
            ColumnType::BOOL,
            ColumnType::UINT8, ColumnType::UINT16, ColumnType::UINT32, ColumnType::UINT64,
            ColumnType::INT8, ColumnType::INT16, ColumnType::INT32, ColumnType::INT64,
            ColumnType::FLOAT, ColumnType::DOUBLE, ColumnType::STRING
        };
        for (int t = 0; t < 12; ++t) {
            for (int n = 0; n < 6; ++n) {
                layout.addColumn({std::string(prefixes[t]) + std::to_string(n), types[t]});
            }
        }
        return layout;
    }

    // -- Unified file-write helper --------------------------------------------

    void writeFile(const std::string& path, size_t rows, RowCodec codec,
                   size_t compressionLevel, FileFlags flags,
                   size_t blockSizeKB = 8192) {
        auto layout = makeLayout();

        auto fillRow = [](auto& writer, size_t i) {
            size_t c = 0;
            for (int n = 0; n < 6; ++n) writer.row().set(c++, (i + n) % 2 != 0);
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<uint8_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<uint16_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<uint32_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<uint64_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<int8_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<int16_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<int32_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<int64_t>(i + n));
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<float>(i + n) * 0.5f);
            for (int n = 0; n < 6; ++n) writer.row().set(c++, static_cast<double>(i + n) * 0.25);
            for (int n = 0; n < 6; ++n) writer.row().set(c++, std::string("s") + std::to_string(i));
        };

        auto openAndWrite = [&](auto& writer, FileFlags f) {
            ASSERT_TRUE(writer.open(path, true, compressionLevel, blockSizeKB, f))
                << writer.getErrorMsg();
            for (size_t i = 0; i < rows; ++i) {
                if (codec == RowCodec::ZoH && i % 3 != 0) {
                    // ZoH: repeat previous row (only set values every 3rd)
                } else {
                    fillRow(writer, i);
                }
                writer.writeRow();
            }
            writer.close();
        };

        switch (codec) {
            case RowCodec::Flat: {
                WriterFlat<Layout> w(layout);
                openAndWrite(w, flags);
                break;
            }
            case RowCodec::ZoH: {
                WriterZoH<Layout> w(layout);
                openAndWrite(w, flags | FileFlags::ZERO_ORDER_HOLD);
                break;
            }
            case RowCodec::Delta: {
                WriterDelta<Layout> w(layout);
                openAndWrite(w, flags | FileFlags::DELTA_ENCODING);
                break;
            }
            case RowCodec::DeltaSparse: {
                WriterDeltaSparse<Layout> w(layout);
                openAndWrite(w, flags | FileFlags::DELTA_SPARSE);
                break;
            }
        }
    }

    // -- Corruption helpers ---------------------------------------------------

    static void truncateFile(const std::string& path, uintmax_t newSize) {
        fs::resize_file(path, newSize);
    }

    void stripFooter(const std::string& path) {
        FileFooter footer;
        {
            std::ifstream is(path, std::ios::binary);
            ASSERT_TRUE(is && footer.read(is)) << "Cannot read footer from: " << path;
        }
        auto file_size = fs::file_size(path);
        auto footer_size = footer.encodedSize();
        ASSERT_GT(file_size, footer_size);
        truncateFile(path, file_size - footer_size);
    }

    static size_t headerSizeOf(const std::string& path) {
        std::ifstream is(path, std::ios::binary);
        FileHeader header;
        Layout layout;
        header.readFromBinary(is, layout);
        return header.headerSize();
    }

    static void corruptByte(const std::string& path, uintmax_t offset) {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(f) << "Cannot open: " << path;
        f.seekp(static_cast<std::streamoff>(offset));
        char byte;
        f.read(&byte, 1);
        byte = static_cast<char>(~byte);
        f.seekp(static_cast<std::streamoff>(offset));
        f.write(&byte, 1);
    }

    // -- Tool execution helpers -----------------------------------------------

    struct RepairOutput {
        int exit_code = -1;
        std::string stdout_text;
        std::string stderr_text;

        /// Exit code, stdout tail and stderr tail for assertion messages.
        std::string message() const {
            std::string msg = "\nexit code: " + std::to_string(exit_code);
            if (!stdout_text.empty()) msg += "\nstdout:\n" + bcsv_test::output_tail(stdout_text);
            if (!stderr_text.empty()) msg += "\nstderr:\n" + bcsv_test::output_tail(stderr_text);
            return msg;
        }
    };

    RepairOutput runRepair(const std::vector<std::string>& args) {
        const bcsv_test::ToolResult run = bcsv_test::run_tool(repair_binary_, args);
        RepairOutput out;
        out.exit_code = run.exit_code;
        out.stdout_text = run.out;
        out.stderr_text = run.err;
        return out;
    }

    RepairOutput dryRunJson(const std::string& input) {
        return runRepair({"-i", input, "--dry-run", "--json"});
    }

    RepairOutput repairCopy(const std::string& input, const std::string& output) {
        return runRepair({"-i", input, "-o", output});
    }

    // -- Verification helpers -------------------------------------------------

    size_t countRows(const std::string& path) {
        Reader<Layout> reader;
        if (!reader.open(path)) return 0;
        size_t count = 0;
        while (reader.readNext()) ++count;
        reader.close();
        return count;
    }

    void verifyRepairedFile(const std::string& path, size_t expectedRows) {
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        size_t count = 0;
        while (reader.readNext()) ++count;
        EXPECT_EQ(count, expectedRows);
        reader.close();
    }

    static std::string readBytes(const std::string& path) {
        std::ifstream is(path, std::ios::binary);
        std::ostringstream ss;
        ss << is.rdbuf();
        return ss.str();
    }

    static FileFooter readFooter(const std::string& path) {
        FileFooter footer;
        std::ifstream is(path, std::ios::binary);
        EXPECT_TRUE(is && footer.read(is)) << path;
        return footer;
    }

    /// Leave a packet file as a crash at a row boundary does: no footer, last
    /// packet still open (no terminator, no checksum).
    void openLastPacket(const std::string& path) {
        stripFooter(path);
        uint64_t term = 0;
        const size_t term_len = vleEncode<uint64_t, true>(PCKT_TERMINATOR, &term, sizeof(term));
        truncateFile(path, fs::file_size(path) - term_len - sizeof(uint64_t));
    }

    static void flipBit(const std::string& path, uintmax_t offset, int bit) {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekg(static_cast<std::streamoff>(offset));
        const char byte = static_cast<char>(f.get() ^ (1 << bit));
        f.seekp(static_cast<std::streamoff>(offset));
        f.put(byte);
        ASSERT_TRUE(f.good());
    }

    void expectRefusedInPlace(const std::string& path, std::vector<std::string> options = {}) {
        const std::string before = readBytes(path);
        options.insert(options.begin(), {"-i", path, "--in-place"});
        auto out = runRepair(options);
        EXPECT_EQ(out.exit_code, 1) << out.message();
        EXPECT_NE(out.stderr_text.find("--backup"), std::string::npos) << out.stderr_text;
        EXPECT_TRUE(readBytes(path) == before) << "the file was modified";
    }

    static void appendZeros(const std::string& path, size_t count) {
        std::ofstream os(path, std::ios::binary | std::ios::app);
        os << std::string(count, '\0');
    }

    static bool jsonContains(const std::string& json,
                              const std::string& key, const std::string& value) {
        return json.find("\"" + key + "\": " + value) != std::string::npos;
    }

    std::string test_dir_;
    std::string repair_binary_;
};

// ============================================================================
// Parameterized test: packet codecs x row codecs
// ============================================================================

struct PacketRepairParam {
    std::string name;
    RowCodec    row_codec;
    size_t      compression;   // 0 = uncompressed, 1+ = LZ4
    FileFlags   flags;
};

class PacketRepairTest : public RepairTest,
                         public ::testing::WithParamInterface<PacketRepairParam> {};

// Enough rows for ~4 packets at 8 MB each with 72 columns (~350 bytes/row)
// 8 MB / 350 = ~24 000 rows per packet --> 100 000 rows = 4+ packets
static constexpr size_t PACKET_ROWS = 100'000;

TEST_P(PacketRepairTest, MissingFooter) {
    const auto& p = GetParam();
    auto path = testFile("missing_footer.bcsv");
    writeFile(path, PACKET_ROWS, p.row_codec, p.compression, p.flags);
    stripFooter(path);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_footer", "false"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "is_stream_mode", "false"))
        << bcsv_test::output_tail(out.stdout_text);

    auto repaired = testFile("missing_footer_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    verifyRepairedFile(repaired, PACKET_ROWS);
}

TEST_P(PacketRepairTest, TruncatedLastPacket) {
    const auto& p = GetParam();
    auto path = testFile("trunc.bcsv");
    writeFile(path, PACKET_ROWS, p.row_codec, p.compression, p.flags);
    stripFooter(path);

    auto no_footer_size = fs::file_size(path);
    // Remove 200 KB from end (should damage the last packet)
    truncateFile(path, no_footer_size - 200 * 1024);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);

    auto repaired = testFile("trunc_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();

    size_t recovered = countRows(repaired);
    EXPECT_GT(recovered, PACKET_ROWS / 2);  // most packets should survive
    EXPECT_LE(recovered, PACKET_ROWS);
}

TEST_P(PacketRepairTest, ValidFileNoDamage) {
    const auto& p = GetParam();
    auto path = testFile("valid.bcsv");
    writeFile(path, PACKET_ROWS, p.row_codec, p.compression, p.flags);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "false"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "success", "true"))
        << bcsv_test::output_tail(out.stdout_text);
}

INSTANTIATE_TEST_SUITE_P(Codecs, PacketRepairTest, ::testing::Values(
    PacketRepairParam{"Packet_Flat",    RowCodec::Flat,  0, FileFlags::NONE},
    PacketRepairParam{"Packet_ZoH",     RowCodec::ZoH,   0, FileFlags::NONE},
    PacketRepairParam{"Packet_Delta",   RowCodec::Delta, 0, FileFlags::NONE},
    PacketRepairParam{"PacketLZ4_Flat", RowCodec::Flat,  1, FileFlags::NONE},
    PacketRepairParam{"PacketLZ4_ZoH",  RowCodec::ZoH,   1, FileFlags::NONE},
    PacketRepairParam{"PacketLZ4_Delta",RowCodec::Delta, 1, FileFlags::NONE},
    PacketRepairParam{"Packet_DeltaSparse", RowCodec::DeltaSparse, 0, FileFlags::NONE}
), [](const auto& info) { return info.param.name; });

// ============================================================================
// Parameterized test: stream codecs x row codecs
// ============================================================================

struct StreamRepairParam {
    std::string name;
    RowCodec    row_codec;
    size_t      compression;
};

class StreamRepairTest : public RepairTest,
                         public ::testing::WithParamInterface<StreamRepairParam> {};

// Stream tests: 5000 rows (no packet boundaries, just row-by-row)
static constexpr size_t STREAM_ROWS = 5000;

TEST_P(StreamRepairTest, Truncated) {
    const auto& p = GetParam();
    auto path = testFile("stream_trunc.bcsv");
    writeFile(path, STREAM_ROWS, p.row_codec, p.compression, FileFlags::STREAM_MODE);
    auto orig_size = fs::file_size(path);

    // Remove 10 KB from end
    truncateFile(path, orig_size - 10 * 1024);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "is_stream_mode", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);

    auto repaired = testFile("stream_trunc_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    EXPECT_TRUE(fs::exists(repaired));
    EXPECT_LT(fs::file_size(repaired), orig_size);

    // For non-LZ4 stream codecs, verify row count via Reader
    if (p.compression == 0) {
        size_t recovered = countRows(repaired);
        EXPECT_GT(recovered, STREAM_ROWS / 2);
        EXPECT_LT(recovered, STREAM_ROWS);
    }
}

TEST_P(StreamRepairTest, ValidFileNoDamage) {
    const auto& p = GetParam();
    auto path = testFile("stream_valid.bcsv");
    writeFile(path, STREAM_ROWS, p.row_codec, p.compression, FileFlags::STREAM_MODE);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "is_stream_mode", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "false"))
        << bcsv_test::output_tail(out.stdout_text);
}

INSTANTIATE_TEST_SUITE_P(Codecs, StreamRepairTest, ::testing::Values(
    StreamRepairParam{"Stream_Flat",      RowCodec::Flat,  0},
    StreamRepairParam{"Stream_ZoH",       RowCodec::ZoH,   0},
    StreamRepairParam{"Stream_Delta",     RowCodec::Delta, 0},
    StreamRepairParam{"StreamLZ4_Flat",   RowCodec::Flat,  1},
    StreamRepairParam{"StreamLZ4_ZoH",    RowCodec::ZoH,   1},
    StreamRepairParam{"StreamLZ4_Delta",  RowCodec::Delta, 1},
    StreamRepairParam{"Stream_DeltaSparse", RowCodec::DeltaSparse, 0}
), [](const auto& info) { return info.param.name; });

// ============================================================================
// PacketLZ4 Batch: no partial recovery possible
// ============================================================================

#ifdef BCSV_HAS_BATCH_CODEC
TEST_F(RepairTest, PacketLZ4Batch_MissingFooter) {
    auto path = testFile("batch_no_footer.bcsv");
    writeFile(path, PACKET_ROWS, RowCodec::Flat, 1, FileFlags::BATCH_COMPRESS);
    stripFooter(path);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();

    auto repaired = testFile("batch_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    verifyRepairedFile(repaired, PACKET_ROWS);
}

TEST_F(RepairTest, PacketLZ4Batch_Truncated) {
    auto path = testFile("batch_trunc.bcsv");
    writeFile(path, PACKET_ROWS, RowCodec::Flat, 1, FileFlags::BATCH_COMPRESS);
    stripFooter(path);
    auto no_footer_size = fs::file_size(path);
    truncateFile(path, no_footer_size - 500 * 1024);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered_partial", "0"))
        << bcsv_test::output_tail(out.stdout_text);

    auto repaired = testFile("batch_trunc_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    size_t recovered = countRows(repaired);
    EXPECT_LE(recovered, PACKET_ROWS);
}
#endif

// ============================================================================
// Damaged middle packet: corrupt packet 2 header, verify tool stops there
// ============================================================================

TEST_F(RepairTest, Packet_Flat_CorruptMiddlePacket) {
    auto path = testFile("middle_corrupt.bcsv");
    writeFile(path, PACKET_ROWS, RowCodec::Flat, 0, FileFlags::NONE);
    stripFooter(path);

    // Find the 2nd packet header by walking: header → packet 0 → packet 1 → packet 2
    Layout layout;
    std::ifstream is(path, std::ios::binary);
    FileHeader header;
    header.readFromBinary(is, layout);

    // Skip packets 0 and 1 to find offset of packet 2
    uint64_t pkt2_offset = 0;
    for (int pkt = 0; pkt < 2; ++pkt) {
        PacketHeader ph;
        ASSERT_TRUE(ph.read(is)) << "Cannot read packet " << pkt;
        // Walk the payload to find end
        while (true) {
            uint64_t rowLen = 0;
            try {
                bcsv::vleDecode<uint64_t, true>(is, rowLen, nullptr);
            } catch (...) { FAIL() << "VLE decode failed in packet " << pkt; }
            if (rowLen == bcsv::PCKT_TERMINATOR) {
                uint64_t checksum;
                is.read(reinterpret_cast<char*>(&checksum), sizeof(checksum));
                break;
            }
            if (rowLen > 0) is.seekg(static_cast<std::streamoff>(rowLen), std::ios::cur);
        }
    }
    pkt2_offset = static_cast<uint64_t>(is.tellg());
    is.close();
    ASSERT_GT(pkt2_offset, header.headerSize());

    // Corrupt the magic bytes of packet 2 header
    corruptByte(path, pkt2_offset);
    corruptByte(path, pkt2_offset + 1);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    // Tool should find packets 0 and 1 only; packet 2+ lost
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);

    auto repaired = testFile("middle_corrupt_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    size_t recovered = countRows(repaired);
    // Should have rows from packets 0+1 but not 2+
    EXPECT_GT(recovered, PACKET_ROWS / 4);
    EXPECT_LT(recovered, PACKET_ROWS);
}

// ============================================================================
// Stream + Flat: corrupt last-row checksum -> loses exactly 1 row
// ============================================================================

TEST_F(RepairTest, Stream_Flat_CorruptChecksum) {
    auto path = testFile("stream_corrupt.bcsv");
    writeFile(path, 500, RowCodec::Flat, 0, FileFlags::STREAM_MODE);
    auto file_size = fs::file_size(path);
    corruptByte(path, file_size - 3);  // flip byte inside last row's XXH32

    auto repaired = testFile("stream_corrupt_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    EXPECT_EQ(countRows(repaired), 499u);
}

// ============================================================================
// In-place repair with backup
// ============================================================================

TEST_F(RepairTest, Packet_Flat_InPlaceBackup) {
    auto path = testFile("inplace.bcsv");
    writeFile(path, PACKET_ROWS, RowCodec::Flat, 0, FileFlags::NONE);
    stripFooter(path);
    auto stripped_size = fs::file_size(path);

    auto out = runRepair({"-i", path, "--in-place", "--backup"});
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(fs::exists(path + ".bak"));
    EXPECT_EQ(fs::file_size(path + ".bak"), stripped_size);
    verifyRepairedFile(path, PACKET_ROWS);
}

TEST_F(RepairTest, Stream_Flat_InPlace) {
    auto path = testFile("stream_inplace.bcsv");
    writeFile(path, 1000, RowCodec::Flat, 0, FileFlags::STREAM_MODE);
    auto orig_size = fs::file_size(path);
    truncateFile(path, orig_size - 500);

    auto out = runRepair({"-i", path, "--in-place", "--backup"});
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(fs::exists(path + ".bak"));
    size_t recovered = countRows(path);
    EXPECT_GT(recovered, 0u);
    EXPECT_LT(recovered, 1000u);
}

// ============================================================================
// Deep validation
// ============================================================================

TEST_F(RepairTest, Packet_Flat_DeepValid) {
    auto path = testFile("deep_valid.bcsv");
    writeFile(path, PACKET_ROWS, RowCodec::Flat, 0, FileFlags::NONE);
    stripFooter(path);

    auto out = runRepair({"-i", path, "--dry-run", "--json", "--deep"});
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "deep", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "success", "true"))
        << bcsv_test::output_tail(out.stdout_text);
}

// ============================================================================
// Edge cases (lightweight -- small files)
// ============================================================================

TEST_F(RepairTest, EmptyPacketFile) {
    auto path = testFile("empty.bcsv");
    writeFile(path, 0, RowCodec::Flat, 0, FileFlags::NONE);
    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered", "0"))
        << bcsv_test::output_tail(out.stdout_text);
}

TEST_F(RepairTest, EmptyStreamFile) {
    auto path = testFile("empty_stream.bcsv");
    writeFile(path, 0, RowCodec::Flat, 0, FileFlags::STREAM_MODE);
    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered", "0"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "false"))
        << bcsv_test::output_tail(out.stdout_text);
}

TEST_F(RepairTest, HeaderOnlyTruncated) {
    auto path = testFile("header_only.bcsv");
    writeFile(path, 1000, RowCodec::Flat, 0, FileFlags::NONE);
    FileHeader fh;
    Layout layout;
    {
        std::ifstream is(path, std::ios::binary);
        fh.readFromBinary(is, layout);
    }
    truncateFile(path, fh.headerSize());
    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered", "0"))
        << bcsv_test::output_tail(out.stdout_text);
}

TEST_F(RepairTest, NonExistentFile) {
    auto out = runRepair({"-i", testFile("nonexistent_42.bcsv"), "--dry-run", "--json"});
    EXPECT_EQ(out.exit_code, 1) << out.message();
    EXPECT_TRUE(out.stdout_text.find("\"success\": false") != std::string::npos);
}

// ============================================================================
// Argument validation
// ============================================================================

TEST_F(RepairTest, ArgError_MissingInput) {
    const auto out = runRepair({"--dry-run"});
    EXPECT_EQ(out.exit_code, 2) << out.message();
}

TEST_F(RepairTest, ArgError_ConflictingModes) {
    auto path = testFile("dummy.bcsv");
    writeFile(path, 10, RowCodec::Flat, 0, FileFlags::NONE, 64);
    const auto out = runRepair({"-i", path, "-o", "out.bcsv", "--in-place"});
    EXPECT_EQ(out.exit_code, 2) << out.message();
}

TEST_F(RepairTest, ArgError_NoOutputMode) {
    auto path = testFile("dummy2.bcsv");
    writeFile(path, 10, RowCodec::Flat, 0, FileFlags::NONE, 64);
    const auto out = runRepair({"-i", path});
    EXPECT_EQ(out.exit_code, 2) << out.message();
}

// ============================================================================
// JSON output completeness
// ============================================================================

TEST_F(RepairTest, JsonOutputCompleteness) {
    auto path = testFile("json_check.bcsv");
    writeFile(path, 500, RowCodec::Flat, 0, FileFlags::NONE, 64);
    stripFooter(path);

    auto out = dryRunJson(path);
    EXPECT_EQ(out.exit_code, 0) << out.message();
    for (const auto& key : {"input", "file_size", "is_stream_mode", "had_footer",
                             "packets_found", "packets_discarded", "rows_recovered",
                             "rows_recovered_partial", "rows_discarded", "recovery_pct",
                             "had_damage",
                             "bytes_trimmed", "footer_size", "dry_run", "deep",
                             "warnings", "success"}) {
        EXPECT_TRUE(out.stdout_text.find(std::string("\"") + key + "\"") != std::string::npos)
            << "Missing JSON key: " << key;
    }
}

// ============================================================================
// Data integrity after repair (uses small file for fast row-by-row check)
// ============================================================================

TEST_F(RepairTest, Packet_Flat_DataIntegrity) {
    auto path = testFile("data_verify.bcsv");
    writeFile(path, 200, RowCodec::Flat, 0, FileFlags::NONE, 64);
    stripFooter(path);

    auto repaired = testFile("data_verify_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();

    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(repaired)) << reader.getErrorMsg();
    for (size_t i = 0; i < 200; ++i) {
        ASSERT_TRUE(reader.readNext()) << "Failed at row " << i;
        // Spot-check a few columns: INT32[0] (column 42) and FLOAT[0] (column 54)
        EXPECT_EQ(reader.row().get<int32_t>(42), static_cast<int32_t>(i));
        EXPECT_FLOAT_EQ(reader.row().get<float>(54), static_cast<float>(i) * 0.5f);
    }
    EXPECT_FALSE(reader.readNext());
    reader.close();
}

// ============================================================================
// Stream rows larger than the 64KiB/1MiB buffer boundaries
// ============================================================================
// Regression: walkStreamRows()' growAndRefill() returned early when the row
// length fit the buffer capacity, even though the row straddled the current
// buffer boundary — truncating valid stream files at the first boundary.
TEST_F(RepairTest, StreamLargeRowsAcrossBufferBoundaries) {
    Layout layout;
    for (int i = 0; i < 5; ++i) {
        layout.addColumn({"s" + std::to_string(i), ColumnType::STRING});
    }
    constexpr size_t kRows = 12;
    constexpr size_t kStrLen = 60000;   // ~300 KB serialized per row

    auto writeLarge = [&](const std::string& path) {
        WriterFlat<Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true, 0, 64, FileFlags::STREAM_MODE))
            << writer.getErrorMsg();
        for (size_t row = 0; row < kRows; ++row) {
            for (int c = 0; c < 5; ++c) {
                writer.row().set(c, std::string(kStrLen, static_cast<char>('a' + (row % 26))));
            }
            writer.writeRow();
        }
        writer.close();
    };

    auto verifyLarge = [&](const std::string& path, size_t expectedRows) {
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        size_t seen = 0;
        while (reader.readNext()) {
            const char expected = static_cast<char>('a' + (seen % 26));
            for (int c = 0; c < 5; ++c) {
                const auto& s = reader.row().get<std::string>(c);
                ASSERT_EQ(s.size(), kStrLen) << "row " << seen << " col " << c;
                EXPECT_EQ(s.front(), expected);
                EXPECT_EQ(s.back(), expected);
            }
            ++seen;
        }
        EXPECT_EQ(seen, expectedRows);
        reader.close();
    };

    auto path = testFile("stream_large_rows.bcsv");
    writeLarge(path);
    ASSERT_GT(fs::file_size(path), 3u * 1024u * 1024u);

    // dry-run must see every valid row and no damage.
    auto dry = dryRunJson(path);
    EXPECT_EQ(dry.exit_code, 0) << dry.message();
    EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(kRows)))
        << bcsv_test::output_tail(dry.stdout_text);
    EXPECT_TRUE(jsonContains(dry.stdout_text, "had_damage", "false"))
        << bcsv_test::output_tail(dry.stdout_text);

    // copy repair keeps every row.
    auto repaired = testFile("stream_large_rows_repaired.bcsv");
    auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    verifyLarge(repaired, kRows);

    // in-place repair on a copy truncated inside the last row: all earlier
    // rows (including those crossing 1MiB boundaries) are recovered.
    auto inplace = testFile("stream_large_rows_inplace.bcsv");
    fs::copy_file(path, inplace, fs::copy_options::overwrite_existing);
    const auto origSize = fs::file_size(inplace);
    truncateFile(inplace, origSize - 100 * 1024);
    auto dryCut = dryRunJson(inplace);
    EXPECT_EQ(dryCut.exit_code, 0) << dryCut.message();
    EXPECT_TRUE(jsonContains(dryCut.stdout_text, "rows_recovered", std::to_string(kRows - 1)))
        << bcsv_test::output_tail(dryCut.stdout_text);
    EXPECT_TRUE(jsonContains(dryCut.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(dryCut.stdout_text);

    auto ip = runRepair({"-i", inplace, "--in-place", "--backup"});
    EXPECT_EQ(ip.exit_code, 0) << ip.message();
    EXPECT_TRUE(fs::exists(inplace + ".bak"));
    verifyLarge(inplace, kRows - 1);
}

// ============================================================================
// Repaired output path must not alias the input path
// ============================================================================

TEST_F(RepairTest, SamePathOutputRejected) {
    auto path = testFile("same_path.bcsv");
    writeFile(path, 10, RowCodec::Flat, 0, FileFlags::NONE, 64);
    const auto before = fs::file_size(path);

    auto out = runRepair({"-i", path, "-o", path});
    EXPECT_EQ(out.exit_code, 2) << out.message();
    EXPECT_NE(out.stderr_text.find("must differ"), std::string::npos)
        << out.stderr_text;
    EXPECT_EQ(fs::file_size(path), before);
    EXPECT_EQ(countRows(path), 10u);

    // Same file through a lexical variant ("./name").
    std::string variant = (fs::path(path).parent_path() / "." /
                           fs::path(path).filename()).string();
    auto out2 = runRepair({"-i", path, "-o", variant});
    EXPECT_EQ(out2.exit_code, 2) << out2.message();
    EXPECT_EQ(fs::file_size(path), before);
}

// ============================================================================
// bcsvRepair version gate (same Rule A/B as Reader::open)
// ============================================================================

TEST_F(RepairTest, FutureVersionRejected) {
    ASSERT_LT(static_cast<int>(version::MINOR), 255);
    auto path = testFile("future_version.bcsv");
    writeFile(path, 10, RowCodec::Flat, 0, FileFlags::NONE, 64);
    {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(f.is_open());
        const uint8_t newerMinor = static_cast<uint8_t>(version::MINOR + 1);
        f.seekp(13);
        f.write(reinterpret_cast<const char*>(&newerMinor), 1);
        ASSERT_TRUE(f.good());
    }

    auto dry = dryRunJson(path);
    EXPECT_EQ(dry.exit_code, 1) << dry.message();
    EXPECT_TRUE(jsonContains(dry.stdout_text, "success", "false"))
        << bcsv_test::output_tail(dry.stdout_text);
    EXPECT_NE(dry.stdout_text.find("Incompatible file version"), std::string::npos)
        << dry.stdout_text;

    auto repaired = testFile("future_version_repaired.bcsv");
    auto cp = repairCopy(path, repaired);
    EXPECT_EQ(cp.exit_code, 1) << cp.message();
    EXPECT_FALSE(fs::exists(repaired));
}

// ============================================================================
// Output that cannot be written completely
// ============================================================================

// Regression: the footer went into a stream nobody flushed or checked, so a full
// disk gave exit code 0 and a file without a footer. In-place repair on a full
// disk: tests/integration/test_cli_tools.py.
#ifdef __linux__
TEST_F(RepairTest, CopyToAFullDiskFails) {
    if (!fs::exists("/dev/full")) GTEST_SKIP() << "no /dev/full";
    for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
        auto path = testFile("full.bcsv");
        writeFile(path, 5, RowCodec::Flat, 0, flags, 64);
        ASSERT_LT(fs::file_size(path), 8000u);   // stays in the stream buffer until the close
        auto out = runRepair({"-i", path, "-o", "/dev/full", "--json"});
        EXPECT_EQ(out.exit_code, 1) << out.message();
        EXPECT_TRUE(jsonContains(out.stdout_text, "success", "false"))
            << bcsv_test::output_tail(out.stdout_text);
    }
}
#endif  // __linux__

// ============================================================================
// What is lost, and rows an index still reaches
// ============================================================================

namespace {
constexpr size_t kIndexedRows = 5000;   // several 64 KB packets, with every codec
}

TEST_F(RepairTest, DamageBeforeReadablePackets) {
    struct Case { const char* name; size_t level; FileFlags flags; };
    const std::vector<Case> cases = {
        {"packet", 0, FileFlags::NONE},
        {"packet_lz4", 1, FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
        {"packet_lz4_batch", 1, FileFlags::BATCH_COMPRESS},
#endif
#ifdef BCSV_HAS_ZSTD
        {"packet_zstd_batch", 1, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
#endif
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        auto path = testFile(std::string(c.name) + ".bcsv");
        writeFile(path, kIndexedRows, RowCodec::Flat, c.level, c.flags, 64);
        const auto index = readFooter(path).packetIndex();
        ASSERT_GE(index.size(), 4u);
        const size_t kept = static_cast<size_t>(index[1].first_row);
        const size_t behind = kIndexedRows - static_cast<size_t>(index[2].first_row);
        // One damaged byte in the second packet; the footer is intact.
        corruptByte(path, (index[1].byte_offset + index[2].byte_offset) / 2);
        const std::string damaged = readBytes(path);

        // The footer says how much is lost.
        auto dry = runRepair({"-i", path, "--dry-run", "--json"});
        EXPECT_EQ(dry.exit_code, 0) << dry.message();
        EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(kept) + ","))
            << bcsv_test::output_tail(dry.stdout_text);
        EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_discarded",
                                 std::to_string(kIndexedRows - kept) + ",")) << dry.stdout_text;
        EXPECT_FALSE(jsonContains(dry.stdout_text, "recovery_pct", "100")) << dry.stdout_text;
        EXPECT_TRUE(jsonContains(dry.stdout_text, "packets_discarded",
                                 std::to_string(index.size() - 1) + ",")) << dry.stdout_text;
        if (c.flags != FileFlags::NONE) {   // one block: the damage shows when it is decompressed
            EXPECT_NE(dry.stdout_text.find(": packet "), std::string::npos) << dry.stdout_text;
        }
        EXPECT_NE(dry.stdout_text.find("can still be read by index"), std::string::npos)
            << dry.stdout_text;

        // They really can be: that is what an in-place repair would destroy.
        {
            ReaderDirectAccess<Layout> reader;
            ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
            ASSERT_TRUE(reader.read(kIndexedRows - behind)) << reader.getErrorMsg();
            ASSERT_TRUE(reader.read(kIndexedRows - 1)) << reader.getErrorMsg();
        }
        auto refused = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(refused.exit_code, 1) << refused.message();
        EXPECT_NE(refused.stderr_text.find("--backup"), std::string::npos) << refused.stderr_text;
        EXPECT_EQ(readBytes(path), damaged);

        auto done = runRepair({"-i", path, "--in-place", "--backup"});
        EXPECT_EQ(done.exit_code, 0) << done.message();
        EXPECT_EQ(readBytes(path + ".bak"), damaged);
        verifyRepairedFile(path, kept);
        EXPECT_EQ(readFooter(path).rowCount(), kept);

        // Without the footer nobody can know what followed the damage.
        fs::copy_file(path + ".bak", path, fs::copy_options::overwrite_existing);
        stripFooter(path);
        auto unknown = runRepair({"-i", path, "--dry-run", "--json"});
        EXPECT_TRUE(jsonContains(unknown.stdout_text, "rows_discarded", "null")) << unknown.stdout_text;
        EXPECT_TRUE(jsonContains(unknown.stdout_text, "recovery_pct", "null")) << unknown.stdout_text;
        const std::string stripped = readBytes(path);
        auto again = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(again.exit_code, 1) << again.message();
        EXPECT_NE(again.stderr_text.find("an unknown number of rows"), std::string::npos) << again.stderr_text;
        EXPECT_EQ(readBytes(path), stripped);
        const auto backed = runRepair({"-i", path, "--in-place", "--backup"});
        EXPECT_EQ(backed.exit_code, 0) << backed.message();
        verifyRepairedFile(path, kept);
    }
}

namespace {
struct FileKind { const char* name; size_t level; FileFlags flags; };
const std::vector<FileKind> kFileKinds = {
    {"packet", 0, FileFlags::NONE},
    {"packet_lz4", 1, FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
    {"packet_lz4_batch", 1, FileFlags::BATCH_COMPRESS},
#endif
    {"stream", 0, FileFlags::STREAM_MODE},
    {"stream_lz4", 1, FileFlags::STREAM_MODE},
};
}

// The new footer counts the rows that the reader delivers, also if a packet is gone or doubled.
TEST_F(RepairTest, MissingOrDoubledPacket) {
    for (const auto& kind : kFileKinds) {
        if (kind.flags == FileFlags::STREAM_MODE) continue;
        SCOPED_TRACE(kind.name);
        auto path = testFile("chain.bcsv"), repaired = testFile("chain_repaired.bcsv");
        writeFile(path, kIndexedRows, RowCodec::Flat, kind.level, kind.flags, 64);
        const auto index = readFooter(path).packetIndex();
        ASSERT_GE(index.size(), 4u);
        const std::string whole = readBytes(path);
        const size_t from = index[1].byte_offset, to = index[2].byte_offset;
        for (size_t resume : {to, from}) {   // behind packet 1: packet 2, or packet 1 again
            const size_t end = resume == to ? from : to;
            std::ofstream(path, std::ios::binary) << whole.substr(0, end) << whole.substr(resume);
            const std::string rows = std::to_string(resume == to ? index[1].first_row : index[2].first_row);
            const auto dry = dryRunJson(path);
            EXPECT_TRUE(jsonContains(dry.stdout_text, "had_damage", "true"))
                << bcsv_test::output_tail(dry.stdout_text);
            EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", rows + ","))
                << bcsv_test::output_tail(dry.stdout_text);
            expectRefusedInPlace(path);
            const auto rep = repairCopy(path, repaired);
            ASSERT_EQ(rep.exit_code, 0) << rep.message();
            verifyRepairedFile(repaired, std::stoul(rows));
        }
    }
}

// A damaged row length can make every packet behind it look like one that the end of
// the file cuts. The rows of that packet were kept, wrong ones too, with a new checksum.
TEST_F(RepairTest, DamagedRowLengthIsNotACutPacket) {
    Layout layout;
    layout.addColumn({"i", ColumnType::INT32});
    layout.addColumn({"s", ColumnType::STRING});
    auto text = [](int i) { return "text " + std::to_string(i / 3 * 104729); };   // with repeats
    auto write = [&](auto&& writer, const std::string& path, size_t level, FileFlags flags) {
        ASSERT_TRUE(writer.open(path, true, level, 64, flags)) << writer.getErrorMsg();
        for (int i = 0; i < 45; ++i) {
            writer.row().set(0, int32_t{i / 3});
            writer.row().set(1, text(i));
            writer.writeRow();
            if (i % 15 == 14) writer.flush();
        }
        writer.close();
    };
    for (size_t level : {0u, 1u}) {
        for (bool zoh : {false, true}) {
            const auto path = testFile("lengths.bcsv"), repaired = testFile("lengths_repaired.bcsv");
            if (zoh) write(WriterZoH<Layout>(layout), path, level, FileFlags::ZERO_ORDER_HOLD);
            else     write(WriterFlat<Layout>(layout), path, level, FileFlags::NONE);
            const std::string whole = readBytes(path);
            const auto index = readFooter(path).packetIndex();
            size_t at = index[1].byte_offset + sizeof(PacketHeader);
            for (int row = 0; row < 15; ++row) {
                uint64_t length = 0;
                const size_t prefix = vleDecode<uint64_t, true>(length, whole.data() + at, whole.size() - at);
                for (int value : {0, 1, 8, 0xA1, 0xFA, static_cast<unsigned char>(whole[at]) ^ 0x10}) {
                    SCOPED_TRACE("level " + std::to_string(level) + (zoh ? " zoh" : " flat") + ", row "
                                 + std::to_string(row) + ", length byte " + std::to_string(value));
                    if (static_cast<unsigned char>(whole[at]) == value) continue;
                    std::string damaged = whole;
                    damaged[at] = static_cast<char>(value);
                    std::ofstream(path, std::ios::binary) << damaged;
                    const auto rep = repairCopy(path, repaired);
                    ASSERT_EQ(rep.exit_code, 0) << rep.message();
                    Reader<Layout> reader;
                    ASSERT_TRUE(reader.open(repaired)) << reader.getErrorMsg();
                    int n = 0;
                    for (; reader.readNext(); ++n) {
                        ASSERT_EQ(reader.row().get<int32_t>(0), n / 3) << "row " << n;
                        ASSERT_EQ(reader.row().get<std::string>(1), text(n)) << "row " << n;
                    }
                    EXPECT_EQ(n, 15);
                }
                at += prefix + length;
            }
        }
    }
}

TEST_F(RepairTest, NothingLostIsReportedAsSuch) {
    // Only the footer is missing, or cut.
    for (bool cut : {false, true}) {
        auto path = testFile("only_footer.bcsv");
        writeFile(path, kIndexedRows, RowCodec::Flat, 0, FileFlags::NONE, 64);
        if (cut) truncateFile(path, fs::file_size(path) - 10);
        else     stripFooter(path);
        auto out = dryRunJson(path);
        EXPECT_TRUE(jsonContains(out.stdout_text, "had_footer", "false"))
            << bcsv_test::output_tail(out.stdout_text);
        EXPECT_TRUE(jsonContains(out.stdout_text, "rows_discarded", "0,")) << out.stdout_text;
        EXPECT_TRUE(jsonContains(out.stdout_text, "recovery_pct", "100.0")) << out.stdout_text;
    }
    // A crash inside a row: that row never was complete.
    for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
        auto path = testFile("cut_row.bcsv");
        writeFile(path, 100, RowCodec::Flat, 0, flags, 64);
        if (flags == FileFlags::NONE) openLastPacket(path);
        truncateFile(path, fs::file_size(path) - 20);
        auto out = dryRunJson(path);
        EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered", "99,")) << out.stdout_text;
        EXPECT_TRUE(jsonContains(out.stdout_text, "rows_discarded", "0,")) << out.stdout_text;
    }
}

TEST_F(RepairTest, StreamDamageInTheMiddleLosesAnUnknownNumberOfRows) {
    auto path = testFile("stream_middle.bcsv");
    writeFile(path, 500, RowCodec::Flat, 0, FileFlags::STREAM_MODE);
    corruptByte(path, fs::file_size(path) / 2);
    auto out = dryRunJson(path);
    EXPECT_TRUE(jsonContains(out.stdout_text, "had_damage", "true"))
        << bcsv_test::output_tail(out.stdout_text);
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_discarded", "null")) << out.stdout_text;
    EXPECT_TRUE(jsonContains(out.stdout_text, "recovery_pct", "null")) << out.stdout_text;
}

#ifdef BCSV_HAS_BATCH_CODEC
TEST_F(RepairTest, CutBatchPacketLosesAnUnknownNumberOfRows) {
    auto path = testFile("batch_cut.bcsv");
    writeFile(path, kIndexedRows, RowCodec::Flat, 1, FileFlags::BATCH_COMPRESS, 64);
    const auto index = readFooter(path).packetIndex();
    stripFooter(path);
    truncateFile(path, fs::file_size(path) - 30);
    auto out = dryRunJson(path);
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_recovered",
                             std::to_string(index.back().first_row) + ",")) << out.stdout_text;
    EXPECT_TRUE(jsonContains(out.stdout_text, "rows_discarded", "null")) << out.stdout_text;
    EXPECT_TRUE(jsonContains(out.stdout_text, "recovery_pct", "null")) << out.stdout_text;
}
#endif

// ============================================================================
// In-place details
// ============================================================================

TEST_F(RepairTest, BackupDoesNotOverwriteAnOlderBackup) {
    auto path = testFile("twice.bcsv");
    writeFile(path, 500, RowCodec::Flat, 0, FileFlags::NONE, 64);
    stripFooter(path);
    const std::string original = readBytes(path);

    const auto backed = runRepair({"-i", path, "--in-place", "--backup"});
    ASSERT_EQ(backed.exit_code, 0) << backed.message();
    const std::string repaired = readBytes(path);
    auto again = runRepair({"-i", path, "--in-place", "--backup", "--json"});
    ASSERT_EQ(again.exit_code, 0) << again.message();
    EXPECT_EQ(readBytes(path + ".bak"), original);
    EXPECT_EQ(readBytes(path + ".bak.1"), repaired);
    EXPECT_NE(again.stdout_text.find("twice.bcsv.bak.1"), std::string::npos) << again.stdout_text;
}

TEST_F(RepairTest, InPlaceLeavesAValidFileAsItIs) {
    for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
        auto path = testFile("valid.bcsv");
        writeFile(path, kIndexedRows, RowCodec::Flat, 0, flags, 64);
        const std::string before = readBytes(path);
        const auto written = fs::last_write_time(path);
        const auto out = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(out.exit_code, 0) << out.message();
        EXPECT_EQ(readBytes(path), before);
        EXPECT_EQ(fs::last_write_time(path), written);
    }
}

// ============================================================================
// Zero bytes a crash left behind the data
// ============================================================================

// A record of length 0 is a "same as before" of a zero-order-hold file. Regression:
// in the other files the repair counted every zero byte as a row, reported no
// damage, and the reader then failed on the repaired file.
TEST_F(RepairTest, ZeroFillIsNotRows) {
    constexpr size_t kRows = 300;
    for (auto codec : {RowCodec::Flat, RowCodec::Delta}) {
        for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
            for (size_t level : {0u, 1u}) {
                SCOPED_TRACE(std::to_string(static_cast<int>(codec)) + " level " + std::to_string(level)
                             + (flags == FileFlags::STREAM_MODE ? " stream" : " packet"));
                auto path = testFile("zeros.bcsv");
                writeFile(path, kRows, codec, level, flags);
                if (flags == FileFlags::NONE) openLastPacket(path);
                appendZeros(path, 4096);

                auto dry = dryRunJson(path);
                EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(kRows) + ","))
                    << bcsv_test::output_tail(dry.stdout_text);
                EXPECT_TRUE(jsonContains(dry.stdout_text, "had_damage", "true"))
                    << bcsv_test::output_tail(dry.stdout_text);

                auto repaired = testFile("zeros_repaired.bcsv");
                const auto rep = repairCopy(path, repaired);
                EXPECT_EQ(rep.exit_code, 0) << rep.message();
                verifyRepairedFile(repaired, kRows);
            }
        }
    }
}

TEST_F(RepairTest, ZeroFillInAZeroOrderHoldFileIsReported) {
    constexpr size_t kRows = 300;
    for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
        auto path = testFile("zoh_zeros.bcsv");
        writeFile(path, kRows, RowCodec::ZoH, 0, flags);
        if (flags == FileFlags::NONE) openLastPacket(path);
        const std::string before = readBytes(path);
        EXPECT_EQ(dryRunJson(path).stdout_text.find("only repeat the row before"), std::string::npos);

        // Repeats and zero fill look the same: keep them, and say so.
        appendZeros(path, 4096);
        auto dry = dryRunJson(path);
        EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(kRows + 4096) + ","));
        EXPECT_NE(dry.stdout_text.find("only repeat the row before"), std::string::npos)
            << dry.stdout_text;
        auto repaired = testFile("zoh_zeros_repaired.bcsv");
        const auto rep = repairCopy(path, repaired);
        EXPECT_EQ(rep.exit_code, 0) << rep.message();
        verifyRepairedFile(repaired, kRows + 4096);
    }
}

// The file ends, or zero bytes start, at every byte of the last two rows of the open
// packet, of its end marker and of its checksum. Regressions: all rows of the packet were
// dropped if zeros had replaced the end marker or the checksum; and a row that cannot be
// decoded was kept, with the zeros behind it as repeats in a zero-order-hold file.
TEST_F(RepairTest, RepairKeepsTheRowsThatTheReaderDelivers) {
    constexpr int kRows = 40;
    Layout layout;
    layout.addColumn({"i", ColumnType::INT32});
    layout.addColumn({"s", ColumnType::STRING});
    auto write = [&](auto&& writer, const std::string& path, size_t level, FileFlags flags) {
        ASSERT_TRUE(writer.open(path, true, level, 64, flags)) << writer.getErrorMsg();
        for (int i = 0; i < kRows; ++i) {
            writer.row().set(0, int32_t{i * 7919 + 1});
            writer.row().set(1, "text " + std::to_string(i * 104729));
            writer.writeRow();
            if (i == kRows / 2) writer.flush();   // a complete packet in front
        }
        writer.close();
    };
    // The rows, and whether they end with an error.
    auto read = [&](const std::string& path) {
        std::pair<std::vector<std::string>, bool> result;
        Reader<Layout> reader;
        EXPECT_TRUE(reader.open(path)) << reader.getErrorMsg();
        try {
            while (reader.readNext()) {
                result.first.push_back(std::to_string(reader.row().get<int32_t>(0)) + reader.row().get<std::string>(1));
            }
        } catch (const std::exception&) {
            result.second = true;
        }
        return result;
    };
    for (size_t level : {0u, 1u}) {
        for (auto codec : {RowCodec::Flat, RowCodec::ZoH, RowCodec::Delta, RowCodec::DeltaSparse}) {
            const auto path = testFile("full.bcsv");
            switch (codec) {
                case RowCodec::Flat:  write(WriterFlat<Layout>(layout), path, level, FileFlags::NONE); break;
                case RowCodec::ZoH:   write(WriterZoH<Layout>(layout), path, level, FileFlags::ZERO_ORDER_HOLD); break;
                case RowCodec::Delta: write(WriterDelta<Layout>(layout), path, level, FileFlags::DELTA_ENCODING); break;
                case RowCodec::DeltaSparse: write(WriterDeltaSparse<Layout>(layout), path, level, FileFlags::NONE); break;
            }
            stripFooter(path);
            const std::string whole = readBytes(path);
            constexpr size_t kPacketEnd = 5 + sizeof(uint64_t);   // end marker, checksum
            for (size_t missing = 1; missing <= kPacketEnd + 40; ++missing) {
                for (size_t zeros : {0u, 300u}) {
                    SCOPED_TRACE("level " + std::to_string(level) + ", row codec " + std::to_string(static_cast<int>(codec))
                                 + ", " + std::to_string(missing) + " bytes missing, " + std::to_string(zeros) + " zeros");
                    const auto cut = testFile("cut.bcsv"), repaired = testFile("repaired.bcsv");
                    std::ofstream(cut, std::ios::binary) << whole.substr(0, whole.size() - missing) << std::string(zeros, '\0');
                    auto expected = read(cut);
                    if (missing <= kPacketEnd) {
                        ASSERT_GE(expected.first.size(), static_cast<size_t>(kRows));
                    }
                    const auto rep = repairCopy(cut, repaired);
                    ASSERT_EQ(rep.exit_code, 0) << rep.message();
                    const auto kept = read(repaired);
                    EXPECT_FALSE(kept.second) << "the repaired file cannot be read";
                    // A row whose last bytes are among the zeros may have lost its end: the repair drops it.
                    if (zeros > 0 && codec != RowCodec::ZoH && kept.first.size() < expected.first.size()) expected.first.pop_back();
                    EXPECT_TRUE(kept.first == expected.first)
                        << kept.first.size() << " rows, the reader delivers " << expected.first.size();
                }
            }
        }
    }
}

// Zero bytes at the end of the file are no excuse for a packet that is damaged.
TEST_F(RepairTest, DamagedPacketInFrontOfZeroFillIsNotKept) {
    auto path = testFile("damaged_zeros.bcsv");
    writeFile(path, kIndexedRows, RowCodec::Flat, 0, FileFlags::NONE, 64);
    const auto index = readFooter(path).packetIndex();
    ASSERT_GE(index.size(), 3u);
    stripFooter(path);
    truncateFile(path, fs::file_size(path) - 4);   // within the checksum
    appendZeros(path, 300);
    const std::string crashed = readBytes(path);
    for (const auto& packet : {index[1], index.back()}) {
        std::ofstream(path, std::ios::binary) << crashed;
        corruptByte(path, packet.byte_offset + sizeof(PacketHeader) + 100);
        expectRefusedInPlace(path);
        const auto dry = dryRunJson(path);
        EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(packet.first_row) + ","))
            << bcsv_test::output_tail(dry.stdout_text);
    }
    std::ofstream(path, std::ios::binary) << crashed;
    const auto out = runRepair({"-i", path, "--in-place"});
    EXPECT_EQ(out.exit_code, 0) << out.message();
    verifyRepairedFile(path, kIndexedRows);
}

// A packet cannot start with a repeat: zeros right behind a packet header are
// not rows, in a zero-order-hold file neither.
TEST_F(RepairTest, ZeroFillBehindAPacketHeaderIsNotRows) {
    auto path = testFile("zoh_header.bcsv");
    writeFile(path, kIndexedRows, RowCodec::ZoH, 0, FileFlags::NONE, 64);
    const auto last = readFooter(path).packetIndex().back();
    ASSERT_GT(last.first_row, 0u);
    truncateFile(path, last.byte_offset + sizeof(PacketHeader));
    appendZeros(path, 4096);

    auto dry = dryRunJson(path);
    EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(last.first_row) + ","))
        << dry.stdout_text;
    auto repaired = testFile("zoh_header_repaired.bcsv");
    const auto rep = repairCopy(path, repaired);
    EXPECT_EQ(rep.exit_code, 0) << rep.message();
    verifyRepairedFile(repaired, static_cast<size_t>(last.first_row));
}

// Regression: the walk refilled its 1 MB buffer only after a row with data, so a
// run of repeats up to the end of the buffer ended it there and the rest of a
// valid file was cut off.
TEST_F(RepairTest, StreamZoHLongConstantRunAcrossBufferBoundaries) {
    constexpr size_t kRepeats = 2'500'000;
    auto path = testFile("constant.bcsv");
    Layout layout;
    layout.addColumn({"x", ColumnType::INT32});
    WriterZoH<Layout> writer(layout);
    ASSERT_TRUE(writer.open(path, true, 0, 64, FileFlags::STREAM_MODE | FileFlags::ZERO_ORDER_HOLD))
        << writer.getErrorMsg();
    writer.row().set(0, int32_t{1});
    for (size_t i = 0; i < kRepeats; ++i) writer.writeRow();
    writer.row().set(0, int32_t{2});
    writer.writeRow();
    writer.close();
    ASSERT_GT(fs::file_size(path), 2u * 1024 * 1024);

    auto dry = dryRunJson(path);
    EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_recovered", std::to_string(kRepeats + 1) + ","))
        << bcsv_test::output_tail(dry.stdout_text);
    EXPECT_TRUE(jsonContains(dry.stdout_text, "had_damage", "false"))
        << bcsv_test::output_tail(dry.stdout_text);
}

// ============================================================================
// In place, without a backup: no rows are lost
// ============================================================================

// Regression: one flipped header bit makes the packets unreadable for the repair,
// which then replaced an intact file by an empty one and reported success.
TEST_F(RepairTest, HeaderDamageInPlaceLosesNothing) {
    for (const auto& kind : kFileKinds) {
        const bool stream = kind.flags == FileFlags::STREAM_MODE;
        const bool batch = kind.flags == FileFlags::BATCH_COMPRESS;
        for (auto codec : {RowCodec::ZoH, RowCodec::Delta}) {
            for (bool crashed : {false, true}) {
                auto path = testFile("original.bcsv");
                writeFile(path, 600, codec, kind.level, kind.flags, 64);
                if (crashed) {
                    if (batch)       stripFooter(path);
                    else if (stream) truncateFile(path, fs::file_size(path) - 1);
                    else             openLastPacket(path);
                }
                const std::string original = readBytes(path);
                // Without the flipped bit the repair works in place.
                const auto clean = runRepair({"-i", path, "--in-place"});
                ASSERT_EQ(clean.exit_code, 0) << clean.message();
                const size_t rows = countRows(path);
                ASSERT_GE(rows, 599u);

                // Compression level, flags, number of columns, packet size.
                for (int bit = 15 * 8; bit < 24 * 8; ++bit) {
                    SCOPED_TRACE(std::string(kind.name) + (codec == RowCodec::ZoH ? " zoh" : " delta")
                                 + (crashed ? " crashed" : "") + " byte " + std::to_string(bit / 8)
                                 + " bit " + std::to_string(bit % 8));
                    std::ofstream(path, std::ios::binary) << original;
                    flipBit(path, bit / 8, bit % 8);
                    const std::string damaged = readBytes(path);
                    const auto out = runRepair({"-i", path, "--in-place"});
                    if (out.exit_code == 0) {   // the repair does not depend on this bit
                        flipBit(path, bit / 8, bit % 8);
                        EXPECT_EQ(countRows(path), rows);
                    } else {
                        EXPECT_TRUE(readBytes(path) == damaged) << "the file was modified";
                        EXPECT_FALSE(out.stderr_text.empty());
                    }
                }
            }
        }
    }
}

// A stream file has no footer that says how many rows it held. Regression: a small
// row with a damaged length behind a large one was taken for a cut last row.
TEST_F(RepairTest, DamagedStreamRowLengthIsNotACutRow) {
    auto path = testFile("length.bcsv");
    Layout layout;
    layout.addColumn({"s", ColumnType::STRING});
    WriterFlat<Layout> writer(layout);
    ASSERT_TRUE(writer.open(path, true, 0, 64, FileFlags::STREAM_MODE));
    writer.row().set(0, std::string(20000, 'x'));
    writer.writeRow();
    writer.flush();
    const auto second = [&] {
        const size_t first = headerSizeOf(path);
        std::ifstream is(path, std::ios::binary);
        is.seekg(static_cast<std::streamoff>(first));
        uint64_t length = 0;
        const size_t prefix = vleDecode<uint64_t, true>(is, length);
        return first + prefix + length + sizeof(uint32_t);
    }();
    writer.row().set(0, std::string("small"));
    for (int i = 0; i < 100; ++i) writer.writeRow();
    writer.close();
    {   // the second row now claims to be longer than the rest of the file
        uint64_t length = 0;
        const size_t prefix = vleEncode<uint64_t, true>(uint64_t{16000}, &length, sizeof(length));
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(second));
        f.write(reinterpret_cast<const char*>(&length), static_cast<std::streamsize>(prefix));
    }
    const auto dry = dryRunJson(path);
    EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_discarded", "null"))
        << bcsv_test::output_tail(dry.stdout_text);
    expectRefusedInPlace(path);
}

// Regression: the repair gave the file an index, against the flag in its header.
TEST_F(RepairTest, NoFileIndexStaysWithoutAnIndex) {
    for (const auto& kind : kFileKinds) {
        if (kind.flags == FileFlags::STREAM_MODE) continue;
        SCOPED_TRACE(kind.name);
        auto path = testFile("noindex.bcsv");
        writeFile(path, 600, RowCodec::Flat, kind.level, kind.flags | FileFlags::NO_FILE_INDEX, 64);
        const std::string original = readBytes(path);
        ASSERT_TRUE(readFooter(path).packetIndex().empty());

        const auto kept = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(kept.exit_code, 0) << kept.message();
        EXPECT_TRUE(readBytes(path) == original) << "a valid file was modified";
        stripFooter(path);
        const auto rebuilt = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(rebuilt.exit_code, 0) << rebuilt.message();
        EXPECT_TRUE(readBytes(path) == original);
    }
}

// What a crash leaves is repaired in place as long as no complete row is lost.
TEST_F(RepairTest, CrashedFilesAreRepairedInPlace) {
    for (const auto& kind : kFileKinds) {
        if (kind.flags == FileFlags::STREAM_MODE) continue;
        const bool batch = kind.flags == FileFlags::BATCH_COMPRESS;
        for (const char* end : {"packet header", "first row", "zeros", "zeros behind packet header"}) {
            SCOPED_TRACE(std::string(kind.name) + ", ends with " + end);
            auto path = testFile("crashed.bcsv");
            writeFile(path, kIndexedRows, RowCodec::Flat, kind.level, kind.flags, 64);
            const auto last = readFooter(path).packetIndex().back();
            ASSERT_GT(last.first_row, 0u);
            const std::string what = end;
            if (what == "first row" && batch) continue;   // see BatchPacketCutByACrashIsRepairedInPlace
            const size_t behind = what == "zeros" ? 0 : sizeof(PacketHeader);
            truncateFile(path, last.byte_offset + behind + (what == "first row" ? 20 : 0));
            if (what.starts_with("zeros")) appendZeros(path, 4096);

            auto out = runRepair({"-i", path, "--in-place"});
            EXPECT_EQ(out.exit_code, 0) << out.message();
            verifyRepairedFile(path, static_cast<size_t>(last.first_row));
        }
    }
}

// Zero bytes behind a row: what a power loss leaves. Delta files have no repeats, and
// an uncompressed flat file shows that it is one.
TEST_F(RepairTest, ZeroFillBehindARowIsRepairedInPlace) {
    for (const auto& kind : kFileKinds) {
        if (kind.flags == FileFlags::BATCH_COMPRESS) continue;
        for (auto codec : {RowCodec::Flat, RowCodec::Delta}) {
            if (codec == RowCodec::Flat && kind.level > 0) continue;
            SCOPED_TRACE(std::string(kind.name) + (codec == RowCodec::Flat ? " flat" : " delta"));
            auto path = testFile("zero_fill.bcsv");
            writeFile(path, 300, codec, kind.level, kind.flags);
            if (kind.flags == FileFlags::NONE) openLastPacket(path);
            appendZeros(path, 4096);
            const auto dry = dryRunJson(path);
            EXPECT_TRUE(jsonContains(dry.stdout_text, "rows_discarded", "0,"))
                << bcsv_test::output_tail(dry.stdout_text);
            auto out = runRepair({"-i", path, "--in-place"});
            EXPECT_EQ(out.exit_code, 0) << out.message();
            verifyRepairedFile(path, 300);
        }
    }
}

#ifdef BCSV_HAS_BATCH_CODEC
TEST_F(RepairTest, BatchPacketCutByACrashIsRepairedInPlace) {
    auto path = testFile("batch_crash.bcsv");
    writeFile(path, kIndexedRows, RowCodec::Flat, 1, FileFlags::BATCH_COMPRESS, 64);
    const auto footer = readFooter(path);
    const auto& index = footer.packetIndex();
    ASSERT_GE(index.size(), 3u);
    const uint64_t last = index.back().byte_offset;
    const uint64_t end = fs::file_size(path) - footer.encodedSize();
    const std::string whole = readBytes(path);
    auto restore = [&](uint64_t bytes) {
        std::ofstream(path, std::ios::binary) << whole.substr(0, static_cast<size_t>(bytes));
    };
    for (uint64_t bytes : {last + 17, last + 24, (last + end) / 2, end - 9, end - 8, end - 1}) {
        SCOPED_TRACE(std::to_string(bytes - last) + " of " + std::to_string(end - last) + " bytes");
        restore(bytes);
        auto out = runRepair({"-i", path, "--in-place", "--json"});
        EXPECT_EQ(out.exit_code, 0) << out.message();
        EXPECT_TRUE(jsonContains(out.stdout_text, "rows_discarded", "null"))
            << bcsv_test::output_tail(out.stdout_text);
        verifyRepairedFile(path, static_cast<size_t>(index.back().first_row));
    }

    // A damaged size makes a complete packet look cut. Every bit of both sizes of the
    // first, a middle and the last packet; without a footer, with a part of it, and
    // with the last packet really cut.
    for (uint64_t bytes : {end, end + 30, (last + end) / 2}) {
        for (size_t packet : {size_t{0}, index.size() / 2, index.size() - 1}) {
            for (int bit = 0; bit < 64; ++bit) {
                SCOPED_TRACE("file of " + std::to_string(bytes) + " bytes, packet " + std::to_string(packet)
                             + ", bit " + std::to_string(bit));
                restore(bytes);
                const auto at = index[packet].byte_offset + sizeof(PacketHeader) + bit / 8;
                flipBit(path, at, bit % 8);
                const std::string damaged = readBytes(path);
                if (runRepair({"-i", path, "--in-place"}).exit_code == 0) {
                    // The damaged packet was kept as it is, or is the one that was cut.
                    const bool cut = bytes < end;
                    if (!cut || at < last) flipBit(path, at, bit % 8);
                    verifyRepairedFile(path, cut ? static_cast<size_t>(index.back().first_row) : kIndexedRows);
                } else {
                    EXPECT_TRUE(readBytes(path) == damaged) << "the file was modified";
                }
            }
        }
    }
}
#endif

TEST_F(RepairTest, UnknownOrTotalLossInPlaceNeedsABackup) {
    // The only packet is cut: nothing of a batch packet, or of a first row, is left.
    for (const auto& kind : kFileKinds) {
        SCOPED_TRACE(kind.name);
        auto path = testFile("total.bcsv");
        writeFile(path, 50, RowCodec::Flat, kind.level, kind.flags, 64);
        const bool batch = kind.flags == FileFlags::BATCH_COMPRESS;
        truncateFile(path, batch ? fs::file_size(path) * 2 / 3
                                 : headerSizeOf(path) + 60);
        expectRefusedInPlace(path);
        const std::string before = readBytes(path);
        const auto out = runRepair({"-i", path, "--in-place", "--backup"});
        EXPECT_EQ(out.exit_code, 0) << out.message();
        EXPECT_TRUE(readBytes(path + ".bak") == before);
        fs::remove(path + ".bak");
        verifyRepairedFile(path, 0);
    }
    // Repeats look like zero fill once the header lost its zero-order-hold flag.
    for (auto flags : {FileFlags::NONE, FileFlags::STREAM_MODE}) {
        auto path = testFile("constant.bcsv");
        Layout layout;
        layout.addColumn({"x", ColumnType::INT32});
        WriterZoH<Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true, 0, 64, flags | FileFlags::ZERO_ORDER_HOLD));
        writer.row().set(0, int32_t{1});
        for (int i = 0; i < 100; ++i) writer.writeRow();
        writer.close();
        if (flags == FileFlags::NONE) openLastPacket(path);
        flipBit(path, 16, 0);   // the header checksum of 1.6 finds this
        const std::string before = readBytes(path);
        const auto out = runRepair({"-i", path, "--in-place"});
        EXPECT_EQ(out.exit_code, 1) << out.message();
        EXPECT_TRUE(readBytes(path) == before);
    }
    // A damaged last packet of a closed file: the footer says how many rows it has.
    auto path = testFile("last.bcsv");
    writeFile(path, 600, RowCodec::Flat, 0, FileFlags::NONE, 64);
    corruptByte(path, readFooter(path).packetIndex().back().byte_offset + 100);
    expectRefusedInPlace(path);
}
