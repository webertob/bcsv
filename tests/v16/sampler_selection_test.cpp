/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file sampler_selection_test.cpp  Expressions set on a Sampler that has already delivered rows. */

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.h>
#include <bcsv/sampler/sampler.hpp>

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "../test_temp_utils.h"

namespace {

using namespace bcsv;

constexpr int64_t kRows = 8;

/// Rows [i, i * 10] for i = 1..kRows.
class SamplerReconfigureTest : public ::testing::Test {
protected:
    void SetUp() override {
        const std::string path = (dir_.path() / "rows.bcsv").string();
        Layout layout;
        layout.addColumn({"a", ColumnType::INT64});
        layout.addColumn({"b", ColumnType::INT64});
        WriterFlat<Layout> writer(layout);
        ASSERT_TRUE(writer.open(path, true));
        for (int64_t i = 1; i <= kRows; ++i) {
            writer.row().set(0, i);
            writer.row().set(1, i * 10);
            writer.writeRow();
        }
        writer.close();
        ASSERT_TRUE(reader_.open(path));
    }

    static std::vector<int64_t> values(const Row& row) {
        std::vector<int64_t> out;
        for (size_t c = 0; c < row.layout().columnCount(); ++c) out.push_back(row.get<int64_t>(c));
        return out;
    }

    using Values = std::vector<int64_t>;

    bcsv_test::ScopedTempDir dir_{"sampler_reconfigure"};
    Reader<Layout> reader_;
};

TEST_F(SamplerReconfigureTest, NewSelectionReplacesTheOutputRow) {
    Sampler<Layout> sampler(reader_);
    // Each step: a selection and the row it gives for source row i.
    const std::vector<std::pair<const char*, Values (*)(int64_t)>> steps = {
        {"X[0][1], X[0][0]", [](int64_t i) { return Values{i * 10, i}; }},
        {"X[0][*]",          [](int64_t i) { return Values{i, i * 10}; }},   // copies the source row
        {"X[0][1]",          [](int64_t i) { return Values{i * 10}; }},      // fewer columns
        {"X[0][0], X[0][1]", [](int64_t i) { return Values{i, i * 10}; }},   // more columns
        {"X[0][0], X[-1][0]", [](int64_t i) { return Values{i, i - 1}; }},   // with a window
        {"X[0][*]",          [](int64_t i) { return Values{i, i * 10}; }},
    };
    int64_t i = 0;
    for (const auto& [selection, expected] : steps) {
        SCOPED_TRACE(selection);
        ASSERT_TRUE(sampler.setSelection(selection).success);
        // A window starts at the reader's position and has to fill first.
        i += std::string(selection).find("-1") != std::string::npos ? 2 : 1;
        ASSERT_TRUE(sampler.next());
        EXPECT_EQ(values(sampler.row()), expected(i));
        EXPECT_EQ(sampler.sourceRowPos(), static_cast<size_t>(i));
    }
}

TEST_F(SamplerReconfigureTest, NoCurrentRowUntilNext) {
    Sampler<Layout> sampler(reader_);
    ASSERT_TRUE(sampler.next());
    ASSERT_TRUE(sampler.setSelection("X[0][1]").success);
    EXPECT_EQ(sampler.sourceRowPos(), 0u);

    ASSERT_TRUE(sampler.next());
    const Row* held = &sampler.row();
    ASSERT_TRUE(sampler.setSelection("X[0][1], X[0][0]").success);
    EXPECT_EQ(sampler.sourceRowPos(), 0u);
    EXPECT_EQ(values(sampler.row()), (Values{0, 0}));
    // The C API hands out this address: the row is reused, not replaced.
    EXPECT_EQ(&sampler.row(), held);

    ASSERT_TRUE(sampler.next());
    ASSERT_TRUE(sampler.setConditional("true").success);
    EXPECT_EQ(sampler.sourceRowPos(), 0u);
}

TEST_F(SamplerReconfigureTest, ConditionalRemovesTheWindowOfACopyingSelection) {
    Sampler<Layout> sampler(reader_);
    ASSERT_TRUE(sampler.setSelection("X[0][*]").success);
    ASSERT_TRUE(sampler.setConditional("X[0][0] != X[-1][0]").success);
    ASSERT_TRUE(sampler.next());
    EXPECT_EQ(values(sampler.row()), (Values{2, 20}));

    ASSERT_TRUE(sampler.setConditional("true").success);
    ASSERT_TRUE(sampler.next());
    EXPECT_EQ(values(sampler.row()), (Values{3, 30}));
}

TEST_F(SamplerReconfigureTest, FailedSelectionLeavesNoSelection) {
    Sampler<Layout> sampler(reader_);
    ASSERT_TRUE(sampler.setSelection("X[0][1]").success);
    ASSERT_TRUE(sampler.next());

    ASSERT_FALSE(sampler.setSelection("X[0][7]").success);
    EXPECT_EQ(sampler.outputLayout().columnCount(), 0u);
    ASSERT_TRUE(sampler.next());
    EXPECT_EQ(values(sampler.row()), (Values{2, 20}));
}

TEST_F(SamplerReconfigureTest, FailedExpressionDropsItsWindow) {
    for (const bool conditional : {true, false}) {
        SCOPED_TRACE(conditional ? "conditional" : "selection");
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open((dir_.path() / "rows.bcsv").string()));
        Sampler<Layout> sampler(reader);
        auto set = [&](const char* expr) {
            return conditional ? sampler.setConditional(expr) : sampler.setSelection(expr);
        };
        ASSERT_TRUE(set("X[1][0]").success);        // look-ahead of one row
        ASSERT_TRUE(sampler.next());
        ASSERT_FALSE(set("nope").success);

        size_t last = 0;
        while (sampler.next()) last = sampler.sourceRowPos();
        EXPECT_EQ(last, static_cast<size_t>(kRows));  // a kept window would hold the last row back
    }
}

} // namespace
