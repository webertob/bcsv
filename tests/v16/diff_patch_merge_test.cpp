/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file diff_patch_merge_test.cpp
 * @brief The engines of bcsvCompare --diff, bcsvPatch and bcsvMerge, with random files.
 */

#include <bcsv/bcsv.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "file_diff.h"    // src/tools
#include "file_merge.h"
#include "file_patch.h"
#include "test_temp_utils.h"

using namespace bcsv;
using namespace bcsv_cli;

namespace {

using Rows = std::vector<std::pair<double, std::string>>;

struct Content {
    Rows     rows;
    Metadata header, footer;
};

class DiffPatchMerge : public ::testing::Test {
protected:
    std::string path(const std::string& name) { return (dir_.path() / name).string(); }

    /// @param packet  rows per packet
    std::string write(const std::string& name, const Content& content, size_t packet = 1000, const char* row_codec = "delta") {
        const Layout layout({{"v", ColumnType::DOUBLE}, {"s", ColumnType::STRING}});
        visitWriter(layout, rowCodecId(row_codec), [&](auto& writer) {
            writer.setCreationTime(0);
            writer.setMetadata(content.header);
            writer.setFooterMetadata(content.footer);
            if (!writer.open(path(name), true)) throw std::runtime_error(writer.getErrorMsg());
            for (size_t i = 0; i < content.rows.size(); ++i) {
                writer.row().set(0, content.rows[i].first);
                writer.row().set(1, content.rows[i].second);
                writer.writeRow();
                if (i % packet == packet - 1) writer.flush();
            }
            writer.close();
        });
        return path(name);
    }
    Content read(const std::string& file) {
        Reader<Layout> reader;
        EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
        Content content{{}, reader.headerMetadata(), reader.footerMetadata()};
        while (reader.readNext()) content.rows.emplace_back(reader.row().get<double>(0), reader.row().get<std::string>(1));
        return content;
    }
    static std::string bytes(const std::string& file) {
        std::ifstream is(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(is), {}};
    }

    size_t random(size_t below) { return std::uniform_int_distribution<size_t>(0, below - 1)(engine_); }

    /// Rows that repeat often if `values` is small.
    Rows randomRows(size_t count, size_t values) {
        Rows rows;
        for (size_t i = 0; i < count; ++i) rows.emplace_back(static_cast<double>(random(values)), "");
        return rows;
    }
    /// Some rows changed, deleted, inserted and moved.
    Rows edited(Rows rows, size_t edits, size_t values) {
        for (size_t i = 0; i < edits; ++i) {
            const size_t at = random(rows.size() + 1), count = 1 + random(4);
            const auto here = rows.begin() + static_cast<std::ptrdiff_t>(at);
            const auto end = rows.begin() + static_cast<std::ptrdiff_t>(std::min(at + count, rows.size()));
            switch (random(4)) {
                case 0: for (auto it = here; it != end; ++it) it->first = static_cast<double>(random(values)); break;
                case 1: rows.erase(here, end); break;
                case 2: { const Rows more = randomRows(count, values); rows.insert(here, more.begin(), more.end()); break; }
                case 3: { const Rows moved(here, end); rows.erase(here, end); rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(random(rows.size() + 1)), moved.begin(), moved.end()); break; }
            }
        }
        return rows;
    }

    std::string patchOf(const std::string& from, const std::string& to, const std::string& name) {
        DiffOptions options;
        options.format = "patch";
        options.output = path(name);
        options.context = 1;
        diffFiles(options, from, to, "a", "b", "");
        return options.output;
    }

    bcsv_test::ScopedTempDir dir_{"diff"};
    std::mt19937 engine_{12345};
};

TEST_F(DiffPatchMerge, ChangesLeadFromOneFileToTheOther) {
    for (int round = 0; round < 400; ++round) {
        const size_t values = round % 2 ? 3 : 100000;   // many equal rows, or none
        const Rows before = randomRows(random(60), values), after = edited(before, random(6), values);
        const std::string a = write("a", {before, {}, {}}), b = write("b", {after, {}, {}});
        for (const size_t memory : {size_t{1}, size_t{700}, size_t{4000}, RowDiff::MEMORY}) {
            RowSource base(a), changed(b);
            RowDiff diff(base, changed, memory);
            Rows result;
            const auto add = [&](const RowBytes& row) { result.emplace_back(base.packer().unpack(row).get<double>(0), ""); };
            uint64_t base_row = 0, new_row = 0;
            bool separated = true;   // from the change before by equal rows
            Change change;
            while (diff.next(change, [&](const RowBytes& row) { add(row); ++base_row; ++new_row; separated = true; })) {
                ASSERT_EQ(change.base_row, base_row);
                ASSERT_EQ(change.new_row, new_row);
                ASSERT_GT(change.removed.size() + change.added.size(), 0u);
                ASSERT_TRUE(separated) << "round " << round << ", memory " << memory;
                separated = change.goes_on || change.open;
                for (size_t i = 0; i < change.removed.size(); ++i) ASSERT_EQ(base.packer().unpack(change.removed[i]).get<double>(0), before[base_row + i].first);
                for (const RowBytes& row : change.added) add(row);
                base_row += change.removed.size();
                new_row += change.added.size();
            }
            ASSERT_EQ(result, after) << "round " << round << ", memory " << memory;
            ASSERT_EQ(base_row, before.size());
        }
    }
}

TEST_F(DiffPatchMerge, SmallEditsGiveSmallChanges) {
    Rows before;
    for (int i = 0; i < 300; ++i) before.emplace_back(i, "");
    Rows after = before;
    after[50].first = -1;                                   // one row changed,
    after.erase(after.begin() + 100, after.begin() + 130);  // 30 deleted,
    after.insert(after.begin() + 200, 40, {7777, ""});      // 40 inserted, and one added at the end
    after.emplace_back(300, "");
    RowSource base(write("a", {before, {}, {}})), changed(write("b", {after, {}, {}}));
    RowDiff diff(base, changed);
    std::vector<std::pair<size_t, size_t>> sizes;
    for (Change change; diff.next(change, [](const RowBytes&) {});) sizes.emplace_back(change.removed.size(), change.added.size());
    EXPECT_EQ(sizes, (std::vector<std::pair<size_t, size_t>>{{1, 1}, {30, 0}, {0, 40}, {0, 1}}));
}

TEST_F(DiffPatchMerge, ManyRowsInsertedOrDeletedAreOneChange) {
    Rows before = randomRows(9000, 1000000);
    for (const size_t values : {size_t{1000000}, size_t{20}}) {   // also if the rows repeat
        if (values == 20) before = randomRows(9000, values);
        Rows after = before;
        after[8000].first = -1;
        after.erase(after.begin() + 3000, after.begin() + 6000);
        const Rows more = randomRows(2500, values);
        after.insert(after.begin() + 1000, more.begin(), more.end());
        RowSource base(write("a", {before, {}, {}})), changed(write("b", {after, {}, {}}));
        RowDiff diff(base, changed);
        size_t removed = 0, added = 0;
        for (Change change; diff.next(change, [](const RowBytes&) {});) {
            EXPECT_FALSE(change.open);
            removed += change.removed.size();
            added += change.added.size();
        }
        EXPECT_EQ(added - removed, size_t{0} - 500);
        EXPECT_LE(added, 2501u) << values;   // not more than were made
    }
}

TEST_F(DiffPatchMerge, ABlockAmongPeriodicRowsIsOneChange) {
    using Sizes = std::vector<std::pair<size_t, size_t>>;
    for (const int period : {5, 97}) {   // 1000 rows are 200 periods of 5: then only the number of rows tells that they were added
        Rows before;
        for (int i = 0; i < 6000; ++i) before.emplace_back(i % period, "");
        Rows longer = before;
        longer.insert(longer.begin() + 500, 1000, {3, ""});
        const std::string a = write("a", {before, {}, {}}), b = write("b", {longer, {}, {}});
        for (const bool added : {true, false}) {
            RowSource base(added ? a : b), changed(added ? b : a);
            RowDiff diff(base, changed);
            Sizes sizes;
            for (Change change; diff.next(change, [](const RowBytes&) {});) sizes.emplace_back(change.removed.size(), change.added.size());
            EXPECT_EQ(sizes, added ? (Sizes{{0, 1000}}) : (Sizes{{1000, 0}})) << period;
        }
    }
}

TEST_F(DiffPatchMerge, AtTheMemoryLimitWhatWasFoundIsUsed) {
    Rows before;
    for (int i = 0; i < 100; ++i) before.emplace_back(i, std::string(5000, 'x'));
    Rows after = before;
    after[50].first = -1;
    RowSource base(write("a", {before, {}, {}})), changed(write("b", {after, {}, {}}));
    RowDiff diff(base, changed, 30 * 5000);   // rows that are too long for 64 equal ones
    Change change;
    ASSERT_TRUE(diff.next(change, [](const RowBytes&) {}));
    EXPECT_EQ(change.removed.size(), 1u);
    EXPECT_EQ(change.added.size(), 1u);
    EXPECT_FALSE(change.open);
    EXPECT_FALSE(diff.next(change, [](const RowBytes&) {}));
}

TEST_F(DiffPatchMerge, ALongerMatchIsPreferredToANearOne) {
    RowSource base(write("a", {{{1, ""}, {2, ""}, {3, ""}, {4, ""}}, {}, {}}));
    RowSource changed(write("b", {{{1, ""}, {3, ""}, {3, ""}, {4, ""}}, {}, {}}));
    RowDiff diff(base, changed);
    Change change;
    ASSERT_TRUE(diff.next(change, [](const RowBytes&) {}));
    EXPECT_EQ(change.removed.size(), 1u);   // 2 -> 3, and not: 2 removed, 3 added
    EXPECT_EQ(change.added.size(), 1u);
    EXPECT_FALSE(diff.next(change, [](const RowBytes&) {}));
}

TEST_F(DiffPatchMerge, HunksHaveContextAndAreJoinedIfNear) {
    Content before, after;
    for (int i = 0; i < 40; ++i) before.rows.emplace_back(i, "");
    after = before;
    after.rows[10].first = after.rows[16].first = after.rows[25].first = -1;   // 5 and 8 equal rows between them
    after.rows.erase(after.rows.begin());
    DiffOptions options;
    options.output = path("diff.txt");
    EXPECT_TRUE(diffFiles(options, write("a", before), write("b", after), "a", "b", ""));
    std::istringstream text(bytes(options.output));   // and not the file: Windows does not replace an open one
    std::vector<std::string> headers;
    for (std::string line; std::getline(text, line);) if (line.starts_with("@@")) headers.push_back(line);
    EXPECT_EQ(headers, (std::vector<std::string>{"@@ -0,4 +0,3 @@", "@@ -7,13 +6,13 @@", "@@ -22,7 +21,7 @@"}));
    options.max_hunks = 1;
    diffFiles(options, path("a"), path("b"), "a", "b", "");
    EXPECT_NE(bytes(options.output).find("more differences"), std::string::npos);
}

TEST_F(DiffPatchMerge, AnotherTypeIsAnotherValue) {
    Metadata a, b;
    a.set("n", int64_t{5});
    b.set("n", uint64_t{5});
    EXPECT_EQ(compareMetadata(a, b).size(), 1u);
    EXPECT_EQ(compareMetadata(a, a).size(), 0u);
}

TEST_F(DiffPatchMerge, EqualPacketsAreNotDecoded) {
    Content content;
    for (int i = 0; i < 1000; ++i) content.rows.emplace_back(i, "x");
    const std::string a = write("a", content, 100);
    content.header.set("operator", std::string("me"));      // moves all packets
    EXPECT_EQ(rowsInEqualPackets(a, write("b", content, 100)), 1000u);
    content.rows.emplace_back(1000, "more");
    EXPECT_EQ(rowsInEqualPackets(a, write("c", content, 100)), 1000u);
    content.rows[550].first = 0;
    EXPECT_EQ(rowsInEqualPackets(a, write("d", content, 100)), 500u);
    EXPECT_EQ(rowsInEqualPackets(a, write("e", content, 100, "zoh")), 0u);
    content.rows.resize(300);
    EXPECT_EQ(rowsInEqualPackets(a, write("f", content, 100)), 300u);
    EXPECT_EQ(rowsInEqualPackets(a, write("g", {})), 0u);
}

TEST_F(DiffPatchMerge, PatchesGoForwardsAndBackwards) {
    for (int round = 0; round < 200; ++round) {
        const size_t values = round % 2 ? 3 : 100000;
        Content before, after;
        before.rows = randomRows(random(80), values);
        after.rows = round % 10 == 0 ? before.rows : edited(before.rows, random(6), values);
        for (const char* key : {"a", "b", "c", "bcsv.col.0.unit"}) {
            for (Metadata* metadata : {&before.header, &after.header}) if (random(2)) metadata->set(key, std::string(1, static_cast<char>('x' + random(2))));
        }
        for (Metadata* metadata : {&before.footer, &after.footer}) if (random(2)) metadata->set("d", static_cast<int64_t>(random(2)));
        const size_t packet = 1 + random(30);   // so that some packets are equal
        const std::string a = write("a", before, packet), b = write("b", after, packet);
        const std::string patch = patchOf(a, b, "patch"), again = patchOf(a, b, "again");
        ASSERT_EQ(bytes(patch), bytes(again));
        for (const bool reverse : {false, true}) {
            PatchReader reader(patch, reverse);
            applyPatch(reader, reverse ? b : a, path("out"), false);
            const Content result = read(path("out")), &expected = reverse ? before : after;
            ASSERT_EQ(result.rows, expected.rows) << "round " << round << ", reverse " << reverse;
            ASSERT_TRUE(compareMetadata(result.header, expected.header).empty() && compareMetadata(result.footer, expected.footer).empty());
        }
    }
}

TEST_F(DiffPatchMerge, APatchForAnotherFileIsRefused) {
    Content before, after;
    for (int i = 0; i < 50; ++i) before.rows.emplace_back(i, "");
    before.header.set("k", std::string("old"));
    after = before;
    after.rows.insert(after.rows.begin() + 20, {99, "new"});
    after.header.set("k", std::string("new"));
    const std::string a = write("a", before), b = write("b", after), patch = patchOf(a, b, "patch");
    const auto refused = [&](const Content& other) {
        const std::string file = write("other", other), untouched = bytes(file);
        PatchReader reader(patch, false);
        EXPECT_THROW(applyPatch(reader, file, file, false), Refused);
        EXPECT_EQ(bytes(file), untouched);
        PatchReader dry(patch, false);
        EXPECT_THROW(applyPatch(dry, file, file, true), Refused);
    };
    Content other = before;
    other.rows[19].first = -5;              // next to the row that is inserted
    refused(other);
    other = before;
    other.rows.pop_back();
    refused(other);
    other = before;
    other.header.set("k", std::string("else"));
    refused(other);
    other.header.erase("k");
    refused(other);
    refused(after);                         // applied twice
    other = before;
    other.rows[40].first = -5;              // elsewhere: allowed, and it stays
    PatchReader reader(patch, false);
    applyPatch(reader, write("other", other), path("out"), false);
    EXPECT_EQ(read(path("out")).rows[41].first, -5);
}

TEST_F(DiffPatchMerge, ValuesAreComparedBitByBit) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const std::string a = write("a", {{{0.0, ""}, {nan, ""}, {1.0, std::string("a\0b", 3)}}, {}, {}});
    EXPECT_FALSE(diffFiles({}, a, write("b", {{{0.0, ""}, {nan, ""}, {1.0, std::string("a\0b", 3)}}, {}, {}}, 1, "flat"), "a", "b", ""));
    const std::string b = write("b", {{{-0.0, ""}, {-nan, ""}, {1.0, std::string("a\0c", 3)}}, {}, {}});
    PatchReader reader(patchOf(a, b, "patch"), false);
    applyPatch(reader, a, path("out"), false);
    const Rows rows = read(path("out")).rows;
    EXPECT_TRUE(std::signbit(rows[0].first) && std::signbit(rows[1].first));
    EXPECT_EQ(rows[2].second, std::string("a\0c", 3));
}

// ── Merge ───────────────────────────────────────────────────────────

class MergeTest : public DiffPatchMerge {
protected:
    Merge merge(const Content& base, const Content& ours, const Content& theirs, Prefer prefer = Prefer::FAIL) {
        Merge merge;
        merge.base = write("base", base, 7);
        merge.ours = write("ours", ours, 7);
        merge.theirs = write("theirs", theirs, 7);
        merge.prefer = prefer;
        std::filesystem::remove(path("merged"));
        mergeFiles(merge, path("merged"));
        EXPECT_EQ(std::filesystem::exists(path("merged")), merge.conflicts.empty() || prefer != Prefer::FAIL);
        return merge;
    }
};

TEST_F(MergeTest, ChangesOfDifferentRowsAreBothMade) {
    for (int round = 0; round < 300; ++round) {
        // Blocks of 5 rows; in the middle of each one side makes a change, or none.
        Rows base, ours, theirs, expected;
        const size_t blocks = random(12);
        for (size_t block = 0; block < blocks; ++block) {
            for (size_t i = 0; i < 5; ++i) {
                const std::pair<double, std::string> row(static_cast<double>(block * 5 + i), "");
                base.push_back(row);
                const size_t who = i == 2 ? random(3) : 0;
                Rows made{row};
                if (who != 0) {
                    switch (random(4)) {
                        case 0: made = {}; break;
                        case 1: made = {{-1, "changed"}}; break;
                        case 2: made = {row, {-2, "after"}, {-3, "after"}}; break;
                        case 3: made = {{-4, "before"}, row}; break;
                    }
                }
                const auto append = [](Rows& to, const Rows& rows) { to.insert(to.end(), rows.begin(), rows.end()); };
                append(ours, who == 1 ? made : Rows{row});
                append(theirs, who == 2 ? made : Rows{row});
                append(expected, made);
            }
        }
        const Merge result = merge({base, {}, {}}, {ours, {}, {}}, {theirs, {}, {}});
        ASSERT_TRUE(result.conflicts.empty()) << "round " << round << ": " << result.conflicts[0].text;
        ASSERT_EQ(read(path("merged")).rows, expected) << "round " << round;
        ASSERT_EQ(result.rows, expected.size());
    }
}

TEST_F(MergeTest, TheSidesCanBeExchanged) {
    size_t clean = 0, conflicts = 0;
    for (int round = 0; round < 100; ++round) {
        const size_t values = round % 2 ? 4 : 100000;
        const Content base{randomRows(random(50), values), {}, {}};
        const Content ours{edited(base.rows, random(4), values), {}, {}}, theirs{edited(base.rows, random(4), values), {}, {}};
        const Merge one = merge(base, ours, theirs);
        const Rows merged = one.conflicts.empty() ? read(path("merged")).rows : Rows();
        const Merge other = merge(base, theirs, ours);
        ASSERT_EQ(one.conflicts.size(), other.conflicts.size()) << round;
        ++(one.conflicts.empty() ? clean : conflicts);
        if (one.conflicts.empty()) {
            ASSERT_EQ(read(path("merged")).rows, merged) << round;
        }

        // Also where one side is preferred
        merge(base, ours, theirs, Prefer::OURS);
        const Rows preferred = read(path("merged")).rows;
        merge(base, theirs, ours, Prefer::THEIRS);
        ASSERT_EQ(read(path("merged")).rows, preferred) << round;

        // One side alone, or the same on both sides, is no question.
        EXPECT_TRUE(merge(base, ours, base).conflicts.empty());
        EXPECT_EQ(read(path("merged")).rows, ours.rows);
        EXPECT_TRUE(merge(base, base, ours).conflicts.empty());
        EXPECT_EQ(read(path("merged")).rows, ours.rows);
        EXPECT_TRUE(merge(base, ours, ours).conflicts.empty());
        EXPECT_EQ(read(path("merged")).rows, ours.rows);
    }
    EXPECT_GT(clean, 5u);
    EXPECT_GT(conflicts, 5u);
}

TEST_F(MergeTest, WhatIsAConflict) {
    const Rows base{{0, ""}, {1, ""}, {2, ""}, {3, ""}, {4, ""}, {5, ""}};
    const auto with = [&base](size_t at, size_t removed, const Rows& added) {
        Rows rows = base;
        rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(at), rows.begin() + static_cast<std::ptrdiff_t>(at + removed));
        rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(at), added.begin(), added.end());
        return Content{rows, {}, {}};
    };
    const auto conflicts = [&](const Content& ours, const Content& theirs) { return merge({base, {}, {}}, ours, theirs).conflicts.size(); };
    EXPECT_EQ(conflicts(with(2, 1, {{9, ""}}), with(3, 1, {{8, ""}})), 0u);          // neighbours
    EXPECT_EQ(read(path("merged")).rows, (Rows{{0, ""}, {1, ""}, {9, ""}, {8, ""}, {4, ""}, {5, ""}}));
    EXPECT_EQ(conflicts(with(5, 1, {{9, ""}}), with(6, 0, {{6, ""}})), 0u);          // the last row changed, and one added
    EXPECT_EQ(conflicts(with(2, 1, {{9, ""}}), with(2, 1, {{8, ""}})), 1u);          // the same row
    EXPECT_EQ(conflicts(with(2, 1, {}), with(2, 1, {{8, ""}})), 1u);                 // deleted and changed
    EXPECT_EQ(conflicts(with(6, 0, {{6, ""}}), with(6, 0, {{7, ""}})), 1u);          // both added at the end
    EXPECT_EQ(conflicts(with(1, 4, {}), with(3, 0, {{9, ""}})), 1u);                 // added among deleted ones
    EXPECT_EQ(conflicts(with(2, 1, {{9, ""}}), with(2, 1, {{9, ""}})), 0u);          // the same change

    // A row that both sides have next to each other can be one that both added. It must not be there twice without a word.
    EXPECT_EQ(conflicts(with(6, 0, {{6, ""}}), with(5, 1, {{6, ""}})), 1u);          // added, and there 5 was deleted, too
    EXPECT_EQ(conflicts(with(5, 1, {{6, ""}}), with(6, 0, {{6, ""}})), 1u);
    EXPECT_EQ(conflicts(with(2, 1, {{9, ""}}), with(3, 1, {{9, ""}})), 1u);
    const auto labels = [](size_t from, size_t to) {                                  // but equal rows are normal in such data
        Rows rows(8, {0, ""});
        std::fill(rows.begin() + static_cast<std::ptrdiff_t>(from), rows.begin() + static_cast<std::ptrdiff_t>(to), std::pair<double, std::string>(9, ""));
        return Content{rows, {}, {}};
    };
    EXPECT_TRUE(merge(labels(0, 0), labels(1, 4), labels(4, 6)).conflicts.empty());
    EXPECT_EQ(read(path("merged")).rows, labels(1, 6).rows);

    // One side deletes rows of which the other one changes several: that is one conflict.
    Content several = with(1, 1, {{9, ""}});
    several.rows[3].first = 8;
    EXPECT_EQ(conflicts(several, with(1, 4, {})), 1u);
    merge({base, {}, {}}, several, with(1, 4, {}), Prefer::OURS);
    EXPECT_EQ(read(path("merged")).rows, several.rows);

    // If both only changed rows, each row is a question of its own.
    Content two = with(2, 2, {{8, ""}, {7, ""}});
    EXPECT_EQ(conflicts(with(2, 1, {{9, ""}}), two), 1u);
    merge({base, {}, {}}, with(2, 1, {{9, ""}}), two, Prefer::OURS);
    EXPECT_EQ(read(path("merged")).rows, with(2, 2, {{9, ""}, {7, ""}}).rows);

    const Content ours = with(2, 1, {{9, ""}}), theirs = with(2, 1, {{8, ""}});
    merge({base, {}, {}}, ours, theirs, Prefer::OURS);
    EXPECT_EQ(read(path("merged")).rows, ours.rows);
    merge({base, {}, {}}, ours, theirs, Prefer::THEIRS);
    EXPECT_EQ(read(path("merged")).rows, theirs.rows);
}

TEST_F(MergeTest, ManyRowsInsertedOrDeleted) {
    for (const size_t values : {size_t{1000000}, size_t{20}}) {
        const Rows base = randomRows(9000, values), more = randomRows(3000, values);
        Rows ours = base, theirs = base;
        ours.erase(ours.begin(), ours.begin() + 2048);              // both sides are out of step by more than a few rows
        ours.insert(ours.begin() + 1000, more.begin(), more.end());
        theirs[6000].first = -1;
        theirs.erase(theirs.end() - 1500, theirs.end());
        Rows expected = ours;
        expected[6000 - 2048 + 3000].first = -1;
        expected.erase(expected.end() - 1500, expected.end());
        for (const bool exchanged : {false, true}) {
            const Merge result = exchanged ? merge({base, {}, {}}, {theirs, {}, {}}, {ours, {}, {}}) : merge({base, {}, {}}, {ours, {}, {}}, {theirs, {}, {}});
            ASSERT_TRUE(result.conflicts.empty()) << values;
            ASSERT_EQ(read(path("merged")).rows, expected) << values;
        }
    }
    // Both added more rows at the end than are read at a time: one conflict.
    Rows base{{1, ""}}, ours = base, theirs = base;
    for (int i = 0; i < 3000; ++i) ours.emplace_back(10000 + i, ""), theirs.emplace_back(20000 + i, "");
    EXPECT_EQ(merge({base, {}, {}}, {ours, {}, {}}, {theirs, {}, {}}).conflicts.size(), 1u);
    merge({base, {}, {}}, {ours, {}, {}}, {theirs, {}, {}}, Prefer::THEIRS);
    EXPECT_EQ(read(path("merged")).rows, theirs);
}

TEST_F(MergeTest, FilesWithNothingInCommonAreRefused) {
    const auto rowsFrom = [](int first) {
        Rows rows;
        for (int i = 0; i < 2000; ++i) rows.emplace_back(first + i, "");
        return rows;
    };
    Merge merge;
    merge.base = write("base", {rowsFrom(0), {}, {}});
    merge.ours = write("ours", {rowsFrom(10000), {}, {}});
    Rows theirs = rowsFrom(0);
    theirs[1500].first = -1;
    merge.theirs = write("theirs", {theirs, {}, {}});
    constexpr size_t LITTLE = 50000;   // for some hundred rows
    EXPECT_THROW(mergeRows(merge, [](const RowBytes&) {}, LITTLE), std::runtime_error);
    merge.theirs = merge.base;         // no changes there: nothing can go wrong
    size_t rows = 0;
    mergeRows(merge, [&rows](const RowBytes&) { ++rows; }, LITTLE);
    EXPECT_EQ(rows, 2000u);
}

TEST_F(MergeTest, ForGitOursIsKeptAtTheConflicts) {
    const Content base{{{0, ""}, {1, ""}, {2, ""}, {3, ""}}, {}, {}};
    Content ours = base, theirs = base;
    ours.rows[1].first = 7;
    theirs.rows[1].first = 8;
    theirs.rows[3].first = 9;
    Merge merge;
    merge.base = write("base", base);
    merge.ours = write("ours", ours);
    merge.theirs = write("theirs", theirs);
    merge.keep_ours = true;
    mergeFiles(merge, merge.ours);
    EXPECT_EQ(merge.conflicts.size(), 1u);
    EXPECT_FALSE(merge.decided());
    EXPECT_EQ(read(merge.ours).rows, (Rows{{0, ""}, {7, ""}, {2, ""}, {9, ""}}));
}

TEST_F(MergeTest, MetadataKeyByKey) {
    struct Case { const char *base, *ours, *theirs, *expected; };   // nullptr: not there; "!": conflict
    const Case cases[] = {
        {"a", "a", "a", "a"}, {"a", "b", "a", "b"}, {"a", "a", "b", "b"}, {"a", "b", "b", "b"}, {"a", "b", "c", "!"},
        {"a", nullptr, "a", nullptr}, {"a", "a", nullptr, nullptr}, {"a", nullptr, nullptr, nullptr}, {"a", nullptr, "b", "!"}, {"a", "b", nullptr, "!"},
        {nullptr, "a", nullptr, "a"}, {nullptr, nullptr, "a", "a"}, {nullptr, "a", "a", "a"}, {nullptr, "a", "b", "!"},
    };
    for (const Case& c : cases) {
        for (const bool in_footer : {false, true}) {
            Content contents[3];
            const char* const values[] = {c.base, c.ours, c.theirs};
            for (size_t i = 0; i < 3; ++i) if (values[i]) (in_footer ? contents[i].footer : contents[i].header).set("k", std::string(values[i]));
            const Merge result = merge(contents[0], contents[1], contents[2]);
            const bool conflict = c.expected && std::string(c.expected) == "!";
            ASSERT_EQ(result.conflicts.size(), conflict ? 1u : 0u);
            if (conflict) merge(contents[0], contents[1], contents[2], Prefer::THEIRS);
            const char* const expected = conflict ? c.theirs : c.expected;
            const Content merged = read(path("merged"));
            const auto* value = (in_footer ? merged.footer : merged.header).find("k");
            ASSERT_EQ(value != nullptr, expected != nullptr);
            if (value) {
                ASSERT_EQ(std::get<std::string>(*value), expected);
            }
        }
    }
    Content base, ours, theirs;   // added to the header by one side and to the footer by the other one
    ours.header.set("k", std::string("a"));
    theirs.footer.set("k", std::string("a"));
    EXPECT_EQ(merge(base, ours, theirs).conflicts.size(), 1u);
    merge(base, ours, theirs, Prefer::THEIRS);
    EXPECT_TRUE(read(path("merged")).footer.find("k") && !read(path("merged")).header.find("k"));
}

TEST_F(MergeTest, NothingToDoLeavesOursAlone) {
    Content base, ours;
    base.rows = randomRows(20, 1000);
    ours.rows = edited(base.rows, 3, 1000);
    Merge result;
    result.base = write("base", base);
    result.ours = write("ours", ours, 3);   // packets that a rewrite would not make
    result.theirs = write("theirs", base);
    const std::string before = bytes(result.ours);
    mergeFiles(result, result.ours);
    EXPECT_TRUE(result.conflicts.empty());
    EXPECT_EQ(bytes(result.ours), before);
}

}  // namespace
