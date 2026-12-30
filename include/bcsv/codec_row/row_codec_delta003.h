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
 * @file row_codec_delta003.h
 * @brief RowCodecDelta003 — delta row codec in which idle columns cost nothing.
 *
 * Wire format: docs/FORMAT.md, section 7. Reasons: docs/adr/0012-row-codec-delta003.md.
 *
 * Every column except BOOL and VOID is a slot. The first row of a packet (key row) codes
 * all slots. After it every slot is idle: it has no bits in the row head and the decoder
 * does not touch its cell. The first row in which an idle slot changes lists it as new;
 * from the next row on it is active and has a code in every row.
 *
 * One implementation serves Layout and LayoutStatic: a cell is a base pointer plus an
 * offset, and only the accessors at the end of the class know the kind of row.
 *
 * A string that the dictionary of its column holds is written as the number of the entry.
 */

#include "../byte_buffer.h"
#include "../definitions.h"
#include "../layout.h"
#include "../layout_guard.h"
#include "delta_primitives.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bcsv {

namespace delta003_detail {

struct Slot {
    uint32_t   offset;   ///< of the cell; for the strings of a Row the index of the string
    uint16_t   index;    ///< position in the slot order: by type, then by column
    ColumnType type;     ///< storage type of the column
};

/// Slots in slot order, with the sums that every row needs.
struct SlotList {
    std::vector<Slot>       slots;
    std::array<uint32_t, 1 + static_cast<size_t>(ColumnType::STRING)>
                            count{};             ///< slots of each type
    size_t                  code_bits{0};        ///< of all codes in the head of a row
    size_t                  max_cell_bytes{0};   ///< of all cells, without the text of strings

    void clear() noexcept;
    void append(const Slot& slot);
    void insert(const SlotList& other);
    void erase(const SlotList& other);

    std::span<const Slot> strings() const noexcept;
};

class BitWriter;

/// The dictionaries of all STRING columns for one packet. Encoder and decoder add the same
/// literals in the same order, so the limits, which are part of the format, hit both alike.
class Dictionaries {
public:
    static constexpr size_t MAX_COLUMN_ENTRIES = 4096;
    static constexpr size_t MAX_COLUMN_BYTES   = 65536;
    static constexpr size_t MAX_ENTRIES        = 65536;     ///< of all columns together
    static constexpr size_t MAX_BYTES          = 4u << 20;  ///< of all columns together
    static constexpr size_t NO_ENTRY           = SIZE_MAX;

    /// Empties and opens all dictionaries.
    void reset(size_t columns);

    /// Adds a literal, or closes the dictionary of the column if a limit does not allow it.
    /// An empty literal does neither. Returns whether it was added.
    bool add(size_t column, std::string_view literal);

    /// Encoder only: the number of the entry. NO_ENTRY: the value must be written as a
    /// literal, for which add() has been called.
    size_t findOrAdd(size_t column, std::string_view value);

    size_t           size(size_t column) const noexcept { return columns_[column].entries.size(); }
    std::string_view entry(size_t column, size_t number) const noexcept;

    /// Entries for which the columns hold memory: never more than 4 * MAX_ENTRIES.
    size_t capacity() const noexcept;

private:
    struct Entry { uint32_t offset, length; };              ///< in text_
    struct Column {
        std::vector<Entry> entries;
        size_t             bytes{0};
        bool               closed{false};
    };
    struct Key { uint32_t hash; uint16_t column, count; };  ///< count: number + 1; 0: free

    void growIndex();
    void insertKey(Key key) noexcept;

    std::vector<Column>   columns_;
    std::string           text_;                            ///< of all entries
    size_t                entry_count_{0};
    std::vector<Key>      index_;                           ///< hash table, open addressing; encoder only
    std::vector<uint64_t> filter_;                          ///< bits of the hashes in index_, 8 per place
};

} // namespace delta003_detail

template<typename LayoutType>
class RowCodecDelta003 {
    using RowType      = typename LayoutType::RowType;
    using Slot         = delta003_detail::Slot;
    using SlotList     = delta003_detail::SlotList;
    using BitWriter    = delta003_detail::BitWriter;
    using Dictionaries = delta003_detail::Dictionaries;

public:
    void setup(const LayoutType& layout);

    /// Starts a packet: the next row is a key row.
    void reset() noexcept { key_row_ = true; }

    /// An instance encodes or decodes; call reset() before changing direction.
    /// After an exception all further rows of the packet are invalid.
    [[nodiscard]] std::span<std::byte> serialize(const RowType& row, ByteBuffer& buffer);

    /// Pass the same row for all rows of a packet: unchanged cells are left in it.
    /// After an exception all further rows of the packet are invalid.
    void deserialize(std::span<const std::byte> buffer, RowType& row);

private:
    std::shared_ptr<LayoutGuard> guard_;         ///< shared by the copies of a codec

    SlotList all_;
    SlotList active_;
    SlotList idle_;
    SlotList new_;                               ///< become active with the current row
    size_t   first_string_{0};                   ///< index of the first string slot
    size_t   bool_count_{0};
    std::vector<uint32_t> bool_offsets_;         ///< of the cells; only for LayoutStatic
    bool     key_row_{true};                     ///< the next row is the first of a packet

    // State of the slots. Values and gradients lie at the offsets of the cells in a row.
    std::vector<std::byte>   gradients_;
    std::vector<std::byte>   prev_values_;       ///< encoder only; a decoder has them in the row
    std::vector<std::string> prev_strings_;      ///< encoder only
    std::vector<uint8_t>     new_codes_;         ///< decoder only: the codes of new_
    Dictionaries             dictionaries_;

    // Encoder
    void       findNewSlots(const RowType& row);
    size_t     maxCellBytes(const RowType& row, const SlotList& list) const;
    std::byte* writeActivation(const RowType& row, std::byte* out) const;
    template<typename T, typename PutCode>
    std::byte* encodeCells(const RowType& row, std::span<const Slot> slots, std::byte* out, PutCode putCode);
    std::byte* encodeString(size_t column, std::string_view value, std::byte* out);

    // Decoder
    size_t     readActivation(std::span<const std::byte> buffer, size_t pos);
    template<typename T, typename NextCode>
    size_t     decodeCells(RowType& row, std::span<const Slot> slots,
                           std::span<const std::byte> buffer, size_t pos, NextCode nextCode);
    size_t     decodeString(size_t column, std::string& cell, std::span<const std::byte> buffer, size_t pos);

    void       finishRow();

    /// Calls fn.template operator()<T>(std::span<const Slot>) for each type in the list, in
    /// slot order. T is unsigned for all integers: signed ones are coded in the same way.
    template<typename Fn>
    static void forEachType(const SlotList& list, Fn&& fn);

    // Access to the cells of a Row or RowStatic
    static constexpr bool IS_STATIC = !std::is_same_v<LayoutType, Layout>;

    static constexpr bool        mayHave(ColumnType storageType) noexcept;
    static std::vector<uint32_t> cellOffsets(const LayoutType& layout);
    static size_t                cellBytes(const RowType& row) noexcept;
    static const std::byte*      cells(const RowType& row) noexcept;
    static std::byte*            cells(RowType& row) noexcept;
    static std::string&          stringCell(RowType& row, const Slot& slot) noexcept;
    static std::string_view      stringValue(const RowType& row, const Slot& slot) noexcept;
    void                         writeBools(const RowType& row, BitWriter& head) const;
    void                         readBools(std::span<const std::byte> head, RowType& row) const;
};

} // namespace bcsv
