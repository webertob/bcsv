/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file header_bytes.hpp  Changes the header of a file so that its checksum is right again. */

#include "corruption.hpp"

#include <bcsv/bcsv.h>

#include <sstream>
#include <string>

namespace bcsv_test {

/// Offset of the header checksum in a file of 1.6, found by the sizes in the header (docs/FORMAT.md 3).
inline size_t headerChecksumOffset(const corrupt::Bytes& file) {
    using corrupt::loadLE;
    constexpr size_t FIXED = bcsv::FileHeader::FIXED_HEADER_SIZE;
    const auto flags = static_cast<bcsv::FileFlags>(loadLE(file, 16, 2));
    const auto behindSection = [&](size_t at) { return at + 12 + loadLE(file, at + 8, 4) + 8; };
    size_t end = FIXED;
    if (bcsv::detail::hasFlag(flags, bcsv::FileFlags::SCHEMA_SECTION)) {
        end = behindSection(end);
    } else {
        const size_t columns = loadLE(file, 18, 2);
        end += 3 * columns;
        for (size_t i = 0; i < columns; ++i) end += loadLE(file, FIXED + columns + 2 * i, 2);
    }
    return bcsv::detail::hasFlag(flags, bcsv::FileFlags::HEADER_METADATA) ? behindSection(end) : end;
}

/// The file with a right header checksum.
inline corrupt::Bytes withHeaderChecksum(corrupt::Bytes file) {
    const size_t at = headerChecksumOffset(file);
    return corrupt::storeLE(file, at, 4, bcsv::Checksum::compute32(file.data(), at));
}

/// A file without 1.6 features as a program of 1.5 would have written it: other magic and
/// version, no header checksum, and so other packet offsets in the footer.
inline corrupt::Bytes asFileOf1_5(corrupt::Bytes file) {
    const auto checksum = file.begin() + static_cast<std::ptrdiff_t>(headerChecksumOffset(file));
    file.erase(checksum, checksum + 4);
    file[3] = 'V';
    file[13] = 5;

    std::istringstream is(std::string(file.begin(), file.end()), std::ios::binary);
    bcsv::FileFooter footer;
    if (!footer.read(is)) return file;   // stream mode, or no footer
    file.resize(file.size() - footer.encodedSize());
    bcsv::PacketIndex index = footer.packetIndex();
    for (auto& packet : index) packet.byte_offset -= 4;
    footer.setIndex(index, footer.rowCount());
    std::ostringstream os(std::ios::binary);
    footer.write(os);
    for (const char c : os.str()) file.push_back(static_cast<uint8_t>(c));
    return file;
}

}  // namespace bcsv_test
