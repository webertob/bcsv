/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bench_macro_datasets.cpp
 * @brief Macro benchmark: full-file write and read throughput across dataset profiles
 *
 * Every mode writes the same rows of a profile to a file, reads it back, and is validated
 * cell by cell in a separate untimed pass. See bench_round_trip.hpp for what is timed.
 *
 *   Mode                  Row codec  File codec           Packets  Opened with
 *   CSV                   -          -                    -        bcsv::CsvWriter / CsvReader
 *   BCSV Default          delta      batch LZ4            8 MB     Writer(layout).open(path, true): pure library
 *                                                                  defaults, including the compression level
 *   BCSV Flexible         flat       batch LZ4            8 MB     WriterFlat, --compression
 *   BCSV Flexible ZoH     zoh        packet LZ4           64 KB    WriterZoH, --compression
 *   BCSV Flexible Delta   delta      packet LZ4           64 KB    WriterDelta, --compression
 *   BCSV Static [ZoH|Delta]          as Flexible, with a compile-time LayoutStatic
 *
 * The codec, packet size and level stored in each result row are read back from the file
 * header. Only library API that exists since v1.5.10 is used, so this source also builds
 * against older include/ trees (benchmark/compare_versions.py does that).
 *
 * Run with --help for the options.
 */

#include "bench_common.hpp"
#include "bench_datasets.hpp"
#include "bench_round_trip.hpp"
#include "bench_static_layouts.hpp"

#include <bcsv/bcsv.h>

#include <iostream>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string storage = "all";   // all | flexible | static
    std::string codec   = "all";   // all | default | dense | zoh | delta
    std::string data    = "timeseries";
    // Deliberately 1, not bcsv::DEFAULT_COMPRESSION_LEVEL: at the default level (LZ4HC) the
    // compressor dominates and hides changes in the row codecs. "BCSV Default" measures the
    // library default instead.
    size_t compression = 1;
    std::vector<bench::Scenario> scenarios;
    bench::RoundTripOptions trip;
    bool quiet = false;
};

/// Codecs shared by Flexible and Static layouts.
template<typename LayoutT>
void runCodecModes(const bench::DatasetProfile& profile, const bench::RowPool<LayoutT>& pool,
                   const std::string& prefix, size_t csvSize, const Options& o,
                   std::vector<bench::BenchmarkResult>& out)
{
    const auto wants = [&](const char* codec) { return o.codec == "all" || o.codec == codec; };
    const auto run = [&]<typename WriterT>(const std::string& mode, auto openWriter) {
        auto rows = bench::benchmarkMode<WriterT, bcsv::Reader<LayoutT>>(
            profile, pool, mode, o.data, ".bcsv", csvSize, o.scenarios, o.trip, openWriter);
        out.insert(out.end(), rows.begin(), rows.end());
    };

    if (wants("dense"))
        run.template operator()<bcsv::WriterFlat<LayoutT>>(prefix, [&](auto& writer, const std::string& path) {
            return writer.open(path, true, o.compression);
        });
    if (wants("zoh"))
        run.template operator()<bcsv::WriterZoH<LayoutT>>(prefix + " ZoH", [&](auto& writer, const std::string& path) {
            return writer.open(path, true, o.compression, 64, bcsv::FileFlags::ZERO_ORDER_HOLD);
        });
    if (wants("delta"))
        run.template operator()<bcsv::WriterDelta<LayoutT>>(prefix + " Delta", [&](auto& writer, const std::string& path) {
            return writer.open(path, true, o.compression, 64, bcsv::FileFlags::DELTA_ENCODING);
        });
}

std::vector<bench::BenchmarkResult> benchmarkProfile(const bench::DatasetProfile& profile, Options o) {
    if (o.trip.numRows == 0) o.trip.numRows = profile.default_rows;
    if (!o.quiet)
        std::cerr << "=== " << profile.name << ": " << profile.layout.columnCount() << " columns, "
                  << o.trip.numRows << " rows ===\n";

    std::vector<bench::BenchmarkResult> results;
    size_t csvSize = 0;
    const auto pool = bench::makeRowPool(profile, o.trip.numRows, o.data);

    if (o.storage == "all") {
        results = bench::benchmarkMode<bcsv::CsvWriter<bcsv::Layout>, bcsv::CsvReader<bcsv::Layout>>(
            profile, pool, "CSV", o.data, ".csv", 0, o.scenarios, o.trip,
            [](auto& writer, const std::string& path) { return writer.open(path, true); });
        csvSize = results.front().file_size;
    }
    if (o.storage != "static") {
        if (o.codec == "all" || o.codec == "default") {
            auto rows = bench::benchmarkMode<bcsv::Writer<bcsv::Layout>, bcsv::Reader<bcsv::Layout>>(
                profile, pool, "BCSV Default", o.data, ".bcsv", csvSize, o.scenarios, o.trip,
                [](auto& writer, const std::string& path) { return writer.open(path, true); });
            results.insert(results.end(), rows.begin(), rows.end());
        }
        runCodecModes(profile, pool, "BCSV Flexible", csvSize, o, results);
    }
    if (o.storage != "flexible") {
        const auto noStaticResult = [&](const std::string& status, const std::string& reason) {
            auto r = bench::makeResult(profile, o.trip.numRows, o.scenarios.front(), "BCSV Static", o.data);
            r.status = status;
            r.validation_error = reason;
            results.push_back(r);
        };
        const bool dispatched = bench_static::dispatchStaticLayoutForProfile(profile, [&]<typename StaticLayout>() {
            bench::RowPool<StaticLayout> staticPool;
            try {
                staticPool = bench::toStaticPool<StaticLayout>(pool);
            } catch (const std::exception& e) {
                return noStaticResult("error", e.what());
            }
            runCodecModes(profile, staticPool, "BCSV Static", csvSize, o, results);
        });
        if (!dispatched) noStaticResult("skipped", "no LayoutStatic registered for this profile");
    }
    return results;
}

void requireOneOf(const std::string& flag, const std::string& value, std::initializer_list<const char*> allowed) {
    std::string list;
    for (const char* a : allowed) {
        if (value == a) return;
        list += std::string(list.empty() ? "" : "|") + a;
    }
    throw std::runtime_error("unknown --" + flag + "=" + value + " (expected " + list + ")");
}

constexpr const char* HELP =
    "BCSV macro benchmark: write/read throughput per dataset profile and mode\n\n"
    "  --rows=N | --size=S|M|L|XL  rows per profile (10K/100K/500K/2M; default: profile default)\n"
    "  --profile=NAME              run one profile (default: all, see --list)\n"
    "  --scenario=LIST|all         read scenarios (default: baseline, see --list-scenarios)\n"
    "  --storage=all|flexible|static\n"
    "                              all also measures CSV\n"
    "  --codec=all|default|dense|zoh|delta\n"
    "  --data=timeseries|volatile  row generator (default: timeseries)\n"
    "  --compression=1..9          LZ4 level of all modes except 'BCSV Default' (default: 1)\n"
    "  --iterations=N              repeat each measurement, report the fastest (default: 3)\n"
    "  --no-validate               skip the untimed validation pass\n"
    "  --output=PATH               write JSON results\n"
    "  --build-type=NAME           recorded in the JSON (default: Release)\n"
    "  --no-cleanup                keep the benchmark files (location is printed)\n"
    "  --quiet, --list, --list-scenarios, --help\n\n"
    "Files are written to a directory of this process under TMPDIR.\n";

} // anonymous namespace

int main(int argc, char* argv[]) {
    const auto args = bench::parseArgs(argc, argv, {
        "rows", "size", "profile", "scenario", "storage", "codec", "data", "compression", "iterations",
        "no-validate", "output", "build-type", "quiet", "no-cleanup", "list", "list-scenarios", "help"});

    if (bench::hasArg(args, "help")) { std::cout << HELP; return 0; }
    if (bench::hasArg(args, "list")) {
        for (const auto& name : bench::getProfileNames()) std::cout << name << "\n";
        return 0;
    }
    if (bench::hasArg(args, "list-scenarios")) {
        for (const auto& s : bench::allScenarios()) std::cout << s.id << "\n";
        return 0;
    }

    Options o;
    std::vector<bench::DatasetProfile> profiles;
    try {
        o.storage = bench::getArgString(args, "storage", o.storage);
        o.codec   = bench::getArgString(args, "codec", o.codec);
        o.data    = bench::getArgString(args, "data", o.data);
        requireOneOf("storage", o.storage, {"all", "flexible", "static"});
        requireOneOf("codec", o.codec, {"all", "default", "dense", "zoh", "delta"});
        requireOneOf("data", o.data, {"timeseries", "volatile"});
        o.compression = bench::getArgSizeT(args, "compression", o.compression);
        if (o.compression < 1 || o.compression > 9) throw std::runtime_error("--compression must be 1-9");
        o.scenarios = bench::selectScenarios(bench::allScenarios(), bench::getArgString(args, "scenario", "baseline"));
        o.trip.numRows = bench::rowsFromArgs(args);
        o.trip.iterations = bench::getArgSizeT(args, "iterations", 3);
        if (o.trip.iterations < 1) throw std::runtime_error("--iterations must be >= 1");
        o.trip.validate = !bench::hasArg(args, "no-validate");
        o.trip.keepFile = bench::hasArg(args, "no-cleanup");
        if (o.trip.keepFile) bench::TempDir::process().keep();
        o.quiet = bench::hasArg(args, "quiet");

        const std::string filter = bench::getArgString(args, "profile", "");
        if (filter.empty()) profiles = bench::getAllProfiles();
        else                profiles.push_back(bench::getProfile(filter));
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << "\n";
        return 2;
    }

    std::vector<bench::BenchmarkResult> results;
    bench::Timer total;
    total.start();
    for (const auto& profile : profiles) {
        auto rows = benchmarkProfile(profile, o);
        if (!o.quiet) bench::printResultsTable(rows);
        results.insert(results.end(), rows.begin(), rows.end());
    }
    total.stop();
    if (!o.quiet) std::cerr << "Total time: " << std::fixed << std::setprecision(1) << total.elapsedSec() << " s\n";

    const std::string output = bench::getArgString(args, "output", "");
    if (!output.empty())
        bench::writeResultsJson(output, bench::PlatformInfo::gather(bench::getArgString(args, "build-type", "Release")),
                                results, total.elapsedSec());

    bool ok = true;
    for (const auto& r : results) {
        if (r.status != "error") continue;
        ok = false;
        std::cerr << "FAILED: " << r.dataset_name << " / " << r.mode << ": " << r.validation_error << "\n";
    }
    return ok ? 0 : 1;
}
