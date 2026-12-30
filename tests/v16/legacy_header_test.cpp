/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file legacy_header_test.cpp  Short headers of release 1.2: exact, damaged, cut, and not mistaken for others. */

#include "golden/golden_legacy_spec.hpp"
#include "support/byte_strings.hpp"
#include "support/corruption.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <random>
#include <sstream>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;

const fs::path DATA_DIR = BCSV_GOLDEN_DATA_DIR;

constexpr size_t FLAGS_AT = 8, COUNT_AT = 10, PACKET_SIZE_AT = 12, TYPES_AT = 16;

enum class Verdict { READ, REFUSED_AS_OLD, OTHER_ERROR };

struct HeaderReading {
    Verdict    verdict = Verdict::OTHER_ERROR;
    FileHeader header;
    Layout     layout;
    size_t     position = 0;   ///< of the stream after reading
};

HeaderReading readHeader(const Bytes& bytes) {
    std::istringstream is(std::string(bytes.begin(), bytes.end()), std::ios::binary);
    HeaderReading r;
    try {
        r.header.readFromBinary(is, r.layout);
        r.verdict = Verdict::READ;
        r.position = static_cast<size_t>(is.tellg());
    } catch (const detail::IncompatibleVersionError&) {
        r.verdict = Verdict::REFUSED_AS_OLD;
    } catch (const std::runtime_error&) {
        r.verdict = Verdict::OTHER_ERROR;
    }
    return r;
}

Bytes golden12(const char* name) { return readFile(DATA_DIR / "1.2.0" / (std::string(name) + ".bcsv")); }

TEST(LegacyHeader, FieldsOfRelease1_2) {
    const Bytes good = golden12("noindex_zoh_packetlz4");
    const auto r = readHeader(good);
    ASSERT_EQ(r.verdict, Verdict::READ);
    EXPECT_EQ(r.header.getMagic(), BCSV_MAGIC);
    EXPECT_EQ(r.header.versionString(), "1.3.0");
    EXPECT_EQ(r.header.getCreationTime(), 0u);
    EXPECT_EQ(r.header.getCompressionLevel(), 1);
    EXPECT_EQ(r.header.getFlags(), FileFlags::ZERO_ORDER_HOLD | FileFlags::NO_FILE_INDEX);
    EXPECT_EQ(r.header.getPacketSize(), 64u * 1024);
    EXPECT_EQ(r.layout.columnCount(), 24u);
    EXPECT_EQ(r.header.headerSize(), 0x96u);   // where "PKCT" is
    EXPECT_EQ(r.position, r.header.headerSize());

    // 1.2 stored every bit that the caller passed; later ones select other codecs.
    EXPECT_EQ(readHeader(storeLE(good, FLAGS_AT, 2, 0xFFF8 | 0x3)).header.getFlags(), r.header.getFlags());
}

TEST(LegacyHeader, StaticLayout) {
    Reader<LayoutStatic<double>> reader;
    ASSERT_TRUE(reader.open(DATA_DIR / "1.2.0" / "double1_flat_stream.bcsv")) << reader.getErrorMsg();
    EXPECT_EQ(reader.layout().columnName(0), "value");
    Reader<LayoutStatic<int64_t>> other;
    EXPECT_FALSE(other.open(DATA_DIR / "1.2.0" / "double1_flat_stream.bcsv"));
    EXPECT_NE(other.getErrorMsg().find("Column type mismatch"), std::string::npos) << other.getErrorMsg();
}

TEST(LegacyHeader, ShorterThanTodaysFixedHeader) {
    Bytes file{'B', 'C', 'S', 'V', 1, 3, 0, 0, 4, 0, 1, 0, 0, 0, 1, 0, 8, 1, 0, 'a'};   // stream mode, no rows
    const auto r = readHeader(file);
    EXPECT_EQ(r.verdict, Verdict::READ);
    EXPECT_EQ(r.layout.columnName(0), "a");
    EXPECT_EQ(r.position, file.size());
}

TEST(LegacyHeader, CutAfterEveryByte) {
    const Bytes good = golden12("core_flat_packet");
    const size_t size = readHeader(good).header.headerSize();
    for (size_t cut = 0; cut < size + sizeof(PacketHeader); ++cut) {
        const Verdict expected = cut < COUNT_AT + 2 ? Verdict::OTHER_ERROR : Verdict::REFUSED_AS_OLD;
        EXPECT_EQ(readHeader(truncate(good, cut)).verdict, expected) << cut;
    }
}

TEST(LegacyHeader, DamagedFields) {
    const Bytes good = golden12("core_flat_packet");
    const auto expectRefused = [&](size_t offset, size_t width, uint64_t value) {
        EXPECT_EQ(readHeader(storeLE(good, offset, width, value)).verdict, Verdict::REFUSED_AS_OLD) << offset << ": " << value;
    };
    for (const uint64_t count : hostileValues(2, good.size(), 24)) {
        if (count != 0) expectRefused(COUNT_AT, 2, count);   // 0: not a short header, and no valid other one
    }
    EXPECT_EQ(readHeader(storeLE(good, COUNT_AT, 2, 0)).verdict, Verdict::OTHER_ERROR);
    expectRefused(PACKET_SIZE_AT, 4, MAX_PACKET_SIZE + 1);
    expectRefused(TYPES_AT + 5, 1, 12);   // FLOAT16 came with 1.6
    for (const uint64_t length : hostileValues(2, good.size(), 2)) expectRefused(TYPES_AT + 24, 2, length);
}

// Files with today's header, however stamped, do not become short ones, and no change of
// one byte from the column count on makes a file of 1.0 or 1.1 readable.
TEST(LegacyHeader, NeitherNewerNorOlderFilesAreTakenForRelease1_2) {
    for (const auto& release : golden::readableReleases()) {
        if (release.dir == "1.2.0") continue;
        const Bytes good = readFile(DATA_DIR / release.dir / (release.cases[0] + ".bcsv"));
        for (int major = 0; major < 256; ++major) {   // byte 4: the lowest of the creation time
            EXPECT_GE(readHeader(storeLE(good, 4, 1, major)).header.headerSize(), FileHeader::FIXED_HEADER_SIZE) << release.dir;
        }
    }
    for (const auto& release : golden::refusedReleases()) {
        for (const std::string& name : release.cases) {
            const Bytes good = readFile(DATA_DIR / release.dir / (name + ".bcsv"));
            for (size_t at = COUNT_AT; at < std::min<size_t>(good.size(), 256); ++at) {
                for (const int value : {0, 1, 2, 11, 255}) {
                    if (at == COUNT_AT && value == 0) continue;   // without columns it is no short header
                    EXPECT_NE(readHeader(storeLE(good, at, 1, value)).verdict, Verdict::READ) << release.dir << " " << name << " " << at;
                }
            }
        }
    }
}

// Written by release 1.0.3 for the columns time DOUBLE, id INT32, speed FLOAT, name STRING.
// Read as a header of 1.2 it has four other columns and ends at the same byte.
TEST(LegacyHeader, FileOf1_0WithoutRowsWhoseSizesFitRelease1_2) {
    const auto hex = bcsv_test::hex("42435356 01010301 0000 0400 0a00 0700 0900 0b00 0400 0200 0500 0400"
                                    "74696d65 6964 7370656564 6e616d65");
    Bytes file(hex.size());
    std::memcpy(file.data(), hex.data(), hex.size());
    EXPECT_EQ(readHeader(file).verdict, Verdict::REFUSED_AS_OLD);
    // The sizes do fit: in stream mode, which 1.0 did not have, it is a header of 1.2.
    EXPECT_EQ(readHeader(storeLE(file, FLAGS_AT, 2, 4)).header.headerSize(), file.size());
}

// Two DOUBLE columns with names of 8 characters: read as a header of 1.2, the names of this
// file of 1.1 end exactly where its first packet starts.
TEST(LegacyHeader, FileOf1_1WhoseSizesFitRelease1_2) {
    Bytes file{'B', 'C', 'S', 'V', 1, 1, 0, 1, 0, 0, 2, 0, 0, 0, 1, 0, 10, 0, 10, 0, 8, 0, 8, 0};
    const std::string rest = "speed_ofheightofPKCT";
    file.insert(file.end(), rest.begin(), rest.end());
    file.resize(file.size() + 100, 7);
    EXPECT_EQ(readHeader(file).verdict, Verdict::REFUSED_AS_OLD);
    // The sizes do fit: with a packet header of 1.2 it is one.
    const PacketHeader packet(0);
    std::memcpy(&file[40], &packet, sizeof(packet));
    EXPECT_EQ(readHeader(file).header.headerSize(), 40u);
}

// Whatever follows the magic: an error or a header that ends inside the file.
TEST(LegacyHeader, RandomShortHeaders) {
    std::mt19937 random(12);
    const Bytes good = golden12("core_flat_packet");
    for (int round = 0; round < 20000; ++round) {
        Bytes bytes = truncate(good, 24 + random() % 200);
        for (int i = random() % 6; i >= 0; --i) bytes[4 + random() % (bytes.size() - 4)] = static_cast<uint8_t>(random() % (i % 2 ? 256 : 12));
        const auto r = readHeader(bytes);
        if (r.verdict == Verdict::READ) {
            ASSERT_LE(r.header.headerSize(), bytes.size());
            ASSERT_EQ(r.position, r.header.headerSize());
        }
    }
}

} // namespace
