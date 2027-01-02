/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvConvert.cpp
 * @brief Command line of bcsv::convertFile(): other codecs or metadata, or a file that bcsv 1.5 can read.
 */

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_app.h"
#include "cli_io.h"

namespace fs = std::filesystem;
using bcsv_cli::jsonStr;

struct Config {
    std::string input_file, output_file, to = "1.6";
    bcsv::ConvertOptions options;
    bcsv::Metadata header_additions, footer_additions;
    std::vector<std::string> removed_keys;
    bool in_place = false, json = false;
};

/// convertFile() merges the given pairs into the metadata of the input. To remove keys, the tool gives
/// all pairs that shall remain, and drop_metadata.
static void editMetadata(Config& cfg, const std::string& in) {
    bcsv::Metadata& header = cfg.header_additions;
    bcsv::Metadata& footer = cfg.footer_additions;
    if (!cfg.removed_keys.empty() && !cfg.options.drop_metadata) {
        bcsv::Reader<bcsv::Layout> reader;
        if (!reader.open(in))
            throw std::runtime_error("Cannot open " + cfg.input_file + " (" + reader.getErrorMsg() + ")");
        bcsv::Metadata kept_header = reader.headerMetadata(), kept_footer = reader.footerMetadata();
        for (const std::string& key : cfg.removed_keys) {
            const bool in_header = kept_header.erase(key), in_footer = kept_footer.erase(key);
            if (!in_header && !in_footer)
                std::cerr << "bcsvConvert: warning: no metadata " << jsonStr(key) << " to remove\n";
        }
        kept_header.merge(header);
        kept_footer.merge(footer);
        header = std::move(kept_header);
        footer = std::move(kept_footer);
        cfg.options.drop_metadata = true;
    }
    if (!header.empty()) cfg.options.header_metadata = std::move(header);
    if (!footer.empty()) cfg.options.footer_metadata = std::move(footer);
}

/// Convert to OUTPUT_FILE, or with --in-place beside the input and then over it.
static bcsv::ConvertReport convert(Config& cfg) {
    std::optional<bcsv_cli::EditLock> lock;
    if (cfg.in_place) lock.emplace(cfg.input_file);
    const bcsv_cli::FileInput input(cfg.input_file);
    bcsv_cli::FileOutput output(cfg.output_file);
    if (output.isStdout()) cfg.options.overwrite = true;   // the temporary file exists
    const std::string& in = input.path();
    editMetadata(cfg, in);
    const fs::path target = cfg.in_place ? in : output.path();
    bcsv::ConvertReport report;
    const auto write = [&](const fs::path& out) {
        report = bcsv::convertFile(in, out, cfg.options);
    };
    if (cfg.in_place) {
        cfg.options.overwrite = true;   // the temporary file exists
        bcsv_cli::writeViaTemp(target, write);
    } else {
        write(target);
        output.deliver();
    }
    return report;
}

static void printReport(const Config& cfg, const bcsv::ConvertReport& report) {
    const std::string& output = cfg.in_place ? cfg.input_file : cfg.output_file;
    std::ostream& os = output == "-" ? std::cerr : std::cout;
    if (cfg.json) {
        os << "{\n"
                  << "  \"input\": " << jsonStr(cfg.input_file) << ",\n"
                  << "  \"output\": " << jsonStr(output) << ",\n"
                  << "  \"rows\": " << report.rows << ",\n"
                  << "  \"packets_copied\": " << (report.packets_copied ? "true" : "false") << ",\n"
                  << "  \"changes\": [";
        for (size_t i = 0; i < report.changes.size(); ++i)
            os << (i ? ", " : "") << jsonStr(report.changes[i]);
        os << "]\n}\n";
        return;
    }
    if (output == "-") return;   // silent in a pipe
    os << cfg.input_file << " -> " << output << ": " << report.rows << " rows, "
              << (report.packets_copied ? "data copied" : "rows encoded again") << "\n";
    for (const std::string& change : report.changes) os << "  " << change << "\n";
}

int main(int argc, char* argv[]) {
    Config cfg;
    std::vector<std::string> header_text, header_json, footer_text, footer_json;

    CLI::App app{"Convert a BCSV file of any readable version: other codecs or metadata,\n"
                 "or a file that every program of bcsv 1.5 can read.", "bcsvConvert"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("INPUT_FILE", cfg.input_file, "Input BCSV file, or - for standard input")->required();
    CLI::Option* output = app.add_option("OUTPUT_FILE", cfg.output_file, "Output BCSV file, not the input; - for standard output");
    app.add_option("-o,--output", cfg.output_file, "The same as OUTPUT_FILE");
    CLI::Option* in_place = app.add_flag("--in-place", cfg.in_place,
        "Replace INPUT_FILE by its conversion, via a temporary file")->excludes(output);
    app.add_flag("--overwrite", cfg.options.overwrite, "Replace an existing OUTPUT_FILE");
    app.add_option("--to", cfg.to, "Format of the output")
        ->check(CLI::IsMember({"1.6", "1.5"}))->take_last()->capture_default_str();

    // Not addCodecOptions(): that has defaults, here an option that is not given keeps what the input has.
    app.add_option("--row-codec", cfg.options.row_codec, "Row codec: delta, delta_sparse, zoh, flat")
        ->check(CLI::IsMember(bcsv_cli::rowCodecChoices()))->take_last();
    app.add_option("--file-codec", cfg.options.file_codec,
                   "File codec: packet_lz4_batch, packet_zstd_batch, packet_lz4, packet, stream_lz4, stream")
        ->check(CLI::IsMember(bcsv_cli::fileCodecChoices()))->take_last();
    app.add_option("--compression-level", cfg.options.compression_level, "Compression level of the file codec (1-9)")
        ->take_last();
    app.add_option("--block-size", cfg.options.block_size_kb, "Packet size in KB")->take_last();
    app.add_option("--creation-time", cfg.options.creation_time, "Seconds since 1970, 0 = unknown")->take_last();

    // One KEY=VALUE per option, so that INPUT_FILE is not taken for another one.
    const auto pairs = [&app](const char* name, std::vector<std::string>& values, const char* type, const char* help) {
        app.add_option(name, values, help)->type_name(type)->allow_extra_args(false);
    };
    pairs("--metadata", header_text, "KEY=VALUE", "Set a text in the metadata of the header (repeatable)");
    pairs("--metadata-json", header_json, "KEY=JSON", "The same for JSON text, which is stored unchecked");
    pairs("--footer-metadata", footer_text, "KEY=VALUE", "Set a text in the metadata of the footer");
    pairs("--footer-metadata-json", footer_json, "KEY=JSON", "The same for JSON text");
    pairs("--remove-metadata", cfg.removed_keys, "KEY", "Remove a key from header and footer, before any is set");

    app.add_flag("--drop-metadata", cfg.options.drop_metadata,
                 "Leave out the metadata of the input (--to 1.5, which has none, needs this)");
    app.add_flag("--widen-floats", cfg.options.widen_small_floats, "--to 1.5: store float16 and float8 columns as float");
    app.add_flag("--salvage", cfg.options.salvage, "Damaged input: convert the rows before the first damage")
        ->excludes(in_place);   // what follows the damage would be gone
    app.add_flag("--json", cfg.json, "Report as JSON on stdout");

    app.footer(
        "What is not given stays as in the input; --to 1.5 turns delta_sparse into\n"
        "delta and packet_zstd_batch into packet_lz4_batch. The report lists what\n"
        "differs. An interrupted recording (no footer, a cut end) needs no option.\n"
        "A damaged file is refused without --salvage.\n\n"
        "Exit codes: 0 = success, 1 = not converted, 2 = argument error\n\n"
        "Examples:\n"
        "  bcsvConvert old.bcsv new.bcsv\n"
        "  bcsvConvert --file-codec packet_zstd_batch --in-place data.bcsv\n"
        "  bcsvConvert --to 1.5 --drop-metadata new.bcsv for15.bcsv\n"
        "  bcsvConvert --salvage damaged.bcsv rest.bcsv");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    try {
        if (!cfg.in_place && cfg.output_file.empty())
            throw std::invalid_argument("give OUTPUT_FILE or --in-place");
        bcsv_cli::addMetadata(cfg.header_additions, header_text, "--metadata", bcsv_cli::textValue);
        bcsv_cli::addMetadata(cfg.header_additions, header_json, "--metadata-json", bcsv_cli::jsonValue);
        bcsv_cli::addMetadata(cfg.footer_additions, footer_text, "--footer-metadata", bcsv_cli::textValue);
        bcsv_cli::addMetadata(cfg.footer_additions, footer_json, "--footer-metadata-json", bcsv_cli::jsonValue);
    } catch (const std::invalid_argument& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
    if (cfg.to == "1.5") cfg.options.target = bcsv::FormatTarget::V1_5;

    try {
        printReport(cfg, convert(cfg));
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}
