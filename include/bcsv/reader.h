/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <istream>
#include <memory>
#include <streambuf>
#include <stdexcept>
#include <string>
#include <vector>
#include "layout.h"
#include "row.h"
#include "codec_row/row_codec_dispatch.h"
#include "file_header.h"
#include "metadata.h"
#include "codec_file/file_codec_dispatch.h"
#include "file_footer.h"

namespace bcsv {

    /**
     * @brief Class for reading BCSV binary files
     */
    template<LayoutConcept LayoutType>
    class Reader {
    public:
        using RowType           = typename LayoutType::RowType;

    protected:
        using FilePath          = std::filesystem::path;
        using RowCodeDisptch    = RowCodecDispatch<LayoutType>;

        std::string             err_msg_;                // last error message description

        FileHeader              file_header_;            // file header for accessing flags and metadata
        FileFooter              file_footer_;            // empty if there is no valid one; the packet index only in ReaderDirectAccess
        bool                    has_footer_ = false;     // a valid footer was found in the file
        FilePath                file_path_;              // points to the input file
        std::unique_ptr<std::streambuf> buffer_;        // the file or pipe; none if nothing is open
        std::istream            stream_{nullptr};       // reads buffer_
        bool                    is_pipe_ = false;       // cannot seek: the footer is read after the last row

        // File-level codec (framing, decompression, checksums, packet lifecycle)
        FileCodecDispatch       file_codec_;             // Runtime-selected file codec

        // Global row tracking
        RowCodeDisptch          row_codec_;      // Runtime codec dispatch
        size_t                  row_pos_;                // postion of current row in file (0-based row counter)
        RowType                 row_;                   // current row, decoded data
        bool                    position_moved_ = false; // ReaderDirectAccess::read() took the stream elsewhere: readNext() cannot go on
        bool                    row_failed_ = false;     // the last row could not be read: what follows it in the packet cannot be decoded
        uint64_t                missing_rows_ = 0;       // rows of the file before this one that failed, so row_pos_ does not count them

        
    public:
                                Reader();
                                ~Reader();

        void                    close();
        uint8_t                 compressionLevel() const    { return file_header_.getCompressionLevel(); }
        FileFlags               fileFlags() const               { return file_header_.getFlags(); }
        const FileHeader&       fileHeader() const              { return file_header_; }
        const FilePath&         filePath() const            { return file_path_; }
        /// Whether the file ends with a valid footer. Interrupted files (the writer never reached close())
        /// and stream files have none, and are read like any other: rows can be missing at their end. A damaged footer counts as none.
        /// Of a pipe this, and footerMetadata(), are known only when readNext() has returned false.
        bool                    hasFooter() const           { return has_footer_; }
        /// The metadata in the header and in the footer, with the reserved keys ("bcsv.") for
        /// column attributes and provenance. Empty when no file is open.
        const Metadata&         headerMetadata() const      { return file_header_.metadata(); }
        const Metadata&         footerMetadata() const      { return file_footer_.metadata(); }
        /// The user's pairs of both, without the reserved keys.
        Metadata                metadata() const            { return Metadata::userPairs(headerMetadata(), footerMetadata()); }
        const LayoutType&       layout() const              { return row_.layout(); }
        const std::string&      getErrorMsg() const         { return err_msg_; }
        
        bool                    isOpen() const              { return buffer_ != nullptr; }
        /// An interrupted file (no footer, and the last packet or row may be cut) opens and is
        /// read like any other. hasFooter() tells the difference.
        bool                    open(const FilePath& filepath);
        /// Read from a pipe, a socket or any other stream, from its current position to its end. It need not be
        /// able to seek. About one packet of it is held in memory. `source` must live until close(), and only the
        /// Reader may use it until then: a codec that reads ahead does so on another thread.
        bool                    open(std::istream& source);
        /// False at the end of the file (no error message), also if the file is
        /// interrupted: behind its last complete row. False with an error
        /// message right after a failed row, or after ReaderDirectAccess::read();
        /// false when not open. Throws on damaged data, and then for every row
        /// until the next packet starts. A packet, row or footer that is all there
        /// but wrong is damage; a file that simply ends, or ends in zero bytes, is not.
        bool                    readNext();
        const RowType&          row() const                 { return row_; }
        size_t                  rowPos() const              { return row_pos_; } // sequential: rows consumed (1 after first row); direct: 0-based index of last read()

        /// Column-projected decode for the delta row codec (ADR-0018, 1.6.1):
        /// decode only the columns flagged true in `wanted` (layout order) on
        /// subsequent readNext() calls; the others keep stale values in row().
        /// Call after open() and before the first readNext(); the mask is fixed
        /// for the stream, and an empty mask decodes every column. Other row
        /// codecs (flat, zoh, delta_sparse) ignore it and decode every column;
        /// ReaderDirectAccess::read() decodes every column as well. Throws
        /// std::logic_error if the file is not open or reading has started, and
        /// std::invalid_argument if the mask size differs from the column count.
        void                    setDecodeMask(const std::vector<bool>& wanted);
        
    protected:
        bool                    openFile(const FilePath& filepath);   // open() that keeps the packet index
        template<typename Connect>
        bool                    openBuffer(Connect&& connect);        // the steps that files and pipes share
        void                    release();                            // back to the state without a file
        bool                    readFileHeader();
        // Out of line: rare, and not in the way of the row-by-row path.
        BCSV_NOINLINE void      endOfData();
        BCSV_NOINLINE void      setEndMessage();
        BCSV_NOINLINE void      startPacket();
        BCSV_NOINLINE void      resumeAfterFailedRow();
        BCSV_NOINLINE bool      endsInZeros();
    };

    /**
     * @brief Class for direct access reading of BCSV binary files
     *
     * Provides O(log P) random access to any row by index (P = number of packets).
     * Both compressed and uncompressed codecs cache the entire target
     * packet in memory.  Subsequent reads within the same packet are O(1)
     * vector-index lookups.  Cross-packet seeks load only the target packet.
     *
     * Optimized for piecewise-sequential access patterns (head, tail, slice).
     */
    template<LayoutConcept LayoutType>
    class ReaderDirectAccess : public Reader<LayoutType> {
    protected:
        using Base              = Reader<LayoutType>;
        using RowType           = typename LayoutType::RowType;
        using FilePath          = std::filesystem::path;
        using RowCodeDisptch    = RowCodecDispatch<LayoutType>;

        using Base::file_footer_;

        // ── Packet cache ────────────────────────────────────────────────
        // When a new packet is needed, the entire packet is read via the
        // file codec (which handles decompression transparently) into
        // cached_rows_.  Subsequent reads within the same packet are
        // O(1) vector-index lookups.

        size_t                          cached_packet_idx_{SIZE_MAX};  ///< Index into PacketIndex of cached packet (SIZE_MAX = none)
        size_t                          cached_first_row_{0};          ///< first_row of the cached packet
        size_t                          cached_row_count_{0};          ///< Number of rows in the cached packet
        std::vector<std::vector<std::byte>> cached_rows_;              ///< Raw row data per row

        // Packet at the end of an interrupted file, of which only the first rows
        // are complete: it has no checksum (SIZE_MAX = none)
        size_t                          cut_packet_idx_{SIZE_MAX};

        // Row codec for direct-access deserialization (separate from sequential)
        RowCodeDisptch                  da_row_codec_;

        // ── Watermark decode position ───────────────────────
        // For stateful codecs (ZoH/Delta), tracks the last row within the
        // cached packet that has been fed through the codec sequentially.
        // Forward reads continue from the watermark; backward reads reset.
        size_t                          cached_decode_pos_{SIZE_MAX};  ///< Last decoded row index within packet (SIZE_MAX = none)

        // Tracks the row_pos_ value set by the last successful read().
        // If Base::row_pos_ differs, readNext() was called in between
        // and the watermark is no longer valid (row_ was overwritten).
        size_t                          da_row_pos_{SIZE_MAX};

    public:
        void    close();
        /// Without a footer the file is interrupted (or stream mode, which has
        /// none): its rows are counted and indexed by walking the file once.
        /// Fails if the footer or the data is damaged; rebuildFooter = true then
        /// opens the file with the rows before the damage.
        bool    open(const FilePath& filepath, bool rebuildFooter = false);
        bool    read(size_t index);
        size_t  rowCount()const             { return file_footer_.rowCount(); }
        const FileFooter& fileFooter()const { return file_footer_; }

    protected:
        bool    buildFileFooter();
        bool    buildMissingIndex();
        bool    loadPacket(size_t packetIdx);
        bool    deserializeCachedRow(size_t rowInPacket, size_t index);
    };

    

} // namespace bcsv

    
