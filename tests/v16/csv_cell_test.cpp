/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/// @file csv_cell_test.cpp
/// @brief One table of cells x types for CsvReader and csv2bcsv: both must agree.

#include "test_temp_utils.h"

#include <bcsv/bcsv.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using bcsv::CellStatus;
using bcsv::ColumnType;
namespace fs = std::filesystem;

constexpr std::array NUMERIC_TYPES = {
    ColumnType::BOOL,  ColumnType::INT8,   ColumnType::INT16,  ColumnType::INT32,
    ColumnType::INT64, ColumnType::UINT8,  ColumnType::UINT16, ColumnType::UINT32,
    ColumnType::UINT64, ColumnType::FLOAT, ColumnType::DOUBLE};

struct Case {
    const char* cell;
    /// One letter per NUMERIC_TYPES: o = OK, e = EMPTY, ~ = INEXACT, r = OUT_OF_RANGE, x = INVALID
    const char* status;
    double      value;   ///< of the o and ~ types
};

const double INF = std::numeric_limits<double>::infinity();
const double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();

//                                      BOOL|int 8-64|uint 8-64|float double
const std::vector<Case> CASES = {
    {"1",                              "o" "oooo" "oooo" "oo", 1},
    {"0",                              "o" "oooo" "oooo" "oo", 0},
    {"true",                           "o" "xxxx" "xxxx" "xx", 1},
    {"TRUE",                           "o" "xxxx" "xxxx" "xx", 1},
    {"tRuE",                           "o" "xxxx" "xxxx" "xx", 1},
    {"False",                          "o" "xxxx" "xxxx" "xx", 0},
    {"faLSE",                          "o" "xxxx" "xxxx" "xx", 0},
    {"yes",                            "x" "xxxx" "xxxx" "xx", 0},
    {"t",                              "x" "xxxx" "xxxx" "xx", 0},
    {"truex",                          "x" "xxxx" "xxxx" "xx", 0},
    {"2",                              "r" "oooo" "oooo" "oo", 2},
    {"01",                             "r" "oooo" "oooo" "oo", 1},
    // empty, spaces, quotes
    {"",                               "e" "eeee" "eeee" "ee", 0},
    {"   ",                            "e" "eeee" "eeee" "ee", 0},
    {"\"\"",                           "e" "eeee" "eeee" "ee", 0},
    {"\" \"",                          "e" "eeee" "eeee" "ee", 0},
    {"  7 ",                           "r" "oooo" "oooo" "oo", 7},
    {"\"7\"",                          "r" "oooo" "oooo" "oo", 7},
    {" \" 7 \" ",                      "r" "oooo" "oooo" "oo", 7},
    {"\"true\"",                       "o" "xxxx" "xxxx" "xx", 1},
    {"\"1\"\"2\"",                     "x" "xxxx" "xxxx" "xx", 0},
    {"\"\"\"7\"\"\"",                  "x" "xxxx" "xxxx" "xx", 0},
    // quotes are removed only once
    {"\"\"1\"\"",                       "x" "xxxx" "xxxx" "xx", 0},
    {"\"\"0\"\"",                       "x" "xxxx" "xxxx" "xx", 0},
    {"\"\"7\"\"",                       "x" "xxxx" "xxxx" "xx", 0},
    {"\"\"true\"\"",                    "x" "xxxx" "xxxx" "xx", 0},
    {"\" \"1\" \"",                     "x" "xxxx" "xxxx" "xx", 0},
    {"\t7",                            "x" "xxxx" "xxxx" "xx", 0},
    {"7 7",                            "x" "xxxx" "xxxx" "xx", 0},
    // syntax
    {"+7",                             "r" "oooo" "oooo" "oo", 7},
    {" \"+7\"",                        "r" "oooo" "oooo" "oo", 7},
    {"+1",                             "r" "oooo" "oooo" "oo", 1},
    {"+1.5",                           "r" "rrrr" "rrrr" "oo", 1.5},
    {"+3e2",                           "r" "rooo" "rooo" "oo", 300},
    {"+inf",                           "r" "rrrr" "rrrr" "oo", INF},
    {"+128",                           "r" "rooo" "oooo" "oo", 128},
    {"+18446744073709551615",          "r" "rrrr" "rrro" "~~", 18446744073709551615.0},
    {"+",                              "x" "xxxx" "xxxx" "xx", 0},
    {"++7",                            "x" "xxxx" "xxxx" "xx", 0},
    {"+-7",                            "x" "xxxx" "xxxx" "xx", 0},
    {"+ 7",                            "x" "xxxx" "xxxx" "xx", 0},
    {"+true",                          "x" "xxxx" "xxxx" "xx", 0},
    {"-",                              "x" "xxxx" "xxxx" "xx", 0},
    {"--7",                            "x" "xxxx" "xxxx" "xx", 0},
    {"0x10",                           "x" "xxxx" "xxxx" "xx", 0},
    {"12abc",                          "x" "xxxx" "xxxx" "xx", 0},
    {"1.2.3",                          "x" "xxxx" "xxxx" "xx", 0},
    {"abc",                            "x" "xxxx" "xxxx" "xx", 0},
    // whole decimals and fractions
    {"1.0",                            "r" "oooo" "oooo" "oo", 1},
    {"-3.0",                           "r" "oooo" "rrrr" "oo", -3},
    {"3e2",                            "r" "rooo" "rooo" "oo", 300},
    {"1.5",                            "r" "rrrr" "rrrr" "oo", 1.5},
    {"0.1",                            "r" "rrrr" "rrrr" "~o", 0.1},
    // ranges
    {"-1",                             "r" "oooo" "rrrr" "oo", -1},
    {"-0",                             "r" "oooo" "oooo" "oo", 0},
    {"128",                            "r" "rooo" "oooo" "oo", 128},
    {"-129",                           "r" "rooo" "rrrr" "oo", -129},
    {"65536",                          "r" "rroo" "rroo" "oo", 65536},
    {"4294967296",                     "r" "rrro" "rrro" "oo", 4294967296.0},
    {"16777217",                       "r" "rroo" "rroo" "~o", 16777217},
    {"9007199254740993",               "r" "rrro" "rrro" "~~", 9007199254740992.0},
    {"9223372036854775807",            "r" "rrro" "rrro" "~~", 9223372036854775807.0},
    {"9223372036854775808",            "r" "rrrr" "rrro" "oo", 9223372036854775808.0},
    {"-9223372036854775808",           "r" "rrro" "rrrr" "oo", -9223372036854775808.0},
    {"-9223372036854775809",           "r" "rrrr" "rrrr" "~~", -9223372036854775808.0},
    {"18446744073709551615",           "r" "rrrr" "rrro" "~~", 18446744073709551615.0},
    {"18446744073709551616",           "r" "rrrr" "rrrr" "~~", 18446744073709551616.0},
    {"1e39",                           "r" "rrrr" "rrrr" "ro", 1e39},
    {"-1e39",                          "r" "rrrr" "rrrr" "ro", -1e39},
    {"1e-50",                          "r" "rrrr" "rrrr" "ro", 1e-50},
    {"1e400",                          "r" "rrrr" "rrrr" "rr", 0},
    {"1e-400",                         "r" "rrrr" "rrrr" "rr", 0},
    {"inf",                            "r" "rrrr" "rrrr" "oo", INF},
    {"-Infinity",                      "r" "rrrr" "rrrr" "oo", -INF},
    {"nan",                            "r" "rrrr" "rrrr" "oo", NOT_A_NUMBER},
};

const std::vector<Case> DECIMAL_COMMA_CASES = {
    {"1,5",                            "r" "rrrr" "rrrr" "oo", 1.5},
    {"0,1",                            "r" "rrrr" "rrrr" "~o", 0.1},
    {"+1,5",                           "r" "rrrr" "rrrr" "oo", 1.5},
    {"1,0",                            "r" "oooo" "oooo" "oo", 1},
    {"\"-2,00\"",                      "r" "oooo" "rrrr" "oo", -2},
    {"1.5",                            "r" "rrrr" "rrrr" "oo", 1.5},
    {"1,2,3",                          "x" "xxxx" "xxxx" "xx", 0},
    {"1.234,5",                        "x" "xxxx" "xxxx" "xx", 0},
    {"9007199254740993",               "r" "rrro" "rrro" "~~", 9007199254740992.0},
    {"True",                           "o" "xxxx" "xxxx" "xx", 1},
    {"",                               "e" "eeee" "eeee" "ee", 0},
};

std::string numericText(const bcsv::Row& row, size_t column) {
    // Bit-exact and the same for every type.
    std::ostringstream text;
    text << std::hexfloat;
    row.visitConst(column, [&](size_t, const auto& v) {
        if constexpr (std::is_floating_point_v<std::decay_t<decltype(v)>>)
            text << (std::signbit(v) ? "-" : "+") << std::fabs(v);
        else if constexpr (sizeof(v) == 1)
            text << static_cast<int>(v);
        else
            text << v;
    }, 1);
    return text.str();
}

/// The value of `c` stored as `type`.
std::string expectedText(const Case& c, ColumnType type, char status) {
    bcsv::Layout layout;
    layout.addColumn({"v", type});
    bcsv::Row row(layout);
    const double v = (status == 'o' || status == '~') ? c.value : 0.0;
    const std::string cell = c.cell;
    switch (type) {
        case ColumnType::BOOL:   row.set(0, v != 0.0); break;
        case ColumnType::INT8:   row.set(0, static_cast<int8_t>(v)); break;
        case ColumnType::INT16:  row.set(0, static_cast<int16_t>(v)); break;
        case ColumnType::INT32:  row.set(0, static_cast<int32_t>(v)); break;
        // Above 2^53 the double in the table is not the value.
        case ColumnType::INT64:  row.set(0, std::fabs(v) > 9e15 ? static_cast<int64_t>(std::stoll(cell)) : static_cast<int64_t>(v)); break;
        case ColumnType::UINT8:  row.set(0, static_cast<uint8_t>(v)); break;
        case ColumnType::UINT16: row.set(0, static_cast<uint16_t>(v)); break;
        case ColumnType::UINT32: row.set(0, static_cast<uint32_t>(v)); break;
        case ColumnType::UINT64: row.set(0, v > 9e15 ? static_cast<uint64_t>(std::stoull(cell)) : static_cast<uint64_t>(v)); break;
        case ColumnType::FLOAT:  row.set(0, cell == "-0" ? -0.0f : static_cast<float>(v)); break;
        default:                 row.set(0, cell == "-0" ? -0.0 : v); break;
    }
    return numericText(row, 0);
}

fs::path csv2bcsv() {
#ifdef BCSV_TOOL_DIR
    return bcsv_test::tool_path("csv2bcsv");
#else
    return {};
#endif
}

#ifdef BCSV_TOOL_DIR
// A build with tools has the program; a missing executable must fail the test.
#define SKIP_WITHOUT_CSV2BCSV() (void)0
#else
#define SKIP_WITHOUT_CSV2BCSV() \
    if (csv2bcsv().empty()) GTEST_SKIP() << "csv2bcsv is not built"
#endif

/// Runs csv2bcsv with `args`; returns its stderr (the warnings), fails the test
/// if it does not exit with 0.
std::string convert(const fs::path& in, const fs::path& out,
                    const std::vector<std::string>& args) {
    std::vector<std::string> argv;
    argv.reserve(args.size() + 3);
    argv.push_back("-f");
    argv.insert(argv.end(), args.begin(), args.end());
    argv.push_back(in.string());
    argv.push_back(out.string());
    const bcsv_test::ToolResult run = bcsv_test::run_tool(csv2bcsv(), argv);
    EXPECT_EQ(run.exit_code, 0) << bcsv_test::tool_message(run);
    return run.err;
}

/// The number in front of `what` in the warnings of csv2bcsv, 0 without such a warning.
size_t warned(const std::string& log, const std::string& what) {
    const size_t end = log.find(" " + what);
    if (end == std::string::npos) return 0;
    return std::stoul(log.substr(log.rfind(' ', end - 1) + 1));
}

void write(const fs::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

class CsvCell : public ::testing::TestWithParam<char> {
protected:
    const std::vector<Case>& cases() const { return GetParam() == '.' ? CASES : DECIMAL_COMMA_CASES; }
    std::vector<std::string> options() const {
        return {"-d", ";", "--decimal-separator", std::string(1, GetParam())};
    }
    bcsv_test::ScopedTempDir dir_{"csv_cell"};
};

TEST_P(CsvCell, ReaderAndToolAgreeOnEveryType) {
    std::string csv = "id;v\n";
    for (const Case& c : cases()) csv += "1;" + std::string(c.cell) + "\n";
    const fs::path in = dir_.path() / "cells.csv", out = dir_.path() / "cells.bcsv";
    write(in, csv);

    for (size_t t = 0; t < NUMERIC_TYPES.size(); ++t) {
        const ColumnType type = NUMERIC_TYPES[t];
        const std::string name(bcsv::toString(type));
        SCOPED_TRACE(name);
        bcsv::Layout layout;
        layout.addColumn({"id", ColumnType::INT32});
        layout.addColumn({"v", type});

        bcsv::CsvReader<bcsv::Layout> csv_reader(layout, ';', GetParam());
        ASSERT_TRUE(csv_reader.open(in)) << csv_reader.getErrorMsg();
        std::vector<std::string> values;
        size_t clamped = 0, unparseable = 0, errors = 0;
        for (const Case& c : cases()) {
            SCOPED_TRACE(c.cell);
            const char status = c.status[t];
            clamped += status == 'r' || status == '~';
            unparseable += status == 'x';
            errors += status == 'r' || status == 'x';
            ASSERT_TRUE(csv_reader.readNext());
            EXPECT_EQ(csv_reader.parseErrorCount(), errors);
            errors = csv_reader.parseErrorCount();
            values.push_back(numericText(csv_reader.row(), 1));
            EXPECT_EQ(values.back(), expectedText(c, type, status));
        }

        if (csv2bcsv().empty()) continue;
        std::vector<std::string> args = options();
        args.push_back("--types");
        args.push_back("v=" + name);
        const std::string log = convert(in, out, args);
        EXPECT_EQ(warned(log, "value(s) clamped"), clamped) << log;
        EXPECT_EQ(warned(log, "unparseable value(s)"), unparseable) << log;
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(out)) << reader.getErrorMsg();
        for (size_t i = 0; i < cases().size(); ++i) {
            SCOPED_TRACE(cases()[i].cell);
            ASSERT_TRUE(reader.readNext());
            if (cases()[i].status[t] != 'r') {   // csv2bcsv stores the saturated value
                EXPECT_EQ(numericText(reader.row(), 1), values[i]);
            }
        }
    }
    SKIP_WITHOUT_CSV2BCSV();
}

// Whatever type csv2bcsv picks for a cell, CsvReader reads the cell as that type
// without an error and with the same value.
TEST_P(CsvCell, InferredTypesReadWithoutErrors) {
    SKIP_WITHOUT_CSV2BCSV();
    std::string names = "last", cells = "end";
    for (size_t i = cases().size(); i-- > 0;) {
        names = "c" + std::to_string(i) + ";" + names;
        cells = std::string(cases()[i].cell) + ";" + cells;
    }
    const fs::path in = dir_.path() / "row.csv", out = dir_.path() / "row.bcsv";
    write(in, names + "\n" + cells + "\n");
    convert(in, out, options());

    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out)) << reader.getErrorMsg();
    ASSERT_TRUE(reader.readNext());
    bcsv::CsvReader<bcsv::Layout> csv_reader(reader.layout(), ';', GetParam());
    ASSERT_TRUE(csv_reader.open(in)) << csv_reader.getErrorMsg();
    ASSERT_TRUE(csv_reader.readNext());
    EXPECT_EQ(csv_reader.parseErrorCount(), 0u) << csv_reader.getErrorMsg();
    for (size_t i = 0; i < cases().size(); ++i) {
        SCOPED_TRACE(cases()[i].cell);
        const ColumnType type = reader.layout().columnType(i);
        if (type == ColumnType::STRING) {
            EXPECT_EQ(reader.row().get<std::string>(i), csv_reader.row().get<std::string>(i));
        } else {
            EXPECT_EQ(numericText(reader.row(), i), numericText(csv_reader.row(), i));
        }
        for (size_t t = 0; t < NUMERIC_TYPES.size(); ++t) {
            if (NUMERIC_TYPES[t] == type) {
                EXPECT_EQ(cases()[i].status[t], 'o');
            }
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Decimal, CsvCell, ::testing::Values('.', ','),
                         [](const auto& info) { return info.param == '.' ? "Point" : "Comma"; });

TEST(CsvCellReader, SkippedLinesAreCounted) {
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv";
    write(in, "a,b\n1,2\n3\n4,x\n5,6,7\n8,9\n10\n");
    bcsv::Layout layout;
    layout.addColumn({"a", ColumnType::INT32});
    layout.addColumn({"b", ColumnType::INT32});
    bcsv::CsvReader<bcsv::Layout> reader(layout);
    ASSERT_TRUE(reader.open(in));
    const std::array<std::array<size_t, 2>, 3> expected = {{{1, 0}, {4, 2}, {8, 3}}};   // a, errors
    for (const auto& [a, errors] : expected) {
        ASSERT_TRUE(reader.readNext());
        EXPECT_EQ(reader.row().get<int32_t>(0), static_cast<int32_t>(a));
        EXPECT_EQ(reader.parseErrorCount(), errors);
    }
    EXPECT_FALSE(reader.readNext());
    EXPECT_EQ(reader.parseErrorCount(), 4u);
    EXPECT_EQ(reader.getErrorMsg().rfind("Warning:", 0), 0u) << reader.getErrorMsg();
}

TEST(CsvCellTool, ForcedValuesSaturate) {
    SKIP_WITHOUT_CSV2BCSV();
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv", out = dir.path() / "out.bcsv";
    write(in, "i8,u64,i64,b,d,f\n"
              "300,-5,9223372036854775808,2,1e400,-1e39\n"
              "-300,18446744073709551616,-9223372036854775809,1.0,1e-400,1e-50\n"
              "2.6,1e400,nan,0.0,-1e400,0.1\n");
    const std::string log = convert(in, out, {"--types", "int8,uint64,int64,bool,double,float"});
    EXPECT_EQ(log.find("unparseable"), std::string::npos) << log;
    for (size_t pos = 0, i = 0; i < 6; ++i) {
        pos = log.find("3 value(s) clamped", pos + 1);
        EXPECT_NE(pos, std::string::npos) << log;
    }
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out));
    const auto check = [&](int8_t i8, uint64_t u64, int64_t i64, bool b, double d, float f) {
        ASSERT_TRUE(reader.readNext());
        EXPECT_EQ(reader.row().get<int8_t>(0), i8);
        EXPECT_EQ(reader.row().get<uint64_t>(1), u64);
        EXPECT_EQ(reader.row().get<int64_t>(2), i64);
        EXPECT_EQ(reader.row().get<bool>(3), b);
        EXPECT_EQ(reader.row().get<double>(4), d);
        EXPECT_EQ(reader.row().get<float>(5), f);
    };
    constexpr auto I64 = std::numeric_limits<int64_t>{};
    constexpr auto U64 = std::numeric_limits<uint64_t>{};
    check(127, 0, I64.max(), true, INF, -std::numeric_limits<float>::infinity());
    check(-128, U64.max(), I64.min(), true, 0.0, 0.0f);
    check(3, U64.max(), 0, false, -INF, 0.1f);
}

TEST(CsvCellTool, ToleranceAcceptsNearbyValues) {
    SKIP_WITHOUT_CSV2BCSV();
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv", out = dir.path() / "out.bcsv";
    write(in, "i,f\n2.001,0.1\n3,1e-50\n");
    const std::string log = convert(in, out, {"--tolerance", "0.01"});
    EXPECT_EQ(log.find("Warning"), std::string::npos) << log;
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out));
    EXPECT_EQ(reader.layout().columnType(0), ColumnType::UINT8);
    EXPECT_EQ(reader.layout().columnType(1), ColumnType::FLOAT);
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<uint8_t>(0), 2);
    EXPECT_EQ(reader.row().get<float>(1), 0.1f);
}

// 255.6 rounds to 256: the column is widened, not clamped to 255 within the tolerance.
TEST(CsvCellTool, ToleranceDoesNotClampInferredColumns) {
    SKIP_WITHOUT_CSV2BCSV();
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv", out = dir.path() / "out.bcsv";
    write(in, "max,min\n5,5\n255.4,-0.4\n255.6,-0.6\n");
    convert(in, out, {"--sample", "1", "--tolerance", "0.6"});
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out));
    ASSERT_EQ(reader.layout().columnType(0), ColumnType::UINT16);
    ASSERT_EQ(reader.layout().columnType(1), ColumnType::INT8);
    ASSERT_TRUE(reader.readNext());
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<uint16_t>(0), 255);
    EXPECT_EQ(reader.row().get<int8_t>(1), 0);
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<uint16_t>(0), 256);
    EXPECT_EQ(reader.row().get<int8_t>(1), -1);
}

// The probe and the writer must agree on a cell with two pairs of quotes.
TEST(CsvCellTool, DoublyQuotedCellsKeepTheirText) {
    SKIP_WITHOUT_CSV2BCSV();
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv", out = dir.path() / "out.bcsv";
    write(in, "a;b;c\ntrue;1;false\n\"\"1\"\";\"\"0\"\";\"\"true\"\"\n");
    convert(in, out, {"-d", ";"});
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out));
    ASSERT_TRUE(reader.readNext());
    ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<std::string>(0), "\"1\"");
    EXPECT_EQ(reader.row().get<std::string>(1), "\"0\"");
    EXPECT_EQ(reader.row().get<std::string>(2), "\"true\"");
}

TEST(CsvCellTool, RoundedIntegerBehindTheSampleKeepsItsText) {
    SKIP_WITHOUT_CSV2BCSV();
    const bcsv_test::ScopedTempDir dir("csv_cell");
    const fs::path in = dir.path() / "in.csv", out = dir.path() / "out.bcsv";
    write(in, "d\n0.1\n0.2\n9007199254740993\n");
    const std::string log = convert(in, out, {"--sample", "2"});
    EXPECT_NE(log.find("kept as STRING"), std::string::npos) << log;
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(out));
    for (int i = 0; i < 3; ++i) ASSERT_TRUE(reader.readNext());
    EXPECT_EQ(reader.row().get<std::string>(0), "9007199254740993");
}

/// The shortcut of parseCell() for integers gives what the complete rules give.
template<typename T>
void expectSameAsAllRules(const std::string& cell) {
    T shortcut{}, complete{};
    std::string scratch;
    const CellStatus status = bcsv::parseCell<T>(cell, '.', shortcut, scratch);
    EXPECT_EQ(status, bcsv::detail::parseAnyCell<T>(cell, '.', complete, scratch)) << cell;
    EXPECT_EQ(shortcut, complete) << cell;
}

TEST(CsvCellInteger, ShortcutMatchesAllRules) {
    std::vector<std::string> cells = {"", "-", "/", ":", "1/", "1:", "-0", "007", "1\xB2", "99999999999999999999",
                                      "0000000000000000001", "00000000000000000001"};
    for (int bits = 0; bits <= 64; ++bits) {
        const uint64_t edge = bits == 64 ? 0 : uint64_t{1} << bits;
        for (const uint64_t v : {edge - 2, edge - 1, edge, edge + 1}) cells.push_back(std::to_string(v));
    }
    for (uint64_t v = 1; v < 1'000'000'000'000'000'000u; v *= 10) {
        for (const uint64_t w : {v * 10 - 1, v * 10}) cells.push_back(std::to_string(w));
    }
    for (size_t i = cells.size(); i-- > 0;) cells.push_back("-" + cells[i]);
    for (const std::string& cell : cells) {
        expectSameAsAllRules<int8_t>(cell);
        expectSameAsAllRules<int16_t>(cell);
        expectSameAsAllRules<int32_t>(cell);
        expectSameAsAllRules<int64_t>(cell);
        expectSameAsAllRules<uint8_t>(cell);
        expectSameAsAllRules<uint16_t>(cell);
        expectSameAsAllRules<uint32_t>(cell);
        expectSameAsAllRules<uint64_t>(cell);
    }
}

// FLOAT cells are parsed as double and then rounded; the result must be the one
// of the direct conversion, also half way between two floats and at the limits.
TEST(CsvCellFloat, MatchesTheDirectConversion) {
    std::vector<std::string> cells = {
        "1.000000059604644775390625",       "1.0000000596046447753906250001",
        "1.0000000596046447753906249999",   "3.4028235677973366e38",
        "3.40282356779733661637539395458e38", "3.4028235e38",
        "7.006492321624085e-46",            "7.0064923216240854e-46",
        "7.1e-46",                          "1.1754943508222875e-38",
        "1.17549429e-38",                   "0.0",
        "-0.0",                             "-inf"};
    std::mt19937_64 random(4711);
    for (int i = 0; i < 100000; ++i) {
        std::string cell = (random() & 1) ? "-" : "";
        for (size_t digits = 1 + random() % 24, k = 0; k < digits; ++k) {
            cell += static_cast<char>('0' + random() % 10);
            if (k == 0) cell += '.';
        }
        cells.push_back(cell + "e" + std::to_string(static_cast<int>(random() % 100) - 55));
    }
    // Exact midpoints of neighbouring floats, and just above them.
    for (int i = 0; i < 10000; ++i) {
        const float  f = std::ldexp(static_cast<float>((1u << 23) + random() % (1u << 23)),
                                    static_cast<int>(random() % 40) - 23);
        const double middle = (static_cast<double>(f) + std::nextafter(f, INFINITY)) / 2;
        char text[128];
        std::snprintf(text, sizeof text, "%.60f", middle);
        cells.emplace_back(text);
        cells.push_back(std::string(text) + "1");
    }
    std::string scratch;
    for (const std::string& cell : cells) {
        float direct = 0.0f, parsed = 1.0f;
        const auto r = bcsv::compat::from_chars(cell.data(), cell.data() + cell.size(), direct);
        const bool fits = r.ec == std::errc{};
        const CellStatus status = bcsv::parseCell(cell, '.', parsed, scratch);
        ASSERT_EQ(status == CellStatus::OK || status == CellStatus::INEXACT, fits) << cell;
        ASSERT_EQ(parsed, fits ? direct : 0.0f) << cell;
        ASSERT_EQ(std::signbit(parsed), fits && std::signbit(direct)) << cell;
    }
}

} // namespace
