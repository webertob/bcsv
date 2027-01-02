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
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "alignment.h"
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
 * From the first row that differs on, the next rows of both files are aligned. The window of rows starts small, and doubles until
 * the alignment is sure to be right whatever follows. So work and memory go by the size of a change, not of the files. If MEMORY
 * bytes of rows are not enough, they are one change: a longer way than necessary from one file to the other, but never a wrong one.
 */
class RowDiff {
public:
    static constexpr size_t MEMORY = 256 * 1024 * 1024;   ///< about 600000 rows of 100 bytes in each file

    RowDiff(RowSource& base, RowSource& changed, size_t memory = MEMORY) : base_(base), changed_(changed), memory_(memory) {}

    /// The next change; false after the last one. The equal rows before it are passed to onEqual(row) first.
    template<typename OnEqual>
    bool next(Change& change, OnEqual&& onEqual) {
        for (;;) {
            while ((equal_ > 0 || steps_.empty()) && base_.fill(1) && changed_.fill(1)) {
                if (!(base_[0] == changed_[0])) {
                    if (equal_ > 0) steps_.clear();   // two rows with the same hash
                    break;
                }
                onEqual(base_[0]);
                base_.drop();
                changed_.drop();
                if (equal_ > 0) --equal_;
            }
            equal_ = 0;
            if (steps_.empty()) findSteps();
            if (steps_.empty()) return false;
            const Step step = steps_.front();
            steps_.pop_front();
            equal_ = step.equal;
            if (step.removed + step.added == 0) continue;
            change = {base_.position(), changed_.position(), base_.take(step.removed), changed_.take(step.added), step.goes_on, step.open};
            return true;
        }
    }

private:
    struct Step : AlignmentStep {
        bool goes_on = false, open = false;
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
        uint64_t rowsLeft() const { return source_.reader().rowCount() - position(); }
        std::vector<uint64_t> hashes(size_t most) const {
            std::vector<uint64_t> hashes(std::min(most, rows_.size()));
            for (size_t i = 0; i < hashes.size(); ++i) hashes[i] = rows_[i].hash;
            return hashes;
        }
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
        static size_t needs(const RowBytes& row) { return row.bytes.size() + 120; }   // with what the alignment needs

        RowSource& source_;
        std::deque<RowBytes> rows_;
        size_t memory_ = 0;
        bool   ended_ = false;
    };

    static constexpr size_t STRONG = 64;   ///< equal rows in a sequence are no chance, also if rows repeat

    /// The step to the place where both files go on with the same rows if only one block of rows was added, removed or replaced.
    /// The alignment can miss it where rows repeat with a period: there is no row that both have once. Empty if there is none.
    AlignmentStep findBlock(const std::vector<uint64_t>& base, const std::vector<uint64_t>& changed) const {
        constexpr size_t NONE = SIZE_MAX;
        const auto find = [](const std::vector<uint64_t>& rows, const std::vector<uint64_t>& in) {   // the first STRONG rows
            if (rows.size() < STRONG) return NONE;
            const auto at = std::search(in.begin(), in.end(), rows.begin(), rows.begin() + STRONG);
            return at == in.end() ? NONE : static_cast<size_t>(at - in.begin());
        };
        const size_t added = find(base, changed), removed = find(changed, base), size = std::min(added, removed);
        if (size == NONE) return {};
        const AlignmentStep block = added <= removed ? AlignmentStep{0, size, STRONG} : AlignmentStep{size, 0, STRONG};
        if (std::min(base.size(), changed.size()) >= size + STRONG) {
            // It may as well have been replaced, unless one file has that many rows more than the other one
            const auto at = static_cast<std::ptrdiff_t>(size);
            if (std::equal(base.begin() + at, base.begin() + at + STRONG, changed.begin() + at) &&
                changed_.rowsLeft() + block.removed != base_.rowsLeft() + block.added) return {size, size, STRONG};
        }
        return block;
    }

    /// The next steps from one file to the other. The first rows of both differ.
    void findSteps() {
        constexpr size_t PIECE = 1024, FIRST_WINDOW = 128;
        constexpr size_t WINDOW_OF_REPEATS = 128 * 1024;   // if rows repeat and many of them changed there is no end that is sure
        if (!base_.fill(1) || !changed_.fill(1)) {      // the rest of one file
            base_.fill(PIECE);
            changed_.fill(PIECE);
            const size_t removed = std::min(base_.size(), PIECE), added = std::min(changed_.size(), PIECE);
            if (removed + added > 0) steps_.push_back({{removed, added}, base_.fill(PIECE + 1) || changed_.fill(PIECE + 1)});
            return;
        }
        if (base_[0].hash == changed_[0].hash) {        // and yet they differ
            steps_.push_back({{1, 1}});
            return;
        }
        for (size_t window = FIRST_WINDOW;; window *= 2) {
            size_t rows = 0;
            while (rows < window && (rows == 0 || base_.memory() + changed_.memory() <= memory_ || rows < std::min(base_.size(), changed_.size()))) {
                ++rows;
                if (!base_.fill(rows) && !changed_.fill(rows)) break;
            }
            const bool more_base = base_.fill(rows + 1), more_changed = changed_.fill(rows + 1), full = rows < window;
            const std::vector<uint64_t> base = base_.hashes(rows), changed = changed_.hashes(rows);
            const Alignment alignment(base, changed, !more_base && !more_changed);
            const auto& steps = alignment.steps();
            const auto accept = [&](size_t count) { for (size_t i = 0; i < count; ++i) steps_.push_back({steps[i]}); };

            // One block, if the alignment needs more changes to get that far
            if (const AlignmentStep block = findBlock(base, changed); block.equal > 0) {
                size_t changes = 0, at_base = 0, at_changed = 0;
                for (size_t i = 0; i < steps.size() && (at_base < block.removed || at_changed < block.added); ++i) {
                    changes += steps[i].removed + steps[i].added;
                    at_base += steps[i].removed + steps[i].equal;
                    at_changed += steps[i].added + steps[i].equal;
                }
                if (block.removed + block.added < changes) return steps_.push_back({block});
            }
            if (!more_base && !more_changed) return accept(steps.size());
            // Up to many equal rows in a sequence the way is right
            for (size_t i = 0; i < steps.size(); ++i)
                if (steps[i].equal >= STRONG) return accept(i + 1);
            // Up to the last equal rows, or better those before the last quarter: near the end the rows that belong together can be missing
            size_t equal = 0, last = 0, a = 0;
            for (size_t i = 0; i < steps.size(); ++i) {
                equal += steps[i].equal;
                a += steps[i].removed + steps[i].equal;
                if (steps[i].equal > 0 && (last == 0 || 4 * a <= 3 * base.size())) last = i + 1;
            }
            if (alignment.isCertain() || ((rows >= WINDOW_OF_REPEATS || full) && equal > rows / 8)) return accept(last);
            if (!full) continue;
            if (more_base && more_changed) {
                steps_.push_back({{base.size(), changed.size()}, false, true});
            } else {
                accept(steps.size());
                steps_.back().goes_on = steps_.back().equal == 0;
            }
            return;
        }
    }

    Lookahead        base_, changed_;
    size_t           memory_;
    std::deque<Step> steps_;
    size_t           equal_ = 0;   ///< rows that are equal according to the last step
};

} // namespace bcsv_cli
