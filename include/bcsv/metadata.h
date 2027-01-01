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
 * @file metadata.h
 * @brief Typed key/value pairs of a file: user metadata, column attributes, provenance.
 *
 * Format: docs/FORMAT.md section 5; reasons: docs/adr/0009-typed-metadata-and-reserved-keys.md.
 */

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "byte_buffer.h"

namespace bcsv {

    inline constexpr size_t MAX_METADATA_KEY_LENGTH = 1024;
    /// Limit of the sum of (METADATA_ENTRY_COST + key length + value length) over all entries.
    /// Part of the format: a reader refuses more, so raising it breaks older readers.
    inline constexpr size_t MAX_METADATA_BYTES  = 32 * 1024 * 1024;
    inline constexpr size_t METADATA_ENTRY_COST = 64;

    /// JSON text. BCSV stores it and does not parse it.
    struct Json {
        std::string text;
        bool operator==(const Json&) const = default;
    };

    /// The index of the alternative is the type code in the file. std::monostate is NULL.
    using MetadataValue = std::variant<std::monostate, bool, int64_t, uint64_t, double,
                                       std::string, Json, std::vector<std::byte>>;

    namespace detail {
        /// The names of the types, by the index of MetadataValue.
        inline constexpr const char* METADATA_TYPE_NAMES[] = {"null", "bool", "int64", "uint64",
                                                              "double", "string", "json", "bytes"};
        static_assert(std::size(METADATA_TYPE_NAMES) == std::variant_size_v<MetadataValue>);
    }

    /**
     * @brief Metadata of the header or of the footer, sorted by key.
     *
     * Keys are 1 to 1024 bytes of UTF-8 without NUL. Keys that start with "bcsv." are reserved:
     * set() accepts only the registered ones, with their type (docs/FORMAT.md, section 5).
     * A decoded object can hold others, written by a newer release. They survive copies of the
     * object and selectColumns(), so copy metadata with these and not key by key.
     */
    class Metadata {
    public:
        using Entry = std::pair<std::string, MetadataValue>;

        Metadata() = default;
        Metadata(const Metadata&) = default;
        Metadata(Metadata&& other) noexcept   ///< `other` is empty afterwards and can be used again
            : entries_(std::move(other.entries_)), cost_(std::exchange(other.cost_, 0)) {}
        Metadata& operator=(Metadata other) noexcept {   // copies and moves
            entries_.swap(other.entries_);
            cost_ = other.cost_;
            return *this;
        }

        /// Insert or replace. Throws std::invalid_argument for a key or value that a file cannot
        /// hold, and if the size limit would be exceeded; the object is then unchanged.
        /// Entries after `key` have to move: many calls are fast (linear in total) only in ascending key order.
        void                 set(std::string key, MetadataValue value);
        bool                 erase(std::string_view key);
        /// Insert or replace all entries of `other`, also reserved ones of a newer release, which set() refuses.
        void                 merge(const Metadata& other);
        const MetadataValue* find(std::string_view key) const noexcept;   ///< nullptr: absent

        /// Attributes of a column are the keys "bcsv.col.<column>.<attribute>".
        void                 setColumn(size_t column, std::string_view attribute, MetadataValue value);
        const MetadataValue* column(size_t column, std::string_view attribute) const;

        /// Copy for a file with other columns: column k gets all attributes of column sources[k],
        /// or none for SIZE_MAX. Everything else is copied.
        Metadata             selectColumns(std::span<const size_t> sources) const;

        static bool          isReserved(std::string_view key) noexcept { return key.starts_with("bcsv."); }

        /// The user's pairs of the header and of the footer, without the reserved ones. If a key is in
        /// both, which no Writer allows, the footer wins. The result can exceed MAX_METADATA_BYTES.
        static Metadata      userPairs(const Metadata& header, const Metadata& footer);

        /// Throws std::invalid_argument if a file with `columnCount` columns cannot hold this
        /// in its header or footer while the other one of them holds `other`.
        void                 requireStorable(const Metadata& other, size_t columnCount) const;

        size_t       size() const noexcept { return entries_.size(); }
        bool         empty() const noexcept { return entries_.empty(); }
        auto         begin() const noexcept { return entries_.begin(); }
        auto         end() const noexcept { return entries_.end(); }
        const Entry& operator[](size_t index) const { return entries_[index]; }

        /// Append the payload of a METADATA section. Equal content gives equal bytes.
        /// Throws std::logic_error if there are no entries: empty metadata has no encoding.
        void                 encode(ByteBuffer& payload) const;
        /// Throws std::runtime_error for every payload that encode() cannot produce.
        static Metadata      decode(std::span<const std::byte> payload);

    private:
        size_t lowerBound(std::string_view key) const noexcept;

        std::vector<Entry> entries_;
        size_t             cost_ = 0;   ///< what MAX_METADATA_BYTES limits
    };

} // namespace bcsv
