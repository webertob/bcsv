/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvRepair.cpp
 * @brief CLI tool to repair BCSV files from interrupted write processes
 *
 * Recovers data from BCSV files where the writer was interrupted before
 * completing the write. Supports all five file codecs:
 *
 *   Packet-based (packet, packet_lz4, packet_lz4_batch):
 *     Keeps the complete packets bcsv::scanPackets() finds (the walk
 *     ReaderDirectAccess uses to rebuild a footer), salvages the complete
 *     rows of a row-framed packet cut by the end of the file, and writes a
 *     footer whose row count is what the sequential reader then delivers.
 *
 *   Stream-based (stream, stream_lz4):
 *     Walks row-by-row using per-row XXH32 checksums, truncates at the
 *     last valid row. Stream files have no footer by design.
 *
 * Two output modes:
 *   Copy mode     (-o FILE)    Write repaired file to a new location
 *   In-place mode (--in-place) Replace the damaged end of the original file. A
 *                              write that fails is rolled back, and a repair that
 *                              loses rows, or cannot tell, needs a --backup. The
 *                              batch packet that a crash cut may be dropped.
 *
 * Note on LZ4 batch codec: The packet_lz4_batch codec wraps the entire packet
 * payload in a single LZ4 frame. If the frame is truncated, decompression fails
 * and zero rows can be recovered from that packet.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <bcsv/bcsv.h>
#include <bcsv/vle.hpp>
#include <bcsv/file_footer.h>
#include <bcsv/checksum.hpp>
#include "cli_app.h"

// ── Configuration ───────────────────────────────────────────────────

struct Config {
    std::string input_file;
    std::string output_file;                  // empty → no copy mode

    bool in_place   = false;
    bool backup     = false;
    bool deep       = false;                  // also checksum batch packets that have a successor
    bool dry_run    = false;
    bool json       = false;
    bool verbose    = false;
};

// ── Repair result ───────────────────────────────────────────────────

struct RepairResult {
    size_t   packets_found      = 0;          // total valid packets discovered
    size_t   packets_discarded  = 0;          // packets with bad payload checksums or truncated
    uint64_t rows_recovered     = 0;          // total rows in valid packets (or valid stream rows)
    uint64_t rows_recovered_partial = 0;      // rows recovered from broken last packet
    std::optional<uint64_t> rows_discarded = 0; // rows the file held that the repair drops; empty: cannot be known
    bool     only_a_cut_packet  = false;      // rows_discarded is empty because of one batch packet cut by a crash
    uint64_t file_size_original = 0;
    uint64_t bytes_trimmed      = 0;          // bytes removed (broken tail)
    uint64_t footer_size        = 0;          // bytes of new footer written
    bool     had_damage         = false;      // any damage detected
    bool     had_footer         = false;      // original file had a valid footer
    bool     is_stream_mode     = false;      // file uses stream codec
    std::string backup;                       // --backup: the copy that was made
    std::string error;                        // fatal error message, empty on success
    std::vector<std::string> warnings;        // non-fatal issues
};

// ── JSON helpers ────────────────────────────────────────────────────

using bcsv_cli::jsonStr;

// ── Row walking ─────────────────────────────────────────────────────

/// What a walk over a sequence of row records found.
struct RowWalk {
    enum class Stop { END, CUT, DAMAGED };    // all bytes used / record cut by the end of the file / anything else

    uint64_t rows           = 0;              // valid rows
    uint64_t end            = 0;              // file offset just past the last valid row
    uint64_t repeats_at_end = 0;              // how many of them are ZoH repeats at the very end
    uint64_t largest_record = 0;              // bytes of the largest record
    Stop     stop           = Stop::END;
    std::string error;                        // why it stopped, if there is more to say than the packet scan does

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
    bool no_columns;   // none with data: every row is empty

    bool allowed(uint64_t rows_before) const {
        return no_columns || (zoh && rows_before > 0);
    }
};

/// Repeats at the end of a zero-order-hold file from which on they are reported.
constexpr uint64_t ZERO_TAIL_WARNING_ROWS = 512;

static std::string zeroTailWarning(uint64_t repeats) {
    return "The last " + std::to_string(repeats) + " rows only repeat the row before them. They are "
           "zero bytes in the file, and a crash can leave zero bytes too: check that the "
           "signals really were constant";
}

/**
 * @brief Walk a stream file row by row, verifying per-row XXH32 checksums.
 *
 * Wire format per row:  VLE(row_len) | row_bytes | uint32_t(XXH32)
 * ZoH repeat:           VLE(0)       (no payload, no checksum; see ZeroRecords)
 *
 * Uses bulk I/O with a sliding buffer. Rows are validated in-memory;
 * individual read() calls only happen at buffer refill boundaries.
 *
 * @param is           Input stream positioned at the first row (right after FileHeader)
 * @param verbose      Print per-row progress
 * @param zero         Where a record of length 0 is a row
 * @param maxRowLength Maximum accepted wire row length (raw rows: MAX_ROW_LENGTH;
 *                     LZ4 stream: compressed bound, which can exceed MAX_ROW_LENGTH)
 */
static RowWalk walkStreamRows(std::ifstream& is, bool verbose, size_t maxRowLength,
                              ZeroRecords zero) {
    RowWalk walk;
    walk.end = static_cast<uint64_t>(is.tellg());

    // Initial 1 MB buffer; grows dynamically if a row exceeds capacity.
    // MAX_ROW_LENGTH is ~16 MB, so worst case we resize once to ~17 MB.
    size_t buf_cap = 1024 * 1024;
    std::vector<char> buffer(buf_cap);
    size_t buf_len = 0;
    size_t buf_pos = 0;
    uint64_t buf_file_offset = walk.end;
    bool eof_reached = false;

    // Shift remaining data to front and read more from disk
    auto refill = [&]() {
        if (eof_reached) return;
        size_t remaining = buf_len - buf_pos;
        if (buf_pos > 0 && remaining > 0) {
            std::memmove(buffer.data(), buffer.data() + buf_pos, remaining);
        }
        buf_file_offset += buf_pos;
        buf_len = remaining;
        buf_pos = 0;
        size_t to_read = buf_cap - buf_len;
        if (to_read > 0) {
            is.read(buffer.data() + buf_len, static_cast<std::streamsize>(to_read));
            auto got = static_cast<size_t>(is.gcount());
            buf_len += got;
            if (got < to_read) eof_reached = true;
        }
    };

    // Grow buffer if needed so it can hold `needed` contiguous bytes after
    // compaction, then refill.  MUST refill even when needed <= buf_cap: the
    // row may simply straddle the current buffer boundary.
    auto growAndRefill = [&](size_t needed) {
        if (needed > buf_cap) {
            buf_cap = needed + 1024 * 1024;  // add 1 MB headroom
            buffer.resize(buf_cap);
        }
        refill();
    };

    while (true) {
        // Refill before the buffer runs low, not only after a row with data: a
        // long run of one-byte repeats must not end the walk at a buffer boundary.
        if (!eof_reached && buf_len - buf_pos < std::min<size_t>(65536, buf_cap / 16)) {
            refill();
        }
        if (buf_pos == buf_len) break;   // Stop::END

        size_t avail = buf_len - buf_pos;
        const auto* ptr = reinterpret_cast<const std::byte*>(buffer.data() + buf_pos);

        // Decode VLE row length
        uint64_t rowLen = 0;
        size_t vle_bytes = 0;
        try {
            vle_bytes = bcsv::vleDecode<uint64_t, true>(rowLen, ptr, avail);
        } catch (...) {
            // Possibly truncated VLE at buffer boundary — try refill
            if (!eof_reached && avail < 10) {
                refill();
                avail = buf_len - buf_pos;
                ptr = reinterpret_cast<const std::byte*>(buffer.data() + buf_pos);
                try {
                    vle_bytes = bcsv::vleDecode<uint64_t, true>(rowLen, ptr, avail);
                } catch (...) {
                    walk.stop = eof_reached && avail < 10 ? RowWalk::Stop::CUT : RowWalk::Stop::DAMAGED;
                    break;
                }
            } else {
                walk.stop = eof_reached && avail < 10 ? RowWalk::Stop::CUT : RowWalk::Stop::DAMAGED;
                break;
            }
        }

        if (rowLen == 0) {
            if (!zero.allowed(walk.rows)) {
                walk.stop = RowWalk::Stop::DAMAGED;
                break;
            }
            // ZoH repeat — no payload, no checksum
            buf_pos += vle_bytes;
            walk.add(vle_bytes, true);
            continue;
        }

        if (rowLen > maxRowLength) {
            walk.stop = RowWalk::Stop::DAMAGED;
            break;
        }

        // Total bytes for this row: VLE + payload + XXH32
        size_t row_total = vle_bytes + static_cast<size_t>(rowLen) + sizeof(uint32_t);

        // Ensure the full row is in the buffer
        if (buf_pos + row_total > buf_len) {
            if (!eof_reached) {
                growAndRefill(row_total);
            }
            if (buf_pos + row_total > buf_len) {
                walk.stop = RowWalk::Stop::CUT;
                break;
            }
        }

        // Validate XXH32 checksum
        const char* row_data = buffer.data() + buf_pos + vle_bytes;
        uint32_t expected_hash = 0;
        std::memcpy(&expected_hash, row_data + rowLen, sizeof(expected_hash));
        uint32_t actual_hash = bcsv::Checksum::compute32(row_data, static_cast<size_t>(rowLen));

        if (actual_hash != expected_hash) {
            if (verbose) {
                std::cerr << "    Row " << walk.rows
                          << " @ offset " << (buf_file_offset + buf_pos)
                          << ": checksum mismatch\n";
            }
            walk.stop = RowWalk::Stop::DAMAGED;
            break;
        }

        buf_pos += row_total;
        walk.add(row_total, false);

        if (verbose && (walk.rows % 10000 == 0)) {
            std::cerr << "    " << walk.rows << " rows validated ...\r";
        }
    }

    if (verbose && walk.rows >= 10000) {
        std::cerr << "\n";
    }
    return walk;
}

/// Whether the bytes from `begin` to the end of a stream file end with a complete
/// row. Then the row at `begin` was not cut by a crash: its length is damaged.
static bool endsWithAStreamRow(const std::string& path, uint64_t begin, uint64_t file_size) {
    std::string rest(static_cast<size_t>(file_size - begin), '\0');
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(begin));
    if (!is.read(rest.data(), static_cast<std::streamsize>(rest.size()))) return true;   // cannot tell
    for (size_t pos = 1; pos + sizeof(uint32_t) < rest.size(); ++pos) {
        const size_t avail = rest.size() - pos;
        uint64_t length = 0;
        size_t prefix = 0;
        try {
            prefix = bcsv::vleDecode<uint64_t, true>(
                length, reinterpret_cast<const std::byte*>(rest.data() + pos), avail);
        } catch (const std::exception&) {
            continue;
        }
        if (length == 0 || length != avail - prefix - sizeof(uint32_t)) continue;
        uint32_t expected = 0;
        std::memcpy(&expected, rest.data() + rest.size() - sizeof(expected), sizeof(expected));
        if (bcsv::Checksum::compute32(rest.data() + pos + prefix, static_cast<size_t>(length)) == expected) {
            return true;
        }
    }
    return false;
}

// walkStreamLZ4Rows is identical to walkStreamRows — the XXH32 checksum
// covers the compressed block in both cases, so no separate function needed.

// ── Partial packet recovery ─────────────────────────────────────────

/// The offset behind the last byte that is not zero, or `from`: a crash can leave zero bytes at the end.
static uint64_t endOfContent(const std::string& path, uint64_t from, uint64_t file_size) {
    std::ifstream is(path, std::ios::binary);
    std::vector<char> chunk(64 * 1024);
    for (uint64_t end = file_size; end > from;) {
        const uint64_t size = std::min<uint64_t>(chunk.size(), end - from);
        is.seekg(static_cast<std::streamoff>(end - size));
        if (!is.read(chunk.data(), static_cast<std::streamsize>(size))) return end;   // cannot tell
        const auto last = std::string_view(chunk.data(), static_cast<size_t>(size)).find_last_not_of('\0');
        if (last != std::string_view::npos) return end - size + last + 1;
        end -= size;
    }
    return from;
}

/// The rows that the readers deliver from the row-framed packet at `offset`: up to the
/// end of the packet or file, or the first record that is no row or cannot be decoded.
/// That one was cut (Stop::CUT) if the file ends in it, or if its end is among the zero
/// bytes behind `content_end`; otherwise it is damaged.
static RowWalk walkCutPacket(const std::string& path, const bcsv::FileHeader& header,
                             const bcsv::Layout& layout, uint64_t offset, uint64_t content_end) {
    const ZeroRecords zero{header.hasFlag(bcsv::FileFlags::ZERO_ORDER_HOLD),
                           bcsv::detail::dataColumnCount(layout) == 0};
    std::ifstream is(path, std::ios::binary);
    RowWalk walk;
    walk.end = offset + sizeof(bcsv::PacketHeader);
    walk.stop = RowWalk::Stop::CUT;
    bcsv::Row row(layout);
    bcsv::FileCodecDispatch file_codec;
    bcsv::RowCodecDispatch<bcsv::Layout> row_codec;
    try {
        file_codec.select(header.versionMinor(), header.getCompressionLevel(), header.getFlags());
        row_codec.selectCodec(header.versionMinor(), header.getFlags(), row.layout());
        is.seekg(static_cast<std::streamoff>(bcsv::FileHeader::getBinarySize(layout)));
        file_codec.setupRead(is, header);
        if (!file_codec.seekToPacket(is, static_cast<std::streamoff>(offset))) return walk;
        while (true) {
            const auto bytes = file_codec.readRow(is);
            if (bytes.data() == bcsv::EOF_SENTINEL.data()) return walk;
            const auto end = static_cast<uint64_t>(std::streamoff(is.tellg()));
            const bool repeat = bytes.data() == bcsv::ZOH_REPEAT_SENTINEL.data();
            if (repeat && !zero.allowed(walk.rows)) {
                // Of more than one byte: the start of an end marker, with zeros behind it.
                const bool marker = end - walk.end > 1 && end > content_end;
                walk.stop = marker ? RowWalk::Stop::CUT : RowWalk::Stop::DAMAGED;
                walk.error = "zero bytes where a row should start, the last row may be wrong";
                return walk;
            }
            if (!repeat) row_codec.deserialize(bytes, row);
            walk.add(end - walk.end, repeat);
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& ex) {
        const bool cut = is.good() && static_cast<uint64_t>(std::streamoff(is.tellg())) > content_end;
        walk.stop = cut ? RowWalk::Stop::CUT : RowWalk::Stop::DAMAGED;
        walk.error = ex.what();
        return walk;
    }
}

/// Whether the file holds only zero bytes from `begin` on.
static bool onlyZerosFrom(const std::string& path, uint64_t begin) {
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(begin));
    std::vector<char> buf(64 * 1024);
    while (is.read(buf.data(), static_cast<std::streamsize>(buf.size())), is.gcount() > 0) {
        if (std::any_of(buf.begin(), buf.begin() + is.gcount(), [](char c) { return c != 0; })) return false;
    }
    return is.eof();
}

/// Whether zero bytes behind a row are what a crash left. They are repeats if the
/// header has lost its ZERO_ORDER_HOLD flag. Then it says flat, but the first row, at
/// `first_row`, has a bit for every column. A compressed row is not looked into.
static bool zerosAreNoRepeats(const std::string& path, const bcsv::FileHeader& header,
                              const bcsv::Layout& layout, uint64_t first_row) {
    if (header.hasFlag(bcsv::FileFlags::DELTA_ENCODING)) return true;   // has no repeats
    const auto& types = layout.columnTypes();
    const auto bools = static_cast<size_t>(std::count(types.begin(), types.end(), bcsv::ColumnType::BOOL));
    if (header.getCompressionLevel() > 0 || (bools + 7) / 8 == (types.size() + 7) / 8) return false;
    try {
        std::ifstream is(path, std::ios::binary);
        is.seekg(static_cast<std::streamoff>(first_row));
        uint64_t length = 0;
        bcsv::vleDecode<uint64_t, true>(is, length);
        if (length == 0 || length > bcsv::MAX_ROW_LENGTH) return false;
        std::vector<std::byte> stored(static_cast<size_t>(length));
        if (!is.read(reinterpret_cast<char*>(stored.data()), static_cast<std::streamsize>(length))) return false;
        bcsv::Row row(layout);
        bcsv::RowCodecFlat001<bcsv::Layout> flat;
        flat.setup(row.layout());
        flat.deserialize(stored, row);
        bcsv::ByteBuffer buffer;
        const auto again = flat.serialize(row, buffer);
        return std::equal(again.begin(), again.end(), stored.begin(), stored.end());
    } catch (const std::exception&) {
        return false;
    }
}

/// Whether the bytes from `begin` on, behind the last complete packet, hold no
/// packet: nothing, (the start of) a footer, a cut packet header or zero bytes. The
/// rows of a file without columns are zero bytes too.
static bool holdsNoPacket(const std::string& path, uint64_t begin, uint64_t file_size, bool no_columns) {
    if (begin >= file_size) return true;
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(begin));
    char magic[4] = {};
    is.read(magic, sizeof(magic));
    const auto got = static_cast<size_t>(is.gcount());
    if (got == 0) return false;   // cannot tell
    if (std::memcmp(magic, bcsv::MAGIC_BYTES_FOOTER_BIDX, got) == 0) return true;
    if (file_size - begin < sizeof(bcsv::PacketHeader)
        && std::memcmp(magic, bcsv::MAGIC_BYTES_PCKT, got) == 0) return true;
    return !no_columns && onlyZerosFrom(path, begin);
}

/// Whether the packets make sense as batch packets. A file that is not marked as
/// such has a damaged header then, and the rows found in it are none.
static bool looksLikeBatchFile(const std::string& path, bcsv::FileHeader header, uint64_t first_packet) {
    header.setFlag(bcsv::FileFlags::BATCH_COMPRESS, true);
    if (header.getCompressionLevel() == 0) header.setCompressionLevel(1);
    std::ifstream is(path, std::ios::binary);
    return !bcsv::scanPackets(is, header, first_packet, false).index.empty();
}

/// Whether all that is lost is one batch packet that the end of the file cuts: the
/// packet before it is verified, and nothing that belongs to a file follows. A
/// damaged size makes a packet look cut too; then a packet or a footer follows, or
/// the bytes up to the end of the file are the whole packet.
static bool onlyACutBatchPacketIsLeft([[maybe_unused]] const std::string& path,
                                      [[maybe_unused]] const bcsv::FileHeader& header,
                                      [[maybe_unused]] const bcsv::PacketScanReport& scan,
                                      [[maybe_unused]] uint64_t file_size) {
#ifdef BCSV_HAS_BATCH_CODEC
    if (!scan.has_tail || !scan.tail.truncated || scan.rows == 0) return false;
    std::ifstream is(path, std::ios::binary);
    const uint64_t last = scan.index.back().byte_offset + sizeof(bcsv::PacketHeader);
    is.seekg(static_cast<std::streamoff>(last));
    if (!bcsv::FileCodecPacketLZ4Batch001::scanPacket(is, last, file_size, header.getPacketSize(), true).complete) {
        return false;
    }

    // Less than the declared size of the packet, which its header limits.
    const uint64_t begin = scan.tail_offset + sizeof(bcsv::PacketHeader);
    std::string rest(static_cast<size_t>(file_size - begin), '\0');
    is.clear();
    is.seekg(static_cast<std::streamoff>(begin));
    if (!is.read(rest.data(), static_cast<std::streamsize>(rest.size()))) return false;

    auto magicAt = [&](size_t pos, const char* magic) {
        return pos + 4 <= rest.size() && std::memcmp(rest.data() + pos, magic, 4) == 0;
    };
    const size_t footer_end = sizeof(bcsv::FileFooter::ConstSection);
    if (rest.size() >= footer_end && magicAt(rest.size() - footer_end, bcsv::MAGIC_BYTES_FOOTER_EIDX)) return false;
    for (size_t pos = 0; pos + sizeof(bcsv::PacketHeader) <= rest.size(); ++pos) {
        if (magicAt(pos, bcsv::MAGIC_BYTES_PCKT)) {
            bcsv::PacketHeader next;
            std::memcpy(&next, rest.data() + pos, sizeof(next));
            if (next.validate()) return false;
        } else if (magicAt(pos, bcsv::MAGIC_BYTES_FOOTER_BIDX)) {
            // A footer starts with the entry of the first packet, or has no index.
            uint64_t offset = 0;
            std::memcpy(&offset, rest.data() + pos + 4, sizeof(offset));
            if (offset == scan.index.front().byte_offset || magicAt(pos + 4, bcsv::MAGIC_BYTES_FOOTER_EIDX)) return false;
        }
    }

    constexpr size_t FRAME = 2 * sizeof(uint32_t) + sizeof(uint64_t);   // sizes, checksum
    if (rest.size() < FRAME) return true;
    uint32_t uncompressed = 0;
    uint64_t expected = 0;
    std::memcpy(&uncompressed, rest.data(), sizeof(uncompressed));
    std::memcpy(&expected, rest.data() + rest.size() - sizeof(expected), sizeof(expected));
    std::string payload(uncompressed, '\0');
    const int got = LZ4_decompress_safe(rest.data() + 2 * sizeof(uint32_t), payload.data(),
                                        static_cast<int>(rest.size() - FRAME), static_cast<int>(uncompressed));
    if (got < 0 || static_cast<uint32_t>(got) != uncompressed) return true;
    bcsv::Checksum::Streaming hash;
    hash.update(payload.data(), payload.size());
    return hash.finalize() != expected;
#else
    return false;
#endif
}

/**
 * @brief Compute the packet xxHash64 for the given byte range.
 *
 * Reads from startOffset to endOffset, feeding all bytes into a
 * streaming xxHash64. Used to produce a correct checksum when writing
 * a partial packet terminator.
 *
 * @param filepath      Path to the BCSV file
 * @param startOffset   First byte (right after PacketHeader)
 * @param endOffset     One past the last byte to hash
 * @param[out] vleTermBytes  VLE-encoded PCKT_TERMINATOR bytes (to append after hash)
 * @param[out] vleTermLen    Number of bytes in vleTermBytes
 * @param[out] outHash       The finalized xxHash64 covering [startOffset..endOffset) + PCKT_TERMINATOR VLE
 * @return true if exactly endOffset-startOffset bytes were read; false on I/O error/short read
 */
static bool computePartialPacketHash(const std::string& filepath,
                                     uint64_t startOffset, uint64_t endOffset,
                                     uint8_t* vleTermBytes, size_t& vleTermLen,
                                     uint64_t& outHash) {
    bcsv::Checksum::Streaming hash;

    if (endOffset < startOffset) return false;

    // Feed all row data (VLE lengths + payloads) to the hash
    std::ifstream is(filepath, std::ios::binary);
    if (!is) return false;
    is.seekg(static_cast<std::streamoff>(startOffset));
    if (!is) return false;

    constexpr size_t BUF_SIZE = 64 * 1024;
    char buf[BUF_SIZE];
    uint64_t remaining = endOffset - startOffset;
    while (remaining > 0) {
        size_t to_read = std::min(static_cast<size_t>(remaining), BUF_SIZE);
        is.read(buf, static_cast<std::streamsize>(to_read));
        auto got = is.gcount();
        if (got <= 0) break;
        hash.update(buf, static_cast<size_t>(got));
        remaining -= static_cast<uint64_t>(got);
    }
    if (remaining != 0) return false;

    // Encode PCKT_TERMINATOR as VLE and feed to hash
    uint64_t vle_buf;
    vleTermLen = bcsv::vleEncode<uint64_t, true>(bcsv::PCKT_TERMINATOR, &vle_buf, sizeof(vle_buf));
    std::memcpy(vleTermBytes, &vle_buf, vleTermLen);
    hash.update(vleTermBytes, vleTermLen);

    outHash = hash.finalize();
    return true;
}

/// Whether the checksum behind the rows in [start, end) and the end marker is right as
/// far as it was written: up to `content_end`, zero bytes follow. True if none of it was.
static bool checksumMatchesUpTo(const std::string& path, uint64_t start, uint64_t end, uint64_t content_end) {
    uint8_t marker[8];
    size_t marker_size = 0;
    uint64_t checksum = 0;
    if (!computePartialPacketHash(path, start, end, marker, marker_size, checksum)) return false;
    if (content_end <= end + marker_size) return true;
    const uint64_t written = content_end - end - marker_size;
    uint64_t stored = 0;
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(end + marker_size));
    return written <= sizeof(stored) && is.read(reinterpret_cast<char*>(&stored), static_cast<std::streamsize>(written))
        && std::memcmp(&stored, &checksum, static_cast<size_t>(written)) == 0;
}

// ── Output helpers ──────────────────────────────────────────────────

/// Flush and close an output file, so that a full disk shows here and not in the
/// destructor, which would drop it. Returns false if any write failed.
template<typename Stream>
static bool closeChecked(Stream& os) {
    os.flush();
    const bool ok = os.good();
    os.close();
    return ok && !os.fail();
}

/// Copy exactly `count` bytes from src to dst using 1 MB chunks.
/// Returns empty string on success, error message on failure.
static std::string copyFileRange(std::ifstream& src, std::ostream& dst, uint64_t count) {
    constexpr size_t BUF_SIZE = 1024 * 1024;
    std::vector<char> buf(BUF_SIZE);
    uint64_t remaining = count;
    while (remaining > 0 && src && dst) {
        size_t to_read = std::min(static_cast<size_t>(remaining), BUF_SIZE);
        src.read(buf.data(), static_cast<std::streamsize>(to_read));
        auto got = src.gcount();
        if (got <= 0) break;
        dst.write(buf.data(), got);
        remaining -= static_cast<uint64_t>(got);
    }
    if (!dst) return "Write error during copy.";
    if (remaining != 0) {
        return "Read error during copy: input ended " + std::to_string(remaining) +
               " bytes before the expected truncation point.";
    }
    return {};
}

/// True if two path strings resolve to the same file (lexically, via
/// canonicalization, or via filesystem equivalence for existing files).
static bool pathsReferToSameFile(const std::string& a, const std::string& b) {
    std::error_code ec;
    if (std::filesystem::exists(a, ec) && !ec &&
        std::filesystem::exists(b, ec) && !ec) {
        const bool equivalent = std::filesystem::equivalent(a, b, ec);
        if (!ec && equivalent) return true;
    }

    auto normalize = [](const std::string& p) {
        std::error_code e;
        auto absPath = std::filesystem::absolute(p, e);
        if (e) return std::filesystem::path(p);
        auto weak = std::filesystem::weakly_canonical(absPath, e);
        if (e) return absPath;
        return weak;
    };
    return normalize(a) == normalize(b);
}

/// Copy `path` to FILE.bak, or to FILE.bak.1, .2, ... if that exists: an older
/// backup may be the only good copy. Returns an error message, empty on success.
static std::string makeBackup(const std::string& path, std::string& backup_path) {
    backup_path = path + ".bak";
    std::error_code ec;
    for (unsigned n = 1; std::filesystem::exists(std::filesystem::symlink_status(backup_path, ec)); ++n) {
        backup_path = path + ".bak." + std::to_string(n);
    }
    // Fails rather than overwrites if the name was taken in the meantime.
    if (!std::filesystem::copy_file(path, backup_path, std::filesystem::copy_options::none, ec)) {
        const std::string error = "Failed to create backup " + backup_path + ": " + ec.message()
                                + ". The file was not modified.";
        if (ec != std::errc::file_exists) {
            std::error_code ignored;
            std::filesystem::remove(backup_path, ignored);   // half a copy is no backup
        }
        backup_path.clear();
        return error;
    }
    return {};
}

/// Make the file end with `tail` at `offset`, in place. The new bytes are written
/// first and the file is cut to its new length last, so what is in front of
/// `offset` is never at risk; a write that fails (a full disk, when the file has
/// to grow) is undone. Returns an error message, empty on success.
static std::string replaceTail(const std::string& path, uint64_t offset, const std::string& tail) {
    std::error_code ec;
    const uint64_t old_size = std::filesystem::file_size(path, ec);
    if (ec) return "Cannot read the file size: " + ec.message();

    // The bytes about to be overwritten.
    std::string old(static_cast<size_t>(std::min<uint64_t>(tail.size(), old_size - offset)), '\0');
    {
        std::ifstream is(path, std::ios::binary);
        is.seekg(static_cast<std::streamoff>(offset));
        is.read(old.data(), static_cast<std::streamsize>(old.size()));
        if (is.gcount() != static_cast<std::streamsize>(old.size())) {
            return "Cannot read the end of the file. It was not modified.";
        }
    }
    if (old_size == offset + tail.size() && old == tail) return {};   // nothing to change
    if (!std::fstream(path, std::ios::binary | std::ios::in | std::ios::out)) {
        return "Cannot open the file for writing. It was not modified.";
    }

    auto writeAt = [&](const std::string& bytes) {
        std::fstream os(path, std::ios::binary | std::ios::in | std::ios::out);
        if (!os) return false;
        os.seekp(static_cast<std::streamoff>(offset));
        os.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return closeChecked(os);
    };

    std::string problem;
    if (!writeAt(tail)) {
        problem = "Cannot write the end of the repaired file (disk full?).";
    } else {
        std::filesystem::resize_file(path, offset + tail.size(), ec);
        if (!ec) return {};
        problem = "Cannot set the length of the repaired file: " + ec.message() + ".";
    }
    const bool restored = writeAt(old);
    std::filesystem::resize_file(path, old_size, ec);
    return problem + (restored && !ec
        ? " The file is as it was."
        : " Undoing that failed as well; the recoverable rows are intact, repair the file again.");
}

/// How many of the rows from `first_row` on, all of which a repair would drop, the
/// file still delivers by index, through its footer. Counted per packet by its
/// last row, which takes all the rows before it to read. `cut_packet_rows`: rows
/// in front of the damage in the packet that starts at `first_row`.
static uint64_t rowsReadableByIndex(const std::string& path, uint64_t first_row,
                                    uint64_t cut_packet_rows) {
    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    if (!reader.open(path)) return 0;
    auto readable = [&](uint64_t row) {
        try { return reader.read(static_cast<size_t>(row)); }
        catch (const std::exception&) { return false; }
    };
    const auto index = reader.fileFooter().packetIndex();
    uint64_t rows = 0;
    for (size_t i = 0; i < index.size(); ++i) {
        const uint64_t begin = index[i].first_row;
        const uint64_t end = i + 1 < index.size() ? index[i + 1].first_row : reader.rowCount();
        if (begin < first_row || begin == end) continue;
        if (readable(end - 1)) {
            rows += end - begin;
        } else if (begin == first_row && cut_packet_rows > 0 && cut_packet_rows <= end - begin
                   && readable(begin + cut_packet_rows - 1)) {
            rows += cut_packet_rows;
        }
    }
    return rows;
}

// ── Core repair analysis ────────────────────────────────────────────

/**
 * @brief Analyze a BCSV file and optionally repair it.
 *
 * Walks the file packet-by-packet from the start, validates packet
 * headers (and optionally payloads), builds a new packet index,
 * and reports the results.
 *
 * @param cfg     Parsed CLI configuration
 * @return RepairResult with analysis/repair outcome
 */
static RepairResult analyzeAndRepair(const Config& cfg) {
    RepairResult result;

    // Check file exists
    if (!std::filesystem::exists(cfg.input_file)) {
        result.error = "File does not exist: " + cfg.input_file;
        return result;
    }

    result.file_size_original = std::filesystem::file_size(cfg.input_file);

    // Open input file
    std::ifstream is(cfg.input_file, std::ios::binary);
    if (!is) {
        result.error = "Cannot open file: " + cfg.input_file;
        return result;
    }

    // Read and validate file header
    bcsv::FileHeader file_header;
    bcsv::Layout layout;
    try {
        // Applies the version gate of the reader (VERSIONING.md Rules A/B): repair
        // must refuse future/other-major formats instead of misparsing them.
        file_header.readFromBinary(is, layout);
    } catch (const bcsv::detail::IncompatibleVersionError& ex) {
        result.error = ex.what();
        return result;
    } catch (const std::exception& ex) {
        result.error = std::string("Invalid BCSV header: ") + ex.what();
        return result;
    }

    if (!file_header.isValidMagic()) {
        result.error = "Not a BCSV file (bad magic number).";
        return result;
    }

    // Detect codec type from header flags
    const bool isStreamMode = file_header.hasFlag(bcsv::FileFlags::STREAM_MODE);
    const bool isCompressed = file_header.getCompressionLevel() > 0;
    const size_t header_size = bcsv::FileHeader::getBinarySize(layout);

    result.is_stream_mode = isStreamMode;

    // Check if existing footer is already valid (packet-mode only)
    bcsv::FileFooter existing_footer;
    if (!isStreamMode) {
        std::ifstream check_stream(cfg.input_file, std::ios::binary);
        if (check_stream && existing_footer.read(check_stream)) {
            result.had_footer = true;
        }
    }

    // ─── Stream-mode repair path ────────────────────────────────────
    //
    // Variables shared with packet path for unified output:
    //   cut_offset            — truncation point (valid data ends here)
    //   need_partial_write    — write packet terminator before footer?
    //   partial_data_start    — payload start offset (for hash computation)
    //   partial_cut           — end of recovered rows in partial packet
    //   new_footer            — footer to append (empty for stream)
    //
    uint64_t cut_offset = header_size;
    bool need_partial_write = false;
    uint64_t partial_data_start = 0;
    uint64_t partial_cut = 0;
    bcsv::FileFooter new_footer;

    const ZeroRecords zero{file_header.hasFlag(bcsv::FileFlags::ZERO_ORDER_HOLD),
                           bcsv::detail::dataColumnCount(layout) == 0};

    // A record cut by the end of the file is one row that never was complete. But
    // a damaged length can make any record look cut, with whole rows behind it:
    // only a remainder of the size of a row is taken for the plain case.
    auto onlyACutRowIsLeft = [&](const RowWalk& walk, uint64_t content_end) {
        return walk.stop == RowWalk::Stop::CUT
            && content_end <= walk.end + 2 * walk.largest_record;
    };

    if (isStreamMode) {
        // Stream files: walk row-by-row using per-row XXH32 checksums
        is.clear();
        is.seekg(static_cast<std::streamoff>(header_size));

        // Both raw and LZ4 stream formats use the same wire layout for validation
        // (XXH32 covers the on-disk bytes in both cases).  For LZ4 the length
        // prefix is the COMPRESSED row size, which may exceed MAX_ROW_LENGTH.
        const size_t maxStreamRowLen = isCompressed
            ? bcsv::MAX_COMPRESSED_ROW_LENGTH
            : bcsv::MAX_ROW_LENGTH;
        const RowWalk walk = walkStreamRows(is, cfg.verbose, maxStreamRowLen, zero);
        is.close();

        cut_offset = walk.end;
        result.rows_recovered = walk.rows;

        // Detect damage: any trailing bytes beyond the last valid row?
        if (cut_offset < result.file_size_original) {
            result.had_damage = true;
            result.bytes_trimmed = result.file_size_original - cut_offset;
            result.warnings.push_back(
                "Trailing " + std::to_string(result.bytes_trimmed)
                + " bytes after last valid row (truncated/corrupt)");
            const bool zero_fill = walk.rows > 0 && !zero.no_columns && onlyZerosFrom(cfg.input_file, walk.end)
                && zerosAreNoRepeats(cfg.input_file, file_header, layout, header_size);
            if (!zero_fill && (!onlyACutRowIsLeft(walk, result.file_size_original)
                || endsWithAStreamRow(cfg.input_file, walk.end, result.file_size_original))) {
                result.rows_discarded.reset();
            }
        }
        if (walk.repeats_at_end >= ZERO_TAIL_WARNING_ROWS) {
            result.warnings.push_back(zeroTailWarning(walk.repeats_at_end));
        }

        if (cfg.verbose) {
            std::cerr << "  Stream mode (" << (isCompressed ? "LZ4" : "raw")
                      << "): " << walk.rows << " valid rows, cut @ offset " << cut_offset << "\n";
        }

        // Stream has no footer — new_footer stays empty.
        // Fall through to unified output phase.

    } else {

    // ─── Packet-mode repair path ────────────────────────────────────
    //
    // The complete packets are what scanPackets() finds — the same walk
    // ReaderDirectAccess uses to rebuild a footer, so the footer written here
    // holds exactly the rows the sequential reader delivers from the result.
    // --deep only adds decompressing + checksumming batch packets that have a
    // successor (the last complete packet is always verified; packet and
    // packet_lz4 packets are always checksummed).

    const bcsv::PacketScanReport scan =
        bcsv::scanPackets(is, file_header, header_size, cfg.deep);
    is.close();

    if (!scan.error.empty()) {
        // The codec could not be scanned in this build (e.g. batch-LZ4 with
        // BCSV_ENABLE_BATCH_CODEC=OFF).  Refuse instead of writing an empty
        // footer over a file we could not inspect.
        result.error = "Cannot repair file: " + scan.error;
        return result;
    }

    if (cfg.verbose) {
        for (size_t i = 0; i < scan.index.size(); ++i) {
            std::cerr << "  Packet " << i << " @ offset " << scan.index[i].byte_offset
                      << ", first_row=" << scan.index[i].first_row << "\n";
        }
    }

    uint64_t total_rows = scan.rows;
    new_footer = bcsv::FileFooter(scan.index, 0);
    cut_offset = scan.end;

    const uint64_t content_end = endOfContent(cfg.input_file, cut_offset, result.file_size_original);
    bool only_a_cut_row_is_left = false;
    RowWalk salvage;                          // the rows of a last packet that is not complete
    if (scan.has_tail) {
        const size_t tail_idx = scan.index.size();
        const bcsv::PacketScan& tail = scan.tail;
        result.had_damage = true;
        // Zero bytes at the end of the file can also have replaced the end marker of the
        // packet or its checksum; then it is not cut, but its rows are complete.
        if (tail.rows > 0 && (tail.truncated || content_end < result.file_size_original)) {
            salvage = walkCutPacket(cfg.input_file, file_header, layout, scan.tail_offset, content_end);
            if (!tail.truncated && (salvage.stop != RowWalk::Stop::CUT
                || !checksumMatchesUpTo(cfg.input_file, scan.tail_offset + sizeof(bcsv::PacketHeader),
                                        salvage.end, content_end))) {
                salvage = {};
            }
        }
        if (salvage.rows > 0) {
            // Row-framed packet cut by the end of the file: keep its complete
            // rows and close it with a terminator and a checksum over them.
            // (A batch packet is one LZ4 block — nothing of it is recoverable.
            //  A packet whose checksum fails is damaged, not cut: discarded.)
            need_partial_write = true;
            partial_data_start = scan.tail_offset + sizeof(bcsv::PacketHeader);
            partial_cut = salvage.end;
            new_footer.addPacketEntry(scan.tail_offset, scan.rows);
            total_rows += salvage.rows;
            only_a_cut_row_is_left = onlyACutRowIsLeft(salvage, content_end);
            result.rows_recovered_partial = salvage.rows;
            result.warnings.push_back(
                "Packet " + std::to_string(tail_idx) + " ("
                + (salvage.error.empty() ? tail.error : salvage.error)
                + "): " + std::to_string(salvage.rows) + " rows recovered (partial recovery)");
            if (salvage.repeats_at_end >= ZERO_TAIL_WARNING_ROWS) {
                result.warnings.push_back(zeroTailWarning(salvage.repeats_at_end));
            }
            if (cfg.verbose) {
                std::cerr << "  Partial recovery: " << salvage.rows
                          << " rows salvaged from packet " << tail_idx << "\n";
            }
        } else {
            result.packets_discarded = 1;
            result.warnings.push_back(
                "Packet " + std::to_string(tail_idx) + " @ offset " + std::to_string(scan.tail_offset)
                + ": " + tail.error + " - discarded with everything after it");
            if (cfg.verbose) {
                std::cerr << "  Packet " << tail_idx << " discarded: " << tail.error << "\n";
            }
        }
    }

    new_footer.rowCount() = total_rows;
    result.packets_found = new_footer.packetIndex().size();
    if (file_header.hasFlag(bcsv::FileFlags::NO_FILE_INDEX)) {
        new_footer = bcsv::FileFooter(bcsv::PacketIndex{}, total_rows);
    }
    result.rows_recovered = total_rows;

    uint64_t effective_cut = need_partial_write ? partial_cut : cut_offset;
    if (effective_cut < result.file_size_original) {
        result.bytes_trimmed = result.file_size_original - effective_cut;
    }

    if (result.had_footer) {
        // The footer says what the file held. Its packets that the walk did not
        // reach are dropped, whether or not there is anything wrong with them.
        const uint64_t expected = existing_footer.rowCount();
        result.rows_discarded = expected > total_rows ? expected - total_rows : 0;
        const size_t indexed = existing_footer.packetIndex().size();
        if (indexed > result.packets_found) {
            result.packets_discarded = std::max(result.packets_discarded, indexed - result.packets_found);
        }
        if (total_rows != expected) {
            result.had_damage = true;
            result.warnings.push_back(
                "The footer says " + std::to_string(expected) + " rows, the packets hold "
                + std::to_string(total_rows) + (total_rows < expected ? " up to the first damage" : ""));
        }
        if (total_rows < expected) {
            const uint64_t cut_packet_rows = scan.has_tail && !need_partial_write ? scan.tail.rows : 0;
            const uint64_t readable_dropped = rowsReadableByIndex(cfg.input_file, total_rows, cut_packet_rows);
            if (readable_dropped > 0) {
                result.warnings.push_back(
                    std::to_string(readable_dropped) + " of the discarded rows can still be read by index "
                    "(ReaderDirectAccess) from the original file, but not from the repaired one. "
                    "Keep the original");
            }
        } else if (scan.has_tail) {
            // A closed file has no cut packet: what the walk took for rows is not
            // what the footer counts.
            result.rows_discarded.reset();
        }
    } else {
        result.had_damage = true;
        // Without a footer only the bytes behind the last recovered row can tell
        // whether rows are lost: none are if they hold no packet, or one cut row.
        const bool batch = bcsv::resolveFileCodecId(file_header.versionMinor(),
            file_header.getCompressionLevel(), file_header.getFlags()) == bcsv::FileCodecId::PACKET_LZ4_BATCH_001;
        const uint64_t rest = effective_cut + (scan.has_tail ? sizeof(bcsv::PacketHeader) : 0);
        bool nothing_lost = need_partial_write
            ? only_a_cut_row_is_left
              || (!zero.no_columns && onlyZerosFrom(cfg.input_file, effective_cut)
                  && zerosAreNoRepeats(cfg.input_file, file_header, layout, header_size + sizeof(bcsv::PacketHeader)))
            : holdsNoPacket(cfg.input_file, rest, result.file_size_original, zero.no_columns);
        if (!nothing_lost && !batch && !need_partial_write && scan.has_tail && !scan.index.empty()
            && ((scan.tail.truncated && scan.tail.rows == 0) || salvage.stop == RowWalk::Stop::CUT)) {
            // The first row of a packet is cut.
            nothing_lost = content_end <= rest + 2 * walkCutPacket(cfg.input_file, file_header, layout,
                scan.index.back().byte_offset, content_end).largest_record;
        }
        // Without a complete packet nothing has confirmed the codec in the header.
        if (!batch && scan.has_tail && scan.index.empty()
            && looksLikeBatchFile(cfg.input_file, file_header, header_size)) nothing_lost = false;
        if (!nothing_lost) result.rows_discarded.reset();
        result.only_a_cut_packet = !nothing_lost && batch
            && onlyACutBatchPacketIsLeft(cfg.input_file, file_header, scan, result.file_size_original);
    }
    result.footer_size = new_footer.encodedSize();

    } // end of stream/packet analysis branches

    // ─── Unified output phase ───────────────────────────────────────

    if (cfg.dry_run) {
        return result;
    }

    // Everything that goes behind the recovered data, complete before a file is
    // touched. Packet mode always gets a footer - with no complete packet an empty
    // one, so the result is what a writer that closed with zero rows leaves.
    const uint64_t trunc_point = need_partial_write ? partial_cut : cut_offset;
    std::string tail_bytes;
    {
        std::ostringstream tail(std::ios::binary);
        if (need_partial_write) {
            uint8_t vle_term[8];
            size_t vle_len = 0;
            uint64_t checksum = 0;
            if (!computePartialPacketHash(cfg.input_file, partial_data_start, partial_cut,
                                          vle_term, vle_len, checksum)) {
                result.error = "Cannot read the rows of the cut packet.";
                return result;
            }
            tail.write(reinterpret_cast<const char*>(vle_term), static_cast<std::streamsize>(vle_len));
            tail.write(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
        }
        if (!isStreamMode && !new_footer.write(tail)) {
            result.error = "Failed to build the footer.";
            return result;
        }
        tail_bytes = tail.str();
    }

    if (!cfg.output_file.empty()) {
        // Copy mode
        std::ifstream src(cfg.input_file, std::ios::binary);
        if (!src) { result.error = "Cannot reopen input file for reading."; return result; }
        std::ofstream dst(cfg.output_file, std::ios::binary | std::ios::trunc);
        if (!dst) { result.error = "Cannot open output file: " + cfg.output_file; return result; }

        result.error = copyFileRange(src, dst, trunc_point);
        dst.write(tail_bytes.data(), static_cast<std::streamsize>(tail_bytes.size()));
        if (!closeChecked(dst) && result.error.empty()) {
            result.error = "Cannot write the output file completely (disk full?).";
        }
        if (!result.error.empty()) {
            // Half a repair must not pass for a repaired file.
            std::error_code ec;
            if (std::filesystem::is_regular_file(cfg.output_file, ec)
                && std::filesystem::remove(cfg.output_file, ec)) {
                result.error += " The incomplete output file was removed.";
            }
        }
        return result;
    }

    if (cfg.in_place) {
        if (result.rows_discarded != 0u && !result.only_a_cut_packet && !cfg.backup) {
            result.error = "Repairing in place would destroy "
                + (result.rows_discarded ? std::to_string(*result.rows_discarded) : std::string("an unknown number of"))
                + " rows. "
                + (result.rows_recovered == 0
                   ? "No row could be read: the file header may be damaged and the data intact. " : "")
                + "Use -o FILE to write a repaired copy, or add --backup to keep the original. "
                  "The file was not modified.";
            return result;
        }
        if (cfg.backup) {
            result.error = makeBackup(cfg.input_file, result.backup);
            if (!result.error.empty()) return result;
            if (!cfg.json) std::cerr << "Backup written to: " << result.backup << "\n";
        } else {
            std::cerr << "Warning: --in-place modifies the file directly. "
                         "Consider --backup to keep a copy.\n";
        }
        result.error = replaceTail(cfg.input_file, trunc_point, tail_bytes);
    }

    return result;
}

// ── Output formatting ───────────────────────────────────────────────

/// Share of the rows the file held that the repair keeps, in percent; empty when
/// that number of rows cannot be known. 100 only if really none is lost.
static std::optional<double> recoveryPercent(const RepairResult& r) {
    if (!r.rows_discarded) return std::nullopt;
    if (*r.rows_discarded == 0) return 100.0;
    const double pct = static_cast<double>(r.rows_recovered)
                     / static_cast<double>(r.rows_recovered + *r.rows_discarded) * 100.0;
    return std::min(pct, 99.9);
}

static void printResultText(const RepairResult& r, const Config& cfg) {
    std::ostream& os = std::cerr;

    os << "bcsvRepair: " << cfg.input_file << "\n";
    os << "  File size:          " << bcsv_cli::formatBytes(r.file_size_original) << "\n";
    os << "  Codec:              " << (r.is_stream_mode ? "stream" : "packet") << "\n";

    if (!r.is_stream_mode) {
        os << "  Original footer:    " << (r.had_footer ? "present" : "MISSING") << "\n";
        os << "  Packets found:      " << r.packets_found << "\n";
        os << "  Packets discarded:  " << r.packets_discarded << "\n";
    }

    os << "  Rows recovered:     " << r.rows_recovered << "\n";

    if (r.rows_recovered_partial > 0) {
        os << "  Rows from partial:  " << r.rows_recovered_partial << "\n";
    }
    if (!r.rows_discarded) {
        os << "  Rows discarded:     unknown\n";
    } else if (*r.rows_discarded > 0) {
        os << "  Rows discarded:     " << *r.rows_discarded << "\n";
    }

    os << "  Damage detected:    " << (r.had_damage ? "YES" : "no") << "\n";

    if (const auto pct = recoveryPercent(r)) {
        os << std::fixed << std::setprecision(1);
        os << "  Recovery:           " << *pct << "%\n";
    } else {
        os << "  Recovery:           unknown\n";
    }

    if (r.bytes_trimmed > 0) {
        os << "  Bytes trimmed:      " << bcsv_cli::formatBytes(r.bytes_trimmed) << "\n";
    }
    if (r.footer_size > 0) {
        os << "  New footer size:    " << bcsv_cli::formatBytes(r.footer_size) << "\n";
    }

    for (const auto& w : r.warnings) {
        os << "  Warning: " << w << "\n";
    }

    if (!r.error.empty()) {
        os << "  ERROR: " << r.error << "\n";
    }

    if (cfg.dry_run) {
        os << "  Mode: dry-run (no files modified)\n";
    } else if (cfg.in_place) {
        os << "  Mode: in-place repair\n";
    } else {
        os << "  Mode: copy to " << cfg.output_file << "\n";
    }
}

static void printResultJson(const RepairResult& r, const Config& cfg) {
    std::cout << "{\n"
        << "  \"input\": " << jsonStr(cfg.input_file) << ",\n"
        << "  \"file_size\": " << r.file_size_original << ",\n"
        << "  \"is_stream_mode\": " << (r.is_stream_mode ? "true" : "false") << ",\n"
        << "  \"had_footer\": " << (r.had_footer ? "true" : "false") << ",\n"
        << "  \"packets_found\": " << r.packets_found << ",\n"
        << "  \"packets_discarded\": " << r.packets_discarded << ",\n"
        << "  \"rows_recovered\": " << r.rows_recovered << ",\n"
        << "  \"rows_recovered_partial\": " << r.rows_recovered_partial << ",\n"
        << "  \"rows_discarded\": ";

    // null: cannot be known
    if (r.rows_discarded) std::cout << *r.rows_discarded;
    else                  std::cout << "null";
    std::cout << ",\n  \"recovery_pct\": ";
    if (const auto pct = recoveryPercent(r)) std::cout << std::fixed << std::setprecision(1) << *pct;
    else                                     std::cout << "null";
    std::cout << ",\n"
        << "  \"had_damage\": " << (r.had_damage ? "true" : "false") << ",\n"
        << "  \"bytes_trimmed\": " << r.bytes_trimmed << ",\n"
        << "  \"footer_size\": " << r.footer_size << ",\n"
        << "  \"dry_run\": " << (cfg.dry_run ? "true" : "false") << ",\n"
        << "  \"deep\": " << (cfg.deep ? "true" : "false") << ",\n";

    if (!r.backup.empty()) {
        std::cout << "  \"backup\": " << jsonStr(r.backup) << ",\n";
    }
    if (!r.error.empty()) {
        std::cout << "  \"error\": " << jsonStr(r.error) << ",\n";
    }

    std::cout << "  \"warnings\": [";
    for (size_t i = 0; i < r.warnings.size(); ++i) {
        if (i > 0) std::cout << ", ";
        std::cout << jsonStr(r.warnings[i]);
    }
    std::cout << "],\n"
        << "  \"success\": " << (r.error.empty() ? "true" : "false") << "\n"
        << "}\n";
}

// ── main ────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    Config cfg;

    CLI::App app{"Repair BCSV files from interrupted write processes.", "bcsvRepair"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("-i,--input", cfg.input_file, "Input BCSV file");
    app.add_option("input_file", cfg.input_file, "Input BCSV file")
        ->type_name("INPUT_FILE");
    app.add_option("-o,--output", cfg.output_file, "Write repaired file to OUTPUT (copy mode)");
    app.add_flag("--in-place", cfg.in_place, "Modify input file directly (replace its damaged end)");
    app.add_flag("--backup", cfg.backup, "With --in-place: copy original to FILE.bak first (FILE.bak.1, ... if that exists)");
    app.add_flag("--deep", cfg.deep, "Also decompress and checksum every batch-LZ4 packet, not only the last (slower)");
    app.add_flag("--dry-run", cfg.dry_run, "Analyze only - report what the repair would write, modify nothing");
    app.add_flag("--json", cfg.json, "Machine-readable JSON output to stdout");
    app.add_flag("-v,--verbose", cfg.verbose, "Print progress (packets scanned, rows counted)");

    app.footer(
        "Output (one required unless --dry-run): -o FILE (copy) or --in-place.\n"
        "--in-place without --backup refuses a repair that drops rows, or that cannot\n"
        "tell whether it does. The last packet, cut by a crash, may be dropped if complete\n"
        "packets are in front of it.\n\n"
        "Exit codes: 0 = success (or already valid), 1 = repair failed, 2 = argument error\n\n"
        "Examples:\n"
        "  bcsvRepair -i broken.bcsv --dry-run\n"
        "  bcsvRepair -i broken.bcsv -o repaired.bcsv\n"
        "  bcsvRepair -i broken.bcsv --in-place --backup\n"
        "  bcsvRepair -i broken.bcsv -o repaired.bcsv --deep --verbose");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    try {
        if (cfg.input_file.empty())
            throw std::runtime_error("Input file is required (-i FILE).");
        if (!cfg.dry_run && cfg.output_file.empty() && !cfg.in_place)
            throw std::runtime_error(
                "Output mode required: use -o FILE (copy) or --in-place, or --dry-run to analyze only.");
        if (!cfg.output_file.empty() && cfg.in_place)
            throw std::runtime_error("-o and --in-place are mutually exclusive.");
        if (!cfg.output_file.empty() && pathsReferToSameFile(cfg.input_file, cfg.output_file))
            throw std::runtime_error(
                "-o output file must differ from the input file (use --in-place to modify the input directly).");
        if (cfg.backup && !cfg.in_place)
            throw std::runtime_error("--backup is only valid with --in-place.");

        if (cfg.verbose) {
            std::cerr << "bcsvRepair: analyzing " << cfg.input_file << " ...\n";
            if (cfg.deep) std::cerr << "  Deep validation enabled\n";
        }

        RepairResult result = analyzeAndRepair(cfg);

        if (cfg.json) {
            printResultJson(result, cfg);
        } else {
            printResultText(result, cfg);
        }

        if (!result.error.empty()) {
            return 1;
        }

        return 0;

    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 2;
    }
}
