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
 * @file packet_scan.h
 * @brief scanPackets() — the complete packets of a file, found by walking its framing.
 *
 * A file whose writer never reached close() (crash, SIGKILL, power loss) has
 * no footer and usually ends inside a packet. scanPackets() walks the packet
 * chain from the first packet at the exact offsets the framing gives — no
 * searching for magic bytes, no size estimates — and stops at the first spot
 * that does not start a complete packet: the footer, the end of the file, a
 * cut or damaged packet, or a header whose first row does not continue the
 * row count.
 *
 * It is the one definition of "the complete packets of a file" without a
 * footer: ReaderDirectAccess indexes its result, and bcsvRepair writes it into
 * the new footer. Both add the complete rows of a cut packet/packet_lz4 packet.
 *
 * Complete means every byte of the packet is present and its framing is
 * intact. The last complete packet is always verified (checksum, row count
 * from the payload), because its row count can come from nowhere else. A
 * batch packet followed by another packet is hopped over by its declared
 * sizes and its row count taken from the next header, unless `verifyAll` is
 * set; row-framed packets (packet, packet_lz4) are always checksummed, since
 * walking them reads every byte anyway.
 */

#include "file_codec_dispatch.h"
#include "../definitions.h"
#include "../file_footer.h"
#include "../file_header.h"
#include "../packet_header.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <istream>
#include <string>
#include <string_view>
#include <vector>

namespace bcsv {

/// Result of scanPackets().
struct PacketScanReport {
    PacketIndex index;            ///< complete packets, in file order
    uint64_t    rows = 0;         ///< rows in the complete packets
    uint64_t    end  = 0;         ///< offset just past the last complete packet (first packet offset if none)
    bool        has_tail = false; ///< a valid packet header follows that does not start a complete packet
    uint64_t    tail_offset = 0;  ///< offset of that packet's header; its first row is `rows`
    PacketScan  tail;             ///< what the walk found in it (rows: complete rows before the cut, row-framed codecs)
    std::string error;            ///< non-empty when the file codec cannot be scanned by this build/input
};

namespace detail {
    /// Columns that take part in a row. With none (no columns, or only VOID ones)
    /// every row is empty, and a row of length 0 is not a repeat.
    template<typename LayoutType>
    size_t dataColumnCount(const LayoutType& layout) {
        const auto& types = layout.columnTypes();
        return types.size() - static_cast<size_t>(std::count(types.begin(), types.end(), ColumnType::VOID));
    }

    inline bool readPacketHeaderAt(std::istream& is, uint64_t offset, uint64_t fileSize,
                                   PacketHeader& header) {
        if (offset + sizeof(PacketHeader) > fileSize) return false;
        is.clear();
        is.seekg(static_cast<std::streamoff>(offset));
        return is.good() && header.read(is);
    }

    // ── Interrupted or damaged? ─────────────────────────────────────────
    //
    // A writer that is interrupted leaves a file without a footer, in which
    // nothing valid follows the spot where reading fails. That is the normal end
    // of such a file. Reading reports an error only if the file has a valid
    // footer, or if a valid packet or row follows: then something in between is
    // damaged. validDataFollows() is the one place that decides this. Whoever
    // has a valid footer (Reader::hasFooter()) needs no call.

    /// Whether the file ends with the trailer of a footer. If FileFooter::read()
    /// fails then, the footer is damaged; else the file has none, or only its start.
    inline bool endsLikeFooter(std::istream& is) {
        uint32_t magic = 0;
        is.clear();
        is.seekg(-static_cast<std::streamoff>(sizeof(FileFooter::ConstSection)), std::ios::end);
        is.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        const bool found = is.good() && magic == FOOTER_EIDX_MAGIC;
        is.clear();
        return found;
    }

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
    /// anywhere behind it. Zero bytes are no evidence of a row. Also true if that
    /// cannot be told with reasonable effort. Position and state of `is` are not
    /// restored.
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
                if (length > effort) return true;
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

    /// Interrupted or damaged: for a file without a valid footer whose data cannot be
    /// read any further, whether valid data follows. True means damage, false that the
    /// recording ends here.
    /// @param from  stream mode: where to look for a row, right behind the bytes that failed or
    ///              at the first one behind the last good row; else 1 + the offset of the packet
    ///              that failed, or the end of the last good one
    /// @param rows  number of rows before; packets of earlier rows do not count
    /// Position and state of `is` are not restored.
    inline bool validDataFollows(std::istream& is, const FileHeader& header, uint64_t from, uint64_t rows) {
        if (header.hasFlag(FileFlags::STREAM_MODE)) {
            return streamRowFollows(is, from, header.getCompressionLevel() > 0 ? MAX_COMPRESSED_ROW_LENGTH : MAX_ROW_LENGTH);
        }
        return endsLikeFooter(is) || packetOrFooterFollows(is, from, rows, header.headerSize());
    }
} // namespace detail

/**
 * @brief Walk the packets of a packet-mode file (see the file comment).
 * @param is                 the file, opened in binary mode; position and state are not restored
 * @param header             its file header
 * @param firstPacketOffset  where the first packet starts, right after the header
 * @param verifyAll          also decompress and checksum batch packets that have a successor
 * @return the complete packets; empty for stream-mode files, which have no packets
 */
inline PacketScanReport scanPackets(std::istream& is, const FileHeader& header,
                                    uint64_t firstPacketOffset, bool verifyAll) {
    PacketScanReport report;
    report.end = firstPacketOffset;

    const FileCodecId codec = resolveFileCodecId(header.getCompressionLevel(), header.getFlags());
    if (codec == FileCodecId::STREAM_001 || codec == FileCodecId::STREAM_LZ4_001) {
        return report;
    }
    if (const char* reason = detail::missingFileCodec(codec)) {
        // Distinguish "cannot inspect this codec in this build" from a healthy
        // file with zero packets (and from stream-mode files, which legitimately
        // have no packets).  bcsvRepair refuses the file instead of writing an
        // empty footer over an intact batch file.
        report.error = reason;
        return report;
    }

    is.clear();
    is.seekg(0, std::ios::end);
    const uint64_t fileSize = static_cast<uint64_t>(is.tellg());

    auto scanAt = [&](uint64_t offset, [[maybe_unused]] bool verify) -> PacketScan {
        const uint64_t payload = offset + sizeof(PacketHeader);
        is.clear();
        is.seekg(static_cast<std::streamoff>(payload));
#ifdef BCSV_HAS_BATCH_CODEC
        if (codec == FileCodecId::PACKET_LZ4_BATCH_001 || codec == FileCodecId::PACKET_ZSTD_BATCH_001) {
            return FileCodecPacketBatch001::scanPacket(is, payload, fileSize, header, verify);
        }
#endif
        const size_t maxRowLength = (codec == FileCodecId::PACKET_LZ4_001)
            ? MAX_COMPRESSED_ROW_LENGTH
            : MAX_ROW_LENGTH;
        return FileCodecPacket001::scanPacket(is, payload, maxRowLength);
    };
    auto commit = [&](uint64_t offset, uint64_t rows, uint64_t end) {
        report.index.emplace_back(offset, report.rows);
        report.rows += rows;
        report.end   = end;
    };
    auto setTail = [&](uint64_t offset, const PacketScan& scan) {
        report.has_tail    = true;
        report.tail_offset = offset;
        report.tail        = scan;
    };

    // A batch packet hopped over without counting its rows waits here until
    // the next header gives its row count — or turns out to be the last one.
    bool     pending = false;
    uint64_t pendingOffset = 0, pendingFirstRow = 0, pendingEnd = 0;

    uint64_t offset = firstPacketOffset;
    while (true) {
        PacketHeader hdr;
        const bool hdrOk = detail::readPacketHeaderAt(is, offset, fileSize, hdr);

        if (pending) {
            pending = false;
            if (hdrOk && hdr.first_row_index >= pendingFirstRow) {
                commit(pendingOffset, hdr.first_row_index - pendingFirstRow, pendingEnd);
            } else {
                // The pending packet is the last one: count and verify it.
                const PacketScan last = scanAt(pendingOffset, true);
                if (last.complete) commit(pendingOffset, last.rows, last.end);
                else               setTail(pendingOffset, last);
                break;
            }
        }

        // Footer, end of file, a cut header or garbage — or a header that does
        // not continue the row count (not a packet of this chain).
        if (!hdrOk || hdr.first_row_index != report.rows) break;

        const PacketScan scan = scanAt(offset, verifyAll);
        if (!scan.complete) {
            setTail(offset, scan);
            break;
        }
        if (scan.counted) {
            commit(offset, scan.rows, scan.end);
        } else {
            pending         = true;
            pendingOffset   = offset;
            pendingFirstRow = hdr.first_row_index;
            pendingEnd      = scan.end;
        }
        offset = scan.end;
    }
    return report;
}

/// Result of scanStreamRows().
struct StreamScan {
    uint64_t rows = 0;   ///< rows the sequential reader delivers before the end or the first damage
    uint64_t end  = 0;   ///< offset just past the last of them; the file size if the file is complete
};

/**
 * @brief Count the rows of a stream-mode file, which has neither packets nor a footer.
 *
 * Checks the framing and the checksum of every row but decodes none.
 * @param is              the file, opened in binary mode; position and state are not restored
 * @param header          its file header
 * @param firstRowOffset  where the first row starts, right after the header
 * @param columnCount     detail::dataColumnCount(): only rows without data are empty in every row codec
 */
inline StreamScan scanStreamRows(std::istream& is, const FileHeader& header,
                                 uint64_t firstRowOffset, size_t columnCount) {
    const size_t maxRowLength = header.getCompressionLevel() > 0 ? MAX_COMPRESSED_ROW_LENGTH : MAX_ROW_LENGTH;
    StreamScan scan;
    scan.end = firstRowOffset;
    ByteBuffer row;
    is.clear();
    is.seekg(static_cast<std::streamoff>(firstRowOffset));
    while (true) {
        uint64_t rowLen = 0;
        uint64_t size   = 0;
        try {
            size = vleDecode<uint64_t, true>(is, rowLen);
        } catch (const std::exception&) {
            return scan;
        }
        if (rowLen == 0) {   // repeats the row before
            const bool valid = columnCount == 0 ||
                               (header.hasFlag(FileFlags::ZERO_ORDER_HOLD) && scan.rows > 0);
            if (!valid) return scan;
        } else {
            if (rowLen > maxRowLength) return scan;
            uint32_t expected = 0;
            row.resize(static_cast<size_t>(rowLen));
            is.read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(rowLen));
            is.read(reinterpret_cast<char*>(&expected), sizeof(expected));
            if (!is || Checksum::compute32(row.data(), row.size()) != expected) return scan;
            size += rowLen + sizeof(expected);
        }
        ++scan.rows;
        scan.end += size;
    }
}

} // namespace bcsv
