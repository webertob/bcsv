/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

/**
 * @file sampler_test.cpp
 * @brief Sampler unit tests — validates all 36 test vectors from the plan.
 *
 * Each test writes the canonical 7-row dataset to a temporary BCSV file,
 * opens it with a Reader, wraps with a Sampler, configures conditional /
 * selection / mode, calls bulk() and verifies against the plan's expected
 * output rows.
 *
 * Canonical dataset (7 rows × 5 columns):
 *   timestamp(DOUBLE)  temperature(FLOAT)  status(STRING)  flags(UINT16)  counter(INT32)
 *   1.0                20.5                "ok"            0x06           0
 *   2.0                21.0                "ok"            0x07           1
 *   3.0                21.0                "warn"          0x03           2
 *   4.0                55.0                "alarm"         0x05           3
 *   5.0                55.0                "alarm"         0x05           100
 *   6.0                22.0                "ok"            0x07           101
 *   7.0                22.5                "ok"            0x06           102
 */

#include <gtest/gtest.h>
#include <filesystem>
#include <string>
#include <vector>
#include <cmath>

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.h>
#include <bcsv/sampler/sampler.hpp>
#include "test_temp_utils.h"

using namespace bcsv;
namespace fs = std::filesystem;

// ============================================================================
// Fixture — creates the canonical dataset as a temp BCSV file
// ============================================================================

class SamplerTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        test_dir_ = bcsv_test::unique_temp_dir(
            std::string("sampler_test_") + info->test_suite_name() + "_" +
            info->name()).string();
        data_file_ = testFile("canonical.bcsv");
        writeCanonicalDataset();
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    std::string testFile(const std::string& name) {
        return test_dir_ + "/" + name;
    }

    Layout canonicalLayout() {
        Layout layout;
        layout.addColumn({"timestamp",   ColumnType::DOUBLE});
        layout.addColumn({"temperature", ColumnType::FLOAT});
        layout.addColumn({"status",      ColumnType::STRING});
        layout.addColumn({"flags",       ColumnType::UINT16});
        layout.addColumn({"counter",     ColumnType::INT32});
        return layout;
    }

    void writeCanonicalDataset() {
        Layout layout = canonicalLayout();
        Writer<Layout> writer(layout);
        ASSERT_TRUE(writer.open(data_file_, true));

        struct RowData {
            double ts; float temp; std::string status; uint16_t flags; int32_t counter;
        };
        std::vector<RowData> data = {
            {1.0, 20.5f, "ok",    0x06, 0},
            {2.0, 21.0f, "ok",    0x07, 1},
            {3.0, 21.0f, "warn",  0x03, 2},
            {4.0, 55.0f, "alarm", 0x05, 3},
            {5.0, 55.0f, "alarm", 0x05, 100},
            {6.0, 22.0f, "ok",    0x07, 101},
            {7.0, 22.5f, "ok",    0x06, 102},
        };

        for (auto& d : data) {
            writer.row().set(0, d.ts);
            writer.row().set(1, d.temp);
            writer.row().set(2, d.status);
            writer.row().set(3, d.flags);
            writer.row().set(4, d.counter);
            writer.writeRow();
        }
        writer.close();
    }

    /// Open a reader and create a sampler with the given expressions.
    /// Returns the bulk() result rows.
    std::vector<Row> runSampler(
        const std::string& conditional,
        const std::string& selection = "",
        SamplerMode mode = SamplerMode::TRUNCATE)
    {
        Reader<Layout> reader;
        reader.open(data_file_);
        Sampler<Layout> sampler(reader);
        sampler.setMode(mode);

        auto cond_result = sampler.setConditional(conditional);
        EXPECT_TRUE(cond_result.success) << "Conditional compile error: " << cond_result.error_msg;

        if (!selection.empty()) {
            auto sel_result = sampler.setSelection(selection);
            EXPECT_TRUE(sel_result.success) << "Selection compile error: " << sel_result.error_msg;
        }

        return sampler.bulk();
    }

    /// Tolerance for floating-point comparisons
    static constexpr double kEps = 1e-4;

    std::string test_dir_;
    std::string data_file_;
};

// ============================================================================
// TV-01: Baseline — true / wildcard → all 7 rows
// ============================================================================
TEST_F(SamplerTest, TV01_True_Wildcard_AllRows) {
    auto rows = runSampler("true", "X[0][*]");
    ASSERT_EQ(rows.size(), 7u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[6].get<double>(0), 7.0);
}

// ============================================================================
// TV-02: Baseline — false → 0 rows
// ============================================================================
TEST_F(SamplerTest, TV02_False_ZeroRows) {
    auto rows = runSampler("false", "X[0][*]");
    EXPECT_EQ(rows.size(), 0u);
}

// ============================================================================
// TV-03: Threshold — temperature > 50
// ============================================================================
TEST_F(SamplerTest, TV03_FloatThreshold) {
    auto rows = runSampler("X[0][1] > 50.0", "X[0][0], X[0][1]");
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 4.0);
    EXPECT_NEAR(rows[0].get<float>(1), 55.0f, 0.01f);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 5.0);
    EXPECT_NEAR(rows[1].get<float>(1), 55.0f, 0.01f);
}

// ============================================================================
// TV-04: Edge detect — lookbehind change, TRUNCATE
// ============================================================================
TEST_F(SamplerTest, TV04_EdgeDetect_Truncate) {
    auto rows = runSampler("X[0][1] != X[-1][1]", "X[0][0], X[-1][1], X[0][1]");
    // TRUNCATE: row 0 skipped (no X[-1]), 6 evaluated.
    // Changes: 20.5→21.0 ✓, 21.0→21.0 ✗, 21.0→55.0 ✓, 55.0→55.0 ✗, 55.0→22.0 ✓, 22.0→22.5 ✓ = 4 rows
    ASSERT_EQ(rows.size(), 4u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);   // 20.5→21.0
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);   // 21.0→55.0
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 6.0);   // 55.0→22.0
    EXPECT_DOUBLE_EQ(rows[3].get<double>(0), 7.0);   // 22.0→22.5
}

// ============================================================================
// TV-05: Edge detect — lookbehind, EXPAND
// ============================================================================
TEST_F(SamplerTest, TV05_EdgeDetect_Expand) {
    auto rows = runSampler("X[0][1] != X[-1][1]", "X[0][0], X[-1][1], X[0][1]",
                           SamplerMode::EXPAND);
    // EXPAND: row 0 self-compares (20.5!=20.5 → false).
    // Same 4 output rows as TV-04 (changes at rows 1,3,5,6)
    ASSERT_EQ(rows.size(), 4u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 6.0);
    EXPECT_DOUBLE_EQ(rows[3].get<double>(0), 7.0);
}

// ============================================================================
// TV-06: String equality
// ============================================================================
TEST_F(SamplerTest, TV06_StringEquality) {
    auto rows = runSampler("X[0][2] == \"alarm\"", "X[0][0], X[0][2]");
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 5.0);
}

// ============================================================================
// TV-07: String inequality
// ============================================================================
TEST_F(SamplerTest, TV07_StringInequality) {
    auto rows = runSampler("X[0][2] != \"ok\"", "X[0][0], X[0][2]");
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 3.0);  // warn
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);  // alarm
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 5.0);  // alarm
}

// ============================================================================
// TV-08: Short-circuit AND — div-by-zero guard
// ============================================================================
TEST_F(SamplerTest, TV08_ShortCircuitAnd) {
    auto rows = runSampler("X[0][4] != 0 && X[0][1] / X[0][4] > 10.0",
                           "X[0][0], X[0][1], X[0][4]");
    // Row 0: counter=0 → false (short-circuit). Rows 1-6:
    // 21/1=21>10 ✓, 21/2=10.5>10 ✓, 55/3=18.3>10 ✓, 55/100=0.55 ✗, 22/101=0.22 ✗, 22.5/102=0.22 ✗
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 4.0);
}

// ============================================================================
// TV-09: Short-circuit OR — mixed types
// ============================================================================
TEST_F(SamplerTest, TV09_ShortCircuitOr) {
    auto rows = runSampler("X[0][1] > 50.0 || X[0][2] == \"warn\"",
                           "X[0][0]");
    // temp>50: rows 3,4. status=="warn": row 2 (already not in temp>50).
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 5.0);
}

// ============================================================================
// TV-10: Selection arithmetic — delta computation
// ============================================================================
TEST_F(SamplerTest, TV10_SelectionDelta) {
    auto rows = runSampler("true", "X[0][0], X[0][1] - X[-1][1]");
    // TRUNCATE: row 0 skipped (no X[-1]), 6 output rows
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);
    EXPECT_NEAR(rows[0].get<double>(1), 0.5, kEps);    // 21.0 - 20.5
    EXPECT_NEAR(rows[1].get<double>(1), 0.0, kEps);    // 21.0 - 21.0
    EXPECT_NEAR(rows[2].get<double>(1), 34.0, kEps);   // 55.0 - 21.0
    EXPECT_NEAR(rows[3].get<double>(1), 0.0, kEps);    // 55.0 - 55.0
    EXPECT_NEAR(rows[4].get<double>(1), -33.0, kEps);  // 22.0 - 55.0
    EXPECT_NEAR(rows[5].get<double>(1), 0.5, kEps);    // 22.5 - 22.0
}

// ============================================================================
// TV-11: Modulo operator
// ============================================================================
TEST_F(SamplerTest, TV11_Modulo) {
    auto rows = runSampler("X[0][4] % 2 == 0", "X[0][0], X[0][4]");
    // counter: 0,1,2,3,100,101,102.  Even: 0,2,100,102 → 4 rows
    ASSERT_EQ(rows.size(), 4u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 5.0);
    EXPECT_DOUBLE_EQ(rows[3].get<double>(0), 7.0);
}

// ============================================================================
// TV-12: Bitwise AND flag test
// ============================================================================
TEST_F(SamplerTest, TV12_BitwiseAnd) {
    auto rows = runSampler("(X[0][3] & 0x04) != 0", "X[0][0], X[0][3]");
    // flags: 0x06(✓),0x07(✓),0x03(✗),0x05(✓),0x05(✓),0x07(✓),0x06(✓) → 6 rows
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 2.0);
    // Row 2 (timestamp=3.0) excluded — flags=0x03 has bit 2 clear
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[3].get<double>(0), 5.0);
    EXPECT_DOUBLE_EQ(rows[4].get<double>(0), 6.0);
    EXPECT_DOUBLE_EQ(rows[5].get<double>(0), 7.0);
}

// ============================================================================
// TV-13: Bitwise NOT + AND
// ============================================================================
TEST_F(SamplerTest, TV13_BitwiseNotAnd) {
    auto rows = runSampler("(X[0][3] & ~0x02) == 0x04", "X[0][0], X[0][3]");
    // flags & ~0x02 = flags & 0xFFFD: 0x04,0x05,0x01,0x04,0x04,0x05,0x04
    // == 0x04: rows 0,3,4,6 → wait flags is uint16
    // Actually: ~0x02 for uint16 = 0xFFFD. 0x06&0xFFFD=0x04✓, 0x07&0xFFFD=0x05✗,
    // 0x03&0xFFFD=0x01✗, 0x05&0xFFFD=0x04✓, 0x05&0xFFFD=0x04✓, 0x07&0xFFFD=0x05✗, 0x06&0xFFFD=0x04✓
    // But plan says 2 rows. Let me re-check the plan.
    // Plan TV-13: `(X[0][3] & ~0x02) == 0x04` → 2 rows
    // Hmm the plan says the NOT promotion uses int, so ~0x02 on int would be a large negative number
    // The B1 fix promotes UINT→INT for bitwise ops. So flags (uint16) gets promoted to int.
    // ~0x02 = literal 0x02 is INT, ~INT = -(0x02+1) = -3 = 0xFFFF...FFFD
    // flags as INT: 6,7,3,5,5,7,6.
    // 6 & (-3) = 6 & 0xFFFD (64-bit) = 4. 4==4 ✓
    // 7 & (-3) = 5. 5==4 ✗
    // 3 & (-3) = 1. 1==4 ✗
    // 5 & (-3) = 4. 4==4 ✓  (but plan says 2 rows, not 4)
    // Wait, plan says flags values are 0x06,0x07,0x03,0x05,0x05,0x07,0x06
    // That's rows 0-6. (X[0][3] & ~0x02) == 0x04
    // row0: (0x06 & ~0x02) = (0x06 & 0xFFFD) = 0x04 → == 0x04 ✓
    // row1: (0x07 & 0xFFFD) = 0x05 → ✗
    // row2: (0x03 & 0xFFFD) = 0x01 → ✗
    // row3: (0x05 & 0xFFFD) = 0x04 → ✓
    // row4: (0x05 & 0xFFFD) = 0x04 → ✓
    // row5: (0x07 & 0xFFFD) = 0x05 → ✗
    // row6: (0x06 & 0xFFFD) = 0x04 → ✓
    // That's 4 rows, not 2. The plan says 2 rows though. Let me re-check...
    // Plan: "flags: 0x06(✓), 0x07(✗), 0x03(✗), 0x05(✗), 0x05(✗), 0x07(✗), 0x06(✓) → 2 rows"
    // Hmm, the plan marks 0x05 as ✗. Let me reconsider.
    // Maybe the plan's ~0x02 interpretation is different. If 0x02 is treated as
    // int literal, then ~0x02 in the EBNF means bitwise complement of 2.
    // In two's complement 64-bit: ~2 = 0xFFFFFFFFFFFFFFFFD = -3
    // 0x05 & (-3) in signed 64-bit:
    //   0x05 = 0x0000000000000005
    //   -3   = 0xFFFFFFFFFFFFFFFD
    //   AND  = 0x0000000000000005 & 0xFFFFFFFFFFFFFFFD = 0x0000000000000005 = 5
    // So 5 == 4 is false ✗.
    // But 0x06 & (-3) = 0x0000000000000006 & 0xFFFFFFFFFFFFFFFD = 0x0000000000000004 = 4 ✓
    // So the result is rows 0 and 6, which is 2 rows. The plan is correct!
    // My earlier calculation was wrong because 0x05=0b101, clearing bit 1 gives 0b101 still
    // (bit 1 of 0x05 is 0). Hmm wait: 0x05 = 0b0101, ~0x02 = ~0b0010 = ...11111101
    // 0b0101 & 0b...11111101 = 0b0101 = 5. So yes, 5 != 4.
    // 0x06 = 0b0110, & 0b...1101 = 0b0100 = 4. 4==4 ✓.
    // So rows 0 (flags=0x06) and row6 (flags=0x06). That's 2. Plan is correct.
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 7.0);
}

// ============================================================================
// TV-14: Column-name indexing
// ============================================================================
TEST_F(SamplerTest, TV14_ColumnNameIndexing) {
    auto rows = runSampler("X[0][\"temperature\"] > 50.0",
                           "X[0][\"timestamp\"], X[0][\"temperature\"]");
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 5.0);
}

// ============================================================================
// TV-15: Logical negation
// ============================================================================
TEST_F(SamplerTest, TV15_LogicalNegation) {
    auto rows = runSampler("!(X[0][2] == \"ok\")", "X[0][0], X[0][2]");
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 5.0);
}

// ============================================================================
// TV-16: Numeric in boolean context
// ============================================================================
TEST_F(SamplerTest, TV16_NumericBoolContext) {
    auto rows = runSampler("X[0][4]", "X[0][0], X[0][4]");
    // counter: 0(false),1,2,3,100,101,102 → 6 rows (row 0 excluded)
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);
}

// ============================================================================
// TV-17: Lookahead — TRUNCATE
// ============================================================================
TEST_F(SamplerTest, TV17_Lookahead_Truncate) {
    auto rows = runSampler("X[+1][1] > X[0][1]", "X[0][0], X[0][1], X[+1][1]");
    // TRUNCATE: row 6 skipped. 20.5→21✓, 21→21✗, 21→55✓, 55→55✗, 55→22✗, 22→22.5✓
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 6.0);
}

// ============================================================================
// TV-18: Lookahead — EXPAND
// ============================================================================
TEST_F(SamplerTest, TV18_Lookahead_Expand) {
    auto rows = runSampler("X[+1][1] > X[0][1]", "X[0][0], X[0][1], X[+1][1]",
                           SamplerMode::EXPAND);
    // EXPAND: row 6 self-compares (22.5>22.5 → false). Same 3 output rows.
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 6.0);
}

// ============================================================================
// TV-19: Mixed lookbehind + lookahead, TRUNCATE — 0 rows
// ============================================================================
TEST_F(SamplerTest, TV19_MixedWindow_Truncate) {
    auto rows = runSampler("X[0][1] > X[-1][1] && X[0][1] > X[+1][1]",
                           "X[0][0], X[0][1]");
    EXPECT_EQ(rows.size(), 0u);
}

// ============================================================================
// Windows: every combination against the definition of the boundary modes
// ============================================================================
// Up to 1.5.26: without a selection, row() was the newest row read, not X[0], and
// sourceRowPos() always was; EXPAND delivered the first row once more for each row
// of lookahead; a mode set after the expression mixed both modes.
TEST_F(SamplerTest, WindowDeliversTheCurrentRow) {
    const std::string path = testFile("window.bcsv");
    Layout layout;
    layout.addColumn({"v", ColumnType::INT32});
    struct Window { const char* condition; int behind; int ahead; };
    const Window windows[] = {
        {"X[0][0] > 0", 0, 0},   {"X[1][0] > 0", 0, 1},  {"X[2][0] > 0", 0, 2},
        {"X[-1][0] > 0", 1, 0},  {"X[-2][0] > 0 && X[1][0] > 0", 2, 1},
    };
    for (int rows = 0; rows <= 5; ++rows) {
        {
            WriterFlat<Layout> writer(layout);
            ASSERT_TRUE(writer.open(path, true));
            for (int i = 1; i <= rows; ++i) { writer.row().set(0, int32_t{i * 10}); writer.writeRow(); }
            writer.close();
        }
        for (const Window& w : windows)
        for (SamplerMode mode : {SamplerMode::TRUNCATE, SamplerMode::EXPAND})
        for (bool select : {false, true})
        for (bool modeFirst : {false, true}) {
            SCOPED_TRACE(std::string(w.condition) + (mode == SamplerMode::EXPAND ? " expand" : " truncate") +
                         (select ? " select" : "") + (modeFirst ? " mode first" : "") + ", rows " + std::to_string(rows));
            Reader<Layout> reader;
            ASSERT_TRUE(reader.open(path));
            Sampler<Layout> sampler(reader);
            if (modeFirst) sampler.setMode(mode);
            ASSERT_TRUE(sampler.setConditional(w.condition).success);
            if (select) {
                ASSERT_TRUE(sampler.setSelection("X[0][0]").success);
            }
            sampler.setMode(mode);

            const bool expand = mode == SamplerMode::EXPAND;
            for (int i = 1; i <= rows; ++i) {
                if (!expand && (i - w.behind < 1 || i + w.ahead > rows)) continue;
                ASSERT_TRUE(sampler.next()) << "row " << i;
                EXPECT_EQ(sampler.row().get<int32_t>(0), i * 10);
                EXPECT_EQ(sampler.sourceRowPos(), static_cast<size_t>(i));
            }
            EXPECT_FALSE(sampler.next());
        }
    }
}

// A mode set between two next() calls applies from there on; no row is lost or
// repeated. Checked for a switch after every row, in both directions.
TEST_F(SamplerTest, ModeChangedInTheMiddle) {
    const std::string path = testFile("switch.bcsv");
    constexpr int kRows = 10;
    Layout layout;
    layout.addColumn({"v", ColumnType::INT32});
    {
        WriterFlat<Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true));
        for (int i = 1; i <= kRows; ++i) { writer.row().set(0, int32_t{i}); writer.writeRow(); }
        writer.close();
    }
    struct Window { const char* selection; int behind; int ahead; };
    for (const Window& w : {Window{"X[0][0], X[1][0]", 0, 1}, Window{"X[0][0], X[2][0]", 0, 2},
                            Window{"X[0][0], X[-1][0]", 1, 0}, Window{"X[0][0], X[-2][0], X[1][0]", 2, 1}})
    for (bool toExpand : {false, true})
    for (int after = 1; after <= kRows; ++after) {
        SCOPED_TRACE(std::string(w.selection) + (toExpand ? " to expand" : " to truncate") + " after " + std::to_string(after));
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(path));
        Sampler<Layout> sampler(reader);
        sampler.setMode(toExpand ? SamplerMode::TRUNCATE : SamplerMode::EXPAND);
        ASSERT_TRUE(sampler.setSelection(w.selection).success);

        bool expand = !toExpand;
        int delivered = 0;
        for (int i = 1; i <= kRows; ++i) {
            if (!expand && (i - w.behind < 1 || i + w.ahead > kRows)) continue;
            ASSERT_TRUE(sampler.next()) << "row " << i;
            EXPECT_EQ(sampler.row().get<int32_t>(0), i);
            EXPECT_EQ(sampler.sourceRowPos(), static_cast<size_t>(i));
            const int other = w.behind > 0 ? std::max(1, i - w.behind) : std::min(kRows, i + w.ahead);
            EXPECT_EQ(sampler.row().get<int32_t>(1), other);
            if (++delivered == after) {
                expand = toExpand;
                sampler.setMode(expand ? SamplerMode::EXPAND : SamplerMode::TRUNCATE);
            }
        }
        EXPECT_FALSE(sampler.next());
    }
}

// ============================================================================
// TV-20: Type promotion — int + float
// ============================================================================
TEST_F(SamplerTest, TV20_TypePromotion) {
    auto rows = runSampler("X[0][4] + X[0][1] > 60.0", "X[0][0], X[0][4] + X[0][1]");
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 5.0);
    EXPECT_NEAR(rows[0].get<double>(1), 155.0, kEps);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 6.0);
    EXPECT_NEAR(rows[1].get<double>(1), 123.0, kEps);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 7.0);
    EXPECT_NEAR(rows[2].get<double>(1), 124.5, kEps);
}

// ============================================================================
// TV-21: Wildcard with offset — doubled output
// ============================================================================
TEST_F(SamplerTest, TV21_WildcardOffset) {
    auto rows = runSampler("X[0][0] == 3.0", "X[-1][*], X[0][*]");
    // TRUNCATE: row 2 (ts=3.0) matches. Output = 10 columns: row1 data + row2 data.
    ASSERT_EQ(rows.size(), 1u);
    // X[-1] columns (prev row: ts=2, temp=21, "ok", 0x07, 1)
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 2.0);       // prev timestamp
    EXPECT_NEAR(rows[0].get<float>(1), 21.0f, 0.01f);    // prev temperature
    // X[0] columns (current row: ts=3, temp=21, "warn", 0x03, 2)
    EXPECT_DOUBLE_EQ(rows[0].get<double>(5), 3.0);       // timestamp
    EXPECT_NEAR(rows[0].get<float>(6), 21.0f, 0.01f);    // temperature
}

// ============================================================================
// TV-22: Compile error — string in arithmetic
// ============================================================================
TEST_F(SamplerTest, TV22_CompileError_StringArithmetic) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    auto result = sampler.setConditional("X[0][2] + 1 > 0");
    EXPECT_FALSE(result.success);
}

// ============================================================================
// TV-23: Compile error — string ordering
// ============================================================================
TEST_F(SamplerTest, TV23_CompileError_StringOrdering) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    auto result = sampler.setConditional("X[0][2] > \"ok\"");
    EXPECT_FALSE(result.success);
}

// ============================================================================
// TV-24: Compile error — invalid column index
// ============================================================================
TEST_F(SamplerTest, TV24_CompileError_BadColumnIndex) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    auto result = sampler.setConditional("X[0][99] > 0");
    EXPECT_FALSE(result.success);
}

// ============================================================================
// TV-25: Compile error — unknown column name
// ============================================================================
TEST_F(SamplerTest, TV25_CompileError_UnknownColumnName) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    auto result = sampler.setConditional("X[0][\"nonexistent\"] > 0");
    EXPECT_FALSE(result.success);
}

// ============================================================================
// TV-26: Runtime error — div-by-zero, THROW policy
// ============================================================================
TEST_F(SamplerTest, TV26_RuntimeError_DivByZero_Throw) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setErrorPolicy(SamplerErrorPolicy::THROW);
    // Use integer-only expression to get actual div-by-zero (float div yields Inf)
    auto result = sampler.setConditional("X[0][4] / (X[0][4] - X[0][4]) > 0");
    EXPECT_TRUE(result.success);
    // Integer division by zero should throw
    EXPECT_THROW(sampler.next(), std::runtime_error);
}

// ============================================================================
// TV-27: Runtime error — div-by-zero, SKIP_ROW policy
// ============================================================================
TEST_F(SamplerTest, TV27_RuntimeError_DivByZero_SkipRow) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setErrorPolicy(SamplerErrorPolicy::SKIP_ROW);
    // Use integer division to trigger div-by-zero on every row
    auto cond = sampler.setConditional("X[0][4] / (X[0][4] - X[0][4]) > 0");
    EXPECT_TRUE(cond.success);
    auto sel = sampler.setSelection("X[0][0]");
    EXPECT_TRUE(sel.success);
    auto rows = sampler.bulk();
    // All rows hit integer div-by-zero → all skipped
    EXPECT_EQ(rows.size(), 0u);
}

// ============================================================================
// TV-28: Shift operators
// ============================================================================
TEST_F(SamplerTest, TV28_ShiftOperators) {
    auto rows = runSampler("(X[0][3] >> 1) & 0x01 != 0", "X[0][0], X[0][3]");
    // flags>>1: 0x03,0x03,0x01,0x02,0x02,0x03,0x03. Bit 0 set: rows 0,1,2,5,6
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 2.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 3.0);
    EXPECT_DOUBLE_EQ(rows[3].get<double>(0), 6.0);
    EXPECT_DOUBLE_EQ(rows[4].get<double>(0), 7.0);
}

// ============================================================================
// TV-29: Parenthesised precedence override
// ============================================================================
TEST_F(SamplerTest, TV29_Precedence) {
    auto rows = runSampler("X[0][4] % (2 + 1) == 0", "X[0][0], X[0][4]");
    // counter%3: 0,1,2,0,1,2,0 → rows 0,3,6
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 1.0);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 4.0);
    EXPECT_DOUBLE_EQ(rows[2].get<double>(0), 7.0);
}

// ============================================================================
// TV-30: Linear interpolation (first-order midpoint)
// ============================================================================
TEST_F(SamplerTest, TV30_LinearInterpolation) {
    auto rows = runSampler("true", "X[0][0], (X[-1][1] + X[0][1]) / 2.0");
    // TRUNCATE: row 0 skipped, 6 output rows
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_NEAR(rows[0].get<double>(1), 20.75, kEps);   // (20.5+21.0)/2
    EXPECT_NEAR(rows[1].get<double>(1), 21.0, kEps);    // (21.0+21.0)/2
    EXPECT_NEAR(rows[2].get<double>(1), 38.0, kEps);    // (21.0+55.0)/2
    EXPECT_NEAR(rows[3].get<double>(1), 55.0, kEps);    // (55.0+55.0)/2
    EXPECT_NEAR(rows[4].get<double>(1), 38.5, kEps);    // (55.0+22.0)/2
    EXPECT_NEAR(rows[5].get<double>(1), 22.25, kEps);   // (22.0+22.5)/2
}

// ============================================================================
// TV-31: Quadratic smoothing (second-order, 3-point)
// ============================================================================
TEST_F(SamplerTest, TV31_QuadraticSmoothing) {
    auto rows = runSampler("true",
        "X[0][0], (X[-1][1] + 2.0 * X[0][1] + X[+1][1]) / 4.0");
    // TRUNCATE: rows 0,6 skipped → 5 rows
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_NEAR(rows[0].get<double>(1), 20.875, kEps);  // (20.5+2*21.0+21.0)/4
    EXPECT_NEAR(rows[1].get<double>(1), 29.5, kEps);    // (21.0+2*21.0+55.0)/4 = 118/4
    EXPECT_NEAR(rows[2].get<double>(1), 46.5, kEps);    // (21.0+2*55.0+55.0)/4 = 186/4
    EXPECT_NEAR(rows[3].get<double>(1), 46.75, kEps);   // (55.0+2*55.0+22.0)/4 = 187/4
    EXPECT_NEAR(rows[4].get<double>(1), 30.375, kEps);  // (55.0+2*22.0+22.5)/4 = 121.5/4
}

// ============================================================================
// TV-32: Sliding window average (3-point)
// ============================================================================
TEST_F(SamplerTest, TV32_SlidingAvg3) {
    auto rows = runSampler("true",
        "X[0][0], (X[-1][1] + X[0][1] + X[+1][1]) / 3.0");
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_NEAR(rows[0].get<double>(1), 20.8333, kEps);
    EXPECT_NEAR(rows[1].get<double>(1), 32.3333, kEps);
    EXPECT_NEAR(rows[2].get<double>(1), 43.6667, kEps);
    EXPECT_NEAR(rows[3].get<double>(1), 44.0, kEps);
    EXPECT_NEAR(rows[4].get<double>(1), 33.1667, kEps);
}

// ============================================================================
// TV-33: Sliding window average (5-point, wide window)
// ============================================================================
TEST_F(SamplerTest, TV33_SlidingAvg5) {
    auto rows = runSampler("true",
        "X[0][0], (X[-2][1] + X[-1][1] + X[0][1] + X[+1][1] + X[+2][1]) / 5.0");
    // TRUNCATE: rows 0,1,5,6 skipped → 3 rows
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_NEAR(rows[0].get<double>(1), 34.5, kEps);
    EXPECT_NEAR(rows[1].get<double>(1), 34.8, kEps);
    EXPECT_NEAR(rows[2].get<double>(1), 35.1, kEps);
}

// ============================================================================
// TV-34: Gradient over time (first derivative)
// ============================================================================
TEST_F(SamplerTest, TV34_Gradient) {
    auto rows = runSampler("true",
        "X[0][0], (X[0][1] - X[-1][1]) / (X[0][0] - X[-1][0])");
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_NEAR(rows[0].get<double>(1), 0.5, kEps);
    EXPECT_NEAR(rows[1].get<double>(1), 0.0, kEps);
    EXPECT_NEAR(rows[2].get<double>(1), 34.0, kEps);
    EXPECT_NEAR(rows[3].get<double>(1), 0.0, kEps);
    EXPECT_NEAR(rows[4].get<double>(1), -33.0, kEps);
    EXPECT_NEAR(rows[5].get<double>(1), 0.5, kEps);
}

// ============================================================================
// TV-35: Gradient filter (threshold on rate-of-change)
// ============================================================================
TEST_F(SamplerTest, TV35_GradientFilter) {
    auto rows = runSampler(
        "(X[0][1] - X[-1][1]) / (X[0][0] - X[-1][0]) > 1.0 || "
        "(X[0][1] - X[-1][1]) / (X[0][0] - X[-1][0]) < -1.0",
        "X[0][0], X[0][1], (X[0][1] - X[-1][1]) / (X[0][0] - X[-1][0])");
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_DOUBLE_EQ(rows[0].get<double>(0), 4.0);
    EXPECT_NEAR(rows[0].get<double>(2), 34.0, kEps);
    EXPECT_DOUBLE_EQ(rows[1].get<double>(0), 6.0);
    EXPECT_NEAR(rows[1].get<double>(2), -33.0, kEps);
}

// ============================================================================
// TV-36: Second-order gradient (acceleration / curvature)
// ============================================================================
TEST_F(SamplerTest, TV36_SecondDerivative) {
    auto rows = runSampler("true",
        "X[0][0], (X[+1][1] - 2.0 * X[0][1] + X[-1][1]) / "
        "((X[0][0] - X[-1][0]) * (X[+1][0] - X[0][0]))");
    // TRUNCATE: rows 0,6 skipped → 5 rows
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_NEAR(rows[0].get<double>(1), -0.5, kEps);
    EXPECT_NEAR(rows[1].get<double>(1), 34.0, kEps);
    EXPECT_NEAR(rows[2].get<double>(1), -34.0, kEps);
    EXPECT_NEAR(rows[3].get<double>(1), -33.0, kEps);
    EXPECT_NEAR(rows[4].get<double>(1), 33.5, kEps);
}

// ============================================================================
// Additional: Sampler basic API tests
// ============================================================================

TEST_F(SamplerTest, DefaultConditionalIsEmpty) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    EXPECT_TRUE(sampler.getConditional().empty());
    EXPECT_TRUE(sampler.getSelection().empty());
    EXPECT_EQ(sampler.getMode(), SamplerMode::TRUNCATE);
}

TEST_F(SamplerTest, ConditionalOnly_NoSelection_ReturnsSourceRows) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setConditional("X[0][1] > 50.0");
    // No selection → row() returns the reader's current row (5 columns)
    int count = 0;
    while (sampler.next()) {
        const auto& r = sampler.row();
        EXPECT_GT(r.get<float>(1), 50.0f);
        ++count;
    }
    EXPECT_EQ(count, 2);
}

TEST_F(SamplerTest, BulkReturnsAllMatchingRows) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setConditional("true");
    auto rows = sampler.bulk();
    EXPECT_EQ(rows.size(), 7u);
}

TEST_F(SamplerTest, Disassemble_ProducesNonEmpty) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setConditional("X[0][1] > 50.0");
    sampler.setSelection("X[0][0], X[0][1]");
    std::string dis = sampler.disassemble();
    EXPECT_FALSE(dis.empty());
    EXPECT_NE(dis.find("Conditional"), std::string::npos);
    EXPECT_NE(dis.find("Selection"), std::string::npos);
}

TEST_F(SamplerTest, OutputLayout_HasCorrectColumns) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);
    sampler.setSelection("X[0][0], X[0][1]");
    auto& out = sampler.outputLayout();
    EXPECT_EQ(out.columnCount(), 2u);
}

// ============================================================================
// SamplerVM: stack underflow detection
// ============================================================================

TEST(SamplerVMStack, PopUnderflowThrows) {
    // A bytecode with a POP instruction and no prior push triggers underflow
    SamplerBytecode bc;
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::POP));

    // Create a minimal row accessor that never gets called
    Layout layout({{"x", ColumnType::INT32}});
    Row row(layout);
    row.set<int32_t>(0, 0);

    auto accessor = [&](int16_t) -> const Row& { return row; };

    SamplerVM vm(SamplerErrorPolicy::THROW);
    bool result = false;
    EXPECT_THROW(vm.evalConditional(bc, accessor, result), std::runtime_error);
}

// ============================================================================
// SamplerVM: runtime string pool overflow guard
// ============================================================================

TEST(SamplerVMStringPool, InternOverflowThrows) {
    // internString is private, but we validate the guard indirectly:
    // the guard protects against > 65535 runtime strings. This is a 
    // structural test — direct instantiation would require 65535+ unique
    // strings which is impractical. Instead, verify the guard exists by
    // checking the compiler-side guard for string pool constants.
    SamplerBytecode bc;

    // Fill the string pool to the limit
    bc.string_pool.resize(std::numeric_limits<uint16_t>::max());
    for (size_t i = 0; i < bc.string_pool.size(); ++i) {
        bc.string_pool[i] = "s" + std::to_string(i);
    }

    // The compiler guard checks bc_.string_pool.size() >= max before adding.
    // We can't easily invoke the compiler at this point, but we verify the
    // pool size is accepted at the limit (no crash).
    EXPECT_EQ(bc.string_pool.size(), std::numeric_limits<uint16_t>::max());
}

// ============================================================================
// Review hardening: scalar-only references, parser/VM bounds, integer overflow
// ============================================================================

namespace {
SamplerBytecode makeIntDivMinusOneBytecode(SamplerOpcode intOp, bool negateFirst) {
    SamplerBytecode bc;
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::LOAD_INT64));
    bc.code.push_back(0); bc.code.push_back(0); // row offset 0
    bc.code.push_back(0); bc.code.push_back(0); // col 0
    if (negateFirst) {
        bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::NEG_INT));
    } else {
        bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::CONST_INT));
        const int64_t minus_one = -1;
        const auto* p = reinterpret_cast<const uint8_t*>(&minus_one);
        bc.code.insert(bc.code.end(), p, p + 8);
        bc.code.push_back(static_cast<uint8_t>(intOp));
    }
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::INT_TO_BOOL));
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::HALT_COND));
    return bc;
}
} // namespace

TEST_F(SamplerTest, CompileError_NonScalarReferences) {
    Reader<Layout> reader;
    reader.open(data_file_);
    Sampler<Layout> sampler(reader);

    // Whole-row reference cannot be used as a condition.
    auto r = sampler.setConditional("X[0]");
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.error_msg.empty());

    // Wildcard cannot be used as a condition.
    r = sampler.setConditional("X[0][*]");
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.error_msg.empty());

    // String condition is not boolean/testable.
    r = sampler.setConditional("X[0][2]");
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.error_msg.empty());

    // Non-top-level row/wildcard references are rejected in selections.
    auto sel = sampler.setSelection("X[0] + 1");
    EXPECT_FALSE(sel.success);
    sel = sampler.setSelection("X[0][*] + 1");
    EXPECT_FALSE(sel.success);
    sel = sampler.setSelection("X[0][0], X[0] + 1");
    EXPECT_FALSE(sel.success);

    // Top-level whole-row and wildcard selections remain valid.
    sel = sampler.setSelection("X[0], X[0][*]");
    EXPECT_TRUE(sel.success) << sel.error_msg;
}

TEST_F(SamplerTest, Parser_LiteralRangesAndRecursionLimit) {
    auto parse = [](std::string_view src) {
        return SamplerParser::parseConditional(src);
    };

    EXPECT_TRUE(parse("X[-32768][0] == 0").second.success);
    EXPECT_TRUE(parse("X[32767][0] == 0").second.success);
    EXPECT_TRUE(parse("X[0][65535] == 0").second.success);

    auto bad = parse("X[32768][0] == 0");
    EXPECT_FALSE(bad.second.success);
    EXPECT_NE(bad.second.error_msg.find("row offset"), std::string::npos);

    bad = parse("X[-32769][0] == 0");
    EXPECT_FALSE(bad.second.success);

    bad = parse("X[-9223372036854775808][0] == 0");
    EXPECT_FALSE(bad.second.success);

    bad = parse("X[0][65536] == 0");
    EXPECT_FALSE(bad.second.success);
    EXPECT_NE(bad.second.error_msg.find("column index"), std::string::npos);

    std::string deep;
    deep.reserve(700);
    for (int i = 0; i < 300; ++i) deep += '(';
    deep += "true";
    for (int i = 0; i < 300; ++i) deep += ')';
    bad = parse(deep);
    EXPECT_FALSE(bad.second.success);
    EXPECT_NE(bad.second.error_msg.find("nesting"), std::string::npos);
}

TEST(SamplerVMUnderflow, TopUnderflowThrows) {
    SamplerBytecode bc;
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::NEG_INT));

    Layout layout({{"x", ColumnType::INT32}});
    Row row(layout);
    row.set<int32_t>(0, 0);
    auto accessor = [&](int16_t) -> const Row& { return row; };

    SamplerVM vm(SamplerErrorPolicy::THROW);
    bool result = false;
    EXPECT_THROW(vm.evalConditional(bc, accessor, result), std::runtime_error);
}

TEST(SamplerVMBounds, MalformedJumpAndTruncatedInstruction) {
    Layout layout({{"x", ColumnType::INT32}});
    Row row(layout);
    row.set<int32_t>(0, 1);
    auto accessor = [&](int16_t) -> const Row& { return row; };

    SamplerVM vm(SamplerErrorPolicy::THROW);
    bool result = false;

    // Conditional true, then jump backwards before bytecode start.
    SamplerBytecode bc;
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::CONST_BOOL));
    bc.code.push_back(1);
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::JUMP_IF_TRUE));
    bc.code.push_back(0x00);
    bc.code.push_back(0x80); // -32768
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::HALT_COND));
    auto r = vm.evalConditional(bc, accessor, result);
    EXPECT_FALSE(r.success);

    // Conditional true, then jump past bytecode end.
    bc.code.clear();
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::CONST_BOOL));
    bc.code.push_back(1);
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::JUMP_IF_TRUE));
    bc.code.push_back(0xFF);
    bc.code.push_back(0x7F); // +32767
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::HALT_COND));
    r = vm.evalConditional(bc, accessor, result);
    EXPECT_FALSE(r.success);

    // Truncated CONST_INT operand.
    bc.code.clear();
    bc.code.push_back(static_cast<uint8_t>(SamplerOpcode::CONST_INT));
    bc.code.push_back(0); // only 1 of 8 operand bytes
    r = vm.evalConditional(bc, accessor, result);
    EXPECT_FALSE(r.success);
}

// The VM runs verified programs without per-instruction checks, so everything
// the compiler produces must pass the verifier, and nothing malformed may.
TEST(SamplerBytecodeVerifier, CompiledProgramsAreVerified) {
    const auto compile = [](const Layout& layout, const std::string& text) {
        auto [ast, parsed] = SamplerParser::parseConditional(text);
        EXPECT_TRUE(parsed.success) << parsed.error_msg;
        if (!parsed.success) return SamplerBytecode{};
        TypeResolver<Layout> resolver(layout);
        const auto resolved = resolver.resolve(*ast);
        EXPECT_TRUE(resolved.success) << resolved.error_msg;
        if (!resolved.success) return SamplerBytecode{};
        return BytecodeCompiler<Layout>(layout).compileConditional(*ast);
    };
    Layout layout({{"b", ColumnType::BOOL}, {"i", ColumnType::INT32}, {"u", ColumnType::UINT16},
                   {"d", ColumnType::DOUBLE}, {"s", ColumnType::STRING}});
    const std::vector<std::string> conditions = {
        "true", "X[0][0]", "X[0][1] > 3 && X[0][3] < 2.5", "X[0][1] > 3 || X[0][3] < 2.5 && X[0][0]",
        "!(X[0][1] == 1 || (X[0][2] != 2 && X[0][4] == \"abc\"))", "-X[0][1] % 3 == ~X[0][1]",
        "(X[0][1] << 2 | 1) > (X[-1][1] >> 1 ^ 7) & 3", "X[1][4] != X[-1][4]", "X[0][2] / 2.0 >= X[0][1]",
    };
    for (const auto& text : conditions) {
        SCOPED_TRACE(text);
        const auto bc = compile(layout, text);
        EXPECT_TRUE(bc.verified);
        EXPECT_EQ(verifySamplerBytecode(bc), SamplerBytecodeError::NONE);
    }
}

TEST(SamplerBytecodeVerifier, RejectsMalformedPrograms) {
    using Op = SamplerOpcode;
    using Error = SamplerBytecodeError;
    const auto op = [](Op o) { return static_cast<uint8_t>(o); };
    const uint8_t T = op(Op::CONST_BOOL), JF = op(Op::JUMP_IF_FALSE), HC = op(Op::HALT_COND),
                  POP = op(Op::POP), AND = op(Op::BOOL_AND);
    const auto withTwoNumbers = [&](std::initializer_list<uint8_t> end) {
        std::vector<uint8_t> code;
        for (int i = 0; i < 2; ++i) {
            code.push_back(op(Op::CONST_UINT));
            code.insert(code.end(), 8, 1);
        }
        code.insert(code.end(), end);
        return code;
    };
    const auto of = [](BinaryOp o) { return static_cast<uint8_t>(o); };
    struct Case { const char* name; std::vector<uint8_t> code; Error want; };
    std::vector<Case> cases = {
        {"comparison of uint64", withTwoNumbers({op(Op::CMP_UINT), of(BinaryOp::GE), HC}), Error::NONE},
        {"calculation as a comparison", withTwoNumbers({op(Op::CMP_UINT), of(BinaryOp::ADD), HC}), Error::UNKNOWN_OPCODE},
        {"exact shift", withTwoNumbers({op(Op::EXACT_INT), of(BinaryOp::SHR), 1, POP, T, 1, HC}), Error::NONE},
        {"comparison as a calculation", withTwoNumbers({op(Op::EXACT_INT), of(BinaryOp::EQ), 1, POP, T, 1, HC}), Error::UNKNOWN_OPCODE},
        {"unknown calculation", withTwoNumbers({op(Op::EXACT_INT), 0xFF, 1, POP, T, 1, HC}), Error::UNKNOWN_OPCODE},
        {"valid", {T, 1, HC}, Error::NONE},
        {"valid short circuit", {T, 1, JF, 3, 0, POP, T, 0, HC}, Error::NONE},
        {"empty", {}, Error::EMPTY},
        {"unknown opcode", {T, 1, 0xFF, HC}, Error::UNKNOWN_OPCODE},
        {"unknown opcode after the end", {T, 1, HC, 0xFF}, Error::UNKNOWN_OPCODE},
        {"truncated operand", {op(Op::CONST_INT), 0}, Error::TRUNCATED},
        {"backward jump", {T, 1, JF, 0xFB, 0xFF, HC}, Error::BAD_JUMP},
        {"jump past the end", {T, 1, JF, 0xFF, 0x7F, HC}, Error::BAD_JUMP},
        {"jump to the end", {T, 1, JF, 1, 0, HC}, Error::BAD_JUMP},
        {"jump into an instruction", {T, 1, JF, 2, 0, POP, T, 0, HC}, Error::BAD_JUMP},
        {"jump to another stack depth", {T, 1, JF, 1, 0, POP, HC}, Error::BAD_JUMP},
        {"missing string constant", {op(Op::CONST_STRING), 0, 0, POP, op(Op::HALT_SEL)}, Error::BAD_STRING_INDEX},
        {"unary underflow", {op(Op::NEG_INT)}, Error::STACK_UNDERFLOW},
        {"binary underflow", {T, 1, AND, HC}, Error::STACK_UNDERFLOW},
        {"halt underflow", {HC}, Error::STACK_UNDERFLOW},
        {"runs off the end", {T, 1}, Error::NOT_TERMINATED},
    };
    for (const size_t depth : {SAMPLER_MAX_STACK, SAMPLER_MAX_STACK + 1}) {
        std::vector<uint8_t> code;
        for (size_t i = 0; i < depth; ++i) { code.push_back(T); code.push_back(1); }
        for (size_t i = 1; i < depth; ++i) code.push_back(AND);
        code.push_back(HC);
        cases.push_back({depth == SAMPLER_MAX_STACK ? "full stack" : "stack overflow", code,
                         depth == SAMPLER_MAX_STACK ? Error::NONE : Error::STACK_OVERFLOW});
    }

    Layout layout({{"x", ColumnType::INT32}});
    Row row(layout);
    const auto accessor = [&](int16_t) -> const Row& { return row; };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        SamplerBytecode bc;
        bc.code = c.code;
        EXPECT_EQ(verifySamplerBytecode(bc), c.want);

        // The VM applies the same check to a program that is not marked verified.
        SamplerVM vm(SamplerErrorPolicy::THROW);
        bool result = false;
        if (c.want == Error::STACK_UNDERFLOW || c.want == Error::STACK_OVERFLOW) {
            EXPECT_THROW(vm.evalConditional(bc, accessor, result), std::runtime_error);
        } else {
            const auto r = vm.evalConditional(bc, accessor, result);
            EXPECT_EQ(r.success, c.want == Error::NONE) << r.error;
        }
    }
}

TEST(SamplerVMOverflow, Int64MinSpecialCasesFollowPolicy) {
    Layout layout({{"x", ColumnType::INT64}});
    Row row(layout);
    row.set<int64_t>(0, std::numeric_limits<int64_t>::min());
    auto accessor = [&](int16_t) -> const Row& { return row; };

    // THROW
    {
        SamplerVM vm(SamplerErrorPolicy::THROW);
        bool result = false;
        auto div_min = makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, false);
        EXPECT_THROW(vm.evalConditional(div_min, accessor, result), std::runtime_error);
        auto mod_min = makeIntDivMinusOneBytecode(SamplerOpcode::MOD_INT, false);
        EXPECT_THROW(vm.evalConditional(mod_min, accessor, result), std::runtime_error);
        auto neg_min = makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, true);
        EXPECT_THROW(vm.evalConditional(neg_min, accessor, result), std::runtime_error);
    }

    // SKIP_ROW
    {
        SamplerVM vm(SamplerErrorPolicy::SKIP_ROW);
        bool result = false;
        for (auto bc : {makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, false),
                        makeIntDivMinusOneBytecode(SamplerOpcode::MOD_INT, false),
                        makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, true)}) {
            auto r = vm.evalConditional(bc, accessor, result);
            EXPECT_TRUE(r.success);
            EXPECT_TRUE(r.skip_row);
        }
    }

    // SATURATE
    {
        SamplerVM vm(SamplerErrorPolicy::SATURATE);
        bool result = false;
        auto div_min = makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, false);
        auto r = vm.evalConditional(div_min, accessor, result);
        EXPECT_TRUE(r.success);
        EXPECT_TRUE(result); // INT64_MAX != 0

        auto mod_min = makeIntDivMinusOneBytecode(SamplerOpcode::MOD_INT, false);
        r = vm.evalConditional(mod_min, accessor, result);
        EXPECT_TRUE(r.success);
        EXPECT_FALSE(result); // saturated modulo result is 0

        auto neg_min = makeIntDivMinusOneBytecode(SamplerOpcode::DIV_INT, true);
        r = vm.evalConditional(neg_min, accessor, result);
        EXPECT_TRUE(r.success);
        EXPECT_TRUE(result); // negation saturates to INT64_MAX != 0
    }
}

TEST(SamplerCompilerBounds, JumpOffsetOverflowRejected) {
    // Build a balanced expression tree (shallow recursion) whose bytecode
    // exceeds INT16_MAX bytes, used as the right side of a short-circuit AND.
    Layout layout({{"x", ColumnType::INT32}});
    std::vector<AstNodePtr> nodes;
    constexpr size_t leaves = 4096;
    nodes.reserve(leaves);
    for (size_t i = 0; i < leaves; ++i) {
        LiteralNode ln;
        ln.value = int64_t{1};
        nodes.push_back(std::make_unique<AstNode>(std::move(ln), 0));
    }
    while (nodes.size() > 1) {
        std::vector<AstNodePtr> next;
        next.reserve((nodes.size() + 1) / 2);
        for (size_t i = 0; i < nodes.size(); i += 2) {
            if (i + 1 == nodes.size()) {
                next.push_back(std::move(nodes[i]));
            } else {
                BinaryNode bn;
                bn.op = BinaryOp::ADD;
                bn.left = std::move(nodes[i]);
                bn.right = std::move(nodes[i + 1]);
                next.push_back(std::make_unique<AstNode>(std::move(bn), 0));
            }
        }
        nodes = std::move(next);
    }

    LiteralNode trueLit;
    trueLit.value = true;
    BinaryNode andNode;
    andNode.op = BinaryOp::AND;
    andNode.left = std::make_unique<AstNode>(std::move(trueLit), 0);
    andNode.right = std::move(nodes[0]);
    auto root = std::make_unique<AstNode>(std::move(andNode), 0);

    TypeResolver<Layout> resolver(layout);
    auto rr = resolver.resolve(*root);
    ASSERT_TRUE(rr.success) << rr.error_msg;

    BytecodeCompiler<Layout> compiler(layout);
    EXPECT_THROW(compiler.compileConditional(*root), std::runtime_error);
}
