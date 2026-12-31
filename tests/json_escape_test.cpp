/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#include "json_escape.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string bytes(std::initializer_list<unsigned> values) {
    std::string out;
    out.reserve(values.size());
    for (unsigned value : values) {
        out.push_back(static_cast<char>(static_cast<unsigned char>(value)));
    }
    return out;
}

/// Independent strict RFC 3629 UTF-8 decoder, used as an oracle next to the
/// exact expected strings. It validates whole code points by their byte ranges
/// instead of sharing code with bcsv_shared::isUtf8 (the code under test).
bool isWellFormedUtf8(std::string_view text, std::vector<char32_t>* code_points = nullptr) {
    const auto at = [&text](size_t i) { return static_cast<unsigned char>(text[i]); };
    for (size_t i = 0; i < text.size();) {
        const unsigned b0 = at(i);
        size_t length = 1;
        uint32_t cp = b0;
        unsigned low1 = 0x80;
        unsigned high1 = 0xBF;
        if (b0 <= 0x7F) {
            length = 1;
        } else if (b0 >= 0xC2 && b0 <= 0xDF) {
            length = 2;
            cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            length = 3;
            cp = b0 & 0x0Fu;
            if (b0 == 0xE0) low1 = 0xA0;    // overlong form (U+0000..U+07FF)
            if (b0 == 0xED) high1 = 0x9F;   // surrogate range (U+D800..U+DFFF)
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            length = 4;
            cp = b0 & 0x07u;
            if (b0 == 0xF0) low1 = 0x90;    // overlong form
            if (b0 == 0xF4) high1 = 0x8F;   // above U+10FFFF
        } else {
            return false;
        }
        if (text.size() - i < length) return false;
        for (size_t k = 1; k < length; ++k) {
            const unsigned b = at(i + k);
            if (k == 1) {
                if (b < low1 || b > high1) return false;
            } else if ((b & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        if (cp > 0x10FFFF) return false;
        if (code_points) code_points->push_back(static_cast<char32_t>(cp));
        i += length;
    }
    return true;
}

/// The content of a JSON string literal (without the quotes): well-formed UTF-8,
/// no raw control character, no raw quote, and a backslash only in a legal escape.
bool isValidJsonStringContent(std::string_view text) {
    if (!isWellFormedUtf8(text)) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x20 || c == '"') return false;
        if (c != '\\') continue;
        if (++i >= text.size()) return false;
        switch (text[i]) {
            case '"': case '\\': case 'n': case 'r': case 't':
                break;
            case 'u': {
                if (text.size() - i < 5) return false;
                for (size_t k = i + 1; k <= i + 4; ++k) {
                    const char h = text[k];
                    if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f'))) return false;
                }
                i += 4;
                break;
            }
            default:
                return false;
        }
    }
    return true;
}

struct EscapeCase {
    const char* name;
    std::string input;
    std::string expected;   // exact content of the JSON string literal (no quotes)
};

std::vector<EscapeCase> escapeCases() {
    const std::string e_acute = bytes({0xC3, 0xA9});
    const std::string euro = bytes({0xE2, 0x82, 0xAC});
    const std::string grinning = bytes({0xF0, 0x9F, 0x98, 0x80});
    return {
        {"ASCII", "plain ASCII 123", "plain ASCII 123"},
        {"quote and backslash", "a\"b\\c", "a\\\"b\\\\c"},
        {"newline, carriage return, tab", "a\nb\rc\td", "a\\nb\\rc\\td"},
        {"NUL in std::string", std::string("a\0b", 3), "a\\u0000b"},
        {"0x01", bytes({0x01}), "\\u0001"},
        {"0x08", bytes({0x08}), "\\u0008"},
        {"0x0c", bytes({0x0C}), "\\u000c"},
        {"0x1f", bytes({0x1F}), "\\u001f"},
        {"0x7f passes through raw", bytes({0x7F}), bytes({0x7F})},
        {"2-byte UTF-8 unchanged", e_acute, e_acute},
        {"3-byte UTF-8 unchanged", euro, euro},
        {"4-byte UTF-8 unchanged", grinning, grinning},
        {"0xff", bytes({0xFF}), "\\ufffd"},
        {"mixed invalid byte and valid UTF-8", bytes({0xFF, 0xC3, 0xA9}) + "d",
         "\\ufffd" + e_acute + "d"},
        {"truncated 3-byte sequence", "ab" + bytes({0xE2, 0x82}), "ab\\ufffd\\ufffd"},
        {"lone truncated lead", bytes({0xC3}), "\\ufffd"},
        {"overlong 2-byte sequence", bytes({0xC0, 0xAF}), "\\ufffd\\ufffd"},
        {"surrogate", bytes({0xED, 0xA0, 0x80}), "\\ufffd\\ufffd\\ufffd"},
        {"above U+10FFFF", bytes({0xF4, 0x90, 0x80, 0x80}),
         "\\ufffd\\ufffd\\ufffd\\ufffd"},
        {"stray continuation byte", bytes({0x80}), "\\ufffd"},
    };
}

TEST(JsonEscapeTest, Table) {
    for (const EscapeCase& c : escapeCases()) {
        const std::string actual = bcsv_shared::jsonEscape(c.input);
        EXPECT_EQ(actual, c.expected) << c.name;
        EXPECT_TRUE(isValidJsonStringContent(actual)) << c.name;
    }
}

TEST(JsonEscapeTest, EveryControlCharacterBelow0x20) {
    for (unsigned value = 0; value < 0x20; ++value) {
        const std::string input(1, static_cast<char>(static_cast<unsigned char>(value)));
        std::string expected;
        switch (value) {
            case 0x09: expected = "\\t"; break;
            case 0x0A: expected = "\\n"; break;
            case 0x0D: expected = "\\r"; break;
            default:
                expected = "\\u00";
                expected += "0123456789abcdef"[value >> 4];
                expected += "0123456789abcdef"[value & 0x0F];
                break;
        }
        const std::string actual = bcsv_shared::jsonEscape(input);
        EXPECT_EQ(actual, expected) << "byte " << value;
        EXPECT_TRUE(isValidJsonStringContent(actual)) << "byte " << value;
    }
}

TEST(JsonEscapeTest, IndependentValidatorRejectsMalformedSequences) {
    EXPECT_TRUE(isWellFormedUtf8("ASCII"));
    EXPECT_TRUE(isWellFormedUtf8(bytes({0xC3, 0xA9})));
    EXPECT_TRUE(isWellFormedUtf8(bytes({0xE2, 0x82, 0xAC})));
    EXPECT_TRUE(isWellFormedUtf8(bytes({0xF0, 0x9F, 0x98, 0x80})));
    for (const std::string& bad : {bytes({0xFF}), bytes({0xC3}), bytes({0xC0, 0xAF}),
                                   bytes({0xED, 0xA0, 0x80}), bytes({0xF4, 0x90, 0x80, 0x80}),
                                   bytes({0x80}), bytes({0xE2, 0x82})}) {
        EXPECT_FALSE(isWellFormedUtf8(bad));
    }
    std::vector<char32_t> points;
    EXPECT_TRUE(isWellFormedUtf8(
        bytes({0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80}), &points));
    EXPECT_EQ(points, (std::vector<char32_t>{U'\u00e9', U'\u20ac', U'\U0001f600'}));
}

} // namespace
