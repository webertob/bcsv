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
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_expressions.h"
#include "cli_edit.h"
#include "cli_files.h"
#include "cli_io.h"
#include "row_edits.h"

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
        bcsv_cli::addMetadata(metadata, strings, prefix, bcsv_cli::textValue);
        bcsv_cli::addMetadata(metadata, jsons, prefix + "-json", bcsv_cli::jsonValue);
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
        bcsv_cli::addMetadata(metadata, ints, prefix + "-int", number(int64_t{}));
        bcsv_cli::addMetadata(metadata, uints, prefix + "-uint", number(uint64_t{}));
        bcsv_cli::addMetadata(metadata, floats, prefix + "-float", number(double{}));
        bcsv_cli::addMetadata(metadata, bools, prefix + "-bool", [](const std::string& text) -> bcsv::MetadataValue {
            if (text != "true" && text != "false") throw std::invalid_argument("expected true or false, got '" + text + "'");
            return text == "true";
        });
        bcsv_cli::addMetadata(metadata, files, prefix + "-file", [](const std::string& path) -> bcsv::MetadataValue {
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

    bool editsMetadata() const { return drop || !removed.empty() || !header.empty() || !footer.empty(); }
    bool editsRows() const { return !deletion.empty() || !assignments.empty(); }
};

/// What was done with a file.
struct Report {
    size_t      metadata_changed = 0;
    uint64_t    rows = 0, cells_changed = 0, rows_deleted = 0;
    std::string how = "unchanged";
};

/// @param name  of the input; `in` can be a copy of a pipe
static Report editMetadata(const Config& cfg, const std::string& name, const std::string& in, const std::string& out) {
    Report report;
    bcsv::Metadata old_header, old_footer;
    {
        const bcsv::detail::StoredFile file = bcsv_cli::openStored(in, name);
        bcsv_cli::noteIfInterrupted(name, file.header, file.has_footer);
        old_header = file.header.metadata();
        old_footer = file.footer.metadata();
        report.rows = file.footer.rowCount();
    }
    bcsv::Metadata header = cfg.drop ? bcsv::Metadata() : old_header, footer = cfg.drop ? bcsv::Metadata() : old_footer;
    for (const std::string& key : cfg.removed) {
        const bool in_header = header.erase(key), in_footer = footer.erase(key);
        if (!in_header && !in_footer) std::cerr << "bcsvSed: " << name << ": no metadata " << jsonStr(key) << " to remove\n";
    }
    header.merge(cfg.header);
    footer.merge(cfg.footer);
    report.metadata_changed = bcsv_cli::compareMetadata(old_header, header).size() + bcsv_cli::compareMetadata(old_footer, footer).size();
    const bool changed = report.metadata_changed > 0 || cfg.creation_time;
    if (!cfg.dry_run && (changed || in != out)) report.how = bcsv_cli::replaceMetadata(in, out, header, footer, cfg.safe, cfg.creation_time);
    return report;
}

static Report editRows(const Config& cfg, const std::string& name, const std::string& in, const std::string& out) {
    Report report;
    bcsv_cli::RowInput input;
    auto& reader = input.reader();
    if (!input.open(in)) throw std::runtime_error(reader.getErrorMsg());
    const bcsv::Layout layout = reader.layout();
    bcsv_cli::RowEdits edits(layout);
    for (const auto& [parameter, value] : cfg.parameters) edits.setParameter(parameter, value);
    if (!cfg.deletion.empty()) bcsv_cli::requireCompiled("-d", cfg.deletion, edits.setDelete(cfg.deletion));
    if (!cfg.conditional.empty()) bcsv_cli::requireCompiled("-c", cfg.conditional, edits.setConditional(cfg.conditional));
    for (const std::string& assignment : cfg.assignments) bcsv_cli::requireCompiled("-e", assignment, edits.addAssignment(assignment));

    /// Passes all rows through `row`, and calls write() for each that is not deleted.
    const auto changeRows = [&](bcsv::Row& row, auto&& write) {
        bcsv_cli::IndexRangeCursor cursor(cfg.rows);
        for (uint64_t number = 0; reader.readNext(); ++number) {
            row = reader.row();
            if (cursor.contains(number)) {
                try {
                    if (!edits.apply(row)) {
                        ++report.rows_deleted;
                        continue;
                    }
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error("row " + std::to_string(number) + ": " + e.what());
                }
            }
            write();
            ++report.rows;
        }
        report.cells_changed = edits.changedCells();
        bcsv_cli::noteIfInterrupted(name, reader);
    };
    if (cfg.dry_run) {
        bcsv::Row row(layout);
        changeRows(row, [] {});
        return report;
    }

    const std::vector<size_t> columns = bcsv_cli::allColumns(layout);
    const bool stream = reader.fileHeader().hasFlag(bcsv::FileFlags::STREAM_MODE);
    const char* const drop = cfg.deletion.empty() ? nullptr : "nulls_filled";   // a count of rows
    const auto writeTo = [&](const std::string& path) {
        bcsv_cli::writeLike(reader.fileHeader(), layout, cfg.creation_time, path,
            [&](auto& writer) { bcsv_cli::copyMetadata(reader, writer, columns, stream, drop); },
            [&](auto& writer) {
                changeRows(writer.row(), [&] { writer.writeRow(); });
                bcsv_cli::copyFooterOfPipe(reader, writer, columns, stream, drop);
            });
    };
    report.how = bcsv_cli::withFormat("rows written", reader.fileHeader());
    if (out == "-") {
        writeTo(out);
        bcsv_cli::flushStdout();
        return report;
    }
    bcsv_cli::writeViaTemp(out, [&](const fs::path& path) {
        writeTo(path.string());
        reader.close();   // Windows does not replace an open file
        const bool changed = in != out || cfg.creation_time || report.cells_changed > 0 || report.rows_deleted > 0;
        if (!changed) report.how = "unchanged";
        return changed;
    });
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
    bcsv_cli::addParameterOption(app, parameters)->group(ROWS);

    header.add(app, "--metadata", "header");
    footer.add(app, "--footer-metadata", "footer");
    const char* const BOTH = "Metadata of header and footer";
    app.add_option("--remove-metadata", cfg.removed, "Remove a key, before any is set (repeatable)")
        ->type_name("KEY")->allow_extra_args(false)->group(BOTH);
    app.add_flag("--drop-metadata", cfg.drop, "Remove all metadata, before any is set")->group(BOTH);
    app.add_flag("--safe", cfg.safe, "-i: copy the file also if only its footer changes")->group(BOTH);

    app.footer(std::string(
        "One call changes either metadata or rows. The encoding stays as it is, but the\n"
        "result is always a file of BCSV 1.6. Rows are deleted (-d) before the others\n"
        "are changed (-e). Metadata in the footer is replaced in place, whatever the\n"
        "size of the file; for metadata in the header the file is copied. A file that\n"
        "stays as it is is not written.\n\n") + bcsv_cli::EXPRESSION_HELP +
        "\nExit codes: 0 = done, 1 = not all files could be changed, 2 = argument error\n\n"
        "Examples:\n"
        "  bcsvSed --metadata operator=me --metadata-int run=42 -i data.bcsv\n"
        "  bcsvSed --footer-metadata checked=yes -i -r recordings/\n"
        "  bcsvSed -c \"status == 'FAULT'\" -e 'retries = retries + 1' -i run07.bcsv\n"
        "  bcsvSed -d 'quality < 0.1' run07.bcsv -o good.bcsv\n"
        "  cat run07.bcsv | bcsvSed -e 'temp = temp * 1.8 + 32' | bcsv2csv -");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;

    std::vector<std::string> files;
    size_t unreadable = 0;
    try {
        cfg.header = header.values("--metadata");
        cfg.footer = footer.values("--footer-metadata");
        cfg.header.requireStorable(cfg.footer, SIZE_MAX);
        cfg.parameters = bcsv_cli::parseParameters(parameters);
        // An empty one is a mistake, such as a shell variable that is not set: without -c all rows are changed.
        for (const auto& [option, text] : {std::pair("-c", &cfg.conditional), std::pair("-d", &cfg.deletion), std::pair("--rows", &rows)})
            if (app.count(option) > 0 && text->empty()) throw std::invalid_argument(std::string(option) + " is empty");
        // The syntax is checked before any file is changed. Which columns there are depends on the file.
        using bcsv::SamplerParser;
        for (const auto& [option, text] : {std::pair("-c", &cfg.conditional), std::pair("-d", &cfg.deletion)})
            if (!text->empty()) bcsv_cli::requireCompiled(option, *text, SamplerParser::parseConditional(*text, cfg.parameters).second);
        for (const std::string& assignment : cfg.assignments)
            bcsv_cli::requireCompiled("-e", assignment, SamplerParser::parseAssignment(assignment, cfg.parameters).parse_result);
        cfg.rows = bcsv_cli::parseIndexRangesUnbounded(rows);
        for (const std::string& text : where) cfg.conditions.emplace_back(text);
        if (cfg.editsMetadata() && cfg.editsRows()) throw std::invalid_argument("change metadata and rows with two calls");
        if (!cfg.editsMetadata() && !cfg.editsRows() && !cfg.creation_time) throw std::invalid_argument("nothing to do: give -e, -d or an option for metadata");
        if (!cfg.conditional.empty() && cfg.assignments.empty()) throw std::invalid_argument("-c selects the rows for -e; to delete rows use -d");
        files = cfg.files.collect(unreadable);
        if (!cfg.in_place && cfg.output_file.empty()) cfg.output_file = "-";
        if (!cfg.in_place && files.size() != 1) throw std::invalid_argument("several files can only be changed in place (-i)");
        if (cfg.in_place && std::any_of(files.begin(), files.end(), bcsv_cli::isPipe)) throw std::invalid_argument("-i needs files, not pipes");
        if (!cfg.in_place) bcsv_cli::checkOutput(cfg.output_file, files, cfg.overwrite);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }

    int exit_code = unreadable > 0;
    std::set<fs::path> done;   // a file that is named twice is changed once
    for (const std::string& file : files) {
        try {
            std::error_code ec;
            if (cfg.in_place && !done.insert(fs::weakly_canonical(file, ec)).second) continue;
            std::optional<bcsv_cli::EditLock> lock;
            if (cfg.in_place && !cfg.dry_run) lock.emplace(file);
            const bool edits_rows = cfg.editsRows();
            std::optional<bcsv_cli::FileInput> copy;
            std::string in = file;
            if (!edits_rows || !cfg.conditions.empty()) in = copy.emplace(file).path();
            if (!cfg.conditions.empty() && !bcsv_cli::MetadataCondition::allHold(cfg.conditions, bcsv_cli::openStored(in, file))) {
                if (cfg.in_place) continue;
                throw std::runtime_error("does not have the metadata of --where-meta");
            }
            bcsv_cli::FileOutput piped(edits_rows || cfg.dry_run || cfg.in_place ? std::string() : cfg.output_file);
            const std::string out = cfg.in_place || cfg.dry_run ? in : piped.isStdout() ? piped.path() : cfg.output_file;
            const Report report = edits_rows ? editRows(cfg, file, in, out) : editMetadata(cfg, file, in, out);
            piped.deliver();
            if (!cfg.quiet && (cfg.output_file != "-" || cfg.dry_run || cfg.json))
                print(cfg, file, report, cfg.output_file == "-" && !cfg.dry_run ? std::cerr : std::cout);
        } catch (const std::exception& e) {
            std::cerr << "bcsvSed: " << bcsv_cli::errorIn(file, e.what()) << "\n";
            exit_code = 1;
        }
    }
    return exit_code;
}
