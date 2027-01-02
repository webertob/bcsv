/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvGrep.cpp
 * @brief Searches rows or metadata of BCSV files. Flags and exit codes are those of grep.
 */

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_expressions.h"
#include "cli_files.h"
#include "cli_io.h"
#include "cli_cells.h"

using bcsv_cli::jsonStr;

struct Config {
    bcsv_cli::FileArguments files;
    std::string conditional, cols, rows, type, section, format = "text";
    std::vector<std::string> texts, keys, values, where, parameter_pairs;
    bool   meta = false, user = false, ignore_case = false, invert = false, stats = false;
    bool   list = false, list_others = false, count = false, quiet = false, names = false;
    size_t max_count = 0, jobs = 1;

    bcsv::SamplerParameters parameters;
    std::vector<bcsv_cli::MetadataCondition> conditions;
    bcsv_cli::IndexRangeSet row_ranges;
    bool only_conditions = false;   ///< --where-meta alone: the files for which it holds are what is searched
};

struct Statistics {
    std::atomic<uint64_t> files{0}, files_matched{0}, files_skipped{0}, files_failed{0}, files_unfit{0}, rows_read{0}, matches{0};
    std::once_flag first_unfit;
    std::string    why_unfit;   ///< the first file that does not have the columns of --conditional
};

/// Where the lines for one file go. The header line of CSV is printed again only when it differs from the one before.
struct Output {
    std::string header;
    std::function<void(const std::string&)> print;
};

/// What is in front of a line of text: as for grep, the name of the file only if there can be several.
static std::string nameStart(const Config& cfg, const std::string& file) { return cfg.names ? file + ":" : ""; }

/// The beginning of each JSON line.
static std::string jsonStart(const std::string& file) {
    return "{\"tool\":\"bcsvGrep\",\"schema\":1,\"file\":" + jsonStr(file);
}

static std::string csvCell(const std::string& text) {
    std::string quoted = "\"";
    for (const char c : text) quoted.append(c == '"' ? 2 : 1, c);
    return quoted + '"';
}

/// Whether `text` has one of the texts of -e in it.
static bool hasText(const Config& cfg, const std::string& text) {
    return std::any_of(cfg.texts.begin(), cfg.texts.end(), [&](const std::string& part) {
        if (!cfg.ignore_case) return text.find(part) != std::string::npos;
        return std::search(text.begin(), text.end(), part.begin(), part.end(), [](char a, char b) { return bcsv_cli::lower(a) == bcsv_cli::lower(b); }) != text.end();
    });
}

/// Prints the matching entries of the metadata of a file and returns their number.
static size_t searchMetadata(const Config& cfg, const std::string& file, const bcsv::detail::StoredFile& stored, bool print, Output& out) {
    size_t found = 0;
    out.header = "file,section,key,type,value";
    const auto search = [&](const char* section, const bcsv::Metadata& metadata) {
        if (!cfg.section.empty() && cfg.section != section) return;
        for (const auto& [key, value] : metadata) {
            const auto any = [](const std::vector<std::string>& patterns, auto&& matches) {
                return patterns.empty() || std::any_of(patterns.begin(), patterns.end(), matches);
            };
            if (cfg.user && bcsv::Metadata::isReserved(key)) continue;
            if (!cfg.type.empty() && cfg.type != bcsv_cli::metadataType(value)) continue;
            if (!any(cfg.keys, [&, &key = key](const auto& pattern) { return bcsv_cli::textMatches(pattern, key, cfg.ignore_case); })) continue;
            if (!any(cfg.values, [&, &value = value](const auto& pattern) { return bcsv_cli::metadataMatches(value, pattern, cfg.ignore_case); })) continue;
            if (cfg.max_count != 0 && found == cfg.max_count) return;
            ++found;
            if (!print) continue;
            const std::string type = bcsv_cli::metadataType(value);
            if (cfg.format == "jsonl") {
                out.print(jsonStart(file) + ",\"section\":\"" + section + "\",\"key\":" + jsonStr(key) + ",\"type\":\"" + type +
                          "\",\"value\":" + bcsv_cli::metadataValue(value) + "}\n");
            } else if (cfg.format == "csv") {
                out.print(csvCell(file) + "," + section + "," + csvCell(key) + "," + type + "," + csvCell(bcsv_cli::metadataText(value)) + "\n");
            } else {
                out.print(nameStart(cfg, file) + section + ": " + bcsv_cli::metadataLine(key, value) + "\n");
            }
        }
    };
    search("header", stored.header.metadata());
    search("footer", stored.footer.metadata());
    return found;
}

/// Prints the matching rows of a file and returns their number.
static size_t searchRows(const Config& cfg, const std::string& file, bool print, Output& out, Statistics& stats) {
    bcsv_cli::RowInput input;
    auto& reader = input.reader();
    if (!input.open(file)) throw std::runtime_error(reader.getErrorMsg());
    const bcsv::Layout layout = reader.layout();

    bcsv::Sampler<bcsv::Layout> sampler(reader);
    for (const auto& [name, value] : cfg.parameters) sampler.setParameter(name, value);
    if (!cfg.conditional.empty())   // main() has checked the syntax, but the columns differ from file to file
        bcsv_cli::requireCompiled("--conditional", cfg.conditional, sampler.setConditional(cfg.conditional));

    const std::vector<size_t> selected = bcsv_cli::selectedColumns(cfg.cols, layout);
    std::vector<size_t> texts;
    for (size_t column = 0; column < layout.columnCount(); ++column)
        if (layout.columnType(column) == bcsv::ColumnType::STRING) texts.push_back(column);
    std::vector<bool> used(layout.columnCount());
    if (!cfg.conditional.empty()) used = bcsv_cli::columnsIn(cfg.conditional, cfg.parameters, layout);
    const bool fixed = !cfg.cols.empty() || cfg.format == "csv" || cfg.invert || (cfg.texts.empty() && std::find(used.begin(), used.end(), true) == used.end());

    bcsv_cli::IndexRangeCursor cursor(cfg.row_ranges);
    if (cfg.row_ranges.active() && cfg.row_ranges.ranges.back().second < SIZE_MAX) sampler.setRowLimit(cfg.row_ranges.ranges.back().second + 1);

    if (cfg.format == "csv" && print) {
        out.header = "file,row";
        for (const size_t column : selected) out.header += "," + csvCell(std::string(layout.columnName(column)));
    }
    size_t found = 0;
    std::vector<bool> shown = used;
    while ((cfg.max_count == 0 || found < cfg.max_count) && !cursor.exhausted(sampler.sourceRowPos()) && sampler.next()) {
        const uint64_t number = sampler.sourceRowPos() - 1;
        if (!cursor.contains(number)) continue;
        const bcsv::Row& row = sampler.row();
        if (!cfg.texts.empty()) {
            bool any = false;
            for (const size_t column : texts) {
                shown[column] = hasText(cfg, row.get<std::string>(column));
                any |= shown[column];
                shown[column] = shown[column] || used[column];
            }
            if (any == cfg.invert) continue;
        }
        ++found;
        if (!print) continue;
        std::vector<size_t> columns = selected;
        if (!fixed) std::erase_if(columns, [&shown](size_t column) { return !shown[column]; });
        if (cfg.format == "jsonl") {
            out.print(jsonStart(file) + ",\"row\":" + std::to_string(number) + ",\"match\":" + bcsv_cli::cellsAsJson(row, columns) + "}\n");
        } else if (cfg.format == "csv") {
            std::string line = csvCell(file) + "," + std::to_string(number);
            for (const size_t column : columns) {
                const bool is_text = layout.columnType(column) == bcsv::ColumnType::STRING;
                std::string cell = is_text ? csvCell(row.get<std::string>(column)) : bcsv_cli::cellText(row, column);
                if (!is_text) std::erase(cell, '"');   // nan
                line += "," + cell;
            }
            out.print(line + "\n");
        } else {
            out.print(nameStart(cfg, file) + std::to_string(number) + ": " + bcsv_cli::cellsAsText(row, columns) + "\n");
        }
    }
    stats.rows_read += reader.rowPos();
    return found;
}

/// Searches one file. Errors in it are reported, and the search goes on with the others, as grep does.
static void searchFile(const Config& cfg, const std::string& file, Output& out, Statistics& stats) {
    ++stats.files;
    const bool print = !cfg.list && !cfg.list_others && !cfg.count && !cfg.quiet;
    size_t found = 0;
    try {
        if (cfg.meta || !cfg.conditions.empty()) {
            const bcsv_cli::FileInput input(file);
            const bcsv::detail::StoredFile stored = bcsv_cli::openStored(input.path(), file);   // reads only header and footer
            const bool hold = bcsv_cli::MetadataCondition::allHold(cfg.conditions, stored);
            if (!hold && !cfg.only_conditions) {
                ++stats.files_skipped;
                return;
            }
            found = cfg.only_conditions ? hold : cfg.meta ? searchMetadata(cfg, file, stored, print, out) : searchRows(cfg, input.path(), print, out, stats);
        } else {
            found = searchRows(cfg, file, print, out, stats);
        }
    } catch (const bcsv_cli::ExpressionError& e) {   // other files may have the columns
        ++stats.files_unfit;
        std::call_once(stats.first_unfit, [&] { stats.why_unfit = file + ": " + e.what(); });
    } catch (const std::exception& e) {
        ++stats.files_failed;
        std::cerr << "bcsvGrep: " + bcsv_cli::errorIn(file, e.what()) + "\n";
        return;
    }
    stats.matches += found;
    stats.files_matched += found > 0;
    if (cfg.quiet) return;
    if ((cfg.list && found > 0) || (cfg.list_others && found == 0)) {
        if (cfg.format == "csv") out.header = "file";
        if (cfg.format == "jsonl")    out.print(jsonStart(file) + "}\n");
        else if (cfg.format == "csv") out.print(csvCell(file) + "\n");
        else                          out.print(file + (cfg.files.null ? '\0' : '\n'));
    } else if (cfg.count) {
        if (cfg.format == "csv") out.header = "file,count";
        if (cfg.format == "jsonl")    out.print(jsonStart(file) + ",\"count\":" + std::to_string(found) + "}\n");
        else if (cfg.format == "csv") out.print(csvCell(file) + "," + std::to_string(found) + "\n");
        else                          out.print(nameStart(cfg, file) + std::to_string(found) + "\n");
    }
}

/// Searches the files with cfg.jobs threads, and prints in the order of the files. The lines of the first file that
/// is not done are printed at once, and those of the others wait.
static void searchAll(const Config& cfg, const std::vector<std::string>& files, Statistics& stats) {
    std::atomic<size_t> next{0}, turn{0};   // the next file to search, and the one whose lines are printed
    std::mutex mutex;
    std::condition_variable next_turn;
    std::string header;                     // printed last; used only by the thread whose turn it is
    const auto work = [&] {
        for (size_t i; (i = next++) < files.size();) {
            std::string waiting;
            Output out;
            const auto flush = [&] {
                if (waiting.empty()) return;
                if (cfg.format == "csv" && !out.header.empty() && out.header != header) std::cout << (header = out.header) << "\n";
                std::cout << waiting;
                waiting.clear();
            };
            out.print = [&](const std::string& line) {
                waiting += line;
                if (turn == i) flush();
            };
            if (!cfg.quiet || stats.files_matched == 0) searchFile(cfg, files[i], out, stats);
            std::unique_lock lock(mutex);
            next_turn.wait(lock, [&] { return turn == i; });
            flush();
            ++turn;
            next_turn.notify_all();
        }
    };
    std::vector<std::thread> threads;
    for (size_t i = 1; i < std::min(cfg.jobs, files.size()); ++i) threads.emplace_back(work);
    work();
    for (std::thread& thread : threads) thread.join();
    bcsv_cli::flushStdout();
}

int main(int argc, char* argv[]) {
    Config cfg;
    bool jsonl = false, ignored = false;

    CLI::App app{"Search the rows or the metadata of BCSV files, as grep does in texts.", "bcsvGrep"};
    argv = app.ensure_utf8(argv);
    bcsv_cli::setupVersionFlag(app, bcsv_cli::programName(argv[0]));

    app.add_option("-e,--pattern", cfg.texts, "Rows with this text in a string column (repeatable: one of them). It is taken literally, not as a regular expression")
        ->type_name("TEXT")->allow_extra_args(false);
    auto* conditional = app.add_option("--conditional", cfg.conditional, "Rows for which this expression is true")->type_name("EXPR");
    app.add_flag("-i,--ignore-case", cfg.ignore_case, "Take A-Z and a-z as the same in texts and metadata (not in --conditional)");
    app.add_flag("-v,--invert-match", cfg.invert, "The rows that do not match");
    app.add_flag("-n,--line-number,-F,--fixed-strings", ignored, "As for grep; they are always on");
    app.add_option("--cols", cfg.cols, "Columns to print, by index range or name, e.g. 'time,3:5' (default: those that the condition uses or that have the text)")->type_name("RANGES");
    app.add_option("--rows", cfg.rows, "Only these rows, e.g. '0:99,1000:'")->type_name("RANGES");
    bcsv_cli::addParameterOption(app, cfg.parameter_pairs);
    bcsv_cli::MetadataCondition::addOption(app, cfg.where);

    const char* const META = "Metadata instead of rows";
    auto* meta = app.add_flag("--meta", cfg.meta, "Search the metadata; no row is read")->group(META);
    app.add_option("--key", cfg.keys, "Entries with this key, where * and ? are wildcards (repeatable: one must match)")
        ->type_name("PATTERN")->allow_extra_args(false)->needs(meta)->group(META);
    app.add_option("--value", cfg.values, "Entries with this value, with wildcards too (repeatable)")
        ->type_name("PATTERN")->allow_extra_args(false)->needs(meta)->group(META);
    app.add_option("--type", cfg.type, "Entries of this type")
        ->check(CLI::IsMember({"null", "bool", "int64", "uint64", "double", "string", "json", "bytes"}))->needs(meta)->group(META);
    app.add_option("--section", cfg.section, "Only entries in the header, or in the footer")
        ->check(CLI::IsMember({"header", "footer"}))->needs(meta)->group(META);
    app.add_flag("--user", cfg.user, "Leave out the reserved keys, bcsv.*")->needs(meta)->group(META);

    const char* const OUTPUT = "Output";
    auto* list = app.add_flag("-l,--files-with-matches", cfg.list, "Only the names of files with a match")->group(OUTPUT);
    auto* others = app.add_flag("-L,--files-without-match", cfg.list_others, "Only the names of files without a match")->group(OUTPUT)->excludes(list);
    app.add_flag("-c,--count", cfg.count, "Only the number of matches in each file")->group(OUTPUT)->excludes(list)->excludes(others);
    app.add_flag("-H,--with-filename", cfg.names, "The name of the file in each line also if there is only one")->group(OUTPUT);
    app.add_flag("-q,--quiet", cfg.quiet, "Nothing; the exit code tells")->group(OUTPUT);
    app.add_option("-m,--max-count", cfg.max_count, "Stop after this many matches in a file")->check(CLI::PositiveNumber)->group(OUTPUT);
    app.add_option("--format", cfg.format, "text, jsonl (one JSON object per line) or csv")
        ->check(CLI::IsMember({"text", "jsonl", "csv"}))->capture_default_str()->group(OUTPUT);
    app.add_flag("--jsonl", jsonl, "Short for --format jsonl")->group(OUTPUT);
    app.add_flag("--stats", cfg.stats, "Counters on standard error")->group(OUTPUT);
    app.add_option("-j,--jobs", cfg.jobs, "Files to search at the same time; 0: one per processor")->capture_default_str()->group(OUTPUT);
    cfg.files.addOptions(app);

    app.footer(std::string(
        "Without -e, --conditional, --meta and --where-meta the first argument is the\n"
        "TEXT, as for grep. A row must match -e and --conditional if both are given.\n"
        "--where-meta alone prints the names of the files for which it holds.\n\n") + bcsv_cli::EXPRESSION_HELP +
        "\nOutput: FILE:ROW: name=value ..., with rows counted from 0, or for --meta\n"
        "FILE:SECTION: key (type) = value. FILE: is left out if only one file is\n"
        "searched, as grep does; -H prints it. With --jsonl each line is an object:\n"
        "  {\"file\":...,\"row\":...,\"match\":{\"column\":value,...}}\n"
        "  {\"file\":...,\"section\":...,\"key\":...,\"type\":...,\"value\":...}\n\n"
        "Exit codes: 0 = something found, 1 = nothing found, 2 = error, also if\n"
        "something was found, but not with -q. Files without the columns of\n"
        "--conditional have no match.\n\n"
        "Examples:\n"
        "  bcsvGrep overcurrent run07.bcsv\n"
        "  bcsvGrep --conditional \"status == 'FAULT' && voltage > 12\" -r recordings/\n"
        "  bcsvGrep --where-meta operator=me --where-meta firmware=2.1 -r .\n"
        "  bcsvGrep --where-meta operator=me --conditional 'rpm > 9000' -l -r .\n"
        "  bcsvGrep --meta --key 'bcsv.col.*.unit' --jsonl -r . | jq -r .value | sort -u\n"
        "  bcsvGrep --meta --key operator --value me -l --null -r . |\n"
        "    xargs -0 -r bcsvSed --footer-metadata seen=1 -i\n"
        "  tail -c +1 -f live.bcsv | bcsvGrep --conditional 'rpm > 9000' -\n"
        "    (a file that grows: rows come when the packet that has them is complete)");

    if (auto rc = bcsv_cli::parseHandled(app, argc, argv, 2)) return *rc;
    Statistics stats;
    try {
        if (jsonl) cfg.format = "jsonl";
        if (cfg.jobs == 0) cfg.jobs = std::max(1u, std::thread::hardware_concurrency());
        cfg.parameters = bcsv_cli::parseParameters(cfg.parameter_pairs);
        for (const std::string& text : cfg.where) cfg.conditions.emplace_back(text, cfg.ignore_case);
        cfg.row_ranges = bcsv_cli::parseIndexRangesUnbounded(cfg.rows);
        if (conditional->count() > 0) bcsv_cli::requireCompiled("--conditional", cfg.conditional, bcsv::SamplerParser::parseConditional(cfg.conditional, cfg.parameters).second);
        cfg.only_conditions = !cfg.meta && cfg.texts.empty() && cfg.conditional.empty() && !cfg.conditions.empty();
        if (cfg.only_conditions) {
            cfg.list = !cfg.list_others && !cfg.count;
            const auto& paths = cfg.files.paths;
            if (!paths.empty() && paths[0] != "-" && !std::filesystem::exists(paths[0]))
                throw std::invalid_argument("there is no file " + paths[0] + "; with --where-meta a text to search for needs -e");
        } else if (!cfg.meta && cfg.texts.empty() && cfg.conditional.empty()) {
            if (cfg.files.paths.empty())
                throw std::invalid_argument("give a text to search for, --conditional or --meta");
            const std::string text = cfg.files.paths.front();
            cfg.texts.push_back(text);
            cfg.files.paths.erase(cfg.files.paths.begin());
            if (text.find("X[") != std::string::npos || text.find("==") != std::string::npos)
                throw std::invalid_argument("'" + text + "' looks like an expression; use --conditional for it (-c is --count, as in grep), or -e for a text");
        }
        if (std::find(cfg.texts.begin(), cfg.texts.end(), "") != cfg.texts.end()) throw std::invalid_argument("the text to search for is empty");
        if (cfg.meta && !(cfg.texts.empty() && cfg.conditional.empty()))
            throw std::invalid_argument("--meta searches no rows; to search the rows of files with certain metadata use --where-meta");
        if (cfg.invert && !cfg.conditional.empty()) {
            if (!cfg.texts.empty()) throw std::invalid_argument("-v needs either a text or --conditional");
            cfg.conditional = "!(" + cfg.conditional + ")";
        }
        if (cfg.invert && (cfg.meta || cfg.only_conditions)) throw std::invalid_argument("-v is for rows; files without a match are those of -L");

        if (cfg.list || cfg.list_others || cfg.quiet) cfg.max_count = 1;
        size_t unreadable = 0;
        const std::vector<std::string> files = cfg.files.collect(unreadable);
        cfg.names |= files.size() > 1 || cfg.files.recursive || !cfg.files.files_from.empty();
        searchAll(cfg, files, stats);
        if (cfg.stats) {
            std::cerr << "files=" << stats.files << "\nfiles_matched=" << stats.files_matched << "\nfiles_skipped_by_metadata=" << stats.files_skipped
                      << "\nfiles_failed=" << stats.files_failed << "\nrows_read=" << stats.rows_read << "\nmatches=" << stats.matches << "\n";
        }
        const bool found = stats.matches > 0;
        if (stats.files_unfit > 0 && !(cfg.quiet && found))
            std::cerr << "bcsvGrep: " << (stats.files_unfit < files.size() ? std::to_string(stats.files_unfit) + " of " + std::to_string(files.size()) +
                         " files have no match because --conditional does not fit them. The first one is " : "") << stats.why_unfit << "\n";
        const bool failed = stats.files_failed > 0 || unreadable > 0 || (stats.files_unfit > 0 && stats.files_unfit + stats.files_skipped == files.size());
        if (failed && !(cfg.quiet && found)) return 2;   // as grep
        return found ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
}
