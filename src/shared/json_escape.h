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

#include <string>

namespace bcsv_shared {

/// `s` as the content of a JSON string literal, without the quotes.
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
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
                } else {
                    out += c;
                }
                break;
        }
    }
    return out;
}

} // namespace bcsv_shared
