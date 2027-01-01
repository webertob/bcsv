/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file zstd_packets_test.cpp
 * @brief Files with ZSTD_COMPRESS: what is in them, what damages them, and how a build without zstd refuses them.
 *
 * Crash recovery, footer rebuild and repair run with zstd in unclosed_file_test.cpp and repair_test.cpp,
 * rows that fail in failed_row_test.cpp.
 */

#ifdef BCSV_HAS_BATCH_CODEC

#include "support/byte_strings.hpp"
#include "support/header_bytes.hpp"
#include "test_temp_utils.h"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;
using bcsv_test::hex;

constexpr FileFlags LZ4_BATCH  = FileFlags::BATCH_COMPRESS;
constexpr FileFlags ZSTD_BATCH = FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS;
constexpr size_t    FLAGS_OFFSET = 16;

class ZstdPacketsTest : public ::testing::Test {
protected:
    fs::path file(const char* name) const { return dir_.path() / name; }

private:
    bcsv_test::ScopedTempDir dir_{"zstd_packets"};
};

#ifdef BCSV_HAS_ZSTD

int64_t     idOf(size_t i) { return static_cast<int64_t>(i * i); }
std::string textOf(size_t i) { return "text " + std::to_string(i * 7919); }

template<typename WriterT>
void write(const fs::path& path, FileFlags flags, size_t level, size_t rows) {
    WriterT writer(Layout({{"id", ColumnType::INT64}, {"text", ColumnType::STRING}}));
    ASSERT_TRUE(writer.open(path, true, level, 64, flags)) << writer.getErrorMsg();
    for (size_t i = 0; i < rows; ++i) {
        writer.row().set(0, idOf(i));
        writer.row().set(1, textOf(i));
        writer.writeRow();
    }
    writer.close();
}

struct ReadResult {
    size_t      rows = 0;   ///< read before the end or the error; all of them have the right values
    std::string error;
};

ReadResult readRows(const fs::path& path) {
    ReadResult result;
    Reader<Layout> reader;
    if (!reader.open(path)) {
        result.error = reader.getErrorMsg();
        return result;
    }
    result.error = bcsv_test::errorOf([&] {
        while (reader.readNext()) {
            EXPECT_EQ(reader.row().get<int64_t>(0), idOf(result.rows));
            EXPECT_EQ(reader.row().get<std::string>(1), textOf(result.rows));
            ++result.rows;
        }
    });
    return result;
}

FileFooter footerOf(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    FileFooter footer;
    EXPECT_TRUE(footer.read(in));
    return footer;
}

// A request for zstd that is silently not met returns the right values too, so look into the file.
TEST_F(ZstdPacketsTest, EveryPacketIsAZstdFrame) {
    constexpr size_t ROWS = 20'000;
    const fs::path path = file("zstd.bcsv");
    const auto check = [&]<typename WriterT>(size_t level, uint64_t rowCodecFlag) {
        SCOPED_TRACE("level " + std::to_string(level) + ", row codec flag " + std::to_string(rowCodecFlag));
        write<WriterT>(path, ZSTD_BATCH, level, ROWS);
        const Bytes bytes = readFile(path);
        EXPECT_EQ(loadLE(bytes, FLAGS_OFFSET, 2), 0x0088u | rowCodecFlag);
        const FileFooter footer = footerOf(path);
        ASSERT_GE(footer.packetIndex().size(), 3u);
        for (const auto& packet : footer.packetIndex()) {
            EXPECT_EQ(loadLE(bytes, packet.byte_offset + sizeof(PacketHeader) + 8, 4), 0xFD2FB528u);
        }
        const ReadResult read = readRows(path);
        EXPECT_EQ(read.rows, ROWS);
        EXPECT_EQ(read.error, "");

        ReaderDirectAccess<Layout> direct;
        ASSERT_TRUE(direct.open(path)) << direct.getErrorMsg();
        for (const size_t row : {ROWS - 1, size_t{0}, ROWS / 2}) {
            ASSERT_TRUE(direct.read(row)) << direct.getErrorMsg();
            EXPECT_EQ(direct.row().get<int64_t>(0), idOf(row));
        }
    };
    for (size_t level = 1; level <= 9; ++level) check.operator()<WriterDelta<Layout>>(level, 0x0010);
    check.operator()<WriterFlat<Layout>>(1, 0x0000);
    check.operator()<WriterZoH<Layout>>(1, 0x0001);
}

TEST_F(ZstdPacketsTest, Lz4StaysTheDefault) {
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    ASSERT_TRUE(writer.open(file("default.bcsv"), true));
    EXPECT_EQ(writer.fileFlags() & ZSTD_BATCH, LZ4_BATCH);
}

TEST_F(ZstdPacketsTest, NoDamageGivesWrongRows) {
    constexpr size_t ROWS = 40;
    const fs::path path = file("small.bcsv"), damaged = file("damaged.bcsv");
    write<WriterFlat<Layout>>(path, ZSTD_BATCH, 3, ROWS);
    const Bytes good = readFile(path);
    const auto packet = static_cast<size_t>(footerOf(path).packetIndex()[0].byte_offset);
    const size_t end = packet + sizeof(PacketHeader) + 8 + loadLE(good, packet + sizeof(PacketHeader) + 4, 4) + 8;

    for (size_t offset = packet; offset < end; ++offset) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            SCOPED_TRACE("offset " + std::to_string(offset) + ", bit " + std::to_string(bit));
            writeFile(damaged, flipBit(good, offset, bit));
            const ReadResult read = readRows(damaged);
            // A few bits of a frame, such as reserved ones, mean nothing: then every row is right.
            EXPECT_EQ(read.rows, read.error.empty() ? ROWS : 0u) << read.error;
        }
        writeFile(damaged, truncate(good, offset));
        EXPECT_EQ(readRows(damaged).rows, 0u) << "cut at " << offset;
    }
}

TEST_F(ZstdPacketsTest, ADamagedPacketEndsTheReadingBehindTheGoodOnes) {
    const fs::path path = file("three.bcsv");
    write<WriterDelta<Layout>>(path, ZSTD_BATCH, 1, 20'000);
    const FileFooter footer = footerOf(path);
    ASSERT_GE(footer.packetIndex().size(), 3u);
    const auto& third = footer.packetIndex()[2];
    writeFile(path, flipBit(readFile(path), third.byte_offset + sizeof(PacketHeader) + 1000, 0));
    const ReadResult read = readRows(path);
    EXPECT_EQ(read.rows, third.first_row);
    EXPECT_NE(read.error, "");
}

/// A frame written by hand: `header` (descriptor, window, content size), then `payload` as one raw block.
ByteBuffer frame(const std::string& header, const ByteBuffer& payload) {
    ByteBuffer out = hex("28B52FFD" + header);
    const auto block = static_cast<uint32_t>(payload.size() << 3 | 1);
    for (int shift : {0, 8, 16}) out.push_back(static_cast<std::byte>(block >> shift));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// docs/FORMAT.md 6, "zstd block". The checksum is right in every case, so only the block can be refused,
// by the sequential reader and by the scan that rebuilds a footer alike.
TEST_F(ZstdPacketsTest, HostileFrames) {
    const fs::path path = file("frame.bcsv");
    write<WriterFlat<Layout>>(path, ZSTD_BATCH, 1, 2);
    const Bytes good = readFile(path);
    const auto sizes = static_cast<size_t>(footerOf(path).packetIndex()[0].byte_offset) + sizeof(PacketHeader);
    ByteBuffer payload(loadLE(good, sizes, 4));
    ASSERT_LT(payload.size(), 100u);
    BlockCodec::decompress(BlockAlgorithm::ZSTD,
                           std::as_bytes(std::span(good)).subspan(sizes + 8, loadLE(good, sizes + 4, 4)), payload);
    const uint64_t checksum = Checksum::compute(payload.data(), payload.size());
    const std::string size = bcsv_test::toHex(std::vector{static_cast<std::byte>(payload.size())});
    const std::string larger = bcsv_test::toHex(std::vector{static_cast<std::byte>(payload.size() + 1)});

    const auto rowsWith = [&](const ByteBuffer& block, size_t raw_size) {
        Bytes bytes = truncate(good, sizes);
        const auto append = [&](const void* data, size_t n) {
            const auto* p = static_cast<const uint8_t*>(data);
            bytes.insert(bytes.end(), p, p + n);
        };
        const uint32_t declared[2] = {static_cast<uint32_t>(raw_size), static_cast<uint32_t>(block.size())};
        append(declared, sizeof(declared));
        append(block.data(), block.size());
        append(&checksum, sizeof(checksum));
        append("BIDXEIDX", 8);   // the start of a footer: the packet was finished, so what is wrong with it is damage
        writeFile(path, bytes);

        const size_t rows = readRows(path).rows;
        ReaderDirectAccess<Layout> rebuilt;
        const bool opened = rebuilt.open(path, true);
        EXPECT_EQ(opened ? rebuilt.rowCount() : 0, rows) << rebuilt.getErrorMsg();
        return rows;
    };

    const ByteBuffer valid = frame("20" + size, payload);   // single segment, 1-byte content size
    EXPECT_EQ(rowsWith(valid, payload.size()), 2u);
    EXPECT_EQ(rowsWith(frame("80A0" + size + "000000", payload), payload.size()), 2u) << "window of 1 GiB: not allocated";

    EXPECT_EQ(rowsWith(frame("0000", payload), payload.size()), 0u) << "no content size";
    EXPECT_EQ(rowsWith(frame("20" + larger, payload), payload.size()), 0u) << "content size is not raw_size";
    EXPECT_EQ(rowsWith(frame("20" + larger, payload), payload.size() + 1), 0u) << "content size is not the content";
    ByteBuffer two = valid;
    two.insert(two.end(), valid.begin(), valid.end());
    EXPECT_EQ(rowsWith(two, payload.size()), 0u) << "a second frame";
    EXPECT_EQ(rowsWith(frame("20" + size, ByteBuffer(payload.begin(), payload.end() - 1)), payload.size()), 0u);

    EXPECT_EQ(rowsWith(frame("2000", {}), 0), 0u);
    EXPECT_NE(readRows(path).error.find("0 bytes"), std::string::npos) << "not the end of the file";
    const size_t limit = BlockCodec::maxExpanded(BlockAlgorithm::ZSTD, valid.size());
    EXPECT_EQ(rowsWith(valid, limit + 1), 0u);
    EXPECT_NE(readRows(path).error.find("expansion bound"), std::string::npos) << readRows(path).error;
    EXPECT_EQ(rowsWith(valid, 64 * 1024 + 16'777'231), 0u);
    EXPECT_NE(readRows(path).error.find("packet size limit"), std::string::npos) << readRows(path).error;
}

// The checksum is right, so only the missing end marker tells. It was taken for the end of the file, and the packets behind it were lost.
TEST_F(ZstdPacketsTest, APacketWithoutEndMarkerIsDamage) {
    constexpr size_t MARKER = 5;
    const fs::path path = file("marker.bcsv");
    write<WriterFlat<Layout>>(path, ZSTD_BATCH, 1, 2);
    const Bytes good = readFile(path);
    const auto sizes = static_cast<size_t>(footerOf(path).packetIndex()[0].byte_offset) + sizeof(PacketHeader);
    ByteBuffer payload(loadLE(good, sizes, 4));
    BlockCodec::decompress(BlockAlgorithm::ZSTD,
                           std::as_bytes(std::span(good)).subspan(sizes + 8, loadLE(good, sizes + 4, 4)), payload);
    payload.resize(payload.size() - MARKER);
    const ByteBuffer block = frame("20" + bcsv_test::toHex(std::vector{static_cast<std::byte>(payload.size())}), payload);

    Bytes bytes = truncate(good, sizes);
    const auto append = [&](const auto& value) {
        const auto* p = reinterpret_cast<const uint8_t*>(&value);
        bytes.insert(bytes.end(), p, p + sizeof(value));
    };
    append(static_cast<uint32_t>(payload.size()));
    append(static_cast<uint32_t>(block.size()));
    for (const std::byte b : block) append(b);
    append(uint64_t{Checksum::compute(payload.data(), payload.size())});
    writeFile(path, bytes);

    const ReadResult read = readRows(path);
    EXPECT_EQ(read.rows, 2u);
    EXPECT_NE(read.error.find("without terminator"), std::string::npos) << read.error;
}

TEST_F(ZstdPacketsTest, TheFlagDecidesHowABlockIsRead) {
    const fs::path path = file("flag.bcsv");
    for (const FileFlags flags : {LZ4_BATCH, ZSTD_BATCH}) {
        write<WriterFlat<Layout>>(path, flags, 1, 10);
        writeFile(path, bcsv_test::withHeaderChecksum(flipBit(readFile(path), FLAGS_OFFSET, 7)));   // ZSTD_COMPRESS
        const ReadResult read = readRows(path);
        EXPECT_EQ(read.rows, 0u);
        EXPECT_NE(read.error.find("damaged"), std::string::npos) << read.error;
    }
}

#else   // no zstd in this build

TEST_F(ZstdPacketsTest, BuildWithoutZstdRefusesBeforeItOverwrites) {
    const fs::path path = file("old.bcsv");
    const Bytes before{'o', 'l', 'd'};
    writeFile(path, before);
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    EXPECT_FALSE(writer.open(path, true, 1, 64, ZSTD_BATCH));
    EXPECT_NE(writer.getErrorMsg().find(NO_ZSTD_IN_BUILD), std::string::npos) << writer.getErrorMsg();
    EXPECT_FALSE(writer.isOpen());
    EXPECT_EQ(readFile(path), before);
    EXPECT_TRUE(writer.open(path, true, 1, 64, LZ4_BATCH)) << writer.getErrorMsg();
}

TEST_F(ZstdPacketsTest, BuildWithoutZstdRefusesToRead) {
    const fs::path path = file("zstd.bcsv");
    for (const bool withRow : {false, true}) {
        {
            Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
            ASSERT_TRUE(writer.open(path, true, 1, 64, LZ4_BATCH)) << writer.getErrorMsg();
            if (withRow) writer.writeRow();
        }
        writeFile(path, bcsv_test::withHeaderChecksum(flipBit(readFile(path), FLAGS_OFFSET, 7)));   // ZSTD_COMPRESS
        Reader<Layout> reader;
        EXPECT_FALSE(reader.open(path));
        EXPECT_EQ(reader.getErrorMsg(), NO_ZSTD_IN_BUILD);

        std::ifstream in(path, std::ios::binary);
        FileHeader header;
        Layout layout;
        header.readFromBinary(in, layout);
        EXPECT_EQ(detail::scanPackets(in, header, header.headerSize(), false).error, NO_ZSTD_IN_BUILD);
    }
}

#endif

}  // namespace

#endif  // BCSV_HAS_BATCH_CODEC
