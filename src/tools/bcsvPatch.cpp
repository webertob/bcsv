/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bcsvPatch.cpp
 * @brief Applies a patch of bcsvCompare --diff --format patch to a file, or shows it.
 */

#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#include <bcsv/bcsv.h>
#include "cli_app.h"
#include "file_patch.h"

namespace fs = std::filesystem;
using namespace bcsv_cli;

/// Shows the patch as the diff from which it was made.
static void describe(PatchReader& patch, bool json) {
    UnifiedPrinter unified(std::cout, false);
    JsonPrinter as_json(std::cout);
    if (json) as_json.begin(patch.files(), "bcsvPatch");
    else      unified.begin(patch.files());
    Hunk hunk;
    const auto show = [&] {
        if (hunk.rows.empty()) return;
        if (json) as_json.hunk(hunk, patch.packer(), {});
        else      unified.hunk(hunk, patch.packer(), {});
        hunk = {};
    };
    uint64_t base_row = 0, new_row = 0;   // behind the last row
    for (HunkRow row; patch.next(row);) {
        const uint64_t gap = row.row - (row.op == '+' ? new_row : base_row);
        if (gap > 0) show();
        base_row += gap;
        new_row += gap;
        hunk.add(row.op, base_row, new_row, std::move(row.bytes));
        base_row += row.op != '+';
        new_row += row.op != '-';
    }
    show();
    if (json) as_json.end(false, false);
}

int main(int argc, char* argv[]) {
    std::string base, patch_file, output;
    bool describe_only = false, json = false, in_place = false, overwrite = false, dry_run = false, reverse = false, quiet = false;

    CLI::App app{"Apply a patch to a BCSV file, as patch does for texts.", "bcsvPatch"};
    argv = app.ensure_utf8(argv);
    setupVersionFlag(app, programName(argv[0]));
    app.add_option("BASE", base, "BCSV file to change, or - for standard input; with --describe the patch");
    app.add_option("PATCH", patch_file, "Patch from bcsvCompare --diff --format patch");
    auto* output_option = app.add_option("-o,--output", output, "Write the result to this file; - is standard output");
    app.add_flag("-i,--in-place", in_place, "Change BASE itself")->excludes(output_option);
    app.add_flag("--overwrite", overwrite, "-o: replace an existing file");
    app.add_flag("-R,--reverse", reverse, "Undo the patch: BASE is the new file, the result the old one");
    app.add_flag("-n,--dry-run", dry_run, "Only check whether the patch fits");
    app.add_flag("-q,--quiet", quiet, "No report of what was done");
    auto* describe_option = app.add_flag("--describe", describe_only, "Show what the patch changes");
    app.add_flag("--json", json, "--describe: as JSON, like bcsvCompare --diff --format json")->needs(describe_option);
    app.footer(
        "The patch has the rows that it removes and one row around each change. Each of them,\n"
        "and each metadata value that changes, must be in BASE, or nothing is written.\n"
        "The result has the encoding of BASE.\n\n"
        "Exit codes: 0 = done, 1 = the patch does not fit the file, 2 = error\n\n"
        "Examples:\n"
        "  bcsvCompare --diff --format patch -o fix.bcsvpatch old.bcsv new.bcsv\n"
        "  bcsvPatch --describe fix.bcsvpatch\n"
        "  bcsvPatch old.bcsv fix.bcsvpatch -o new.bcsv\n"
        "  bcsvPatch -R new.bcsv fix.bcsvpatch -i");
    if (auto rc = parseHandled(app, argc, argv, 2)) return *rc;

    try {
        if (describe_only) {
            if (base.empty() || !patch_file.empty()) throw std::invalid_argument("--describe needs one file, the patch");
            const FileInput file(base);
            PatchReader patch(file.path(), reverse);
            patch.files().base = reverse ? "new" : "base";
            patch.files().changed = reverse ? "base" : "new";
            describe(patch, json);
            return 0;
        }
        if (patch_file.empty()) throw std::invalid_argument("BASE and PATCH are required (-h for help)");
        if (!in_place && output.empty() && !dry_run) output = "-";
        if (in_place && isPipe(base)) throw std::invalid_argument("-i needs a file");
        std::error_code ec;
        if (!output.empty() && output != "-" && fs::exists(output)) {
            if (fs::equivalent(base, output, ec)) throw std::invalid_argument("the output is the input file; use -i");
            if (!overwrite) throw std::invalid_argument(output + " exists; use --overwrite to replace it");
        }
        const FileInput in(base), patch_input(patch_file);
        PatchReader patch(patch_input.path(), reverse);
        FileOutput out(in_place || dry_run ? in.path() : output);
        const auto [removed, added] = applyPatch(patch, in.path(), out.path(), dry_run);
        out.deliver();
        if (!quiet && !out.isStdout()) {
            std::cout << (in_place || dry_run ? base : output) << ": " << removed << " rows removed, " << added << " rows added, "
                      << patch.files().header.size() + patch.files().footer.size() << " metadata entries changed"
                      << (dry_run ? " (dry run: the patch fits)" : "") << "\n";
        }
        return 0;
    } catch (const Refused& e) {
        std::cerr << "bcsvPatch: " << base << ": " << e.what() << "\n";
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
}
