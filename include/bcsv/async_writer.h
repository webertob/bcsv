#pragma once

/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file async_writer.h
 * @brief AsyncWriter — a Writer whose back end runs on its own thread.
 *
 * Additive and opt-in; ADR-0017 (1.6.1).
 *
 * Front end (the caller's thread): row() / writeRow() copy the row into a
 * bounded ring of pre-allocated rows and return. Back end (one worker thread):
 * an ordinary, unchanged Writer that drains the ring in order — row encoding,
 * packet framing, compression and file I/O all happen there.
 *
 * File format: the worker replays the caller's exact call sequence (write,
 * flush, close) into a plain Writer, so the file is byte-for-byte what a
 * synchronous Writer writes for the same rows, flush points and creation time.
 *
 * Bound and back-pressure: the ring holds `queueRows` entries (rows plus
 * flush/close/metadata markers), allocated once at construction. writeRow()
 * blocks while the ring is full; tryWriteRow() returns false instead and leaves
 * the row in row() for a retry. Nothing is ever dropped silently.
 *
 * flush() keeps Writer::flush()'s guarantee: it returns once every row written
 * before it has reached the OS (it waits for the worker). flushAsync() only
 * enqueues the flush point and returns.
 *
 * Metadata: setMetadata() and setCreationTime() work as on Writer and must be
 * called before open(). setFooterMetadata() may also be called while the file
 * is open: the metadata is queued for the worker and applied in order before
 * close(). Errors from either are sticky worker errors (see below).
 *
 * Errors on the worker are sticky: the first one is rethrown by the next
 * writeRow()/tryWriteRow()/flush()/flushAsync()/close(), and every later call
 * throws again. Rows already written stay valid; rows the worker had not yet
 * written are not written, and the message says how many. close() always
 * finalizes the file and joins the worker, then rethrows.
 *
 * queueRows == 0 is the synchronous pass-through: no thread is created and
 * every call goes straight to the inner Writer (single-core targets, tests).
 * The header itself needs <thread>; bcsv.h includes it only when
 * BCSV_HAS_ASYNC_WRITER is defined (CMake: BCSV_ENABLE_ASYNC_WRITER).
 */

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "definitions.h"
#include "writer.h"

namespace bcsv {

    /// Default ring size in entries. Memory ≈ queueRows × (one decoded row).
    constexpr size_t DEFAULT_ASYNC_QUEUE_ROWS = 1024;

    template<
        LayoutConcept LayoutType,
        typename RowCodec = RowCodecDelta002<LayoutType>
    >
    class AsyncWriter {
    public:
        using RowType    = typename LayoutType::RowType;
        using SyncWriter = Writer<LayoutType, RowCodec>;
        using FilePath   = std::filesystem::path;

        AsyncWriter() = delete;
        explicit AsyncWriter(const LayoutType& layout, size_t queueRows = DEFAULT_ASYNC_QUEUE_ROWS);
        ~AsyncWriter();

        AsyncWriter(const AsyncWriter&)            = delete;
        AsyncWriter& operator=(const AsyncWriter&) = delete;
        AsyncWriter(AsyncWriter&&)                 = delete;
        AsyncWriter& operator=(AsyncWriter&&)      = delete;

        /// Same parameters and result as Writer::open(); runs on the caller's
        /// thread, then starts the worker.
        bool                    open(const FilePath& filepath, bool overwrite = false,
                                     size_t compressionLevel = DEFAULT_COMPRESSION_LEVEL,
                                     size_t blockSizeKB = DEFAULT_PACKET_SIZE_KB,
                                     FileFlags flags = detail::DEFAULT_WRITE_FLAGS);
        /// Drains the queue, finalizes the file, joins the worker; rethrows a worker error.
        void                    close();
        /// Durable: returns once every earlier row is in the OS. Rethrows a worker error.
        void                    flush();
        /// Enqueues the flush point and returns. Blocks only for queue space.
        void                    flushAsync();

        /// Header metadata for the next file. Call before open(); throws
        /// std::logic_error while the file is open (as Writer::setMetadata()).
        void                    setMetadata(Metadata metadata);
        /// Footer metadata, written by close(). Before open() it goes straight
        /// to the inner Writer; while open it is queued for the worker and
        /// applied before close(). Throws like Writer::setFooterMetadata().
        void                    setFooterMetadata(Metadata metadata);
        /// Creation time for the header of the next file; call before open()
        /// (as Writer::setCreationTime()).
        void                    setCreationTime(uint64_t epochSeconds);

        RowType&                row()                           { return async_ ? front_row_ : inner_.row(); }
        const RowType&          row() const                     { return async_ ? front_row_ : inner_.row(); }
        /// Enqueue a copy of row(); blocks while the queue is full.
        void                    writeRow();
        /// Enqueue a copy of row() if there is space; false (row not taken) if full.
        bool                    tryWriteRow();
        void                    write(const RowType& row);

        bool                    isOpen() const                  { return async_ ? open_ : inner_.isOpen(); }
        bool                    isAsync() const noexcept        { return async_; }
        /// Always false: a rejected row is a sticky worker error here, see the file comment.
        bool                    isPoisoned() const              { return async_ ? false : inner_.isPoisoned(); }
        /// Rows accepted from the caller (what Writer::rowCount() would say).
        size_t                  rowCount() const                { return async_ ? static_cast<size_t>(row_cnt_) : inner_.rowCount(); }
        /// Rows the worker has handed to the inner Writer so far.
        size_t                  rowsWritten() const;
        /// Entries (rows + markers) queued and not yet taken by the worker.
        size_t                  pending() const;
        size_t                  queueCapacity() const noexcept  { return cap_; }

        const std::string&      getErrorMsg() const             { return async_ ? err_msg_ : inner_.getErrorMsg(); }
        const FilePath&         filePath() const                { return inner_.filePath(); }
        const LayoutType&       layout() const                  { return inner_.layout(); }
        uint8_t                 compressionLevel() const        { return inner_.compressionLevel(); }
        FileFlags               fileFlags() const               { return inner_.fileFlags(); }

    private:
        enum class Kind : uint8_t { ROW, FLUSH, FLUSH_ASYNC, FOOTER_METADATA, CLOSE };

        struct Slot {
            explicit Slot(const LayoutType& layout) : row(layout) {}
            Kind     kind{Kind::ROW};
            RowType  row;
            Metadata metadata;                 ///< FOOTER_METADATA only
        };

        // ── front end (caller's thread) ─────────────────────────────────
        Slot*   acquireSlot(bool block);
        void    publish(Kind kind);
        void    wakeWorker();
        void    throwIfFailed();
        void    requireOpen(const char* what) const;

        // ── back end (worker thread) ────────────────────────────────────
        void    workerLoop();
        bool    workPending(uint64_t consumed, uint64_t head) const;
        void    fail(std::exception_ptr ex);

        SyncWriter              inner_;              // owned by the worker while open_ (front only between open/close)
        const size_t            cap_;
        const bool              async_;
        const uint64_t          wake_threshold_;     // rows that justify waking a sleeping worker
        std::vector<Slot>       ring_;
        RowType                 front_row_;          // the caller's row(), persists like Writer::row()

        // Front-end-only state.
        bool                    open_{false};
        uint64_t                head_local_{0};
        uint64_t                row_cnt_{0};
        uint64_t                flush_seq_{0};
        std::string             err_msg_;
        Metadata                header_metadata_;   // front copy of the header metadata (footer checks while open)

        // Shared state. head_/tail_ index the ring (entries published/consumed);
        // the seq_cst stores/loads on them and on the *_sleeping_/*_waiting_
        // flags form the Dekker pairs that make the sleep/wake race-free.
        std::atomic<uint64_t>   head_{0};
        std::atomic<uint64_t>   tail_{0};
        std::atomic<uint64_t>   markers_published_{0};
        std::atomic<uint64_t>   rows_written_{0};
        std::atomic<bool>       worker_sleeping_{false};
        std::atomic<bool>       producer_waiting_{false};
        std::atomic<bool>       failed_{false};

        mutable std::mutex      mutex_;
        std::condition_variable cv_work_;            // worker sleeps here
        std::condition_variable cv_space_;           // producer waits for ring space
        std::condition_variable cv_done_;            // flush() waits for its marker
        bool                    wake_{false};        // guarded by mutex_
        uint64_t                flush_done_{0};      // guarded by mutex_
        std::exception_ptr      error_;              // guarded by mutex_

        // Worker-only state.
        uint64_t                markers_done_{0};

        std::thread             worker_;
    };

} // namespace bcsv
