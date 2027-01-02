/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

/**
 * @file bcsvHead.cpp
 * @brief CLI tool to display the first few rows of a BCSV file in CSV format
 * 
 * Reads a BCSV file and prints the first N rows to stdout in CSV format,
 * including the header.  Designed for quick inspection and piping to other tools.
 *
 * Uses CsvWriter with std::cout for consistent RFC 4180 output.
 */

#include <iostream>
#include <string>
#include <cstdint>
#include <bcsv/bcsv.h>
#include "cli_app.h"
#include "cli_io.h"

struct Config {
    std::string input_file;
    size_t num_rows = 10;
    char delimiter = ',';
    bool include_header = true;
    bool verbose = false;
};

int main(int argc, char* argv[]) {
    Config config;

    CLI::App app{"Display the first few rows of a BCSV file in CSV format.", "bcsvHead"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("INPUT_FILE", config.input_file, "Input BCSV file, or - for standard input")
        ->required();
    app.add_option("-n,--lines", config.num_rows, "Number of rows to display")
        ->check(CLI::PositiveNumber)
        ->capture_default_str();
    app.add_option("-d,--delimiter", config.delimiter, "Field delimiter")
        ->capture_default_str();
    bool no_header = false;
    app.add_flag("--no-header", no_header, "Don't include header row in output");
    app.add_flag("-v,--verbose", config.verbose, "Enable verbose output");

    app.footer(
        "Examples:\n"
        "  bcsvHead data.bcsv\n"
        "  bcsvHead -n 20 data.bcsv\n"
        "  bcsvHead --no-header data.bcsv\n"
        "  bcsvHead -d ';' data.bcsv\n"
        "  bcsvHead data.bcsv | grep \"pattern\"\n"
        "  git show HEAD~1:data.bcsv | bcsvHead -");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;
    config.include_header = !no_header;

    try {
        if (config.verbose) {
            std::cerr << "Reading: " << config.input_file << std::endl;
            std::cerr << "Lines: " << config.num_rows << std::endl;
            std::cerr << "Include header: " << (config.include_header ? "yes" : "no") << std::endl;
            std::cerr << "Delimiter: '" << config.delimiter << "'" << std::endl;
        }

        // Open BCSV file
        bcsv_cli::RowInput input;
        const auto& reader = input.reader();
        if (!input.open(config.input_file)) {
            std::cerr << "Error: Cannot open BCSV file: " << config.input_file << "\n"
                      << "  " << reader.getErrorMsg() << std::endl;
            return 1;
        }

        const bool pipe = bcsv_cli::isPipe(config.input_file);   // has no footer before its end
        if (!pipe) bcsv_cli::noteIfInterrupted(config.input_file, reader);

        const auto& layout = reader.layout();
        if (config.verbose) {
            std::cerr << "Layout contains " << layout.columnCount() << " columns" << std::endl;
        }

        // Use CsvWriter writing to stdout for consistent RFC 4180 output
        bcsv::CsvWriter<bcsv::Layout> csv_writer(bcsv_cli::csvLayout(layout), config.delimiter);
        const auto columns = bcsv_cli::columnsWithValue(layout);
        csv_writer.open(std::cout, config.include_header);

        // Stream first N rows
        size_t rows_printed = 0;
        while (rows_printed < config.num_rows && input.reader().readNext()) {
            bcsv_cli::visitValues(reader.row(), columns, [&](size_t col, const auto& val) {
                csv_writer.row().set(col, val);
            });
            csv_writer.writeRow();
            rows_printed++;
        }

        if (pipe && rows_printed < config.num_rows) bcsv_cli::noteIfInterrupted(config.input_file, reader);
        csv_writer.close();
        bcsv_cli::flushStdout();

        if (config.verbose) {
            std::cerr << "Successfully displayed " << rows_printed << " rows" << std::endl;
        }

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << std::endl;
        return 1;
    }
}
