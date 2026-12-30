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

#include <bcsv/bcsv.h>

#include <cstdlib>
#include <sstream>

using namespace bcsv;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::istringstream in(std::string(reinterpret_cast<const char*>(data), size), std::ios::binary);
    FileHeader header;
    Layout layout;
    try {
        header.readFromBinary(in, layout);
    } catch (const std::runtime_error&) {
        require(layout.columnCount() == 0);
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
    require(sameLayout.columnTypes() == layout.columnTypes() && again.getFlags() == header.getFlags());
    return 0;
}
