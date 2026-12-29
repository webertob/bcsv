/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file golden_legacy_test.cpp
 * @brief Files of the releases before 1.5.0, and of 1.5.0 built without git
 *        (tests/golden/data/, see golden/golden_legacy_spec.hpp).
 *
 * 1.2.0 and later must be read; 1.0 and 1.1 must be refused. What today's library
 * does not do yet is listed in the two tables below and skipped. The files are
 * frozen: whoever implements it removes the entry and nothing else.
 */

#include "golden/golden_legacy_spec.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>

namespace fs = std::filesystem;
using golden::Case;
using golden::Release;

namespace {

const fs::path DATA_DIR = BCSV_GOLDEN_DATA_DIR;

/// Directories whose files must be read but cannot be yet.
const std::map<std::string, std::string> NOT_YET_READABLE{
    {"1.2.0", "1.2.0 wrote a 16-byte header without creation time, which the reader takes for "
              "the 24-byte one; needs the legacy reader of ADR-0016. Parsing the header is not "
              "enough: FileHeader::getBinarySize() is 8 bytes too large for these files, and the "
              "footer check and the index rebuild of ReaderDirectAccess start from it"},
};

/// Files that must be refused but are not yet: "<directory>/<case>".
const std::map<std::string, std::string> NOT_YET_REFUSED{
    {"1.0.0/uint8first_flat_packetlz4",
     "opens without error as 2 columns (INT64, BOOL) and no rows: the version gate reads the "
     "first column's type as the major version; needs the 1.0 check of the 1.6 reader"},
};

/// (directory, case) of every file of `releases`.
std::vector<std::tuple<std::string, std::string>> filesOf(const std::vector<Release>& releases) {
    std::vector<std::tuple<std::string, std::string>> out;
    for (const Release& r : releases) {
        for (const std::string& c : r.cases) out.emplace_back(r.dir, c);
    }
    return out;
}

const Release& releaseOf(const std::string& dir) {
    for (const auto* list : {&golden::readableReleases(), &golden::refusedReleases()}) {
        for (const Release& r : *list) {
            if (r.dir == dir) return r;
        }
    }
    throw std::runtime_error("unknown release directory " + dir);
}

std::string paramName(const ::testing::TestParamInfo<std::tuple<std::string, std::string>>& info) {
    std::string name = "v" + std::get<0>(info.param) + "_" + std::get<1>(info.param);
    for (char& ch : name) {
        if (ch == '.') ch = '_';
    }
    return name;
}

class GoldenFile : public ::testing::TestWithParam<std::tuple<std::string, std::string>> {
protected:
    const std::string& dir() const { return std::get<0>(GetParam()); }
    const std::string& caseName() const { return std::get<1>(GetParam()); }
    const Case& testCase() const { return golden::legacyCase(caseName()); }
    const Release& release() const { return releaseOf(dir()); }
    fs::path file() const { return DATA_DIR / dir() / (caseName() + ".bcsv"); }

    /// The version bytes, read without the library: they follow the magic,
    /// except in the 24-byte header, where the creation time comes first.
    std::string versionBytes(size_t offset) const {
        char bytes[24] = {};
        std::ifstream in(file(), std::ios::binary);
        in.read(bytes, sizeof(bytes));
        EXPECT_GT(in.gcount(), static_cast<std::streamsize>(offset + 2)) << file();
        EXPECT_EQ(std::string(bytes, 4), "BCSV");
        auto number = [&](size_t i) { return std::to_string(static_cast<unsigned char>(bytes[i])); };
        return number(offset) + "." + number(offset + 1) + "." + number(offset + 2);
    }
};

// ── Corpus completeness ─────────────────────────────────────────────────────

TEST(GoldenLegacyCorpus, FilesMatchSpec) {
    std::set<std::string> names;
    for (const Case& c : golden::legacyCases()) {
        EXPECT_TRUE(names.insert(c.name).second) << "duplicate case " << c.name;
    }
    for (const auto* list : {&golden::readableReleases(), &golden::refusedReleases()}) {
        for (const Release& r : *list) {
            std::set<std::string> expected, found;
            for (const std::string& c : r.cases) expected.insert(c + ".bcsv");
            ASSERT_TRUE(fs::is_directory(DATA_DIR / r.dir)) << (DATA_DIR / r.dir);
            for (const auto& entry : fs::directory_iterator(DATA_DIR / r.dir)) {
                found.insert(entry.path().filename().string());
            }
            EXPECT_EQ(found, expected) << "directory " << r.dir;
        }
    }
}

// ── 1.2.0 and later: read ───────────────────────────────────────────────────

class GoldenLegacy : public GoldenFile {};

/// Proves which release wrote the file, whether or not the library can read it.
TEST_P(GoldenLegacy, VersionBytes) {
    const bool has_creation_time = dir() != "1.2.0";
    EXPECT_EQ(versionBytes(has_creation_time ? 12 : 4), release().header_version);
}

TEST_P(GoldenLegacy, HeaderAndLayout) {
    if (NOT_YET_READABLE.count(dir())) GTEST_SKIP() << NOT_YET_READABLE.at(dir());

    const Case& c = testCase();
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(file())) << reader.getErrorMsg();
    EXPECT_EQ(reader.fileHeader().versionString(), release().header_version);
    EXPECT_EQ(static_cast<uint16_t>(reader.fileFlags()), static_cast<uint16_t>(c.headerFlags()));
    EXPECT_EQ(reader.compressionLevel(), c.compressionLevel());

    const auto cols = golden::columns(c.schema);
    ASSERT_EQ(reader.layout().columnCount(), cols.size());
    for (size_t i = 0; i < cols.size(); ++i) {
        EXPECT_EQ(reader.layout().columnName(i), cols[i].expected) << "column " << i;
        EXPECT_EQ(reader.layout().columnType(i), cols[i].type) << "column " << i;
    }
}

TEST_P(GoldenLegacy, Values) {
    if (NOT_YET_READABLE.count(dir())) GTEST_SKIP() << NOT_YET_READABLE.at(dir());

    const Case& c = testCase();
    const auto cols = golden::columns(c.schema);

    // Sequential. The unflushed tail of a crashed file may be cut anywhere, and
    // the reader may report that by throwing.
    uint64_t rows = 0;
    {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(file())) << reader.getErrorMsg();
        try {
            while (reader.readNext()) {
                const std::string diff = golden::checkRow(reader.row(), c.schema, cols, rows);
                ASSERT_EQ(diff, "") << "sequential read";
                ++rows;
            }
            if (!c.crash) {
                EXPECT_EQ(reader.getErrorMsg(), "");
            }
        } catch (const std::exception& ex) {
            EXPECT_TRUE(c.crash) << "readNext() threw after " << rows << " rows: " << ex.what();
        }
    }
    if (c.crash) {
        ASSERT_GE(rows, c.durable);
        ASSERT_LE(rows, c.rows);
    } else {
        ASSERT_EQ(rows, c.rows);
    }

    if (c.isStream()) return;   // no packets, no random access

    bcsv::ReaderDirectAccess<bcsv::Layout> direct;
    if (c.crash) {
        ASSERT_TRUE(direct.open(file(), /*rebuildFooter=*/true)) << direct.getErrorMsg();
        ASSERT_LE(direct.rowCount(), rows);
        // flush() closes the packet from 1.3.0 on; 1.2.0 only flushed the stream
        if (dir() != "1.2.0") {
            EXPECT_EQ(direct.rowCount(), c.durable);
        }
    } else {
        ASSERT_TRUE(direct.open(file())) << direct.getErrorMsg();
        ASSERT_EQ(direct.rowCount(), c.rows);
    }
    const uint64_t count = direct.rowCount();
    auto check = [&](uint64_t r) {
        ASSERT_TRUE(direct.read(r)) << "read(" << r << "): " << direct.getErrorMsg();
        ASSERT_EQ(golden::checkRow(direct.row(), c.schema, cols, r), "") << "direct access";
    };
    for (uint64_t r = 0; r < count && !HasFatalFailure(); ++r) check(r);
    for (uint64_t r = count; r > 0 && !HasFatalFailure(); r = r > 7 ? r - 7 : 0) check(r - 1);

    const auto& multi = release().multi_packet;
    if (std::find(multi.begin(), multi.end(), c.name) != multi.end()) {
        EXPECT_GE(direct.fileFooter().packetIndex().size(), 2u);
    }
}

INSTANTIATE_TEST_SUITE_P(Release, GoldenLegacy,
                         ::testing::ValuesIn(filesOf(golden::readableReleases())), paramName);

// ── 1.0 and 1.1: refuse ─────────────────────────────────────────────────────

class GoldenRefused : public GoldenFile {};

TEST_P(GoldenRefused, VersionBytes) {
    EXPECT_EQ(versionBytes(4), release().header_version);
}

TEST_P(GoldenRefused, ReaderRefuses) {
    const std::string key = dir() + "/" + caseName();
    if (NOT_YET_REFUSED.count(key)) GTEST_SKIP() << NOT_YET_REFUSED.at(key);

    bcsv::Reader<bcsv::Layout> reader;
    EXPECT_FALSE(reader.open(file()));
    EXPECT_FALSE(reader.isOpen());
    EXPECT_NE(reader.getErrorMsg(), "");

    for (const bool rebuild : {false, true}) {
        bcsv::ReaderDirectAccess<bcsv::Layout> direct;
        EXPECT_FALSE(direct.open(file(), rebuild)) << "rebuildFooter=" << rebuild;
    }
}

INSTANTIATE_TEST_SUITE_P(Release, GoldenRefused,
                         ::testing::ValuesIn(filesOf(golden::refusedReleases())), paramName);

}  // namespace
