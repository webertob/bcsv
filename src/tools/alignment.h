/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file alignment.h  How to get from one list of rows to another one, for RowDiff. Rows are numbers here: their hashes. */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bcsv_cli {

/// `removed` rows of the first list are replaced by `added` ones of the second list. Then `equal` rows follow in both.
struct AlignmentStep {
    size_t removed = 0, added = 0, equal = 0;
};

/**
 * Which rows two lists have in common, in the same order.
 *
 * Anchors are rows, or sequences of up to 64 rows, that each list has once, as in a patience diff: as many of them as have the
 * same order in both lists. With them the work does not depend on how many rows differ, and it does not matter that single rows
 * repeat, such as states. Between them the shortest way from one list to the other is searched (Myers 1986, as in git).
 */
class Alignment {
public:
    /// @param complete  nothing follows the lists: then equal rows at their ends belong together, too
    Alignment(const std::vector<uint64_t>& first, const std::vector<uint64_t>& second, bool complete) : first_(first), second_(second) {
        size_t begin = 0, end_a = first.size(), end_b = second.size();
        while (begin < end_a && begin < end_b && first[begin] == second[begin]) matches_.emplace_back(begin, begin), ++begin;
        while (complete && begin < end_a && begin < end_b && first[end_a - 1] == second[end_b - 1]) --end_a, --end_b;
        matchBetween(begin, end_a, end_b);
        for (; complete && end_a < first.size(); ++end_a, ++end_b) matches_.emplace_back(end_a, end_b);
        makeSteps();
        joinSteps();
    }

    /// The way through both lists. The first step can have only equal rows.
    const std::vector<AlignmentStep>& steps() const { return steps_; }
    /// Whether there are so many anchors that they are no chance: then the way is right, whatever follows the lists.
    bool isCertain() const { return certain_; }

private:
    using Pairs = std::vector<std::pair<size_t, size_t>>;

    void matchBetween(size_t begin, size_t end_a, size_t end_b) {
        const auto part = [begin](const std::vector<uint64_t>& rows, size_t end) {
            return std::vector<uint64_t>(rows.begin() + static_cast<std::ptrdiff_t>(begin), rows.begin() + static_cast<std::ptrdiff_t>(end));
        };
        std::vector<uint64_t> a = part(first_, end_a), b = part(second_, end_b);   // of each row and the run - 1 rows behind it
        Pairs anchors;
        size_t length = 1;
        size_t common = 1;   // how many sequences of `run` rows both lists have. If none, there are no longer ones
        for (size_t run = 1; run <= 64 && !certain_ && common > 0; run *= 2) {
            if (run > 1) {
                doubleRuns(a, run / 2);
                doubleRuns(b, run / 2);
            }
            const Pairs unique = uniqueInBoth(a, b, run == 1, common), ordered = longestIncreasing(unique);
            const bool keys = run == 1 && 2 * unique.size() >= common;   // rows that have a time or a number are no chance
            const bool chance = ordered.size() * ordered.size() <= 16 * unique.size();   // of n in random order about 2 * sqrt(n) increase
            if ((!keys && (chance || 4 * ordered.size() < 3 * unique.size())) || ordered.size() <= anchors.size()) continue;
            anchors = ordered;
            length = run;
            certain_ = anchors.size() >= 32;
        }
        size_t next_a = begin, next_b = begin;
        for (auto [at_a, at_b] : anchors) {
            at_a += begin;
            at_b += begin;
            const size_t known = std::max(next_a - std::min(next_a, at_a), next_b - std::min(next_b, at_b));   // rows of the anchor before
            if (known >= length) continue;
            matchGap(begin, next_a, at_a + known, next_b, at_b + known);
            for (size_t i = known; i < length; ++i) matches_.emplace_back(at_a + i, at_b + i);
            next_a = at_a + length;
            next_b = at_b + length;
        }
        matchGap(begin, next_a, end_a, next_b, end_b);
    }

    /// Makes hashes of 2 * run rows from those of `run` rows.
    static void doubleRuns(std::vector<uint64_t>& hashes, size_t run) {
        const auto mix = [](uint64_t x) {   // the last steps of SplitMix64
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9u;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBu;
            return x ^ (x >> 31);
        };
        const size_t count = hashes.size() > run ? hashes.size() - run : 0;
        for (size_t i = 0; i < count; ++i) hashes[i] = mix(hashes[i]) * 0x9E3779B97F4A7C15u + mix(hashes[i + run] + 1);
        hashes.resize(count);
    }

    /// Where the hashes are that both lists have once, in the order of the first list.
    /// @param rows    they are those of single rows: notes which of these both lists have
    /// @param common  set to how many of `a` are also in `b`
    Pairs uniqueInBoth(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b, bool rows, size_t& common) {
        struct Count { size_t in_a = 0, in_b = 0, at_b = 0; };
        std::unordered_map<uint64_t, Count> counts;
        counts.reserve(a.size() + b.size());
        for (const uint64_t hash : a) ++counts[hash].in_a;
        for (size_t i = 0; i < b.size(); ++i) {
            Count& count = counts[b[i]];
            ++count.in_b;
            count.at_b = i;
        }
        Pairs unique;
        common = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            const Count& count = counts[a[i]];
            common += count.in_b > 0;
            if (count.in_a == 1 && count.in_b == 1) unique.emplace_back(i, count.at_b);
        }
        if (rows) {
            for (const uint64_t hash : a) common_a_.push_back(counts[hash].in_b > 0);
            for (const uint64_t hash : b) common_b_.push_back(counts[hash].in_a > 0);
        }
        return unique;
    }

    /// The matches between two anchors: of the rows that both lists have at all.
    void matchGap(size_t begin, size_t from_a, size_t to_a, size_t from_b, size_t to_b) {
        if (from_a == to_a || from_b == to_b) return;
        a_.clear();
        b_.clear();
        for (size_t i = from_a; i < to_a; ++i) if (common_a_[i - begin]) a_.push_back(i);
        for (size_t i = from_b; i < to_b; ++i) if (common_b_[i - begin]) b_.push_back(i);
        shortestWay();
    }

    /// The most pairs, which are sorted by their first numbers, whose second numbers increase, too.
    static Pairs longestIncreasing(const Pairs& pairs) {
        constexpr size_t NONE = SIZE_MAX;
        std::vector<size_t> ends, before(pairs.size(), NONE);   // ends[n]: the pair with the smallest number that ends n + 1 increasing ones
        for (size_t i = 0; i < pairs.size(); ++i) {
            const auto at = std::lower_bound(ends.begin(), ends.end(), pairs[i].second, [&pairs](size_t end, size_t number) { return pairs[end].second < number; });
            if (at != ends.begin()) before[i] = *(at - 1);
            if (at == ends.end()) ends.push_back(i);
            else                  *at = i;
        }
        Pairs longest;
        for (size_t i = ends.empty() ? NONE : ends.back(); i != NONE; i = before[i]) longest.push_back(pairs[i]);
        std::reverse(longest.begin(), longest.end());
        return longest;
    }

    bool same(size_t a, size_t b) const { return first_[a_[a]] == second_[b_[b]]; }
    void match(size_t a, size_t b) { matches_.emplace_back(a_[a], b_[b]); }

    /// The matches between a_ and b_. Equal rows at both ends of a part are taken first: rows that were inserted stay together.
    void shortestWay() {
        struct Part { size_t a0, a1, b0, b1; bool equal; };
        std::vector<Part> parts{{0, a_.size(), 0, b_.size(), false}};   // the next one is the last. Recursion could need too much stack
        while (!parts.empty()) {
            auto [a0, a1, b0, b1, equal] = parts.back();
            parts.pop_back();
            while (a0 < a1 && b0 < b1 && (equal || same(a0, b0))) match(a0++, b0++);
            size_t tail = 0;
            while (a0 < a1 && b0 < b1 && same(a1 - 1, b1 - 1)) --a1, --b1, ++tail;
            if (tail > 0) parts.push_back({a1, a1 + tail, b1, b1 + tail, true});
            if (a0 == a1 || b0 == b1) continue;
            const auto [a, b] = middle(a0, a1, b0, b1);
            if (a + b == a0 + b0 || a + b == a1 + b1) continue;
            parts.push_back({a, a1, b, b1, false});
            parts.push_back({a0, a, b0, b, false});
        }
    }

    /// A point near the middle of the shortest way: where the search from the start meets that from the end. If that takes more
    /// than MAX_STEPS steps it is the farthest point of the search that got farther.
    std::pair<size_t, size_t> middle(size_t a0, size_t a1, size_t b0, size_t b1) {
        using Index = std::ptrdiff_t;
        constexpr Index MAX_STEPS = 256;
        const Index n = static_cast<Index>(a1 - a0), m = static_cast<Index>(b1 - b0), difference = n - m;
        // For each diagonal k = x - y how far x gets, forwards from (0, 0) and backwards from (n, m)
        const Index width = std::min(n + m, MAX_STEPS) + 2, NOWHERE = -2 * (n + m + 2);
        std::vector<Index> forward(static_cast<size_t>(2 * width + 1), NOWHERE), backward(forward.size(), -NOWHERE);
        const auto at = [width](std::vector<Index>& reach, Index k) -> Index& { return reach[static_cast<size_t>(k + width)]; };
        const auto equal = [&](Index x, Index y) { return same(a0 + static_cast<size_t>(x), b0 + static_cast<size_t>(y)); };
        const auto point = [&](Index x, Index k) { return std::pair(a0 + static_cast<size_t>(x), b0 + static_cast<size_t>(x - k)); };
        at(forward, 1) = 0;
        at(backward, -1) = n;                                    // its diagonals count from that of (n, m)
        for (Index steps = 0;; ++steps) {
            std::pair<Index, Index> farthest{-1, 0}, nearest{n + m + 1, 0};   // x + y, k
            for (Index k = -steps; k <= steps; k += 2) {
                Index x = k == -steps || (k != steps && at(forward, k - 1) < at(forward, k + 1)) ? at(forward, k + 1) : at(forward, k - 1) + 1;
                if (x < 0 || x > n || x - k < 0 || x - k > m) {
                    at(forward, k) = NOWHERE;
                    continue;
                }
                while (x < n && x - k < m && equal(x, x - k)) ++x;
                at(forward, k) = x;
                farthest = std::max(farthest, {2 * x - k, k});
                const Index other = k - difference;
                if (difference % 2 != 0 && std::abs(other) < steps && at(backward, other) <= x) return point(x, k);
            }
            for (Index other = -steps; other <= steps; other += 2) {
                const Index k = other + difference;
                Index x = other == steps || (other != -steps && at(backward, other - 1) < at(backward, other + 1)) ? at(backward, other - 1) : at(backward, other + 1) - 1;
                if (x < 0 || x > n || x - k < 0 || x - k > m) {
                    at(backward, other) = -NOWHERE;
                    continue;
                }
                while (x > 0 && x - k > 0 && equal(x - 1, x - k - 1)) --x;
                at(backward, other) = x;
                nearest = std::min(nearest, {2 * x - k, k});
                if (difference % 2 == 0 && std::abs(k) <= steps && at(forward, k) >= x) return point(x, k);
            }
            if (steps < MAX_STEPS && steps <= n + m) continue;
            const auto [sum, k] = farthest.first >= n + m - nearest.first ? farthest : nearest;
            return point((sum + k) / 2, k);
        }
    }

    void makeSteps() {
        size_t a = 0, b = 0;
        const auto stepTo = [&](size_t next_a, size_t next_b) {
            if (next_a > a || next_b > b) steps_.push_back({next_a - a, next_b - b, 0});
        };
        for (const auto& [match_a, match_b] : matches_) {
            stepTo(match_a, match_b);
            if (steps_.empty()) steps_.push_back({});
            ++steps_.back().equal;
            a = match_a + 1;
            b = match_b + 1;
        }
        stepTo(first_.size(), second_.size());
    }

    /// Where rows are alike it is not clear which of them was added or removed. If it can as well be one right behind the change
    /// before, both are one change, as in git: a row that got the value of its neighbour was changed there, and nowhere else.
    void joinSteps() {
        std::vector<AlignmentStep> joined;
        size_t end_a = 0, end_b = 0;   // of the last step in `joined`, with its equal rows
        for (const AlignmentStep& step : steps_) {
            const std::vector<uint64_t>& rows = step.added > 0 ? second_ : first_;
            const size_t at = step.added > 0 ? end_b : end_a, count = step.added + step.removed;
            bool movable = !joined.empty() && joined.back().removed + joined.back().added > 0 && (step.added == 0 || step.removed == 0);
            for (size_t i = 1; movable && i <= joined.back().equal; ++i) movable = rows[at - i] == rows[at + count - i];
            if (movable) joined.back() = {joined.back().removed + step.removed, joined.back().added + step.added, joined.back().equal + step.equal};
            else         joined.push_back(step);
            end_a += step.removed + step.equal;
            end_b += step.added + step.equal;
        }
        steps_ = std::move(joined);
    }

    const std::vector<uint64_t>& first_;
    const std::vector<uint64_t>& second_;
    std::vector<bool>            common_a_, common_b_;   ///< whether the other list has such a row, too
    std::vector<size_t>          a_, b_;                 ///< where such rows are between two anchors
    Pairs                        matches_;
    std::vector<AlignmentStep>   steps_;
    bool                         certain_ = false;
};

} // namespace bcsv_cli
