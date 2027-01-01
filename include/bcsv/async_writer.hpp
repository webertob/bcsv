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
 * @file async_writer.hpp
 * @brief AsyncWriter implementation (ADR-0017, 1.6.1).
 *
 * Threading protocol
 * ──────────────────
 * One producer (the caller) and one consumer (the worker) share a ring of
 * cap_ pre-allocated slots. head_ counts entries published, tail_ entries
 * consumed. The producer owns slot head%cap while head - tail < cap; the worker
 * owns slots [tail, head). The seq_cst store of head_ (release) publishes a
 * slot's contents; the seq_cst store of tail_ (release) returns slots.
 *
 * Sleeping: the worker sleeps on cv_work_ only after announcing it
 * (worker_sleeping_ = true) and re-checking for work; the producer publishes
 * (head_) and then reads worker_sleeping_. Both are seq_cst, so at least one
 * side sees the other's store and a wake-up can never be lost. The producer
 * wakes a sleeping worker for every marker and once wake_threshold_ rows are
 * queued, so at 1 kHz the worker wakes a few times per second, not per row.
 * The producer's wait for space mirrors this with producer_waiting_/tail_.
 *
 * Ownership of inner_: the caller's thread uses it in open() before the worker
 * starts, in close() after it joins, and for setMetadata()/setCreationTime()/
 * setFooterMetadata() while it is not open. In between only the worker touches
 * it; setFooterMetadata() while open queues a FOOTER_METADATA marker instead.
 * Front-end accessors that forward to inner_ read state that is fixed while the
 * file is open (layout, header flags, path).
 */

#include "async_writer.h"
#include "writer.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

#if defined(__linux__)
#include <pthread.h>
#endif

namespace bcsv {

    template<LayoutConcept LayoutType, typename RowCodec>
    AsyncWriter<LayoutType, RowCodec>::AsyncWriter(const LayoutType& layout, size_t queueRows)
        : inner_(layout)
        , cap_(queueRows)
        , async_(queueRows > 0)
        , wake_threshold_(std::clamp<uint64_t>(queueRows / 8, 1, 256))
        , front_row_(layout)
    {
        if (async_) {
            ring_.reserve(cap_);
            for (size_t i = 0; i < cap_; ++i) {
                ring_.emplace_back(layout);
            }
        }
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    AsyncWriter<LayoutType, RowCodec>::~AsyncWriter() {
        try {
            close();
        } catch (...) {
            // Like Writer: never throw from a destructor. The error is lost
            // here; callers who care call close() themselves.
        }
    }

    // ── Lifecycle ───────────────────────────────────────────────────────

    template<LayoutConcept LayoutType, typename RowCodec>
    bool AsyncWriter<LayoutType, RowCodec>::open(const FilePath& filepath, bool overwrite,
                                                 size_t compressionLevel, size_t blockSizeKB,
                                                 FileFlags flags) {
        if (!async_) {
            return inner_.open(filepath, overwrite, compressionLevel, blockSizeKB, flags);
        }
        if (open_) {
            err_msg_ = "Warning: File is already open: " + inner_.filePath().string();
            return false;
        }
        err_msg_.clear();
        if (!inner_.open(filepath, overwrite, compressionLevel, blockSizeKB, flags)) {
            err_msg_ = inner_.getErrorMsg();
            return false;
        }

        // No worker exists yet: plain resets are race-free, and the thread
        // constructor below is the happens-before edge to the worker.
        head_local_ = 0;
        row_cnt_    = 0;
        flush_seq_  = 0;
        head_.store(0);
        tail_.store(0);
        markers_published_.store(0);
        rows_written_.store(0);
        worker_sleeping_.store(false);
        producer_waiting_.store(false);
        failed_.store(false);
        wake_          = false;
        flush_done_    = 0;
        error_         = nullptr;
        markers_done_  = 0;
        front_row_.clear();
        for (Slot& s : ring_) {
            s.kind = Kind::ROW;
            s.metadata = Metadata{};
        }

        try {
            worker_ = std::thread([this] { workerLoop(); });
        } catch (const std::exception& ex) {
            err_msg_ = std::string("Error: cannot start the writer thread: ") + ex.what();
            try { inner_.close(); } catch (...) {}
            return false;
        }
#if defined(__linux__)
        pthread_setname_np(worker_.native_handle(), "bcsv-async");
#endif
        open_ = true;
        return true;
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::close() {
        if (!async_) {
            inner_.close();
            return;
        }
        if (!open_) {
            inner_.close();        // forgets settings, as Writer::close() does
            header_metadata_ = Metadata{};
            return;
        }
        // The worker keeps draining after a failure, so a slot always frees up.
        Slot* s = acquireSlot(true);
        s->kind = Kind::CLOSE;
        publish(Kind::CLOSE);
        worker_.join();            // the worker ran inner_.close() and exited
        open_ = false;
        header_metadata_ = Metadata{};

        if (failed_.load(std::memory_order_acquire)) {
            throwIfFailed();       // composes err_msg_ and throws
        }
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::flush() {
        if (!async_) {
            inner_.flush();
            return;
        }
        if (!open_) {
            return;
        }
        throwIfFailed();
        Slot* s = acquireSlot(true);
        s->kind = Kind::FLUSH;
        const uint64_t seq = ++flush_seq_;
        publish(Kind::FLUSH);
        {
            std::unique_lock<std::mutex> lk(mutex_);
            cv_done_.wait(lk, [&] { return flush_done_ >= seq; });
        }
        throwIfFailed();
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::flushAsync() {
        if (!async_) {
            inner_.flushAsync();
            return;
        }
        if (!open_) {
            return;
        }
        throwIfFailed();
        Slot* s = acquireSlot(true);
        s->kind = Kind::FLUSH_ASYNC;
        publish(Kind::FLUSH_ASYNC);
    }

    // ── Metadata / creation time ────────────────────────────────────────

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::setMetadata(Metadata metadata) {
        if (!async_) {
            inner_.setMetadata(std::move(metadata));
            return;
        }
        if (open_) {
            throw std::logic_error("Writer::setMetadata: the header is already written; call it before open()");
        }
        inner_.setMetadata(metadata);         // validates and stores in inner_
        header_metadata_ = std::move(metadata);
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::setCreationTime(uint64_t epochSeconds) {
        if (async_ && open_) {
            throw std::logic_error("Writer::setCreationTime: the header is already written; call it before open()");
        }
        inner_.setCreationTime(epochSeconds);
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::setFooterMetadata(Metadata metadata) {
        if (!async_ || !open_) {
            // No worker owns inner_ right now: validate and store directly,
            // exactly as Writer::setFooterMetadata().
            inner_.setFooterMetadata(std::move(metadata));
            return;
        }
        // Validate on the caller's thread (same rules as Writer) before the
        // metadata is queued; inner_ itself is owned by the worker while open.
        if (!metadata.empty() && detail::hasFlag(fileFlags(), FileFlags::STREAM_MODE)) {
            throw std::logic_error("Writer::setFooterMetadata: a stream-mode file has no footer");
        }
        metadata.requireStorable(header_metadata_, layout().columnCount());
        throwIfFailed();
        Slot* s = acquireSlot(true);
        s->kind = Kind::FOOTER_METADATA;
        s->metadata = std::move(metadata);
        publish(Kind::FOOTER_METADATA);
    }

    // ── Rows ────────────────────────────────────────────────────────────

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::writeRow() {
        if (!async_) {
            inner_.writeRow();
            return;
        }
        requireOpen("writeRow");
        throwIfFailed();
        Slot* s = acquireSlot(true);
        s->kind = Kind::ROW;
        s->row  = front_row_;
        publish(Kind::ROW);
        ++row_cnt_;
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    bool AsyncWriter<LayoutType, RowCodec>::tryWriteRow() {
        if (!async_) {
            inner_.writeRow();
            return true;
        }
        requireOpen("tryWriteRow");
        throwIfFailed();
        Slot* s = acquireSlot(false);
        if (s == nullptr) {
            return false;          // full: row() untouched, nothing queued
        }
        s->kind = Kind::ROW;
        s->row  = front_row_;
        publish(Kind::ROW);
        ++row_cnt_;
        return true;
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::write(const RowType& row) {
        if (!async_) {
            inner_.write(row);
            return;
        }
        front_row_ = row;          // Writer::write() leaves the row in row() too
        writeRow();
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    size_t AsyncWriter<LayoutType, RowCodec>::rowsWritten() const {
        return async_ ? static_cast<size_t>(rows_written_.load(std::memory_order_acquire))
                      : inner_.rowCount();
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    size_t AsyncWriter<LayoutType, RowCodec>::pending() const {
        return async_ ? static_cast<size_t>(head_local_ - tail_.load(std::memory_order_acquire)) : 0;
    }

    // ── Front-end helpers ───────────────────────────────────────────────

    template<LayoutConcept LayoutType, typename RowCodec>
    typename AsyncWriter<LayoutType, RowCodec>::Slot*
    AsyncWriter<LayoutType, RowCodec>::acquireSlot(bool block) {
        const uint64_t h = head_local_;
        if (h - tail_.load(std::memory_order_acquire) >= cap_) [[unlikely]] {
            wakeWorker();          // a full ring is always worth a wake-up
            if (!block) {
                return nullptr;
            }
            std::unique_lock<std::mutex> lk(mutex_);
            producer_waiting_.store(true, std::memory_order_seq_cst);
            cv_space_.wait(lk, [&] { return h - tail_.load(std::memory_order_seq_cst) < cap_; });
            producer_waiting_.store(false, std::memory_order_relaxed);
        }
        return &ring_[h % cap_];
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::publish(Kind kind) {
        ++head_local_;
        if (kind != Kind::ROW) {
            markers_published_.fetch_add(1, std::memory_order_seq_cst);
        }
        head_.store(head_local_, std::memory_order_seq_cst);
        if (worker_sleeping_.load(std::memory_order_seq_cst)) {
            if (kind != Kind::ROW ||
                head_local_ - tail_.load(std::memory_order_acquire) >= wake_threshold_) {
                wakeWorker();
            }
        }
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::wakeWorker() {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            wake_ = true;
        }
        cv_work_.notify_one();
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::throwIfFailed() {
        if (!failed_.load(std::memory_order_acquire)) [[likely]] {
            return;
        }
        std::exception_ptr ex;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            ex = error_;
        }
        std::string what = "unknown error";
        try {
            std::rethrow_exception(ex);
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
        }
        const uint64_t encoded = rows_written_.load(std::memory_order_acquire);
        err_msg_ = "AsyncWriter: background writer failed: " + what +
                   " (rows accepted: " + std::to_string(row_cnt_) +
                   ", rows encoded before the failure: " + std::to_string(encoded) +
                   "; later rows were not written)";
        throw std::runtime_error(err_msg_);
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::requireOpen(const char* /*what*/) const {
        if (!open_) {
            throw std::runtime_error("File is not open");
        }
    }

    // ── Worker ──────────────────────────────────────────────────────────

    template<LayoutConcept LayoutType, typename RowCodec>
    bool AsyncWriter<LayoutType, RowCodec>::workPending(uint64_t consumed, uint64_t head) const {
        return (head - consumed) >= wake_threshold_ ||
               markers_published_.load(std::memory_order_seq_cst) != markers_done_;
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::fail(std::exception_ptr ex) {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (!error_) {
                error_ = ex;
            }
        }
        failed_.store(true, std::memory_order_release);
    }

    template<LayoutConcept LayoutType, typename RowCodec>
    void AsyncWriter<LayoutType, RowCodec>::workerLoop() {
        uint64_t t       = 0;      // entries consumed
        uint64_t written = 0;      // rows handed to inner_ without an exception

        for (;;) {
            uint64_t h = head_.load(std::memory_order_seq_cst);
            if (!workPending(t, h)) {
                tail_.store(t, std::memory_order_seq_cst);
                std::unique_lock<std::mutex> lk(mutex_);
                worker_sleeping_.store(true, std::memory_order_seq_cst);
                cv_work_.wait(lk, [&] {
                    return wake_ || workPending(t, head_.load(std::memory_order_seq_cst));
                });
                wake_ = false;
                worker_sleeping_.store(false, std::memory_order_seq_cst);
                h = head_.load(std::memory_order_seq_cst);
            }

            while (t != h) {
                Slot& s = ring_[t % cap_];
                const bool failed = failed_.load(std::memory_order_relaxed);
                bool stop = false;
                switch (s.kind) {
                    case Kind::ROW:
                        if (!failed) {
                            try {
                                inner_.write(s.row);
                                rows_written_.store(++written, std::memory_order_release);
                            } catch (...) {
                                fail(std::current_exception());
                            }
                        }
                        break;
                    case Kind::FLUSH_ASYNC:
                        ++markers_done_;
                        if (!failed) {
                            try { inner_.flushAsync(); } catch (...) { fail(std::current_exception()); }
                        }
                        break;
                    case Kind::FLUSH:
                        ++markers_done_;
                        if (!failed) {
                            try { inner_.flush(); } catch (...) { fail(std::current_exception()); }
                        }
                        {
                            std::lock_guard<std::mutex> lk(mutex_);
                            ++flush_done_;
                        }
                        cv_done_.notify_all();
                        break;
                    case Kind::FOOTER_METADATA:
                        ++markers_done_;
                        if (!failed) {
                            try { inner_.setFooterMetadata(std::move(s.metadata)); }
                            catch (...) { fail(std::current_exception()); }
                        }
                        s.metadata = Metadata{};
                        break;
                    case Kind::CLOSE:
                        ++markers_done_;
                        // Always finalize, also after a failure: rows encoded
                        // before it stay readable, and an I/O failure makes the
                        // codec refuse a clean footer by itself.
                        try { inner_.close(); } catch (...) { fail(std::current_exception()); }
                        stop = true;
                        break;
                }
                ++t;
                if (stop) {
                    tail_.store(t, std::memory_order_seq_cst);
                    return;        // the producer is in join(), nobody waits for space
                }
                // Return space in chunks so a blocked producer is not held
                // for a whole batch.
                if ((t & 63) == 0) {
                    tail_.store(t, std::memory_order_seq_cst);
                    if (producer_waiting_.load(std::memory_order_seq_cst)) {
                        { std::lock_guard<std::mutex> lk(mutex_); }
                        cv_space_.notify_one();
                    }
                }
            }
            tail_.store(t, std::memory_order_seq_cst);
            if (producer_waiting_.load(std::memory_order_seq_cst)) {
                { std::lock_guard<std::mutex> lk(mutex_); }
                cv_space_.notify_one();
            }
        }
    }

} // namespace bcsv
