/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file file_convert_test.cpp  convertFile(): copies, other codecs, files for bcsv 1.5, refusals and failures. */

#include "compat/row_text.hpp"
#include "support/allocations.hpp"
#include "support/corruption.hpp"
#include "support/metadata_helpers.hpp"
#include "support/old_reader.hpp"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <filesystem>
#include <string>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;
using bcsv_test::errorOf;
using bcsv_test::textOf;

constexpr size_t   FLAGS_OFFSET = 16;
constexpr uint64_t CREATED      = 1'700'000'000;

constexpr RowCodecId  ROW_CODECS[]  = {RowCodecId::FLAT001, RowCodecId::ZOH001, RowCodecId::DELTA002, RowCodecId::DELTA003};
constexpr FileCodecId FILE_CODECS[] = {FileCodecId::STREAM_001, FileCodecId::STREAM_LZ4_001, FileCodecId::PACKET_001,
                                       FileCodecId::PACKET_LZ4_001, FileCodecId::PACKET_LZ4_BATCH_001, FileCodecId::PACKET_ZSTD_BATCH_001};

/// The rows that the sequential reader delivers, one text each.
std::vector<std::string> rowsOf(const fs::path& file) {
    std::vector<std::string> rows;
    Reader<Layout> reader;
    EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
    try {
        while (reader.readNext()) rows.push_back(bcsv_test::rowText(reader.row()));
    } catch (const std::exception&) {
        // damaged from here on
    }
    return rows;
}

std::string joinedRows(const std::vector<std::string>& rows) {
    std::string text;
    for (const std::string& row : rows) text += row;
    return text;
}

/// Everything about a file but its rows.
struct Facts {
    FileHeader header;
    Layout     layout;
    bool       footer = false;
    uint64_t   rows = 0;
    size_t     packets = 0;
    Metadata   header_metadata, footer_metadata;

    explicit Facts(const fs::path& file) {
        Reader<Layout> reader;
        EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
        header = reader.fileHeader();
        layout = reader.layout();
        footer = reader.hasFooter();
        header_metadata = reader.headerMetadata();
        footer_metadata = reader.footerMetadata();
        ReaderDirectAccess<Layout> direct;
        if (direct.open(file)) {
            rows = direct.rowCount();
            packets = direct.fileFooter().packetIndex().size();
        }
    }
    RowCodecId  rowCodec() const { return resolveRowCodecId(header.getFlags()); }
    FileCodecId fileCodec() const { return resolveFileCodecId(header.getCompressionLevel(), header.getFlags()); }
};

/// The bytes that docs/FORMAT.md, appendix B prescribes.
void expect1_5(const fs::path& file) {
    const Bytes bytes = readFile(file);
    EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 4), "BCSV");
    EXPECT_EQ(loadLE(bytes, 12, 3), 0x000501u);
    EXPECT_EQ(loadLE(bytes, FLAGS_OFFSET, 2) & ~uint64_t{0x1F}, 0u);
}

/// Released programs read the same values.
void expectOldReadersAgree(const fs::path& file, const std::vector<std::string>& rows) {
    if (!bcsv_test::hasOldReader()) return;   // OldReadersReadTheDowngrade says so
    const std::string expected = joinedRows(rows);
    const bool stream = detail::hasFlag(Facts(file).header.getFlags(), FileFlags::STREAM_MODE);
    for (const char* version : {"1.5.0", "1.5.26", "1.5.27"}) {
        const auto old = bcsv_test::readWithOldReader(version, file);
        EXPECT_TRUE(old.opened) << version << ": " << old.open_message;
        EXPECT_EQ(old.rows, rows.size()) << version << ": " << old.read_message;
        EXPECT_TRUE(old.values == expected) << version;
        EXPECT_EQ(old.direct_opened, !stream) << version << ": " << old.direct_message;
    }
}

Layout allTypes() {
    Layout layout;
    for (int i = 0; i < 24; ++i) {
        const auto type = static_cast<ColumnType>(i % 12);
        layout.addColumn({std::string(toString(type)) + "_" + std::to_string(i), type});
    }
    return layout;
}

void fillRow(Row& row, int r) {
    for (size_t c = 0; c < row.layout().columnCount(); ++c) {
        const int value = c % 3 == 0 ? 7 : c % 3 == 1 ? r / 10 : r * 31 - 500;
        visitColumnType(row.layout().columnType(c), [&]<typename T>() {
            if constexpr (std::is_same_v<T, std::string>) row.set(c, "text " + std::to_string(value));
            else if constexpr (std::is_same_v<T, bool>)   row.set(c, value % 2 != 0);
            else if constexpr (std::is_floating_point_v<T>)
                row.set(c, r % 17 == 3 ? std::numeric_limits<T>::quiet_NaN() : r % 17 == 5 ? T{-0.0} : static_cast<T>(value) / T{3});
            else row.set(c, static_cast<T>(value));
        });
    }
}

struct Sample {
    RowCodecId  row_codec  = RowCodecId::DELTA002;
    FileCodecId file_codec = FileCodecId::PACKET_LZ4_BATCH_001;
    int         rows       = 200;
    bool        metadata   = false;
    FileFlags   more_flags = FileFlags::NONE;
    uint64_t    created    = CREATED;
};

void write(const fs::path& file, const Sample& s, const Layout& layout = allTypes()) {
    visitWriter(layout, s.row_codec, [&](auto& writer) {
        writer.setCreationTime(s.created);
        if (s.metadata) {
            writer.setMetadata(bcsv_test::exampleMetadata());
            Metadata footer;
            footer.set("rows_ok", uint64_t{5});
            if (!isStream(s.file_codec)) writer.setFooterMetadata(footer);
        }
        ASSERT_TRUE(writer.open(file, true, isCompressed(s.file_codec) ? 3 : 0, 64, fileCodecFlags(s.file_codec) | s.more_flags))
            << writer.getErrorMsg();
        for (int r = 0; r < s.rows; ++r) {
            fillRow(writer.row(), r);
            writer.writeRow();
            if (r % 64 == 63) writer.flush();
        }
        writer.close();
    });
}

class FileConvert : public ::testing::Test {
protected:
    const bcsv_test::ScopedTempDir dir_{"file_convert"};
    const fs::path in_ = dir_.path() / "in.bcsv", out_ = dir_.path() / "out.bcsv", back_ = dir_.path() / "back.bcsv";

    size_t filesInDirectory() const {
        return static_cast<size_t>(std::distance(fs::directory_iterator(dir_.path()), fs::directory_iterator()));
    }
    /// The conversion fails with a text that has `expected` in it, and leaves nothing behind.
    void expectRefused(const ConvertOptions& options, const std::string& expected) {
        const size_t files = filesInDirectory();
        const std::string error = errorOf([&] { convertFile(in_, out_, options); });
        EXPECT_NE(error, "");
        EXPECT_NE(error.find(expected), std::string::npos) << error;
        EXPECT_FALSE(fs::exists(out_));
        EXPECT_EQ(filesInDirectory(), files);
    }
};

bool reports(const ConvertReport& report, const std::string& change) {
    return std::find(report.changes.begin(), report.changes.end(), change) != report.changes.end();
}

// ── Files of all releases ───────────────────────────────────────────────────

std::vector<std::string> goldenFiles(bool readable) {
    std::vector<std::string> files;
    const fs::path root = BCSV_GOLDEN_DATA_DIR;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const std::string name = fs::relative(entry.path(), root).generic_string();
        const bool refused = name.rfind("1.0", 0) == 0 || name.rfind("1.1", 0) == 0;
        if (entry.path().extension() == ".bcsv" && readable != refused) files.push_back(name);
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string goldenName(const ::testing::TestParamInfo<std::string>& info) {
    std::string name = "v" + info.param.substr(0, info.param.size() - 5);
    for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    return name;
}

class ConvertGolden : public FileConvert, public ::testing::WithParamInterface<std::string> {
protected:
    fs::path file() const { return fs::path(BCSV_GOLDEN_DATA_DIR) / GetParam(); }
};
class ConvertGoldenRefused : public ConvertGolden {};

TEST_P(ConvertGolden, To1_6AndTo1_5AndBack) {
    const Facts before(file());
    std::vector<std::string> rows = rowsOf(file());
    ConvertOptions options;
    const bool stream = isStream(before.fileCodec());
    if (!stream && !before.footer) {   // crashed
        fs::copy_file(file(), in_);
        expectRefused(options, "salvage");
        options.salvage = true;
        if (GetParam().rfind("1.2.0/", 0) == 0) {   // flush() does not end a packet there, so none is complete
            expectRefused(options, "bcsvRepair can keep rows");
            return;
        }
    }

    ConvertReport report = convertFile(file(), out_, options);
    EXPECT_TRUE(report.packets_copied);
    EXPECT_EQ(report.rows_known, !stream);
    if (!stream) {
        ASSERT_LE(report.rows, rows.size());
        EXPECT_GE(report.rows, before.footer ? rows.size() : 1);
        rows.resize(report.rows);
    }
    EXPECT_EQ(rowsOf(out_), rows);
    const Facts after(out_);
    EXPECT_EQ(after.header.versionMinor(), 6);
    EXPECT_EQ(static_cast<int>(after.header.getFlags() & ~FileFlags::SCHEMA_SECTION), static_cast<int>(before.header.getFlags()));
    EXPECT_EQ(after.header.getCompressionLevel(), before.header.getCompressionLevel());
    EXPECT_EQ(after.header.getPacketSize(), before.header.getPacketSize());
    EXPECT_EQ(after.header.getCreationTime(), before.header.getCreationTime());
    EXPECT_TRUE(after.layout == before.layout);
    EXPECT_EQ(after.footer, !stream);
    EXPECT_TRUE(reports(report, "file version: " + before.header.versionString() + " -> " + after.header.versionString()));

    // Again, from the input and from the result: the same bytes.
    convertFile(file(), back_, options);
    EXPECT_TRUE(readFile(back_) == readFile(out_));
    options.overwrite = true;
    report = convertFile(out_, back_, options);
    EXPECT_TRUE(readFile(back_) == readFile(out_));
    EXPECT_TRUE(report.changes.empty()) << report.changes.front();

    const fs::path old = dir_.path() / "old.bcsv";
    ConvertOptions to1_5;
    to1_5.target = FormatTarget::V1_5;
    EXPECT_TRUE(convertFile(out_, old, to1_5).packets_copied);
    expect1_5(old);
    EXPECT_EQ(rowsOf(old), rows);
    expectOldReadersAgree(old, rows);
    convertFile(old, back_, options);
    EXPECT_TRUE(readFile(back_) == readFile(out_));
}

TEST_P(ConvertGoldenRefused, FilesOf1_0And1_1) {
    fs::copy_file(file(), in_);
    expectRefused({}, "written by bcsv 1.0 or 1.1");
}

INSTANTIATE_TEST_SUITE_P(Release, ConvertGolden, ::testing::ValuesIn(goldenFiles(true)), goldenName);
INSTANTIATE_TEST_SUITE_P(Release, ConvertGoldenRefused, ::testing::ValuesIn(goldenFiles(false)), goldenName);

// ── Codecs ──────────────────────────────────────────────────────────────────

TEST_F(FileConvert, NoOptionsGiveTheSameBytes) {
    for (const RowCodecId row : ROW_CODECS) {
        for (const FileCodecId file : FILE_CODECS) {
            for (const FileFlags more : {FileFlags::NONE, FileFlags::NO_FILE_INDEX}) {
                SCOPED_TRACE(std::string(toString(row)) + " " + std::string(toString(file)));
                write(in_, {.row_codec = row, .file_codec = file, .metadata = true, .more_flags = more});
                const ConvertReport report = convertFile(in_, out_, {.overwrite = true});
                EXPECT_TRUE(readFile(out_) == readFile(in_));
                EXPECT_TRUE(report.packets_copied);
                EXPECT_TRUE(report.changes.empty());
            }
        }
    }
}

TEST_F(FileConvert, ToEveryCodec) {
    for (const Sample& from : {Sample{.metadata = true}, Sample{.row_codec = RowCodecId::DELTA003, .file_codec = FileCodecId::PACKET_ZSTD_BATCH_001},
                               Sample{.row_codec = RowCodecId::ZOH001, .file_codec = FileCodecId::STREAM_001, .metadata = true}}) {
        write(in_, from);
        const Facts before(in_);
        const auto rows = rowsOf(in_);
        for (const RowCodecId row : ROW_CODECS) {
            for (const FileCodecId file : FILE_CODECS) {
                SCOPED_TRACE(std::string(toString(row)) + " " + std::string(toString(file)));
                ConvertOptions options{.row_codec = std::string(toString(row)), .file_codec = std::string(toString(file)), .overwrite = true};
                if (isStream(file)) options.footer_metadata = Metadata();
                const ConvertReport report = convertFile(in_, out_, options);
                const Facts after(out_);
                EXPECT_EQ(after.rowCodec(), row);
                EXPECT_EQ(after.fileCodec(), file);
                EXPECT_EQ(report.packets_copied, row == from.row_codec && file == from.file_codec);
                const bool zstd = file == FileCodecId::PACKET_ZSTD_BATCH_001, wasZstd = from.file_codec == FileCodecId::PACKET_ZSTD_BATCH_001;
                EXPECT_EQ(int{after.header.getCompressionLevel()},
                          !isCompressed(file) ? 0 : isCompressed(from.file_codec) && zstd == wasZstd ? 3 : 6);
                EXPECT_EQ(after.header.getCreationTime(), CREATED);
                EXPECT_EQ(after.header.getPacketSize(), before.header.getPacketSize());
                EXPECT_EQ(textOf(after.header_metadata), textOf(before.header_metadata));
                if (!isStream(file)) {
                    EXPECT_EQ(textOf(after.footer_metadata), textOf(before.footer_metadata));
                }
                EXPECT_TRUE(after.layout == before.layout);
                EXPECT_EQ(rowsOf(out_), rows);
                EXPECT_EQ(report.rows_known, !report.packets_copied || !isStream(file));
                if (row != from.row_codec) {
                    EXPECT_TRUE(reports(report, "row codec: " + std::string(toString(from.row_codec)) + " -> " + std::string(toString(row))));
                }
            }
        }
    }
}

TEST_F(FileConvert, LevelAndPacketSize) {
    write(in_, {.more_flags = FileFlags::NO_FILE_INDEX});
    const ConvertReport report = convertFile(in_, out_, {.compression_level = 9, .block_size_kb = 128});
    const Facts after(out_);
    EXPECT_EQ(after.header.getCompressionLevel(), 9);
    EXPECT_EQ(after.header.getPacketSize(), 128u * 1024);
    EXPECT_TRUE(after.header.hasFlag(FileFlags::NO_FILE_INDEX));
    EXPECT_EQ(after.packets, 0u);
    EXPECT_FALSE(report.packets_copied);
    EXPECT_EQ(report.changes, (std::vector<std::string>{"compression level: 3 -> 9", "packet size: 65536 -> 131072"}));
    EXPECT_EQ(rowsOf(out_), rowsOf(in_));

    // The values of the input are no change.
    EXPECT_TRUE(convertFile(in_, back_, {.row_codec = "delta", .file_codec = "packet_lz4_batch", .compression_level = 3, .block_size_kb = 64}).packets_copied);
    EXPECT_TRUE(readFile(back_) == readFile(in_));
}

TEST_F(FileConvert, NoColumnsOrNoRows) {
    for (const FileCodecId file : FILE_CODECS) {
        SCOPED_TRACE(toString(file));
        write(in_, {.file_codec = file, .rows = 0});
        EXPECT_EQ(convertFile(in_, out_, {.row_codec = "flat", .overwrite = true}).rows, 0u);
        EXPECT_TRUE(rowsOf(out_).empty());
        write(in_, {.file_codec = file, .rows = 10}, Layout());
        EXPECT_EQ(convertFile(in_, out_, {.row_codec = "flat", .overwrite = true}).rows, 10u);
        EXPECT_EQ(rowsOf(out_).size(), 10u);
    }
}

// ── Metadata ────────────────────────────────────────────────────────────────

TEST_F(FileConvert, ReplacesMetadata) {
    write(in_, {.metadata = true});
    Metadata header, footer;
    header.set("new", "header");
    footer.set("new", "footer");
    expectRefused({.header_metadata = header, .footer_metadata = footer}, "'new' can be in the header or in the footer");
    Metadata noColumn;
    noColumn.setColumn(24, "unit", "m");
    expectRefused({.header_metadata = noColumn}, "column that the layout does not have");

    const ConvertReport report = convertFile(in_, out_, {.header_metadata = header});
    EXPECT_TRUE(report.packets_copied);
    EXPECT_TRUE(reports(report, "header metadata: replaced"));
    EXPECT_EQ(textOf(Facts(out_).header_metadata), textOf(header));
    EXPECT_EQ(textOf(Facts(out_).footer_metadata), textOf(Facts(in_).footer_metadata));
    convertFile(in_, back_, {.header_metadata = Metadata(), .footer_metadata = footer});
    EXPECT_TRUE(Facts(back_).header_metadata.empty());
    EXPECT_EQ(textOf(Facts(back_).footer_metadata), textOf(footer));
    EXPECT_EQ(rowsOf(back_), rowsOf(in_));
    ReaderDirectAccess<Layout> direct;   // the packets are where the index says
    ASSERT_TRUE(direct.open(back_));
    EXPECT_TRUE(direct.read(199) && direct.read(70)) << direct.getErrorMsg();

    fs::remove(out_);
    expectRefused({.file_codec = "stream"}, "A stream file has no footer");
}

// ── 1.5 ─────────────────────────────────────────────────────────────────────

TEST_F(FileConvert, To1_5FromEveryCodec) {
    for (const RowCodecId row : ROW_CODECS) {
        for (const FileCodecId file : FILE_CODECS) {
            SCOPED_TRACE(std::string(toString(row)) + " " + std::string(toString(file)));
            write(in_, {.row_codec = row, .file_codec = file, .metadata = true});
            const auto rows = rowsOf(in_);
            fs::remove(out_);
            expectRefused({.target = FormatTarget::V1_5}, isStream(file) ? "bcsv.col.0.unit, bcsv.col.2.unit, ok, run"
                                                                         : "bcsv.col.0.unit, bcsv.col.2.unit, ok, run, rows_ok");
            const ConvertReport report = convertFile(in_, out_, {.target = FormatTarget::V1_5, .drop_metadata = true});
            expect1_5(out_);
            const bool sparse = row == RowCodecId::DELTA003, zstd = file == FileCodecId::PACKET_ZSTD_BATCH_001;
            const Facts after(out_);
            EXPECT_EQ(after.rowCodec(), sparse ? RowCodecId::DELTA002 : row);
            EXPECT_EQ(after.fileCodec(), zstd ? FileCodecId::PACKET_LZ4_BATCH_001 : file);
            EXPECT_EQ(int{after.header.getCompressionLevel()}, zstd ? 6 : isCompressed(file) ? 3 : 0);
            EXPECT_EQ(after.header.getCreationTime(), CREATED);
            EXPECT_EQ(report.packets_copied, !sparse && !zstd);
            EXPECT_EQ(reports(report, "row codec: delta_sparse -> delta"), sparse);
            EXPECT_EQ(reports(report, "file codec: packet_zstd_batch -> packet_lz4_batch"), zstd);
            for (const char* key : {"bcsv.col.0.unit", "bcsv.col.2.unit", "ok", "run"}) {
                EXPECT_TRUE(reports(report, "metadata left out: " + std::string(key)));
            }
            EXPECT_EQ(rowsOf(out_), rows);
            expectOldReadersAgree(out_, rows);
        }
    }
}

TEST_F(FileConvert, OldReadersReadTheDowngrade) {
    SKIP_WITHOUT_OLD_READER();   // expectOldReadersAgree() does nothing then
}

TEST_F(FileConvert, To1_5WithOtherCodecs) {
    write(in_, {.row_codec = RowCodecId::DELTA003, .file_codec = FileCodecId::PACKET_ZSTD_BATCH_001});
    const ConvertReport report = convertFile(in_, out_, {.target = FormatTarget::V1_5, .row_codec = "zoh", .file_codec = "packet_lz4"});
    expect1_5(out_);
    EXPECT_EQ(loadLE(readFile(out_), FLAGS_OFFSET, 2), 0x0001u);
    EXPECT_TRUE(reports(report, "row codec: delta_sparse -> zoh"));
    expectOldReadersAgree(out_, rowsOf(in_));
    fs::remove(out_);
    expectRefused({.target = FormatTarget::V1_5, .row_codec = "delta_sparse"}, "--row-codec");
    expectRefused({.target = FormatTarget::V1_5, .file_codec = "packet_zstd_batch"}, "--file-codec");
}

/// Every bit pattern of each type, next to other columns.
TEST_F(FileConvert, SmallFloats) {
    const auto check = [&]<typename T>(ColumnType type, int patterns) {
        SCOPED_TRACE(toString(type));
        const std::string name(toString(type));
        const Layout layout({{"x", type}, {"text", ColumnType::STRING}, {"y", type}, {"n", ColumnType::INT32}});
        const auto bitsOf = [&](int r, size_t c) { return static_cast<decltype(T().bits())>(c == 0 ? r : r * 7 + 1); };
        WriterDeltaSparse<Layout> writer(layout);
        ASSERT_TRUE(writer.open(in_, true, 6, 64)) << writer.getErrorMsg();
        for (int r = 0; r < patterns; ++r) {
            for (const size_t c : {0, 2}) writer.row().set(c, T::fromBits(bitsOf(r, c)));
            writer.row().set(1, "text " + std::to_string(r / 10));
            writer.row().set(3, r);
            writer.writeRow();
        }
        writer.close();
        const auto rows = rowsOf(in_);

        // In 1.6 the type stays, copied and recoded.
        for (const char* codec : {"", "zoh", "flat"}) {
            const ConvertReport report = convertFile(in_, out_, {.row_codec = codec, .overwrite = true});
            EXPECT_TRUE(Facts(out_).layout == layout);
            EXPECT_EQ(rowsOf(out_), rows);
            EXPECT_EQ(report.packets_copied, *codec == 0);
        }
        fs::remove(out_);

        expectRefused({.target = FormatTarget::V1_5}, "--widen-floats) to store them as float: x (" + name + "), y (" + name + ")");
        const ConvertReport report = convertFile(in_, out_, {.target = FormatTarget::V1_5, .widen_small_floats = true});
        expect1_5(out_);
        EXPECT_FALSE(report.packets_copied);
        EXPECT_TRUE(reports(report, "column stored as float: x (" + name + ")"));
        EXPECT_TRUE(reports(report, "column stored as float: y (" + name + ")"));
        EXPECT_TRUE(Facts(out_).layout == Layout({{"x", ColumnType::FLOAT}, {"text", ColumnType::STRING}, {"y", ColumnType::FLOAT}, {"n", ColumnType::INT32}}));
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(out_)) << reader.getErrorMsg();
        int r = 0;
        for (; reader.readNext(); ++r) {
            for (const size_t c : {0, 2}) {
                const T source = T::fromBits(bitsOf(r, c));
                const float value = reader.row().get<float>(c);
                ASSERT_EQ(std::bit_cast<uint32_t>(value), std::bit_cast<uint32_t>(static_cast<float>(source))) << r;
                ASSERT_EQ(T(value).bits(), source.bits()) << r;   // nothing is lost
            }
            ASSERT_EQ(reader.row().get<std::string>(1), "text " + std::to_string(r / 10));
            ASSERT_EQ(reader.row().get<int32_t>(3), r);
        }
        EXPECT_EQ(r, patterns);
        reader.close();
        expectOldReadersAgree(out_, rowsOf(out_));
        fs::remove(out_);
    };
    check.operator()<float16>(ColumnType::FLOAT16, 65536);
    check.operator()<float8_e4m3>(ColumnType::FLOAT8_E4M3, 256);
    check.operator()<float8_e5m2>(ColumnType::FLOAT8_E5M2, 256);
}

TEST_F(FileConvert, WidensNextToAColumnWithoutData) {
    Writer<Layout> writer(Layout({{"nothing", ColumnType::VOID}, {"x", ColumnType::FLOAT16}}));
    ASSERT_TRUE(writer.open(in_, true)) << writer.getErrorMsg();
    writer.row().set(1, float16(1.5f));
    writer.writeRow();
    writer.close();
    EXPECT_EQ(convertFile(in_, out_, {.target = FormatTarget::V1_5, .widen_small_floats = true}).rows, 1u);
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(out_) && reader.readNext()) << reader.getErrorMsg();
    EXPECT_EQ(reader.layout().columnType(0), ColumnType::VOID);
    EXPECT_EQ(reader.row().get<float>(1), 1.5f);
}

/// Repeated strings are references in delta_sparse, which 1.5 does not have.
TEST_F(FileConvert, StringDictionary) {
    const Layout layout({{"few", ColumnType::STRING}, {"n", ColumnType::INT32}, {"many", ColumnType::STRING}});
    const auto text = [](int i, size_t length) { return "<" + std::to_string(i) + ">" + std::string(length, 'x'); };
    for (const FileCodecId file : FILE_CODECS) {
        SCOPED_TRACE(toString(file));
        WriterDeltaSparse<Layout> writer(layout);
        ASSERT_TRUE(writer.open(in_, true, isCompressed(file) ? 6 : 0, 8192, fileCodecFlags(file))) << writer.getErrorMsg();
        for (int r = 0; r < 2000; ++r) {
            writer.row().set(0, r % 11 == 0 ? std::string() : text(r * 7 % 40, 50));
            writer.row().set(1, r);
            writer.row().set(2, text(1000 + r % 300, 500));   // 150 KB: more than the dictionary of a column takes
            writer.writeRow();
            if (r == 1000) writer.flush();
        }
        writer.close();
        const auto rows = rowsOf(in_);
        ASSERT_EQ(rows.size(), 2000u);
        if (!isCompressed(file)) {
            const Bytes bytes = readFile(in_);
            const std::string content(bytes.begin(), bytes.end());
            const auto count = [&](const std::string& needle) {
                size_t n = 0;
                for (size_t at = content.find(needle); at != std::string::npos; at = content.find(needle, at + 1)) ++n;
                return n;
            };
            const size_t packets = isStream(file) ? 1 : 2;
            EXPECT_EQ(count(text(7, 50)), packets) << "the dictionary was not used";
            EXPECT_GT(count(text(1299, 500)), packets) << "the dictionary was not full";
        }

        const ConvertReport report = convertFile(in_, out_, {.target = FormatTarget::V1_5, .overwrite = true});
        expect1_5(out_);
        EXPECT_TRUE(reports(report, "row codec: delta_sparse -> delta"));
        EXPECT_EQ(rowsOf(out_), rows);
        expectOldReadersAgree(out_, rows);
        convertFile(out_, back_, {.row_codec = "delta_sparse", .overwrite = true});
        EXPECT_EQ(Facts(back_).rowCodec(), RowCodecId::DELTA003);
        EXPECT_EQ(rowsOf(back_), rows);
    }
}

/// Writers up to 1.5.26 stored every bit of the caller. In a file of 1.6 these would select other codecs.
TEST_F(FileConvert, UnknownFlagsOfOldFilesAreNotCopied) {
    const Bytes good = readFile(fs::path(BCSV_GOLDEN_DATA_DIR) / "1.5.26" / "core_delta_batch.bcsv");
    writeFile(in_, good);
    const auto rows = rowsOf(in_);
    writeFile(in_, storeLE(good, FLAGS_OFFSET, 2, loadLE(good, FLAGS_OFFSET, 2) | 0xFFE1));   // also ZERO_ORDER_HOLD, which DELTA_ENCODING overrules
    for (const FormatTarget target : {FormatTarget::V1_6, FormatTarget::V1_5}) {
        convertFile(in_, out_, {.target = target, .overwrite = true});
        EXPECT_EQ(loadLE(readFile(out_), FLAGS_OFFSET, 2) & ~uint64_t{0x20}, 0x0018u);
        EXPECT_EQ(rowsOf(out_), rows);
    }
}

// ── Refusals and failures ───────────────────────────────────────────────────

TEST_F(FileConvert, InvalidOptions) {
    write(in_, {});
    expectRefused({.drop_metadata = true}, "only for the target 1.5");
    expectRefused({.widen_small_floats = true}, "only for the target 1.5");
    expectRefused({.row_codec = "delt"}, "Unknown row codec 'delt' (known: flat, zoh, delta, delta_sparse)");
    expectRefused({.file_codec = "zip"}, "Unknown file codec 'zip'");
    for (const int level : {-1, 0, 10, 256}) expectRefused({.compression_level = level}, "--compression-level");
    expectRefused({.file_codec = "packet", .compression_level = 1}, "--compression-level");
    for (const int kb : {-1, 0, 63, 1024 * 1024 + 1}) expectRefused({.block_size_kb = kb}, "--block-size");
}

TEST_F(FileConvert, OutputPath) {
    write(in_, {});
    const Bytes good = readFile(in_);
    EXPECT_NE(errorOf([&] { convertFile(in_, in_, {.overwrite = true}); }).find("is the input"), std::string::npos);
    EXPECT_NE(errorOf([&] { convertFile(in_, dir_.path() / "none" / "out.bcsv"); }).find("directory"), std::string::npos);
    EXPECT_NE(errorOf([&] { convertFile(in_, dir_.path(), {.overwrite = true}); }).find("exists"), std::string::npos);
    EXPECT_NE(errorOf([&] { convertFile(dir_.path() / "none.bcsv", out_); }), "");
    EXPECT_TRUE(readFile(in_) == good);
    EXPECT_EQ(filesInDirectory(), 1u);

    writeFile(out_, {'o', 'l', 'd'});
    EXPECT_NE(errorOf([&] { convertFile(in_, out_); }).find("--overwrite"), std::string::npos);
    writeFile(in_, truncate(good, good.size() - 1));
    EXPECT_NE(errorOf([&] { convertFile(in_, out_, {.overwrite = true}); }), "");
    EXPECT_EQ(readFile(out_), (Bytes{'o', 'l', 'd'}));
    writeFile(in_, good);
    convertFile(in_, out_, {.overwrite = true});
    EXPECT_TRUE(readFile(out_) == good);
    EXPECT_EQ(filesInDirectory(), 2u);
}

/// Every cut: refused, or with salvage the rows of the complete packets; the same whether copied or recoded.
TEST_F(FileConvert, CutFiles) {
    for (const FileCodecId file : FILE_CODECS) {
        SCOPED_TRACE(toString(file));
        write(in_, {.file_codec = file, .rows = 70, .metadata = true}, Layout({{"a", ColumnType::INT32}, {"b", ColumnType::STRING}, {"c", ColumnType::BOOL}}));
        const Bytes good = readFile(in_);
        const auto rows = rowsOf(in_);
        const size_t headerSize = Facts(in_).header.headerSize();
        std::vector<std::pair<uint64_t, uint64_t>> packetEnds;
        if (!isStream(file)) {
            ReaderDirectAccess<Layout> direct;
            ASSERT_TRUE(direct.open(in_)) << direct.getErrorMsg();
            const FileFooter& footer = direct.fileFooter();
            ASSERT_EQ(footer.packetIndex().size(), 2u);
            packetEnds = {{footer.packetIndex()[1].byte_offset, footer.packetIndex()[1].first_row},
                          {good.size() - footer.encodedSize(), footer.rowCount()}};
        }
        for (size_t length = 0; length < good.size(); length = length < headerSize ? std::min(length + 5, headerSize) : length + 23) {
            SCOPED_TRACE(length);
            writeFile(in_, truncate(good, length));
            fs::remove(out_);
            if (length < headerSize) {
                expectRefused({.salvage = true}, "");
                continue;
            }
            const ConvertOptions recode{.row_codec = "flat", .salvage = true};
            uint64_t complete = 0;   // rows in the packets before the cut
            for (const auto& [end, count] : packetEnds) if (end <= length) complete = count;
            if (!isStream(file) && complete == 0 && length > headerSize) {
                expectRefused(recode, "no complete packet");
                expectRefused({.salvage = true}, "no complete packet");
                continue;
            }
            const auto salvaged = convertFile(in_, out_, recode);
            if (!isStream(file)) {
                EXPECT_EQ(salvaged.rows, complete);
            }
            const auto kept = rowsOf(out_);
            ASSERT_EQ(kept.size(), salvaged.rows);
            EXPECT_TRUE(std::equal(kept.begin(), kept.end(), rows.begin()));
            fs::remove(out_);
            if (isStream(file)) {
                convertFile(in_, out_);   // the same rows and the same cut one
                EXPECT_TRUE(readFile(out_) == truncate(good, length));
            } else {
                expectRefused({}, "no valid footer");
                expectRefused({.row_codec = "flat"}, "no valid footer");
                EXPECT_EQ(convertFile(in_, out_, {.salvage = true}).rows, salvaged.rows);
                EXPECT_EQ(rowsOf(out_), kept);
                EXPECT_TRUE(Facts(out_).footer);
            }
        }
    }
}

/// A damaged file is refused, or no value changes silently.
TEST_F(FileConvert, DamagedFiles) {
    for (const FileCodecId file : FILE_CODECS) {
        SCOPED_TRACE(toString(file));
        write(in_, {.file_codec = file, .rows = 70}, Layout({{"a", ColumnType::INT32}, {"b", ColumnType::STRING}}));
        const Bytes good = readFile(in_);
        const auto rows = rowsOf(in_);
        for (size_t offset = Facts(in_).header.headerSize(); offset < good.size(); offset += 7) {
            SCOPED_TRACE(offset);
            writeFile(in_, flipBit(good, offset, offset % 8));
            for (const bool salvage : {false, true}) {
                fs::remove(out_);
                const std::string error = errorOf([&] { convertFile(in_, out_, {.row_codec = "flat", .salvage = salvage}); });
                ASSERT_EQ(fs::exists(out_), error.empty()) << error;
                ASSERT_EQ(filesInDirectory(), error.empty() ? 2u : 1u);
                if (!error.empty()) continue;
                const auto kept = rowsOf(out_);
                ASSERT_LE(kept.size(), rows.size());
                EXPECT_TRUE(std::equal(kept.begin(), kept.end(), rows.begin()));
                EXPECT_TRUE(salvage || kept.size() == rows.size());
            }
        }
    }
}

/// The top bytes of a creation time in microseconds are where files of 1.2 have the column count.
TEST_F(FileConvert, ACopyThatCannotBeReadIsAnError) {
    write(in_, {.created = 1'700'000'000'000'000 / 256 * 256 + 1});
    EXPECT_EQ(rowsOf(in_).size(), 200u);
    expectRefused({.target = FormatTarget::V1_5}, "");
}

TEST_F(FileConvert, RowHashSeesEveryBit) {
    const Layout layout = allTypes();
    Row row(layout);
    fillRow(row, 1);
    const auto hashOf = [&](const Row& r) {
        detail::RowHash hash(layout);
        hash.add(r);
        return hash.value();
    };
    const uint64_t expected = hashOf(row);
    for (size_t c = 0; c < layout.columnCount(); ++c) {
        Row other(row);
        other.visit(c, [](size_t, auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, std::string>) value.back() ^= 1;
            else if constexpr (std::is_same_v<T, bool>)   value = !value;
            else reinterpret_cast<unsigned char&>(value) ^= 1;
        });
        EXPECT_NE(hashOf(other), expected) << c;
    }
}

#ifndef _WIN32
/// A limit of the file size acts like a full disk.
TEST_F(FileConvert, FullDisk) {
    write(in_, {.rows = 3000});
    const auto size = fs::file_size(in_);
    const auto oldHandler = std::signal(SIGXFSZ, SIG_IGN);
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &before), 0);
    for (const auto limit : {uintmax_t{10}, size / 2, size - 1}) {
        rlimit less = before;
        less.rlim_cur = limit;
        ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &less), 0);
        const std::string copied = errorOf([&] { convertFile(in_, out_); });
        const std::string recoded = errorOf([&] { convertFile(in_, out_, {.target = FormatTarget::V1_5, .row_codec = "flat"}); });
        ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &before), 0);
        EXPECT_NE(copied, "") << limit;
        EXPECT_NE(recoded, "") << limit;
        EXPECT_EQ(filesInDirectory(), 1u);
    }
    std::signal(SIGXFSZ, oldHandler);
}
#endif

TEST_F(FileConvert, MemoryDoesNotGrowWithTheFile) {
    if (!bcsv_test::ALLOCATIONS_ARE_COUNTED) GTEST_SKIP() << "sanitizers have their own operator new";
    size_t copied[2], fileSize[2];
    for (const int i : {0, 1}) {
        write(in_, {.file_codec = FileCodecId::PACKET_001, .rows = i == 0 ? 20'000 : 100'000});
        fileSize[i] = fs::file_size(in_);
        const size_t before = bcsv_test::allocated_bytes;
        convertFile(in_, out_, {.overwrite = true});
        copied[i] = bcsv_test::allocated_bytes - before;
    }
    EXPECT_GT(fileSize[1] - fileSize[0], 3'000'000u);
    EXPECT_LT(copied[1], copied[0] + 500'000);   // the index of 1250 more packets, several times
    EXPECT_LT(copied[1], 5'000'000u);
}

}  // namespace
