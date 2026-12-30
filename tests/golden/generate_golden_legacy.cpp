/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file generate_golden_legacy.cpp
 * @brief Writes one directory of the golden corpus with the sources of a release
 *        older than 1.5.0 (or 1.5.0 without git). Built and run by
 *        generate_golden_legacy.sh; POSIX only.
 *
 *   generate_golden_legacy <data_dir/dir>
 *
 * Every file written without a crash is read back with the reader of the SAME
 * release and compared with the value formula, so a file that the current
 * library cannot read yet is still known to hold the right values. (1.0.3 as
 * tagged cannot: it writes its minor version from the major one and then refuses
 * the file. Such a refusal is reported for the refused releases only.)
 *
 * GOLDEN_API selects the writer interface of the release. 1.2.0's WriterZoH
 * needs FileFlags::ZERO_ORDER_HOLD passed to open(), as its C API and examples
 * do; without it the file is mislabelled and not even 1.2.0 can read it.
 *   10  1.0.x  Writer<Layout>::open(path, overwrite, level, flags)
 *   11  1.1.x  ... open(path, overwrite, level, blockKB, flags)
 *   12  1.2.0  WriterFlat / WriterZoH
 *   13  1.3.0+ plus WriterDelta
 */

#include "golden_legacy_spec.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using golden::Case;

namespace {

[[noreturn]] void fail(const Case& c, const std::string& what) {
    throw std::runtime_error(c.name + ": " + what);
}

template<typename Writer>
void writeCase(const Case& c, const fs::path& path) {
    const auto cols = golden::columns(c.schema);
    bcsv::Layout layout;
    for (const auto& col : cols) layout.addColumn({col.name, col.type});
    for (size_t i = 0; i < cols.size(); ++i) {
        if (layout.columnName(i) != cols[i].expected) {
            fail(c, "column " + std::to_string(i) + " was named '" + layout.columnName(i) +
                        "', golden_spec.hpp expects '" + cols[i].expected + "'");
        }
    }

    Writer writer(layout);
    const size_t level = static_cast<size_t>(c.compressionLevel());
    bcsv::FileFlags flags = c.fileCodecFlags();
#if GOLDEN_API <= 12
    // up to 1.2.0 the caller passes the row codec flag; the writer does not add it
    if (c.row_codec == golden::RowCodec::ZoH) flags = flags | golden::wireFlag(golden::ZOH_BIT);
#endif
#if GOLDEN_API == 10
    const bool open = writer.open(path, true, level, flags);
#else
    const bool open = writer.open(path, true, level, c.block_kb, flags);
#endif
    if (!open) fail(c, "open failed");
    if (c.empty_packets) writer.flush();
    bool doubled = false;
    for (uint32_t r = 0; r < c.rows; ++r) {
        golden::fillRow(writer.row(), c.schema, cols, r);
        writer.writeRow();
        const bool flush_allowed = !c.crash || r + 1 <= c.durable;
        if (c.flush_every != 0 && (r + 1) % c.flush_every == 0 && flush_allowed) {
            writer.flush();
            if (c.empty_packets && !doubled) {
                writer.flush();
                doubled = true;
            }
        }
    }
    if (c.crash) {
        std::_Exit(0);   // no destructors, no stream flush: the writer is gone
    }
    writer.close();
}

void writeCaseAnyCodec(const Case& c, const fs::path& path) {
    switch (c.row_codec) {
#if GOLDEN_API < 12
        case golden::RowCodec::Flat:
        case golden::RowCodec::ZoH:   writeCase<bcsv::Writer<bcsv::Layout>>(c, path);     break;
#else
        case golden::RowCodec::Flat:  writeCase<bcsv::WriterFlat<bcsv::Layout>>(c, path);  break;
        case golden::RowCodec::ZoH:   writeCase<bcsv::WriterZoH<bcsv::Layout>>(c, path);   break;
#endif
#if GOLDEN_API >= 13
        case golden::RowCodec::Delta: writeCase<bcsv::WriterDelta<bcsv::Layout>>(c, path); break;
#endif
        default: fail(c, "this release has no such row codec");
    }
}

/// Read the file back with the release that wrote it.
void verify(const Case& c, const fs::path& path, bool may_refuse) {
    const auto cols = golden::columns(c.schema);
    bcsv::Reader<bcsv::Layout> reader;
    if (!reader.open(path)) {
        if (!may_refuse) fail(c, "the release cannot open its own file");
        std::cout << "note: the release refuses its own " << path.filename().string() << "\n";
        return;
    }
    uint64_t rows = 0;
    try {
        while (reader.readNext()) {
            const std::string diff = golden::checkRow(reader.row(), c.schema, cols, rows);
            if (!diff.empty()) fail(c, "the release reads its own file differently: " + diff);
            ++rows;
        }
    } catch (const std::exception& ex) {
        fail(c, "after " + std::to_string(rows) + " rows the release throws: " + ex.what());
    }
    if (rows != c.rows) {
        fail(c, "the release reads " + std::to_string(rows) + " of " + std::to_string(c.rows) + " rows");
    }
}

void writeFile(const Case& c, const fs::path& path, bool may_refuse) {
    if (!c.crash) {
        writeCaseAnyCodec(c, path);
        verify(c, path, may_refuse);
        return;
    }
    const pid_t pid = fork();
    if (pid < 0) fail(c, "fork failed");
    if (pid == 0) {
        try {
            writeCaseAnyCodec(c, path);
        } catch (const std::exception& ex) {
            std::cerr << ex.what() << "\n";
        }
        std::_Exit(1);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fail(c, "the crashing writer process failed");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) {
            std::cerr << "usage: generate_golden_legacy <data_dir/dir>\n";
            return 2;
        }
        const fs::path dir = argv[1];
        const std::string name = dir.filename().string();
        for (const auto* list : {&golden::refusedReleases(), &golden::readableReleases()}) {
            for (const golden::Release& release : *list) {
                if (release.dir != name) continue;
                fs::remove_all(dir);
                fs::create_directories(dir);
                for (const std::string& case_name : release.cases) {
                    writeFile(golden::legacyCase(case_name), dir / (case_name + ".bcsv"),
                              list == &golden::refusedReleases());
                }
                std::cout << "wrote " << release.cases.size() << " files to " << dir.string() << "\n";
                return 0;
            }
        }
        std::cerr << name << " is not a directory of golden_legacy_spec.hpp\n";
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << "\n";
        return 1;
    }
}
