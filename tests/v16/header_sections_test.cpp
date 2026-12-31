/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file header_sections_test.cpp  Compressed column names and metadata in the header (docs/FORMAT.md 3 to 5). */

#include "support/header_bytes.hpp"
#include "support/metadata_helpers.hpp"
#include "support/run_program.hpp"
#include "test_temp_utils.h"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <random>
#include <sstream>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using bcsv::detail::SectionId;
using bcsv::detail::encodeSection;
using namespace bcsv_test;
using namespace bcsv_test::corrupt;

constexpr size_t FLAGS_AT = 16, BODY_AT = FileHeader::FIXED_HEADER_SIZE;

template<typename LayoutType>
Bytes write(FileHeader& header, const LayoutType& layout) {
    std::ostringstream os(std::ios::binary);
    header.writeToBinary(os, layout);
    const std::string bytes = os.str();
    EXPECT_EQ(header.headerSize(), bytes.size());
    return Bytes(bytes.begin(), bytes.end());
}

template<typename LayoutType>
std::string readError(const Bytes& bytes, FileHeader& header, LayoutType& layout) {
    std::istringstream is(std::string(bytes.begin(), bytes.end()), std::ios::binary);
    const std::string error = errorOf([&] { header.readFromBinary(is, layout); });
    if (error.empty()) {
        EXPECT_EQ(static_cast<size_t>(is.tellg()), header.headerSize());
    }
    return error;
}

/// 200 columns "axis_<n>.position_actual_value".
Layout wideLayout() {
    Layout layout;
    for (size_t i = 0; i < 200; ++i) {
        layout.addColumn({"axis_" + std::to_string(i) + ".position_actual_value", i % 2 ? ColumnType::DOUBLE : ColumnType::INT32});
    }
    return layout;
}

template<typename LayoutType>
std::vector<std::string> namesOf(const LayoutType& layout) {
    std::vector<std::string> names;
    for (size_t i = 0; i < layout.columnCount(); ++i) names.push_back(layout.columnName(i));
    return names;
}

/// Of a header without sections, with its checksum.
size_t plainSize(const Layout& layout) {
    size_t size = BODY_AT + 4;
    for (size_t i = 0; i < layout.columnCount(); ++i) size += 3 + layout.columnName(i).size();
    return size;
}

// ── The bytes ───────────────────────────────────────────────────────────────

// The header of docs/FORMAT.md 9.
TEST(HeaderSections, ExampleOfTheFormatDocument) {
    Bytes expected = fileBytes(
        "42435331 0000000000000000 010600 00 4001 0400 00000100"
        "08000a0b 0100 0200 0100 0500 74 6f6e 76 7374617465"
        "02000000 35000000 35000000 04000000"
        "003c 626373762e636f6c2e302e756e6974 05 08 6d73"
        "2418 322e756e6974 05 0c 6d2f73"
        "0008 6f6b 01 04 01"
        "000c 72756e 02 04 03"
        "db5011a589a3a4e8"
        "d66c5290");
    if (version::PATCH != 0) expected = withHeaderChecksum(storeLE(expected, 14, 1, version::PATCH));
    const Layout layout({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"state", ColumnType::STRING}});

    const ScopedTempDir dir("header_example");
    const fs::path file = dir.path() / "example.bcsv";
    WriterDeltaSparse<Layout> writer(layout);
    writer.setCreationTime(0);
    writer.setMetadata(exampleMetadata());
    ASSERT_TRUE(writer.open(file, true, 0, 64, FileFlags::NONE)) << writer.getErrorMsg();
    writer.close();
    EXPECT_EQ(truncate(readFile(file), expected.size()), expected);

    Reader<LayoutStatic<int64_t, bool, double, std::string>> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(reader.fileHeader().headerSize(), 122u);
    EXPECT_EQ(reader.fileHeader().getCreationTime(), 0u);
    EXPECT_EQ(reader.layout().columnName(3), "state");
    EXPECT_EQ(*reader.headerMetadata().column(2, "unit"), MetadataValue("m/s"));
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(exampleMetadata()));
}

// The SCHEMA section of docs/FORMAT.md 9.
TEST(HeaderSections, CompressedSchemaOfTheFormatDocument) {
    Bytes bytes = fileBytes(
        "42435331 0000000000000000 010600 00 2000 0c00 00000100"
        "01010000a800000046000000170a01002f0b0002000 3b473656e736f725f3030"
        "5f780b0016310b0016320b0016330b0016340b0016350b0016360b0016370b00"
        "16380b0015390b0015316e00505f31315f78089eb321f16c7180"
        "d7b622c3");
    FileHeader header;
    Layout layout;
    ASSERT_EQ(readError(bytes, header, layout), "");
    ASSERT_EQ(layout.columnCount(), 12u);
    for (size_t i = 0; i < 12; ++i) {
        EXPECT_EQ(layout.columnType(i), ColumnType::DOUBLE);
        EXPECT_EQ(layout.columnName(i), std::string("sensor_") + (i < 10 ? "0" : "") + std::to_string(i) + "_x");
    }
    LayoutStatic<double, double, double, double, double, double, double, double, double, double, double, double> fixed;
    EXPECT_EQ(readError(bytes, header, fixed), "");
    EXPECT_EQ(namesOf(fixed), namesOf(layout));
}

TEST(HeaderSections, TheSchemaIsASectionOnlyIfThatIsSmaller) {
    std::mt19937 random(10);
    size_t sections = 0;
    for (int round = 0; round < 300; ++round) {
        Layout layout;
        const size_t columns = random() % 60;
        const bool similar = random() % 2;
        for (size_t i = 0; i < columns; ++i) {
            std::string name = std::to_string(i);
            for (size_t k = random() % 12; k > 0; --k) name += similar ? 'x' : static_cast<char>('a' + random() % 26);
            layout.addColumn({name, static_cast<ColumnType>(random() % 12)});
        }
        FileHeader header;
        const Bytes bytes = write(header, layout);
        const bool section = header.hasFlag(FileFlags::SCHEMA_SECTION);
        sections += section;
        ASSERT_EQ(loadLE(bytes, FLAGS_AT, 2), section ? 0x0020u : 0u);
        ASSERT_TRUE(section ? bytes.size() < plainSize(layout) : bytes.size() == plainSize(layout));

        FileHeader again;
        Layout read;
        ASSERT_EQ(readError(bytes, again, read), "");
        ASSERT_EQ(namesOf(read), namesOf(layout));
        ASSERT_EQ(read.columnTypes(), layout.columnTypes());
        ASSERT_EQ(again.headerSize(), bytes.size());
    }
    EXPECT_GT(sections, 50u);
    EXPECT_LT(sections, 250u);
}

TEST(HeaderSections, AHeaderObjectCanBeReused) {
    FileHeader header;
    header.setMetadata(exampleMetadata());
    write(header, wideLayout());
    EXPECT_EQ(header.getFlags(), FileFlags::SCHEMA_SECTION | FileFlags::HEADER_METADATA);
    header.setMetadata({});
    const Layout small({{"x", ColumnType::INT32}});
    const Bytes plain = write(header, small);
    EXPECT_EQ(header.getFlags(), FileFlags::NONE);

    Layout layout;
    header.setMetadata(exampleMetadata());
    ASSERT_EQ(readError(plain, header, layout), "");
    EXPECT_TRUE(header.metadata().empty());
}

// ── Damage ──────────────────────────────────────────────────────────────────

/// A header with both sections, and the offset of the second one.
Bytes headerWithSections(size_t& metadataAt) {
    FileHeader header;
    metadataAt = write(header, wideLayout()).size() - 4;
    header.setMetadata(exampleMetadata());
    return write(header, wideLayout());
}

/// The reason why the header is refused; a refused one leaves nothing behind.
std::string refusal(const Bytes& bytes) {
    FileHeader header;
    Layout layout;
    header.setMetadata(exampleMetadata());
    const std::string error = readError(bytes, header, layout);
    if (!error.empty()) {
        EXPECT_EQ(layout.columnCount(), 0u);
        EXPECT_TRUE(header.metadata().empty());
    }
    return error;
}

TEST(HeaderSections, CutAfterEveryByte) {
    size_t metadataAt = 0;
    const Bytes good = headerWithSections(metadataAt);
    ASSERT_EQ(refusal(good), "");
    for (size_t size = 0; size < good.size(); ++size) {
        const char* reason = size < BODY_AT         ? "Failed to read BCSV header" :
                             size < metadataAt      ? "Invalid SCHEMA section: truncated" :
                             size < good.size() - 4 ? "Invalid METADATA section: truncated" : "Failed to read the header checksum";
        ASSERT_EQ(refusal(truncate(good, size)).rfind(reason, 0), 0u) << size;
    }
}

// Without a header checksum a flipped bit in the type of a column gave wrong values without an error.
TEST(HeaderSections, EveryFlippedBitIsFound) {
    const Layout small({{"t", ColumnType::INT32}, {"on", ColumnType::BOOL}, {"state", ColumnType::STRING}});
    for (const Layout& layout : {small, wideLayout()}) {
        for (const bool withMetadata : {false, true}) {
            FileHeader header;
            if (withMetadata) header.setMetadata(exampleMetadata());
            const Bytes good = write(header, layout);
            EXPECT_EQ(header.hasFlag(FileFlags::SCHEMA_SECTION), layout.columnCount() == 200);
            ASSERT_EQ(refusal(good), "");
            size_t byChecksum = 0;
            for (size_t at = 0; at < good.size(); ++at) {
                for (unsigned bit = 0; bit < 8; ++bit) {
                    const std::string error = refusal(flipBit(good, at, bit));
                    ASSERT_NE(error, "") << layout.columnCount() << " columns, byte " << at << " bit " << bit;
                    byChecksum += error.rfind("Header checksum failed", 0) == 0;
                }
            }
            EXPECT_GT(byChecksum, good.size() * 8 / 2);
        }
    }
    // The type of a column: INT32 becomes INT16, which has the same names and the same header size.
    FileHeader header;
    const Bytes good = write(header, small);
    EXPECT_EQ(refusal(flipBit(good, BODY_AT, 0)).rfind("Header checksum failed: the file header is damaged", 0), 0u);
}

TEST(HeaderSections, HostileSizes) {
    size_t metadataAt = 0;
    const Bytes good = headerWithSections(metadataAt);
    for (const size_t section : {BODY_AT, metadataAt}) {
        for (const size_t field : {section + 4, section + 8}) {
            for (const uint64_t value : hostileValues(4, good.size(), loadLE(good, field, 4))) {
                EXPECT_NE(refusal(storeLE(good, field, 4, value)), "") << field << ": " << value;
            }
        }
    }
    // The limits of docs/FORMAT.md 4, with sizes that LZ4 could reach.
    const auto withSizes = [&](size_t at, uint32_t raw) {
        return refusal(storeLE(storeLE(storeLE(good, at + 1, 1, 1), at + 4, 4, raw), at + 8, 4, raw / 255 + 1));
    };
    const uint32_t schemaLimit = 3 * 200 + MAX_HEADER_NAME_BYTES;
    EXPECT_EQ(withSizes(BODY_AT, schemaLimit), "Invalid SCHEMA section: truncated");
    EXPECT_EQ(withSizes(BODY_AT, schemaLimit + 1), "Invalid SCHEMA section: too large");
    EXPECT_EQ(withSizes(metadataAt, MAX_METADATA_BYTES), "Invalid METADATA section: truncated");
    EXPECT_EQ(withSizes(metadataAt, MAX_METADATA_BYTES + 1), "Invalid METADATA section: too large");
}

// A valid checksum around a wrong payload.
TEST(HeaderSections, PayloadThatDoesNotFit) {
    const Bytes fixed = fileBytes("42435331 0000000000000000 010600 00 2000 0200 00000100");
    const auto with = [&](std::string_view block) {
        ByteBuffer section;
        encodeSection(SectionId::SCHEMA, hex(block), section);
        Bytes bytes = fixed;
        for (const std::byte b : section) bytes.push_back(std::to_integer<uint8_t>(b));
        bytes.resize(bytes.size() + 4);
        return refusal(withHeaderChecksum(bytes));
    };
    EXPECT_EQ(with("0a0a 0100 0100 61 62"), "");
    EXPECT_EQ(with("0a0a 0100 0100 61 62 63").rfind("Invalid schema", 0), 0u);
    EXPECT_EQ(with("0a0a 0100 0200 61 62").rfind("Invalid schema", 0), 0u);
    EXPECT_EQ(with("0a0a 0100").rfind("Invalid schema", 0), 0u);
    EXPECT_EQ(with("").rfind("Invalid schema", 0), 0u);
    EXPECT_NE(with("0a63 0100 0100 61 62").find("Invalid column type (99) at column index 1"), std::string::npos);
}

// The flags of a file of 1.5 mean nothing (docs/FORMAT.md 2.2).
TEST(HeaderSections, FilesOf1_5HaveNone) {
    FileHeader header;
    Bytes bytes = write(header, Layout({{"x", ColumnType::INT32}}));
    bytes = storeLE(asFileOf1_5(bytes), FLAGS_AT, 2, 0x0120);
    EXPECT_EQ(refusal(bytes), "");
}

// ── Files ───────────────────────────────────────────────────────────────────

struct Mode {
    const char* name;
    size_t      level;
    FileFlags   flags;
};
void PrintTo(const Mode& mode, std::ostream* os) { *os << mode.name; }

class SectionFiles : public ::testing::TestWithParam<Mode> {
protected:
    static constexpr int ROWS = 3000;

    /// @param finish  false: as if the writer had crashed after flush()
    void writeRows(const fs::path& file, bool finish = true) const {
        Writer<Layout> writer(wideLayout());
        writer.setMetadata(exampleMetadata());
        ASSERT_TRUE(writer.open(finish ? file : live_, true, GetParam().level, 64, GetParam().flags)) << writer.getErrorMsg();
        EXPECT_TRUE(detail::hasFlag(writer.fileFlags(), FileFlags::SCHEMA_SECTION));
        EXPECT_TRUE(detail::hasFlag(writer.fileFlags(), FileFlags::HEADER_METADATA));
        for (int r = 0; r < ROWS; ++r) {
            writer.row().set<int32_t>(0, r);
            writer.row().set<double>(199, r * 0.5);
            writer.writeRow();
        }
        if (!finish) {
            writer.flush();
            fs::copy_file(live_, file);
        }
        writer.close();
    }

    static void expectRows(const fs::path& file) {
        const auto check = [](auto& reader, int r) {
            ASSERT_EQ(reader.row().template get<int32_t>(0), r);
            ASSERT_EQ(reader.row().template get<double>(199), r * 0.5);
        };
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
        EXPECT_EQ(namesOf(reader.layout()), namesOf(wideLayout()));
        EXPECT_EQ(textOf(reader.headerMetadata()), textOf(exampleMetadata()));
        const Bytes bytes = readFile(file);
        EXPECT_EQ(bytes[BODY_AT + 1], 1) << "not compressed with LZ4";
        EXPECT_LT(reader.fileHeader().headerSize(), plainSize(wideLayout()) / 2);
        for (int r = 0; r < ROWS; ++r) {
            ASSERT_TRUE(reader.readNext());
            ASSERT_NO_FATAL_FAILURE(check(reader, r));
        }
        EXPECT_FALSE(reader.readNext());

        ReaderDirectAccess<Layout> direct;
        ASSERT_TRUE(direct.open(file, reader.fileHeader().hasFlag(FileFlags::STREAM_MODE))) << direct.getErrorMsg();
        EXPECT_EQ(direct.rowCount(), size_t{ROWS});
        EXPECT_EQ(textOf(direct.headerMetadata()), textOf(exampleMetadata()));
        if (reader.fileHeader().hasFlag(FileFlags::STREAM_MODE)) return;
        for (const int r : {ROWS - 1, 0, ROWS / 2}) {
            ASSERT_TRUE(direct.read(r)) << direct.getErrorMsg();
            ASSERT_NO_FATAL_FAILURE(check(direct, r));
        }
    }

    const ScopedTempDir dir_{"section_files"};
    const fs::path      file_ = dir_.path() / "sections.bcsv";
    const fs::path      live_ = dir_.path() / "live.bcsv";
};

TEST_P(SectionFiles, EveryReader) {
    ASSERT_NO_FATAL_FAILURE(writeRows(file_));
    expectRows(file_);
}

#ifdef BCSV_TOOL_DIR
TEST_P(SectionFiles, EveryReadingTool) {
    ASSERT_NO_FATAL_FAILURE(writeRows(file_));
    const std::string input = quoted(file_);
    const auto output = [&](const char* tool, const std::string& arguments) {
        const fs::path text = dir_.path() / "output.txt";
        EXPECT_EQ(runTool(tool, arguments, text), 0) << tool;
        const Bytes bytes = readFile(text);
        return std::string(bytes.begin(), bytes.end());
    };
    for (const char* tool : {"bcsvHeader", "bcsvHead", "bcsvTail"}) {
        EXPECT_NE(output(tool, input).find(wideLayout().columnName(199)), std::string::npos) << tool;
    }
    EXPECT_EQ(runTool("bcsvValidate", input + " --deep"), 0);
    const fs::path sampled = dir_.path() / "sampled.bcsv", cast = dir_.path() / "cast.bcsv";
    EXPECT_EQ(runTool("bcsvSampler", input + " " + quoted(sampled) + " -c true"), 0);
    EXPECT_EQ(runTool("bcsvValidate", input + " --compare " + quoted(sampled)), 0);
    EXPECT_EQ(runTool("bcsvCast", input + " " + quoted(cast)), 0);   // chooses other types
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(cast)) << reader.getErrorMsg();
    EXPECT_EQ(namesOf(reader.layout()), namesOf(wideLayout()));
    const fs::path csv = dir_.path() / "out.csv";
    EXPECT_EQ(runTool("bcsv2csv", input + " " + quoted(csv)), 0);
    EXPECT_EQ(readFile(csv).empty(), false);
}

TEST_P(SectionFiles, RepairKeepsTheHeader) {
    ASSERT_NO_FATAL_FAILURE(writeRows(file_, /*finish=*/false));
    const Bytes crashed = readFile(file_);
    const fs::path repaired = dir_.path() / "repaired.bcsv";
    ASSERT_EQ(runTool("bcsvRepair", "-i " + quoted(file_) + " -o " + quoted(repaired)), 0);
    const Bytes after = readFile(repaired);
    EXPECT_TRUE(std::equal(crashed.begin(), crashed.begin() + 1024, after.begin()));
    expectRows(repaired);
}
#endif

INSTANTIATE_TEST_SUITE_P(FileCodecs, SectionFiles,
                         ::testing::Values(Mode{"stream", 0, FileFlags::STREAM_MODE}, Mode{"stream_lz4", 1, FileFlags::STREAM_MODE},
                                           Mode{"packet", 0, FileFlags::NONE}, Mode{"packet_lz4", 1, FileFlags::NONE},
                                           Mode{"packet_lz4_batch", 1, FileFlags::BATCH_COMPRESS},
                                           Mode{"no_file_index", 1, FileFlags::NO_FILE_INDEX}),
                         [](const auto& info) { return std::string(info.param.name); });

// ── Writer ──────────────────────────────────────────────────────────────────

TEST(WriterMetadata, SettersCheckAtOnce) {
    const ScopedTempDir dir("writer_metadata");
    const fs::path file = dir.path() / "a.bcsv";
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}, {"y", ColumnType::INT32}}));
    EXPECT_NE(errorOf([&] { writer.setMetadata(exampleMetadata()); }).find("'bcsv.col.2.unit' is for a column that the layout does not have"),
              std::string::npos);
    Metadata good;
    good.setColumn(1, "unit", "V");
    writer.setMetadata(good);
    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    EXPECT_THROW(writer.setMetadata({}), std::logic_error);
    EXPECT_THROW(writer.setCreationTime(1), std::logic_error);
    writer.close();
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(good));
}

TEST(WriterMetadata, KeptForTheNextAttemptButNotForTheNextFile) {
    const ScopedTempDir dir("writer_reuse");
    const fs::path file = dir.path() / "a.bcsv";
    writeFile(file, {});
    Metadata metadata;
    metadata.set("run", uint64_t{7});
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(metadata);
    writer.setCreationTime(1234567890);
    EXPECT_FALSE(writer.open(file));   // exists
    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    writer.close();
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(metadata));
    EXPECT_EQ(reader.fileHeader().getCreationTime(), 1234567890u);
    reader.close();

    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    writer.close();
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_TRUE(reader.headerMetadata().empty());
    EXPECT_FALSE(reader.fileHeader().hasFlag(FileFlags::HEADER_METADATA));
    EXPECT_GT(reader.fileHeader().getCreationTime(), 1700000000u);
}

// Attributes belong to column numbers, and the layout can change between the setter and open().
TEST(WriterMetadata, TheLayoutIsCheckedAgainByOpen) {
    const ScopedTempDir dir("writer_layout");
    const fs::path file = dir.path() / "a.bcsv";
    const Bytes before{'o', 'l', 'd'};
    writeFile(file, before);
    Metadata unit;
    unit.setColumn(1, "unit", "V");
    for (const bool inFooter : {false, true}) {
        Layout layout({{"x", ColumnType::INT32}, {"y", ColumnType::INT32}});
        Writer<Layout> writer(layout);
        inFooter ? writer.setFooterMetadata(unit) : writer.setMetadata(unit);
        layout.removeColumn(1);
        EXPECT_FALSE(writer.open(file, true));
        EXPECT_NE(writer.getErrorMsg().find("'bcsv.col.1.unit' is for a column that the layout does not have"), std::string::npos)
            << writer.getErrorMsg();
        EXPECT_EQ(readFile(file), before);
        layout.addColumn({"z", ColumnType::INT32});
        EXPECT_TRUE(writer.open(dir.path() / (inFooter ? "b.bcsv" : "c.bcsv"))) << writer.getErrorMsg();
    }
}

TEST(WriterMetadata, CloseForgetsItAlsoAfterAFailedOpen) {
    const ScopedTempDir dir("writer_forgets");
    const fs::path file = dir.path() / "a.bcsv";
    writeFile(file, {});
    Metadata header, footer;
    header.set("run", "A");
    footer.set("result", "A");
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(header);
    writer.setFooterMetadata(footer);
    writer.setCreationTime(1);
    EXPECT_FALSE(writer.open(file));   // exists
    writer.close();
    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    writer.close();
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_TRUE(reader.headerMetadata().empty());
    EXPECT_TRUE(reader.footerMetadata().empty());
    EXPECT_NE(reader.fileHeader().getCreationTime(), 1u);
}

TEST(ReaderHeaderMetadata, EmptyWithoutAnOpenFile) {
    const ScopedTempDir dir("reader_forgets");
    const fs::path file = dir.path() / "a.bcsv";
    Metadata metadata;
    metadata.set("run", "A");
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(metadata);
    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    writer.close();

    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(reader.metadata().size(), 1u);
    reader.close();
    EXPECT_TRUE(reader.headerMetadata().empty());
    EXPECT_TRUE(reader.metadata().empty());

    Reader<LayoutStatic<std::string>> other;   // the header is read, but does not fit
    EXPECT_FALSE(other.open(file));
    EXPECT_TRUE(other.headerMetadata().empty());
}

// A whole Metadata object can hold keys that set() refuses, for example those of a later release.
TEST(WriterMetadata, UnknownReservedKeysAreCopied) {
    const Metadata later = Metadata::decode(hex("01000000 0040 626373762e636f6c2e302e6c61746572 03 04 05"));   // bcsv.col.0.later
    ASSERT_EQ(later[0].first, "bcsv.col.0.later");
    const ScopedTempDir dir("writer_copy");
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(later);
    ASSERT_TRUE(writer.open(dir.path() / "a.bcsv")) << writer.getErrorMsg();
    writer.close();
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(dir.path() / "a.bcsv")) << reader.getErrorMsg();
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(later));
}

// Until 1.5.27 isOpen() stayed true and no other open() was possible, and the existing file was empty.
TEST(WriterMetadata, AHeaderThatCannotBeWrittenLeavesNothingOpenAndTheFileAsItWas) {
    const ScopedTempDir dir("writer_header_fails");
    const fs::path file = dir.path() / "a.bcsv";
    const Bytes before{'o', 'l', 'd'};
    writeFile(file, before);
    Layout layout;
    for (int i = 0; i < 300; ++i) layout.addColumn({std::to_string(i) + std::string(60000, 'n'), ColumnType::INT8});
    Writer<Layout> writer(layout);
    for (int attempt = 0; attempt < 2; ++attempt) {
        EXPECT_FALSE(writer.open(file, true));
        EXPECT_NE(writer.getErrorMsg().find("Cumulative column-name size"), std::string::npos) << writer.getErrorMsg();
        EXPECT_FALSE(writer.isOpen());
        EXPECT_TRUE(writer.filePath().empty());
        EXPECT_EQ(readFile(file), before);
    }
    EXPECT_FALSE(writer.open(dir.path() / "new" / "b.bcsv"));
    EXPECT_FALSE(fs::exists(dir.path() / "new"));
#ifdef __linux__
    if (!fs::exists("/dev/full")) return;
    Metadata large;
    std::mt19937 random(1);
    std::vector<std::byte> noise(100000);   // does not compress, so it does not stay in the buffer of the stream
    for (std::byte& b : noise) b = static_cast<std::byte>(random());
    large.set("noise", noise);
    Writer<Layout> full(Layout({{"x", ColumnType::INT32}}));
    full.setMetadata(large);
    EXPECT_FALSE(full.open("/dev/full", true));
    EXPECT_FALSE(full.isOpen());
    ASSERT_TRUE(full.open(dir.path() / "b.bcsv")) << full.getErrorMsg();
    full.close();
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(dir.path() / "b.bcsv")) << reader.getErrorMsg();
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(large));
#endif
}

} // namespace
