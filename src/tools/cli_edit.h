/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file cli_edit.h  Replaces the metadata, or the rows, of a file: bcsvSed, bcsvPatch and bcsvMerge. */

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <bcsv/bcsv.h>
#include "cli_common.h"
#include "cli_io.h"

namespace bcsv_cli {

/// Whether two sets of metadata would be stored as the same bytes.
inline bool sameMetadata(const bcsv::Metadata& a, const bcsv::Metadata& b) {
    bcsv::ByteBuffer bytes_a, bytes_b;
    bcsv::detail::appendMetadataSection(a, bytes_a);
    bcsv::detail::appendMetadataSection(b, bytes_b);
    return bytes_a == bytes_b;
}

/**
 * Writes `in` with other metadata to `out`, which can be the same path.
 *
 * In place, and if only the footer of a 1.6 file changes, just the footer is written again. If that is interrupted, the file has none: it
 * is then read like an interrupted recording, and bcsvRepair writes a footer, but the footer metadata is lost. `safe` copies
 * the file instead, as every other change does: the packets as they are, and then the copy is renamed.
 *
 * @return how it was done, for the report
 */
inline std::string replaceMetadata(const std::string& in, const std::string& out, const bcsv::Metadata& header, const bcsv::Metadata& footer,
                                   bool safe, std::optional<uint64_t> creation_time = {}) {
    namespace fs = std::filesystem;
    bcsv::detail::StoredFile file(in);
    const bool in_place = in == out;
    header.requireStorable(footer, file.layout.columnCount());
    footer.requireStorable(header, file.layout.columnCount());
    if (in_place && !safe && !creation_time && file.has_footer && file.header.getMagic() == bcsv::BCSV_MAGIC_1_6 &&
        sameMetadata(header, file.header.metadata())) {
        bcsv::ByteBuffer section;
        bcsv::detail::appendMetadataSection(footer, section);
        bcsv::FileFooter replacement(file.footer.packetIndex(), file.footer.rowCount(), std::move(section));
        file.stream.close();
        fs::resize_file(in, file.end);
        std::ofstream os(in, std::ios::binary | std::ios::app);
        if (!replacement.write(os) || !os.flush()) throw std::runtime_error("Cannot write the footer (disk full?); bcsvRepair --in-place writes a new one");
        return "footer replaced";
    }
    file.stream.close();
    bcsv::ConvertOptions options;
    options.drop_metadata = true;   // what is given is all that remains
    options.header_metadata = header;
    options.footer_metadata = footer;
    options.creation_time = creation_time;
    options.overwrite = true;       // the temporary file exists
    writeViaTemp(in_place ? fs::canonical(in) : fs::path(out), [&](const fs::path& path) { bcsv::convertFile(in, path, options); });
    return "file copied";
}

/// The encoding of a file, for an output that shall have the same.
struct Encoding {
    std::string row_codec, file_codec;
    size_t      compression_level, block_size_kb;

    explicit Encoding(const bcsv::FileHeader& header)
        : row_codec(toString(bcsv::resolveRowCodecId(header.getFlags()))),
          file_codec(toString(bcsv::resolveFileCodecId(header.getCompressionLevel(), header.getFlags()))),
          compression_level(header.getCompressionLevel()),
          block_size_kb(header.getPacketSize() == 0 ? bcsv::DEFAULT_PACKET_SIZE_KB : header.getPacketSize() / 1024) {}

    bool isStream() const { return bcsv::isStream(bcsv::fileCodecId(file_codec)); }
};

} // namespace bcsv_cli
