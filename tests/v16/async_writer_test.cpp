/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file async_writer_test.cpp
 * @brief AsyncWriter (ADR-0017, 1.6.1).
 *
 * Guarantees under test:
 *  - Equivalence: for the same rows, flush points and creation time,
 *    AsyncWriter (flush / flushAsync, small and pass-through queues) writes the
 *    same file as Writer, byte for byte.
 *  - Metadata: header metadata, footer metadata (also set while open) and
 *    creation time produce the same file as Writer and read back unchanged.
 *  - Error propagation: a back-end failure (disk full, oversized row) is never
 *    silent; it is sticky; close() still finalizes and joins.
 *  - Close under load / back-pressure: closing with a full queue loses nothing;
 *    a stalled back end makes tryWriteRow() refuse and writeRow() block, and
 *    everything arrives once the stall clears.
 */

#if defined(BCSV_HAS_ASYNC_WRITER) && defined(BCSV_HAS_BATCH_CODEC)

#include <gtest/gtest.h>
#include <bcsv/bcsv.h>

#include "../test_temp_utils.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
using bcsv::ColumnType;
using bcsv::FileFlags;

constexpr FileFlags BATCH = FileFlags::BATCH_COMPRESS;

class AsyncWriterTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = bcsv_test::unique_temp_dir(
            std::string("async_writer_") + info->test_suite_name() + "_" + info->name());
        fs::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    fs::path path(const std::string& name) const { return dir_ / name; }

    fs::path dir_;
};

bcsv::Layout makeLayout() {
    return bcsv::Layout(
        {"t", "f0", "f1", "d", "i16", "u8", "b", "s", "c"},
        {ColumnType::UINT64, ColumnType::FLOAT, ColumnType::FLOAT, ColumnType::DOUBLE,
         ColumnType::INT16, ColumnType::UINT8, ColumnType::BOOL, ColumnType::STRING,
         ColumnType::INT32});
}

/// Sensor-like row: a clock, a sine, a staircase (ZoH hits), slow drift,
/// a sawtooth, a mode byte, a toggling flag, a rarely changing string and
/// a constant.
void fillRow(bcsv::Row& r, uint64_t i) {
    r.set<uint64_t>(0, 1000 * i);
    r.set<float>(1, static_cast<float>(std::sin(static_cast<double>(i) * 0.01)));
    r.set<float>(2, static_cast<float>(i / 50) * 0.5f);
    r.set<double>(3, static_cast<double>(i) * 1e-3);
    r.set<int16_t>(4, static_cast<int16_t>(static_cast<int>(i % 200) - 100));
    r.set<uint8_t>(5, static_cast<uint8_t>((i / 100) % 3));
    r.set<bool>(6, ((i / 37) % 2) != 0);
    r.set(7, ((i / 500) % 2) ? std::string("alpha") : std::string("beta-") + std::to_string(i / 500));
    r.set<int32_t>(8, 42);
}

std::vector<char> readBytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

/// Both writers set creation_time = 0, so the whole file must be identical.
void expectSameFile(const fs::path& a, const fs::path& b) {
    auto x = readBytes(a);
    auto y = readBytes(b);
    ASSERT_EQ(x.size(), y.size()) << a << " vs " << b;
    size_t firstDiff = 0;
    while (firstDiff < x.size() && x[firstDiff] == y[firstDiff]) ++firstDiff;
    EXPECT_EQ(firstDiff, x.size()) << "first differing byte at offset " << firstDiff
                                   << " of " << x.size() << ": " << a << " vs " << b;
}

/// The scenario every writer variant replays: a flush before any row, flushes
/// every 997 rows, two flushes back to back (an empty packet), 64 KB packets
/// so automatic packet boundaries happen too.
constexpr uint64_t N_ROWS = 20000;
constexpr size_t   BLOCK_KB = 64;

template<typename W>
void replay(W& w, bool asyncFlush) {
    auto doFlush = [&] { asyncFlush ? w.flushAsync() : w.flush(); };
    doFlush();
    for (uint64_t i = 0; i < N_ROWS; ++i) {
        fillRow(w.row(), i);
        w.writeRow();
        if ((i + 1) % 997 == 0) doFlush();
        if (i == 5000) { doFlush(); doFlush(); }
    }
    w.close();
}

template<typename Codec>
void checkEquivalence(const fs::path& dir, const std::string& tag, size_t level, FileFlags flags) {
    using SyncW  = bcsv::Writer<bcsv::Layout, Codec>;
    using AsyncW = bcsv::AsyncWriter<bcsv::Layout, Codec>;
    const auto layout = makeLayout();
    const fs::path ref = dir / (tag + "_ref.bcsv");
    {
        SyncW w(layout);
        w.setCreationTime(0);
        ASSERT_TRUE(w.open(ref, true, level, BLOCK_KB, flags)) << w.getErrorMsg();
        replay(w, false);
    }
    for (size_t q : {size_t{0}, size_t{1}, size_t{7}, size_t{4096}}) {
        for (bool af : {false, true}) {
            AsyncW w(layout, q);
            EXPECT_EQ(w.isAsync(), q > 0);
            w.setCreationTime(0);
            const fs::path p = dir / (tag + "_async_q" + std::to_string(q) + (af ? "_fa" : "_f") + ".bcsv");
            ASSERT_TRUE(w.open(p, true, level, BLOCK_KB, flags)) << w.getErrorMsg();
            replay(w, af);
            EXPECT_EQ(w.rowsWritten(), q ? N_ROWS : 0u);   // pass-through: inner rowCount() is reset by close()
            expectSameFile(ref, p);
        }
    }
    // And the file reads back as written.
    bcsv::Reader<bcsv::Layout> r;
    ASSERT_TRUE(r.open(ref)) << r.getErrorMsg();
    bcsv::Row expect(layout);
    uint64_t n = 0;
    while (r.readNext()) {
        fillRow(expect, n);
        ASSERT_EQ(r.row().get<uint64_t>(0), expect.get<uint64_t>(0));
        ASSERT_EQ(r.row().get<std::string>(7), expect.get<std::string>(7));
        ++n;
    }
    EXPECT_EQ(n, N_ROWS);
}

// ── Equivalence ──────────────────────────────────────────────────────────

TEST_F(AsyncWriterTest, SameBytesDeltaBatchLevel1) {
    checkEquivalence<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_, "delta_b1", 1, BATCH | FileFlags::DELTA_ENCODING);
}
TEST_F(AsyncWriterTest, SameBytesDeltaBatchLevel6) {
    checkEquivalence<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_, "delta_b6", 6, BATCH | FileFlags::DELTA_ENCODING);
}
TEST_F(AsyncWriterTest, SameBytesDeltaSparseBatch) {
    checkEquivalence<bcsv::RowCodecDelta003<bcsv::Layout>>(dir_, "delta_sparse_b1", 1,
                                                           BATCH | FileFlags::DELTA_SPARSE);
}
TEST_F(AsyncWriterTest, SameBytesZoHBatch) {
    checkEquivalence<bcsv::RowCodecZoH001<bcsv::Layout>>(dir_, "zoh_b1", 1, BATCH);
}
TEST_F(AsyncWriterTest, SameBytesFlatBatch) {
    checkEquivalence<bcsv::RowCodecFlat001<bcsv::Layout>>(dir_, "flat_b1", 1, BATCH);
}
TEST_F(AsyncWriterTest, SameBytesDeltaPacketLZ4NoBatch) {
    // No background thread in the codec: flushAsync() is a plain flush.
    checkEquivalence<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_, "delta_p1", 1, FileFlags::DELTA_ENCODING);
}
TEST_F(AsyncWriterTest, SameBytesDeltaPacketUncompressed) {
    checkEquivalence<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_, "delta_p0", 0, FileFlags::DELTA_ENCODING);
}
TEST_F(AsyncWriterTest, SameBytesDeltaStreamLZ4) {
    checkEquivalence<bcsv::RowCodecDelta002<bcsv::Layout>>(dir_, "delta_s1", 1, FileFlags::STREAM_MODE);
}

static_assert(bcsv::WriterConcept<bcsv::AsyncWriter<bcsv::Layout>>,
              "AsyncWriter must be a drop-in for code written against WriterConcept");

// ── Metadata and creation time ──────────────────────────────────────────

bcsv::Metadata makeHeaderMetadata() {
    bcsv::Metadata m;
    m.set("run", std::string("rec-42"));
    m.set("count", static_cast<uint64_t>(7));
    m.set("calibrated", true);
    m.setColumn(1, "unit", std::string("m/s"));
    return m;
}

bcsv::Metadata makeFooterMetadata() {
    bcsv::Metadata m;
    m.set("finish", std::string("complete"));
    return m;
}

TEST_F(AsyncWriterTest, MetadataAndCreationTimeMatchWriter) {
    const auto layout = makeLayout();
    const fs::path ref = path("meta_ref.bcsv");
    {
        bcsv::Writer<bcsv::Layout> w(layout);
        w.setCreationTime(123456);
        w.setMetadata(makeHeaderMetadata());
        w.setFooterMetadata(makeFooterMetadata());
        ASSERT_TRUE(w.open(ref, true, 1, BLOCK_KB)) << w.getErrorMsg();
        for (uint64_t i = 0; i < 1000; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.close();
    }
    {
        bcsv::AsyncWriter<bcsv::Layout> w(layout, 64);
        w.setCreationTime(123456);
        w.setMetadata(makeHeaderMetadata());
        w.setFooterMetadata(makeFooterMetadata());
        ASSERT_TRUE(w.open(path("meta_async.bcsv"), true, 1, BLOCK_KB)) << w.getErrorMsg();
        for (uint64_t i = 0; i < 1000; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.close();
    }
    expectSameFile(ref, path("meta_async.bcsv"));

    bcsv::Reader<bcsv::Layout> r;
    ASSERT_TRUE(r.open(path("meta_async.bcsv"))) << r.getErrorMsg();
    EXPECT_EQ(r.fileHeader().getCreationTime(), 123456u);
    const auto* run = r.headerMetadata().find("run");
    ASSERT_NE(run, nullptr);
    EXPECT_EQ(std::get<std::string>(*run), "rec-42");
    EXPECT_EQ(r.footerMetadata().find("finish") != nullptr, true);
}

TEST_F(AsyncWriterTest, FooterMetadataSetWhileOpenQueuesToWorker) {
    const auto layout = makeLayout();
    const fs::path ref = path("footer_ref.bcsv");
    {
        bcsv::Writer<bcsv::Layout> w(layout);
        w.setCreationTime(0);
        ASSERT_TRUE(w.open(ref, true, 1, BLOCK_KB)) << w.getErrorMsg();
        for (uint64_t i = 0; i < 500; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.setFooterMetadata(makeFooterMetadata());
        w.close();
    }
    {
        bcsv::AsyncWriter<bcsv::Layout> w(layout, 8);
        w.setCreationTime(0);
        ASSERT_TRUE(w.open(path("footer_async.bcsv"), true, 1, BLOCK_KB)) << w.getErrorMsg();
        for (uint64_t i = 0; i < 500; ++i) { fillRow(w.row(), i); w.writeRow(); }
        w.setFooterMetadata(makeFooterMetadata());   // queued behind the rows
        w.close();
    }
    expectSameFile(ref, path("footer_async.bcsv"));

    bcsv::Reader<bcsv::Layout> r;
    ASSERT_TRUE(r.open(path("footer_async.bcsv"))) << r.getErrorMsg();
    EXPECT_NE(r.footerMetadata().find("finish"), nullptr);
}

TEST_F(AsyncWriterTest, HeaderSettersThrowWhileOpen) {
    bcsv::AsyncWriter<bcsv::Layout> w(makeLayout(), 8);
    ASSERT_TRUE(w.open(path("setters.bcsv"), true, 1, BLOCK_KB));
    EXPECT_THROW(w.setCreationTime(1), std::logic_error);
    EXPECT_THROW(w.setMetadata(bcsv::Metadata{}), std::logic_error);
    w.setFooterMetadata(makeFooterMetadata());       // allowed while open (queued)
    w.close();
}

// ── flush() durability ──────────────────────────────────────────────────

TEST_F(AsyncWriterTest, FlushMakesRowsReadableWhileOpen) {
    const auto layout = makeLayout();
    const fs::path p = path("durable.bcsv");
    bcsv::AsyncWriter<bcsv::Layout> w(layout, 256);
    ASSERT_TRUE(w.open(p, true, 1, BLOCK_KB));
    for (uint64_t i = 0; i < 3000; ++i) { fillRow(w.row(), i); w.writeRow(); }
    w.flush();                                   // must wait for the worker
    {
        bcsv::Reader<bcsv::Layout> r;            // footer-less: the crash-recovery path
        ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
        uint64_t n = 0;
        while (r.readNext()) ++n;
        EXPECT_EQ(n, 3000u);
    }
    // flushAsync() then a later flush(): everything up to the later one.
    for (uint64_t i = 3000; i < 4000; ++i) { fillRow(w.row(), i); w.writeRow(); }
    w.flushAsync();
    for (uint64_t i = 4000; i < 4500; ++i) { fillRow(w.row(), i); w.writeRow(); }
    w.flush();
    {
        bcsv::Reader<bcsv::Layout> r;
        ASSERT_TRUE(r.open(p));
        uint64_t n = 0;
        while (r.readNext()) ++n;
        EXPECT_EQ(n, 4500u);
    }
    w.close();
}

// ── Error propagation ───────────────────────────────────────────────────

#ifdef __linux__
TEST_F(AsyncWriterTest, DiskFullIsStickyAndReported) {
    bcsv::AsyncWriter<bcsv::Layout> w(makeLayout(), 64);
    if (!w.open("/dev/full", true, 1, BLOCK_KB)) {
        GTEST_SKIP() << "cannot open /dev/full: " << w.getErrorMsg();
    }
    bool threw = false;
    uint64_t accepted = 0;
    try {
        for (uint64_t i = 0; i < 200000; ++i) {
            fillRow(w.row(), i);
            w.writeRow();
            ++accepted;
            if ((i + 1) % 1000 == 0) w.flushAsync();
        }
    } catch (const std::exception& e) {
        threw = true;
        EXPECT_NE(std::string(e.what()).find("rows accepted"), std::string::npos) << e.what();
    }
    ASSERT_TRUE(threw) << "a failing back end went unreported for " << accepted << " rows";
    EXPECT_FALSE(w.getErrorMsg().empty());
    // Sticky: every later call throws.
    EXPECT_THROW(w.writeRow(), std::runtime_error);
    EXPECT_THROW(w.flush(), std::runtime_error);
    EXPECT_THROW(w.tryWriteRow(), std::runtime_error);
    // close() still finalizes + joins, and reports.
    EXPECT_THROW(w.close(), std::runtime_error);
    EXPECT_FALSE(w.isOpen());
    EXPECT_NO_THROW(w.close());                   // idempotent
}
#endif

TEST_F(AsyncWriterTest, OversizedRowIsStickyAndEarlierRowsSurvive) {
    // 260 strings × 65000 B > MAX_ROW_LENGTH (16 MiB): the inner Writer rejects
    // the row on the worker. The caller has queued more rows by the time it
    // learns of it, so AsyncWriter turns it into a sticky failure (Writer
    // would poison and let flush() resynchronise).
    std::vector<std::string> names;
    std::vector<ColumnType> types;
    names.push_back("i"); types.push_back(ColumnType::UINT32);
    for (int k = 0; k < 260; ++k) { names.push_back("s" + std::to_string(k)); types.push_back(ColumnType::STRING); }
    const bcsv::Layout layout(names, types);
    const fs::path p = path("oversized.bcsv");
    bcsv::AsyncWriter<bcsv::Layout> w(layout, 4);
    w.setCreationTime(0);
    ASSERT_TRUE(w.open(p, true, 1, BLOCK_KB));
    const std::string big(65000, 'x');
    bool threw = false;
    try {
        for (uint32_t i = 0; i < 100; ++i) {
            w.row().set<uint32_t>(0, i);
            if (i == 10) for (int k = 1; k <= 260; ++k) w.row().set(k, big);
            if (i == 11) for (int k = 1; k <= 260; ++k) w.row().set(k, std::string());
            w.writeRow();
        }
        w.flush();
    } catch (const std::exception& e) {
        threw = true;
        EXPECT_NE(std::string(e.what()).find("MAX_ROW_LENGTH"), std::string::npos) << e.what();
    }
    ASSERT_TRUE(threw);
    EXPECT_EQ(w.rowsWritten(), 10u);
    EXPECT_THROW(w.close(), std::runtime_error);
    bcsv::Reader<bcsv::Layout> r;
    ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
    uint32_t n = 0;
    while (r.readNext()) { EXPECT_EQ(r.row().get<uint32_t>(0), n); ++n; }
    EXPECT_EQ(n, 10u) << "the rows before the rejected one must stay readable";
}

TEST_F(AsyncWriterTest, NotOpenThrowsLikeWriter) {
    bcsv::AsyncWriter<bcsv::Layout> w(makeLayout(), 16);
    EXPECT_THROW(w.writeRow(), std::runtime_error);
    EXPECT_NO_THROW(w.flush());
    EXPECT_NO_THROW(w.flushAsync());
    EXPECT_NO_THROW(w.close());
    ASSERT_TRUE(w.open(path("x.bcsv"), true));
    EXPECT_FALSE(w.open(path("y.bcsv"), true));   // already open
    w.close();
    ASSERT_TRUE(w.open(path("z.bcsv"), true));    // reusable after close
    fillRow(w.row(), 0);
    w.writeRow();
    w.close();
}

// ── Close under load / back-pressure ─────────────────────────────────────

TEST_F(AsyncWriterTest, CloseWithFullQueueLosesNothing) {
    const auto layout = makeLayout();
    for (int rep = 0; rep < 20; ++rep) {
        const fs::path p = path("load" + std::to_string(rep) + ".bcsv");
        {
            bcsv::AsyncWriter<bcsv::Layout> w(layout, 8);   // tiny: the producer outruns LZ4HC
            ASSERT_TRUE(w.open(p, true, 9, BLOCK_KB));
            for (uint64_t i = 0; i < 5000; ++i) { fillRow(w.row(), i); w.writeRow(); }
            if (rep % 2) {
                w.close();                                  // explicit close with a full ring
            }                                               // else: the destructor closes
        }
        bcsv::Reader<bcsv::Layout> r;
        ASSERT_TRUE(r.open(p)) << r.getErrorMsg();
        bcsv::Row expect(layout);
        uint64_t n = 0;
        while (r.readNext()) {
            fillRow(expect, n);
            ASSERT_EQ(r.row().get<uint64_t>(0), expect.get<uint64_t>(0)) << "order broken at row " << n;
            ++n;
        }
        EXPECT_EQ(n, 5000u);
    }
}

#ifdef __linux__
TEST_F(AsyncWriterTest, StalledBackEndBlocksNeverDrops) {
    // The file is a FIFO nobody reads yet: the codec's BG write blocks, then
    // the worker, then the ring fills. tryWriteRow() must refuse, writeRow()
    // must block until the reader appears, and the bytes that come out must be
    // the synchronous writer's. NO_FILE_INDEX: a FIFO has no tellp() offsets.
    const auto layout = makeLayout();
    const FileFlags flags = BATCH | FileFlags::DELTA_ENCODING | FileFlags::NO_FILE_INDEX;
    const fs::path fifo = path("stall.fifo");
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
    const int rfd = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);   // so open-for-write does not block
    ASSERT_GE(rfd, 0);

    bcsv::AsyncWriter<bcsv::Layout> w(layout, 32);
    w.setCreationTime(0);
    ASSERT_TRUE(w.open(fifo, true, 1, BLOCK_KB, flags)) << w.getErrorMsg();

    // Incompressible-ish rows so packets really fill the 64 KiB pipe.
    auto noisy = [](bcsv::Row& r, uint64_t i) {
        fillRow(r, i);
        uint64_t x = (i + 1) * 0x9E3779B97F4A7C15ULL;     // splitmix64
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        x ^= x >> 31;
        double d;
        std::memcpy(&d, &x, sizeof d);
        r.set<double>(3, std::isfinite(d) ? d : 0.0);
        r.set<uint64_t>(0, x);
    };
    uint64_t i = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
        ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "back end never stalled";
        noisy(w.row(), i);
        if (w.tryWriteRow()) {
            ++i;
            if (i % 997 == 0) w.flushAsync();
            continue;
        }
        // Full. A busy worker frees space within microseconds; a stalled
        // one does not.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (w.pending() == w.queueCapacity()) break;
    }
    const uint64_t refusedAt = i;
    EXPECT_GT(refusedAt, 0u);
    EXPECT_EQ(w.pending(), w.queueCapacity());

    // Start draining 300 ms from now; the blocking writeRow() must wait for it.
    std::vector<char> got;
    std::thread drain([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const int flags0 = ::fcntl(rfd, F_GETFL);
        ::fcntl(rfd, F_SETFL, flags0 & ~O_NONBLOCK);
        char buf[65536];
        for (;;) {
            const ssize_t n = ::read(rfd, buf, sizeof buf);
            if (n <= 0) break;
            got.insert(got.end(), buf, buf + n);
        }
    });
    const auto t0 = std::chrono::steady_clock::now();
    w.writeRow();                                   // the refused row, now blocking
    const auto blockedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    ++i;
    if (i % 997 == 0) w.flushAsync();
    EXPECT_GE(blockedMs, 200) << "writeRow() returned although the ring was full";
    const uint64_t total = refusedAt + 5000;
    for (; i < total; ++i) {
        noisy(w.row(), i);
        w.writeRow();
        if ((i + 1) % 997 == 0) w.flushAsync();
    }
    w.close();
    drain.join();
    ::close(rfd);

    // Reference: the synchronous writer, same rows, same flush points.
    const fs::path ref = path("stall_ref.bcsv");
    {
        bcsv::Writer<bcsv::Layout> s(layout);
        s.setCreationTime(0);
        ASSERT_TRUE(s.open(ref, true, 1, BLOCK_KB, flags));
        for (uint64_t k = 0; k < total; ++k) {
            noisy(s.row(), k);
            s.writeRow();
            if ((k + 1) % 997 == 0) s.flush();
        }
        s.close();
    }
    const fs::path out = path("stall_out.bcsv");
    { std::ofstream f(out, std::ios::binary); f.write(got.data(), static_cast<std::streamsize>(got.size())); }
    expectSameFile(ref, out);
}
#endif

}  // namespace

#endif  // BCSV_HAS_ASYNC_WRITER && BCSV_HAS_BATCH_CODEC
