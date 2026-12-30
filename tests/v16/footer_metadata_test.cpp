/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file footer_metadata_test.cpp  Metadata in the footer, the check of the footer in open(), repair (docs/FORMAT.md 8). */

#include "support/header_bytes.hpp"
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

// The complete file of docs/FORMAT.md 9.
TEST(FooterMetadata, ExampleOfTheFormatDocument) {
    const std::string header =
        "42435331 0000000000000000 010600 00 4001 0400 00000100"
        "08000a0b 0100 0200 0100 0500 74 6f6e 76 7374617465"
        "02000000 35000000 35000000 04000000 003c 626373762e636f6c2e302e756e6974 05 08 6d73"
        "2418 322e756e6974 05 0c 6d2f73 0008 6f6b 01 04 01 000c 72756e 02 04 03 db5011a589a3a4e8"
        "d66c5290";
    const std::string packet =
        "504b4354 0000000000000000 a428bfb8"
        "80 25030a000000000000f83f2469646c65"
        "08 01"
        "58 02 08000204 01 02 1c72756e"
        "10 2200"
        "68 63 040409 08 000000000000f87f"
        "fcffffff01 c375915d2c494b6d";
    const std::string footer =
        "42494432"
        "02000000 10000000 10000000 01000000 001c 726f77735f6f6b 03 04 05 fdbfc34f28934866"
        "7a00000000000000 0000000000000000"
        "45494458 50000000 0500000000000000 00d22440f90ed61c";
    Bytes expected = fileBytes(header + packet + footer);
    if (version::PATCH != 0) expected = withHeaderChecksum(storeLE(expected, 14, 1, version::PATCH));

    const Layout layout({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"state", ColumnType::STRING}});
    const ScopedTempDir dir("footer_example");
    const fs::path file = dir.path() / "example.bcsv";
    WriterDeltaSparse<Layout> writer(layout);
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
    EXPECT_EQ(reader.fileFooter().encodedSize(), fileBytes(footer).size());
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
/// `interrupted`: nothing at the end of the file looks like one, so direct access counts the rows itself.
void expectNoFooter(const fs::path& file, int rows, bool cleanEnd = true, bool interrupted = false) {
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
    if (interrupted) {
        ASSERT_TRUE(direct.open(file)) << direct.getErrorMsg();
        ASSERT_FALSE(direct.hasFooter());
        ASSERT_EQ(direct.rowCount(), static_cast<size_t>(rows));
        if (rows > 0) {
            ASSERT_TRUE(direct.read(static_cast<size_t>(rows) - 1)) << direct.getErrorMsg();
        }
        direct.close();
    } else {
        ASSERT_FALSE(direct.open(file));
        ASSERT_EQ(direct.getErrorMsg(), "Error: FileFooter missing or invalid (use rebuildFooter=true to reconstruct)");
        ASSERT_FALSE(direct.isOpen());
    }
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
                // Without the magic of its trailer it looks like one that was not written completely.
                const size_t trailer = good.size() - sizeof(FileFooter::ConstSection);
                ASSERT_NO_FATAL_FAILURE(expectNoFooter(file, 3, /*cleanEnd=*/at >= start + 4,
                                                       /*interrupted=*/at >= trailer && at < trailer + 4));
            }
            SCOPED_TRACE("cut at " + std::to_string(at - start));
            writeFile(file, truncate(good, at));
            ASSERT_NO_FATAL_FAILURE(expectNoFooter(file, 3, true, /*interrupted=*/true));
        }
    }
}

/// The start of a footer proves that the packets before it were finished: what cannot be read there is
/// damaged. Without it the recording was interrupted, which is no error.
TEST(FooterDamage, StartOfAFooterBehindADamagedPacket) {
    const ScopedTempDir dir("footer_start");
    const fs::path file = dir.path() / "a.bcsv";
    for (const Metadata& metadata : {Metadata(), rowsOk(2500)}) {
        for (const FileFlags flags : {FileFlags::NONE, detail::DEFAULT_WRITE_FLAGS}) {
            ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 2500, metadata, flags));
            const Bytes good = readFile(file);
            const FileFooter footer = footerOf(file);
            const size_t start = good.size() - footer.encodedSize();
            const Bytes damaged = flipBit(good, footer.packetIndex().back().byte_offset + 40, 3);
            for (const size_t kept : {size_t{0}, size_t{20}, footer.encodedSize()}) {
                SCOPED_TRACE(std::to_string(metadata.size()) + " pairs, " + std::to_string(kept) + " bytes of the footer");
                writeFile(file, truncate(damaged, start + kept));
                Reader<Layout> reader;
                ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
                const auto readAll = [&] { while (reader.readNext()) {} };
                if (kept > 0) EXPECT_THROW(readAll(), std::runtime_error);
                else          EXPECT_NO_THROW(readAll());
            }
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
    ASSERT_EQ(index[0].byte_offset, header);
    withOffset(2, body.size() - sizeof(PacketHeader));   // no packet is there, but only reading it can show that
    ASSERT_TRUE(reader.open(file));
    EXPECT_TRUE(reader.hasFooter());
    reader.close();

    for (const uint64_t first : {header - 1, header + 1}) {   // the first packet starts right behind the header
        withOffset(0, first);
        expectNoFooter(file, 2500);
    }
    withOffset(2, body.size() - sizeof(PacketHeader) + 1);
    expectNoFooter(file, 2500);
    withOffset(2, UINT64_MAX);
    expectNoFooter(file, 2500);
    withFooter(FileFooter({{header, 1}}, 2500));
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

// The index has 16 bytes per packet, and a writer that flushes often makes a packet per row.
TEST(FooterIndex, OnlyDirectAccessKeepsIt) {
    struct Peek : Reader<Layout> { using Reader<Layout>::file_footer_; };
    const ScopedTempDir dir("footer_index");
    const fs::path file = dir.path() / "a.bcsv";
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 2500, rowsOk(2500)));
    Peek reader;
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_TRUE(reader.hasFooter());
    EXPECT_EQ(reader.file_footer_.packetIndex().capacity(), 0u);
    EXPECT_EQ(textOf(reader.footerMetadata()), textOf(rowsOk(2500)));
    EXPECT_EQ(countRows(reader), 2500);
    ReaderDirectAccess<Layout> direct;
    ASSERT_TRUE(direct.open(file)) << direct.getErrorMsg();
    EXPECT_EQ(direct.fileFooter().packetIndex().size(), 3u);
}

#ifdef BCSV_ENABLE_STRESS_TESTS   // needs 4 GiB of memory
TEST(FooterIndex, AFooterAbove4GiBIsAnErrorAndNotCut) {
    std::ostringstream os(std::ios::binary);
    FileFooter footer({}, 0, ByteBuffer((uint64_t{1} << 32) - 28));
    EXPECT_EQ(footer.encodedSize(), uint64_t{1} << 32);
    EXPECT_FALSE(footer.write(os));
    EXPECT_EQ(os.str().size(), 0u);
}
#endif

// NO_FILE_INDEX: a writer stores no entries, a reader uses those of files that bcsvRepair up to 1.5.27 repaired.
TEST(FooterIndex, EntriesInAFileWithoutIndexAreUsed) {
    const ScopedTempDir dir("footer_no_index");
    const fs::path file = dir.path() / "a.bcsv";
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file, 2500, {}, FileFlags::BATCH_COMPRESS | FileFlags::NO_FILE_INDEX));
    ReaderDirectAccess<Layout> reader;
    ASSERT_TRUE(reader.open(file, /*rebuildFooter=*/true)) << reader.getErrorMsg();
    FileFooter footer(reader.fileFooter().packetIndex(), 2500);
    ASSERT_EQ(footer.packetIndex().size(), 3u);
    reader.close();
    writeFile(file, truncate(readFile(file), fs::file_size(file) - footerOf(file).encodedSize()));
    {
        std::ofstream os(file, std::ios::binary | std::ios::app);
        ASSERT_TRUE(footer.write(os));
    }
    ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
    EXPECT_TRUE(reader.hasFooter());
    EXPECT_EQ(reader.fileFooter().packetIndex().size(), 3u);
    ASSERT_TRUE(reader.read(2499)) << reader.getErrorMsg();
    EXPECT_EQ(reader.row().get<int32_t>(0), 2499);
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
    Metadata both = Metadata::userPairs(header, footer);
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
class Repair : public ::testing::Test {
protected:
    /// Exit code of bcsvRepair; what it prints with --json is in `report_`.
    int run(const std::string& arguments) {
        const fs::path text = dir_.path() / "output.txt";
        const int status = runTool("bcsvRepair", "-i " + quoted(file_) + " --json " + arguments, text);
        const Bytes bytes = readFile(text);
        report_.assign(bytes.begin(), bytes.end());
        return status;
    }
    bool reports(const std::string& text) const { return report_.find(text) != std::string::npos; }

    void expectReadable(const fs::path& file, int rows, const Metadata& footerMetadata) {
        ReaderDirectAccess<Layout> reader;
        ASSERT_TRUE(reader.open(file)) << reader.getErrorMsg();
        EXPECT_EQ(reader.rowCount(), static_cast<size_t>(rows));
        EXPECT_EQ(*reader.headerMetadata().find("in"), MetadataValue("header"));
        EXPECT_EQ(textOf(reader.footerMetadata()), textOf(footerMetadata));
        EXPECT_EQ(countRows(reader), rows);
    }

    const ScopedTempDir dir_{"repair_metadata"};
    const fs::path      file_ = dir_.path() / "a.bcsv", copy_ = dir_.path() / "copy.bcsv";
    std::string         report_;
};

TEST_F(Repair, AClosedFileStaysAsItIs) {
    for (const FileFlags flags : {FileFlags::BATCH_COMPRESS, FileFlags::BATCH_COMPRESS | FileFlags::NO_FILE_INDEX}) {
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500), flags));
        const Bytes before = readFile(file_);
        EXPECT_EQ(run("--in-place"), 0);
        EXPECT_TRUE(reports("\"warnings\": []")) << report_;
        EXPECT_EQ(readFile(file_), before);
    }
}

TEST_F(Repair, ANewFooterHasNoIndexIfTheFlagSaysSo) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, {}, FileFlags::NO_FILE_INDEX));
    const Bytes closed = readFile(file_);
    writeFile(file_, truncate(closed, closed.size() - 5));
    EXPECT_EQ(run("--in-place"), 0) << report_;
    EXPECT_TRUE(reports("\"packets_found\": 3")) << report_;
    EXPECT_EQ(readFile(file_), closed);
}

TEST_F(Repair, ADamagedPacketDoesNotCostTheFooterMetadata) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500)));
    const uint64_t last = footerOf(file_).packetIndex()[2].byte_offset;
    const Bytes damaged = flipBit(readFile(file_), last + 40, 3);
    writeFile(file_, damaged);
    EXPECT_EQ(run("--in-place"), 1) << report_;   // the footer counts 500 rows more
    EXPECT_EQ(readFile(file_), damaged);
    EXPECT_EQ(run("--in-place --backup"), 0) << report_;
    expectReadable(file_, 2000, rowsOk(2500));

    // The footer is damaged as well: its metadata has its own checksum.
    writeFile(file_, flipBit(damaged, damaged.size() - 1, 0));
    EXPECT_EQ(run("-o " + quoted(copy_)), 0) << report_;
    expectReadable(copy_, 2000, rowsOk(2500));

    // Without its trailer it cannot be found behind the damaged packet.
    writeFile(file_, flipBit(damaged, damaged.size() - TRAILER, 0));
    EXPECT_EQ(run("-o " + quoted(copy_)), 0) << report_;
    EXPECT_TRUE(reports("if the file had metadata there, it is lost")) << report_;
    expectReadable(copy_, 2000, {});
}

TEST_F(Repair, ADamagedFooterCostsItsMetadataOnlyIfThatIsDamaged) {
    for (const Metadata& metadata : {Metadata(), rowsOk(2500)}) {
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, metadata));
        const Bytes good = readFile(file_);
        const size_t start = good.size() - footerOf(file_).encodedSize();
        for (const bool inMetadata : {false, true}) {   // or in the index
            writeFile(file_, flipBit(good, inMetadata ? start + 20 : good.size() - TRAILER - 1, 0));
            const fs::path text = dir_.path() / "validate.txt";
            EXPECT_EQ(runTool("bcsvValidate", quoted(file_) + " --json", text), 1);
            const Bytes validated = readFile(text);
            EXPECT_NE(std::string(validated.begin(), validated.end()).find("no valid file footer"), std::string::npos);

            EXPECT_EQ(run("--in-place"), 0) << report_;
            EXPECT_TRUE(reports("\"had_footer\": false")) << report_;
            EXPECT_TRUE(reports("\"rows_discarded\": 0")) << report_;
            const bool lost = inMetadata && !metadata.empty();
            EXPECT_EQ(reports("its metadata is lost"), lost) << report_;
            expectReadable(file_, 2500, lost ? Metadata() : metadata);
        }
    }
}

TEST_F(Repair, ACrashedFileKeepsTheHeaderMetadata) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, rowsOk(2500), FileFlags::NONE));
    // Inside the last packet: some of its rows are recovered.
    writeFile(file_, truncate(readFile(file_), footerOf(file_).packetIndex()[2].byte_offset + 301));
    EXPECT_EQ(run("--in-place"), 0) << report_;
    EXPECT_FALSE(reports("lost")) << report_;
    ReaderDirectAccess<Layout> reader;
    ASSERT_TRUE(reader.open(file_)) << reader.getErrorMsg();
    const int rows = static_cast<int>(reader.rowCount());
    EXPECT_GT(rows, 2000);
    reader.close();
    expectReadable(file_, rows, {});
}

// One flipped bit in the header made --in-place cut off all rows, with exit code 0. In files up to
// 1.5 no checksum finds the bit: either every row stays, or the file is not touched.
TEST_F(Repair, AFlippedBitInTheHeaderNeverCostsRows) {
    for (const auto& [flags, level] : {std::pair{FileFlags::BATCH_COMPRESS, 1}, {FileFlags::NONE, 0}, {FileFlags::NONE, 1}}) {
        Writer<Layout> writer(Layout({{"x", ColumnType::INT32}, {"other", ColumnType::DOUBLE}}));
        ASSERT_TRUE(writer.open(file_, true, level, 64, flags)) << writer.getErrorMsg();
        for (int r = 0; r < 2500; ++r) {
            writer.row().set<int32_t>(0, r);
            writer.writeRow();
            if (r % 1000 == 999) writer.flush();
        }
        writer.close();
        const Bytes today = readFile(file_), old = asFileOf1_5(today);
        writeFile(file_, old);
        const size_t footer = footerOf(file_).encodedSize();
        for (const bool crashed : {false, true}) {
            for (const Bytes& closed : {old, today}) {
                const Bytes good = crashed ? truncate(closed, closed.size() - footer) : closed;
                for (size_t at = 15; at < 20; ++at) {   // level, flags, column count
                    for (unsigned bit = 0; bit < 8; ++bit) {
                        SCOPED_TRACE("level " + std::to_string(level) + (crashed ? " crashed" : " closed") + " byte " +
                                     std::to_string(at) + " bit " + std::to_string(bit));
                        const Bytes bad = flipBit(good, at, bit);
                        writeFile(file_, bad);
                        if (run("--in-place") != 0) {
                            ASSERT_EQ(readFile(file_), bad) << report_;
                            ASSERT_TRUE(reports("not modified") || reports("Invalid BCSV header")) << report_;
                            continue;
                        }
                        ASSERT_EQ(&closed == &today, false) << "the header checksum was not looked at";
                        ASSERT_TRUE(reports("\"rows_recovered\": 2500,")) << report_;
                        const bool noIndex = at == 16 && bit == 1;   // NO_FILE_INDEX: the rows stay, the index goes
                        ASSERT_EQ(readFile(file_).size(), good.size() + (crashed ? footer : 0) - (noIndex ? 3 * 16 : 0));
                    }
                }
            }
        }
    }
}

std::string recordedText(int row) {
    std::string text(row == 1199 ? 20000 : row % 20, ' ');
    for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char>('a' + (i * i + static_cast<size_t>(row)) % 23);
    return text;
}

/// Three packets, the last row is much larger than all others.
void writeRecording(const fs::path& file, FileFlags flags, size_t level) {
    Writer<Layout> writer(Layout({{"x", ColumnType::INT32}, {"text", ColumnType::STRING}}));
    ASSERT_TRUE(writer.open(file, true, level, 64, flags)) << writer.getErrorMsg();
    for (int r = 0; r < 1200; ++r) {
        writer.row().set<int32_t>(0, r);
        writer.row().set(1, recordedText(r));
        writer.writeRow();
        if (r % 500 == 499 && !detail::hasFlag(flags, FileFlags::STREAM_MODE)) writer.flush();
    }
    writer.close();
}

const std::pair<FileFlags, size_t> RECORDINGS[] = {
    {FileFlags::BATCH_COMPRESS, 1}, {FileFlags::NONE, 0}, {FileFlags::NONE, 1}, {FileFlags::STREAM_MODE, 0}, {FileFlags::STREAM_MODE, 1}};

// The owner's rule: a file that ends early is a normal case. No option is needed to repair it.
TEST_F(Repair, AnInterruptedRecordingIsRepairedInPlace) {
    for (const auto& [flags, level] : RECORDINGS) {
        ASSERT_NO_FATAL_FAILURE(writeRecording(file_, flags, level));
        const Bytes full = readFile(file_);
        const bool stream = flags == FileFlags::STREAM_MODE;
        const size_t start = headerChecksumOffset(full) + 4;
        const size_t end = stream ? full.size() : full.size() - footerOf(file_).encodedSize();
        for (int i = 0; i <= 60; ++i) {   // evenly over the file, then inside its last bytes
            const size_t cut = i < 40 ? start + (end - start) * static_cast<size_t>(i) / 40 : full.size() - static_cast<size_t>(i - 39) * 7;
            for (const size_t zeros : {0u, 4096u}) {
                SCOPED_TRACE("flags " + std::to_string(static_cast<unsigned>(flags)) + " level " + std::to_string(level) + " cut at " +
                             std::to_string(cut) + " of " + std::to_string(full.size()) + ", zeros " + std::to_string(zeros));
                Bytes bad = truncate(full, cut);
                bad.resize(cut + zeros);
                writeFile(file_, bad);
                const int status = run("--in-place");
                if (reports("\"rows_recovered\": 0,") && cut > start + sizeof(PacketHeader)) {
                    ASSERT_EQ(status, 1) << report_;   // then the header is suspect
                    ASSERT_EQ(readFile(file_), bad);
                    continue;
                }
                ASSERT_EQ(status, 0) << report_;
                Reader<Layout> reader;
                ASSERT_TRUE(reader.open(file_)) << reader.getErrorMsg();
                int rows = 0;
                for (; reader.readNext(); ++rows) ASSERT_EQ(reader.row().get<std::string>(1), recordedText(rows));
                ASSERT_TRUE(reports("\"rows_recovered\": " + std::to_string(rows) + ",")) << report_;
                ASSERT_EQ(reader.hasFooter(), !stream);
                ASSERT_TRUE(rows == 1200 || cut < end) << rows;
            }
        }
    }
}

// The same file, but the length in the middle is damaged, so that a row or packet seems to be cut.
TEST_F(Repair, DamageIsNotTakenForAnInterruption) {
    for (const auto& [flags, level] : RECORDINGS) {
        SCOPED_TRACE("flags " + std::to_string(static_cast<unsigned>(flags)) + " level " + std::to_string(level));
        ASSERT_NO_FATAL_FAILURE(writeRecording(file_, flags, level));
        const Bytes full = readFile(file_);
        const size_t start = headerChecksumOffset(full) + 4;
        size_t length = start, end = full.size();
        if (flags == FileFlags::STREAM_MODE) {
            for (int r = 0; r < 600; ++r) length += 1 + (full[length] >> 3) + 4;   // rows below 32 bytes
        } else {
            length = footerOf(file_).packetIndex()[1].byte_offset + sizeof(PacketHeader) + (flags == FileFlags::BATCH_COMPRESS ? 4 : 0);
            end -= footerOf(file_).encodedSize();
        }
        // 2^20 or more, behind which the file ends
        const Bytes bad = flags == FileFlags::BATCH_COMPRESS ? flipBit(truncate(full, end), length + 2, 5)
                                                             : storeLE(truncate(full, end), length, 4, (uint64_t{1} << 23) | 3);
        writeFile(file_, bad);
        EXPECT_EQ(run("--in-place"), 1) << report_;
        EXPECT_TRUE(reports("an unknown number of rows")) << report_;
        EXPECT_FALSE(reports("\"rows_recovered\": 0,")) << report_;
        EXPECT_EQ(readFile(file_), bad);
    }
}

// The zero bytes at the end of a zero-order-hold file are rows. Without its flag nobody can tell.
TEST_F(Repair, RepeatsAreNotDroppedIfTheHeaderLostTheFlag) {
    for (const auto& [flags, level] : RECORDINGS) {
        if (flags == FileFlags::BATCH_COMPRESS) continue;   // has them inside a block
        SCOPED_TRACE("flags " + std::to_string(static_cast<unsigned>(flags)) + " level " + std::to_string(level));
        WriterZoH<Layout> writer(Layout({{"x", ColumnType::INT32}}));
        ASSERT_TRUE(writer.open(file_, true, level, 64, flags)) << writer.getErrorMsg();
        for (int r = 0; r < 500; ++r) {
            writer.row().set<int32_t>(0, std::min(r, 300) + 0x01010101);
            writer.writeRow();
        }
        writer.close();
        const Bytes closed = readFile(file_);
        const size_t tail = flags == FileFlags::STREAM_MODE ? 0 : 5 + 8 + footerOf(file_).encodedSize();   // end marker, checksum, footer
        const Bytes good = asFileOf1_5(truncate(closed, closed.size() - tail)), bad = flipBit(good, 16, 0);
        ASSERT_EQ(loadLE(good, good.size() - 8, 8), 0u) << "repeats at the end";
        writeFile(file_, bad);
        EXPECT_EQ(run("--in-place"), 1) << report_;
        EXPECT_EQ(readFile(file_), bad);
        writeFile(file_, good);
        EXPECT_EQ(run("--in-place"), 0) << report_;
        EXPECT_TRUE(reports("\"rows_recovered\": 500,")) << report_;
    }
}

TEST_F(Repair, SaysThatTheHeaderIsDamaged) {
    ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, {}));
    const Bytes good = readFile(file_);
    // HEADER_METADATA: with a right checksum, as if it had none. The packets seem to start earlier.
    writeFile(file_, withHeaderChecksum(flipBit(good, 17, 0)));
    EXPECT_EQ(run("-o " + quoted(copy_)), 1);
    EXPECT_TRUE(reports("The file header is damaged: it ends at offset")) << report_;
    // STREAM_MODE
    writeFile(file_, withHeaderChecksum(flipBit(good, 16, 2)));
    EXPECT_EQ(run("-o " + quoted(copy_)), 1);
    EXPECT_TRUE(reports("The file header is damaged: it says that this is a stream file")) << report_;
}

TEST_F(Repair, RowsBehindADamagedHeaderCanBeSaved) {
    for (const FileFlags flags : {FileFlags::BATCH_COMPRESS, FileFlags::NONE, FileFlags::STREAM_MODE}) {
        const bool stream = flags == FileFlags::STREAM_MODE;
        ASSERT_NO_FATAL_FAILURE(writeFileWithRows(file_, 2500, stream ? Metadata() : rowsOk(2500), flags));
        const Bytes good = readFile(file_);
        const size_t end = headerChecksumOffset(good);
        struct Damage { size_t at; bool metadataLost; };
        for (const Damage damage : {Damage{5, false}, Damage{end - 10, true}, Damage{end + 1, false}}) {   // creation time, metadata, checksum
            SCOPED_TRACE(std::to_string(static_cast<unsigned>(flags)) + " byte " + std::to_string(damage.at));
            const Bytes bad = flipBit(good, damage.at, 1);
            writeFile(file_, bad);
            Reader<Layout> reader;
            EXPECT_FALSE(reader.open(file_));
            EXPECT_NE(reader.getErrorMsg().find("Header checksum failed"), std::string::npos) << reader.getErrorMsg();

            fs::remove(copy_);
            EXPECT_EQ(run("-o " + quoted(copy_)), 1);
            EXPECT_TRUE(reports("--ignore-header-checksum")) << report_;
            EXPECT_FALSE(fs::exists(copy_));
            EXPECT_EQ(runTool("bcsvRepair", "-i " + quoted(file_) + " --in-place --backup --ignore-header-checksum"), 2);

            EXPECT_EQ(run("--ignore-header-checksum -o " + quoted(copy_)), 0) << report_;
            EXPECT_TRUE(reports("THE FILE HEADER IS DAMAGED")) << report_;
            EXPECT_EQ(reports("The metadata in the header is damaged"), damage.metadataLost) << report_;
            EXPECT_EQ(readFile(file_), bad);
            ASSERT_TRUE(reader.open(copy_)) << reader.getErrorMsg();
            EXPECT_EQ(countRows(reader), 2500);
            EXPECT_EQ(reader.headerMetadata().size(), damage.metadataLost ? 0u : 1u);
            reader.close();
            if (stream) continue;
            ReaderDirectAccess<Layout> direct;
            ASSERT_TRUE(direct.open(copy_)) << direct.getErrorMsg();
            EXPECT_EQ(textOf(direct.footerMetadata()), textOf(rowsOk(2500)));
            ASSERT_TRUE(direct.read(2499)) << direct.getErrorMsg();
            EXPECT_EQ(direct.row().get<int32_t>(0), 2499);
        }
    }
}

TEST(Validate, CreationTimesOfAnySize) {
    const ScopedTempDir dir("validate_time");
    const fs::path file = dir.path() / "a.bcsv", text = dir.path() / "output.txt";
    const std::pair<uint64_t, std::string> cases[] = {
        {0, "(not set)"}, {1, "1970-01-01 00:00:01 UTC"}, {9300000000, "2264-09-14 21:20:00 UTC"},
        {10413792000, "2300-01-01 00:00:00 UTC"}, {253402300799, "9999-12-31 23:59:59 UTC"}, {253402300800, "253402300800 (out of range)"},
        {UINT64_MAX, "18446744073709551615 (out of range)"}};
    for (const auto& [time, expected] : cases) {
        Writer<Layout> writer(Layout({{"x", ColumnType::INT32}}));
        writer.setCreationTime(time);
        ASSERT_TRUE(writer.open(file, true)) << writer.getErrorMsg();
        writer.close();
        EXPECT_EQ(runTool("bcsvValidate", quoted(file) + " --json", text), 0);
        const Bytes bytes = readFile(text);
        EXPECT_NE(std::string(bytes.begin(), bytes.end()).find("\"creation_time_str\": \"" + expected + "\""), std::string::npos)
            << expected << ": " << std::string(bytes.begin(), bytes.end());
    }
}
#endif

} // namespace
