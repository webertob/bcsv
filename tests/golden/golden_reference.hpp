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
 * @file golden_reference.hpp
 * @brief Summary of how a library version reads one golden file.
 *
 * generate_golden.sh records it with the 1.5.26 sources in
 * data/reference_1.5.26.tsv; golden_compat_test.cpp computes it again with the
 * current library. This pins what cannot be derived from the value formula:
 * how many rows a crashed file yields and the CSV text of every file.
 */

#include "golden_spec.hpp"

#include <bcsv/checksum.hpp>

#include <filesystem>
#include <sstream>
#include <string>

namespace golden {

struct Reading {
    uint64_t seq_rows  = 0;      ///< rows Reader::readNext() delivers
    bool     seq_error = false;  ///< readNext() ended by throwing instead of returning false
    int64_t  da_rows   = -1;     ///< ReaderDirectAccess::rowCount() (rebuilt if the file is crashed); -1: no open
    int64_t  packets   = -1;     ///< entries of its packet index; -1: no open
    uint64_t csv_hash  = 0;      ///< xxHash64 of CsvWriter output (header + rows delivered)

    std::string toTsv() const {
        std::ostringstream s;
        s << seq_rows << '\t' << (seq_error ? 1 : 0) << '\t' << da_rows << '\t' << packets << '\t'
          << std::hex << csv_hash;
        return s.str();
    }
};

/// Read-only: neither reader writes to the file.
inline Reading readReference(const std::filesystem::path& file, const Case& c) {
    Reading result;

    bcsv::Reader<bcsv::Layout> reader;
    if (!reader.open(file)) {
        throw std::runtime_error(file.string() + ": " + reader.getErrorMsg());
    }
    std::ostringstream csv;
    {
        bcsv::CsvWriter<bcsv::Layout> csv_writer(reader.layout());
        if (!csv_writer.open(csv)) throw std::runtime_error(file.string() + ": CSV writer");
        try {
            while (reader.readNext()) {
                csv_writer.write(reader.row());
                ++result.seq_rows;
            }
        } catch (const std::exception&) {
            result.seq_error = true;
        }
        csv_writer.close();
    }
    const std::string text = csv.str();
    result.csv_hash = bcsv::Checksum::compute(text.data(), text.size());

    if (!c.isStream()) {
        bcsv::ReaderDirectAccess<bcsv::Layout> direct;
        if (direct.open(file, /*rebuildFooter=*/c.crash)) {
            result.da_rows = static_cast<int64_t>(direct.rowCount());
            if (c.no_index && !c.crash && result.da_rows > 0) direct.read(0);   // builds the index
            result.packets = static_cast<int64_t>(direct.fileFooter().packetIndex().size());
        }
    }
    return result;
}

}  // namespace golden
