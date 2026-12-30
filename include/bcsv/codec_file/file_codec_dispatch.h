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
 * @file file_codec_dispatch.h
 * @brief FileCodecDispatch — runtime file-codec selection with managed lifetime.
 *
 * Runtime file-codec selection happens once (at file-open time) and subsequent
 * per-row operations dispatch through pre-bound function pointers without
 * per-row branching.
 *
 * Pattern mirrors RowCodecDispatch: manual type erasure with void* context
 * and static trampoline functions.
 *
 * Both Writer and Reader use FileCodecDispatch (unlike RowCodecs where Writer
 * uses compile-time selection).  The I/O-dominated cost of file-codec
 * operations (disk writes, LZ4 compression, xxHash checksums) makes a single
 * indirect call (~2ns) negligible.
 *
 * Lifecycle (write):  setupWrite → (beginWrite → writeRow)* → finalize
 * Lifecycle (read):   setupRead → (readRow)*
 */

#include "file_codec_stream001.h"
#include "file_codec_stream_lz4_001.h"
#include "file_codec_packet001.h"
#include "file_codec_packet_lz4_001.h"
#ifdef BCSV_HAS_BATCH_CODEC
#include "file_codec_packet_batch001.h"
#endif
#include "../block_codec.hpp"
#include "../definitions.h"
#include "../byte_buffer.h"

#include <cassert>
#include <cstddef>
#include <ostream>
#include <istream>
#include <span>
#include <stdexcept>
#include <utility>

namespace bcsv {

namespace detail {
    /// Why this build has no codec @p id (see the CMake options); nullptr if it has.
    inline constexpr const char* missingFileCodec(FileCodecId id) noexcept {
#ifndef BCSV_HAS_BATCH_CODEC
        if (id == FileCodecId::PACKET_LZ4_BATCH_001)
            return "PACKET_LZ4_BATCH_001 requires BCSV_HAS_BATCH_CODEC (CMake: BCSV_ENABLE_BATCH_CODEC=ON)";
#endif
#if !defined(BCSV_HAS_BATCH_CODEC) || !defined(BCSV_HAS_ZSTD)
        if (id == FileCodecId::PACKET_ZSTD_BATCH_001) return NO_ZSTD_IN_BUILD;
#endif
        (void)id;
        return nullptr;
    }
}

class FileCodecDispatch {
public:
    // ── Function pointer types ──────────────────────────────────────────
    using SetupWriteFn           = void (*)(void* ctx, std::ostream& os, const FileHeader& header);
    using SetupReadFn            = void (*)(void* ctx, std::istream& is, const FileHeader& header);
    using BeginWriteFn           = bool (*)(void* ctx, std::ostream& os, uint64_t rowCnt);
    using WriteRowFn             = void (*)(void* ctx, std::ostream& os, std::span<const std::byte> rowData);
    using FinalizeFn             = void (*)(void* ctx, std::ostream& os, uint64_t totalRows, const ByteBuffer& footerSection);
    using WriteBufferFn          = ByteBuffer& (*)(void* ctx);
    using ReadRowFn              = std::span<const std::byte> (*)(void* ctx, std::istream& is);
    using ReadGoodFn             = bool (*)(const void* ctx, std::istream& is);
    using FinishPacketReadFn     = void (*)(void* ctx, std::istream& is);
    using WaitForStreamFn        = void (*)(void* ctx);
    using FailedPacketOffsetFn   = std::streamoff (*)(const void* ctx);
    using PacketBoundaryCrossedFn = bool (*)(const void* ctx);
    using ResetFn                = void (*)(void* ctx);
    using SeekToPacketFn         = bool (*)(void* ctx, std::istream& is, std::streamoff offset);
    using FlushPacketFn          = bool (*)(void* ctx, std::ostream& os, uint64_t rowCnt);
    using DestroyFn              = void (*)(void* ctx);

    // ── Constructors / Rule of Five ─────────────────────────────────────

    FileCodecDispatch() = default;

    ~FileCodecDispatch() { destroy(); }

    // Non-copyable (LZ4 codec variants are non-copyable).
    FileCodecDispatch(const FileCodecDispatch&) = delete;
    FileCodecDispatch& operator=(const FileCodecDispatch&) = delete;

    FileCodecDispatch(FileCodecDispatch&& other) noexcept {
        moveFrom(std::move(other));
    }

    FileCodecDispatch& operator=(FileCodecDispatch&& other) noexcept {
        if (this != &other) {
            destroy();
            moveFrom(std::move(other));
        }
        return *this;
    }

    // ── Setup ───────────────────────────────────────────────────────────

    /// Select and construct a concrete file codec by ID. Throws if this build does not have it.
    void setup(FileCodecId id) {
        destroy();
        if (const char* reason = detail::missingFileCodec(id)) throw std::logic_error(reason);
        codec_id_ = id;

        switch (id) {
            case FileCodecId::STREAM_001:
                constructCodec<FileCodecStream001>();
                break;
            case FileCodecId::STREAM_LZ4_001:
                constructCodec<FileCodecStreamLZ4001>();
                break;
            case FileCodecId::PACKET_001:
                constructCodec<FileCodecPacket001>();
                break;
            case FileCodecId::PACKET_LZ4_001:
                constructCodec<FileCodecPacketLZ4001>();
                break;
            case FileCodecId::PACKET_LZ4_BATCH_001:
            case FileCodecId::PACKET_ZSTD_BATCH_001:   // the header flag tells the codec
#ifdef BCSV_HAS_BATCH_CODEC
                constructCodec<FileCodecPacketBatch001>();
#endif
                break;
        }
        if (!ctx_) throw std::logic_error("FileCodecDispatch::setup: unsupported FileCodecId");
    }

    /// Convenience: resolve codec from header fields, then construct.
    void select(uint8_t compressionLevel, FileFlags flags) {
        setup(resolveFileCodecId(compressionLevel, flags));
    }

    void destroy() noexcept {
        if (ctx_ != nullptr && destroy_fn_ != nullptr) {
            destroy_fn_(ctx_);
        }
        ctx_ = nullptr;
        nullifyFnPtrs();
    }

    // ── Forwarding ──────────────────────────────────────────────────────

    void setupWrite(std::ostream& os, const FileHeader& header) {
        assert(ctx_ && setup_write_fn_);
        setup_write_fn_(ctx_, os, header);
    }

    void setupRead(std::istream& is, const FileHeader& header) {
        assert(ctx_ && setup_read_fn_);
        setup_read_fn_(ctx_, is, header);
    }

    bool beginWrite(std::ostream& os, uint64_t rowCnt) {
        assert(ctx_ && begin_write_fn_);
        return begin_write_fn_(ctx_, os, rowCnt);
    }

    void writeRow(std::ostream& os, std::span<const std::byte> rowData) {
        assert(ctx_ && write_row_fn_);
        write_row_fn_(ctx_, os, rowData);
    }

    void finalize(std::ostream& os, uint64_t totalRows, const ByteBuffer& footerSection = {}) {
        assert(ctx_ && finalize_fn_);
        finalize_fn_(ctx_, os, totalRows, footerSection);
    }

    ByteBuffer& writeBuffer() {
        assert(ctx_ && write_buffer_fn_);
        return write_buffer_fn_(ctx_);
    }

    std::span<const std::byte> readRow(std::istream& is) {
        assert(ctx_ && read_row_fn_);
        return read_row_fn_(ctx_, is);
    }

    /// True while more rows may be readable.  Synchronous codecs report the
    /// stream state; codecs with an internal I/O thread (batch) answer from
    /// their own state because the main thread must not poll a stream the
    /// background thread may be using concurrently.
    bool readGood(std::istream& is) const {
        assert(ctx_ && read_good_fn_);
        return read_good_fn_(ctx_, is);
    }

    /// Direct access, after the rows the file index assigns to the current
    /// packet: check that the packet ends there, without touching the next
    /// packet. Synchronous packet codecs consume + validate terminator and
    /// checksum; the batch codec (checksum validated up front) checks that the
    /// terminator follows. No-op for stream codecs (no packet framing).
    /// Throws if the packet holds more rows or its checksum mismatches.
    void finishPacketRead(std::istream& is) {
        if (ctx_ && finish_packet_read_fn_) {
            finish_packet_read_fn_(ctx_, is);
        }
    }

    /// Before the main thread uses the stream itself in the middle of reading:
    /// wait for a codec that reads ahead on it (batch). No-op for the others.
    void waitForStream() {
        if (ctx_ && wait_for_stream_fn_) {
            wait_for_stream_fn_(ctx_);
        }
    }

    bool packetBoundaryCrossed() const {
        assert(ctx_ && packet_boundary_crossed_fn_);
        return packet_boundary_crossed_fn_(ctx_);
    }

    /// After an exception of setupRead() or readRow(): where the packet starts
    /// that could not be read. -1 if the codec has no packets, or if the packet
    /// itself is intact (batch: its checksum is right, its content is not).
    std::streamoff failedPacketOffset() const {
        return ctx_ && failed_packet_offset_fn_ ? failed_packet_offset_fn_(ctx_) : std::streamoff(-1);
    }

    void reset() {
        assert(ctx_ && reset_fn_);
        reset_fn_(ctx_);
    }

    /// Seek to a specific packet by absolute file offset.
    /// Only supported by packet-based codecs; returns false if unsupported or on error.
    bool seekToPacket(std::istream& is, std::streamoff offset) {
        if (!ctx_ || !seek_to_packet_fn_) {
            return false;
        }
        return seek_to_packet_fn_(ctx_, is, offset);
    }

    /// Flush: close the current packet (terminator + checksum), flush the OS
    /// stream, then open a new packet for subsequent writes.
    /// Returns true if a packet boundary was crossed (Writer resets RowCodec).
    bool flushPacket(std::ostream& os, uint64_t rowCnt) {
        assert(ctx_ && flush_packet_fn_);
        return flush_packet_fn_(ctx_, os, rowCnt);
    }

    /// Non-blocking flush: same packet boundary as flushPacket(), handed to the
    /// codec's I/O thread (batch). Codecs without one do a plain flushPacket().
    bool flushPacketAsync(std::ostream& os, uint64_t rowCnt) {
        assert(ctx_ && flush_packet_async_fn_);
        return flush_packet_async_fn_(ctx_, os, rowCnt);
    }

    /// True if this codec supports seekToPacket() (packet-based codecs only).
    bool supportsSeek() const noexcept { return seek_to_packet_fn_ != nullptr; }

    // ── Queries ─────────────────────────────────────────────────────────

    bool isSetup() const noexcept { return ctx_ != nullptr; }
    FileCodecId codecId() const noexcept { return codec_id_; }

private:
    FileCodecId codec_id_{FileCodecId::PACKET_LZ4_001};
    void* ctx_{nullptr};

    SetupWriteFn            setup_write_fn_{nullptr};
    SetupReadFn             setup_read_fn_{nullptr};
    BeginWriteFn            begin_write_fn_{nullptr};
    WriteRowFn              write_row_fn_{nullptr};
    FinalizeFn              finalize_fn_{nullptr};
    WriteBufferFn           write_buffer_fn_{nullptr};
    ReadRowFn               read_row_fn_{nullptr};
    ReadGoodFn              read_good_fn_{nullptr};
    FinishPacketReadFn      finish_packet_read_fn_{nullptr};
    WaitForStreamFn         wait_for_stream_fn_{nullptr};
    PacketBoundaryCrossedFn packet_boundary_crossed_fn_{nullptr};
    FailedPacketOffsetFn    failed_packet_offset_fn_{nullptr};
    ResetFn                 reset_fn_{nullptr};
    SeekToPacketFn          seek_to_packet_fn_{nullptr};
    FlushPacketFn           flush_packet_fn_{nullptr};
    FlushPacketFn           flush_packet_async_fn_{nullptr};
    DestroyFn               destroy_fn_{nullptr};

    void nullifyFnPtrs() noexcept {
        setup_write_fn_ = nullptr;
        setup_read_fn_ = nullptr;
        begin_write_fn_ = nullptr;
        write_row_fn_ = nullptr;
        finalize_fn_ = nullptr;
        write_buffer_fn_ = nullptr;
        read_row_fn_ = nullptr;
        read_good_fn_ = nullptr;
        finish_packet_read_fn_ = nullptr;
        wait_for_stream_fn_ = nullptr;
        packet_boundary_crossed_fn_ = nullptr;
        failed_packet_offset_fn_ = nullptr;
        reset_fn_ = nullptr;
        seek_to_packet_fn_ = nullptr;
        flush_packet_fn_ = nullptr;
        flush_packet_async_fn_ = nullptr;
        destroy_fn_ = nullptr;
    }

    void moveFrom(FileCodecDispatch&& other) noexcept {
        codec_id_ = other.codec_id_;
        ctx_ = other.ctx_;
        setup_write_fn_ = other.setup_write_fn_;
        setup_read_fn_ = other.setup_read_fn_;
        begin_write_fn_ = other.begin_write_fn_;
        write_row_fn_ = other.write_row_fn_;
        finalize_fn_ = other.finalize_fn_;
        write_buffer_fn_ = other.write_buffer_fn_;
        read_row_fn_ = other.read_row_fn_;
        read_good_fn_ = other.read_good_fn_;
        finish_packet_read_fn_ = other.finish_packet_read_fn_;
        wait_for_stream_fn_ = other.wait_for_stream_fn_;
        packet_boundary_crossed_fn_ = other.packet_boundary_crossed_fn_;
        failed_packet_offset_fn_ = other.failed_packet_offset_fn_;
        reset_fn_ = other.reset_fn_;
        seek_to_packet_fn_ = other.seek_to_packet_fn_;
        flush_packet_fn_ = other.flush_packet_fn_;
        flush_packet_async_fn_ = other.flush_packet_async_fn_;
        destroy_fn_ = other.destroy_fn_;

        other.ctx_ = nullptr;
        other.nullifyFnPtrs();
    }

    // ── Trampoline factory ──────────────────────────────────────────────

    /// Helper: constructs a concrete codec on the heap and wires all
    /// function pointers.  Works for any type satisfying FileCodecConcept.
    template<typename ConcreteCodec>
    void constructCodec() {
        ctx_ = new ConcreteCodec();

        setup_write_fn_ = [](void* ctx, std::ostream& os, const FileHeader& h) {
            static_cast<ConcreteCodec*>(ctx)->setupWrite(os, h);
        };
        setup_read_fn_ = [](void* ctx, std::istream& is, const FileHeader& h) {
            static_cast<ConcreteCodec*>(ctx)->setupRead(is, h);
        };
        begin_write_fn_ = [](void* ctx, std::ostream& os, uint64_t r) -> bool {
            return static_cast<ConcreteCodec*>(ctx)->beginWrite(os, r);
        };
        write_row_fn_ = [](void* ctx, std::ostream& os, std::span<const std::byte> d) {
            static_cast<ConcreteCodec*>(ctx)->writeRow(os, d);
        };
        finalize_fn_ = [](void* ctx, std::ostream& os, uint64_t t, const ByteBuffer& f) {
            static_cast<ConcreteCodec*>(ctx)->finalize(os, t, f);
        };
        write_buffer_fn_ = [](void* ctx) -> ByteBuffer& {
            return static_cast<ConcreteCodec*>(ctx)->writeBuffer();
        };
        read_row_fn_ = [](void* ctx, std::istream& is) -> std::span<const std::byte> {
            return static_cast<ConcreteCodec*>(ctx)->readRow(is);
        };
        packet_boundary_crossed_fn_ = [](const void* ctx) -> bool {
            return static_cast<const ConcreteCodec*>(ctx)->packetBoundaryCrossed();
        };
        // Codecs with an internal I/O thread provide readGood(); synchronous
        // codecs fall back to plain stream-state polling.
        if constexpr (requires(const ConcreteCodec& c, std::istream& is) {
            { c.readGood(is) } -> std::convertible_to<bool>;
        }) {
            read_good_fn_ = [](const void* ctx, std::istream& is) -> bool {
                return static_cast<const ConcreteCodec*>(ctx)->readGood(is);
            };
        } else {
            read_good_fn_ = [](const void* /*ctx*/, std::istream& is) -> bool {
                return is.good();
            };
        }
        // Packet codecs provide finishPacketRead(); stream codecs have no
        // packet framing and don't need it — the dispatch no-ops for them.
        if constexpr (requires(ConcreteCodec& c, std::istream& is) {
            c.finishPacketRead(is);
        }) {
            finish_packet_read_fn_ = [](void* ctx, std::istream& is) {
                static_cast<ConcreteCodec*>(ctx)->finishPacketRead(is);
            };
        } else {
            finish_packet_read_fn_ = nullptr;
        }
        if constexpr (requires(ConcreteCodec& c) { c.waitForStream(); }) {
            wait_for_stream_fn_ = [](void* ctx) {
                static_cast<ConcreteCodec*>(ctx)->waitForStream();
            };
        } else {
            wait_for_stream_fn_ = nullptr;
        }
        if constexpr (requires(const ConcreteCodec& c) { c.failedPacketOffset(); }) {
            failed_packet_offset_fn_ = [](const void* ctx) -> std::streamoff {
                return static_cast<const ConcreteCodec*>(ctx)->failedPacketOffset();
            };
        } else {
            failed_packet_offset_fn_ = nullptr;
        }
        reset_fn_ = [](void* ctx) {
            static_cast<ConcreteCodec*>(ctx)->reset();
        };
        // Wire seekToPacket only if the codec has the method (SFINAE)
        if constexpr (requires(ConcreteCodec& c, std::istream& is, std::streamoff off) {
            { c.seekToPacket(is, off) } -> std::convertible_to<bool>;
        }) {
            seek_to_packet_fn_ = [](void* ctx, std::istream& is, std::streamoff off) -> bool {
                return static_cast<ConcreteCodec*>(ctx)->seekToPacket(is, off);
            };
        } else {
            seek_to_packet_fn_ = nullptr;
        }
        flush_packet_fn_ = [](void* ctx, std::ostream& os, uint64_t r) -> bool {
            return static_cast<ConcreteCodec*>(ctx)->flushPacket(os, r);
        };
        if constexpr (requires(ConcreteCodec& c, std::ostream& os, uint64_t r) {
            { c.flushPacketAsync(os, r) } -> std::convertible_to<bool>;
        }) {
            flush_packet_async_fn_ = [](void* ctx, std::ostream& os, uint64_t r) -> bool {
                return static_cast<ConcreteCodec*>(ctx)->flushPacketAsync(os, r);
            };
        } else {
            flush_packet_async_fn_ = flush_packet_fn_;
        }
        destroy_fn_ = [](void* ctx) {
            delete static_cast<ConcreteCodec*>(ctx);
        };
    }
};

} // namespace bcsv
