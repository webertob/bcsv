/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvSed.cpp
 * @brief Changes the metadata or the rows of BCSV files, to standard output or, with -i, in place, as sed does.
 */

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler_edits.h>
#include "cli_expressions.h"
#include "cli_edit.h"
#include "cli_files.h"
#include "cli_io.h"

namespace fs = std::filesystem;
using bcsv_cli::jsonStr;

/// The entries that the options --metadata... set in the header or the footer.
struct MetadataOptions {
    std::vector<std::string> strings, jsons, ints, uints, floats, bools, nulls, files;

    void add(CLI::App& app, const std::string& prefix, const std::string& where) {
        const auto option = [&](const char* suffix, std::vector<std::string>& values, const char* type, const char* what) {
            app.add_option(prefix + suffix, values, std::string("Set ") + what + " in the metadata of the " + where)
                ->type_name(type)->allow_extra_args(false)->group("Metadata of the " + where);
        };
        option("", strings, "KEY=TEXT", "a text");
        option("-json", jsons, "KEY=JSON", "JSON text, which is stored unchecked,");
        option("-int", ints, "KEY=N", "an int64");
        option("-uint", uints, "KEY=N", "an uint64");
        option("-float", floats, "KEY=X", "a double");
        option("-bool", bools, "KEY=true|false", "a bool");
        option("-null", nulls, "KEY", "a null");
        option("-file", files, "KEY=PATH", "the bytes of a file");
    }

    bcsv::Metadata values(const std::string& prefix) const {
        bcsv::Metadata metadata;
        bcsv_cli::addMetadata(metadata, strings, prefix, false);
        bcsv_cli::addMetadata(metadata, jsons, prefix + "-json", true);
        const auto set = [&](const std::vector<std::string>& pairs, const char* suffix, auto&& parse) {
            for (const std::string& pair : pairs) {
                const size_t eq = pair.find('=');
                try {
                    if (eq == std::string::npos) throw std::invalid_argument("expected KEY=VALUE, got '" + pair + "'");
                    metadata.set(pair.substr(0, eq), parse(pair.substr(eq + 1)));
                } catch (const std::invalid_argument& e) {
                    throw std::invalid_argument(prefix + suffix + ": " + e.what());
                }
            }
        };
        const auto number = [](auto value) {
            return [value](const std::string& text) mutable -> bcsv::MetadataValue {
                const char* const end = text.data() + text.size();
                std::from_chars_result result;
                if constexpr (std::is_same_v<decltype(value), double>) result = bcsv::compat::from_chars(text.data(), end, value);
                else                                                   result = std::from_chars(text.data(), end, value);
                if (text.empty() || result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("'" + text + "' is no number of this type");
                return value;
            };
        };
        set(ints, "-int", number(int64_t{}));
        set(uints, "-uint", number(uint64_t{}));
        set(floats, "-float", number(double{}));
        set(bools, "-bool", [](const std::string& text) -> bcsv::MetadataValue {
            if (text != "true" && text != "false") throw std::invalid_argument("expected true or false, got '" + text + "'");
            return text == "true";
        });
        set(files, "-file", [](const std::string& path) -> bcsv::MetadataValue {
            std::ifstream is(path, std::ios::binary);
            if (!is) throw std::invalid_argument("cannot open " + path);
            const std::string bytes{std::istreambuf_iterator<char>(is), {}};
            const auto* begin = reinterpret_cast<const std::byte*>(bytes.data());
            return std::vector<std::byte>(begin, begin + bytes.size());
        });
        for (const std::string& key : nulls) metadata.set(key, std::monostate{});
        return metadata;
    }
};

struct Config {
    bcsv_cli::FileArguments files;
    std::string output_file;
    bool in_place = false, overwrite = false, safe = false, dry_run = false, quiet = false, json = false;
    std::optional<uint64_t> creation_time;

    // Metadata
    bcsv::Metadata header, footer;
    std::vector<std::string> removed;
    bool drop = false;
    std::vector<bcsv_cli::MetadataCondition> conditions;

    // Rows
    std::string conditional, deletion;
    std::vector<std::string> assignments;
    bcsv::SamplerParameters parameters;
    bcsv_cli::IndexRangeSet rows;
    std::optional<std::string> row_codec, file_codec;
    std::optional<size_t> compression_level, block_size_kb;

    bool editsMetadata() const { return drop || !removed.empty() || !header.empty() || !footer.empty(); }
    bool editsRows() const { return !deletion.empty() || !assignments.empty(); }
};

/// What was done with a file.
struct Report {
    size_t      metadata_changed = 0;
    uint64_t    rows = 0, cells_changed = 0, rows_deleted = 0;
    std::string how = "unchanged";
};

static Report editMetadata(const Config& cfg, const std::string& in, const std::string& out) {
    Report report;
    bcsv::Metadata old_header, old_footer;
    {
        const bcsv::detail::StoredFile file(in);
        old_header = file.header.metadata();
        old_footer = file.footer.metadata();
        report.rows = file.footer.rowCount();
    }
    bcsv::Metadata header = cfg.drop ? bcsv::Metadata() : old_header, footer = cfg.drop ? bcsv::Metadata() : old_footer;
    for (const std::string& key : cfg.removed) {
        const bool in_header = header.erase(key), in_footer = footer.erase(key);
        if (!in_header && !in_footer) std::cerr << "bcsvSed: " << in << ": no metadata " << jsonStr(key) << " to remove\n";
    }
    header.merge(cfg.header);
    footer.merge(cfg.footer);

    const auto countChanges = [&report](const bcsv::Metadata& before, const bcsv::Metadata& after) {
        const auto text = [](const bcsv::MetadataValue* value) {
            return value ? bcsv_cli::metadataType(*value) + bcsv_cli::metadataValue(*value) : std::string();
        };
        for (const auto& [key, value] : before) report.metadata_changed += text(&value) != text(after.find(key));
        for (const auto& [key, value] : after) report.metadata_changed += before.find(key) == nullptr;
    };
    countChanges(old_header, header);
    countChanges(old_footer, footer);
    const bool changed = report.metadata_changed > 0 || cfg.creation_time;
    if (cfg.dry_run || (!changed && in == out)) return report;
    report.how = bcsv_cli::replaceMetadata(in, out, header, footer, cfg.safe, cfg.creation_time);
    return report;
}

/// Writes the rows of `reader` with the changes, through open(writer).
template<typename Open>
static Report editRows(const Config& cfg, bcsv::Reader<bcsv::Layout>& reader, Open&& open) {
    Report report;
    const bcsv::Layout layout = reader.layout();
    bcsv::SamplerEdits<bcsv::Layout> edits(layout);
    for (const auto& [name, value] : cfg.parameters) edits.setParameter(name, value);
    if (!cfg.deletion.empty()) bcsv_cli::requireCompiled("-d", cfg.deletion, edits.setDelete(cfg.deletion));
    if (!cfg.conditional.empty()) bcsv_cli::requireCompiled("-c", cfg.conditional, edits.setConditional(cfg.conditional));
    for (const std::string& assignment : cfg.assignments) bcsv_cli::requireCompiled("-e", assignment, edits.addAssignment(assignment));

    bcsv_cli::Encoding encoding(reader.fileHeader());
    if (cfg.row_codec) encoding.row_codec = *cfg.row_codec;
    if (cfg.file_codec) {
        encoding.file_codec = *cfg.file_codec;
        if (encoding.compression_level == 0) encoding.compression_level = bcsv::DEFAULT_COMPRESSION_LEVEL;
    }
    if (cfg.compression_level) encoding.compression_level = *cfg.compression_level;
    if (cfg.block_size_kb) encoding.block_size_kb = *cfg.block_size_kb;
    const auto codec = bcsv_cli::resolveCodecFlags(encoding.file_codec, encoding.compression_level);

    std::vector<size_t> columns(layout.columnCount());
    std::iota(columns.begin(), columns.end(), size_t{0});
    const char* const drop = cfg.deletion.empty() ? nullptr : "nulls_filled";   // a count of rows
    bcsv_cli::IndexRangeCursor cursor(cfg.rows);
    bcsv::visitWriter(layout, bcsv::rowCodecId(encoding.row_codec), [&](auto& writer) {
        bcsv_cli::copyMetadata(reader, writer, columns, encoding.isStream(), drop);
        writer.setCreationTime(cfg.creation_time.value_or(reader.fileHeader().getCreationTime()));
        open(writer, codec.comp_level, encoding.block_size_kb, codec.flags);
        for (uint64_t number = 0; reader.readNext(); ++number) {
            writer.row() = reader.row();
            if (cursor.contains(number)) {
                try {
                    if (!edits.apply(writer.row())) {
                        ++report.rows_deleted;
                        continue;
                    }
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error("row " + std::to_string(number) + ": " + e.what());
                }
            }
            writer.writeRow();
            ++report.rows;
        }
        bcsv_cli::copyFooterOfPipe(reader, writer, columns, encoding.isStream(), drop);
        writer.close();
    });
    report.cells_changed = edits.changedCells();
    return report;
}

/// Thrown to discard an output that would have the same content as the input.
struct Unchanged {};

static Report editRowsOfFile(const Config& cfg, const std::string& in, const std::string& out) {
    Report report;
    bcsv_cli::PipeInput input;
    bcsv::Reader<bcsv::Layout> reader;
    if (!input.open(reader, in)) throw std::runtime_error(reader.getErrorMsg());
    if (out == "-") {
        report = editRows(cfg, reader, [](auto& writer, size_t level, size_t block, bcsv::FileFlags flags) {
            bcsv_cli::openOutput(writer, "-", false, level, block, flags);
        });
        bcsv_cli::noteIfInterrupted(in, reader);
        report.how = "rows written";
        return report;
    }
    try {
        bcsv_cli::writeViaTemp(in == out ? fs::canonical(in) : fs::path(out), [&](const fs::path& path) {
            report = editRows(cfg, reader, [&path](auto& writer, size_t level, size_t block, bcsv::FileFlags flags) {
                bcsv_cli::openOutput(writer, path.string(), true, level, block, flags);
            });
            bcsv_cli::noteIfInterrupted(in, reader);
            reader.close();   // Windows does not replace an open file
            const bool encoded = cfg.row_codec || cfg.file_codec || cfg.compression_level || cfg.block_size_kb || cfg.creation_time;
            if (cfg.dry_run || (in == out && !encoded && report.cells_changed == 0 && report.rows_deleted == 0)) throw Unchanged();
        });
        report.how = "rows written";
    } catch (const Unchanged&) {
    }
    return report;
}

static void print(const Config& cfg, const std::string& file, const Report& report, std::ostream& os) {
    if (cfg.json) {
        os << "{\"tool\":\"bcsvSed\",\"schema\":1,\"file\":" << jsonStr(file) << ",\"metadata_changed\":" << report.metadata_changed
           << ",\"rows\":" << report.rows << ",\"cells_changed\":" << report.cells_changed << ",\"rows_deleted\":" << report.rows_deleted
           << ",\"dry_run\":" << (cfg.dry_run ? "true" : "false") << ",\"how\":" << jsonStr(report.how) << "}\n";
        return;
    }
    os << file << ": ";
    const auto number = [](uint64_t n, const char* one, const char* more) { return std::to_string(n) + (n == 1 ? one : more); };
    if (cfg.editsRows()) os << number(report.cells_changed, " cell", " cells") << " changed, " << number(report.rows_deleted, " row", " rows") << " deleted";
    else                 os << number(report.metadata_changed, " metadata entry", " metadata entries") << " changed";
    os << (cfg.dry_run ? " (dry run)" : " (" + report.how + ")") << "\n";
}

int main(int argc, char* argv[]) {
    Config cfg;
    MetadataOptions header, footer;
    std::vector<std::string> where, parameters;
    std::string rows;

    CLI::App app{"Change the metadata or the rows of BCSV files.", "bcsvSed"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    cfg.files.addOptions(app);
    auto* in_place = app.add_flag("-i,--in-place", cfg.in_place, "Change the files themselves. Without -i and -o: to standard output");
    app.add_option("-o,--output", cfg.output_file, "Write the result to this file; - is standard output")->excludes(in_place);
    app.add_flag("--overwrite", cfg.overwrite, "-o: replace an existing file");
    app.add_flag("-n,--dry-run", cfg.dry_run, "Only report what would change");
    app.add_flag("-q,--quiet", cfg.quiet, "No report of what was done");
    app.add_flag("--json", cfg.json, "Report as one JSON object per file");
    app.add_option("--creation-time", cfg.creation_time, "Creation time in the header, seconds since 1970, 0 = unknown (default: as it is)");
    bcsv_cli::MetadataCondition::addOption(app, where);

    const char* const ROWS = "Rows";
    app.add_option("-e,--edit", cfg.assignments, "Assign a value to a column: \"column = expression\" (repeatable; each sees the results of those before)")
        ->type_name("ASSIGNMENT")->allow_extra_args(false)->group(ROWS);
    app.add_option("-c,--conditional", cfg.conditional, "-e: only in rows for which this is true")->type_name("EXPR")->group(ROWS);
    app.add_option("-d,--delete", cfg.deletion, "Delete the rows for which this is true")->type_name("EXPR")->group(ROWS);
    app.add_option("--rows", rows, "Change only these rows, e.g. '0:99,1000:'")->type_name("RANGES")->group(ROWS);
    app.add_option("--param", parameters, "Value of $NAME in the expressions: a number, true, false or a text (repeatable)")
        ->type_name("NAME=VALUE")->allow_extra_args(false)->group(ROWS);
    app.add_option("--row-codec", cfg.row_codec, "Row codec: delta, delta_sparse, zoh, flat (default: as it is)")
        ->check(CLI::IsMember(bcsv_cli::rowCodecChoices()))->group(ROWS);
    app.add_option("--file-codec", cfg.file_codec, "File codec: packet_lz4_batch, packet_zstd_batch, packet_lz4, packet, stream_lz4, stream")
        ->check(CLI::IsMember(bcsv_cli::fileCodecChoices()))->group(ROWS);
    app.add_option("--compression-level", cfg.compression_level, "Compression level of the file codec (0-9)")->check(CLI::Range(0, 9))->group(ROWS);
    app.add_option("--block-size", cfg.block_size_kb, "Packet size in KB")->check(CLI::PositiveNumber)->group(ROWS);

    header.add(app, "--metadata", "header");
    footer.add(app, "--footer-metadata", "footer");
    const char* const BOTH = "Metadata of header and footer";
    app.add_option("--remove-metadata", cfg.removed, "Remove a key, before any is set (repeatable)")
        ->type_name("KEY")->allow_extra_args(false)->group(BOTH);
    app.add_flag("--drop-metadata", cfg.drop, "Remove all metadata, before any is set")->group(BOTH);
    app.add_flag("--safe", cfg.safe, "-i: copy the file also if only its footer changes")->group(BOTH);

    app.footer(std::string(
        "One call changes either metadata or rows. Rows keep the encoding of the file.\n"
        "Metadata in the footer is replaced in place, whatever the size of the file; for\n"
        "metadata in the header the file is copied. A file that stays as it is is not written.\n\n") + bcsv_cli::EXPRESSION_HELP +
        "\nExit codes: 0 = done, 1 = not all files could be changed, 2 = argument error\n\n"
        "Examples:\n"
        "  bcsvSed --metadata operator=me --metadata-int run=42 -i data.bcsv\n"
        "  bcsvSed --footer-metadata checked=yes -i -r recordings/\n"
        "  bcsvSed -c \"status == 'FAULT'\" -e 'retries = retries + 1' -i run07.bcsv\n"
        "  bcsvSed -d 'quality < 0.1' run07.bcsv -o good.bcsv\n"
        "  cat run07.bcsv | bcsvSed -e 'temp = temp * 1.8 + 32' | bcsv2csv -");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    std::vector<std::string> files;
    try {
        cfg.header = header.values("--metadata");
        cfg.footer = footer.values("--footer-metadata");
        cfg.header.requireStorable(cfg.footer, SIZE_MAX);
        cfg.parameters = bcsv_cli::parseParameters(parameters);
        cfg.rows = bcsv_cli::parseIndexRangesUnbounded(rows);
        for (const std::string& text : where) cfg.conditions.emplace_back(text);
        if (cfg.editsMetadata() && cfg.editsRows()) throw std::invalid_argument("change metadata and rows with two calls");
        if (!cfg.editsMetadata() && !cfg.editsRows() && !cfg.creation_time) throw std::invalid_argument("nothing to do: give -e, -d or an option for metadata");
        if (!cfg.conditional.empty() && cfg.assignments.empty()) throw std::invalid_argument("-c selects the rows for -e; to delete rows use -d");
        files = cfg.files.collect();
        if (!cfg.in_place && cfg.output_file.empty()) cfg.output_file = "-";
        if (!cfg.in_place && files.size() != 1) throw std::invalid_argument("several files can only be changed in place (-i)");
        if (cfg.in_place && std::find(files.begin(), files.end(), "-") != files.end()) throw std::invalid_argument("-i needs files, not standard input");
        std::error_code ec;
        if (cfg.output_file != "-" && fs::exists(cfg.output_file)) {
            if (fs::equivalent(files[0], cfg.output_file, ec)) throw std::invalid_argument("the output is the input file; use -i");
            if (!cfg.overwrite) throw std::invalid_argument(cfg.output_file + " exists; use --overwrite to replace it");
        }
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }

    int exit_code = 0;
    for (const std::string& file : files) {
        try {
            const bool rows_only = cfg.editsRows();
            std::optional<bcsv_cli::FileInput> copy;
            std::string in = file;
            if (!rows_only || !cfg.conditions.empty()) in = copy.emplace(file).path();
            if (!cfg.conditions.empty() && !bcsv_cli::MetadataCondition::allHold(cfg.conditions, bcsv::detail::StoredFile(in))) {
                if (cfg.in_place) continue;
                throw std::runtime_error("does not have the metadata of --where-meta");
            }
            bcsv_cli::FileOutput piped(rows_only || cfg.dry_run || cfg.in_place ? std::string() : cfg.output_file);
            const std::string out = cfg.in_place ? in : piped.isStdout() ? piped.path() : cfg.output_file;
            Report report;
            if (rows_only)        report = editRowsOfFile(cfg, in, cfg.dry_run ? in : out);
            else                  report = editMetadata(cfg, in, out);
            piped.deliver();
            if (!cfg.quiet && (cfg.output_file != "-" || cfg.dry_run || cfg.json))
                print(cfg, file, report, cfg.output_file == "-" && !cfg.dry_run ? std::cerr : std::cout);
        } catch (const bcsv_cli::ExpressionError& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 2;
        } catch (const std::exception& e) {
            std::cerr << "bcsvSed: " << file << ": " << e.what() << "\n";
            exit_code = 1;
        }
    }
    return exit_code;
}
