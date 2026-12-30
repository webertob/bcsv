/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file header_fuzz.cpp
 * @brief Fuzzes the file header, today's and the short one of release 1.2: no crash, bounded
 *        memory, and what is accepted lies inside the input and can be written and read again.
 *
 * Useful corpus: the files of tests/golden/data/, cut to 4096 bytes by -max_len.
 */

#include "repair_section.hpp"

#include <bcsv/bcsv.h>

#include <cstdlib>
#include <sstream>

using namespace bcsv;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

/// Makes the checksums right: those of the sections that the flags announce, and the one of the header.
void repairChecksums(std::string& file) {
    if (file.size() < FileHeader::FIXED_HEADER_SIZE) return;
    FileHeader::ConstSection fixed;
    std::memcpy(&fixed, file.data(), sizeof(fixed));
    const auto flags = static_cast<FileFlags>(fixed.flags);
    size_t end = sizeof(fixed);
    if (detail::hasFlag(flags, FileFlags::SCHEMA_SECTION)) {
        end = repairSection(file, end);
    } else {
        const size_t lengths = end + fixed.column_count;
        end = lengths + 2 * size_t{fixed.column_count};
        for (size_t i = 0; end <= file.size() && i < fixed.column_count; ++i) {
            uint16_t length;
            std::memcpy(&length, &file[lengths + 2 * i], sizeof(length));
            end += length;
        }
    }
    if (detail::hasFlag(flags, FileFlags::HEADER_METADATA)) end = repairSection(file, end);
    if (end > file.size() || file.size() - end < sizeof(Checksum::hash32_t)) return;
    const auto checksum = Checksum::compute32(file.data(), end);
    if (fixed.magic == BCSV_MAGIC_1_6) std::memcpy(&file[end], &checksum, sizeof(checksum));
}

std::string textOf(const Metadata& metadata) {
    ByteBuffer payload;
    if (!metadata.empty()) metadata.encode(payload);
    return {reinterpret_cast<const char*>(payload.data()), payload.size()};
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::string file(reinterpret_cast<const char*>(data), size);
    repairChecksums(file);
    std::istringstream in(file, std::ios::binary);
    FileHeader header;
    Layout layout;
    try {
        header.readFromBinary(in, layout);
    } catch (const std::runtime_error&) {
        require(layout.columnCount() == 0 && header.metadata().empty());
        return 0;
    }
    require(header.headerSize() <= size);
    require(static_cast<size_t>(in.tellg()) == header.headerSize());

    std::stringstream copy(std::ios::in | std::ios::out | std::ios::binary);
    try {
        header.writeToBinary(copy, layout);
    } catch (const std::runtime_error&) {
        // A file up to 1.5 may have flags that one of today must not have, and Layout
        // makes duplicate names unique, which can exceed the limit.
        require(header.getMagic() == BCSV_MAGIC || layout.columnCount() > 1);
        return 0;
    }
    FileHeader again;
    Layout sameLayout;
    again.readFromBinary(copy, sameLayout);
    // The writer decides anew whether the schema is a section.
    const auto flags = [](const FileHeader& h) { return h.getFlags() & ~FileFlags::SCHEMA_SECTION; };
    require(sameLayout.columnTypes() == layout.columnTypes() && flags(again) == flags(header));
    require(textOf(again.metadata()) == textOf(header.metadata()));
    for (size_t i = 0; i < layout.columnCount(); ++i) require(sameLayout.columnName(i) == layout.columnName(i));
    return 0;
}
