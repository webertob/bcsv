/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file golden_compat_test.cpp
 * @brief Backward compatibility: the current library reads files written by
 *        released 1.5 versions (tests/golden/data/, see golden_spec.hpp).
 *
 * The files are frozen. If a test here fails, the reader changed, not the file:
 * fix the reader rather than regenerating the corpus.
 */

#include "golden/golden_reference.hpp"
#include "test_temp_utils.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
using golden::Case;

namespace {

const fs::path DATA_DIR = BCSV_GOLDEN_DATA_DIR;

/// data/reference_1.5.26.tsv: relative file name -> the rest of the line.
const std::map<std::string, std::string>& reference() {
    static const std::map<std::string, std::string> entries = [] {
        std::map<std::string, std::string> m;
        std::ifstream in(DATA_DIR / "reference_1.5.26.tsv", std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t tab = line.find('\t');
            std::string rest = line.substr(tab + 1);
            if (!rest.empty() && rest.back() == '\r') rest.pop_back();
            m[line.substr(0, tab)] = rest;
        }
        return m;
    }();
    return entries;
}

golden::Reading parseReading(const std::string& tsv) {
    golden::Reading r;
    std::istringstream in(tsv);
    int error = 0;
    in >> r.seq_rows >> error >> r.da_rows >> r.packets >> std::hex >> r.csv_hash;
    r.seq_error = error != 0;
    return r;
}

/// Sequential read of `file`, every value checked. Returns the rows delivered.
uint64_t verifySequential(const fs::path& file, const Case& c, bool* threw = nullptr) {
    const auto cols = golden::columns(c.schema);
    bcsv::Reader<bcsv::Layout> reader;
    EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
    if (!reader.isOpen()) return 0;
    uint64_t rows = 0;
    bool error = false;
    try {
        while (reader.readNext()) {
            const std::string diff = golden::checkRow(reader.row(), c.schema, cols, rows);
            if (!diff.empty()) {
                ADD_FAILURE() << "sequential read: " << diff;
                return rows;
            }
            ++rows;
            EXPECT_EQ(reader.rowPos(), rows);
        }
        EXPECT_EQ(reader.getErrorMsg(), "") << "readNext() ended with an error message";
    } catch (const std::exception& ex) {
        error = true;
        if (!threw) ADD_FAILURE() << "readNext() threw after " << rows << " rows: " << ex.what();
    }
    if (threw) *threw = error;
    return rows;
}

/// Every row of an open ReaderDirectAccess: forward, then backwards in strides.
void verifyDirect(bcsv::ReaderDirectAccess<bcsv::Layout>& reader, const Case& c, uint64_t rows) {
    const auto cols = golden::columns(c.schema);
    ASSERT_EQ(reader.rowCount(), rows);
    auto check = [&](uint64_t r) {
        if (!reader.read(r)) {
            ADD_FAILURE() << "read(" << r << ") failed: " << reader.getErrorMsg();
            return false;
        }
        const std::string diff = golden::checkRow(reader.row(), c.schema, cols, r);
        if (!diff.empty()) ADD_FAILURE() << "direct access: " << diff;
        return diff.empty();
    };
    for (uint64_t r = 0; r < rows; ++r) {
        if (!check(r)) return;
    }
    for (uint64_t r = rows; r > 0; r = r > 7 ? r - 7 : 0) {
        if (!check(r - 1)) return;
    }
    EXPECT_FALSE(reader.read(rows));
}

std::string paramName(const ::testing::TestParamInfo<std::tuple<std::string, size_t>>& info) {
    std::string name = "v" + std::get<0>(info.param) + "_" + golden::cases()[std::get<1>(info.param)].name;
    for (char& ch : name) {
        if (ch == '.') ch = '_';
    }
    return name;
}

// ── Corpus completeness ─────────────────────────────────────────────────────

TEST(GoldenCorpus, FilesMatchSpec) {
    std::set<std::string> expected;
    for (const Case& c : golden::cases()) expected.insert(c.name + ".bcsv");
    ASSERT_EQ(expected.size(), golden::cases().size()) << "duplicate case names";

    for (const auto& version : golden::versions()) {
        std::set<std::string> found;
        ASSERT_TRUE(fs::is_directory(DATA_DIR / version)) << (DATA_DIR / version);
        for (const auto& entry : fs::directory_iterator(DATA_DIR / version)) {
            found.insert(entry.path().filename().string());
        }
        EXPECT_EQ(found, expected) << "version " << version;
    }
    EXPECT_EQ(reference().size(), expected.size() * golden::versions().size());
}

// ── Every file ──────────────────────────────────────────────────────────────

class GoldenCompat : public ::testing::TestWithParam<std::tuple<std::string, size_t>> {
protected:
    const std::string& version() const { return std::get<0>(GetParam()); }
    const Case& testCase() const { return golden::cases()[std::get<1>(GetParam())]; }
    fs::path file() const { return DATA_DIR / version() / (testCase().name + ".bcsv"); }
    std::string relativeName() const { return version() + "/" + testCase().name + ".bcsv"; }
};

TEST_P(GoldenCompat, HeaderAndLayout) {
    const Case& c = testCase();
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(file())) << reader.getErrorMsg();

    // the header proves that the released version wrote the file
    const auto& header = reader.fileHeader();
    EXPECT_EQ(std::to_string(header.versionMajor()) + "." + std::to_string(header.versionMinor()) +
                  "." + std::to_string(header.versionPatch()),
              version());
    EXPECT_EQ(static_cast<uint16_t>(reader.fileFlags()), static_cast<uint16_t>(c.headerFlags()));
    EXPECT_EQ(reader.compressionLevel(), c.compressionLevel());

    const auto cols = golden::columns(c.schema);
    ASSERT_EQ(reader.layout().columnCount(), cols.size());
    for (size_t i = 0; i < cols.size(); ++i) {
        EXPECT_EQ(reader.layout().columnName(i), cols[i].expected) << "column " << i;
        EXPECT_EQ(reader.layout().columnType(i), cols[i].type) << "column " << i;
        EXPECT_EQ(reader.layout().columnIndex(cols[i].expected), i) << "column " << i;
    }
}

TEST_P(GoldenCompat, Values) {
    const Case& c = testCase();
    ASSERT_TRUE(reference().count(relativeName()));
    const golden::Reading expected = parseReading(reference().at(relativeName()));

    bool threw = false;
    const uint64_t rows = verifySequential(file(), c, c.crash ? &threw : nullptr);
    if (c.crash) {
        ASSERT_GE(expected.seq_rows, c.durable);
        ASSERT_LE(expected.seq_rows, c.rows);
        EXPECT_EQ(rows, expected.seq_rows);
        EXPECT_EQ(threw, expected.seq_error);
    } else {
        EXPECT_EQ(rows, c.rows);
    }

    if (c.isStream()) return;   // no packets, no random access

    bcsv::ReaderDirectAccess<bcsv::Layout> direct;
    if (c.crash) {
        EXPECT_FALSE(direct.open(file())) << "a file without a footer opened without rebuild";
        ASSERT_TRUE(direct.open(file(), /*rebuildFooter=*/true)) << direct.getErrorMsg();
        verifyDirect(direct, c, c.durable);   // complete packets only
    } else {
        ASSERT_TRUE(direct.open(file())) << direct.getErrorMsg();
        verifyDirect(direct, c, c.rows);
    }
    if (c.multi_packet || c.crash) {
        EXPECT_GE(direct.fileFooter().packetIndex().size(), 2u);
    }
}

/// Row counts, packet counts and CSV text are what 1.5.26 produced.
TEST_P(GoldenCompat, MatchesRelease_1_5_26) {
    ASSERT_TRUE(reference().count(relativeName()));
    golden::Reading expected = parseReading(reference().at(relativeName()));
    golden::Reading actual = golden::readReference(file(), testCase());
#if !defined(__GLIBCXX__)
    // NaN and float text depends on the standard library the hashes were made with
    actual.csv_hash = expected.csv_hash = 0;
#endif
    EXPECT_EQ(actual.toTsv(), expected.toTsv())
        << "columns: seq_rows seq_error da_rows packets csv_xxh64";
}

INSTANTIATE_TEST_SUITE_P(
    Release, GoldenCompat,
    ::testing::Combine(::testing::ValuesIn(golden::versions()),
                       ::testing::Range(size_t{0}, golden::cases().size())),
    paramName);

// ── Tools on the crashed files ──────────────────────────────────────────────

/// Exit code of `tool args`, output discarded.
int runTool(const std::string& tool, const std::string& args) {
#ifdef _WIN32
    const std::string cmd = "\"\"" + tool + "\" " + args + " >NUL 2>&1\"";
    return std::system(cmd.c_str());
#else
    const std::string cmd = "\"" + tool + "\" " + args + " >/dev/null 2>&1";
    const int status = std::system(cmd.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

std::string quoted(const fs::path& p) { return "\"" + p.string() + "\""; }

std::vector<size_t> crashCases() {
    std::vector<size_t> out;
    for (size_t i = 0; i < golden::cases().size(); ++i) {
        if (golden::cases()[i].crash) out.push_back(i);
    }
    return out;
}

class GoldenTools : public GoldenCompat {};

TEST_P(GoldenTools, RepairAndValidateCrashedFile) {
#if !defined(BCSV_GOLDEN_REPAIR) || !defined(BCSV_GOLDEN_VALIDATE)
    GTEST_SKIP() << "CLI tools not built (BUILD_TOOLS=OFF)";
#else
    const Case& c = testCase();
    ASSERT_TRUE(fs::exists(BCSV_GOLDEN_REPAIR)) << BCSV_GOLDEN_REPAIR;
    ASSERT_TRUE(fs::exists(BCSV_GOLDEN_VALIDATE)) << BCSV_GOLDEN_VALIDATE;
    const fs::path dir = bcsv_test::unique_temp_dir("golden_" + c.name);
    const fs::path repaired = dir / "repaired.bcsv";

    const golden::Reading expected = parseReading(reference().at(relativeName()));
    // the damaged file itself: unreadable if reading it throws; else a packet file is
    // incomplete without its footer, while the stream files were cut after a whole row
    const int exitCode = expected.seq_error ? 2 : c.isStream() ? 0 : 1;
    EXPECT_EQ(runTool(BCSV_GOLDEN_VALIDATE, "-i " + quoted(file())), exitCode);

    ASSERT_EQ(runTool(BCSV_GOLDEN_REPAIR, "-i " + quoted(file()) + " -o " + quoted(repaired)), 0);
    ASSERT_TRUE(fs::exists(repaired));
    EXPECT_EQ(runTool(BCSV_GOLDEN_VALIDATE, "-i " + quoted(repaired) + " --deep"), 0);

    // repair keeps exactly the rows a sequential read of the damaged file gives
    const uint64_t rows = verifySequential(repaired, c);
    EXPECT_EQ(rows, expected.seq_rows);
    if (!c.isStream()) {
        bcsv::ReaderDirectAccess<bcsv::Layout> direct;
        ASSERT_TRUE(direct.open(repaired)) << direct.getErrorMsg();
        verifyDirect(direct, c, rows);
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
#endif
}

INSTANTIATE_TEST_SUITE_P(
    Release, GoldenTools,
    ::testing::Combine(::testing::ValuesIn(golden::versions()), ::testing::ValuesIn(crashCases())),
    paramName);

}  // namespace
