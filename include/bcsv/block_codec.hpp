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
 * @file block_codec.hpp
 * @brief Compresses and decompresses one block with LZ4 or zstd, chosen at run time.
 *
 * zstd is optional: without BCSV_HAS_ZSTD (CMake: BCSV_ENABLE_ZSTD=OFF) every
 * attempt to use it throws NO_ZSTD_IN_BUILD.
 */

#include "byte_buffer.h"
#include "lz4_block.hpp"

#ifdef BCSV_HAS_ZSTD
#include "zstd-1.6.0/zstd.h"
#endif

#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>

namespace bcsv {

enum class BlockAlgorithm : uint8_t { LZ4, ZSTD };

inline constexpr const char* NO_ZSTD_IN_BUILD =
    "zstd packets are not supported by this build (CMake: BCSV_ENABLE_ZSTD=OFF; other builds: BCSV_HAS_ZSTD is not defined)";

class BlockCodec {
public:
    /// Prepares compress(). `level` is the BCSV compression level 1-9; for zstd it is the zstd level.
    void init(BlockAlgorithm algorithm, int level) {
        if (algorithm == BlockAlgorithm::LZ4) {
            lz4_.init(level);
        } else {
#ifdef BCSV_HAS_ZSTD
            zstd_level_ = level;
            if (!zstd_) zstd_.reset(ZSTD_createCCtx());
            if (!zstd_) throw std::bad_alloc();
#else
            throw std::runtime_error(NO_ZSTD_IN_BUILD);
#endif
        }
        algorithm_ = algorithm;
    }

    /// Appends the compressed block to `out`. Needs init(). `raw` must not be empty: LZ4 has no block for that.
    void compress(std::span<const std::byte> raw, ByteBuffer& out) {
        if (algorithm_ == BlockAlgorithm::LZ4) {
            lz4_.compress(raw, out);
            return;
        }
#ifdef BCSV_HAS_ZSTD
        const size_t offset = out.size();
        out.resize(offset + ZSTD_compressBound(raw.size()));
        const size_t written = ZSTD_compressCCtx(zstd_.get(), out.data() + offset, out.size() - offset,
                                                 raw.data(), raw.size(), zstd_level_);
        if (ZSTD_isError(written)) {
            throw std::runtime_error(std::string("zstd compression failed: ") + ZSTD_getErrorName(written));
        }
        out.resize(offset + written);
#endif
    }

    /// Fills `raw` exactly. Throws std::runtime_error if `stored` is damaged or holds another number
    /// of bytes, std::bad_alloc if there is no memory for zstd to work in.
    static void decompress(BlockAlgorithm algorithm, std::span<const std::byte> stored,
                           std::span<std::byte> raw) {
        if (algorithm == BlockAlgorithm::LZ4) {
            if (stored.size() > INT_MAX || raw.size() > INT_MAX ||
                LZ4_decompress_safe(reinterpret_cast<const char*>(stored.data()),
                                    reinterpret_cast<char*>(raw.data()),
                                    static_cast<int>(stored.size()),
                                    static_cast<int>(raw.size())) != static_cast<int>(raw.size())) {
                throw std::runtime_error("LZ4 block is damaged");
            }
            return;
        }
#ifdef BCSV_HAS_ZSTD
        // Exactly one frame that states its size. Decompressing it in one call into a
        // buffer of that size allocates nothing for the window the frame asks for.
        const std::unique_ptr<ZSTD_DCtx, FreeZstd> context(ZSTD_createDCtx());
        if (!context) throw std::bad_alloc();
        if (ZSTD_getFrameContentSize(stored.data(), stored.size()) != raw.size() ||
            ZSTD_findFrameCompressedSize(stored.data(), stored.size()) != stored.size() ||
            ZSTD_decompressDCtx(context.get(), raw.data(), raw.size(), stored.data(), stored.size()) != raw.size()) {
            throw std::runtime_error("zstd block is damaged");
        }
#else
        throw std::runtime_error(NO_ZSTD_IN_BUILD);
#endif
    }

    /// Upper limit of the raw size of a valid block. Check a declared size against it before allocating.
    static constexpr uint64_t maxExpanded(BlockAlgorithm algorithm, uint64_t stored_size) noexcept {
        // A zstd block gives at most 128 KiB and takes at least 4 bytes.
        return algorithm == BlockAlgorithm::LZ4 ? lz4MaxExpansionBound(stored_size)
                                                : (stored_size / 4 + 1) * (128 * 1024);
    }

private:
#ifdef BCSV_HAS_ZSTD
    struct FreeZstd {
        void operator()(ZSTD_CCtx* context) const noexcept { ZSTD_freeCCtx(context); }
        void operator()(ZSTD_DCtx* context) const noexcept { ZSTD_freeDCtx(context); }
    };
    std::unique_ptr<ZSTD_CCtx, FreeZstd> zstd_;
    int zstd_level_{0};
#endif
    LZ4BlockCompressor lz4_;
    BlockAlgorithm     algorithm_{BlockAlgorithm::LZ4};
};

} // namespace bcsv
