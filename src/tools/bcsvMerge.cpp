/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvMerge.cpp
 * @brief Combines the changes that two files made to a common base: rows and metadata. Also a merge driver for git.
 */

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_app.h"
#include "file_merge.h"

namespace fs = std::filesystem;
using namespace bcsv_cli;

static void report(const Merge& merge, const std::string& name, bool json, bool quiet, std::ostream& os) {
    const bool clean = merge.conflicts.empty(), written = clean || merge.prefer != Prefer::FAIL;
    const char* const preferred = merge.prefer == Prefer::OURS ? "ours" : "theirs";
    if (json) {
        os << "{\"tool\":\"bcsvMerge\",\"schema\":1,\"file\":" << jsonStr(name) << ",\"clean\":" << (clean ? "true" : "false") << ",\"written\":" << (written ? "true" : "false")
           << ",\"rows\":" << merge.rows << ",\"changes_from_ours\":" << merge.from_ours << ",\"changes_from_theirs\":" << merge.from_theirs << ",\"conflicts\":[";
        for (size_t i = 0; i < merge.conflicts.size(); ++i) os << (i ? ",\n" : "\n") << merge.conflicts[i].json;
        os << "]}\n";
        return;
    }
    for (const Conflict& conflict : merge.conflicts)
        std::cerr << "CONFLICT" << (written ? std::string(" (took ") + preferred + ")" : std::string()) << " " << name << ": " << conflict.text << "\n";
    if (clean && !quiet) os << name << ": " << merge.rows << " rows, " << merge.from_ours << " changes from ours, " << merge.from_theirs << " from theirs\n";
    if (!written) std::cerr << "bcsvMerge: " << name << ": " << merge.conflicts.size() << " conflict(s), nothing written; --prefer ours or theirs decides them\n";
}

int main(int argc, char* argv[]) {
    Merge merge;
    std::string output, prefer = "fail";
    std::vector<std::string> git;
    bool in_place = false, overwrite = false, json = false, quiet = false;
    size_t window = 1024;

    CLI::App app{"Combine the changes that two BCSV files made to a common base.", "bcsvMerge"};
    argv = app.ensure_utf8(argv);
    setupVersionFlag(app, programName(argv[0]));
    app.add_option("BASE", merge.base, "The file from which both others were made");
    app.add_option("OURS", merge.ours, "One changed file; the result has its encoding");
    app.add_option("THEIRS", merge.theirs, "The other changed file");
    auto* output_option = app.add_option("-o,--output", output, "Write the result to this file; - is standard output");
    auto* in_place_option = app.add_flag("-i,--in-place", in_place, "Write the result to OURS")->excludes(output_option);
    app.add_flag("--overwrite", overwrite, "-o: replace an existing file");
    app.add_option("--prefer", prefer, "What to do where both changed the same: fail, or take ours or theirs")
        ->check(CLI::IsMember({"fail", "ours", "theirs"}))->capture_default_str();
    app.add_option("--window", window, "Rows to look ahead for where the files are equal again")->check(CLI::PositiveNumber)->capture_default_str();
    app.add_flag("-q,--quiet", quiet, "No report unless there are conflicts");
    app.add_flag("--json", json, "Report as JSON, with all conflicts");
    app.add_option("--git", git, "For git config merge.bcsv.driver \"bcsvMerge --git %O %A %B %L %P\", with *.bcsv merge=bcsv in .gitattributes")
        ->expected(3, 5)->excludes(output_option)->excludes(in_place_option);
    app.footer(
        "Rows: changes of different rows are both made; rows that both changed in a different way,\n"
        "or added at the same place, are a conflict. Metadata is merged key by key. If one side\n"
        "changed the columns, the other one may have changed only metadata.\n"
        "With a conflict nothing is written, unless --prefer decides it.\n\n"
        "Exit codes: 0 = merged, 1 = conflicts, 2 = error\n\n"
        "Examples:\n"
        "  bcsvMerge base.bcsv ours.bcsv theirs.bcsv -o merged.bcsv\n"
        "  bcsvMerge base.bcsv ours.bcsv theirs.bcsv -i --prefer theirs");
    if (auto rc = parseHandled(app, argc, argv, 2)) return *rc;

    try {
        if (!git.empty()) {
            merge.base = git[0];
            merge.ours = git[1];
            merge.theirs = git[2];
            in_place = true;
        }
        if (merge.theirs.empty()) throw std::invalid_argument("BASE, OURS and THEIRS are required (-h for help)");
        if (!in_place && output.empty()) throw std::invalid_argument("give -o FILE, or -i to write to OURS");
        if (in_place && isPipe(merge.ours)) throw std::invalid_argument("-i needs a file");
        std::error_code ec;
        if (!in_place && output != "-" && fs::exists(output)) {
            if (fs::equivalent(merge.ours, output, ec)) throw std::invalid_argument("the output is OURS; use -i");
            if (!overwrite) throw std::invalid_argument(output + " exists; use --overwrite to replace it");
        }
        merge.prefer = prefer == "ours" ? Prefer::OURS : prefer == "theirs" ? Prefer::THEIRS : Prefer::FAIL;
        const std::string name = git.size() > 4 ? git[4] : merge.ours;
        const FileInput base(merge.base), ours(merge.ours), theirs(merge.theirs);
        merge.base = base.path();
        merge.ours = ours.path();
        merge.theirs = theirs.path();
        FileOutput out(in_place ? ours.path() : output);
        mergeFiles(merge, out.path(), window);
        const bool written = merge.conflicts.empty() || merge.prefer != Prefer::FAIL;
        if (written) out.deliver();
        report(merge, name, json, quiet || !git.empty() || out.isStdout(), out.isStdout() ? std::cerr : std::cout);
        return written ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
}
