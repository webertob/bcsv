/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file byte_strings.hpp  Byte sequences as hex text, and the text of an exception. */

#include <bcsv/byte_buffer.h>

#include <cctype>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bcsv_test {

/// Hex digits to bytes; spaces are ignored.
inline bcsv::ByteBuffer hex(std::string_view text) {
    std::string digits;
    for (const char c : text) {
        if (std::isxdigit(static_cast<unsigned char>(c))) digits += c;
        else if (c != ' ') throw std::invalid_argument("hex: unexpected character");
    }
    if (digits.size() % 2 != 0) throw std::invalid_argument("hex: odd number of digits");
    bcsv::ByteBuffer bytes;
    for (size_t i = 0; i < digits.size(); i += 2) {
        bytes.push_back(static_cast<std::byte>(std::stoi(digits.substr(i, 2), nullptr, 16)));
    }
    return bytes;
}

inline std::string toHex(std::span<const std::byte> bytes) {
    std::string text;
    for (const std::byte b : bytes) {
        text += "0123456789abcdef"[std::to_integer<int>(b) >> 4];
        text += "0123456789abcdef"[std::to_integer<int>(b) & 15];
    }
    return text;
}

/// Text of the std::exception that `call` throws, or "" if it throws none.
template<typename F>
std::string errorOf(F&& call) {
    try {
        call();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

} // namespace bcsv_test
