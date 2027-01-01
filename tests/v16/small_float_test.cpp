/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file small_float_test.cpp  FLOAT16, FLOAT8_E4M3 and FLOAT8_E5M2: conversion, rows, codecs, files, CSV, sampler and tools. */

#include "comparison.h"
#include "support/corruption.hpp"
#include "test_temp_utils.h"
#include "type_probe.h"

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace bcsv;

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();

static_assert(sizeof(float16) == 2 && sizeof(float8_e4m3) == 1 && sizeof(float8_e5m2) == 1);
static_assert(std::is_trivially_copyable_v<float16>);
static_assert(!std::is_convertible_v<float, float16> && !std::is_convertible_v<float16, float> &&
              !std::is_convertible_v<float16, bool>, "conversions are explicit");

// ── Conversion ──────────────────────────────────────────────────────────────

/// The format in words: bias and mantissa from the specifications, not from SmallFloat.
template<typename T> struct Format;
template<> struct Format<float16>     { static constexpr int BITS = 16, MANTISSA = 10, BIAS = 15;  static constexpr unsigned LARGEST = 0x7BFF, OVERFLOWN = 0x7C00; };
template<> struct Format<float8_e4m3> { static constexpr int BITS = 8,  MANTISSA = 3,  BIAS = 7;   static constexpr unsigned LARGEST = 0x7E,   OVERFLOWN = 0x7F; };
template<> struct Format<float8_e5m2> { static constexpr int BITS = 8,  MANTISSA = 2,  BIAS = 15;  static constexpr unsigned LARGEST = 0x7B,   OVERFLOWN = 0x7C; };

/// The value of a finite pattern without sign; for LARGEST + 1 the value that would come next.
template<typename T>
double valueOf(unsigned magnitude) {
    const int exponent = static_cast<int>(magnitude >> Format<T>::MANTISSA);
    const int mantissa = static_cast<int>(magnitude & ((1u << Format<T>::MANTISSA) - 1));
    const int shift    = -Format<T>::BIAS - Format<T>::MANTISSA;
    return exponent == 0 ? std::ldexp(mantissa, 1 + shift) : std::ldexp(mantissa + (1 << Format<T>::MANTISSA), exponent + shift);
}

template<typename T>
T pattern(unsigned bits) {
    return T::fromBits(static_cast<decltype(T().bits())>(bits));
}

template<typename T>
class SmallFloats : public testing::Test {
protected:
    static constexpr unsigned PATTERNS = 1u << Format<T>::BITS;
    static constexpr unsigned SIGN     = PATTERNS / 2;
    static constexpr ColumnType TYPE   = toColumnType<T>();
};
using SmallFloatTypes = testing::Types<float16, float8_e4m3, float8_e5m2>;
TYPED_TEST_SUITE(SmallFloats, SmallFloatTypes);

TYPED_TEST(SmallFloats, EveryPatternConvertsExactlyAndBack) {
    using F = Format<TypeParam>;
    for (unsigned bits = 0; bits < this->PATTERNS; ++bits) {
        const auto     value     = pattern<TypeParam>(bits);
        const unsigned magnitude = bits & ~this->SIGN;
        const float    wide      = static_cast<float>(value);
        ASSERT_EQ(std::signbit(wide), bits >= this->SIGN) << bits;
        if (magnitude <= F::LARGEST) ASSERT_EQ(std::fabs(wide), valueOf<TypeParam>(magnitude)) << bits;
        else if (std::is_same_v<TypeParam, float8_e4m3> || magnitude > F::OVERFLOWN) ASSERT_TRUE(std::isnan(wide)) << bits;
        else ASSERT_TRUE(std::isinf(wide)) << bits;
        ASSERT_EQ(TypeParam(wide).bits(), bits);   // NaN payloads too
        ASSERT_EQ(static_cast<double>(value) == static_cast<double>(value), value == value);
    }
}

/// Rounding is monotonic, so its result is known everywhere if it is right at the middle between two
/// neighbours and directly beside it. The middle above LARGEST decides about the overflow.
TYPED_TEST(SmallFloats, RoundsToTheNearestTiesToEven) {
    using F = Format<TypeParam>;
    const auto check = [&](auto input, unsigned expected) {
        ASSERT_EQ(TypeParam(input).bits(), expected) << input;
        ASSERT_EQ(TypeParam(-input).bits(), expected | this->SIGN) << -input;
    };
    for (unsigned below = 0; below <= F::LARGEST; ++below) {
        const double middle = (valueOf<TypeParam>(below) + valueOf<TypeParam>(below + 1)) / 2;
        const unsigned above = below == F::LARGEST ? F::OVERFLOWN : below + 1;
        const float  middle_f = static_cast<float>(middle);   // exact
        const unsigned even = below % 2 == 0 ? below : above;
        check(middle, even);
        check(middle_f, even);
        check(std::nextafter(middle, 0.0), below);
        check(std::nextafter(middle, INF), above);
        check(std::nextafter(middle_f, 0.0f), below);
        check(std::nextafter(middle_f, std::numeric_limits<float>::infinity()), above);
    }
    check(INF, F::OVERFLOWN);
    check(std::numeric_limits<double>::max(), F::OVERFLOWN);
    check(std::numeric_limits<float>::max(), F::OVERFLOWN);
    check(std::numeric_limits<double>::denorm_min(), 0u);
    check(std::numeric_limits<float>::denorm_min(), 0u);
    EXPECT_TRUE(std::isnan(static_cast<float>(TypeParam(NOT_A_NUMBER))));
    EXPECT_EQ(TypeParam(3), TypeParam(3.0f));
}

TEST(SmallFloatFormats, Limits) {
    EXPECT_EQ(static_cast<float>(pattern<float16>(Format<float16>::LARGEST)), 65504.0f);
    EXPECT_EQ(static_cast<float>(pattern<float8_e4m3>(Format<float8_e4m3>::LARGEST)), 448.0f);
    EXPECT_EQ(static_cast<float>(pattern<float8_e5m2>(Format<float8_e5m2>::LARGEST)), 57344.0f);
}

// ── Rows ────────────────────────────────────────────────────────────────────

TYPED_TEST(SmallFloats, RowAccess) {
    const Layout layout({{"i", ColumnType::INT32}, {"x", this->TYPE}, {"y", this->TYPE}});
    Row row(layout);
    EXPECT_EQ(row.get<TypeParam>(1).bits(), 0);
    row.set(1, TypeParam(1.5f));
    row.set(2, TypeParam(-2.0f));
    EXPECT_EQ(row.get<TypeParam>(1), TypeParam(1.5f));
    EXPECT_THROW((void)row.get<float>(1), std::runtime_error);
    EXPECT_THROW(row.set(1, 1.5f), std::runtime_error);
    EXPECT_THROW(row.set(0, TypeParam(1.0f)), std::runtime_error);

    double d = 0;
    EXPECT_TRUE(row.get(1, d));
    EXPECT_EQ(d, 1.5);
    TypeParam narrow;
    row.set(0, int32_t{7});
    EXPECT_TRUE(row.get(0, narrow));
    EXPECT_EQ(narrow, TypeParam(7.0f));

    std::vector<TypeParam> values(2);
    std::span<TypeParam>   view(values);
    row.get(1, view);
    EXPECT_EQ(values[1], TypeParam(-2.0f));
    values[0] = TypeParam(4.0f);
    row.set(1, std::span<const TypeParam>(values));
    row.ref<TypeParam>(2) = TypeParam(8.0f);
    row.visit(1, [](size_t, auto& value) {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, TypeParam>) value = TypeParam(static_cast<float>(value) * 2);
    }, 2);
    std::ostringstream text;
    text << row;
    EXPECT_EQ(text.str(), "7, 8, 16");
    visitors::stats_visitor stats;
    row.visitConst(stats);
    EXPECT_EQ(stats.count, 3u);
    EXPECT_EQ(stats.max, 16.0);
}

TYPED_TEST(SmallFloats, StaticRowConvertsNumbers) {
    const LayoutStatic<TypeParam, double, std::string> layout;
    typename decltype(layout)::RowType row(layout);
    row.template set<0>(1.5f);
    EXPECT_EQ(row.template get<0>(), TypeParam(1.5f));
    row.set(0, 2.5);
    row.set(1, TypeParam(3.0f));
    EXPECT_THROW(row.set(2, TypeParam(3.0f)), std::runtime_error);
    EXPECT_EQ(row.template get<TypeParam>(0), TypeParam(2.5f));
    float f = 0;
    EXPECT_TRUE(row.get(0, f));
    EXPECT_EQ(f, 2.5f);
    EXPECT_EQ(row.template get<double>(1), 3.0);
}

// ── Codecs ──────────────────────────────────────────────────────────────────

/// Every row codec writes the bytes that it writes for unsigned integers of the same size, in one
/// group with them. The columns are mixed to show that.
using FloatLayout   = LayoutStatic<float8_e5m2, uint16_t, std::string, float16, bool, uint8_t, float8_e4m3, double, float16>;
using IntegerLayout = LayoutStatic<uint8_t, uint16_t, std::string, uint16_t, bool, uint8_t, uint8_t, double, uint16_t>;

Layout dynamicLayout(const auto& types) {
    Layout layout;
    for (const ColumnType type : types) layout.addColumn({"c" + std::to_string(layout.columnCount()), type});
    return layout;
}

/// All patterns of each type occur, in steps that repeat, count and jump.
struct Patterns {
    uint8_t e5m2, e4m3, u8;
    uint16_t half, half2, u16;
};
std::vector<Patterns> allPatterns() {
    std::vector<Patterns> rows;
    std::mt19937 random(12);
    for (unsigned i = 0; i < 65536; ++i) {
        const auto jump = static_cast<uint16_t>(random());
        rows.push_back({static_cast<uint8_t>(i), static_cast<uint8_t>(i / 3), static_cast<uint8_t>(jump), static_cast<uint16_t>(i),
                        static_cast<uint16_t>(i / 5 * 0x9E37), static_cast<uint16_t>(i % 7 == 0 ? jump : 0x7E01)});
    }
    return rows;
}

template<typename RowT>
void fill(RowT& row, const Patterns& p, bool as_floats) {
    if (as_floats) {
        row.set(0, float8_e5m2::fromBits(p.e5m2));
        row.set(3, float16::fromBits(p.half));
        row.set(6, float8_e4m3::fromBits(p.e4m3));
        row.set(8, float16::fromBits(p.half2));
    } else {
        row.set(0, p.e5m2);
        row.set(3, p.half);
        row.set(6, p.e4m3);
        row.set(8, p.half2);
    }
    row.set(1, p.u16);
    row.set(2, std::string(p.half % 100 == 0 ? "text" : ""));
    row.set(4, p.half % 9 == 0);
    row.set(5, p.u8);
    row.set(7, p.half * 0.5);
}

template<typename RowT>
bool holds(const RowT& row, const Patterns& p) {
    return row.template get<float8_e5m2>(0).bits() == p.e5m2 && row.template get<float16>(3).bits() == p.half &&
           row.template get<float8_e4m3>(6).bits() == p.e4m3 && row.template get<float16>(8).bits() == p.half2 &&
           row.template get<uint16_t>(1) == p.u16 && row.template get<uint8_t>(5) == p.u8;
}

template<template<typename> class Codec, typename FloatsT, typename IntegersT>
void checkCodec(const FloatsT& floats, const IntegersT& integers) {
    Codec<FloatsT> encoder, decoder;
    Codec<IntegersT> reference;
    encoder.setup(floats);
    decoder.setup(floats);
    reference.setup(integers);
    typename FloatsT::RowType row(floats), decoded(floats);
    typename IntegersT::RowType integer_row(integers);
    size_t index = 0;
    for (const Patterns& p : allPatterns()) {
        if (index % 1000 == 0) { encoder.reset(); decoder.reset(); reference.reset(); }
        fill(row, p, true);
        fill(integer_row, p, false);
        ByteBuffer buffer, expected;
        const auto bytes = encoder.serialize(row, buffer);
        const auto wanted = reference.serialize(integer_row, expected);
        ASSERT_TRUE(std::ranges::equal(bytes, wanted)) << "row " << index;
        if (!bytes.empty()) decoder.deserialize(bytes, decoded);
        ASSERT_TRUE(holds(decoded, p)) << "row " << index;
        ++index;
    }
}

template<template<typename> class Codec>
void checkCodecInBothLayouts() {
    checkCodec<Codec>(FloatLayout(), IntegerLayout());
    checkCodec<Codec>(dynamicLayout(FloatLayout::COLUMN_TYPES), dynamicLayout(IntegerLayout::COLUMN_TYPES));
}

TEST(SmallFloatCodecs, Flat001)  { checkCodecInBothLayouts<RowCodecFlat001>(); }
TEST(SmallFloatCodecs, ZoH001)   { checkCodecInBothLayouts<RowCodecZoH001>(); }
TEST(SmallFloatCodecs, Delta002) { checkCodecInBothLayouts<RowCodecDelta002>(); }
TEST(SmallFloatCodecs, Delta003) { checkCodecInBothLayouts<RowCodecDelta003>(); }

// ── Files ───────────────────────────────────────────────────────────────────

template<template<typename> class WriterT, typename LayoutT>
void checkFile(const std::filesystem::path& file, FileFlags row_codec, const LayoutT& layout) {
    const auto patterns = allPatterns();
    {
        WriterT<LayoutT> writer(layout);
        ASSERT_TRUE(writer.open(file, true, 1, 64)) << writer.getErrorMsg();
        for (const Patterns& p : patterns) {
            fill(writer.row(), p, true);
            writer.writeRow();
        }
    }
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(reader.fileFlags() & ROW_CODEC_FLAGS_MASK, row_codec);
    EXPECT_TRUE(std::ranges::equal(reader.layout().columnTypes(), layout.columnTypes()));
    Reader<FloatLayout> fixed;
    ASSERT_TRUE(fixed.open(file)) << fixed.getErrorMsg();
    for (const Patterns& p : patterns) {
        ASSERT_TRUE(reader.readNext());
        ASSERT_TRUE(holds(reader.row(), p));
        ASSERT_TRUE(fixed.readNext());
        ASSERT_TRUE(holds(fixed.row(), p));
    }
    EXPECT_FALSE(reader.readNext());
    ReaderDirectAccess<Layout> direct;
    ASSERT_TRUE(direct.open(file)) << direct.getErrorMsg();
    for (const size_t index : {size_t{65535}, size_t{31}, size_t{40000}}) {
        ASSERT_TRUE(direct.read(index));
        EXPECT_TRUE(holds(direct.row(), patterns[index]));
    }
    Reader<IntegerLayout> integers;
    EXPECT_FALSE(integers.open(file));
}

TEST(SmallFloatFiles, EveryRowCodec) {
    const bcsv_test::ScopedTempDir dir("small_float_files");
    const auto check = [&](const auto& layout) {
        checkFile<WriterFlat>(dir.path() / "flat.bcsv", FileFlags::NONE, layout);
        checkFile<WriterZoH>(dir.path() / "zoh.bcsv", FileFlags::ZERO_ORDER_HOLD, layout);
        checkFile<WriterDelta>(dir.path() / "delta.bcsv", FileFlags::DELTA_ENCODING, layout);
        checkFile<WriterDeltaSparse>(dir.path() / "delta_sparse.bcsv", FileFlags::DELTA_SPARSE, layout);
    };
    check(dynamicLayout(FloatLayout::COLUMN_TYPES));
    check(FloatLayout());
}

// ── CSV ─────────────────────────────────────────────────────────────────────

TYPED_TEST(SmallFloats, CsvRoundTripOfEveryPattern) {
    const bcsv_test::ScopedTempDir dir("small_float_csv");
    const Layout layout({{"x", this->TYPE}});
    for (const char decimal : {'.', ','}) {
        const auto file = (dir.path() / "x.csv").string();
        {
            CsvWriter<Layout> writer(layout, ';', decimal);
            ASSERT_TRUE(writer.open(file, true));
            for (unsigned bits = 0; bits < this->PATTERNS; ++bits) {
                writer.row().set(0, pattern<TypeParam>(bits));
                writer.writeRow();
            }
        }
        CsvReader<Layout> reader(layout, ';', decimal);
        ASSERT_TRUE(reader.open(file));
        for (unsigned bits = 0; bits < this->PATTERNS; ++bits) {
            ASSERT_TRUE(reader.readNext());
            const TypeParam value = pattern<TypeParam>(bits);
            const TypeParam read  = reader.row().get<TypeParam>(0);
            if (value == value) ASSERT_EQ(read.bits(), bits);
            else ASSERT_TRUE(std::isnan(static_cast<float>(read))) << bits;
        }
        EXPECT_EQ(reader.parseErrorCount(), 0u);
    }
}

template<typename T>
std::pair<CellStatus, double> parse(const char* cell) {
    T value;
    std::string scratch;
    const CellStatus status = parseCell(cell, '.', value, scratch);
    return {status, static_cast<double>(value)};
}

TEST(SmallFloatCsv, CellStatus) {
    using Result = std::pair<CellStatus, double>;
    EXPECT_EQ(parse<float16>("1.5"), Result(CellStatus::OK, 1.5));
    EXPECT_EQ(parse<float16>(" \"+2\" "), Result(CellStatus::OK, 2.0));
    EXPECT_EQ(parse<float16>(""), Result(CellStatus::EMPTY, 0.0));
    EXPECT_EQ(parse<float16>("0.1"), Result(CellStatus::INEXACT, 0.0999755859375));
    EXPECT_EQ(parse<float16>("65519"), Result(CellStatus::INEXACT, 65504.0));
    EXPECT_EQ(parse<float16>("65520"), Result(CellStatus::OUT_OF_RANGE, 0.0));
    EXPECT_EQ(parse<float16>("1e-9"), Result(CellStatus::OUT_OF_RANGE, 0.0));
    EXPECT_EQ(parse<float16>("-inf"), Result(CellStatus::OK, -INF));
    EXPECT_EQ(parse<float16>("x"), Result(CellStatus::INVALID, 0.0));
    EXPECT_EQ(parse<float8_e5m2>("inf"), Result(CellStatus::OK, INF));
    EXPECT_EQ(parse<float8_e4m3>("448"), Result(CellStatus::OK, 448.0));
    EXPECT_EQ(parse<float8_e4m3>("inf"), Result(CellStatus::OUT_OF_RANGE, 0.0));
    EXPECT_EQ(parse<float8_e4m3>("500"), Result(CellStatus::OUT_OF_RANGE, 0.0));
    EXPECT_EQ(parse<float8_e4m3>("nan").first, CellStatus::OK);
}

// ── Sampler ─────────────────────────────────────────────────────────────────

TEST(SmallFloatSampler, FiltersSelectsAndCalculates) {
    const bcsv_test::ScopedTempDir dir("small_float_sampler");
    const auto file = dir.path() / "s.bcsv";
    {
        Writer<Layout> writer(Layout({{"h", ColumnType::FLOAT16}, {"a", ColumnType::FLOAT8_E4M3}, {"b", ColumnType::FLOAT8_E5M2}}));
        ASSERT_TRUE(writer.open(file, true));
        for (int i = 0; i < 8; ++i) {
            writer.row().set(0, float16(i * 0.5f));
            writer.row().set(1, float8_e4m3(i));
            writer.row().set(2, float8_e5m2(-i));
            writer.writeRow();
        }
    }
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file));
    Sampler<Layout> sampler(reader);
    ASSERT_TRUE(sampler.setConditional("X[0][0] >= 2.0 && X[0][1] != 5").success);
    ASSERT_TRUE(sampler.setSelection("X[-1][0], X[0][1], X[0][2], X[0][0] + X[0][1]").success);
    EXPECT_EQ(sampler.outputLayout().columnTypes(),
              (std::vector{ColumnType::FLOAT16, ColumnType::FLOAT8_E4M3, ColumnType::FLOAT8_E5M2, ColumnType::DOUBLE}));
    for (const int i : {4, 6, 7}) {
        ASSERT_TRUE(sampler.next());
        EXPECT_EQ(sampler.row().get<float16>(0), float16((i - 1) * 0.5f));
        EXPECT_EQ(sampler.row().get<float8_e4m3>(1), float8_e4m3(i));
        EXPECT_EQ(sampler.row().get<float8_e5m2>(2), float8_e5m2(-i));
        EXPECT_EQ(sampler.row().get<double>(3), i * 1.5);
    }
    EXPECT_FALSE(sampler.next());
    EXPECT_NE(sampler.disassemble().find("LOAD_FLOAT8_E5M2"), std::string::npos);
}

// ── Tools ───────────────────────────────────────────────────────────────────

/// bcsvCompare: one changed bit is a difference, unless both values are NaN or both are zero.
TYPED_TEST(SmallFloats, CompareFindsEachChangedBit) {
    const Layout layout({{"x", this->TYPE}});
    Row a(layout), b(layout);
    for (unsigned bits = 0; bits < this->PATTERNS; ++bits) {
        a.set(0, pattern<TypeParam>(bits));
        for (unsigned bit = 1; bit < this->PATTERNS; bit <<= 1) {
            b.set(0, pattern<TypeParam>(bits ^ bit));
            const double x = static_cast<double>(a.get<TypeParam>(0)), y = static_cast<double>(b.get<TypeParam>(0));
            ASSERT_EQ(bcsv_compare::compareCellStrict(a, b, 0, this->TYPE, 0.0), x == y || (std::isnan(x) && std::isnan(y)));
        }
    }
}

TEST(SmallFloatTools, ToleranceKeepsInfinitiesEqual) {
    const Layout layout({{"h", ColumnType::FLOAT16}, {"f", ColumnType::FLOAT}});
    Row inf(layout), negative(layout);
    inf.set(0, float16(INF));
    inf.set(1, static_cast<float>(INF));
    negative.set(0, float16(-INF));
    negative.set(1, static_cast<float>(-INF));
    for (const double tol : {0.0, 0.1}) {
        for (size_t col = 0; col < 2; ++col) {
            const ColumnType type = layout.columnType(col);
            EXPECT_TRUE(bcsv_compare::compareCellStrict(inf, inf, col, type, tol)) << col << " " << tol;
            EXPECT_FALSE(bcsv_compare::compareCellStrict(inf, negative, col, type, tol)) << col << " " << tol;
        }
        EXPECT_TRUE(bcsv_compare::cmpFloats(inf, 0, inf, 1, tol)) << tol;
        EXPECT_FALSE(bcsv_compare::cmpFloats(inf, 0, negative, 1, tol)) << tol;
        bcsv_validation::RoundTripValidator same(10, tol), other(10, tol);
        EXPECT_TRUE(same.compareRow(0, inf, inf, layout)) << tol;
        EXPECT_FALSE(other.compareRow(0, inf, negative, layout)) << tol;
    }
}

TEST(SmallFloatTools, CompareAcrossTypes) {
    using bcsv_compare::compareCellWithStrategy, bcsv_compare::promoteType;
    const Layout layout({{"h", ColumnType::FLOAT16}, {"e", ColumnType::FLOAT8_E4M3}, {"d", ColumnType::DOUBLE}, {"i", ColumnType::INT8}, {"s", ColumnType::STRING}});
    Row row(layout);
    row.set(0, float16(3.0f));
    row.set(1, float8_e4m3(3.0f));
    row.set(2, 3.0);
    row.set(3, int8_t{3});
    row.set(4, std::string("3"));
    const auto equal = [&](size_t a, size_t b) {
        const ColumnType ta = layout.columnType(a), tb = layout.columnType(b);
        return compareCellWithStrategy(row, a, row, b, ta, tb, promoteType(ta, tb), 0.0, false, true);
    };
    for (size_t a = 0; a < 5; ++a)
        for (size_t b = 0; b < 5; ++b)
            EXPECT_TRUE(equal(a, b)) << a << " " << b;
    row.set(1, float8_e4m3(3.25f));
    for (const size_t b : {0u, 2u, 3u, 4u}) EXPECT_FALSE(equal(1, b)) << b;
}

template<typename T>
struct Cast { T value; uint64_t clamped; bool loses; };

template<typename T, typename Src>
Cast<T> cast(Src value, double tol = 0.0) {
    uint64_t clamped = 0, oor = 0, unparseable = 0;
    const T result = std::get<T>(bcsv_cli::coerce(toColumnType<T>(), value, tol, clamped));
    return {result, clamped, bcsv_cli::cellLoses(toColumnType<T>(), value, tol, oor, unparseable)};
}

TEST(SmallFloatTools, CastReportsEveryLoss) {
    const auto expect = [](const auto& result, double value, bool loses) {
        const double stored = static_cast<double>(result.value);
        EXPECT_TRUE(stored == value || (std::isnan(stored) && std::isnan(value))) << stored << " instead of " << value;
        EXPECT_EQ(result.loses, loses) << value;
        EXPECT_EQ(result.clamped, loses ? 1u : 0u) << value;
    };
    expect(cast<float16>(int32_t{2048}), 2048, false);
    expect(cast<float16>(int32_t{2049}), 2048, true);
    expect(cast<float16>(int64_t{1} << 40), INF, true);
    expect(cast<float16>(0.5), 0.5, false);
    expect(cast<float16>(0.1), 0.0999755859375, true);
    expect(cast<float16>(0.1, 1e-3), 0.0999755859375, false);
    expect(cast<float16>(-INF), -INF, false);
    expect(cast<float8_e4m3>(INF, 1e9), NOT_A_NUMBER, true);
    expect(cast<float8_e4m3>(1000.0f, 1e9), NOT_A_NUMBER, true);
    expect(cast<float8_e4m3>(NOT_A_NUMBER), NOT_A_NUMBER, false);
    expect(cast<float16>(float8_e4m3(448.0f)), 448, false);
    expect(cast<float8_e4m3>(float16(449.0f)), 448, true);
    expect(cast<double>(float16(0.1f)), 0.0999755859375, false);
    expect(cast<int8_t>(float16(-3.0f)), -3, false);
    expect(cast<int8_t>(float16(300.0f)), 127, true);
    expect(cast<bool>(float8_e5m2(1.0f)), 1, false);
    // by value: the digit count of the text differs between standard libraries
    EXPECT_EQ(std::stof(cast<std::string>(float16(0.1f)).value), 0.0999755859375f);
}

TEST(SmallFloatTools, ProbeNeverWidens) {
    const auto probe = [](ColumnType type, std::initializer_list<double> values) {
        bcsv_cli::ColumnProbeState state;
        state.init(type, 0, false, 0.0);
        for (const double v : values) state.visit(v);
        return state.optimal_type;
    };
    EXPECT_EQ(probe(ColumnType::FLOAT16, {1, 200}), ColumnType::UINT8);
    EXPECT_EQ(probe(ColumnType::FLOAT16, {1, 200.5}), ColumnType::FLOAT16);
    EXPECT_EQ(probe(ColumnType::FLOAT8_E5M2, {0, 57344}), ColumnType::FLOAT8_E5M2);
    EXPECT_EQ(probe(ColumnType::FLOAT8_E4M3, {0, 1}), ColumnType::BOOL);
    EXPECT_EQ(probe(ColumnType::DOUBLE, {0.5}), ColumnType::FLOAT);
}

} // namespace
