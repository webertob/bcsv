/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file sampler_expressions_test.cpp
 * @brief What 1.6.1 added to the expressions: column names, 'quotes', string functions, parameters; and the RowEdits of bcsvSed.
 */

#include <bcsv/bcsv.h>
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "row_edits.h"   // src/tools
#include "test_temp_utils.h"

using namespace bcsv;

namespace {

class SamplerExpressions : public ::testing::Test {
protected:
    void SetUp() override {
        Writer<Layout> writer(layout_);
        ASSERT_TRUE(writer.open(path_, true)) << writer.getErrorMsg();
        const auto add = [&](int32_t count, double x, const std::string& status, bool ok, uint64_t big, float f) {
            Row& row = writer.row();
            row.set(0, count);
            row.set(1, x);
            row.set(2, status);
            row.set(3, ok);
            row.set(4, static_cast<uint8_t>(count));
            row.set(5, big);
            row.set(6, f);
            writer.writeRow();
        };
        add(0, 0.5, "idle", true, 5, 0.1f);
        add(1, 1.5, "FAULT: volt", false, 1000, -0.7f);
        add(2, 2.5, "it's \"on\"", true, uint64_t{1} << 63, 0.7f);
        add(3, 3.5, "", true, std::numeric_limits<uint64_t>::max(), std::numeric_limits<float>::infinity());
        writer.close();
        ASSERT_TRUE(reader_.open(path_)) << reader_.getErrorMsg();
    }

    /// The values of column 0 in the rows that match.
    std::vector<int> matches(const std::string& condition) {
        Reader<Layout> reader;
        EXPECT_TRUE(reader.open(path_));
        Sampler<Layout> sampler(reader);
        for (const auto& [name, value] : parameters_) sampler.setParameter(name, value);
        const auto compiled = sampler.setConditional(condition);
        EXPECT_TRUE(compiled.success) << condition << ": " << compiled.error_msg;
        std::vector<int> rows;
        while (compiled.success && sampler.next()) rows.push_back(sampler.row().get<int32_t>(0));
        return rows;
    }

    /// "position: message" of a condition that must not compile.
    std::string error(const std::string& condition) {
        Sampler<Layout> sampler(reader_);
        const auto compiled = sampler.setConditional(condition);
        EXPECT_FALSE(compiled.success) << condition;
        return std::to_string(compiled.error_position) + ": " + compiled.error_msg;
    }

    Layout layout_{{{"count", ColumnType::INT32}, {"imu.acc_x", ColumnType::DOUBLE}, {"stätus", ColumnType::STRING},
                    {"ok", ColumnType::BOOL}, {"small", ColumnType::UINT8}, {"big", ColumnType::UINT64}, {"f", ColumnType::FLOAT}}};
    bcsv_test::ScopedTempDir dir_{"sampler_expressions"};
    std::filesystem::path path_ = dir_.path() / "data.bcsv";
    Reader<Layout> reader_;
    SamplerParameters parameters_;
};

using Rows = std::vector<int>;

TEST_F(SamplerExpressions, NamesAndQuotesAreShortForms) {
    EXPECT_EQ(matches("X[0][\"count\"] > 1"), (Rows{2, 3}));
    EXPECT_EQ(matches("count > 1"), (Rows{2, 3}));
    EXPECT_EQ(matches("imu.acc_x < 2 && !ok"), (Rows{1}));
    EXPECT_EQ(matches("stätus == 'idle'"), (Rows{0}));
    EXPECT_EQ(matches("X[0]['stätus'] == 'idle'"), (Rows{0}));
    EXPECT_EQ(matches(R"(stätus == 'it''s "on"')"), (Rows{2}));
    EXPECT_EQ(matches(R"(stätus == "it's \"on\"")"), (Rows{2}));
    EXPECT_EQ(matches(R"('C:\new' == "C:\\new" && count == 1)"), (Rows{1}));   // no escapes in single quotes
    EXPECT_EQ(matches("count == X[-1]['count'] + 1"), (Rows{1, 2, 3}));
}

TEST_F(SamplerExpressions, Uint64AboveInt64) {
    EXPECT_EQ(matches("big < 1000"), (Rows{0}));
    EXPECT_EQ(matches("1000 <= big"), (Rows{1, 2, 3}));
    EXPECT_EQ(matches("big > -1 && big > count && big != ok"), (Rows{0, 1, 2, 3}));
    EXPECT_EQ(matches("big == 18446744073709551615"), (Rows{3}));
    EXPECT_EQ(matches("9223372036854775808 <= big"), (Rows{2, 3}));
    EXPECT_EQ(matches("big > X[-1]['big']"), (Rows{1, 2, 3}));
    EXPECT_EQ(matches("count < 9223372036854775808"), (Rows{0, 1, 2, 3}));
    EXPECT_EQ(matches("X[-1]['small'] - small < 0"), (Rows{1, 2, 3}));   // computed values are signed
    EXPECT_EQ(matches("!ok == small"), (Rows{0, 1}));                     // a bool is 0 or 1
    EXPECT_EQ(matches("(small != 2) == (small - 0)"), (Rows{1}));
    EXPECT_EQ(matches("small + ok == 3"), (Rows{2}));
}

TEST_F(SamplerExpressions, ARowLimitEndsTheSearch) {
    for (const char* condition : {"count >= 0", "count >= X[-1]['count']", "count <= X[1]['count']", "true"}) {
        for (const SamplerMode mode : {SamplerMode::TRUNCATE, SamplerMode::EXPAND}) {
            Reader<Layout> reader;
            ASSERT_TRUE(reader.open(path_));
            Sampler<Layout> sampler(reader);
            sampler.setMode(mode);
            ASSERT_TRUE(sampler.setConditional(condition).success);
            sampler.setRowLimit(2);
            Rows rows;
            while (sampler.next()) rows.push_back(sampler.row().get<int32_t>(0));
            const bool first = mode == SamplerMode::EXPAND || std::string(condition).find("-1") == std::string::npos;
            EXPECT_EQ(rows, first ? (Rows{0, 1}) : (Rows{1})) << condition;
            EXPECT_LE(reader.rowPos(), 3u) << condition;   // one more for X[1]
        }
    }
}

TEST_F(SamplerExpressions, NumbersAreRoundedLikeTheColumn) {
    EXPECT_EQ(matches("f == 0.1 || -0.7 == f"), (Rows{0, 1}));
    EXPECT_EQ(matches("f < 0.7"), (Rows{0, 1}));                         // 0.7f is less than 0.7
    EXPECT_EQ(matches("f > 1e300"), (Rows{3}));                          // not rounded to infinity
    EXPECT_EQ(matches("imu.acc_x == 0.5 && f != 0.5"), (Rows{0}));
}

TEST_F(SamplerExpressions, StringFunctions) {
    EXPECT_EQ(matches("contains(stätus, 'volt')"), (Rows{1}));
    EXPECT_EQ(matches("contains(stätus, 'VOLT')"), (Rows{}));
    EXPECT_EQ(matches("contains(stätus, '')"), (Rows{0, 1, 2, 3}));
    EXPECT_EQ(matches("starts_with(stätus, 'FAULT') || ends_with(stätus, 'le')"), (Rows{0, 1}));
    EXPECT_EQ(matches("starts_with(stätus, 'idle, but longer')"), (Rows{}));
    EXPECT_EQ(matches("glob(stätus, '*: *')"), (Rows{1}));
    EXPECT_EQ(matches("!glob(stätus, '?*')"), (Rows{3}));
    EXPECT_EQ(matches("contains('volt', 'ol') && count == 0"), (Rows{0}));
}

TEST_F(SamplerExpressions, Glob) {
    const auto check = [](const char* pattern, const char* text) { return detail::globMatches(pattern, text); };
    EXPECT_TRUE(check("", "") && check("*", "") && check("**", "x") && check("a*b*c", "aXbbYc") && check("?b*", "ab"));
    EXPECT_TRUE(check("*aab", "aaaab"));    // the * has to give back what it took
    EXPECT_FALSE(check("", "x") || check("?", "") || check("a*b", "ab c") || check("abc", "ab") || check("ab", "abc"));
    EXPECT_FALSE(check("[ab]", "a"));       // no character classes
}

TEST_F(SamplerExpressions, Parameters) {
    parameters_ = {{"limit", int64_t{2}}, {"ratio", 2.0}, {"part", std::string("volt")}, {"yes", true}};
    EXPECT_EQ(matches("count >= $limit"), (Rows{2, 3}));
    EXPECT_EQ(matches("imu.acc_x > $ratio && ok == $yes"), (Rows{2, 3}));
    EXPECT_EQ(matches("contains(stätus, $part)"), (Rows{1}));
}

TEST_F(SamplerExpressions, ErrorsNameThePositionAndTheReason) {
    EXPECT_EQ(error("count > $limit"), "8: unknown parameter $limit");
    EXPECT_EQ(error("1 < nope"), "4: unknown column name: \"nope\"");
    EXPECT_EQ(error("matches(stätus, 'a')"), "7: unknown function matches(); there are contains, starts_with, ends_with and glob");
    EXPECT_EQ(error("contains(stätus)").substr(0, 16), "16: expected ','");
    EXPECT_EQ(error("contains(stätus, 'a', 'b')").substr(0, 16), "21: expected ')'");
    EXPECT_EQ(error("contains(count, 'a')"), "0: string functions need two String arguments, not Int and String");
    EXPECT_EQ(error("count = 1"), "6: unexpected token after expression");
    EXPECT_EQ(error("stätus == 'idle"), "11: unterminated string literal");
    EXPECT_EQ(error("count > $"), "8: unexpected character: $");
    EXPECT_EQ(error("0 < count < 2"), "10: a < b < c compares the result of a < b with c; write a < b && b < c");
}

// ── RowEdits ────────────────────────────────────────────────────

class RowEditsTest : public ::testing::Test {
protected:
    RowEditsTest() : row_(layout_), edits_(layout_) {
        row_.set(0, int32_t{7});
        row_.set(1, 2.5);
        row_.set(2, std::string("idle"));
        row_.set(3, true);
        row_.set(4, uint8_t{250});
        row_.set(5, 1.0f);
        row_.set(6, std::numeric_limits<uint64_t>::max());
        row_.set(7, int64_t{-5});
    }
    void assign(const std::string& text) {
        const auto result = edits_.addAssignment(text);
        ASSERT_TRUE(result.success) << text << ": " << result.error_msg;
    }
    std::string refused(const std::string& text) {
        const auto result = edits_.addAssignment(text);
        EXPECT_FALSE(result.success) << text;
        return std::to_string(result.error_position) + ": " + result.error_msg;
    }
    /// The message of apply() for one assignment, which must leave the row as it was.
    std::string unfit(const std::string& text) {
        bcsv_cli::RowEdits edits(layout_);
        EXPECT_TRUE(edits.addAssignment(text).success) << text;
        const Row before = row_;
        try {
            edits.apply(row_);
        } catch (const std::runtime_error& e) {
            for (size_t i = 0; i + 1 < layout_.columnCount(); ++i) {   // the last column has no value
                row_.visitConst(i, [&](size_t, const auto& v) {
                    EXPECT_EQ(v, before.get<std::decay_t<decltype(v)>>(i)) << text;
                });
            }
            return e.what();
        }
        ADD_FAILURE() << text << " was accepted";
        return {};
    }

    Layout layout_{{{"n", ColumnType::INT32}, {"x", ColumnType::DOUBLE}, {"s", ColumnType::STRING},
                    {"ok", ColumnType::BOOL}, {"small", ColumnType::UINT8}, {"f", ColumnType::FLOAT},
                    {"big", ColumnType::UINT64}, {"wide", ColumnType::INT64}, {"none", ColumnType::VOID}}};
    Row row_;
    bcsv_cli::RowEdits edits_;
};

TEST_F(RowEditsTest, AssignmentsSeeTheOnesBefore) {
    assign("n = n + 1");
    assign("x = n * 2");
    assign("X[0]['s'] = 'run'");
    assign("ok = contains(s, 'run') && x > 15");
    assign("X[0][4] = 9.0");
    assign("f = x");
    EXPECT_TRUE(edits_.apply(row_));
    EXPECT_EQ(row_.get<int32_t>(0), 8);
    EXPECT_EQ(row_.get<double>(1), 16.0);
    EXPECT_EQ(row_.get<std::string>(2), "run");
    EXPECT_TRUE(row_.get<bool>(3));
    EXPECT_EQ(row_.get<uint8_t>(4), 9);
    EXPECT_EQ(row_.get<float>(5), 16.0f);
    EXPECT_EQ(edits_.changedCells(), 5u);   // ok was true before
}

TEST_F(RowEditsTest, ConditionAndDelete) {
    edits_.setParameter("limit", int64_t{7});
    ASSERT_TRUE(edits_.setConditional("n > $limit").success);
    ASSERT_TRUE(edits_.setDelete("s == 'gone'").success);
    assign("x = 0");
    EXPECT_TRUE(edits_.apply(row_));
    EXPECT_EQ(row_.get<double>(1), 2.5);
    EXPECT_EQ(edits_.changedCells(), 0u);
    row_.set(0, int32_t{8});
    EXPECT_TRUE(edits_.apply(row_));
    EXPECT_EQ(row_.get<double>(1), 0.0);
    row_.set(2, std::string("gone"));
    EXPECT_FALSE(edits_.apply(row_));
}

TEST_F(RowEditsTest, ValuesThatDoNotFitAreErrors) {
    EXPECT_EQ(unfit("small = small + 6"), "The value 256 does not fit column 4 \"small\" of type uint8");
    EXPECT_NE(unfit("small = 0 - 1").find("-1"), std::string::npos);
    EXPECT_NE(unfit("n = x").find("2.5"), std::string::npos);            // no silent rounding
    EXPECT_NE(unfit("n = 2147483648.0").find("2147483648"), std::string::npos);
    EXPECT_NE(unfit("n = x / 0.0").find("inf"), std::string::npos);
    EXPECT_NE(unfit("f = 1e300").find("does not fit"), std::string::npos);
    assign("n = 2147483647.0");
    assign("f = x / 0.0");                                               // an infinity stays one
    EXPECT_TRUE(edits_.apply(row_));
    EXPECT_EQ(row_.get<int32_t>(0), std::numeric_limits<int32_t>::max());
    EXPECT_TRUE(std::isinf(row_.get<float>(5)));
}

TEST_F(RowEditsTest, IntegersDoNotWrapAround) {
    EXPECT_EQ(unfit("big = big + 1"), "18446744073709551615 + 1 does not fit in 64 bits");
    EXPECT_EQ(unfit("wide = big - 1"), "The value 18446744073709551614 does not fit column 7 \"wide\" of type int64");
    EXPECT_EQ(unfit("big = small * wide"), "The value -1250 does not fit column 6 \"big\" of type uint64");
    EXPECT_EQ(unfit("wide = 9223372036854775807 * 1000"), "9223372036854775807 * 1000 does not fit in 64 bits");
    EXPECT_EQ(unfit("wide = wide - 9223372036854775807"), "-5 - 9223372036854775807 does not fit in 64 bits");
    EXPECT_EQ(unfit("wide = wide / (small - 250)"), "integer division by zero");
    EXPECT_NE(unfit("big = wide").find("The value -5 does not fit column 6"), std::string::npos);

    const auto value = [this](const std::string& text, size_t column) {
        bcsv_cli::RowEdits edits(layout_);
        EXPECT_TRUE(edits.addAssignment(text).success) << text;
        Row row = row_;
        edits.apply(row);
        return column == 6 ? std::to_string(row.get<uint64_t>(6)) : std::to_string(row.get<int64_t>(7));
    };
    EXPECT_EQ(value("big = big - 1", 6), "18446744073709551614");
    EXPECT_EQ(value("big = big / 2 ", 6), "9223372036854775807");
    EXPECT_EQ(value("big = big % small", 6), "115");
    EXPECT_EQ(value("big = -wide", 6), "5");
    EXPECT_EQ(value("wide = small - big / 100000000000000000", 7), "66");    // of two unsigned columns
    EXPECT_EQ(value("wide = X[0]['small'] * -1", 7), "-250");
    EXPECT_EQ(value("wide = wide / 2", 7), "-2");
    EXPECT_EQ(value("wide = wide % 3", 7), "-2");
    EXPECT_EQ(value("wide = -9223372036854775807 - 1", 7), "-9223372036854775808");
    EXPECT_EQ(value("wide = -9223372036854775808", 7), "-9223372036854775808");
    EXPECT_EQ(value("wide = (big - 5) - (big - 2)", 7), "-3");              // also if a part is larger than an int64
    EXPECT_EQ(value("big = (big - 1) / 2 + big / 2", 6), "18446744073709551614");

    // Bits, as if a negative number had ones in front without end. Of an uint64 ~ inverts all 64.
    EXPECT_EQ(value("big = big >> 1", 6), "9223372036854775807");
    EXPECT_EQ(value("big = (big >> 1) << 1", 6), "18446744073709551614");
    EXPECT_EQ(value("big = big & ~1", 6), "18446744073709551614");
    EXPECT_EQ(value("big = (big & 0xFF00) | 1", 6), "65281");
    EXPECT_EQ(value("big = ~big", 6), "0");
    EXPECT_EQ(value("big = ok | small", 6), "251");
    EXPECT_EQ(value("wide = ok + small", 7), "251");
    EXPECT_EQ(value("wide = wide >> 1", 7), "-3");
    EXPECT_EQ(value("wide = wide << 2", 7), "-20");
    EXPECT_EQ(value("wide = wide & 6", 7), "2");
    EXPECT_EQ(value("big = small >> 64", 6), "0");
    EXPECT_EQ(value("big = 1 << 63", 6), "9223372036854775808");
    EXPECT_EQ(value("big = wide & big", 6), "18446744073709551611");
    EXPECT_EQ(value("wide = ~small", 7), "-251");
    EXPECT_EQ(value("wide = ~small & 0xFF", 7), "5");
    EXPECT_EQ(value("wide = ~ok", 7), "-2");
    EXPECT_EQ(value("big = ~(big & 0xFF)", 6), "18446744073709551360");
    EXPECT_EQ(value("wide = big | -2", 7), "-1");
    EXPECT_EQ(unfit("big = big << 1"), "18446744073709551615 << 1 does not fit in 64 bits");
    EXPECT_EQ(unfit("wide = big ^ -1"), "18446744073709551615 ^ -1 does not fit in 64 bits");
    EXPECT_NE(unfit("wide = 1 << 63").find("The value 9223372036854775808 does not fit column 7"), std::string::npos);
    EXPECT_EQ(unfit("big = big >> wide"), "shift by -5 bits");
    EXPECT_NE(unfit("big = wide | 1").find("The value -5 does not fit column 6"), std::string::npos);

    const auto holds = [this](const std::string& condition) {
        bcsv_cli::RowEdits edits(layout_);
        EXPECT_TRUE(edits.setDelete(condition).success) << condition;
        Row row = row_;
        return !edits.apply(row);
    };
    EXPECT_TRUE(holds("big / 2 > 9223372036854775806"));
    EXPECT_TRUE(holds("~small == -251"));
    EXPECT_TRUE(holds("(big & -2) > 10 && big - 1 > 10"));
    EXPECT_TRUE(holds("(big - 1) * 1.0 > 1e19 && (wide - 1) * 1.0 == -6.0"));   // as a float it keeps its sign
    EXPECT_FALSE(holds("big - big"));
}

TEST_F(RowEditsTest, ChangesAreCountedByBits) {
    row_.set(1, std::numeric_limits<double>::quiet_NaN());
    assign("x = x");
    edits_.apply(row_);
    EXPECT_EQ(edits_.changedCells(), 0u);
    row_.set(1, 0.0);
    assign("x = 0.0 * -1.0");
    edits_.apply(row_);
    EXPECT_EQ(edits_.changedCells(), 1u);   // -0.0
}

TEST_F(RowEditsTest, WhatIsNotAnAssignmentIsRefused) {
    EXPECT_EQ(refused("n + 1 = 2"), "0: expected a column left of '='");
    EXPECT_EQ(refused("n == 2"), "0: expected a column left of '='");
    EXPECT_EQ(refused("n"), "1: expected '=' after the column");
    EXPECT_EQ(refused("n ="), "3: expected expression");
    EXPECT_EQ(refused("n = 1, x = 2"), "5: unexpected token after the assignment");
    EXPECT_EQ(refused("n = nope"), "4: unknown column name: \"nope\"");
    EXPECT_EQ(refused("n = 'a'"), "4: cannot assign String to a column of type int32");
    EXPECT_EQ(refused("ok = 1"), "5: cannot assign Int to a column of type bool");
    EXPECT_EQ(refused("s = X[0]"), "4: cannot assign a whole row to a column of type string");
    EXPECT_NE(refused("none = 1").find("void"), std::string::npos);
    EXPECT_NE(refused("n = X[-1]['n']").find("only the current row"), std::string::npos);
    EXPECT_NE(refused("X[1]['n'] = 1").find("only the current row"), std::string::npos);
    EXPECT_FALSE(edits_.setConditional("X[-1]['n'] == n").success);
    EXPECT_FALSE(edits_.setDelete("n ==").success);
    EXPECT_TRUE(edits_.apply(row_));        // none of them has an effect
    EXPECT_EQ(edits_.changedCells(), 0u);
}

}  // namespace
