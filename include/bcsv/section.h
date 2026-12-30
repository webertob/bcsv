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
 * @file section.h
 * @brief One framed byte block of the header or footer: id, sizes, optional LZ4, checksum.
 *
 * Format: docs/FORMAT.md section 4. This code knows nothing about the payload, so the
 * caller supplies its size limit. readSection() reads a section from a stream, and
 * decodeSection() gives its payload.
 *
 * Damage throws std::runtime_error("Invalid SCHEMA section: <reason>"), or METADATA.
 */

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <istream>
#include <span>
#include <stdexcept>
#include <string>

#include "byte_buffer.h"
#include "checksum.hpp"
#include "definitions.h"
#include "lz4_block.hpp"

namespace bcsv {

    enum class SectionId : uint8_t { SCHEMA = 1, METADATA = 2 };

    namespace detail {
        [[noreturn]] inline void throwInvalidSection(SectionId id, const char* reason) {
            throw std::runtime_error(std::string("Invalid ") + (id == SectionId::SCHEMA ? "SCHEMA" : "METADATA") +
                                     " section: " + reason);
        }
    } // namespace detail

    /// The first 12 bytes of a section, checked.
    struct SectionHead {
        static constexpr size_t SIZE = 12;
        static constexpr size_t CHECKSUM_SIZE = sizeof(Checksum::hash64_t);

        SectionId id;
        bool      lz4;
        uint32_t  raw_size;
        uint32_t  stored_size;

        /// Makes all checks that need no payload.
        /// @param max_raw_size  limit of the payload: MAX_METADATA_BYTES, or 3 * columns + MAX_HEADER_NAME_BYTES
        /// @param available     number of bytes that really follow the head
        static SectionHead parse(std::span<const std::byte, SIZE> bytes, SectionId expected,
                                 uint64_t max_raw_size, uint64_t available) {
            SectionHead head{expected, bytes[1] == std::byte{1}, 0, 0};
            std::memcpy(&head.raw_size, &bytes[4], sizeof(head.raw_size));
            std::memcpy(&head.stored_size, &bytes[8], sizeof(head.stored_size));

            const auto require = [expected](bool ok, const char* reason) {
                if (!ok) detail::throwInvalidSection(expected, reason);
            };
            require(bytes[0] == static_cast<std::byte>(expected), "unexpected id");
            require(bytes[1] <= std::byte{1}, "unknown encoding");
            require(bytes[2] == std::byte{0} && bytes[3] == std::byte{0}, "reserved bytes are not 0");
            require(head.raw_size <= max_raw_size, "too large");
            require(head.lz4 ? head.stored_size < head.raw_size &&
                                   head.raw_size <= lz4MaxExpansionBound(head.stored_size)
                             : head.stored_size == head.raw_size,
                    "sizes do not fit together");
            require(uint64_t{head.stored_size} + CHECKSUM_SIZE <= available, "truncated");
            return head;
        }

        /// Bytes after the head: the stored payload and the checksum.
        size_t bodySize() const noexcept { return size_t{stored_size} + CHECKSUM_SIZE; }
    };

    /// Append `raw` to `out` as a section. LZ4 is used only if it makes the payload smaller.
    /// `raw` must respect the limit that the reader passes to SectionHead::parse().
    inline void encodeSection(SectionId id, std::span<const std::byte> raw, ByteBuffer& out) {
        assert(raw.size() <= LZ4_MAX_INPUT_SIZE);
        const size_t start = out.size();
        out.resize(start + SectionHead::SIZE + raw.size() + SectionHead::CHECKSUM_SIZE);
        std::byte* const head = out.data() + start;
        std::byte* const stored = head + SectionHead::SIZE;

        // One byte less than the payload: LZ4 fails (0) unless the result is smaller. The default
        // compressor always gives the same bytes and needs no 256 KB state like LZ4 HC.
        const int raw_size = static_cast<int>(raw.size());
        const int compressed = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()),
                                                    reinterpret_cast<char*>(stored), raw_size, raw_size - 1);
        const bool lz4 = compressed > 0;
        if (!lz4 && !raw.empty()) std::memcpy(stored, raw.data(), raw.size());

        const uint32_t sizes[2] = {static_cast<uint32_t>(raw_size),
                                   static_cast<uint32_t>(lz4 ? compressed : raw_size)};
        head[0] = static_cast<std::byte>(id);
        head[1] = std::byte{lz4};
        head[2] = head[3] = std::byte{0};
        std::memcpy(head + 4, sizes, sizeof(sizes));

        const size_t hashed = SectionHead::SIZE + sizes[1];
        const auto checksum = Checksum::compute(head, hashed);
        std::memcpy(head + hashed, &checksum, sizeof(checksum));
        out.resize(start + hashed + sizeof(checksum));
    }

    /// Check the checksum and replace `raw` by the payload.
    /// @param section  the complete section: `head` was parsed from its first bytes, head.bodySize() bytes follow
    inline void decodeSection(std::span<const std::byte> section, const SectionHead& head, ByteBuffer& raw) {
        assert(section.size() == SectionHead::SIZE + head.bodySize());
        const size_t hashed = SectionHead::SIZE + head.stored_size;
        Checksum::hash64_t checksum;
        std::memcpy(&checksum, section.data() + hashed, sizeof(checksum));
        if (checksum != Checksum::compute(section.data(), hashed)) {
            detail::throwInvalidSection(head.id, "checksum mismatch");
        }

        const auto stored = section.subspan(SectionHead::SIZE, head.stored_size);
        if (!head.lz4) {
            raw.assign(stored.begin(), stored.end());
            return;
        }
        raw.resize(head.raw_size);
        const int size = LZ4_decompress_safe(reinterpret_cast<const char*>(stored.data()),
                                             reinterpret_cast<char*>(raw.data()),
                                             static_cast<int>(head.stored_size), static_cast<int>(head.raw_size));
        if (size < 0 || static_cast<uint32_t>(size) != head.raw_size) {
            detail::throwInvalidSection(head.id, "LZ4 data is damaged");
        }
    }

    /// Read a section from a stream as it is stored. All its sizes are checked before memory is
    /// allocated for it, its content is not checked.
    /// @param available  number of bytes that really follow in the stream
    inline ByteBuffer readSection(std::istream& stream, SectionId id, uint64_t max_raw_size, uint64_t available) {
        ByteBuffer section;
        const auto append = [&](size_t count) {
            const size_t start = section.size();
            section.resize(start + count);
            if (!stream.read(reinterpret_cast<char*>(&section[start]), static_cast<std::streamsize>(count))) {
                detail::throwInvalidSection(id, "truncated");
            }
        };
        if (available < SectionHead::SIZE) detail::throwInvalidSection(id, "truncated");
        append(SectionHead::SIZE);
        const auto head = SectionHead::parse(std::span<const std::byte, SectionHead::SIZE>(section), id,
                                             max_raw_size, available - SectionHead::SIZE);
        append(head.bodySize());
        return section;
    }

    /// The payload of a section that readSection() returned.
    inline ByteBuffer decodeSection(std::span<const std::byte> section, SectionId id) {
        const auto head = SectionHead::parse(section.first<SectionHead::SIZE>(), id, UINT64_MAX,
                                             section.size() - SectionHead::SIZE);
        ByteBuffer raw;
        decodeSection(section, head, raw);
        return raw;
    }

} // namespace bcsv
