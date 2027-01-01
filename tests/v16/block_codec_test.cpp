/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file block_codec_test.cpp  LZ4 and zstd blocks: round trip, damage, size limits. */

#include <bcsv/block_codec.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <initializer_list>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using bcsv::BlockAlgorithm;
using bcsv::BlockCodec;
using bcsv::ByteBuffer;

ByteBuffer bytes(std::initializer_list<int> values) {
    ByteBuffer out;
    for (int value : values) out.push_back(static_cast<std::byte>(value));
    return out;
}

/// Half repetitive, half random.
ByteBuffer sampleData(size_t size) {
    std::mt19937 random(1);
    ByteBuffer out(size);
    for (size_t i = 0; i < size; ++i) {
        out[i] = static_cast<std::byte>(i % 64 < 32 ? i / 64 : random());
    }
    return out;
}

ByteBuffer compressed(BlockAlgorithm algorithm, int level, const ByteBuffer& raw) {
    BlockCodec codec;
    codec.init(algorithm, level);
    ByteBuffer out;
    codec.compress(raw, out);
    return out;
}

ByteBuffer decompressed(BlockAlgorithm algorithm, const ByteBuffer& stored, size_t raw_size) {
    ByteBuffer raw(raw_size);
    BlockCodec::decompress(algorithm, stored, raw);
    return raw;
}

class BlockCodecTest : public ::testing::TestWithParam<BlockAlgorithm> {};

TEST_P(BlockCodecTest, RoundTripAtEveryLevel) {
    BlockCodec codec;
    for (int level = 1; level <= 9; ++level) {
        codec.init(GetParam(), level);
        for (size_t size : {size_t{1}, size_t{1000}, size_t{300'000}}) {
            const ByteBuffer raw = sampleData(size);
            ByteBuffer stored;
            codec.compress(raw, stored);
            EXPECT_EQ(decompressed(GetParam(), stored, size), raw) << "level " << level << ", size " << size;
        }
    }
}

TEST_P(BlockCodecTest, CompressAppends) {
    const ByteBuffer raw = sampleData(1000);
    BlockCodec codec;
    codec.init(GetParam(), 3);
    ByteBuffer out = bytes({1, 2, 3});
    codec.compress(raw, out);
    EXPECT_EQ(ByteBuffer(out.begin(), out.begin() + 3), bytes({1, 2, 3}));
    EXPECT_EQ(ByteBuffer(out.begin() + 3, out.end()), compressed(GetParam(), 3, raw));
}

TEST_P(BlockCodecTest, RefusesAnyOtherSize) {
    const ByteBuffer raw = sampleData(1000);
    const ByteBuffer stored = compressed(GetParam(), 3, raw);
    for (size_t size : {size_t{0}, size_t{999}, size_t{1001}}) {
        EXPECT_THROW(decompressed(GetParam(), stored, size), std::runtime_error) << size;
    }
    ByteBuffer longer = stored;
    longer.push_back(std::byte{0});
    EXPECT_THROW(decompressed(GetParam(), longer, 1000), std::runtime_error);
    for (size_t length = 0; length < stored.size(); ++length) {
        EXPECT_THROW(decompressed(GetParam(), ByteBuffer(stored.begin(), stored.begin() + length), 1000),
                     std::runtime_error) << length;
    }
}

// A caller of compress() must not pass 0 bytes; a file that declares such a block is damaged.
TEST_P(BlockCodecTest, NothingIsNoBlock) {
    EXPECT_THROW(decompressed(GetParam(), {}, 0), std::runtime_error);
}

TEST_P(BlockCodecTest, NoBlockExpandsBeyondTheLimit) {
    for (size_t size : {size_t{1}, size_t{128 * 1024}, size_t{16 * 1024 * 1024}}) {
        const ByteBuffer stored = compressed(GetParam(), 9, ByteBuffer(size, std::byte{0}));
        EXPECT_LE(size, BlockCodec::maxExpanded(GetParam(), stored.size()));
    }
}

#ifdef BCSV_HAS_ZSTD
INSTANTIATE_TEST_SUITE_P(Algorithms, BlockCodecTest,
                         ::testing::Values(BlockAlgorithm::LZ4, BlockAlgorithm::ZSTD));

/// A frame written by hand: magic, `header` (descriptor, window, content size), "abc" as a raw block.
ByteBuffer frame(std::initializer_list<int> header) {
    ByteBuffer out = bytes({0x28, 0xB5, 0x2F, 0xFD});
    const ByteBuffer rest = bytes(header), block = bytes({0x19, 0, 0, 'a', 'b', 'c'});
    out.insert(out.end(), rest.begin(), rest.end());
    out.insert(out.end(), block.begin(), block.end());
    return out;
}

TEST(BlockCodecZstd, BlockIsOneFrameThatStatesItsSize) {
    const ByteBuffer good = frame({0x20, 3});                // single segment, 1-byte size
    EXPECT_EQ(decompressed(BlockAlgorithm::ZSTD, good, 3), bytes({'a', 'b', 'c'}));

    ByteBuffer two = good;
    two.insert(two.end(), good.begin(), good.end());
    EXPECT_THROW(decompressed(BlockAlgorithm::ZSTD, two, 3), std::runtime_error);
    EXPECT_THROW(decompressed(BlockAlgorithm::ZSTD, two, 6), std::runtime_error);

    EXPECT_THROW(decompressed(BlockAlgorithm::ZSTD, frame({0x00, 0x00}), 3), std::runtime_error)
        << "no content size";
    EXPECT_THROW(decompressed(BlockAlgorithm::ZSTD, frame({0x20, 4}), 4), std::runtime_error)
        << "content size larger than the content";
}

TEST(BlockCodecZstd, AcceptsAHugeWindow) {
    // 0xA0 = window of 1 GiB, 4-byte content size
    EXPECT_EQ(decompressed(BlockAlgorithm::ZSTD, frame({0x80, 0xA0, 3, 0, 0, 0}), 3), bytes({'a', 'b', 'c'}));
}
#else
INSTANTIATE_TEST_SUITE_P(Algorithms, BlockCodecTest, ::testing::Values(BlockAlgorithm::LZ4));

TEST(BlockCodecZstd, BuildWithoutZstdNamesTheOption) {
    const auto message = [](auto&& call) -> std::string {
        try { call(); } catch (const std::runtime_error& e) { return e.what(); }
        return "";
    };
    const std::string expected = bcsv::NO_ZSTD_IN_BUILD;
    EXPECT_NE(expected.find("BCSV_ENABLE_ZSTD=OFF"), std::string::npos);
    EXPECT_NE(expected.find("BCSV_HAS_ZSTD"), std::string::npos);
    EXPECT_EQ(message([] { BlockCodec().init(BlockAlgorithm::ZSTD, 3); }), expected);
    EXPECT_EQ(message([] { decompressed(BlockAlgorithm::ZSTD, bytes({1}), 1); }), expected);
}
#endif

} // namespace
