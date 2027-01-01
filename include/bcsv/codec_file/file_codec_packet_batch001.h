/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

/**
 * @file file_codec_packet_batch001.h
 * @brief FileCodecPacketBatch001 — async double-buffered file codec that compresses whole packets.
 *
 * Packet-structured file codec with one compressed block per packet (LZ4, or zstd
 * with FileFlags::ZSTD_COMPRESS) and asynchronous double-buffered I/O.  A dedicated
 * background thread owns the stream and performs all compression/decompression
 * and I/O, yielding a flat call-time profile for writeRow() and readRow() on the
 * main thread.
 *
 * Main-thread cost:
 *   writeRow()  = O(memcpy)     — append BLE(len) + data to active raw buffer
 *   readRow()   = O(VLE decode) — decode from pre-decompressed buffer
 *
 * The only stall point is when the background thread has not yet finished
 * processing the previous buffer (back-pressure).
 *
 * Wire format per packet:
 *   PacketHeader (16 bytes)
 *   uint32_t uncompressed_size
 *   uint32_t compressed_size
 *   compressed block (compressed_size bytes)
 *   uint64_t payload_checksum        ← xxHash64 of uncompressed payload
 *
 * Inner uncompressed payload (before compression):
 *   BLE(row_len) | row_bytes         ← repeated for each row
 *   BLE(PCKT_TERMINATOR)
 *
 * Exceptions that occur on the background thread are captured via
 * std::exception_ptr (under mutex_) and re-thrown on the main thread at the
 * next synchronization point: packet boundary, flushPacket(),
 * flushPacketAsync(), or finalize().
 *
 * Threading contract (main thread ↔ one internal BG thread):
 *  - While a BG task is in flight, the BG thread is the only owner of the
 *    stream.  The main thread must not touch the stream — not even to poll
 *    rdstate(); it queries readGood() instead, which answers from
 *    main-thread-owned state (packet_open_).
 *  - The BG thread leaves the stream in a defined state on every task exit
 *    (clears eof/fail bits it caused; EOF is reported exclusively via
 *    bg_has_next_packet_).
 *  - bg_exception_ is written and read only under mutex_.
 */

#include "file_codec_concept.h"
#include "../block_codec.hpp"
#include "file_end.h"
#include "../byte_buffer.h"
#include "../checksum.hpp"
#include "../definitions.h"
#include "../file_header.h"
#include "../file_footer.h"
#include "../packet_header.h"
#include "../vle.hpp"

#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <ostream>
#include <istream>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

namespace bcsv {

class FileCodecPacketBatch001 {
public:
    FileCodecPacketBatch001() = default;

    ~FileCodecPacketBatch001() {
        shutdownBgThread();
    }

    // Non-copyable, non-movable — owns a thread + mutex/CV.
    FileCodecPacketBatch001(const FileCodecPacketBatch001&) = delete;
    FileCodecPacketBatch001& operator=(const FileCodecPacketBatch001&) = delete;
    FileCodecPacketBatch001(FileCodecPacketBatch001&&) = delete;
    FileCodecPacketBatch001& operator=(FileCodecPacketBatch001&&) = delete;

    // ── Setup ────────────────────────────────────────────────────────────

    void setupWrite(std::ostream& os, const FileHeader& header) {
        shutdownBgThread();  // Defensive: clean up if reused without destroy

        os_ptr_ = &os;
        packet_size_limit_ = header.getPacketSize();
        build_index_ = !header.hasFlag(FileFlags::NO_FILE_INDEX);
        packet_index_.clear();

        compressor_.init(blockAlgorithm(header), header.getCompressionLevel());

        raw_a_.clear();
        raw_b_.clear();
        raw_active_ = &raw_a_;
        raw_bg_     = &raw_b_;
        compressed_buf_.clear();
        current_packet_first_row_ = 0;

        startBgThread();
    }

    void setupRead(std::istream& is, const FileHeader& header) {
        shutdownBgThread();  // Defensive: clean up if reused without destroy

        is_ptr_ = &is;
        packet_size_limit_ = header.getPacketSize();
        algorithm_ = blockAlgorithm(header);
        single_packet_ = false;

        read_a_.clear();
        read_b_.clear();
        read_current_ = &read_a_;
        read_next_    = &read_b_;
        read_cursor_  = 0;

        first_packet_pos_ = is.tellg();

        // Read and decompress first packet synchronously on main thread.
        // BG thread is started lazily on first packet boundary (decodeNextRow).
        // This avoids races when the caller reads from the stream between
        // open() and the first decodeNextRow() (e.g. ReaderDirectAccess
        // reading the file footer).
        packet_open_ = readAndDecompressPacket(*is_ptr_, *read_current_);
        packet_first_row_ = next_first_row_;
    }

    // ── Write lifecycle ─────────────────────────────────────────────────

    /// Called before each writeRow().  Returns true if a packet boundary
    /// was crossed (caller resets RowCodec).
    /// Note: BG failures surface at the next packet boundary, flushPacket()
    /// or finalize() — never on the per-row fast path (no locking here).
    bool beginWrite(std::ostream& /*os*/, uint64_t rowCnt) {
        if (raw_active_->size() >= packet_size_limit_) {
            // Close the current packet payload.
            vleEncode<uint64_t, true>(static_cast<uint64_t>(PCKT_TERMINATOR), *raw_active_);

            // Wait for BG to finish any previous work.
            waitForBgIdle();
            rethrowBgException();

            // Hand off active buffer to BG for compression + write.
            bg_first_row_ = current_packet_first_row_;
            std::swap(raw_active_, raw_bg_);
            {
                std::lock_guard<std::mutex> lk(mutex_);
                bg_task_ = BgTask::COMPRESS_WRITE;
            }
            cv_.notify_one();

            // Next packet starts at current rowCnt.
            current_packet_first_row_ = rowCnt;
            return true;  // Boundary crossed
        }

        return false;
    }

    void writeRow(std::ostream& /*os*/, std::span<const std::byte> rowData) {
        if (rowData.empty()) {
            // ZoH repeat: length = 0
            vleEncode<uint64_t, true>(uint64_t{0}, *raw_active_);
            return;
        }

        const size_t row_start = raw_active_->size();
        vleEncode<uint64_t, true>(static_cast<uint64_t>(rowData.size()), *raw_active_);
        size_t offset = raw_active_->size();
        try {
            raw_active_->resize(offset + rowData.size());
        } catch (...) {
            // A length without its row would make the rest of the packet unreadable.
            raw_active_->resize(row_start);
            throw;
        }
        std::memcpy(raw_active_->data() + offset, rowData.data(), rowData.size());
    }

    /// Finalize: flush remaining data, shut down BG thread, write footer.
    /// Any pending BG failure is rethrown unconditionally BEFORE the footer
    /// is written — a file with a corrupt/missing packet must never get a
    /// clean footer.
    void finalize(std::ostream& /*os*/, uint64_t totalRows, const ByteBuffer& footerSection = {}) {
        if (!raw_active_->empty()) {
            // Close the last packet payload.
            vleEncode<uint64_t, true>(static_cast<uint64_t>(PCKT_TERMINATOR), *raw_active_);

            waitForBgIdle();
            rethrowBgException();

            bg_first_row_ = current_packet_first_row_;
            std::swap(raw_active_, raw_bg_);
            {
                std::lock_guard<std::mutex> lk(mutex_);
                bg_task_ = BgTask::COMPRESS_WRITE;
            }
            cv_.notify_one();
        }

        shutdownBgThread();      // waits for any in-flight task, then joins
        rethrowBgException();    // unconditional — surfaces failures from the last packet

        // Write file footer on main thread (BG is stopped).
        FileFooter footer(packet_index_, totalRows, footerSection);
        if (!footer.write(*os_ptr_)) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: footer write failed");
        }
    }

    ByteBuffer& writeBuffer() { return write_buffer_; }

    /// Flush: close the current packet, compress+write synchronously, open a
    /// new packet for subsequent writes. Returns true (packet boundary crossed).
    /// An empty active buffer is always a fresh-packet start for this codec:
    /// either no row was ever written, or the last packet was just handed off
    /// to the BG thread. In both cases the next row written will be the first
    /// row of a new packet for the decoder, which resets its row codec there —
    /// so the writer may resynchronise and must be told (returns true).
    bool flushPacket(std::ostream& /*os*/, uint64_t rowCnt) {
        if (raw_active_->empty()) {
            // The main thread may touch the stream only while the BG thread is
            // idle, and a packet can be in flight here with an empty active
            // buffer: after flushPacketAsync(), or after a beginWrite() hand-off
            // whose row was then rejected (MAX_ROW_LENGTH) — the very case where
            // the caller is told to flush() to resynchronise.
            waitForBgIdle();
            rethrowBgException();
            if (os_ptr_) os_ptr_->flush();
            current_packet_first_row_ = rowCnt;
            return true;   // fresh packet start — caller may reset RowCodec
        }

        // Close current packet payload
        vleEncode<uint64_t, true>(static_cast<uint64_t>(PCKT_TERMINATOR), *raw_active_);

        // Wait for any in-flight BG work, then hand off synchronously
        waitForBgIdle();
        rethrowBgException();

        bg_first_row_ = current_packet_first_row_;
        std::swap(raw_active_, raw_bg_);
        {
            std::lock_guard<std::mutex> lk(mutex_);
            bg_task_ = BgTask::COMPRESS_WRITE;
        }
        cv_.notify_one();

        waitForBgIdle();
        rethrowBgException();

        if (os_ptr_) os_ptr_->flush();

        // Next packet starts at current rowCnt
        current_packet_first_row_ = rowCnt;
        return true;  // boundary crossed — caller must reset RowCodec
    }

    /// Non-blocking flush: closes the packet exactly like flushPacket() — same
    /// bytes, same boundary — but returns once the packet is handed to the BG
    /// thread, which compresses and writes it and then flushes the OS stream.
    /// At most one packet is in flight: if the previous one is still being
    /// written, this waits for it. A BG failure surfaces at the next call
    /// that waits for the BG thread (see the file comment); with an empty
    /// buffer this call does not wait and reports only a failure already seen.
    bool flushPacketAsync(std::ostream& /*os*/, uint64_t rowCnt) {
        if (raw_active_->empty()) {
            // Nothing to hand off. An idle BG thread means the main thread owns
            // the stream and may push out what is buffered (e.g. the header of a
            // file with no rows yet); a task in flight flushes when it ends.
            bool idle;
            {
                std::lock_guard<std::mutex> lk(mutex_);
                idle = (bg_task_ == BgTask::IDLE);
            }
            rethrowBgException();
            if (idle && os_ptr_) os_ptr_->flush();
            current_packet_first_row_ = rowCnt;
            return true;
        }

        vleEncode<uint64_t, true>(static_cast<uint64_t>(PCKT_TERMINATOR), *raw_active_);

        waitForBgIdle();
        rethrowBgException();

        bg_first_row_ = current_packet_first_row_;
        bg_os_flush_  = true;
        std::swap(raw_active_, raw_bg_);
        {
            std::lock_guard<std::mutex> lk(mutex_);
            bg_task_ = BgTask::COMPRESS_WRITE;
        }
        cv_.notify_one();

        current_packet_first_row_ = rowCnt;
        return true;  // boundary crossed — caller must reset RowCodec
    }

    // ── Read lifecycle ──────────────────────────────────────────────────

    /// Note: BG failures (e.g. a corrupt pre-read packet) surface at the
    /// packet boundary inside decodeNextRow() — remaining rows of the
    /// current (validated) packet are served first; no locking per row.
    std::span<const std::byte> readRow(std::istream& /*is*/) {
        packet_boundary_crossed_ = false;

        if (!packet_open_) {
            return EOF_SENTINEL;
        }

        return decodeNextRow();
    }

    // ── Boundary / state signals ────────────────────────────────────────

    /// Reader liveness query — replaces direct stream polling.  The BG
    /// thread may be touching the stream concurrently, so the main thread
    /// must not inspect stream state; packet_open_ is main-thread-owned
    /// and reflects whether more rows may be available.
    bool readGood(std::istream& /*is*/) const noexcept {
        return packet_open_;
    }

    bool packetBoundaryCrossed() const noexcept {
        return packet_boundary_crossed_;
    }

    /// First row of the current packet, by its header (0 if there is none).
    uint64_t packetFirstRow() const noexcept { return packet_first_row_; }

    /// Wait until the BG thread has finished reading ahead. Then the stream belongs
    /// to the main thread until the next packet boundary; it must be put back to
    /// where it was.
    void waitForStream() {
        if (bg_thread_.joinable()) waitForBgIdle();
    }

    void reset() noexcept {
        // No compression context to reset: each packet is a block of its own.
        // Individual packet checksums are handled per-packet in the BG thread.
    }

    /// Seek to a specific packet by absolute file offset and prepare for reading.
    /// Stops the background thread, decompresses the target packet synchronously,
    /// and sets up read_current_ for subsequent readRow() calls. Direct access
    /// reads that one packet: its terminator ends the reading (EOF_SENTINEL)
    /// instead of moving to the next packet, so a packet holding fewer rows
    /// than the file index says shows as EOF, never as rows of the next packet.
    bool seekToPacket(std::istream& is, std::streamoff offset) {
        // Stop BG thread — direct access controls seeking explicitly
        shutdownBgThread();
        single_packet_ = true;

        // Seek to the target packet
        is.clear();
        is.seekg(offset, std::ios::beg);
        if (!is.good()) {
            return false;
        }

        // Read and decompress the target packet synchronously
        read_current_ = &read_a_;
        read_next_    = &read_b_;
        read_cursor_  = 0;
        packet_boundary_crossed_ = true;

        packet_open_ = readAndDecompressPacket(is, *read_current_);
        packet_first_row_ = next_first_row_;
        return packet_open_;
    }

    /// Direct access, after reading the rows the file index assigns to this
    /// packet: the packet must end there. A packet holding more rows than the
    /// index says means the footer disagrees with the packets; serving the
    /// indexed rows would silently drop the rest. Never touches the stream.
    void finishPacketRead(std::istream& /*is*/) {
        if (!packet_open_) return;
        uint64_t rowLen = 0;
        size_t consumed = 0;
        const size_t remaining = read_current_->size() - read_cursor_;
        if (remaining != 0) {
            consumed = vleDecode<uint64_t, true>(
                rowLen, read_current_->data() + read_cursor_, remaining);
        }
        if (remaining == 0 || rowLen != PCKT_TERMINATOR) {
            throw std::runtime_error(
                "FileCodecPacketBatch001::finishPacketRead: packet holds more rows than the file index says");
        }
        if (consumed != remaining) {
            throw std::runtime_error(
                "FileCodecPacketBatch001::finishPacketRead: trailing bytes after packet terminator");
        }
    }

    /// Walk one batch packet (see PacketScan). `is` is positioned at
    /// `payloadStart`, just after the PacketHeader. With `verify` false the
    /// packet is hopped over by its declared sizes (rows not counted, checksum
    /// not checked: cheap, for packets whose row count the next header gives);
    /// with `verify` true it is decompressed, checksummed and its rows counted.
    /// Never throws on damaged data; nothing is allocated beyond what the file
    /// holds. `block` and `payload` are working memory: pass the same ones for
    /// each packet, new ones would cost more than the checksum.
    static PacketScan scanPacket(std::istream& is, uint64_t payloadStart, uint64_t fileSize,
                                 const FileHeader& header, bool verify,
                                 ByteBuffer& block, ByteBuffer& payload) {
        PacketScan scan;
        scan.end = payloadStart;

        uint32_t sizes[2] = {0, 0};   // uncompressed, compressed
        is.read(reinterpret_cast<char*>(sizes), sizeof(sizes));
        if (is.gcount() != static_cast<std::streamsize>(sizeof(sizes))) {
            scan.truncated = true;
            scan.error = "packet truncated (sizes)";
            return scan;
        }
        const uint64_t uncompressed = sizes[0];
        const uint64_t compressed   = sizes[1];
        const BlockAlgorithm algorithm = blockAlgorithm(header);
        if (const char* error = packetSizeError(algorithm, uncompressed, compressed, header.getPacketSize())) {
            scan.error = error;
            return scan;
        }
        const uint64_t blockStart = payloadStart + sizeof(sizes);
        if (blockStart > fileSize || compressed > fileSize - blockStart ||
            fileSize - blockStart - compressed < sizeof(uint64_t)) {
            scan.only_size_wrong = wholeDespiteItsSizes(is, payloadStart, algorithm, header.getPacketSize());
            scan.truncated = !scan.only_size_wrong;
            scan.error = scan.truncated ? "packet truncated (compressed block)" : "packet size damaged";
            return scan;
        }
        const uint64_t packetEnd = blockStart + compressed + sizeof(uint64_t);
        if (!verify) {
            scan.complete = true;
            scan.end      = packetEnd;
            return scan;
        }

        const auto resize = [](ByteBuffer& buffer, uint64_t size) {
            if (size > buffer.capacity()) ByteBuffer().swap(buffer);   // not twice the memory while it grows
            buffer.resize(static_cast<size_t>(size));
        };
        resize(block, compressed);
        uint64_t expected = 0;
        is.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(compressed));
        const bool blockRead = is.gcount() == static_cast<std::streamsize>(compressed);
        is.read(reinterpret_cast<char*>(&expected), sizeof(expected));
        if (!blockRead || is.gcount() != static_cast<std::streamsize>(sizeof(expected))) {
            scan.truncated = true;
            scan.error = "packet truncated (compressed block)";
            return scan;
        }
        resize(payload, uncompressed);
        try {
            BlockCodec::decompress(algorithm, block, payload);
        } catch (const std::runtime_error&) {   // damage; bad_alloc is not
            scan.error = "packet decompression failed";
            return scan;
        }
        if (Checksum::compute(payload.data(), payload.size()) != expected) {
            scan.error = "packet checksum mismatch";
            return scan;
        }
        // Count rows up to the terminator, which must close the payload exactly.
        size_t cursor = 0;
        while (true) {
            uint64_t rowLen = 0;
            try {
                cursor += vleDecode<uint64_t, true>(rowLen, payload.data() + cursor, payload.size() - cursor);
            } catch (const std::exception&) {
                scan.error = "packet payload malformed";
                scan.rows  = 0;
                return scan;
            }
            if (rowLen == PCKT_TERMINATOR) break;
            if (rowLen > MAX_ROW_LENGTH || rowLen > payload.size() - cursor) {
                scan.error = "packet payload malformed";
                scan.rows  = 0;
                return scan;
            }
            cursor += static_cast<size_t>(rowLen);
            ++scan.rows;
        }
        if (cursor != payload.size()) {
            scan.error = "packet payload malformed";
            scan.rows  = 0;
            return scan;
        }
        scan.complete = true;
        scan.counted  = true;
        scan.end      = packetEnd;
        return scan;
    }

private:

    /// Whether a packet that seems to be cut is all there, and only its compressed size is wrong.
    static bool wholeDespiteItsSizes(std::istream& is, uint64_t payloadStart, BlockAlgorithm algorithm, uint64_t packetSizeLimit) {
        return detail::wholeDespiteItsSize(is, payloadStart, UINT32_MAX, [&](std::span<const std::byte> data) {
            constexpr size_t SIZES = 2 * sizeof(uint32_t);
            if (data.size() <= SIZES + sizeof(uint64_t)) return false;
            const auto block = data.subspan(SIZES, data.size() - SIZES - sizeof(uint64_t));
            const uint32_t uncompressed = unalignedRead<uint32_t>(data.data());
            if (packetSizeError(algorithm, uncompressed, block.size(), packetSizeLimit)) return false;
            try {
                ByteBuffer payload(uncompressed);
                BlockCodec::decompress(algorithm, block, payload);
                return Checksum::compute(payload.data(), payload.size()) == unalignedRead<uint64_t>(block.data() + block.size());
            } catch (const std::runtime_error&) {
                return false;
            }
        });
    }

    static BlockAlgorithm blockAlgorithm(const FileHeader& header) {
        return header.hasFlag(FileFlags::ZSTD_COMPRESS) ? BlockAlgorithm::ZSTD : BlockAlgorithm::LZ4;
    }

    /// Why no packet of a file can declare these sizes; nullptr if one can.
    /// Checked before anything is allocated, so that a small damaged or hostile
    /// file cannot cause a huge allocation.
    static const char* packetSizeError(BlockAlgorithm algorithm, uint64_t uncompressed,
                                       uint64_t compressed, uint64_t packetSizeLimit) {
        if (uncompressed == 0) return "packet declares 0 bytes, but every packet has a terminator";
        // A payload exceeds the packet size limit by at most one row with its
        // length and the terminator. LZ4 and zstd add at most 1/255 + 16 bytes
        // to a payload of that size.
        const uint64_t max_uncompressed = packetSizeLimit + MAX_ROW_LENGTH + 16;
        if (uncompressed > max_uncompressed ||
            compressed > max_uncompressed + max_uncompressed / 255 + 16) {
            return "declared packet size exceeds header packet size limit";
        }
        if (uncompressed > BlockCodec::maxExpanded(algorithm, compressed)) {
            return "declared uncompressed size exceeds the expansion bound of the compressed block";
        }
        return nullptr;
    }

    // ── Background task types ───────────────────────────────────────────

    enum class BgTask { IDLE, COMPRESS_WRITE, READ_DECOMPRESS };

    // ── Background thread lifecycle ─────────────────────────────────────

    void startBgThread() {
        if (bg_thread_.joinable()) return;  // Already running

        // No BG thread exists here, so plain writes are race-free; the
        // jthread constructor below provides the happens-before edge.
        bg_task_ = BgTask::IDLE;
        bg_exception_ = nullptr;
        bg_thread_ = std::jthread([this](std::stop_token stoken) { bgLoop(stoken); });
    }

    void shutdownBgThread() {
        if (!bg_thread_.joinable()) return;

        // Wait for any in-flight task to finish before requesting stop.
        // This ensures the BG thread completes its current compress/decompress
        // work (prevents data loss on the write side).
        waitForBgIdle();

        // request_stop() sets the stop_token monotonically — unlike the old
        // SHUTDOWN state, it cannot be overwritten by the BG thread's
        // post-task "bg_task_ = IDLE".  The stop_callback registered in
        // bgLoop() automatically calls cv_.notify_all() to wake the BG
        // thread from its idle wait.
        bg_thread_.request_stop();
        bg_thread_.join();
    }

    void bgLoop(std::stop_token stoken) {
        // Auto-wake from CV wait when stop is requested.  The stop_callback
        // fires cv_.notify_all() when request_stop() is called, ensuring
        // the BG thread exits its idle wait without a manual CV notification
        // from the main thread.
        //
        // The lock_guard is essential: request_stop() sets the stop flag
        // OUTSIDE mutex_, so an unlocked notify could land in the window
        // where this thread holds the mutex between a (pre-stop) predicate
        // check and going to sleep — a lost wakeup that leaves the CV wait
        // sleeping and shutdownBgThread()'s join() blocked forever.  Taking
        // the mutex serializes the notify against the predicate check.
        // (Reproduced readily by open()+close() cycles under load: the
        // shutdown races the just-started thread's first predicate check.)
        std::stop_callback wake_on_stop(stoken, [this] {
            std::lock_guard<std::mutex> lk(mutex_);
            cv_.notify_all();
        });

        while (!stoken.stop_requested()) {
            std::unique_lock<std::mutex> lk(mutex_);
            cv_.wait(lk, [&] { return bg_task_ != BgTask::IDLE || stoken.stop_requested(); });

            if (stoken.stop_requested()) break;

            BgTask task = bg_task_;
            lk.unlock();

            std::exception_ptr ex;
            try {
                if (task == BgTask::COMPRESS_WRITE) {
                    bgCompressAndWrite();
                } else if (task == BgTask::READ_DECOMPRESS) {
                    bgReadAndDecompress();
                }
            } catch (...) {
                ex = std::current_exception();
            }

            {
                std::lock_guard<std::mutex> lk2(mutex_);
                if (ex) {
                    bg_exception_ = ex;  // published under mutex_ only
                }
                bg_task_ = BgTask::IDLE;
            }
            cv_.notify_one();
        }
    }

    void waitForBgIdle() {
        std::unique_lock<std::mutex> lk(mutex_);
        cv_.wait(lk, [this] { return bg_task_ == BgTask::IDLE; });
    }

    /// Rethrow a captured BG exception, if any.  Safe to call at
    /// any time (slot is accessed under mutex_), but only used at packet
    /// boundaries / flush / finalize — never on the per-row fast path.
    /// A reader takes the exception.  For a writer it stays until the next
    /// setupWrite(): the packet is missing or half written in the file, so
    /// nothing after it may look like a success, close() least of all.
    void rethrowBgException() {
        std::exception_ptr ex;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            ex = os_ptr_ ? bg_exception_ : std::exchange(bg_exception_, nullptr);
        }
        if (ex) {
            std::rethrow_exception(ex);
        }
    }

    // ── BG: compress + write ────────────────────────────────────────────

    void bgCompressAndWrite() {
        assert(os_ptr_);
        assert(!raw_bg_->empty());

        // 1. Record packet offset for index.
        if (build_index_) {
            const std::streampos pos = os_ptr_->tellp();
            if (pos == std::streampos(-1) || !os_ptr_->good()) {
                throw std::runtime_error(
                    "FileCodecPacketBatch001: failed to determine packet offset");
            }
            const auto offset = static_cast<std::streamoff>(pos);
            if (offset < 0) {
                throw std::runtime_error(
                    "FileCodecPacketBatch001: negative packet offset");
            }
            packet_index_.emplace_back(static_cast<uint64_t>(offset), bg_first_row_);
        }

        // 2. Write PacketHeader.
        PacketHeader::write(*os_ptr_, bg_first_row_);

        // 3. Compute checksum of uncompressed payload.
        Checksum::Streaming hash;
        hash.update(raw_bg_->data(), raw_bg_->size());
        uint64_t checksum = hash.finalize();

        // 4. Compress.
        compressed_buf_.clear();
        compressor_.compress({raw_bg_->data(), raw_bg_->size()}, compressed_buf_);

        // 5. Write sizes.
        uint32_t uncompressed_size = static_cast<uint32_t>(raw_bg_->size());
        uint32_t compressed_size   = static_cast<uint32_t>(compressed_buf_.size());
        os_ptr_->write(reinterpret_cast<const char*>(&uncompressed_size), sizeof(uncompressed_size));
        os_ptr_->write(reinterpret_cast<const char*>(&compressed_size),   sizeof(compressed_size));

        // 6. Write compressed data.
        os_ptr_->write(reinterpret_cast<const char*>(compressed_buf_.data()),
                       static_cast<std::streamsize>(compressed_buf_.size()));

        // 7. Write checksum.
        os_ptr_->write(reinterpret_cast<const char*>(&checksum), sizeof(checksum));

        if (!os_ptr_->good()) {
            throw std::runtime_error("FileCodecPacketBatch001: stream write failed");
        }

        // 8. Clear the background buffer for reuse.
        raw_bg_->clear();

        // 9. flushPacketAsync() hand-off: flush the OS stream here, on the
        //    thread that owns it while the task runs.
        if (bg_os_flush_) {
            bg_os_flush_ = false;
            os_ptr_->flush();
            if (!os_ptr_->good()) {
                throw std::runtime_error("FileCodecPacketBatch001: stream flush failed");
            }
        }
    }

    // ── BG: read + decompress ───────────────────────────────────────────

    void bgReadAndDecompress() {
        assert(is_ptr_);
        bg_has_next_packet_ = readAndDecompressPacket(*is_ptr_, *read_next_);
    }

    /// Read one batch-compressed packet from the stream, decompress into dst.
    /// Returns false if the footer (or EOF) is reached instead of a packet.
    bool readAndDecompressPacket(std::istream& is, ByteBuffer& dst) {
        // 1. Read PacketHeader.
        std::streampos pos = is.tellg();
        PacketHeader header;
        bool ok = header.read(is);

        if (!ok) {
            // Footer or end of the file - or damage, which is no end. The stream is
            // left in a defined state: the end is reported to the main thread
            // exclusively via the return value (bg_has_next_packet_), never via
            // stream flags, which it must not poll while this may run on the BG
            // thread.
            const bool end = !is.bad() && detail::packetsEndAt(is, static_cast<uint64_t>(std::streamoff(pos)),
                                                                     static_cast<uint64_t>(std::streamoff(first_packet_pos_)));
            is.clear();
            is.seekg(pos);
            if (!end) {
                throw std::runtime_error(detail::isFooterMagic(header.magic)
                    ? "FileCodecPacketBatch001: the file footer is damaged"
                    : "FileCodecPacketBatch001: failed to read packet header");
            }
            return false;
        }
        // The file may simply end inside this packet (interrupted).
        auto endsHere = [&] {
            const bool end = detail::fileEndsInPacket(is, static_cast<uint64_t>(std::streamoff(pos)),
                                                      header.first_row_index,
                                                      static_cast<uint64_t>(std::streamoff(first_packet_pos_)));
            is.clear();
            return end;
        };

        // 2. Read sizes (checked individually for better diagnostics).
        uint32_t uncompressed_size = 0;
        uint32_t compressed_size   = 0;
        is.read(reinterpret_cast<char*>(&uncompressed_size), sizeof(uncompressed_size));
        if (!is || is.gcount() != sizeof(uncompressed_size)) {
            if (endsHere()) return false;
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to read uncompressed_size");
        }
        is.read(reinterpret_cast<char*>(&compressed_size),   sizeof(compressed_size));
        if (!is || is.gcount() != sizeof(compressed_size)) {
            if (endsHere()) return false;
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to read compressed_size");
        }

        if (const char* error = packetSizeError(algorithm_, uncompressed_size, compressed_size, packet_size_limit_)) {
            throw std::runtime_error(std::string("FileCodecPacketBatch001: ") + error);
        }

        // The compressed block must lie within the file: a tiny crafted file
        // must not cause a huge allocation.
        const std::streampos block_pos = is.tellg();
        if (block_pos == std::streampos(-1)) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to determine compressed data position");
        }
        is.clear();
        is.seekg(0, std::ios::end);
        const std::streampos end_pos = is.tellg();
        if (end_pos == std::streampos(-1)) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to determine file size");
        }
        const std::streamoff block_off = static_cast<std::streamoff>(block_pos);
        const std::streamoff end_off   = static_cast<std::streamoff>(end_pos);
        const uint64_t remaining_bytes = (end_off > block_off)
            ? static_cast<uint64_t>(end_off - block_off) : 0;
        is.clear();
        is.seekg(block_pos);
        if (!is.good()) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to seek to compressed data");
        }
        if (compressed_size > remaining_bytes ||
            remaining_bytes - compressed_size < sizeof(uint64_t)) {
            is.setstate(std::ios::eofbit);
            if (endsHere() && !wholeDespiteItsSizes(is, static_cast<uint64_t>(std::streamoff(pos)) + sizeof(PacketHeader),
                                                    algorithm_, packet_size_limit_)) {
                is.clear();
                return false;
            }
            throw std::runtime_error(
                "FileCodecPacketBatch001: packet truncated (compressed block exceeds file size)");
        }

        // 3. Read compressed block.
        compressed_read_buf_.resize(compressed_size);
        is.read(reinterpret_cast<char*>(compressed_read_buf_.data()),
                static_cast<std::streamsize>(compressed_size));
        if (!is || is.gcount() != static_cast<std::streamsize>(compressed_size)) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to read compressed data");
        }

        // 4. Read expected checksum.
        uint64_t expected_checksum = 0;
        is.read(reinterpret_cast<char*>(&expected_checksum), sizeof(expected_checksum));
        if (!is || is.gcount() != sizeof(expected_checksum)) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: failed to read packet checksum");
        }

        // 5. Decompress — to exactly the declared size.
        dst.resize(uncompressed_size);
        BlockCodec::decompress(algorithm_, compressed_read_buf_, dst);

        // 6. Verify checksum of uncompressed data.
        Checksum::Streaming hash;
        hash.update(dst.data(), uncompressed_size);
        uint64_t actual_checksum = hash.finalize();
        if (actual_checksum != expected_checksum) {
            throw std::runtime_error(
                "FileCodecPacketBatch001: packet checksum mismatch");
        }

        next_first_row_ = header.first_row_index;
        return true;
    }

    // ── Read-side row decoding from decompressed buffer ─────────────────

    /// Decode the next row from read_current_ at read_cursor_.
    /// Handles PCKT_TERMINATOR → swap to pre-decompressed next buffer.
    std::span<const std::byte> decodeNextRow() {
        size_t remaining = read_current_->size() - read_cursor_;
        if (remaining == 0) {
            packet_open_ = false;
            throw std::runtime_error("FileCodecPacketBatch001::readRow: packet without terminator");
        }

        // VLE decode row length.
        uint64_t rowLen = 0;
        size_t consumed = 0;
        try {
            consumed = vleDecode<uint64_t, true>(
                rowLen,
                read_current_->data() + read_cursor_,
                remaining);
        } catch (const std::runtime_error&) {   // the packet ends inside it: the next call must not try again
            packet_open_ = false;
            throw std::runtime_error("FileCodecPacketBatch001::readRow: packet without terminator");
        }
        read_cursor_ += consumed;

        // Handle PCKT_TERMINATOR → transition to next packet.
        while (rowLen == PCKT_TERMINATOR) {
            // The decompressed payload ends exactly at the terminator.
            if (read_cursor_ != read_current_->size()) {
                throw std::runtime_error(
                    "FileCodecPacketBatch001::readRow: trailing bytes after packet terminator");
            }
            packet_open_ = false;          // stays so if the next packet is damaged
            if (single_packet_) {          // direct access: this packet only
                return EOF_SENTINEL;
            }
            if (bg_thread_.joinable()) {
                // BG thread running — wait for pre-read to finish.
                waitForBgIdle();
                rethrowBgException();
            } else {
                // Lazy start: BG thread not yet running (first boundary).
                // Decompress next packet synchronously.
                bg_has_next_packet_ = readAndDecompressPacket(*is_ptr_, *read_next_);
            }

            if (!bg_has_next_packet_) {
                return EOF_SENTINEL;
            }

            // Swap buffers.
            packet_open_ = true;
            std::swap(read_current_, read_next_);
            packet_first_row_ = next_first_row_;
            read_cursor_ = 0;
            packet_boundary_crossed_ = true;

            // Start BG thread (first time) or signal it to pre-read next packet.
            if (!bg_thread_.joinable()) {
                startBgThread();
            }
            {
                std::lock_guard<std::mutex> lk(mutex_);
                bg_task_ = BgTask::READ_DECOMPRESS;
            }
            cv_.notify_one();

            remaining = read_current_->size() - read_cursor_;
            if (remaining == 0) {
                packet_open_ = false;
                return EOF_SENTINEL;
            }

            consumed = vleDecode<uint64_t, true>(
                rowLen,
                read_current_->data() + read_cursor_,
                remaining);
            read_cursor_ += consumed;
        }

        if (rowLen == 0) {
            return ZOH_REPEAT_SENTINEL;
        }

        if (rowLen > MAX_ROW_LENGTH) [[unlikely]] {
            throw std::runtime_error(
                "FileCodecPacketBatch001::readRow: row length exceeds MAX_ROW_LENGTH ("
                + std::to_string(rowLen) + " > " + std::to_string(MAX_ROW_LENGTH) + ")");
        }

        // Read row data from the decompressed buffer.
        remaining = read_current_->size() - read_cursor_;
        if (rowLen > remaining) {
            throw std::runtime_error(
                "FileCodecPacketBatch001::readRow: row data truncated in decompressed buffer");
        }

        const std::byte* rowPtr = read_current_->data() + read_cursor_;
        read_cursor_ += rowLen;

        return {rowPtr, static_cast<size_t>(rowLen)};
    }

    // ── State ───────────────────────────────────────────────────────────
    //
    // Synchronization protocol
    // ────────────────────────
    // The BG thread and main thread communicate through mutex_/cv_ with
    // bg_task_ as the shared control variable, and std::stop_token for
    // shutdown signaling.
    //
    // Shutdown: std::jthread owns a stop_source; shutdownBgThread() calls
    // request_stop() which sets the stop_token monotonically (cannot be
    // overwritten by BG's post-task bg_task_=IDLE write).  A stop_callback
    // registered in bgLoop() auto-notifies the CV, waking the BG thread from
    // idle wait.
    //
    // Variables written by main thread BEFORE signaling BG (via bg_task_
    // store + cv_.notify under mutex) and read by BG AFTER waking
    // (cv_.wait under mutex provides the happens-before edge):
    //   bg_first_row_       — first row index for the buffer being handed off
    //   bg_os_flush_        — flush the stream after the write (BG clears it)
    //   raw_bg_ (pointer)   — points to the buffer BG should compress
    //   read_next_ (pointer)— points to the buffer BG should decompress into
    //
    // Variables written by BG thread BEFORE setting bg_task_=IDLE (under
    // mutex + cv_.notify) and read by main AFTER waitForBgIdle():
    //   bg_has_next_packet_ — whether read_next_ contains valid data
    //   next_first_row_     — first row of the packet in read_next_
    //   packet_index_       — BG appends entries; main reads after join()
    //   compressed_buf_     — BG writes here; main never reads it directly
    //
    // bg_exception_ is written and read ONLY under mutex_ (BG publishes in
    // the same critical section as the IDLE transition; main takes it via
    // rethrowBgException() at packet boundaries / flush / finalize).
    //
    // The stream (is_ptr_/os_ptr_) is owned by the BG thread while a task
    // is in flight.  The main thread must not touch it then — not even
    // rdstate(); Reader queries readGood() instead (main-thread state).
    //
    // All other state is exclusively owned by one thread (documented below).

    // Main-thread only: RowCodec serialization buffer.
    ByteBuffer write_buffer_;

    // Double-buffered raw payload (write side).
    // Main thread owns raw_active_; BG thread owns raw_bg_.
    // Ownership transfers via pointer swap under the sync protocol above.
    ByteBuffer raw_a_;
    ByteBuffer raw_b_;
    ByteBuffer* raw_active_{&raw_a_};
    ByteBuffer* raw_bg_{&raw_b_};

    // Compression — used exclusively by BG thread during COMPRESS_WRITE.
    BlockCodec compressor_;
    ByteBuffer compressed_buf_;

    // Double-buffered decompressed payload (read side).
    // Main thread owns read_current_; BG thread owns read_next_.
    // Ownership transfers via pointer swap under the sync protocol above.
    ByteBuffer read_a_;
    ByteBuffer read_b_;
    ByteBuffer* read_current_{&read_a_};
    ByteBuffer* read_next_{&read_b_};
    size_t read_cursor_{0};               ///< Main-thread only: decode position.
    ByteBuffer compressed_read_buf_;      ///< Used by BG thread (and once synchronously in setupRead).
    bool bg_has_next_packet_{false};       ///< BG→main via sync protocol: true if read_next_ is valid.
    uint64_t next_first_row_{0};           ///< BG→main via sync protocol.
    uint64_t packet_first_row_{0};         ///< Main-thread only.

    // Stream pointers — set by main in setup*(), used by BG during tasks.
    // Safe: setup completes before BG is signaled; no concurrent access.
    std::ostream* os_ptr_{nullptr};
    std::istream* is_ptr_{nullptr};

    // Packet bookkeeping.
    std::streampos first_packet_pos_{0};  ///< Set in setupRead, read-only afterwards.
    size_t   packet_size_limit_{MIN_PACKET_SIZE};
    BlockAlgorithm algorithm_{BlockAlgorithm::LZ4}; ///< Of the file being read (set in setupRead).
    bool     build_index_{true};          ///< Main-thread only (set in setupWrite).
    PacketIndex packet_index_;            ///< BG appends entries; main reads after join().
    uint64_t current_packet_first_row_{0};///< Main-thread only.
    uint64_t bg_first_row_{0};             ///< Main→BG via sync protocol.
    bool     bg_os_flush_{false};          ///< Main→BG via sync protocol; set by flushPacketAsync().
    bool     packet_open_{false};          ///< Main-thread only.
    bool     single_packet_{false};        ///< Main-thread only; set by seekToPacket(): stop at this packet's end.
    bool     packet_boundary_crossed_{false}; ///< Main-thread only.

    // Threading.
    std::jthread             bg_thread_;   ///< Owns stop_source; destructor calls request_stop() + join().
    std::mutex               mutex_;       ///< Protects bg_task_ and provides happens-before edges.
    std::condition_variable  cv_;          ///< Signals bg_task_ transitions.
    BgTask                   bg_task_{BgTask::IDLE};
    std::exception_ptr       bg_exception_;///< Guarded by mutex_ (see protocol above).
};

static_assert(FileCodecConcept<FileCodecPacketBatch001>,
              "FileCodecPacketBatch001 must satisfy FileCodecConcept");

/// The name up to 1.5, when LZ4 was the only algorithm.
using FileCodecPacketLZ4Batch001 = FileCodecPacketBatch001;

} // namespace bcsv
