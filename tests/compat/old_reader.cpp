/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file old_reader.cpp
 * @brief Reads a file with a RELEASED reader and records what it says.
 *
 * Compiled against the headers of an old tag (see CMakeLists.txt), so it may
 * only use API that exists there.
 *
 *   old_reader <file.bcsv> <result file>
 *
 * The result file holds NUL terminated fields, in the order of
 * bcsv_test::OldReading (v16/support/old_reader.hpp). Messages are copied
 * byte for byte.
 */

#include "row_text.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <file.bcsv> <result file>\n", argv[0]);
        return 2;
    }

    bool opened = false;
    std::string open_message;
    uint64_t rows = 0;
    std::string read_message;
    std::string values;
    try {
        bcsv::Reader<bcsv::Layout> reader;
        opened = reader.open(argv[1]);
        if (!opened) {
            open_message = reader.getErrorMsg();
        } else {
            while (reader.readNext()) {
                ++rows;
                values += bcsv_test::rowText(reader.row());
            }
            read_message = reader.getErrorMsg();
        }
    } catch (const std::exception& ex) {
        read_message = ex.what();
    }

    bool direct_opened = false;
    std::string direct_message;
    try {
        bcsv::ReaderDirectAccess<bcsv::Layout> direct;
        direct_opened = direct.open(argv[1]);
        if (!direct_opened) direct_message = direct.getErrorMsg();
    } catch (const std::exception& ex) {
        direct_message = ex.what();
    }

    std::string static_message;
    {
        bcsv::Reader<bcsv::LayoutStatic<int64_t>> reader;
        if (!reader.open(argv[1])) static_message = reader.getErrorMsg();
    }

    std::ofstream out(argv[2], std::ios::binary);
    out << opened << '\0' << open_message << '\0' << rows << '\0' << read_message << '\0'
        << direct_opened << '\0' << direct_message << '\0' << static_message << '\0' << values << '\0';
    return out.flush() ? 0 : 2;
}
