/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file alignment_test.cpp
 * @brief The alignment of rows for bcsvCompare --diff and bcsvMerge, against the longest common subsequence.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

#include "alignment.h"   // src/tools

using bcsv_cli::Alignment;
using bcsv_cli::AlignmentStep;

namespace {

using List = std::vector<uint64_t>;

class AlignmentTest : public ::testing::Test {
protected:
    size_t random(size_t below) { return std::uniform_int_distribution<size_t>(0, below - 1)(engine_); }
    List randomList(size_t count, size_t values) {
        List list(count);
        for (uint64_t& value : list) value = random(values);
        return list;
    }
    /// Checks that the steps lead from one list to the other, and returns the number of rows that they remove and add.
    static size_t check(const List& a, const List& b, const std::vector<AlignmentStep>& steps) {
        size_t at_a = 0, at_b = 0, changed = 0;
        for (size_t i = 0; i < steps.size(); ++i) {
            EXPECT_TRUE(i == 0 || steps[i].removed + steps[i].added > 0) << "an empty step";
            EXPECT_TRUE(i + 1 == steps.size() || steps[i].equal > 0) << "two steps that are one";
            at_a += steps[i].removed;
            at_b += steps[i].added;
            changed += steps[i].removed + steps[i].added;
            for (size_t n = 0; n < steps[i].equal; ++n, ++at_a, ++at_b)
                if (at_a >= a.size() || at_b >= b.size() || a[at_a] != b[at_b]) {
                    ADD_FAILURE() << "row " << at_a << " is not equal to row " << at_b;
                    return changed;
                }
        }
        EXPECT_EQ(at_a, a.size());
        EXPECT_EQ(at_b, b.size());
        return changed;
    }
    /// The smallest number of rows to remove and to add.
    static size_t least(const List& a, const List& b) {
        std::vector<size_t> row(b.size() + 1);
        for (size_t i = a.size(); i-- > 0;)
            for (size_t j = b.size(), diagonal = row[b.size()]; j-- > 0;) {
                const size_t below = row[j];
                row[j] = a[i] == b[j] ? diagonal + 1 : std::max(below, row[j + 1]);
                diagonal = below;
            }
        return a.size() + b.size() - 2 * row[0];
    }
    std::mt19937 engine_{4711};
};

TEST_F(AlignmentTest, LeadsFromOneListToTheOther) {
    size_t more = 0, all = 0;
    for (int round = 0; round < 4000; ++round) {
        const size_t values = std::vector<size_t>{1, 2, 4, 30, 1000000}[random(5)];
        const List a = randomList(random(80), values);
        List b = a;
        for (size_t edits = random(8); edits > 0; --edits) {
            const auto at = b.begin() + static_cast<std::ptrdiff_t>(random(b.size() + 1)), end = b.begin() + static_cast<std::ptrdiff_t>(std::min(b.size(), static_cast<size_t>(at - b.begin()) + random(6)));
            const List some = randomList(random(6), values);
            b.insert(b.erase(at, end), some.begin(), some.end());
        }
        for (const bool complete : {true, false}) {
            const size_t changed = check(a, b, Alignment(a, b, complete).steps()), minimum = least(a, b);
            ASSERT_FALSE(HasFailure()) << "round " << round;
            ASSERT_GE(changed, minimum);
            if (values >= 1000000) {
                ASSERT_EQ(changed, minimum) << "round " << round;   // unique rows: always the shortest way
            }
            more += changed - minimum;
            all += minimum;
        }
    }
    EXPECT_LT(more * 20, all);   // anchors can cost a few steps, at most 5 % on the whole
}

TEST_F(AlignmentTest, AnInsertedBlockStaysTogether) {
    for (const size_t values : {size_t{3}, size_t{20}, size_t{1000000}}) {
        for (const size_t count : {size_t{1}, size_t{40}, size_t{300}, size_t{3000}}) {
            const List a = randomList(5000, values), block = randomList(count, values);
            List b = a;
            b.insert(b.begin() + 1000, block.begin(), block.end());
            b[b.size() - 500] = 77;
            for (const bool exchanged : {false, true}) {
                const List &from = exchanged ? b : a, &to = exchanged ? a : b;
                const Alignment alignment(from, to, true);
                EXPECT_EQ(check(from, to, alignment.steps()), count + 2);
                EXPECT_EQ(alignment.steps().size(), 3u) << values << " different rows, " << count << " inserted";
                EXPECT_TRUE(alignment.isCertain());
            }
        }
    }
}

TEST_F(AlignmentTest, ManySmallChangesStaySmall) {
    for (const size_t values : {size_t{5}, size_t{1000000}}) {
        const List a = randomList(20000, values);
        List b = a;
        for (size_t i = 0; i < b.size(); i += 10) b[i] = 1000000 + i;
        const Alignment alignment(a, b, false);
        const size_t allowed = values == 5 ? 10 : 0;   // for anchors that are chance
        EXPECT_LE(check(a, b, alignment.steps()), 4000 + 2 * allowed);
        EXPECT_LE(alignment.steps().size(), 2000 + allowed);
        EXPECT_TRUE(alignment.isCertain());
    }
}

TEST_F(AlignmentTest, RowsWithANumberGetTheShortestWayAlsoIfBlocksMoved) {
    for (int round = 0; round < 40; ++round) {
        List a(600);
        for (size_t i = 0; i < a.size(); ++i) a[i] = i;
        List b = a;
        for (size_t moves = 1 + random(4); moves > 0; --moves) {
            const auto at = b.begin() + static_cast<std::ptrdiff_t>(random(300)), end = at + static_cast<std::ptrdiff_t>(1 + random(300));
            const List block(at, end);
            b.erase(at, end);
            b.insert(b.begin() + static_cast<std::ptrdiff_t>(random(b.size() + 1)), block.begin(), block.end());
        }
        EXPECT_EQ(check(a, b, Alignment(a, b, true).steps()), least(a, b)) << round;
    }
}

TEST_F(AlignmentTest, ChanceDoesNotMislead) {
    for (const size_t values : {2, 3, 5, 20}) {
        for (const size_t every : {3, 7, 20}) {   // too many changes for anchors: what both lists have once is chance then
            size_t changed = 0, real = 0;
            for (int round = 0; round < 10; ++round) {
                const List a = randomList(1000, values);
                List b = a;
                for (size_t i = every - 1; i < b.size(); i += every, real += 2) b[i] = (b[i] + 1 + random(values - 1)) % values;
                changed += check(a, b, Alignment(a, b, false).steps());
            }
            EXPECT_LE(4 * changed, 5 * real) << values << " values, every " << every << "th changed";
        }
    }
}

TEST_F(AlignmentTest, ChanceIsNotCertain) {
    for (const size_t values : {size_t{2}, size_t{30}, size_t{100}, size_t{1000}}) {
        for (int round = 0; round < 10; ++round) {
            const List a = randomList(1000, values), b = randomList(1000, values);
            const Alignment alignment(a, b, false);
            check(a, b, alignment.steps());
            EXPECT_FALSE(alignment.isCertain()) << values;
        }
    }
}

TEST_F(AlignmentTest, ARowThatBecomesLikeItsNeighbourIsChangedInItsPlace) {
    const auto steps = Alignment({1, 2, 3, 3, 3, 4}, {1, 3, 3, 3, 3, 4}, true).steps();
    ASSERT_EQ(steps.size(), 2u);
    EXPECT_EQ(steps[0].equal, 1u);
    EXPECT_EQ(steps[1].removed, 1u);
    EXPECT_EQ(steps[1].added, 1u);
    EXPECT_EQ(steps[1].equal, 4u);
}

}  // namespace
