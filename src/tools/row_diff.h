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
 * @file row_diff.h
 * @brief Which rows differ between two files: bcsvCompare --diff and bcsvMerge.
 *
 * RowDiff reads both files once from front to back, and holds only the rows in which they differ.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_common.h"

namespace bcsv_cli {

/// A row as bytes of the flat codec. They are equal if and only if all values are, bit by bit: 0.0 is not -0.0.
struct RowBytes {
    uint64_t    hash = 0;
    std::string bytes;
    bool operator==(const RowBytes& other) const { return hash == other.hash && bytes == other.bytes; }
};

/// Turns rows into bytes and back; with fewer columns than the row has, of only those.
class RowPacker {
public:
    RowPacker(const bcsv::Layout& source, const std::vector<size_t>& columns) : columns_(columns) {
        for (const size_t column : columns) layout_.addColumn({source.columnName(column), source.columnType(column)});
        whole_ = columns.size() == source.columnCount() && std::is_sorted(columns.begin(), columns.end());
        row_ = bcsv::Row(layout_);
        codec_.setup(row_.layout());
    }
    RowPacker(const RowPacker&) = delete;
    RowPacker& operator=(const RowPacker&) = delete;

    const bcsv::Layout& layout() const { return layout_; }

    void pack(const bcsv::Row& row, RowBytes& packed) {
        if (!whole_) {
            for (size_t i = 0; i < columns_.size(); ++i) {
                if (layout_.columnType(i) == bcsv::ColumnType::VOID) continue;
                row.visitConst(columns_[i], [&](size_t, const auto& value) { row_.set(i, value); });
            }
        }
        buffer_.clear();
        const auto bytes = codec_.serialize(whole_ ? row : row_, buffer_);
        packed.bytes.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        packed.hash = bcsv::Checksum::compute(bytes.data(), bytes.size());
    }

    /// The row is valid until the next call.
    const bcsv::Row& unpack(const RowBytes& packed) {
        codec_.deserialize(std::as_bytes(std::span(packed.bytes)), row_);
        return row_;
    }

private:
    std::vector<size_t> columns_;
    bcsv::Layout        layout_;
    bool                whole_ = false;
    bcsv::Row           row_{bcsv::Layout()};
    bcsv::RowCodecFlat001<bcsv::Layout> codec_;
    bcsv::ByteBuffer    buffer_;
};

/// The rows of a file, one after the other.
class RowSource {
public:
    /// @param columns  the columns to read; empty: all
    /// @param first    the first row to read
    explicit RowSource(const std::string& path, const std::vector<size_t>& columns = {}, uint64_t first = 0) : position_(first), first_(first) {
        if (!reader_.open(path)) throw std::runtime_error(errorIn(path, reader_.getErrorMsg()));
        packer_ = std::make_unique<RowPacker>(reader_.layout(), columns.empty() ? allColumns(reader_.layout()) : columns);
    }

    const bcsv::ReaderDirectAccess<bcsv::Layout>& reader() const { return reader_; }
    RowPacker& packer() { return *packer_; }
    /// The number of the row that next() gives.
    uint64_t position() const { return position_; }

    /// Go to the next row, reader().row(). Errors name the file.
    bool advance() {
        try {
            if (first_ == 0) {
                if (!reader_.readNext()) return false;
            } else if (position_ >= reader_.rowCount()) {
                return false;
            } else if (!reader_.read(position_)) {
                throw std::runtime_error(reader_.getErrorMsg());
            }
        } catch (const std::exception& e) {
            throw std::runtime_error(errorIn(reader_.filePath().string(), e.what()));
        }
        ++position_;
        return true;
    }
    bool next(RowBytes& row) {
        if (!advance()) return false;
        packer_->pack(reader_.row(), row);
        return true;
    }

private:
    bcsv::ReaderDirectAccess<bcsv::Layout> reader_;
    std::unique_ptr<RowPacker> packer_;
    uint64_t position_, first_;
};

/// The number of rows at the start of two files that are equal because the packets that hold them have the same bytes. They
/// need not be decoded: files that differ in their metadata or at their end are compared as fast as they can be read.
inline uint64_t rowsInEqualPackets(const std::string& path_a, const std::string& path_b) {
    bcsv::detail::StoredFile a(path_a), b(path_b);
    const auto& index_a = a.footer.packetIndex();
    const auto& index_b = b.footer.packetIndex();
    if (index_a.empty() || index_b.empty() || a.rowCodec() != b.rowCodec() || a.fileCodec() != b.fileCodec() ||
        a.layout.columnTypes() != b.layout.columnTypes()) {
        return 0;
    }
    const uint64_t start_a = a.header.headerSize(), start_b = b.header.headerSize();
    const uint64_t size = std::min(a.end - start_a, b.end - start_b);
    a.stream.seekg(static_cast<std::streamoff>(start_a));
    b.stream.seekg(static_cast<std::streamoff>(start_b));
    std::vector<char> block_a(1024 * 1024), block_b(block_a.size());
    uint64_t equal = 0;
    while (equal < size) {
        const auto count = static_cast<size_t>(std::min<uint64_t>(block_a.size(), size - equal));
        if (!a.stream.read(block_a.data(), static_cast<std::streamsize>(count)) ||
            !b.stream.read(block_b.data(), static_cast<std::streamsize>(count))) break;
        if (std::memcmp(block_a.data(), block_b.data(), count) != 0) {
            equal += static_cast<uint64_t>(std::mismatch(block_a.begin(), block_a.begin() + static_cast<std::ptrdiff_t>(count), block_b.begin()).first - block_a.begin());
            break;
        }
        equal += count;
    }
    size_t packets = 0;
    const auto endOf = [&](size_t packet) { return (packet + 1 < index_a.size() ? index_a[packet + 1].byte_offset : a.end) - start_a; };
    while (packets < index_a.size() && endOf(packets) <= equal) ++packets;
    return packets == index_a.size() ? a.footer.rowCount() : index_a[packets].first_row;
}

/// The rows [base_row, base_row + removed.size()) of the base file are replaced by `added`, which are the
/// rows from new_row on of the other file.
struct Change {
    uint64_t base_row = 0, new_row = 0;
    std::vector<RowBytes> removed, added;
    bool goes_on = false;   ///< the next change starts right behind this one: one file has ended, and the rest comes in pieces
    bool open = false;      ///< both files go on behind it, but no row that both have was found: RowDiff::MEMORY was used up
};

/**
 * The differences between two files as a sequence of changes.
 *
 * From the first row that differs on it looks for the shortest way from one file to the other (Myers 1986, as git does), until
 * STRONG equal rows follow each other. If that takes too many steps, as after the insertion of many rows, it goes in one step to
 * the nearest place where both files have the same rows again. It holds the rows up to there, at most MEMORY bytes of them.
 */
class RowDiff {
public:
    static constexpr size_t MEMORY = 256 * 1024 * 1024;   ///< about 600000 rows of 100 bytes in each file

    RowDiff(RowSource& base, RowSource& changed, size_t memory = MEMORY) : base_(base), changed_(changed), memory_(memory) {}

    /// The next change; false after the last one. The equal rows before it are passed to onEqual(row) first.
    template<typename OnEqual>
    bool next(Change& change, OnEqual&& onEqual) {
        while (base_.fill(1) && changed_.fill(1) && base_[0] == changed_[0]) {
            onEqual(base_[0]);
            base_.drop();
            changed_.drop();
        }
        if (steps_.empty()) findSteps();
        if (steps_.empty()) return false;
        const Step step = steps_.front();
        steps_.pop_front();
        change = {base_.position(), changed_.position(), base_.take(step.removed), changed_.take(step.added), step.goes_on, step.open};
        return true;
    }

private:
    static constexpr size_t STRONG = 64;      // that many equal rows are no chance
    static constexpr size_t MAX_STEPS = 128;  // rows to remove or to add on the shortest way; the time goes by its square
    static constexpr size_t PIECE = 1024;

    /// A change whose rows are not taken yet.
    struct Step {
        size_t removed = 0, added = 0;
        bool   goes_on = false, open = false;
        size_t equal = 0;   ///< rows that follow
    };

    /// The next rows of a file.
    class Lookahead {
    public:
        explicit Lookahead(RowSource& source) : source_(source) {}
        /// Whether there are at least `count` more rows.
        bool fill(size_t count) {
            while (rows_.size() < count && !ended_) {
                RowBytes row;
                ended_ = !source_.next(row);
                if (ended_) break;
                memory_ += needs(row);
                rows_.push_back(std::move(row));
            }
            return rows_.size() >= count;
        }
        const RowBytes& operator[](size_t i) const { return rows_[i]; }
        size_t size() const { return rows_.size(); }
        size_t memory() const { return memory_; }
        uint64_t position() const { return source_.position() - rows_.size(); }
        void drop() {
            memory_ -= needs(rows_.front());
            rows_.pop_front();
        }
        std::vector<RowBytes> take(size_t count) {
            std::vector<RowBytes> taken;
            for (; count > 0; --count) {
                memory_ -= needs(rows_.front());
                taken.push_back(std::move(rows_.front()));
                rows_.pop_front();
            }
            return taken;
        }

    private:
        static size_t needs(const RowBytes& row) { return row.bytes.size() + 120; }   // with its entry in goFar()

        RowSource& source_;
        std::deque<RowBytes> rows_;
        size_t memory_ = 0;
        bool   ended_ = false;
    };

    bool same(size_t in_base, size_t in_changed) {
        return base_.fill(in_base + 1) && changed_.fill(in_changed + 1) && base_[in_base].hash == changed_[in_changed].hash;
    }
    bool atEnd(size_t in_base, size_t in_changed) { return !base_.fill(in_base + 1) && !changed_.fill(in_changed + 1); }
    bool memoryIsUsedUp() const { return base_.memory() + changed_.memory() > memory_; }

    void findSteps() {
        if (!base_.fill(1) || !changed_.fill(1)) {
            base_.fill(PIECE);
            changed_.fill(PIECE);
            const size_t removed = std::min(base_.size(), PIECE), added = std::min(changed_.size(), PIECE);
            if (removed + added > 0) steps_.push_back({removed, added, base_.fill(PIECE + 1) || changed_.fill(PIECE + 1)});
            return;
        }
        std::deque<Step> part;   // of the way, if it is too long
        size_t equal = 0;
        if (goShortestWay(part, equal)) return;
        const bool similar = equal > MAX_STEPS / 8;   // many small changes, and not one large one
        if (similar && base_.position() < searched_to_) steps_ = std::move(part);
        else if (!goFar(similar)) steps_ = std::move(part);
    }

    /// The shortest way to STRONG equal rows or to the end of both files. False if it has more than MAX_STEPS steps; then the
    /// part of it that came farthest, up to its last equal row, is in `part`, and the number of its equal rows in `equal`.
    bool goShortestWay(std::deque<Step>& part, size_t& equal) {
        // reach[steps][k]: how many rows of the base file are passed with that many steps if k more of them than of the other
        // one are, or NONE. Index 0 is k = -steps - 1, so that both neighbours of each k exist.
        constexpr int NONE = -1;
        std::vector<std::vector<int>> reach{{NONE, 0, NONE}};
        const auto before = [&](int steps, int k) {   // the step to k, without the equal rows behind it: {passed, removed}
            const std::vector<int>& from = reach[static_cast<size_t>(steps) - 1];
            const auto at = [&](int i) { return i < 0 || i >= static_cast<int>(from.size()) ? NONE : from[static_cast<size_t>(i)]; };
            int by_removing = at(k - 1 + steps), by_adding = at(k + 1 + steps);
            if (by_removing != NONE) by_removing = base_.fill(static_cast<size_t>(by_removing) + 1) ? by_removing + 1 : NONE;
            if (by_adding != NONE && !changed_.fill(static_cast<size_t>(by_adding - k))) by_adding = NONE;
            return std::pair(std::max(by_removing, by_adding), by_removing > by_adding);
        };
        int steps = 0, k_end = 0;
        bool arrived = false;
        while (!arrived && steps < static_cast<int>(MAX_STEPS) && !memoryIsUsedUp()) {
            ++steps;
            reach.emplace_back(static_cast<size_t>(2 * steps + 3), NONE);
            int farthest = -1;
            for (int k = -steps; k <= steps && !arrived; k += 2) {
                int passed = before(steps, k).first;
                if (passed == NONE) continue;
                const int start = passed;
                while (passed - start < static_cast<int>(STRONG) && same(static_cast<size_t>(passed), static_cast<size_t>(passed - k))) ++passed;
                reach.back()[static_cast<size_t>(k + steps + 1)] = passed;
                arrived = passed - start == static_cast<int>(STRONG) || atEnd(static_cast<size_t>(passed), static_cast<size_t>(passed - k));
                if (arrived || 2 * passed - k > farthest) {
                    farthest = 2 * passed - k;
                    k_end = k;
                }
            }
            if (farthest < 0) break;
        }
        // Back to the start
        std::deque<Step>& way = arrived ? steps_ : part;
        bool separated = true;   // by equal rows from the step that follows
        for (int k = k_end, n = steps; n > 0; --n) {
            const auto [passed, removed] = before(n, k);
            const int equal_rows = reach[static_cast<size_t>(n)][static_cast<size_t>(k + n + 1)] - passed;
            equal += static_cast<size_t>(equal_rows);
            if (equal_rows > 0) separated = true;
            if (arrived || equal > 0) {
                if (separated) {
                    way.push_front({});
                    way.front().equal = static_cast<size_t>(equal_rows);
                }
                separated = false;
                ++(removed ? way.front().removed : way.front().added);
            }
            k += removed ? -1 : 1;
        }
        joinSteps(way);
        return arrived;
    }

    /// Where rows are alike it is not clear which of them was added or removed. If it can as well be one right behind the change
    /// before, both are one change, as in git: a row that got the value of its neighbour was changed there, and nowhere else.
    void joinSteps(std::deque<Step>& way) {
        size_t in_base = 0, in_changed = 0;   // where the step starts
        for (size_t i = 0; i + 1 < way.size();) {
            Step &step = way[i], &next = way[i + 1];
            const size_t next_base = in_base + step.removed + step.equal, next_changed = in_changed + step.added + step.equal;
            const Lookahead& rows = next.added > 0 ? changed_ : base_;
            const size_t at = next.added > 0 ? next_changed : next_base, count = next.added + next.removed;
            bool movable = next.added == 0 || next.removed == 0;
            for (size_t n = 1; movable && n <= step.equal; ++n) movable = rows[at - n].hash == rows[at + count - n].hash;
            if (movable) {
                step = {step.removed + next.removed, step.added + next.added, false, false, step.equal + next.equal};
                way.erase(way.begin() + static_cast<std::ptrdiff_t>(i) + 1);
            } else {
                in_base = next_base;
                in_changed = next_changed;
                ++i;
            }
        }
    }

    /// One step to the nearest place where both files go on with the same rows, or over everything that is held if there is
    /// none. @param strong  only if there are STRONG equal rows, else false
    bool goFar(bool strong) {
        std::unordered_map<uint64_t, size_t> in_base, in_changed;   // the first row with a hash
        Step best;
        size_t longest = 0, rows = 0, limit = strong ? 64 * PIECE : SIZE_MAX;
        bool full = false;
        for (; rows < limit && longest < STRONG && !full && !atEnd(rows, rows); ++rows) {
            const auto consider = [&](size_t at_base, size_t at_changed) {
                size_t length = 0;
                while (length < STRONG && same(at_base + length, at_changed + length)) ++length;
                if (atEnd(at_base + length, at_changed + length)) length = STRONG;
                if (length <= longest) return;
                longest = length;
                best = {at_base, at_changed};
                limit = std::min(limit, (rows + PIECE) * STRONG / length);   // the longer, the less it can be chance
            };
            if (base_.fill(rows + 1)) in_base.try_emplace(base_[rows].hash, rows);
            if (changed_.fill(rows + 1)) {
                in_changed.try_emplace(changed_[rows].hash, rows);
                if (const auto at = in_base.find(changed_[rows].hash); at != in_base.end()) consider(at->second, rows);
            }
            if (base_.fill(rows + 1))
                if (const auto at = in_changed.find(base_[rows].hash); at != in_changed.end()) consider(rows, at->second);
            full = memoryIsUsedUp() && rows + 1 >= std::max(base_.size(), changed_.size());   // all that is held is compared
        }
        if (strong && longest < STRONG) {
            searched_to_ = base_.position() + rows / 2;
            return false;
        }
        if (longest == 0) {
            const bool more_base = base_.fill(rows + 1), more_changed = changed_.fill(rows + 1);
            best = {std::min(base_.size(), rows), std::min(changed_.size(), rows), more_base != more_changed, more_base && more_changed};
        }
        steps_.push_back(best);
        return true;
    }

    Lookahead        base_, changed_;
    size_t           memory_;
    std::deque<Step> steps_;
    uint64_t         searched_to_ = 0;   ///< up to this row of the base file goFar() has found no STRONG equal rows
};

} // namespace bcsv_cli
