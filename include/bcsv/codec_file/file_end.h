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
 * @file file_end.h
 * @brief Tells an interrupted file from a damaged one, for the file codecs.
 *
 * A writer that is interrupted leaves a file that simply ends: without a footer,
 * and possibly inside a packet or row. Everything in it is valid, so reading it
 * is no error. The same goes for zero bytes behind the last complete packet, or
 * row of a stream, which a power loss can leave. Zero bytes where the end marker
 * of a packet should be are damage: the checksum behind it is never reached.
 *
 * Everything else is damage and must be reported: a packet, row or footer that is
 * all there but does not match its checksum or is malformed, and an incomplete one
 * with valid data behind it (then its length is wrong, not the end of the file).
 *
 * These functions run once, where reading stops. They do not restore position and
 * state of the stream.
 */

#include "../byte_buffer.h"
#include "../checksum.hpp"
#include "../definitions.h"
#include "../file_footer.h"
#include "../metadata.h"
#include "../packet_header.h"
#include "../section.h"
#include "../vle.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <istream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace bcsv::detail {

    /// Whether a packet header (of row `minFirstRow` or a later one) or the start
    /// of a footer is found from offset `from` on. Also true if that cannot be
    /// read. Position and state of `is` are not restored.
    inline bool packetOrFooterFollows(std::istream& is, uint64_t from, uint64_t minFirstRow,
                                      uint64_t firstPacketOffset) {
        // A footer starts with BIDX and the entry of the first packet, or (without
        // an index) with BIDX EIDX, or with BID2 and the head of a metadata section.
        // The four letters alone may be data.
        constexpr size_t NEED = 4 + sizeof(PacketIndexEntry);
        std::vector<char> buf(64 * 1024);
        size_t held = 0;
        is.clear();
        is.seekg(static_cast<std::streamoff>(from));
        while (is.good()) {
            is.read(buf.data() + held, static_cast<std::streamsize>(buf.size() - held));
            held += static_cast<size_t>(is.gcount());
            const std::string_view view(buf.data(), held);
            for (const std::string_view name : {"PKCT", "BIDX", "BID2"}) {
                for (size_t at = view.find(name); at != view.npos; at = view.find(name, at + 1)) {
                    const char* p = buf.data() + at;
                    if (name == "PKCT") {
                        PacketHeader header;
                        if (held - at < sizeof(header)) break;
                        std::memcpy(static_cast<void*>(&header), p, sizeof(header));
                        if (header.validate() && header.first_row_index >= minFirstRow) return true;
                    } else if (name == "BID2") {
                        if (held - at < 8) break;
                        if (p[4] == static_cast<char>(SectionId::METADATA) && (p[5] & ~1) == 0 && p[6] == 0 && p[7] == 0) return true;
                    } else {
                        uint32_t next = 0;
                        PacketIndexEntry first;
                        if (held - at < 4 + sizeof(next)) break;
                        std::memcpy(&next, p + 4, sizeof(next));
                        if (next == FOOTER_EIDX_MAGIC) return true;
                        if (held - at < NEED) break;
                        std::memcpy(static_cast<void*>(&first), p + 4, sizeof(first));
                        if (first.byte_offset == firstPacketOffset && first.first_row == 0) return true;
                    }
                }
            }
            // What starts in the last bytes is looked at again with the next block.
            const size_t keep = std::min(held, NEED - 1);
            std::memmove(buf.data(), buf.data() + held - keep, keep);
            held = keep;
        }
        return is.bad();
    }

    /// Whether a stream-mode row with a valid checksum starts at offset `from` or
    /// anywhere behind it. False if none is found with reasonable effort. Position
    /// and state of `is` are not restored.
    inline bool streamRowFollows(std::istream& is, uint64_t from, size_t maxRowLength) {
        uint64_t effort = 64 * 1024 * 1024;   // bytes to checksum
        is.clear();
        is.seekg(0, std::ios::end);
        const std::streamoff end = is.tellg();
        if (!is || end < 0) return true;
        const uint64_t fileSize = static_cast<uint64_t>(end);

        std::vector<char> block(64 * 1024);
        ByteBuffer row;
        for (uint64_t start = from; start < fileSize; start += block.size()) {
            is.clear();
            is.seekg(static_cast<std::streamoff>(start));
            is.read(block.data(), static_cast<std::streamsize>(block.size()));
            const size_t held = static_cast<size_t>(is.gcount());
            if (is.bad() || held == 0) return true;
            for (size_t i = 0; i < held; ++i) {
                if (block[i] == 0) continue;
                const uint64_t at = start + i;
                // The length may continue behind the block.
                char prefix[sizeof(uint64_t)] = {};
                const size_t inBlock = std::min(sizeof(prefix), held - i);
                std::memcpy(prefix, block.data() + i, inBlock);
                if (inBlock < sizeof(prefix) && at + inBlock < fileSize) {
                    is.clear();
                    is.seekg(static_cast<std::streamoff>(at));
                    is.read(prefix, sizeof(prefix));
                }
                uint64_t length = 0;
                size_t   size   = 0;
                try {
                    size = vleDecode<uint64_t, true>(length, prefix, sizeof(prefix));
                } catch (const std::exception&) {
                    continue;
                }
                uint32_t expected = 0;
                const uint64_t rest = fileSize - at;
                if (length == 0 || length > maxRowLength || rest < size + length + sizeof(expected)) continue;
                if (length > effort) return false;
                effort -= length;
                const std::byte* data = nullptr;
                const size_t total = static_cast<size_t>(length) + sizeof(expected);
                if (i + size + total <= held) {
                    data = reinterpret_cast<const std::byte*>(block.data() + i + size);
                } else {
                    row.resize(total);
                    is.clear();
                    is.seekg(static_cast<std::streamoff>(at + size));
                    if (!is.read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(total))) return true;
                    data = row.data();
                }
                std::memcpy(&expected, data + length, sizeof(expected));
                if (Checksum::compute32(data, static_cast<size_t>(length)) == expected) return true;
            }
        }
        return false;
    }

    /// The offset behind the last byte that is not zero, or `from`.
    inline uint64_t contentEnd(std::istream& is, uint64_t from) {
        is.clear();
        is.seekg(0, std::ios::end);
        uint64_t end = static_cast<uint64_t>(std::streamoff(is.tellg()));
        std::vector<char> block(64 * 1024);
        while (end > from) {
            const uint64_t size = std::min<uint64_t>(block.size(), end - from);
            is.seekg(static_cast<std::streamoff>(end - size));
            if (!is.read(block.data(), static_cast<std::streamsize>(size))) return end;
            const auto last = std::string_view(block.data(), static_cast<size_t>(size)).find_last_not_of('\0');
            if (last != std::string_view::npos) return end - size + last + 1;
            end -= size;
        }
        return from;
    }

    /// For something from offset `begin` on that seems to be cut by the end of the file: whether it is
    /// all there, and only its size is damaged. isWhole(data) tells whether `data`, which starts at
    /// `begin`, is complete according to its checksum. Zero bytes may follow, and its last bytes may be zero.
    template<typename IsWhole>
    bool wholeDespiteItsSize(std::istream& is, uint64_t begin, uint64_t maxSize, IsWhole&& isWhole) {
        const uint64_t content = contentEnd(is, begin);
        if (content - begin > maxSize) return false;
        ByteBuffer bytes(static_cast<size_t>(content - begin + sizeof(uint64_t)));
        is.clear();
        is.seekg(static_cast<std::streamoff>(begin));
        is.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        const size_t held = static_cast<size_t>(is.gcount());
        for (size_t size = static_cast<size_t>(content - begin); size <= held; ++size) {
            if (isWhole(std::span<const std::byte>(bytes.data(), size))) return true;
        }
        return false;
    }

    /// Whether only zero bytes, or nothing, follow from offset `from` on.
    inline bool onlyZerosFollow(std::istream& is, uint64_t from) {
        std::vector<char> buf(64 * 1024);
        is.clear();
        is.seekg(static_cast<std::streamoff>(from));
        while (is.good()) {
            is.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            if (std::any_of(buf.begin(), buf.begin() + is.gcount(), [](char c) { return c != 0; })) return false;
        }
        return !is.bad();
    }

    /// Where a packet could start but none does: whether the packets properly end at
    /// offset `at`; the first one starts at `firstPacketOffset`. That is the case for nothing, zero bytes, a cut packet header, and
    /// a footer that is intact as far as it goes.
    inline bool packetsEndAt(std::istream& is, uint64_t at, uint64_t firstPacketOffset) {
        is.clear();
        is.seekg(0, std::ios::end);
        const uint64_t left = static_cast<uint64_t>(std::streamoff(is.tellg())) - at;
        FileFooter footer;
        if (footer.read(is, firstPacketOffset) && footer.encodedSize() == left) return true;
        if (onlyZerosFollow(is, at)) return true;

        char magic[4] = {};
        is.clear();
        is.seekg(static_cast<std::streamoff>(at));
        is.read(magic, sizeof(magic));
        const size_t got = static_cast<size_t>(is.gcount());
        if (is.bad()) return false;
        if (left < sizeof(PacketHeader) && std::memcmp(magic, MAGIC_BYTES_PCKT, got) == 0) return true;
        const bool metadata = std::memcmp(magic, "BID2", got) == 0;
        if (!metadata && std::memcmp(magic, "BIDX", got) != 0) return false;
        if (got < sizeof(magic)) return true;

        // A footer that is cut, or has zero bytes behind it, or is damaged.
        Checksum::Streaming hash;
        hash.update(magic, sizeof(magic));
        uint64_t size = sizeof(magic);
        if (metadata) {
            // The section has a checksum of its own, so it can be checked if it is complete.
            std::array<std::byte, SectionHead::SIZE> start;
            if (left < size + start.size()) return true;
            is.read(reinterpret_cast<char*>(start.data()), static_cast<std::streamsize>(start.size()));
            try {
                const SectionHead head = SectionHead::parse(start, SectionId::METADATA, MAX_METADATA_BYTES, UINT64_MAX);
                if (left < size + start.size() + head.bodySize()) return true;
                is.seekg(static_cast<std::streamoff>(at + size));
                const ByteBuffer section = readSection(is, SectionId::METADATA, MAX_METADATA_BYTES, left - size);
                Metadata::decode(decodeSection(section, SectionId::METADATA));
                hash.update(section);
                size += section.size();
            } catch (const std::runtime_error&) {
                return false;
            }
        }
        PacketIndexEntry last;
        for (bool first = true;; first = false, size += sizeof(PacketIndexEntry)) {
            FileFooter::ConstSection end;
            char* bytes = reinterpret_cast<char*>(&end);
            is.read(bytes, sizeof(PacketIndexEntry));
            const auto count = is.gcount();
            if (is.bad()) return false;
            if (count >= 8 && end.start_magic == FOOTER_EIDX_MAGIC && end.start_offset == size + sizeof(end)) {
                if (count < static_cast<std::streamsize>(sizeof(PacketIndexEntry))) return true;
                is.read(bytes + sizeof(PacketIndexEntry), sizeof(end) - sizeof(PacketIndexEntry));
                if (is.gcount() < static_cast<std::streamsize>(sizeof(end) - sizeof(PacketIndexEntry))) return !is.bad();
                hash.update(bytes, sizeof(end) - sizeof(end.checksum));
                return hash.finalize() == end.checksum && onlyZerosFollow(is, at + size + sizeof(end));
            }
            if (count < static_cast<std::streamsize>(sizeof(PacketIndexEntry))) return true;
            PacketIndexEntry entry;
            std::memcpy(static_cast<void*>(&entry), bytes, sizeof(entry));
            if (entry.byte_offset <= last.byte_offset || entry.byte_offset > at - sizeof(PacketHeader) || entry.first_row < last.first_row ||
                (first && (entry.byte_offset != firstPacketOffset || entry.first_row != 0))) {
                return false;
            }
            hash.update(bytes, sizeof(entry));
            last = entry;
        }
    }

    /// After reading failed inside a packet: whether the file simply ends in it.
    inline bool fileEndsInPacket(std::istream& is, uint64_t packetOffset, uint64_t firstRow,
                                 uint64_t firstPacketOffset) {
        if (is.bad() || !is.eof()) return false;
        is.clear();
        return !FileFooter().read(is) &&
               !packetOrFooterFollows(is, packetOffset + 1, firstRow + 1, firstPacketOffset);
    }

    /// After reading failed inside a stream-mode row, of which `consumed` bytes were
    /// read before the failed read: whether the file simply ends in it.
    inline bool fileEndsInRow(std::istream& is, uint64_t consumed, size_t maxRowLength) {
        if (is.bad() || !is.eof()) return false;
        const uint64_t held = consumed + static_cast<uint64_t>(is.gcount());
        if (held <= 1) return true;
        is.clear();
        is.seekg(0, std::ios::end);
        const uint64_t size = static_cast<uint64_t>(std::streamoff(is.tellg()));
        // With its length unknown, the row may start anywhere behind the first byte. At the first
        // one, too: a length that is 0 now was read as a row of its own.
        const auto isWhole = [](std::span<const std::byte> data) {
            for (size_t start = 0; start <= sizeof(uint64_t) && start + sizeof(uint32_t) < data.size(); ++start) {
                const auto row = data.subspan(start, data.size() - start - sizeof(uint32_t));
                if (Checksum::compute32(row.data(), row.size()) == unalignedRead<uint32_t>(row.data() + row.size())) return true;
            }
            return false;
        };
        return !streamRowFollows(is, size - held + 1, maxRowLength) &&
               !wholeDespiteItsSize(is, size - held, maxRowLength + 16, isWhole);
    }

} // namespace bcsv::detail
