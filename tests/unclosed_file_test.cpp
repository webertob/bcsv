/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file unclosed_file_test.cpp
 * @brief Files whose writer never reached close(), and footers that disagree with the packets.
 *
 * A writer ended by a crash or SIGKILL leaves no footer and usually a cut last
 * packet. Up to 1.5.24:
 *   - ReaderDirectAccess::open(path, true) (Python count_rows(), C
 *     bcsv_reader_open_ex) re-found the same packet header forever and grew
 *     the index without bound;
 *   - bcsvRepair wrote a footer one batch packet short, and its --dry-run
 *     counted differently;
 *   - direct access served rows by an index that disagreed with the packets.
 *
 * Every packet file codec x row codec is written with several packets and cut
 * at many points: exactly at a packet boundary, inside a packet header, inside
 * a payload, at the last byte of a packet, at the footer start (no footer),
 * inside the footer and not at all. Asserted for each cut:
 *   - the footer rebuild terminates within a bound and indexes the complete rows,
 *     and direct access reads them correctly;
 *   - the sequential Reader delivers the same rows, all correct, and no error;
 *   - bcsvRepair (-o, --in-place, --dry-run): footer rows == rows the
 *     sequential reader delivers from the result == dry-run rows.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#  include <signal.h>
#  include <thread>
#endif

#include <bcsv/bcsv.h>
#include "test_temp_utils.h"

using namespace bcsv;
namespace fs = std::filesystem;

namespace {

enum class RowKind { Flat, ZoH, Delta, DeltaSparse };

struct CodecCase {
    const char* name;
    RowKind     row;
    size_t      level;   // 0 = packet, > 0 = packet_lz4 (or batch with the flag)
    FileFlags   flags;
};

std::string caseName(const ::testing::TestParamInfo<CodecCase>& info) {
    return info.param.name;
}

constexpr size_t ROWS = 24000;        // Delta/ZoH: ~5 packets of 64 KB, Flat: ~25
constexpr size_t PACKET_KB = 64;      // MIN_PACKET_SIZE
constexpr size_t HASH_COLS = 4;

// Values change every third row, so ZoH and Delta have whole-row repeats to
// encode; the hash columns keep the changing rows incompressible.
int64_t     valueT(size_t i) { return static_cast<int64_t>(i / 3); }
double      valueX(size_t i) { return static_cast<double>(i / 3) * 0.5; }
std::string valueS(size_t i) { return "s" + std::to_string(i / 7); }
bool        valueB(size_t i) { return (i / 5) % 2 != 0; }
uint64_t    valueH(size_t i, size_t k) {   // splitmix64
    uint64_t z = (i / 3) * HASH_COLS + k + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Layout makeLayout() {
    Layout layout;
    layout.addColumn({"t", ColumnType::INT64});
    layout.addColumn({"x", ColumnType::DOUBLE});
    layout.addColumn({"s", ColumnType::STRING});
    layout.addColumn({"b", ColumnType::BOOL});
    for (size_t k = 0; k < HASH_COLS; ++k)
        layout.addColumn({"h" + std::to_string(k), ColumnType::UINT64});
    return layout;
}

template<typename WriterT>
void writeRows(const std::string& path, const CodecCase& cc, FileFlags extra, size_t rows) {
    WriterT w(makeLayout());
    ASSERT_TRUE(w.open(path, true, cc.level, PACKET_KB, cc.flags | extra)) << w.getErrorMsg();
    for (size_t i = 0; i < rows; ++i) {
        w.row().set(0, valueT(i));
        w.row().set(1, valueX(i));
        w.row().set(2, valueS(i));
        w.row().set(3, valueB(i));
        for (size_t k = 0; k < HASH_COLS; ++k) w.row().set(4 + k, valueH(i, k));
        w.writeRow();
    }
    w.close();
}

void writeFile(const std::string& path, const CodecCase& cc, size_t rows = ROWS) {
    switch (cc.row) {
        case RowKind::Flat:  writeRows<WriterFlat<Layout>>(path, cc, FileFlags::NONE, rows); break;
        case RowKind::ZoH:   writeRows<WriterZoH<Layout>>(path, cc, FileFlags::ZERO_ORDER_HOLD, rows); break;
        case RowKind::Delta: writeRows<WriterDelta<Layout>>(path, cc, FileFlags::DELTA_ENCODING, rows); break;
        case RowKind::DeltaSparse: writeRows<WriterDeltaSparse<Layout>>(path, cc, FileFlags::DELTA_SPARSE, rows); break;
    }
}

template<typename RowT>
bool rowMatches(const RowT& row, size_t i) {
    for (size_t k = 0; k < HASH_COLS; ++k)
        if (row.template get<uint64_t>(4 + k) != valueH(i, k)) return false;
    return row.template get<int64_t>(0) == valueT(i) &&
           row.template get<double>(1) == valueX(i) &&
           row.template get<std::string>(2) == valueS(i) &&
           row.template get<bool>(3) == valueB(i);
}

void copyPrefix(const std::string& src, const std::string& dst, uint64_t bytes) {
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing);
    fs::resize_file(dst, bytes);
}

/// Rows the sequential Reader delivers (stops at EOF or at the first error),
/// checking every value. Returns SIZE_MAX if a value is wrong.
size_t sequentialRows(const std::string& path, bool* threw = nullptr) {
    Reader<Layout> r;
    if (!r.open(path)) return 0;
    size_t n = 0;
    try {
        while (r.readNext()) {
            if (!rowMatches(r.row(), n)) return SIZE_MAX;
            ++n;
        }
        if (threw) *threw = false;
    } catch (const std::exception&) {
        if (threw) *threw = true;
    }
    return n;
}

/// Result of ReaderDirectAccess::open(path, rebuildFooter=true) in a child process.
struct RebuildResult {
    bool opened = false;
    bool timed_out = false;
    uint64_t rows = 0;
    std::string err;
};

struct ProcessRun {
    bool timed_out = false;
    bcsv_test::ToolResult result;
};

/// Runs `exe` with `args` (argv, no shell) and waits at most `limit`. On timeout
/// the child is terminated and `timed_out` is set; the test process itself is
/// never ended, so a stuck rebuild fails the test instead of aborting gtest
/// before it writes its XML report.
ProcessRun run_with_timeout(const std::string& exe, const std::vector<std::string>& args,
                            std::chrono::seconds limit) {
    ProcessRun run;
#if defined(_WIN32)
    const std::wstring program = bcsv_test::process_detail::widen(exe);
    std::wstring command_line = bcsv_test::process_detail::quote_argument(program);
    for (const std::string& arg : args) {
        command_line += L" ";
        command_line += bcsv_test::process_detail::quote_argument(bcsv_test::process_detail::widen(arg));
    }
    HANDLE out_file = bcsv_test::process_detail::create_output_file();
    HANDLE err_file = bcsv_test::process_detail::create_output_file();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out_file == INVALID_HANDLE_VALUE || err_file == INVALID_HANDLE_VALUE ||
        nul_in == INVALID_HANDLE_VALUE) {
        if (out_file != INVALID_HANDLE_VALUE) CloseHandle(out_file);
        if (err_file != INVALID_HANDLE_VALUE) CloseHandle(err_file);
        if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
        run.result.err = "run_with_timeout: cannot create temporary files";
        return run;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul_in;
    si.hStdOutput = out_file;
    si.hStdError = err_file;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd(command_line.begin(), command_line.end());
    cmd.push_back(L'\0');
    const DWORD timeout_ms = static_cast<DWORD>(
        std::chrono::duration_cast<std::chrono::milliseconds>(limit).count());
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi)) {
        const DWORD waited = WaitForSingleObject(pi.hProcess, timeout_ms);
        if (waited == WAIT_TIMEOUT) {
            run.timed_out = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, INFINITE);
        }
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) run.result.exit_code = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        run.result.out = bcsv_test::process_detail::read_output_file(out_file);
        run.result.err = bcsv_test::process_detail::read_output_file(err_file);
    } else {
        run.result.err = "run_with_timeout: CreateProcessW failed for \"" + exe +
                         "\": error " + std::to_string(static_cast<unsigned long>(GetLastError()));
    }
    CloseHandle(out_file);
    CloseHandle(err_file);
    CloseHandle(nul_in);
#else
    const int out_fd = bcsv_test::process_detail::create_output_file();
    const int err_fd = bcsv_test::process_detail::create_output_file();
    if (out_fd < 0 || err_fd < 0) {
        if (out_fd >= 0) ::close(out_fd);
        if (err_fd >= 0) ::close(err_fd);
        run.result.err = "run_with_timeout: cannot create temporary output files";
        return run;
    }
    std::string executable = exe;
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(executable);
    for (const std::string& arg : args) storage.push_back(arg);
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& s : storage) argv.push_back(&s[0]);
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        run.result.err = "run_with_timeout: fork failed";
        ::close(out_fd);
        ::close(err_fd);
        return run;
    }
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull != STDIN_FILENO && devnull != STDOUT_FILENO && devnull != STDERR_FILENO)
                ::close(devnull);
        }
        ::dup2(out_fd, STDOUT_FILENO);
        ::dup2(err_fd, STDERR_FILENO);
        if (out_fd != STDOUT_FILENO && out_fd != STDERR_FILENO) ::close(out_fd);
        if (err_fd != STDOUT_FILENO && err_fd != STDERR_FILENO && err_fd != out_fd) ::close(err_fd);
        ::execv(executable.c_str(), argv.data());
        ::_exit(127);   // exec failed
    }

    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + limit;
    bool exited = false;
    for (;;) {
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            exited = true;
            break;
        }
        if (waited < 0 && errno != EINTR) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            run.timed_out = true;
            ::kill(pid, SIGKILL);
            int ignored = 0;
            while (::waitpid(pid, &ignored, 0) < 0 && errno == EINTR) {}
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (exited) {
        if (WIFEXITED(status)) run.result.exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) run.result.exit_code = -WTERMSIG(status);
    }
    run.result.out = bcsv_test::process_detail::read_output_file(out_fd);
    run.result.err += bcsv_test::process_detail::read_output_file(err_fd);
    ::close(out_fd);
    ::close(err_fd);
#endif
    return run;
}

/// ReaderDirectAccess::open(path, rebuildFooter=true) with a hard time bound:
/// before 1.5.25 it never returned on a footer-less file (and grew without
/// bound), so a regression must fail the test, not hang the suite. The rebuild
/// runs in the bcsv_rebuild_child process (tests/rebuild_child.cpp) because a
/// stuck rebuild cannot be cancelled in-process.
RebuildResult rebuildWithin(const std::string& path, std::chrono::seconds limit) {
    RebuildResult res;
    const std::string helper = bcsv_test::tool_path("bcsv_rebuild_child");
    if (helper.empty() || !fs::exists(helper)) {
        res.err = "bcsv_rebuild_child not found (looked for '" + helper + "')";
        return res;
    }
    const ProcessRun run = run_with_timeout(helper, {path}, limit);
    if (run.timed_out) {
        res.timed_out = true;
        res.err = "footer rebuild did not finish within " + std::to_string(limit.count()) +
                  " s (child terminated): " + path;
        return res;
    }
    if (run.result.exit_code != 0) {
        res.err = run.result.err.empty()
            ? "bcsv_rebuild_child exit code " + std::to_string(run.result.exit_code)
            : bcsv_test::output_tail(run.result.err);
        return res;
    }
    res.opened = true;
    res.rows = std::strtoull(run.result.out.c_str(), nullptr, 10);
    return res;
}

/// "rows_recovered": N from bcsvRepair --json; UINT64_MAX if absent.
uint64_t jsonRowsRecovered(const std::string& json) {
    const std::string key = "\"rows_recovered\": ";
    const auto pos = json.find(key);
    if (pos == std::string::npos) return UINT64_MAX;
    return std::strtoull(json.c_str() + pos + key.size(), nullptr, 10);
}

uint64_t footerRows(const std::string& path, bool* ok) {
    std::ifstream is(path, std::ios::binary);
    FileFooter footer;
    *ok = footer.read(is);
    return *ok ? footer.rowCount() : 0;
}

} // namespace

class UnclosedFileTest : public ::testing::TestWithParam<CodecCase> {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string name = std::string(info->test_suite_name()) + "_" + info->name();
        for (auto& ch : name) if (ch == '/') ch = '_';
        dir_ = bcsv_test::unique_temp_dir("unclosed_test_" + name);
        full_ = (dir_ / "full.bcsv").string();
        writeFile(full_, GetParam());

        std::ifstream is(full_, std::ios::binary);
        ASSERT_TRUE(footer_.read(is)) << "the complete file must have a footer";
        fileSize_    = fs::file_size(full_);
        footerStart_ = fileSize_ - footer_.encodedSize();
        ASSERT_GE(footer_.packetIndex().size(), 4u) << "test needs several packets";
        ASSERT_EQ(footer_.rowCount(), ROWS);
    }
    void TearDown() override { fs::remove_all(dir_); }

    /// Offset just past packet k.
    uint64_t packetEnd(size_t k) const {
        const auto& idx = footer_.packetIndex();
        return k + 1 < idx.size() ? idx[k + 1].byte_offset : footerStart_;
    }
    uint64_t rowsBefore(size_t k) const {
        const auto& idx = footer_.packetIndex();
        return k < idx.size() ? idx[k].first_row : ROWS;
    }

    struct Cut { uint64_t bytes; uint64_t completeRows; std::string where; };

    std::vector<Cut> cuts() const {
        std::vector<Cut> c;
        const auto& idx = footer_.packetIndex();
        const size_t n = idx.size();
        // The first two, a middle one and the last two packets.
        for (size_t k : {size_t{0}, size_t{1}, n / 2, n - 2, n - 1}) {
            const uint64_t off = idx[k].byte_offset;
            const uint64_t end = packetEnd(k);
            const std::string p = "packet " + std::to_string(k);
            c.push_back({off,                 rowsBefore(k), "at the start of " + p});
            c.push_back({off + 7,             rowsBefore(k), "inside the header of " + p});
            c.push_back({off + 16 + 3,        rowsBefore(k), "at the payload start of " + p});
            c.push_back({off + (end - off) / 2, rowsBefore(k), "in the middle of " + p});
            c.push_back({end - 1,             rowsBefore(k), "at the last byte of " + p});
        }
        c.push_back({footerStart_,      ROWS, "at the footer start (no footer)"});
        c.push_back({footerStart_ + 10, ROWS, "inside the footer"});
        c.push_back({fileSize_ - 1,     ROWS, "at the last footer byte"});
        c.push_back({fileSize_,         ROWS, "not cut"});
        return c;
    }

    bool isBatch() const {
        return (GetParam().flags & FileFlags::BATCH_COMPRESS) != FileFlags::NONE && GetParam().level > 0;
    }

    fs::path dir_;
    std::string full_;
    FileFooter footer_;
    uint64_t fileSize_ = 0;
    uint64_t footerStart_ = 0;
};

TEST_P(UnclosedFileTest, RebuildIndexesTheCompleteRows) {
    const std::string cut = (dir_ / "cut.bcsv").string();
    for (const auto& c : cuts()) {
        SCOPED_TRACE("cut " + c.where + " (" + std::to_string(c.bytes) + " bytes)");
        copyPrefix(full_, cut, c.bytes);

        const RebuildResult rb = rebuildWithin(cut, std::chrono::seconds(20));
        ASSERT_FALSE(rb.timed_out) << rb.err;
        ASSERT_TRUE(rb.opened) << rb.err;
        EXPECT_GE(rb.rows, c.completeRows);

        // A plain open does the same: a missing footer is no error (since 1.5.28).
        ReaderDirectAccess<Layout> plain;
        ASSERT_TRUE(plain.open(cut)) << plain.getErrorMsg();
        EXPECT_TRUE(plain.getErrorMsg().empty()) << plain.getErrorMsg();
        EXPECT_EQ(plain.rowCount(), rb.rows);

        // Direct access serves exactly those rows, correctly.
        ReaderDirectAccess<Layout> da;
        ASSERT_TRUE(da.open(cut, true)) << da.getErrorMsg();
        for (size_t i = 0; i < da.rowCount(); ++i) {
            ASSERT_TRUE(da.read(i)) << "row " << i << ": " << da.getErrorMsg();
            ASSERT_TRUE(rowMatches(da.row(), i)) << "row " << i;
        }
        EXPECT_FALSE(da.read(da.rowCount()));

        // The sequential Reader delivers the same rows and ends without an
        // error: the complete packets, and with the row-framed codecs also the
        // complete rows of a cut packet.
        bool threw = true;
        const size_t seq = sequentialRows(cut, &threw);
        ASSERT_NE(seq, SIZE_MAX) << "the sequential reader returned a wrong value";
        EXPECT_FALSE(threw);
        EXPECT_EQ(seq, rb.rows);
        if (isBatch()) {
            EXPECT_EQ(seq, c.completeRows);
        }
    }
}

TEST_P(UnclosedFileTest, RepairFooterMatchesSequentialAndDryRun) {
    const std::string tool = bcsv_test::tool_path("bcsvRepair");
    ASSERT_FALSE(tool.empty()) << "bcsvRepair path not found (BCSV_TOOL_DIR / exe dir)";
    ASSERT_TRUE(fs::exists(tool)) << tool;

    const std::string cut      = (dir_ / "cut.bcsv").string();
    const std::string repaired = (dir_ / "repaired.bcsv").string();
    const std::string inplace  = (dir_ / "inplace.bcsv").string();
    for (const auto& c : cuts()) {
        SCOPED_TRACE("cut " + c.where + " (" + std::to_string(c.bytes) + " bytes)");
        copyPrefix(full_, cut, c.bytes);
        copyPrefix(full_, inplace, c.bytes);

        const bcsv_test::ToolResult dry =
            bcsv_test::run_tool(tool, {"-i", cut, "--dry-run", "--json"});
        const bcsv_test::ToolResult cp =
            bcsv_test::run_tool(tool, {"-i", cut, "-o", repaired, "--json"});
        bcsv_test::ToolResult ip =
            bcsv_test::run_tool(tool, {"-i", inplace, "--in-place", "--json"});
        ASSERT_EQ(dry.exit_code, 0) << bcsv_test::tool_message(dry);
        ASSERT_EQ(cp.exit_code, 0) << bcsv_test::tool_message(cp);
        const uint64_t dryRows = jsonRowsRecovered(dry.out);
        if (dryRows == 0 && c.bytes > footer_.packetIndex()[0].byte_offset + sizeof(PacketHeader)) {
            // No row at all: the header is suspect, so the file is not touched without a backup.
            ASSERT_EQ(ip.exit_code, 1) << bcsv_test::tool_message(ip);
            ASSERT_EQ(fs::file_size(inplace), c.bytes);
            ip = bcsv_test::run_tool(tool, {"-i", inplace, "--in-place", "--backup", "--json"});
        }
        ASSERT_EQ(ip.exit_code, 0) << bcsv_test::tool_message(ip);
        EXPECT_EQ(dryRows, jsonRowsRecovered(cp.out));
        EXPECT_EQ(dryRows, jsonRowsRecovered(ip.out));

        for (const std::string& out : {repaired, inplace}) {
            bool ok = false;
            const uint64_t fRows = footerRows(out, &ok);
            ASSERT_TRUE(ok) << "repaired file has no valid footer: " << out;
            bool threw = true;
            const size_t seq = sequentialRows(out, &threw);
            ASSERT_NE(seq, SIZE_MAX) << "wrong value in " << out;
            EXPECT_FALSE(threw) << "the sequential reader fails on the repaired file " << out;
            EXPECT_EQ(fRows, seq) << out;
            EXPECT_EQ(fRows, dryRows) << out;
            EXPECT_GE(fRows, c.completeRows) << out;
            if (isBatch()) {
                EXPECT_EQ(fRows, c.completeRows) << out;
            }

            ReaderDirectAccess<Layout> da;
            ASSERT_TRUE(da.open(out)) << da.getErrorMsg();
            for (size_t i = 0; i < da.rowCount(); ++i) {
                ASSERT_TRUE(da.read(i)) << out << " row " << i << ": " << da.getErrorMsg();
                ASSERT_TRUE(rowMatches(da.row(), i)) << out << " row " << i;
            }
        }
    }
}

// A footer that disagrees with the packets (1.5.24's bcsvRepair wrote one a
// batch packet short): direct access must refuse the rows it cannot place
// instead of serving the wrong ones, and the sequential reader is unaffected.
TEST_P(UnclosedFileTest, InconsistentFooterIsReportedNotServed) {
    const auto& idx = footer_.packetIndex();
    const uint64_t lastFirst = idx.back().first_row;
    struct Variant { const char* what; PacketIndex index; uint64_t rows; bool opens; };
    const PacketIndex withoutLast(idx.begin(), idx.end() - 1);
    const std::vector<Variant> variants = {
        // last first_row == row_count: may be a legitimate trailing empty
        // packet (flush+close), so direct open accepts it; the rows the footer
        // does not assign are absent from direct access, while sequential
        // reading follows the packets.
        {"row count one packet short",            idx,         lastFirst, true},
        {"row count a few rows short",            idx,         ROWS - 5,  true},
        {"row count a few rows long",             idx,         ROWS + 5,  true},
        {"last packet missing from the index",    withoutLast, lastFirst, true},
        {"last packet missing, row count intact", withoutLast, ROWS,      true},
    };
    const std::string path = (dir_ / "inconsistent.bcsv").string();
    for (const auto& v : variants) {
        SCOPED_TRACE(v.what);
        copyPrefix(full_, path, footerStart_);
        {
            std::ofstream os(path, std::ios::binary | std::ios::app);
            FileFooter bad(v.index, v.rows);
            ASSERT_TRUE(bad.write(os));
        }
        ReaderDirectAccess<Layout> da;
        if (!v.opens) {
            EXPECT_FALSE(da.open(path));
            EXPECT_FALSE(da.isOpen());
            // The sequential reader follows the packets, unaffected by the footer.
            bool threw = true;
            EXPECT_EQ(sequentialRows(path, &threw), ROWS);
            EXPECT_FALSE(threw);
            continue;
        }
        ASSERT_TRUE(da.open(path)) << da.getErrorMsg();
        ASSERT_EQ(da.rowCount(), v.rows);
        // The index is right up to its last entry; that packet is assigned
        // [affectedFrom, v.rows) but holds [affectedFrom, actualEnd).
        const uint64_t affectedFrom = v.index.back().first_row;
        const uint64_t actualEnd = v.index.size() < idx.size() ? idx[v.index.size()].first_row : ROWS;
        for (size_t i = 0; i < affectedFrom; ++i) {
            ASSERT_TRUE(da.read(i)) << "row " << i << ": " << da.getErrorMsg();
            ASSERT_TRUE(rowMatches(da.row(), i)) << "row " << i;
        }
        if (v.rows == actualEnd) {
            for (size_t i = affectedFrom; i < v.rows; ++i) {
                ASSERT_TRUE(da.read(i)) << "row " << i << ": " << da.getErrorMsg();
                ASSERT_TRUE(rowMatches(da.row(), i)) << "row " << i;
            }
        } else {
            // A row the index places in a packet that disagrees with it is
            // refused, not served from the wrong place.
            for (size_t i = affectedFrom; i < v.rows; i += 97) {
                EXPECT_FALSE(da.read(i)) << "row " << i << " served from a packet the index misplaces";
                EXPECT_NE(da.getErrorMsg().find("footer inconsistent"), std::string::npos)
                    << da.getErrorMsg();
            }
        }
        EXPECT_FALSE(da.read(v.rows));
        // The sequential reader follows the packets: every row, all correct. Only a
        // footer that says more shows that rows are missing.
        bool threw = true;
        EXPECT_EQ(sequentialRows(path, &threw), ROWS);
        EXPECT_EQ(threw, v.rows > ROWS);
    }
}

const CodecCase kCodecCases[] = {
    CodecCase{"Packet_Flat",      RowKind::Flat,  0, FileFlags::NONE},
    CodecCase{"Packet_ZoH",       RowKind::ZoH,   0, FileFlags::NONE},
    CodecCase{"Packet_Delta",     RowKind::Delta, 0, FileFlags::NONE},
    CodecCase{"Packet_DeltaSparse", RowKind::DeltaSparse, 0, FileFlags::NONE},
    CodecCase{"PacketLZ4_Flat",   RowKind::Flat,  1, FileFlags::NONE},
    CodecCase{"PacketLZ4_ZoH",    RowKind::ZoH,   1, FileFlags::NONE},
    CodecCase{"PacketLZ4_Delta",  RowKind::Delta, 6, FileFlags::NONE},
#ifdef BCSV_HAS_BATCH_CODEC
    CodecCase{"Batch_Flat",       RowKind::Flat,  1, FileFlags::BATCH_COMPRESS},
    CodecCase{"Batch_ZoH",        RowKind::ZoH,   1, FileFlags::BATCH_COMPRESS},
    CodecCase{"Batch_Delta",      RowKind::Delta, 6, FileFlags::BATCH_COMPRESS},
    CodecCase{"Batch_DeltaSparse", RowKind::DeltaSparse, 6, FileFlags::BATCH_COMPRESS},
#endif
#ifdef BCSV_HAS_ZSTD
    CodecCase{"Zstd_Flat",        RowKind::Flat,  1, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
    CodecCase{"Zstd_ZoH",         RowKind::ZoH,   1, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
    CodecCase{"Zstd_Delta",       RowKind::Delta, 6, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
#endif
};

INSTANTIATE_TEST_SUITE_P(PacketCodecs, UnclosedFileTest, ::testing::ValuesIn(kCodecCases), caseName);

// Stream-mode files have no packets and no footer by design: the rebuild
// counts the rows the sequential reader delivers (0 up to 1.5.26).
TEST(UnclosedStreamFileTest, RebuildEndsWithoutPackets) {
    const fs::path dir = bcsv_test::unique_temp_dir("unclosed_stream");
    for (size_t level : {size_t{0}, size_t{1}}) {
        SCOPED_TRACE("level " + std::to_string(level));
        const std::string path = (dir / "stream.bcsv").string();
        writeFile(path, CodecCase{"Stream", RowKind::Delta, level, FileFlags::STREAM_MODE});
        const std::string cut = (dir / "stream_cut.bcsv").string();
        copyPrefix(path, cut, fs::file_size(path) * 2 / 3);
        for (const std::string& p : {path, cut}) {
            const RebuildResult rb = rebuildWithin(p, std::chrono::seconds(20));
            ASSERT_FALSE(rb.timed_out) << rb.err;
            ASSERT_TRUE(rb.opened) << rb.err;
            EXPECT_EQ(rb.rows, sequentialRows(p));
        }
        EXPECT_EQ(sequentialRows(path), ROWS);
    }
    fs::remove_all(dir);
}

// Rows can hold any bytes, also those of an end marker 8 bytes before the end of the file.
TEST(UnclosedPacketFileTest, CutRowsThatLookLikeAnEndMarker) {
    const fs::path dir = bcsv_test::unique_temp_dir("unclosed_marker");
    const std::string full = (dir / "full.bcsv").string(), cut = (dir / "cut.bcsv").string();
    Layout layout;
    layout.addColumn({"i", ColumnType::INT32});
    layout.addColumn({"j", ColumnType::INT32});
    WriterFlat<Layout> w(layout);
    ASSERT_TRUE(w.open(full, true, 0, 64, FileFlags::NONE)) << w.getErrorMsg();
    for (int i = 0; i < 20; ++i) { w.row().set(0, int32_t{-4}); w.row().set(1, int32_t{1}); w.writeRow(); }
    w.close();
    Reader<Layout> whole;
    ASSERT_TRUE(whole.open(full)) << whole.getErrorMsg();
    const uint64_t headerSize = whole.fileHeader().headerSize();
    whole.close();   // Windows does not remove an open file
    size_t before = 0;
    for (uint64_t bytes = headerSize; bytes < fs::file_size(full); ++bytes) {
        SCOPED_TRACE("cut at " + std::to_string(bytes));
        copyPrefix(full, cut, bytes);
        Reader<Layout> r;
        ASSERT_TRUE(r.open(cut)) << r.getErrorMsg();
        size_t n = 0;
        ASSERT_NO_THROW(while (r.readNext()) ++n);
        ASSERT_GE(n, before);
        before = n;
        ReaderDirectAccess<Layout> da;
        ASSERT_TRUE(da.open(cut)) << da.getErrorMsg();
        ASSERT_EQ(da.rowCount(), n);
    }
    EXPECT_EQ(before, 20u);
    fs::remove_all(dir);
}

// A repeat in a zero-order-hold stream is a single zero byte without a checksum. A changed
// one, with another behind it, was read as a longer encoding of 0: a row was gone.
TEST(UnclosedStreamFileTest, DamagedRepeat) {
    const fs::path dir = bcsv_test::unique_temp_dir("unclosed_repeat");
    const std::string path = (dir / "repeats.bcsv").string();
    Layout layout;
    layout.addColumn({"x", ColumnType::INT32});
    for (size_t level : {size_t{0}, size_t{1}}) {
        for (char value : {'\1', '\2'}) {
            SCOPED_TRACE("level " + std::to_string(level) + ", byte " + std::to_string(value));
            {
                WriterZoH<Layout> w(layout);
                ASSERT_TRUE(w.open(path, true, level, 64, FileFlags::STREAM_MODE | FileFlags::ZERO_ORDER_HOLD));
                for (int i = 0; i < 40; ++i) { w.row().set(0, int32_t{i / 20 + 1}); w.writeRow(); }
                w.close();
            }
            {
                std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
                f.seekp(static_cast<std::streamoff>(fs::file_size(path) - 5));
                f.put(value);
            }
            Reader<Layout> r;
            ASSERT_TRUE(r.open(path));
            size_t n = 0;
            EXPECT_THROW(while (r.readNext()) ++n, std::runtime_error);
            EXPECT_EQ(n, 35u);
            r.close();
            ReaderDirectAccess<Layout> da;
            EXPECT_FALSE(da.open(path));
            ASSERT_TRUE(da.open(path, true)) << da.getErrorMsg();
            EXPECT_EQ(da.rowCount(), 35u);
            da.close();
            const std::string tool = bcsv_test::tool_path("bcsvRepair");
            ASSERT_FALSE(tool.empty()) << "bcsvRepair path not found (BCSV_TOOL_DIR / exe dir)";
            const bcsv_test::ToolResult dry =
                bcsv_test::run_tool(tool, {"-i", path, "--dry-run", "--json"});
            ASSERT_EQ(dry.exit_code, 0) << bcsv_test::tool_message(dry);
            EXPECT_EQ(jsonRowsRecovered(dry.out), 35u);
        }
    }
    fs::remove_all(dir);
}

// A damaged repeat that announces 8 bytes of length: the read fails at the end of the file, and
// only the bytes it got show that a whole row follows, so that this is not a cut recording.
TEST(UnclosedStreamFileTest, DamagedRepeatBeforeARow) {
    const fs::path dir = bcsv_test::unique_temp_dir("unclosed_repeat_row");
    const std::string two = (dir / "two.bcsv").string(), path = (dir / "three.bcsv").string();
    Layout layout;
    for (const char* name : {"a", "b", "c"}) layout.addColumn({name, ColumnType::BOOL});
    for (const auto& [file, rows] : {std::pair{two, 2}, std::pair{path, 3}}) {
        WriterZoH<Layout> w(layout);
        ASSERT_TRUE(w.open(file, true, 0, 64, FileFlags::STREAM_MODE | FileFlags::ZERO_ORDER_HOLD));
        for (int i = 0; i < rows; ++i) { w.row().set(0, i == 2); w.writeRow(); }   // row 1 repeats row 0
        w.close();
    }
    {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(fs::file_size(two) - 1));   // the repeat
        f.put('\7');
    }
    Reader<Layout> r;
    ASSERT_TRUE(r.open(path)) << r.getErrorMsg();
    size_t n = 0;
    EXPECT_THROW(while (r.readNext()) ++n, std::runtime_error);
    EXPECT_EQ(n, 1u);
    r.close();
    fs::remove_all(dir);
}

// ── Interrupted files are read without an error (1.5.28) ────────────────────
//
// Up to 1.5.27 readNext() threw where the file ends inside a packet, open()
// failed if that is the first one, and ReaderDirectAccess::open() failed without
// a footer. The complete rows are taken from the framing here, not from a reader.

// Two parameterized suites share these fixture bodies: PacketInterruptedFileTest
// runs all eight methods over the packet codecs; StreamInterruptedFileTest runs
// the six that apply to stream files (no footer, no packets) over the stream
// codecs. The shared bodies live here once; the packet-only ones are only
// instantiated for packet codecs, so no instance skips.
class InterruptedFileTestBase : public ::testing::TestWithParam<CodecCase> {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        std::string name = std::string(info->test_suite_name()) + "_" + info->name();
        for (auto& ch : name) if (ch == '/') ch = '_';
        dir_  = bcsv_test::unique_temp_dir(name);
        full_ = (dir_ / "full.bcsv").string();
        cut_  = (dir_ / "cut.bcsv").string();
        // At least three packets. The last row differs from the one before it, so
        // it is no zero-order-hold repeat.
        const bool lz4 = GetParam().level > 0 && !isBatch() && !isStream();
        rows_ = GetParam().row != RowKind::Flat ? 9001 : lz4 ? 13000 : 4000;
        writeFile(full_, GetParam(), rows_);
        std::ifstream is(full_, std::ios::binary);
        data_.assign(std::istreambuf_iterator<char>(is), {});
        std::istringstream header(data_);
        FileHeader stored;
        Layout layout;
        stored.readFromBinary(header, layout);
        header_ = stored.headerSize();
        findRows();
    }
    void TearDown() override { fs::remove_all(dir_); }

    bool isStream() const { return (GetParam().flags & FileFlags::STREAM_MODE) != FileFlags::NONE; }
    bool isBatch() const { return (GetParam().flags & FileFlags::BATCH_COMPRESS) != FileFlags::NONE; }

    /// Fills row_end_: where each row is complete. In a batch file that is the end
    /// of its packet.
    void findRows() {
        packets_end_ = data_.size();
        if (!isStream()) {
            std::istringstream is(data_);
            FileFooter footer;
            ASSERT_TRUE(footer.read(is));
            index_ = footer.packetIndex();
            ASSERT_GE(index_.size(), 3u);
            packets_end_ = data_.size() - footer.encodedSize();
        }
        if (isBatch()) {
            for (size_t k = 0; k < index_.size(); ++k) {
                row_end_.resize(k + 1 < index_.size() ? index_[k + 1].first_row : rows_, packetEnd(k));
            }
            return;
        }
        size_t pos = header_;
        size_t packet = 0;
        while (pos < packets_end_) {
            if (packet < index_.size() && pos == index_[packet].byte_offset) {
                pos += sizeof(PacketHeader);
                ++packet;
            }
            uint64_t length = 0;
            pos += vleDecode<uint64_t, true>(length, data_.data() + pos, data_.size() - pos);
            if (!isStream() && length == PCKT_TERMINATOR) { pos += sizeof(uint64_t); continue; }
            if (length > 0) pos += length + (isStream() ? sizeof(uint32_t) : 0);
            row_end_.push_back(pos);
        }
        ASSERT_EQ(row_end_.size(), rows_);
    }

    uint64_t packetEnd(size_t k) const {
        return k + 1 < index_.size() ? index_[k + 1].byte_offset : packets_end_;
    }

    size_t completeRows(uint64_t bytes) const {
        return static_cast<size_t>(std::upper_bound(row_end_.begin(), row_end_.end(), bytes) - row_end_.begin());
    }

    /// Positions to cut at, from the largest: every byte around packet starts and
    /// the footer, and others in between.
    std::vector<uint64_t> cuts() const {
        std::vector<uint64_t> c;
        for (uint64_t b = header_; b < data_.size(); b += data_.size() / 60 + 7) c.push_back(b);
        std::vector<uint64_t> spots{header_, packets_end_, row_end_[rows_ / 2]};
        if (!index_.empty()) spots.push_back(index_[1].byte_offset);
        for (uint64_t spot : spots) {
            for (uint64_t b = spot < header_ + 12 ? header_ : spot - 12; b < std::min<uint64_t>(spot + 45, data_.size()); ++b) {
                c.push_back(b);
            }
        }
        for (uint64_t b = packets_end_; b < data_.size(); b += 5) c.push_back(b);
        std::sort(c.begin(), c.end(), std::greater<>());
        c.erase(std::unique(c.begin(), c.end()), c.end());
        return c;
    }

    void put(const std::string& bytes) const {
        std::ofstream os(cut_, std::ios::binary | std::ios::trunc);
        os.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(os.good());
    }

    /// Sequential and indexed reading of cut_ succeed and deliver the same rows,
    /// which is returned. The first `verified` of them must hold the right values.
    size_t readAll(size_t verified) const {
        Reader<Layout> r;
        EXPECT_TRUE(r.open(cut_)) << r.getErrorMsg();
        if (!r.isOpen()) return SIZE_MAX;
        size_t n = 0;
        try {
            for (; r.readNext(); ++n) {
                if (n < verified && !rowMatches(r.row(), n)) {
                    ADD_FAILURE() << "wrong value in row " << n;
                    return SIZE_MAX;
                }
            }
            EXPECT_FALSE(r.readNext());      // and it stays the end
        } catch (const std::exception& ex) {
            ADD_FAILURE() << "readNext() threw after " << n << " rows: " << ex.what();
            return SIZE_MAX;
        }
        EXPECT_TRUE(r.getErrorMsg().empty()) << r.getErrorMsg();

        for (bool rebuild : {false, true}) {
            ReaderDirectAccess<Layout> da;
            EXPECT_TRUE(da.open(cut_, rebuild)) << da.getErrorMsg();
            EXPECT_TRUE(da.getErrorMsg().empty()) << da.getErrorMsg();
            EXPECT_EQ(da.rowCount(), n);
            size_t seq = 0;
            EXPECT_NO_THROW(while (da.readNext()) ++seq);
            EXPECT_EQ(seq, n);
            if (isStream() || rebuild) continue;
            for (size_t i = da.rowCount(); i-- > 0;) {   // backwards, the last packet first
                if (i % 131 != 0 && i + 3 < da.rowCount()) continue;
                if (!da.read(i) || (i < verified && !rowMatches(da.row(), i))) {
                    ADD_FAILURE() << "read(" << i << "): " << da.getErrorMsg();
                    break;
                }
            }
        }
        return n;
    }

    /// Every row of the file is read, with the right values.
    bool readsUnchanged() const {
        Reader<Layout> r;
        if (!r.open(cut_)) return false;
        size_t n = 0;
        try {
            for (; r.readNext(); ++n) if (!rowMatches(r.row(), n)) return false;
        } catch (const std::exception&) { return false; }
        return n == rows_;
    }

    /// readNext() throws, after at least `before` rows.
    void expectDamage(size_t before) const {
        Reader<Layout> r;
        size_t n = 0;
        bool threw = false;
        if (r.open(cut_)) {
            try { while (r.readNext()) ++n; } catch (const std::exception&) { threw = true; }
        } else {
            threw = !r.getErrorMsg().empty();
        }
        EXPECT_TRUE(threw) << "damage was not reported, " << n << " rows";
        EXPECT_GE(n, before);
        EXPECT_LE(n, rows_);
    }

    fs::path     dir_;
    std::string  full_, cut_, data_;
    uint64_t     header_ = 0, packets_end_ = 0;
    size_t       rows_ = 0;
    PacketIndex  index_;
    std::vector<uint64_t> row_end_;

    // Shared test bodies, called by the TEST_P wrappers of the two suites below.
    void runCutAnywhere();
    void runZeroBytesAtTheEnd();
    void runDamagedLastUnit();
    void runChangedByteAnywhere();
    void runFooter();
    void runMissingOrDoubledPacket();
    void runDamageIsStillAnError();
    void runTools();
};

void InterruptedFileTestBase::runCutAnywhere() {
    fs::copy_file(full_, cut_);
        for (uint64_t bytes : cuts()) {
            SCOPED_TRACE("cut at " + std::to_string(bytes) + " of " + std::to_string(data_.size()));
            fs::resize_file(cut_, bytes);
            const size_t complete = completeRows(bytes);
            ASSERT_EQ(readAll(complete), complete);
        }
    }

// After a power loss a file can end with bytes that were never written. Zero bytes
// behind the last complete packet, or row of a stream, are the end of the data. A
// packet or row that is filled up with them is all there and wrong: an error. So are
// zero bytes in place of a packet's end marker, unless a zero byte repeats a row (ZoH).
void InterruptedFileTestBase::runZeroBytesAtTheEnd() {
    std::vector<uint64_t> all = cuts();
    all.insert(all.end(), {row_end_[rows_ / 3], row_end_.back(), packets_end_});
    if (!index_.empty()) all.push_back(index_[2].byte_offset);
    const bool zoh = GetParam().row == RowKind::ZoH;
    size_t quiet = 0, errors = 0;
    for (size_t k = 0; k < all.size(); k += k + 7 < all.size() - 4 ? 7 : 1) {
        SCOPED_TRACE("zero bytes from " + std::to_string(all[k]));
        const std::string bytes = data_.substr(0, all[k]) + std::string(70000, '\0');
        put(bytes);
        // The data may have zero bytes there itself.
        const uint64_t same = static_cast<uint64_t>(
            std::mismatch(data_.begin(), data_.end(), bytes.begin(), bytes.end()).first - data_.begin());
        const size_t complete = completeRows(same);
        const bool at_row    = !isBatch() && std::binary_search(row_end_.begin(), row_end_.end(), all[k]);
        const bool at_packet = same == header_ || all[k] == packets_end_ ||
            std::any_of(index_.begin(), index_.end(), [&](const auto& e) { return e.byte_offset == all[k]; });

        Reader<Layout> r;
        size_t n = 0;
        bool threw = false;
        try {
            if (!r.open(cut_)) threw = true;
            else for (; r.readNext(); ++n) {
                if (n < complete) { ASSERT_TRUE(rowMatches(r.row(), n)) << n; }
            }
        } catch (const std::exception&) { threw = true; }
        ASSERT_GE(n, complete);
        if (at_row && !at_packet && !isStream() && !zoh) {
            ASSERT_TRUE(threw) << "no end marker";
        } else if (at_row || at_packet) {
            ASSERT_FALSE(threw);
            // Zero bytes behind a row are repeats in a zero-order-hold file.
            if (!zoh || (at_packet && !isStream())) { ASSERT_EQ(n, complete); }
            ASSERT_EQ(readAll(complete), n);
        } else if (isStream() && !std::binary_search(row_end_.begin(), row_end_.end(), same)) {
            ASSERT_TRUE(threw) << "a row filled up with zero bytes";
        }
        // packet and packet_lz4 rows have no checksum of their own: one that is
        // filled up may pass for complete until the checksum of its packet.
        if (!zoh) { ASSERT_LE(n, complete + (isStream() || isBatch() ? 0 : 1)); }
        ReaderDirectAccess<Layout> da;
        EXPECT_EQ(da.open(cut_), !threw) << da.getErrorMsg();
        ++(threw ? errors : quiet);
    }
    EXPECT_GT(quiet, 0u);
    EXPECT_GT(errors, 0u);
    if (!isStream() && !isBatch() && !zoh) {   // from inside the last row on
        put(data_.substr(0, row_end_.back() - 2) + std::string(70000, '\0'));
        Reader<Layout> r;
        ASSERT_TRUE(r.open(cut_)) << r.getErrorMsg();
        EXPECT_THROW(while (r.readNext()) {}, std::runtime_error);
    }
}

// The last packet or row is all there but wrong. That is damage, whatever follows:
// nothing, zero bytes or other bytes.
void InterruptedFileTestBase::runDamagedLastUnit() {
    const uint64_t last = isStream() ? row_end_[rows_ - 2] : index_.back().byte_offset;
    const size_t before = completeRows(last);
    std::vector<uint64_t> spots{(last + packets_end_) / 2, packets_end_ - 1, packets_end_ - 4};
    if (!isStream()) spots.insert(spots.end(), {last, last + 5, last + 13, packets_end_ - 8});
    for (uint64_t spot : spots) {
        for (const std::string& tail : {std::string(), std::string(1, '\0'), std::string(5000, '\0'), std::string(300, '\x7f')}) {
            SCOPED_TRACE("byte " + std::to_string(spot) + " changed, then " + std::to_string(tail.size()) + " bytes");
            std::string bytes = data_.substr(0, packets_end_);
            bytes[spot] ^= 0x55;
            put(bytes + tail);
            expectDamage(before);
            ReaderDirectAccess<Layout> da;
            EXPECT_FALSE(da.open(cut_));
            EXPECT_NE(da.getErrorMsg().find("damaged after row"), std::string::npos) << da.getErrorMsg();
        }
    }
    // Bytes that are no packet or row
    put(data_.substr(0, last) + std::string(300, '\x7f'));
    expectDamage(before);
}

// One changed byte anywhere in a file is an error, not a short or wrong result.
void InterruptedFileTestBase::runChangedByteAnywhere() {
    // In the last rows of a stream file a wrong length looks like the end of the file.
    const uint64_t end = isStream() ? row_end_[rows_ - 200] : data_.size();
    for (uint64_t at = header_; at < end; at += at + 80 < packets_end_ ? data_.size() / 150 + 1 : 1) {
        SCOPED_TRACE("byte " + std::to_string(at) + " of " + std::to_string(data_.size()));
        std::string bytes = data_;
        bytes[at] ^= 0x55;
        put(bytes);
        // Another compressed block can have the same content: a match copied from elsewhere. Nothing is damaged then.
        if (isBatch() && readsUnchanged()) continue;
        expectDamage(isBatch() ? completeRows(at) : 0);
        if (HasFailure()) return;
        if (!isStream() && at < index_.back().byte_offset) {   // and without the footer
            put(bytes.substr(0, packets_end_));
            expectDamage(0);
            if (HasFailure()) return;
        }
    }
}

// A cut footer is the end of an interrupted file, a changed one is damage - also if
// it is not complete. Packet files only.
void InterruptedFileTestBase::runFooter() {
    put(data_ + std::string(100, '\0'));
    EXPECT_EQ(readAll(rows_), rows_);
    std::string bytes = data_;
    bytes[packets_end_ + 4 + 16 + 2] ^= 0x55;     // offset of the second packet
    for (size_t size : {data_.size(), data_.size() - 1, data_.size() - 23}) {
        SCOPED_TRACE(size);
        put(bytes.substr(0, size));
        expectDamage(rows_);
        ReaderDirectAccess<Layout> da;
        EXPECT_FALSE(da.open(cut_));
        ASSERT_TRUE(da.open(cut_, true)) << da.getErrorMsg();
        EXPECT_EQ(da.rowCount(), rows_);
    }
}

// Every packet is intact, but one is gone, or is there twice. Packet files only.
void InterruptedFileTestBase::runMissingOrDoubledPacket() {
    const size_t last = index_.size() - 1;
    for (size_t k : {size_t{0}, size_t{1}, last}) {
        const uint64_t from = index_[k].byte_offset;
        const size_t next_row = k < last ? static_cast<size_t>(index_[k + 1].first_row) : rows_;
        for (bool footer : {true, false}) {
            SCOPED_TRACE("packet " + std::to_string(k) + (footer ? "" : ", no footer"));
            const std::string file = footer ? data_ : data_.substr(0, packets_end_);
            put(file.substr(0, packetEnd(k)) + file.substr(from));
            expectDamage(next_row);
            if (footer && k + 2 < index_.size()) {   // the index now leads to the copy
                ReaderDirectAccess<Layout> da;
                ASSERT_TRUE(da.open(cut_)) << da.getErrorMsg();
                EXPECT_FALSE(da.read(next_row));
            }
            if (k == last && !footer) continue;   // simply ends earlier
            put(file.substr(0, from) + file.substr(packetEnd(k)));
            expectDamage(static_cast<size_t>(index_[k].first_row));
        }
    }
    put(data_.substr(0, header_) + data_.substr(packets_end_));   // the footer only
    expectDamage(0);
}

void InterruptedFileTestBase::runDamageIsStillAnError() {
    const size_t middle = isStream() ? rows_ / 2 : static_cast<size_t>(index_[1].first_row);
    const uint64_t from = isStream() ? row_end_[middle - 1] : index_[1].byte_offset;
    const uint64_t to   = isStream() ? row_end_[middle + 2] : index_[2].byte_offset;
    std::string bytes = data_;
    bytes[(from + to) / 2] ^= 0x55;

    // A closed file (stream files are never closed with a footer)
    put(bytes);
    expectDamage(middle);
    // An interrupted one: valid data follows the damage
    put(bytes.substr(0, packets_end_ - 3));
    expectDamage(middle);
    ReaderDirectAccess<Layout> da;
    if (isStream()) {
        EXPECT_FALSE(da.open(cut_));
        return;
    }

    if (!isBatch()) {   // an open does not read all of a batch file
        EXPECT_FALSE(da.open(cut_));
        EXPECT_NE(da.getErrorMsg().find("damaged after row"), std::string::npos) << da.getErrorMsg();
        ASSERT_TRUE(da.open(cut_, true)) << da.getErrorMsg();
        EXPECT_EQ(da.rowCount(), middle);
        da.close();
    }

    // The last packet: a footer behind it proves that it was finished, also if
    // only its start is left.
    bytes = data_;
    bytes[(index_.back().byte_offset + packets_end_) / 2] ^= 0x55;
    for (size_t size : {data_.size(), static_cast<size_t>(packets_end_ + 24)}) {
        put(bytes.substr(0, size));
        expectDamage(static_cast<size_t>(index_.back().first_row));
    }

    // A damaged footer
    bytes = data_;
    bytes[bytes.size() - 3] ^= 0x55;
    put(bytes);
    EXPECT_FALSE(da.open(cut_));
    ASSERT_TRUE(da.open(cut_, true)) << da.getErrorMsg();
    EXPECT_EQ(da.rowCount(), rows_);
}

void InterruptedFileTestBase::runTools() {
    uint64_t bytes = packets_end_ * 7 / 10;
    while (std::binary_search(row_end_.begin(), row_end_.end(), bytes)) ++bytes;   // inside a row
    put(data_.substr(0, bytes));
    const size_t complete = completeRows(bytes);
    const std::string out_path = (dir_ / "out").string();
    const std::string last = std::to_string(valueT(complete - 1)) + ",";

    auto run = [&](const std::string& tool, const std::vector<std::string>& args) {
        std::string shown;
        for (const auto& arg : args) shown += " " + arg;
        const bcsv_test::ToolResult r =
            bcsv_test::run_tool(bcsv_test::tool_path(tool.c_str()), args);
        EXPECT_EQ(r.exit_code, 0) << tool << shown << bcsv_test::tool_message(r);
        return r.out;
    };
    auto lines = [](const std::string& text) { return static_cast<size_t>(std::count(text.begin(), text.end(), '\n')); };

    const std::string head = run("bcsvHead", {"-n", "100000", cut_});
    EXPECT_EQ(lines(head), complete + 1) << bcsv_test::output_tail(head);
    const std::string tail = run("bcsvTail", {"-n", "1", "--no-header", cut_});
    EXPECT_EQ(tail.substr(0, last.size()), last) << bcsv_test::output_tail(tail);
    const std::string csv = run("bcsv2csv", {cut_, "-"});
    EXPECT_EQ(lines(csv), complete + 1) << bcsv_test::output_tail(csv);
    const std::string header = run("bcsvHeader", {"-v", cut_});
    EXPECT_NE(header.find("Row count: " + std::to_string(complete)), std::string::npos)
        << bcsv_test::output_tail(header);
    run("bcsvCompare", {cut_, cut_});
    run("bcsvCast", {"--scan", cut_});
    run("bcsvSampler", {"-c", "X[0][0] >= 0", cut_, out_path});
    EXPECT_EQ(sequentialRows(out_path), complete);

    // The validation reports what reading does not.
    const std::string validate = bcsv_test::tool_path("bcsvValidate");
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{cut_},
          std::vector<std::string>{"-i", cut_, "--compare", cut_}}) {
        const bcsv_test::ToolResult r = bcsv_test::run_tool(validate, args);
        EXPECT_EQ(r.exit_code, 1) << bcsv_test::tool_message(r);
    }
}

// Every packet file codec: all eight methods.
class PacketInterruptedFileTest : public InterruptedFileTestBase {};

TEST_P(PacketInterruptedFileTest, CutAnywhere)            { runCutAnywhere(); }
TEST_P(PacketInterruptedFileTest, ZeroBytesAtTheEnd)      { runZeroBytesAtTheEnd(); }
TEST_P(PacketInterruptedFileTest, DamagedLastUnit)        { runDamagedLastUnit(); }
TEST_P(PacketInterruptedFileTest, ChangedByteAnywhere)    { runChangedByteAnywhere(); }
TEST_P(PacketInterruptedFileTest, Footer)                 { runFooter(); }
TEST_P(PacketInterruptedFileTest, MissingOrDoubledPacket) { runMissingOrDoubledPacket(); }
TEST_P(PacketInterruptedFileTest, DamageIsStillAnError)   { runDamageIsStillAnError(); }
TEST_P(PacketInterruptedFileTest, Tools)                  { runTools(); }

// Stream file codecs: the six methods that apply (no footer, no packets).
class StreamInterruptedFileTest : public InterruptedFileTestBase {};

TEST_P(StreamInterruptedFileTest, CutAnywhere)          { runCutAnywhere(); }
TEST_P(StreamInterruptedFileTest, ZeroBytesAtTheEnd)    { runZeroBytesAtTheEnd(); }
TEST_P(StreamInterruptedFileTest, DamagedLastUnit)      { runDamagedLastUnit(); }
TEST_P(StreamInterruptedFileTest, ChangedByteAnywhere)  { runChangedByteAnywhere(); }
TEST_P(StreamInterruptedFileTest, DamageIsStillAnError) { runDamageIsStillAnError(); }
TEST_P(StreamInterruptedFileTest, Tools)                { runTools(); }

const CodecCase kStreamCases[] = {
    CodecCase{"Stream_Flat",      RowKind::Flat,  0, FileFlags::STREAM_MODE},
    CodecCase{"Stream_ZoH",       RowKind::ZoH,   0, FileFlags::STREAM_MODE},
    CodecCase{"Stream_Delta",     RowKind::Delta, 0, FileFlags::STREAM_MODE},
    CodecCase{"Stream_DeltaSparse", RowKind::DeltaSparse, 0, FileFlags::STREAM_MODE},
    CodecCase{"StreamLZ4_Flat",   RowKind::Flat,  1, FileFlags::STREAM_MODE},
    CodecCase{"StreamLZ4_ZoH",    RowKind::ZoH,   1, FileFlags::STREAM_MODE},
    CodecCase{"StreamLZ4_Delta",  RowKind::Delta, 1, FileFlags::STREAM_MODE},
};
INSTANTIATE_TEST_SUITE_P(PacketCodecs, PacketInterruptedFileTest, ::testing::ValuesIn(kCodecCases), caseName);
INSTANTIATE_TEST_SUITE_P(StreamCodecs, StreamInterruptedFileTest, ::testing::ValuesIn(kStreamCases), caseName);
