/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file packet_fuzz.cpp
 * @brief Fuzzes the packets of packet_zstd_batch and packet_lz4_batch: no crash, bounded memory, and
 *        reading in order agrees with scanPackets() about what is complete.
 *
 * Input: one byte of options, then packets, each with a kind, a length of two bytes and as many bytes. They
 * are the rows of the packet, which the target compresses, or the compressed block itself. The checksum is made right.
 */

#include "repair_section.hpp"

#include <bcsv/bcsv.h>

#include <cstdlib>
#include <sstream>

using namespace bcsv;
using namespace bcsv::detail;

namespace {

void require(bool ok) {
    if (!ok) std::abort();
}

template<typename T>
void append(std::string& file, const T& value) {
    file.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

const Layout& layout() {
    static const Layout columns({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"state", ColumnType::STRING}});
    return columns;
}

/// The number of rows in `rows`, or 0 if they are damaged.
uint64_t countRows(std::span<const std::byte> rows) {
    uint64_t count = 0;
    for (size_t at = 0; at < rows.size(); ++count) {
        uint64_t length = 0;
        try {
            at += vleDecode<uint64_t, true>(length, rows.data() + at, rows.size() - at);
        } catch (const std::exception&) {
            return 0;
        }
        if (length == PCKT_TERMINATOR) return count;
        if (length > rows.size() - at) return 0;
        at += length;
    }
    return 0;
}

/// Appends a packet and returns the number of its rows.
uint64_t appendPacket(std::string& file, uint64_t firstRow, uint8_t kind, std::span<const std::byte> input, BlockAlgorithm algorithm) {
    ByteBuffer rows, block;
    bool intact = true;
    uint32_t declared;
    if (kind % 4 != 0) {
        rows.assign(input.begin(), input.end());
        if (kind % 4 != 1) {   // the end marker, which is hard to find by chance
            std::byte marker[8];
            const size_t size = vleEncode<uint64_t, true>(PCKT_TERMINATOR, marker, sizeof(marker));
            rows.insert(rows.end(), marker, marker + size);
        }
        if (rows.empty()) rows.push_back(std::byte{0});
        BlockCodec codec;
        codec.init(algorithm, 1 + kind / 4 % 9);
        codec.compress(rows, block);
        declared = static_cast<uint32_t>(rows.size());
    } else {
        block.assign(input.begin(), input.end());
        // The size that the frame states, unless the input asks for a wrong one.
        unsigned long long size = kind & 4 ? 0 : ZSTD_getFrameContentSize(block.data(), block.size());
        if (algorithm != BlockAlgorithm::ZSTD || size > 16 * 1024 * 1024) size = kind * 64u;
        declared = static_cast<uint32_t>(size);
        rows.resize(declared);
        try {
            BlockCodec::decompress(algorithm, block, rows);
        } catch (const std::runtime_error&) {
            intact = false;
        }
    }
    append(file, PacketHeader(firstRow));
    append(file, declared);
    append(file, static_cast<uint32_t>(block.size()));
    file.append(reinterpret_cast<const char*>(block.data()), block.size());
    append(file, uint64_t{Checksum::compute(rows.data(), rows.size())});
    return intact ? countRows(rows) : 0;
}

struct Outcome {
    uint64_t rows = 0;
    bool     damaged = false;
};

/// Reads all rows in order, and decodes them if there is a codec for them.
Outcome readRows(std::istream& is, const FileHeader& header, RowCodecDispatch<Layout>* rowCodec) {
    Outcome outcome;
    FileCodecDispatch codec;
    codec.select(header.getCompressionLevel(), header.getFlags());
    Row row(layout());
    try {
        is.clear();
        is.seekg(static_cast<std::streamoff>(header.headerSize()));
        codec.setupRead(is, header);
        while (codec.readGood(is)) {
            const auto bytes = codec.readRow(is);
            if (bytes.data() == EOF_SENTINEL.data()) break;
            if (rowCodec) {
                if (codec.packetBoundaryCrossed()) rowCodec->reset();
                if (bytes.data() != ZOH_REPEAT_SENTINEL.data()) rowCodec->deserialize(bytes, row);
            }
            ++outcome.rows;
        }
    } catch (const std::runtime_error&) {
        outcome.damaged = true;
    }
    return outcome;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const uint8_t options = data[0];
    const auto input = std::as_bytes(std::span(data, size));
    const BlockAlgorithm algorithm = options & 1 ? BlockAlgorithm::LZ4 : BlockAlgorithm::ZSTD;
    constexpr FileFlags ROW_FLAGS[] = {FileFlags::DELTA_SPARSE, FileFlags::NONE, FileFlags::ZERO_ORDER_HOLD, FileFlags::DELTA_ENCODING};

    FileHeader header(layout().columnCount(), 1);
    header.setPacketSize(MIN_PACKET_SIZE);
    header.setFlags(FileFlags::BATCH_COMPRESS | ROW_FLAGS[options >> 1 & 3] |
                    (algorithm == BlockAlgorithm::ZSTD ? FileFlags::ZSTD_COMPRESS : FileFlags::NONE));
    std::ostringstream start(std::ios::binary);
    header.writeToBinary(start, layout());
    std::string file = start.str();

    uint64_t rows = 0;
    for (size_t at = 1; at + 3 <= size;) {
        const size_t length = std::min<size_t>(data[at + 1] + data[at + 2] * size_t{256}, size - at - 3);
        rows += appendPacket(file, rows, data[at], input.subspan(at + 3, length), algorithm);
        at += 3 + length;
    }
    if (options & 8)  file.resize(std::max(start.str().size(), file.size() - (options >> 4)));
    if (options & 16) file.append(options >> 5, '\0');

    std::istringstream is(file, std::ios::binary);
    FileHeader stored;
    Layout storedLayout;
    stored.readFromBinary(is, storedLayout);
    require(storedLayout == layout());

    const PacketScanReport scan = scanPackets(is, stored, stored.headerSize(), /*verifyAll=*/true);
    require(scan.error.empty() && scan.end <= file.size());
    const Outcome framed = readRows(is, stored, nullptr);
    // A packet is handed out as a whole; the reader delivers the rows of the complete ones.
    if (!framed.damaged) require(framed.rows == scan.rows);
    if (scan.end == file.size()) require(!framed.damaged);

    RowCodecDispatch<Layout> rowCodec;
    rowCodec.selectCodec(stored.getFlags(), storedLayout);
    const Outcome decoded = readRows(is, stored, &rowCodec);
    require(decoded.rows <= framed.rows && (decoded.damaged || decoded.rows == framed.rows));
    return 0;
}
