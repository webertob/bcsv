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
 * RowDiff reads both files once from front to back and holds at most `window` rows of each.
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
    RowSource(const std::string& path, std::vector<size_t> columns = {}, uint64_t first = 0) : position_(first), first_(first) {
        if (!reader_.open(path)) throw std::runtime_error(path + ": " + reader_.getErrorMsg());
        if (columns.empty()) {
            columns.resize(reader_.layout().columnCount());
            for (size_t i = 0; i < columns.size(); ++i) columns[i] = i;
        }
        packer_ = std::make_unique<RowPacker>(reader_.layout(), columns);
    }

    const bcsv::ReaderDirectAccess<bcsv::Layout>& reader() const { return reader_; }
    RowPacker& packer() { return *packer_; }
    /// The number of the row that next() gives.
    uint64_t position() const { return position_; }

    /// Go to the next row, reader().row().
    bool advance() {
        if (first_ == 0) {
            if (!reader_.readNext()) return false;
        } else if (position_ >= reader_.rowCount()) {
            return false;
        } else if (!reader_.read(position_)) {
            throw std::runtime_error(reader_.filePath().string() + ": " + reader_.getErrorMsg());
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
};

/**
 * The differences between two files as a sequence of changes.
 *
 * Where the files differ it looks for the nearest row that both have, and goes on there. If there is none within `window`
 * rows, these rows become one change, and the next change starts right behind them. That is a longer way than necessary from
 * one file to the other if more than `window` rows were inserted or moved, but never a wrong one.
 */
class RowDiff {
public:
    RowDiff(RowSource& base, RowSource& changed, size_t window) : base_(base), changed_(changed), window_(window) {}

    /// The next change; false after the last one. The equal rows before it are passed to onEqual(row) first.
    template<typename OnEqual>
    bool next(Change& change, OnEqual&& onEqual) {
        while (base_.fill(1) && changed_.fill(1) && base_[0] == changed_[0]) {
            onEqual(base_[0]);
            base_.drop();
            changed_.drop();
        }
        const auto [removed, added] = distance();
        change.base_row = base_.position();
        change.new_row = changed_.position();
        change.removed = base_.take(removed);
        change.added = changed_.take(added);
        return removed + added > 0;
    }

private:
    /// The next rows of a file.
    class Lookahead {
    public:
        explicit Lookahead(RowSource& source) : source_(source) {}
        /// Whether there are at least `count` more rows.
        bool fill(size_t count) {
            while (rows_.size() < count) {
                RowBytes row;
                if (!source_.next(row)) return false;
                rows_.push_back(std::move(row));
            }
            return true;
        }
        const RowBytes& operator[](size_t i) const { return rows_[i]; }
        size_t size() const { return rows_.size(); }
        uint64_t position() const { return source_.position() - rows_.size(); }
        void drop() { rows_.pop_front(); }
        std::vector<RowBytes> take(size_t count) {
            const auto end = rows_.begin() + static_cast<std::ptrdiff_t>(count);
            std::vector<RowBytes> taken(std::make_move_iterator(rows_.begin()), std::make_move_iterator(end));
            rows_.erase(rows_.begin(), end);
            return taken;
        }

    private:
        RowSource& source_;
        std::deque<RowBytes> rows_;
    };

    /// How many rows to take from both until they go on with the same row.
    std::pair<size_t, size_t> distance() {
        std::unordered_map<uint64_t, size_t> in_base, in_changed;   // the first row with a hash
        if (base_.fill(1) && changed_.fill(1)) {
            for (size_t i = 0; i < window_; ++i) {
                const bool more_base = base_.fill(i + 1), more_changed = changed_.fill(i + 1);
                if (!more_base && !more_changed) break;
                if (more_base) in_base.try_emplace(base_[i].hash, i);
                if (more_changed) in_changed.try_emplace(changed_[i].hash, i);
                std::pair<size_t, size_t> best;
                size_t longest = 0;
                const auto consider = [&](size_t at_base, size_t at_changed) {
                    const size_t length = equalRows(at_base, at_changed);
                    if (length > longest || (length == longest && length > 0 && at_base + at_changed < best.first + best.second)) {
                        longest = length;
                        best = {at_base, at_changed};
                    }
                };
                if (more_changed) if (const auto at = in_base.find(changed_[i].hash); at != in_base.end()) consider(at->second, i);
                if (more_base) if (const auto at = in_changed.find(base_[i].hash); at != in_changed.end()) consider(i, at->second);
                if (longest > 0) return best;
            }
        }
        base_.fill(window_);
        changed_.fill(window_);
        return {std::min(base_.size(), window_), std::min(changed_.size(), window_)};
    }

    /// The number of equal rows from there on, as far as it matters: one equal row can be chance.
    size_t equalRows(size_t at_base, size_t at_changed) {
        constexpr size_t ENOUGH = 8;
        size_t count = 0;
        while (count < ENOUGH && base_.fill(at_base + count + 1) && changed_.fill(at_changed + count + 1) &&
               base_[at_base + count] == changed_[at_changed + count]) ++count;
        return count;
    }

    Lookahead base_, changed_;
    size_t    window_;
};

} // namespace bcsv_cli
