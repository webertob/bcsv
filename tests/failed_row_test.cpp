/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file failed_row_test.cpp
 * @brief Readers and writers that are used on after a row failed.
 *
 * ZoH and Delta rows are coded against the row before, and streaming LZ4 blocks
 * against the bytes before. After a row that could not be decoded (or encoded)
 * that reference is unknown. Up to 1.5.26 the next call simply went on and
 * returned (or wrote) wrong values without an error. Now nothing is delivered
 * until a packet starts, where all codecs start anew.
 */

#include <gtest/gtest.h>
#include <bcsv/bcsv.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>
#include "test_temp_utils.h"

namespace {

namespace fs = std::filesystem;
using bcsv::FileFlags;

using StaticLayout = bcsv::LayoutStatic<int64_t, double, std::string, bool>;

const std::vector<std::string> kNames{"id", "x", "s", "b"};

template<typename LayoutT>
LayoutT makeLayout() {
    if constexpr (std::is_same_v<LayoutT, bcsv::Layout>) {
        return bcsv::Layout(kNames, {bcsv::ColumnType::INT64, bcsv::ColumnType::DOUBLE,
                                     bcsv::ColumnType::STRING, bcsv::ColumnType::BOOL});
    } else {
        return LayoutT({"id", "x", "s", "b"});
    }
}

// Every cell depends on the row number, and no two steps between rows are
// equal: a decoder that missed a row cannot arrive at a consistent row again.
int64_t     idOf(int64_t i) { return i * i * 37 + i; }
double      xOf(int64_t i)  { return static_cast<double>(i) * 1.25; }
std::string sOf(int64_t i)  { return "s" + std::to_string(i / 3); }
bool        bOf(int64_t i)  { return i % 5 == 0; }

template<typename RowT>
void fillRow(RowT& row, int64_t i) {
    if constexpr (requires { row.template set<0>(int64_t{}); }) {
        row.template set<0>(idOf(i));
        row.template set<1>(xOf(i));
        row.template set<2>(sOf(i));
        row.template set<3>(bOf(i));
    } else {
        row.set(0, idOf(i));
        row.set(1, xOf(i));
        row.set(2, sOf(i));
        row.set(3, bOf(i));
    }
}

/// The number of the row, or -1 if its cells are not those of any row.
template<typename RowT>
int64_t rowNumber(const RowT& row) {
    int64_t id; double x; std::string s; bool b;
    if constexpr (requires { row.template get<0>(); }) {
        id = row.template get<0>(); x = row.template get<1>();
        s  = std::string(row.template get<2>()); b = row.template get<3>();
    } else {
        id = row.template get<int64_t>(0); x = row.template get<double>(1);
        s  = row.template get<std::string>(2); b = row.template get<bool>(3);
    }
    if (!(x >= 0.0 && x < 1e6)) return -1;
    const int64_t i = static_cast<int64_t>(x / 1.25);
    return (idOf(i) == id && xOf(i) == x && sOf(i) == s && bOf(i) == b) ? i : -1;
}

struct FileCodecCase { const char* name; size_t level; FileFlags flags; };
const FileCodecCase kFileCodecs[] = {
    {"stream",           0, FileFlags::STREAM_MODE},
    {"stream_lz4",       1, FileFlags::STREAM_MODE},
    {"packet",           0, FileFlags::NONE},
    {"packet_lz4",       1, FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
    {"packet_lz4_batch", 1, FileFlags::BATCH_COMPRESS},
#ifdef BCSV_HAS_ZSTD
    {"packet_zstd_batch", 1, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
#endif
#endif
};
bool isStream(const FileCodecCase& c) { return (c.flags & FileFlags::STREAM_MODE) != FileFlags::NONE; }

constexpr int64_t kRows = 30;
constexpr int64_t kRowsPerPacket = 10;

std::vector<char> readFile(const fs::path& p) {
    std::ifstream is(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(is), std::istreambuf_iterator<char>()};
}
void writeFile(const fs::path& p, const std::vector<char>& data) {
    std::ofstream os(p, std::ios::binary | std::ios::trunc);
    os.write(data.data(), static_cast<std::streamsize>(data.size()));
    ASSERT_TRUE(os.good());
}

class FailedRowTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = bcsv_test::unique_temp_dir(std::string("failed_row_") + info->name());
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    template<typename WriterT, typename LayoutT>
    void write(const fs::path& path, const FileCodecCase& c) {
        WriterT w(makeLayout<LayoutT>());
        ASSERT_TRUE(w.open(path, true, c.level, 64, c.flags)) << w.getErrorMsg();
        for (int64_t i = 0; i < kRows; ++i) {
            if (i > 0 && i % kRowsPerPacket == 0) w.flush();   // packet codecs: a new packet
            fillRow(w.row(), i);
            w.writeRow();
        }
        w.close();
    }

    /// Damage single bytes all over the data and call `check` for each result.
    void forEachDamage(const fs::path& path, size_t step, const std::function<void(const fs::path&)>& check) {
        const std::vector<char> good = readFile(path);
        const fs::path bad = dir_ / "bad.bcsv";
        for (size_t at = 24 + 4 * 3 + 5; at < good.size(); at += step) {
            std::vector<char> data = good;
            data[at] = static_cast<char>(data[at] ^ 0x24);
            writeFile(bad, data);
            SCOPED_TRACE("byte " + std::to_string(at) + " of " + std::to_string(good.size()));
            check(bad);
            if (::testing::Test::HasFailure()) return;
        }
    }

    /// Read to the end, going on after every exception.
    template<typename LayoutT>
    void noWrongRowAfterAFailure(const fs::path& path) {
        bcsv::Reader<LayoutT> r;
        if (!r.open(path)) return;
        bool failed = false, lastFailed = false;
        int64_t last = -1;
        for (int call = 0; call < 1000; ++call) {
            try {
                if (!r.readNext()) {
                    ASSERT_EQ(r.getErrorMsg().empty(), !lastFailed) << r.getErrorMsg();
                    ASSERT_FALSE(r.readNext());
                    ASSERT_EQ(r.getErrorMsg().empty(), !lastFailed) << r.getErrorMsg();
                    return;
                }
                lastFailed = false;
            } catch (const std::exception&) {
                failed = lastFailed = true;
                continue;
            }
            // Rows in front of the failure are not the subject: packet codecs
            // deliver them before they can verify the packet's checksum.
            if (!failed) continue;
            const int64_t i = rowNumber(r.row());
            ASSERT_GT(i, last) << "wrong row delivered after a failed one";
            last = i;
        }
        FAIL() << "the reader does not come to an end";
    }

    /// Direct access, then sequential reading on the same object.
    template<typename LayoutT>
    void noWrongRowByIndex(const fs::path& path) {
        bcsv::ReaderDirectAccess<LayoutT> r;
        if (!r.open(path)) return;
        for (int64_t i : {5, 15, 25, 14, 6, 7}) {
            bool ok = false;
            try { ok = r.read(static_cast<size_t>(i)); } catch (const std::exception&) {}
            if (ok) {
                ASSERT_EQ(rowNumber(r.row()), i);
            }
            // Up to 1.5.26 this went on somewhere in the packet after a failed
            // read(), and was a clean end of the data after a good one.
            ASSERT_FALSE(r.readNext()) << "after read(" << i << ")";
            ASSERT_NE(r.getErrorMsg().find("readNext() cannot continue after read"), std::string::npos)
                << r.getErrorMsg();
        }
    }

    template<typename LayoutT>
    void sweep() {
        for (const auto& c : kFileCodecs) {
            const auto run = [&]<typename WriterT>(const char* rowCodec) {
                SCOPED_TRACE(std::string(c.name) + " / " + rowCodec);
                const fs::path path = dir_ / "good.bcsv";
                write<WriterT, LayoutT>(path, c);
                // Per-row LZ4 grows its buffer to 16 MB before it gives up on a row: slow in debug builds.
                const bool rowLz4 = c.level > 0 && (c.flags & FileFlags::BATCH_COMPRESS) == FileFlags::NONE;
                forEachDamage(path, rowLz4 ? 61 : 3, [&](const fs::path& bad) {
                    noWrongRowAfterAFailure<LayoutT>(bad);
                    if (!isStream(c)) noWrongRowByIndex<LayoutT>(bad);
                });
            };
            run.template operator()<bcsv::WriterFlat<LayoutT>>("flat");
            run.template operator()<bcsv::WriterZoH<LayoutT>>("zoh");
            run.template operator()<bcsv::WriterDelta<LayoutT>>("delta");
            run.template operator()<bcsv::WriterDeltaSparse<LayoutT>>("delta_sparse");
        }
    }

    /// Two packets of 5 rows with valid checksums; row 2 is cut by one byte, so
    /// only the row codec can notice.
    template<typename RowCodec>
    fs::path writeWithMalformedRow(FileFlags rowFlag) {
        const auto layout = makeLayout<bcsv::Layout>();
        RowCodec codec;
        codec.setup(layout);
        codec.reset();
        bcsv::Row row(layout);
        const fs::path path = dir_ / "malformed.bcsv";
        std::ofstream os(path, std::ios::binary);
        bcsv::FileHeader header(layout.columnCount(), 0);
        header.setFlags(rowFlag);
        header.writeToBinary(os, layout);
        bcsv::FileCodecPacket001 file;
        file.setupWrite(os, header);
        for (int64_t i = 0; i < 10; ++i) {
            if (i == 5) {
                EXPECT_TRUE(file.flushPacket(os, 5));
                codec.reset();
            } else {
                file.beginWrite(os, static_cast<uint64_t>(i));
            }
            fillRow(row, i);
            bcsv::ByteBuffer buf;
            auto wire = codec.serialize(row, buf);
            file.writeRow(os, i == 2 ? wire.first(wire.size() - 1) : wire);
        }
        file.finalize(os, 10);
        EXPECT_TRUE(os.good());
        return path;
    }

    void checkMalformedRow(const fs::path& path) {
        {
            bcsv::Reader<bcsv::Layout> r;
            ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
            for (int64_t i = 0; i < 2; ++i) {
                ASSERT_TRUE(r.readNext());
                EXPECT_EQ(rowNumber(r.row()), i);
            }
            for (int64_t i = 2; i < 5; ++i) EXPECT_THROW(r.readNext(), std::runtime_error) << i;
            // The next packet starts from a known state.
            for (int64_t i = 5; i < 10; ++i) {
                ASSERT_TRUE(r.readNext());
                EXPECT_EQ(rowNumber(r.row()), i);
            }
            EXPECT_FALSE(r.readNext());
            r.close();
            ASSERT_TRUE(r.open(path)) << r.getErrorMsg();   // and so does a new open()
            EXPECT_TRUE(r.readNext());
        }
        {
            bcsv::ReaderDirectAccess<bcsv::Layout> r;
            ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
            const auto read = [&](size_t i) {
                try { return r.read(i); } catch (const std::exception&) { return false; }
            };
            for (size_t before : {size_t{0}, size_t{1}}) {
                ASSERT_TRUE(read(before));
                EXPECT_FALSE(read(2));
                ASSERT_TRUE(read(before)) << r.getErrorMsg();
                EXPECT_EQ(rowNumber(r.row()), static_cast<int64_t>(before));
                EXPECT_FALSE(read(2));
                EXPECT_FALSE(read(3)) << "row 3 cannot be known without row 2";
                EXPECT_FALSE(read(4));
            }
            ASSERT_TRUE(read(7));
            EXPECT_EQ(rowNumber(r.row()), 7);
        }
    }

    fs::path dir_;
};

// open(path, true) on a stream file succeeded with 0 rows and no error.
TEST_F(FailedRowTest, RebuildCountsTheRowsOfAStreamFile) {
    for (const auto& c : kFileCodecs) {
        if (!isStream(c)) continue;
        SCOPED_TRACE(c.name);
        const fs::path path = dir_ / "stream.bcsv";
        const auto check = [&] {
            const std::vector<char> good = readFile(path);
            for (size_t size = good.size(); size > good.size() / 2; size -= 7) {
                writeFile(path, {good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)});
                bcsv::ReaderDirectAccess<bcsv::Layout> r;
                EXPECT_FALSE(r.open(path));   // no footer
                ASSERT_TRUE(r.open(path, true)) << r.getErrorMsg();
                EXPECT_FALSE(r.read(0));
                EXPECT_NE(r.getErrorMsg().find("stream-mode"), std::string::npos) << r.getErrorMsg();
                size_t rows = 0;
                try {
                    for (; r.readNext(); ++rows) {
                        ASSERT_EQ(rowNumber(r.row()), static_cast<int64_t>(rows));
                    }
                } catch (const std::exception&) {}   // cut inside a checksum
                EXPECT_EQ(r.rowCount(), rows) << size << " of " << good.size() << " bytes";
                if (size == good.size()) {
                    EXPECT_EQ(rows, static_cast<size_t>(kRows));
                }
            }
        };
        write<bcsv::WriterFlat<bcsv::Layout>, bcsv::Layout>(path, c);
        check();
        write<bcsv::WriterZoH<bcsv::Layout>, bcsv::Layout>(path, c);
        check();
        write<bcsv::WriterDelta<bcsv::Layout>, bcsv::Layout>(path, c);
        check();
        write<bcsv::WriterDeltaSparse<bcsv::Layout>, bcsv::Layout>(path, c);
        check();
    }
}

// ── Reader ──────────────────────────────────────────────────────────────────

TEST_F(FailedRowTest, NoWrongRowAfterADamagedByte)       { sweep<bcsv::Layout>(); }
TEST_F(FailedRowTest, NoWrongRowAfterADamagedByteStatic) { sweep<StaticLayout>(); }

// The same on an intact file, and what does not move the position does not matter.
TEST_F(FailedRowTest, ReadNextAfterReadSaysWhyItEnds) {
    for (const auto& c : kFileCodecs) {
        if (isStream(c)) continue;
        SCOPED_TRACE(c.name);
        const fs::path path = dir_ / "intact.bcsv";
        write<bcsv::WriterDelta<bcsv::Layout>, bcsv::Layout>(path, c);
        bcsv::ReaderDirectAccess<bcsv::Layout> r;
        ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
        ASSERT_TRUE(r.readNext());
        EXPECT_FALSE(r.read(9999));   // out of range: nothing was read
        ASSERT_TRUE(r.readNext());
        EXPECT_EQ(rowNumber(r.row()), 1);
        ASSERT_TRUE(r.read(0));
        EXPECT_FALSE(r.readNext());
        EXPECT_FALSE(r.getErrorMsg().empty());
        ASSERT_TRUE(r.read(12));      // direct access goes on
        EXPECT_EQ(rowNumber(r.row()), 12);
        r.close();
        ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
        int64_t rows = 0;
        while (r.readNext()) EXPECT_EQ(rowNumber(r.row()), rows++);
        EXPECT_EQ(rows, kRows);
        EXPECT_TRUE(r.getErrorMsg().empty()) << r.getErrorMsg();
    }
}

// Rows of a flat stream file depend on nothing but themselves and each has its
// own checksum: only the damaged one is lost.
TEST_F(FailedRowTest, FlatStreamLosesOnlyTheDamagedRow) {
    const fs::path path = dir_ / "flat.bcsv";
    write<bcsv::WriterFlat<bcsv::Layout>, bcsv::Layout>(path, kFileCodecs[0]);
    std::vector<char> data = readFile(path);
    data[data.size() - 5] ^= 1;               // last payload byte of the last row
    data[24 + 4 * 3 + 5 + 4 + 3] ^= 1;        // in the payload of the first row
    writeFile(path, data);

    bcsv::Reader<bcsv::Layout> r;
    ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
    EXPECT_THROW(r.readNext(), std::runtime_error);
    for (int64_t i = 1; i < kRows - 1; ++i) {
        ASSERT_TRUE(r.readNext());
        EXPECT_EQ(rowNumber(r.row()), i);
    }
    EXPECT_THROW(r.readNext(), std::runtime_error);
    EXPECT_FALSE(r.readNext());
}

TEST_F(FailedRowTest, MalformedDeltaRow) {
    checkMalformedRow(writeWithMalformedRow<bcsv::RowCodecDelta002<bcsv::Layout>>(FileFlags::DELTA_ENCODING));
}
TEST_F(FailedRowTest, MalformedDeltaSparseRow) {
    checkMalformedRow(writeWithMalformedRow<bcsv::RowCodecDelta003<bcsv::Layout>>(FileFlags::DELTA_SPARSE));
}
TEST_F(FailedRowTest, MalformedZoHRow) {
    checkMalformedRow(writeWithMalformedRow<bcsv::RowCodecZoH001<bcsv::Layout>>(FileFlags::ZERO_ORDER_HOLD));
}

}  // namespace

// ── Writer ──────────────────────────────────────────────────────────────────

/// Fails after the row went into the codec's state, as a failed allocation
/// for a string or for the output buffer does.
template<typename Base>
struct FailingCodec : Base {
    static inline bool fail = false;
    std::span<std::byte> serialize(const bcsv::Row& row, bcsv::ByteBuffer& buffer) {
        auto wire = Base::serialize(row, buffer);
        if (fail) throw std::bad_alloc();
        return wire;
    }
};
template<typename Base>
struct bcsv::RowCodecFileFlags<FailingCodec<Base>> : bcsv::RowCodecFileFlags<Base> {};

namespace {

template<typename RowCodec>
void writerStopsAfterAFailedRow(const fs::path& path) {
    using Failing = FailingCodec<RowCodec>;
    for (const auto& c : kFileCodecs) {
        SCOPED_TRACE(c.name);
        bcsv::Writer<bcsv::Layout, Failing> w(makeLayout<bcsv::Layout>());
        ASSERT_TRUE(w.open(path, true, c.level, 64, c.flags)) << w.getErrorMsg();
        const auto put = [&](int64_t i) { fillRow(w.row(), i); w.writeRow(); };
        std::vector<int64_t> written;
        for (int64_t i = 0; i < 5; ++i) { put(i); written.push_back(i); }

        Failing::fail = true;
        EXPECT_THROW(put(5), std::bad_alloc);
        Failing::fail = false;
        EXPECT_TRUE(w.isPoisoned());
        EXPECT_THROW(put(6), std::runtime_error);
        EXPECT_EQ(w.rowCount(), 5u);

        w.flush();   // a packet boundary resynchronises; stream files have none
        EXPECT_EQ(w.isPoisoned(), isStream(c));
        for (int64_t i = 7; i < 12; ++i) {
            try { put(i); written.push_back(i); }
            catch (const std::runtime_error&) { EXPECT_TRUE(isStream(c)); }
        }
        w.close();

        bcsv::Reader<bcsv::Layout> r;
        ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
        for (int64_t i : written) {
            ASSERT_TRUE(r.readNext());
            EXPECT_EQ(rowNumber(r.row()), i);
        }
        EXPECT_FALSE(r.readNext());

        // A new file starts clean.
        ASSERT_TRUE(w.open(path, true, c.level, 64, c.flags)) << w.getErrorMsg();
        EXPECT_FALSE(w.isPoisoned());
        EXPECT_NO_THROW(put(0));
        w.close();
    }
}

TEST_F(FailedRowTest, WriterStopsAfterAFailedRow) {
    writerStopsAfterAFailedRow<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_ / "delta.bcsv");
    writerStopsAfterAFailedRow<bcsv::RowCodecDelta003<bcsv::Layout>>(dir_ / "delta_sparse.bcsv");
}

}  // namespace
