/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

/**
 * @file bcsvHeader.cpp
 * @brief CLI tool to display the header structure of a BCSV file
 * 
 * Reads a BCSV file and prints its column structure as a summary, type
 * histogram and table (index, name, type) for a quick schema overview.
 * Optionally reports file-level metadata (row count, file size, codecs).
 */

#include <iostream>
#include <string>
#include <filesystem>
#include <iomanip>
#include <bcsv/bcsv.h>
#include "cli_app.h"

struct Config {
    std::string input_file;
    bool verbose = false;
    bool metadata = false;
};

int main(int argc, char* argv[]) {
    Config config;

    CLI::App app{"Display the header structure of a BCSV file.", "bcsvHeader"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("INPUT_FILE", config.input_file, "Input BCSV file path")
        ->required();
    app.add_flag("-v,--verbose", config.verbose,
                 "Additional details (version, creation time, sizes, codecs, row count)");
    app.add_flag("-m,--metadata", config.metadata,
                 "Metadata and column attributes of header and footer");

    app.footer(
        "Output Format:\n"
        "  Summary line, type histogram, then a table of index (0-based),\n"
        "  name, and type. With -v, also file version, creation time, sizes,\n"
        "  row/file codecs and row count (when a footer is present). With -m,\n"
        "  the metadata as 'key (type) = value'.\n\n"
        "Examples:\n"
        "  bcsvHeader data.bcsv\n"
        "  bcsvHeader -v -m data.bcsv");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    try {
        // Check if file exists
        if (!std::filesystem::exists(config.input_file)) {
            std::cerr << "Error: File does not exist: " << config.input_file << std::endl;
            return 1;
        }

        bcsv_cli::requireIntactFooter(config.input_file);

        // ReaderDirectAccess knows the row count; it needs a valid footer
        bcsv::ReaderDirectAccess<bcsv::Layout> direct;
        bcsv::Reader<bcsv::Layout> plain;
        const bool has_row_count = direct.open(config.input_file);
        if (!has_row_count && !plain.open(config.input_file)) {
            std::cerr << "Error: Cannot open BCSV file: " << config.input_file << "\n"
                      << "  " << plain.getErrorMsg() << std::endl;
            return 1;
        }
        const auto& reader = has_row_count ? direct : plain;
        const auto& header = reader.fileHeader();

        // Print file-level info
        std::cout << "BCSV Header Structure: " << config.input_file << std::endl;
        std::cout << "Columns: " << reader.layout().columnCount() << std::endl;
        if (config.verbose) {
            auto file_size = std::filesystem::file_size(config.input_file);
            auto codecs = bcsv_cli::codecNamesFromFlags(
                reader.fileFlags(), reader.compressionLevel());
            std::cout << "File version: " << header.versionString() << " (magic "
                      << (header.getMagic() == bcsv::BCSV_MAGIC_1_6 ? "BCS1" : "BCSV") << ")\n"
                      << "Created: " << bcsv_cli::formatTimestamp(header.getCreationTime()) << "\n"
                      << "File size: " << bcsv_cli::formatBytes(file_size) << "\n"
                      << "Sections: " << bcsv_cli::sectionSummary(config.input_file, reader,
                             reader.hasFooter() ? &direct.fileFooter() : nullptr) << "\n"
                      << "Compression level: " << (int)reader.compressionLevel() << "\n"
                      << "Row codec: " << codecs.row_codec << "\n"
                      << "File codec: " << codecs.file_codec << "\n"
                      << "Row count: " << (has_row_count ? std::to_string(direct.rowCount())
                                                         : "(unavailable – no file footer)") << std::endl;
        }
        if (config.metadata) {
            bcsv_cli::printMetadata(std::cout, "Header metadata", reader.headerMetadata());
            bcsv_cli::printMetadata(std::cout, "Footer metadata", reader.footerMetadata());
        }
        std::cout << std::endl;

        // Print column table using shared helper
        bcsv_cli::printLayoutSummary("Layout", reader.layout(), std::cout);

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << std::endl;
        return 1;
    }
}
