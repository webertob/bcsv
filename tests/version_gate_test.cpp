/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file version_gate_test.cpp
 * @brief Regression tests for the file-format version rules (VERSIONING.md
 *        section "File Format Versioning").
 *
 * Rule A — major must match exactly.
 * Rule B — minor is backward compatible only: a reader opens a file whose
 *          minor is <= its own and refuses anything newer.
 * Rule C — patch is compatible in both directions.
 *
 * A MINOR may add a header section *because* every reader built before the bump
 * refuses the file outright, instead of parsing the familiar prefix and then
 * reading packets from an offset the new section has moved.  The gate is the
 * reason that is safe, so it is tested here.
 *
 * Files start with the magic BCS1 since 1.6, before with BCSV; magic and version
 * must fit together. A closed file without 1.6 features differs from one of 1.5 in
 * nothing else, so stampAs1_5() makes one.
 *
 * The version fields sit at fixed offsets in the 24-byte header
 * (12 = major, 13 = minor, 14 = patch), so each case writes a real file and
 * patches one byte — no checksum covers the header, and the footer's offsets
 * are unaffected because the header's size does not change.
 */

#include <gtest/gtest.h>
#include <bcsv/bcsv.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>
#include "test_temp_utils.h"
#include "v16/support/corruption.hpp"

namespace {

namespace fs = std::filesystem;

constexpr std::streamoff kMagicEnd    = 3;    // '1' in BCS1, 'V' in BCSV
constexpr std::streamoff kFlagsOffset = 16;
constexpr std::streamoff kMajorOffset = 12;
constexpr std::streamoff kMinorOffset = 13;
constexpr std::streamoff kPatchOffset = 14;

class VersionGateTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = bcsv_test::unique_temp_dir(
            std::string("version_gate_") + info->name());
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    /// Write a two-row file at the library's own version stamp.
    fs::path writeFile(const std::string& name,
                       bcsv::FileFlags flags = bcsv::FileFlags::BATCH_COMPRESS |
                                               bcsv::FileFlags::DELTA_ENCODING) {
        bcsv::Layout layout({"id", "value"},
                            {bcsv::ColumnType::INT64, bcsv::ColumnType::DOUBLE});
        fs::path path = dir_ / name;
        bcsv::Writer<bcsv::Layout> writer(layout);
        EXPECT_TRUE(writer.open(path, true, 1, 64, flags)) << writer.getErrorMsg();
        for (int64_t i = 0; i < 2; ++i) {
            writer.row().set<int64_t>(0, i);
            writer.row().set<double>(1, 1.5 * static_cast<double>(i));
            writer.writeRow();
        }
        writer.close();
        return path;
    }

    static void patchByte(const fs::path& path, std::streamoff offset, uint8_t value) {
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(f.is_open());
        f.seekp(offset);
        f.write(reinterpret_cast<const char*>(&value), 1);
        ASSERT_TRUE(f.good());
    }

    static void stampAs1_5(const fs::path& path) {
        patchByte(path, kMagicEnd, 'V');
        patchByte(path, kMinorOffset, 5);
    }

    static uint16_t storedFlags(const fs::path& path) {
        uint16_t flags = 0;
        std::ifstream f(path, std::ios::binary);
        f.seekg(kFlagsOffset);
        f.read(reinterpret_cast<char*>(&flags), sizeof(flags));
        EXPECT_TRUE(f.good());
        return flags;
    }

    static void storeFlags(const fs::path& path, uint16_t flags) {
        patchByte(path, kFlagsOffset, static_cast<uint8_t>(flags & 0xFF));
        patchByte(path, kFlagsOffset + 1, static_cast<uint8_t>(flags >> 8));
    }

    /// Open and read both rows back, asserting the payload survived.
    static void expectReadsBack(const fs::path& path) {
        bcsv::Reader<bcsv::Layout> reader;
        ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
        for (int64_t i = 0; i < 2; ++i) {
            ASSERT_TRUE(reader.readNext());
            EXPECT_EQ(reader.row().get<int64_t>(0), i);
            EXPECT_DOUBLE_EQ(reader.row().get<double>(1), 1.5 * static_cast<double>(i));
        }
        EXPECT_FALSE(reader.readNext());
        reader.close();
    }

    static void expectRefused(const fs::path& path, const std::string& reason) {
        bcsv::Reader<bcsv::Layout> reader;
        EXPECT_FALSE(reader.open(path));
        EXPECT_NE(reader.getErrorMsg().find(reason), std::string::npos)
            << "unexpected error: " << reader.getErrorMsg();
    }

    static void expectRefusedAsIncompatible(const fs::path& path) {
        expectRefused(path, "Incompatible file version");
    }

    fs::path dir_;
};

// ── Rule B: a newer minor is refused, and refused before any packet is read ──

TEST_F(VersionGateTest, NewerMinorIsRefused) {
    ASSERT_LT(bcsv::version::MINOR, 255) << "minor cannot be incremented in a uint8";
    fs::path path = writeFile("newer_minor.bcsv");
    patchByte(path, kMinorOffset, static_cast<uint8_t>(bcsv::version::MINOR + 1));
    expectRefusedAsIncompatible(path);
}

// Bits 5-15 mean nothing in a file of 1.5, whose writers up to 1.5.26 stored whatever
// the caller passed; in a file of 1.6 an unknown bit is damage.
TEST_F(VersionGateTest, UnknownFlagBitsAreIgnoredIn1_5AndRefusedIn1_6) {
    fs::path path = writeFile("unknown_flag.bcsv");
    const uint16_t good = storedFlags(path);
    for (int bit = 5; bit < 16; ++bit) {
        storeFlags(path, static_cast<uint16_t>(good | (1u << bit)));
        expectRefused(path, "Invalid file flags");
    }

    stampAs1_5(path);
    storeFlags(path, static_cast<uint16_t>(good | 0xFFE0));
    expectReadsBack(path);
    bcsv::Reader<bcsv::Layout> reader;
    ASSERT_TRUE(reader.open(path)) << reader.getErrorMsg();
    EXPECT_EQ(static_cast<uint16_t>(reader.fileFlags()), good);
}

TEST_F(VersionGateTest, TwoRowCodecs) {
    fs::path path = writeFile("two_codecs.bcsv");
    storeFlags(path, static_cast<uint16_t>(storedFlags(path) | 0x0001));   // DELTA_ENCODING is set already
    expectRefused(path, "more than one row codec");
    stampAs1_5(path);   // there DELTA_ENCODING wins
    expectReadsBack(path);
}

TEST_F(VersionGateTest, OlderMinorIsAccepted) {
    fs::path path = writeFile("older_minor.bcsv");
    stampAs1_5(path);
    expectReadsBack(path);
}

TEST_F(VersionGateTest, MagicAndVersionMustFit) {
    fs::path path = writeFile("magic.bcsv");
    EXPECT_EQ(bcsv_test::corrupt::loadLE(bcsv_test::corrupt::readFile(path), 0, 4), bcsv::BCSV_MAGIC_1_6);
    struct Case { char magicEnd; int major, minor; const char* version; };
    for (const Case& c : {Case{'1', 1, 5, "1.5"}, Case{'1', 1, 0, "1.0"}, Case{'1', 0, 9, "0.9"},
                          Case{'V', 1, 6, "1.6"}, Case{'V', 1, 7, "1.7"}, Case{'V', 2, 0, "2.0"}, Case{'V', 0, 9, "0.9"}}) {
        patchByte(path, kMagicEnd, static_cast<uint8_t>(c.magicEnd));
        patchByte(path, kMajorOffset, static_cast<uint8_t>(c.major));
        patchByte(path, kMinorOffset, static_cast<uint8_t>(c.minor));
        expectRefused(path, std::string("Damaged BCSV header: the magic number BCS") + c.magicEnd +
                                " does not fit version " + c.version);
    }
}

// ── The gate comes before everything whose meaning may have changed ─────────

/// Every kind of C++ reader names the file's version and says what to do.
template<typename ReaderT>
void expectNamesVersion(const fs::path& path, const std::string& version, const std::string& advice) {
    ReaderT reader;
    EXPECT_FALSE(reader.open(path));
    EXPECT_FALSE(reader.isOpen());
    const std::string& msg = reader.getErrorMsg();
    EXPECT_EQ(msg.rfind("Error: Incompatible file version: " + version + " (Expected: ", 0), 0u) << msg;
    EXPECT_NE(msg.find(advice), std::string::npos) << msg;
}

void expectAllReadersNameVersion(const fs::path& path, const std::string& version,
                                 const std::string& advice) {
    using OtherLayout = bcsv::LayoutStatic<bool>;   // also not the columns of the file
    using SameLayout  = bcsv::LayoutStatic<int64_t, double>;
    expectNamesVersion<bcsv::Reader<bcsv::Layout>>(path, version, advice);
    expectNamesVersion<bcsv::ReaderDirectAccess<bcsv::Layout>>(path, version, advice);
    expectNamesVersion<bcsv::Reader<OtherLayout>>(path, version, advice);
    expectNamesVersion<bcsv::ReaderDirectAccess<OtherLayout>>(path, version, advice);
    expectNamesVersion<bcsv::Reader<SameLayout>>(path, version, advice);
    bcsv::ReaderDirectAccess<bcsv::Layout> rebuild;
    EXPECT_FALSE(rebuild.open(path, true));
    EXPECT_NE(rebuild.getErrorMsg().find("Incompatible file version"), std::string::npos);
}

// Up to 1.5.26 the schema was parsed first: a file of another version ended in
// "Column count mismatch", "Invalid column type" or "Invalid packet size".
TEST_F(VersionGateTest, NewerFileIsRefusedWhateverFollowsTheVersion) {
    const std::string next = std::to_string(bcsv::version::MAJOR) + "." +
                             std::to_string(bcsv::version::MINOR + 1);
    fs::path path = writeFile("newer.bcsv");
    patchByte(path, kMinorOffset, static_cast<uint8_t>(bcsv::version::MINOR + 1));
    patchByte(path, kPatchOffset, 0);
    expectAllReadersNameVersion(path, next, "upgrade bcsv to " + next + " or later");

    // Nothing behind the version may be interpreted, nor even be there.
    for (std::streamoff at = 15; at < 40; ++at) patchByte(path, at, 0xFF);
    expectAllReadersNameVersion(path, next, "upgrade bcsv");
    fs::resize_file(path, 24);
    expectAllReadersNameVersion(path, next, "upgrade bcsv");
}

TEST_F(VersionGateTest, OtherMajorSaysWhichVersionToUse) {
    fs::path path = writeFile("major.bcsv");
    patchByte(path, kMajorOffset, 2);
    patchByte(path, kMinorOffset, 0);
    expectAllReadersNameVersion(path, "2.0", "upgrade bcsv to 2.0 or later");
}

// The fixed header of releases 1.0 to 1.2 had no creation time. 1.5.26 took the
// column count for a part of it: such a file opened with a wrong layout and no
// rows, or gave errors like "Invalid column type (99)".
TEST_F(VersionGateTest, ShortHeaderOfTheFirstReleasesIsRefused) {
    const auto bytes = [](std::initializer_list<int> list) {
        std::string s;
        for (int b : list) s.push_back(static_cast<char>(b));
        return s + std::string(200, 'n');
    };
    const std::string files[] = {
        // 1.0.0: version, level, flags, 7 columns, their types (the first UINT8), name lengths
        bytes({'B','C','S','V', 1,0,1,0, 1,0, 7,0, 1,0,9,0, 7,0,2,0, 0x0b,0,9,0}),
        bytes({'B','C','S','V', 0,0,0,0, 1,0, 24,0, 1,0,2,0, 3,0,4,0, 5,0,6,0}),       // built without git
        // 1.2.0: the packet size follows the column count
        bytes({'B','C','S','V', 1,3,0,1, 5,0, 24,0, 0,0,1,0, 0,1,2,3, 4,5,6,7}),
        // One column, no rows: shorter than today's fixed header
        bytes({'B','C','S','V', 1,3,0,0, 4,0, 1,0, 0,0,1,0, 8,1,0,'a'}).substr(0, 20),
    };
    for (const std::string& content : files) {
        const fs::path path = dir_ / "old.bcsv";
        std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
        const auto check = [&]<typename ReaderT>() {
            ReaderT reader;
            EXPECT_FALSE(reader.open(path));
            const std::string& msg = reader.getErrorMsg();
            EXPECT_EQ(msg.rfind("Error: Incompatible file version: the file was written by a bcsv release from 1.0 to 1.2.", 0), 0u) << msg;
            EXPECT_NE(msg.find("not supported"), std::string::npos) << msg;
        };
        check.operator()<bcsv::Reader<bcsv::Layout>>();
        check.operator()<bcsv::ReaderDirectAccess<bcsv::Layout>>();
        check.operator()<bcsv::Reader<bcsv::LayoutStatic<int64_t, double>>>();
    }
}

// Builds without git stamped 1.0.3 into files with today's header: still read,
// whatever the creation time.
TEST_F(VersionGateTest, TodaysHeaderStampedAsAnOldVersionIsRead) {
    fs::path path = writeFile("stamped.bcsv");
    stampAs1_5(path);
    patchByte(path, kMinorOffset, 0);
    patchByte(path, kPatchOffset, 3);
    for (uint8_t low : {uint8_t{0}, uint8_t{1}, uint8_t{2}}) {
        patchByte(path, 4, low);
        expectReadsBack(path);
    }
    for (std::streamoff at = 4; at < 12; ++at) patchByte(path, at, 0);   // 0: unknown
    expectReadsBack(path);
}

// A file that is not BCSV at all is not called a newer version.
TEST_F(VersionGateTest, ForeignMagicIsStillInvalidMagic) {
    fs::path path = writeFile("foreign.bcsv");
    patchByte(path, 3, '2');
    patchByte(path, kMinorOffset, 99);
    bcsv::Reader<bcsv::Layout> reader;
    EXPECT_FALSE(reader.open(path));
    EXPECT_NE(reader.getErrorMsg().find("Invalid magic number"), std::string::npos) << reader.getErrorMsg();
}

// Bits this version does not define are not written: a later version may give
// them a meaning. 1.5.26 stored 0xE8 as 0xF8.
TEST_F(VersionGateTest, WriterDropsUndefinedFlagBits) {
    for (uint16_t passed : {uint16_t{0x00E8}, uint16_t{0xFFE8}, uint16_t{0xFFE2}, uint16_t{0xFFE4}}) {
        fs::path path = writeFile("flags.bcsv", static_cast<bcsv::FileFlags>(passed));
        const auto kept = static_cast<bcsv::FileFlags>(passed) & bcsv::detail::DEFINED_FILE_FLAGS;
        EXPECT_EQ(static_cast<bcsv::FileFlags>(storedFlags(path)),   // Delta: from the row codec
                  (kept & ~bcsv::ROW_CODEC_FLAGS_MASK) | bcsv::FileFlags::DELTA_ENCODING) << std::hex << passed;
        expectReadsBack(path);
    }
}

/// True if the enum has a name for V: compilers print "(bcsv::FileFlags)32" for a value without one.
template<bcsv::FileFlags V>
bool hasName() {
#ifdef _MSC_VER
    const std::string signature = __FUNCSIG__;
#else
    const std::string signature = __PRETTY_FUNCTION__;
#endif
    return signature.find("FileFlags)") == std::string::npos;
}

// A flag missing in the mask would be dropped by Writer::open() without a word.
TEST_F(VersionGateTest, MaskHoldsExactlyTheFlagsOfTheEnum) {
    [&]<size_t... Bit>(std::index_sequence<Bit...>) {
        ([&] {
            constexpr auto flag = static_cast<bcsv::FileFlags>(uint16_t{1} << Bit);
            EXPECT_EQ(hasName<flag>(), (bcsv::detail::DEFINED_FILE_FLAGS & flag) != bcsv::FileFlags::NONE)
                << "bit " << Bit << ": keep DEFINED_FILE_FLAGS in line with enum FileFlags";
        }(), ...);
    }(std::make_index_sequence<16>{});
    EXPECT_TRUE(hasName<bcsv::FileFlags::STREAM_MODE>());   // the detection itself works
}

// ── Rule A: major must match exactly ────────────────────────────────────────

TEST_F(VersionGateTest, NewerMajorIsRefused) {
    ASSERT_LT(bcsv::version::MAJOR, 255) << "major cannot be incremented in a uint8";
    fs::path path = writeFile("newer_major.bcsv");
    patchByte(path, kMajorOffset, static_cast<uint8_t>(bcsv::version::MAJOR + 1));
    expectRefusedAsIncompatible(path);
}

// ── Rule C: patch is compatible in both directions ──────────────────────────

TEST_F(VersionGateTest, NewerPatchIsAccepted) {
    ASSERT_LT(bcsv::version::PATCH, 255) << "patch cannot be incremented in a uint8";
    fs::path path = writeFile("newer_patch.bcsv");
    patchByte(path, kPatchOffset, static_cast<uint8_t>(bcsv::version::PATCH + 1));
    expectReadsBack(path);
}

TEST_F(VersionGateTest, OlderPatchIsAccepted) {
    fs::path path = writeFile("older_patch.bcsv");
    patchByte(path, kPatchOffset, 0);
    expectReadsBack(path);
}

}  // namespace
