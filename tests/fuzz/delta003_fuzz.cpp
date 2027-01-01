/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file delta003_fuzz.cpp
 * @brief Fuzzes RowCodecDelta003: hostile rows, and rows of any values.
 *
 * The first byte of an input chooses between two tests:
 * - decode: the rest are rows. The codecs for Layout and LayoutStatic must agree on every row, and
 *   what they accept must survive encoding.
 * - round trip: the rest are column types and changes of cells, which are encoded and decoded.
 */

#include <bcsv/bcsv.h>

#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace bcsv;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

/// Takes bytes from the front of the input; zeros behind its end.
struct Input {
    std::span<const std::byte> rest;

    std::span<const std::byte> take(size_t count) {
        const auto part = rest.first(std::min(count, rest.size()));
        rest = rest.subspan(part.size());
        return part;
    }
    uint8_t byte() {
        const auto part = take(1);
        return part.empty() ? uint8_t{0} : std::to_integer<uint8_t>(part[0]);
    }
    /// 0 to 250, or up to 65,535.
    size_t length() {
        const size_t first = byte();
        return first <= 250 ? first : byte() * size_t{256} + byte();
    }
};

/// All cells with their exact bits.
template<typename RowT>
std::string bitsOf(const RowT& row) {
    std::string bits;
    const auto add = [&](size_t, const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) bits.append(std::to_string(value.size())).append(":").append(value);
        else bits.append(reinterpret_cast<const char*>(&value), sizeof(T));
    };
    if constexpr (std::is_same_v<RowT, Row>) {
        for (size_t i = 0; i < row.layout().columnCount(); ++i) {
            if (row.layout().columnType(i) != ColumnType::VOID) row.visitConst(i, add);
        }
    } else {
        row.visitConst(add);
    }
    return bits;
}

template<typename LayoutT>
struct Coder {
    explicit Coder(const LayoutT& layout) : row(layout) { codec.setup(layout); }

    /// The cells after decoding, or nothing if the row is rejected.
    std::optional<std::string> decode(std::span<const std::byte> bytes) {
        try {
            codec.deserialize(bytes, row);
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
        return bitsOf(row);
    }
    RowCodecDelta003<LayoutT> codec;
    typename LayoutT::RowType row;
};

/// Encodes rows and decodes them again.
template<typename LayoutT>
struct RoundTrip {
    explicit RoundTrip(const LayoutT& layout) : decoder(layout) { encoder.setup(layout); }

    void check(const typename LayoutT::RowType& row) {
        const auto bytes = encoder.serialize(row, buffer);
        const ByteBuffer exact(bytes.begin(), bytes.end());   // so that reading behind the row is found
        require(decoder.decode(exact) == bitsOf(row));
    }
    void reset() {
        encoder.reset();
        decoder.codec.reset();
    }
    RowCodecDelta003<LayoutT> encoder;
    Coder<LayoutT>            decoder;
    ByteBuffer                buffer;
};

using Static = LayoutStatic<int64_t, bool, double, std::string, uint8_t, float, int16_t, std::string, uint32_t, bool, float16,
                            float8_e4m3, int8_t, uint64_t, std::string, double, int32_t, uint16_t, float8_e5m2, int64_t>;

Layout layoutOf(std::span<const ColumnType> types) {
    Layout layout;
    for (size_t i = 0; i < types.size(); ++i) layout.addColumn({"c" + std::to_string(i), types[i]});
    return layout;
}

void decodeRows(Input input) {
    static const Static staticLayout;
    static const Layout layout = layoutOf(Static::COLUMN_TYPES);
    Coder<Layout>     coder(layout);
    Coder<Static>     staticCoder(staticLayout);
    RoundTrip<Layout> again(layout);
    while (!input.rest.empty()) {
        const auto part = input.take(input.length());
        const ByteBuffer bytes(part.begin(), part.end());
        const auto cells = coder.decode(bytes);
        require(staticCoder.decode(bytes) == cells);
        if (cells) {
            again.check(coder.row);
        } else {   // as at the next packet
            coder.codec.reset();
            staticCoder.codec.reset();
            again.reset();
        }
    }
}

void roundTripRows(Input input) {
    std::vector<ColumnType> types(1 + input.byte() % 70);
    for (ColumnType& type : types) type = static_cast<ColumnType>(input.byte() % (static_cast<int>(ColumnType::FLOAT8_E5M2) + 1));
    const Layout layout = layoutOf(types);
    RoundTrip<Layout> coder(layout);
    Row row(layout);
    while (!input.rest.empty()) {
        const uint8_t changes = input.byte();
        if (changes == 255) coder.reset();
        for (int i = changes % 8; i > 0; --i) {
            const size_t column = input.byte() % types.size();
            if (types[column] == ColumnType::VOID) continue;
            row.visit(column, [&](size_t, auto& cell) {
                using T = std::decay_t<decltype(cell)>;
                if constexpr (std::is_same_v<T, std::string>) {
                    const auto text = input.take(input.length());
                    cell.assign(reinterpret_cast<const char*>(text.data()), text.size());
                } else if constexpr (std::is_same_v<T, bool>) {
                    cell = !cell;
                } else {
                    const auto bytes = input.take(1 + input.byte() % sizeof(T));
                    if (!bytes.empty()) std::memcpy(&cell, bytes.data(), bytes.size());
                }
            });
        }
        coder.check(row);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Input input{std::as_bytes(std::span(data, size))};
    if (input.byte() % 2 == 0) decodeRows(input);
    else                       roundTripRows(input);
    return 0;
}
