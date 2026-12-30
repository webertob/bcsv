/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file convert_tool_test.cpp  bcsvConvert: its options, report and exit codes. convertFile() has its own tests. */

#include "compat/row_text.hpp"
#include "support/corruption.hpp"
#include "support/run_program.hpp"
#include "test_temp_utils.h"

#include <bcsv/bcsv.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef BCSV_TOOL_DIR

namespace {

namespace fs = std::filesystem;
using namespace bcsv;
using namespace bcsv_test::corrupt;
using bcsv_test::quoted;

/// Three packets of 64 KiB and some rows.
constexpr int ROWS = 20000;

void write(const fs::path& file, ColumnType number = ColumnType::FLOAT, bool metadata = false, int rows = ROWS) {
    Writer<Layout> writer(Layout({{"n", ColumnType::INT32}, {"text", ColumnType::STRING}, {"x", number}}));
    if (metadata) {
        Metadata header, footer;
        header.set("operator", std::string("a"));
        header.set("run", std::string("7"));
        footer.set("result", std::string("ok"));
        writer.setMetadata(header);
        writer.setFooterMetadata(footer);
    }
    ASSERT_TRUE(writer.open(file, true, 1, 64, FileFlags::BATCH_COMPRESS)) << writer.getErrorMsg();
    for (int r = 0; r < rows; ++r) {
        writer.row().set(0, static_cast<int32_t>(r));
        writer.row().set(1, "row " + std::to_string(r * 7919 % 1009));
        if (number == ColumnType::FLOAT) writer.row().set(2, static_cast<float>(r % 100));
        else                             writer.row().set(2, float16(static_cast<float>(r % 100)));
        writer.writeRow();
    }
    writer.close();
}

std::vector<std::string> rowsOf(const fs::path& file) {
    std::vector<std::string> rows;
    Reader<Layout> reader;
    EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
    while (reader.readNext()) rows.push_back(bcsv_test::rowText(reader.row()));
    return rows;
}

/// What the header of a file says, and its metadata.
struct Facts {
    FileHeader header;
    Metadata   header_metadata, footer_metadata;
    bool       footer = false;

    explicit Facts(const fs::path& file) {
        Reader<Layout> reader;
        EXPECT_TRUE(reader.open(file)) << reader.getErrorMsg();
        header = reader.fileHeader();
        footer = reader.hasFooter();
        header_metadata = reader.headerMetadata();
        footer_metadata = reader.footerMetadata();
    }
    RowCodecId  rowCodec() const { return resolveRowCodecId(header.getFlags()); }
    FileCodecId fileCodec() const { return resolveFileCodecId(header.getCompressionLevel(), header.getFlags()); }
};

std::string textOfValue(const Metadata& metadata, const std::string& key) {
    const MetadataValue* value = metadata.find(key);
    if (!value) return "(absent)";
    if (const auto* text = std::get_if<std::string>(value)) return *text;
    if (const auto* json = std::get_if<Json>(value)) return "json " + json->text;
    return "(other type)";
}

class ConvertTool : public ::testing::Test {
protected:
    const bcsv_test::ScopedTempDir dir_{"convert_tool"};
    const fs::path in_ = dir_.path() / "in.bcsv", out_ = dir_.path() / "out.bcsv", report_ = dir_.path() / "report";

    int convert(const std::string& args) {
        fs::remove(report_);
        return bcsv_test::runTool("bcsvConvert", args, report_);
    }
    std::string report() const {
        const Bytes bytes = readFile(report_);
        return std::string(bytes.begin(), bytes.end());
    }
    bool reports(const std::string& text) const { return report().find(text) != std::string::npos; }
    std::string inOut() const { return quoted(in_) + " " + quoted(out_); }
    size_t filesInDirectory() const {
        return static_cast<size_t>(std::distance(fs::directory_iterator(dir_.path()), fs::directory_iterator()));
    }
};

TEST_F(ConvertTool, ArgumentErrorsChangeNothing) {
    write(in_);
    const Bytes good = readFile(in_);
    const std::vector<std::string> wrong = {
        "", quoted(in_), inOut() + " --in-place", quoted(in_) + " --in-place --salvage",
        inOut() + " --to 1.4", inOut() + " --row-codec none", inOut() + " --file-codec none",
        inOut() + " --block-size big", inOut() + " --metadata novalue", inOut() + " --footer-metadata-json =1",
        inOut() + " --metadata bcsv.unknown=1"};
    for (const std::string& args : wrong) EXPECT_EQ(convert(args), 2) << args;
    EXPECT_EQ(convert("--help"), 0);
    EXPECT_TRUE(reports("--remove-metadata"));
    EXPECT_TRUE(readFile(in_) == good);
    EXPECT_FALSE(fs::exists(out_));
}

TEST_F(ConvertTool, WithoutOptionsTheFileIsCopied) {
    write(in_, ColumnType::FLOAT, true);
    ASSERT_EQ(convert(inOut()), 0);
    EXPECT_TRUE(readFile(out_) == readFile(in_));
    EXPECT_TRUE(reports(std::to_string(ROWS) + " rows, data copied")) << report();

    EXPECT_EQ(convert(inOut()), 1) << "the output exists";
    EXPECT_EQ(convert(inOut() + " --overwrite"), 0);
    EXPECT_EQ(convert(quoted(in_) + " " + quoted(in_) + " --overwrite"), 1) << "the output is the input";
    EXPECT_EQ(convert(quoted(dir_.path() / "none.bcsv") + " " + quoted(out_) + " --overwrite"), 1);
    EXPECT_EQ(convert(quoted(dir_.path() / "none.bcsv") + " --in-place"), 1);
    EXPECT_EQ(filesInDirectory(), 3u);
}

TEST_F(ConvertTool, CodecOptions) {
    write(in_);
    ASSERT_EQ(convert(inOut() + " --row-codec delta_sparse --file-codec packet_zstd_batch"
                                " --compression-level 5 --block-size 128 --json"), 0);
    const Facts out(out_);
    EXPECT_EQ(out.rowCodec(), RowCodecId::DELTA003);
    EXPECT_EQ(out.fileCodec(), FileCodecId::PACKET_ZSTD_BATCH_001);
    EXPECT_EQ(out.header.getCompressionLevel(), 5);
    EXPECT_EQ(out.header.getPacketSize(), 128u * 1024);
    EXPECT_EQ(rowsOf(out_), rowsOf(in_));
    EXPECT_TRUE(reports("\"rows\": " + std::to_string(ROWS) + ",")) << report();
    EXPECT_TRUE(reports("\"packets_copied\": false"));
    EXPECT_TRUE(reports("\"row codec: delta -> delta_sparse\""));
    EXPECT_TRUE(reports("\"packet size: 65536 -> 131072\""));

    // The values that convertFile() refuses
    for (const char* args : {" --compression-level 0", " --block-size 1", " --drop-metadata", " --widen-floats"}) {
        EXPECT_EQ(convert(inOut() + " --overwrite" + args), 1) << args;
    }
}

TEST_F(ConvertTool, DowngradeNamesWhatChanges) {
    write(in_, ColumnType::FLOAT16, true);
    EXPECT_EQ(convert(inOut() + " --to 1.5"), 1);
    EXPECT_EQ(convert(inOut() + " --to 1.5 --drop-metadata"), 1);
    EXPECT_EQ(convert(inOut() + " --to 1.5 --widen-floats"), 1);
    EXPECT_FALSE(fs::exists(out_));

    ASSERT_EQ(convert(inOut() + " --to 1.5 --drop-metadata --widen-floats"), 0);
    const Bytes out = readFile(out_);
    EXPECT_EQ(std::string(out.begin(), out.begin() + 4), "BCSV");
    EXPECT_EQ(loadLE(out, 12, 3), 0x000501u);
    for (const char* change : {"file version: 1.6.0 -> 1.5.0", "metadata left out: operator", "metadata left out: run",
                               "metadata left out: result", "column stored as float: x (float16)"}) {
        EXPECT_TRUE(reports(change)) << change << "\n" << report();
    }
}

TEST_F(ConvertTool, MetadataOptionsEditSinglePairs) {
    write(in_, ColumnType::FLOAT, true);
    ASSERT_EQ(convert(inOut() + " --metadata site=lab=2 --metadata-json limits=[1,2]"
                                " --footer-metadata result=bad --footer-metadata-json count=3"
                                " --remove-metadata operator --remove-metadata none"), 0);
    const Facts out(out_);
    EXPECT_EQ(textOfValue(out.header_metadata, "operator"), "(absent)");
    EXPECT_EQ(textOfValue(out.header_metadata, "run"), "7");
    EXPECT_EQ(textOfValue(out.header_metadata, "site"), "lab=2");
    EXPECT_EQ(textOfValue(out.header_metadata, "limits"), "json [1,2]");
    EXPECT_EQ(textOfValue(out.footer_metadata, "result"), "bad");
    EXPECT_EQ(textOfValue(out.footer_metadata, "count"), "json 3");
    EXPECT_TRUE(reports("header metadata: replaced"));
    EXPECT_EQ(rowsOf(out_), rowsOf(in_));

    // A key is in the header or in the footer. Removed first, it can move.
    EXPECT_EQ(convert(inOut() + " --overwrite --metadata result=1"), 1);
    ASSERT_EQ(convert(inOut() + " --overwrite --remove-metadata result --metadata result=1"), 0);
    const Facts moved(out_);
    EXPECT_EQ(textOfValue(moved.header_metadata, "result"), "1");
    EXPECT_TRUE(moved.footer_metadata.empty());

    // Without any pair left, 1.5 needs no option
    ASSERT_EQ(convert(inOut() + " --overwrite --to 1.5 --remove-metadata operator"
                                " --remove-metadata run --remove-metadata result"), 0);
    EXPECT_EQ(rowsOf(out_), rowsOf(in_));
}

TEST_F(ConvertTool, InPlace) {
    write(in_);
    const auto rows = rowsOf(in_);
#ifndef _WIN32
    const fs::perms mode = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;
    fs::permissions(in_, mode);
    const fs::path link = dir_.path() / "link.bcsv";
    fs::create_symlink(in_, link);
    ASSERT_EQ(convert(quoted(link) + " --in-place --file-codec packet"), 0);
    EXPECT_TRUE(fs::is_symlink(link));
    EXPECT_EQ(fs::status(in_).permissions(), mode);
    EXPECT_EQ(Facts(in_).fileCodec(), FileCodecId::PACKET_001);
    fs::remove(link);

    write(out_);
    fs::permissions(out_, mode);
    ASSERT_EQ(convert(inOut() + " --overwrite"), 0);
    EXPECT_EQ(fs::status(out_).permissions(), mode);
    fs::remove(out_);
#endif
    ASSERT_EQ(convert(quoted(in_) + " --in-place --to 1.5"), 0);
    EXPECT_EQ(Facts(in_).header.versionString(), "1.5.0");
    EXPECT_EQ(rowsOf(in_), rows);
    EXPECT_EQ(filesInDirectory(), 2u) << "input and report";

    const Bytes good = readFile(in_);
    EXPECT_EQ(convert(quoted(in_) + " --in-place --drop-metadata"), 1);
    EXPECT_TRUE(readFile(in_) == good);
    EXPECT_EQ(filesInDirectory(), 2u);
}

TEST_F(ConvertTool, InterruptedInputNeedsNoOption) {
    write(in_);
    const Bytes good = readFile(in_);
    const auto rows = rowsOf(in_);
    const size_t header = Facts(in_).header.headerSize();
    size_t converted = 0;
    for (size_t length = header; length < good.size(); length += 997) {
        SCOPED_TRACE(length);
        writeFile(in_, truncate(good, length));
        ASSERT_EQ(convert(inOut() + " --overwrite"), 0);
        const auto found = rowsOf(out_);
        ASSERT_LE(found.size(), rows.size());
        EXPECT_TRUE(std::equal(found.begin(), found.end(), rows.begin()));
        EXPECT_TRUE(Facts(out_).footer);
        converted = found.size();
    }
    EXPECT_GT(converted, 0u);
    EXPECT_TRUE(reports("the input has no valid footer")) << report();
}

TEST_F(ConvertTool, DamagedInputNeedsSalvage) {
    write(in_);
    const Bytes good = readFile(in_);
    const auto rows = rowsOf(in_);
    size_t salvaged = 0;
    for (size_t offset = 0; offset < good.size(); offset += 509) {
        SCOPED_TRACE(offset);
        writeFile(in_, flipBit(good, offset, offset % 8));
        fs::remove(out_);
        ASSERT_EQ(convert(inOut()), 1);
        ASSERT_FALSE(fs::exists(out_));
        if (convert(inOut() + " --salvage") != 0) continue;   // a damaged header
        const auto found = rowsOf(out_);
        ASSERT_LE(found.size(), rows.size());
        EXPECT_TRUE(std::equal(found.begin(), found.end(), rows.begin()));
        EXPECT_TRUE(reports("from the first damage on")) << report();
        salvaged = std::max(salvaged, found.size());
    }
    EXPECT_GT(salvaged, 0u);
}

#ifndef _WIN32
/// Kills the tool later and later, until it finishes first.
TEST_F(ConvertTool, KillingItLeavesTheSourceWhole) {
    write(in_, ColumnType::FLOAT, false, 10 * ROWS);
    const Bytes good = readFile(in_);
    ASSERT_EQ(convert(inOut() + " --file-codec packet"), 0);
    const Bytes converted = readFile(out_);
    fs::remove(out_);
    const std::string tool = bcsv_test::toolPath("bcsvConvert").string();

    for (const bool in_place : {false, true}) {
        const std::string target = in_place ? "--in-place" : out_.string();
        bool finished = false;
        for (std::chrono::microseconds delay{500}; !finished; delay += delay / 2) {
            SCOPED_TRACE(target + " " + std::to_string(delay.count()));
            writeFile(in_, good);
            fs::remove(out_);
            const pid_t child = ::fork();
            ASSERT_GE(child, 0);
            if (child == 0) {
                ::dup2(::open("/dev/null", O_WRONLY), STDOUT_FILENO);
                ::execl(tool.c_str(), tool.c_str(), in_.c_str(), target.c_str(), "--file-codec", "packet",
                        static_cast<char*>(nullptr));
                ::_exit(127);
            }
            std::this_thread::sleep_for(delay);
            ::kill(child, SIGKILL);
            int status = 0;
            ASSERT_EQ(::waitpid(child, &status, 0), child);
            finished = WIFEXITED(status);
            if (finished) {
                ASSERT_EQ(WEXITSTATUS(status), 0);
            }

            const Bytes source = readFile(in_);
            if (in_place) {
                EXPECT_TRUE(source == good || source == converted);
            } else {
                EXPECT_TRUE(source == good);
                EXPECT_TRUE(!fs::exists(out_) || readFile(out_) == converted);
            }
        }
    }
}
#endif

}  // namespace

#endif  // BCSV_TOOL_DIR
