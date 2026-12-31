/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file cross_language_test.cpp
 * @brief The C++ side of the cross-language matrix (tests/matrix/README.md), and the generator of its fixtures.
 *
 *     BCSV_WRITE_MATRIX=1 build/<preset>/bin/bcsv_gtest --gtest_filter='CrossLanguage.*'
 */

#include <bcsv/bcsv.h>

#include "../test_temp_utils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace bcsv;

namespace {

const fs::path GOLDEN_DIR = BCSV_GOLDEN_DATA_DIR;
const fs::path MATRIX_DIR = GOLDEN_DIR.parent_path().parent_path() / "matrix";
const fs::path FILES_DIR = MATRIX_DIR / "files";
const fs::path FROZEN_DIR = MATRIX_DIR / "frozen-1.6.0-rc.1";   // the fixtures at the format freeze

#ifdef _MSC_VER
#    pragma warning(disable : 4996)   /* getenv() "may be unsafe" */
#endif
bool generating() { return std::getenv("BCSV_WRITE_MATRIX") != nullptr; }

constexpr uint64_t CREATION_TIME = 1700000000;
constexpr size_t BLOCK_KB = 64, FLUSH_AFTER = 8;

struct FileCodecCase {
    const char* name;
    FileFlags   flags;
    size_t      level;
    bool        same_bytes;   ///< no LZ4: the bytes do not depend on a library version
    bool        plain;        ///< there is also a fixture without metadata
};

const std::vector<FileCodecCase>& fileCodecs() {
    static const std::vector<FileCodecCase> all = {
        {"stream", FileFlags::STREAM_MODE, 0, true, true},
        {"stream_lz4", FileFlags::STREAM_MODE, 1, false, false},
        {"packet", FileFlags::NONE, 0, true, true},
        {"packet_lz4", FileFlags::NONE, 1, false, false},
        {"packet_lz4_batch", FileFlags::BATCH_COMPRESS, 6, false, false},
#ifdef BCSV_HAS_ZSTD
        {"packet_zstd_batch", FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS, 3, true, true},
#endif
    };
    return all;
}

const char* const ROW_CODECS[] = {"flat", "zoh", "delta", "delta_sparse"};

// ── data.tsv ─────────────────────────────────────────────────────────

std::vector<std::string> split(const std::string& line, char separator) {
    std::vector<std::string> cells;
    size_t start = 0;
    for (size_t end; (end = line.find(separator, start)) != std::string::npos; start = end + 1)
        cells.push_back(line.substr(start, end - start));
    cells.push_back(line.substr(start));
    return cells;
}

std::vector<std::string> lines(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    EXPECT_TRUE(in) << file;
    std::vector<std::string> result;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        result.push_back(line);
    }
    return result;
}

ColumnType typeByName(const std::string& name) {
    for (int t = 0; t <= static_cast<int>(ColumnType::FLOAT8_E5M2); ++t) {
        if (name == toString(static_cast<ColumnType>(t))) return static_cast<ColumnType>(t);
    }
    throw std::runtime_error("unknown type " + name);
}

struct Table {
    Layout                                layout;
    std::vector<std::vector<std::string>> rows;
};

const Table& table() {
    static const Table t = [] {
        Table result;
        const auto text = lines(MATRIX_DIR / "data.tsv");
        const auto names = split(text.at(0), '\t'), types = split(text.at(1), '\t');
        for (size_t c = 0; c < names.size(); ++c) result.layout.addColumn({names[c], typeByName(types.at(c))});
        for (size_t r = 2; r < text.size(); ++r) result.rows.push_back(split(text[r], '\t'));
        return result;
    }();
    return t;
}

/// "nan" is the positive quiet NaN in every language.
float parseFloat(const std::string& s) {
    return s == "nan" ? std::bit_cast<float>(uint32_t{0x7FC00000}) : std::strtof(s.c_str(), nullptr);
}

double parseDouble(const std::string& s) {
    return s == "nan" ? std::bit_cast<double>(uint64_t{0x7FF8000000000000ULL}) : std::strtod(s.c_str(), nullptr);
}

void fillRow(Row& row, size_t r) {
    const auto& cells = table().rows[r];
    for (size_t c = 0; c < cells.size(); ++c) {
        const std::string& s = cells[c];
        visitColumnType(row.layout().columnType(c), [&]<typename T>() {
            if constexpr (std::is_same_v<T, std::string>)  row.set(c, s);
            else if constexpr (std::is_same_v<T, bool>)    row.set(c, s == "1");
            else if constexpr (std::is_same_v<T, double>)  row.set(c, parseDouble(s));
            else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) row.set(c, static_cast<T>(std::stoll(s)));
            else if constexpr (std::is_integral_v<T>)      row.set(c, static_cast<T>(std::stoull(s)));
            else                                           row.set(c, static_cast<T>(parseFloat(s)));
        });
    }
}

// ── Canonical form of a cell, the same in every language ─────────────

void append(std::string& out, const void* data, size_t size) { out.append(static_cast<const char*>(data), size); }

/// What the strings of a binding can hold.
struct Strings {
    bool cut  = false;   ///< a C string ends at the first NUL
    bool text = false;   ///< Python and .NET strings hold no bytes that are not UTF-8: a marker instead
};

bool isUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto lead = static_cast<uint8_t>(s[i]);
        const size_t n = lead < 0x80 ? 1 : (lead >> 5) == 6 ? 2 : (lead >> 4) == 14 ? 3 : (lead >> 3) == 30 ? 4 : 0;
        if (n == 0 || i + n > s.size()) return false;
        uint32_t code = n == 1 ? lead : lead & (0x7F >> n);
        for (size_t k = 1; k < n; ++k) {
            const auto next = static_cast<uint8_t>(s[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            code = (code << 6) | (next & 0x3F);
        }
        constexpr uint32_t LOWEST[] = {0, 0, 0x80, 0x800, 0x10000};
        if (code < LOWEST[n] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return false;
        i += n;
    }
    return true;
}

/// Little-endian bytes of the value; a small float as the float it stands for; a string with its
/// length; every NaN as the positive quiet one.
template<typename RowType>
void appendCell(std::string& out, const RowType& row, size_t c, Strings strings = {}) {
    visitColumnType(row.layout().columnType(c), [&]<typename T>() {
        if constexpr (std::is_same_v<T, std::string>) {
            std::string s = row.template get<std::string>(c);
            if (strings.cut) s.resize(std::strlen(s.c_str()));
            const bool marker = strings.text && !isUtf8(s);
            const auto length = marker ? UINT32_MAX : static_cast<uint32_t>(s.size());
            append(out, &length, sizeof(length));
            if (!marker) out += s;
        } else if constexpr (std::is_same_v<T, bool>) {
            out.push_back(row.template get<bool>(c) ? 1 : 0);
        } else if constexpr (std::is_integral_v<T>) {
            const T v = row.template get<T>(c);
            append(out, &v, sizeof(v));
        } else if constexpr (std::is_same_v<T, double>) {
            double v = row.template get<double>(c);
            if (v != v) v = parseDouble("nan");
            append(out, &v, sizeof(v));
        } else {
            float v = static_cast<float>(row.template get<T>(c));
            if (v != v) v = parseFloat("nan");
            append(out, &v, sizeof(v));
        }
    });
}

template<typename RowType>
std::string canonical(const RowType& row) {
    std::string out;
    for (size_t c = 0; c < row.layout().columnCount(); ++c) appendCell(out, row, c);
    return out;
}

/// The expected rows. `widened`: the small floats are FLOAT columns, which the canonical form does not show.
const std::vector<std::string>& expectedRows() {
    static const std::vector<std::string> rows = [] {
        std::vector<std::string> result;
        Row row(table().layout);
        for (size_t r = 0; r < table().rows.size(); ++r) {
            fillRow(row, r);
            result.push_back(canonical(row));
        }
        return result;
    }();
    return rows;
}

// ── Metadata ─────────────────────────────────────────────────────────

Metadata headerPairs() {
    Metadata m;
    m.set("test.null", std::monostate{});
    m.set("test.bool", true);
    m.set("test.int", std::numeric_limits<int64_t>::min());
    m.set("test.uint", std::numeric_limits<uint64_t>::max());
    m.set("test.double", 0.1);
    m.set("test.string", std::string("Gr\xC3\xBC\xC3\x9F""e\0\xE2\x82\xAC", 11));
    m.set("test.json", Json{"{\"a\":[1,2.5,true,null],\"\xC3\xBC\":\"x\"}"});
    m.set("test.bytes", std::vector<std::byte>{std::byte{0}, std::byte{1}, std::byte{255}, std::byte{0}});
    m.setColumn(0, "index", true);
    m.setColumn(9, "unit", std::string("m/s"));
    m.setColumn(9, "description", std::string("speed"));
    return m;
}

Metadata footerPairs() {
    Metadata m;
    m.set("test.rows", int64_t{20});
    m.set("test.note", std::string("done"));
    m.setColumn(9, "nulls_filled", uint64_t{3});
    return m;
}

void expectMetadata(const Metadata& actual, const Metadata& expected) {
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(actual[i].first, expected[i].first);
        EXPECT_TRUE(actual[i].second == expected[i].second) << expected[i].first;
    }
}

// ── Files ────────────────────────────────────────────────────────────

std::string bytesOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    EXPECT_TRUE(in) << file;
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// Equal, but for what a patch release changes: the patch byte of the version at offset 14 and the header checksum.
::testing::AssertionResult sameFile(const fs::path& actual, const fs::path& expected) {
    const std::string a = bytesOf(actual), b = bytesOf(expected);
    if (a.size() != b.size())
        return ::testing::AssertionFailure() << actual << ": " << a.size() << " bytes, " << expected << ": " << b.size();
    std::vector<size_t> differ;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) differ.push_back(i);
    }
    if (differ.empty() || (differ.size() <= 5 && differ.front() == 14 &&
                           (differ.size() == 1 || differ.back() - differ[1] < 4)))
        return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << actual << " differs from " << expected << " in " << differ.size()
                                         << " bytes, first at " << differ.front();
}

std::string fixtureName(const char* rowCodec, const FileCodecCase& fc, bool plain) {
    return std::string(rowCodec) + "_" + fc.name + (plain ? "_plain" : "") + ".bcsv";
}

void writeFile(const fs::path& file, RowCodecId id, const FileCodecCase& fc, bool plain) {
    visitWriter(table().layout, id, [&](auto& writer) {
        const bool stream = fc.name[0] == 's';
        writer.setCreationTime(CREATION_TIME);
        if (!plain) {
            writer.setMetadata(headerPairs());
            if (!stream) writer.setFooterMetadata(footerPairs());
        }
        ASSERT_TRUE(writer.open(file, true, fc.level, BLOCK_KB, fc.flags)) << writer.getErrorMsg();
        for (size_t r = 0; r < table().rows.size(); ++r) {
            if (r == FLUSH_AFTER) writer.flush();
            fillRow(writer.row(), r);
            writer.writeRow();
        }
        writer.close();
    });
}

void expectFile(const fs::path& file, bool stream, bool plain) {
    SCOPED_TRACE(file.filename().string());
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(reader.fileHeader().getCreationTime(), CREATION_TIME);
    EXPECT_EQ(reader.hasFooter(), !stream);
    expectMetadata(reader.headerMetadata(), plain ? Metadata{} : headerPairs());
    expectMetadata(reader.footerMetadata(), plain || stream ? Metadata{} : footerPairs());
    ASSERT_EQ(reader.layout().columnCount(), table().layout.columnCount());
    for (size_t c = 0; c < table().layout.columnCount(); ++c) {
        EXPECT_EQ(reader.layout().columnName(c), table().layout.columnName(c));
        const bool widened = reader.fileHeader().versionMinor() == 5 && c >= 12 && c <= 14;
        EXPECT_EQ(reader.layout().columnType(c), widened ? ColumnType::FLOAT : table().layout.columnType(c));
    }
    size_t rows = 0;
    for (; reader.readNext(); ++rows) {
        ASSERT_LT(rows, expectedRows().size());
        EXPECT_EQ(canonical(reader.row()), expectedRows()[rows]) << "row " << rows;
    }
    EXPECT_EQ(rows, expectedRows().size()) << reader.getErrorMsg();

    if (stream) return;
    ReaderDirectAccess<Layout> direct;
    ASSERT_TRUE(direct.open(file)) << direct.getErrorMsg();
    ASSERT_EQ(direct.rowCount(), expectedRows().size());
    for (size_t r = direct.rowCount(); r-- > 0;) {
        ASSERT_TRUE(direct.read(r)) << direct.getErrorMsg();
        EXPECT_EQ(canonical(direct.row()), expectedRows()[r]) << "row " << r;
    }
}

TEST(CrossLanguage, WritersMakeTheFixtures) {
    bcsv_test::ScopedTempDir tmp("matrix");
    if (generating()) fs::create_directories(FILES_DIR);
    for (const char* rc : ROW_CODECS) {
        for (const auto& fc : fileCodecs()) {
            for (const bool plain : {false, true}) {
                if (plain && !fc.plain) continue;
                const std::string name = fixtureName(rc, fc, plain);
                const fs::path file = tmp.path() / name;
                writeFile(file, rowCodecId(rc), fc, plain);
                if (generating()) {
                    fs::copy_file(file, FILES_DIR / name, fs::copy_options::overwrite_existing);
                } else if (fc.same_bytes) {
                    EXPECT_TRUE(sameFile(file, FILES_DIR / name));
                }
                expectFile(file, fc.name[0] == 's', plain);
            }
        }
    }
}

TEST(CrossLanguage, ReadersReadTheFixtures) {
    std::set<std::string> expected;
    for (const char* rc : ROW_CODECS) {
        for (const auto& fc : fileCodecs()) {
            for (const bool plain : {false, true}) {
                if (plain && !fc.plain) continue;
                expected.insert(fixtureName(rc, fc, plain));
                expectFile(FILES_DIR / fixtureName(rc, fc, plain), fc.name[0] == 's', plain);
                expectFile(FROZEN_DIR / fixtureName(rc, fc, plain), fc.name[0] == 's', plain);
            }
        }
    }
    for (const char* rc : ROW_CODECS) expectFile(FROZEN_DIR / (std::string(rc) + "_v15.bcsv"), false, true);
#ifdef BCSV_HAS_ZSTD
    for (const char* rc : ROW_CODECS) expected.insert(std::string(rc) + "_v15.bcsv");
    std::set<std::string> found;
    for (const auto& entry : fs::directory_iterator(FILES_DIR)) found.insert(entry.path().filename().string());
    if (!generating()) {   // DowngradeTo15 writes the last of them
        EXPECT_EQ(found, expected);
    }
#endif
}

TEST(CrossLanguage, DowngradeTo15) {
    bcsv_test::ScopedTempDir tmp("matrix15");
    for (const char* rc : ROW_CODECS) {
        const std::string name = std::string(rc) + "_v15.bcsv";
        ConvertOptions options;
        options.target = FormatTarget::V1_5;
        options.drop_metadata = true;
        options.widen_small_floats = true;
        convertFile(FILES_DIR / (std::string(rc) + "_packet.bcsv"), tmp.path() / name, options);
        if (generating()) {
            fs::copy_file(tmp.path() / name, FILES_DIR / name, fs::copy_options::overwrite_existing);
        } else {
            EXPECT_TRUE(sameFile(tmp.path() / name, FILES_DIR / name));
        }
        expectFile(FILES_DIR / name, false, true);
    }
}

// ── The golden files of released versions ────────────────────────────

/// CRC-32 (IEEE, as zlib.crc32); start with 0.
uint32_t crc32(uint32_t crc, const std::string& bytes) {
    crc = ~crc;
    for (const char c : bytes) {
        crc ^= static_cast<uint8_t>(c);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

/// "<rows>\t<digest of C++>\t<C>\t<Python>\t<C# and Unity>" or "refused"
std::string digestOf(const fs::path& file) {
    Reader<Layout> reader;
    if (!reader.open(file)) return "refused";
    constexpr Strings KINDS[] = {{false, false}, {true, false}, {false, true}, {true, true}};
    uint64_t rows = 0;
    uint32_t digests[4] = {};
    while (reader.readNext()) {
        for (size_t k = 0; k < 4; ++k) {
            std::string cells;
            for (size_t c = 0; c < reader.layout().columnCount(); ++c) appendCell(cells, reader.row(), c, KINDS[k]);
            digests[k] = crc32(digests[k], cells);
        }
        ++rows;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "%llu\t%08x\t%08x\t%08x\t%08x", static_cast<unsigned long long>(rows),
                  digests[0], digests[1], digests[2], digests[3]);
    return text;
}

/// golden.tsv is what the other languages compare their reading of the golden files with.
TEST(CrossLanguage, GoldenDigests) {
    std::map<std::string, std::string> actual;
    for (const auto& dir : fs::directory_iterator(GOLDEN_DIR)) {
        if (!dir.is_directory()) continue;
        for (const auto& entry : fs::directory_iterator(dir)) {
            const std::string name = dir.path().filename().string() + "/" + entry.path().filename().string();
            actual[name] = digestOf(entry.path());
            const bool too_old = name.starts_with("1.0") || name.starts_with("1.1");
            EXPECT_EQ(actual[name] == "refused", too_old) << name;
        }
    }
    if (generating()) {
        std::ofstream out(MATRIX_DIR / "golden.tsv", std::ios::binary);
        for (const auto& [name, digest] : actual) out << name << '\t' << digest << '\n';
    }
    std::map<std::string, std::string> committed;
    for (const std::string& line : lines(MATRIX_DIR / "golden.tsv")) {
        const size_t tab = line.find('\t');
        committed[line.substr(0, tab)] = line.substr(tab + 1);
    }
    EXPECT_EQ(actual, committed);
}

} // namespace
