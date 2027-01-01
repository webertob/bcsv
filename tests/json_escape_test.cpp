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

#include <cstdio>
#include <string>
#include <utility>

using bcsv_shared::jsonEscape;

TEST(JsonEscapeTest, QuotesBackslashesAndControlCharacters) {
    EXPECT_EQ(jsonEscape("plain 123\x7f"), "plain 123\x7f");
    EXPECT_EQ(jsonEscape("a\"b\\c"), "a\\\"b\\\\c");
    EXPECT_EQ(jsonEscape("a\nb\rc\td"), "a\\nb\\rc\\td");
    EXPECT_EQ(jsonEscape(std::string("a\0b", 3)), "a\\u0000b");
    for (int c = 1; c < 0x20; ++c) {
        if (c == '\n' || c == '\r' || c == '\t') continue;
        char expected[8];
        std::snprintf(expected, sizeof expected, "\\u%04x", c);
        EXPECT_EQ(jsonEscape(std::string(1, static_cast<char>(c))), expected) << c;
    }
}

TEST(JsonEscapeTest, Utf8IsKeptAndEveryOtherByteReplaced) {
    const std::string valid = "\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80";
    EXPECT_EQ(jsonEscape(valid), valid);
    EXPECT_EQ(jsonEscape("\xff\xc3\xa9" "d"), "\\ufffd\xc3\xa9" "d");
    // A stray byte, a lead without its followers, a cut and an overlong sequence,
    // a surrogate and a value above U+10FFFF.
    const std::pair<std::string, int> invalid[] = {{"\x80", 1},         {"\xc3", 1},     {"\xe2\x82", 2},
                                                   {"\xc0\xaf", 2},     {"\xed\xa0\x80", 3},
                                                   {"\xf4\x90\x80\x80", 4}};
    for (const auto& [bytes, count] : invalid) {
        std::string expected;
        for (int i = 0; i < count; ++i) expected += "\\ufffd";
        EXPECT_EQ(jsonEscape(bytes), expected) << testing::PrintToString(bytes);
    }
}
