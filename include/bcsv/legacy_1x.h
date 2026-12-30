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
 * @file legacy_1x.h
 * @brief Reads the short header of release 1.2 and refuses files of 1.0 and 1.1.
 *
 * Format: docs/FORMAT.md appendix A. Only FileHeader::readFromBinary() uses this; behind
 * the header a file of 1.2 is like one of 1.5.
 */

#include <array>
#include <bit>
#include <istream>
#include <utility>

#include "file_header.h"
#include "packet_header.h"

namespace bcsv::detail {

    /// Whether the first bytes of a file, read as today's fixed header, are a short one. That has no
    /// creation time: where the time has its top two bytes, which are always 0, is the column count,
    /// and at its first byte is the major version, 0 if release 1.0 was built without git.
    inline bool isShortHeader(const FileHeader::ConstSection& read, std::streamsize bytesRead) {
        return bytesRead >= 12 && read.magic == BCSV_MAGIC &&
               (read.creation_time & 0xFF) <= 1 && (read.creation_time >> 48) != 0;
    }

    /// A short header as today's: fixed part, columns and size in the file.
    struct ShortHeader {
        FileHeader::ConstSection      fixed;
        std::vector<ColumnDefinition> columns;
        size_t                        size;
    };

    /// Reads a short header from the start of the stream. The version bytes in it are not
    /// reliable, so it is one of release 1.2 if everything fits, up to what follows it.
    inline ShortHeader readShortHeader(std::istream& stream) {
        // Today's fixed header is the short one with the creation time inserted at offset 4.
        std::array<char, sizeof(FileHeader::ConstSection)> bytes{};
        stream.read(bytes.data(), 4);
        stream.read(bytes.data() + 12, 12);
        auto fixed = std::bit_cast<FileHeader::ConstSection>(bytes);
        fixed.flags &= static_cast<uint16_t>(FileFlags::ZERO_ORDER_HOLD | FileFlags::NO_FILE_INDEX | FileFlags::STREAM_MODE);
        try {
            const ByteBuffer block = readSchemaBlock(stream, fixed.column_count);
            auto columns = parseSchemaBlock(block, fixed.column_count, fixed.magic);

            // The sizes alone also fit for some files of 1.0 and 1.1. Those have no footer, packets with
            // another header and no stream mode, whose rows have no mark. A file of 1.2 that ends here
            // was cut before its first packet, and cannot be told from one of 1.0 without rows.
            PacketHeader next;
            const bool isPacket = next.read(stream);
            const auto count = stream.gcount();
            stream.clear();
            stream.seekg(-count, std::ios::cur);
            const bool fits = isPacket || next.magic == FOOTER_BIDX_MAGIC ||
                              hasFlag(static_cast<FileFlags>(fixed.flags), FileFlags::STREAM_MODE);
            if (fits && fixed.packet_size <= MAX_PACKET_SIZE) {
                return {fixed, std::move(columns), 16 + block.size()};
            }
        } catch (const std::runtime_error&) {
            // Refused below: the reason would describe a format that the file probably does not have.
        }
        throw IncompatibleVersionError(
            "Incompatible file version: the file was written by bcsv 1.0 or 1.1, whose file format is not "
            "supported, or it is a damaged file of bcsv 1.2. Read it with the release that wrote it.");
    }

} // namespace bcsv::detail
