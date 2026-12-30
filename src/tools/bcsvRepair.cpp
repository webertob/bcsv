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
 * completing the write. Supports all file codecs:
 *
 *   Packet-based (packet, packet_lz4, packet_lz4_batch, packet_zstd_batch):
 *     Keeps the complete packets bcsv::scanPackets() finds (the walk
 *     ReaderDirectAccess uses to rebuild a footer), salvages the complete
 *     rows of a row-framed packet cut by the end of the file, and writes a
 *     footer whose row count is what the sequential reader then delivers.
 *
 *   Stream-based (stream, stream_lz4):
 *     Walks row-by-row using per-row XXH32 checksums, truncates at the
 *     last valid row. Stream files have no footer by design.
 *
 * A file that ends early is a normal case and is repaired in place without more ado.
 * A repair that would drop rows which may still be there refuses to work in place
 * without a --backup. Without rows at all the header is the first suspect: if its
 * damage goes unnoticed (files up to 1.5 have no header checksum), the rows are
 * looked for in the wrong place.
 *
 * Two output modes:
 *   Copy mode     (-o FILE)    Write repaired file to a new location
 *   In-place mode (--in-place) Replace the damaged end of the original file. A
 *                              write that fails is rolled back.
 *
 * Note on the batch codecs: packet_lz4_batch and packet_zstd_batch compress the
 * entire packet payload as one block. If the block is truncated, decompression
 * fails and zero rows can be recovered from that packet.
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
#include <bcsv/section.h>
#include <bcsv/checksum.hpp>
#include "cli_app.h"

// ── Configuration ───────────────────────────────────────────────────

struct Config {
    std::string input_file;
    std::string output_file;                  // empty → no copy mode

    bool in_place   = false;
    bool backup     = false;
    bool deep       = false;                  // also checksum batch packets that have a successor
    bool ignore_header_checksum = false;      // save the rows behind a damaged header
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

static std::string jsonStr(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    out += '"';
    return out;
}

// ── Row walking ─────────────────────────────────────────────────────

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

/// Whether the file goes on behind a cut or damaged row of a stream file, in [from, end): with a
/// row that has a right checksum and is not much larger than the largest one before.
static bool rowFollows(const std::string& path, uint64_t from, uint64_t end, uint64_t largest_record) {
    if (end - from > bcsv::MAX_COMPRESSED_ROW_LENGTH + 2 * sizeof(uint64_t)) return true;   // more than one row
    std::string rest(static_cast<size_t>(end - from), '\0');
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(from));
    if (!is.read(rest.data(), static_cast<std::streamsize>(rest.size()))) return true;
    const size_t size = rest.size();
    rest.append(sizeof(uint64_t), '\0');          // so that each length can be decoded
    for (size_t at = 1; at < size; ++at) {
        uint64_t length = 0;
        const size_t row = at + bcsv::vleDecode<uint64_t, true>(length, rest.data() + at, rest.size() - at);
        if (length == 0 || length > 2 * largest_record || row + length + sizeof(uint32_t) > size) continue;
        uint32_t checksum = 0;
        std::memcpy(&checksum, rest.data() + row + length, sizeof(checksum));
        if (checksum == bcsv::Checksum::compute32(rest.data() + row, static_cast<size_t>(length))) return true;
    }
    return false;
}

// walkStreamLZ4Rows is identical to walkStreamRows — the XXH32 checksum
// covers the compressed block in both cases, so no separate function needed.

// ── Partial packet recovery ─────────────────────────────────────────

/// The offset behind the last byte that is not zero, or `from`: a crash can leave zero bytes at the end.
static uint64_t endOfContent(const std::string& path, uint64_t from) {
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

/// Whether the first row of an uncompressed file proves that it holds flat rows: they have a bit for
/// every BOOL column, zero-order-hold rows one for every column. Compressed rows are not looked into.
static bool firstRowIsFlat(const std::string& path, const bcsv::FileHeader& header, const bcsv::Layout& layout) {
    const auto& types = layout.columnTypes();
    const auto bools = static_cast<size_t>(std::count(types.begin(), types.end(), bcsv::ColumnType::BOOL));
    if (header.getCompressionLevel() > 0 || (bools + 7) / 8 == (types.size() + 7) / 8) return false;
    try {
        std::ifstream is(path, std::ios::binary);
        is.seekg(static_cast<std::streamoff>(header.headerSize()
            + (header.hasFlag(bcsv::FileFlags::STREAM_MODE) ? 0 : sizeof(bcsv::PacketHeader))));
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

/// Whether the bytes from `offset` to the end of the file are a whole batch packet: it looks cut
/// only because its size is damaged.
static bool isWholeBatchPacket(const std::string& path, const bcsv::FileHeader& header, uint64_t offset) {
#ifdef BCSV_HAS_BATCH_CODEC
    constexpr size_t FRAME = 2 * sizeof(uint32_t) + sizeof(uint64_t);   // sizes, checksum
    const uint64_t begin = offset + sizeof(bcsv::PacketHeader), file_size = std::filesystem::file_size(path);
    if (!header.hasFlag(bcsv::FileFlags::BATCH_COMPRESS) || header.getCompressionLevel() == 0
        || file_size < begin + FRAME || file_size - begin > UINT32_MAX) return false;
    std::string packet(static_cast<size_t>(file_size - begin), '\0');
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(begin));
    if (!is.read(packet.data(), static_cast<std::streamsize>(packet.size()))) return true;   // cannot tell
    const auto compressed = static_cast<uint32_t>(packet.size() - FRAME);
    std::memcpy(packet.data() + sizeof(uint32_t), &compressed, sizeof(compressed));
    const size_t size = packet.size();
    std::istringstream whole(std::move(packet), std::ios::binary);
    return bcsv::FileCodecPacketBatch001::scanPacket(whole, 0, size, header, true).complete;
#else
    (void)path; (void)header; (void)offset;
    return false;
#endif
}

/// Walk the complete rows scanPackets() found in a cut row-framed packet, in
/// [start, end), up to the first zero-length record that is not a row. A row that
/// ends in the zero bytes behind `content_end` was cut, unless the file ends with it.
static RowWalk walkCutPacket(const std::string& filepath, uint64_t start, uint64_t end,
                             uint64_t content_end, ZeroRecords zero) {
    const uint64_t file_size = std::filesystem::file_size(filepath);
    RowWalk walk;
    walk.end = start;
    std::ifstream is(filepath, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(start));
    while (walk.end < end) {
        uint64_t rowLen = 0;
        size_t vle_bytes = 0;
        try {
            vle_bytes = bcsv::vleDecode<uint64_t, true>(is, rowLen);
        } catch (const std::exception&) {
            walk.stop = RowWalk::Stop::DAMAGED;   // the file changed under us
            return walk;
        }
        if (rowLen == 0 && !zero.allowed(walk.rows)) {
            walk.stop = RowWalk::Stop::DAMAGED;
            return walk;
        }
        const uint64_t row_end = walk.end + vle_bytes + rowLen;
        if (!zero.zoh && rowLen > 0 && row_end > content_end && row_end < file_size) break;
        is.ignore(static_cast<std::streamsize>(rowLen));
        walk.add(vle_bytes + rowLen, rowLen == 0);
    }
    walk.stop = RowWalk::Stop::CUT;
    return walk;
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
/// in front of the damage in the packet that starts at `first_row`. 0 if the
/// file does not open, which says nothing about the rows.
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

/// The metadata section of a damaged footer that starts at `offset`. It has its own
/// checksum. Empty if there is none, or if it is damaged too.
static bcsv::ByteBuffer metadataOfDamagedFooter(const std::string& path, uint64_t offset, uint64_t file_size) {
    uint32_t magic = 0;
    std::ifstream is(path, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(offset));
    if (!is.read(reinterpret_cast<char*>(&magic), sizeof(magic)) || magic != bcsv::FOOTER_BID2_MAGIC) return {};
    try {
        const auto section = bcsv::readSection(is, bcsv::SectionId::METADATA, bcsv::MAX_METADATA_BYTES,
                                               file_size - offset - sizeof(magic));
        bcsv::Metadata::decode(bcsv::decodeSection(section, bcsv::SectionId::METADATA));
        return section;
    } catch (const std::runtime_error&) {
        return {};
    }
}

/// Why the header must be damaged although it can be read, or empty: a footer with a right
/// checksum contradicts it. Then the rows would be looked for in the wrong place.
static std::string headerContradiction(const std::string& path, const bcsv::FileHeader& header) {
    std::ifstream is(path, std::ios::binary);
    bcsv::FileFooter footer;
    if (!footer.read(is)) return {};
    if (header.hasFlag(bcsv::FileFlags::STREAM_MODE)) {
        return "it says that this is a stream file, but the file ends with a valid footer";
    }
    if (footer.packetIndex().empty() || footer.packetIndex().front().byte_offset == header.headerSize()) return {};
    const uint64_t first = footer.packetIndex().front().byte_offset;
    bcsv::PacketHeader packet;
    is.clear();
    is.seekg(static_cast<std::streamoff>(first));
    if (!packet.read(is) || packet.first_row_index != 0) return {};
    return "it ends at offset " + std::to_string(header.headerSize()) + ", but the first packet is at "
         + std::to_string(first);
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
    bool header_damaged = false;              // and ignored; the output gets a new one
    try {
        // Applies the version gate of the reader (VERSIONING.md Rules A/B): repair
        // must refuse future/other-major formats instead of misparsing them.
        file_header.readFromBinary(is, layout);
    } catch (const bcsv::detail::IncompatibleVersionError& ex) {
        result.error = ex.what();
        return result;
    } catch (const std::exception& ex) {
        result.error = std::string("Invalid BCSV header: ") + ex.what();
        if (!cfg.ignore_header_checksum) return result;
        try {
            is.clear();
            is.seekg(0);
            file_header.readFromBinary(is, layout, /*ignoreDamage=*/true);
        } catch (const std::exception&) {
            return result;
        }
        header_damaged = true;
        result.had_damage = true;
        result.warnings.push_back("THE FILE HEADER IS DAMAGED AND WAS WRITTEN ANEW. " + result.error
                                  + ". Compare the columns and values with what you expect");
        if (file_header.hasFlag(bcsv::FileFlags::HEADER_METADATA) && file_header.metadata().empty()) {
            result.warnings.push_back("The metadata in the header is damaged: it is lost");
        }
        result.error.clear();
    }
    if (const std::string problem = headerContradiction(cfg.input_file, file_header); !problem.empty()) {
        result.error = "The file header is damaged: " + problem + ". The file was not modified.";
        return result;
    }

    // Detect codec type from header flags
    const bool isStreamMode = file_header.hasFlag(bcsv::FileFlags::STREAM_MODE);
    const bool isCompressed = file_header.getCompressionLevel() > 0;
    const size_t header_size = file_header.headerSize();

    result.is_stream_mode = isStreamMode;

    // Check if existing footer is already valid (packet-mode only)
    bcsv::FileFooter existing_footer;
    if (!isStreamMode) {
        std::ifstream check_stream(cfg.input_file, std::ios::binary);
        if (check_stream && existing_footer.read(check_stream, header_size)) {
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
    //   ends_early            — an interrupted recording: nothing follows the cut packet
    //
    uint64_t cut_offset = header_size;
    bool need_partial_write = false;
    uint64_t partial_data_start = 0;
    uint64_t partial_cut = 0;
    bcsv::FileFooter new_footer;
    bool ends_early = false;

    // Zero bytes at the end are no data, unless they are repeats of a zero-order-hold file whose header
    // has lost the flag: a header checksum, another row codec or the first row rules that out.
    const bool header_has_checksum = file_header.getMagic() == bcsv::BCSV_MAGIC_1_6;
    auto contentEnd = [&](uint64_t from) {
        return header_has_checksum || file_header.hasFlag(bcsv::FileFlags::DELTA_ENCODING)
                || firstRowIsFlat(cfg.input_file, file_header, layout)
            ? endOfContent(cfg.input_file, from) : result.file_size_original;
    };
    // So many zero bytes at the end were not written by a writer: the last bytes of a file are a checksum.
    auto isZeroFilled = [&](uint64_t content_end) {
        return result.file_size_original - content_end >= sizeof(uint64_t);
    };

    const ZeroRecords zero{file_header.hasFlag(bcsv::FileFlags::ZERO_ORDER_HOLD),
                           bcsv::detail::dataColumnCount(layout) == 0};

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
            // A cut row never was complete. But a damaged length can make any row look
            // cut, and a damaged header leaves no row at all.
            const uint64_t content_end = contentEnd(cut_offset);
            const bool nothing_lost = content_end == cut_offset
                || (walk.rows > 0 && (walk.stop == RowWalk::Stop::CUT || isZeroFilled(content_end))
                    && !rowFollows(cfg.input_file, cut_offset, content_end, walk.largest_record));
            if (!nothing_lost) result.rows_discarded.reset();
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
    new_footer = bcsv::FileFooter(scan.index, 0, existing_footer.metadataSection());
    cut_offset = scan.end;

    const uint64_t content_end = contentEnd(cut_offset);
    bool only_a_cut_row_is_left = false;
    if (scan.has_tail) {
        const size_t tail_idx = scan.index.size();
        const bcsv::PacketScan& tail = scan.tail;
        result.had_damage = true;
        RowWalk salvage;
        if (tail.truncated && tail.rows > 0) {
            salvage = walkCutPacket(cfg.input_file, scan.tail_offset + sizeof(bcsv::PacketHeader),
                                    tail.end, content_end, zero);
        }
        if (salvage.rows > 0) {
            // Row-framed packet cut by the end of the file: keep its complete
            // rows and close it with a terminator and a checksum over them.
            // (A batch packet is one compressed block — nothing of it is recoverable.
            //  A packet whose checksum fails is damaged, not cut: discarded.)
            need_partial_write = true;
            partial_data_start = scan.tail_offset + sizeof(bcsv::PacketHeader);
            partial_cut = salvage.end;
            new_footer.addPacketEntry(scan.tail_offset, scan.rows);
            total_rows += salvage.rows;
            // A damaged length can make any row look cut, with whole rows behind it: only
            // a remainder of the size of a row is taken for a row that never was complete.
            only_a_cut_row_is_left = salvage.stop == RowWalk::Stop::CUT
                && content_end <= salvage.end + 2 * salvage.largest_record;
            result.rows_recovered_partial = salvage.rows;
            result.warnings.push_back(
                "Packet " + std::to_string(tail_idx) + " ("
                + (salvage.stop == RowWalk::Stop::DAMAGED ? "zero bytes where a row should start" : tail.error)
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
        // whether rows are lost: none are if that is the start of a footer, no more
        // than a packet header, or one cut row.
        bool nothing_lost = only_a_cut_row_is_left || content_end <= effective_cut + sizeof(bcsv::PacketHeader);
        std::ifstream rest(cfg.input_file, std::ios::binary);
        uint32_t magic = 0;
        if (!scan.has_tail) {
            rest.seekg(static_cast<std::streamoff>(effective_cut));
            rest.read(reinterpret_cast<char*>(&magic), sizeof(magic));
            nothing_lost = nothing_lost || bcsv::detail::isFooterMagic(magic);
        }
        if (!nothing_lost) result.rows_discarded.reset();

        // The damaged footer is behind the packets, or where its trailer says if that survived.
        const uint64_t size = result.file_size_original;
        auto metadata = metadataOfDamagedFooter(cfg.input_file, effective_cut, size);
        bcsv::FileFooter::ConstSection trailer;
        trailer.start_magic = 0;
        rest.clear();
        rest.seekg(-static_cast<std::streamoff>(sizeof(trailer)), std::ios::end);
        rest.read(reinterpret_cast<char*>(&trailer), sizeof(trailer));
        if (metadata.empty() && trailer.start_magic == bcsv::FOOTER_EIDX_MAGIC && trailer.start_offset <= size) {
            metadata = metadataOfDamagedFooter(cfg.input_file, size - trailer.start_offset, size);
        }
        new_footer = bcsv::FileFooter(new_footer.packetIndex(), total_rows, metadata);

        // Nobody can tell how many rows a cut batch packet held, but a file that just ends there is a
        // normal case. It is damage if the file goes on, or if nothing shows that the header is right.
        ends_early = total_rows > 0
            && ((scan.has_tail && scan.tail.truncated) || isZeroFilled(content_end))
            && (!scan.index.empty() || header_has_checksum)
            && trailer.start_magic != bcsv::FOOTER_EIDX_MAGIC
            && (scan.has_tail ? !bcsv::detail::packetOrFooterFollows(rest, scan.tail_offset + 1, total_rows, header_size)
                              : bcsv::detail::packetsEndAt(rest, effective_cut, header_size))
            && !(scan.has_tail && isWholeBatchPacket(cfg.input_file, file_header, scan.tail_offset));
        if (metadata.empty() && magic == bcsv::FOOTER_BID2_MAGIC) {
            result.warnings.push_back("The footer is damaged: its metadata is lost");
        } else if (metadata.empty() && scan.has_tail && !scan.tail.truncated) {
            result.warnings.push_back("No footer was found behind the damage: if the file had metadata there, it is lost");
        }
    }
    if (file_header.hasFlag(bcsv::FileFlags::NO_FILE_INDEX)) {
        new_footer.setIndex({}, total_rows);  // as its writer does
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
    std::string new_header;                   // replaces the first `header_size` bytes, if not empty
    if (header_damaged) {
        std::ostringstream header(std::ios::binary);
        file_header.writeToBinary(header, layout);
        new_header = header.str();
        bcsv::PacketIndex index = new_footer.packetIndex();
        for (auto& packet : index) packet.byte_offset += new_header.size() - header_size;
        new_footer.setIndex(std::move(index), new_footer.rowCount());
    }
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

        const uint64_t copy_from = new_header.empty() ? 0 : header_size;
        dst.write(new_header.data(), static_cast<std::streamsize>(new_header.size()));
        src.seekg(static_cast<std::streamoff>(copy_from));
        result.error = copyFileRange(src, dst, trunc_point - copy_from);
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
        std::string at_risk;
        if (!result.rows_discarded) {
            if (!ends_early) at_risk = "data that cannot be read, with an unknown number of rows";
        } else if (*result.rows_discarded > 0) {
            at_risk = (result.rows_recovered == 0 ? "all " : "") + std::to_string(*result.rows_discarded) + " rows of the file";
        }
        if (!at_risk.empty() && !cfg.backup) {
            result.error = "Repairing in place would destroy " + at_risk + ". Use -o FILE to write a repaired copy, "
                           "or add --backup to keep the original. The file was not modified.";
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
    app.add_flag("--deep", cfg.deep, "Also decompress and checksum every batch packet, not only the last (slower)");
    app.add_flag("--ignore-header-checksum", cfg.ignore_header_checksum,
                 "With -o or --dry-run: save the rows of a file whose header is damaged. Names, types and so all values can be wrong");
    app.add_flag("--dry-run", cfg.dry_run, "Analyze only - report what the repair would write, modify nothing");
    app.add_flag("--json", cfg.json, "Machine-readable JSON output to stdout");
    app.add_flag("-v,--verbose", cfg.verbose, "Print progress (packets scanned, rows counted)");

    app.footer(
        "Output (one required unless --dry-run): -o FILE (copy) or --in-place.\n"
        "--in-place repairs a file that just ends early. Without --backup it refuses to drop\n"
        "rows that may still be there: behind damage, all of the file, or rows that its\n"
        "footer counts.\n\n"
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
        if (cfg.ignore_header_checksum && cfg.in_place)
            throw std::runtime_error("--ignore-header-checksum writes a new file: use -o FILE.");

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
