/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include <cstdint>
#include <vector>
#include <algorithm>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <utility>
#include "definitions.h"
#include "byte_buffer.h"
#include "checksum.hpp"
#include "metadata.h"
#include "packet_header.h"
#include "section.h"

namespace bcsv {

    /**
     * @brief Index entry for a single packet in the file
     * 
     * Each packet in the file has a corresponding index entry that stores:
     * - Absolute file offset to the packet header
     * - First row index in the packet (0-based, file-wide)
     * 
     * This enables:
     * - Random access to any packet
     * - Binary search by row index
     * - Fast row count calculation (nextPacket.firstRowIndex - currentPacket.firstRowIndex)
     */
    #pragma pack(push, 1)
    struct PacketIndexEntry {
        uint64_t byte_offset;   ///< Absolute file offset to PacketHeader (bytes from file start)
        uint64_t first_row;     ///< First row index in this packet (0-based, file-wide)
        
        PacketIndexEntry() : byte_offset(0), first_row(0) {}
        PacketIndexEntry(uint64_t byteOffset, uint64_t firstRow)
            : byte_offset(byteOffset), first_row(firstRow) {}
    };
    #pragma pack(pop)
    static_assert(sizeof(PacketIndexEntry) == 16, "PacketIndexEntry must be exactly 16 bytes");
    using PacketIndex = std::vector<PacketIndexEntry>;

    /**
     * @brief The end of a packet file: optional metadata, index of the packets, row count, checksum
     *
     * Format: docs/FORMAT.md section 8. It starts with "BIDX", or with "BID2" if it has
     * metadata, and ends with the ConstSection, which is found at 24 bytes before the end of the file.
     */
    class FileFooter {
    public: 
        #pragma pack(push, 1)
        struct ConstSection {
            uint32_t start_magic;      ///< "EIDX" magic number
            uint32_t start_offset;     ///< Size of the whole footer
            uint64_t row_count;        ///< Total number of rows in file
            uint64_t checksum;         ///< xxHash64 of the footer up to here
            
            ConstSection(uint32_t startOffset = 0, uint64_t totalRows = 0)
                : start_magic(FOOTER_EIDX_MAGIC)
                , start_offset(startOffset)
                , row_count(totalRows)
                , checksum(0)
            {}
        };
        #pragma pack(pop)
        static_assert(sizeof(ConstSection) == 24, "FileFooter must be exactly 24 bytes");

        /// @param metadataSection  a complete METADATA section, or empty: written as it is
        FileFooter(PacketIndex index = PacketIndex(), uint64_t totalRowCount = 0, ByteBuffer metadataSection = {})
            : packet_index_(std::move(index))
            , const_section_(0, totalRowCount)
            , metadata_section_(std::move(metadataSection))
        {
            const_section_.start_offset = static_cast<uint32_t>(encodedSize());
        }
        
        bool hasValidIndex() const
        {
            // check if packeIndex size matches totalRowCount
            return !packet_index_.empty() && const_section_.row_count > 0;
        }

        /// A NO_FILE_INDEX file has a checksummed minimal footer with
        /// row_count > 0 and an empty packet index.  Direct access needs a
        /// real index; ReaderDirectAccess builds it on the first read(index).
        bool needsIndexRebuild() const {
            return const_section_.row_count > 0 && packet_index_.empty();
        }

        /// Structural invariants of an index read from disk: the first packet
        /// starts at row 0, first_row never decreases and never exceeds
        /// row_count, and byte_offset strictly increases.
        ///
        /// Consecutive entries MAY share a first_row, anywhere in the index:
        /// that is an empty packet, which the row-framed packet codecs write
        /// for every flush() with no row since the previous one (also at the
        /// start of a file, and in a file that ends with 0 rows). findPacket()
        /// returns the last entry with a given first_row, i.e. the packet that
        /// holds the row.  An empty index with rows > 0 is the legitimate
        /// NO_FILE_INDEX minimal footer.
        bool validateIndexInvariants() const {
            if (packet_index_.empty()) {
                return true;
            }
            if (packet_index_.front().first_row != 0 ||
                packet_index_.back().first_row > const_section_.row_count) {
                return false;
            }
            for (size_t i = 1; i < packet_index_.size(); ++i) {
                if (packet_index_[i].first_row   <  packet_index_[i - 1].first_row ||
                    packet_index_[i].byte_offset <= packet_index_[i - 1].byte_offset) {
                    return false;
                }
            }
            return true;
        }

        /**
         * @brief Find the packet containing a given row index (binary search).
         * @param rowIndex 0-based file-wide row index
         * @return Const iterator to the PacketIndexEntry whose packet contains rowIndex,
         *         or packetIndex().end() if rowIndex is out of range.
         *
         * The returned entry satisfies: entry.first_row <= rowIndex < next_entry.first_row
         * (or rowIndex < rowCount() for the last packet).
         */
        PacketIndex::const_iterator findPacket(uint64_t rowIndex) const {
            if (packet_index_.empty() || rowIndex >= const_section_.row_count) {
                return packet_index_.end();
            }
            // upper_bound finds first entry with first_row > rowIndex; decrement gives the containing packet
            auto it = std::upper_bound(
                packet_index_.begin(), packet_index_.end(), rowIndex,
                [](uint64_t row, const PacketIndexEntry& e) { return row < e.first_row; });
            if (it == packet_index_.begin()) {
                return packet_index_.end();  // Should not happen if index is well-formed
            }
            return --it;
        }

        /**
         * @brief Get all packet entries (const)
         * @return Const reference to packetIndex
         */
        const auto& packetIndex() const {
            return packet_index_;
        }

        /// @brief Append a packet entry to the index. Preferred over mutating packetIndex() directly.
        void addPacketEntry(uint64_t byteOffset, uint64_t firstRow) {
            packet_index_.emplace_back(byteOffset, firstRow);
        }

        /// Replace the index and the row count; the metadata stays.
        void setIndex(PacketIndex index, uint64_t totalRowCount) {
            packet_index_ = std::move(index);
            const_section_.row_count = totalRowCount;
        }

        /// The metadata that read() found; empty if there is none.
        const Metadata& metadata() const { return metadata_; }

        /// The same as it is stored in the file, to pass it on to another footer.
        const ByteBuffer& metadataSection() const { return metadata_section_; }

        /**
         * @brief Access to files total row count
         */
        auto& rowCount() {
            return const_section_.row_count;
        }
        
        /**
         * @brief Access to files total row count (const)
         */
        const auto& rowCount() const {
            return const_section_.row_count;
        }
        
        /// Back to a footer without packets, rows and metadata.
        void clear() { *this = FileFooter(); }

        /// Size of the footer in the file.
        size_t encodedSize() const {
            return sizeof(uint32_t) + metadata_section_.size() +   // magic
                   packet_index_.size() * sizeof(PacketIndexEntry) + sizeof(ConstSection);
        }

        /// @return false if the stream failed
        bool write(std::ostream& stream) {
            if (!stream.good()) {
                return false;
            }
            const_section_.start_offset = static_cast<uint32_t>(encodedSize());
            const uint32_t magic = metadata_section_.empty() ? FOOTER_BIDX_MAGIC : FOOTER_BID2_MAGIC;

            Checksum::Streaming checksum;
            const auto put = [&](const void* data, size_t size) {
                checksum.update(data, size);
                stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            };
            put(&magic, sizeof(magic));
            put(metadata_section_.data(), metadata_section_.size());
            put(packet_index_.data(), packet_index_.size() * sizeof(PacketIndexEntry));
            put(&const_section_, sizeof(ConstSection) - sizeof(const_section_.checksum));
            const_section_.checksum = checksum.finalize();
            put(&const_section_.checksum, sizeof(const_section_.checksum));
            return stream.good();
        }

        /// Read and verify the whole footer at the end of the stream. Moves the position of the stream.
        /// @param headerSize  FileHeader::headerSize(): all packets must lie between the header and the footer.
        ///                    0: the stream is not a whole file, so the packet offsets are not compared with it.
        /// @return false if the footer is missing or damaged in any way; it is empty then
        bool read(std::istream& stream, uint64_t headerSize = 0) {
            clear();
            try {
                if (readAndVerify(stream, headerSize)) return true;
            } catch (const std::runtime_error&) {
                // the metadata section is damaged
            }
            clear();
            return false;
        }

    private:
        bool readAndVerify(std::istream& stream, uint64_t headerSize) {
            const auto read = [&stream](void* data, size_t size) {
                stream.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
                return stream.good();
            };
            stream.seekg(0, std::ios::end);
            const std::streamoff fileSize = stream.tellg();
            stream.seekg(-static_cast<std::streamoff>(sizeof(ConstSection)), std::ios::end);
            if (!read(&const_section_, sizeof(ConstSection)) || const_section_.start_magic != FOOTER_EIDX_MAGIC) {
                return false;
            }

            // The size bounds everything below, also the memory for it, by what the file holds.
            uint32_t magic = 0;
            const uint64_t size = const_section_.start_offset;
            if (size < sizeof(magic) + sizeof(ConstSection) ||
                headerSize + size > static_cast<uint64_t>(fileSize)) {
                return false;
            }
            const uint64_t start = static_cast<uint64_t>(fileSize) - size;
            stream.seekg(static_cast<std::streamoff>(start));
            if (!read(&magic, sizeof(magic)) || !detail::isFooterMagic(magic)) {
                return false;
            }
            uint64_t left = size - sizeof(magic) - sizeof(ConstSection);
            if (magic == FOOTER_BID2_MAGIC) {
                metadata_ = Metadata::decode(
                    readSection(stream, SectionId::METADATA, MAX_METADATA_BYTES, left, metadata_section_));
                left -= metadata_section_.size();
            }
            if (left % sizeof(PacketIndexEntry) != 0) {
                return false;
            }
            packet_index_.resize(static_cast<size_t>(left / sizeof(PacketIndexEntry)));
            if (!read(packet_index_.data(), static_cast<size_t>(left))) {
                return false;
            }

            Checksum::Streaming checksum;
            checksum.update(&magic, sizeof(magic));
            checksum.update(metadata_section_);
            checksum.update(packet_index_.data(), static_cast<size_t>(left));
            checksum.update(&const_section_, sizeof(ConstSection) - sizeof(const_section_.checksum));
            if (checksum.finalize() != const_section_.checksum || !validateIndexInvariants()) {
                return false;
            }
            // The offsets increase, so the first and the last one stand for all.
            return headerSize == 0 || packet_index_.empty() ||
                   (packet_index_.front().byte_offset >= headerSize &&
                    packet_index_.back().byte_offset <= start - sizeof(PacketHeader));
        }

        PacketIndex   packet_index_;
        ConstSection  const_section_;
        ByteBuffer    metadata_section_;   // complete, as it is stored
        Metadata      metadata_;           // what read() decoded from it
    };
    
} // namespace bcsv
