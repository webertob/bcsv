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
 * @file reader.hpp
 * @brief Binary CSV (BCSV) Library - Reader implementations for v1.3.0
 * 
 * This file contains the template implementations for the Reader class.
 * Supports v1.3.0 streaming LZ4 compression with VLE-encoded payloads.
 */

#include "bcsv/file_footer.h"
#include "reader.h"
#include "file_header.h"
#include "codec_file/file_codec_concept.h"
#include "codec_file/packet_scan.h"
#include "layout.h"
#include "packet_header.h"
#include "definitions.h"
#include "vle.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <cstring>
#include <iosfwd>
#include <iostream>
#include <sstream>
#include <span>
#include <utility>

namespace bcsv {

    template<LayoutConcept LayoutType>
    Reader<LayoutType>::Reader() 
    : err_msg_()
    , file_header_()
    , file_path_()
    , stream_()
    , file_codec_()
    , row_pos_(0)
    , row_(LayoutType())

    {
    }

    template<LayoutConcept LayoutType>
    Reader<LayoutType>::~Reader() {
        if (isOpen()) {
            close();
        }
    }

    /**
     * @brief Close the binary file
     */
    template<LayoutConcept LayoutType>
    void Reader<LayoutType>::close() {
        if(!isOpen()) {
            return;
        }

        file_path_.clear();
        // Shut down codecs BEFORE closing the stream.  The batch file codec
        // owns a background thread that may still be reading from stream_;
        // closing the stream first would cause a use-after-close SIGSEGV.
        // (Writer::close() already has the correct ordering.)   [LIB-4 fix]
        file_codec_.destroy();
        row_codec_.destroy();  // Deletes inner codec; inner codec's destructor releases the structural lock
        stream_.close();
        row_pos_ = 0;
        row_.clear();
    }

    /**
     * @brief Open a binary file for reading with comprehensive validation
     * @param filepath Path to the file (relative or absolute)
     * @return true if file was successfully opened, false otherwise
     */
    template<LayoutConcept LayoutType>
    bool Reader<LayoutType>::open(const FilePath& filepath) {
        err_msg_.clear();
        if(isOpen()) {
            err_msg_ = "Warning: File is already open: " + file_path_.string();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << std::endl;
            }
            return false;
        }

        try {
            // Convert to absolute path for consistent handling
            FilePath absolutePath = std::filesystem::absolute(filepath);
            
            // Check if file exists
            if (!std::filesystem::exists(absolutePath)) {
                throw std::runtime_error("Error: File does not exist: " + absolutePath.string());
            }

            // Check if it's a regular file
            if (!std::filesystem::is_regular_file(absolutePath)) {
                throw std::runtime_error("Error: Path is not a regular file: " + absolutePath.string());
            }

            // Check read permissions
            std::error_code ec;
            auto perms = std::filesystem::status(absolutePath, ec).permissions();
            if (ec || (perms & std::filesystem::perms::owner_read) == std::filesystem::perms::none) {
                throw std::runtime_error("Error: No read permission for file: " + absolutePath.string());
            }

            // Open the binary file
            stream_.open(absolutePath, std::ios::binary);
            if (!stream_.is_open()) {
                throw std::runtime_error("Error: Cannot open file for reading: " + absolutePath.string());
            }
            
            file_path_ = absolutePath;
            
            // Read file header
            if(!readFileHeader()) {
                // readFileHeader() has already recorded *why* it failed --
                // incompatible version, bad magic, column-type mismatch.  A
                // generic message here would replace it in the catch below,
                // and those specific strings are documented as observable in
                // docs/ERROR_HANDLING.md.
                throw std::runtime_error(err_msg_.empty()
                                             ? std::string("Error: Failed to read file header")
                                             : err_msg_);
            }

            // Initialize file-level codec (framing, decompression, checksums)
            // setupRead also opens the first packet for packet-based codecs.
            file_codec_.select(file_header_.versionMinor(),
                               compressionLevel(), file_header_.getFlags());
            row_pos_ = 0;
            damaged_at_ = -1;
            row_failed_ = false;
            position_moved_ = false;
            try {
                file_codec_.setupRead(stream_, file_header_);
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                // An interrupted file whose first packet is incomplete has no rows.
                if (!interruptedHere()) throw;
            }

        } catch (const std::exception& ex) {
            err_msg_ = ex.what();
            file_codec_.destroy();
            row_codec_.destroy();
            if (stream_.is_open()) {
                stream_.close();
            }
            file_path_.clear();
            return false;
        }
        return true;
    }

    /**
     * @brief Read file header
     */
    template<LayoutConcept LayoutType>
    bool Reader<LayoutType>::readFileHeader() {
        if (!stream_) {
            err_msg_ = "Error: Stream is not open";
            return false;
        }
        
        try {
            LayoutType layout;
            file_header_.readFromBinary(stream_, layout);   // refuses incompatible versions
            
            row_ = RowType(layout);

            // Initialize codec dispatch — version-gated codec selection.
            // Uses file minor version + flags to select the correct codec
            // for backward compatibility.  See resolveRowCodecId().
            row_codec_.selectCodec(file_header_.versionMinor(),
                                   file_header_.getFlags(), row_.layout());

            return true;
            
        } catch (const detail::IncompatibleVersionError& ex) {
            err_msg_ = std::string("Error: ") + ex.what();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << "\n";
            }
            return false;
        } catch (const std::exception& ex) {
            err_msg_ = std::string("Error: Failed to read file header: ") + ex.what();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << "\n";
            }
            return false;
        }
    }

    /**
     * @brief Read next row from file via file codec
     *
     * Rows are coded against the rows before them, so after an exception the
     * rest of the packet cannot be decoded: each further call skips a row and
     * throws, until a packet starts or the data ends. Stream files have no
     * packets; only their flat uncompressed rows stand alone, each with its
     * own checksum, and are read on.
     *
     * In an interrupted file the rows simply end where it cannot be read any
     * further, see interruptedHere().
     *
     * ReaderDirectAccess::read() uses the same stream and row. Once it has
     * loaded a packet, the sequential position is gone and readNext() returns
     * false with an error message.
     */
    template<LayoutConcept LayoutType>
    bool Reader<LayoutType>::readNext() try {
        if (!isOpen()) {
            return false;
        }

        if (position_moved_) [[unlikely]] {
            setEndMessage();
            return false;
        }

        // Liveness is queried through the codec, not by polling stream_
        // directly: the batch codec's background thread may be touching the
        // stream concurrently, so its state is not ours to inspect here.
        if (!file_codec_.readGood(stream_)) {
            setEndMessage();
            return false;
        }

        // Read row via file codec (handles VLE, decompression, checksums, packet transitions)
        auto rowRawData = file_codec_.readRow(stream_);

        // Check for EOF sentinel
        if (rowRawData.data() == EOF_SENTINEL.data()) {
            setEndMessage();
            return false;
        }

        if (row_failed_) [[unlikely]] {
            resumeAfterFailedRow();
        }

        // Check for ZoH repeat sentinel — reuse previous row
        if (rowRawData.data() == ZOH_REPEAT_SENTINEL.data()) {
            if (!file_header_.hasFlag(FileFlags::ZERO_ORDER_HOLD) && detail::dataColumnCount(row_.layout()) > 0) {
                failure_ = Failure::ZERO_ROW;
                throw std::runtime_error("Error: ZERO_ORDER_HOLD flag not set, but repeat row encountered");
            }
            if (row_pos_ == 0 && detail::dataColumnCount(row_.layout()) > 0) {
                failure_ = Failure::ZERO_ROW;
                throw std::runtime_error("Error: Cannot repeat previous row, no previous row data available");
            }
            // Packets are independent: the first row of one cannot repeat a row
            // of the packet before it.
            if (file_codec_.packetBoundaryCrossed()) {
                if (detail::dataColumnCount(row_.layout()) > 0) {
                    failure_ = Failure::ZERO_ROW;
                    throw std::runtime_error("Error: Cannot repeat previous row on the first row of a packet");
                }
                row_codec_.reset();
            }
            row_pos_++;
            return true;
        }

        // Reset RowCodec state if a packet boundary was crossed
        if (file_codec_.packetBoundaryCrossed()) {
            row_codec_.reset();
        }

        // Deserialize row via row codec (Item 11)
        try {
            row_codec_.deserialize(rowRawData, row_);
        } catch (...) {
            failure_ = Failure::DECODING;
            throw;
        }
        row_pos_++;
        return true;
    } catch (...) {
        return endOrRethrow();
    }

    /// In a catch block of readNext(): false if this is where an interrupted file
    /// ends, else the error is thrown on.
    template<LayoutConcept LayoutType>
    bool Reader<LayoutType>::endOrRethrow() {
        const Failure failure = std::exchange(failure_, Failure::READING);
        bool end = false;
        try {
            throw;
        } catch (const std::bad_alloc&) {
            // says nothing about the file
        } catch (...) {
            // Only the rows of packet and packet_lz4 arrive unchecked; a row with
            // a valid checksum that cannot be decoded is not an interrupted one.
            const FileCodecId codec = file_codec_.codecId();
            const bool unchecked = codec == FileCodecId::PACKET_001 || codec == FileCodecId::PACKET_LZ4_001;
            end = (failure != Failure::DECODING || unchecked) && interruptedHere(failure == Failure::ZERO_ROW);
        }
        if (!end) {
            row_failed_ = true;
            throw;
        }
        stream_.setstate(std::ios::eofbit);   // and so ends every further call
        setEndMessage();
        return false;
    }

    /// After a failed read: whether the file was interrupted here, which is no
    /// error. That is the case if the file has no valid footer and nothing valid
    /// follows, so that no further row could be read anyway. Otherwise the data is
    /// damaged. A failed device (badbit) is not the end of a file either.
    ///
    /// Stream files never have a footer. One that ends exactly behind a row is as
    /// complete as it can be, so a wrong checksum there is damage - unless the
    /// checksum is zero bytes, which were never written.
    template<LayoutConcept LayoutType>
    bool Reader<LayoutType>::interruptedHere(bool zeroRow) {
        const bool stream_mode = file_header_.hasFlag(FileFlags::STREAM_MODE);
        const std::streamoff packet = stream_mode ? -1 : file_codec_.failedPacketOffset();
        if (!stream_mode && (packet < 0 || packet == damaged_at_)) {
            return false;   // the batch codec may be using the stream now
        }
        if (stream_.bad()) return false;

        const auto state = stream_.rdstate();
        stream_.clear();
        const std::streampos position = stream_.tellg();
        bool damaged = position == std::streampos(-1);
        if (!damaged && stream_mode) {
            damaged = detail::streamRowFollows(stream_, static_cast<uint64_t>(std::streamoff(position)),
                compressionLevel() > 0 ? MAX_COMPRESSED_ROW_LENGTH : MAX_ROW_LENGTH);
            if (!damaged && !zeroRow && (state & std::ios::eofbit) == 0) {
                uint32_t checksum = 0;
                stream_.clear();
                stream_.seekg(-static_cast<std::streamoff>(sizeof(checksum)), std::ios::end);
                stream_.read(reinterpret_cast<char*>(&checksum), sizeof(checksum));
                damaged = stream_.good() && checksum != 0 && stream_.tellg() == position;
            }
        } else if (!damaged) {
            damaged = FileFooter().read(stream_)
                || detail::packetOrFooterFollows(stream_, static_cast<uint64_t>(packet) + 1, row_pos_,
                                                 FileHeader::getBinarySize(layout()));
            if (damaged) damaged_at_ = packet;
        }
        stream_.clear();
        stream_.seekg(position);
        stream_.setstate(state);
        return !damaged;
    }

    /// After a failed row, with the next one just read: go on if it can be decoded, else throw.
    template<LayoutConcept LayoutType>
    void Reader<LayoutType>::resumeAfterFailedRow() {
        const bool standsAlone = row_codec_.isFlat() && file_codec_.codecId() == FileCodecId::STREAM_001;
        if (!standsAlone && !file_codec_.packetBoundaryCrossed()) {
            throw std::runtime_error("Error: Row skipped, it cannot be decoded after a damaged row");
        }
        row_failed_ = false;    // a known state again: the codecs start anew with a packet
    }

    /// The end of the file is not an error, and none from before remains - unless
    /// the last row failed: then rows are missing here, and a caller that went on
    /// must not take this for a clean end. Nor is it the end after a direct read.
    template<LayoutConcept LayoutType>
    void Reader<LayoutType>::setEndMessage() {
        if (position_moved_) {
            err_msg_ = "Error: readNext() cannot continue after read(index), which moved the file position; "
                       "open the file again, or read on by index";
        } else if (row_failed_) {
            err_msg_ = "Error: End of the data after a row that could not be read";
        } else {
            err_msg_.clear();
        }
    }

    template<LayoutConcept LayoutType>
    void ReaderDirectAccess<LayoutType>::close() {
        Base::close();
        da_row_codec_.destroy();
        file_footer_.clear();
        cached_rows_.clear();
        cut_packet_idx_ = SIZE_MAX;
        cached_packet_idx_ = SIZE_MAX;
        cached_first_row_ = 0;
        cached_row_count_ = 0;
        cached_decode_pos_ = SIZE_MAX;
        da_row_pos_ = SIZE_MAX;
    }

    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::open(const FilePath& filepath, bool rebuildFooter ) {
        // open file as normal
        if(!Base::open(filepath))
            return false;

        std::streampos originalPos = Base::stream_.tellg();

        // Initialize a separate row codec for direct-access deserialization
        da_row_codec_.selectCodec(Base::file_header_.versionMinor(),
                                  Base::file_header_.getFlags(), Base::row_.layout());

        // additionally read file footer
        try {
            Base::stream_.clear();   // the end of the file may have been reached already
            bool footerValid = file_footer_.read(Base::stream_);
            // A NO_FILE_INDEX footer is valid (row_count > 0, empty index): the
            // file opens, rowCount() and readNext() need no index, and the first
            // read(index) builds it (see buildMissingIndex()).  With
            // rebuildFooter=true it is built here instead.
            const bool needsRebuild = footerValid && file_footer_.needsIndexRebuild();
            std::string footerProblem;

            // Validate byte offsets against the actual file layout: every
            // packet must start after the FileHeader and leave room for a
            // PacketHeader before the footer.  FileFooter::read validated the
            // structural ordering; this adds the file-size-relative bounds.
            if (footerValid && !needsRebuild && !file_footer_.packetIndex().empty()) {
                const auto& index = file_footer_.packetIndex();
                std::error_code ec;
                const uint64_t fileSize = std::filesystem::file_size(Base::file_path_, ec);
                if (ec) {
                    footerValid = false;
                    footerProblem = "cannot determine file size";
                } else {
                    const uint64_t headerSize = FileHeader::getBinarySize(Base::layout());
                    const uint64_t footerSize = file_footer_.encodedSize();
                    if (footerSize > fileSize || headerSize > fileSize - footerSize) {
                        footerValid = false;
                        footerProblem = "file footer larger than packet region";
                    } else {
                        const uint64_t footerStart = fileSize - footerSize;
                        for (const auto& entry : index) {
                            if (entry.byte_offset < headerSize ||
                                entry.byte_offset > footerStart ||
                                footerStart - entry.byte_offset < sizeof(PacketHeader)) {
                                footerValid = false;
                                footerProblem =
                                    "FileFooter packet index offset is outside the packet region";
                                break;
                            }

                        }
                    }
                }
            }

            // No footer at all is normal: an interrupted file, or stream mode.
            const bool footerMissing = !footerValid && footerProblem.empty() && !detail::endsLikeFooter(Base::stream_);
            if (footerMissing && indexInterruptedFile()) {
                // done
            } else if (!footerValid || (needsRebuild && rebuildFooter)) {
                if (!rebuildFooter) {
                    Base::err_msg_ = footerProblem.empty()
                        ? (footerMissing
                            ? "Error: FileFooter missing, and the packets are damaged after row " +
                              std::to_string(file_footer_.rowCount()) +
                              " (use rebuildFooter=true to read the packets before)"
                            : std::string("Error: FileFooter missing or invalid (use rebuildFooter=true to reconstruct)"))
                        : "Error: FileFooter invalid (" + footerProblem +
                          "; use rebuildFooter=true to reconstruct)";
                    if constexpr (DEBUG_OUTPUTS) {
                        std::cerr << Base::err_msg_ << "\n";
                    }
                    close();   // a failed open leaves nothing open (a retry with rebuild must work)
                    return false;
                } else {
                    Base::err_msg_ = needsRebuild
                        ? "Warning: FileFooter has no packet index, attempting to rebuild index"
                        : "Warning: FileFooter missing or invalid, attempting to rebuild index";
                    if constexpr (DEBUG_OUTPUTS) {
                        std::cerr << Base::err_msg_ << "\n";
                    }
                    buildFileFooter();
                    Base::err_msg_.clear();  // Clear warning after successful rebuild
                }
            }
        } catch (const std::exception& ex) {
            Base::err_msg_ = std::string("Error: Exception reading FileFooter: ") + ex.what();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << Base::err_msg_ << std::endl;
            }
            close();
            return false;
        }

        // restore original position after reader::open(), as expected by the
        // default reader (i.e. ::readNext()); a failed footer read or the
        // rebuild may have left eof/fail set.
        Base::stream_.clear();
        Base::stream_.seekg(originalPos);
        return true;
    }

    /**
     * @brief Read a specific row by absolute index (0-based).
     *
     * Uses the packet index for O(log P) packet lookup, then loads the
     * target packet into an in-memory cache (decompressing if LZ4).
     * Subsequent reads within the same packet are O(1) vector lookups.
     *
     * @param index 0-based row index in the file
     * @return true if the row was successfully read (accessible via row()),
     *         false if index is out of range or an error occurred
     */
    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::read(size_t index) {
        if (!Base::isOpen()) {
            Base::err_msg_ = "Error: File is not open";
            return false;
        }

        if (index >= file_footer_.rowCount()) {
            Base::err_msg_ = "Error: Row index out of range (" + std::to_string(index) +
                             " >= " + std::to_string(file_footer_.rowCount()) + ")";
            return false;
        }

        // Fast path: row is in the currently cached packet
        if (cached_packet_idx_ != SIZE_MAX &&
            index >= cached_first_row_ &&
            index < cached_first_row_ + cached_row_count_) {
            size_t rowInPacket = index - cached_first_row_;
            return deserializeCachedRow(rowInPacket, index);
        }

        // NO_FILE_INDEX file: the index is built on the first indexed read
        if (file_footer_.packetIndex().empty() && !buildMissingIndex()) {
            return false;
        }

        // Binary search: find the packet containing this row
        auto pktIt = file_footer_.findPacket(static_cast<uint64_t>(index));
        if (pktIt == file_footer_.packetIndex().end()) {
            Base::err_msg_ = "Error: Could not locate packet for row " + std::to_string(index);
            return false;
        }

        size_t packetIdx = static_cast<size_t>(std::distance(file_footer_.packetIndex().cbegin(), pktIt));
        size_t rowInPacket = index - static_cast<size_t>(pktIt->first_row);

        try {
            // Load packet into cache if not already cached
            if (packetIdx != cached_packet_idx_) {
                if (!loadPacket(packetIdx)) return false;
            }

            return deserializeCachedRow(rowInPacket, index);

        } catch (const std::exception& ex) {
            Base::err_msg_ = std::string("Error: Exception during direct read: ") + ex.what();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << Base::err_msg_ << std::endl;
            }
            return false;
        }
    }

    /**
     * @brief Load an entire packet into the row cache.
     *
     * Seeks to the target packet and reads all rows via the file codec
     * (which handles VLE framing, checksums, and decompression
     * transparently).  Stores the raw/decompressed row data in
     * cached_rows_ for O(1) subsequent access.
     */
    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::loadPacket(size_t packetIdx) {
        const auto& pktEntry = file_footer_.packetIndex()[packetIdx];

        // Invalidate the cache BEFORE any mutation: several steps below can
        // throw (seek failure, checksum mismatch, decode error), and stale
        // metadata pointing at freshly overwritten cached_rows_ would serve
        // rows from the wrong packet — or index past the vector.
        cached_packet_idx_ = SIZE_MAX;
        cached_first_row_ = 0;
        cached_row_count_ = 0;
        cached_decode_pos_ = SIZE_MAX;

        // From here on the stream and the file codec are not where readNext() left them.
        Base::position_moved_ = true;

        // Seek file codec to the target packet
        if (!Base::file_codec_.seekToPacket(Base::stream_,
                static_cast<std::streamoff>(pktEntry.byte_offset))) {
            Base::err_msg_ = "Error: Failed to seek to packet at offset " +
                             std::to_string(pktEntry.byte_offset);
            return false;
        }

        // Reset row codec for the new packet boundary
        da_row_codec_.reset();

        // Determine how many rows this packet contains
        const uint64_t nextFirstRow = (packetIdx + 1 < file_footer_.packetIndex().size())
            ? file_footer_.packetIndex()[packetIdx + 1].first_row
            : file_footer_.rowCount();
        if (nextFirstRow < pktEntry.first_row) {
            Base::err_msg_ = "Error: file index out of order at packet " + std::to_string(packetIdx);
            return false;
        }
        const uint64_t pktRowCount64 = nextFirstRow - pktEntry.first_row;
        if (pktRowCount64 > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
            Base::err_msg_ = "Error: file index row count too large at packet " + std::to_string(packetIdx);
            return false;
        }
        const size_t pktRowCount = static_cast<size_t>(pktRowCount64);

        // Read all rows via the file codec (handles VLE framing + checksum).
        // The packet must hold exactly the rows the index assigns to it,
        // or serving rows by that index would return the wrong ones. After
        // seekToPacket() the codec stops at the packet's end (EOF_SENTINEL),
        // so fewer rows show here and more rows in finishPacketRead() below.
        cached_rows_.clear();
        // Cap the reserve hint by a safe constant AND by the actual bytes the
        // packet occupies on disk: a hostile footer can forge a huge row count
        // (or nextFirstRow) from a tiny file, and each cached entry is a
        // std::vector object, not one byte.
        constexpr size_t kMaxCacheReserveRows = 64 * 1024;
        size_t reserveHint = std::min<size_t>(pktRowCount, kMaxCacheReserveRows);
        std::error_code sizeEc;
        const uint64_t fileSize = std::filesystem::file_size(Base::file_path_, sizeEc);
        if (!sizeEc) {
            const uint64_t footerSize = file_footer_.encodedSize();
            const uint64_t footerStart = footerSize <= fileSize ? fileSize - footerSize : 0;
            const uint64_t nextOffset = (packetIdx + 1 < file_footer_.packetIndex().size())
                ? file_footer_.packetIndex()[packetIdx + 1].byte_offset
                : footerStart;
            if (nextOffset > pktEntry.byte_offset) {
                const uint64_t packetBytes = nextOffset - pktEntry.byte_offset;
                if (packetBytes < reserveHint) {
                    reserveHint = static_cast<size_t>(packetBytes);
                }
            } else {
                reserveHint = 0;
            }
        }
        cached_rows_.reserve(reserveHint);

        for (size_t i = 0; i < pktRowCount; ++i) {
            auto rowRawData = Base::file_codec_.readRow(Base::stream_);

            if (rowRawData.data() == EOF_SENTINEL.data()) {
                cached_rows_.clear();
                Base::err_msg_ = "Error: packet " + std::to_string(packetIdx) + " holds " +
                                 std::to_string(i) + " rows, the file index says " +
                                 std::to_string(pktRowCount) +
                                 " (footer inconsistent with the packets; repair with bcsvRepair)";
                return false;
            }

            if (rowRawData.data() == ZOH_REPEAT_SENTINEL.data()) {
                cached_rows_.emplace_back();  // Empty = ZoH sentinel
            } else {
                cached_rows_.emplace_back(rowRawData.begin(), rowRawData.end());
            }
        }

        // The packet must end here - unless the file ends inside it, then it has
        // neither terminator nor checksum. Synchronous packet codecs verify the
        // checksum only when the terminator is consumed, which the
        // row-count-bounded loop above never does; finishPacketRead()
        // consumes terminator + checksum (batch: checks the terminator) and
        // STOPS — it never touches the next packet, so corruption there
        // cannot make this (valid) packet unreadable. Throws if the packet
        // holds more rows than the index says, or its checksum mismatches.
        if (packetIdx != cut_packet_idx_) try {
            Base::file_codec_.finishPacketRead(Base::stream_);
        } catch (const std::exception& ex) {
            cached_rows_.clear();
            Base::err_msg_ = "Error: packet " + std::to_string(packetIdx) +
                             " does not end after the " + std::to_string(pktRowCount) +
                             " rows the file index says (" + ex.what() +
                             "; footer inconsistent with the packets, or the packet is damaged;"
                             " repair with bcsvRepair)";
            return false;
        }

        cached_packet_idx_ = packetIdx;
        cached_first_row_ = static_cast<size_t>(pktEntry.first_row);
        cached_row_count_ = cached_rows_.size();
        cached_decode_pos_ = SIZE_MAX;  // No rows decoded yet in this packet

        return true;
    }

    /**
     * @brief Deserialize a row from the in-memory packet cache.
     *
     * For stateless codecs (Flat001): directly deserializes the target row.
     * For stateful codecs (ZoH001/Delta002): maintains a decode watermark
     * within the packet.  Forward reads continue from the watermark;
     * backward reads (or first access) reset the codec and decode from
     * the beginning of the packet.  Same-row re-reads return the cached
     * row_ without re-decoding.
     */
    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::deserializeCachedRow(size_t rowInPacket, size_t index) {
        if (rowInPacket >= cached_row_count_) {
            Base::err_msg_ = "Error: Row offset within packet out of range";
            return false;
        }

        // Detect readNext() interleaving: if row_pos_ was modified by
        // readNext() since our last read(), row_ no longer matches the
        // watermark state.  Invalidate so we re-decode from packet start.
        if (da_row_pos_ != Base::row_pos_) {
            cached_decode_pos_ = SIZE_MAX;
        }

        // ── Stateless codec fast path (Flat001) ─────────────────────────
        if (da_row_codec_.isFlat()) {
            const auto& rawRow = cached_rows_[rowInPacket];
            if (rawRow.empty() && detail::dataColumnCount(Base::layout()) > 0) {
                // Flat codec never produces ZoH sentinels — this indicates a
                // corrupt/mismatched file.  Return error rather than silently
                // returning stale row_ data.
                Base::err_msg_ = "Error: Unexpected empty row in flat-codec packet at position " +
                                 std::to_string(rowInPacket);
                return false;
            }
            auto rowSpan = std::span<const std::byte>(rawRow.data(), rawRow.size());
            da_row_codec_.deserialize(rowSpan, Base::row_);
            Base::row_pos_ = index;
            da_row_pos_ = index;
            return true;
        }

        // ── Stateful codec path (ZoH001 / Delta002) ────────────────────
        // Same-row re-read: return cached row_ unchanged
        if (rowInPacket == cached_decode_pos_) {
            Base::row_pos_ = index;
            da_row_pos_ = index;
            return true;
        }

        // Determine decode start position
        size_t decodeFrom = 0;
        if (cached_decode_pos_ != SIZE_MAX && rowInPacket > cached_decode_pos_) {
            // Forward read: continue from watermark
            decodeFrom = cached_decode_pos_ + 1;
        } else {
            // Backward read or first access: reset and decode from packet start
            da_row_codec_.reset();
            decodeFrom = 0;
        }

        // Codec and row_ are in between two rows until the loop is through. If a
        // row fails, the next read has to start again at the packet's first row.
        cached_decode_pos_ = SIZE_MAX;

        // Sequential decode from decodeFrom through rowInPacket.
        // ZoH repeats (empty rows) are skipped — row_ retains its previous
        // values, which is the correct ZoH semantic.  The row codec's
        // deserialize() is NOT called for repeats, so codec-internal state
        // (e.g. Delta002::rows_seen_) is not incremented — matching the
        // sequential Reader::readNext() path which also skips the codec.
        for (size_t r = decodeFrom; r <= rowInPacket; ++r) {
            const auto& rawRow = cached_rows_[r];
            if (rawRow.empty()) {
                const bool zoh = Base::file_header_.hasFlag(FileFlags::ZERO_ORDER_HOLD);
                if ((r == 0 || !zoh) && detail::dataColumnCount(Base::layout()) > 0) {
                    Base::err_msg_ = zoh
                        ? "Error: ZoH repeat on first row of packet"
                        : "Error: ZERO_ORDER_HOLD flag not set, but repeat row encountered";
                    return false;
                }
                // row_ retains previous values (ZoH hold)
            } else {
                auto rowSpan = std::span<const std::byte>(rawRow.data(), rawRow.size());
                da_row_codec_.deserialize(rowSpan, Base::row_);
            }
        }

        cached_decode_pos_ = rowInPacket;
        Base::row_pos_ = index;
        da_row_pos_ = index;
        return true;
    }

    /**
     * @brief Index a file that has no footer: rowCount() and read() then know the
     *        rows that readNext() delivers.
     *
     * That is the complete packets, and the complete rows of a packet that the
     * end of the file cuts (none in a cut batch packet, which is one block).
     * @return false if the file is damaged rather than interrupted: valid packets
     *         follow behind the last one that can be indexed. The index then ends
     *         before the damage. Stream files are never refused.
     */
    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::indexInterruptedFile() {
        if (Base::file_header_.hasFlag(FileFlags::STREAM_MODE)) {
            buildFileFooter();
            return true;
        }
        const uint64_t firstPacket = FileHeader::getBinarySize(Base::layout());
        PacketScanReport report = scanPackets(Base::stream_, Base::file_header_, firstPacket,
                                              /*verifyAll=*/false);
        if (!report.error.empty()) {
            throw std::runtime_error(report.error);
        }

        bool damaged = false;
        uint64_t cutRows = 0;
        if (report.has_tail) {
            damaged = detail::packetOrFooterFollows(Base::stream_, report.tail_offset + 1,
                                                    report.rows, firstPacket);
            if (!damaged) cutRows = countCutPacketRows(report.tail_offset);
        } else {
            uint32_t magic = 0;
            Base::stream_.clear();
            Base::stream_.seekg(static_cast<std::streamoff>(report.end));
            Base::stream_.read(reinterpret_cast<char*>(&magic), sizeof(magic));
            // The packets are complete if a footer starts here, whatever is left of it.
            damaged = magic != FOOTER_BIDX_MAGIC &&
                      detail::packetOrFooterFollows(Base::stream_, report.end, report.rows, firstPacket);
        }
        if (cutRows > 0) {
            cut_packet_idx_ = report.index.size();
            report.index.emplace_back(report.tail_offset, report.rows);
        }
        file_footer_ = FileFooter(std::move(report.index), report.rows + cutRows);
        return !damaged;
    }

    /// Rows that readNext() delivers from an incomplete packet, by reading it the
    /// same way with codecs of its own.
    template<LayoutConcept LayoutType>
    uint64_t ReaderDirectAccess<LayoutType>::countCutPacketRows(uint64_t packetOffset) {
        const bool hasData = detail::dataColumnCount(Base::layout()) > 0;
        const bool zoh = Base::file_header_.hasFlag(FileFlags::ZERO_ORDER_HOLD);
        FileCodecDispatch codec;
        codec.select(Base::file_header_.versionMinor(), Base::compressionLevel(), Base::fileFlags());
        RowType row(Base::layout());
        da_row_codec_.reset();
        uint64_t rows = 0;
        try {
            Base::stream_.clear();
            Base::stream_.seekg(static_cast<std::streamoff>(packetOffset));
            codec.setupRead(Base::stream_, Base::file_header_);
            while (true) {
                const auto raw = codec.readRow(Base::stream_);
                if (raw.data() == EOF_SENTINEL.data()) break;
                if (raw.data() != ZOH_REPEAT_SENTINEL.data()) {
                    da_row_codec_.deserialize(raw, row);
                } else if (hasData && (!zoh || rows == 0)) {
                    break;
                }
                ++rows;
            }
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            // the first row that is not complete
        }
        da_row_codec_.reset();
        return rows;
    }

    /**
     * @brief Rebuild the file index of a file without a (valid) footer.
     *
     * Indexes the complete packets scanPackets() finds by walking the packet
     * framing (see codec_file/packet_scan.h): a packet cut by a crash or
     * damaged is not indexed, nor is anything after it, so rowCount() is the
     * number of rows in complete packets. In a stream-mode file, which never has
     * a footer, the rows are counted. Bounded by the file: every step
     * moves forward and nothing is allocated beyond what the file holds.
     */
    template<LayoutConcept LayoutType>
    void ReaderDirectAccess<LayoutType>::buildFileFooter() {
        // open() restores the read position afterwards; the failed footer
        // read may have left eof/fail set, which both scans clear.
        if (Base::file_header_.hasFlag(FileFlags::STREAM_MODE)) {
            // No packets, so no index: rowCount() and readNext() work, read(index) cannot.
            const StreamScan scan = scanStreamRows(Base::stream_, Base::file_header_,
                                                   Base::file_header_.getBinarySize(Base::layout()),
                                                   detail::dataColumnCount(Base::layout()));
            file_footer_ = FileFooter(PacketIndex{}, scan.rows);
            return;
        }
        PacketScanReport report = scanPackets(Base::stream_, Base::file_header_,
                                              Base::file_header_.getBinarySize(Base::layout()),
                                              /*verifyAll=*/false);
        if (!report.error.empty()) {
            throw std::runtime_error(report.error);
        }
        file_footer_ = FileFooter(std::move(report.index), report.rows);
    }

    /// Build the packet index of a file written with NO_FILE_INDEX, by walking its
    /// packets once.  Keeps the position of readNext().  Fails (with an error
    /// message) when the packets do not hold the rows that the footer states.
    template<LayoutConcept LayoutType>
    bool ReaderDirectAccess<LayoutType>::buildMissingIndex() {
        if (Base::file_header_.hasFlag(FileFlags::STREAM_MODE)) {
            Base::err_msg_ = "Error: read(index) is not possible: a stream-mode file has no packets to index; use readNext()";
            return false;
        }
        const uint64_t expectedRows = file_footer_.rowCount();
        const FileFooter minimalFooter = file_footer_;
        // After readNext() the batch codec may be reading ahead on this stream.
        Base::file_codec_.waitForStream();
        Base::stream_.clear();
        const auto position = Base::stream_.tellg();
        std::string problem;
        try {
            buildFileFooter();
            if (file_footer_.rowCount() != expectedRows) {
                problem = "packets hold " + std::to_string(file_footer_.rowCount()) +
                          " rows, footer states " + std::to_string(expectedRows);
            } else if (file_footer_.packetIndex().empty()) {
                problem = "no packets found";
            }
        } catch (const std::exception& ex) {
            problem = ex.what();
        }
        Base::stream_.clear();
        Base::stream_.seekg(position);
        if (problem.empty()) {
            return true;
        }
        file_footer_ = minimalFooter;
        Base::err_msg_ = "Error: Cannot build the packet index: " + problem;
        if constexpr (DEBUG_OUTPUTS) {
            std::cerr << Base::err_msg_ << "\n";
        }
        return false;
    }

} // namespace bcsv