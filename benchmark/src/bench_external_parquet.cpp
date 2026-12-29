/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file bench_external_parquet.cpp
 * @brief Native Parquet comparison benchmark.
 *
 * Writes the same time-series rows to three files:
 * - CSV (size baseline only, not timed)
 * - BCSV Default: library default writer, timed as in bench_round_trip.hpp
 * - Parquet via Arrow C++
 *
 * Parquet timing: write = rows -> Arrow table -> file, read = file -> Arrow table plus the
 * predicate scan. Generating rows and validating the result are not timed for either format.
 * The BCSV default writer compresses with LZ4 level 6 on a background thread; Arrow writes
 * with its own defaults for the codec chosen by --parquet-compression.
 */

#include "bench_common.hpp"
#include "bench_datasets.hpp"
#include "bench_round_trip.hpp"

#include <arrow/api.h>
#include <arrow/io/api.h>
#include <parquet/arrow/reader.h>
#include <parquet/arrow/writer.h>
#include <parquet/properties.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

enum class ParquetCompressionMode {
    Snappy,
    Zstd,
    Uncompressed,
};

/// Row-stride scenarios are left out: neither format can skip rows, so they measure the baseline again.
std::vector<bench::Scenario> parquetScenarios() {
    auto scenarios = bench::allScenarios();
    std::erase_if(scenarios, [](const bench::Scenario& s) { return s.kind == bench::ScenarioKind::EveryN; });
    return scenarios;
}

template<typename T> struct ArrowArrayOf;
template<> struct ArrowArrayOf<bool>        { using type = arrow::BooleanArray; };
template<> struct ArrowArrayOf<int8_t>      { using type = arrow::Int8Array; };
template<> struct ArrowArrayOf<int16_t>     { using type = arrow::Int16Array; };
template<> struct ArrowArrayOf<int32_t>     { using type = arrow::Int32Array; };
template<> struct ArrowArrayOf<int64_t>     { using type = arrow::Int64Array; };
template<> struct ArrowArrayOf<uint8_t>     { using type = arrow::UInt8Array; };
template<> struct ArrowArrayOf<uint16_t>    { using type = arrow::UInt16Array; };
template<> struct ArrowArrayOf<uint32_t>    { using type = arrow::UInt32Array; };
template<> struct ArrowArrayOf<uint64_t>    { using type = arrow::UInt64Array; };
template<> struct ArrowArrayOf<float>       { using type = arrow::FloatArray; };
template<> struct ArrowArrayOf<double>      { using type = arrow::DoubleArray; };
template<> struct ArrowArrayOf<std::string> { using type = arrow::StringArray; };

/// Call fn(rowIndex, value) for every cell of a table column of known type.
template<typename Fn>
void forEachCell(const arrow::ChunkedArray& column, bcsv::ColumnType type, Fn&& fn) {
    bench::withColumnType(type, [&]<typename T>() {
        size_t row = 0;
        for (const auto& chunk : column.chunks()) {
            const auto& array = static_cast<const typename ArrowArrayOf<T>::type&>(*chunk);
            for (int64_t i = 0; i < array.length(); ++i, ++row) {
                if constexpr (std::is_same_v<T, std::string>) fn(row, array.GetView(i));
                else                                          fn(row, static_cast<T>(array.Value(i)));
            }
        }
    });
}

std::string toUpper(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return value;
}

ParquetCompressionMode parseCompressionMode(const std::string& raw) {
    const std::string upper = toUpper(raw);
    if (upper.empty() || upper == "SNAPPY") {
        return ParquetCompressionMode::Snappy;
    }
    if (upper == "ZSTD") {
        return ParquetCompressionMode::Zstd;
    }
    if (upper == "NONE" || upper == "UNCOMPRESSED") {
        return ParquetCompressionMode::Uncompressed;
    }
    throw std::runtime_error("Unknown parquet compression: " + raw);
}

parquet::Compression::type parquetCompression(ParquetCompressionMode mode) {
    switch (mode) {
        case ParquetCompressionMode::Snappy:
            return parquet::Compression::SNAPPY;
        case ParquetCompressionMode::Zstd:
            return parquet::Compression::ZSTD;
        case ParquetCompressionMode::Uncompressed:
            return parquet::Compression::UNCOMPRESSED;
    }
    return parquet::Compression::SNAPPY;
}

std::string parquetModeLabel(ParquetCompressionMode mode) {
    switch (mode) {
        case ParquetCompressionMode::Snappy:
            return "Parquet Snappy";
        case ParquetCompressionMode::Zstd:
            return "Parquet ZSTD";
        case ParquetCompressionMode::Uncompressed:
            return "Parquet Uncompressed";
    }
    return "Parquet";
}

std::shared_ptr<arrow::DataType> arrowTypeFor(bcsv::ColumnType type) {
    switch (type) {
        case bcsv::ColumnType::BOOL:   return arrow::boolean();
        case bcsv::ColumnType::INT8:   return arrow::int8();
        case bcsv::ColumnType::INT16:  return arrow::int16();
        case bcsv::ColumnType::INT32:  return arrow::int32();
        case bcsv::ColumnType::INT64:  return arrow::int64();
        case bcsv::ColumnType::UINT8:  return arrow::uint8();
        case bcsv::ColumnType::UINT16: return arrow::uint16();
        case bcsv::ColumnType::UINT32: return arrow::uint32();
        case bcsv::ColumnType::UINT64: return arrow::uint64();
        case bcsv::ColumnType::FLOAT:  return arrow::float32();
        case bcsv::ColumnType::DOUBLE: return arrow::float64();
        case bcsv::ColumnType::STRING: return arrow::utf8();
        case bcsv::ColumnType::VOID:   return arrow::null();
    }
    return arrow::null();
}

std::shared_ptr<arrow::ArrayBuilder> makeBuilderFor(bcsv::ColumnType type) {
    auto* pool = arrow::default_memory_pool();
    switch (type) {
        case bcsv::ColumnType::BOOL:   return std::make_shared<arrow::BooleanBuilder>(pool);
        case bcsv::ColumnType::INT8:   return std::make_shared<arrow::Int8Builder>(pool);
        case bcsv::ColumnType::INT16:  return std::make_shared<arrow::Int16Builder>(pool);
        case bcsv::ColumnType::INT32:  return std::make_shared<arrow::Int32Builder>(pool);
        case bcsv::ColumnType::INT64:  return std::make_shared<arrow::Int64Builder>(pool);
        case bcsv::ColumnType::UINT8:  return std::make_shared<arrow::UInt8Builder>(pool);
        case bcsv::ColumnType::UINT16: return std::make_shared<arrow::UInt16Builder>(pool);
        case bcsv::ColumnType::UINT32: return std::make_shared<arrow::UInt32Builder>(pool);
        case bcsv::ColumnType::UINT64: return std::make_shared<arrow::UInt64Builder>(pool);
        case bcsv::ColumnType::FLOAT:  return std::make_shared<arrow::FloatBuilder>(pool);
        case bcsv::ColumnType::DOUBLE: return std::make_shared<arrow::DoubleBuilder>(pool);
        case bcsv::ColumnType::STRING: return std::make_shared<arrow::StringBuilder>(pool);
        case bcsv::ColumnType::VOID:   return std::make_shared<arrow::NullBuilder>(pool);
    }
    return nullptr;
}

arrow::Status appendRowToBuilders(const bcsv::Row& row,
                                  const std::vector<std::shared_ptr<arrow::ArrayBuilder>>& builders) {
    arrow::Status status = arrow::Status::OK();
    row.visitConst([&](size_t index, const auto& value) {
        if (!status.ok()) {
            return;
        }

        using T = std::decay_t<decltype(value)>;
        auto* builder = builders[index].get();

        if constexpr (std::is_same_v<T, bool>) {
            status = static_cast<arrow::BooleanBuilder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, int8_t>) {
            status = static_cast<arrow::Int8Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, int16_t>) {
            status = static_cast<arrow::Int16Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, int32_t>) {
            status = static_cast<arrow::Int32Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, int64_t>) {
            status = static_cast<arrow::Int64Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, uint8_t>) {
            status = static_cast<arrow::UInt8Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, uint16_t>) {
            status = static_cast<arrow::UInt16Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, uint32_t>) {
            status = static_cast<arrow::UInt32Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, uint64_t>) {
            status = static_cast<arrow::UInt64Builder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, float>) {
            status = static_cast<arrow::FloatBuilder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, double>) {
            status = static_cast<arrow::DoubleBuilder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, std::string>) {
            status = static_cast<arrow::StringBuilder*>(builder)->Append(value);
        } else if constexpr (std::is_same_v<T, std::string_view>) {
            status = static_cast<arrow::StringBuilder*>(builder)->Append(value.data(), static_cast<int32_t>(value.size()));
        } else {
            status = arrow::Status::Invalid("Unsupported row value type for Arrow append");
        }
    });
    return status;
}

/// Rows -> columnar table; the Parquet counterpart of handing rows to a BCSV writer.
arrow::Result<std::shared_ptr<arrow::Table>> buildArrowTable(const bench::RowPool<bcsv::Layout>& pool,
                                                             const std::shared_ptr<arrow::Schema>& schema,
                                                             size_t numRows) {
    std::vector<std::shared_ptr<arrow::ArrayBuilder>> builders;
    for (size_t col = 0; col < pool.layout.columnCount(); ++col) {
        builders.push_back(makeBuilderFor(pool.layout.columnType(col)));
        if (!builders.back()) return arrow::Status::Invalid("Unsupported column type in layout");
    }
    for (size_t row = 0; row < numRows; ++row)
        ARROW_RETURN_NOT_OK(appendRowToBuilders(pool.rows[row % pool.rows.size()], builders));

    std::vector<std::shared_ptr<arrow::Array>> arrays(builders.size());
    for (size_t col = 0; col < builders.size(); ++col) ARROW_RETURN_NOT_OK(builders[col]->Finish(&arrays[col]));
    return arrow::Table::Make(schema, arrays, static_cast<int64_t>(numRows));
}

struct ParquetSettings {
    ParquetCompressionMode compression = ParquetCompressionMode::Snappy;
    int64_t rowGroupSize = 0;
};

void orThrow(const arrow::Status& status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}

template<typename T>
T orThrow(arrow::Result<T> result) {
    orThrow(result.status());
    return std::move(result).ValueUnsafe();
}

double timedParquetWrite(const bench::RowPool<bcsv::Layout>& pool, const std::shared_ptr<arrow::Schema>& schema,
                         size_t numRows, const ParquetSettings& settings, const std::string& path) {
    auto sink = orThrow(arrow::io::FileOutputStream::Open(path));
    const auto properties = parquet::WriterProperties::Builder().compression(parquetCompression(settings.compression))->build();
    bench::Timer timer;
    timer.start();
    const auto table = orThrow(buildArrowTable(pool, schema, numRows));
    orThrow(parquet::arrow::WriteTable(*table, arrow::default_memory_pool(), sink, settings.rowGroupSize, properties));
    orThrow(sink->Close());
    timer.stop();
    return timer.elapsedMs();
}

double timedParquetRead(const bench::DatasetProfile& profile, const bench::Scenario& scenario,
                        const std::string& path, std::shared_ptr<arrow::Table>& table, size_t& processed) {
    auto reader = orThrow(parquet::arrow::OpenFile(orThrow(arrow::io::ReadableFile::Open(path)),
                                                   arrow::default_memory_pool()));
    std::vector<int> projection;
    for (size_t c : bench::selectedColumns(profile.layout, scenario)) projection.push_back(static_cast<int>(c));
    const auto predicateColumn = bench::firstNumericColumn(profile.layout);

    bench::Timer timer;
    timer.start();
    table = orThrow(projection.empty() ? reader->ReadTable() : reader->ReadTable(projection));
    processed = static_cast<size_t>(table->num_rows());
    if (scenario.kind == bench::ScenarioKind::PredicatePercent && predicateColumn) {
        processed = 0;
        forEachCell(*table->column(static_cast<int>(*predicateColumn)), profile.layout.columnType(*predicateColumn),
                    [&](size_t row, const auto& value) {
                        if constexpr (std::is_arithmetic_v<std::decay_t<decltype(value)>>)
                            processed += bench::predicateMatches(row, static_cast<double>(value), scenario.n);
                    });
    }
    timer.stop();
    bench::doNotOptimize(table.get());
    return timer.elapsedMs();
}

void validateTable(const bench::DatasetProfile& profile, const bench::RowPool<bcsv::Layout>& pool,
                   const bench::Scenario& scenario, const arrow::Table& table, size_t numRows) {
    auto columns = bench::selectedColumns(profile.layout, scenario);
    if (columns.empty()) for (size_t c = 0; c < profile.layout.columnCount(); ++c) columns.push_back(c);
    if (static_cast<size_t>(table.num_columns()) != columns.size() || static_cast<size_t>(table.num_rows()) != numRows)
        throw std::runtime_error("Parquet table shape mismatch");

    for (size_t i = 0; i < columns.size(); ++i) {
        const size_t col = columns[i];
        const auto& field = table.schema()->field(static_cast<int>(i));
        if (field->name() != profile.layout.columnName(col) || !field->type()->Equals(arrowTypeFor(profile.layout.columnType(col))))
            throw std::runtime_error("Parquet schema mismatch at column " + std::to_string(col));
        forEachCell(*table.column(static_cast<int>(i)), profile.layout.columnType(col), [&](size_t row, const auto& value) {
            using T = std::decay_t<decltype(value)>;
            using CellT = std::conditional_t<std::is_same_v<T, std::string_view>, std::string, T>;
            if (pool.rows[row % pool.rows.size()].get<CellT>(col) != value)
                throw std::runtime_error("Mismatch row=" + std::to_string(row) + " col=" + std::to_string(col));
        });
    }
}

std::vector<bench::BenchmarkResult> benchmarkParquet(const bench::DatasetProfile& profile,
                                                     const bench::RowPool<bcsv::Layout>& pool,
                                                     size_t csvSize,
                                                     const ParquetSettings& settings,
                                                     const std::vector<bench::Scenario>& scenarios,
                                                     const bench::RoundTripOptions& options) {
    const std::string mode = parquetModeLabel(settings.compression);
    const std::string path = bench::tempFilePath("parquet_" + profile.name, ".parquet");
    std::vector<bench::BenchmarkResult> results;
    for (const auto& scenario : scenarios) {
        results.push_back(bench::makeResult(profile, options.numRows, scenario, mode, "timeseries"));
        results.back().row_codec = "parquet";
        results.back().file_codec = "rowgroup_" + std::to_string(settings.rowGroupSize);
        results.back().access_path = scenario.kind == bench::ScenarioKind::Columns ? "project_columns" : "read_table";
    }

    try {
        arrow::FieldVector fields;
        for (size_t c = 0; c < profile.layout.columnCount(); ++c)
            fields.push_back(arrow::field(profile.layout.columnName(c), arrowTypeFor(profile.layout.columnType(c))));
        const auto schema = arrow::schema(fields);

        for (size_t it = 0; it < options.iterations; ++it) {
            const double writeMs = timedParquetWrite(pool, schema, options.numRows, settings, path);
            for (size_t s = 0; s < scenarios.size(); ++s) {
                auto& r = results[s];
                std::shared_ptr<arrow::Table> table;
                size_t processed = 0;
                const double readMs = timedParquetRead(profile, scenarios[s], path, table, processed);
                if (it == 0) validateTable(profile, pool, scenarios[s], *table, options.numRows);
                r.write_time_ms = it == 0 ? writeMs : std::min(r.write_time_ms, writeMs);
                r.read_time_ms  = it == 0 ? readMs  : std::min(r.read_time_ms, readMs);
                r.processed_row_ratio = static_cast<double>(processed) / static_cast<double>(options.numRows);
            }
        }
        for (auto& r : results) {
            r.file_size = bench::validateFile(path);
            r.compression_ratio = csvSize > 0 ? static_cast<double>(r.file_size) / static_cast<double>(csvSize) : 0.0;
            r.validation_passed = true;
            r.computeThroughput();
        }
    } catch (const std::exception& e) {
        for (auto& r : results) {
            r.status = "error";
            r.validation_passed = false;
            r.validation_error = e.what();
        }
    }
    std::error_code ec;
    if (!options.keepFile) std::filesystem::remove(path, ec);
    return results;
}

/// CSV size of the same rows, for the compression ratio only.
size_t csvBaselineSize(const bench::DatasetProfile& profile, const bench::RowPool<bcsv::Layout>& pool, size_t numRows) {
    const std::string path = bench::tempFilePath("parquet_" + profile.name, ".csv");
    bcsv::CsvWriter<bcsv::Layout> writer(profile.layout);
    if (!writer.open(path, true)) throw std::runtime_error("Cannot create CSV baseline: " + path);
    bench::timedWrite(writer, pool.rows, numRows);
    const size_t size = bench::validateFile(path);
    std::filesystem::remove(path);
    return size;
}

} // namespace

int main(int argc, char* argv[]) {
    const auto args = bench::parseArgs(argc, argv, {
        "rows", "size", "profile", "scenario", "iterations", "parquet-compression", "parquet-row-group-size",
        "output", "build-type", "quiet", "no-cleanup", "list", "list-scenarios"});

    if (bench::hasArg(args, "list")) {
        for (const auto& name : bench::getProfileNames()) std::cout << name << "\n";
        return 0;
    }
    if (bench::hasArg(args, "list-scenarios")) {
        for (const auto& scenario : parquetScenarios()) std::cout << scenario.id << "\n";
        return 0;
    }

    const bool quiet = bench::hasArg(args, "quiet");
    const size_t rowGroupSizeArg = bench::getArgSizeT(args, "parquet-row-group-size", 0);
    size_t rowOverride = 0;
    ParquetSettings settings;
    bench::RoundTripOptions options;
    std::vector<bench::Scenario> scenarios;
    std::vector<bench::DatasetProfile> profiles;
    try {
        rowOverride = bench::rowsFromArgs(args);
        options.iterations = std::max<size_t>(1, bench::getArgSizeT(args, "iterations", 3));
        options.keepFile = bench::hasArg(args, "no-cleanup");
        if (options.keepFile) bench::TempDir::process().keep();
        settings.compression = parseCompressionMode(bench::getArgString(args, "parquet-compression", "snappy"));
        scenarios = bench::selectScenarios(parquetScenarios(), bench::getArgString(args, "scenario", "baseline"));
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
        options.numRows = rowOverride > 0 ? rowOverride : profile.default_rows;
        settings.rowGroupSize = static_cast<int64_t>(
            rowGroupSizeArg > 0 ? rowGroupSizeArg : std::min<size_t>(options.numRows, 65536));

        const auto pool = bench::makeRowPool(profile, options.numRows, "timeseries");
        const size_t csvSize = csvBaselineSize(profile, pool, options.numRows);
        auto rows = bench::benchmarkMode<bcsv::Writer<bcsv::Layout>, bcsv::Reader<bcsv::Layout>>(
            profile, pool, "BCSV Default", "timeseries", ".bcsv", csvSize, scenarios, options,
            [](auto& writer, const std::string& path) { return writer.open(path, true); });
        const auto parquetRows = benchmarkParquet(profile, pool, csvSize, settings, scenarios, options);
        rows.insert(rows.end(), parquetRows.begin(), parquetRows.end());
        if (!quiet) {
            std::cerr << "=== " << profile.name << ": " << options.numRows << " rows ===\n";
            bench::printResultsTable(rows);
        }
        results.insert(results.end(), rows.begin(), rows.end());
    }
    total.stop();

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
