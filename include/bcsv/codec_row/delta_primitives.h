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
 * @file delta_primitives.h
 * @brief Arithmetic and bit access shared by the delta row codecs.
 *
 * Every numeric cell has a code in the head of the row: 0 = unchanged, 1 = previous
 * value + gradient, k >= 2 = a delta of k - 1 bytes follows. The delta is
 * zigzag(new - previous) for integers and the XOR of the bit patterns for FLOAT and DOUBLE.
 */

#include "../definitions.h"
#include "../vle.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

namespace bcsv::delta_detail {

/// Bits of a column code: it goes up to typeSize + 1.
constexpr size_t codeBits(size_t typeSize) noexcept {
    return typeSize <= 2 ? 2 : typeSize <= 4 ? 3 : 4;
}

template<typename T>
BCSV_ALWAYS_INLINE T load(const std::byte* src) {
    T value;
    std::memcpy(&value, src, sizeof(T));
    return value;
}

template<typename T>
BCSV_ALWAYS_INLINE void store(std::byte* dst, T value) {
    std::memcpy(dst, &value, sizeof(T));
}

/// Unsigned integer of the size of T: the bits of a cell, and arithmetic that wraps.
template<typename T>
using BitsOf = std::conditional_t<sizeof(T) == 1, uint8_t,
               std::conditional_t<sizeof(T) == 2, uint16_t,
               std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>>>;

template<typename T>
BCSV_ALWAYS_INLINE uint64_t computeDelta(T curr, T prev) {
    using U = BitsOf<T>;
    const U c = std::bit_cast<U>(curr);
    const U p = std::bit_cast<U>(prev);
    if constexpr (std::is_floating_point_v<T>)
        return static_cast<U>(c ^ p);
    else
        return zigzagEncode(static_cast<std::make_signed_t<U>>(static_cast<U>(c - p)));
}

template<typename T>
BCSV_ALWAYS_INLINE T applyDelta(T prev, uint64_t delta) {
    using U = BitsOf<T>;
    const U p = std::bit_cast<U>(prev);
    const U d = static_cast<U>(delta);
    if constexpr (std::is_floating_point_v<T>)
        return std::bit_cast<T>(static_cast<U>(p ^ d));
    else
        return std::bit_cast<T>(static_cast<U>(p + static_cast<U>(zigzagDecode(d))));
}

template<typename T>
BCSV_ALWAYS_INLINE T computeGradient(T curr, T prev) {
    using U = BitsOf<T>;
    if constexpr (std::is_floating_point_v<T>)
        return curr - prev;
    else
        return std::bit_cast<T>(static_cast<U>(std::bit_cast<U>(curr) - std::bit_cast<U>(prev)));
}

/// The value of code 1.
template<typename T>
BCSV_ALWAYS_INLINE T predict(T prev, T grad) {
    using U = BitsOf<T>;
    if constexpr (std::is_floating_point_v<T>)
        return prev + grad;
    else
        return std::bit_cast<T>(static_cast<U>(std::bit_cast<U>(prev) + std::bit_cast<U>(grad)));
}

/// True if code 1 gives exactly the bits of curr. Never for a NaN prediction: which NaN
/// payload the decoder's prev + grad yields depends on the processor.
template<typename T>
BCSV_ALWAYS_INLINE bool isPredicted(T curr, T prev, T grad) {
    const T predicted = predict(prev, grad);
    if constexpr (std::is_floating_point_v<T>) {
        if (std::isnan(predicted)) return false;
    }
    return bitEqual(curr, predicted);
}

/// Bytes of a delta without its leading zero bytes, at least 1.
BCSV_ALWAYS_INLINE size_t deltaByteCount(uint64_t delta) {
    return delta == 0 ? 1 : (static_cast<size_t>(std::bit_width(delta)) + 7) / 8;
}

BCSV_ALWAYS_INLINE void writeDelta(std::byte* dst, uint64_t delta, size_t byteCount) {
    for (size_t i = 0; i < byteCount; ++i)
        dst[i] = static_cast<std::byte>((delta >> (i * 8)) & 0xFF);
}

BCSV_ALWAYS_INLINE uint64_t readDeltaBytes(const std::byte* src, size_t byteCount) {
    uint64_t delta = 0;
    // The clamp makes the function total (no shift past the 64-bit width) and gives
    // the compiler a maximal trip count: the loop unrolls and is faster than without
    // it (docs/archive/B2_VALIDATION_COST_INVESTIGATION.md).
    const size_t n = byteCount <= sizeof(uint64_t) ? byteCount : sizeof(uint64_t);
    for (size_t i = 0; i < n; ++i)
        delta |= static_cast<uint64_t>(static_cast<uint8_t>(src[i])) << (i * 8);
    return delta;
}

/// The delta at src[pos .. pos + byteCount), which must lie within srcSize; byteCount >= 1.
/// One unaligned 8-byte load + mask where 8 bytes are in the buffer (all but the
/// row's last few bytes), else byte by byte.
BCSV_ALWAYS_INLINE uint64_t readDelta(const std::byte* src, size_t srcSize, size_t pos, size_t byteCount) {
    if (pos + sizeof(uint64_t) <= srcSize) [[likely]]
        return load<uint64_t>(src + pos) & (~uint64_t{0} >> (64 - byteCount * 8));
    return readDeltaBytes(src + pos, byteCount);
}

/// The column code of BITS (at most 4) bits at bitPos, read in place from the row's head
/// bytes. One 8-byte load where it stays inside the row, else the at most two bytes the
/// code spans (a short row, often the head alone). Not from a copy of the head: a load
/// that covers the end of a store just made is not forwarded from the store buffer and
/// waits until the store reaches the cache - bool-heavy rows, whose codes all sit at the
/// head's end, paid that on every code.
template<size_t BITS>
BCSV_ALWAYS_INLINE size_t readCode(const std::byte* src, size_t srcSize, size_t bitPos) {
    const size_t   byte = bitPos >> 3;
    const unsigned bit  = bitPos & 7u;
    uint64_t bits;
    if (byte + sizeof(uint64_t) <= srcSize) {
        bits = load<uint64_t>(src + byte);
    } else {
        bits = static_cast<uint8_t>(src[byte]);
        if (bit + BITS > 8)
            bits |= uint64_t{static_cast<uint8_t>(src[byte + 1])} << 8;
    }
    return static_cast<size_t>((bits >> bit) & ((uint64_t{1} << BITS) - 1));
}

/// Copy a decoded string into a row cell. Compiled in one piece, because GCC
/// otherwise inlines std::string's replace code only in some programs, and
/// reading string-heavy files took up to 15 % longer in the others.
BCSV_SELF_CONTAINED inline void assignCell(std::string& cell, const std::byte* src, size_t len) {
    cell.assign(reinterpret_cast<const char*>(src), len);
}

} // namespace bcsv::delta_detail
