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
#include <bcsv/codec_row/row_codec_delta003.hpp>
#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <limits>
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
    const char* bytes;      ///< as in FORMAT.md
    const char* literal;    ///< the same row without a dictionary
};

const FormatRow FORMAT_ROWS[] = {
    {5, true,  1.5, "idle", "25 03 0a 00 00 00 00 00 00 f8 3f 24 69 64 6c 65", nullptr},
    {5, true,  1.5, "idle", "01", nullptr},
    {6, false, 1.5, "run",  "02 08 00 02 04 01 02 1c 72 75 6e", nullptr},
    {7, false, 1.5, "idle", "22 00", "22 24 69 64 6c 65"},
    {8, true,  2.0, "run",  "63 04 04 09 08 00 00 00 00 00 00 f8 7f",
                            "63 04 04 09 1c 72 75 6e 00 00 00 00 00 00 f8 7f"},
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
        expectBytes(coder.roundTrip(row), expected.literal ? expected.literal : expected.bytes);
    }
}

const std::vector<ColumnType> FORMAT_TYPES = {ColumnType::INT64, ColumnType::BOOL, ColumnType::DOUBLE, ColumnType::STRING};

TEST(CodecDelta003, FormatVectors) {
    checkFormatRows(makeLayout(FORMAT_TYPES));
    checkFormatRows(LayoutStatic<int64_t, bool, double, std::string>());
}

/// Until the dictionary is implemented (package 2.3) a reference must not be read as something else.
TEST(CodecDelta003, DictionaryReferenceIsRejected) {
    const Layout layout = makeLayout(FORMAT_TYPES);
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    for (int i = 0; i < 3; ++i) decoder.deserialize(hex(FORMAT_ROWS[i].bytes), row);
    EXPECT_THROW(decoder.deserialize(hex(FORMAT_ROWS[3].bytes), row), std::runtime_error);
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

// ── Damaged input ───────────────────────────────────────────────────────────

/// Decodes `rows`; all but the last must be valid. Returns the error text of the last, or "".
std::string decodeError(const std::vector<ColumnType>& types, const std::vector<std::string>& rows) {
    const Layout layout = makeLayout(types);
    RowCodecDelta003<Layout> decoder;
    decoder.setup(layout);
    Row row(layout);
    for (size_t i = 0; i + 1 < rows.size(); ++i) decoder.deserialize(hex(rows[i]), row);
    return errorOf([&] { decoder.deserialize(hex(rows.back()), row); });
}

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
        {STR, {"01 00"}, "dictionary"},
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
