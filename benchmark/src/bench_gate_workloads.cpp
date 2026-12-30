/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bench_gate_workloads.cpp
 * @brief Workloads of the release gates that bench_macro_datasets does not have
 *
 *   wide_idle      950 numeric/bool columns, 50 of them changing every row, the rest idle
 *   strings_mixed  40 string columns (constant, categorical, sometimes empty, unique) + 4 numbers
 *   open_N         N = 1 .. 65535 columns: time of Reader::open(), and of writing the header
 *   open_meta_*    the same with 10 columns and metadata in the header: 1 KiB in 32 pairs, 16 KiB
 *                  in 16 and in 512 pairs. A version without metadata opens the file without it.
 *
 * The command line and the JSON are those of bench_macro_datasets, so compare_versions.py
 * (--program=bench_gate_workloads) measures both the same way. In the rows of an open_N
 * profile, num_rows is the number of opens, read_time_ms the time of all of them together
 * (open only), write_time_ms the time of as many Writer open+close, file_size the size of
 * a file with no rows. Apart from metadata only library API that exists since v1.5.10 is used.
 */

#include "bench_common.hpp"
#include "bench_datasets.hpp"
#include "bench_round_trip.hpp"

#include <bcsv/bcsv.h>

#include <cstdio>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using bcsv::ColumnType;

std::string columnName(const char* prefix, size_t i) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%s_%05zu", prefix, i);
    return buf;
}

// ── wide_idle ───────────────────────────────────────────────────────

constexpr size_t WIDE_COLUMNS = 950;
constexpr size_t WIDE_ACTIVE_STRIDE = 19;   // 50 of 950 columns change every row

void fillWide(bcsv::Row& row, size_t r, bool volatileData) {
    for (size_t c = 0; c < WIDE_COLUMNS; ++c) {
        // Idle columns keep one value per column, apart from a rare step every 4096 rows.
        const size_t v = volatileData || c % WIDE_ACTIVE_STRIDE == 0 ? r : r / 4096;
        switch (row.layout().columnType(c)) {
            case ColumnType::BOOL:   row.set(c, ((v + c) & 1) != 0); break;
            case ColumnType::INT32:  row.set(c, static_cast<int32_t>(c * 1000 + v)); break;
            case ColumnType::UINT16: row.set(c, static_cast<uint16_t>(c + v)); break;
            case ColumnType::FLOAT:  row.set(c, static_cast<float>(c) + 0.25f * static_cast<float>(v)); break;
            default:                 row.set(c, static_cast<double>(c) + 1e-3 * static_cast<double>(v)); break;
        }
    }
}

bench::DatasetProfile wideIdleProfile() {
    constexpr ColumnType types[] = {ColumnType::FLOAT, ColumnType::INT32, ColumnType::DOUBLE,
                                    ColumnType::BOOL, ColumnType::UINT16};
    bench::DatasetProfile p;
    p.name = "wide_idle";
    p.description = "950 columns, 50 changing every row";
    for (size_t c = 0; c < WIDE_COLUMNS; ++c) p.layout.addColumn({columnName("sig", c), types[c % 5]});
    p.default_rows = 20'000;
    p.generate = [](bcsv::Row& row, size_t r) { fillWide(row, r, true); };
    p.generateTimeSeries = [](bcsv::Row& row, size_t r) { fillWide(row, r, false); };
    return p;
}

// ── strings_mixed ───────────────────────────────────────────────────

void fillStrings(bcsv::Row& row, size_t r, bool volatileData) {
    static const char* const STATES[] = {"IDLE", "RUNNING", "PAUSED", "FAULT", "CALIBRATING",
                                         "SHUTDOWN", "STARTING", "UNKNOWN"};
    const size_t step = volatileData ? r : r / 64;
    for (size_t c = 0; c < 10; ++c) {
        row.set(c, "/plant/line-7/station/" + std::to_string(c) + "/sensor-bus/primary-redundant");  // constant
        row.set(10 + c, std::string(STATES[(step + c) % 8]));                                        // categorical
        row.set(20 + c, (r + c) % 4 == 0 ? "warning: threshold " + std::to_string(step % 100)        // mostly empty
                                         : std::string());
        row.set(30 + c, bench::datagen::genUuid(r, c).substr(0, 24));                                // unique
    }
    row.set(40, static_cast<uint64_t>(1'700'000'000'000ULL + r));
    row.set(41, static_cast<uint32_t>(r));
    row.set(42, 20.0 + 0.001 * static_cast<double>(step));
    row.set(43, (step & 1) != 0);
}

bench::DatasetProfile stringsMixedProfile() {
    bench::DatasetProfile p;
    p.name = "strings_mixed";
    p.description = "40 string columns + 4 numbers";
    const char* const groups[] = {"path", "state", "note", "id"};
    for (size_t c = 0; c < 40; ++c) p.layout.addColumn({columnName(groups[c / 10], c), ColumnType::STRING});
    p.layout.addColumn({"time_ms", ColumnType::UINT64});
    p.layout.addColumn({"sequence", ColumnType::UINT32});
    p.layout.addColumn({"temperature", ColumnType::DOUBLE});
    p.layout.addColumn({"valid", ColumnType::BOOL});
    p.default_rows = 20'000;
    p.generate = [](bcsv::Row& row, size_t r) { fillStrings(row, r, true); };
    p.generateTimeSeries = [](bcsv::Row& row, size_t r) { fillStrings(row, r, false); };
    return p;
}

// ── open_N ──────────────────────────────────────────────────────────

struct OpenCase {
    const char* name;
    size_t      columns;
    size_t      opens;              // fixed, so that both versions do the same work
    size_t      pairs = 0;          // of metadata, each with a key of 16 characters
    size_t      value_size = 0;
};

constexpr OpenCase OPEN_CASES[] = {
    {"open_00001", 1, 2000}, {"open_00010", 10, 2000}, {"open_00100", 100, 1000},
    {"open_01000", 1000, 300}, {"open_10000", 10000, 50}, {"open_65535", 65535, 10},
    {"open_meta_1k", 10, 2000, 32, 16}, {"open_meta_16k", 10, 2000, 16, 1008},
    {"open_meta_16k_small", 10, 1000, 512, 16},
};

/// Metadata of the case for the next open(), if this version has it.
template<typename WriterT>
void setMetadata([[maybe_unused]] WriterT& writer, [[maybe_unused]] const OpenCase& oc) {
#if __has_include(<bcsv/metadata.h>)
    if constexpr (requires { writer.setMetadata(bcsv::Metadata()); }) {
        bcsv::Metadata metadata;
        for (size_t i = 0; i < oc.pairs; ++i) {
            std::string value;
            for (size_t k = 0; value.size() < oc.value_size; ++k) value += bench::datagen::genUuid(i, k);
            value.resize(oc.value_size);
            metadata.set(columnName("parameters", i), std::move(value));
        }
        writer.setMetadata(std::move(metadata));
    }
#endif
}

bench::BenchmarkResult benchmarkOpen(const OpenCase& oc, const std::string& data, size_t iterations) {
    bench::BenchmarkResult r;
    r.dataset_name = oc.name;
    r.mode = "Open";
    r.num_rows = oc.opens;
    r.num_columns = r.selected_columns = oc.columns;
    r.data = data;
    try {
        std::vector<bcsv::ColumnDefinition> columns;
        columns.reserve(oc.columns);
        constexpr ColumnType types[] = {ColumnType::DOUBLE, ColumnType::FLOAT, ColumnType::INT32,
                                        ColumnType::BOOL, ColumnType::STRING};
        for (size_t c = 0; c < oc.columns; ++c) columns.push_back({columnName("channel", c), types[c % 5]});
        const bcsv::Layout layout(columns);
        const std::string path = bench::tempFilePath(oc.name, ".bcsv");

        double write = std::numeric_limits<double>::max(), read = write;
        for (size_t it = 0; it < iterations; ++it) {
            bench::Timer timer;
            timer.start();
            for (size_t i = 0; i < oc.opens; ++i) {
                bcsv::Writer<bcsv::Layout> writer(layout);
                if (oc.pairs > 0) setMetadata(writer, oc);
                if (!writer.open(path, true)) throw std::runtime_error("write: " + writer.getErrorMsg());
                writer.close();
            }
            timer.stop();
            write = std::min(write, timer.elapsedMs());

            double sum = 0;
            for (size_t i = 0; i < oc.opens; ++i) {
                bcsv::Reader<bcsv::Layout> reader;
                timer.start();
                const bool ok = reader.open(path);
                timer.stop();
                if (!ok) throw std::runtime_error("read: " + reader.getErrorMsg());
                if (i == 0 && (reader.layout().columnCount() != oc.columns ||
                               reader.layout().columnName(oc.columns - 1) != columns.back().name ||
                               reader.layout().columnType(oc.columns - 1) != columns.back().type))
                    throw std::runtime_error("reader layout differs from the written one");
                sum += timer.elapsedMs();
                reader.close();
            }
            read = std::min(read, sum);
        }
        bench::readCodecIdentity(path, r);
        r.file_size = bench::validateFile(path);
        r.write_time_ms = write;
        r.read_time_ms = read;
        r.validation_passed = true;
        std::filesystem::remove(path);
    } catch (const std::exception& e) {
        r.status = "error";
        r.validation_error = e.what();
    }
    return r;
}

// ── round trip of the data profiles ─────────────────────────────────

std::vector<bench::BenchmarkResult> benchmarkData(const bench::DatasetProfile& profile, const std::string& storage,
                                                  const std::string& codec, const std::string& data,
                                                  size_t compression, bench::RoundTripOptions trip) {
    if (trip.numRows == 0) trip.numRows = profile.default_rows;
    const auto pool = bench::makeRowPool(profile, trip.numRows, data);
    const auto scenarios = bench::selectScenarios(bench::allScenarios(), "baseline");
    std::vector<bench::BenchmarkResult> results;
    size_t csvSize = 0;

    const auto run = [&]<typename WriterT, typename ReaderT>(const std::string& mode, const std::string& ext,
                                                             auto openWriter) {
        auto rows = bench::benchmarkMode<WriterT, ReaderT>(profile, pool, mode, data, ext, csvSize,
                                                           scenarios, trip, openWriter);
        results.insert(results.end(), rows.begin(), rows.end());
    };
    const auto wants = [&](const char* c) { return codec == "all" || codec == c; };
    using Reader = bcsv::Reader<bcsv::Layout>;

    if (storage == "all") {
        run.template operator()<bcsv::CsvWriter<bcsv::Layout>, bcsv::CsvReader<bcsv::Layout>>(
            "CSV", ".csv", [](auto& w, const std::string& p) { return w.open(p, true); });
        csvSize = results.front().file_size;
    }
    if (storage == "static") return results;   // no LayoutStatic for these profiles
    if (wants("default"))
        run.template operator()<bcsv::Writer<bcsv::Layout>, Reader>(
            "BCSV Default", ".bcsv", [](auto& w, const std::string& p) { return w.open(p, true); });
    if (wants("dense"))
        run.template operator()<bcsv::WriterFlat<bcsv::Layout>, Reader>(
            "BCSV Flexible", ".bcsv",
            [&](auto& w, const std::string& p) { return w.open(p, true, compression); });
    if (wants("zoh"))
        run.template operator()<bcsv::WriterZoH<bcsv::Layout>, Reader>(
            "BCSV Flexible ZoH", ".bcsv", [&](auto& w, const std::string& p) {
                return w.open(p, true, compression, 64, bcsv::FileFlags::ZERO_ORDER_HOLD);
            });
    if (wants("delta"))
        run.template operator()<bcsv::WriterDelta<bcsv::Layout>, Reader>(
            "BCSV Flexible Delta", ".bcsv", [&](auto& w, const std::string& p) {
                return w.open(p, true, compression, 64, bcsv::FileFlags::DELTA_ENCODING);
            });
    return results;
}

constexpr const char* HELP =
    "Release gate workloads; options as bench_macro_datasets\n\n"
    "  --profile=NAME  --rows=N (not used by open_N)  --iterations=N\n"
    "  --storage=all|flexible|static  --codec=all|default|dense|zoh|delta\n"
    "  --data=timeseries|volatile  --compression=1..9  --no-validate\n"
    "  --output=PATH  --build-type=NAME  --quiet  --list  --help\n";

} // anonymous namespace

int main(int argc, char* argv[]) {
    const auto args = bench::parseArgs(argc, argv, {"rows", "profile", "storage", "codec", "data", "compression",
                                                    "iterations", "no-validate", "output", "build-type", "quiet",
                                                    "list", "help"});
    if (bench::hasArg(args, "help")) { std::cout << HELP; return 0; }
    if (bench::hasArg(args, "list")) {
        std::cout << "wide_idle\nstrings_mixed\n";
        for (const auto& oc : OPEN_CASES) std::cout << oc.name << "\n";
        return 0;
    }

    std::vector<bench::BenchmarkResult> results;
    std::string output, buildType;
    bench::Timer total;
    total.start();
    try {
        const auto storage = bench::getArgString(args, "storage", "all");
        const auto codec = bench::getArgString(args, "codec", "all");
        const auto data = bench::getArgString(args, "data", "timeseries");
        const size_t compression = bench::getArgSizeT(args, "compression", 1);
        bench::RoundTripOptions trip;
        trip.numRows = bench::rowsFromArgs(args);
        trip.iterations = bench::getArgSizeT(args, "iterations", 3);
        trip.validate = !bench::hasArg(args, "no-validate");
        if (trip.iterations < 1) throw std::runtime_error("--iterations must be >= 1");
        output = bench::getArgString(args, "output", "");
        buildType = bench::getArgString(args, "build-type", "Release");

        const std::string filter = bench::getArgString(args, "profile", "");
        bool found = false;
        for (const auto& make : {&wideIdleProfile, &stringsMixedProfile}) {
            const auto profile = make();
            if (!filter.empty() && filter != profile.name) continue;
            found = true;
            const auto rows = benchmarkData(profile, storage, codec, data, compression, trip);
            results.insert(results.end(), rows.begin(), rows.end());
        }
        for (const auto& oc : OPEN_CASES) {
            if (!filter.empty() && filter != oc.name) continue;
            found = true;
            results.push_back(benchmarkOpen(oc, data, trip.iterations));
        }
        if (!found) throw std::runtime_error("unknown --profile=" + filter);
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << "\n";
        return 2;
    }
    total.stop();

    if (!bench::hasArg(args, "quiet")) bench::printResultsTable(results);
    if (!output.empty())
        bench::writeResultsJson(output, bench::PlatformInfo::gather(buildType), results, total.elapsedSec());

    bool ok = true;
    for (const auto& r : results) {
        if (r.status != "error") continue;
        ok = false;
        std::cerr << "FAILED: " << r.dataset_name << " / " << r.mode << ": " << r.validation_error << "\n";
    }
    return ok ? 0 : 1;
}
