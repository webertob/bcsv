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
 * @file row_codec_delta003.hpp
 * @brief RowCodecDelta003 template implementations. Wire format: docs/FORMAT.md, section 7.
 */

#include "row_codec_delta003.h"
#include "../checksum.hpp"
#include "../layout.hpp"
#include "../row.hpp"
#include "../vle.hpp"

#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>
#include <tuple>

namespace bcsv {

namespace delta003_detail {

[[noreturn]] BCSV_NOINLINE inline void rejectRow(const char* reason) {
    throw std::runtime_error(std::string("RowCodecDelta003::deserialize() failed! ") + reason);
}

/// Bits of the code of a slot whose cells have the C++ type T.
template<typename T>
inline constexpr size_t CODE_BITS = std::is_same_v<T, std::string> ? 1 : delta_detail::codeBits(sizeof(T));

/// Largest vle() of a string cell or an activation: its values are below 2^22.
inline constexpr size_t MAX_VLE_BYTES = 3;

/// Writes the head of a row bit by bit.
class BitWriter {
public:
    explicit BitWriter(std::byte* dst) noexcept : dst_(dst) {}

    /// Appends the low `count` (at most 32) bits; the others must be 0.
    BCSV_ALWAYS_INLINE void put(uint32_t bits, size_t count) noexcept {
        pending_ |= uint64_t{bits} << pending_count_;
        pending_count_ += count;
        if (pending_count_ >= 32) {
            delta_detail::store(dst_, static_cast<uint32_t>(pending_));
            dst_ += sizeof(uint32_t);
            pending_ >>= 32;
            pending_count_ -= 32;
        }
    }

    /// Fills the last byte up with 0 bits.
    void finish() noexcept {
        delta_detail::writeDelta(dst_, pending_, (pending_count_ + 7) / 8);
    }

private:
    std::byte* dst_;
    uint64_t   pending_{0};
    size_t     pending_count_{0};
};

/// Reads the codes in the head of a row, which must not end before the last of them.
class BitReader {
public:
    BitReader(std::span<const std::byte> row, size_t first_bit) noexcept
        : src_(row.data() + first_bit / 8), end_(row.data() + row.size()) {
        if (const size_t skipped = first_bit % 8; skipped != 0) {
            refill();
            pending_ >>= skipped;
            pending_count_ -= skipped;
        }
    }

    template<size_t COUNT>
    BCSV_ALWAYS_INLINE size_t take() noexcept {
        static_assert(COUNT <= 8);
        if (pending_count_ < COUNT) refill();
        const uint64_t bits = pending_ & ((uint64_t{1} << COUNT) - 1);
        pending_ >>= COUNT;
        pending_count_ -= COUNT;
        return static_cast<size_t>(bits);
    }

private:
    BCSV_ALWAYS_INLINE void refill() noexcept {
        if (static_cast<size_t>(end_ - src_) >= sizeof(uint32_t)) {
            pending_ |= uint64_t{delta_detail::load<uint32_t>(src_)} << pending_count_;
            pending_count_ += 32;
            src_ += sizeof(uint32_t);
        } else {
            pending_ |= std::to_integer<uint64_t>(*src_++) << pending_count_;
            pending_count_ += 8;
        }
    }

    const std::byte* src_;
    const std::byte* end_;
    uint64_t         pending_{0};
    size_t           pending_count_{0};
};

// ── SlotList ────────────────────────────────────────────────────────────────

inline void SlotList::clear() noexcept {
    slots.clear();
    count = {};
    code_bits = 0;
    max_cell_bytes = 0;
}

inline void SlotList::append(const Slot& slot) {
    const bool is_string = slot.type == ColumnType::STRING;
    slots.push_back(slot);
    ++count[static_cast<size_t>(slot.type)];
    code_bits      += is_string ? CODE_BITS<std::string> : delta_detail::codeBits(sizeOf(slot.type));
    max_cell_bytes += is_string ? MAX_VLE_BYTES : sizeOf(slot.type);
}

inline void SlotList::insert(const SlotList& other) {
    const auto middle = slots.insert(slots.end(), other.slots.begin(), other.slots.end());
    std::inplace_merge(slots.begin(), middle, slots.end(),
                       [](const Slot& a, const Slot& b) { return a.index < b.index; });
    for (size_t type = 0; type < count.size(); ++type) count[type] += other.count[type];
    code_bits      += other.code_bits;
    max_cell_bytes += other.max_cell_bytes;
}

/// All slots of `other` must be in the list.
inline void SlotList::erase(const SlotList& other) {
    auto erased = other.slots.begin();
    auto kept   = slots.begin();
    for (const Slot& slot : slots) {
        if (erased != other.slots.end() && erased->index == slot.index) ++erased;
        else *kept++ = slot;
    }
    slots.erase(kept, slots.end());
    for (size_t type = 0; type < count.size(); ++type) count[type] -= other.count[type];
    code_bits      -= other.code_bits;
    max_cell_bytes -= other.max_cell_bytes;
}

inline std::span<const Slot> SlotList::strings() const noexcept {
    return std::span(slots).last(count[static_cast<size_t>(ColumnType::STRING)]);
}

// ── Dictionaries ────────────────────────────────────────────────────────────

inline size_t Dictionaries::capacity() const noexcept {
    size_t entries = 0;
    for (const Column& column : columns_) entries += column.entries.capacity();
    return entries;
}

inline void Dictionaries::reset(size_t columns) {
    // Otherwise packets that fill different columns would add up to MAX_COLUMN_ENTRIES for each.
    if (capacity() > 2 * MAX_ENTRIES) columns_.clear();
    columns_.resize(columns);
    for (Column& column : columns_) {
        column.entries.clear();
        column.bytes  = 0;
        column.closed = false;
    }
    text_.clear();
    entry_count_ = 0;
    index_.clear();
    filter_.clear();
}

inline bool Dictionaries::add(size_t column, std::string_view literal) {
    Column& c = columns_[column];
    if (c.closed || literal.empty()) return false;
    if (c.entries.size() == MAX_COLUMN_ENTRIES || c.bytes + literal.size() > MAX_COLUMN_BYTES ||
        entry_count_ == MAX_ENTRIES || text_.size() + literal.size() > MAX_BYTES) {
        c.closed = true;
        return false;
    }
    const Entry entry{static_cast<uint32_t>(text_.size()), static_cast<uint32_t>(literal.size())};
    text_.append(literal);   // first: an entry must have its text, even after an exception
    c.entries.push_back(entry);
    c.bytes += literal.size();
    ++entry_count_;
    return true;
}

inline std::string_view Dictionaries::entry(size_t column, size_t number) const noexcept {
    const Entry& e = columns_[column].entries[number];
    return {text_.data() + e.offset, e.length};
}

inline size_t Dictionaries::findOrAdd(size_t column, std::string_view value) {
    if (2 * entry_count_ >= index_.size() && entry_count_ < MAX_ENTRIES) growIndex();
    const auto hash = static_cast<uint32_t>(XXH3_64bits(value.data(), value.size()) ^ column * 0x9E3779B1u);
    // Without the filter a new string costs a search whose length no branch predictor can know.
    if (const size_t bit = hash & (64 * filter_.size() - 1); (filter_[bit / 64] >> bit % 64 & 1) != 0) {
        const size_t mask = index_.size() - 1;
        for (size_t at = hash & mask; index_[at].count != 0; at = (at + 1) & mask) {
            const Key& key = index_[at];
            if (key.hash == hash && key.column == column && entry(column, key.count - 1u) == value) return key.count - 1u;
        }
    }
    if (add(column, value)) insertKey({hash, static_cast<uint16_t>(column), static_cast<uint16_t>(size(column))});
    return NO_ENTRY;
}

inline void Dictionaries::insertKey(Key key) noexcept {
    const size_t mask = index_.size() - 1;
    size_t       at   = key.hash & mask;
    while (index_[at].count != 0) at = (at + 1) & mask;
    index_[at] = key;
    const size_t bit = key.hash & (64 * filter_.size() - 1);
    filter_[bit / 64] |= uint64_t{1} << bit % 64;
}

/// Doubles the index, which is at most half full and has a power of 2 as size.
inline void Dictionaries::growIndex() {
    std::vector<Key> old(std::max<size_t>(16, 2 * index_.size()));
    filter_.assign(old.size() / 8, 0);
    index_.swap(old);
    for (const Key& key : old)
        if (key.count != 0) insertKey(key);
}

} // namespace delta003_detail

// ── Setup and packets ───────────────────────────────────────────────────────

template<typename LayoutType>
void RowCodecDelta003<LayoutType>::setup(const LayoutType& layout) {
    if constexpr (!IS_STATIC) guard_ = std::make_shared<LayoutGuard>(layout.data());

    const auto& types   = layout.columnTypes();
    const auto  offsets = cellOffsets(layout);
    bool_count_ = layout.columnCount(ColumnType::BOOL);
    if constexpr (IS_STATIC) {
        bool_offsets_.clear();
        for (size_t column = 0; column < types.size(); ++column)
            if (types[column] == ColumnType::BOOL) bool_offsets_.push_back(offsets[column]);
    }
    all_.clear();
    for (auto type = static_cast<uint8_t>(ColumnType::UINT8); type <= static_cast<uint8_t>(ColumnType::STRING); ++type) {
        for (size_t column = 0; column < types.size(); ++column) {
            if (detail::storageType(types[column]) == ColumnType{type})
                all_.append({offsets[column], static_cast<uint16_t>(all_.slots.size()), ColumnType{type}});
        }
    }
    first_string_ = all_.slots.size() - all_.strings().size();
    reset();
}

/// The new slots become active; after a key row all slots are idle with gradient 0.
template<typename LayoutType>
void RowCodecDelta003<LayoutType>::finishRow() {
    if (key_row_) {
        key_row_ = false;
        active_.clear();
        idle_ = all_;
        std::fill(gradients_.begin(), gradients_.end(), std::byte{0});
    } else if (!new_.slots.empty()) {
        active_.insert(new_);
        idle_.erase(new_);
        new_.clear();
    }
}

template<typename LayoutType>
template<typename Fn>
void RowCodecDelta003<LayoutType>::forEachType(const SlotList& list, Fn&& fn) {
    const Slot* first = list.slots.data();
    const auto call = [&]<typename T, ColumnType TYPE>() {
        // Without the loops of missing types: GCC warns about impossible overflows in them.
        if constexpr (mayHave(TYPE)) {
            const size_t n = list.count[static_cast<size_t>(TYPE)];
            if (n != 0) fn.template operator()<T>(std::span<const Slot>(first, n));
            first += n;
        }
    };
    call.template operator()<uint8_t, ColumnType::UINT8>();
    call.template operator()<uint16_t, ColumnType::UINT16>();
    call.template operator()<uint32_t, ColumnType::UINT32>();
    call.template operator()<uint64_t, ColumnType::UINT64>();
    call.template operator()<uint8_t, ColumnType::INT8>();
    call.template operator()<uint16_t, ColumnType::INT16>();
    call.template operator()<uint32_t, ColumnType::INT32>();
    call.template operator()<uint64_t, ColumnType::INT64>();
    call.template operator()<float, ColumnType::FLOAT>();
    call.template operator()<double, ColumnType::DOUBLE>();
    call.template operator()<std::string, ColumnType::STRING>();
}

// ── Encoder ─────────────────────────────────────────────────────────────────

namespace delta003_detail {

struct NumericCode {
    uint8_t  code;
    uint64_t delta;   ///< of code - 1 bytes if code >= 2
};

template<typename T>
BCSV_ALWAYS_INLINE NumericCode chooseCode(T curr, T prev, T gradient) {
    using namespace delta_detail;
    if (bitEqual(curr, prev)) return {0, 0};
    if (isPredicted(curr, prev, gradient)) return {1, 0};
    const uint64_t delta = computeDelta(curr, prev);
    return {static_cast<uint8_t>(deltaByteCount(delta) + 1), delta};
}

/// Needs 4 writable bytes.
BCSV_ALWAYS_INLINE std::byte* writeVle(std::byte* out, size_t value) {
    return out + vleEncode<uint32_t, true, false>(static_cast<uint32_t>(value), out, sizeof(uint32_t));
}

} // namespace delta003_detail

template<typename LayoutType>
std::span<std::byte> RowCodecDelta003<LayoutType>::serialize(const RowType& row, ByteBuffer& buffer) {
    using namespace delta003_detail;

    if (key_row_) {
        gradients_.assign(cellBytes(row), std::byte{0});
        prev_values_.assign(cellBytes(row), std::byte{0});
        prev_strings_.assign(all_.strings().size(), std::string());
        dictionaries_.reset(prev_strings_.size());
        new_.clear();
    } else {
        findNewSlots(row);
    }
    const SlotList& coded          = key_row_ ? all_ : active_;
    const bool      has_marker     = !key_row_ && !idle_.slots.empty();
    const bool      has_activation = !new_.slots.empty();
    const size_t    head_bytes     = (bool_count_ + coded.code_bits + has_marker + 7) / 8;

    buffer.resize(head_bytes + maxCellBytes(row, coded) + maxCellBytes(row, new_)
                  + MAX_VLE_BYTES + new_.slots.size() * (MAX_VLE_BYTES + 1)   // activation
                  + sizeof(uint64_t));                                        // cells are written 8 bytes at a time
    std::byte* out = buffer.data() + head_bytes;
    if (has_activation) out = writeActivation(row, out);

    BitWriter head(buffer.data());
    writeBools(row, head);
    forEachType(coded, [&]<typename T>(std::span<const Slot> slots) {
        BitWriter codes = head;   // a local copy stays in registers
        out = encodeCells<T>(row, slots, out, [&codes](uint8_t code) { codes.put(code, CODE_BITS<T>); });
        head = codes;
    });
    if (has_marker) head.put(has_activation, 1);
    head.finish();

    if (has_activation) {
        forEachType(new_, [&]<typename T>(std::span<const Slot> slots) {
            out = encodeCells<T>(row, slots, out, [](uint8_t) {});   // their codes are in the activation
        });
    }

    finishRow();
    buffer.resize(static_cast<size_t>(out - buffer.data()));
    return buffer;
}

template<typename LayoutType>
void RowCodecDelta003<LayoutType>::findNewSlots(const RowType& row) {
    new_.clear();   // not empty after an exception
    forEachType(idle_, [&]<typename T>(std::span<const Slot> slots) {
        if constexpr (std::is_same_v<T, std::string>) {
            for (const Slot& slot : slots) {
                if (stringValue(row, slot) != prev_strings_[slot.index - first_string_]) new_.append(slot);
            }
        } else {
            using Bits = delta_detail::BitsOf<T>;
            const std::byte* const values = cells(row);
            const std::byte* const prev   = prev_values_.data();
            for (const Slot& slot : slots) {
                if (delta_detail::load<Bits>(values + slot.offset) != delta_detail::load<Bits>(prev + slot.offset)) [[unlikely]]
                    new_.append(slot);
            }
        }
    });
}

template<typename LayoutType>
size_t RowCodecDelta003<LayoutType>::maxCellBytes(const RowType& row, const SlotList& list) const {
    size_t bytes = list.max_cell_bytes;
    for (const Slot& slot : list.strings()) bytes += stringValue(row, slot).size();
    return bytes;
}

template<typename LayoutType>
std::byte* RowCodecDelta003<LayoutType>::writeActivation(const RowType& row, std::byte* out) const {
    using namespace delta003_detail;
    out = writeVle(out, new_.slots.size());
    size_t next_index = 0;
    forEachType(new_, [&]<typename T>(std::span<const Slot> slots) {
        for (const Slot& slot : slots) {
            uint8_t code = 1;
            if constexpr (!std::is_same_v<T, std::string>) {
                code = chooseCode(delta_detail::load<T>(cells(row) + slot.offset),
                                  delta_detail::load<T>(prev_values_.data() + slot.offset), T{}).code;
            }
            out = writeVle(out, slot.index - next_index);
            *out++ = std::byte{code};
            next_index = slot.index + size_t{1};
        }
    });
    return out;
}

/// Appends the cell of a changed string. Not inline: most strings do not change, and this
/// code would slow down the loop over them.
template<typename LayoutType>
BCSV_NOINLINE std::byte* RowCodecDelta003<LayoutType>::encodeString(size_t column, std::string_view value, std::byte* out) {
    using namespace delta003_detail;
    prev_strings_[column] = value;
    if (const size_t number = dictionaries_.findOrAdd(column, value); number != Dictionaries::NO_ENTRY)
        return writeVle(out, number << 1);
    out = writeVle(out, value.size() << 1 | 1);
    return std::copy_n(reinterpret_cast<const std::byte*>(value.data()), value.size(), out);
}

/// Appends the cells at `out` and passes the code of each to putCode(). Returns the end.
template<typename LayoutType>
template<typename T, typename PutCode>
BCSV_ALWAYS_INLINE std::byte* RowCodecDelta003<LayoutType>::encodeCells(
    const RowType& row, std::span<const Slot> slots, std::byte* out, PutCode putCode)
{
    using namespace delta_detail;
    using namespace delta003_detail;

    if constexpr (std::is_same_v<T, std::string>) {
        for (const Slot& slot : slots) {
            const size_t           column  = slot.index - first_string_;
            const std::string_view value   = stringValue(row, slot);
            const bool             changed = value != prev_strings_[column];
            putCode(changed);
            if (changed) out = encodeString(column, value, out);
        }
    } else {
        // Locals, because a store through std::byte* may alias every member.
        const std::byte* const values    = cells(row);
        std::byte* const       prevs     = prev_values_.data();
        std::byte* const       gradients = gradients_.data();
        for (const Slot& slot : slots) {
            const T curr = load<T>(values + slot.offset);
            const T prev = load<T>(prevs + slot.offset);
            const auto [code, delta] = chooseCode(curr, prev, load<T>(gradients + slot.offset));
            putCode(code);
            if (code == 0) {
                store(gradients + slot.offset, T{});
                continue;
            }
            store(prevs + slot.offset, curr);
            if (code == 1) continue;
            store(gradients + slot.offset, computeGradient(curr, prev));
            store(out, delta);
            out += code - 1;
        }
    }
    return out;
}

// ── Decoder ─────────────────────────────────────────────────────────────────

namespace delta003_detail {

/// Reads the vle() at src[pos] and moves pos behind it.
BCSV_ALWAYS_INLINE size_t readVle(const std::byte* src, size_t size, size_t& pos) {
    // One byte is the normal case. As a branch, the next cell need not wait for the length.
    if (pos < size && (src[pos] & std::byte{3}) == std::byte{0}) [[likely]]
        return std::to_integer<size_t>(src[pos++]) >> 2;
    uint32_t value;
    pos += vleDecode<uint32_t, true>(value, src + pos, size - pos);
    return value;
}

} // namespace delta003_detail

template<typename LayoutType>
void RowCodecDelta003<LayoutType>::deserialize(std::span<const std::byte> buffer, RowType& row) {
    using namespace delta_detail;
    using namespace delta003_detail;

    if (key_row_) {
        gradients_.assign(cellBytes(row), std::byte{0});
        forEachType(all_, [&]<typename T>(std::span<const Slot> slots) {
            for (const Slot& slot : slots) {
                if constexpr (std::is_same_v<T, std::string>) stringCell(row, slot).clear();
                else store(cells(row) + slot.offset, T{});
            }
        });
        dictionaries_.reset(all_.strings().size());
        new_.clear();
    }
    const SlotList& coded      = key_row_ ? all_ : active_;
    const bool      has_marker = !key_row_ && !idle_.slots.empty();
    const size_t    head_bits  = bool_count_ + coded.code_bits + has_marker;
    const size_t    head_bytes = (head_bits + 7) / 8;

    if (buffer.size() < head_bytes) rejectRow("Row ends within its head.");
    if (head_bits % 8 != 0 && std::to_integer<unsigned>(buffer[head_bytes - 1]) >> (head_bits % 8) != 0)
        rejectRow("Fill bits are not 0.");

    readBools(buffer, row);
    size_t pos = head_bytes;
    const bool has_activation = has_marker && readCode<1>(buffer.data(), buffer.size(), head_bits - 1) != 0;
    if (has_activation) pos = readActivation(buffer, pos);

    BitReader head(buffer, bool_count_);
    forEachType(coded, [&]<typename T>(std::span<const Slot> slots) {
        BitReader codes = head;   // a local copy stays in registers
        pos = decodeCells<T>(row, slots, buffer, pos, [&codes] { return codes.template take<CODE_BITS<T>>(); });
        head = codes;
    });
    if (has_activation) {
        const uint8_t* code = new_codes_.data();
        forEachType(new_, [&]<typename T>(std::span<const Slot> slots) {
            pos = decodeCells<T>(row, slots, buffer, pos, [&code] { return size_t{*code++}; });
        });
    }

    if (pos != buffer.size()) rejectRow("Bytes are left over.");
    finishRow();
}

/// Reads the activation at buffer[pos] into new_ and new_codes_. Returns its end.
template<typename LayoutType>
size_t RowCodecDelta003<LayoutType>::readActivation(std::span<const std::byte> buffer, size_t pos) {
    using namespace delta003_detail;
    const size_t count = readVle(buffer.data(), buffer.size(), pos);
    if (count == 0 || count > idle_.slots.size()) rejectRow("Invalid number of new columns.");
    new_.clear();   // not empty after a rejected row
    new_codes_.clear();
    auto   idle  = idle_.slots.cbegin();
    size_t index = 0;
    for (size_t i = 0; i < count; ++i, ++index) {
        index += readVle(buffer.data(), buffer.size(), pos);
        idle = std::lower_bound(idle, idle_.slots.cend(), index,
                                [](const Slot& slot, size_t value) { return slot.index < value; });
        if (idle == idle_.slots.cend() || idle->index != index)
            rejectRow("A new column does not exist or is active already.");
        if (pos == buffer.size()) rejectRow("Row ends within the list of new columns.");
        const auto code = std::to_integer<uint8_t>(buffer[pos++]);
        if (code == 0) rejectRow("A new column has code 0.");
        new_.append(*idle);
        new_codes_.push_back(code);
    }
    return pos;
}

/// Reads the cell of a changed string at buffer[pos]. Returns its end. Not inline, as encodeString().
template<typename LayoutType>
BCSV_NOINLINE size_t RowCodecDelta003<LayoutType>::decodeString(
    size_t column, std::string& cell, std::span<const std::byte> buffer, size_t pos)
{
    using namespace delta003_detail;
    const size_t text  = readVle(buffer.data(), buffer.size(), pos);
    const size_t value = text >> 1;
    if ((text & 1) == 0) {
        if (value >= dictionaries_.size(column)) rejectRow("Unknown dictionary entry.");
        cell = dictionaries_.entry(column, value);
        return pos;
    }
    if (value > MAX_STRING_LENGTH) rejectRow("String too long.");
    if (value > buffer.size() - pos) rejectRow("Row ends within a string.");
    const std::string_view literal(reinterpret_cast<const char*>(buffer.data()) + pos, value);
    cell = literal;
    dictionaries_.add(column, literal);
    return pos + value;
}

/// Reads the cells at buffer[pos], whose codes come from nextCode(). Returns their end.
template<typename LayoutType>
template<typename T, typename NextCode>
BCSV_ALWAYS_INLINE size_t RowCodecDelta003<LayoutType>::decodeCells(
    RowType& row, std::span<const Slot> slots, std::span<const std::byte> buffer, size_t pos, NextCode nextCode)
{
    using namespace delta_detail;
    using namespace delta003_detail;
    const std::byte* const src  = buffer.data();
    const size_t           size = buffer.size();

    if constexpr (std::is_same_v<T, std::string>) {
        for (const Slot& slot : slots) {
            const size_t code = nextCode();
            if (code == 0) continue;
            if (code != 1) rejectRow("Invalid column code.");
            pos = decodeString(slot.index - first_string_, stringCell(row, slot), buffer, pos);
        }
    } else {
        // Locals, because a store through std::byte* may alias every member.
        std::byte* const values    = cells(row);
        std::byte* const gradients = gradients_.data();
        const bool       key_row   = key_row_;
        for (const Slot& slot : slots) {
            const size_t code = nextCode();
            if (code == 0) {
                store(gradients + slot.offset, T{});
                continue;
            }
            const T prev = load<T>(values + slot.offset);
            if (code == 1) {
                if (key_row) rejectRow("Column code 1 in the first row of a packet.");
                store(values + slot.offset, predict(prev, load<T>(gradients + slot.offset)));
                continue;
            }
            const size_t bytes = code - 1;
            if (bytes > sizeof(T)) rejectRow("Invalid column code.");
            if (bytes > size - pos) rejectRow("Row ends within a number.");
            const T curr = applyDelta(prev, readDelta(src, size, pos, bytes));
            store(gradients + slot.offset, computeGradient(curr, prev));
            store(values + slot.offset, curr);
            pos += bytes;
        }
    }
    return pos;
}

// ── Access to the cells of a Row or RowStatic ───────────────────────────────

/// False for a type that no column of a LayoutStatic has.
template<typename LayoutType>
constexpr bool RowCodecDelta003<LayoutType>::mayHave(ColumnType storageType) noexcept {
    if constexpr (IS_STATIC) {
        return std::ranges::any_of(LayoutType::COLUMN_TYPES,
                                   [=](ColumnType type) { return detail::storageType(type) == storageType; });
    } else {
        return true;
    }
}

/// Column -> offset of its cell from cells(row), see also Slot::offset.
template<typename LayoutType>
std::vector<uint32_t> RowCodecDelta003<LayoutType>::cellOffsets(const LayoutType& layout) {
    if constexpr (IS_STATIC) {
        const typename LayoutType::ColTypes row{};
        return std::apply([&](const auto&... cell) {
            return std::vector<uint32_t>{static_cast<uint32_t>(
                reinterpret_cast<const std::byte*>(&cell) - reinterpret_cast<const std::byte*>(&row))...};
        }, row);
    } else {
        return layout.columnOffsets();
    }
}

template<typename LayoutType>
size_t RowCodecDelta003<LayoutType>::cellBytes(const RowType& row) noexcept {
    if constexpr (IS_STATIC) return sizeof(row.data_);
    else return row.data_.size();
}

template<typename LayoutType>
const std::byte* RowCodecDelta003<LayoutType>::cells(const RowType& row) noexcept {
    if constexpr (IS_STATIC) return reinterpret_cast<const std::byte*>(&row.data_);
    else return row.data_.data();
}

template<typename LayoutType>
std::byte* RowCodecDelta003<LayoutType>::cells(RowType& row) noexcept {
    return const_cast<std::byte*>(cells(std::as_const(row)));
}

template<typename LayoutType>
std::string& RowCodecDelta003<LayoutType>::stringCell(RowType& row, const Slot& slot) noexcept {
    if constexpr (IS_STATIC) return *std::launder(reinterpret_cast<std::string*>(cells(row) + slot.offset));
    else return row.strg_[slot.offset];
}

/// Text above the length limit is cut, as in the other codecs.
template<typename LayoutType>
std::string_view RowCodecDelta003<LayoutType>::stringValue(const RowType& row, const Slot& slot) noexcept {
    const std::string& cell = stringCell(const_cast<RowType&>(row), slot);
    return {cell.data(), std::min(cell.size(), MAX_STRING_LENGTH)};
}

template<typename LayoutType>
void RowCodecDelta003<LayoutType>::writeBools(const RowType& row, BitWriter& head) const {
    using namespace delta_detail;
    for (size_t first = 0; first < bool_count_; first += 32) {
        const size_t count = std::min<size_t>(bool_count_ - first, 32);
        uint32_t     bits  = 0;
        if constexpr (IS_STATIC) {
            for (size_t i = 0; i < count; ++i)
                bits |= std::to_integer<uint32_t>(cells(row)[bool_offsets_[first + i]]) << i;
        } else {
            // The storage of a Bitset consists of whole words of at least 32 bits.
            bits = load<uint32_t>(row.bits_.data() + first / 8) & (0xFFFFFFFFu >> (32 - count));
        }
        head.put(bits, count);
    }
}

template<typename LayoutType>
void RowCodecDelta003<LayoutType>::readBools(std::span<const std::byte> head, RowType& row) const {
    if constexpr (IS_STATIC) {
        // Locals, because a store through std::byte* may alias every member.
        const std::byte* const bits    = head.data();
        const uint32_t* const  offsets = bool_offsets_.data();
        std::byte* const       values  = cells(row);
        const size_t           count   = bool_count_;
        for (size_t i = 0; i < count; ++i)
            delta_detail::store(values + offsets[i], (std::to_integer<unsigned>(bits[i / 8]) >> (i % 8) & 1) != 0);
    } else {
        row.bits_.readFrom(head.data(), head.size());
    }
}

} // namespace bcsv
