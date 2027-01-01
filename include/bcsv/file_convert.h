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
        /// Merged into those of the input: an entry replaces that of its key. A key is in the header or in
        /// the footer, not in both.
        std::optional<Metadata> header_metadata{}, footer_metadata{};
        bool                    drop_metadata = false;              ///< leave out those of the input, which 1.5 does not have
        bool                    widen_small_floats = false;         ///< V1_5 only: store FLOAT16 and FLOAT8 columns as FLOAT, which is exact
        /// Accept damage inside the data, and convert the rows before the first damage. Not needed for
        /// an interrupted recording, see convertFile().
        bool                    salvage = false;
        bool                    overwrite = false;                  ///< replace an existing output file
        std::optional<uint64_t> creation_time{};                    ///< seconds since 1970, 0 = unknown; empty: as in the input
    };

    struct ConvertReport {
        uint64_t                 rows = 0;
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
     * The creation time stays unless creation_time is given. Without options a file of this version gives
     * identical bytes.
     *
     * An interrupted recording simply ends: it has no footer, may end in the middle of a packet or row, and
     * zero bytes may follow. It is converted without an error: all complete rows, and `changes` has the
     * information. Damage is an error without `salvage`: every packet and row of the input is compared
     * with its checksum, also if it is only copied. A copy of a file that has a footer is written while a
     * second thread checks the input; a file without one is checked before it is copied.
     *
     * @param in   stays unchanged
     * @param out  another path, in an existing directory
     * @throws std::exception with the reason. What the target cannot hold is refused, before anything
     *         is written, unless an option allows to change it; `changes` then lists it.
     */
    ConvertReport convertFile(const std::filesystem::path& in, const std::filesystem::path& out, const ConvertOptions& options = {});

} // namespace bcsv
