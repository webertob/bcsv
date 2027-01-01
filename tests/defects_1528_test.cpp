/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file defects_1528_test.cpp  Regression tests for the library defects fixed in 1.5.28. */

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "test_temp_utils.h"

namespace {
/// Delta rows, but the second one has length 0.
struct EmptySecondRow {
    bcsv::RowCodecDelta002<bcsv::Layout> codec;
    int rows = 0;
    void setup(const bcsv::Layout& layout) { codec.setup(layout); }
    void reset() noexcept { codec.reset(); rows = 0; }
    std::span<std::byte> serialize(const bcsv::Row& row, bcsv::ByteBuffer& buffer) {
        if (rows++ != 1) return codec.serialize(row, buffer);
        buffer.resize(0);
        return {buffer.data(), 0};
    }
};

/// Zero-order-hold or delta rows, but only the first packet starts anew.
template<typename Codec>
struct OnlyOnePacket {
    Codec codec;
    bool started = false;
    template<typename LayoutType> void setup(const LayoutType& layout) { codec.setup(layout); }
    void reset() noexcept { if (!std::exchange(started, true)) codec.reset(); }
    template<typename RowType> std::span<std::byte> serialize(const RowType& row, bcsv::ByteBuffer& buffer) { return codec.serialize(row, buffer); }
};
} // namespace

template<> struct bcsv::RowCodecFileFlags<EmptySecondRow> {
    static constexpr FileFlags value = FileFlags::DELTA_ENCODING;
};
template<typename Codec> struct bcsv::RowCodecFileFlags<OnlyOnePacket<Codec>> : bcsv::RowCodecFileFlags<Codec> {};

namespace {

using namespace bcsv;
namespace fs = std::filesystem;

class Defects1528Test : public ::testing::Test {
protected:
    std::string file(const std::string& name) const { return (dir_.path() / name).string(); }

    static std::string bytes(const std::string& path) {
        std::ifstream is(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(is), {}};
    }

    bcsv_test::ScopedTempDir dir_{"defects_1528"};
};

// The header is refused (names too long in total) after the file had been emptied,
// and the writer stayed open, so that a second open() failed too.
TEST_F(Defects1528Test, RefusedWriterOpenTouchesNothing) {
    Layout layout;
    for (int i = 0; i < 300; ++i) {
        layout.addColumn({std::to_string(i) + std::string(65000, 'n'), ColumnType::INT32});
    }
    std::ofstream(file("old.bcsv")) << "precious";

    WriterFlat<Layout> writer(layout);
    EXPECT_FALSE(writer.open(file("old.bcsv"), true));
    EXPECT_NE(writer.getErrorMsg().find("column-name size"), std::string::npos) << writer.getErrorMsg();
    EXPECT_FALSE(writer.isOpen());
    EXPECT_EQ(bytes(file("old.bcsv")), "precious");

    for (const char* name : {"new.bcsv", "sub/new.bcsv"}) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            EXPECT_FALSE(writer.open(file(name)));
            EXPECT_NE(writer.getErrorMsg().find("column-name size"), std::string::npos) << writer.getErrorMsg();
        }
        EXPECT_FALSE(fs::exists(file(name)));
    }
    EXPECT_FALSE(fs::exists(file("sub")));
}

// Without columns, or with VOID columns only, every row is empty. The readers took
// it for a repeat of the row before.
template<typename WriterType, typename LayoutType>
void rowsWithoutData(const std::string& path, const LayoutType& layout) {
    struct Kind { size_t level; FileFlags flags; };
    const Kind kinds[] = {
        {0, FileFlags::NONE}, {1, FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
        {1, FileFlags::BATCH_COMPRESS},
#endif
        {0, FileFlags::STREAM_MODE}, {1, FileFlags::STREAM_MODE},
    };
    for (const auto& kind : kinds) {
        SCOPED_TRACE("level " + std::to_string(kind.level) + " flags " + std::to_string(static_cast<int>(kind.flags)));
        const bool stream = kind.flags == FileFlags::STREAM_MODE;
        WriterType writer(layout);
        ASSERT_TRUE(writer.open(path, true, kind.level, 64, kind.flags)) << writer.getErrorMsg();
        for (int i = 0; i < 7; ++i) {
            writer.writeRow();
            if (i == 3) writer.flush();
        }
        writer.close();

        ReaderDirectAccess<Layout> reader;
        ASSERT_TRUE(reader.open(path, stream)) << reader.getErrorMsg();
        EXPECT_EQ(reader.rowCount(), 7u);
        size_t rows = 0;
        ASSERT_NO_THROW(while (reader.readNext()) ++rows);
        EXPECT_EQ(rows, 7u);
        if (stream) continue;
        for (size_t row : {5u, 0u, 3u, 6u}) EXPECT_TRUE(reader.read(row)) << row << ": " << reader.getErrorMsg();
        EXPECT_FALSE(reader.read(7));
    }
}

TEST_F(Defects1528Test, RowsWithoutData) {
    for (size_t columns : {0u, 1u, 3u}) {
        SCOPED_TRACE(std::to_string(columns) + " VOID columns");
        Layout layout;
        for (size_t i = 0; i < columns; ++i) layout.addColumn({"v" + std::to_string(i), ColumnType::VOID});
        { SCOPED_TRACE("flat");  rowsWithoutData<WriterFlat<Layout>>(file("f.bcsv"), layout); }
        { SCOPED_TRACE("zoh");   rowsWithoutData<WriterZoH<Layout>>(file("z.bcsv"), layout); }
        { SCOPED_TRACE("delta"); rowsWithoutData<WriterDelta<Layout>>(file("d.bcsv"), layout); }
    }
    const LayoutStatic<> none;
    { SCOPED_TRACE("static flat");  rowsWithoutData<WriterFlat<LayoutStatic<>>>(file("f.bcsv"), none); }
    { SCOPED_TRACE("static zoh");   rowsWithoutData<WriterZoH<LayoutStatic<>>>(file("z.bcsv"), none); }
    { SCOPED_TRACE("static delta"); rowsWithoutData<WriterDelta<LayoutStatic<>>>(file("d.bcsv"), none); }
}

// MSVC 19.44 reported C4702 (unreachable code) at /W4 /WX for columnName() and
// operator== of a layout without columns (B1). Both still work.
TEST_F(Defects1528Test, EmptyStaticLayoutHasNoColumnName) {
    const LayoutStatic<> none;
    EXPECT_THROW(LayoutStatic<>().columnName(0), std::out_of_range);
    EXPECT_TRUE(LayoutStatic<>{} == LayoutStatic<>{});
    EXPECT_TRUE(none == LayoutStatic<>{});
    EXPECT_TRUE(none == Layout{});
}

// 290 columns: MSVC 19.44 cannot compile std::tuple's copy and move constructors there (C1202).
// Numbers and BOOLs only: with strings its std::tuple cannot even be destroyed.
template<size_t... I>
LayoutStatic<std::conditional_t<I % 2 == 0, int32_t, bool>...> wideLayout(std::index_sequence<I...>);

TEST_F(Defects1528Test, WideStaticRowsCopyAndMove) {
    using Wide = decltype(wideLayout(std::make_index_sequence<290>{}));
    const std::string path = file("wide.bcsv");
    Writer<Wide, RowCodecDelta002<Wide>> writer{Wide()};
    ASSERT_TRUE(writer.open(path, true)) << writer.getErrorMsg();
    writer.row().set<0>(7);
    writer.row().set<1>(true);
    writer.writeRow();
    writer.close();

    Reader<Wide> reader;   // instantiates the copy constructors of every codec
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.readNext()) << reader.getErrorMsg();
    Wide::RowType copy = reader.row();
    const Wide::RowType moved = std::move(copy);
    EXPECT_EQ(moved.get<0>(), 7);
    EXPECT_TRUE(moved.get<1>());
    EXPECT_EQ(reader.row().get<0>(), 7);
}

TEST_F(Defects1528Test, VoidColumnBehindData) {
    Layout layout;
    layout.addColumn({"a", ColumnType::INT32});
    layout.addColumn({"v", ColumnType::VOID});
    const std::string path = file("mixed.bcsv");
    auto check = [&](auto&& writer) {
        ASSERT_TRUE(writer.open(path, true));
        for (int i = 0; i < 5; ++i) {
            writer.row().set(0, i);
            writer.writeRow();
        }
        writer.close();
        ReaderDirectAccess<Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        for (int i = 0; i < 5; ++i) {
            ASSERT_TRUE(reader.readNext());
            EXPECT_EQ(reader.row().get<int32_t>(0), i);
        }
        ASSERT_TRUE(reader.read(3)) << reader.getErrorMsg();
        EXPECT_EQ(reader.row().get<int32_t>(0), 3);
    };
    { SCOPED_TRACE("flat");  check(WriterFlat<Layout>(layout)); }
    { SCOPED_TRACE("zoh");   check(WriterZoH<Layout>(layout)); }
    { SCOPED_TRACE("delta"); check(WriterDelta<Layout>(layout)); }
}

// A repeat needs the zero-order-hold flag. Direct access returned the row before.
TEST_F(Defects1528Test, RepeatWithoutTheFlagIsRefusedByDirectAccess) {
    const std::string path = file("repeat.bcsv");
    Layout layout;
    layout.addColumn({"a", ColumnType::INT32});
    Writer<Layout, EmptySecondRow> writer(layout);
    ASSERT_TRUE(writer.open(path, true, 0, 64, FileFlags::NONE)) << writer.getErrorMsg();
    for (int i = 0; i < 3; ++i) {
        writer.row().set(0, i * 10 + 7);
        writer.writeRow();
    }
    writer.close();

    ReaderDirectAccess<Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.read(0));
    EXPECT_EQ(reader.row().get<int32_t>(0), 7);
    for (size_t row : {1u, 2u}) {   // the row behind it cannot be decoded either
        EXPECT_FALSE(reader.read(row));
        EXPECT_NE(reader.getErrorMsg().find("repeat row"), std::string::npos) << reader.getErrorMsg();
    }
    Reader<Layout> sequential;
    ASSERT_TRUE(sequential.open(path));
    ASSERT_TRUE(sequential.readNext());
    EXPECT_THROW(sequential.readNext(), std::runtime_error);
}

// The conversion is undefined: it stored INT_MIN or 0 and returned true.
template<typename T>
void expectIntegerFromDouble(double value, bool fits) {
    SCOPED_TRACE(std::to_string(value) + " into " + std::string(toString(toColumnType<T>())));
    Layout layout;
    layout.addColumn({"d", ColumnType::DOUBLE});
    layout.addColumn({"f", ColumnType::FLOAT});
    Row row(layout);
    row.set(0, value);
    row.set(1, static_cast<float>(value));
    T out = 77;
    EXPECT_EQ(row.get(0, out), fits);
    EXPECT_EQ(out, fits ? static_cast<T>(static_cast<int64_t>(value)) : T{77});
    const LayoutStatic<double, float> fixed;
    RowStatic<double, float> fixedRow(fixed);
    fixedRow.set(0, value);
    fixedRow.set(1, static_cast<float>(value));
    out = 77;
    EXPECT_EQ(fixedRow.get(0, out), fits);
    EXPECT_EQ(out, fits ? static_cast<T>(static_cast<int64_t>(value)) : T{77});
    if (static_cast<double>(static_cast<float>(value)) != value) return;
    out = 77;
    EXPECT_EQ(row.get(1, out), fits);
    EXPECT_EQ(fixedRow.get(1, out), fits);
}

TEST_F(Defects1528Test, IntegerFromAFloatingPointCell) {
    constexpr double inf = std::numeric_limits<double>::infinity();
    for (double value : {std::numeric_limits<double>::quiet_NaN(), inf, -inf, 1e30, -1e30}) {
        expectIntegerFromDouble<int8_t>(value, false);
        expectIntegerFromDouble<uint8_t>(value, false);
        expectIntegerFromDouble<int32_t>(value, false);
        expectIntegerFromDouble<uint32_t>(value, false);
        expectIntegerFromDouble<int64_t>(value, false);
        expectIntegerFromDouble<uint64_t>(value, false);
    }
    for (auto [value, fits] : std::initializer_list<std::pair<double, bool>>{{127.9, true}, {128.0, false}, {-128.9, true}, {-129.0, false}}) {
        expectIntegerFromDouble<int8_t>(value, fits);
    }
    for (auto [value, fits] : std::initializer_list<std::pair<double, bool>>{{255.5, true}, {256.0, false}, {-0.5, true}, {-1.0, false}}) {
        expectIntegerFromDouble<uint8_t>(value, fits);
    }
    for (auto [value, fits] : std::initializer_list<std::pair<double, bool>>{{2147483647.0, true}, {2147483648.0, false},
                               {-2147483648.0, true}, {-2147483649.0, false}}) {
        expectIntegerFromDouble<int32_t>(value, fits);
    }
    for (auto [value, fits] : std::initializer_list<std::pair<double, bool>>{{0x1p62, true}, {0x1p63, false}, {-0x1p63, true}, {-0x1.8p63, false}}) {
        expectIntegerFromDouble<int64_t>(value, fits);
    }
    expectIntegerFromDouble<uint64_t>(0x1p62, true);
    expectIntegerFromDouble<uint64_t>(0x1p64, false);
}

TEST_F(Defects1528Test, IntegerFromASmallFloatCell) {
    Layout layout;
    layout.addColumn({"h", ColumnType::FLOAT16});
    Row row(layout);
    for (auto [value, fits] : std::initializer_list<std::pair<float, bool>>{{127.0f, true}, {128.0f, false}, {-128.0f, true},
             {std::numeric_limits<float>::quiet_NaN(), false}, {std::numeric_limits<float>::infinity(), false}}) {
        row.set(0, static_cast<float16>(value));
        int8_t out = 77;
        EXPECT_EQ(row.get(0, out), fits) << value;
        EXPECT_EQ(out, fits ? static_cast<int8_t>(value) : int8_t{77}) << value;
    }
}

// As a double it rounds to INT64_MIN, and was stored without a parse error.
TEST_F(Defects1528Test, CsvIntegerBelowTheInt64Range) {
    std::ofstream(file("i.csv")) << "a\n-9223372036854775808\n-9223372036854775809\n";
    Layout layout;
    layout.addColumn({"a", ColumnType::INT64});
    CsvReader<Layout> reader(layout);
    ASSERT_TRUE(reader.open(file("i.csv")));
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<int64_t>(0), std::numeric_limits<int64_t>::min());
    EXPECT_EQ(reader.parseErrorCount(), 0u);
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<int64_t>(0), 0);
    EXPECT_EQ(reader.parseErrorCount(), 1u);
}

// memcmp() got null pointers: undefined behaviour, seen by UBSan.
TEST_F(Defects1528Test, LayoutsWithoutColumnsAreCompatible) {
    const Layout a, b;
    EXPECT_TRUE(a.isCompatible(b));
    EXPECT_TRUE(a == b);
    const LayoutStatic<> none;
    EXPECT_TRUE(none.isCompatible(a));
    EXPECT_TRUE(a.isCompatible(none));
}

// Rows for the tests of the row decoders, with a dynamic and with a static layout.
using MixedStatic = LayoutStatic<int32_t, std::string, bool, double, std::string>;

Layout mixedLayout() {
    return Layout({{"i", ColumnType::INT32}, {"s", ColumnType::STRING}, {"b", ColumnType::BOOL},
                   {"d", ColumnType::DOUBLE}, {"t", ColumnType::STRING}});
}

template<typename RowType>
void fillMixed(RowType& row, int32_t i, const std::string& text) {
    row.set(0, i);
    row.set(1, text);
    row.set(2, true);
    row.set(3, 1.5);
    row.set(4, std::string("end"));
}

/// The row as a copy of what the codec writes.
template<typename Codec, typename RowType>
std::vector<std::byte> encoded(Codec& codec, const RowType& row) {
    ByteBuffer buffer;
    const auto bytes = codec.serialize(row, buffer);
    return {bytes.begin(), bytes.end()};
}

template<typename Codec, typename LayoutType>
void expectBytesLeftOverRefused(const LayoutType& layout) {
    typename LayoutType::RowType row(layout), out(layout);
    Codec encoder, decoder;
    encoder.setup(layout);
    decoder.setup(layout);
    for (int i = 0; i < 4; ++i) {   // not only the first row of a packet
        fillMixed(row, i * 1000, "text " + std::to_string(i));
        const auto bytes = encoded(encoder, row);
        auto longer = bytes;
        longer.push_back(std::byte{0});
        Codec other = decoder;
        EXPECT_THROW(other.deserialize(longer, out), std::runtime_error) << "row " << i;
        ASSERT_NO_THROW(decoder.deserialize(bytes, out)) << "row " << i;
        EXPECT_EQ(out.template get<int32_t>(0), i * 1000);
        EXPECT_EQ(out.template get<std::string>(1), "text " + std::to_string(i));
        EXPECT_EQ(out.template get<std::string>(4), "end");
    }
}

// They were ignored, so that a damaged column type gave wrong values without an error.
TEST_F(Defects1528Test, RowWithBytesLeftOver) {
    const Layout layout = mixedLayout();
    const MixedStatic fixed({"i", "s", "b", "d", "t"});
    { SCOPED_TRACE("flat");         expectBytesLeftOverRefused<RowCodecFlat001<Layout>>(layout); }
    { SCOPED_TRACE("zoh");          expectBytesLeftOverRefused<RowCodecZoH001<Layout>>(layout); }
    { SCOPED_TRACE("delta");        expectBytesLeftOverRefused<RowCodecDelta002<Layout>>(layout); }
    { SCOPED_TRACE("static flat");  expectBytesLeftOverRefused<RowCodecFlat001<MixedStatic>>(fixed); }
    { SCOPED_TRACE("static zoh");   expectBytesLeftOverRefused<RowCodecZoH001<MixedStatic>>(fixed); }
    { SCOPED_TRACE("static delta"); expectBytesLeftOverRefused<RowCodecDelta002<MixedStatic>>(fixed); }
}

// Up to 1.5.9 a flat row with a string above 65535 bytes had the length and the bytes of the cut
// string, but the size of the whole one. Such files are good.
template<typename LayoutType>
void readsOldRowWithLongString(const LayoutType& layout) {
    typename LayoutType::RowType row(layout), out(layout);
    RowCodecFlat001<LayoutType> codec;
    codec.setup(layout);
    fillMixed(row, 7, std::string(MAX_STRING_LENGTH, 'x'));
    auto bytes = encoded(codec, row);
    bytes.resize(bytes.size() + 5000);
    ASSERT_NO_THROW(codec.deserialize(bytes, out));
    EXPECT_EQ(out.template get<std::string>(1), std::string(MAX_STRING_LENGTH, 'x'));
    EXPECT_EQ(out.template get<std::string>(4), "end");
}

TEST_F(Defects1528Test, OldFlatRowWithALongString) {
    { SCOPED_TRACE("dynamic"); readsOldRowWithLongString(mixedLayout()); }
    { SCOPED_TRACE("static");  readsOldRowWithLongString(MixedStatic({"i", "s", "b", "d", "t"})); }
}

// The cell kept its value from the packet before, or whatever read(index) had read last.
template<typename Codec, typename LayoutType>
void expectPartialFirstRowRefused(const std::string& path, const LayoutType& layout) {
    Writer<LayoutType, OnlyOnePacket<Codec>> writer(layout);
    ASSERT_TRUE(writer.open(path, true, 0, 64, FileFlags::NONE)) << writer.getErrorMsg();
    for (int i = 0; i < 6; ++i) {
        fillMixed(writer.row(), i, "constant");
        writer.writeRow();
        if (i == 2) writer.flush();
    }
    writer.close();

    Reader<LayoutType> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    for (int i = 0; i < 3; ++i) ASSERT_TRUE(reader.readNext());
    for (int i = 3; i < 6; ++i) EXPECT_THROW(reader.readNext(), std::runtime_error) << i;
    EXPECT_FALSE(reader.readNext());
    EXPECT_FALSE(reader.getErrorMsg().empty());

    ReaderDirectAccess<LayoutType> direct;
    ASSERT_TRUE(direct.open(path)) << direct.getErrorMsg();
    ASSERT_TRUE(direct.read(2)) << direct.getErrorMsg();
    EXPECT_FALSE(direct.read(3));
    EXPECT_FALSE(direct.read(5));
    EXPECT_TRUE(direct.read(1)) << direct.getErrorMsg();
}

TEST_F(Defects1528Test, FirstRowOfAPacketWithoutAllCells) {
    const Layout layout = mixedLayout();
    const MixedStatic fixed({"i", "s", "b", "d", "t"});
    { SCOPED_TRACE("zoh");          expectPartialFirstRowRefused<RowCodecZoH001<Layout>>(file("z.bcsv"), layout); }
    { SCOPED_TRACE("delta");        expectPartialFirstRowRefused<RowCodecDelta002<Layout>>(file("d.bcsv"), layout); }
    { SCOPED_TRACE("static zoh");   expectPartialFirstRowRefused<RowCodecZoH001<MixedStatic>>(file("zs.bcsv"), fixed); }
    { SCOPED_TRACE("static delta"); expectPartialFirstRowRefused<RowCodecDelta002<MixedStatic>>(file("ds.bcsv"), fixed); }
}

#ifdef BCSV_HAS_BATCH_CODEC
/// A batch packet with this payload, all checksums right.
std::string batchPacket(uint64_t firstRow, const std::string& payload) {
    std::string block(static_cast<size_t>(LZ4_compressBound(static_cast<int>(payload.size()))), '\0');
    block.resize(static_cast<size_t>(LZ4_compress_default(payload.data(), block.data(), static_cast<int>(payload.size()),
                                                          static_cast<int>(block.size()))));
    std::ostringstream os;
    PacketHeader::write(os, firstRow);
    for (const uint32_t size : {static_cast<uint32_t>(payload.size()), static_cast<uint32_t>(block.size())}) {
        os.write(reinterpret_cast<const char*>(&size), sizeof(size));
    }
    os << block;
    const uint64_t checksum = Checksum::compute(payload.data(), payload.size());
    os.write(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
    return os.str();
}

// It counted as the end of the file, and the packets behind it were dropped without an error.
// If it ended inside a row length, readNext() threw the same exception forever.
TEST_F(Defects1528Test, BatchPacketWithoutEndMarker) {
    Layout layout;
    layout.addColumn({"a", ColumnType::INT32});
    WriterFlat<Layout> writer(layout);
    ASSERT_TRUE(writer.open(file("head.bcsv"), true, 1, 64, FileFlags::BATCH_COMPRESS)) << writer.getErrorMsg();
    writer.close();
    std::string head = bytes(file("head.bcsv"));
    head.resize(head.rfind("BIDX"));

    auto lengthOf = [](uint64_t value) {
        ByteBuffer buffer;
        vleEncode<uint64_t, true>(value, buffer);
        return std::string(reinterpret_cast<const char*>(buffer.data()), buffer.size());
    };
    const std::string rows = lengthOf(4) + "abcd" + lengthOf(4) + "efgh";
    const std::string end = lengthOf(PCKT_TERMINATOR);
    ASSERT_GT(end.size(), 1u);

    struct Case { const char* name; std::string broken; bool last; };
    for (const Case& c : {Case{"no marker", rows, false}, Case{"cut length", rows + end.substr(0, 1), false},
                          Case{"last, no marker", rows, true}, Case{"last, cut length", rows + end.substr(0, 1), true}}) {
        SCOPED_TRACE(c.name);
        std::ofstream(file("p.bcsv"), std::ios::binary)
            << head << batchPacket(0, c.last ? rows + end : c.broken) << batchPacket(2, c.last ? c.broken : rows + end);
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(file("p.bcsv"))) << reader.getErrorMsg();
        for (int i = 0; i < (c.last ? 4 : 2); ++i) ASSERT_TRUE(reader.readNext()) << i;
        EXPECT_THROW(reader.readNext(), std::runtime_error);
        EXPECT_FALSE(reader.readNext());   // the packet is over: nothing more to throw for
        EXPECT_FALSE(reader.getErrorMsg().empty());
    }

    std::ofstream(file("good.bcsv"), std::ios::binary) << head << batchPacket(0, rows + end) << batchPacket(2, rows + end);
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file("good.bcsv"))) << reader.getErrorMsg();
    for (int i = 0; i < 4; ++i) ASSERT_TRUE(reader.readNext()) << i;
    EXPECT_FALSE(reader.readNext());
    EXPECT_TRUE(reader.getErrorMsg().empty()) << reader.getErrorMsg();
}
#endif

} // namespace
