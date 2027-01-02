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
 * @file row_codec_delta002.hpp
 * @brief RowCodecDelta002 template implementations.
 *
 * Type-grouped delta codec with combined header codes and zero runtime
 * type dispatch.  See row_codec_delta002.h for the wire-format specification.
 */

#include "row_codec_delta002.h"
#include "../row.hpp"
#include "row_checks.h"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace bcsv {

// ════════════════════════════════════════════════════════════════════════════
// forEachScalarType — dispatch over all 10 scalar ColumnTypes
// ════════════════════════════════════════════════════════════════════════════

template<typename LayoutType>
template<typename Fn>
void RowCodecDelta002<LayoutType>::forEachScalarType(Fn&& fn) const {
    fn.template operator()<uint8_t>(cols_uint8_);
    fn.template operator()<uint16_t>(cols_uint16_);
    fn.template operator()<uint32_t>(cols_uint32_);
    fn.template operator()<uint64_t>(cols_uint64_);
    fn.template operator()<int8_t>(cols_int8_);
    fn.template operator()<int16_t>(cols_int16_);
    fn.template operator()<int32_t>(cols_int32_);
    fn.template operator()<int64_t>(cols_int64_);
    fn.template operator()<float>(cols_float_);
    fn.template operator()<double>(cols_double_);
}

// ════════════════════════════════════════════════════════════════════════════
// setup / reset
// ════════════════════════════════════════════════════════════════════════════

template<typename LayoutType>
void RowCodecDelta002<LayoutType>::setup(const LayoutType& layout) {
    guard_  = LayoutGuard(layout.data());
    layout_ = &layout;

    const size_t colCount = layout.columnCount();
    const auto&  types    = layout.columnTypes();
    const auto&  offsets  = layout.columnOffsets();

    bool_count_ = layout.columnCount(ColumnType::BOOL);

    // Clear per-type vectors
    cols_uint8_.clear();  cols_uint16_.clear();
    cols_uint32_.clear(); cols_uint64_.clear();
    cols_int8_.clear();   cols_int16_.clear();
    cols_int32_.clear();  cols_int64_.clear();
    cols_float_.clear();  cols_double_.clear();
    str_offsets_.clear();

    // Build per-type ColMeta vectors in ColumnType enum order.
    // Each numeric column gets codeBits(sizeof(T)) bits in the header.
    static constexpr ColumnType TYPE_ORDER[] = {
        ColumnType::UINT8,  ColumnType::UINT16, ColumnType::UINT32, ColumnType::UINT64,
        ColumnType::INT8,   ColumnType::INT16,  ColumnType::INT32,  ColumnType::INT64,
        ColumnType::FLOAT,  ColumnType::DOUBLE
    };

    size_t headPos = bool_count_;  // bools occupy bits [0, bool_count_)

    for (auto type : TYPE_ORDER) {
        const size_t hbits = delta_detail::codeBits(sizeOf(type));
        for (size_t i = 0; i < colCount; ++i) {
            if (detail::storageType(types[i]) != type) continue;

            ColMeta cm;
            cm.dataOffset = offsets[i];
            cm.headOffset = static_cast<uint32_t>(headPos);
            headPos += hbits;

            switch (type) {
                case ColumnType::UINT8:  cols_uint8_.push_back(cm);  break;
                case ColumnType::UINT16: cols_uint16_.push_back(cm); break;
                case ColumnType::UINT32: cols_uint32_.push_back(cm); break;
                case ColumnType::UINT64: cols_uint64_.push_back(cm); break;
                case ColumnType::INT8:   cols_int8_.push_back(cm);   break;
                case ColumnType::INT16:  cols_int16_.push_back(cm);  break;
                case ColumnType::INT32:  cols_int32_.push_back(cm);  break;
                case ColumnType::INT64:  cols_int64_.push_back(cm);  break;
                case ColumnType::FLOAT:  cols_float_.push_back(cm);  break;
                case ColumnType::DOUBLE: cols_double_.push_back(cm); break;
                default: break;
            }
        }
    }

    // String columns: 1 change-flag bit each
    row_header_str_offset_ = headPos;
    for (size_t i = 0; i < colCount; ++i) {
        if (types[i] == ColumnType::STRING) {
            str_offsets_.push_back(offsets[i]);
            headPos++;
        }
    }

    row_header_.resize(headPos);
    row_header_.reset();

    prev_data_.clear();
    prev_strg_.clear();
    grad_data_.clear();
    rows_seen_ = 0;
    masked_ = false;
    skip_data_.clear();
    skip_strg_.clear();
}

template<typename LayoutType>
void RowCodecDelta002<LayoutType>::reset() noexcept {
    rows_seen_ = 0;
}

// ── Column-projected decode (ADR-0018, 1.6.1) ───────────────────────────

template<typename LayoutType>
void RowCodecDelta002<LayoutType>::setDecodeMask(const std::vector<bool>& wanted) {
    masked_ = false;
    skip_data_.clear();
    skip_strg_.clear();
    if (wanted.empty() || layout_ == nullptr) return;
    const size_t colCount = layout_->columnCount();
    if (wanted.size() != colCount)
        throw std::invalid_argument("RowCodecDelta002::setDecodeMask: mask size != column count");
    const auto& types   = layout_->columnTypes();
    const auto& offsets = layout_->columnOffsets();
    size_t dataSize = 0;
    for (size_t i = 0; i < colCount; ++i) {
        const ColumnType stored = detail::storageType(types[i]);
        if (stored != ColumnType::BOOL && stored != ColumnType::STRING)
            dataSize = std::max<size_t>(dataSize, offsets[i] + sizeOf(stored));
    }
    skip_data_.assign(dataSize, 0);
    for (size_t i = 0; i < colCount; ++i) {
        const ColumnType stored = detail::storageType(types[i]);
        if (stored == ColumnType::BOOL) continue;
        if (stored == ColumnType::STRING) {
            skip_strg_.push_back(wanted[i] ? 0 : 1);   // str_offsets_ order == layout order
        } else if (!wanted[i]) {
            skip_data_[offsets[i]] = 1;
        }
    }
    masked_ = true;
}

// ════════════════════════════════════════════════════════════════════════════
// serialize
// ════════════════════════════════════════════════════════════════════════════

template<typename LayoutType>
std::span<std::byte> RowCodecDelta002<LayoutType>::serialize(
    const RowType& row, ByteBuffer& buffer)
{
    using namespace delta_detail;
    const size_t headBytes  = row_header_.sizeBytes();
    const size_t numStrCols = str_offsets_.size();

    // Reset header to all zeros
    row_header_.reset();

    // ── Bool values ──────────────────────────────────────────────────────
    if (bool_count_ > 0) {
        assignRange(row_header_, 0, row.bits_, 0, bool_count_);
    }

    // ── First-row state initialisation ───────────────────────────────────
    if (rows_seen_ == 0) {
        prev_data_.assign(row.data_.size(), std::byte{0});
        prev_strg_.resize(row.strg_.size());
        grad_data_.assign(row.data_.size(), std::byte{0});
    }

    // ── Pessimistic buffer allocation ────────────────────────────────────
    size_t maxSize = headBytes;
    forEachScalarType([&]<typename T>(const std::vector<ColMeta>& cols) {
        maxSize += cols.size() * sizeof(T);
    });
    for (size_t s = 0; s < numStrCols; ++s)
        maxSize += 2 + std::min(row.strg_[str_offsets_[s]].size(), MAX_STRING_LENGTH);
    buffer.resize(maxSize);

    size_t bufIdx = headBytes;

    // ── Numeric columns (type-grouped, zero runtime dispatch) ────────────
    forEachScalarType([&]<typename T>(const std::vector<ColMeta>& cols) {
        constexpr size_t HB = codeBits(sizeof(T));

        for (const auto& col : cols) {
            const uint32_t off = col.dataOffset;

            // ── ZoH check ────────────────────────────────────────────────
            // memcmp: with bitEqual() clang moves FLOAT and DOUBLE through a
            // vector register first, which cost up to 20 %.
            if (std::memcmp(&row.data_[off], &prev_data_[off], sizeof(T)) == 0) {
                row_header_.encode(col.headOffset, HB, 0);         // code 0 = ZoH
                store(&grad_data_[off], T{});
                continue;
            }

            const T curr = load<T>(&row.data_[off]);
            const T prev = load<T>(&prev_data_[off]);
            // ── FoC check (valid from row ≥ 2) ──────────────────────────
            if (rows_seen_ >= 2 && isPredicted(curr, prev, load<T>(&grad_data_[off]))) {
                row_header_.encode(col.headOffset, HB, 1);         // code 1 = FoC
                store(&prev_data_[off], curr);
                // Gradient unchanged — prediction is consistent
                continue;
            }

            // ── Delta encoding ───────────────────────────────────────────
            const uint64_t delta      = computeDelta(curr, prev);
            const size_t   deltaBytes = deltaByteCount(delta);
            row_header_.encode(col.headOffset, HB, static_cast<uint8_t>(deltaBytes + 1));
            writeDelta(&buffer[bufIdx], delta, deltaBytes);
            bufIdx += deltaBytes;

            store(&grad_data_[off], computeGradient(curr, prev));
            store(&prev_data_[off], curr);
        }
    });

    // ── String columns ───────────────────────────────────────────────────
    for (size_t s = 0; s < numStrCols; ++s) {
        const uint32_t strIdx = str_offsets_[s];
        const bool changed = (rows_seen_ == 0) || (row.strg_[strIdx] != prev_strg_[strIdx]);

        if (changed) {
            row_header_[row_header_str_offset_ + s] = true;
            prev_strg_[strIdx] = row.strg_[strIdx];

            const auto& str = row.strg_[strIdx];
            uint16_t len = static_cast<uint16_t>(std::min(str.size(), MAX_STRING_LENGTH));
            if (bufIdx + 2 + len > buffer.size()) buffer.resize(bufIdx + 2 + len);
            std::memcpy(&buffer[bufIdx], &len, 2);
            bufIdx += 2;
            if (len > 0) { std::memcpy(&buffer[bufIdx], str.data(), len); bufIdx += len; }
        } else {
            row_header_[row_header_str_offset_ + s] = false;
        }
    }

    row_header_.writeTo(buffer.data(), headBytes);
    assert(bufIdx <= buffer.size() && "Delta002 serialize: bufIdx exceeded pessimistic allocation");
    buffer.resize(bufIdx);
    rows_seen_++;
    return std::span<std::byte>(buffer.data(), bufIdx);
}

// ════════════════════════════════════════════════════════════════════════════
// deserialize
// ════════════════════════════════════════════════════════════════════════════

template<typename LayoutType>
template<bool MASKED>
void RowCodecDelta002<LayoutType>::decode(
    std::span<const std::byte> buffer, RowType& row)
{
    using namespace delta_detail;
    const size_t headBytes  = row_header_.sizeBytes();
    const size_t numStrCols = str_offsets_.size();

    if (buffer.size() < headBytes)
        throw std::runtime_error(
            "RowCodecDelta002::deserialize() failed! Buffer too small for head Bitset.");

    row_header_.readFrom(buffer.data(), headBytes);

    // ── Bool values ──────────────────────────────────────────────────────
    if (bool_count_ > 0) {
        assignRange(row.bits_, 0, row_header_, 0, bool_count_);
    }

    // ── First-row state initialisation ───────────────────────────────────
    if (rows_seen_ == 0) {
        detail::requireAllCells(row_header_, row_header_str_offset_, row_header_str_offset_ + numStrCols);
        prev_data_.assign(row.data_.size(), std::byte{0});
        prev_strg_.resize(row.strg_.size());
        grad_data_.assign(row.data_.size(), std::byte{0});
    }

    size_t dataOff = headBytes;

    // ── Numeric columns (type-grouped, zero runtime dispatch) ────────────
    // decodeGroup() runs only for the types that have columns: clang keeps it
    // out of line, and a call per empty type and row cost bool-heavy rows (8
    // of the 10 types empty) more than decoding their 4 numeric columns.
    auto decodeGroup = [&]<typename T>(const std::vector<ColMeta>& cols) {
        constexpr size_t HB = codeBits(sizeof(T));

        // Hot-loop state in locals of the lambda. Every store below goes
        // through std::byte*, which may alias anything, so the compiler
        // reloads after every store whatever it reads from memory: each
        // vector's data pointer, buffer.size(), and the captured variables
        // too where the lambda is not inlined (clang keeps it out of line).
        // Locals whose address is never taken stay in registers. None of
        // these change inside the loop.
        std::byte*       const rowData  = row.data_.data();
        std::byte*       const prevData = prev_data_.data();
        std::byte*       const gradData = grad_data_.data();
        [[maybe_unused]] const uint8_t* const skipData = skip_data_.data();
        const std::byte* const src      = buffer.data();
        const size_t           srcSize  = buffer.size();
        size_t                 dataPos  = dataOff;

        for (const auto& col : cols) {
            const uint32_t off = col.dataOffset;

            const size_t code = readCode<HB>(src, srcSize, col.headOffset);

            // Column decode mask (ADR-0018): a skipped column only advances
            // the data position; its state and output value stay stale.
            if constexpr (MASKED) {
                if (skipData[off]) {
                    if (code >= 2) {
                        const size_t deltaBytes = code - 1;
                        delta002ValidateLengthCode(deltaBytes, sizeof(T));
                        if (dataPos + deltaBytes > srcSize)
                            throw std::runtime_error(
                                "RowCodecDelta002::deserialize() failed! Buffer too small for delta.");
                        dataPos += deltaBytes;
                    }
                    continue;
                }
            }

            // ── code 0: ZoH ──────────────────────────────────────────────
            if (code == 0) {
                // Copy prev to row (necessary for first-row correctness
                // when prev is zero-initialised and value happens to be 0).
                std::memcpy(rowData + off, prevData + off, sizeof(T));
                std::memset(gradData + off, 0, sizeof(T));
                continue;
            }

            // ── code 1: FoC ──────────────────────────────────────────────
            if (code == 1) {
                const T next = predict(load<T>(prevData + off), load<T>(gradData + off));
                store(rowData + off, next);
                store(prevData + off, next);
                // Gradient unchanged
                continue;
            }

            // ── code ≥ 2: delta with (code-1) bytes ─────────────────────
            const size_t deltaBytes = code - 1;
            delta002ValidateLengthCode(deltaBytes, sizeof(T));

            if (dataPos + deltaBytes > srcSize)
                throw std::runtime_error(
                    "RowCodecDelta002::deserialize() failed! Buffer too small for delta.");

            const T next = applyDelta(load<T>(prevData + off), readDelta(src, srcSize, dataPos, deltaBytes));
            store(rowData + off, next);
            store(gradData + off, computeGradient(next, load<T>(prevData + off)));
            store(prevData + off, next);
            dataPos += deltaBytes;
        }
        dataOff = dataPos;
    };
    forEachScalarType([&]<typename T>(const std::vector<ColMeta>& cols) {
        if (!cols.empty()) decodeGroup.template operator()<T>(cols);
    });

    // ── String columns ───────────────────────────────────────────────────
    for (size_t s = 0; s < numStrCols; ++s) {
        if (row_header_[row_header_str_offset_ + s]) {
            const uint32_t strIdx = str_offsets_[s];

            if (dataOff + 2 > buffer.size())
                throw std::runtime_error(
                    "RowCodecDelta002::deserialize() failed! Buffer too small for string length.");
            uint16_t len;
            std::memcpy(&len, &buffer[dataOff], 2);
            dataOff += 2;

            // Column decode mask (ADR-0018): skip the payload, keep the value.
            if (MASKED && skip_strg_[s]) {
                if (dataOff + len > buffer.size())
                    throw std::runtime_error(
                        "RowCodecDelta002::deserialize() failed! Buffer too small for string payload.");
                dataOff += len;
                continue;
            }

            if (len > 0) {
                if (dataOff + len > buffer.size())
                    throw std::runtime_error(
                        "RowCodecDelta002::deserialize() failed! Buffer too small for string payload.");
                assignCell(row.strg_[strIdx], &buffer[dataOff], len);
                dataOff += len;
            } else {
                row.strg_[strIdx].clear();
            }
            // Unchanged strings stay in the row; prev_strg_ is for serialize() only.
        }
    }

    if (dataOff != buffer.size()) [[unlikely]] detail::throwBytesLeftOver();

    rows_seen_++;
}

// ════════════════════════════════════════════════════════════════════════════
// LayoutStatic specialization — implementation
//
// Tuple-based state with type-grouped fold-expression processing.
// prev_data_ / grad_data_ are std::tuple<ColumnTypes...> — same type as
// RowStatic::data_. No copies between tuple and flat byte arrays.
// Per-type constexpr index arrays drive fold expansions that process
// same-type columns together for branch prediction and ILP.
// ════════════════════════════════════════════════════════════════════════════

// ── forEachScalarType ────────────────────────────────────────────────────

template<typename... ColumnTypes>
template<typename Fn>
void RowCodecDelta002<LayoutStatic<ColumnTypes...>>::forEachScalarType(Fn&& fn) {
    if constexpr (N_UINT8  > 0) fn.template operator()<uint8_t,  IDX_UINT8,  N_UINT8>();
    if constexpr (N_UINT16 > 0) fn.template operator()<uint16_t, IDX_UINT16, N_UINT16>();
    if constexpr (N_UINT32 > 0) fn.template operator()<uint32_t, IDX_UINT32, N_UINT32>();
    if constexpr (N_UINT64 > 0) fn.template operator()<uint64_t, IDX_UINT64, N_UINT64>();
    if constexpr (N_INT8   > 0) fn.template operator()<int8_t,   IDX_INT8,   N_INT8>();
    if constexpr (N_INT16  > 0) fn.template operator()<int16_t,  IDX_INT16,  N_INT16>();
    if constexpr (N_INT32  > 0) fn.template operator()<int32_t,  IDX_INT32,  N_INT32>();
    if constexpr (N_INT64  > 0) fn.template operator()<int64_t,  IDX_INT64,  N_INT64>();
    if constexpr (N_FLOAT  > 0) fn.template operator()<float,    IDX_FLOAT,  N_FLOAT>();
    if constexpr (N_DOUBLE > 0) fn.template operator()<double,   IDX_DOUBLE, N_DOUBLE>();
}

// ── setup / reset ────────────────────────────────────────────────────────

template<typename... ColumnTypes>
void RowCodecDelta002<LayoutStatic<ColumnTypes...>>::setup(const LayoutType& layout) {
    layout_ = &layout;
    prev_data_ = TupleType{};
    grad_data_ = TupleType{};
    rows_seen_ = 0;
    masked_ = false;
    skip_col_.clear();
}

template<typename... ColumnTypes>
void RowCodecDelta002<LayoutStatic<ColumnTypes...>>::reset() noexcept {
    rows_seen_ = 0;
}

template<typename... ColumnTypes>
void RowCodecDelta002<LayoutStatic<ColumnTypes...>>::setDecodeMask(const std::vector<bool>& wanted) {
    masked_ = false;
    skip_col_.clear();
    if (wanted.empty()) return;
    if (wanted.size() != COLUMN_COUNT)
        throw std::invalid_argument("RowCodecDelta002::setDecodeMask: mask size != column count");
    skip_col_.resize(COLUMN_COUNT);
    for (size_t i = 0; i < COLUMN_COUNT; ++i) skip_col_[i] = wanted[i] ? 0 : 1;
    masked_ = true;
}

// ── serialize ────────────────────────────────────────────────────────────

template<typename... ColumnTypes>
std::span<std::byte>
RowCodecDelta002<LayoutStatic<ColumnTypes...>>::serialize(
    const RowType& row, ByteBuffer& buffer)
{
    using namespace delta_detail;
    const size_t headBytes = row_header_.sizeBytes();

    // Reset header to all zeros
    row_header_.reset();

    // ── Bool values ──────────────────────────────────────────────────────
    if constexpr (BOOL_COUNT > 0) {
        [&]<size_t... S>(std::index_sequence<S...>) {
            ((row_header_[ROW_HEADER_BIT_INDEX[IDX_BOOL[S]]] =
                  std::get<IDX_BOOL[S]>(row.data_)), ...);
        }(std::make_index_sequence<BOOL_COUNT>{});
    }

    // ── First-row state initialisation ───────────────────────────────────
    if (rows_seen_ == 0) {
        prev_data_ = TupleType{};
        grad_data_ = TupleType{};
    }

    // ── Pessimistic buffer allocation ────────────────────────────────────
    size_t maxSize = headBytes + MAX_NUMERIC_DATA_SIZE;
    if constexpr (STRING_COUNT > 0) {
        [&]<size_t... S>(std::index_sequence<S...>) {
            ((maxSize += 2 + std::min(std::get<IDX_STRING[S]>(row.data_).size(),
                                      MAX_STRING_LENGTH)), ...);
        }(std::make_index_sequence<STRING_COUNT>{});
    }
    buffer.resize(maxSize);

    size_t bufIdx = headBytes;

    // ── Numeric columns (type-grouped fold expansion) ────────────────────
    forEachScalarType([&]<typename T, const auto& Indices, size_t N>() {
        [[maybe_unused]] constexpr size_t HB = codeBits(sizeof(T));

        [&]<size_t... S>(std::index_sequence<S...>) {
            ([&] {
                constexpr size_t ColIdx = Indices[S];
                const auto& curr = std::get<ColIdx>(row.data_);
                const auto& prev = std::get<ColIdx>(prev_data_);
                auto& grad = std::get<ColIdx>(grad_data_);

                // ── ZoH check ────────────────────────────────────────────
                // bitEqual: NaN holds (same bits) and -0.0 vs +0.0 counts
                // as a change (matches the dynamic layout's memcmp check).
                if (bitEqual(curr, prev)) {
                    row_header_.encode(ROW_HEADER_BIT_INDEX[ColIdx], HB, 0);
                    grad = {};
                    return;
                }

                // ── FoC check (valid from row ≥ 2) ──────────────────────
                if (rows_seen_ >= 2 && isPredicted(curr, prev, grad)) {
                    row_header_.encode(ROW_HEADER_BIT_INDEX[ColIdx], HB, 1);
                    return;
                }

                // ── Delta encoding ───────────────────────────────────────
                const uint64_t delta      = computeDelta(curr, prev);
                const size_t   deltaBytes = deltaByteCount(delta);
                row_header_.encode(ROW_HEADER_BIT_INDEX[ColIdx], HB, static_cast<uint8_t>(deltaBytes + 1));
                writeDelta(&buffer[bufIdx], delta, deltaBytes);
                bufIdx += deltaBytes;

                grad = computeGradient(curr, prev);
            }(), ...);
        }(std::make_index_sequence<N>{});
    });

    // ── String columns ───────────────────────────────────────────────────
    if constexpr (STRING_COUNT > 0) {
        [&]<size_t... S>(std::index_sequence<S...>) {
            ([&] {
                constexpr size_t ColIdx = IDX_STRING[S];
                const auto& currStr = std::get<ColIdx>(row.data_);
                const auto& prevStr = std::get<ColIdx>(prev_data_);

                const bool changed = (rows_seen_ == 0) || (currStr != prevStr);

                if (changed) {
                    row_header_[ROW_HEADER_BIT_INDEX[ColIdx]] = true;

                    uint16_t len = static_cast<uint16_t>(
                        std::min(currStr.size(), MAX_STRING_LENGTH));
                    if (bufIdx + 2 + len > buffer.size())
                        buffer.resize(bufIdx + 2 + len);
                    std::memcpy(&buffer[bufIdx], &len, 2);
                    bufIdx += 2;
                    if (len > 0) {
                        std::memcpy(&buffer[bufIdx], currStr.data(), len);
                        bufIdx += len;
                    }
                } else {
                    row_header_[ROW_HEADER_BIT_INDEX[ColIdx]] = false;
                }
            }(), ...);
        }(std::make_index_sequence<STRING_COUNT>{});
    }

    // Write header to buffer
    if constexpr (TOTAL_HEADER_BITS > 0) std::memcpy(buffer.data(), row_header_.data(), headBytes);   // memcpy takes no null pointer

    // Bulk-copy current row into prev state (single tuple assignment)
    prev_data_ = row.data_;

    buffer.resize(bufIdx);

    rows_seen_++;
    return std::span<std::byte>(buffer.data(), bufIdx);
}

// ── deserialize ──────────────────────────────────────────────────────────

template<typename... ColumnTypes>
template<bool MASKED>
void RowCodecDelta002<LayoutStatic<ColumnTypes...>>::decode(
    std::span<const std::byte> buffer, RowType& row)
{
    using namespace delta_detail;
    const size_t headBytes = row_header_.sizeBytes();

    if (buffer.size() < headBytes)
        throw std::runtime_error(
            "RowCodecDelta002::deserialize() failed! Buffer too small for head Bitset.");

    if constexpr (TOTAL_HEADER_BITS > 0) std::memcpy(row_header_.data(), buffer.data(), headBytes);

    // ── First-row state initialisation ───────────────────────────────────
    if (rows_seen_ == 0) {
        detail::requireAllCells(row_header_, TOTAL_HEADER_BITS - STRING_COUNT, TOTAL_HEADER_BITS);
        prev_data_ = TupleType{};
        grad_data_ = TupleType{};
    }

    // ── Bool values ──────────────────────────────────────────────────────
    if constexpr (BOOL_COUNT > 0) {
        [&]<size_t... S>(std::index_sequence<S...>) {
            ((std::get<IDX_BOOL[S]>(prev_data_) =
                  row_header_[ROW_HEADER_BIT_INDEX[IDX_BOOL[S]]]), ...);
        }(std::make_index_sequence<BOOL_COUNT>{});
    }

    size_t dataOff = headBytes;

    // ── Numeric columns (type-grouped fold expansion) ────────────────────
    forEachScalarType([&]<typename T, const auto& Indices, size_t N>() {
        [[maybe_unused]] constexpr size_t HB = codeBits(sizeof(T));

        [&]<size_t... S>(std::index_sequence<S...>) {
            ([&] {
                constexpr size_t ColIdx = Indices[S];
                auto& prev = std::get<ColIdx>(prev_data_);
                auto& grad = std::get<ColIdx>(grad_data_);

                const uint8_t code = row_header_.decode(ROW_HEADER_BIT_INDEX[ColIdx], HB);

                // Column decode mask (ADR-0018): validate and skip the
                // payload; prev and gradient stay untouched.
                if (MASKED && skip_col_[ColIdx]) {
                    if (code >= 2) {
                        const size_t deltaBytes = code - 1;
                        delta002ValidateLengthCode(deltaBytes, sizeof(T));
                        if (dataOff + deltaBytes > buffer.size())
                            throw std::runtime_error(
                                "RowCodecDelta002::deserialize() failed! Buffer too small for delta.");
                        dataOff += deltaBytes;
                    }
                    return;
                }

                // ── code 0: ZoH ──────────────────────────────────────────
                if (code == 0) {
                    grad = {};
                    return;
                }

                // ── code 1: FoC ──────────────────────────────────────────
                if (code == 1) {
                    prev = predict(prev, grad);
                    return;
                }

                // ── code ≥ 2: delta with (code-1) bytes ─────────────────
                const size_t deltaBytes = code - 1;
                delta002ValidateLengthCode(deltaBytes, sizeof(T));

                if (dataOff + deltaBytes > buffer.size())
                    throw std::runtime_error(
                        "RowCodecDelta002::deserialize() failed! Buffer too small for delta.");

                const auto next = applyDelta(prev, readDeltaBytes(&buffer[dataOff], deltaBytes));
                grad = computeGradient(next, prev);
                prev = next;
                dataOff += deltaBytes;
            }(), ...);
        }(std::make_index_sequence<N>{});
    });

    // ── String columns ───────────────────────────────────────────────────
    if constexpr (STRING_COUNT > 0) {
        [&]<size_t... S>(std::index_sequence<S...>) {
            ([&] {
                constexpr size_t ColIdx = IDX_STRING[S];

                if (row_header_[ROW_HEADER_BIT_INDEX[ColIdx]]) {
                    if (dataOff + 2 > buffer.size())
                        throw std::runtime_error(
                            "RowCodecDelta002::deserialize() failed! Buffer too small for string length.");
                    uint16_t len;
                    std::memcpy(&len, &buffer[dataOff], 2);
                    dataOff += 2;

                    // Column decode mask (ADR-0018): skip the payload.
                    if (MASKED && skip_col_[ColIdx]) {
                        if (dataOff + len > buffer.size())
                            throw std::runtime_error(
                                "RowCodecDelta002::deserialize() failed! Buffer too small for string payload.");
                        dataOff += len;
                        return;
                    }

                    if (len > 0) {
                        if (dataOff + len > buffer.size())
                            throw std::runtime_error(
                                "RowCodecDelta002::deserialize() failed! Buffer too small for string payload.");
                        std::get<ColIdx>(prev_data_).assign(
                            reinterpret_cast<const char*>(&buffer[dataOff]), len);
                        dataOff += len;
                    } else {
                        std::get<ColIdx>(prev_data_).clear();
                    }
                }
                // unchanged strings: prev_data_ already holds correct value
            }(), ...);
        }(std::make_index_sequence<STRING_COUNT>{});
    }

    if (dataOff != buffer.size()) [[unlikely]] detail::throwBytesLeftOver();

    // Bulk-copy decoded prev state into output row
    row.data_ = prev_data_;

    rows_seen_++;
}

} // namespace bcsv
