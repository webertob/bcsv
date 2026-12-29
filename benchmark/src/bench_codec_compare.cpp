/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bench_codec_compare.cpp
 * @brief Comprehensive codec comparison: all 5 file codecs × {Flat,ZoH,Delta} × {Flexible,Static} + CSV baseline
 *
 * Runs write/read round-trips for every codec × row-codec × layout combination
 * on all dataset profiles, with interleaved iterations to neutralize thermal
 * throttling.  Static candidates are auto-skipped for profiles that lack a
 * compile-time LayoutStatic definition.
 *
 * Candidates:
 *   File codecs:   CSV, PacketRaw, PacketLZ4, StreamRaw, StreamLZ4, BatchLZ4
 *   Row codecs:    Flat/Dense (WriterFlat<L>), ZoH (WriterZoH<L>), Delta (WriterDelta<L>)
 *   Layouts:       Flexible (Layout), Static (LayoutStatic<...>)
 *   CSV only runs with Flat/Flexible (ZoH/Delta and Static are binary-only).
 *
 * Usage:
 *   bench_codec_compare [--rows=N] [--iterations=N] [--profile=NAME|all]
 *                       [--storage=both|flexible|static] [--json=PATH]
 */

#include "bench_common.hpp"
#include "bench_datasets.hpp"
#include "bench_round_trip.hpp"
#include "bench_static_layouts.hpp"

#include <bcsv/bcsv.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace {

// ============================================================================
// Candidate descriptor  (file-codec × row-codec)
// ============================================================================

enum class RowCodec { Flat, ZoH, Delta };

struct Candidate {
    std::string     label;
    size_t          compressionLevel;
    bcsv::FileFlags flags;
    bool            isCsv;
    RowCodec        rowCodec;
    bool            isStatic;        // true → use LayoutStatic dispatch
};

enum class StorageFilter { Both, Flexible, Static };

std::vector<Candidate> buildCandidates(StorageFilter storage) {
    std::vector<Candidate> c;

    const bool wantFlex   = (storage != StorageFilter::Static);
    const bool wantStatic = (storage != StorageFilter::Flexible);

    // Helper: add a candidate for flex and/or static
    auto add = [&](const std::string& label, size_t comp, bcsv::FileFlags flags,
                   bool csv, RowCodec rowCodec) {
        if (wantFlex)
            c.push_back({label, comp, flags, csv, rowCodec, false});
        if (wantStatic && !csv)
            c.push_back({label + "(S)", comp, flags, false, rowCodec, true});
    };

    // --- Flat (dense) row codec ---
    add("CSV",       0, bcsv::FileFlags::NONE,        true,  RowCodec::Flat);
    add("PktRaw",    0, bcsv::FileFlags::NONE,        false, RowCodec::Flat);
    add("PktLZ4",    1, bcsv::FileFlags::NONE,        false, RowCodec::Flat);
    add("StrmRaw",   0, bcsv::FileFlags::STREAM_MODE, false, RowCodec::Flat);
    add("StrmLZ4",   1, bcsv::FileFlags::STREAM_MODE, false, RowCodec::Flat);
#ifdef BCSV_HAS_BATCH_CODEC
    add("BatchLZ4",  1, bcsv::FileFlags::BATCH_COMPRESS, false, RowCodec::Flat);
#endif
    // --- ZoH row codec ---
    add("PktRaw+ZoH",  0, bcsv::FileFlags::ZERO_ORDER_HOLD,        false, RowCodec::ZoH);
    add("PktLZ4+ZoH",  1, bcsv::FileFlags::ZERO_ORDER_HOLD,        false, RowCodec::ZoH);
    add("StrmRaw+ZoH", 0, bcsv::FileFlags::STREAM_MODE | bcsv::FileFlags::ZERO_ORDER_HOLD, false, RowCodec::ZoH);
    add("StrmLZ4+ZoH", 1, bcsv::FileFlags::STREAM_MODE | bcsv::FileFlags::ZERO_ORDER_HOLD, false, RowCodec::ZoH);
#ifdef BCSV_HAS_BATCH_CODEC
    add("BatchLZ4+ZoH",1, bcsv::FileFlags::BATCH_COMPRESS | bcsv::FileFlags::ZERO_ORDER_HOLD, false, RowCodec::ZoH);
#endif
    // --- Delta row codec ---
    add("PktRaw+Delta",  0, bcsv::FileFlags::DELTA_ENCODING,        false, RowCodec::Delta);
    add("PktLZ4+Delta",  1, bcsv::FileFlags::DELTA_ENCODING,        false, RowCodec::Delta);
    add("StrmRaw+Delta", 0, bcsv::FileFlags::STREAM_MODE | bcsv::FileFlags::DELTA_ENCODING, false, RowCodec::Delta);
    add("StrmLZ4+Delta", 1, bcsv::FileFlags::STREAM_MODE | bcsv::FileFlags::DELTA_ENCODING, false, RowCodec::Delta);
#ifdef BCSV_HAS_BATCH_CODEC
    add("BatchLZ4+Delta",1, bcsv::FileFlags::BATCH_COMPRESS | bcsv::FileFlags::DELTA_ENCODING, false, RowCodec::Delta);
#endif
    return c;
}

// ============================================================================
// Single-iteration result
// ============================================================================

struct IterResult {
    double write_ms  = 0;
    double read_ms   = 0;
    size_t file_size = 0;
    bool   valid     = false;
};

// ============================================================================
// Run one write/read cycle for a candidate (timed regions: bench_round_trip.hpp)
// ============================================================================
// All candidates store the same time-series rows, so sizes and speeds are directly
// comparable. Every BCSV candidate uses 64 KB packets, including BatchLZ4 (library
// default: 8 MB); see "BCSV Default" in bench_macro_datasets for the default writer.

template<typename WriterT, typename ReaderT, typename LayoutT, typename OpenWriter>
IterResult runOnce(const bench::DatasetProfile& profile, const bench::RowPool<LayoutT>& pool, size_t numRows,
                   const Candidate& cand, const std::string& filePath, bool validate, OpenWriter openWriter)
{
    IterResult r;
    try {
        bench::RoundTripOptions options;
        options.numRows = numRows;
        options.validate = validate;
        const auto trip = bench::runRoundTrip<WriterT, ReaderT>(
            pool, profile.layout, filePath, {bench::Scenario{"baseline"}}, options, openWriter,
            [](const std::string&) {});
        r = {trip.write_ms, trip.read_ms.front(), trip.file_size, true};
    } catch (const std::exception& e) {
        std::cerr << "  ERROR: " << profile.name << " / " << cand.label << ": " << e.what() << "\n";
    }
    return r;
}

template<typename LayoutT>
IterResult runBcsv(const bench::DatasetProfile& profile, const bench::RowPool<LayoutT>& pool, size_t numRows,
                   const Candidate& cand, const std::string& filePath, bool validate)
{
    const auto run = [&]<typename WriterT>() {
        return runOnce<WriterT, bcsv::Reader<LayoutT>>(profile, pool, numRows, cand, filePath, validate,
            [&](WriterT& writer, const std::string& path) {
                return writer.open(path, true, cand.compressionLevel, 64, cand.flags);
            });
    };
    switch (cand.rowCodec) {
        case RowCodec::ZoH:   return run.template operator()<bcsv::WriterZoH<LayoutT>>();
        case RowCodec::Delta: return run.template operator()<bcsv::WriterDelta<LayoutT>>();
        default:              return run.template operator()<bcsv::WriterFlat<LayoutT>>();
    }
}

IterResult runCsv(const bench::DatasetProfile& profile, const bench::RowPool<bcsv::Layout>& pool, size_t numRows,
                  const Candidate& cand, const std::string& filePath, bool validate)
{
    return runOnce<bcsv::CsvWriter<bcsv::Layout>, bcsv::CsvReader<bcsv::Layout>>(
        profile, pool, numRows, cand, filePath, validate,
        [](auto& writer, const std::string& path) { return writer.open(path, true); });
}

// ============================================================================
// Statistics helpers
// ============================================================================

double median(std::vector<double>& v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return (n % 2 == 0) ? (v[n/2 - 1] + v[n/2]) / 2.0 : v[n/2];
}

double mean(const std::vector<double>& v) {
    if (v.empty()) return 0;
    return std::accumulate(v.begin(), v.end(), 0.0) / v.size();
}

[[maybe_unused]]
double stdev(const std::vector<double>& v) {
    if (v.size() < 2) return 0;
    double m = mean(v);
    double sum = 0;
    for (auto x : v) sum += (x - m) * (x - m);
    return std::sqrt(sum / (v.size() - 1));
}

// ============================================================================
// Per-profile result row (for aggregate reporting)
// ============================================================================

struct ProfileResult {
    std::string profileName;
    size_t      numCols;
    std::string candidateLabel;
    double      medianWriteMs;
    double      medianReadMs;
    size_t      fileSize;
    double      ratioVsCsv;       // file_size / csv_file_size
    double      writeRowsPerSec;
    double      readRowsPerSec;
    bool        allValid;
};

// ============================================================================
// Run all candidates on one profile, return ProfileResults
// ============================================================================

std::vector<ProfileResult> runProfile(
    const bench::DatasetProfile& profile,
    size_t numRows,
    size_t iterations,
    const std::vector<Candidate>& candidates,
    bool quiet)
{
    // Check static dispatch availability once
    const bool hasStatic = bench_static::dispatchStaticLayoutForProfile(
        profile, []<typename>() {});

    // Filter candidates: drop static ones if this profile has no LayoutStatic
    std::vector<size_t> activeIndices;
    for (size_t ci = 0; ci < candidates.size(); ++ci) {
        if (candidates[ci].isStatic && !hasStatic) continue;
        activeIndices.push_back(ci);
    }
    const size_t numActive = activeIndices.size();

    // results[active_idx][iter]
    std::vector<std::vector<IterResult>> results(numActive, std::vector<IterResult>(iterations));

    const auto pool = bench::makeRowPool(profile, numRows, "timeseries");
    const auto measure = [&](auto runCandidate) {
        for (size_t iter = 0; iter < iterations; ++iter) {
            if (!quiet) std::cerr << "  iter " << (iter + 1) << "/" << iterations;
            for (size_t ai = 0; ai < numActive; ++ai) {
                const auto& cand = candidates[activeIndices[ai]];
                const std::string filePath = bench::tempFilePath(
                    profile.name + "_c_" + cand.label, cand.isCsv ? ".csv" : ".bcsv");
                results[ai][iter] = runCandidate(cand, filePath, /*validate=*/iter == 0);
            }
            if (!quiet) std::cerr << "  done\n";
        }
    };
    const auto runFlexible = [&](const Candidate& cand, const std::string& path, bool validate) {
        return cand.isCsv ? runCsv(profile, pool, numRows, cand, path, validate)
                          : runBcsv(profile, pool, numRows, cand, path, validate);
    };
    const bool anyStatic = std::any_of(activeIndices.begin(), activeIndices.end(),
                                       [&](size_t ci) { return candidates[ci].isStatic; });
    if (anyStatic) {
        bench_static::dispatchStaticLayoutForProfile(profile, [&]<typename StaticLayout>() {
            const auto staticPool = bench::toStaticPool<StaticLayout>(pool);
            measure([&](const Candidate& cand, const std::string& path, bool validate) {
                return cand.isStatic ? runBcsv(profile, staticPool, numRows, cand, path, validate)
                                     : runFlexible(cand, path, validate);
            });
        });
    } else {
        measure(runFlexible);
    }

    // Find CSV file size for ratio
    size_t csvFileSize = 0;
    for (size_t ai = 0; ai < numActive; ++ai) {
        if (candidates[activeIndices[ai]].isCsv) {
            std::vector<double> sizes;
            for (auto& r : results[ai]) sizes.push_back(static_cast<double>(r.file_size));
            csvFileSize = static_cast<size_t>(median(sizes));
            break;
        }
    }

    std::vector<ProfileResult> out;
    for (size_t ai = 0; ai < numActive; ++ai) {
        std::vector<double> wt, rt;
        size_t fsize = 0;
        bool allValid = true;
        for (auto& r : results[ai]) {
            wt.push_back(r.write_ms);
            rt.push_back(r.read_ms);
            fsize = r.file_size;
            if (!r.valid) allValid = false;
        }
        double wMed = median(wt);
        double rMed = median(rt);
        ProfileResult pr;
        pr.profileName     = profile.name;
        pr.numCols         = profile.layout.columnCount();
        pr.candidateLabel  = candidates[activeIndices[ai]].label;
        pr.medianWriteMs   = wMed;
        pr.medianReadMs    = rMed;
        pr.fileSize        = fsize;
        pr.ratioVsCsv      = (csvFileSize > 0) ? static_cast<double>(fsize) / csvFileSize : 0;
        pr.writeRowsPerSec = (wMed > 0) ? numRows / (wMed / 1000.0) : 0;
        pr.readRowsPerSec  = (rMed > 0) ? numRows / (rMed / 1000.0) : 0;
        pr.allValid        = allValid;
        out.push_back(pr);
    }
    return out;
}

} // anonymous namespace

// ============================================================================
// main
// ============================================================================

int main(int argc, char* argv[]) {
    const auto args = bench::parseArgs(argc, argv, {
        "rows", "iterations", "profile", "storage", "json", "quiet", "help"});

    if (bench::hasArg(args, "help")) {
        std::cout << "bench_codec_compare — Comprehensive codec×row-codec comparison\n\n"
                  << "Usage: bench_codec_compare [options]\n"
                  << "  --rows=N          Number of rows (default: 10000)\n"
                  << "  --iterations=N    Number of interleaved iterations (default: 5)\n"
                  << "  --profile=NAME    Dataset profile, or 'all' (default: all)\n"
                  << "  --storage=MODE    both|flexible|static (default: both)\n"
                  << "  --json=PATH       Write JSON results to file\n"
                  << "  --quiet           Suppress per-iteration progress\n"
                  << "  --help            Show this help\n";
        return 0;
    }

    const size_t numRows    = bench::getArgSizeT(args, "rows", 10000);
    const size_t iterations = bench::getArgSizeT(args, "iterations", 5);
    const std::string profileFilter = bench::getArgString(args, "profile", "all");
    const std::string storageStr    = bench::getArgString(args, "storage", "both");
    const std::string jsonPath      = bench::getArgString(args, "json", "");
    const bool quiet = bench::hasArg(args, "quiet");

    StorageFilter storage = StorageFilter::Both;
    if (storageStr == "flexible") storage = StorageFilter::Flexible;
    else if (storageStr == "static") storage = StorageFilter::Static;
    else if (storageStr != "both") {
        std::cerr << "ERROR: unknown --storage=" << storageStr << " (expected both|flexible|static)\n";
        return 2;
    }

    // Resolve profiles
    const auto& allProfiles = bench::getAllProfiles();
    std::vector<const bench::DatasetProfile*> profiles;
    if (profileFilter == "all") {
        for (const auto& p : allProfiles) profiles.push_back(&p);
    } else {
        for (const auto& p : allProfiles) {
            if (p.name == profileFilter) { profiles.push_back(&p); break; }
        }
        if (profiles.empty()) {
            std::cerr << "ERROR: Unknown profile '" << profileFilter << "'\nAvailable: ";
            for (const auto& p : allProfiles) std::cerr << p.name << " ";
            std::cerr << "\n";
            return 1;
        }
    }

    auto candidates = buildCandidates(storage);

    std::cerr << "=== Codec Comparison Benchmark ===\n"
              << "  Profiles:   " << profiles.size() << "\n"
              << "  Rows:       " << numRows << "\n"
              << "  Iterations: " << iterations << " (interleaved)\n"
              << "  Candidates: " << candidates.size() << "\n\n";

    // Gather all results
    std::vector<ProfileResult> allResults;
    bench::Timer totalTimer;
    totalTimer.start();

    for (const auto* profile : profiles) {
        std::cerr << "=== " << profile->name << " (" << profile->layout.columnCount() << " cols) ===\n";
        auto pr = runProfile(*profile, numRows, iterations, candidates, quiet);
        allResults.insert(allResults.end(), pr.begin(), pr.end());
    }

    totalTimer.stop();

    // ============================================================================
    // Print summary table
    // ============================================================================

    // Determine column widths
    const int wCand = 15, wTime = 10, wSize = 12, wRatio = 8, wTput = 14;

    std::cout << "\n========== CODEC COMPARISON: " << numRows << " rows, "
              << iterations << " iterations, " << profiles.size() << " profiles ==========\n\n";

    // Group by profile
    for (const auto* profile : profiles) {
        std::cout << "--- " << profile->name << " (" << profile->layout.columnCount() << " cols) ---\n";
        std::cout << std::left << std::setw(wCand) << "Candidate"
                  << std::right
                  << std::setw(wTime)  << "Wr(ms)"
                  << std::setw(wTime)  << "Rd(ms)"
                  << std::setw(wSize)  << "Size(B)"
                  << std::setw(wRatio) << "Ratio"
                  << std::setw(wTput)  << "Wr(Krow/s)"
                  << std::setw(wTput)  << "Rd(Krow/s)"
                  << "  Valid\n";
        std::cout << std::string(wCand + wTime*2 + wSize + wRatio + wTput*2 + 7, '-') << "\n";

        for (const auto& r : allResults) {
            if (r.profileName != profile->name) continue;
            std::cout << std::left << std::setw(wCand) << r.candidateLabel
                      << std::right << std::fixed
                      << std::setprecision(1) << std::setw(wTime)  << r.medianWriteMs
                      << std::setprecision(1) << std::setw(wTime)  << r.medianReadMs
                      << std::setw(wSize)  << r.fileSize
                      << std::setprecision(3) << std::setw(wRatio) << r.ratioVsCsv
                      << std::setprecision(0) << std::setw(wTput)  << (r.writeRowsPerSec / 1000.0)
                      << std::setprecision(0) << std::setw(wTput)  << (r.readRowsPerSec / 1000.0)
                      << (r.allValid ? "  OK" : "  FAIL") << "\n";
        }
        std::cout << "\n";
    }

    // ============================================================================
    // Aggregate across profiles (median per candidate)
    // ============================================================================

    std::cout << "========== AGGREGATE (median across " << profiles.size() << " profiles) ==========\n\n";
    std::cout << std::left << std::setw(wCand) << "Candidate"
              << std::right
              << std::setw(wTput)  << "Wr(Krow/s)"
              << std::setw(wTput)  << "Rd(Krow/s)"
              << std::setw(wRatio+2) << "Ratio"
              << "\n";
    std::cout << std::string(wCand + wTput*2 + wRatio + 2, '-') << "\n";

    for (const auto& cand : candidates) {
        std::vector<double> wrs, rrs, ratios;
        for (const auto& r : allResults) {
            if (r.candidateLabel == cand.label) {
                wrs.push_back(r.writeRowsPerSec / 1000.0);
                rrs.push_back(r.readRowsPerSec / 1000.0);
                ratios.push_back(r.ratioVsCsv);
            }
        }
        std::cout << std::left << std::setw(wCand) << cand.label
                  << std::right << std::fixed
                  << std::setprecision(0) << std::setw(wTput) << median(wrs)
                  << std::setprecision(0) << std::setw(wTput) << median(rrs)
                  << std::setprecision(3) << std::setw(wRatio+2) << median(ratios)
                  << "\n";
    }

    std::cout << "\nTotal time: " << std::fixed << std::setprecision(1) << totalTimer.elapsedSec() << " s\n";

    // Validation
    bool allOk = true;
    for (const auto& r : allResults) {
        if (!r.allValid) { allOk = false; break; }
    }
    std::cout << "Validation: " << (allOk ? "ALL PASSED" : "SOME FAILED") << "\n";

    // ============================================================================
    // Optional JSON output
    // ============================================================================

    if (!jsonPath.empty()) {
        std::ofstream jf(jsonPath);
        jf << "[\n";
        for (size_t i = 0; i < allResults.size(); ++i) {
            const auto& r = allResults[i];
            jf << "  {"
               << "\"profile\":\"" << r.profileName << "\""
               << ",\"cols\":" << r.numCols
               << ",\"candidate\":\"" << r.candidateLabel << "\""
               << ",\"rows\":" << numRows
               << ",\"write_ms\":" << std::fixed << std::setprecision(2) << r.medianWriteMs
               << ",\"read_ms\":" << std::setprecision(2) << r.medianReadMs
               << ",\"file_size\":" << r.fileSize
               << ",\"ratio_vs_csv\":" << std::setprecision(4) << r.ratioVsCsv
               << ",\"write_krows_sec\":" << std::setprecision(1) << (r.writeRowsPerSec / 1000.0)
               << ",\"read_krows_sec\":" << std::setprecision(1) << (r.readRowsPerSec / 1000.0)
               << ",\"valid\":" << (r.allValid ? "true" : "false")
               << "}";
            if (i + 1 < allResults.size()) jf << ",";
            jf << "\n";
        }
        jf << "]\n";
        std::cerr << "JSON results written to: " << jsonPath << "\n";
    }

    return allOk ? 0 : 1;
}
