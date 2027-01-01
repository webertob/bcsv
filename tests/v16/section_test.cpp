/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file section_test.cpp  Framing of one section: docs/FORMAT.md section 4 and its examples. */

#include <bcsv/section.h>

#include <gtest/gtest.h>

#include "support/byte_strings.hpp"

namespace {

using namespace bcsv;
using bcsv::detail::SectionHead;
using bcsv::detail::SectionId;
using bcsv::detail::decodeSection;
using bcsv::detail::encodeSection;
using bcsv_test::errorOf;
using bcsv_test::hex;
using bcsv_test::toHex;

constexpr uint64_t LIMIT = 1000;

ByteBuffer pattern(size_t size, bool compressible) {
    ByteBuffer bytes(size);
    uint32_t x = 1;
    for (auto& b : bytes) {
        x = x * 1664525u + 1013904223u;
        b = compressible ? std::byte{7} : static_cast<std::byte>(x >> 24);
    }
    return bytes;
}

/// Read a section as a file reader does.
ByteBuffer decode(const ByteBuffer& section, SectionId id = SectionId::METADATA, uint64_t limit = LIMIT) {
    const std::span<const std::byte> bytes(section);
    const auto head = SectionHead::parse(bytes.first<SectionHead::SIZE>(), id, limit,
                                         bytes.size() - SectionHead::SIZE);
    ByteBuffer raw;
    decodeSection(bytes.first(SectionHead::SIZE + head.bodySize()), head, raw);
    return raw;
}

ByteBuffer encode(const ByteBuffer& raw) {
    ByteBuffer section;
    encodeSection(SectionId::METADATA, raw, section);
    return section;
}

template<typename T>
ByteBuffer with(ByteBuffer section, size_t offset, T value) {
    std::memcpy(section.data() + offset, &value, sizeof(value));
    return section;
}

/// Replace the checksum by the right one, so that damage behind it is reached.
ByteBuffer sealed(ByteBuffer section) {
    const size_t hashed = section.size() - SectionHead::CHECKSUM_SIZE;
    return with(section, hashed, Checksum::compute(section.data(), hashed));
}

TEST(Section, RoundTrip) {
    for (const size_t size : {0u, 1u, 2u, 12u, 13u, 14u, 100u, 999u, 1000u}) {
        for (const bool compressible : {false, true}) {
            const ByteBuffer raw = pattern(size, compressible);
            const ByteBuffer section = encode(raw);
            EXPECT_EQ(decode(section), raw) << size;
            EXPECT_LE(section.size(), SectionHead::SIZE + size + SectionHead::CHECKSUM_SIZE);
            if (size < 10 || size >= 100) {   // in between it is up to LZ4
                EXPECT_EQ(section[1] == std::byte{1}, compressible && size >= 100) << size;
            }
        }
    }
}

TEST(Section, EncodeAppends) {
    const ByteBuffer raw = pattern(100, true);
    ByteBuffer out = hex("aa bb");
    encodeSection(SectionId::SCHEMA, raw, out);
    EXPECT_EQ(toHex(std::span(out).first(2)), toHex(hex("aa bb")));
    EXPECT_EQ(decode(ByteBuffer(out.begin() + 2, out.end()), SectionId::SCHEMA), raw);
}

TEST(Section, FormatExampleLz4Schema) {
    const ByteBuffer section = hex(
        "01 01 00 00 a8 00 00 00 46 00 00 00 17 0a 01 00 2f 0b 00 02 00 03 b4 73 65 6e 73 6f 72 5f 30 30"
        "5f 78 0b 00 16 31 0b 00 16 32 0b 00 16 33 0b 00 16 34 0b 00 16 35 0b 00 16 36 0b 00 16 37 0b 00"
        "16 38 0b 00 15 39 0b 00 15 31 6e 00 50 5f 31 31 5f 78 08 9e b3 21 f1 6c 71 80");
    std::string expected(12, '\x0a');
    for (int i = 0; i < 12; ++i) expected += std::string("\x0b\0", 2);
    for (int i = 0; i < 12; ++i) expected += "sensor_" + std::string(i < 10 ? "0" : "1") + char('0' + i % 10) + "_x";
    EXPECT_EQ(toHex(decode(section, SectionId::SCHEMA)), toHex(std::as_bytes(std::span(expected))));
}

// Every row of the list in FORMAT.md section 4.
TEST(Section, RejectsHead) {
    const ByteBuffer raw = encode(pattern(100, false));
    const ByteBuffer lz4 = encode(pattern(100, true));
    const uint32_t stored = static_cast<uint32_t>(lz4.size() - SectionHead::SIZE - SectionHead::CHECKSUM_SIZE);
    const auto error = [](const ByteBuffer& section) { return errorOf([&] { decode(section); }); };
    const std::string prefix = "Invalid METADATA section: ";

    EXPECT_EQ(error(with<uint8_t>(raw, 0, 1)), prefix + "unexpected id");
    EXPECT_EQ(error(with<uint8_t>(raw, 0, 3)), prefix + "unexpected id");
    EXPECT_EQ(error(with<uint8_t>(raw, 1, 2)), prefix + "unknown encoding");
    EXPECT_EQ(error(with<uint8_t>(raw, 2, 1)), prefix + "reserved bytes are not 0");
    EXPECT_EQ(error(with<uint8_t>(raw, 3, 1)), prefix + "reserved bytes are not 0");
    EXPECT_EQ(error(with<uint32_t>(raw, 4, LIMIT + 1)), prefix + "too large");
    EXPECT_EQ(error(with<uint32_t>(raw, 4, 0xFFFFFFFF)), prefix + "too large");
    EXPECT_EQ(error(with<uint32_t>(raw, 8, 99)), prefix + "sizes do not fit together");
    EXPECT_EQ(error(with<uint32_t>(raw, 8, 0xFFFFFFFF)), prefix + "sizes do not fit together");
    EXPECT_EQ(error(with<uint32_t>(lz4, 8, 100)), prefix + "sizes do not fit together");
    EXPECT_EQ(error(with<uint32_t>(lz4, 4, stored)), prefix + "sizes do not fit together");
    // R = 255 * S + 16 is the last size that LZ4 can reach.
    const auto expansion = [&](uint32_t raw_size) {
        return errorOf([&] { decode(sealed(with<uint32_t>(lz4, 4, raw_size)), SectionId::METADATA, 1u << 30); });
    };
    EXPECT_EQ(expansion(255 * stored + 16), prefix + "LZ4 data is damaged");
    EXPECT_EQ(expansion(255 * stored + 17), prefix + "sizes do not fit together");
    EXPECT_EQ(errorOf([&] { decode(raw, SectionId::SCHEMA); }), "Invalid SCHEMA section: unexpected id");
}

TEST(Section, RejectsEveryTruncation) {
    for (const bool compressible : {false, true}) {
        const ByteBuffer good = encode(pattern(100, compressible));
        for (size_t size = SectionHead::SIZE; size < good.size(); ++size) {
            EXPECT_EQ(errorOf([&] { decode(ByteBuffer(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size))); }),
                      "Invalid METADATA section: truncated");
        }
    }
}

TEST(Section, RejectsEveryFlippedBit) {
    for (const bool compressible : {false, true}) {
        const ByteBuffer good = encode(pattern(100, compressible));
        for (size_t bit = 0; bit < good.size() * 8; ++bit) {
            ByteBuffer bad = good;
            bad[bit / 8] ^= std::byte{1} << (bit % 8);
            EXPECT_NE(errorOf([&] { decode(bad); }), "") << "bit " << bit;
        }
    }
}

TEST(Section, RejectsLz4ThatDoesNotGiveTheRawSize) {
    const ByteBuffer good = encode(pattern(100, true));
    EXPECT_EQ(decode(sealed(good)), pattern(100, true));
    for (const uint32_t raw_size : {99u, 101u}) {
        EXPECT_EQ(errorOf([&] { decode(sealed(with(good, 4, raw_size))); }),
                  "Invalid METADATA section: LZ4 data is damaged");
    }
    // S = 0 passes the size checks up to R = 16.
    EXPECT_EQ(errorOf([] { decode(sealed(hex("02 01 0000 10000000 00000000 0000000000000000"))); }),
              "Invalid METADATA section: LZ4 data is damaged");
}

TEST(Section, NothingIsAllocatedForAWrongChecksum) {
    const ByteBuffer bad = with<uint8_t>(encode(pattern(100, true)), SectionHead::SIZE, 0xFF);
    const std::span<const std::byte> bytes(bad);
    const auto head = SectionHead::parse(bytes.first<SectionHead::SIZE>(), SectionId::METADATA, LIMIT, bytes.size());
    ByteBuffer raw;
    EXPECT_EQ(errorOf([&] { decodeSection(bytes, head, raw); }), "Invalid METADATA section: checksum mismatch");
    EXPECT_EQ(raw.capacity(), 0u);
}

} // namespace
