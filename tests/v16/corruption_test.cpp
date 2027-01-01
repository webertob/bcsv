/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file corruption_test.cpp  Tests the corruption helper itself. */

#include "support/corruption.hpp"
#include "test_temp_utils.h"

#include <gtest/gtest.h>

namespace {

using namespace bcsv_test::corrupt;

const Bytes DATA{0x00, 0x34, 0x12, 0xFF, 0x80};

TEST(Corruption, FlipAndTruncate) {
    EXPECT_EQ(flipBit(DATA, 0, 7), (Bytes{0x80, 0x34, 0x12, 0xFF, 0x80}));
    EXPECT_EQ(flipBit(flipBit(DATA, 4, 0), 4, 0), DATA);
    EXPECT_EQ(truncate(DATA, 2), (Bytes{0x00, 0x34}));
    EXPECT_EQ(truncate(DATA, 0), Bytes{});
    EXPECT_THROW(flipBit(DATA, 5, 0), std::out_of_range);
    EXPECT_THROW(flipBit(DATA, 0, 8), std::out_of_range);
    EXPECT_THROW(truncate(DATA, 6), std::out_of_range);
}

TEST(Corruption, LittleEndianFields) {
    EXPECT_EQ(loadLE(DATA, 1, 2), 0x1234u);
    EXPECT_EQ(storeLE(DATA, 1, 2, 0xABCD), (Bytes{0x00, 0xCD, 0xAB, 0xFF, 0x80}));
    EXPECT_THROW(loadLE(DATA, 4, 2), std::out_of_range);
    EXPECT_THROW(storeLE(DATA, 2, 4, 0), std::out_of_range);
}

TEST(Corruption, HostileValuesFitTheFieldAndDiffer) {
    EXPECT_EQ(hostileValues(1, 1000, 5),
              (std::vector<uint64_t>{0, 1, 4, 6, 127, 128, 254, 255}));
    for (size_t width : {1, 2, 4, 8}) {
        const uint64_t max = width == 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * width)) - 1;
        const auto values = hostileValues(width, 100, 0);
        EXPECT_FALSE(values.empty());
        for (uint64_t v : values) {
            EXPECT_LE(v, max) << "width " << width;
            EXPECT_NE(v, 0u) << "the original value is no attack";
        }
        EXPECT_EQ(values.back(), max);
    }
}

TEST(Corruption, FileRoundTrip) {
    const bcsv_test::ScopedTempDir dir("corruption");
    const auto file = dir.path() / "data.bin";
    writeFile(file, DATA);
    EXPECT_EQ(readFile(file), DATA);
    EXPECT_THROW(readFile(dir.path() / "missing"), std::runtime_error);
}

}  // namespace
