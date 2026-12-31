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
 * @file file_codec_stream001.h
 * @brief FileCodecStream001 — stream-raw file codec.
 *
 * Simplest file codec: writes BLE-prefixed uncompressed rows directly to
 * the output stream.  No packet structure, no footer, no crash recovery,
 * no random access.  Per-row XXH32 checksums provide data integrity.
 *
 * Intended for embedded hard-real-time recording where every CPU cycle
 * matters and crash recovery / random access are handled externally.
 *
 * Wire format:
 *   FileHeader
 *   BLE(row_len) | row_bytes | uint32_t(XXH32)    ← repeated for each row (row_len > 0)
 *   BLE(0)                                         ← ZoH repeat (no payload, no checksum)
 *   [EOF]
 *
 * Reader detects end-of-file via stream EOF or read failure.
 */

#include "file_codec_concept.h"
#include "file_end.h"
#include "../byte_buffer.h"
#include "../checksum.hpp"
#include "../definitions.h"

#include "../file_footer.h"
#include "../vle.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <istream>
#include <span>
#include <stdexcept>

namespace bcsv {

class FileCodecStream001 {
public:
    FileCodecStream001() = default;

    // ── Setup ────────────────────────────────────────────────────────────

    void setupWrite(std::ostream& /*os*/, const FileHeader& /*header*/) {
        // Nothing to initialise — stateless.
    }

    void setupRead(std::istream& /*is*/, const FileHeader& /*header*/) {
        // Nothing to initialise — no packets to open.
    }

    // ── Write lifecycle ─────────────────────────────────────────────────

    bool beginWrite(std::ostream& /*os*/, uint64_t /*rowCnt*/) {
        // Stream codecs have no packet boundaries.
        return false;
    }

    void writeRow(std::ostream& os, std::span<const std::byte> rowData) {
        if (rowData.empty()) {
            // ZoH repeat: length = 0, no checksum
            writeRowLength(os, 0);
            return;
        }

        writeRowLength(os, rowData.size());
        os.write(reinterpret_cast<const char*>(rowData.data()),
                 static_cast<std::streamsize>(rowData.size()));

        // Per-row XXH32 checksum
        uint32_t hash = Checksum::compute32(rowData.data(), rowData.size());
        os.write(reinterpret_cast<const char*>(&hash), sizeof(hash));
    }

    void finalize(std::ostream& /*os*/, uint64_t /*totalRows*/, const ByteBuffer& /*footerSection*/ = {}) {
        // Stream codecs have no footer.
    }

    /// Flush: stream codecs have no packets — just flush the OS buffer.
    /// Returns false (no packet boundary crossed).
    bool flushPacket(std::ostream& os, uint64_t /*rowCnt*/) {
        os.flush();
        return false;
    }

    ByteBuffer& writeBuffer() { return write_buffer_; }

    // ── Read lifecycle ──────────────────────────────────────────────────

    std::span<const std::byte> readRow(std::istream& is) {
        uint64_t rowLen = 0;
        size_t   lengthSize = 0;
        try {
            lengthSize = vleDecode<uint64_t, true>(is, rowLen, nullptr);
        } catch (const std::exception& ex) {
            // The end of the file, also inside a row → EOF.  Any other failure is
            // a real error and must not be silently swallowed as EOF.
            if (detail::fileEndsInRow(is, is.gcount() > 0 ? 1 : 0, MAX_ROW_LENGTH)) return endOfFile(is);
            throw std::runtime_error(
                std::string("FileCodecStream001::readRow: VLE decode failed: ") + ex.what());
        }

        if (rowLen == 0) {
            if (lengthSize != 1) [[unlikely]] {   // never written so: a damaged repeat and the next row
                throw std::runtime_error("FileCodecStream001::readRow: malformed row length");
            }
            // ZoH repeat — caller reuses previous row.
            return ZOH_REPEAT_SENTINEL;
        }

        if (rowLen > MAX_ROW_LENGTH) [[unlikely]] {
            throw std::runtime_error(
                "FileCodecStream001::readRow: row length exceeds MAX_ROW_LENGTH ("
                + std::to_string(rowLen) + " > " + std::to_string(MAX_ROW_LENGTH) + ")");
        }

        read_buffer_.resize(static_cast<size_t>(rowLen));
        is.read(reinterpret_cast<char*>(read_buffer_.data()),
                static_cast<std::streamsize>(rowLen));
        if (!is || is.gcount() != static_cast<std::streamsize>(rowLen)) {
            if (detail::fileEndsInRow(is, lengthSize, MAX_ROW_LENGTH)) return endOfFile(is);
            is.setstate(std::ios::eofbit);
            throw std::runtime_error("FileCodecStream001::readRow: failed to read row data");
        }

        // Read and verify per-row XXH32 checksum
        uint32_t expectedHash = 0;
        is.read(reinterpret_cast<char*>(&expectedHash), sizeof(expectedHash));
        if (!is || is.gcount() != static_cast<std::streamsize>(sizeof(expectedHash))) {
            if (detail::fileEndsInRow(is, lengthSize + rowLen, MAX_ROW_LENGTH)) return endOfFile(is);
            is.setstate(std::ios::eofbit);
            throw std::runtime_error("FileCodecStream001::readRow: failed to read row checksum");
        }
        uint32_t actualHash = Checksum::compute32(read_buffer_.data(), static_cast<size_t>(rowLen));
        if (actualHash != expectedHash) {
            throw std::runtime_error("FileCodecStream001::readRow: row checksum mismatch");
        }

        return std::span<const std::byte>(read_buffer_.data(), static_cast<size_t>(rowLen));
    }

    // ── Boundary / state signals ────────────────────────────────────────

    bool packetBoundaryCrossed() const noexcept { return false; }
    void reset() noexcept {}

    /// Write a VLE-encoded row length to the stream.
    /// Also used by FileCodecStreamLZ4001.
    static void writeRowLength(std::ostream& os, size_t length) {
        uint64_t tempBuf;
        size_t numBytes = vleEncode<uint64_t, true>(length, &tempBuf, sizeof(tempBuf));
        os.write(reinterpret_cast<const char*>(&tempBuf),
                 static_cast<std::streamsize>(numBytes));
    }

    /// The state in which Reader finds every further call at the end.
    static std::span<const std::byte> endOfFile(std::istream& is) {
        is.setstate(std::ios::eofbit);
        return EOF_SENTINEL;
    }

private:
    ByteBuffer write_buffer_;   // Owned write buffer for RowCodec serialization
    ByteBuffer read_buffer_;    // Owned read buffer for decompressed row data
};

static_assert(FileCodecConcept<FileCodecStream001>,
              "FileCodecStream001 must satisfy FileCodecConcept");

} // namespace bcsv
