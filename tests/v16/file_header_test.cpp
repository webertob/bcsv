/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file file_header_test.cpp  Damaged and cut headers, for every kind of layout. */

#include "support/byte_strings.hpp"
#include "support/header_bytes.hpp"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <sstream>

namespace {

using namespace bcsv;
using namespace bcsv_test::corrupt;
using bcsv_test::errorOf;

using Static = LayoutStatic<int64_t, bool, std::string>;

constexpr size_t N         = 3;
constexpr size_t TYPES_AT   = FileHeader::FIXED_HEADER_SIZE;
constexpr size_t LENGTHS_AT = TYPES_AT + N;
constexpr size_t NAMES_AT   = LENGTHS_AT + 2 * N;

/// A header with the names "time", "" and "text", without anything behind it.
Bytes header() {
    Bytes bytes;
    std::ostringstream os(std::ios::binary);
    FileHeader(N, 0).writeToBinary(os, Static({"time", "x", "text"}));
    for (const char c : os.str()) bytes.push_back(static_cast<uint8_t>(c));
    bytes = storeLE(bytes, LENGTHS_AT + 2, 2, 0);
    bytes.erase(bytes.begin() + NAMES_AT + 4);
    return bcsv_test::withHeaderChecksum(bytes);
}

template<typename LayoutType>
std::string readError(const Bytes& bytes, LayoutType layout = {}) {
    std::istringstream is(std::string(bytes.begin(), bytes.end()), std::ios::binary);
    return errorOf([&] { FileHeader().readFromBinary(is, layout); });
}

/// The reason why the header is refused, which must not depend on the layout.
std::string readErrorOfAll(const Bytes& bytes) {
    const std::string error = readError<Layout>(bytes);
    EXPECT_EQ(readError<Static>(bytes), error);
    return error;
}

template<typename LayoutType>
void expectReads(LayoutType layout) {
    Bytes bytes = header();
    const size_t size = bytes.size();
    bytes.resize(size + 5);   // data
    std::istringstream is(std::string(bytes.begin(), bytes.end()), std::ios::binary);
    FileHeader read;
    read.readFromBinary(is, layout);
    EXPECT_EQ(read.headerSize(), size);
    EXPECT_EQ(static_cast<size_t>(is.tellg()), size);
    ASSERT_EQ(layout.columnCount(), N);
    EXPECT_EQ(layout.columnName(0), "time");
    EXPECT_EQ(layout.columnName(1), "Column_1");
    EXPECT_EQ(layout.columnName(2), "text");
    EXPECT_EQ(layout.columnType(2), ColumnType::STRING);

    std::ostringstream os(std::ios::binary);
    FileHeader written(N, 0);
    written.writeToBinary(os, layout);
    EXPECT_EQ(written.headerSize(), os.str().size());
}

TEST(FileHeaderSchema, HeaderSizeIsWhereTheDataStarts) {
    expectReads(Layout());
    expectReads(Static());
}

TEST(FileHeaderSchema, CutAfterEveryByte) {
    const Bytes good = header();
    ASSERT_EQ(readErrorOfAll(good), "");
    for (size_t size = 0; size < good.size(); ++size) {
        const char* reason = size < TYPES_AT ? "Failed to read BCSV header" :
                             size < NAMES_AT ? "Failed to read column types and name lengths" :
                             size < good.size() - 4 ? "Failed to read column names" : "Failed to read the header checksum";
        EXPECT_EQ(readErrorOfAll(truncate(good, size)).rfind(reason, 0), 0u) << size;
    }
}

TEST(FileHeaderSchema, DamagedLengthsAndTypes) {
    const Bytes good = header();
    for (const uint64_t length : hostileValues(2, good.size(), 4)) {
        const std::string error = readErrorOfAll(storeLE(good, LENGTHS_AT, 2, length));
        // A shorter name is one that ends earlier: only the checksum can tell.
        EXPECT_EQ(error.rfind(length < 4 ? "Header checksum failed" : "Failed to read", 0), 0u) << length << ": " << error;
    }
    const Bytes badType = storeLE(good, TYPES_AT + 1, 1, 99);
    EXPECT_EQ(readErrorOfAll(badType).rfind("Header checksum failed", 0), 0u);
    EXPECT_NE(readErrorOfAll(bcsv_test::withHeaderChecksum(badType)).find("Invalid column type (99) at column index 1"), std::string::npos);
}

TEST(FileHeaderSchema, AFailedReadLeavesTheLayoutWithoutColumns) {
    Bytes bytes = header();
    bytes.pop_back();
    std::istringstream is(std::string(bytes.begin(), bytes.end()), std::ios::binary);
    Layout layout({"old"}, {ColumnType::BOOL});
    EXPECT_THROW(FileHeader().readFromBinary(is, layout), std::runtime_error);
    EXPECT_EQ(layout.columnCount(), 0u);
}

TEST(FileHeaderSchema, StaticLayoutMustFit) {
    const Bytes good = header();
    EXPECT_NE((readError<LayoutStatic<int64_t, bool>>(good).find("Column count mismatch")), std::string::npos);
    EXPECT_NE((readError<LayoutStatic<int64_t, bool, float>>(good).find("Column type mismatch at index 2")), std::string::npos);
}

TEST(FileHeaderSchema, ABlockMustHaveExactlyTheSizeItStates) {
    const Bytes good = header();
    const auto block = std::as_bytes(std::span(good)).subspan(TYPES_AT, good.size() - TYPES_AT - 4);
    EXPECT_EQ(detail::parseSchemaBlock(block, N, BCSV_MAGIC_1_6)[2].name, "text");
    std::vector<std::byte> longer(block.begin(), block.end());
    longer.push_back({});
    for (const auto bad : {block.first(block.size() - 1), block.first(N), block.first(0), std::span<const std::byte>(longer)}) {
        EXPECT_NE(errorOf([&] { detail::parseSchemaBlock(bad, N, BCSV_MAGIC_1_6); }).find("Invalid schema"), std::string::npos) << bad.size();
    }
}

} // namespace
