/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file repair_file.hpp  For fuzz targets: makes the checksums in a mutated file right, as far as its parts can be found. */

#include "repair_section.hpp"

#include <bcsv/bcsv.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace repair_detail {

inline constexpr size_t MAX_UNCOMPRESSED = 4 * 1024 * 1024;

template<typename T>
T load(const std::string& file, size_t at) {
    T value;
    std::memcpy(&value, &file[at], sizeof(value));
    return value;
}

template<typename T>
void store(std::string& file, size_t at, const T& value) {
    std::memcpy(&file[at], &value, sizeof(value));
}

/// Reads the vlen at `at`, which moves behind it. False if there is none.
inline bool readLength(const std::string& file, size_t& at, uint64_t& length) {
    try {
        at += bcsv::vleDecode<uint64_t, true>(length, file.data() + at, file.size() - at);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

/// Repairs a packet whose header starts at `at`. Returns its end, or `at` if it has none.
inline size_t repairPacket(std::string& file, size_t at, const bcsv::FileHeader::ConstSection& fixed) {
    using namespace bcsv;
    const auto fits = [&](size_t from, uint64_t count) { return from <= file.size() && count <= file.size() - from; };
    if (!fits(at, sizeof(PacketHeader)) || load<uint32_t>(file, at) != PCKT_MAGIC) return at;
    store(file, at, PacketHeader(load<uint64_t>(file, at + 4)));
    const size_t start = at + sizeof(PacketHeader);
    const auto flags = static_cast<FileFlags>(fixed.flags);
    if (fixed.compression_level > 0 && detail::hasFlag(flags, FileFlags::BATCH_COMPRESS)) {
        if (!fits(start, 8)) return at;
        const auto raw = load<uint32_t>(file, start), stored = load<uint32_t>(file, start + 4);
        const size_t block = start + 8;
        if (!fits(block, uint64_t{stored} + sizeof(uint64_t)) || raw > MAX_UNCOMPRESSED) return at;
        ByteBuffer rows(raw);
        try {
            BlockCodec::decompress(detail::hasFlag(flags, FileFlags::ZSTD_COMPRESS) ? BlockAlgorithm::ZSTD : BlockAlgorithm::LZ4,
                                   std::as_bytes(std::span(file)).subspan(block, stored), rows);
            store(file, block + stored, uint64_t{Checksum::compute(rows.data(), rows.size())});
        } catch (const std::runtime_error&) {}
        return block + stored + sizeof(uint64_t);
    }
    for (size_t end = start;;) {
        uint64_t length;
        if (!readLength(file, end, length)) return at;
        if (length == PCKT_TERMINATOR) {
            if (!fits(end, sizeof(uint64_t))) return at;
            store(file, end, uint64_t{Checksum::compute(&file[start], end - start)});
            return end + sizeof(uint64_t);
        }
        if (!fits(end, length)) return at;
        end += length;
    }
}

} // namespace repair_detail

/// Makes the checksums of the header right: those of the sections that the flags announce, and the
/// one of the header. Returns the end of the header, or a larger number than the size of the file.
inline size_t repairHeader(std::string& file) {
    using namespace bcsv;
    if (file.size() < FileHeader::FIXED_HEADER_SIZE) return SIZE_MAX;
    const auto fixed = repair_detail::load<FileHeader::ConstSection>(file, 0);
    const auto flags = static_cast<FileFlags>(fixed.flags);
    size_t end = sizeof(fixed);
    if (detail::hasFlag(flags, FileFlags::SCHEMA_SECTION)) {
        end = repairSection(file, end);
    } else {
        const size_t lengths = end + fixed.column_count;
        end = lengths + 2 * size_t{fixed.column_count};
        if (end > file.size()) return SIZE_MAX;
        for (size_t i = 0; i < fixed.column_count; ++i) end += repair_detail::load<uint16_t>(file, lengths + 2 * i);
    }
    if (detail::hasFlag(flags, FileFlags::HEADER_METADATA)) end = repairSection(file, end);
    if (fixed.magic != BCSV_MAGIC_1_6) return end;
    if (end > file.size() || file.size() - end < sizeof(Checksum::hash32_t)) return SIZE_MAX;
    repair_detail::store(file, end, Checksum::compute32(file.data(), end));
    return end + sizeof(Checksum::hash32_t);
}

/// repairHeader(), and the checksums of the packets or rows and of the footer behind it.
inline void repairFile(std::string& file) {
    using namespace bcsv;
    using namespace repair_detail;
    size_t at = repairHeader(file);
    if (at > file.size()) return;
    const auto fixed = load<FileHeader::ConstSection>(file, 0);
    if (detail::hasFlag(static_cast<FileFlags>(fixed.flags), FileFlags::STREAM_MODE)) {
        uint64_t length;
        while (readLength(file, at, length)) {
            if (length == 0) continue;
            if (length > file.size() - at || file.size() - at - length < sizeof(uint32_t)) return;
            store(file, at + length, uint32_t{Checksum::compute32(&file[at], length)});
            at += length + sizeof(uint32_t);
        }
        return;
    }
    for (size_t next; (next = repairPacket(file, at, fixed)) != at;) at = next;

    constexpr size_t TRAILER = sizeof(FileFooter::ConstSection), CHECKSUM = sizeof(uint64_t);
    if (at > file.size() || file.size() - at < 4 + TRAILER) return;
    if (load<uint32_t>(file, at) == FOOTER_BID2_MAGIC) repairSection(file, at + sizeof(FOOTER_BID2_MAGIC));
    const size_t hashed = file.size() - CHECKSUM - at;
    store(file, at + hashed, uint64_t{Checksum::compute(&file[at], hashed)});
}
