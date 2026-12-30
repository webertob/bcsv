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
        std::ifstream           stream_;                // input file binary stream

        // File-level codec (framing, decompression, checksums, packet lifecycle)
        FileCodecDispatch       file_codec_;             // Runtime-selected file codec

        // Global row tracking
        RowCodeDisptch          row_codec_;      // Runtime codec dispatch (Item 11 Phase 7)
        size_t                  row_pos_;                // postion of current row in file (0-based row counter)
        RowType                 row_;                   // current row, decoded data
        bool                    position_moved_ = false; // ReaderDirectAccess::read() took the stream elsewhere: readNext() cannot go on
        bool                    row_failed_ = false;     // the last row could not be read: what follows it in the packet cannot be decoded

        
    public:
                                Reader();
                                ~Reader();

        void                    close();
        uint8_t                 compressionLevel() const    { return file_header_.getCompressionLevel(); }
        FileFlags               fileFlags() const               { return file_header_.getFlags(); }
        const FileHeader&       fileHeader() const              { return file_header_; }
        const FilePath&         filePath() const            { return file_path_; }
        /// Whether the file ends with a valid footer. Files whose writer crashed and stream files have
        /// none, which does not stop readNext(). A damaged footer counts as none.
        bool                    hasFooter() const           { return has_footer_; }
        /// The metadata in the header and in the footer, with the reserved keys ("bcsv.") for
        /// column attributes and provenance. Empty when no file is open.
        const Metadata&         headerMetadata() const      { return file_header_.metadata(); }
        const Metadata&         footerMetadata() const      { return file_footer_.metadata(); }
        /// The user's pairs of both, without the reserved keys.
        Metadata                metadata() const            { return Metadata::userPairs(headerMetadata(), footerMetadata()); }
        const LayoutType&       layout() const              { return row_.layout(); }
        const std::string&      getErrorMsg() const         { return err_msg_; }
        
        bool                    isOpen() const              { return stream_.is_open(); }
        bool                    open(const FilePath& filepath);
        /// False at the end of the file (no error message); false with an error
        /// message right after a failed row, or after ReaderDirectAccess::read();
        /// false when not open. Throws on damaged data, and then for every row
        /// until the next packet starts.
        bool                    readNext();
        const RowType&          row() const                 { return row_; }
        size_t                  rowPos() const              { return row_pos_; } // sequential: rows consumed (1 after first row); direct: 0-based index of last read()
        
    protected:
        bool                    openFile(const FilePath& filepath);   // open() that keeps the packet index
        void                    release();                            // back to the state without a file
        bool                    readFileHeader();
        // Out of line: rare, and not in the way of the row-by-row path.
        BCSV_NOINLINE void      setEndMessage();
        BCSV_NOINLINE void      resumeAfterFailedRow();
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

        // Row codec for direct-access deserialization (separate from sequential)
        RowCodeDisptch                  da_row_codec_;

        // ── Watermark decode position (LIB-1 fix) ───────────────────────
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
        bool    open(const FilePath& filepath, bool rebuildFooter = false);
        bool    read(size_t index);
        size_t  rowCount()const             { return file_footer_.rowCount(); }
        const FileFooter& fileFooter()const { return file_footer_; }

    protected:
        void    buildFileFooter();
        bool    buildMissingIndex();
        bool    loadPacket(size_t packetIdx);
        bool    deserializeCachedRow(size_t rowInPacket, size_t index);
    };

    

} // namespace bcsv

    
