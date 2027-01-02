/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file file_merge.h  Three-way merge of rows and metadata, for bcsvMerge. */

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "change_set.h"
#include "cli_edit.h"
#include "cli_io.h"

namespace bcsv_cli {

enum class Prefer { FAIL, OURS, THEIRS };

/// Two different changes of the same thing.
struct Conflict {
    std::string text;   ///< for people
    std::string json;
};

struct Merge {
    std::string base, ours, theirs;   // paths
    Prefer prefer = Prefer::FAIL;
    bool   keep_ours = false;         ///< write the result also if there are conflicts: with ours at their places
    bool   dry_run = false;
    std::vector<Conflict> conflicts;
    bool     like_ours = true;        ///< the result has the content of ours
    uint64_t rows = 0, from_ours = 0, from_theirs = 0;   ///< rows of the result, changes that were taken

    bool decided() const { return conflicts.empty() || prefer != Prefer::FAIL; }
};

// ── Metadata ────────────────────────────────────────────────────────

using Value = std::optional<bcsv::MetadataValue>;

inline Value valueOf(const bcsv::Metadata& metadata, const std::string& key) {
    const auto* value = metadata.find(key);
    return value ? Value(*value) : std::nullopt;
}
inline bool same(const Value& a, const Value& b) { return a && b ? sameValue(*a, *b) : a.has_value() == b.has_value(); }

inline void addMetadataConflict(Merge& merge, const std::string& section, const std::string& key,
                                const Value& base, const Value& ours, const Value& theirs) {
    const auto text = [](const Value& v) { return v ? std::string("(") + metadataType(*v) + ") " + metadataValue(*v) : std::string("removed or missing"); };
    const auto json = [](const Value& v) { return v ? metadataJson(*v) : std::string("null"); };
    merge.conflicts.push_back({section + " metadata " + jsonStr(key) + "\n  base:   " + text(base) + "\n  ours:   " + text(ours) + "\n  theirs: " + text(theirs),
                               "{\"kind\":\"metadata\",\"section\":" + jsonStr(section) + ",\"key\":" + jsonStr(key) + ",\"base\":" + json(base) +
                               ",\"ours\":" + json(ours) + ",\"theirs\":" + json(theirs) + "}"});
}

/// Key by key: what only one side changed is taken.
inline bcsv::Metadata mergeMetadata(Merge& merge, const char* section, const bcsv::Metadata& base, const bcsv::Metadata& ours, const bcsv::Metadata& theirs) {
    bcsv::Metadata result = ours, taken = theirs;   // whole copies: they can hold keys of a newer release, which set() refuses
    std::set<std::string> keys;
    for (const bcsv::Metadata* metadata : {&base, &ours, &theirs})
        for (const auto& entry : *metadata) keys.insert(entry.first);
    for (const std::string& key : keys) {
        const Value b = valueOf(base, key), o = valueOf(ours, key), t = valueOf(theirs, key);
        bool take = !same(o, t) && !same(t, b);
        if (take && !same(o, b)) {
            addMetadataConflict(merge, section, key, b, o, t);
            take = merge.prefer == Prefer::THEIRS;
        }
        if (take) {
            merge.like_ours = false;
            result.erase(key);
        } else {
            taken.erase(key);
        }
    }
    result.merge(taken);
    return result;
}

// ── Rows ────────────────────────────────────────────────────────────

/// The changes from the base to one side, one after the other.
class Side {
public:
    Side(const std::string& base, const std::string& side, size_t memory) : Side(base, side, rowsInEqualPackets(base, side), memory) {}
    const Change* next() const { return more_ ? &change_ : nullptr; }
    void pop() { more_ = diff_.next(change_, [](const RowBytes&) {}); }
    Change take() {
        Change change = std::move(change_);
        pop();
        return change;
    }
    /// For a change that the other side also has something to do with: all of it if it goes on to the end of the file.
    void completeChange() {
        if (change_.open)
            throw std::runtime_error("from row " + std::to_string(change_.base_row) + " of the base on the files are too different to be merged: no place "
                                     "was found within " + std::to_string(change_.removed.size()) + " rows from which on both have the same rows");
        while (change_.goes_on) {
            Change rest;
            diff_.next(rest, [](const RowBytes&) {});
            std::move(rest.removed.begin(), rest.removed.end(), std::back_inserter(change_.removed));
            std::move(rest.added.begin(), rest.added.end(), std::back_inserter(change_.added));
            change_.goes_on = rest.goes_on;
        }
    }

private:
    Side(const std::string& base, const std::string& side, uint64_t first, size_t memory)
        : base_(base, {}, first), side_(side, {}, first), diff_(base_, side_, memory) { pop(); }

    RowSource base_, side_;
    RowDiff   diff_;
    Change    change_;
    bool      more_ = false;
};

inline uint64_t endOf(const Change& change) { return change.base_row + change.removed.size(); }
inline bool onlyChangesRows(const Change& change) { return change.added.size() == change.removed.size(); }

/// Whether changes that touch each other can have added one and the same row: `3 -> 4` on one side, and `4` behind `3` on the other
/// one. If both only changed rows, and rows are equal there anyway, as labels are, it is no sign of that.
inline bool mayShareRow(const Change& a, const Change& b) {
    if (endOf(a) != b.base_row && endOf(b) != a.base_row) return false;
    bool repeated = false;
    const auto hashes = [&repeated](std::initializer_list<const std::vector<RowBytes>*> lists) {
        std::unordered_set<uint64_t> set;
        for (const auto* rows : lists)
            for (const RowBytes& row : *rows) repeated |= !set.insert(row.hash).second;
        return set;
    };
    const auto added = hashes({&a.added});
    hashes({&b.added});
    hashes({&a.removed, &b.removed});
    return !(repeated && onlyChangesRows(a) && onlyChangesRows(b)) &&
           std::any_of(b.added.begin(), b.added.end(), [&added](const RowBytes& row) { return added.contains(row.hash); });
}

/// Whether both changes cannot be made: they change the same row, or both add rows at the same place, which has no order.
inline bool collide(const Change& a, const Change& b) {
    if (endOf(a) < b.base_row || endOf(b) < a.base_row) return false;
    if (endOf(a) > b.base_row && endOf(b) > a.base_row) return true;
    return (a.added.size() > a.removed.size() && b.added.size() > b.removed.size()) || mayShareRow(a, b);
}

/// The rows that `changes` make of the base rows, which start with row `begin`.
inline std::vector<RowBytes> applied(const std::vector<RowBytes>& base, uint64_t begin, std::vector<Change> changes) {
    std::vector<RowBytes> rows;
    uint64_t at = begin;
    const auto copyUntil = [&](uint64_t end) {
        for (; at < end; ++at) rows.push_back(base[static_cast<size_t>(at - begin)]);
    };
    for (Change& change : changes) {
        copyUntil(change.base_row);
        rows.insert(rows.end(), std::make_move_iterator(change.added.begin()), std::make_move_iterator(change.added.end()));
        at = endOf(change);
    }
    copyUntil(begin + base.size());
    return rows;
}

inline void addRowConflict(Merge& merge, RowPacker& packer, uint64_t begin, std::span<const RowBytes> base, std::span<const RowBytes> ours,
                           std::span<const RowBytes> theirs) {
    const auto pointers = [](std::span<const RowBytes> rows) {
        std::vector<const RowBytes*> out;
        for (const RowBytes& row : rows) out.push_back(&row);
        return out;
    };
    std::vector<size_t> columns = differingColumns(pointers(base), pointers(ours), packer);
    for (const size_t column : differingColumns(pointers(base), pointers(theirs), packer)) columns.push_back(column);
    std::sort(columns.begin(), columns.end());
    columns.erase(std::unique(columns.begin(), columns.end()), columns.end());
    const std::vector<size_t> all = allColumns(packer.layout());

    std::string text = base.empty() ? "rows added before row " + std::to_string(begin)
                                    : base.size() == 1 ? "row " + std::to_string(begin)
                                    : "rows " + std::to_string(begin) + ".." + std::to_string(begin + base.size() - 1);
    std::string json = "{\"kind\":\"rows\",\"base_start\":" + std::to_string(begin) + ",\"base_len\":" + std::to_string(base.size()) +
                       ",\"ours_len\":" + std::to_string(ours.size()) + ",\"theirs_len\":" + std::to_string(theirs.size());
    for (const auto& [name, rows] : {std::pair("base", &base), std::pair("ours", &ours), std::pair("theirs", &theirs)}) {
        constexpr size_t SHOWN = 5, IN_JSON = 100;
        std::string list;
        for (size_t i = 0; i < std::min(rows->size(), IN_JSON); ++i) {
            if (i < SHOWN) text += std::string("\n  ") + name + ":" + std::string(7 - std::string(name).size(), ' ') + cellsAsText(packer.unpack((*rows)[i]), columns);
            list += (list.empty() ? "" : ",") + cellsAsJson(packer.unpack((*rows)[i]), all);
        }
        if (rows->empty()) text += std::string("\n  ") + name + ":" + std::string(7 - std::string(name).size(), ' ') + "no rows";
        if (rows->size() > SHOWN) text += "\n  ... " + std::to_string(rows->size() - SHOWN) + " more rows of " + name;
        json += std::string(",\"") + name + "\":[" + list + "]";
    }
    merge.conflicts.push_back({text, json + "}"});
}

/// Passes the merged rows to write(row).
/// @param memory  see RowDiff
template<typename Write>
void mergeRows(Merge& merge, Write&& write, size_t memory = RowDiff::MEMORY) {
    RowSource base(merge.base);
    Side ours(merge.base, merge.ours, memory), theirs(merge.base, merge.theirs, memory);
    RowBytes row;
    const auto put = [&](const RowBytes& r) {
        write(r);
        ++merge.rows;
    };
    const auto copyUntil = [&](uint64_t end) {
        while (base.position() < end && base.next(row)) put(row);
    };
    const auto take = [&](Side& side, uint64_t& count) {
        copyUntil(side.next()->base_row);
        for (const RowBytes& r : side.next()->added) put(r);
        while (base.position() < endOf(*side.next()) && base.next(row)) {}
        count += !side.next()->goes_on;
        side.pop();
    };
    while (ours.next() || theirs.next()) {
        const Change *a = ours.next(), *b = theirs.next();
        if (a && b) {
            if (endOf(*b) >= a->base_row) ours.completeChange();
            if (endOf(*a) >= b->base_row) theirs.completeChange();
        }
        if (!a || !b || !collide(*a, *b)) {
            if (a && (!b || endOf(*a) <= b->base_row)) {
                take(ours, merge.from_ours);
            } else {
                take(theirs, merge.from_theirs);
                merge.like_ours = false;
            }
            continue;
        }
        // All changes of both sides that collide with one of the other side
        std::vector<Change> mine, other;
        const uint64_t begin = std::min(a->base_row, b->base_row);
        uint64_t end = begin;
        bool row_by_row = true;   // if rows were only changed, and none inserted or deleted
        const auto add = [&](Side& side, std::vector<Change>& changes, const std::vector<Change>& others) {
            side.completeChange();
            const Change& change = changes.emplace_back(side.take());
            row_by_row &= onlyChangesRows(change) && (others.empty() || !mayShareRow(change, others.back()));
            end = std::max(end, endOf(change));
        };
        add(ours, mine, other);
        add(theirs, other, mine);
        for (bool more = true; more;) {
            more = false;
            if (ours.next() && (ours.next()->base_row < end || collide(*ours.next(), other.back()))) more = true, add(ours, mine, other);
            if (theirs.next() && (theirs.next()->base_row < end || collide(*theirs.next(), mine.back()))) more = true, add(theirs, other, mine);
        }
        copyUntil(begin);
        std::vector<RowBytes> rows;
        while (base.position() < end && base.next(row)) rows.push_back(row);
        const std::vector<RowBytes> as_ours = applied(rows, begin, std::move(mine)), as_theirs = applied(rows, begin, std::move(other));

        // Each row is decided for itself, or all are decided together.
        const size_t step = row_by_row ? 1 : std::max({rows.size(), as_ours.size(), as_theirs.size(), size_t{1}});
        bool from_ours = false, from_theirs = false;
        for (size_t i = 0; i < std::max({rows.size(), as_ours.size(), as_theirs.size()}); i += step) {
            const auto part = [&](const std::vector<RowBytes>& all) {
                const size_t first = std::min(i, all.size());
                return std::span(all).subspan(first, std::min(step, all.size() - first));
            };
            const std::span<const RowBytes> before = part(rows), o = part(as_ours), t = part(as_theirs);
            const bool same = std::ranges::equal(o, t), by_ours = !std::ranges::equal(o, before), by_theirs = !std::ranges::equal(t, before);
            const bool conflict = !same && by_ours && by_theirs;
            if (conflict) addRowConflict(merge, base.packer(), begin + i, before, o, t);
            const bool take_theirs = conflict ? merge.prefer == Prefer::THEIRS : !by_ours && by_theirs;
            for (const RowBytes& r : take_theirs ? t : o) put(r);
            (take_theirs ? from_theirs : from_ours) |= !same || by_ours;
        }
        merge.from_ours += from_ours;
        merge.from_theirs += from_theirs;
        if (from_theirs) merge.like_ours = false;
    }
    copyUntil(UINT64_MAX);
}

inline bool sameRows(const std::string& path_a, const std::string& path_b) {
    const uint64_t first = rowsInEqualPackets(path_a, path_b);
    RowSource a(path_a, {}, first), b(path_b, {}, first);
    if (a.reader().rowCount() != b.reader().rowCount()) return false;
    RowBytes row_a, row_b;
    while (a.next(row_a) && b.next(row_b)) if (!(row_a == row_b)) return false;
    return true;
}

/// Metadata of a file for another layout: the attributes follow the names of their columns.
inline bcsv::Metadata forLayout(const bcsv::Metadata& metadata, const bcsv::Layout& from, const bcsv::Layout& to) {
    std::vector<size_t> sources;
    const auto& names = from.data()->columnNames();
    for (size_t i = 0; i < to.columnCount(); ++i) {
        const auto at = std::find(names.begin(), names.end(), to.columnName(i));
        sources.push_back(at == names.end() ? SIZE_MAX : static_cast<size_t>(at - names.begin()));
    }
    return metadata.selectColumns(sources);
}

// ── Files ───────────────────────────────────────────────────────────

/// Writes the merged file to `out`. It is not written if there is a conflict that is not decided, or if it is ours and stays as it is.
inline void mergeFiles(Merge& merge, const std::string& out) {
    namespace fs = std::filesystem;
    if (fs::file_size(merge.base) == 0) {   // git: both sides added the file
        merge.conflicts.push_back({"there is no common version: both sides added the file", "{\"kind\":\"no base\"}"});
        if (!merge.decided() && !merge.keep_ours) return;
        merge.base = merge.prefer == Prefer::THEIRS ? merge.ours : merge.theirs;   // so that the other side has all the changes
    }
    bcsv::detail::StoredFile base = openStored(merge.base, "BASE"), ours = openStored(merge.ours, "OURS"), theirs = openStored(merge.theirs, "THEIRS");
    for (const auto& [name, file] : {std::pair("OURS", &ours), std::pair("THEIRS", &theirs)})
        if (mayLackRows(*file))
            throw std::runtime_error(std::string(name) + " was cut off, like an interrupted recording. Rows that are missing at its end would count as "
                                     "deleted. If none are, bcsvRepair --in-place completes it");
    for (auto* file : {&base, &ours, &theirs}) file->stream.close();   // Windows does not replace an open file

    // Columns: rows can be merged if all have the same. Else the side that changed them is taken, if the other one left the rows alone.
    const std::string* rows_from = nullptr;
    const bool by_rows = base.layout == ours.layout && base.layout == theirs.layout;
    if (!by_rows) {
        if (theirs.layout == base.layout && sameRows(merge.base, merge.theirs))    rows_from = &merge.ours;
        else if (ours.layout == base.layout && sameRows(merge.base, merge.ours))   rows_from = &merge.theirs;
        else if (ours.layout == theirs.layout && sameRows(merge.ours, merge.theirs)) rows_from = &merge.ours;
        else {
            merge.conflicts.push_back({"columns: one side changed the columns and the other side the rows, or both the columns", "{\"kind\":\"columns\"}"});
            rows_from = merge.prefer == Prefer::THEIRS ? &merge.theirs : &merge.ours;
        }
    }
    const bool columns_of_theirs = rows_from == &merge.theirs;
    const bcsv::Layout& layout = columns_of_theirs ? theirs.layout : ours.layout;
    if (columns_of_theirs) merge.like_ours = false;

    const auto mergeSection = [&](const char* name, const auto& metadataOf) {
        return mergeMetadata(merge, name, forLayout(metadataOf(base), base.layout, layout), forLayout(metadataOf(ours), ours.layout, layout),
                             forLayout(metadataOf(theirs), theirs.layout, layout));
    };
    bcsv::Metadata header = mergeSection("header", [](const auto& file) -> const bcsv::Metadata& { return file.header.metadata(); });
    bcsv::Metadata footer = mergeSection("footer", [](const auto& file) -> const bcsv::Metadata& { return file.footer.metadata(); });
    for (const auto& [key, value] : bcsv::Metadata(header)) {
        if (!footer.find(key)) continue;   // one side has it in the header, the other one in the footer
        addMetadataConflict(merge, "header and footer", key, std::nullopt, value, *footer.find(key));
        const bool ours_in_header = ours.header.metadata().find(key) != nullptr;
        if (ours_in_header == (merge.prefer != Prefer::THEIRS)) footer.erase(key);
        else                                                    header.erase(key);
    }

    RowPacker packer(layout, allColumns(layout));
    const auto rowsTo = [&](const auto& write) {
        if (by_rows) return mergeRows(merge, write);
        RowSource source(*rows_from);
        for (RowBytes row; source.next(row); ++merge.rows) write(row);
    };
    if (merge.dry_run) return rowsTo([](const RowBytes&) {});
    writeViaTemp(out, [&](const fs::path& path) {
        writeLike(ours.header, layout, std::nullopt, path.string(),
                  [&](auto& writer) {
                      writer.setMetadata(header);
                      writer.setFooterMetadata(footer);
                  },
                  [&](auto& writer) { rowsTo([&](const RowBytes& row) { writer.write(packer.unpack(row)); }); });
        return (merge.decided() || merge.keep_ours) && !(out == merge.ours && merge.like_ours);
    });
}

} // namespace bcsv_cli
