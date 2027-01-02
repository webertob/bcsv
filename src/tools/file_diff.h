/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file file_diff.h  The differences between two files, for bcsvCompare --diff. */

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "change_set.h"
#include "cli_io.h"
#include "file_patch.h"

namespace bcsv_cli {

/// The options of bcsvCompare --diff.
struct DiffOptions {
    bool        enabled = false, stats = false, overwrite = false;
    std::string format = "unified", output = "-", color = "auto";
    size_t      context = 3, window = 1024, max_hunks = 0;
};

/// The columns to compare: pairs of the columns that both files have with the same name and type.
struct ColumnPairs {
    std::vector<size_t> base, changed;
    bool same_layout = true;
};

inline ColumnPairs matchColumns(const bcsv::Layout& base, const bcsv::Layout& changed, FileChanges& files) {
    ColumnPairs pairs;
    const auto describe = [](const bcsv::Layout& layout, size_t i) {
        return std::to_string(i) + " " + std::string(layout.columnName(i)) + " (" + columnTypeStr(layout.columnType(i)) + ")";
    };
    std::vector<bool> matched(changed.columnCount());
    for (size_t i = 0; i < base.columnCount(); ++i) {
        const auto& names = changed.data()->columnNames();
        const auto at = static_cast<size_t>(std::find(names.begin(), names.end(), base.columnName(i)) - names.begin());
        if (at < names.size() && changed.columnType(at) == base.columnType(i)) {
            pairs.base.push_back(i);
            pairs.changed.push_back(at);
            matched[at] = true;
        } else {
            files.columns_removed.push_back(describe(base, i));
        }
    }
    for (size_t i = 0; i < changed.columnCount(); ++i)
        if (!matched[i]) files.columns_added.push_back(describe(changed, i));
    if (!std::is_sorted(pairs.changed.begin(), pairs.changed.end())) {
        std::string before, after;
        for (const size_t i : pairs.base) before += " " + std::string(base.columnName(i));
        std::vector<size_t> order = pairs.changed;
        std::sort(order.begin(), order.end());
        for (const size_t i : order) after += " " + std::string(changed.columnName(i));
        files.columns_removed.push_back("order:" + before);
        files.columns_added.push_back("order:" + after);
    }
    pairs.same_layout = files.columns_removed.empty() && files.columns_added.empty();
    return pairs;
}

/// Prints or writes the differences. @return whether there are any
inline bool diffFiles(const DiffOptions& cfg, const std::string& path_a, const std::string& path_b,
                      const std::string& name_a, const std::string& name_b, const std::string& cols) {
    FileChanges files;
    files.base = name_a;
    files.changed = name_b;
    ColumnPairs columns;
    uint64_t first = 0;
    {
        const bcsv::detail::StoredFile a(path_a), b(path_b);
        columns = matchColumns(a.layout, b.layout, files);
        files.header = compareMetadata(a.header.metadata(), b.header.metadata());
        files.footer = compareMetadata(a.footer.metadata(), b.footer.metadata());
        if (a.header.getCreationTime() != b.header.getCreationTime())
            files.creation_time = {a.header.getCreationTime(), b.header.getCreationTime()};
        if (!cols.empty()) {
            const IndexRangeSet wanted = parseColumnSelection(cols, a.layout.columnCount(), a.layout.data()->columnNames());
            ColumnPairs some;
            for (size_t i = 0; i < columns.base.size(); ++i) {
                if (!wanted.contains(columns.base[i])) continue;
                some.base.push_back(columns.base[i]);
                some.changed.push_back(columns.changed[i]);
            }
            some.same_layout = columns.same_layout;
            columns = some;
        }
        if (columns.base.empty() && a.layout.columnCount() > 0) throw std::runtime_error("The files have no column in common");
        if (columns.same_layout) first = rowsInEqualPackets(path_a, path_b);
    }
    const bool patch = cfg.format == "patch";
    if (patch && !columns.same_layout) throw std::runtime_error("The columns differ; a patch can only change rows and metadata");
    const uint64_t skipped = first;
    first -= std::min<uint64_t>(first, cfg.context);   // these are shown
    RowSource a(path_a, columns.base, first), b(path_b, columns.changed, first);
    noteIfInterrupted(name_a, a.reader());
    noteIfInterrupted(name_b, b.reader());
    files.rows_base = a.reader().rowCount();
    files.rows_changed = b.reader().rowCount();

    std::ofstream file;
    if (!patch && cfg.output != "-") {
        file.open(cfg.output, std::ios::binary);
        if (!file) throw std::runtime_error("Cannot write " + cfg.output);
    }
    std::ostream& os = file.is_open() ? file : std::cout;
    const bool color = cfg.color == "always" ||
        (cfg.color == "auto" && !file.is_open() && !hasEnvironment("NO_COLOR") && (isTerminal(STDOUT_FD) || hasEnvironment("GIT_PAGER_IN_USE")));
    UnifiedPrinter unified(os, color);
    JsonPrinter json(os);
    PatchWriter writer(a.packer().layout());

    // The names come first, but only if there is a difference.
    bool begun = false;
    const auto begin = [&] {
        if (std::exchange(begun, true)) return;
        if (patch)                        writer.open(cfg.output, files);
        else if (cfg.format == "json")    json.begin(files, "bcsvCompare");
        else                              unified.begin(files);
    };
    if (files.any() || cfg.format != "unified") begin();

    size_t hunks = 0;
    bool truncated = false;
    HunkBuilder builder(cfg.context, [&](const Hunk& hunk) {
        if (cfg.max_hunks != 0 && hunks == cfg.max_hunks) {
            truncated = true;
            return;
        }
        ++hunks;
        begin();
        if (patch)                        writer.hunk(hunk, a.packer());
        else if (cfg.format == "json")    json.hunk(hunk, a.packer(), {});
        else                              unified.hunk(hunk, a.packer(), cols.empty() ? std::vector<size_t>() : IndexRangeSet{}.toIndices(columns.base.size()));
    });
    builder.startAt(first, first);
    if (skipped < files.rows_base || skipped < files.rows_changed) {
        RowDiff diff(a, b, std::max<size_t>(cfg.window, 1));
        for (Change change; !truncated && diff.next(change, [&](const RowBytes& row) { builder.equal(row); });) builder.change(std::move(change));
        builder.finish();
    }
    const bool equal = hunks == 0 && !files.any();
    if (patch)                     writer.close();
    else if (cfg.format == "json") json.end(equal, truncated);
    else if (truncated)            os << "(more differences; --max-hunks " << cfg.max_hunks << ")\n";
    if (!os.flush()) throw std::runtime_error("Cannot write the output");
    if (cfg.stats) {
        std::cerr << "rows_base=" << files.rows_base << "\nrows_new=" << files.rows_changed << "\nrows_in_equal_packets=" << skipped
                  << "\nrows_read=" << (a.position() - first) + (b.position() - first) << "\nhunks=" << hunks << "\n";
    }
    return !equal;
}

} // namespace bcsv_cli
