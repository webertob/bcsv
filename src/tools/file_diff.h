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
#include <memory>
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
    bool        enabled = false, overwrite = false;
    std::string format = "unified", output = "-", color = "auto";
    size_t      context = 3, max_hunks = 0;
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

/// Passes what differs, and the rows around it, to `writer`. @return whether anything differs
/// @param rows  whether there are rows to compare from the positions of `a` and `b` on
inline bool writeDifferences(const DiffOptions& cfg, const FileChanges& files, RowSource& a, RowSource& b, bool rows, DiffWriter& writer) {
    size_t hunks = 0;
    bool truncated = false;
    writer.begin(files);
    HunkBuilder builder(cfg.context, [&](const Hunk& hunk) {
        truncated = cfg.max_hunks != 0 && hunks == cfg.max_hunks;
        if (truncated) return;
        ++hunks;
        writer.hunk(hunk, a.packer());
    });
    builder.startAt(a.position(), b.position());
    if (rows) {
        RowDiff diff(a, b);
        for (Change change; !truncated && diff.next(change, [&](const RowBytes& row) { builder.equal(row); });) builder.change(std::move(change));
        builder.finish();
    }
    const bool different = hunks > 0 || files.any();
    writer.end(!different, truncated);
    return different;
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
        const bcsv::detail::StoredFile a = openStored(path_a, name_a), b = openStored(path_b, name_b);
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
    if (cfg.format == "patch" && !columns.same_layout) throw std::runtime_error("The columns differ; a patch can only change rows and metadata");
    const uint64_t skipped = first;
    first -= std::min<uint64_t>(first, cfg.context);   // these are shown
    RowSource a(path_a, columns.base, first), b(path_b, columns.changed, first);
    noteIfInterrupted(name_a, a.reader());
    noteIfInterrupted(name_b, b.reader());
    files.rows_base = a.reader().rowCount();
    files.rows_changed = b.reader().rowCount();

    bool different = false;
    const auto writeTo = [&](const std::string& path) {
        std::ofstream file;
        if (path != "-" && cfg.format != "patch") {
            file.open(path, std::ios::binary);
            if (!file) throw std::runtime_error("Cannot write " + path);
        }
        std::ostream& os = file.is_open() ? file : std::cout;
        const bool color = cfg.color == "always" ||
            (cfg.color == "auto" && path == "-" && !hasEnvironment("NO_COLOR") && (isTerminal(STDOUT_FD) || hasEnvironment("GIT_PAGER_IN_USE")));
        std::unique_ptr<DiffWriter> writer;
        if (cfg.format == "patch")     writer = std::make_unique<PatchWriter>(a.packer().layout(), path);
        else if (cfg.format == "json") writer = std::make_unique<JsonPrinter>(os, "bcsvCompare");
        else                           writer = std::make_unique<UnifiedPrinter>(os, color, !cols.empty());
        try {
            different = writeDifferences(cfg, files, a, b, skipped < std::max(files.rows_base, files.rows_changed), *writer);
        } catch (...) {
            if (path == "-") cutStdout();   // no patch that looks complete
            throw;
        }
        if (!os.flush()) throw std::runtime_error("cannot write the output");
    };
    if (cfg.output == "-") writeTo("-");
    else writeViaTemp(cfg.output, [&](const std::filesystem::path& path) { writeTo(path.string()); });
    return different;
}

} // namespace bcsv_cli
