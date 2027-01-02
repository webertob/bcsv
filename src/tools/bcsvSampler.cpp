/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

/**
 * @file bcsvSampler.cpp
 * @brief CLI tool to filter and project BCSV files using Sampler expressions
 *
 * Reads an input BCSV file, applies an optional conditional (filter) and/or
 * selection (projection) expression via the Sampler bytecode VM, and writes
 * matching rows to a new BCSV file.
 *
 * Default output encoding: Packet + LZ4 + Batch + Delta
 */

#include <iostream>
#include <string>
#include <filesystem>
#include <chrono>
#include <iomanip>
#include <numeric>
#include <stdexcept>
#include <bcsv/bcsv.h>
#include "cli_expressions.h"
#include "cli_io.h"

// ── Configuration ───────────────────────────────────────────────────

struct Config {
    std::string input_file;
    std::string output_file;

    // Sampler expressions
    std::string conditional;        // -c / --conditional
    std::string selection;          // -s / --selection
    std::vector<std::string> parameters;                         // --param

    // Sampler behaviour
    std::string mode = "truncate";  // -m / --mode  {truncate, expand}

    // Writer encoding knobs
    std::string row_codec    = bcsv_cli::DEFAULT_ROW_CODEC;      // --row-codec
    std::string file_codec   = bcsv_cli::DEFAULT_FILE_CODEC;     // --file-codec
    size_t      compression_level = bcsv::DEFAULT_COMPRESSION_LEVEL;
    size_t      block_size_kb     = bcsv::DEFAULT_PACKET_SIZE_KB;
    std::optional<uint64_t> creation_time;                       // --creation-time; empty: now

    // Flags
    bool        overwrite         = false;  // -f / --overwrite
    bool        disassemble       = false;  // --disassemble
    bool        verbose           = false;  // -v / --verbose
};

// Argument parsing is handled by CLI11 in main() below.

// ── Helpers ─────────────────────────────────────────────────────────

/// For each output column the source column that it copies, or SIZE_MAX if it
/// is computed. `selection` has compiled; empty means all columns.
static std::vector<size_t> selectionSources(const std::string& selection,
                                            const bcsv::SamplerParameters& parameters,
                                            const bcsv::Layout& source) {
    std::vector<size_t> all(source.columnCount());
    std::iota(all.begin(), all.end(), size_t{0});
    if (selection.empty())
        return all;

    std::vector<size_t> sources;
    const auto parsed = bcsv::SamplerParser::parseSelection(selection, parameters);
    for (const auto& item : parsed.selection.items) {
        if (item->is_row_ref() || (item->is_cell_ref() && item->as_cell_ref().is_wildcard)) {
            sources.insert(sources.end(), all.begin(), all.end());
        } else if (item->is_cell_ref()) {
            const auto& cell = item->as_cell_ref();
            sources.push_back(cell.is_name ? source.columnIndex(cell.col_name) : cell.col_index);
        } else {
            sources.push_back(SIZE_MAX);
        }
    }
    return sources;
}

// ── Main ────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    Config cfg;

    CLI::App app{"Filter and project a BCSV file using Sampler expressions.", "bcsvSampler"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("INPUT_FILE", cfg.input_file, "Input BCSV file, or - for standard input")
        ->required();
    app.add_option("-o,--output", cfg.output_file, "The same as OUTPUT_FILE");
    app.add_option("OUTPUT_FILE", cfg.output_file,
                   "Output BCSV file, or - for standard output (default: <input>_sampled.bcsv, - if the input is -)");
    app.add_option("-c,--conditional", cfg.conditional, "Row filter (boolean expression)");
    app.add_option("-s,--selection", cfg.selection, "Column projection (comma-separated)");
    bcsv_cli::addParameterOption(app, cfg.parameters);
    app.add_option("-m,--mode", cfg.mode, "Boundary mode: truncate or expand")
        ->check(CLI::IsMember({"truncate", "expand"}))
        ->capture_default_str();
    app.add_flag("-f,--overwrite", cfg.overwrite, "Overwrite output file if it exists");
    app.add_flag("--disassemble", cfg.disassemble, "Print compiled bytecode and exit");
    bcsv_cli::addCodecOptions(app, cfg.row_codec, cfg.file_codec,
                              cfg.compression_level, cfg.block_size_kb);
    bcsv_cli::addCreationTimeOption(app, cfg.creation_time);
    app.add_flag("-v,--verbose", cfg.verbose, "Verbose progress output");

    app.footer(
        std::string("At least one of -c or -s is required.\n\n") + bcsv_cli::EXPRESSION_HELP +
        "  X[-1][\"name\"] is the row before, X[1][\"name\"] the next one\n\n"
        "Examples:\n"
        "  bcsvSampler -c \"voltage > 12 && status == 'FAULT'\" data.bcsv filtered.bcsv\n"
        "  bcsvSampler -s 'time, voltage * current' data.bcsv projected.bcsv\n"
        "  bcsvSampler -c 'voltage > $limit' --param limit=12 - - < data.bcsv | bcsv2csv -\n"
        "  bcsvSampler -c 'X[0][1] != X[-1][1]' -s 'X[0][0], X[0][1]' -m expand in.bcsv out.bcsv\n"
        "  bcsvSampler --disassemble -c 'X[0][0] > 0' data.bcsv");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    // Default output filename: <stem>_sampled.bcsv
    if (cfg.output_file.empty() && !cfg.input_file.empty()) {
        std::filesystem::path p(cfg.input_file);
        cfg.output_file = bcsv_cli::isPipe(cfg.input_file) ? "-" : p.stem().string() + "_sampled.bcsv";
    }

    try {
        // ── Validate input ──────────────────────────────────────────
        if (cfg.input_file != "-" && !std::filesystem::exists(cfg.input_file)) {
            std::cerr << "Error: Input file does not exist: "
                      << cfg.input_file << "\n";
            return 1;
        }

        if (cfg.conditional.empty() && cfg.selection.empty() && !cfg.disassemble) {
            std::cerr << "Error: At least one of -c (conditional) or "
                         "-s (selection) is required.\n";
            return 2;
        }

        // Opening the output would truncate the file that is being read.
        if (std::error_code ec; !cfg.disassemble &&
            std::filesystem::equivalent(cfg.input_file, cfg.output_file, ec)) {
            std::cerr << "Error: OUTPUT_FILE is the input file: " << cfg.output_file << "\n";
            return 1;
        }

        // Check overwrite safety
        if (!cfg.overwrite && !cfg.disassemble &&
            std::filesystem::exists(cfg.output_file)) {
            std::cerr << "Error: Output file already exists: "
                      << cfg.output_file
                      << "\n       Use -f / --overwrite to replace.\n";
            return 1;
        }

        // ── Open reader & create sampler ────────────────────────────
        const bcsv::SamplerParameters parameters = bcsv_cli::parseParameters(cfg.parameters);
        bcsv_cli::RowInput input;
        auto& reader = input.reader();
        if (!input.open(cfg.input_file)) {
            std::cerr << "Error: Cannot open BCSV file: " << cfg.input_file << "\n"
                      << "  " << reader.getErrorMsg() << "\n";
            return 1;
        }

        const auto& src_layout = reader.layout();

        if (cfg.verbose) {
            std::cerr << "Opened: " << cfg.input_file << "\n";
            bcsv_cli::printLayoutSummary("Input layout", src_layout);
        }

        bcsv::Sampler<bcsv::Layout> sampler(reader);
        for (const auto& [name, value] : parameters) sampler.setParameter(name, value);

        // Set boundary mode
        if (cfg.mode == "expand")
            sampler.setMode(bcsv::SamplerMode::EXPAND);
        else
            sampler.setMode(bcsv::SamplerMode::TRUNCATE);

        // ── Compile conditional ─────────────────────────────────────
        if (!cfg.conditional.empty()) {
            bcsv_cli::requireCompiled("-c", cfg.conditional, sampler.setConditional(cfg.conditional));
            if (cfg.verbose)
                std::cerr << "Conditional compiled OK: " << cfg.conditional << "\n";
        }

        // ── Compile selection ───────────────────────────────────────
        if (!cfg.selection.empty()) {
            bcsv_cli::requireCompiled("-s", cfg.selection, sampler.setSelection(cfg.selection));
            if (cfg.verbose)
                std::cerr << "Selection compiled OK: " << cfg.selection << "\n";
        }

        // ── Disassemble mode ────────────────────────────────────────
        if (cfg.disassemble) {
            std::cout << sampler.disassemble();
            return 0;
        }

        // ── Determine output layout ────────────────────────────────
        // If selection is set, the Sampler builds an output layout;
        // otherwise the output mirrors the source layout.
        const bcsv::Layout& out_layout = cfg.selection.empty()
            ? src_layout
            : sampler.outputLayout();

        if (cfg.verbose) {
            bcsv_cli::printLayoutSummary("Output layout", out_layout);
        }

        // ── Build FileFlags ─────────────────────────────────────────
        auto codec_settings = bcsv_cli::resolveCodecFlags(
            cfg.file_codec, cfg.compression_level);

        // ── Write via lambda (selects Writer variant) ────────────────
        auto start_time = std::chrono::steady_clock::now();
        size_t rows_out = 0;

        // Attributes follow their column. Rows are dropped, so a count of
        // filled nulls would be wrong.
        const auto sources = selectionSources(cfg.selection, parameters, src_layout);
        const bool stream = (codec_settings.flags & bcsv::FileFlags::STREAM_MODE) != bcsv::FileFlags::NONE;

        auto do_write = [&](auto& writer) {
            bcsv_cli::copyMetadata(reader, writer, sources, stream, "nulls_filled");
            if (cfg.creation_time) writer.setCreationTime(*cfg.creation_time);
            bcsv_cli::openOutput(writer, cfg.output_file, cfg.overwrite, codec_settings.comp_level,
                                 cfg.block_size_kb, codec_settings.flags);

            try {
                const auto columns = bcsv_cli::columnsWithValue(out_layout);
                while (sampler.next()) {
                    const auto& src_row = sampler.row();
                    bcsv_cli::visitValues(src_row, columns, [&](size_t col, const auto& val) {
                        writer.row().set(col, val);
                    });
                    writer.writeRow();
                    ++rows_out;

                    if (cfg.verbose && (rows_out & 0x3FFF) == 0) {
                        std::cerr << "  Written " << rows_out << " rows...\n";
                    }
                }
                bcsv_cli::copyFooterOfPipe(reader, writer, sources, stream, "nulls_filled");
                writer.close();
            } catch (...) {   // e.g. a damaged input: leave no output that looks complete
                std::error_code ec;
                if (cfg.output_file == "-") bcsv_cli::cutStdout();
                try { writer.close(); } catch (const std::exception&) {}   // the first error counts
                if (std::filesystem::is_regular_file(cfg.output_file, ec)) {
                    std::filesystem::remove(cfg.output_file, ec);
                }
                throw;
            }
        };

        bcsv::visitWriter(out_layout, bcsv::rowCodecId(cfg.row_codec), do_write);

        auto end_time = std::chrono::steady_clock::now();
        auto duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               end_time - start_time).count();
        if (duration_ms == 0) duration_ms = 1;

        // The sampler has consumed the reader, which counts the rows it has read.
        const size_t total_source_rows = reader.rowPos();
        bcsv_cli::noteIfInterrupted(cfg.input_file, reader);
        if (cfg.output_file == "-") {
            bcsv_cli::flushStdout();
            if (!cfg.verbose) return 0;   // silent in a pipe
        }

        // ── Summary ─────────────────────────────────────────────────
        std::error_code ec;
        const auto sizeOf = [&ec](const std::string& path) {
            const auto size = std::filesystem::file_size(path, ec);
            return ec ? 0 : size;   // of a pipe
        };
        auto input_size  = sizeOf(cfg.input_file);
        auto output_size = sizeOf(cfg.output_file);
        double duration_s = duration_ms / 1000.0;
        double rows_per_s = static_cast<double>(rows_out) / duration_s;

        std::cerr << "\n=== bcsvSampler Summary ===\n";

        bcsv_cli::printLayoutSummary("Input", src_layout, std::cerr);
        bcsv_cli::printLayoutSummary("Output", out_layout, std::cerr);

        std::cerr << "\nRows:\n"
                  << "  Source rows read:   " << total_source_rows << "\n"
                  << "  Rows written:       " << rows_out << "\n";
        if (total_source_rows > 0) {
            double pass_pct = 100.0 * static_cast<double>(rows_out)
                              / static_cast<double>(total_source_rows);
            std::cerr << "  Pass rate:          " << std::fixed
                      << std::setprecision(1) << pass_pct << "%\n";
        }

        std::cerr << "\nEncoding:  "
                  << bcsv_cli::encodingDescription(cfg.row_codec,
                                                    cfg.file_codec,
                                                    cfg.compression_level)
                  << "\n";

        std::cerr << "\nFile sizes:\n"
                  << "  Input:  " << input_size  << " bytes ("
                  << std::fixed << std::setprecision(2)
                  << (input_size / 1024.0)  << " KB)\n"
                  << "  Output: " << output_size << " bytes ("
                  << std::fixed << std::setprecision(2)
                  << (output_size / 1024.0) << " KB)\n";

        std::cerr << "\nPerformance:\n"
                  << "  Wall time:   " << duration_ms << " ms\n"
                  << "  Throughput:  " << std::fixed << std::setprecision(0)
                  << rows_per_s << " rows/s\n";

        std::cerr << "\nOutput written to: " << cfg.output_file << "\n";

        return 0;

    } catch (const bcsv_cli::ExpressionError& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}
