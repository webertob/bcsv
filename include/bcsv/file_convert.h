/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file file_convert.h  convertFile(): other codecs, other metadata, or a file that programs of bcsv 1.5 can read. */

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "metadata.h"

namespace bcsv {

    enum class FormatTarget {
        V1_6,   ///< the format of this library
        V1_5    ///< docs/FORMAT.md, appendix B: every program of bcsv 1.5 can read it
    };

    struct ConvertOptions {
        FormatTarget            target = FormatTarget::V1_6;
        /// Names as in codec_names.h. Empty: as in the input; for V1_5 delta instead of delta_sparse,
        /// and packet_lz4_batch instead of packet_zstd_batch.
        std::string             row_codec{}, file_codec{};
        /// Empty: as in the input, or DEFAULT_COMPRESSION_LEVEL if the input is not compressed or if
        /// the compression changes between LZ4 and zstd.
        std::optional<int>      compression_level{};
        std::optional<int>      block_size_kb{};                    ///< packet size; empty: as in the input
        std::optional<Metadata> header_metadata{}, footer_metadata{};   ///< replace those of the input; empty: keep
        bool                    drop_metadata = false;              ///< V1_5 only: leave out metadata, which 1.5 does not have
        bool                    widen_small_floats = false;         ///< V1_5 only: store FLOAT16 and FLOAT8 columns as FLOAT, which is exact
        /// Accept an incomplete input and convert what is intact: the complete packets of a file
        /// without a valid footer; when recoding, the rows of a stream file up to the first damage.
        bool                    salvage = false;
        bool                    overwrite = false;                  ///< replace an existing output file
    };

    struct ConvertReport {
        uint64_t                 rows = 0;
        bool                     rows_known = true;       ///< false for a stream file that was copied: nothing states its rows
        bool                     packets_copied = false;  ///< the packets, or rows of a stream file, are the bytes of the input
        std::vector<std::string> changes;                 ///< what differs from the input, for example "row codec: delta_sparse -> delta"
    };

    /**
     * @brief Convert a BCSV file of any readable version into a new file.
     *
     * The packets are copied without decoding them if codecs, level, packet size and column types stay
     * the same, else all rows are read and written again. The output is read back and compared: every
     * byte of a copy, every value after recoding. Only then it gets its name; after an error neither
     * the output nor a temporary file is left, and an existing output is unchanged.
     *
     * The creation time stays. Without options a file of this version gives identical bytes.
     * A damaged packet is not noticed while copying; it stays damaged, and readers report it.
     *
     * @param in   stays unchanged
     * @param out  another path, in an existing directory
     * @throws std::exception with the reason. What the target cannot hold is refused, before anything
     *         is written, unless an option allows to change it; `changes` then lists it.
     */
    ConvertReport convertFile(const std::filesystem::path& in, const std::filesystem::path& out, const ConvertOptions& options = {});

} // namespace bcsv
