/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file cli_edit.h  Writes a changed version of a file, with the same encoding: bcsvSed, bcsvPatch and bcsvMerge. */

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <bcsv/bcsv.h>
#include "cli_common.h"
#include "cli_io.h"

namespace bcsv_cli {

/// How a file is changed: what the reports add if it was one of 1.5, which the Writer does not write.
inline std::string withFormat(const std::string& how, const bcsv::FileHeader& before) {
    return before.getMagic() == bcsv::BCSV_MAGIC_1_6 ? how : how + ", now in the format of 1.6";
}

/**
 * Opens a writer for `path`, or for standard output if it is "-", with the codecs of `like`, and passes it to write(writer).
 * Before that, setUp(writer) sets its metadata. The creation time is that of `like` too, unless one is given.
 */
template<typename SetUp, typename Write>
void writeLike(const bcsv::FileHeader& like, const bcsv::Layout& layout, std::optional<uint64_t> creation_time, const std::string& path,
               SetUp&& setUp, Write&& write) {
    const size_t level = like.getCompressionLevel(), packet_size = like.getPacketSize();
    const bcsv::FileFlags flags = bcsv::fileCodecFlags(bcsv::resolveFileCodecId(like.getCompressionLevel(), like.getFlags()));
    bcsv::visitWriter(layout, bcsv::resolveRowCodecId(like.getFlags()), [&](auto& writer) {
        writer.setCreationTime(creation_time.value_or(like.getCreationTime()));
        setUp(writer);
        openOutput(writer, path, true, level, packet_size == 0 ? bcsv::DEFAULT_PACKET_SIZE_KB : packet_size / 1024, flags);
        try {
            write(writer);
        } catch (...) {
            if (path == "-") cutStdout();
            throw;
        }
        writer.close();
    });
}

/// Replaces the footer. The old one is not cut off first, so that it can be put back if the disk is full.
inline void replaceFooter(const std::string& path, bcsv::detail::StoredFile& file, bcsv::FileFooter& footer) {
    std::string old(static_cast<size_t>(file.size - file.end), '\0');
    file.stream.clear();
    file.stream.seekg(static_cast<std::streamoff>(file.end));
    file.stream.read(old.data(), static_cast<std::streamsize>(old.size()));
    file.stream.close();
    requireNoWriter(path);
    std::ostringstream bytes;
    footer.write(bytes);
    const auto store = [&](const std::string& text) {
        std::fstream os(path, std::ios::binary | std::ios::in | std::ios::out);
        os.seekp(static_cast<std::streamoff>(file.end));
        os.write(text.data(), static_cast<std::streamsize>(text.size()));
        os.close();
        return !os.fail();
    };
    const bool stored = store(bytes.str());
    if (!stored) store(old);
    std::filesystem::resize_file(path, file.end + (stored ? bytes.str() : old).size());
    if (!stored) throw std::runtime_error("cannot write the footer (disk full?); the file is as it was");
}

/**
 * Writes `in` with other metadata to `out`, which can be the same path.
 *
 * In place, and if only the footer of a 1.6 file changes, just the footer is written again. If the machine stops in that moment,
 * the file has none: it is then read like an interrupted recording, and bcsvRepair writes a footer, but the footer metadata is
 * lost. `safe` copies the file instead, as every other change does: the packets as they are, and then the copy is renamed.
 *
 * @return how it was done, for the report
 */
inline std::string replaceMetadata(const std::string& in, const std::string& out, const bcsv::Metadata& header, const bcsv::Metadata& footer,
                                   bool safe, std::optional<uint64_t> creation_time = {}) {
    bcsv::detail::StoredFile file(in);
    header.requireStorable(footer, file.layout.columnCount());
    footer.requireStorable(header, file.layout.columnCount());
    if (in == out && !safe && !creation_time && file.has_footer && file.header.getMagic() == bcsv::BCSV_MAGIC_1_6 &&
        compareMetadata(header, file.header.metadata()).empty()) {
        bcsv::ByteBuffer section;
        bcsv::detail::appendMetadataSection(footer, section);
        bcsv::FileFooter replacement(file.footer.packetIndex(), file.footer.rowCount(), std::move(section));
        replaceFooter(in, file, replacement);
        return "footer replaced";
    }
    file.stream.close();
    bcsv::ConvertOptions options;
    options.drop_metadata = true;   // what is given is all that remains
    options.header_metadata = header;
    options.footer_metadata = footer;
    options.creation_time = creation_time;
    options.overwrite = true;       // the temporary file exists
    writeViaTemp(out, [&](const std::filesystem::path& path) { bcsv::convertFile(in, path, options); });
    return withFormat("file copied", file.header);
}

} // namespace bcsv_cli
