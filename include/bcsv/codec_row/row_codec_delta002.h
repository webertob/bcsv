/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

/**
 * @file row_codec_delta002.h
 * @brief RowCodecDelta002 — Delta row codec with type-grouped loops.
 *
 * Three structural optimisations for high-throughput delta encoding:
 *
 *   1. Combined mode+length header field (fewer bits, no separate mode/length)
 *   2. Type-grouped column loops (compile-time sizeof, zero runtime type dispatch)
 *   3. Float XOR + leading-zero byte stripping (natural VLE of XOR result)
 *
 *   Wire layout: [row_header_][encoded_data...]
 *
 * Head bitset layout (fixed size per layout):
 *   Bits [0 .. boolCount):   Boolean VALUES (same as ZoH)
 *   Per numeric column:      combined code (type-dependent bit width)
 *   Per string column:       1 change-flag bit
 *
 * Combined code per numeric column:
 *   0         = ZoH    — value unchanged from previous row, no data.
 *   1         = FoC    — first-order-constant prediction matches, no data.
 *   2..N+1    = delta  — (code-1) bytes of delta data follow.  N = sizeof(T).
 *
 *   For 1-byte types:  codes 0-2  → 2 header bits
 *   For 2-byte types:  codes 0-3  → 2 header bits
 *   For 4-byte types:  codes 0-5  → 3 header bits
 *   For 8-byte types:  codes 0-9  → 4 header bits
 *
 * Integer deltas use zigzag encoding.
 * Float/double deltas use XOR of bit representations with VLE byte stripping
 * (leading zero bytes from MSB are omitted).  FoC prediction uses arithmetic
 * (p + g == c) for both integer and float types.
 *
 * Columns are grouped by C++ type (following ZoH's forEachScalarType pattern),
 * eliminating all runtime type dispatch in the hot serialize/deserialize loops.
 *
 * First row encodes as delta-from-zero (implicit prev=0), so there is no
 * separate "plain" wire mode — every numeric column is always ZoH, FoC, or
 * delta.
 *
 * @see row_codec_zoh001.h for the type-grouped loop pattern.
 */

#include "../bitset.h"
#include "../byte_buffer.h"
#include "../layout.h"
#include "../layout_guard.h"
#include "delta_primitives.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace bcsv {

/// Cold path of delta002ValidateLengthCode — kept out of line so the string
/// construction does not bloat the decode hot loop.
[[noreturn]] inline void delta002ThrowInvalidLengthCode(size_t deltaBytes,
                                                        size_t typeSize) {
    throw std::runtime_error(
        "RowCodecDelta002::deserialize() failed! Invalid delta length code ("
        + std::to_string(deltaBytes) + " bytes for a "
        + std::to_string(typeSize) + "-byte column)");
}

/// Reject a delta header code that implies more payload bytes than the
/// column type holds.  Reachable only from corrupt/hostile input (a delta
/// never needs more bytes than its type); without this check the decoder
/// would shift past the 64-bit width (UB) and desync all following column
/// offsets.  Shared by the dynamic and static Delta002 decoders.
inline void delta002ValidateLengthCode(size_t deltaBytes, size_t typeSize) {
    if (deltaBytes > typeSize) [[unlikely]] {
        delta002ThrowInvalidLengthCode(deltaBytes, typeSize);
    }
}

// ────────────────────────────────────────────────────────────────────────────
// RowCodecDelta002 for dynamic Layout
// ────────────────────────────────────────────────────────────────────────────
template<typename LayoutType>
class RowCodecDelta002 {
    using RowType = typename LayoutType::RowType;

public:
    RowCodecDelta002() = default;

    /// Copy constructor: acquires a new guard on the same layout data.
    RowCodecDelta002(const RowCodecDelta002& other)
        : guard_(other.layout_ ? LayoutGuard(other.layout_->data()) : LayoutGuard())
        , layout_(other.layout_)
        , row_header_(other.row_header_)
        , prev_data_(other.prev_data_)
        , prev_strg_(other.prev_strg_)
        , grad_data_(other.grad_data_)
        , bool_count_(other.bool_count_)
        , row_header_str_offset_(other.row_header_str_offset_)
        , cols_uint8_(other.cols_uint8_)
        , cols_uint16_(other.cols_uint16_)
        , cols_uint32_(other.cols_uint32_)
        , cols_uint64_(other.cols_uint64_)
        , cols_int8_(other.cols_int8_)
        , cols_int16_(other.cols_int16_)
        , cols_int32_(other.cols_int32_)
        , cols_int64_(other.cols_int64_)
        , cols_float_(other.cols_float_)
        , cols_double_(other.cols_double_)
        , str_offsets_(other.str_offsets_)
        , rows_seen_(other.rows_seen_)
        , skip_data_(other.skip_data_)
        , skip_strg_(other.skip_strg_)
        , masked_(other.masked_)
    {}

    RowCodecDelta002& operator=(const RowCodecDelta002& other) {
        if (this != &other) {
            LayoutGuard newGuard = other.layout_ ? LayoutGuard(other.layout_->data()) : LayoutGuard();
            guard_.release();
            layout_       = other.layout_;
            row_header_         = other.row_header_;
            prev_data_    = other.prev_data_;
            prev_strg_    = other.prev_strg_;
            grad_data_    = other.grad_data_;
            bool_count_   = other.bool_count_;
            row_header_str_offset_= other.row_header_str_offset_;
            cols_uint8_   = other.cols_uint8_;
            cols_uint16_  = other.cols_uint16_;
            cols_uint32_  = other.cols_uint32_;
            cols_uint64_  = other.cols_uint64_;
            cols_int8_    = other.cols_int8_;
            cols_int16_   = other.cols_int16_;
            cols_int32_   = other.cols_int32_;
            cols_int64_   = other.cols_int64_;
            cols_float_   = other.cols_float_;
            cols_double_  = other.cols_double_;
            str_offsets_  = other.str_offsets_;
            rows_seen_    = other.rows_seen_;
            skip_data_    = other.skip_data_;
            skip_strg_    = other.skip_strg_;
            masked_       = other.masked_;
            guard_ = std::move(newGuard);
        }
        return *this;
    }

    RowCodecDelta002(RowCodecDelta002&&) = default;
    RowCodecDelta002& operator=(RowCodecDelta002&&) = default;

    // ── Lifecycle ────────────────────────────────────────────────────────
    void setup(const LayoutType& layout);
    void reset() noexcept;

    // ── Bulk operations ──────────────────────────────────────────────────

    /// Serialize using optimised delta/VLE encoding.
    /// Always emits at least the header to keep gradient state synchronised.
    [[nodiscard]] std::span<std::byte> serialize(
        const RowType& row, ByteBuffer& buffer);

    /// Deserialize a delta-encoded buffer into the row.
    /// Non-const: updates internal state (prev, gradient) for next row.
    /// Pass the same row every time: unchanged strings are left in it.
    /// An instance encodes or decodes; call reset() before changing direction.
    void deserialize(std::span<const std::byte> buffer, RowType& row) {
        if (masked_) decode<true>(buffer, row);
        else         decode<false>(buffer, row);
    }

    /// Column-projected decode (ADR-0018, 1.6.1): decode only the columns
    /// flagged true in `wanted` (layout order); the others are skipped by their
    /// length code and keep stale values in the row. Call before the first
    /// deserialize() of a stream and leave fixed; empty = decode every column.
    /// BOOL columns always decode. Throws std::invalid_argument if wanted.size()
    /// differs from the column count.
    void setDecodeMask(const std::vector<bool>& wanted);

private:
    LayoutGuard guard_;
    const LayoutType* layout_{nullptr};

    // Row header bitset: bools + combined codes + string change flags
    Bitset<> row_header_;

    // Previous row state
    std::vector<std::byte>   prev_data_;     ///< previous scalar data (same layout as row.data_)
    std::vector<std::string> prev_strg_;     ///< previous string values (serialize() only)
    std::vector<std::byte>   grad_data_;     ///< gradient (curr - prev for ints, arithmetic for floats)

    size_t bool_count_{0};
    size_t row_header_str_offset_{0};                ///< bit offset where string change flags begin

    /// Per-column metadata for type-grouped iteration.
    struct ColMeta {
        uint32_t dataOffset;                 ///< byte offset into row.data_ / prev_data_
        uint32_t headOffset;                 ///< bit offset in row_header_ for combined code
    };

    // Per-type column vectors — hot-loop iteration with compile-time sizeof(T).
    std::vector<ColMeta> cols_uint8_;
    std::vector<ColMeta> cols_uint16_;
    std::vector<ColMeta> cols_uint32_;
    std::vector<ColMeta> cols_uint64_;
    std::vector<ColMeta> cols_int8_;
    std::vector<ColMeta> cols_int16_;
    std::vector<ColMeta> cols_int32_;
    std::vector<ColMeta> cols_int64_;
    std::vector<ColMeta> cols_float_;
    std::vector<ColMeta> cols_double_;

    // String column indices (into row.strg_ / prev_strg_)
    std::vector<uint32_t> str_offsets_;

    size_t rows_seen_{0};                    ///< 0=first row, >=2 means FoC valid

    /// @tparam MASKED  some columns are skipped. Decided once per row: a check per column slows down all reading by a fifth.
    template<bool MASKED>
    void decode(std::span<const std::byte> buffer, RowType& row);

    // Column decode mask (setDecodeMask): skip flag per data byte offset (only
    // a column's first byte is consulted) and per string column; false = all.
    std::vector<uint8_t> skip_data_;
    std::vector<uint8_t> skip_strg_;
    bool                 masked_{false};

    /// Invoke fn.template operator()<T>(cols_T) for each scalar ColumnType.
    template<typename Fn>
    void forEachScalarType(Fn&& fn) const;
};

// ────────────────────────────────────────────────────────────────────────────
// Partial specialization: RowCodecDelta002 for LayoutStatic<ColumnTypes...>
//
// Design: tuple-based state with type-grouped fold-expression processing.
//   - prev_data_ / grad_data_ are std::tuple<ColumnTypes...>, same as row.data_
//   - No copy between tuple and flat byte arrays — direct element access
//   - Per-type constexpr index arrays group same-type columns for fold expansion
//   - All type dispatch resolved at compile time via if-constexpr
//   - Bitset encode/decode use assert-only range checks (zero cost in release)
// ────────────────────────────────────────────────────────────────────────────
template<typename... ColumnTypes>
class RowCodecDelta002<LayoutStatic<ColumnTypes...>> {
    using LayoutType = LayoutStatic<ColumnTypes...>;
    using RowType    = typename LayoutType::RowType;
    using TupleType  = std::tuple<ColumnTypes...>;

public:
    static constexpr size_t COLUMN_COUNT  = sizeof...(ColumnTypes);
    static constexpr size_t BOOL_COUNT    = LayoutType::COLUMN_COUNT_BOOL;
    static constexpr size_t STRING_COUNT  = LayoutType::COLUMN_COUNT_STRINGS;

    static constexpr size_t TOTAL_HEADER_BITS = []() {
        constexpr auto& types = LayoutType::COLUMN_TYPES;
        size_t total = 0;
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] == ColumnType::BOOL) ++total;
        }
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] != ColumnType::BOOL && types[i] != ColumnType::STRING)
                total += delta_detail::codeBits(sizeOf(types[i]));
        }
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] == ColumnType::STRING) ++total;
        }
        return total;
    }();

    /// Row header bit index per column.
    static constexpr std::array<size_t, COLUMN_COUNT> ROW_HEADER_BIT_INDEX = []() {
        constexpr auto& types = LayoutType::COLUMN_TYPES;
        std::array<size_t, COLUMN_COUNT> r{};
        size_t boolIdx = 0;
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] == ColumnType::BOOL) r[i] = boolIdx++;
        }
        size_t numericBitPos = BOOL_COUNT;
        for (uint8_t ct = static_cast<uint8_t>(ColumnType::UINT8);
             ct < static_cast<uint8_t>(ColumnType::STRING); ++ct) {
            for (size_t i = 0; i < COLUMN_COUNT; ++i) {
                if (detail::storageType(types[i]) == ColumnType{ct}) {
                    r[i] = numericBitPos;
                    numericBitPos += delta_detail::codeBits(sizeOf(types[i]));
                }
            }
        }
        size_t strBitPos = numericBitPos;
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] == ColumnType::STRING) r[i] = strBitPos++;
        }
        return r;
    }();

    // ── Per-type column index arrays (constexpr) ────────────────────────

private:
    template<ColumnType CT>
    static constexpr size_t countType() {
        size_t n = 0;
        for (size_t i = 0; i < COLUMN_COUNT; ++i)
            if (detail::storageType(LayoutType::COLUMN_TYPES[i]) == CT) ++n;
        return n;
    }

    template<ColumnType CT>
    static constexpr auto buildTypeIndices() {
        constexpr size_t N = countType<CT>();
        std::array<size_t, (N > 0 ? N : 1)> r{};
        size_t idx = 0;
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (detail::storageType(LayoutType::COLUMN_TYPES[i]) == CT)
                r[idx++] = i;
        }
        return r;
    }

    // Per-type column counts
    static constexpr size_t N_UINT8  = countType<ColumnType::UINT8>();
    static constexpr size_t N_UINT16 = countType<ColumnType::UINT16>();
    static constexpr size_t N_UINT32 = countType<ColumnType::UINT32>();
    static constexpr size_t N_UINT64 = countType<ColumnType::UINT64>();
    static constexpr size_t N_INT8   = countType<ColumnType::INT8>();
    static constexpr size_t N_INT16  = countType<ColumnType::INT16>();
    static constexpr size_t N_INT32  = countType<ColumnType::INT32>();
    static constexpr size_t N_INT64  = countType<ColumnType::INT64>();
    static constexpr size_t N_FLOAT  = countType<ColumnType::FLOAT>();
    static constexpr size_t N_DOUBLE = countType<ColumnType::DOUBLE>();

    // Per-type column index arrays (column indices, not byte offsets)
    static constexpr auto IDX_UINT8  = buildTypeIndices<ColumnType::UINT8>();
    static constexpr auto IDX_UINT16 = buildTypeIndices<ColumnType::UINT16>();
    static constexpr auto IDX_UINT32 = buildTypeIndices<ColumnType::UINT32>();
    static constexpr auto IDX_UINT64 = buildTypeIndices<ColumnType::UINT64>();
    static constexpr auto IDX_INT8   = buildTypeIndices<ColumnType::INT8>();
    static constexpr auto IDX_INT16  = buildTypeIndices<ColumnType::INT16>();
    static constexpr auto IDX_INT32  = buildTypeIndices<ColumnType::INT32>();
    static constexpr auto IDX_INT64  = buildTypeIndices<ColumnType::INT64>();
    static constexpr auto IDX_FLOAT  = buildTypeIndices<ColumnType::FLOAT>();
    static constexpr auto IDX_DOUBLE = buildTypeIndices<ColumnType::DOUBLE>();
    static constexpr auto IDX_BOOL   = buildTypeIndices<ColumnType::BOOL>();
    static constexpr auto IDX_STRING = buildTypeIndices<ColumnType::STRING>();

    /// Maximum bytes needed for all numeric columns (compile-time constant).
    static constexpr size_t MAX_NUMERIC_DATA_SIZE = []() {
        constexpr auto& types = LayoutType::COLUMN_TYPES;
        size_t total = 0;
        for (size_t i = 0; i < COLUMN_COUNT; ++i) {
            if (types[i] != ColumnType::BOOL && types[i] != ColumnType::STRING)
                total += sizeOf(types[i]);
        }
        return total;
    }();

public:
    RowCodecDelta002() = default;
#ifdef BCSV_ELEMENTWISE_TUPLE_COPY
    RowCodecDelta002(const RowCodecDelta002& other)
        : layout_(other.layout_)
        , row_header_(other.row_header_)
        , rows_seen_(other.rows_seen_)
        , skip_col_(other.skip_col_)
        , masked_(other.masked_)
    {
        detail::assignElements(prev_data_, other.prev_data_);
        detail::assignElements(grad_data_, other.grad_data_);
    }
    RowCodecDelta002(RowCodecDelta002&& other) noexcept
        : layout_(other.layout_)
        , row_header_(other.row_header_)
        , rows_seen_(other.rows_seen_)
        , skip_col_(std::move(other.skip_col_))
        , masked_(other.masked_)
    {
        detail::assignElements(prev_data_, std::move(other.prev_data_));
        detail::assignElements(grad_data_, std::move(other.grad_data_));
    }
#else
    RowCodecDelta002(const RowCodecDelta002&) = default;
    RowCodecDelta002(RowCodecDelta002&&) = default;
#endif
    RowCodecDelta002& operator=(const RowCodecDelta002&) = default;
    RowCodecDelta002& operator=(RowCodecDelta002&&) = default;

    // ── Lifecycle ────────────────────────────────────────────────────────
    void setup(const LayoutType& layout);
    void reset() noexcept;

    // ── Bulk operations ──────────────────────────────────────────────────
    [[nodiscard]] std::span<std::byte> serialize(
        const RowType& row, ByteBuffer& buffer);

    void deserialize(std::span<const std::byte> buffer, RowType& row) {
        if (masked_) decode<true>(buffer, row);
        else         decode<false>(buffer, row);
    }

    /// Column-projected decode (ADR-0018, 1.6.1): see the dynamic codec. The
    /// mask is per layout column; BOOL columns always decode.
    void setDecodeMask(const std::vector<bool>& wanted);

private:
    const LayoutType* layout_{nullptr};
    mutable Bitset<TOTAL_HEADER_BITS> row_header_;

    // Tuple-based state — same type as RowStatic::data_, zero-copy access
    TupleType prev_data_{};
    TupleType grad_data_{};

    size_t rows_seen_{0};

    template<bool MASKED>   ///< see the dynamic codec
    void decode(std::span<const std::byte> buffer, RowType& row);

    // Column decode mask (setDecodeMask): 1 = skip column, per layout column.
    std::vector<uint8_t> skip_col_;
    bool                 masked_{false};

    // ── forEachScalarType (fold-expression dispatch) ─────────────────────

    /// Call fn.template operator()<T, Indices, N>() for each scalar type present.
    /// The lambda receives the constexpr index array and count, then uses
    /// std::make_index_sequence<N> internally to fold over columns.
    template<typename Fn>
    static void forEachScalarType(Fn&& fn);
};

} // namespace bcsv
