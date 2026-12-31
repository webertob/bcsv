/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file section_fuzz.cpp
 * @brief Fuzzes section and metadata decoding: no crash, bounded memory, one encoding per content.
 *
 * An input is a section whose checksum is wrong in nearly every case. The target repairs it,
 * because otherwise nothing behind it would be reached.
 */

#include <bcsv/metadata.h>
#include <bcsv/metadata.hpp>
#include <bcsv/section.h>

#include <cstdlib>

using namespace bcsv;
using bcsv::detail::SectionHead;
using bcsv::detail::SectionId;
using bcsv::detail::decodeSection;
using bcsv::detail::encodeSection;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

void checkMetadata(std::span<const std::byte> payload) {
    Metadata decoded;
    try {
        decoded = Metadata::decode(payload);
    } catch (const std::runtime_error&) {
        return;
    }
    ByteBuffer again;
    decoded.encode(again);
    require(std::ranges::equal(again, payload));

    // set() accepts every user key that can be in a file, and nothing else depends on the order.
    Metadata rebuilt = decoded;
    for (size_t i = decoded.size(); i-- > 0;) {
        const auto& [key, value] = decoded[i];
        if (Metadata::isReserved(key)) continue;
        require(rebuilt.erase(key));
        rebuilt.set(key, value);
    }
    ByteBuffer same;
    rebuilt.encode(same);
    require(same == again);

    const size_t sources[] = {1, SIZE_MAX, 0, 1};
    const Metadata selected = decoded.selectColumns(sources);
    if (selected.empty()) return;
    ByteBuffer renumbered;
    selected.encode(renumbered);
    require(Metadata::decode(renumbered).size() == selected.size());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < SectionHead::SIZE) return 0;
    const auto input = std::as_bytes(std::span(data, size));
    checkMetadata(input.subspan(SectionHead::SIZE));

    ByteBuffer section(input.begin(), input.end());
    const auto id = section[0] == std::byte{1} ? SectionId::SCHEMA : SectionId::METADATA;
    ByteBuffer raw;
    try {
        const auto head = SectionHead::parse(std::span<const std::byte>(section).first<SectionHead::SIZE>(), id,
                                             MAX_METADATA_BYTES, size - SectionHead::SIZE);
        section.resize(SectionHead::SIZE + head.bodySize());
        const size_t hashed = section.size() - SectionHead::CHECKSUM_SIZE;
        const auto checksum = Checksum::compute(section.data(), hashed);
        std::memcpy(section.data() + hashed, &checksum, sizeof(checksum));
        decodeSection(section, head, raw);
        require(raw.size() == head.raw_size);
    } catch (const std::runtime_error&) {
        return 0;
    }
    ByteBuffer again;
    encodeSection(id, raw, again);
    ByteBuffer same;
    decodeSection(again, SectionHead::parse(std::span<const std::byte>(again).first<SectionHead::SIZE>(), id,
                                            MAX_METADATA_BYTES, again.size() - SectionHead::SIZE), same);
    require(same == raw);
    if (id == SectionId::METADATA) checkMetadata(raw);
    return 0;
}
