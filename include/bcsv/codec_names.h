/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file codec_names.h  The names of the row and file codecs, the same in all APIs and tools. */

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "definitions.h"

namespace bcsv {

    namespace detail {
        inline constexpr std::string_view ROW_CODEC_NAMES[] = {   // in the order of RowCodecId
            "flat", "zoh", "delta", "delta_sparse"};
        inline constexpr std::string_view FILE_CODEC_NAMES[] = {  // in the order of FileCodecId
            "stream", "stream_lz4", "packet", "packet_lz4", "packet_lz4_batch", "packet_zstd_batch"};

        inline size_t codecIndex(std::span<const std::string_view> names, std::string_view name, const char* what) {
            std::string known;
            for (size_t i = 0; i < names.size(); ++i) {
                if (names[i] == name) return i;
                known += (i == 0 ? "" : ", ") + std::string(names[i]);
            }
            throw std::invalid_argument("Unknown " + std::string(what) + " '" + std::string(name) + "' (known: " + known + ")");
        }
    }

    constexpr std::string_view toString(RowCodecId id)  { return detail::ROW_CODEC_NAMES[static_cast<size_t>(id)]; }
    constexpr std::string_view toString(FileCodecId id) { return detail::FILE_CODEC_NAMES[static_cast<size_t>(id)]; }

    /// Throws std::invalid_argument for an unknown name.
    inline RowCodecId rowCodecId(std::string_view name) {
        return static_cast<RowCodecId>(detail::codecIndex(detail::ROW_CODEC_NAMES, name, "row codec"));
    }
    inline FileCodecId fileCodecId(std::string_view name) {
        return static_cast<FileCodecId>(detail::codecIndex(detail::FILE_CODEC_NAMES, name, "file codec"));
    }

    constexpr bool isStream(FileCodecId id)     { return id == FileCodecId::STREAM_001 || id == FileCodecId::STREAM_LZ4_001; }
    constexpr bool isCompressed(FileCodecId id) { return id != FileCodecId::STREAM_001 && id != FileCodecId::PACKET_001; }

    /// The flags that select the file codec in Writer::open(), with level 0 unless it isCompressed().
    constexpr FileFlags fileCodecFlags(FileCodecId id) {
        if (isStream(id))                             return FileFlags::STREAM_MODE;
        if (id == FileCodecId::PACKET_LZ4_BATCH_001)  return FileFlags::BATCH_COMPRESS;
        if (id == FileCodecId::PACKET_ZSTD_BATCH_001) return FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS;
        return FileFlags::NONE;
    }

} // namespace bcsv
