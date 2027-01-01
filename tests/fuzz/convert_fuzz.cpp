/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file convert_fuzz.cpp
 * @brief Fuzzes convertFile(): no crash, bounded memory, no file left behind after an error, and a
 *        result that is read like the input.
 *
 * Input: four bytes of options, then a file, whose checksums the target makes right. Needs a directory
 * for its files: $TMPDIR, best in memory.
 */

#include "repair_file.hpp"

#include <bcsv/bcsv.h>

#include <unistd.h>

#include <cstdlib>
#include <fstream>

using namespace bcsv;
namespace fs = std::filesystem;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

struct Directory {
    fs::path path = fs::temp_directory_path() / ("bcsv_convert_fuzz_" + std::to_string(::getpid()));
    Directory()  { fs::create_directories(path); }
    ~Directory() { std::error_code ignored; fs::remove_all(path, ignored); }

    size_t files() const {
        return static_cast<size_t>(std::distance(fs::directory_iterator(path), fs::directory_iterator()));
    }
};

struct Outcome {
    uint64_t rows = 0;
    bool     damaged = false;
    bool operator==(const Outcome&) const = default;
};

Outcome readRows(const fs::path& file) {
    Outcome outcome;
    Reader<Layout> reader;
    try {
        if (!reader.open(file)) return {0, true};
        while (reader.readNext()) ++outcome.rows;
        outcome.damaged = !reader.getErrorMsg().empty();
    } catch (const std::exception&) {
        outcome.damaged = true;
    }
    return outcome;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const Directory directory;
    static const fs::path in = directory.path / "in.bcsv", out = directory.path / "out.bcsv";
    if (size < 4) return 0;
    std::string file(reinterpret_cast<const char*>(data) + 4, size - 4);
    if ((data[0] & 1) == 0) repairFile(file);
    std::ofstream(in, std::ios::binary | std::ios::trunc).write(file.data(), static_cast<std::streamsize>(file.size()));
    fs::remove(out);

    ConvertOptions options;
    options.target             = data[0] & 2 ? FormatTarget::V1_5 : FormatTarget::V1_6;
    options.drop_metadata      = data[0] & 4;
    options.widen_small_floats = data[0] & 8;
    options.salvage            = data[0] & 16;
    if (const size_t codec = data[1] % 8; codec < std::size(detail::ROW_CODEC_NAMES))  options.row_codec  = detail::ROW_CODEC_NAMES[codec];
    if (const size_t codec = data[2] % 12; codec < std::size(detail::FILE_CODEC_NAMES)) options.file_codec = detail::FILE_CODEC_NAMES[codec];
    if (data[3] & 1) options.compression_level = data[3] >> 1 & 15;
    if (data[3] & 32) options.block_size_kb = 64;

    ConvertReport report;
    try {
        report = convertFile(in, out, options);
    } catch (const std::exception&) {
        require(directory.files() == 1);
        return 0;
    }
    require(directory.files() == 2);
    const Outcome result = readRows(out);
    if (!result.damaged) require(result.rows == report.rows);
    // Values are decoded only if they are written anew. A copy has the same errors as the input.
    if (!report.packets_copied) require(!result.damaged);
    else if (!options.salvage)  require(result == readRows(in));
    return 0;
}
