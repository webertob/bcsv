/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file column_projection_test.cpp
 * @brief Column-projected Delta002 decode (ADR-0018, 1.6.1).
 *
 *  - Reader::setDecodeMask() on a delta (Delta002) file: every selected subset
 *    of columns reads exactly the values of a full decode, for Layout and
 *    LayoutStatic, across packets, empty/unchanged strings, FoC/ZoH codes and
 *    all scalar types including small floats.
 *  - Other row codecs (flat, zoh, delta_sparse) ignore the mask and still read
 *    every column correctly.
 *  - Skipped column payloads are still validated against the buffer size, so
 *    damage is reported and not silently passed over.
 *  - Mask contract errors: wrong size, before open(), after readNext().
 */

#include <gtest/gtest.h>
#include <bcsv/bcsv.h>

#include "../test_temp_utils.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;

class ColumnProjectionTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = bcsv_test::unique_temp_dir(
            std::string("column_projection_") + info->test_suite_name() + "_" + info->name());
        fs::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    fs::path path(const std::string& name) const { return dir_ / name; }

    fs::path dir_;
};

Layout makeLayout() {
    return Layout(
        {"t", "f", "d", "i8", "i16", "i32", "i64", "u8", "u16", "u32",
         "b0", "b1", "s0", "s1", "s2", "h", "e4"},
        {ColumnType::UINT64, ColumnType::FLOAT, ColumnType::DOUBLE,
         ColumnType::INT8, ColumnType::INT16, ColumnType::INT32, ColumnType::INT64,
         ColumnType::UINT8, ColumnType::UINT16, ColumnType::UINT32,
         ColumnType::BOOL, ColumnType::BOOL,
         ColumnType::STRING, ColumnType::STRING, ColumnType::STRING,
         ColumnType::FLOAT16, ColumnType::FLOAT8_E4M3});
}

void fillRow(Row& r, uint64_t i) {
    r.set<uint64_t>(0, 1000 * i);
    r.set<float>(1, static_cast<float>(std::sin(static_cast<double>(i) * 0.01)));
    r.set<double>(2, static_cast<double>(i / 50) * 0.5);          // steps: ZoH/FoC
    r.set<int8_t>(3, static_cast<int8_t>(static_cast<int>(i % 200) - 100));
    r.set<int16_t>(4, static_cast<int16_t>((i * 7) % 3000) - 1500);
    r.set<int32_t>(5, static_cast<int32_t>(i * 12345));
    r.set<int64_t>(6, static_cast<int64_t>(i) * 1'000'000'000LL);
    r.set<uint8_t>(7, static_cast<uint8_t>((i / 100) % 3));
    r.set<uint16_t>(8, static_cast<uint16_t>((i * 31) % 65535));
    r.set<uint32_t>(9, static_cast<uint32_t>(i * 997));
    r.set<bool>(10, ((i / 37) % 2) != 0);
    r.set<bool>(11, (i % 5) == 0);
    // Strings: unchanged runs, empty values and a string that changes per row.
    if (i % 500 == 0)      r.set(12, std::string("zero"));
    else if (i % 97 == 0)  r.set(12, std::string());
    else                   r.set(12, std::string("val") + std::to_string(i % 7));
    r.set(13, (i % 1000 == 0) ? std::string() : std::string("kind-") + std::to_string((i / 300) % 4));
    r.set(14, std::string("text-") + std::to_string(i));
    r.set(15, float16::fromBits(static_cast<uint16_t>(i % 60000)));
    r.set(16, float8_e4m3::fromBits(static_cast<uint8_t>(i % 200)));
}

bool cellEqual(const Row& a, const Row& b, size_t col, ColumnType type) {
    switch (type) {
        case ColumnType::BOOL:        return a.get<bool>(col) == b.get<bool>(col);
        case ColumnType::UINT8:       return a.get<uint8_t>(col) == b.get<uint8_t>(col);
        case ColumnType::UINT16:      return a.get<uint16_t>(col) == b.get<uint16_t>(col);
        case ColumnType::UINT32:      return a.get<uint32_t>(col) == b.get<uint32_t>(col);
        case ColumnType::UINT64:      return a.get<uint64_t>(col) == b.get<uint64_t>(col);
        case ColumnType::INT8:        return a.get<int8_t>(col) == b.get<int8_t>(col);
        case ColumnType::INT16:       return a.get<int16_t>(col) == b.get<int16_t>(col);
        case ColumnType::INT32:       return a.get<int32_t>(col) == b.get<int32_t>(col);
        case ColumnType::INT64:       return a.get<int64_t>(col) == b.get<int64_t>(col);
        case ColumnType::FLOAT: {
            const float x = a.get<float>(col), y = b.get<float>(col);
            return std::memcmp(&x, &y, sizeof x) == 0;
        }
        case ColumnType::DOUBLE: {
            const double x = a.get<double>(col), y = b.get<double>(col);
            return std::memcmp(&x, &y, sizeof x) == 0;
        }
        case ColumnType::FLOAT16:     return a.get<float16>(col).bits() == b.get<float16>(col).bits();
        case ColumnType::FLOAT8_E4M3: return a.get<float8_e4m3>(col).bits() == b.get<float8_e4m3>(col).bits();
        case ColumnType::FLOAT8_E5M2: return a.get<float8_e5m2>(col).bits() == b.get<float8_e5m2>(col).bits();
        case ColumnType::STRING:      return a.get<std::string>(col) == b.get<std::string>(col);
        default:                      return false;
    }
}

// ── Delta002 (dynamic Layout) ────────────────────────────────────────────

TEST_F(ColumnProjectionTest, MaskedSubsetsMatchFullDecode) {
    const Layout layout = makeLayout();
    constexpr uint64_t N_ROWS = 4000;
    const fs::path p = path("projected.bcsv");
    {
        WriterDelta<Layout> w(layout);
        ASSERT_TRUE(w.open(p, true, 1, 64, FileFlags::BATCH_COMPRESS)) << w.getErrorMsg();
        for (uint64_t i = 0; i < N_ROWS; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.close();
    }

    const size_t n = layout.columnCount();
    ASSERT_EQ(n, 17u);

    // Every mask: all false, all true, each single column class, mixed.
    std::vector<std::vector<bool>> masks;
    masks.emplace_back(n, false);
    masks.emplace_back(n, true);
    for (size_t c = 0; c < n; ++c) {
        std::vector<bool> m(n, false); m[c] = true; masks.push_back(m);
    }
    for (std::vector<size_t> sel : {std::vector<size_t>{0},
                                    {1, 7, 15, 16},
                                    {12, 13, 14},
                                    {10, 11},
                                    {2, 4, 6, 8, 12, 15}}) {
        std::vector<bool> m(n, false);
        for (size_t c : sel) m[c] = true;
        masks.push_back(m);
    }

    Row expected(layout);
    for (const auto& mask : masks) {
        Reader<Layout> r;
        ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
        ASSERT_NO_THROW(r.setDecodeMask(mask));

        // Also covers an all-false mask: the skip path must consume every
        // payload byte and deliver all rows.
        uint64_t i = 0;
        while (r.readNext()) {
            ASSERT_LT(i, N_ROWS) << "too many rows";
            fillRow(expected, i);
            for (size_t c = 0; c < n; ++c) {
                if (!mask[c]) continue;
                ASSERT_TRUE(cellEqual(r.row(), expected, c, layout.columnType(c)))
                    << "mask mismatch at row " << i << " column " << c;
            }
            ++i;
        }
        r.close();
        EXPECT_EQ(i, N_ROWS) << "row count differs with a mask";
    }

    // Empty mask = decode every column (all values correct).
    Reader<Layout> r;
    ASSERT_TRUE(r.open(p));
    r.setDecodeMask({});
    Row expectedRow(layout);
    uint64_t i = 0;
    while (r.readNext()) {
        fillRow(expectedRow, i);
        for (size_t c = 0; c < n; ++c)
            ASSERT_TRUE(cellEqual(r.row(), expectedRow, c, layout.columnType(c)))
                << "empty mask row " << i << " column " << c;
        ++i;
    }
    EXPECT_EQ(i, N_ROWS);
}

TEST_F(ColumnProjectionTest, MaskContractErrors) {
    const Layout layout = makeLayout();
    const fs::path p = path("contract.bcsv");
    {
        WriterDelta<Layout> w(layout);
        ASSERT_TRUE(w.open(p, true, 1, 64, FileFlags::BATCH_COMPRESS));
        for (uint64_t i = 0; i < 10; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.close();
    }

    Reader<Layout> notOpen;
    EXPECT_THROW(notOpen.setDecodeMask(std::vector<bool>(layout.columnCount(), true)),
                 std::logic_error);

    Reader<Layout> r;
    ASSERT_TRUE(r.open(p));
    EXPECT_THROW(r.setDecodeMask(std::vector<bool>(1, true)), std::invalid_argument);

    ASSERT_TRUE(r.readNext());
    EXPECT_THROW(r.setDecodeMask(std::vector<bool>(layout.columnCount(), true)),
                 std::logic_error);
    r.close();
}

// ── Direct codec: skipped payloads are still validated ───────────────────

TEST_F(ColumnProjectionTest, SkippedPayloadSizesAreValidated) {
    {
        const Layout layout({"x"}, {ColumnType::UINT64});
        Row row(layout);
        row.set<uint64_t>(0, 0x1122334455667788ULL);
        RowCodecDelta002<Layout> enc;
        enc.setup(layout);
        ByteBuffer buf;
        auto bytes = enc.serialize(row, buf);
        ASSERT_GT(bytes.size(), 2u);
        std::vector<std::byte> truncated(bytes.begin(), bytes.end() - 1);

        RowCodecDelta002<Layout> dec;
        dec.setup(layout);
        dec.setDecodeMask({false});
        Row out(layout);
        EXPECT_THROW(dec.deserialize(truncated, out), std::runtime_error);
    }
    {
        const Layout layout({"s"}, {ColumnType::STRING});
        Row row(layout);
        row.set(0, std::string("hello"));
        RowCodecDelta002<Layout> enc;
        enc.setup(layout);
        ByteBuffer buf;
        auto bytes = enc.serialize(row, buf);
        ASSERT_GT(bytes.size(), 2u);
        std::vector<std::byte> truncated(bytes.begin(), bytes.end() - 1);

        RowCodecDelta002<Layout> dec;
        dec.setup(layout);
        dec.setDecodeMask({false});
        Row out(layout);
        EXPECT_THROW(dec.deserialize(truncated, out), std::runtime_error);
    }
}

// ── Other row codecs ignore the mask ─────────────────────────────────────

template<typename WriterT>
void checkCodecIgnoresMask(const fs::path& dir, const std::string& tag, bool maskApplies) {
    const Layout layout({"t", "d", "s", "b"},
                        {ColumnType::UINT64, ColumnType::DOUBLE, ColumnType::STRING, ColumnType::BOOL});
    constexpr uint64_t N = 1200;
    const fs::path p = dir / (tag + ".bcsv");
    {
        WriterT w(layout);
        w.setCreationTime(0);
        ASSERT_TRUE(w.open(p, true, 1, 64, FileFlags::BATCH_COMPRESS)) << w.getErrorMsg();
        for (uint64_t i = 0; i < N; ++i) {
            w.row().template set<uint64_t>(0, 1000 * i);
            w.row().template set<double>(1, static_cast<double>(i) * 0.25);
            w.row().set(2, std::string("text-") + std::to_string(i % 13));
            w.row().template set<bool>(3, (i % 3) == 0);
            w.writeRow();
        }
        w.close();
    }
    Reader<Layout> r;
    ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
    ASSERT_NO_THROW(r.setDecodeMask({true, false, false, false}));

    Row expected(layout);
    uint64_t i = 0;
    while (r.readNext()) {
        expected.set<uint64_t>(0, 1000 * i);
        expected.set<double>(1, static_cast<double>(i) * 0.25);
        expected.set(2, std::string("text-") + std::to_string(i % 13));
        expected.set<bool>(3, (i % 3) == 0);
        // Other row codecs ignore the mask; Delta002 (the control) leaves the
        // unselected columns stale, so only the selected column is compared.
        for (size_t c = 0; c < (maskApplies ? 1u : 4u); ++c)
            ASSERT_TRUE(cellEqual(r.row(), expected, c, layout.columnType(c)))
                << tag << " row " << i << " column " << c;
        ++i;
    }
    EXPECT_EQ(i, N);
}

TEST_F(ColumnProjectionTest, OtherCodecsIgnoreTheMask) {
    checkCodecIgnoresMask<WriterFlat<Layout>>(dir_, "flat", false);
    checkCodecIgnoresMask<WriterZoH<Layout>>(dir_, "zoh", false);
    checkCodecIgnoresMask<WriterDeltaSparse<Layout>>(dir_, "delta_sparse", false);
    // Delta002 as the control: the mask actually applies there.
    checkCodecIgnoresMask<WriterDelta<Layout>>(dir_, "delta", true);
}

// ── LayoutStatic ─────────────────────────────────────────────────────────

using StaticLayout = LayoutStatic<uint64_t, float, double, bool, std::string, int16_t>;

TEST_F(ColumnProjectionTest, StaticLayoutMaskedSubsetsMatchFullDecode) {
    const StaticLayout layout({"t", "f", "d", "b", "s", "i"});
    constexpr uint64_t N = 3000;
    const fs::path p = path("static.bcsv");
    {
        Writer<StaticLayout> w(layout);
        ASSERT_TRUE(w.open(p, true, 1, 64, FileFlags::BATCH_COMPRESS)) << w.getErrorMsg();
        for (uint64_t k = 0; k < N; ++k) {
            auto& r = w.row();
            r.set<0>(1000 * k);
            r.set<1>(static_cast<float>(std::sin(static_cast<double>(k) * 0.01)));
            r.set<2>(static_cast<double>(k / 40) * 0.5);
            r.set<3>((k % 7) == 0);
            r.set<4>((k % 300 == 0) ? std::string() : std::string("kind-") + std::to_string((k / 200) % 5));
            r.set<5>(static_cast<int16_t>((k * 13) % 2000) - 1000);
            w.writeRow();
        }
        w.close();
    }

    const std::vector<std::vector<bool>> masks = {
        {false, false, false, false, false, false},
        {true,  true,  true,  true,  true,  true},
        {false, false, false, false, true,  false},   // string only
        {true,  false, true,  false, true,  false},   // mixed
        {false, false, false, true,  false, false},   // bool only
        {false, true,  false, false, false, true},    // float + int16
    };

    for (const auto& mask : masks) {
        Reader<StaticLayout> r;
        ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
        ASSERT_NO_THROW(r.setDecodeMask(mask));
        uint64_t k = 0;
        while (r.readNext()) {
            ASSERT_LT(k, N);
            if (mask[0]) { EXPECT_EQ(r.row().get<0>(), 1000 * k); }
            if (mask[1]) {
                EXPECT_EQ(r.row().get<1>(),
                          static_cast<float>(std::sin(static_cast<double>(k) * 0.01)));
            }
            if (mask[2]) { EXPECT_EQ(r.row().get<2>(), static_cast<double>(k / 40) * 0.5); }
            if (mask[3]) { EXPECT_EQ(r.row().get<3>(), (k % 7) == 0); }
            if (mask[4]) {
                EXPECT_EQ(r.row().get<4>(),
                          (k % 300 == 0) ? std::string() : std::string("kind-") + std::to_string((k / 200) % 5));
            }
            if (mask[5]) {
                EXPECT_EQ(r.row().get<5>(), static_cast<int16_t>((k * 13) % 2000) - 1000);
            }
            ++k;
        }
        EXPECT_EQ(k, N);
    }
}

}  // namespace
