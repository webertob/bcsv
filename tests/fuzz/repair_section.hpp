/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file repair_section.hpp  For fuzz targets: without a right checksum nothing behind it would be reached. */

#include <bcsv/checksum.hpp>
#include <bcsv/section.h>

#include <cstdint>
#include <cstring>
#include <string>

/// Makes the checksum of the section at `at` right, if the section lies in `file`.
/// Returns the offset behind the section, or the size of the file.
inline size_t repairSection(std::string& file, size_t at) {
    using bcsv::detail::SectionHead;
    uint32_t stored = 0;
    if (at > file.size() || file.size() - at < SectionHead::SIZE) return file.size();
    std::memcpy(&stored, &file[at + 8], sizeof(stored));
    const size_t rest = file.size() - at - SectionHead::SIZE;
    if (rest < SectionHead::CHECKSUM_SIZE || stored > rest - SectionHead::CHECKSUM_SIZE) return file.size();
    const size_t hashed = SectionHead::SIZE + stored;
    const auto checksum = bcsv::Checksum::compute(&file[at], hashed);
    std::memcpy(&file[at + hashed], &checksum, sizeof(checksum));
    return at + hashed + sizeof(checksum);
}
