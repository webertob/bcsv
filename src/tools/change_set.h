/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/**
 * @file change_set.h
 * @brief The differences between two files, and how they are printed: bcsvCompare --diff, bcsvPatch and bcsvMerge.
 */

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_cells.h"
#include "cli_common.h"
#include "row_diff.h"

namespace bcsv_cli {

/// Everything about two files but their rows.
struct FileChanges {
    std::string base, changed;                       ///< names to show
    uint64_t    rows_base = 0, rows_changed = 0;
    std::vector<std::string> columns_removed, columns_added;      ///< "3 temp (double)"
    std::vector<MetadataChange> header, footer;
    std::optional<std::pair<uint64_t, uint64_t>> creation_time;   ///< from, to; none: the same

    bool any() const {
        return !columns_removed.empty() || !columns_added.empty() || !header.empty() || !footer.empty() || creation_time;
    }
};

// ── Hunks ───────────────────────────────────────────────────────────

struct HunkRow {
    char     op;    ///< ' ', '-' or '+'
    uint64_t row;   ///< in the base file, for '+' in the other one
    RowBytes bytes;
};

/// Changes that are near to each other, with the equal rows around them, as in a unified diff.
struct Hunk {
    uint64_t base_start = 0, base_count = 0, new_start = 0, new_count = 0;
    std::vector<HunkRow> rows;

    void add(char op, uint64_t base_row, uint64_t new_row, RowBytes bytes) {
        if (rows.empty()) {
            base_start = base_row;
            new_start = new_row;
        }
        base_count += op != '+';
        new_count += op != '-';
        rows.push_back({op, op == '+' ? new_row : base_row, std::move(bytes)});
    }
};

/// Makes hunks of the rows that a RowDiff gives, and passes each on when it is complete.
class HunkBuilder {
public:
    HunkBuilder(size_t context, std::function<void(const Hunk&)> emit) : context_(context), emit_(std::move(emit)) {}

    /// @param base_row, new_row  numbers of the first equal row that will be given
    void startAt(uint64_t base_row, uint64_t new_row) {
        base_row_ = base_row;
        new_row_ = new_row;
    }
    void equal(const RowBytes& row) {
        if (!hunk_.rows.empty()) {
            hunk_.add(' ', base_row_, new_row_, row);
            if (++equal_ > 2 * context_) finish();
        } else if (context_ > 0) {
            before_.push_back(row);
            if (before_.size() > context_) before_.pop_front();
        }
        ++base_row_;
        ++new_row_;
    }
    /// If as many rows come as go they are taken for changed ones, and each is shown with the one that it was.
    void change(Change change) {
        for (size_t i = before_.size(); i > 0; --i) hunk_.add(' ', base_row_ - i, new_row_ - i, std::move(before_[before_.size() - i]));
        before_.clear();
        const bool paired = change.removed.size() == change.added.size();
        const auto remove = [&](RowBytes& row) { hunk_.add('-', base_row_++, new_row_, std::move(row)); };
        const auto add = [&](RowBytes& row) { hunk_.add('+', base_row_, new_row_++, std::move(row)); };
        for (size_t i = 0; i < change.removed.size(); ++i) {
            remove(change.removed[i]);
            if (paired) add(change.added[i]);
            splitLong();
        }
        for (size_t i = paired ? change.added.size() : 0; i < change.added.size(); ++i) {
            add(change.added[i]);
            splitLong();
        }
        equal_ = 0;
    }
    /// Passes on the hunk, without the equal rows at its end that are more than the context.
    void finish() {
        if (hunk_.rows.empty()) return;
        std::deque<RowBytes> rest;
        for (; equal_ > context_; --equal_) {
            rest.push_front(std::move(hunk_.rows.back().bytes));
            hunk_.rows.pop_back();
            --hunk_.base_count;
            --hunk_.new_count;
        }
        emit_(hunk_);
        hunk_ = {};
        equal_ = 0;
        before_ = std::move(rest);
        while (before_.size() > context_) before_.pop_front();
    }

private:
    /// A long change is continued in the next hunk, so that it is not in the memory twice.
    void splitLong() {
        constexpr size_t MAX_ROWS = 4096;
        if (hunk_.rows.size() < MAX_ROWS) return;
        equal_ = 0;
        finish();
    }

    size_t                            context_;
    std::function<void(const Hunk&)>  emit_;
    uint64_t                          base_row_ = 0, new_row_ = 0;
    std::deque<RowBytes>              before_;      // equal rows before the next hunk
    Hunk                              hunk_;
    size_t                            equal_ = 0;   // equal rows at the end of hunk_
};

// ── Text and JSON ───────────────────────────────────────────────────

/// The columns in which two lists of rows differ, and the first one; all if the lists are not equally long.
inline std::vector<size_t> differingColumns(const std::vector<const RowBytes*>& a, const std::vector<const RowBytes*>& b, RowPacker& packer) {
    const size_t count = packer.layout().columnCount();
    std::vector<size_t> all = allColumns(packer.layout());
    if (a.size() != b.size()) return all;
    std::vector<bool> differs(count);
    for (size_t i = 0; i < a.size(); ++i) {
        const bcsv::Row before = packer.unpack(*a[i]);
        const bcsv::Row& after = packer.unpack(*b[i]);
        for (size_t column = 0; column < count; ++column)
            if (!differs[column]) differs[column] = cellText(before, column) != cellText(after, column);
    }
    std::erase_if(all, [&differs](size_t column) { return column != 0 && !differs[column]; });
    return all;
}

/// Where the differences between two files go.
class DiffWriter {
public:
    virtual ~DiffWriter() = default;
    /// What differs besides the rows. `files` must live until end().
    virtual void begin(const FileChanges& files) = 0;
    virtual void hunk(const Hunk& hunk, RowPacker& packer) = 0;
    /// @param truncated  there are more hunks
    virtual void end(bool equal, bool truncated) = 0;
};

/// Prints differences in the form of a unified diff, in which a row is "[number] name=value ...". Prints nothing if there are none.
class UnifiedPrinter : public DiffWriter {
public:
    /// @param all_columns  in each row; else, if as many rows come as go, only those with a difference and the first one
    UnifiedPrinter(std::ostream& os, bool color, bool all_columns = false) : os_(os), color_(color), all_columns_(all_columns) {}

    void begin(const FileChanges& files) override {
        files_ = &files;
        if (files.any()) printFiles();
    }
    void hunk(const Hunk& hunk, RowPacker& packer) override {
        printFiles();
        line('@', "@@ -" + std::to_string(hunk.base_start) + "," + std::to_string(hunk.base_count) +
                  " +" + std::to_string(hunk.new_start) + "," + std::to_string(hunk.new_count) + " @@");
        std::vector<const RowBytes*> removed, added;
        for (const HunkRow& row : hunk.rows) {
            if (row.op == '-') removed.push_back(&row.bytes);
            if (row.op == '+') added.push_back(&row.bytes);
        }
        const std::vector<size_t> shown = all_columns_ ? allColumns(packer.layout()) : differingColumns(removed, added, packer);
        for (const HunkRow& row : hunk.rows)
            line(row.op, "[" + std::to_string(row.row) + "] " + cellsAsText(packer.unpack(row.bytes), shown));
    }
    void end(bool, bool truncated) override {
        if (truncated) os_ << "(more differences)\n";
    }

private:
    void printFiles() {
        if (!files_) return;
        const FileChanges& files = *std::exchange(files_, nullptr);
        line('h', "--- " + files.base);
        line('h', "+++ " + files.changed);
        if (files.creation_time) {
            line('-', "creation time: " + formatTimestamp(files.creation_time->first));
            line('+', "creation time: " + formatTimestamp(files.creation_time->second));
        }
        if (!files.columns_removed.empty() || !files.columns_added.empty()) line(' ', "columns:");
        for (const std::string& column : files.columns_removed) line('-', "  " + column);
        for (const std::string& column : files.columns_added) line('+', "  " + column);
        metadata("header metadata:", files.header);
        metadata("footer metadata:", files.footer);
    }

    void line(char op, const std::string& text) {
        const char* const color = !color_ ? "" : op == '-' ? "\033[31m" : op == '+' ? "\033[32m" : op == '@' ? "\033[36m" : op == 'h' ? "\033[1m" : "";
        os_ << color;
        if (op != '@' && op != 'h') os_ << op;
        os_ << text << (*color ? "\033[m" : "") << "\n";
    }
    void metadata(const char* title, const std::vector<MetadataChange>& changes) {
        if (!changes.empty()) line(' ', title);
        for (const MetadataChange& change : changes) {
            if (change.from) line('-', "  " + metadataLine(change.key, *change.from));
            if (change.to) line('+', "  " + metadataLine(change.key, *change.to));
        }
    }

    std::ostream&      os_;
    bool               color_, all_columns_;
    const FileChanges* files_ = nullptr;   ///< not printed yet
};

/// Prints differences as one JSON object.
class JsonPrinter : public DiffWriter {
public:
    JsonPrinter(std::ostream& os, std::string tool) : os_(os), tool_(std::move(tool)) {}

    void begin(const FileChanges& files) override {
        os_ << "{\"tool\":" << jsonStr(tool_) << ",\"schema\":1,\"base\":" << jsonStr(files.base) << ",\"new\":" << jsonStr(files.changed)
            << ",\"rows_base\":" << files.rows_base << ",\"rows_new\":" << files.rows_changed;
        if (files.creation_time)
            os_ << ",\"creation_time\":{\"from\":" << files.creation_time->first << ",\"to\":" << files.creation_time->second << "}";
        os_ << ",\"columns\":{\"removed\":" << list(files.columns_removed) << ",\"added\":" << list(files.columns_added)
            << "},\"metadata\":{\"header\":" << metadata(files.header) << ",\"footer\":" << metadata(files.footer) << "},\"hunks\":[";
    }
    void hunk(const Hunk& hunk, RowPacker& packer) override {
        const std::vector<size_t> columns = allColumns(packer.layout());
        os_ << (first_ ? "" : ",") << "\n{\"base_start\":" << hunk.base_start << ",\"base_len\":" << hunk.base_count
            << ",\"new_start\":" << hunk.new_start << ",\"new_len\":" << hunk.new_count;
        for (const char op : {'-', '+'}) {
            os_ << (op == '-' ? ",\"base_rows\":[" : ",\"new_rows\":[");
            bool first = true;
            for (const HunkRow& row : hunk.rows) {
                if (row.op != op) continue;
                os_ << (first ? "" : ",") << cellsAsJson(packer.unpack(row.bytes), columns);
                first = false;
            }
            os_ << "]";
        }
        os_ << "}";
        first_ = false;
    }
    void end(bool equal, bool truncated) override {
        os_ << "],\"truncated\":" << (truncated ? "true" : "false") << ",\"equal\":" << (equal ? "true" : "false") << "}\n";
    }

private:
    static std::string metadata(const std::vector<MetadataChange>& changes) {
        std::string removed, added, changed;
        const auto append = [](std::string& to, const std::string& key, const std::string& text) {
            to += (to.empty() ? "" : ",") + jsonStr(key) + ":" + text;
        };
        for (const MetadataChange& change : changes) {
            if (!change.to)        append(removed, change.key, metadataJson(*change.from));
            else if (!change.from) append(added, change.key, metadataJson(*change.to));
            else                   append(changed, change.key, "{\"from\":" + metadataJson(*change.from) + ",\"to\":" + metadataJson(*change.to) + "}");
        }
        return "{\"removed\":{" + removed + "},\"added\":{" + added + "},\"changed\":{" + changed + "}}";
    }
    static std::string list(const std::vector<std::string>& texts) {
        std::string out;
        for (const std::string& text : texts) out += (out.empty() ? "" : ",") + jsonStr(text);
        return "[" + out + "]";
    }

    std::ostream& os_;
    std::string   tool_;
    bool          first_ = true;
};

} // namespace bcsv_cli
