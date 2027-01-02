#pragma once

/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <memory>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <streambuf>
#include <string>

#include "definitions.h"
#include "layout.h"
#include "row.h"
#include "codec_row/row_codec_flat001.h"
#include "codec_row/row_codec_zoh001.h"
#include "codec_row/row_codec_delta002.h"
#include "codec_row/row_codec_delta003.h"
#include "file_header.h"
#include "metadata.h"
#include "codec_file/file_codec_dispatch.h"

namespace bcsv {

    // ── Codec → FileFlags mapping ────────────────────────────────────────
    // Writer owns the contract between row-codec type and required file
    // header flags.  Codecs themselves are wire-format only and have no
    // knowledge of FileFlags — this keeps the layers cleanly separated.
    // Reader auto-detects the codec from the file header flags it reads.

    /// Default: no extra flags required (covers RowCodecFlat001 and any
    /// future codec that does not need a dedicated flag).
    template<typename CodecType>
    struct RowCodecFileFlags {
        static constexpr FileFlags value = FileFlags::NONE;
    };

    /// ZoH codec requires the ZERO_ORDER_HOLD flag in the file header.
    template<typename LayoutType>
    struct RowCodecFileFlags<RowCodecZoH001<LayoutType>> {
        static constexpr FileFlags value = FileFlags::ZERO_ORDER_HOLD;
    };

    /// Delta codec requires the DELTA_ENCODING flag in the file header.
    template<typename LayoutType>
    struct RowCodecFileFlags<RowCodecDelta002<LayoutType>> {
        static constexpr FileFlags value = FileFlags::DELTA_ENCODING;
    };

    /// Sparse delta codec requires the DELTA_SPARSE flag in the file header.
    template<typename LayoutType>
    struct RowCodecFileFlags<RowCodecDelta003<LayoutType>> {
        static constexpr FileFlags value = FileFlags::DELTA_SPARSE;
    };

    /**
     * @brief Class for writing BCSV binary files
     */
    template<
        LayoutConcept LayoutType,
        typename RowCodec = RowCodecDelta002<LayoutType>
    >
    class Writer {
    public:
        using RowType           = typename LayoutType::RowType;

    private:
        using FilePath          = std::filesystem::path;

        std::string             err_msg_;                    // last error message description
        FileHeader              file_header_;                // Also keeps the metadata set for the next open()
        std::optional<uint64_t> creation_time_;              // Set for the next open()
        Metadata                footer_metadata_;            // Set for the next close()
        void                    forgetSettings();            // Of the three above
        FilePath                file_path_;                  // Always present
        std::unique_ptr<std::streambuf> buffer_;             // The file or pipe; none if nothing is open
        std::ostream            stream_{nullptr};            // Writes to buffer_

        // File-level codec (framing, compression, checksums, packet lifecycle)
        FileCodecDispatch       file_codec_;                 // Runtime-selected file codec

        RowCodec                row_codec_;                  // Compile-time selected row codec
        uint64_t                row_cnt_ = 0;                // Total rows written across all packets
        RowType                 row_;
        template<typename Connect>
        bool                    openBuffer(size_t compressionLevel, size_t blockSizeKB, FileFlags flags, Connect&& connect);   // the steps that files and pipes share
        bool                    write_poisoned_ = false;     // Set while a row is being written, and left set if that failed: the row codec's reference state is unknown; cleared by flush() (packet boundary) or open()
        

    public:
        Writer() = delete;
        Writer(const LayoutType& layout);
        ~Writer();

        void                    close();
        void                    flush();
        /// Non-blocking flush (1.5.23): the same packet boundary as flush(), so
        /// the file is byte-for-byte the same, but with the batch codec (the
        /// default) the packet is compressed, written and flushed to the OS on
        /// the codec's background thread and this returns without waiting. It
        /// waits only while the previous packet is still in flight. A write
        /// failure is thrown by the next call that waits for that packet:
        /// flush(), flushAsync() with new rows, a packet boundary or close().
        /// Other file codecs have no I/O thread and flush() here.
        void                    flushAsync();
        uint8_t                 compressionLevel() const        { return file_header_.getCompressionLevel(); }

        /// The flags actually written to the file header, which are not
        /// necessarily the ones passed to open(): the row-codec bits are
        /// replaced from the compile-time codec so the header can never
        /// disagree with the codec that produced the rows, and SCHEMA_SECTION
        /// and HEADER_METADATA describe what the writer stored. Exposed so a caller can check
        /// what it actually got instead of assuming, which nothing but
        /// reopening the file allowed before 1.5.17. Meaningful only once the
        /// file is open.
        FileFlags               fileFlags() const               { return file_header_.getFlags(); }
        const std::string&      getErrorMsg() const             { return err_msg_; }
        const FilePath&         filePath() const                { return file_path_; }
        const LayoutType&       layout() const                  { return row_.layout(); }
        bool                    isOpen() const                  { return buffer_ != nullptr; }
        /// True after writeRow() failed on a row (longer than MAX_ROW_LENGTH, or an
        /// exception while it was serialized or passed on): the row codec's
        /// reference state may no longer match what a reader will reconstruct,
        /// so further writes throw until the file is closed — or, with
        /// packet-based file codecs, flush() starts a new packet, where both
        /// sides start anew. Stream files have no packets. See writeRow().
        bool                    isPoisoned() const              { return write_poisoned_; }

        /// Metadata for the header of the next file, replacing what was set before. It is written by
        /// open(), so it survives a crash; every file codec has it. A failed open() keeps it for the
        /// next attempt, close() forgets it, also when no file is open.
        /// Throws std::logic_error if the file is open, std::invalid_argument for an attribute of a
        /// column that the layout does not have, a key that the footer metadata has, or more than 32 MiB.
        /// Attributes belong to column numbers: if the layout changes before open(), they describe the
        /// columns that have these numbers then, and open() fails if there are none.
        void                    setMetadata(Metadata metadata);
        /// Metadata for the footer, replacing what was set before: at any time before close(), which
        /// writes it. It is lost if the writer crashes. Stream files have no footer: open() fails
        /// with STREAM_MODE if there is any, and this throws std::logic_error while one is open.
        /// Otherwise as setMetadata().
        void                    setFooterMetadata(Metadata metadata);
        /// Creation time for the header of the next file in seconds since 1970, 0 = unknown. Without
        /// it open() takes the current time. close() forgets it. Throws std::logic_error if the file is open.
        void                    setCreationTime(uint64_t epochSeconds);
        bool                    open(const FilePath& filepath, bool overwrite = false, size_t compressionLevel = DEFAULT_COMPRESSION_LEVEL, size_t blockSizeKB = DEFAULT_PACKET_SIZE_KB, FileFlags flags = detail::DEFAULT_WRITE_FLAGS);
        /// Write to a pipe, a socket or any other stream, from its current position on. It need not be able to seek.
        /// `sink` must live until close(), which flushes it, and only the Writer may use it until then: the batch
        /// codecs write on another thread.
        bool                    open(std::ostream& sink, size_t compressionLevel = DEFAULT_COMPRESSION_LEVEL, size_t blockSizeKB = DEFAULT_PACKET_SIZE_KB, FileFlags flags = detail::DEFAULT_WRITE_FLAGS);
        RowType&                row()                           { return row_; }
        const RowType&          row() const                     { return row_; }
        size_t                  rowCount() const                { return row_cnt_; }
        void                    write(const RowType& row);
        void                    writeRow();

    };

    template<LayoutConcept LayoutType>
    using WriterFlat = Writer<LayoutType, RowCodecFlat001<LayoutType>>;

    template<LayoutConcept LayoutType>
    using WriterZoH = Writer<LayoutType, RowCodecZoH001<LayoutType>>;

    template<LayoutConcept LayoutType>
    using WriterDelta = Writer<LayoutType, RowCodecDelta002<LayoutType>>;

    /// As WriterDelta, but columns that rarely change cost nothing. Programs before 1.6 cannot read the files.
    template<LayoutConcept LayoutType>
    using WriterDeltaSparse = Writer<LayoutType, RowCodecDelta003<LayoutType>>;

    /// Calls action(writer) with a closed writer for `layout` that has the row codec `id`, and
    /// returns its result. For names see rowCodecId().
    template<LayoutConcept LayoutType, typename Action>
    decltype(auto) visitWriter(const LayoutType& layout, RowCodecId id, Action&& action) {
        const auto call = [&]<typename WriterType>() -> decltype(auto) {
            WriterType writer(layout);
            return action(writer);
        };
        switch (id) {
            case RowCodecId::FLAT001:  return call.template operator()<WriterFlat<LayoutType>>();
            case RowCodecId::ZOH001:   return call.template operator()<WriterZoH<LayoutType>>();
            case RowCodecId::DELTA002: return call.template operator()<WriterDelta<LayoutType>>();
            case RowCodecId::DELTA003: return call.template operator()<WriterDeltaSparse<LayoutType>>();
        }
        throw std::logic_error("visitWriter: unknown row codec");
    }

} // namespace bcsv
