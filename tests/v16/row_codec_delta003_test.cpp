/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/// @file row_codec_delta003_test.cpp
/// @brief Delta003 (docs/FORMAT.md, section 7) on its own, without Writer and Reader.

#include "../../benchmark/src/bench_static_layouts.hpp"

#include <bcsv/bcsv.h>
#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <random>
#include <string>
#include <vector>

#include "support/allocations.hpp"
#include "support/byte_strings.hpp"

namespace {

using namespace bcsv;
using bcsv_test::errorOf;
using bcsv_test::hex;
using bcsv_test::toHex;
using Bytes = ByteBuffer;

Layout makeLayout(const std::vector<ColumnType>& types) {
    Layout layout;
    for (size_t i = 0; i < types.size(); ++i) layout.addColumn({"c" + std::to_string(i), types[i]});
    return layout;
}

/// All cells with their exact bits, so that NaN and -0.0 count.
template<typename RowT>
std::string bitsOf(const RowT& row) {
    std::string bits;
    row.visitConst([&](size_t, const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) bits.append(std::to_string(value.size())).append(":").append(value);
        else bits.append(reinterpret_cast<const char*>(&value), sizeof(T));
    });
    return bits;
}

template<typename Codec, typename RowT>
Bytes encode(Codec& codec, const RowT& row) {
    ByteBuffer buffer;
    const auto bytes = codec.serialize(row, buffer);
    return Bytes(bytes.begin(), bytes.end());
}

/// Encoder, decoder and the row the decoder writes to.
template<typename LayoutT, template<typename> class Codec = RowCodecDelta003>
struct Coder {
    explicit Coder(const LayoutT& layout) : decoded(layout) {
        encoder.setup(layout);
        decoder.setup(layout);
    }
    void reset() {
        encoder.reset();
        decoder.reset();
    }
    /// The bytes of the row, after the check that they decode to the row.
    Bytes roundTrip(const typename LayoutT::RowType& row) {
        const Bytes bytes = encode(encoder, row);
        decoder.deserialize(bytes, decoded);
        EXPECT_EQ(bitsOf(decoded), bitsOf(row)) << toHex(bytes);
        return bytes;
    }
    Codec<LayoutT> encoder, decoder;
    typename LayoutT::RowType decoded;
};

void expectBytes(const Bytes& bytes, const char* expected) {
    EXPECT_EQ(toHex(bytes), toHex(hex(expected))) << "expected " << expected;
}

// ── The rows of FORMAT.md, section 9 ────────────────────────────────────────

struct FormatRow {
    int64_t     t;
    bool        on;
    double      v;
    const char* state;
    const char* bytes;
};

const FormatRow FORMAT_ROWS[] = {
    {5, true,  1.5, "idle", "25 03 0a 00 00 00 00 00 00 f8 3f 24 69 64 6c 65"},
    {5, true,  1.5, "idle", "01"},
    {6, false, 1.5, "run",  "02 08 00 02 04 01 02 1c 72 75 6e"},
    {7, false, 1.5, "idle", "22 00"},
    {8, true,  2.0, "run",  "63 04 04 09 08 00 00 00 00 00 00 f8 7f"},
};

template<typename RowT>
void fill(RowT& row, const FormatRow& values) {
    row.set(0, values.t);
    row.set(1, values.on);
    row.set(2, values.v);
    row.set(3, std::string(values.state));
}

template<typename LayoutT>
void checkFormatRows(const LayoutT& layout) {
    Coder<LayoutT> coder(layout);
    typename LayoutT::RowType row(layout);
    for (const FormatRow& expected : FORMAT_ROWS) {
        fill(row, expected);
        expectBytes(coder.roundTrip(row), expected.bytes);
    }
}

const std::vector<ColumnType> FORMAT_TYPES = {ColumnType::INT64, ColumnType::BOOL, ColumnType::DOUBLE, ColumnType::STRING};

TEST(CodecDelta003, FormatVectors) {
    checkFormatRows(makeLayout(FORMAT_TYPES));
    checkFormatRows(LayoutStatic<int64_t, bool, double, std::string>());
}

// ── Values equal to Delta002, bytes equal for both layouts ──────────────────

constexpr size_t PACKET_ROWS = 300;

TEST(CodecDelta003, ProfilesEqualDelta002) {
    for (const auto& profile : bench::getAllProfilesCached()) {
        for (const bool time_series : {true, false}) {
            SCOPED_TRACE(profile.name + (time_series ? " time series" : " random"));
            const bool has_static = bench_static::dispatchStaticLayoutForProfile(profile, [&]<typename StaticLayout>() {
                const StaticLayout static_layout;
                Coder<Layout>                   dynamic_coder(profile.layout);
                Coder<StaticLayout>             static_coder(static_layout);
                Coder<Layout, RowCodecDelta002> delta002(profile.layout);
                Row row(profile.layout);
                typename StaticLayout::RowType static_row(static_layout);
                size_t bytes = 0, bytes_delta002 = 0;
                for (size_t i = 0; i < 2 * PACKET_ROWS + 50 && !HasFailure(); ++i) {
                    if (i % PACKET_ROWS == 0) {
                        dynamic_coder.reset();
                        static_coder.reset();
                        delta002.reset();
                    }
                    if (time_series) profile.generateTimeSeries(row, i);
                    else profile.generate(row, i);
                    static_row.visit([&](size_t column, auto& cell) { cell = row.get<std::decay_t<decltype(cell)>>(column); });

                    const Bytes encoded = dynamic_coder.roundTrip(row);
                    ASSERT_EQ(toHex(static_coder.roundTrip(static_row)), toHex(encoded)) << "row " << i;
                    bytes          += encoded.size();
                    bytes_delta002 += delta002.roundTrip(row).size();
                    ASSERT_EQ(bitsOf(dynamic_coder.decoded), bitsOf(delta002.decoded)) << "row " << i;
                }
                // Larger only by the activation of each column, once per packet.
                EXPECT_LE(bytes, bytes_delta002 + 3 * (3 + 4 * profile.layout.columnCount()));
            });
            EXPECT_TRUE(has_static);
        }
    }
}

/// Cells that hold, drift, jump and take special values, each column with its own mix.
class RandomRows {
public:
    RandomRows(const Layout& layout, uint32_t seed) : random_(seed), row_(layout) {
        for (size_t i = 0; i < layout.columnCount(); ++i) change_percent_.push_back(std::vector{0, 1, 10, 100}[random_() % 4]);
    }

    const Row& next() {
        row_.visit([&](size_t column, auto& cell) {
            if (static_cast<int>(random_() % 100) >= change_percent_[column]) return;
            using T = std::decay_t<decltype(cell)>;
            if constexpr (std::is_same_v<T, std::string>) {
                cell.assign(random_() % 8 == 0 ? random_() % 300 : random_() % 4, static_cast<char>('a' + random_() % 3));
            } else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) {
                using Bits = delta_detail::BitsOf<T>;
                switch (random_() % 6) {
                    case 0:  cell = std::bit_cast<T>(static_cast<Bits>(random_())); break;   // NaN payloads, subnormals
                    case 1:  cell = T(0); break;
                    case 2:  cell = -T(0); break;
                    case 3:  cell = std::numeric_limits<T>::infinity(); break;
                    default: cell = cell + T(0.25); break;
                }
            } else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
                switch (random_() % 6) {
                    case 0:  cell = static_cast<T>(random_()); break;
                    case 1:  cell = std::numeric_limits<T>::max(); break;
                    case 2:  cell = std::numeric_limits<T>::min(); break;
                    default: cell = static_cast<T>(static_cast<std::make_unsigned_t<T>>(cell) + 3u); break;
                }
            } else if constexpr (std::is_same_v<T, bool>) {
                cell = random_() % 2 == 0;
            } else {
                cell = T::fromBits(static_cast<decltype(cell.bits())>(random_() % 3 == 0 ? random_() : cell.bits() + 1u));
            }
        });
        return row_;
    }

private:
    std::mt19937_64  random_;
    Row              row_;
    std::vector<int> change_percent_;
};

TEST(CodecDelta003, RandomRowsEqualDelta002) {
    for (uint32_t seed = 0; seed < 60 && !HasFailure(); ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        std::mt19937 random(seed);
        std::vector<ColumnType> types(1 + random() % (seed % 10 == 0 ? 400 : 40));
        for (ColumnType& type : types) type = static_cast<ColumnType>(random() % std::variant_size_v<ValueType>);
        const Layout layout = makeLayout(types);

        Coder<Layout>                   coder(layout);
        Coder<Layout, RowCodecDelta002> delta002(layout);
        RandomRows rows(layout, seed);
        for (int i = 0; i < 1000 && !HasFailure(); ++i) {
            if (random() % 100 == 0) {
                coder.reset();
                delta002.reset();
            }
            const Row& row = rows.next();
            coder.roundTrip(row);
            delta002.roundTrip(row);
            EXPECT_EQ(bitsOf(coder.decoded), bitsOf(delta002.decoded));
        }
    }
}

// ── Activation and packets ──────────────────────────────────────────────────

class Delta003Int16x3 : public ::testing::Test {
protected:
    void expectCoded(int16_t a, int16_t b, int16_t c, const char* expected) {
        row_.set(0, a);
        row_.set(1, b);
        row_.set(2, c);
        expectBytes(coder_.roundTrip(row_), expected);
    }
    const Layout  layout_ = makeLayout({ColumnType::INT16, ColumnType::INT16, ColumnType::INT16});
    Coder<Layout> coder_{layout_};
    Row           row_{layout_};
};

TEST_F(Delta003Int16x3, ColumnsBecomeActiveInAnyOrder) {
    expectCoded(1, 2, 3, "2a 02 04 06");        // key row, codes 2 2 2
    expectCoded(1, 2, 3, "00");                 // only the activation bit
    expectCoded(1, 2, 4, "01 04 08 02 02");     // slot 2: gap 2, code 2
    expectCoded(2, 2, 5, "05 04 00 02 02");     // slot 2: code 1; slot 0 is new, although after slot 2
    expectCoded(2, 2, 5, "00");
    expectCoded(3, 3, 5, "12 04 04 02 02 02");  // slot 0: code 2, then the last idle slot
    expectCoded(4, 4, 6, "25 02");              // codes 1 1 2 and no activation bit any more
}

TEST_F(Delta003Int16x3, ResetStartsWithAKeyRow) {
    expectCoded(1, 2, 3, "2a 02 04 06");
    expectCoded(2, 3, 4, "01 0c 00 02 00 02 00 02 02 02 02");
    coder_.reset();
    // The row of the decoder still holds 2, 3, 4: code 0 of a key row has to set 0.
    expectCoded(0, 0, 7, "20 0e");
    expectCoded(0, 0, 7, "00");
}

TEST(CodecDelta003, KeyRowSetsEmptyStrings) {
    const Layout layout = makeLayout({ColumnType::STRING, ColumnType::FLOAT, ColumnType::BOOL});
    Coder<Layout> coder(layout);
    Row row(layout);
    row.set(0, std::string("text"));
    row.set(1, 1.0f);
    row.set(2, true);
    coder.roundTrip(row);
    coder.reset();
    expectBytes(coder.roundTrip(Row(layout)), "00");
}

/// -0.0 -> +0.0 of an idle column is previous + gradient 0, so the activation has code 1.
TEST(CodecDelta003, NegativeZeroActivatesWithCode1) {
    const Layout layout = makeLayout({ColumnType::DOUBLE});
    Coder<Layout> coder(layout);
    Row row(layout);
    row.set(0, -0.0);
    coder.roundTrip(row);
    row.set(0, 0.0);
    expectBytes(coder.roundTrip(row), "01 04 00 01");
}

/// When every column changes in every row, no row head is larger than with Delta002.
TEST(CodecDelta003, NoOverheadWhenAllColumnsChange) {
    for (const auto& types : {std::vector(2, ColumnType::DOUBLE), std::vector(4, ColumnType::INT16),
                              std::vector(8, ColumnType::BOOL), std::vector(70, ColumnType::UINT32)}) {
        const Layout layout = makeLayout(types);
        Coder<Layout>                   coder(layout);
        Coder<Layout, RowCodecDelta002> delta002(layout);
        Row row(layout);
        for (int i = 1; i < 20; ++i) {
            row.visit([&](size_t, auto& cell) {
                using T = std::decay_t<decltype(cell)>;
                if constexpr (std::is_same_v<T, double>) cell = 1.0 / i;
                else if constexpr (std::is_same_v<T, int16_t>) cell = static_cast<int16_t>(i * i * 7);
                else if constexpr (std::is_same_v<T, uint32_t>) cell = static_cast<uint32_t>(i) * i * 70000u;
                else if constexpr (!std::is_same_v<T, std::string>) cell = static_cast<T>(i % 2);
            });
            const size_t size      = coder.roundTrip(row).size();
            const size_t reference = delta002.roundTrip(row).size();
            if (i != 2) {   // the row with the activation
                EXPECT_EQ(size, reference) << "row " << i;
            }
        }
    }
}

TEST(CodecDelta003, StringLengths) {
    const Layout layout = makeLayout({ColumnType::STRING});
    Coder<Layout> coder(layout);
    Row row(layout);
    coder.roundTrip(row);
    row.set(0, std::string("a"));   // activates the column
    coder.roundTrip(row);
    const std::pair<size_t, size_t> LENGTH_AND_VLE[] = {{31, 1}, {32, 2}, {8191, 2}, {8192, 3}, {65535, 3}, {0, 1}};
    for (const auto& [length, vle] : LENGTH_AND_VLE) {
        row.set(0, std::string(length, 'x'));
        EXPECT_EQ(coder.roundTrip(row).size(), 1 + vle + length);
    }
    // Longer text can only get into a row through a reference. It is cut, as by the other codecs.
    row.ref<std::string>(0).assign(70000, 'y');
    coder.decoder.deserialize(encode(coder.encoder, row), coder.decoded);
    EXPECT_EQ(coder.decoded.get<std::string>(0), std::string(65535, 'y'));
}

/// Decodes `rows`; all but the last must be valid. Returns the error text of the last, or "".
std::string decodeError(const std::vector<ColumnType>& types, const std::vector<std::string>& rows) {
    const Layout layout = makeLayout(types);
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    for (size_t i = 0; i + 1 < rows.size(); ++i) decoder.deserialize(hex(rows[i]), row);
    return errorOf([&] { decoder.deserialize(hex(rows.back()), row); });
}

// ── Dictionary (FORMAT.md, section 7.4) ─────────────────────────────────────

/// STRING columns only. put() sets one cell and returns how the row codes it.
struct StringCoder {
    static constexpr int LITERAL = -1;

    explicit StringCoder(size_t columns) : layout(makeLayout(std::vector(columns, ColumnType::STRING))), coder(layout), row(layout) {
        activate();
    }
    /// A key row without text, then "?" and "!" in every column: entries 0 and 1 of 1 byte.
    void activate() {
        coder.reset();
        row = Row(layout);
        coder.roundTrip(row);
        for (const char* text : {"?", "!"}) {
            for (size_t column = 0; column < layout.columnCount(); ++column) row.set(column, std::string(text));
            coder.roundTrip(row);
        }
    }
    /// The number of the entry, or LITERAL.
    int put(size_t column, const std::string& text) {
        row.set(column, text);
        const Bytes bytes = coder.roundTrip(row);
        size_t pos = (layout.columnCount() + 7) / 8;
        uint32_t cell = 0;
        pos += vleDecode<uint32_t, true>(cell, bytes.data() + pos, bytes.size() - pos);
        EXPECT_EQ(bytes.size() - pos, cell % 2 != 0 ? text.size() : 0);
        return cell % 2 != 0 ? LITERAL : static_cast<int>(cell / 2);
    }
    const Layout  layout;
    Coder<Layout> coder;
    Row           row;
};
constexpr int LITERAL = StringCoder::LITERAL;

TEST(CodecDelta003Dictionary, EachColumnHasItsOwn) {
    StringCoder coder(2);
    EXPECT_EQ(coder.put(0, "a"), LITERAL);
    EXPECT_EQ(coder.put(1, "a"), LITERAL);
    EXPECT_EQ(coder.put(1, "b"), LITERAL);
    EXPECT_EQ(coder.put(0, "b"), LITERAL);
    EXPECT_EQ(coder.put(1, "a"), 2);
    EXPECT_EQ(coder.put(1, "?"), 0);
    EXPECT_EQ(coder.put(1, "!"), 1);
    EXPECT_EQ(coder.put(1, "b"), 3);
    coder.activate();                            // a new packet: empty again
    EXPECT_EQ(coder.put(1, "b"), LITERAL);
    EXPECT_EQ(coder.put(1, "?"), 0);
}

/// The literal of an empty text is one byte, so it is no entry: a reference could be longer.
TEST(CodecDelta003Dictionary, EmptyTextIsNoEntry) {
    StringCoder coder(1);
    for (int i = 2; i < 50; ++i) {
        ASSERT_EQ(coder.put(0, std::to_string(i)), LITERAL);
        ASSERT_EQ(coder.put(0, ""), LITERAL);
    }
    EXPECT_EQ(coder.put(0, "49"), 49);           // the empty texts have no numbers
    // "a", "", "a" again, and entry 1, which would be the empty text
    EXPECT_NE(decodeError({ColumnType::STRING}, {"01 0c 61", "01 04 00 01 04", "01 00", "01 08"}), "");
}

/// Packets that fill different columns must not add up.
TEST(CodecDelta003Dictionary, MemoryIsBoundedOverPackets) {
    using delta003_detail::Dictionaries;
    constexpr size_t FULL = Dictionaries::MAX_ENTRIES / Dictionaries::MAX_COLUMN_ENTRIES;   // columns per packet
    constexpr size_t PACKETS = 20;
    for (const bool encoder : {false, true}) {
        Dictionaries dictionaries;
        for (size_t packet = 0; packet < PACKETS; ++packet) {
            dictionaries.reset(PACKETS * FULL);
            for (size_t column = packet * FULL; column < (packet + 1) * FULL; ++column) {
                for (size_t i = 0; i < Dictionaries::MAX_COLUMN_ENTRIES; ++i) {
                    if (encoder) (void)dictionaries.findOrAdd(column, std::to_string(i));
                    else dictionaries.add(column, "x");
                }
                ASSERT_EQ(dictionaries.size(column), Dictionaries::MAX_COLUMN_ENTRIES);
            }
            ASSERT_LE(dictionaries.capacity(), 4 * Dictionaries::MAX_ENTRIES) << "packet " << packet;
        }
    }
}

TEST(CodecDelta003Dictionary, ClosesAtTheEntriesOfAColumn) {
    StringCoder coder(2);
    for (int i = 2; i < 4096; ++i) ASSERT_EQ(coder.put(0, std::to_string(i)), LITERAL);
    EXPECT_EQ(coder.put(0, "?"), 0);
    EXPECT_EQ(coder.put(0, "4095"), 4095);       // the last entry
    for (const char* text : {"x", "y", "x"}) EXPECT_EQ(coder.put(0, text), LITERAL);
    EXPECT_EQ(coder.put(0, "2"), 2);             // the entries stay
    EXPECT_EQ(coder.put(1, "x"), LITERAL);       // the other column is not affected
    EXPECT_EQ(coder.put(1, "?"), 0);
    EXPECT_EQ(coder.put(1, "x"), 2);
    coder.activate();
    EXPECT_EQ(coder.put(0, "x"), LITERAL);
    EXPECT_EQ(coder.put(0, "?"), 0);
    EXPECT_EQ(coder.put(0, "x"), 2);
}

TEST(CodecDelta003Dictionary, ClosesAtTheBytesOfAColumn) {
    const std::string half(32767, 'h');
    for (const size_t last : {size_t{32767}, size_t{32768}}) {   // 65536 or 65537 bytes with "?" and "!"
        SCOPED_TRACE(last);
        const bool fits = last == 32767;
        StringCoder coder(1);
        const std::string text(last, 'l');
        EXPECT_EQ(coder.put(0, half), LITERAL);
        EXPECT_EQ(coder.put(0, text), LITERAL);
        EXPECT_EQ(coder.put(0, half), 2);
        EXPECT_EQ(coder.put(0, text), fits ? 3 : LITERAL);
        EXPECT_EQ(coder.put(0, "s"), LITERAL);                   // would fit in the second case, but is too late
        EXPECT_EQ(coder.put(0, "?"), 0);
        EXPECT_EQ(coder.put(0, "s"), LITERAL);
    }
}

TEST(CodecDelta003Dictionary, ClosesAtTheEntriesOfAllColumns) {
    StringCoder coder(17);                       // 34 entries
    for (size_t column = 0; column < 15; ++column)
        for (int i = 2; i < 4096; ++i) ASSERT_EQ(coder.put(column, std::to_string(i)), LITERAL);
    for (int i = 2; i < 4096 - 2; ++i) ASSERT_EQ(coder.put(15, std::to_string(i)), LITERAL);
    EXPECT_EQ(coder.put(15, "?"), 0);
    EXPECT_EQ(coder.put(15, "4093"), 4093);      // entry 65536 of all
    EXPECT_EQ(coder.put(16, "x"), LITERAL);
    EXPECT_EQ(coder.put(16, "?"), 0);
    EXPECT_EQ(coder.put(16, "x"), LITERAL);
    EXPECT_EQ(coder.put(15, "x"), LITERAL);
    EXPECT_EQ(coder.put(15, "?"), 0);
    EXPECT_EQ(coder.put(15, "x"), LITERAL);
}

TEST(CodecDelta003Dictionary, ClosesAtTheBytesOfAllColumns) {
    StringCoder coder(66);                       // 132 bytes
    const std::string text(65534, 't');
    for (size_t column = 0; column < 63; ++column) ASSERT_EQ(coder.put(column, text), LITERAL);
    // Now 63 * 65536 + 6 bytes; 65530 are left.
    EXPECT_EQ(coder.put(63, std::string(65529, 'a')), LITERAL);
    EXPECT_EQ(coder.put(64, "12"), LITERAL);     // 1 byte too much
    EXPECT_EQ(coder.put(64, "?"), 0);
    EXPECT_EQ(coder.put(64, "12"), LITERAL);
    EXPECT_EQ(coder.put(65, "1"), LITERAL);      // fits exactly
    EXPECT_EQ(coder.put(65, "?"), 0);
    EXPECT_EQ(coder.put(65, "1"), 2);
    EXPECT_EQ(coder.put(64, "1"), LITERAL);      // closed for good
    EXPECT_EQ(coder.put(64, "?"), 0);
    EXPECT_EQ(coder.put(64, "1"), LITERAL);
    EXPECT_EQ(coder.put(0, "?"), 0);
    EXPECT_EQ(coder.put(0, text), 2);
}

/// An encoder must not repeat a literal, but if it does, a decoder counts it again.
TEST(CodecDelta003Dictionary, RepeatedLiteralIsANewEntry) {
    const Layout layout = makeLayout({ColumnType::STRING});
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    const std::pair<const char*, const char*> ROWS[] = {
        {"01 0c 61", "a"}, {"01 04 00 01 0c 61", "a"}, {"01 0c 62", "b"},    // entries 0, 1, 2
        {"01 08", "a"}, {"01 10", "b"}, {"01 00", "a"},
        {"01 11 00", "b"},                                                   // a vle with an unneeded byte
    };
    for (const auto& [bytes, text] : ROWS) {
        SCOPED_TRACE(bytes);
        decoder.deserialize(hex(bytes), row);
        EXPECT_EQ(row.get<std::string>(0), text);
    }
}

/// What a rejected row added is gone in the next packet.
TEST(CodecDelta003Dictionary, RejectedRowLeavesNothingToTheNextPacket) {
    const Layout layout = makeLayout({ColumnType::STRING});
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    EXPECT_THROW(decoder.deserialize(hex("01 0c 61 00"), row), std::runtime_error);
    decoder.reset();
    decoder.deserialize(hex("00"), row);
    EXPECT_THROW(decoder.deserialize(hex("01 04 00 01 00"), row), std::runtime_error);
}

/// Random texts near the limits against a model that is written from FORMAT.md.
TEST(CodecDelta003Dictionary, RandomTextsEqualAModel) {
    struct Model {
        std::map<std::string, uint32_t> entries;
        size_t                          bytes = 0;
        bool                            closed = false;
    };
    for (uint32_t seed = 0; seed < 12 && !HasFailure(); ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        std::mt19937 random(seed);
        const size_t columns    = std::vector{1, 3, 20, 80}[seed % 4];
        const size_t max_length = std::vector{3, 200, 9000}[seed % 3];
        const int    packet     = max_length == 9000 ? 80 : 1000;
        const Layout layout = makeLayout(std::vector(columns, ColumnType::STRING));
        Coder<Layout> coder(layout);
        Row row(layout);
        std::vector<Model> models;
        size_t all_entries = 0, all_bytes = 0;
        for (int i = 0; i < packet * 5 / 4 && !HasFailure(); ++i) {
            if (i % packet == 0) {
                coder.reset();
                row = Row(layout);
                models.assign(columns, {});
                all_entries = all_bytes = 0;
            }
            Bytes head((columns + 7) / 8), cells;
            const auto put = [&](uint32_t value) {
                std::byte vle[4];
                const size_t n = vleEncode<uint32_t, true>(value, vle, sizeof(vle));
                cells.insert(cells.end(), vle, vle + n);
            };
            const bool activation = i % packet == 1;   // this row changes every column
            for (size_t column = 0; column < columns; ++column) {
                const std::string before = row.get<std::string>(column);
                std::string text = !activation && random() % 3 == 0 ? before
                    : random() % 8 == 0 ? std::string()
                    : std::to_string(random() % 6000) + std::string(random() % max_length, 'x');
                if (text == before) {
                    if (!activation) continue;
                    text += '!';
                }
                row.set(column, text);
                head[column / 8] |= std::byte{1} << (column % 8);
                Model& model = models[column];
                if (const auto entry = model.entries.find(text); entry != model.entries.end()) {
                    put(entry->second * 2);
                    continue;
                }
                put(static_cast<uint32_t>(text.size() * 2 + 1));
                for (const char c : text) cells.push_back(static_cast<std::byte>(c));
                if (text.empty()) continue;
                model.closed = model.closed || model.entries.size() + 1 > 4096 || model.bytes + text.size() > 65536 ||
                               all_entries + 1 > 65536 || all_bytes + text.size() > (4u << 20);
                if (model.closed) continue;
                model.entries.emplace(text, static_cast<uint32_t>(model.entries.size()));
                model.bytes += text.size();
                all_bytes   += text.size();
                ++all_entries;
            }
            const Bytes bytes = coder.roundTrip(row);
            if (activation) continue;
            head.insert(head.end(), cells.begin(), cells.end());
            ASSERT_TRUE(bytes == head) << "row " << i;
        }
    }
}

TEST(CodecDelta003, LayoutsWithoutSlots) {
    for (const auto& types : {std::vector<ColumnType>{}, std::vector(9, ColumnType::BOOL)}) {
        const Layout layout = makeLayout(types);
        Coder<Layout> coder(layout);
        for (int i = 0; i < 3; ++i) EXPECT_EQ(coder.roundTrip(Row(layout)).size(), (types.size() + 7) / 8);
    }
}

/// RowCodecDispatch copies codecs in the middle of a packet.
TEST(CodecDelta003, CopyContinuesOnItsOwn) {
    Layout layout = makeLayout(FORMAT_TYPES);
    Row row(layout);
    Bytes expected;
    RowCodecDelta003<Layout> copy;
    {
        RowCodecDelta003<Layout> original;
        original.setup(layout);
        for (int i = 0; i < 3; ++i) {
            fill(row, FORMAT_ROWS[i]);
            encode(original, row);
        }
        copy = original;
        fill(row, FORMAT_ROWS[3]);
        expected = encode(original, row);
        fill(row, FORMAT_ROWS[4]);
        encode(original, row);
    }
    fill(row, FORMAT_ROWS[3]);
    EXPECT_EQ(encode(copy, row), expected);
    EXPECT_THROW(layout.addColumn({"late", ColumnType::BOOL}), std::logic_error);
    copy = {};
    EXPECT_NO_THROW(layout.addColumn({"late", ColumnType::BOOL}));
}

/// The caller has to reset() the encoder after an exception. If it does not, the codec must
/// stay within its buffers all the same.
TEST(CodecDelta003, EncoderAfterAnException) {
    using bcsv_test::allocations_before_failure;
    if (!bcsv_test::ALLOCATIONS_ARE_COUNTED) GTEST_SKIP() << "sanitizers have their own operator new";
    const Layout layout = makeLayout(std::vector(8, ColumnType::INT16));
    Row row(layout);
    const auto changeAll = [&] { row.visit([](size_t, auto& cell) {
        if constexpr (std::is_same_v<std::decay_t<decltype(cell)>, int16_t>) ++cell;
    }); };
    for (size_t allowed = 0; ; ++allowed) {
        SCOPED_TRACE("failure after " + std::to_string(allowed) + " allocations");
        Coder<Layout> coder(layout);
        coder.roundTrip(row);
        changeAll();
        auto untouched = coder.encoder;
        const Bytes expected = encode(untouched, row);

        ByteBuffer buffer;
        bool failed = false;
        allocations_before_failure = allowed;
        try {
            (void)coder.encoder.serialize(row, buffer);
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        allocations_before_failure = bcsv_test::ALLOCATIONS_NEVER_FAIL;
        if (!failed) {
            EXPECT_GE(allowed, 4u);
            break;
        }
        // The first failures hit the list of new slots, before the state of any slot changes.
        const Bytes again = encode(coder.encoder, row);
        if (allowed < 4) {
            EXPECT_EQ(toHex(again), toHex(expected));
        }
        for (int i = 0; i < 3; ++i) {
            changeAll();
            encode(coder.encoder, row);
        }
        coder.reset();
        coder.roundTrip(row);
    }
}

/// An entry whose text could not be stored must not be used later.
TEST(CodecDelta003, DictionaryAfterAnException) {
    using bcsv_test::allocations_before_failure;
    if (!bcsv_test::ALLOCATIONS_ARE_COUNTED) GTEST_SKIP() << "sanitizers have their own operator new";
    const Layout layout = makeLayout(std::vector(3, ColumnType::STRING));
    std::vector<Row> rows(12, Row(layout));      // too long for the buffer inside of a std::string
    for (size_t i = 0; i < rows.size(); ++i)
        for (size_t column = 0; column < 3; ++column)
            rows[i].set(column, std::string(30 + i, static_cast<char>('a' + column)));

    bool failed = true;
    for (size_t allowed = 0; failed; ++allowed) {
        SCOPED_TRACE("failure after " + std::to_string(allowed) + " allocations");
        failed = false;
        Coder<Layout> coder(layout);
        ByteBuffer buffer;
        allocations_before_failure = allowed;
        for (const Row& row : rows) {
            try {
                (void)coder.encoder.serialize(row, buffer);
            } catch (const std::bad_alloc&) {
                allocations_before_failure = bcsv_test::ALLOCATIONS_NEVER_FAIL;
                failed = true;
            }
        }
        allocations_before_failure = bcsv_test::ALLOCATIONS_NEVER_FAIL;
        for (const Row& row : rows) encode(coder.encoder, row);
        coder.reset();
        for (int i = 0; i < 2; ++i)
            for (const Row& row : rows) coder.roundTrip(row);
    }
}

// ── Damaged input ───────────────────────────────────────────────────────────

TEST(CodecDelta003, EveryRuleOfTheFormatIsChecked) {
    const std::vector U8(2, ColumnType::UINT8), I16(3, ColumnType::INT16), F32(1, ColumnType::FLOAT),
                      I64(1, ColumnType::INT64), STR(1, ColumnType::STRING);
    struct Case {
        std::vector<ColumnType>  types;
        std::vector<std::string> rows;
        const char*              error;   ///< nullptr: valid
    };
    const Case CASES[] = {
        {U8,  {"0a 02 04"}, nullptr},
        {U8,  {""}, "within its head"},
        {U8,  {"0a 02"}, "within a number"},
        {U8,  {"0a 02 04 00"}, "left over"},
        {U8,  {"1a 02 04"}, "Fill bits"},
        {U8,  {"0b 02 04"}, "code"},                    // 3 for one byte
        {F32, {"06 01 02 03 04"}, "code"},              // 6 for four bytes
        {I64, {"0a 01 02 03 04 05 06 07 08 09"}, "code"},
        {U8,  {"01"}, "code 1 in the first row"},
        // activation
        {I16, {"00", "01 04 08 02 02"}, nullptr},
        {I16, {"00", "03 04 08 02 02"}, "Fill bits"},
        {I16, {"00", "01"}, "Empty buffer"},
        {I16, {"00", "01 00"}, "number of new columns"},            // n = 0
        {I16, {"00", "01 10 00 02 00 02 00 02 00 02"}, "number of new columns"},
        {I16, {"00", "01 04 0c 02 02"}, "does not exist"},          // slot 3
        {I16, {"00", "01 04 ff ff ff ff 02 02"}, "does not exist"},
        {I16, {"00", "01 08 08 02 00 02 02 02"}, "does not exist"}, // slots 2 and 3
        {I16, {"00", "01 04 08 02 02", "04 04 08 02 02"}, "active already"},
        {I16, {"00", "01 04 08 00"}, "code 0"},
        {I16, {"00", "01 04 08 04 01 02 03"}, "code"},              // 4 for two bytes
        {I16, {"00", "01 04 08"}, "within the list"},
        {I16, {"00", "01 04 08 03 02"}, "within a number"},
        {I16, {"00", "01 04 08 02 02 02"}, "left over"},
        // strings
        {STR, {"01 0c 61"}, nullptr},
        {STR, {"01 14 61"}, "within a string"},
        {STR, {"01"}, "Empty buffer"},
        {STR, {"01 0d"}, "Insufficient data"},
        {STR, {"01 00"}, "dictionary"},                 // empty
        {STR, {"01 0c 61", "01 04 00 01 00"}, nullptr},
        {STR, {"01 0c 61", "01 04 00 01 08"}, "dictionary"},                // entry 1 of 1
        {STR, {"01 0c 61", "01 04 00 01 fb ff ff ff"}, "dictionary"},       // the largest number, even
        {STR, {"01 06 00 08"}, "too long"},             // 65536 bytes
        {STR, {"00", "01 04 00 02 0c 61"}, "code"},     // 2 for a string
    };
    for (const Case& c : CASES) {
        SCOPED_TRACE(c.rows.back());
        const std::string error = decodeError(c.types, c.rows);
        if (c.error == nullptr) EXPECT_EQ(error, "");
        else EXPECT_NE(error.find(c.error), std::string::npos) << error;
    }
}

/// Codings that an encoder must not write, but a decoder accepts.
TEST(CodecDelta003, UnneededBytesAreAccepted) {
    const Layout layout = makeLayout({ColumnType::STRING, ColumnType::INT16});
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    decoder.deserialize(hex("07 05 00 0f 00 00 00 61"), row);        // slot 0 is the INT16: 2 bytes; vle of 4 bytes
    EXPECT_EQ(row.get<int16_t>(1), -3);
    EXPECT_EQ(row.get<std::string>(0), "a");
    decoder.deserialize(hex("01 05 00 05 00 01 0d 00 62"), row);     // n, gap and the string as vle of 2 bytes
    EXPECT_EQ(row.get<std::string>(0), "b");

    decoder.setup(makeLayout({ColumnType::STRING}));
    Row text(makeLayout({ColumnType::STRING}));
    decoder.deserialize(hex("01 0f 00 00 00 61"), text);
    EXPECT_EQ(text.get<std::string>(0), "a");
}

/// Every shorter row is rejected, and no change of a byte leads outside of the buffers
/// (exact allocations: a sanitizer build sees one byte too much).
TEST(CodecDelta003, CutAndDamagedRows) {
    std::mt19937 random(7);
    std::vector<ColumnType> types;
    for (int i = 0; i < 36; ++i) types.push_back(static_cast<ColumnType>(i % 12));
    const Layout layout = makeLayout(types);
    RandomRows rows(layout, 3);
    Coder<Layout> coder(layout);
    for (int i = 0; i < 40; ++i) {
        const RowCodecDelta003<Layout> before = coder.decoder;
        const Row before_row = coder.decoded;
        const Bytes bytes = coder.roundTrip(rows.next());
        const auto decodeDamaged = [&](const Bytes& damaged) {
            auto decoder = before;
            Row row = before_row;
            decoder.deserialize(damaged, row);
        };
        for (size_t size = 0; size < bytes.size(); ++size)
            EXPECT_THROW(decodeDamaged(Bytes(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size))), std::runtime_error);
        for (int n = 0; n < 300; ++n) {
            Bytes damaged = bytes;
            for (unsigned k = 0; k <= random() % 3; ++k) damaged[random() % damaged.size()] = static_cast<std::byte>(random());
            auto decoder = before;
            Row row = before_row;
            // The rows after a rejected one are invalid, but must do no harm either.
            for (const Bytes& next : {damaged, bytes, damaged}) errorOf([&] { decoder.deserialize(next, row); });
        }
    }
}

} // namespace
