/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file csv_writer_fail_test.cpp
 * @brief Portable write-failure contract of CsvWriter (T6).
 *
 * CsvWriter reports output failures only in close(): it flushes the stream,
 * tests fail(), cleans up the writer state and throws std::runtime_error.
 * open(std::ostream&) and writeRow() never check the stream state, so they
 * cannot report a broken output.  A custom std::streambuf injects the
 * failures here, without a full disk and without any production test hook:
 *
 *   (a) a short write or an exception from the stream buffer during
 *       writeRow() (header and row writes both go through ostream::write);
 *   (b) a failure only at the final flush (sync() returning -1).
 *
 * Contract asserted for every failure mode:
 *   - open(failing_stream) returns true (it does not check the stream state);
 *   - writeRow() does not throw (with the standard default exception mask the
 *     iostream call turns the failure into badbit);
 *   - close() throws std::runtime_error with a non-empty getErrorMsg() that
 *     equals what();
 *   - isOpen() is false afterwards and a second close() is a no-op.
 *
 * Scope note: the owned-file branch of CsvWriter (open(path), member
 * `stream_`) is NOT covered by this unit test.  It needs a failing file
 * system (a full disk), which cannot be simulated portably from a unit test.
 * The POSIX tests (bcsv2csv to /dev/full, RLIMIT_FSIZE) exercise the
 * tool-level file path; the Windows gap is documented in
 * docs/RELEASE_GATE.md.
 *
 * If the caller sets exceptions(badbit) on the stream, the iostream call
 * itself throws std::ios_base::failure (standard iostream behaviour) - that
 * is not CsvWriter's contract and is not exercised here.
 */

#include <gtest/gtest.h>

#include <bcsv/csv_writer.h>
#include <bcsv/csv_writer.hpp>
#include <bcsv/layout.hpp>

#include <cstdint>
#include <ios>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>

namespace {

/// Layout used by every case: integer, float and string column.
bcsv::Layout makeLayout() {
    bcsv::Layout layout;
    layout.addColumn({"id", bcsv::ColumnType::INT32});
    layout.addColumn({"value", bcsv::ColumnType::DOUBLE});
    layout.addColumn({"name", bcsv::ColumnType::STRING});
    return layout;
}

void setRow(bcsv::Row& row) {
    row.set(0, int32_t(7));
    row.set(1, 2.5);
    row.set(2, std::string("abc"));
}

/// One row through this layout serializes to exactly these bytes.
constexpr const char* kRowCsv = "7,2.5,\"abc\"\n";
/// Header line for the same layout (string cells are always quoted).
constexpr const char* kHeaderCsv = "\"id\",\"value\",\"name\"\n";

/// Fails every write by reporting a short xsputn: basic_ostream::write then
/// sets badbit on the stream.
class ShortWriteBuf final : public std::streambuf {
public:
    size_t writeCalls = 0;
    std::streamsize requestedBytes = 0;

protected:
    std::streamsize xsputn(const char*, std::streamsize n) override {
        ++writeCalls;
        requestedBytes += n;
        return n > 0 ? n - 1 : n;   // short write
    }
    int_type overflow(int_type) override { return traits_type::eof(); }
};

/// Has no put area, so the default xsputn calls overflow() for the first
/// character, which throws.  basic_ostream::write turns the exception into
/// badbit instead of letting it escape.
class ThrowingOverflowBuf final : public std::streambuf {
public:
    size_t overflowCalls = 0;

    ThrowingOverflowBuf() { setp(nullptr, nullptr); }

protected:
    int_type overflow(int_type) override {
        ++overflowCalls;
        throw std::ios_base::failure("simulated stream buffer write failure");
    }
};

/// Accepts every byte (header and row writes succeed) and fails only when the
/// stream is flushed - like a full disk that shows up when the last buffered
/// bytes are written.
class FlushFailBuf final : public std::streambuf {
public:
    std::string bytes;

protected:
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        bytes.append(s, static_cast<size_t>(n));
        return n;
    }
    int_type overflow(int_type ch) override {
        if (!traits_type::eq_int_type(ch, traits_type::eof())) {
            bytes.push_back(traits_type::to_char_type(ch));
        }
        return traits_type::not_eof(ch);
    }
    int sync() override { return -1; }   // the flush fails
};

/// Assert the full close() failure contract on a writer whose output failed.
void expectCloseFailure(bcsv::CsvWriter<bcsv::Layout>& writer) {
    std::string what;
    bool threwRuntimeError = false;
    try {
        writer.close();
    } catch (const std::runtime_error& ex) {
        threwRuntimeError = true;
        what = ex.what();
    } catch (const std::exception& ex) {
        ADD_FAILURE() << "close() threw a non-runtime_error exception: " << ex.what();
        return;
    }

    EXPECT_TRUE(threwRuntimeError) << "close() must throw std::runtime_error";
    EXPECT_FALSE(what.empty()) << "the std::runtime_error must carry a message";
    EXPECT_NE(what.find("I/O failure"), std::string::npos) << what;
    EXPECT_FALSE(writer.isOpen()) << "close() must leave the writer closed";
    EXPECT_FALSE(writer.getErrorMsg().empty());
    EXPECT_EQ(writer.getErrorMsg(), what);

    EXPECT_NO_THROW(writer.close()) << "a second close() must be a no-op";
    EXPECT_FALSE(writer.isOpen());
}

} // namespace

// ============================================================================
// (a) Failure during writeRow()
// ============================================================================

TEST(CsvWriterFailTest, ShortWriteInWriteRow_CloseThrows) {
    const bcsv::Layout layout = makeLayout();
    ShortWriteBuf buf;
    std::ostream os(&buf);
    bcsv::CsvWriter<bcsv::Layout> writer(layout);

    // No header, so the first (and failing) write is the row itself.
    ASSERT_TRUE(writer.open(os, /*includeHeader=*/false));
    EXPECT_TRUE(writer.isOpen());
    EXPECT_FALSE(os.fail());

    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());
    EXPECT_TRUE(os.fail()) << "a short write must set badbit on the stream";
    EXPECT_EQ(buf.writeCalls, 1u);
    EXPECT_EQ(buf.requestedBytes, static_cast<std::streamsize>(std::string(kRowCsv).size()));

    expectCloseFailure(writer);
}

TEST(CsvWriterFailTest, ThrowingOverflowInWriteRow_CloseThrows) {
    const bcsv::Layout layout = makeLayout();
    ThrowingOverflowBuf buf;
    std::ostream os(&buf);
    bcsv::CsvWriter<bcsv::Layout> writer(layout);

    ASSERT_TRUE(writer.open(os, /*includeHeader=*/false));
    EXPECT_TRUE(writer.isOpen());

    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow())
        << "the exception from overflow() must surface as badbit, not escape";
    EXPECT_TRUE(os.fail());
    EXPECT_GE(buf.overflowCalls, 1u);

    expectCloseFailure(writer);
}

TEST(CsvWriterFailTest, ShortWriteInHeader_OpenStillReturnsTrue_CloseThrows) {
    const bcsv::Layout layout = makeLayout();
    ShortWriteBuf buf;
    std::ostream os(&buf);
    bcsv::CsvWriter<bcsv::Layout> writer(layout);

    // open(std::ostream&) writes the header without checking the stream state.
    EXPECT_TRUE(writer.open(os, /*includeHeader=*/true));
    EXPECT_TRUE(writer.isOpen());
    EXPECT_TRUE(os.fail()) << "the header write itself failed";
    EXPECT_EQ(buf.writeCalls, 1u);
    EXPECT_EQ(buf.requestedBytes, static_cast<std::streamsize>(std::string(kHeaderCsv).size()));

    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());

    expectCloseFailure(writer);
}

TEST(CsvWriterFailTest, OpenOnAlreadyFailedStream_ReturnsTrue_CloseThrows) {
    const bcsv::Layout layout = makeLayout();
    ThrowingOverflowBuf buf;
    std::ostream os(&buf);
    os.setstate(std::ios::badbit);   // stream already failed before open()
    ASSERT_TRUE(os.fail());

    bcsv::CsvWriter<bcsv::Layout> writer(layout);
    EXPECT_TRUE(writer.open(os, /*includeHeader=*/true))
        << "open(std::ostream&) does not inspect the stream state";
    EXPECT_TRUE(writer.isOpen());

    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());

    expectCloseFailure(writer);
}

// ============================================================================
// (b) Failure only at the final flush
// ============================================================================

TEST(CsvWriterFailTest, FlushFailureAtClose_CloseThrows) {
    const bcsv::Layout layout = makeLayout();
    FlushFailBuf buf;
    std::ostream os(&buf);
    bcsv::CsvWriter<bcsv::Layout> writer(layout);

    ASSERT_TRUE(writer.open(os, /*includeHeader=*/true));
    EXPECT_TRUE(writer.isOpen());

    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());
    EXPECT_FALSE(os.fail()) << "all bytes were accepted; only the flush fails";

    const std::string expected = std::string(kHeaderCsv) + kRowCsv;
    EXPECT_EQ(buf.bytes, expected);

    expectCloseFailure(writer);
    EXPECT_EQ(buf.bytes, expected) << "the buffered bytes must still have been handed over";
}

// ============================================================================
// The writer is reusable after a throwing close()
// ============================================================================

TEST(CsvWriterFailTest, WriterIsReusableAfterCloseFailure) {
    const bcsv::Layout layout = makeLayout();
    ShortWriteBuf bad;
    std::ostream bad_os(&bad);
    bcsv::CsvWriter<bcsv::Layout> writer(layout);

    ASSERT_TRUE(writer.open(bad_os, /*includeHeader=*/false));
    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());
    expectCloseFailure(writer);
    EXPECT_EQ(writer.rowCount(), 0u) << "close() resets the row counter even on failure";

    // A later open() on a working stream starts clean and reports no error.
    std::ostringstream good;
    ASSERT_TRUE(writer.open(good, /*includeHeader=*/true));
    EXPECT_TRUE(writer.getErrorMsg().empty());
    setRow(writer.row());
    EXPECT_NO_THROW(writer.writeRow());
    EXPECT_NO_THROW(writer.close());
    EXPECT_FALSE(writer.isOpen());
    EXPECT_EQ(good.str(), std::string(kHeaderCsv) + kRowCsv);
    EXPECT_EQ(writer.rowCount(), 0u);
}
