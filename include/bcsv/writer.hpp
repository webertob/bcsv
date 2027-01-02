#pragma once

/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */


/**
 * @file writer.hpp
 * @brief Binary CSV (BCSV) Library - Writer implementations
 * 
 * This file contains the template implementations for the Writer class.
 */

#include "writer.h"
#include "definitions.h"
#include "file_header.h"
#include "layout.h"
#include "pipe_buffer.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <sstream>


namespace bcsv {

    template<LayoutConcept LayoutType, typename CodecType>
    Writer<LayoutType, CodecType>::Writer(const LayoutType& layout)
        : file_header_(layout.columnCount(), 1)
        , row_(layout)
    {
    }

    template<LayoutConcept LayoutType, typename CodecType>
    Writer<LayoutType, CodecType>::~Writer() {
        if (isOpen()) {
            try {
                close();
            } catch (...) {
                // Suppress exceptions during destruction to prevent std::terminate
                // during stack unwinding. Data may be lost if close() fails here.
            }
        }
    }

     /**
     * @brief Close the binary file
     */
    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::close() {
        if (!isOpen()) {
            forgetSettings();   // of an open() that failed
            return;
        }

        // Finalize file codec: close last packet, write footer (if packet-based).
        // A finalize failure (e.g. disk full during the last packet) is recorded
        // and rethrown AFTER cleanup, so the writer never stays half-open.
        std::exception_ptr finalize_error;
        if (file_codec_.isSetup()) {
            try {
                ByteBuffer footerSection;
                detail::appendMetadataSection(footer_metadata_, footerSection);
                file_codec_.finalize(stream_, row_cnt_, footerSection);
            } catch (const std::exception& ex) {
                finalize_error = std::current_exception();
                err_msg_ = std::string("Error: file finalization failed: ") + ex.what();
            } catch (...) {
                finalize_error = std::current_exception();
                err_msg_ = "Error: file finalization failed";
            }
        }

        // Force buffered bytes to the OS before inspecting stream state:
        // for small files the physical write happens right here, and a
        // disk-full failure would otherwise surface only as a silently-set
        // badbit inside the closing of the file after this check.
        bool flush_error = false;
        if (!finalize_error) {
            stream_.flush();
            if (!stream_.good()) {
                flush_error = true;
                err_msg_ = "Error: I/O failure during file close/footer write";
            }
        }

        stream_.rdbuf(nullptr);
        buffer_.reset();
        row_codec_ = CodecType();  // Move-assign default; old codec's destructor releases the structural lock
        file_codec_.destroy();
        file_path_.clear();
        forgetSettings();
        row_cnt_ = 0;

        if (finalize_error) {
            std::rethrow_exception(finalize_error);
        }
        if (flush_error) {
            throw std::runtime_error(err_msg_);
        }
    }

    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::forgetSettings() {
        file_header_.setMetadata({});
        footer_metadata_ = {};
        creation_time_.reset();
    }

    /// @brief Flush all buffered data to disk in a crash-recoverable state.
    /// @note For packet-based codecs, this closes the current packet
    ///       (writes terminator + checksum), flushes the OS stream, then
    ///       opens a new packet for subsequent writes.  The row codec is
    ///       reset at the packet boundary (ZoH/Delta restart cleanly).
    ///       For stream codecs, this flushes the OS stream buffer only.
    ///       After flush(), all previously written rows are recoverable
    ///       by a Reader even if the process crashes.
    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::flush() {
        if (!isOpen()) {
            return;
        }
        // Close the current packet (terminator + checksum), flush the OS stream,
        // then open a new packet for subsequent writes.  Row codec is reset at
        // the packet boundary so ZoH/Delta encoders restart cleanly.
        if (file_codec_.isSetup()) {
            if (file_codec_.flushPacket(stream_, row_cnt_)) {
                row_codec_.reset();
                // Packet boundary: the reader resets its row codec here too,
                // so a poisoned encoder state (a row that failed) is
                // resynchronized and writing may continue.
                write_poisoned_ = false;
            }
        } else {
            stream_.flush();
        }
    }

    /// @brief Non-blocking flush: see writer.h. Same packet boundary and
    ///        row-codec reset as flush(); only when the bytes reach the OS differs.
    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::flushAsync() {
        if (!isOpen()) {
            return;
        }
        if (file_codec_.isSetup()) {
            if (file_codec_.flushPacketAsync(stream_, row_cnt_)) {
                row_codec_.reset();
                write_poisoned_ = false;
            }
        } else {
            stream_.flush();
        }
    }

    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::setMetadata(Metadata metadata) {
        if (isOpen()) throw std::logic_error("Writer::setMetadata: the header is already written; call it before open()");
        metadata.requireStorable(footer_metadata_, layout().columnCount());
        file_header_.setMetadata(std::move(metadata));
    }

    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::setFooterMetadata(Metadata metadata) {
        if (isOpen() && file_header_.hasFlag(FileFlags::STREAM_MODE) && !metadata.empty()) {
            throw std::logic_error("Writer::setFooterMetadata: a stream-mode file has no footer");
        }
        metadata.requireStorable(file_header_.metadata(), layout().columnCount());
        footer_metadata_ = std::move(metadata);
    }

    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::setCreationTime(uint64_t epochSeconds) {
        if (isOpen()) throw std::logic_error("Writer::setCreationTime: the header is already written; call it before open()");
        creation_time_ = epochSeconds;
    }

     /**
     * @brief Open a binary file for writing with comprehensive validation
     * @param filepath Path to the file (relative or absolute)
     * @param overwrite Whether to overwrite existing files (default: false)
     * @return true if file was successfully opened, false otherwise
     */
    template<LayoutConcept LayoutType, typename CodecType>
    bool Writer<LayoutType, CodecType>::open(const FilePath& filepath, bool overwrite, size_t compressionLevel, size_t blockSizeKB, FileFlags flags) {
        return openBuffer(compressionLevel, blockSizeKB, flags, [&](bool& created) {
            // Convert to absolute path for consistent handling
            FilePath absolutePath = std::filesystem::absolute(filepath);

            // Check if parent directory exists, create if needed
            FilePath parentDir = absolutePath.parent_path();
            if (!parentDir.empty() && !std::filesystem::exists(parentDir)) {
                std::error_code ec;
                if (!std::filesystem::create_directories(parentDir, ec)) {
                    err_msg_ = "Error: Cannot create directory: " + parentDir.string() +
                              " (Error: " + ec.message() + ")";
                    throw std::runtime_error(err_msg_);
                }
            }

            // Check if file already exists
            const bool existed = std::filesystem::exists(absolutePath);
            if (existed) {
                if (!overwrite) {
                    err_msg_ = "Warning: File already exists: " + absolutePath.string() +
                              ". Use overwrite=true to replace it.";
                    throw std::runtime_error(err_msg_);
                }
            }

            // Check parent directory write permissions
            std::error_code ec;
            auto perms = std::filesystem::status(parentDir, ec).permissions();
            if (ec || (perms & std::filesystem::perms::owner_write) == std::filesystem::perms::none) {
                err_msg_ = "Error: No write permission for directory: " + parentDir.string();
                throw std::runtime_error(err_msg_);
            }

            // Open the binary file
            auto file = std::make_unique<std::filebuf>();
            if (!file->open(absolutePath, std::ios::out | std::ios::binary)) {
                err_msg_ = "Error: Cannot open file for writing: " + absolutePath.string() +
                          " (Check permissions and disk space)";
                throw std::runtime_error(err_msg_);
            }
            buffer_ = std::move(file);
            created = !existed;
            file_path_ = absolutePath;
        });
    }

    template<LayoutConcept LayoutType, typename CodecType>
    bool Writer<LayoutType, CodecType>::open(std::ostream& sink, size_t compressionLevel, size_t blockSizeKB, FileFlags flags) {
        return openBuffer(compressionLevel, blockSizeKB, flags, [&](bool&) {
            if (!sink.rdbuf() || !sink.good()) throw std::runtime_error("The stream to write to is not good");
            buffer_ = std::make_unique<detail::PipeWriteBuffer>(*sink.rdbuf());
        });
    }

    template<LayoutConcept LayoutType, typename CodecType>
    template<typename Connect>
    bool Writer<LayoutType, CodecType>::openBuffer(size_t compressionLevel, size_t blockSizeKB, FileFlags flags, Connect&& connect) {
        err_msg_.clear();
        
        if(isOpen()) {
            err_msg_ = "Warning: File is already open: " + file_path_.string();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << std::endl;
            }
            return false;
        }

        bool created = false;
        // A failed open leaves the writer closed and no new file behind.
        auto abandon = [&]() noexcept {
            file_codec_.destroy();
            row_codec_ = CodecType();
            stream_.rdbuf(nullptr);
            buffer_.reset();
            std::error_code ec;
            if (created) std::filesystem::remove(file_path_, ec);
            file_path_.clear();
        };

        try {
            // Whatever can be refused is refused before anything on the disk is
            // created or overwritten.
            //
            // Clamp the compression level once and use the same value for both
            // the header and file-codec selection.  A raw uint8_t cast turned
            // e.g. 256 into 0 (raw codec) while the header clamped it to 9
            // (LZ4 codec), producing a file the reader could not read back.
            const size_t safeCompressionLevel = std::min<size_t>(compressionLevel, 9);

            // The row-codec flags come from the compile-time codec, not from the
            // caller.  Any other invalid flag is an error.
            const FileFlags safeFlags = (flags & ~detail::WRITER_OWNED_FLAGS) | RowCodecFileFlags<CodecType>::value;
            detail::validateFlags(static_cast<uint8_t>(safeCompressionLevel), safeFlags);
            if (detail::hasFlag(safeFlags, FileFlags::STREAM_MODE) && !footer_metadata_.empty()) {
                throw std::runtime_error("footer metadata is set, but a stream-mode file has no footer");
            }
            file_codec_.select(static_cast<uint8_t>(safeCompressionLevel), safeFlags);   // throws if this build lacks it

            // The header is complete before anything is touched, too. The layout can have
            // changed since the metadata was set.
            file_header_.metadata().requireStorable(footer_metadata_, layout().columnCount());
            footer_metadata_.requireStorable(file_header_.metadata(), layout().columnCount());
            file_header_.setCreationTime(creation_time_.value_or(static_cast<uint64_t>(std::time(nullptr))));
            file_header_.setCompressionLevel(safeCompressionLevel);
            file_header_.setFlags(safeFlags);
            // Compute the packet size without overflowing blockSizeKB * 1024
            // (std::clamp would otherwise accept the wrapped small value).
            const size_t packetSize = blockSizeKB > (MAX_PACKET_SIZE / 1024)
                ? size_t(MAX_PACKET_SIZE)
                : std::clamp(blockSizeKB * 1024, size_t(MIN_PACKET_SIZE), size_t(MAX_PACKET_SIZE));
            file_header_.setPacketSize(packetSize);  // limit packet size to 64KB-1GB
            std::ostringstream header(std::ios::binary);
            file_header_.writeToBinary(header, layout());
            row_codec_.setup(layout());
            row_codec_.reset();

            connect(created);
            stream_.rdbuf(buffer_.get());
            const std::string headerBytes = header.str();
            if (!stream_.write(headerBytes.data(), static_cast<std::streamsize>(headerBytes.size()))) {
                throw std::runtime_error("Failed to write BCSV header" + (file_path_.empty() ? "" : " to " + file_path_.string()));
            }
            row_cnt_ = 0;

            // Initialize file-level codec (framing, compression, checksums)
            file_codec_.setupWrite(stream_, file_header_);

            row_.clear();
            write_poisoned_ = false;
            return true;

        } catch (const std::exception& ex) {
            if (err_msg_.empty()) {
                err_msg_ = std::string("Error opening file: ") + ex.what();
            }
            abandon();   // what was set for the file stays for the next attempt
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << std::endl;
            }
            return false;
        }
    }

    /// @brief Write a copy of the provided row to the file.
    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::write(const RowType& row) {
        row_ = row;
        writeRow();
    }

    /// @brief Write the Writer's internal row (populated via row()) to the file.
    template<LayoutConcept LayoutType, typename CodecType>
    void Writer<LayoutType, CodecType>::writeRow() {
        if (!isOpen()) {
            throw std::runtime_error("File is not open");
        }
        if (write_poisoned_) [[unlikely]] {
            throw std::runtime_error(
                "Writer::writeRow: writer poisoned by a row that failed before, "
                "e.g. an oversized one (codec state desynced); call flush() to "
                "resynchronize or close()");
        }

        // Packet lifecycle: beginWrite handles close-if-full → open-if-needed.
        // Returns true when a packet boundary was crossed → reset RowCodec.
        if (file_codec_.beginWrite(stream_, row_cnt_)) {
            row_codec_.reset();
        }

        // Until the row is written, any exception leaves the writer poisoned:
        // the serializer may have taken the row into its ZoH/Delta reference
        // state, which then no longer matches what the decoder will
        // reconstruct. A packet boundary resynchronizes both sides (flush());
        // rows written so far remain valid.
        write_poisoned_ = true;

        // 1. Serialize row to codec's internal buffer via row codec
        auto& buf = file_codec_.writeBuffer();
        buf.clear();
        std::span<std::byte> actRow = row_codec_.serialize(row_, buf);

        // Enforce the format's row-size limit at write time — every read
        // path rejects rows above MAX_ROW_LENGTH, so writing one would
        // produce a file the library itself cannot read back.
        if (actRow.size() > MAX_ROW_LENGTH) [[unlikely]] {
            throw std::runtime_error(
                "Writer::writeRow: serialized row length exceeds MAX_ROW_LENGTH ("
                + std::to_string(actRow.size()) + " > " + std::to_string(MAX_ROW_LENGTH)
                + "); reduce column count or string sizes. Call flush() to "
                  "resynchronize before writing further rows, or close()");
        }

        // 2. Write row via file codec (handles VLE, compression, checksum, I/O)
        file_codec_.writeRow(stream_, actRow);

        write_poisoned_ = false;
        row_cnt_++;
    }

} // namespace bcsv