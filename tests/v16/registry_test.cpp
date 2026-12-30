/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file registry_test.cpp  Flags, column types and codec ids of 1.6: what is accepted, what is refused, which codec they select. */

#include "support/corruption.hpp"
#include "test_temp_utils.h"

#include <bcsv/bcsv.h>
#include <bcsv/bcsv_c_api.h>

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <utility>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;

constexpr size_t FLAGS_OFFSET = 16;

std::string errorOf(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& ex) {
        return ex.what();
    }
    return "";
}

// ── Flags ───────────────────────────────────────────────────────────────────

/// Every combination against docs/FORMAT.md 2.2, written down in numbers.
TEST(FileFlagRules, EveryCombination) {
    constexpr unsigned NOT_IMPLEMENTED_YET = 0x0120;
    for (const uint8_t level : {uint8_t{0}, uint8_t{1}, uint8_t{9}}) {
        for (unsigned flags = 0; flags <= 0xFFFF; ++flags) {
            const unsigned rowCodec = flags & 0x0051;
            const bool oneRowCodec = (rowCodec & (rowCodec - 1)) == 0;
            const bool zstd = (flags & 0x0080) != 0;
            const bool valid = flags <= 0x01FF && oneRowCodec && (!zstd || ((flags & 0x000C) == 0x0008 && level > 0));

            const std::string error = errorOf([&] { detail::validateFlags(level, static_cast<FileFlags>(flags)); });
            const std::string expected = !valid                       ? "Invalid file flags"
                                       : flags & NOT_IMPLEMENTED_YET ? "does not implement"
                                                                     : "";
            if (expected.empty() ? !error.empty() : error.find(expected) == std::string::npos) {
                FAIL() << "level " << int(level) << ", flags " << std::hex << flags << ": '" << error << "'";
            }
            if (valid) {
                ASSERT_EQ(error.find("unknown"), std::string::npos) << std::hex << flags;
            }
        }
    }
}

TEST(FileFlagRules, FlagsSelectTheCodecs) {
    EXPECT_EQ(resolveRowCodecId(FileFlags::NONE), RowCodecId::FLAT001);
    EXPECT_EQ(resolveRowCodecId(FileFlags::ZERO_ORDER_HOLD), RowCodecId::ZOH001);
    EXPECT_EQ(resolveRowCodecId(FileFlags::DELTA_ENCODING), RowCodecId::DELTA002);
    EXPECT_EQ(resolveRowCodecId(FileFlags::DELTA_SPARSE), RowCodecId::DELTA003);

    const FileFlags zstd = FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS;
    EXPECT_EQ(resolveFileCodecId(1, zstd), FileCodecId::PACKET_ZSTD_BATCH_001);
    EXPECT_EQ(resolveFileCodecId(1, FileFlags::BATCH_COMPRESS), FileCodecId::PACKET_LZ4_BATCH_001);
    // 1.5 programs write this; it stays a stream file.
    EXPECT_EQ(resolveFileCodecId(1, FileFlags::STREAM_MODE | FileFlags::BATCH_COMPRESS), FileCodecId::STREAM_LZ4_001);

    // The other flags have no influence.
    for (const FileFlags other : {FileFlags::NO_FILE_INDEX, FileFlags::SCHEMA_SECTION, FileFlags::HEADER_METADATA}) {
        EXPECT_EQ(resolveRowCodecId(other | FileFlags::DELTA_SPARSE), RowCodecId::DELTA003);
        EXPECT_EQ(resolveFileCodecId(1, other | zstd), FileCodecId::PACKET_ZSTD_BATCH_001);
    }
}

/// One bit after the other: passed to open(), then looked up in the file.
TEST(WriterFlags, EachBitIsStoredReplacedOrRefused) {
    const bcsv_test::ScopedTempDir dir("writer_flags");
    const fs::path file = dir.path() / "flags.bcsv";
    enum Outcome { STORED, SET_BY_WRITER, REFUSED };
    const auto outcomeOf = [](unsigned bit) {
        switch (bit) {
            case 0x0002: case 0x0004: case 0x0008:                           return STORED;
            case 0x0001: case 0x0010: case 0x0020: case 0x0040: case 0x0100: return SET_BY_WRITER;
            default:                                                         return REFUSED;
        }
    };
    const auto check = [&]<typename WriterT>(unsigned rowCodecFlag) {
        for (unsigned bit = 1; bit <= 0x8000; bit <<= 1) {
            SCOPED_TRACE(bit);
            const Bytes before{'o', 'l', 'd'};
            writeFile(file, before);
            WriterT writer(Layout({{"x", ColumnType::INT32}}));
            const bool opened = writer.open(file, true, 1, 64, static_cast<FileFlags>(bit));
            ASSERT_EQ(opened, outcomeOf(bit) != REFUSED) << writer.getErrorMsg();
            if (!opened) {
                EXPECT_NE(writer.getErrorMsg().find("Invalid file flags"), std::string::npos) << writer.getErrorMsg();
                EXPECT_FALSE(writer.isOpen());
                EXPECT_EQ(readFile(file), before) << "the existing file was overwritten";
                continue;
            }
            const unsigned expected = rowCodecFlag | (outcomeOf(bit) == STORED ? bit : 0);
            EXPECT_EQ(static_cast<unsigned>(writer.fileFlags()), expected);
            writer.close();
            EXPECT_EQ(loadLE(readFile(file), FLAGS_OFFSET, 2), expected);
        }
    };
    check.operator()<WriterFlat<Layout>>(0x0000);
    check.operator()<WriterZoH<Layout>>(0x0001);
    check.operator()<WriterDelta<Layout>>(0x0010);
    check.operator()<WriterDeltaSparse<Layout>>(0x0040);
}

TEST(WriterFlags, ARefusedOpenCreatesNoDirectory) {
    const bcsv_test::ScopedTempDir dir("writer_no_dir");
    const fs::path parent = dir.path() / "new" / "deep";
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    EXPECT_FALSE(writer.open(parent / "a.bcsv", true, 1, 64, FileFlags::BATCH_COMPRESS | static_cast<FileFlags>(0x8000)));
    EXPECT_FALSE(fs::exists(dir.path() / "new"));
    EXPECT_TRUE(writer.open(parent / "a.bcsv", true)) << writer.getErrorMsg();
}

// ── Column types ────────────────────────────────────────────────────────────

TEST(ColumnTypes, SmallFloatsBelongToFilesOf16) {
    const std::pair<ColumnType, std::string> types[] = {{ColumnType::FLOAT16, "float16"},
                                                        {ColumnType::FLOAT8_E4M3, "float8_e4m3"},
                                                        {ColumnType::FLOAT8_E5M2, "float8_e5m2"}};
    for (const auto& [type, name] : types) {
        EXPECT_EQ(toString(type), name);
        EXPECT_NO_THROW(detail::requireKnownType(type, 7));
        // A file of 1.5 cannot have them at all.
        EXPECT_NE(errorOf([&, t = type] { detail::requireKnownType(t, 0, BCSV_MAGIC); }).find("Invalid column type"), std::string::npos);
    }
    static_assert(detail::storageType(ColumnType::FLOAT16) == ColumnType::UINT16);
    static_assert(detail::storageType(ColumnType::FLOAT8_E4M3) == ColumnType::UINT8);
    static_assert(detail::storageType(ColumnType::FLOAT8_E5M2) == ColumnType::UINT8);
    static_assert(detail::storageType(ColumnType::DOUBLE) == ColumnType::DOUBLE);
}

/// Layout refuses them in every way to set a type, and stays as it was.
TEST(ColumnTypes, LayoutTakesOnlyKnownTypes) {
    for (const ColumnType type : {static_cast<ColumnType>(15), static_cast<ColumnType>(254)}) {
        Layout layout({{"x", ColumnType::INT32}});
        EXPECT_THROW(layout.addColumn({"y", type}), std::runtime_error);
        EXPECT_THROW(layout.setColumnType(0, type), std::runtime_error);
        EXPECT_THROW(layout.setColumns({{"a", ColumnType::BOOL}, {"b", type}}), std::runtime_error);
        EXPECT_THROW(Layout({{"b", type}}), std::runtime_error);
        ASSERT_EQ(layout.columnCount(), 1u);
        EXPECT_EQ(layout.columnType(0), ColumnType::INT32);
    }
}

/// A type of another release: unknown to 1.6, or a small float in a file of 1.5.
TEST(ColumnTypes, FileWithAnUnknownTypeIsRefused) {
    const bcsv_test::ScopedTempDir dir("column_types");
    const fs::path file = dir.path() / "type.bcsv";
    {
        Writer<Layout> writer(Layout({{"a", ColumnType::BOOL}, {"x", ColumnType::UINT16}}));
        ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    }
    const Bytes good = readFile(file);
    const auto expectRefused = [&](const Bytes& bytes, unsigned type) {
        writeFile(file, storeLE(bytes, FileHeader::FIXED_HEADER_SIZE + 1, 1, type));
        Reader<Layout> reader;
        EXPECT_FALSE(reader.open(file));
        const std::string message = "Invalid column type (" + std::to_string(type) + ") at column index 1";
        EXPECT_NE(reader.getErrorMsg().find(message), std::string::npos) << reader.getErrorMsg();
        Reader<LayoutStatic<bool, float16>> fixed;
        EXPECT_FALSE(fixed.open(file));
    };
    expectRefused(good, 15);
    const Bytes old = storeLE(storeLE(good, 0, 4, BCSV_MAGIC), 12, 3, 0x0501);   // version 1.5.0
    for (const unsigned type : {12u, 13u, 14u}) expectRefused(old, type);
}

TEST(ColumnTypes, VisitGivesTheCppType) {
    for (int i = 0; i <= static_cast<int>(ColumnType::FLOAT8_E5M2); ++i) {
        const auto type = static_cast<ColumnType>(i);
        EXPECT_EQ(visitColumnType(type, []<typename T>() { return toColumnType<T>(); }), type);
        EXPECT_EQ(visitColumnType(type, []<typename T>() { return ValueType(T()).index(); }), static_cast<size_t>(i));
        EXPECT_EQ(visitColumnType(type, []<typename T>() { return sizeof(T); }), sizeOf(type));
    }
    for (const ColumnType type : {static_cast<ColumnType>(15), ColumnType::VOID}) {
        EXPECT_THROW(visitColumnType(type, []<typename T>() {}), std::runtime_error);
    }
}

TEST(ColumnTypes, VoidCellErrorsNameTheCaller) {
    Row row(Layout({{"v", ColumnType::VOID}}));
    const auto message = [](const auto& call) {
        try { call(); } catch (const std::runtime_error& e) { return std::string(e.what()); }
        return std::string();
    };
    double value = 0;
    EXPECT_EQ(message([&] { row.visit([](size_t, auto&) {}); }), "Row::visit: a VOID column has no value");
    EXPECT_EQ(message([&] { row.visitConst([](size_t, const auto&) {}); }), "Row::visitConst: a VOID column has no value");
    EXPECT_EQ(message([&] { (void)row.get(0, value); }), "Row::get: a VOID column has no value");
}

// ── Footer ──────────────────────────────────────────────────────────────────

/// Both footers end the packets for a sequential reader.
TEST(FooterMagic, BothEndThePackets) {
    const bcsv_test::ScopedTempDir dir("footer_magic");
    const fs::path file = dir.path() / "footer.bcsv";
    for (const FileFlags flags : {FileFlags::NONE, FileFlags::BATCH_COMPRESS}) {
        {
            Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
            ASSERT_TRUE(writer.open(file, true, 1, 64, flags)) << writer.getErrorMsg();
            writer.writeRow();
        }
        Bytes bytes = readFile(file);
        const std::string text(bytes.begin(), bytes.end());
        const size_t footer = text.rfind("BIDX");
        ASSERT_NE(footer, std::string::npos);
        bytes[footer + 3] = '2';
        writeFile(file, bytes);

        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
        EXPECT_TRUE(reader.readNext());
        EXPECT_FALSE(reader.readNext());
        EXPECT_EQ(reader.getErrorMsg(), "");
    }
}

// ── C API ───────────────────────────────────────────────────────────────────

// scripts/check_csharp_parity.py compares the C# enums with the C header.
TEST(CApiEnums, MatchTheLibrary) {
    const std::pair<bcsv_type_t, ColumnType> types[] = {
        {BCSV_TYPE_BOOL, ColumnType::BOOL},     {BCSV_TYPE_UINT8, ColumnType::UINT8},   {BCSV_TYPE_UINT16, ColumnType::UINT16},
        {BCSV_TYPE_UINT32, ColumnType::UINT32}, {BCSV_TYPE_UINT64, ColumnType::UINT64}, {BCSV_TYPE_INT8, ColumnType::INT8},
        {BCSV_TYPE_INT16, ColumnType::INT16},   {BCSV_TYPE_INT32, ColumnType::INT32},   {BCSV_TYPE_INT64, ColumnType::INT64},
        {BCSV_TYPE_FLOAT, ColumnType::FLOAT},   {BCSV_TYPE_DOUBLE, ColumnType::DOUBLE}, {BCSV_TYPE_STRING, ColumnType::STRING},
        {BCSV_TYPE_FLOAT16, ColumnType::FLOAT16},
        {BCSV_TYPE_FLOAT8_E4M3, ColumnType::FLOAT8_E4M3},
        {BCSV_TYPE_FLOAT8_E5M2, ColumnType::FLOAT8_E5M2}};
    for (const auto& [c, cpp] : types) EXPECT_EQ(static_cast<int>(c), static_cast<int>(cpp));

    const std::pair<bcsv_file_flags_t, FileFlags> flags[] = {
        {BCSV_FLAG_ZOH, FileFlags::ZERO_ORDER_HOLD},           {BCSV_FLAG_NO_FILE_INDEX, FileFlags::NO_FILE_INDEX},
        {BCSV_FLAG_STREAM_MODE, FileFlags::STREAM_MODE},       {BCSV_FLAG_BATCH_COMPRESS, FileFlags::BATCH_COMPRESS},
        {BCSV_FLAG_DELTA_ENCODING, FileFlags::DELTA_ENCODING}, {BCSV_FLAG_SCHEMA_SECTION, FileFlags::SCHEMA_SECTION},
        {BCSV_FLAG_DELTA_SPARSE, FileFlags::DELTA_SPARSE},     {BCSV_FLAG_ZSTD_COMPRESS, FileFlags::ZSTD_COMPRESS},
        {BCSV_FLAG_HEADER_METADATA, FileFlags::HEADER_METADATA}};
    FileFlags all = FileFlags::NONE;
    for (const auto& [c, cpp] : flags) {
        EXPECT_EQ(static_cast<int>(c), static_cast<int>(cpp));
        all = all | cpp;
    }
    EXPECT_EQ(all, detail::DEFINED_FILE_FLAGS) << "a flag is missing in the C API or in this list";
}

}  // namespace
