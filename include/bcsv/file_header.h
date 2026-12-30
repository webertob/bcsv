/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include <string>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <cstdint>

#include "definitions.h"
#include "layout.h"

namespace bcsv {
    // Forward declarations
    class Layout;
    template<typename... ColumnTypes>
    class LayoutStatic;

    namespace detail {
        /// FileHeader::readFromBinary() on a file of a version this library must not read.
        struct IncompatibleVersionError : std::runtime_error {
            using std::runtime_error::runtime_error;
        };
    }

    /**
     * @brief The file header: 24 fixed bytes, then the names and types of the columns.
     *
     * The format is described in docs/FORMAT.md, sections 2 and 3.
     */
    class FileHeader {
    public:
        /**
         * @brief Fixed-size header structure with controlled memory layout
         * 
         * This structure represents the first 24 bytes of every BCSV file.
         * The #pragma pack directive ensures no padding is inserted between
         * fields, guaranteeing consistent binary layout across platforms.
         * 
         * @note The structure is exactly 24 bytes as verified by static_assert
         * @note All multi-byte fields use little-endian byte ordering
         */
        #pragma pack(push, 1)
        struct ConstSection {
            uint32_t magic;             ///< BCSV_MAGIC_1_6, or BCSV_MAGIC in files up to 1.5
            uint64_t creation_time;     ///< File creation time (Unix epoch seconds, 0 = unknown)
            uint8_t  version_major;     ///< Major version number (0-255)
            uint8_t  version_minor;     ///< Minor version number (0-255)
            uint8_t  version_patch;     ///< Patch version number (0-255)
            uint8_t  compression_level; ///< Compression level (0=none, 1-9=LZ4 levels)
            uint16_t flags;             ///< Feature flags bitfield
            uint16_t column_count;      ///< Number of columns in the file
            uint32_t packet_size;       ///< Packet size in bytes used for compression
        };
        #pragma pack(pop)
        static_assert(sizeof(ConstSection) == 24, "BinaryHeader must be exactly 24 bytes");

        /**
         * @brief File format constants and limits
         */
        static constexpr size_t FIXED_HEADER_SIZE  = sizeof(ConstSection);  ///< Size of fixed header: 24 bytes
        static constexpr size_t COLUMN_TYPE_SIZE   = sizeof(uint8_t);       ///< Size per column type: 1 byte  
        static constexpr size_t COLUMN_LENGTH_SIZE = sizeof(uint16_t);      ///< Size per name length: 2 bytes
        
        // Constructors
        FileHeader(size_t columnCount = 0, size_t compressionLevel = 9);
        ~FileHeader() = default;

        // Version management
        std::string versionString() const               { return    std::to_string(const_section_.version_major) + "." + 
                                                                    std::to_string(const_section_.version_minor) + "." + 
                                                                    std::to_string(const_section_.version_patch); }
        uint8_t     versionMajor() const                { return const_section_.version_major; }
        uint8_t     versionMinor() const                { return const_section_.version_minor; }
        uint8_t     versionPatch() const                { return const_section_.version_patch; }

        // Creation time management
        void        setCreationTime(uint64_t epochSeconds) { const_section_.creation_time = epochSeconds; }
        uint64_t    getCreationTime() const             { return const_section_.creation_time; }

        // Compression management
        void        setCompressionLevel(size_t level)   { const_section_.compression_level = (level > 9) ? 9 : static_cast<uint8_t>(level); }
        uint8_t     getCompressionLevel() const         { return const_section_.compression_level; }

        // Packet size management
        void        setPacketSize(size_t packetSize)    { const_section_.packet_size = static_cast<uint32_t>(packetSize); }
        uint32_t    getPacketSize() const               { return const_section_.packet_size; }

        // Flags management
        void        clearFlag(FileFlags flag)           { setFlag(flag, false); }
        bool        hasFlag(FileFlags flag) const       { return (getFlags() & flag) != FileFlags::NONE; }
        FileFlags   getFlags() const                    { return static_cast<FileFlags>(const_section_.flags); }
        void        setFlags(FileFlags flags)           { const_section_.flags = static_cast<uint16_t>(flags); }
        void        setFlag(FileFlags flag, bool value);

        // Magic number validation
        bool        isValidMagic() const                { return const_section_.magic == BCSV_MAGIC || const_section_.magic == BCSV_MAGIC_1_6; }
        uint32_t    getMagic() const                    { return const_section_.magic; }

        /// File-format version compatibility (VERSIONING.md Rules A/B):
        /// major must match exactly, minor must be <= ours.  Patch is free.
        bool        isVersionCompatible() const {
            return const_section_.version_major == static_cast<uint8_t>(version::MAJOR) &&
                   const_section_.version_minor <= static_cast<uint8_t>(version::MINOR);
        }

        /**
         * @brief Binary I/O operations for complete file headers
         * 
         * These methods handle serialization and deserialization of the complete
         * file header including both the fixed-size portion and variable-length
         * column schema information.
         */
        
        /**
         * @brief Calculate total binary size of header including column schema
         * @param columnLayout The column layout to include in size calculation
         * @return Total size in bytes needed for complete header
         */
        template<LayoutConcept LayoutType>
        static size_t getBinarySize(const LayoutType& layout);

        /**
         * @brief Read complete header from binary stream
         * @param stream Input stream to read from
         * @param columnLayout Column layout to populate from stream
         * @throws std::runtime_error on error or invalid data; a file of an incompatible
         *         version is refused before anything behind the fixed header is read
         */
        void readFromBinary(std::istream& stream, Layout& columnLayout);

        /**
         * @brief Read complete header from binary stream
         * @param stream Input stream to read from
         * @param columnLayout Column layout to validate and populate from stream
         * @throws std::runtime_error on error or invalid data
         */
        template<typename... ColumnTypes>
        void readFromBinary(std::istream& stream, LayoutStatic<ColumnTypes...>& columnLayout);
        
        /**
         * @brief Write complete header to binary stream, always with the magic and version of this library
         * @param stream Output stream to write to
         * @param columnLayout Column layout to serialize with header
         * @throws std::runtime_error on invalid flags (before anything is written) or write error
         */
        template<LayoutConcept LayoutType>
        void writeToBinary(std::ostream& stream, const LayoutType& columnLayout);

        /**
         * @brief Print detailed binary layout information for debugging
         * @param columnLayout Column layout to analyze
         */
        template<LayoutConcept LayoutType>
        void printBinaryLayout(const LayoutType& columnLayout) const;

    private:
        static constexpr size_t SHORT_HEADER_SIZE = 12;   ///< Fixed header of releases 1.0-1.2, no longer read

        /// Sets magic and version to those of this library.
        void stampVersion();
        /// Reads the 24 fixed bytes and makes the checks of docs/FORMAT.md 2.1.
        void readFixedHeader(std::istream& stream);
        /// Magic and version gate. Uses only the magic and the version bytes, which newer
        /// versions keep in place; the rest of a newer header may mean anything.
        void requireReadable() const;
        void refuseShortHeader() const;

        ConstSection const_section_;
    };

} // namespace bcsv
