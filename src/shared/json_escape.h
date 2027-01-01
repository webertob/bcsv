/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file json_escape.h  JSON string escaping for the tools and benchmarks. */

#include <cstddef>
#include <string>
#include <string_view>

namespace bcsv_shared {

/// Well-formed UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing above U+10FFFF.
/// (A copy of bcsv::detail::isUtf8(): the benchmarks are also compiled against the headers of 1.5.)
inline bool isUtf8(std::string_view text) noexcept {
    const auto byte = [text](size_t i) { return static_cast<unsigned char>(text[i]); };
    for (size_t i = 0; i < text.size();) {
        const unsigned lead = byte(i);
        if (lead < 0x80) {
            ++i;
            continue;
        }
        const size_t length = lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        if (lead < 0xC2 || lead > 0xF4 || text.size() - i < length) return false;
        const unsigned low  = lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80;
        const unsigned high = lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
        if (byte(i + 1) < low || byte(i + 1) > high) return false;
        for (size_t k = 2; k < length; ++k) {
            if ((byte(i + k) & 0xC0) != 0x80) return false;
        }
        i += length;
    }
    return true;
}

/// `s` as the content of a JSON string literal, without the quotes.
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {   // not allowed as it is
                    out += "\\u00";
                    out += "01"[c >> 4];
                    out += "0123456789abcdef"[c & 15];
                } else if (static_cast<unsigned char>(c) >= 0x80) {
                    // One sequence; U+FFFD for each byte that belongs to none. JSON is UTF-8.
                    const auto lead = static_cast<unsigned char>(c);
                    const std::string sequence = s.substr(i, lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4);
                    if (isUtf8(sequence)) {
                        out += sequence;
                        i += sequence.size() - 1;
                    } else {
                        out += "\\ufffd";
                    }
                } else {
                    out += c;
                }
                break;
        }
    }
    return out;
}

} // namespace bcsv_shared
