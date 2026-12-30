/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file footer_metadata_test.cpp  Metadata in the footer, the check of the footer in open(), repair (docs/FORMAT.md 8). */

#include "support/metadata_helpers.hpp"
#include "support/run_program.hpp"
#include "test_temp_utils.h"

#include <gtest/gtest.h>

#include <functional>

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test;
using namespace bcsv_test::corrupt;

constexpr size_t TRAILER = sizeof(FileFooter::ConstSection);

Metadata rowsOk(uint64_t rows) {
    Metadata m;
    m.set("rows_ok", rows);
    return m;
}

FileFooter footerOf(const fs::path& file) {
    std::ifstream is(file, std::ios::binary);
    FileFooter footer;
    EXPECT_TRUE(footer.read(is)) << file;
    return footer;
}

// ── The bytes ───────────────────────────────────────────────────────────────

// The file of docs/FORMAT.md 9 with DELTA002 rows; only the flags and the packet differ.
TEST(FooterMetadata, ExampleOfTheFormatDocument) {
    const std::string header =
        "42435331 0000000000000000 010600 00 1001 0400 00000100"
        "08000a0b 0100 0200 0100 0500 74 6f6e 76 7374617465"
        "02000000 35000000 35000000 04000000 003c 626373762e636f6c2e302e756e6974 05 08 6d73"
        "2418 322e756e6974 05 0c 6d2f73 0008 6f6b 01 04 01 000c 72756e 02 04 03 db5011a589a3a4e8";
    // docs/FORMAT.md 7.7: head of 10 bits (BOOL, INT64, DOUBLE, STRING), numbers, strings.
    const std::string rows =
        "88 2503 0a 000000000000f83f 0400 69646c65"
        "10 0100"
        "40 0402 02 0300 72756e"
        "40 0202 0400 69646c65"
        "78 2303 000000000000f87f 0300 72756e"
        "fcffffff01";
    const std::string footer =
        "42494432"
        "02000000 10000000 10000000 01000000 001c 726f77735f6f6b 03 04 05 fdbfc34f28934866"
        "7600000000000000 0000000000000000"
        "45494458 50000000 0500000000000000 27f5e457f239c1ee";
    Bytes expected = storeLE(fileBytes(header + "504b4354 0000000000000000 a428bfb8" + rows), 14, 1, version::PATCH);
    const uint64_t checksum = Checksum::compute(hex(rows).data(), hex(rows).size());
    expected.resize(expected.size() + 8);
    expected = storeLE(expected, expected.size() - 8, 8, checksum);
    const size_t footerAt = expected.size();
    for (const uint8_t b : fileBytes(footer)) expected.push_back(b);

    const Layout layout({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"state", ColumnType::STRING}});
    const ScopedTempDir dir("footer_example");
    const fs::path file = dir.path() / "example.bcsv";
    WriterDelta<Layout> writer(layout);
    writer.setCreationTime(0);
    writer.setMetadata(exampleMetadata());
    ASSERT_TRUE(writer.open(file, true, 0, 64, FileFlags::NONE)) << writer.getErrorMsg();
    const auto write = [&](int64_t t, bool on, double v, const char* state) {
        writer.row().set(0, t);
        writer.row().set(1, on);
        writer.row().set(2, v);
        writer.row().set(3, std::string(state));
        writer.writeRow();
    };
    write(5, true, 1.5, "idle");
    write(5, true, 1.5, "idle");
    write(6, false, 1.5, "run");
    write(7, false, 1.5, "idle");
    write(8, true, 2.0, "run");
    writer.setFooterMetadata(rowsOk(5));
    writer.close();
    EXPECT_EQ(readFile(file), expected);

    ReaderDirectAccess<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_TRUE(reader.hasFooter());
    EXPECT_EQ(reader.rowCount(), 5u);
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(exampleMetadata()));
    EXPECT_EQ(textOf(reader.footerMetadata()), textOf(rowsOk(5)));
    EXPECT_EQ(reader.fileFooter().encodedSize(), expected.size() - footerAt);
    ASSERT_TRUE(reader.read(4));
    EXPECT_EQ(reader.row().get<double>(2), 2.0);
}

// ── Files ───────────────────────────────────────────────────────────────────

/// Rows 0 to `rows` - 1 in one INT32 column, several packets.
void writeFileWithRows(const fs::path& file, int rows, const Metadata& footerMetadata, FileFlags flags = FileFlags::BATCH_COMPRESS,
                       size_t level = 1) {
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata([] { Metadata m; m.set("in", "header"); return m; }());
    writer.setFooterMetadata(footerMetadata);
    ASSERT_TRUE(writer.open(file, true, level, 64, flags)) << writer.getErrorMsg();
    for (int r = 0; r < rows; ++r) {
        writer.row().set<int32_t>(0, r);
        writer.writeRow();
        if (r % 1000 == 999) writer.flush();
    }
    writer.close();
}

int countRows(Reader<Layout>& reader) {
    int rows = 0;
    while (reader.readNext()) {
        EXPECT_EQ(reader.row().get<int32_t>(0), rows);
        ++rows;
    }
    return rows;
}

TEST(FooterMetadata, EveryPacketCodec) {
    const ScopedTempDir dir("footer_codecs");
    const fs::path file = dir.path() / "a.bcsv";
    struct Mode { size_t level; FileFlags flags; };
    for (const Mode mode : {Mode{0, FileFlags::NONE}, Mode{1, FileFlags::NONE}, Mode{1, FileFlags::BATCH_COMPRESS},
                            Mode{1, FileFlags::NO_FILE_INDEX}, Mode{1, FileFlags::BATCH_COMPRESS | FileFlags::NO_FILE_INDEX}}) {
        SCOPED_TRACE(static_cast<unsigned>(mode.flags) * 10 + mode.level);
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 3500, rowsOk(3500), mode.flags, mode.level));
        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
        EXPECT_TRUE(reader.hasFooter());
        EXPECT_EQ(textOf(reader.footerMetadata()), textOf(rowsOk(3500)));
        EXPECT_EQ(countRows(reader), 3500);
        EXPECT_EQ(reader.getErrorMsg(), "");

        for (const bool rebuild : {false, true}) {
            ReaderDirectAccess<Layout> direct;
            ASSERT_TRUE(direct.open(file, rebuild)) << direct.getErrorMsg();
            EXPECT_EQ(direct.rowCount(), 3500u);
            for (const int r : {3499, 0, 1000}) {
                ASSERT_TRUE(direct.read(r)) << direct.getErrorMsg();
                EXPECT_EQ(direct.row().get<int32_t>(0), r);
            }
            // Also after the index of a NO_FILE_INDEX file was built.
            EXPECT_EQ(textOf(direct.footerMetadata()), textOf(rowsOk(3500)));
        }
    }
}

TEST(FooterMetadata, WithoutMetadataTheFooterIsThatOf1_5) {
    const ScopedTempDir dir("footer_plain");
    const fs::path file = dir.path() / "a.bcsv";
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 2500, {}));
    const Bytes bytes = readFile(file);
    const size_t packets = footerOf(file).packetIndex().size();
    EXPECT_EQ(packets, 3u);
    const size_t at = bytes.size() - 28 - 16 * packets;
    EXPECT_EQ(loadLE(bytes, at, 4), FOOTER_BIDX_MAGIC);
    EXPECT_EQ(loadLE(bytes, bytes.size() - 20, 4), 28 + 16 * packets);
}

TEST(FooterMetadata, FilesWithoutFooter) {
    const ScopedTempDir dir("footer_none");
    const fs::path live = dir.path() / "live.bcsv", crashed = dir.path() / "crashed.bcsv";
    for (const FileFlags flags : {FileFlags::STREAM_MODE, FileFlags::NONE, FileFlags::BATCH_COMPRESS}) {
        SCOPED_TRACE(static_cast<unsigned>(flags));
        Metadata header;
        header.set("run", uint64_t{1});
        Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
        writer.setMetadata(header);
        ASSERT_TRUE(writer.open(live, true, 1, 64, flags)) << writer.getErrorMsg();
        writer.row().set<int32_t>(0, 0);
        writer.writeRow();
        if (flags != FileFlags::STREAM_MODE) writer.setFooterMetadata(rowsOk(1));
        writer.flush();
        fs::copy_file(live, crashed, fs::copy_options::overwrite_existing);
        writer.close();

        Reader<Layout> reader;
        ASSERT_TRUE(reader.open(live)) << reader.getErrorMsg();
        EXPECT_EQ(reader.hasFooter(), flags != FileFlags::STREAM_MODE);
        reader.close();
        EXPECT_FALSE(reader.hasFooter());
        ASSERT_TRUE(reader.open(crashed)) << reader.getErrorMsg();
        EXPECT_FALSE(reader.hasFooter());
        EXPECT_TRUE(reader.footerMetadata().empty());
        EXPECT_EQ(textOf(reader.headerMetadata()), textOf(header));
        EXPECT_EQ(textOf(reader.metadata()), textOf(header));
        EXPECT_EQ(countRows(reader), 1);
    }
}

// ── Damage ──────────────────────────────────────────────────────────────────

/// Sequential reading works, everything that needs the footer says that there is none.
void expectNoFooter(const fs::path& file, int rows, bool cleanEnd = true) {
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    ASSERT_FALSE(reader.hasFooter());
    ASSERT_TRUE(reader.footerMetadata().empty());
    ASSERT_EQ(reader.headerMetadata().size(), 1u);
    if (cleanEnd) {
        ASSERT_EQ(countRows(reader), rows);
        ASSERT_EQ(reader.getErrorMsg(), "");
    } else {
        for (int r = 0; r < rows; ++r) ASSERT_TRUE(reader.readNext());
        ASSERT_THROW(reader.readNext(), std::runtime_error);
    }

    ReaderDirectAccess<Layout> direct;
    ASSERT_FALSE(direct.open(file));
    ASSERT_EQ(direct.getErrorMsg(), "Error: FileFooter missing or invalid (use rebuildFooter=true to reconstruct)");
    ASSERT_FALSE(direct.isOpen());
    ASSERT_TRUE(direct.open(file, true)) << direct.getErrorMsg();
    ASSERT_FALSE(direct.hasFooter());
    ASSERT_EQ(direct.rowCount(), static_cast<size_t>(rows));
    ASSERT_TRUE(direct.footerMetadata().empty());
}

TEST(FooterDamage, EveryFlippedBitAndEveryCut) {
    const ScopedTempDir dir("footer_damage");
    const fs::path file = dir.path() / "a.bcsv";
    for (const Metadata& metadata : {Metadata(), rowsOk(3)}) {
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 3, metadata, FileFlags::NONE));
        const Bytes good = readFile(file);
        const size_t start = good.size() - footerOf(file).encodedSize();
        for (size_t at = start; at < good.size(); ++at) {
            for (unsigned bit = 0; bit < 8; ++bit) {
                SCOPED_TRACE(std::to_string(at - start) + " bit " + std::to_string(bit));
                writeFile(file, flipBit(good, at, bit));
                // Without its first magic the footer is damage behind the last packet.
                ASSERT_NO_FATAL_FAILURE(expectNoFooter(file, 3, /*cleanEnd=*/at >= start + 4));
            }
            SCOPED_TRACE("cut at " + std::to_string(at - start));
            writeFile(file, truncate(good, at));
            ASSERT_NO_FATAL_FAILURE(expectNoFooter(file, 3));
        }
    }
}

/// Footers with a valid checksum around wrong content.
TEST(FooterDamage, WrongContent) {
    const ScopedTempDir dir("footer_content");
    const fs::path file = dir.path() / "a.bcsv";
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 2500, rowsOk(2500)));
    const FileFooter good = footerOf(file);
    const PacketIndex index = good.packetIndex();
    ASSERT_EQ(index.size(), 3u);
    const Bytes body = truncate(readFile(file), readFile(file).size() - good.encodedSize());

    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    const uint64_t header = reader.fileHeader().headerSize();
    reader.close();

    const auto withFooter = [&](FileFooter footer) {
        writeFile(file, body);
        std::ofstream os(file, std::ios::binary | std::ios::app);
        ASSERT_TRUE(footer.write(os));
    };
    const auto withOffset = [&](size_t packet, uint64_t offset) {
        PacketIndex bad = index;
        bad[packet].byte_offset = offset;
        withFooter(FileFooter(bad, 2500));
    };
    withOffset(0, header);
    ASSERT_TRUE(reader.open(file));
    EXPECT_TRUE(reader.hasFooter());
    reader.close();
    withOffset(2, body.size() - sizeof(PacketHeader));   // no packet is there, but only reading it can show that
    ASSERT_TRUE(reader.open(file));
    EXPECT_TRUE(reader.hasFooter());
    reader.close();

    withOffset(0, header - 1);
    expectNoFooter(file, 2500);
    withOffset(2, body.size() - sizeof(PacketHeader) + 1);
    expectNoFooter(file, 2500);
    withOffset(2, UINT64_MAX);
    expectNoFooter(file, 2500);
    withFooter(FileFooter({{index[0].byte_offset, 1}}, 2500));
    expectNoFooter(file, 2500);

    const auto section = [](SectionId id, std::string_view payload) {
        ByteBuffer bytes;
        encodeSection(id, hex(payload), bytes);
        return bytes;
    };
    const std::string entry = "01000000 0004 61 00 00";   // "a" = NULL
    withFooter(FileFooter(index, 2500, section(SectionId::METADATA, entry)));
    EXPECT_EQ(footerOf(file).metadata().size(), 1u);
    ByteBuffer longer = section(SectionId::METADATA, entry), cut = longer, broken = longer;
    longer.push_back({});
    cut.resize(SectionHead::SIZE - 1);
    broken.back() ^= std::byte{1};
    for (const ByteBuffer& bad : {section(SectionId::SCHEMA, entry), section(SectionId::METADATA, "00000000"),
                                  section(SectionId::METADATA, entry + "00"), longer, cut, broken}) {
        withFooter(FileFooter(index, 2500, bad));
        expectNoFooter(file, 2500);
    }
}

TEST(FooterDamage, TheSizesInItsSectionAreCheckedFirst) {
    const ScopedTempDir dir("footer_sizes");
    const fs::path file = dir.path() / "a.bcsv";
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 3, rowsOk(3)));
    const Bytes good = readFile(file);
    const size_t section = good.size() - footerOf(file).encodedSize() + 4;
    for (const size_t field : {section + 4, section + 8, good.size() - TRAILER + 4}) {
        for (const uint64_t value : hostileValues(4, good.size(), loadLE(good, field, 4))) {
            writeFile(file, storeLE(good, field, 4, value));
            expectNoFooter(file, 3);
        }
    }
}

// ── metadata() ──────────────────────────────────────────────────────────────

TEST(ReaderMetadata, MergesTheUserPairs) {
    const ScopedTempDir dir("reader_metadata");
    const fs::path file = dir.path() / "a.bcsv";
    Metadata header, footer;
    header.set("b", "header");
    header.set("d", "header");
    header.set("bcsv.provenance.converter", "me");
    footer.set("a", "footer");
    footer.set("c", "footer");
    footer.setColumn(0, "nulls_filled", uint64_t{3});
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(header);
    ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
    writer.setFooterMetadata(footer);
    writer.close();

    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    std::string text;
    for (const auto& [key, value] : reader.metadata()) text += key + "=" + std::get<std::string>(value) + " ";
    EXPECT_EQ(text, "a=footer b=header c=footer d=header ");
    EXPECT_EQ(textOf(reader.headerMetadata()), textOf(header));
    EXPECT_EQ(textOf(reader.footerMetadata()), textOf(footer));
    reader.close();

    // A foreign file has a key twice.
    ByteBuffer payload, section;
    footer.set("b", "footer");
    footer.encode(payload);
    encodeSection(SectionId::METADATA, payload, section);
    const Bytes good = readFile(file);
    writeFile(file, truncate(good, good.size() - footerOf(file).encodedSize()));
    {
        std::ofstream os(file, std::ios::binary | std::ios::app);
        ASSERT_TRUE(FileFooter({}, 0, section).write(os));
    }
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_EQ(*reader.metadata().find("b"), MetadataValue("footer"));
    EXPECT_EQ(reader.metadata().size(), 4u);
}

// Each part can be as large as the limit. With an insertion per pair this would take minutes.
TEST(ReaderMetadata, MergesLargeMetadata) {
    Metadata header, footer;
    for (int i = 0; i < 200000; ++i) {
        (i % 2 ? footer : header).set("key" + std::to_string(1000000 + i), uint64_t{1});
    }
    header.set("large", std::string(17 << 20, 'h'));
    footer.set("larger", std::string(17 << 20, 'f'));
    Metadata both = detail::mergeUserPairs(header, footer);
    EXPECT_EQ(both.size(), 200002u);
    EXPECT_EQ(both[1].first, "key1000001");

    // Too large for one part of another file; the writer says so at once.
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    EXPECT_NE(errorOf([&] { writer.setMetadata(both); }).find("32 MiB"), std::string::npos);
    EXPECT_NE(errorOf([&] { writer.setFooterMetadata(both); }).find("32 MiB"), std::string::npos);
    EXPECT_TRUE(both.erase("large"));
    writer.setMetadata(both);
}

// ── Writer ──────────────────────────────────────────────────────────────────

TEST(WriterFooterMetadata, SettersCheckAtOnce) {
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setMetadata(rowsOk(1));
    EXPECT_NE(errorOf([&] { writer.setFooterMetadata(rowsOk(2)); }).find("'rows_ok' can be in the header or in the footer, not in both"),
              std::string::npos);
    writer.setMetadata({});
    writer.setFooterMetadata(rowsOk(2));
    EXPECT_THROW(writer.setMetadata(rowsOk(1)), std::invalid_argument);
    Metadata column;
    column.setColumn(1, "nulls_filled", uint64_t{1});
    EXPECT_THROW(writer.setFooterMetadata(column), std::invalid_argument);
}

TEST(WriterFooterMetadata, StreamFilesRefuseIt) {
    const ScopedTempDir dir("footer_stream");
    const fs::path file = dir.path() / "a.bcsv";
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setFooterMetadata(rowsOk(1));
    EXPECT_FALSE(writer.open(file, true, 1, 64, FileFlags::STREAM_MODE));
    EXPECT_NE(writer.getErrorMsg().find("a stream-mode file has no footer"), std::string::npos) << writer.getErrorMsg();
    EXPECT_FALSE(fs::exists(file));

    writer.setFooterMetadata({});
    ASSERT_TRUE(writer.open(file, true, 1, 64, FileFlags::STREAM_MODE)) << writer.getErrorMsg();
    EXPECT_THROW(writer.setFooterMetadata(rowsOk(1)), std::logic_error);
    writer.setFooterMetadata({});
    writer.close();
}

TEST(WriterFooterMetadata, IsNotCarriedIntoTheNextFile) {
    const ScopedTempDir dir("footer_reuse");
    const fs::path file = dir.path() / "a.bcsv";
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
    writer.setFooterMetadata(rowsOk(1));
    for (const size_t expected : {1u, 0u}) {
        ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
        writer.close();
        EXPECT_EQ(footerOf(file).metadata().size(), expected);
    }
}

// ── bcsvRepair, bcsvValidate ────────────────────────────────────────────────

#ifdef BCSV_TOOL_DIR
class RepairMetadata : public ::testing::Test {
protected:
    /// What bcsvRepair --in-place --json prints.
    std::string repair() {
        const fs::path text = dir_.path() / "output.txt";
        EXPECT_EQ(runTool("bcsvRepair", "-i " + quoted(file_) + " --in-place --json", text), 0);
        const Bytes bytes = readFile(text);
        return std::string(bytes.begin(), bytes.end());
    }

    void expectReadable(int rows, const Metadata& footerMetadata) {
        ReaderDirectAccess<Layout> reader;
        ASSERT_TRUE(reader.open(file_)) << reader.getErrorMsg();
        EXPECT_EQ(reader.rowCount(), static_cast<size_t>(rows));
        EXPECT_EQ(*reader.headerMetadata().find("in"), MetadataValue("header"));
        EXPECT_EQ(textOf(reader.footerMetadata()), textOf(footerMetadata));
        EXPECT_EQ(countRows(reader), rows);
    }

    const ScopedTempDir dir_{"repair_metadata"};
    const fs::path      file_ = dir_.path() / "a.bcsv";
};

TEST_F(RepairMetadata, AClosedFileStaysAsItIs) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500)));
    const Bytes before = readFile(file_);
    const std::string report = repair();
    EXPECT_NE(report.find("\"warnings\": []"), std::string::npos) << report;
    EXPECT_EQ(readFile(file_), before);
}

TEST_F(RepairMetadata, ADamagedPacketDoesNotCostTheFooterMetadata) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500)));
    const uint64_t last = footerOf(file_).packetIndex()[2].byte_offset;
    writeFile(file_, flipBit(readFile(file_), last + 40, 3));
    repair();
    expectReadable(2000, rowsOk(2500));
}

TEST_F(RepairMetadata, ADamagedFooterIsReported) {
    for (const Metadata& metadata : {Metadata(), rowsOk(2500)}) {
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, metadata));
        writeFile(file_, flipBit(readFile(file_), readFile(file_).size() - TRAILER - 1, 0));
        const fs::path text = dir_.path() / "validate.txt";
        EXPECT_EQ(runTool("bcsvValidate", quoted(file_) + " --json", text), 1);
        const Bytes validated = readFile(text);
        EXPECT_NE(std::string(validated.begin(), validated.end()).find("no valid file footer"), std::string::npos);

        const std::string report = repair();
        EXPECT_NE(report.find("\"had_footer\": false"), std::string::npos) << report;
        EXPECT_NE(report.find("\"rows_discarded\": 0"), std::string::npos) << report;
        EXPECT_EQ(report.find("its metadata is lost") != std::string::npos, !metadata.empty()) << report;
        expectReadable(2500, {});
    }
}

TEST_F(RepairMetadata, ACrashedFileKeepsTheHeaderMetadata) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500), FileFlags::NONE));
    // Inside the last packet: some of its rows are recovered.
    writeFile(file_, truncate(readFile(file_), footerOf(file_).packetIndex()[2].byte_offset + 301));
    const std::string report = repair();
    EXPECT_EQ(report.find("metadata is lost"), std::string::npos) << report;
    ReaderDirectAccess<Layout> reader;
    ASSERT_TRUE(reader.open(file_)) << reader.getErrorMsg();
    const int rows = static_cast<int>(reader.rowCount());
    EXPECT_GT(rows, 2000);
    reader.close();
    expectReadable(rows, {});
}
#endif

} // namespace
