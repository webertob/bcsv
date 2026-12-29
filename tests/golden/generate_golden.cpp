/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file generate_golden.cpp
 * @brief Writes the golden corpus with whatever BCSV sources it is compiled
 *        against. Built and run by generate_golden.sh; POSIX only.
 *
 *   generate_golden write <data_dir>      write data_dir/<version>/<case>.bcsv
 *   generate_golden reference <data_dir>  read every file of every version and
 *                                         write data_dir/reference_<version>.tsv
 *                                         (how THIS release reads the corpus)
 */

#include "golden_spec.hpp"
#include "golden_reference.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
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
    if (!writer.open(path, true, static_cast<size_t>(c.compressionLevel()), c.block_kb, c.fileCodecFlags())) {
        fail(c, "open failed: " + writer.getErrorMsg());
    }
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
        case golden::RowCodec::Flat:  writeCase<bcsv::WriterFlat<bcsv::Layout>>(c, path);  break;
        case golden::RowCodec::ZoH:   writeCase<bcsv::WriterZoH<bcsv::Layout>>(c, path);   break;
        case golden::RowCodec::Delta: writeCase<bcsv::WriterDelta<bcsv::Layout>>(c, path); break;
    }
}

void writeCorpus(const fs::path& data_dir) {
    const fs::path dir = data_dir / bcsv::version::STRING;
    fs::remove_all(dir);
    fs::create_directories(dir);
    for (const Case& c : golden::cases()) {
        const fs::path path = dir / (c.name + ".bcsv");
        if (c.crash) {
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
        } else {
            writeCaseAnyCodec(c, path);
        }
    }
    std::cout << "wrote " << golden::cases().size() << " files to " << dir.string() << "\n";
}

void writeReference(const fs::path& data_dir) {
    const fs::path path = data_dir / (std::string("reference_") + bcsv::version::STRING + ".tsv");
    std::ofstream out(path, std::ios::binary);
    out << "# file\tseq_rows\tseq_error\tda_rows\tpackets\tcsv_xxh64 (as read by " << bcsv::version::STRING << ")\n";
    for (const auto& version : golden::versions()) {
        for (const Case& c : golden::cases()) {
            const std::string rel = version + "/" + c.name + ".bcsv";
            const golden::Reading reading = golden::readReference(data_dir / rel, c);
            out << rel << '\t' << reading.toTsv() << '\n';
        }
    }
    if (!out.good()) throw std::runtime_error("cannot write " + path.string());
    std::cout << "wrote " << path.string() << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "write") {
            writeCorpus(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "reference") {
            writeReference(argv[2]);
            return 0;
        }
        std::cerr << "usage: generate_golden write|reference <data_dir>\n";
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << "\n";
        return 1;
    }
}
