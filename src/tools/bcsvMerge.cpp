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

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_app.h"
#include "file_merge.h"

using namespace bcsv_cli;

/// @param name    of OURS
/// @param output  what was written
static void report(const Merge& merge, const std::string& name, const std::string& output, bool json, bool quiet, std::ostream& os) {
    const size_t conflicts = merge.conflicts.size();
    const bool written = (merge.decided() || merge.keep_ours) && !merge.dry_run;
    if (json) {
        os << "{\"tool\":\"bcsvMerge\",\"schema\":1,\"file\":" << jsonStr(output) << ",\"clean\":" << (conflicts == 0 ? "true" : "false") << ",\"written\":" << (written ? "true" : "false")
           << ",\"rows\":" << merge.rows << ",\"changes_from_ours\":" << merge.from_ours << ",\"changes_from_theirs\":" << merge.from_theirs << ",\"conflicts\":[";
        for (size_t i = 0; i < conflicts; ++i) os << (i ? ",\n" : "\n") << merge.conflicts[i].json;
        os << "]}\n";
        return;
    }
    constexpr size_t SHOWN = 20;
    const char* const taken = merge.prefer == Prefer::THEIRS ? " (took theirs)" : merge.prefer == Prefer::OURS || merge.keep_ours ? " (kept ours)" : "";
    for (size_t i = 0; i < std::min(conflicts, SHOWN); ++i) std::cerr << "CONFLICT" << taken << " " << name << ": " << merge.conflicts[i].text << "\n";
    if (conflicts > SHOWN) std::cerr << "... and " << conflicts - SHOWN << " more conflicts; --json shows all\n";
    if (!merge.decided()) {
        std::cerr << "bcsvMerge: " << name << ": " << counted(conflicts, "conflict", "conflicts")
                  << (merge.keep_ours ? ", where the file has our side; all other changes are merged\n" : ", nothing written; --prefer ours or theirs decides them\n");
    } else if (!quiet) {
        os << output << ": " << counted(merge.rows, "row", "rows") << ", " << counted(merge.from_ours, "change", "changes") << " from ours, "
           << merge.from_theirs << " from theirs"
           << (merge.dry_run ? " (dry run)" : "") << "\n";
    }
}

int main(int argc, char* argv[]) {
    Merge merge;
    std::string output, prefer = "fail";
    std::vector<std::string> git;
    bool in_place = false, overwrite = false, json = false, quiet = false;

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
    app.add_flag("-n,--dry-run", merge.dry_run, "Only show whether there are conflicts");
    app.add_flag("-q,--quiet", quiet, "No report unless there are conflicts");
    app.add_flag("--json", json, "Report as JSON, with all conflicts");
    app.add_option("--git", git, "For git config merge.bcsv.driver \"bcsvMerge --git %O %A %B %P\", with *.bcsv merge=bcsv in .gitattributes")
        ->expected(3, 4)->excludes(output_option)->excludes(in_place_option);
    app.footer(
        "Rows: changes of different rows are both made. Rows that both changed in a\n"
        "different way, or added at the same place, are a conflict. Metadata is merged\n"
        "key by key. If one side changed the columns, the other one may have changed\n"
        "only metadata. With a conflict nothing is written, unless --prefer decides it.\n"
        "--git writes the merged file with our side at the conflicts, and git takes it\n"
        "for not merged.\n\n"
        "Exit codes: 0 = merged, 1 = conflicts, 2 = error\n\n"
        "Examples:\n"
        "  bcsvMerge base.bcsv ours.bcsv theirs.bcsv -o merged.bcsv\n"
        "  bcsvMerge base.bcsv ours.bcsv theirs.bcsv -i --prefer theirs\n"
        "After a conflict in git, to take their side there and keep all other changes (bash):\n"
        "  bcsvMerge <(git show :1:FILE) <(git show :2:FILE) <(git show :3:FILE) \\\n"
        "            --prefer theirs --overwrite -o FILE && git add FILE");
    if (auto rc = parseHandled(app, argc, argv, 2)) return *rc;

    try {
        if (!git.empty()) {
            merge.base = git[0];
            merge.ours = git[1];
            merge.theirs = git[2];
            merge.keep_ours = in_place = true;
        }
        if (merge.theirs.empty()) throw std::invalid_argument("BASE, OURS and THEIRS are required (-h for help)");
        if (!in_place && output.empty() && !merge.dry_run) throw std::invalid_argument("give -o FILE, or -i to write to OURS");
        if (in_place && isPipe(merge.ours)) throw std::invalid_argument("-i needs a file");
        checkOutput(output, {merge.base, merge.ours, merge.theirs}, overwrite);
        merge.prefer = prefer == "ours" ? Prefer::OURS : prefer == "theirs" ? Prefer::THEIRS : Prefer::FAIL;
        const std::string name = git.size() > 3 ? git[3] : merge.ours;
        std::optional<EditLock> lock;
        if (in_place) lock.emplace(merge.ours);
        const FileInput base(merge.base), ours(merge.ours), theirs(merge.theirs);
        merge.base = base.path();
        merge.ours = ours.path();
        merge.theirs = theirs.path();
        FileOutput out(in_place || merge.dry_run ? ours.path() : output);
        mergeFiles(merge, out.path());
        if (merge.decided()) out.deliver();
        report(merge, name, in_place || merge.dry_run || output == "-" ? name : output, json, quiet || !git.empty() || out.isStdout(), out.isStdout() ? std::cerr : std::cout);
        return merge.decided() ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
}
