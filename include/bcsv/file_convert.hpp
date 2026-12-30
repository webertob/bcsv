/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file file_convert.hpp  Implementation of convertFile(). The only code that writes a header of 1.5. */

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "checksum.hpp"
#include "codec_file/packet_scan.h"
#include "codec_names.h"
#include "file_convert.h"
#include "file_footer.h"
#include "file_header.hpp"
#include "reader.hpp"
#include "writer.hpp"

namespace bcsv {

    namespace detail {

        /// A file next to `target`; removed at the end unless it was renamed.
        struct TemporaryFile {
            std::filesystem::path path;

            explicit TemporaryFile(const std::filesystem::path& target) : path(target) {
                std::random_device random;
                char suffix[32];
                std::snprintf(suffix, sizeof(suffix), ".%08x%08x.tmp", random(), random());
                path += suffix;
            }
            ~TemporaryFile() {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
            }
            TemporaryFile(const TemporaryFile&) = delete;
            TemporaryFile& operator=(const TemporaryFile&) = delete;
        };

        /// What surrounds the packets or rows of a file, and where they are.
        struct StoredFile {
            std::ifstream stream;
            FileHeader    header;
            Layout        layout;
            FileFooter    footer;               // empty if there is no valid one
            bool          has_footer = false;
            uint64_t      size = 0;
            uint64_t      end = 0;              // of the packets or rows

            explicit StoredFile(const std::filesystem::path& file) : stream(file, std::ios::binary) {
                if (!stream) throw std::runtime_error("Cannot open " + file.string());
                header.readFromBinary(stream, layout);
                size = header.headerSize() + bytesLeft(stream);
                has_footer = !isStream(fileCodec()) && footer.read(stream, header.headerSize());
                end = has_footer ? size - footer.encodedSize() : size;
            }
            RowCodecId  rowCodec() const  { return resolveRowCodecId(header.getFlags()); }
            FileCodecId fileCodec() const { return resolveFileCodecId(header.getCompressionLevel(), header.getFlags()); }
        };

        inline void writeHeader1_5(std::ostream& os, const FileHeader& header, const Layout& layout) {
            const FileHeader::ConstSection fixed{
                BCSV_MAGIC, header.getCreationTime(), 1, 5, 0, header.getCompressionLevel(),
                static_cast<uint16_t>(header.getFlags() & FILE_FLAGS_1_5),
                static_cast<uint16_t>(layout.columnCount()), header.getPacketSize()};
            const ByteBuffer schema = encodeSchemaBlock(layout);
            os.write(reinterpret_cast<const char*>(&fixed), sizeof(fixed));
            os.write(reinterpret_cast<const char*>(schema.data()), static_cast<std::streamsize>(schema.size()));
        }

        /// Passes `count` bytes of the stream to `use` in pieces of 1 MiB.
        template<typename Use>
        void forEachPiece(std::istream& is, uint64_t offset, uint64_t count, Use&& use) {
            std::vector<char> buffer(static_cast<size_t>(std::min<uint64_t>(count, 1024 * 1024)));
            is.clear();
            is.seekg(static_cast<std::streamoff>(offset));
            while (count > 0) {
                const size_t size = static_cast<size_t>(std::min<uint64_t>(count, buffer.size()));
                if (!is.read(buffer.data(), static_cast<std::streamsize>(size))) {
                    throw std::runtime_error("Read error while copying a file");
                }
                use(buffer.data(), size);
                count -= size;
            }
        }

        /// Writes `file` with the packets of `source` between a new header and a new footer, and reads it back.
        inline void copyPackets(StoredFile& source, FileHeader header, const ByteBuffer& footerSection,
                                FormatTarget target, const std::filesystem::path& file) {
            std::ofstream os(file, std::ios::binary | std::ios::trunc);
            Checksum::Streaming written, stored;
            uint64_t size = 0;
            const auto put = [&](const char* data, size_t count) {
                if (!os.write(data, static_cast<std::streamsize>(count))) {
                    throw std::runtime_error("Cannot write " + file.string() + " (disk full, or no permission?)");
                }
                written.update(data, count);
                size += count;
            };
            const auto putText = [&](const std::string& text) { put(text.data(), text.size()); };

            std::ostringstream head;
            if (target == FormatTarget::V1_5) writeHeader1_5(head, header, source.layout);
            else                              header.writeToBinary(head, source.layout);
            putText(head.str());
            const uint64_t oldStart = source.header.headerSize();
            const uint64_t shift = size - oldStart;   // may wrap around
            forEachPiece(source.stream, oldStart, source.end - oldStart, put);
            if (!isStream(source.fileCodec())) {
                PacketIndex index = source.footer.packetIndex();
                for (PacketIndexEntry& entry : index) entry.byte_offset += shift;
                std::ostringstream foot;
                FileFooter(std::move(index), source.footer.rowCount(), footerSection).write(foot);
                putText(foot.str());
            }
            os.close();
            if (!os) throw std::runtime_error("Cannot write " + file.string() + " (disk full?)");

            StoredFile copy(file);
            forEachPiece(copy.stream, 0, copy.size, [&](const char* data, size_t count) { stored.update(data, count); });
            if (copy.size != size || stored.finalize() != written.finalize() || !(copy.layout == source.layout) ||
                copy.rowCodec() != source.rowCodec() || copy.fileCodec() != source.fileCodec() ||
                copy.has_footer == isStream(source.fileCodec()) || copy.footer.rowCount() != source.footer.rowCount()) {
                throw std::runtime_error("The copy differs from what was written: " + file.string());
            }
        }

        /// Hash over the values of rows, bit by bit and independent of the row codec of a file.
        class RowHash {
        public:
            explicit RowHash(const Layout& layout) : layout_(layout) { codec_.setup(layout_); }
            void add(const Row& row) {
                buffer_.clear();
                hash_.update(codec_.serialize(row, buffer_));
            }
            uint64_t value() { return hash_.finalize(); }

        private:
            Layout                  layout_;
            RowCodecFlat001<Layout> codec_;
            ByteBuffer              buffer_;
            Checksum::Streaming     hash_;
        };

        /// Calls use(row) for the next `rows` rows. Throws if there are fewer, or more if `all`.
        template<typename Use>
        void forEachRow(const std::filesystem::path& file, uint64_t rows, bool all, Use&& use) {
            if (rows == 0 && !all) return;
            Reader<Layout> reader;
            if (!reader.open(file)) throw std::runtime_error(reader.getErrorMsg());
            for (uint64_t i = 0; i < rows; ++i) {
                if (!reader.readNext()) {
                    throw std::runtime_error(file.string() + " has only " + std::to_string(i) + " of " +
                                             std::to_string(rows) + " rows. " + reader.getErrorMsg());
                }
                use(reader.row());
            }
            if (all && reader.readNext()) {
                throw std::runtime_error(file.string() + " has more than the " + std::to_string(rows) +
                                         " rows that its footer states; repair it with bcsvRepair");
            }
        }

        /// dst = src, where dst may have a FLOAT column for a small float.
        inline void widenRow(const Row& src, Row& dst) {
            for (size_t i = 0; i < src.layout().columnCount(); ++i) {
                if (src.layout().columnType(i) == ColumnType::VOID) continue;
                src.visitConst(i, [&dst](size_t column, const auto& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_arithmetic_v<T> || std::is_same_v<T, std::string>) dst.set(column, value);
                    else                                                                     dst.set(column, static_cast<float>(value));
                });
            }
        }

        /// "a, b, c", or the first 20 and the number of the others.
        inline std::string joined(const std::vector<std::string>& names) {
            constexpr size_t SHOWN = 20;
            std::string text;
            for (size_t i = 0; i < std::min(names.size(), SHOWN); ++i) text += (i == 0 ? "" : ", ") + names[i];
            if (names.size() > SHOWN) text += " and " + std::to_string(names.size() - SHOWN) + " more";
            return text;
        }

    } // namespace detail

    inline ConvertReport convertFile(const std::filesystem::path& in, const std::filesystem::path& out, const ConvertOptions& options) {
        using namespace detail;
        namespace fs = std::filesystem;
        const bool to1_5 = options.target == FormatTarget::V1_5;
        const auto require = [](bool condition, const std::string& otherwise) {
            if (!condition) throw std::invalid_argument(otherwise);
        };
        ConvertReport report;

        require(to1_5 || (!options.drop_metadata && !options.widen_small_floats),
                "drop_metadata (--drop-metadata) and widen_small_floats (--widen-floats) are only for the target 1.5");
        std::error_code ec;
        require(!fs::equivalent(in, out, ec), "The output is the input file: " + out.string());
        require(!fs::exists(out) || (options.overwrite && fs::is_regular_file(out)),
                "The output exists: " + out.string() + (options.overwrite ? "" : "; use overwrite (--overwrite) to replace it"));
        require(fs::is_directory(fs::absolute(out).parent_path()), "The directory of the output does not exist: " + out.string());
        StoredFile source(in);

        // ── Codecs ──
        const RowCodecId  oldRowCodec  = source.rowCodec();
        const FileCodecId oldFileCodec = source.fileCodec();
        RowCodecId  rowCodec  = options.row_codec.empty()  ? oldRowCodec  : rowCodecId(options.row_codec);
        FileCodecId fileCodec = options.file_codec.empty() ? oldFileCodec : fileCodecId(options.file_codec);
        if (to1_5) {
            if (options.row_codec.empty() && rowCodec == RowCodecId::DELTA003) rowCodec = RowCodecId::DELTA002;
            if (options.file_codec.empty() && fileCodec == FileCodecId::PACKET_ZSTD_BATCH_001) fileCodec = FileCodecId::PACKET_LZ4_BATCH_001;
            require(rowCodec != RowCodecId::DELTA003, "bcsv 1.5 does not have the row codec delta_sparse (row_codec, --row-codec)");
            require(fileCodec != FileCodecId::PACKET_ZSTD_BATCH_001, "bcsv 1.5 does not have the file codec packet_zstd_batch (file_codec, --file-codec)");
        }
        const auto isZstd = [](FileCodecId id) { return id == FileCodecId::PACKET_ZSTD_BATCH_001; };
        const int oldLevel = source.header.getCompressionLevel();
        const int level = options.compression_level ? *options.compression_level
                        : !isCompressed(fileCodec) ? 0
                        : isCompressed(oldFileCodec) && isZstd(oldFileCodec) == isZstd(fileCodec) ? oldLevel
                        : static_cast<int>(DEFAULT_COMPRESSION_LEVEL);
        if (options.compression_level) {
            require(isCompressed(fileCodec) ? level >= 1 && level <= 9 : level == 0,
                    "The compression level (compression_level, --compression-level) of the file codec " +
                    std::string(toString(fileCodec)) + (isCompressed(fileCodec) ? " is 1 to 9" : " is 0"));
        }
        constexpr int MIN_KB = MIN_PACKET_SIZE / 1024, MAX_KB = MAX_PACKET_SIZE / 1024;
        const int64_t blockKb = options.block_size_kb.value_or(MIN_KB);
        require(blockKb >= MIN_KB && blockKb <= MAX_KB, "The packet size (block_size_kb, --block-size) is " +
                std::to_string(MIN_KB) + " to " + std::to_string(MAX_KB) + " KB");
        const uint32_t oldPacketSize = source.header.getPacketSize();
        const uint32_t packetSize = options.block_size_kb ? static_cast<uint32_t>(blockKb * 1024) : oldPacketSize;

        // ── Metadata ──
        Metadata   headerMetadata = options.header_metadata.value_or(source.header.metadata());
        Metadata   footerMetadata = options.footer_metadata.value_or(source.footer.metadata());
        ByteBuffer footerSection  = source.footer.metadataSection();
        if (options.header_metadata || options.footer_metadata) {
            requireStorable(headerMetadata, footerMetadata, source.layout.columnCount());
            requireStorable(footerMetadata, headerMetadata, source.layout.columnCount());
        }
        if (options.header_metadata) report.changes.push_back("header metadata: replaced");
        if (options.footer_metadata) {
            report.changes.push_back("footer metadata: replaced");
            footerSection.clear();
            appendMetadataSection(footerMetadata, footerSection);
        }
        if (to1_5 && !(headerMetadata.empty() && footerMetadata.empty())) {
            std::vector<std::string> keys;
            for (const Metadata* metadata : {&headerMetadata, &footerMetadata}) {
                for (const auto& entry : *metadata) keys.push_back(entry.first);
            }
            require(options.drop_metadata, "bcsv 1.5 has no metadata; use drop_metadata (--drop-metadata) to leave out: " + joined(keys));
            for (const std::string& key : keys) report.changes.push_back("metadata left out: " + key);
            headerMetadata = {};
            footerMetadata = {};
            footerSection.clear();
        }
        require(!isStream(fileCodec) || footerMetadata.empty(), "A stream file has no footer for the footer metadata; "
                "set other footer_metadata (--remove-metadata), or another file codec");

        // ── Column types ──
        Layout layout = source.layout;
        std::vector<ColumnType> types = layout.columnTypes();
        std::vector<std::string> smallFloats;
        for (size_t i = 0; to1_5 && i < types.size(); ++i) {
            if (storageType(types[i]) == types[i]) continue;
            smallFloats.push_back(layout.columnName(i) + " (" + std::string(toString(types[i])) + ")");
            types[i] = ColumnType::FLOAT;
        }
        const bool widen = !smallFloats.empty();
        if (widen) {
            require(options.widen_small_floats, "bcsv 1.5 does not have the types of these columns; "
                    "use widen_small_floats (--widen-floats) to store them as float: " + joined(smallFloats));
            for (const std::string& column : smallFloats) report.changes.push_back("column stored as float: " + column);
            layout = Layout(layout.data()->columnNames(), types);
        }

        // ── Which rows there are ──
        const bool recode = rowCodec != oldRowCodec || fileCodec != oldFileCodec || level != oldLevel ||
                            packetSize != oldPacketSize || widen;
        report.packets_copied = !recode;
        const auto salvage = [&](const std::string& problem, const std::string& kept, uint64_t rows, uint64_t end) {
            if (!options.salvage) {
                throw std::runtime_error(in.string() + " " + problem + "; use salvage (--salvage) to convert " + kept);
            }
            report.rows = rows;
            report.changes.push_back("salvaged: " + kept + ", " + std::to_string(rows) + " rows; left out: the " +
                                     std::to_string(source.size - end) + " bytes after them");
            source.end = end;
        };
        if (isStream(oldFileCodec)) {
            report.rows_known = recode;
            if (recode) {
                const StreamScan scan = scanStreamRows(source.stream, source.header, source.header.headerSize(), source.layout.columnCount());
                report.rows = scan.rows;
                if (scan.end != source.size) salvage("is cut or damaged", "the rows before the damage", scan.rows, scan.end);
            }
        } else if (source.has_footer) {
            report.rows = source.footer.rowCount();
        } else {
            PacketScanReport scan;
            if (options.salvage) scan = scanPackets(source.stream, source.header, source.header.headerSize(), /*verifyAll=*/true);
            if (!scan.error.empty()) throw std::runtime_error(scan.error);
            if (options.salvage && scan.index.empty() && scan.end != source.size) {
                throw std::runtime_error(in.string() + " has no complete packet to convert" +
                                         (scan.tail.rows > 0 ? "; bcsvRepair can keep rows of the incomplete one" : ""));
            }
            salvage("has no valid footer: it was not closed, or it is damaged", "the complete packets", scan.rows, scan.end);
            if (scan.tail.rows > 0) {
                report.changes.push_back("left out: " + std::to_string(scan.tail.rows) + " rows of an incomplete packet, which bcsvRepair can keep");
            }
            source.footer.setIndex(source.header.hasFlag(FileFlags::NO_FILE_INDEX) ? PacketIndex() : std::move(scan.index), scan.rows);
        }

        // ── Write ──
        const TemporaryFile result(out);
        if (recode) {
            const TemporaryFile recoded(out);   // for 1.5: a file of 1.6 with the codecs of 1.5, of which the packets are copied
            const fs::path& target = to1_5 ? recoded.path : result.path;
            FileFlags flags = fileCodecFlags(fileCodec);
            if (!isStream(fileCodec)) flags = flags | (source.header.getFlags() & FileFlags::NO_FILE_INDEX);
            RowHash written(layout), stored(layout);
            visitWriter(layout, rowCodec, [&](auto& writer) {
                writer.setCreationTime(source.header.getCreationTime());
                writer.setMetadata(headerMetadata);
                writer.setFooterMetadata(footerMetadata);
                const size_t kb = packetSize == 0 ? DEFAULT_PACKET_SIZE_KB : (size_t{packetSize} + 1023) / 1024;
                if (!writer.open(target, true, static_cast<size_t>(level), kb, flags)) throw std::runtime_error(writer.getErrorMsg());
                forEachRow(in, report.rows, source.has_footer, [&](const Row& row) {
                    if (widen) widenRow(row, writer.row());
                    else       writer.row() = row;
                    writer.writeRow();
                    written.add(writer.row());
                });
                writer.close();
            });
            if (to1_5) {
                StoredFile file(target);
                copyPackets(file, file.header, {}, options.target, result.path);
            }
            forEachRow(result.path, report.rows, true, [&](const Row& row) { stored.add(row); });
            if (stored.value() != written.value()) throw std::runtime_error("The values read back differ from those of " + in.string());
        } else {
            FileHeader header = source.header;
            header.setMetadata(std::move(headerMetadata));
            if (rowCodec == RowCodecId::DELTA002) header.clearFlag(FileFlags::ZERO_ORDER_HOLD);   // 1.5 allows both
            copyPackets(source, std::move(header), footerSection, options.target, result.path);
        }

        // ── Report ──
        {
            const StoredFile file(result.path);
            const auto compare = [&](const char* what, const auto& from, const auto& to) {
                std::ostringstream text;
                text << what << ": " << from << " -> " << to;
                if (from != to) report.changes.push_back(text.str());
            };
            compare("file version", source.header.versionString(), file.header.versionString());
            compare("row codec", toString(oldRowCodec), toString(file.rowCodec()));
            compare("file codec", toString(oldFileCodec), toString(file.fileCodec()));
            compare("compression level", oldLevel, int{file.header.getCompressionLevel()});
            compare("packet size", oldPacketSize, file.header.getPacketSize());
        }
        fs::rename(result.path, out);
        return report;
    }

} // namespace bcsv
