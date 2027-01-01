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
 * @file small_float.h
 * @brief 16- and 8-bit floating-point numbers: storage and conversion, no arithmetic.
 *
 * Convert explicitly, for example `float16(0.1f)` and `static_cast<double>(value)`.
 */

#include <bit>
#include <cstdint>
#include <limits>
#include <ostream>
#include <type_traits>

namespace bcsv {

    /// Sign, exponent, mantissa from the highest bit to the lowest, as in IEEE 754.
    /// A format without infinity has one NaN per sign, with all other bits set, and uses the
    /// rest of the largest exponent for numbers.
    template<typename Storage, int MANTISSA_BITS, bool HAS_INFINITY>
    class SmallFloat {
        static constexpr int     EXPONENT_BITS = std::numeric_limits<Storage>::digits - 1 - MANTISSA_BITS;
        static constexpr int     BIAS          = (1 << (EXPONENT_BITS - 1)) - 1;
        static constexpr Storage MANTISSA      = (1 << MANTISSA_BITS) - 1;
        static constexpr Storage MAGNITUDE     = std::numeric_limits<Storage>::max() >> 1;    // all but the sign
        static constexpr Storage OVERFLOWN     = HAS_INFINITY ? MAGNITUDE - MANTISSA : MAGNITUDE;   // infinity or NaN

    public:
        constexpr SmallFloat() noexcept = default;

        /// The nearest value, ties to even. Too large: infinity, or NaN if there is none.
        template<typename T> requires std::is_arithmetic_v<T>
        explicit constexpr SmallFloat(T value) noexcept {
            if constexpr (std::is_same_v<T, float>) bits_ = round(value);
            else                                    bits_ = round(static_cast<double>(value));
        }

        template<typename S, int M, bool I>
        explicit constexpr SmallFloat(SmallFloat<S, M, I> value) noexcept : SmallFloat(static_cast<float>(value)) {}

        [[nodiscard]] static constexpr SmallFloat fromBits(Storage bits) noexcept {
            SmallFloat value;
            value.bits_ = bits;
            return value;
        }

        [[nodiscard]] constexpr Storage bits() const noexcept { return bits_; }

        /// Exact for float and double.
        template<typename T> requires std::is_arithmetic_v<T>
        explicit constexpr operator T() const noexcept { return static_cast<T>(toFloat()); }

        /// As for float: NaN differs from everything, and -0 equals +0.
        friend constexpr bool operator==(SmallFloat a, SmallFloat b) noexcept { return a.toFloat() == b.toFloat(); }

        friend std::ostream& operator<<(std::ostream& os, SmallFloat value) { return os << value.toFloat(); }

    private:
        Storage bits_{0};

        constexpr float toFloat() const noexcept {
            constexpr int SHIFT = std::numeric_limits<float>::digits - 1 - MANTISSA_BITS;
            const uint32_t sign      = static_cast<uint32_t>(bits_ > MAGNITUDE) << 31;
            const uint32_t magnitude = bits_ & MAGNITUDE;
            uint32_t result;
            if (magnitude >= OVERFLOWN) {
                result = 0x7F800000u | (magnitude & MANTISSA) << SHIFT;
            } else if (magnitude > MANTISSA) {
                result = (magnitude << SHIFT) + (static_cast<uint32_t>(127 - BIAS) << 23);
            } else {   // 0 or subnormal: a multiple of the smallest number
                constexpr float SMALLEST = std::bit_cast<float>(static_cast<uint32_t>(128 - BIAS - MANTISSA_BITS) << 23);
                result = std::bit_cast<uint32_t>(static_cast<float>(magnitude) * SMALLEST);
            }
            return std::bit_cast<float>(sign | result);
        }

        /// Directly from double as well: rounding to float first could change the result.
        template<typename T>
        static constexpr Storage round(T value) noexcept {
            using Source = std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>;
            constexpr int    SOURCE_MANTISSA_BITS = std::numeric_limits<T>::digits - 1;
            constexpr int    SOURCE_BIAS          = std::numeric_limits<T>::max_exponent - 1;
            constexpr Source IMPLICIT_BIT         = Source{1} << SOURCE_MANTISSA_BITS;
            constexpr Source SOURCE_INFINITY      = std::bit_cast<Source>(std::numeric_limits<T>::infinity());

            const Source  source    = std::bit_cast<Source>(value);
            const Source  magnitude = source & (~Source{0} >> 1);
            const Storage sign      = source != magnitude ? MAGNITUDE + 1 : 0;
            int           shift     = SOURCE_MANTISSA_BITS - MANTISSA_BITS;

            if (magnitude > SOURCE_INFINITY) {   // NaN: keep the first bits of its payload
                const auto payload = static_cast<Storage>(magnitude >> shift & MANTISSA);
                return sign | OVERFLOWN | (payload != 0 ? payload : 1);
            }
            const int exponent = static_cast<int>(magnitude >> SOURCE_MANTISSA_BITS) - SOURCE_BIAS + BIAS;
            Source    number   = magnitude & (IMPLICIT_BIT - 1);
            if (exponent > 0) {
                number |= static_cast<Source>(exponent) << SOURCE_MANTISSA_BITS;
            } else {                             // subnormal here, or less
                number |= IMPLICIT_BIT;
                shift += 1 - exponent;
                if (shift > SOURCE_MANTISSA_BITS + 1) return sign;
            }
            const Source half = Source{1} << (shift - 1);
            const Source rest = number & (2 * half - 1);
            number >>= shift;
            if (rest > half || (rest == half && (number & 1) != 0)) ++number;   // may carry into the exponent
            return sign | (number < OVERFLOWN ? static_cast<Storage>(number) : OVERFLOWN);
        }
    };

    using float16      = SmallFloat<uint16_t, 10, true>;    ///< IEEE 754 binary16
    using float8_e4m3  = SmallFloat<uint8_t, 3, false>;     ///< OCP E4M3: up to 448, no infinity
    using float8_e5m2  = SmallFloat<uint8_t, 2, true>;      ///< OCP E5M2: up to 57344

    namespace detail {
        template<typename T>
        inline constexpr bool is_small_float_v = false;

        template<typename S, int M, bool I>
        inline constexpr bool is_small_float_v<SmallFloat<S, M, I>> = true;

        template<typename T>
        inline constexpr bool is_float_v = std::is_floating_point_v<T> || is_small_float_v<T>;

        template<typename T>
        inline constexpr bool is_number_v = std::is_arithmetic_v<T> || is_small_float_v<T>;
    }

} // namespace bcsv
