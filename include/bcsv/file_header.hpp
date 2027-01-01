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
 * @file file_header.hpp
 * @brief Binary CSV (BCSV) Library - FileHeader implementations
 */

#include <cstring>
#include <ctime>
#include <type_traits>
#include <utility>
#include "checksum.hpp"
#include "file_header.h"
#include "legacy_1x.h"
#include "section.h"

namespace bcsv {

    inline FileHeader::FileHeader(size_t columnCount, size_t compressionLevel) {
        stampVersion();
        const_section_.creation_time = static_cast<uint64_t>(std::time(nullptr));
        const_section_.compression_level = static_cast<uint8_t>(compressionLevel <= 9 ? compressionLevel : 9); // Clamp to 0-9
        const_section_.flags = 0;
        const_section_.column_count = static_cast<uint16_t>(columnCount <= MAX_COLUMN_COUNT ? columnCount : MAX_COLUMN_COUNT);
        const_section_.packet_size  = 8 * 1024 * 1024;  // Default 8MB packet size
    }

    inline void FileHeader::stampVersion() {
        const_section_.magic = BCSV_MAGIC_1_6;
        const_section_.version_major = static_cast<uint8_t>(version::MAJOR);
        const_section_.version_minor = static_cast<uint8_t>(version::MINOR);
        const_section_.version_patch = static_cast<uint8_t>(version::PATCH);
    }

    inline void FileHeader::setFlag(FileFlags flag, bool value) {
        if (value) {
            const_section_.flags |= static_cast<uint16_t>(flag);
        } else {
            const_section_.flags &= ~static_cast<uint16_t>(flag);
        }
    }

    inline void FileHeader::requireReadable() const {
        if (!isValidMagic()) {
            throw std::runtime_error("Invalid magic number in BCSV header: this is not a BCSV file");
        }
        const bool magic_1_6   = const_section_.magic == BCSV_MAGIC_1_6;
        const bool version_1_6 = versionMajor() > 1 || (versionMajor() == 1 && versionMinor() >= 6);
        if (versionMajor() == 0 || version_1_6 != magic_1_6) {
            throw std::runtime_error(std::string("Damaged BCSV header: the magic number ") +
                                     (magic_1_6 ? "BCS1" : "BCSV") + " does not fit version " + versionString());
        }
        if (!isVersionCompatible()) {
            const std::string fileVersion = std::to_string(versionMajor()) + "." + std::to_string(versionMinor());
            throw detail::IncompatibleVersionError(
                "Incompatible file version: " + fileVersion +
                " (Expected: " + std::to_string(version::MAJOR) + "." + std::to_string(version::MINOR) +
                " or earlier). The file was written by bcsv " + versionString() + ", this is bcsv " + getVersion() +
                "; upgrade bcsv to " + fileVersion + " or later to read it.");
        }
    }

    namespace detail {
        inline void validateHeaderPacketSize(uint32_t packetSize) {
            // 0 is allowed for stream-mode files.
            if (packetSize > MAX_PACKET_SIZE) {
                throw std::runtime_error("Invalid packet size in BCSV header: " +
                                         std::to_string(packetSize) +
                                         " (maximum: " + std::to_string(MAX_PACKET_SIZE) + ")");
            }
        }

        inline void requireNameBytes(size_t nameBytes) {
            if (nameBytes > MAX_HEADER_NAME_BYTES) {
                throw std::runtime_error("Cumulative column-name size (" + std::to_string(nameBytes) +
                                         ") exceeds maximum (" + std::to_string(MAX_HEADER_NAME_BYTES) + ")");
            }
        }

        /// Where the names start in a schema block; before them are the types and the name lengths.
        constexpr size_t schemaNamesOffset(size_t columnCount) {
            return columnCount * (sizeof(ColumnType) + sizeof(uint16_t));
        }

        inline uint16_t schemaNameLength(std::span<const std::byte> block, size_t columnCount, size_t column) {
            uint16_t length;
            std::memcpy(&length, &block[columnCount + column * sizeof(length)], sizeof(length));
            return length;
        }

        inline size_t schemaNameBytes(std::span<const std::byte> block, size_t columnCount) {
            size_t total = 0;
            for (size_t i = 0; i < columnCount; ++i) total += schemaNameLength(block, columnCount, i);
            requireNameBytes(total);
            return total;
        }

        /// Number of bytes from the position of the stream to its end.
        inline uint64_t bytesLeft(std::istream& stream) {
            const auto position = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(position);
            return stream.good() ? static_cast<uint64_t>(end - position) : 0;
        }

        /// Whether the stream holds `count` more bytes. Those in its buffer cost no seek.
        inline bool hasBytes(std::istream& stream, size_t count) {
            return std::cmp_less_equal(count, stream.rdbuf()->in_avail()) || count <= bytesLeft(stream);
        }

        inline ByteBuffer readSchemaBlock(std::istream& stream, size_t columnCount) {
            const auto read = [&](std::byte* to, size_t count) {
                stream.read(reinterpret_cast<char*>(to), static_cast<std::streamsize>(count));
                return std::cmp_equal(stream.gcount(), count);
            };
            const size_t namesAt = schemaNamesOffset(columnCount);
            ByteBuffer block(namesAt);
            if (!read(block.data(), namesAt)) {
                throw std::runtime_error("Failed to read column types and name lengths: the file ends inside its header");
            }
            const size_t nameBytes = schemaNameBytes(block, columnCount);
            if (hasBytes(stream, nameBytes)) {
                block.resize(namesAt + nameBytes);
                if (read(block.data() + namesAt, nameBytes)) return block;
            }
            throw std::runtime_error("Failed to read column names: the file ends inside its header");
        }

        inline std::vector<ColumnDefinition> parseSchemaBlock(std::span<const std::byte> block, size_t columnCount, uint32_t magic) {
            const size_t namesAt = schemaNamesOffset(columnCount);
            if (block.size() < namesAt || block.size() - namesAt != schemaNameBytes(block, columnCount)) {
                throw std::runtime_error("Invalid schema: its size does not fit the column count and the name lengths");
            }
            std::vector<ColumnDefinition> columns;
            columns.reserve(columnCount);
            const char* name = reinterpret_cast<const char*>(block.data()) + namesAt;
            for (size_t i = 0; i < columnCount; ++i) {
                const auto type = static_cast<ColumnType>(block[i]);
                requireKnownType(type, i, magic);
                const uint16_t length = schemaNameLength(block, columnCount, i);
                columns.emplace_back(std::string_view(name, length), type);
                if (length == 0) columns.back().name = "Column_" + std::to_string(i);
                name += length;
            }
            return columns;
        }

        /// The schema block of `layout`. Throws rather than build one that parseSchemaBlock() refuses.
        template<LayoutConcept LayoutType>
        ByteBuffer encodeSchemaBlock(const LayoutType& layout) {
            const size_t columnCount = layout.columnCount();
            const size_t namesAt = schemaNamesOffset(columnCount);
            size_t nameBytes = 0;
            for (size_t i = 0; i < columnCount; ++i) {
                const size_t length = layout.columnName(i).length();
                if (length > MAX_STRING_LENGTH) {
                    throw std::runtime_error("Column name length (" + std::to_string(length) +
                                             ") exceeds maximum (" + std::to_string(MAX_STRING_LENGTH) +
                                             ") at index " + std::to_string(i));
                }
                nameBytes += length;
            }
            requireNameBytes(nameBytes);

            ByteBuffer block(namesAt + nameBytes);
            std::byte* name = block.data() + namesAt;
            for (size_t i = 0; i < columnCount; ++i) {
                block[i] = static_cast<std::byte>(layout.columnType(i));
                const std::string& text = layout.columnName(i);
                const uint16_t length = static_cast<uint16_t>(text.length());
                std::memcpy(&block[columnCount + i * sizeof(length)], &length, sizeof(length));
                std::memcpy(name, text.data(), length);
                name += length;
            }
            return block;
        }

        inline void appendMetadataSection(const Metadata& metadata, ByteBuffer& out) {
            if (metadata.empty()) return;
            ByteBuffer payload;
            metadata.encode(payload);
            encodeSection(SectionId::METADATA, payload, out);
        }
    } // namespace detail

    inline std::vector<ColumnDefinition> FileHeader::readHeader(std::istream& stream, bool ignoreDamage) {
        metadata_ = {};
        stream.read(reinterpret_cast<char*>(&const_section_), sizeof(const_section_));
        if (const auto count = stream.gcount(); detail::isShortHeader(const_section_, count)) {
            stream.clear();
            stream.seekg(-count, std::ios::cur);
            detail::ShortHeader old = detail::readShortHeader(stream);
            const_section_ = old.fixed;
            header_size_ = old.size;
            return std::move(old.columns);
        }
        if (!stream.good()) {
            throw std::runtime_error("Failed to read BCSV header from stream");
        }
        requireReadable();
        if (const_section_.magic == BCSV_MAGIC_1_6) {
            detail::validateFlags(getCompressionLevel(), getFlags());
        } else {
            setFlags(getFlags() & detail::FILE_FLAGS_1_5);
        }
        detail::validateHeaderPacketSize(const_section_.packet_size);

        // All bytes first: their sizes are checked while they are read, their content after the checksum.
        const size_t columnCount = const_section_.column_count;
        const bool compressed = hasFlag(FileFlags::SCHEMA_SECTION);
        ByteBuffer schema = compressed
            ? detail::readSection(stream, detail::SectionId::SCHEMA, detail::schemaNamesOffset(columnCount) + MAX_HEADER_NAME_BYTES,
                          detail::bytesLeft(stream))
            : detail::readSchemaBlock(stream, columnCount);
        ByteBuffer metadata;
        if (hasFlag(FileFlags::HEADER_METADATA)) {
            metadata = detail::readSection(stream, detail::SectionId::METADATA, MAX_METADATA_BYTES, detail::bytesLeft(stream));
        }
        header_size_ = sizeof(const_section_) + schema.size() + metadata.size();
        if (const_section_.magic == BCSV_MAGIC_1_6) {
            Checksum::hash32_t stored = 0;
            stream.read(reinterpret_cast<char*>(&stored), sizeof(stored));
            if (!stream.good()) {
                throw std::runtime_error("Failed to read the header checksum: the file ends inside its header");
            }
            header_size_ += sizeof(stored);
            const auto fixed = std::as_bytes(std::span(&const_section_, 1));
            ByteBuffer bytes(fixed.begin(), fixed.end());
            bytes.insert(bytes.end(), schema.begin(), schema.end());
            bytes.insert(bytes.end(), metadata.begin(), metadata.end());
            if (stored != Checksum::compute32(bytes.data(), bytes.size()) && !ignoreDamage) {
                throw std::runtime_error(
                    "Header checksum failed: the file header is damaged. bcsvRepair --ignore-header-checksum "
                    "can copy the rows, but column names, types and so the values may be wrong");
            }
        }

        if (compressed) schema = detail::decodeSection(schema, detail::SectionId::SCHEMA);
        auto columns = detail::parseSchemaBlock(schema, columnCount, const_section_.magic);
        if (!metadata.empty()) {
            try {
                metadata_ = Metadata::decode(detail::decodeSection(metadata, detail::SectionId::METADATA));
            } catch (const std::runtime_error&) {
                if (!ignoreDamage) throw;
            }
        }
        return columns;
    }

    template<LayoutConcept LayoutType>
    void FileHeader::readFromBinary(std::istream& stream, LayoutType& layout, bool ignoreDamage) {
        if constexpr (std::is_same_v<LayoutType, Layout>) {
            layout.clear();
            layout.setColumns(readHeader(stream, ignoreDamage));
        } else {
            const auto columns = readHeader(stream, ignoreDamage);
            if (columns.size() != layout.columnCount()) {
                throw std::runtime_error("Column count mismatch. Static layout expects " +
                                         std::to_string(layout.columnCount()) + " columns, but binary has " +
                                         std::to_string(columns.size()) + " columns");
            }
            std::vector<std::string> names;
            names.reserve(columns.size());
            for (size_t i = 0; i < columns.size(); ++i) {
                if (columns[i].type != layout.columnType(i)) {
                    throw std::runtime_error("Column type mismatch at index " + std::to_string(i) +
                                             ". Static layout expects " + std::string(toString(layout.columnType(i))) +
                                             ", but binary has " + std::string(toString(columns[i].type)));
                }
                names.push_back(columns[i].name);
            }
            layout.setColumnNames(names);
        }
    }

    template<LayoutConcept LayoutType>
    void FileHeader::writeToBinary(std::ostream& stream, const LayoutType& layout) {
        const ByteBuffer block = detail::encodeSchemaBlock(layout);
        ByteBuffer bytes(sizeof(const_section_));   // filled in last, when the flags are known
        detail::encodeSection(detail::SectionId::SCHEMA, block, bytes);
        const bool useSection = bytes.size() < sizeof(const_section_) + block.size();
        if (!useSection) {
            bytes.resize(sizeof(const_section_));
            bytes.insert(bytes.end(), block.begin(), block.end());
        }
        detail::appendMetadataSection(metadata_, bytes);

        setFlag(FileFlags::SCHEMA_SECTION, useSection);
        setFlag(FileFlags::HEADER_METADATA, !metadata_.empty());
        detail::validateFlags(getCompressionLevel(), getFlags());
        stampVersion();
        const_section_.column_count = static_cast<uint16_t>(layout.columnCount());
        std::memcpy(bytes.data(), &const_section_, sizeof(const_section_));
        const auto checksum = Checksum::compute32(bytes.data(), bytes.size());
        const auto tail = std::as_bytes(std::span(&checksum, 1));
        bytes.insert(bytes.end(), tail.begin(), tail.end());
        header_size_ = bytes.size();

        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!stream.good()) {
            throw std::runtime_error("Failed to write BCSV header to stream");
        }
    }

} // namespace bcsv
