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
 * @file metadata.hpp
 * @brief Implementation of Metadata: key rules, sorted storage, payload encoding.
 */

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>
#include <functional>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <system_error>

#include "metadata.h"
#include "vle.hpp"

namespace bcsv {

    namespace detail {

        /// Type codes of the file, equal to the index in MetadataValue.
        enum class MetadataType : uint8_t { NONE, BOOL, INT64, UINT64, DOUBLE, STRING, JSON, BYTES };
        static_assert(std::variant_size_v<MetadataValue> == size_t(MetadataType::BYTES) + 1);

        inline MetadataType typeOf(const MetadataValue& value) { return static_cast<MetadataType>(value.index()); }

        // --- keys -----------------------------------------------------------------------------

        inline constexpr std::string_view COLUMN_PREFIX = "bcsv.col.";

        struct RegisteredName {
            std::string_view name;
            MetadataType     type;
        };
        inline constexpr RegisteredName COLUMN_ATTRIBUTES[] = {
            {"unit", MetadataType::STRING},     {"description", MetadataType::STRING},
            {"index", MetadataType::BOOL},      {"volatile", MetadataType::BOOL},
            {"monotonic", MetadataType::BOOL},  {"ordered", MetadataType::BOOL},
            {"source_nullable", MetadataType::BOOL},
            {"nulls_filled", MetadataType::UINT64},
        };
        inline constexpr RegisteredName FILE_KEYS[] = {
            {"bcsv.provenance.source_path", MetadataType::STRING},
            {"bcsv.provenance.source_sha256", MetadataType::STRING},
            {"bcsv.provenance.converter", MetadataType::STRING},
            {"bcsv.provenance.null_policy", MetadataType::STRING},
        };

        struct ColumnKey {
            size_t           column;
            std::string_view attribute;
        };

        /// Split "bcsv.col.<i>.<attribute>"; nothing if <i> is not a decimal without leading zeros.
        inline std::optional<ColumnKey> parseColumnKey(std::string_view key) {
            if (!key.starts_with(COLUMN_PREFIX)) return std::nullopt;
            key.remove_prefix(COLUMN_PREFIX.size());
            size_t column = 0;
            const char* const last = key.data() + key.size();
            const auto [end, error] = std::from_chars(key.data(), last, column);
            const bool leading_zero = end - key.data() > 1 && key[0] == '0';
            if (error != std::errc{} || leading_zero || end == last || *end != '.') return std::nullopt;
            return ColumnKey{column, key.substr(static_cast<size_t>(end - key.data()) + 1)};
        }

        inline std::string columnKey(size_t column, std::string_view attribute) {
            return std::string(COLUMN_PREFIX).append(std::to_string(column)).append(1, '.').append(attribute);
        }

        inline bool isRegistered(std::string_view key, MetadataType type) {
            const auto listed = [type](std::span<const RegisteredName> names, std::string_view name) {
                return std::ranges::any_of(names, [&](const auto& n) { return n.name == name && n.type == type; });
            };
            const auto column_key = parseColumnKey(key);
            return column_key ? listed(COLUMN_ATTRIBUTES, column_key->attribute) : listed(FILE_KEYS, key);
        }

        // --- text -----------------------------------------------------------------------------

        /// Well-formed UTF-8 (RFC 3629): no overlong forms, no surrogates, nothing above U+10FFFF.
        inline bool isUtf8(std::string_view text) noexcept {
            const auto byte = [text](size_t i) { return static_cast<unsigned char>(text[i]); };
            for (size_t i = 0; i < text.size();) {
                const unsigned lead = byte(i);
                if (lead < 0x80) {
                    ++i;
                    continue;
                }
                const size_t length = lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
                if (lead < 0xC2 || lead > 0xF4 || text.size() - i < length) return false;
                const unsigned low  = lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80;
                const unsigned high = lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
                if (byte(i + 1) < low || byte(i + 1) > high) return false;
                for (size_t k = 2; k < length; ++k) {
                    if ((byte(i + k) & 0xC0) != 0x80) return false;
                }
                i += length;
            }
            return true;
        }

        inline bool isValidKey(std::string_view key) noexcept {
            return !key.empty() && key.size() <= MAX_METADATA_KEY_LENGTH &&
                   key.find('\0') == std::string_view::npos && isUtf8(key);
        }

        // --- values ---------------------------------------------------------------------------

        /// The value as stored in the file. Numbers are placed in `number`, which must outlive the result.
        inline std::span<const std::byte> valueBytes(const MetadataValue& value, uint64_t& number) {
            const auto fixed = [&number](uint64_t bits, size_t size) {
                number = bits;
                return std::as_bytes(std::span(&number, 1)).first(size);
            };
            const auto shortest = [&fixed](uint64_t bits) {
                return fixed(bits, std::max<size_t>(1, (static_cast<size_t>(std::bit_width(bits)) + 7) / 8));
            };
            switch (typeOf(value)) {
                case MetadataType::NONE:   break;
                case MetadataType::BOOL:   return fixed(std::get<bool>(value), 1);
                case MetadataType::INT64:  return shortest(zigzagEncode(std::get<int64_t>(value)));
                case MetadataType::UINT64: return shortest(std::get<uint64_t>(value));
                case MetadataType::DOUBLE: return fixed(std::bit_cast<uint64_t>(std::get<double>(value)), 8);
                case MetadataType::STRING: return std::as_bytes(std::span(std::get<std::string>(value)));
                case MetadataType::JSON:   return std::as_bytes(std::span(std::get<Json>(value).text));
                case MetadataType::BYTES:  return std::get<std::vector<std::byte>>(value);
            }
            return {};
        }

        inline size_t entryCost(size_t key_length, size_t value_length) noexcept {
            return METADATA_ENTRY_COST + key_length + value_length;
        }

        inline size_t entryCost(const Metadata::Entry& entry) {
            uint64_t number;
            return entryCost(entry.first.size(), valueBytes(entry.second, number).size());
        }

        /// Reads a payload from front to back; every failed check throws.
        struct MetadataParser {
            std::span<const std::byte> rest;

            static void require(bool ok, const char* reason) {
                if (!ok) throw std::runtime_error(std::string("Invalid METADATA section: ") + reason);
            }

            std::span<const std::byte> take(size_t size) {
                require(size <= rest.size(), "truncated entry");
                const auto taken = rest.first(size);
                rest = rest.subspan(size);
                return taken;
            }

            std::string_view takeText(size_t size) {
                const auto bytes = take(size);
                return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
            }

            /// `vle` and integers are little-endian: a last byte of 0 is not needed.
            static void requireShortest(std::span<const std::byte> bytes) {
                require(bytes.size() == 1 || bytes.back() != std::byte{0}, "number is not in its shortest form");
            }

            uint32_t takeVle() {
                require(!rest.empty(), "truncated entry");
                const auto bytes = take((std::to_integer<size_t>(rest[0]) & 3) + 1);
                requireShortest(bytes);
                uint32_t value;
                vleDecode<uint32_t, true>(value, bytes.data(), bytes.size());
                return value;
            }

            uint64_t takeInteger(size_t size) {
                require(size >= 1 && size <= 8, "wrong value length");
                const auto bytes = take(size);
                requireShortest(bytes);
                uint64_t value = 0;
                std::memcpy(&value, bytes.data(), bytes.size());
                return value;
            }

            std::string takeUtf8(size_t size) {
                const auto text = takeText(size);
                require(isUtf8(text), "value is not UTF-8");
                return std::string(text);
            }

            MetadataValue takeValue(MetadataType type, size_t size) {
                switch (type) {
                    case MetadataType::NONE:
                        require(size == 0, "wrong value length");
                        return std::monostate{};
                    case MetadataType::BOOL: {
                        require(size == 1, "wrong value length");
                        const std::byte value = take(1)[0];
                        require(value <= std::byte{1}, "BOOL is not 0 or 1");
                        return value == std::byte{1};
                    }
                    case MetadataType::INT64:  return zigzagDecode(takeInteger(size));
                    case MetadataType::UINT64: return takeInteger(size);
                    case MetadataType::DOUBLE: {
                        require(size == sizeof(double), "wrong value length");
                        double value;
                        std::memcpy(&value, take(size).data(), sizeof(value));
                        return value;
                    }
                    case MetadataType::STRING: return takeUtf8(size);
                    case MetadataType::JSON:   return Json{takeUtf8(size)};
                    case MetadataType::BYTES: {
                        const auto bytes = take(size);
                        return std::vector<std::byte>(bytes.begin(), bytes.end());
                    }
                }
                require(false, "unknown value type");
                return {};
            }
        };

    } // namespace detail

    // --- access -------------------------------------------------------------------------------

    inline size_t Metadata::lowerBound(std::string_view key) const noexcept {
        const auto it = std::ranges::lower_bound(entries_, key, std::less<>{}, &Entry::first);
        return static_cast<size_t>(it - entries_.begin());
    }

    inline const MetadataValue* Metadata::find(std::string_view key) const noexcept {
        const size_t pos = lowerBound(key);
        return pos < size() && entries_[pos].first == key ? &entries_[pos].second : nullptr;
    }

    inline void Metadata::set(std::string key, MetadataValue value) {
        if (!detail::isValidKey(key)) {
            throw std::invalid_argument("Metadata: a key must be 1 to 1024 bytes of UTF-8 without NUL");
        }
        if (isReserved(key) && !detail::isRegistered(key, detail::typeOf(value))) {
            throw std::invalid_argument("Metadata: reserved key '" + key + "' is not registered with this value type");
        }
        const std::string* text = std::get_if<std::string>(&value);
        if (const Json* json = std::get_if<Json>(&value)) text = &json->text;
        if (text && !detail::isUtf8(*text)) {
            throw std::invalid_argument("Metadata: value of '" + key + "' is not UTF-8");
        }

        const size_t pos = lowerBound(key);
        const bool replace = pos < size() && entries_[pos].first == key;
        Entry entry(std::move(key), std::move(value));
        const size_t cost = cost_ - (replace ? detail::entryCost(entries_[pos]) : 0) + detail::entryCost(entry);
        if (cost > MAX_METADATA_BYTES) {
            throw std::invalid_argument("Metadata: '" + entry.first + "' exceeds the limit of 32 MiB for all entries");
        }
        if (replace) {
            entries_[pos] = std::move(entry);
        } else {
            entries_.insert(entries_.begin() + static_cast<std::ptrdiff_t>(pos), std::move(entry));
        }
        cost_ = cost;
    }

    inline void Metadata::merge(const Metadata& other) {
        std::vector<Entry> merged;
        merged.reserve(size() + other.size());
        // of a key that both have, set_union() takes the entry of the first
        std::ranges::set_union(other.entries_, entries_, std::back_inserter(merged), std::less<>{}, &Entry::first, &Entry::first);
        entries_ = std::move(merged);
        cost_ = 0;
        for (const Entry& entry : entries_) cost_ += detail::entryCost(entry);
    }

    inline bool Metadata::erase(std::string_view key) {
        const size_t pos = lowerBound(key);
        if (pos == size() || entries_[pos].first != key) return false;
        cost_ -= detail::entryCost(entries_[pos]);
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(pos));
        return true;
    }

    // --- column attributes --------------------------------------------------------------------

    inline void Metadata::setColumn(size_t column, std::string_view attribute, MetadataValue value) {
        set(detail::columnKey(column, attribute), std::move(value));
    }

    inline const MetadataValue* Metadata::column(size_t column, std::string_view attribute) const {
        return find(detail::columnKey(column, attribute));
    }

    inline Metadata Metadata::selectColumns(std::span<const size_t> sources) const {
        Metadata result;
        const auto add = [&result](std::string key, const MetadataValue& value) {
            Entry entry(std::move(key), value);
            result.cost_ += detail::entryCost(entry);
            // A column can be selected more than once, and its new number can be longer.
            if (entry.first.size() > MAX_METADATA_KEY_LENGTH || result.cost_ > MAX_METADATA_BYTES) {
                throw std::invalid_argument("Metadata: the attributes of the selected columns exceed the size limits");
            }
            result.entries_.push_back(std::move(entry));
        };

        for (const auto& [key, value] : entries_) {
            if (!detail::parseColumnKey(key)) add(key, value);
        }
        for (size_t k = 0; k < sources.size(); ++k) {
            if (sources[k] == SIZE_MAX) continue;
            const std::string prefix = detail::columnKey(sources[k], "");
            for (size_t i = lowerBound(prefix); i < size() && entries_[i].first.starts_with(prefix); ++i) {
                add(detail::columnKey(k, std::string_view(entries_[i].first).substr(prefix.size())), entries_[i].second);
            }
        }
        std::ranges::sort(result.entries_, std::less<>{}, &Entry::first);
        return result;
    }

    // --- header and footer --------------------------------------------------------------------

    inline Metadata Metadata::userPairs(const Metadata& header, const Metadata& footer) {
        Metadata result;
        auto& entries = result.entries_;
        std::ranges::set_union(footer, header, std::back_inserter(entries), std::less<>{},   // equal keys: from the first
                               &Entry::first, &Entry::first);
        std::erase_if(entries, [](const Entry& entry) { return isReserved(entry.first); });
        for (const auto& entry : entries) result.cost_ += detail::entryCost(entry);
        return result;
    }

    inline void Metadata::requireStorable(const Metadata& other, size_t columnCount) const {
        if (cost_ > MAX_METADATA_BYTES) {
            throw std::invalid_argument("Metadata: the limit is 32 MiB for all entries of the header, and of the footer");
        }
        for (const auto& [key, value] : entries_) {
            const auto column_key = detail::parseColumnKey(key);
            if (column_key && column_key->column >= columnCount) {
                throw std::invalid_argument("Metadata: '" + key + "' is for a column that the layout does not have");
            }
            if (other.find(key)) {
                throw std::invalid_argument("Metadata: '" + key + "' can be in the header or in the footer, not in both");
            }
        }
    }

    // --- payload ------------------------------------------------------------------------------

    inline void Metadata::encode(ByteBuffer& payload) const {
        if (empty()) throw std::logic_error("Metadata: nothing to encode, leave the section out");
        const auto append = [&payload](std::span<const std::byte> bytes) {
            payload.insert(payload.end(), bytes.begin(), bytes.end());
        };
        const uint32_t count = static_cast<uint32_t>(size());
        append(std::as_bytes(std::span(&count, 1)));

        std::string_view previous;
        for (const auto& [key, value] : entries_) {
            const auto differs = std::ranges::mismatch(key, previous).in1;
            const auto shared = static_cast<uint32_t>(differs - key.begin());
            uint64_t number;
            const auto bytes = detail::valueBytes(value, number);

            vleEncode<uint32_t, true>(shared, payload);
            vleEncode<uint32_t, true>(static_cast<uint32_t>(key.size()) - shared, payload);
            append(std::as_bytes(std::span(key)).subspan(shared));
            payload.push_back(static_cast<std::byte>(value.index()));
            vleEncode<uint32_t, true>(static_cast<uint32_t>(bytes.size()), payload);
            append(bytes);
            previous = key;
        }
    }

    inline Metadata Metadata::decode(std::span<const std::byte> payload) {
        constexpr size_t MIN_ENTRY_SIZE = 5;   // shared, suffix length, 1 byte of suffix, type, value length
        detail::MetadataParser in{payload};
        constexpr auto require = detail::MetadataParser::require;

        uint32_t count;
        std::memcpy(&count, in.take(sizeof(count)).data(), sizeof(count));
        require(count > 0 && count <= in.rest.size() / MIN_ENTRY_SIZE, "wrong number of entries");
        // Entries need more memory than their 5 bytes, so the size limit comes before reserve().
        require(count <= MAX_METADATA_BYTES / detail::entryCost(1, 0), "content too large");

        Metadata result;
        result.entries_.reserve(count);
        std::string_view previous;   // stays valid: the reserved vector does not move its strings
        for (uint32_t i = 0; i < count; ++i) {
            const size_t shared = in.takeVle();
            const size_t suffix_length = in.takeVle();
            require(shared <= previous.size(), "key shares more than the previous key has");
            require(suffix_length > 0, "duplicate key");
            require(shared + suffix_length <= MAX_METADATA_KEY_LENGTH, "key too long");
            const auto suffix = in.takeText(suffix_length);
            require(shared == previous.size() || suffix.substr(0, 1) > previous.substr(shared, 1), "keys not sorted");
            std::string key;
            key.reserve(shared + suffix_length);   // exactly: growing would double the memory
            key.append(previous, 0, shared).append(suffix);
            require(detail::isValidKey(key), "key is not UTF-8 or contains NUL");

            const auto type = static_cast<detail::MetadataType>(in.take(1)[0]);
            const size_t value_length = in.takeVle();
            result.cost_ += detail::entryCost(key.size(), value_length);
            require(result.cost_ <= MAX_METADATA_BYTES, "content too large");
            result.entries_.emplace_back(std::move(key), in.takeValue(type, value_length));
            previous = result.entries_.back().first;
        }
        require(in.rest.empty(), "bytes left over");
        return result;
    }

} // namespace bcsv
