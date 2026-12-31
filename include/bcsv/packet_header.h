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
#include <array>
#include <bit>
#include <cstring>
#include <iosfwd>
#include <istream>
#include <ostream>
#include "bcsv/definitions.h"
#include "xxHash-0.8.3/xxhash.h"

namespace bcsv {

    /**
     * @brief Packet header for BCSV v1.3.0 streaming compression format
     * 
     * This structure represents the 16-byte header at the start of each data packet
     * in v1.3.0 files using streaming LZ4 compression. The header provides:
     * - Packet identification via magic number
     * - Row indexing for random access
     * - Compact header checksum for header-only validation
     * 
     * Memory Layout (16 bytes):
     * ```
     * Offset | Size | Field                  | Description
     * -------|------|------------------------|----------------------------------------
     *   0    |  4   | magic[4]               | PCKT_MAGIC (0x50 0x4B 0x43 0x54 on disk)
     *   4    |  8   | firstRowIndex          | Absolute row index (0-based, file-wide)
     *  12    |  4   | headerChecksum         | xxHash32 of bytes 0-12 (magic + firstRowIndex)
     * 
     * @note All multi-byte fields use little-endian byte ordering
     * @note Row count for packet = nextPacket.firstRowIndex - currentPacket.firstRowIndex
     * @note For last packet, row count from FileFooter or scanning payload
     */
    #pragma pack(push, 1)
    struct PacketHeader {
        
        uint32_t magic;           ///< Magic number: PCKT_MAGIC (0x50 0x4B 0x43 0x54 on disk)
        uint64_t first_row_index; ///< Absolute row index (0-based, file-wide)
        uint32_t checksum;        ///< xxHash32 of bytes 0-11 (magic + first_row_index)
        
        /**
         * @brief Default constructor - initializes to invalid state
         */
        PacketHeader() 
            : magic(PCKT_MAGIC)
            , first_row_index(0)
            , checksum(0)
        {}
        
        /**
         * @brief Construct packet header with specified values
         * @param firstRow Absolute row index (0-based, file-wide)
         */
        PacketHeader(uint64_t firstRow)
            : magic(PCKT_MAGIC)
            , first_row_index(firstRow)
            , checksum(0)
        {
            updateChecksum();
        }
        
        /**
         * @brief Validate magic number
         * @return true if magic number matches PCKT_MAGIC
         */
        bool isValidMagic() const {
            return magic == PCKT_MAGIC;
        }
        
        /**
         * @brief Calculate and update the header checksum
         * 
         * Calculates xxHash32 of the first bytes (magic + firstRowIndex)
         * and stores it in the headerChecksum field.
         */
        void updateChecksum() {
            // Calculate xxHash32 of bytes 0-11 (all fields except checksum)
            checksum = XXH32(this, sizeof(PacketHeader)-sizeof(checksum), 0);
        }
        
        /**
         * @brief Validate the header checksum
         * @return true if calculated checksum matches stored checksum
         */
        bool validateChecksum() const {
            uint32_t calculated = XXH32(this, sizeof(PacketHeader)-sizeof(checksum), 0);
            return calculated == checksum;
        }
        
        /**
         * @brief Validate header integrity (magic + checksum)
         * @return true if both magic number and checksum are valid
         */
        bool validate() const {
            return isValidMagic() && validateChecksum();
        }
        
        /**
         * @brief Read packet header from binary stream
         * @param stream Input stream to read from
         * @return true if read successful and header is valid
         */
        bool read(std::istream& stream) {
            std::array<std::byte, sizeof(PacketHeader)> raw{};
            stream.read(reinterpret_cast<char*>(raw.data()), raw.size());
            if (stream.gcount() != static_cast<std::streamsize>(raw.size())) {
                return false;
            }

            *this = std::bit_cast<PacketHeader>(raw);
            
            if (!isValidMagic()) {
                return false;
            }
            
            if (!validateChecksum()) {
                return false;
            }
            
            return true;
        }
        
        /**
         * @brief Write packet header to binary stream
         * @param stream Output stream to write to
         * @param firstRow Absolute row index (0-based, file-wide)
         * @return true if write successful
         */
        static bool write(std::ostream& stream, uint64_t firstRow) {
            PacketHeader header(firstRow);
            const auto raw = std::bit_cast<std::array<std::byte, sizeof(PacketHeader)>>(header);
            stream.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
            return stream.good();
        }
    };
    #pragma pack(pop)
    static_assert(sizeof(PacketHeader) == 16, "PacketHeader must be exactly 16 bytes");

    /**
     * @brief What walking one packet's framing found (see scanPackets()).
     *
     * Each packet codec walks its own framing (FileCodecPacket001::scanPacket,
     * FileCodecPacketBatch001::scanPacket); the stream is positioned just
     * after the PacketHeader. Offsets are absolute file offsets.
     */
    struct PacketScan {
        bool        complete = false;  ///< every byte present, terminator found, checksum verified (or not checked, see counted)
        bool        truncated = false; ///< not complete because the file ends inside it (otherwise: damaged)
        bool        counted  = false;  ///< rows holds the packet's row count (false: batch packet hopped without decompressing)
        bool        only_size_wrong = false; ///< damaged, but all there: a size, the length of a row or the terminator is wrong
        uint64_t    rows     = 0;      ///< complete: rows in the packet; incomplete: complete rows before the cut (row-framed codecs only)
        uint64_t    end      = 0;      ///< complete: offset just past the packet; incomplete: offset just past the last complete row
        const char* error    = nullptr;///< why the packet is not complete
    };

} // namespace bcsv
