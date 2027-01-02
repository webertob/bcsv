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
#ifdef BCSV_HAS_BATCH_CODEC
#include <future>
#endif

#include "checksum.hpp"
#include "codec_file/packet_scan.h"
#include "codec_names.h"
#include "file_convert.h"
#include "file_footer.h"
#include "file_header.hpp"
#include "reader.hpp"
#include "vle.hpp"
#include "writer.hpp"

namespace bcsv {

    namespace detail {

        /// An empty file next to `target`, with the permissions of `target` if that exists; removed at the end
        /// unless it was renamed.
        struct TemporaryFile {
            std::filesystem::path path;

            /// Told of each file before it is made, and with false when it is gone: for programs that remove them when a
            /// signal ends them, as then no destructor runs.
            static inline void (*watch)(const std::filesystem::path& path, bool exists) = nullptr;

            explicit TemporaryFile(const std::filesystem::path& target) : path(target) {
                std::random_device random;
                char suffix[32];
                std::snprintf(suffix, sizeof(suffix), ".%08x%08x.tmp", random(), random());
                path += suffix;
                if (watch) watch(path, true);
                if (!std::ofstream(path)) {
                    if (watch) watch(path, false);
                    throw std::runtime_error("Cannot create a file next to " + target.string());
                }
                std::error_code ignored;
                const auto old = std::filesystem::status(target, ignored);
                if (std::filesystem::exists(old)) {
                    std::filesystem::permissions(path, old.permissions() | std::filesystem::perms::owner_write, ignored);
                }
            }
            ~TemporaryFile() {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
                if (watch) watch(path, false);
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
            uint64_t      zeros = 0;            // where the zero bytes at the end of the file start
            uint64_t      open_packet = 0;      // where the rows of the last packet start, if it was not finished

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

        /// The end marker and checksum that close a packet whose rows are the bytes [rows, end), as its writer
        /// appends them. Throws if the rows cannot be read.
        inline std::string packetEnd(std::istream& is, uint64_t rows, uint64_t end) {
            Checksum::Streaming hash;
            forEachPiece(is, rows, end - rows, [&](const char* data, size_t count) { hash.update(data, count); });
            char marker[sizeof(uint64_t)];
            const size_t markerSize = vleEncode<uint64_t, true>(PCKT_TERMINATOR, marker, sizeof(marker));
            hash.update(marker, markerSize);
            const uint64_t checksum = hash.finalize();
            std::string bytes(marker, markerSize);
            bytes.append(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
            return bytes;
        }

        /**
         * Checks all packets or rows with their checksums, and sets footer and end to the complete data.
         *
         * codec_file/file_end.h tells an interrupted recording from a damaged one.
         *
         * @return false if the data is damaged; the rows before the damage are found then
         */
        inline bool findData(StoredFile& file) {
            const uint64_t start = file.header.headerSize(), dataEnd = file.end;
            const uint64_t zeros = file.zeros = contentEnd(file.stream, start);
            if (isStream(file.fileCodec())) {
                StreamScan scan = scanStreamRows(file.stream, file.header, start, dataColumnCount(file.layout));
                if (scan.damaged && scan.repeats_at_end > 0) {   // this repeat can be a row whose length is damaged
                    --scan.rows;
                    --scan.end;
                }
                file.footer.setIndex({}, scan.rows);
                file.end = scan.end;
                return !scan.damaged;
            }

            PacketScanReport scan = scanPackets(file.stream, file.header, start, /*verifyAll=*/true);
            if (!scan.error.empty()) throw std::runtime_error(scan.error);
            file.end = scan.end;
            const uint64_t rowsInFooter = file.footer.rowCount();
            bool interrupted = false;
            if (!file.has_footer && scan.has_tail) {
                const RowWalk walk = walkCutPacket(file.stream, file.header, file.layout, scan, zeros);
                interrupted = walk.intact;
                if (interrupted && walk.rows > 0) {
                    scan.index.emplace_back(scan.tail_offset, scan.rows);
                    scan.rows += walk.rows;
                    file.end = walk.end;
                    file.open_packet = scan.tail_offset + sizeof(PacketHeader);
                }
            } else if (!file.has_footer) {
                interrupted = packetsEndAt(file.stream, scan.end, start);
            }
            file.footer.setIndex(file.header.hasFlag(FileFlags::NO_FILE_INDEX) ? PacketIndex() : std::move(scan.index), scan.rows);
            return file.has_footer ? file.end == dataEnd && scan.rows == rowsInFooter : interrupted;
        }

        inline void writeHeader1_5(std::ostream& os, const FileHeader& header, const Layout& layout) {
            const FileHeader::ConstSection fixed{
                BCSV_MAGIC, header.getCreationTime(), 1, 5, 0, header.getCompressionLevel(),
                static_cast<uint16_t>(header.getFlags() & FILE_FLAGS_1_5),
                static_cast<uint16_t>(layout.columnCount()), header.getPacketSize()};
            const ByteBuffer schema = encodeSchemaBlock(layout);
            os.write(reinterpret_cast<const char*>(&fixed), sizeof(fixed));
            os.write(reinterpret_cast<const char*>(schema.data()), static_cast<std::streamsize>(schema.size()));
        }

        /// Writes `file` with the packets of `source` between a new header and a new footer, and reads it back.
        inline void copyPackets(StoredFile& source, FileHeader header, const ByteBuffer& footerSection,
                                FormatTarget target, const std::filesystem::path& file) {
            // `file` is empty. ext4 writes a file to the disk in close() if it was opened to be truncated.
            std::ofstream os(file, std::ios::binary | std::ios::app);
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
            if (source.open_packet != 0) {   // finish it
                putText(packetEnd(source.stream, source.open_packet, source.end));
            }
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
                (!isStream(source.fileCodec()) && (!copy.has_footer || copy.footer.rowCount() != source.footer.rowCount()))) {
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

        /// Calls use(row) for the first `rows` rows.
        template<typename Use>
        void forEachRow(const std::filesystem::path& file, uint64_t rows, Use&& use) {
            if (rows == 0) return;
            Reader<Layout> reader;
            if (!reader.open(file)) throw std::runtime_error(reader.getErrorMsg());
            for (uint64_t i = 0; i < rows; ++i) {
                if (!reader.readNext()) {
                    throw std::runtime_error(file.string() + " has only " + std::to_string(i) + " of " +
                                             std::to_string(rows) + " rows. " + reader.getErrorMsg());
                }
                use(reader.row());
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

        require(to1_5 || !options.widen_small_floats, "widen_small_floats (--widen-floats) is only for the target 1.5");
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

        // ── Metadata ── that of the input, unless dropped, with the given entries merged into it
        const Metadata oldHeader = source.header.metadata(), oldFooter = source.footer.metadata();
        Metadata headerMetadata = options.drop_metadata ? Metadata() : oldHeader;
        Metadata footerMetadata = options.drop_metadata ? Metadata() : oldFooter;
        if (options.header_metadata) headerMetadata.merge(*options.header_metadata);
        if (options.footer_metadata) footerMetadata.merge(*options.footer_metadata);
        if (options.header_metadata || options.footer_metadata) {
            headerMetadata.requireStorable(footerMetadata, source.layout.columnCount());
            footerMetadata.requireStorable(headerMetadata, source.layout.columnCount());
        }
        if (to1_5 && !(headerMetadata.empty() && footerMetadata.empty())) {
            std::vector<std::string> keys;
            for (const Metadata* metadata : {&headerMetadata, &footerMetadata}) {
                for (const auto& entry : *metadata) keys.push_back(entry.first);
            }
            require(false, "bcsv 1.5 has no metadata; use drop_metadata (--drop-metadata), and give none, to leave out: " + joined(keys));
        }
        for (const Metadata* metadata : {&oldHeader, &oldFooter}) {
            for (const auto& entry : *metadata) {
                if (!headerMetadata.find(entry.first) && !footerMetadata.find(entry.first)) {
                    report.changes.push_back("metadata left out: " + entry.first);
                }
            }
        }
        if (options.header_metadata && !std::ranges::equal(headerMetadata, oldHeader)) {
            report.changes.push_back("header metadata: changed");
        }
        ByteBuffer footerSection = source.footer.metadataSection();
        if (!std::ranges::equal(footerMetadata, oldFooter)) {
            if (options.footer_metadata) report.changes.push_back("footer metadata: changed");
            footerSection.clear();
            appendMetadataSection(footerMetadata, footerSection);
        }
        require(!isStream(fileCodec) || footerMetadata.empty(), "A stream file has no footer for the footer metadata; "
                "leave it out (--remove-metadata, or drop_metadata), or take another file codec");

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
        const TemporaryFile result(out);
        const uint64_t created = options.creation_time.value_or(source.header.getCreationTime());
        const auto copyFrom = [&](StoredFile& file) {
            FileHeader header = file.header;
            header.setCreationTime(created);
            header.setMetadata(headerMetadata);
            if (rowCodec == RowCodecId::DELTA002) header.clearFlag(FileFlags::ZERO_ORDER_HOLD);   // 1.5 allows both
            copyPackets(file, std::move(header), footerSection, options.target, result.path);
        };
        const uint64_t dataEnd = source.end;
        bool damaged = false, copied = false;
#ifdef BCSV_HAS_BATCH_CODEC   // the build has threads
        if (!recode && source.has_footer) {
            // To check a file takes longer than to copy it. One with a footer should be complete: copy it meanwhile
            // as the footer describes it, and discard that copy if the check finds something else.
            StoredFile described(in);
            std::future<bool> intact = std::async([&source] { return findData(source); });   // in get() if no thread can start
            copyFrom(described);
            damaged = !intact.get();
            copied = !damaged && std::ranges::equal(source.footer.packetIndex(), described.footer.packetIndex(),
                [](const PacketIndexEntry& a, const PacketIndexEntry& b) { return a.byte_offset == b.byte_offset && a.first_row == b.first_row; });
            if (!copied) fs::resize_file(result.path, 0);
        } else
#endif
        damaged = !findData(source);
        report.rows = source.footer.rowCount();
        const std::string rows = std::to_string(report.rows);
        if (damaged && !options.salvage) {
            throw std::runtime_error(in.string() + " is damaged after row " + rows + "; use salvage (--salvage) to convert the rows before");
        }
        if (!isStream(oldFileCodec) && !source.has_footer) {
            report.changes.push_back("the input has no valid footer: data at its end and footer metadata may be missing");
        }
        if (oldRowCodec == RowCodecId::ZOH001 && source.end >= source.zeros + ZERO_TAIL_WARNING_ROWS) {
            report.changes.push_back("check: the last " + std::to_string(source.end - source.zeros) +
                                     " rows only repeat the row before; they are zero bytes, which a crash can leave too");
        }
        if (damaged || source.end != dataEnd) {
            report.changes.push_back("left out: the last " + std::to_string(dataEnd - source.end) + " bytes, after row " + rows +
                                     (damaged ? ", from the first damage on" : ", which are incomplete"));
        }

        // ── Write ──
        if (recode) {
            const TemporaryFile recoded(out);   // for 1.5: a file of 1.6 with the codecs of 1.5, of which the packets are copied
            const fs::path& target = to1_5 ? recoded.path : result.path;
            FileFlags flags = fileCodecFlags(fileCodec);
            if (!isStream(fileCodec)) flags = flags | (source.header.getFlags() & FileFlags::NO_FILE_INDEX);
            RowHash written(layout), stored(layout);
            visitWriter(layout, rowCodec, [&](auto& writer) {
                writer.setCreationTime(created);
                writer.setMetadata(headerMetadata);
                writer.setFooterMetadata(footerMetadata);
                const size_t kb = packetSize == 0 ? DEFAULT_PACKET_SIZE_KB : (size_t{packetSize} + 1023) / 1024;
                if (!writer.open(target, true, static_cast<size_t>(level), kb, flags)) throw std::runtime_error(writer.getErrorMsg());
                forEachRow(in, report.rows, [&](const Row& row) {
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
            forEachRow(result.path, report.rows, [&](const Row& row) { stored.add(row); });
            if (stored.value() != written.value()) throw std::runtime_error("The values read back differ from those of " + in.string());
        } else if (!copied) {
            copyFrom(source);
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
            compare("creation time", source.header.getCreationTime(), file.header.getCreationTime());
            compare("row codec", toString(oldRowCodec), toString(file.rowCodec()));
            compare("file codec", toString(oldFileCodec), toString(file.fileCodec()));
            compare("compression level", oldLevel, int{file.header.getCompressionLevel()});
            compare("packet size", oldPacketSize, file.header.getPacketSize());
        }
        fs::rename(result.path, out);
        return report;
    }

} // namespace bcsv
