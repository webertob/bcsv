/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file footer_fuzz.cpp
 * @brief Fuzzes the footer: no crash, bounded memory, and what is accepted is written again with the same bytes.
 *
 * An input is a footer without its trailer, followed by the row count. The target adds the rest of
 * the trailer and puts the footer behind room for a header and one packet.
 */

#include "repair_section.hpp"

#include <bcsv/bcsv.h>

#include <cstdlib>
#include <sstream>

using namespace bcsv;

namespace {

constexpr size_t HEADER_SIZE = FileHeader::FIXED_HEADER_SIZE, FOOTER_AT = HEADER_SIZE + 4096;

void require(bool ok) {
    if (!ok) std::abort();
}

void check(const std::string& file, size_t headerSize) {
    std::istringstream in(file, std::ios::binary);
    FileFooter footer;
    if (!footer.read(in, headerSize)) {
        require(footer.packetIndex().empty() && footer.rowCount() == 0 && footer.metadata().empty() && footer.metadataSection().empty());
        return;
    }
    std::ostringstream again(std::ios::binary);
    require(footer.write(again));
    require(again.str().size() == footer.encodedSize() && file.ends_with(again.str()));
    if (headerSize > 0) {
        for (const auto& packet : footer.packetIndex()) {
            require(packet.byte_offset >= headerSize && packet.byte_offset + sizeof(PacketHeader) <= file.size() - footer.encodedSize());
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string input(reinterpret_cast<const char*>(data), size);
    check(input, 0);

    uint64_t rows = 0;
    if (size < sizeof(rows)) return 0;
    const size_t body = size - sizeof(rows);
    std::memcpy(&rows, input.data() + body, sizeof(rows));
    std::string file(FOOTER_AT, '\0');
    file.append(input, 0, body);
    repairSection(file, FOOTER_AT + sizeof(FOOTER_BID2_MAGIC));

    FileFooter::ConstSection trailer(static_cast<uint32_t>(body + sizeof(trailer)), rows);
    file.append(reinterpret_cast<const char*>(&trailer), sizeof(trailer) - sizeof(trailer.checksum));
    trailer.checksum = Checksum::compute(&file[FOOTER_AT], file.size() - FOOTER_AT);
    file.append(reinterpret_cast<const char*>(&trailer.checksum), sizeof(trailer.checksum));
    check(file, HEADER_SIZE);
    return 0;
}
