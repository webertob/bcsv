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
#include <span>
#include <stdexcept>
#include <cstdint>
#include <utility>
#include <vector>

#include "byte_buffer.h"
#include "definitions.h"
#include "layout.h"
#include "metadata.h"

namespace bcsv {
    namespace detail {
        /// FileHeader::readFromBinary() on a file of a version this library must not read.
        struct IncompatibleVersionError : std::runtime_error {
            using std::runtime_error::runtime_error;
        };

        /// Reads the bytes of a plain schema block (docs/FORMAT.md 3).
        ByteBuffer readSchemaBlock(std::istream& stream, size_t columnCount);

        /// Parses a schema block, which must have exactly the size that its name lengths state.
        /// @param magic  of the file: decides which column types there are
        std::vector<ColumnDefinition> parseSchemaBlock(std::span<const std::byte> block, size_t columnCount, uint32_t magic);

        /// Appends a METADATA section, or nothing if there is no metadata.
        void appendMetadataSection(const Metadata& metadata, ByteBuffer& out);
    }

    /**
     * @brief The file header: 24 fixed bytes, the names and types of the columns, the header metadata, a checksum.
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
            uint8_t  compression_level; ///< Compression level (0=none, 1-9; meaning depends on the file codec)
            uint16_t flags;             ///< Feature flags bitfield
            uint16_t column_count;      ///< Number of columns in the file
            uint32_t packet_size;       ///< Packet size in bytes used for compression
        };
        #pragma pack(pop)
        static_assert(sizeof(ConstSection) == 24, "BinaryHeader must be exactly 24 bytes");

        static constexpr size_t FIXED_HEADER_SIZE  = sizeof(ConstSection);  ///< Size of fixed header: 24 bytes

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

        /// All pairs, with the reserved ones. Replaced by readFromBinary().
        const Metadata& metadata() const                { return metadata_; }
        void        setMetadata(Metadata metadata)      { metadata_ = std::move(metadata); }

        /// Size of the whole header, which is the offset of the first packet, or of the first
        /// row of a stream-mode file. Valid after readFromBinary() or writeToBinary().
        size_t      headerSize() const                  { return header_size_; }

        /**
         * @brief Read the header; the stream is then at the first packet or row
         * @param layout  Layout: gets the columns of the file, or none if reading fails.
         *                LayoutStatic: must have the column types of the file and gets its names.
         * @param ignoreDamage  Only for bcsvRepair, to save the rows: accept a wrong checksum, after
         *                which any field can be wrong, and leave out metadata that is damaged.
         * @throws std::runtime_error on error or invalid data; a file of a newer
         *         version is refused before anything behind the fixed header is read
         */
        template<LayoutConcept LayoutType>
        void readFromBinary(std::istream& stream, LayoutType& layout, bool ignoreDamage = false);

        /**
         * @brief Write the header, always with the magic and version of this library
         *
         * Sets the flags SCHEMA_SECTION, if that makes the header smaller, and HEADER_METADATA.
         * @throws std::runtime_error on invalid flags or column names (before anything is written) or write error
         */
        template<LayoutConcept LayoutType>
        void writeToBinary(std::ostream& stream, const LayoutType& layout);

    private:
        /// Sets magic and version to those of this library.
        void stampVersion();
        /// Reads the whole header, with the checks of docs/FORMAT.md 2.1 before the schema.
        std::vector<ColumnDefinition> readHeader(std::istream& stream, bool ignoreDamage);
        /// Magic and version gate. Uses only the magic and the version bytes, which newer
        /// versions keep in place; the rest of a newer header may mean anything.
        void requireReadable() const;

        ConstSection const_section_;
        Metadata     metadata_;
        size_t       header_size_ = 0;
    };

} // namespace bcsv
