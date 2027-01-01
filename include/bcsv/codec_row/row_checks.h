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
 * @file row_checks.h
 * @brief Checks of the row decoders that run once per packet, or only for malformed rows.
 *
 * They are not inlined: that keeps the decoders small enough to be inlined themselves.
 */

#include "../definitions.h"

#include <cstddef>
#include <span>
#include <stdexcept>

namespace bcsv::detail {

/// The first row of a packet has all cells. An unchanged one, whose bit in [first, end) of the
/// row header is 0, would keep a value of the packet before.
template<typename Header>
BCSV_NOINLINE void requireAllCells(const Header& header, size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
        if (!header[i]) throw std::runtime_error("Malformed row: the first row of a packet does not have all cells");
    }
}

[[noreturn]] BCSV_NOINLINE inline void throwBytesLeftOver() {
    throw std::runtime_error("Malformed row: bytes are left over");
}

/// Bytes behind the last cell of a flat row are damage - except in the rows that releases before
/// 1.5.10 wrote for a string above MAX_STRING_LENGTH: they cut the string, but not the row.
template<typename FlatCodec>
BCSV_NOINLINE void checkFlatRest(const FlatCodec& codec, std::span<const std::byte> row) {
    const auto lengths = row.first(codec.wireFixedSize()).subspan(codec.rowHeaderSize() + codec.wireDataSize());
    for (size_t i = 0; i + 1 < lengths.size(); i += 2) {
        if (lengths[i] == std::byte{0xFF} && lengths[i + 1] == std::byte{0xFF}) return;
    }
    throwBytesLeftOver();
}

} // namespace bcsv::detail
