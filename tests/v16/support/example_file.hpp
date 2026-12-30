/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file example_file.hpp  The complete file of docs/FORMAT.md 9. */

#include "header_bytes.hpp"
#include "metadata_helpers.hpp"

#include <bcsv/bcsv.h>

#include <string>

namespace bcsv_test {

inline corrupt::Bytes exampleFile() {
    const std::string header =
        "42435331 0000000000000000 010600 00 4001 0400 00000100"
        "08000a0b 0100 0200 0100 0500 74 6f6e 76 7374617465"
        "02000000 35000000 35000000 04000000 003c 626373762e636f6c2e302e756e6974 05 08 6d73"
        "2418 322e756e6974 05 0c 6d2f73 0008 6f6b 01 04 01 000c 72756e 02 04 03 db5011a589a3a4e8"
        "d66c5290";
    const std::string packet =
        "504b4354 0000000000000000 a428bfb8"
        "80 25030a000000000000f83f2469646c65"
        "08 01"
        "58 02 08000204 01 02 1c72756e"
        "10 2200"
        "68 63 040409 08 000000000000f87f"
        "fcffffff01 c375915d2c494b6d";
    const std::string footer =
        "42494432"
        "02000000 10000000 10000000 01000000 001c 726f77735f6f6b 03 04 05 fdbfc34f28934866"
        "7a00000000000000 0000000000000000"
        "45494458 50000000 0500000000000000 00d22440f90ed61c";
    corrupt::Bytes bytes = fileBytes(header + packet + footer);
    if (bcsv::version::PATCH != 0) bytes = withHeaderChecksum(corrupt::storeLE(bytes, 14, 1, bcsv::version::PATCH));
    return bytes;
}

inline const bcsv::Layout& exampleLayout() {
    using bcsv::ColumnType;
    static const bcsv::Layout layout({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"state", ColumnType::STRING}});
    return layout;
}

template<typename WriterType>
void writeExampleRows(WriterType& writer) {
    const auto write = [&](int64_t t, bool on, double v, const char* state) {
        writer.row().set(0, t);
        writer.row().set(1, on);
        writer.row().set(2, v);
        writer.row().set(3, std::string(state));
        writer.writeRow();
    };
    write(5, true, 1.5, "idle");
    write(5, true, 1.5, "idle");
    write(6, false, 1.5, "run");
    write(7, false, 1.5, "idle");
    write(8, true, 2.0, "run");
}

}  // namespace bcsv_test
