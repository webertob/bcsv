/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/**
 * @file bench_round_trip.hpp
 * @brief The one timed write/read loop shared by the macro, codec and Parquet benchmarks
 *
 * What is timed
 *   write: writer.write(row) for every row + close()   (copy of a ready-made row, encode, compress, I/O)
 *   read:  reader.readNext() for every row + close()   (I/O, decompress, decode), plus the row/column
 *          selection of the scenario
 * What is not timed: generating rows, validating rows, opening the file.
 *
 * Rows come from a pool that is generated up front and replayed in a loop. The pool bounds
 * memory while keeping each timed region one uninterrupted interval. Stopping the timer to
 * generate the next block would be wrong here: the batch file codec compresses on a
 * background thread, which would catch up during the pause and disappear from the timing.
 */

#include "bench_common.hpp"
#include "bench_datasets.hpp"

#include <bcsv/bcsv.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace bench {

// ============================================================================
// Row pool
// ============================================================================

/// Rows held in memory per pool. Large enough that LZ4 (64 KB window) never sees the
/// repetition when a run is longer than the pool, small enough to stay in a desktop L3.
inline constexpr size_t POOL_ROWS = 16384;

template<bcsv::LayoutConcept LayoutT>
struct RowPool {
    using RowType = typename LayoutT::RowType;
    LayoutT layout;
    std::vector<RowType> rows;
};

/// @param data "timeseries" (generateTimeSeries) or "volatile" (generate, worst case for ZoH/Delta)
inline RowPool<bcsv::Layout> makeRowPool(const DatasetProfile& profile, size_t numRows, const std::string& data) {
    RowPool<bcsv::Layout> pool{profile.layout, {}};
    const size_t n = std::min(numRows, POOL_ROWS);
    pool.rows.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        pool.rows.emplace_back(pool.layout);
        if (data == "volatile") profile.generate(pool.rows.back(), i);
        else                    profile.generateTimeSeries(pool.rows.back(), i);
    }
    return pool;
}

// ============================================================================
// Runtime-typed cell access (works for Row and RowStatic)
// ============================================================================

template<typename Fn>
auto withColumnType(bcsv::ColumnType type, Fn&& fn) {
    switch (type) {
        case bcsv::ColumnType::BOOL:   return fn.template operator()<bool>();
        case bcsv::ColumnType::INT8:   return fn.template operator()<int8_t>();
        case bcsv::ColumnType::INT16:  return fn.template operator()<int16_t>();
        case bcsv::ColumnType::INT32:  return fn.template operator()<int32_t>();
        case bcsv::ColumnType::INT64:  return fn.template operator()<int64_t>();
        case bcsv::ColumnType::UINT8:  return fn.template operator()<uint8_t>();
        case bcsv::ColumnType::UINT16: return fn.template operator()<uint16_t>();
        case bcsv::ColumnType::UINT32: return fn.template operator()<uint32_t>();
        case bcsv::ColumnType::UINT64: return fn.template operator()<uint64_t>();
        case bcsv::ColumnType::FLOAT:  return fn.template operator()<float>();
        case bcsv::ColumnType::DOUBLE: return fn.template operator()<double>();
        case bcsv::ColumnType::STRING: return fn.template operator()<std::string>();
        default: throw std::runtime_error("bench: unsupported column type");
    }
}

template<typename RowA, typename RowB>
bool cellsEqual(const RowA& a, const RowB& b, size_t col, bcsv::ColumnType type) {
    return withColumnType(type, [&]<typename T>() {
        return a.template get<T>(col) == b.template get<T>(col);
    });
}

/// The same rows as RowStatic, converted outside every timer. Throws unless the layouts are
/// compatible and every converted cell equals its source: the Static modes are only comparable
/// with the Flexible ones when both write exactly the same data.
template<bcsv::LayoutConcept StaticLayout>
RowPool<StaticLayout> toStaticPool(const RowPool<bcsv::Layout>& source) {
    RowPool<StaticLayout> pool;
    pool.layout = source.layout;  // throws if the column types differ
    pool.rows.reserve(source.rows.size());
    for (const auto& row : source.rows) {
        pool.rows.emplace_back(pool.layout);
        auto& target = pool.rows.back();
        row.visitConst([&target](size_t index, const auto& value) { target.set(index, value); });
        for (size_t c = 0; c < source.layout.columnCount(); ++c)
            if (!cellsEqual(row, target, c, source.layout.columnType(c)))
                throw std::runtime_error("static row differs from its source in column " + std::to_string(c));
    }
    return pool;
}

/// Numeric view of a cell; strings yield their length.
template<typename RowT>
double cellAsDouble(const RowT& row, size_t col, bcsv::ColumnType type) {
    return withColumnType(type, [&]<typename T>() -> double {
        if constexpr (std::is_same_v<T, std::string>)
            return static_cast<double>(row.template get<T>(col).size());
        else
            return static_cast<double>(row.template get<T>(col));
    });
}

// ============================================================================
// Read scenarios
// ============================================================================
// BCSV always decodes complete rows, so scenarios other than the baseline only add the
// selection work on top. They exist for comparisons with formats that can skip data.

enum class ScenarioKind { Baseline, Columns, EveryN, PredicatePercent };

struct Scenario {
    std::string  id;
    ScenarioKind kind = ScenarioKind::Baseline;
    size_t       n    = 0;    // columns, row stride or percent, depending on kind
};

inline std::vector<Scenario> allScenarios() {
    return {
        {"baseline",                 ScenarioKind::Baseline,         0},
        {"sparse_columns_k1",        ScenarioKind::Columns,          1},
        {"sparse_columns_k3",        ScenarioKind::Columns,          3},
        {"sparse_columns_k8",        ScenarioKind::Columns,          8},
        {"sample_every_n10",         ScenarioKind::EveryN,          10},
        {"sample_every_n100",        ScenarioKind::EveryN,         100},
        {"predicate_selectivity_1",  ScenarioKind::PredicatePercent, 1},
        {"predicate_selectivity_10", ScenarioKind::PredicatePercent, 10},
        {"predicate_selectivity_25", ScenarioKind::PredicatePercent, 25},
    };
}

/// Resolve a comma-separated list of ids ("all" = every scenario). Throws on unknown ids.
inline std::vector<Scenario> selectScenarios(const std::vector<Scenario>& available, const std::string& list) {
    if (list == "all") return available;
    std::vector<Scenario> selected;
    std::stringstream ss(list);
    for (std::string id; std::getline(ss, id, ',');) {
        if (id.empty()) continue;
        auto it = std::find_if(available.begin(), available.end(), [&](const Scenario& s) { return s.id == id; });
        if (it == available.end()) throw std::runtime_error("Unknown scenario: " + id);
        selected.push_back(*it);
    }
    if (selected.empty()) throw std::runtime_error("--scenario is empty");
    return selected;
}

/// k columns spread evenly over the layout.
inline std::vector<size_t> selectedColumns(const bcsv::Layout& layout, const Scenario& scenario) {
    std::vector<size_t> columns;
    if (scenario.kind != ScenarioKind::Columns) return columns;
    const size_t k = std::min(scenario.n, layout.columnCount());
    for (size_t i = 0; i < k; ++i) columns.push_back((i * layout.columnCount()) / k);
    return columns;
}

inline std::optional<size_t> firstNumericColumn(const bcsv::Layout& layout) {
    for (size_t i = 0; i < layout.columnCount(); ++i)
        if (layout.columnType(i) != bcsv::ColumnType::STRING) return i;
    return std::nullopt;
}

/// Deterministic pseudo-random predicate over row index and one cell value.
inline bool predicateMatches(size_t rowIndex, double cell, size_t percent) {
    uint64_t token = static_cast<uint64_t>(rowIndex) * 11400714819323198485ull;
    const auto scaled = static_cast<int64_t>(cell * 1000.0);
    const auto magnitude = static_cast<uint64_t>(scaled < 0 ? -scaled : scaled);
    token ^= magnitude + 0x9e3779b97f4a7c15ull + (token << 6) + (token >> 2);
    return (token % 100) < percent;
}

// ============================================================================
// Codec identity
// ============================================================================

/// What a mode really wrote, taken from the file header rather than from the arguments, so
/// a changed library default or a renamed mode cannot go unnoticed. The byte offsets are
/// part of the file format and the same for every 1.x library version; the magic is BCSV up to 1.5 and BCS1 since 1.6.
inline void readCodecIdentity(const std::string& path, BenchmarkResult& result) {
    unsigned char h[24] = {};
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(h), sizeof(h)) || h[0] != 'B' || h[1] != 'C' || h[2] != 'S' || (h[3] != 'V' && h[3] != '1'))
        throw std::runtime_error("not a BCSV file: " + path);

    const auto flags = static_cast<bcsv::FileFlags>(h[16] | (h[17] << 8));
    const auto has = [flags](bcsv::FileFlags f) { return (flags & f) == f; };
    const uint32_t packetBytes = h[20] | (h[21] << 8) | (h[22] << 16) | (static_cast<uint32_t>(h[23]) << 24);
    const bool compressed = h[15] > 0;

    result.compression_level = h[15];
    result.packet_kb  = packetBytes / 1024;
    result.row_codec  = has(bcsv::FileFlags::DELTA_ENCODING) ? "delta"
                      : has(bcsv::FileFlags::ZERO_ORDER_HOLD) ? "zoh" : "flat";
    result.file_codec = has(bcsv::FileFlags::STREAM_MODE) ? "stream"
                      : has(bcsv::FileFlags::BATCH_COMPRESS) && compressed ? "packet_batch" : "packet";
    if (compressed) result.file_codec += "_lz4";
}

// ============================================================================
// Timed round trip
// ============================================================================

struct RoundTripOptions {
    size_t numRows    = 0;
    size_t iterations = 1;     // the fastest iteration is reported
    bool   validate   = true;  // one extra, untimed read that compares every cell
    bool   keepFile   = false;
};

struct RoundTrip {
    double              write_ms = std::numeric_limits<double>::max();
    std::vector<double> read_ms;         // per scenario
    std::vector<size_t> rows_processed;  // per scenario
    size_t              file_size = 0;
};

template<typename WriterT, typename RowT>
double timedWrite(WriterT& writer, const std::vector<RowT>& rows, size_t numRows) {
    Timer timer;
    timer.start();
    for (size_t done = 0; done < numRows;) {
        const size_t n = std::min(rows.size(), numRows - done);
        for (size_t i = 0; i < n; ++i) writer.write(rows[i]);
        done += n;
    }
    writer.close();
    timer.stop();
    return timer.elapsedMs();
}

template<typename ReaderT>
double timedRead(ReaderT& reader, const bcsv::Layout& layout, const Scenario& scenario,
                 size_t numRows, size_t& processed) {
    const auto columns = selectedColumns(layout, scenario);
    const auto predicateColumn = firstNumericColumn(layout);
    size_t row = 0;
    double sink = 0;
    processed = 0;

    Timer timer;
    timer.start();
    switch (scenario.kind) {
        case ScenarioKind::Baseline:
            for (; reader.readNext(); ++row) doNotOptimize(reader.row());
            processed = row;
            break;
        case ScenarioKind::Columns:
            for (; reader.readNext(); ++row)
                for (size_t c : columns) sink += cellAsDouble(reader.row(), c, layout.columnType(c));
            processed = row;
            break;
        case ScenarioKind::EveryN:
            for (; reader.readNext(); ++row)
                if (row % scenario.n == 0) { doNotOptimize(reader.row()); ++processed; }
            break;
        case ScenarioKind::PredicatePercent:
            for (; reader.readNext(); ++row) {
                const double cell = predicateColumn
                    ? cellAsDouble(reader.row(), *predicateColumn, layout.columnType(*predicateColumn)) : 0.0;
                if (predicateMatches(row, cell, scenario.n)) { doNotOptimize(reader.row()); ++processed; }
            }
            break;
    }
    reader.close();
    timer.stop();
    doNotOptimize(sink);

    if (row != numRows)
        throw std::runtime_error("Row count mismatch: expected " + std::to_string(numRows) + " got " + std::to_string(row));
    return timer.elapsedMs();
}

template<typename ReaderT, typename RowT>
void validateRows(ReaderT& reader, const bcsv::Layout& layout, const std::vector<RowT>& expected, size_t numRows) {
    size_t row = 0;
    for (; reader.readNext(); ++row) {
        const auto& want = expected[row % expected.size()];
        for (size_t c = 0; c < layout.columnCount(); ++c)
            if (!cellsEqual(want, reader.row(), c, layout.columnType(c)))
                throw std::runtime_error("Mismatch row=" + std::to_string(row) + " col=" + std::to_string(c));
    }
    reader.close();
    if (row != numRows)
        throw std::runtime_error("Validation row count mismatch: expected " + std::to_string(numRows)
                                 + " got " + std::to_string(row));
}

template<typename ReaderT, typename LayoutT>
ReaderT makeReader(const LayoutT& layout) {
    if constexpr (std::is_default_constructible_v<ReaderT>) return ReaderT();
    else                                                    return ReaderT(layout);
}

/// Write the pool to @p path and read it back once per scenario; throws on any error.
/// @param openWriter  bool(WriterT&, path) — decides level, packet size and flags
/// @param inspect     void(path) — called once on the finished file (e.g. codec identity)
template<typename WriterT, typename ReaderT, typename LayoutT, typename OpenWriter, typename Inspect>
RoundTrip runRoundTrip(const RowPool<LayoutT>& pool, const bcsv::Layout& layout, const std::string& path,
                       const std::vector<Scenario>& scenarios, const RoundTripOptions& options,
                       OpenWriter&& openWriter, Inspect&& inspect)
{
    struct Cleanup {
        const std::string& path;
        bool keep;
        ~Cleanup() { std::error_code ec; if (!keep) std::filesystem::remove(path, ec); }
    } cleanup{path, options.keepFile};

    const auto openReader = [&](ReaderT& reader) {
        if (!reader.open(path)) throw std::runtime_error("Cannot open for reading: " + reader.getErrorMsg());
    };

    RoundTrip out;
    out.read_ms.assign(scenarios.size(), std::numeric_limits<double>::max());
    out.rows_processed.assign(scenarios.size(), 0);

    for (size_t it = 0; it < options.iterations; ++it) {
        {
            WriterT writer(pool.layout);
            if (!openWriter(writer, path))
                throw std::runtime_error("Cannot open for writing: " + writer.getErrorMsg());
            out.write_ms = std::min(out.write_ms, timedWrite(writer, pool.rows, options.numRows));
        }
        if (it == 0) {
            out.file_size = validateFile(path);
            inspect(path);
            if (options.validate) {
                ReaderT reader = makeReader<ReaderT>(pool.layout);
                openReader(reader);
                validateRows(reader, layout, pool.rows, options.numRows);
            }
        }
        for (size_t s = 0; s < scenarios.size(); ++s) {
            ReaderT reader = makeReader<ReaderT>(pool.layout);
            openReader(reader);
            out.read_ms[s] = std::min(out.read_ms[s],
                timedRead(reader, layout, scenarios[s], options.numRows, out.rows_processed[s]));
        }
    }
    return out;
}

/// Result row with everything but the measurements filled in.
inline BenchmarkResult makeResult(const DatasetProfile& profile, size_t numRows, const Scenario& scenario,
                                  const std::string& mode, const std::string& data) {
    BenchmarkResult r;
    r.dataset_name = scenario.kind == ScenarioKind::Baseline ? profile.name : profile.name + "::" + scenario.id;
    r.mode = mode;
    r.num_rows = numRows;
    r.num_columns = profile.layout.columnCount();
    r.scenario_id = scenario.id;
    r.selected_columns = scenario.kind == ScenarioKind::Columns
        ? std::min(scenario.n, r.num_columns) : r.num_columns;
    r.data = data;
    return r;
}

/// runRoundTrip() as one BenchmarkResult per scenario. Failures become status="error" rows,
/// so one broken mode never hides the results of the others.
template<typename WriterT, typename ReaderT, typename LayoutT, typename OpenWriter>
std::vector<BenchmarkResult> benchmarkMode(const DatasetProfile& profile, const RowPool<LayoutT>& pool,
                                           const std::string& mode, const std::string& data,
                                           const std::string& extension, size_t csvSize,
                                           const std::vector<Scenario>& scenarios, const RoundTripOptions& options,
                                           OpenWriter&& openWriter)
{
    std::string fileTag = profile.name + "_" + mode;
    std::replace(fileTag.begin(), fileTag.end(), ' ', '_');

    BenchmarkResult identity;
    identity.row_codec = identity.file_codec = "csv";
    RoundTrip trip;
    std::string error;
    try {
        trip = runRoundTrip<WriterT, ReaderT>(
            pool, profile.layout, tempFilePath(fileTag, extension), scenarios, options, openWriter,
            [&](const std::string& path) { if (extension == ".bcsv") readCodecIdentity(path, identity); });
    } catch (const std::exception& e) {
        error = e.what();
    }

    std::vector<BenchmarkResult> results;
    for (size_t s = 0; s < scenarios.size(); ++s) {
        BenchmarkResult r = makeResult(profile, options.numRows, scenarios[s], mode, data);
        r.row_codec = identity.row_codec;
        r.file_codec = identity.file_codec;
        r.packet_kb = identity.packet_kb;
        r.compression_level = identity.compression_level;
        if (!error.empty()) {
            r.status = "error";
            r.validation_error = error;
        } else {
            r.validation_passed = true;
            r.write_time_ms = trip.write_ms;
            r.read_time_ms = trip.read_ms[s];
            r.file_size = trip.file_size;
            r.processed_row_ratio = static_cast<double>(trip.rows_processed[s]) / static_cast<double>(options.numRows);
            if (extension == ".csv") csvSize = trip.file_size;
            if (csvSize > 0) r.compression_ratio = static_cast<double>(r.file_size) / static_cast<double>(csvSize);
            r.computeThroughput();
        }
        results.push_back(std::move(r));
    }
    return results;
}

} // namespace bench
