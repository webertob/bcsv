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
 * @file corruption.hpp
 * @brief Damages a copy of any file, for malformed-input tests.
 *
 * All functions work on bytes in memory and know nothing about the format: the
 * test says where a length field is. Offsets outside the data throw, so that a
 * test cannot pass because it damaged nothing.
 *
 *     const Bytes good = readFile(path);
 *     for (uint64_t value : hostileValues(2, good.size(), loadLE(good, 18, 2))) {
 *         writeFile(bad, storeLE(good, 18, 2, value));
 *         ...
 *     }
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace bcsv_test::corrupt {

using Bytes = std::vector<uint8_t>;

inline Bytes readFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + file.string());
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

inline void writeFile(const std::filesystem::path& file, const Bytes& data) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!out.flush()) throw std::runtime_error("cannot write " + file.string());
}

inline void requireRange(const Bytes& data, size_t offset, size_t width) {
    if (width > data.size() || offset > data.size() - width) {
        throw std::out_of_range("corrupt: " + std::to_string(width) + " byte(s) at offset " +
                                std::to_string(offset) + " of " + std::to_string(data.size()));
    }
}

inline Bytes flipBit(Bytes data, size_t offset, unsigned bit) {
    requireRange(data, offset, 1);
    if (bit > 7) throw std::out_of_range("corrupt: bit " + std::to_string(bit));
    data[offset] ^= static_cast<uint8_t>(1u << bit);
    return data;
}

/// The first `length` bytes.
inline Bytes truncate(Bytes data, size_t length) {
    requireRange(data, 0, length);
    data.resize(length);
    return data;
}

/// Little-endian unsigned field of `width` (1..8) bytes.
inline uint64_t loadLE(const Bytes& data, size_t offset, size_t width) {
    requireRange(data, offset, width);
    uint64_t value = 0;
    for (size_t i = 0; i < width && i < 8; ++i) value |= uint64_t{data[offset + i]} << (8 * i);
    return value;
}

inline Bytes storeLE(Bytes data, size_t offset, size_t width, uint64_t value) {
    requireRange(data, offset, width);
    for (size_t i = 0; i < width && i < 8; ++i) data[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    return data;
}

/// Values a reader must survive in a length or count field of `width` bytes:
/// zero, off by one, more than the file holds, and the edges of the type.
/// `original` (the value in the good file) is left out.
inline std::vector<uint64_t> hostileValues(size_t width, uint64_t file_size, uint64_t original) {
    const uint64_t max = width >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * width)) - 1;
    std::vector<uint64_t> values{0, 1, original - 1, original + 1, file_size, file_size + 1,
                                 max / 2, max / 2 + 1, max - 1, max};
    std::erase_if(values, [&](uint64_t v) { return v > max || v == original; });
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

}  // namespace bcsv_test::corrupt
