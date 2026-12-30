/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file metadata_helpers.hpp  For the tests of metadata in files. */

#include "byte_strings.hpp"
#include "corruption.hpp"

#include <bcsv/bcsv.h>

#include <string>
#include <string_view>

namespace bcsv_test {

/// The bytes of a file as hex text.
inline corrupt::Bytes fileBytes(std::string_view hexText) {
    corrupt::Bytes bytes;
    for (const std::byte b : hex(hexText)) bytes.push_back(std::to_integer<uint8_t>(b));
    return bytes;
}

/// All pairs as text, equal only if the metadata is equal.
inline std::string textOf(const bcsv::Metadata& metadata) {
    if (metadata.empty()) return "";
    bcsv::ByteBuffer payload;
    metadata.encode(payload);
    return toHex(payload);
}

/// The header metadata of the example in docs/FORMAT.md 9.
inline bcsv::Metadata exampleMetadata() {
    bcsv::Metadata m;
    m.setColumn(0, "unit", "ms");
    m.setColumn(2, "unit", "m/s");
    m.set("ok", true);
    m.set("run", int64_t{-2});
    return m;
}

}  // namespace bcsv_test
