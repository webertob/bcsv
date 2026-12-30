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
 * It is the one definition of "the rows a file holds" without a footer:
 * ReaderDirectAccess indexes its result when it rebuilds a footer
 * (open(path, true), Python Reader.count_rows(), C bcsv_reader_open_ex()),
 * and bcsvRepair writes its result into the new footer.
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
#include "../codec_row/row_codec_dispatch.h"
#include "../definitions.h"
#include "../file_footer.h"
#include "../file_header.h"
#include "../layout.h"
#include "../packet_header.h"
#include "../row.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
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
    inline bool readPacketHeaderAt(std::istream& is, uint64_t offset, uint64_t fileSize,
                                   PacketHeader& header) {
        if (offset + sizeof(PacketHeader) > fileSize) return false;
        is.clear();
        is.seekg(static_cast<std::streamoff>(offset));
        return is.good() && header.read(is);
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
    uint64_t largest_record = 0;   ///< bytes of the largest of them
    uint64_t last_record = 0;      ///< bytes of the last of them
};

/**
 * @brief Count the rows of a stream-mode file, which has neither packets nor a footer.
 *
 * Checks the framing and the checksum of every row but decodes none.
 * @param is              the file, opened in binary mode; position and state are not restored
 * @param header          its file header
 * @param firstRowOffset  where the first row starts, right after the header
 * @param columnCount     number of columns: only rows without columns are empty in every row codec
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
        scan.largest_record = std::max(scan.largest_record, size);
        scan.last_record = size;
    }
}

// ── The end of an interrupted recording ─────────────────────────────────────

namespace detail {

/// What a walk over a sequence of row records found.
struct RowWalk {
    enum class Stop { END, CUT, DAMAGED };    // all bytes used / record cut by the end of the file / anything else

    uint64_t rows           = 0;              // valid rows
    uint64_t end            = 0;              // file offset just past the last valid row
    uint64_t repeats_at_end = 0;              // how many of them are ZoH repeats at the very end
    uint64_t largest_record = 0;              // bytes of the largest record
    Stop     stop           = Stop::END;

    void add(uint64_t record_bytes, bool repeat) {
        ++rows;
        end += record_bytes;
        repeats_at_end = repeat ? repeats_at_end + 1 : 0;
        largest_record = std::max(largest_record, record_bytes);
    }
};

/// Whether a file may hold a record of length 0, a single zero byte. It is a
/// "same as the row before" in a zero-order-hold file, so never its first row.
/// Anywhere else the readers refuse it, and the usual source is a crash: the
/// file system had extended the file but not yet written the data, and those
/// bytes read as zeros.
struct ZeroRecords {
    bool zoh;          // header has ZERO_ORDER_HOLD
    bool no_columns;   // every row is empty

    bool allowed(uint64_t rows_before) const {
        return no_columns || (zoh && rows_before > 0);
    }
};

/// Repeats at the end of a zero-order-hold file from which on they are reported.
inline constexpr uint64_t ZERO_TAIL_WARNING_ROWS = 512;

/// Whether the file goes on behind a cut or damaged row of a stream file, in [from, end): with a
/// row that has a right checksum and is not much larger than the largest one before.
inline bool rowFollows(const std::string& path, uint64_t from, uint64_t end, uint64_t largest_record) {
    if (end - from > MAX_COMPRESSED_ROW_LENGTH + 2 * sizeof(uint64_t)) return true;   // more than one row
    std::string rest(static_cast<size_t>(end - from), '\0');
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(from));
    if (!is.read(rest.data(), static_cast<std::streamsize>(rest.size()))) return true;
    const size_t size = rest.size();
    rest.append(sizeof(uint64_t), '\0');          // so that each length can be decoded
    for (size_t at = 1; at < size; ++at) {
        uint64_t length = 0;
        const size_t row = at + vleDecode<uint64_t, true>(length, rest.data() + at, rest.size() - at);
        if (length == 0 || length > 2 * largest_record || row + length + sizeof(uint32_t) > size) continue;
        uint32_t checksum = 0;
        std::memcpy(&checksum, rest.data() + row + length, sizeof(checksum));
        if (checksum == Checksum::compute32(rest.data() + row, static_cast<size_t>(length))) return true;
    }
    return false;
}

/// The offset behind the last byte that is not zero, or `from`: a crash can leave zero bytes at the end.
inline uint64_t endOfContent(const std::string& path, uint64_t from) {
    std::ifstream is(path, std::ios::binary);
    std::vector<char> chunk(64 * 1024);
    for (uint64_t end = std::filesystem::file_size(path); end > from;) {
        const uint64_t size = std::min<uint64_t>(chunk.size(), end - from);
        is.seekg(static_cast<std::streamoff>(end - size));
        if (!is.read(chunk.data(), static_cast<std::streamsize>(size))) return end;
        const auto last = std::string_view(chunk.data(), static_cast<size_t>(size)).find_last_not_of('\0');
        if (last != std::string_view::npos) return end - size + last + 1;
        end -= size;
    }
    return from;
}

/// The rows at the start of the cut row-framed packet at `offset`, up to the first that is not
/// complete. A row that ends in the zero bytes behind `content_end` was cut, unless the file ends
/// with it; in a zero-order-hold file, where zero bytes are rows too, only if it cannot be decoded.
/// @param decode  false: do not decode the rows, because the header may be wrong
inline RowWalk walkCutPacket(const std::string& path, const FileHeader& header, const Layout& layout,
                             uint64_t offset, uint64_t content_end, bool decode = true) {
    const uint64_t file_size = std::filesystem::file_size(path);
    const ZeroRecords zero{resolveRowCodecId(header.getFlags()) == RowCodecId::ZOH001, layout.columnCount() == 0};
    std::ifstream is(path, std::ios::binary);
    FileCodecDispatch file_codec;
    RowCodecDispatch<Layout> row_codec;
    Row row(layout);
    RowWalk walk;
    walk.end = offset + sizeof(PacketHeader);
    walk.stop = RowWalk::Stop::CUT;
    try {
        file_codec.select(header.getCompressionLevel(), header.getFlags());
        row_codec.selectCodec(header.getFlags(), layout);
        is.seekg(static_cast<std::streamoff>(header.headerSize()));
        file_codec.setupRead(is, header);
        if (!file_codec.seekToPacket(is, static_cast<std::streamoff>(offset))) return walk;
        while (true) {
            const auto bytes = file_codec.readRow(is);
            if (bytes.data() == EOF_SENTINEL.data()) return walk;
            const auto end = static_cast<uint64_t>(is.tellg());
            const bool repeat = bytes.data() == ZOH_REPEAT_SENTINEL.data();
            if (repeat && !zero.allowed(walk.rows)) {
                walk.stop = RowWalk::Stop::DAMAGED;
                return walk;
            }
            if (!repeat && !zero.zoh && end > content_end && end < file_size) return walk;
            if (!repeat && decode) row_codec.deserialize(bytes, row);
            walk.add(end - walk.end, repeat);
        }
    } catch (const std::runtime_error&) {
        // The row does not fit into the file, or zero bytes have replaced its end; else it is damaged.
        if (is.good() && static_cast<uint64_t>(is.tellg()) <= content_end) walk.stop = RowWalk::Stop::DAMAGED;
        return walk;
    }
}

} // namespace detail

} // namespace bcsv
