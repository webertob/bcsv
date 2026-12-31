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
 * @file file_codec_packet001.h
 * @brief FileCodecPacket001 — packet-raw file codec.
 *
 * Packet-structured file codec without compression.
 * Writes rows with BLE length prefix inside packets that carry a checksum
 * (xxHash64) and terminator.  Provides crash recovery (read up to last
 * fully written packet) and random access (via PacketIndex / FileFooter).
 *
 * Wire format per packet:
 *   PacketHeader (16 bytes)
 *   BLE(row_len) | row_bytes      ← repeated
 *   BLE(PCKT_TERMINATOR)
 *   uint64_t payload_checksum     ← xxHash64 of (VLE lengths + row payloads)
 *
 * Intended for embedded platforms that need packet framing (crash recovery,
 * random access) but cannot afford LZ4 compression CPU cost.
 */

#include "file_codec_concept.h"
#include "file_end.h"
#include "../byte_buffer.h"
#include "../checksum.hpp"
#include "../definitions.h"
#include "../file_header.h"
#include "../file_footer.h"
#include "../packet_header.h"
#include "../vle.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ostream>
#include <istream>
#include <span>
#include <stdexcept>
#include <string>

namespace bcsv {

class FileCodecPacket001 {
public:
    FileCodecPacket001() = default;

    // ── Setup ────────────────────────────────────────────────────────────

    void setupWrite(std::ostream& /*os*/, const FileHeader& header) {
        packet_size_limit_ = header.getPacketSize();
        build_index_ = !header.hasFlag(FileFlags::NO_FILE_INDEX);
        packet_index_.clear();
        max_row_length_ = MAX_ROW_LENGTH;
    }

    void setupRead(std::istream& is, const FileHeader& header) {
        packet_size_limit_ = header.getPacketSize();
        single_packet_ = false;
        max_row_length_ = MAX_ROW_LENGTH;
        first_packet_pos_ = is.tellg();
        // Open first packet for reading (absorbed from former openFirstPacketForRead).
        // May be false if the file is empty (footer immediately after file header).
        packet_open_ = openPacketRead(is);
    }

    /// Override the per-row wire-length cap.  Raw packet files store raw rows
    /// (MAX_ROW_LENGTH); per-row-LZ4 wrappers store compressed blocks, which
    /// may be slightly larger (MAX_COMPRESSED_ROW_LENGTH).
    void setMaxRowLength(size_t maxRowLength) noexcept {
        max_row_length_ = maxRowLength;
    }

    // ── Write lifecycle ─────────────────────────────────────────────────

    /// Called before each writeRow().  Handles close-if-full → open-if-needed.
    /// Returns true if a packet boundary was crossed (caller resets RowCodec).
    bool beginWrite(std::ostream& os, uint64_t rowCnt) {
        // Close current packet if full
        if (packet_open_ && packet_size_ >= packet_size_limit_) {
            closePacket(os);
        }

        // Open new packet if needed
        if (!packet_open_) {
            openPacket(os, rowCnt);
            // Signal boundary crossing except for the very first packet
            return rowCnt > 0;
        }

        return false;
    }

    void writeRow(std::ostream& os, std::span<const std::byte> rowData) {
        if (rowData.empty()) {
            // ZoH repeat: length = 0
            writeRowLengthChecksummed(os, 0);
            return;
        }

        writeRowLengthChecksummed(os, rowData.size());
        os.write(reinterpret_cast<const char*>(rowData.data()),
                 static_cast<std::streamsize>(rowData.size()));
        packet_hash_.update(rowData);
        packet_size_ += rowData.size();
    }

    /// Finalize: close last packet and write the file footer.
    void finalize(std::ostream& os, uint64_t totalRows, const ByteBuffer& footerSection = {}) {
        if (packet_open_) {
            closePacket(os);
        }
        FileFooter footer(packet_index_, totalRows, footerSection);
        if (!footer.write(os)) {
            throw std::runtime_error("FileCodecPacket001: footer write failed");
        }
    }

    /// Flush: close the current packet (terminator + checksum), flush the
    /// stream, then open a new packet so subsequent writes continue.
    /// Returns true if a packet boundary was crossed (caller resets RowCodec).
    bool flushPacket(std::ostream& os, uint64_t rowCnt) {
        if (!packet_open_) {
            os.flush();
            return false;
        }
        closePacket(os);
        os.flush();
        openPacket(os, rowCnt);
        return true;  // boundary crossed — caller must reset RowCodec
    }

    ByteBuffer& writeBuffer() { return write_buffer_; }

    // ── Read lifecycle ──────────────────────────────────────────────────

    std::span<const std::byte> readRow(std::istream& is) {
        packet_boundary_crossed_ = false;

        if (!packet_open_) {
            return EOF_SENTINEL;
        }

        // Read row length (VLE with checksum update)
        uint64_t rowLen = 0;
        try {
            vleDecode<uint64_t, true>(is, rowLen, &packet_hash_);
        } catch (const std::exception& ex) {
            if (endsHere(is)) {
                return EOF_SENTINEL;
            }
            throw std::runtime_error(
                std::string("FileCodecPacket001::readRow: VLE decode failed: ") + ex.what());
        }

        // Handle packet terminator → try to open next packet
        while (rowLen == PCKT_TERMINATOR) {
            if (!closePacketRead(is)) {
                return EOF_SENTINEL;
            }
            if (single_packet_) {          // direct access: this packet only
                packet_open_ = false;
                return EOF_SENTINEL;
            }
            packet_open_ = openPacketRead(is);
            if (!packet_open_) {
                return EOF_SENTINEL;
            }
            packet_boundary_crossed_ = true;
            try {
                vleDecode<uint64_t, true>(is, rowLen, &packet_hash_);
            } catch (const std::exception& ex) {
                if (endsHere(is)) {
                    return EOF_SENTINEL;
                }
                throw std::runtime_error(
                    std::string("FileCodecPacket001::readRow: VLE decode failed: ") + ex.what());
            }
        }

        if (rowLen == 0) {
            // ZoH repeat — Reader validates the ZERO_ORDER_HOLD flag.
            return ZOH_REPEAT_SENTINEL;
        }

        if (rowLen > max_row_length_) [[unlikely]] {
            throw std::runtime_error(
                "FileCodecPacket001::readRow: row length exceeds maximum ("
                + std::to_string(rowLen) + " > " + std::to_string(max_row_length_) + ")");
        }

        read_buffer_.resize(static_cast<size_t>(rowLen));
        is.read(reinterpret_cast<char*>(read_buffer_.data()),
                static_cast<std::streamsize>(rowLen));
        if (!is || is.gcount() != static_cast<std::streamsize>(rowLen)) {
            if (endsHere(is)) {
                return EOF_SENTINEL;
            }
            throw std::runtime_error("FileCodecPacket001::readRow: failed to read row data");
        }
        packet_hash_.update(read_buffer_);

        return std::span<const std::byte>(read_buffer_.data(), static_cast<size_t>(rowLen));
    }

    // ── Boundary / state signals ────────────────────────────────────────

    /// True if the last readRow() call crossed a packet boundary.
    /// Reader uses this to reset RowCodec state at packet transitions.
    bool packetBoundaryCrossed() const noexcept {
        return packet_boundary_crossed_;
    }

    /// First row of the current packet, by its header (0 if there is none).
    uint64_t packetFirstRow() const noexcept { return packet_first_row_; }

    void reset() noexcept {
        packet_hash_.reset();
        packet_size_ = 0;
    }

    /// Consume the current packet's terminator + checksum and validate.
    /// Used by direct access after reading a known number of rows: unlike a
    /// readRow() that crosses the boundary, this STOPS after the checksum —
    /// it never touches the next packet, so corruption there cannot poison
    /// reads of this (valid) packet.  Throws on checksum mismatch or a
    /// malformed packet tail.
    void finishPacketRead(std::istream& is) {
        if (!packet_open_) {
            return;
        }
        uint64_t rowLen = 0;
        vleDecode<uint64_t, true>(is, rowLen, &packet_hash_);
        if (rowLen != PCKT_TERMINATOR) {
            throw std::runtime_error(
                "FileCodecPacket001::finishPacketRead: expected packet terminator");
        }
        if (!closePacketRead(is)) {
            throw std::runtime_error("FileCodecPacket001: Failed to read packet checksum");
        }
        packet_open_ = false;
    }

    /// Seek to a specific packet by absolute file offset and prepare for reading.
    /// Resets all per-packet state and opens the packet at the given offset.
    /// Direct access reads that one packet: its terminator ends the reading
    /// (EOF_SENTINEL) instead of opening the next packet, so a packet holding
    /// fewer rows than the file index says shows as EOF, never as rows of
    /// the next packet. Returns true if the packet was successfully opened.
    bool seekToPacket(std::istream& is, std::streamoff offset) {
        // Force-close any currently open packet (skip remaining checksum validation)
        packet_open_ = false;
        single_packet_ = true;
        packet_boundary_crossed_ = true;
        packet_hash_.reset();
        packet_size_ = 0;

        // Seek to the packet's absolute file offset
        is.clear();  // Clear any EOF/error flags
        is.seekg(offset, std::ios::beg);
        if (!is.good()) {
            return false;
        }

        // Open the packet (reads + validates PacketHeader)
        packet_open_ = openPacketRead(is);
        return packet_open_;
    }

    /// Walk one packet of this framing (shared with FileCodecPacketLZ4001,
    /// which compresses each row inside it) without decoding rows: count the
    /// rows, verify the payload checksum, find where the packet ends. `is` is
    /// positioned at `payloadStart`, just after the PacketHeader. Never throws
    /// on damaged data: a truncated or corrupt packet is reported, with the
    /// complete rows before the damage (what the sequential reader delivers
    /// from it before it fails).
    static PacketScan scanPacket(std::istream& is, uint64_t payloadStart,
                                 size_t maxRowLength = MAX_ROW_LENGTH) {
        PacketScan          scan;
        Checksum::Streaming hash;
        ByteBuffer          row;
        uint64_t            pos = payloadStart;
        scan.end = pos;
        const auto cut = [&](const char* error) {
            scan.only_size_wrong = wholeDespiteALength(is, payloadStart);
            scan.truncated = !scan.only_size_wrong;
            scan.error = scan.truncated ? error : "row length or packet terminator damaged";
            return scan;
        };
        while (true) {
            uint64_t rowLen = 0;
            try {
                pos += vleDecode<uint64_t, true>(is, rowLen, &hash);
            } catch (const std::exception&) {
                return cut("packet truncated (row length)");
            }
            if (rowLen == PCKT_TERMINATOR) {
                uint64_t expected = 0;
                is.read(reinterpret_cast<char*>(&expected), sizeof(expected));
                if (is.gcount() != static_cast<std::streamsize>(sizeof(expected))) {
                    return cut("packet truncated (checksum)");
                }
                if (hash.finalize() != expected) {
                    scan.error = "packet checksum mismatch";
                    return scan;
                }
                scan.complete = true;
                scan.counted  = true;
                scan.end      = pos + sizeof(expected);
                return scan;
            }
            if (rowLen > maxRowLength) {
                scan.error = "row length exceeds maximum";
                return scan;
            }
            if (rowLen > 0) {
                row.resize(static_cast<size_t>(rowLen));
                is.read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(rowLen));
                if (is.gcount() != static_cast<std::streamsize>(rowLen)) {
                    return cut("packet truncated (row data)");
                }
                hash.update(row);
                pos += rowLen;
            }
            ++scan.rows;
            scan.end = pos;
        }
    }

protected:
    // ── Internal packet lifecycle ───────────────────────────────────────

    void openPacket(std::ostream& os, uint64_t firstRowIndex) {
        assert(!packet_open_);

        if (build_index_) {
            const std::streampos pos = os.tellp();
            if (pos == std::streampos(-1) || !os.good()) {
                throw std::runtime_error(
                    "FileCodecPacket001: failed to determine packet offset");
            }
            const auto offset = static_cast<std::streamoff>(pos);
            if (offset < 0) {
                throw std::runtime_error(
                    "FileCodecPacket001: negative packet offset");
            }
            packet_index_.emplace_back(static_cast<uint64_t>(offset), firstRowIndex);
        }

        PacketHeader::write(os, firstRowIndex);

        packet_size_ = 0;
        packet_hash_.reset();
        packet_open_ = true;
    }

    void closePacket(std::ostream& os) {
        if (!packet_open_) return;

        // Write packet terminator
        writeRowLengthChecksummed(os, PCKT_TERMINATOR);

        // Write payload checksum
        uint64_t hash = packet_hash_.finalize();
        os.write(reinterpret_cast<const char*>(&hash), sizeof(hash));

        packet_open_ = false;
    }

    // ── Helpers ─────────────────────────────────────────────────────────

    /// Write VLE-encoded length to stream, updating checksum and packet size.
    void writeRowLengthChecksummed(std::ostream& os, size_t length) {
        uint64_t tempBuf;
        size_t numBytes = vleEncode<uint64_t, true>(length, &tempBuf, sizeof(tempBuf));
        os.write(reinterpret_cast<const char*>(&tempBuf),
                 static_cast<std::streamsize>(numBytes));
        packet_hash_.update(reinterpret_cast<const char*>(&tempBuf), numBytes);
        packet_size_ += numBytes;
    }

    /// Open next packet for sequential reading.
    bool openPacketRead(std::istream& is) {
        packet_pos_ = is.tellg();

        PacketHeader header;
        bool success = header.read(is);

        packet_hash_.reset();

        if (!success) {
            // Footer or end of the file - or damage, which is no end.
            const bool end = !is.bad() && detail::packetsEndAt(is, static_cast<uint64_t>(std::streamoff(packet_pos_)),
                                                                     static_cast<uint64_t>(std::streamoff(first_packet_pos_)));
            is.clear();
            is.seekg(packet_pos_);
            if (!end) {
                throw std::runtime_error(detail::isFooterMagic(header.magic)
                    ? "FileCodecPacket001: the file footer is damaged"
                    : "FileCodecPacket001: Failed to read packet header");
            }
            return false;
        }
        packet_first_row_ = header.first_row_index;
        return true;
    }

    /// Whether a packet that seems to be cut is all there, and only its terminator is damaged: then it has
    /// the right checksum. A damaged row length cannot be told from a cut: rows can hold any bytes.
    static bool wholeDespiteALength(std::istream& is, uint64_t payloadStart) {
        return detail::wholeDespiteItsSize(is, payloadStart, UINT32_MAX, [](std::span<const std::byte> data) {
            uint64_t terminator = 0;
            const size_t size = vleEncode<uint64_t, true>(PCKT_TERMINATOR, &terminator, sizeof(terminator));
            if (data.size() < size + sizeof(uint64_t)) return false;
            const size_t rows = data.size() - size - sizeof(uint64_t);
            Checksum::Streaming hash;
            hash.update(data.first(rows));
            hash.update(&terminator, size);
            return hash.finalize() == unalignedRead<uint64_t>(data.data() + rows + size);
        });
    }

    /// After a failed read inside the packet: true if the file simply ends here
    /// (interrupted), false if data is damaged. Nothing more can be read either way.
    BCSV_NOINLINE bool endsHere(std::istream& is) {
        const uint64_t packet = static_cast<uint64_t>(std::streamoff(packet_pos_));
        const bool end = detail::fileEndsInPacket(is, packet,
                                                  packet_first_row_,
                                                  static_cast<uint64_t>(std::streamoff(first_packet_pos_)))
                         && !wholeDespiteALength(is, packet + sizeof(PacketHeader));
        is.setstate(std::ios::eofbit);
        if (end) packet_open_ = false;
        return end;
    }

    /// Close current packet on read side: validate payload checksum. Returns false
    /// if the file ends inside the checksum.
    /// Note: sequential streaming deliberately delivers rows before this
    /// end-of-packet checksum can be verified (buffering every packet would
    /// break constant-memory/streaming semantics); direct access instead
    /// validates it via finishPacketRead() before serving a cached row.
    bool closePacketRead(std::istream& is) {
        uint64_t expectedHash = 0;
        is.read(reinterpret_cast<char*>(&expectedHash), sizeof(expectedHash));
        if (!is || is.gcount() != sizeof(expectedHash)) {
            if (endsHere(is)) return false;
            throw std::runtime_error("FileCodecPacket001: Failed to read packet checksum");
        }

        uint64_t calculatedHash = packet_hash_.finalize();
        if (calculatedHash != expectedHash) {
            throw std::runtime_error("FileCodecPacket001: Packet checksum mismatch");
        }
        return true;
    }

    // ── State ───────────────────────────────────────────────────────────
    ByteBuffer              write_buffer_;      // Owned write buffer for RowCodec serialization
    ByteBuffer              read_buffer_;       // Owned read buffer for row data
    Checksum::Streaming     packet_hash_;
    bool                    packet_open_{false};
    bool                    packet_boundary_crossed_{false};
    bool                    single_packet_{false};   // set by seekToPacket(): stop at this packet's end
    size_t                  packet_size_{0};
    size_t                  packet_size_limit_{MIN_PACKET_SIZE};
    size_t                  max_row_length_{MAX_ROW_LENGTH};
    bool                    build_index_{true};
    PacketIndex             packet_index_;
    std::streampos          packet_pos_{0};
    std::streampos          first_packet_pos_{0};
    uint64_t                packet_first_row_{0};
};

static_assert(FileCodecConcept<FileCodecPacket001>,
              "FileCodecPacket001 must satisfy FileCodecConcept");

} // namespace bcsv
