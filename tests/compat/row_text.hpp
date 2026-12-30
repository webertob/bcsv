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
 * @file row_text.hpp
 * @brief The values of a row as text, equal only if every bit is equal.
 *
 * Compiled with released headers (old_reader.cpp) and with today's (the tests), so
 * that both print a file in the same way. Only API of 1.5.0 may be used.
 */

#include <bcsv/bcsv.h>

#include <bit>
#include <cstdint>
#include <string>
#include <type_traits>

namespace bcsv_test {

/// Integers in decimal, floats as bit patterns, strings in hex; ends with a line break.
template<typename RowType>
std::string rowText(const RowType& row) {
    std::string text;
    row.visitConst([&text](size_t, const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) {
            text += '"';
            for (const char c : value) {
                text += "0123456789abcdef"[static_cast<unsigned char>(c) >> 4];
                text += "0123456789abcdef"[static_cast<unsigned char>(c) & 15];
            }
        } else if constexpr (std::is_same_v<T, float>) {
            text += "f" + std::to_string(std::bit_cast<uint32_t>(value));
        } else if constexpr (std::is_same_v<T, double>) {
            text += "d" + std::to_string(std::bit_cast<uint64_t>(value));
        } else if constexpr (std::is_arithmetic_v<T>) {
            text += std::to_string(+value);
        } else {   // small floats, since 1.6
            text += "s" + std::to_string(value.bits());
        }
        text += ' ';
    });
    return text + '\n';
}

}  // namespace bcsv_test
