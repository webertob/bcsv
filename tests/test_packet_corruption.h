#ifndef BCSV_TESTS_TEST_PACKET_CORRUPTION_H
#define BCSV_TESTS_TEST_PACKET_CORRUPTION_H

/*
 * Shared helper for packet-checksum corruption tests.
 *
 * A packet ends with its 8-byte payload checksum, immediately before the next
 * packet's header (or the footer for the last packet). Flipping the last byte
 * of that checksum damages only the checksum, so the packet header and all row
 * data stay intact and the failure is deterministic in every packet file codec
 * (PACKET_001, PACKET_LZ4_001, PACKET_LZ4_BATCH_001, PACKET_ZSTD_BATCH_001).
 *
 * The header only uses the public FileFooter API that exists on 1.5.28 and
 * 1.6.0, so the 1.5.28 port can use it unchanged.
 */

#include <bcsv/file_footer.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace bcsv_test {

/// Absolute file offset of the last byte of the 8-byte payload checksum that
/// ends packet `packetIndex`: `next.byte_offset - 1`, or `footerStart - 1` for
/// the last packet. Throws std::out_of_range if the offsets do not fit.
inline uint64_t packetChecksumLastByteOffset(const bcsv::FileFooter& footer,
                                             size_t packetIndex,
                                             uint64_t fileSize) {
    const auto& index = footer.packetIndex();
    if (packetIndex >= index.size()) {
        throw std::out_of_range("packetChecksumLastByteOffset: packet " +
                                std::to_string(packetIndex) + " of " +
                                std::to_string(index.size()));
    }
    uint64_t nextOffset = 0;
    if (packetIndex + 1 < index.size()) {
        nextOffset = index[packetIndex + 1].byte_offset;
    } else {
        const uint64_t footerSize = footer.encodedSize();
        if (footerSize > fileSize) {
            throw std::out_of_range("packetChecksumLastByteOffset: footer larger than the file");
        }
        nextOffset = fileSize - footerSize;
    }
    if (nextOffset <= index[packetIndex].byte_offset) {
        throw std::out_of_range("packetChecksumLastByteOffset: packet is empty");
    }
    return nextOffset - 1;
}

/// Flip the last byte (`^ 0xFF`) of the 8-byte payload checksum of packet
/// `packetIndex`. Returns the file offset changed.
inline uint64_t corruptPacketChecksumLastByte(const std::string& path,
                                              const bcsv::FileFooter& footer,
                                              size_t packetIndex) {
    const uint64_t fileSize = std::filesystem::file_size(path);
    const uint64_t offset = packetChecksumLastByteOffset(footer, packetIndex, fileSize);
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!file) {
        throw std::runtime_error("corruptPacketChecksumLastByte: cannot open " + path);
    }
    char byte = 0;
    file.seekg(static_cast<std::streamoff>(offset));
    if (!file.read(&byte, 1)) {
        throw std::runtime_error("corruptPacketChecksumLastByte: cannot read " + path);
    }
    byte = static_cast<char>(static_cast<unsigned char>(byte) ^ 0xFFu);
    file.seekp(static_cast<std::streamoff>(offset));
    file.write(&byte, 1);
    file.flush();
    if (!file) {
        throw std::runtime_error("corruptPacketChecksumLastByte: cannot write " + path);
    }
    return offset;
}

} // namespace bcsv_test

#endif // BCSV_TESTS_TEST_PACKET_CORRUPTION_H
