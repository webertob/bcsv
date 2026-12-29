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
 * @file golden_spec.hpp
 * @brief What the golden corpus contains: cases, schemas and the value formula.
 *
 * Shared by generate_golden.cpp, which is compiled against RELEASED 1.5 sources
 * (tags v1.5.0 ...), generate_golden_legacy.cpp, compiled against releases back
 * to 1.0.0, and the golden tests, compiled against the current library. It may
 * therefore use only API that exists in every version the corpus is generated
 * from.
 *
 * The committed files in data/ are frozen. Any change here that alters the
 * bytes a writer would produce (cases, schemas, value formula) requires
 * regenerating the corpus with generate_golden.sh.
 */

#include <bcsv/bcsv.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace golden {

/// Release tags the corpus was generated from; one directory data/<version>/ each.
inline const std::vector<std::string>& versions() {
    static const std::vector<std::string> v{"1.5.0", "1.5.15", "1.5.17", "1.5.26"};
    return v;
}

/// Header flag bits as stored on the wire. Spelled out because older releases
/// do not have every FileFlags enumerator.
inline constexpr bcsv::FileFlags wireFlag(uint16_t bits) { return static_cast<bcsv::FileFlags>(bits); }
inline constexpr uint16_t ZOH_BIT = 0x01, NO_INDEX_BIT = 0x02, STREAM_BIT = 0x04, BATCH_BIT = 0x08,
                          DELTA_BIT = 0x10;

enum class RowCodec  { Flat, ZoH, Delta };
enum class FileCodec { Stream, StreamLz4, Packet, PacketLz4, Batch };
enum class Schema    { All, Bool1, String1, Double1, Bools70, OddNames, Wide, LongStrings, Uint8First };

struct Case {
    std::string name;
    Schema      schema;
    RowCodec    row_codec;
    FileCodec   file_codec;
    int         level        = 1;      ///< compression level (ignored: 0 for Stream / Packet)
    bool        no_index     = false;  ///< FileFlags::NO_FILE_INDEX
    uint32_t    rows         = 48;
    uint32_t    flush_every  = 20;     ///< flush() after every n-th row; 0 = never
    bool        empty_packets = false; ///< extra flush() before the first row and a double flush()
    uint32_t    block_kb     = 64;     ///< packet size
    bool        crash        = false;  ///< the writer never reaches close()
    uint32_t    durable      = 0;      ///< crash only: rows written before the last flush()
    bool        multi_packet = false;  ///< packet codecs: the file must hold more than one packet

    bool isStream() const { return file_codec == FileCodec::Stream || file_codec == FileCodec::StreamLz4; }

    int compressionLevel() const {
        return (file_codec == FileCodec::Stream || file_codec == FileCodec::Packet) ? 0 : level;
    }

    bcsv::FileFlags fileCodecFlags() const {
        uint16_t bits = 0;
        if (isStream())                     bits |= STREAM_BIT;
        if (file_codec == FileCodec::Batch) bits |= BATCH_BIT;
        if (no_index)                       bits |= NO_INDEX_BIT;
        return wireFlag(bits);
    }

    /// All header flags a file of this case must carry.
    bcsv::FileFlags headerFlags() const {
        uint16_t bits = static_cast<uint16_t>(fileCodecFlags());
        if (row_codec == RowCodec::ZoH)   bits |= ZOH_BIT;
        if (row_codec == RowCodec::Delta) bits |= DELTA_BIT;
        return wireFlag(bits);
    }
};

inline const char* toString(RowCodec c) {
    switch (c) {
        case RowCodec::Flat: return "flat";
        case RowCodec::ZoH:  return "zoh";
        default:             return "delta";
    }
}

inline const char* toString(FileCodec c) {
    switch (c) {
        case FileCodec::Stream:    return "stream";
        case FileCodec::StreamLz4: return "streamlz4";
        case FileCodec::Packet:    return "packet";
        case FileCodec::PacketLz4: return "packetlz4";
        default:                   return "batch";
    }
}

inline std::vector<Case> makeCases() {
    std::vector<Case> out;
    const RowCodec  row_codecs[]  = {RowCodec::Flat, RowCodec::ZoH, RowCodec::Delta};
    const FileCodec file_codecs[] = {FileCodec::Stream, FileCodec::StreamLz4, FileCodec::Packet,
                                     FileCodec::PacketLz4, FileCodec::Batch};

    auto make = [](const std::string& prefix, Schema s, RowCodec r, FileCodec f) {
        Case c;
        c.name = prefix + "_" + toString(r) + "_" + toString(f);
        c.schema = s;
        c.row_codec = r;
        c.file_codec = f;
        return c;
    };

    // Every row codec x every file codec, all column types, several packets.
    for (RowCodec r : row_codecs) {
        for (FileCodec f : file_codecs) {
            Case c = make("core", Schema::All, r, f);
            c.multi_packet = !c.isStream();
            out.push_back(c);
        }
    }

    // Highest compression level (LZ4HC on the batch codec).
    for (FileCodec f : {FileCodec::StreamLz4, FileCodec::PacketLz4, FileCodec::Batch}) {
        Case c = make("level9", Schema::All, RowCodec::Delta, f);
        c.level = 9;
        c.block_kb = 8192;
        out.push_back(c);
    }

    // NO_FILE_INDEX (minimal footer).
    for (FileCodec f : {FileCodec::Packet, FileCodec::PacketLz4, FileCodec::Batch, FileCodec::StreamLz4}) {
        Case c = make("noindex", Schema::All, RowCodec::Delta, f);
        c.no_index = true;
        c.multi_packet = !c.isStream();
        out.push_back(c);
    }
    {
        Case c = make("noindex", Schema::All, RowCodec::ZoH, FileCodec::Batch);
        c.no_index = true;
        c.multi_packet = true;
        out.push_back(c);
    }

    // Empty packets (flush() with no row since the previous one).
    for (FileCodec f : {FileCodec::Packet, FileCodec::PacketLz4, FileCodec::Batch}) {
        Case c = make("emptypkt", Schema::All, RowCodec::Delta, f);
        c.empty_packets = true;
        c.multi_packet = true;
        out.push_back(c);
    }

    // Closed files without any row.
    for (FileCodec f : {FileCodec::StreamLz4, FileCodec::Packet, FileCodec::PacketLz4, FileCodec::Batch}) {
        Case c = make("norows", Schema::All, RowCodec::Delta, f);
        c.rows = 0;
        out.push_back(c);
    }

    // Narrow layouts: one column.
    const std::pair<const char*, Schema> narrow[] = {
        {"bool1", Schema::Bool1}, {"string1", Schema::String1}, {"double1", Schema::Double1}};
    for (const auto& [prefix, schema] : narrow) {
        out.push_back(make(prefix, schema, RowCodec::Flat, FileCodec::Stream));
        out.push_back(make(prefix, schema, RowCodec::ZoH, FileCodec::PacketLz4));
        out.push_back(make(prefix, schema, RowCodec::Delta, FileCodec::Batch));
    }

    // Multi-word bool bitsets.
    out.push_back(make("bools70", Schema::Bools70, RowCodec::Flat, FileCodec::Packet));
    out.push_back(make("bools70", Schema::Bools70, RowCodec::ZoH, FileCodec::Batch));
    out.push_back(make("bools70", Schema::Bools70, RowCodec::Delta, FileCodec::Batch));

    // Duplicate, odd and UTF-8 column names.
    for (auto [r, f] : {std::pair{RowCodec::Flat, FileCodec::Stream},
                        std::pair{RowCodec::Delta, FileCodec::Batch}}) {
        Case c = make("names", Schema::OddNames, r, f);
        c.rows = 20;
        c.flush_every = 0;
        out.push_back(c);
    }

    // Wide layout (300 columns).
    for (auto [r, f] : {std::pair{RowCodec::Flat, FileCodec::StreamLz4},
                        std::pair{RowCodec::ZoH, FileCodec::PacketLz4},
                        std::pair{RowCodec::Delta, FileCodec::Batch}}) {
        Case c = make("wide", Schema::Wide, r, f);
        c.rows = 8;
        c.flush_every = 4;
        out.push_back(c);
    }

    // Long strings (up to 65535 bytes); packets fill up without flush().
    for (auto [r, f] : {std::pair{RowCodec::Flat, FileCodec::StreamLz4},
                        std::pair{RowCodec::ZoH, FileCodec::PacketLz4},
                        std::pair{RowCodec::Delta, FileCodec::Batch}}) {
        Case c = make("longstr", Schema::LongStrings, r, f);
        c.rows = 20;
        c.flush_every = 0;
        // the streaming packet-LZ4 codec measures its packets after compression
        c.multi_packet = f == FileCodec::Batch;
        out.push_back(c);
    }

    // The writer never reaches close(): flush() at 16 and 32, then more rows.
    // The flat cases are large enough for part of the unflushed tail to have
    // reached the disk (a record cut in the middle).
    for (auto [r, f] : {std::pair{RowCodec::Flat,  FileCodec::Stream},
                        std::pair{RowCodec::Delta, FileCodec::Stream},
                        std::pair{RowCodec::Delta, FileCodec::StreamLz4},
                        std::pair{RowCodec::Flat,  FileCodec::Packet},
                        std::pair{RowCodec::Delta, FileCodec::Packet},
                        std::pair{RowCodec::Delta, FileCodec::PacketLz4},
                        std::pair{RowCodec::ZoH,   FileCodec::Batch},
                        std::pair{RowCodec::Delta, FileCodec::Batch}}) {
        Case c = make("crash", Schema::All, r, f);
        c.crash = true;
        c.rows = 80;
        c.flush_every = 16;
        c.durable = 32;
        out.push_back(c);
    }
    {
        Case c = make("crash_noindex", Schema::All, RowCodec::Delta, FileCodec::Batch);
        c.crash = true;
        c.no_index = true;
        c.rows = 80;
        c.flush_every = 16;
        c.durable = 32;
        out.push_back(c);
    }
    return out;
}

inline const std::vector<Case>& cases() {
    static const std::vector<Case> c = makeCases();
    return c;
}

// ── Schemas ─────────────────────────────────────────────────────────────────

struct Column {
    std::string      name;      ///< passed to Layout::addColumn
    std::string      expected;  ///< name the layout (and so the file) must end up with
    bcsv::ColumnType type;
};

inline std::vector<Column> columns(Schema schema) {
    using T = bcsv::ColumnType;
    const T types[] = {T::BOOL, T::UINT8, T::UINT16, T::UINT32, T::UINT64, T::INT8,
                       T::INT16, T::INT32, T::INT64, T::FLOAT, T::DOUBLE, T::STRING};
    constexpr size_t TYPE_COUNT = sizeof(types) / sizeof(types[0]);
    std::vector<Column> out;
    auto add = [&out](const std::string& name, T type) { out.push_back({name, name, type}); };

    switch (schema) {
        case Schema::All:
            // two columns per type, so that each type meets two value patterns
            for (size_t i = 0; i < 2 * TYPE_COUNT; ++i) {
                add("c" + std::to_string(i), types[i % TYPE_COUNT]);
            }
            break;
        case Schema::Bool1:   add("flag", T::BOOL);     break;
        case Schema::String1: add("text", T::STRING);   break;
        case Schema::Double1: add("value", T::DOUBLE);  break;
        case Schema::Bools70:
            for (size_t i = 0; i < 70; ++i) add("b" + std::to_string(i), T::BOOL);
            break;
        case Schema::Wide:
            for (size_t i = 0; i < 300; ++i) {
                add("signal_" + std::to_string(i), types[(i + i / TYPE_COUNT) % TYPE_COUNT]);
            }
            break;
        case Schema::LongStrings:
            add("id", T::UINT32);
            add("payload", T::STRING);
            add("comment", T::STRING);
            add("x", T::DOUBLE);
            break;
        case Schema::Uint8First:
            for (T type : {T::UINT8, T::FLOAT, T::INT32, T::UINT16, T::STRING, T::FLOAT, T::INT64}) {
                add("c" + std::to_string(out.size()), type);
            }
            break;
        case Schema::OddNames: {
            const std::string long_name(300, 'n');
            out = {
                {"x", "x", T::INT32},
                {"x", "x_", T::DOUBLE},                 // duplicates
                {"x", "x__", T::STRING},
                {"x.1", "x.1", T::UINT8},
                {"", "E", T::BOOL},                     // empty: default name of position 4
                {"  padded  ", "padded", T::FLOAT},     // surrounding whitespace is trimmed
                {"comma,name", "comma,name", T::INT64},
                {"quo\"te", "quo\"te", T::UINT16},
                {"semi;colon", "semi;colon", T::INT8},
                {"line\nbreak", "line\nbreak", T::UINT32},
                {"tab\tname", "tab\tname", T::UINT64},
                {"Temperatur_\xC2\xB0""C", "Temperatur_\xC2\xB0""C", T::FLOAT},
                {"\xE9\x80\x9F\xE5\xBA\xA6", "\xE9\x80\x9F\xE5\xBA\xA6", T::DOUBLE},
                {"rocket \xF0\x9F\x9A\x80", "rocket \xF0\x9F\x9A\x80", T::STRING},
                {long_name, long_name, T::INT16},
                {"ch.5", "ch.5", T::INT32},
                {"ch.5", "ch.5_", T::INT32},
                {"E", "E_", T::UINT8},                  // collides with the default name above
                {"", "S", T::UINT8},                    // default name of position 18
            };
            break;
        }
    }
    return out;
}

// ── Value formula ───────────────────────────────────────────────────────────

inline uint64_t mix(uint64_t x) {   // splitmix64
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

/// Rows 10..13 of each block of 16 repeat row 9 as a whole (ZoH repeat records).
inline uint64_t effectiveRow(uint64_t row) {
    const uint64_t in_block = row % 16;
    return (in_block >= 10 && in_block <= 13) ? row - in_block + 9 : row;
}

enum class Pattern { Constant, Ramp, Step, Random };

inline Pattern patternOf(size_t col) {
    switch ((col + 3) % 4) {
        case 0:  return Pattern::Constant;
        case 1:  return Pattern::Ramp;
        case 2:  return Pattern::Step;
        default: return Pattern::Random;
    }
}

inline uint64_t cellHash(size_t col, uint64_t row) {
    const uint64_t r = effectiveRow(row);
    const uint64_t c = mix(col + 1);
    switch (patternOf(col)) {
        case Pattern::Constant: return mix(c);
        case Pattern::Step:     return mix(c ^ (r / 5));
        default:                return mix(c ^ (r + 1) * 0x100000001B3ULL);
    }
}

template<typename T>
T integerValue(size_t col, uint64_t row) {
    if (patternOf(col) == Pattern::Ramp) {   // linear, wraps in the narrow types
        return static_cast<T>(1000 * col + 7 * effectiveRow(row));
    }
    const uint64_t h = cellHash(col, row);
    if (h % 11 == 0) return std::numeric_limits<T>::min();
    if (h % 11 == 1) return std::numeric_limits<T>::max();
    return static_cast<T>(h >> 8);
}

inline bool boolValue(size_t col, uint64_t row) {
    if (patternOf(col) == Pattern::Ramp) return ((effectiveRow(row) / 3) & 1) != 0;
    return ((cellHash(col, row) >> 17) & 1) != 0;
}

inline float floatValue(size_t col, uint64_t row) {
    if (patternOf(col) == Pattern::Ramp) {
        return static_cast<float>(1000 * col + effectiveRow(row)) * 0.5f;
    }
    const uint64_t h = cellHash(col, row);
    switch (h % 13) {
        case 0:  return std::bit_cast<float>(uint32_t{0x7FC01234});   // NaN with payload
        case 1:  return std::bit_cast<float>(uint32_t{0xFFC00001});   // negative NaN
        case 2:  return std::numeric_limits<float>::infinity();
        case 3:  return -std::numeric_limits<float>::infinity();
        case 4:  return -0.0f;
        case 5:  return std::numeric_limits<float>::denorm_min();
        case 6:  return std::numeric_limits<float>::max();
        case 7:  return 0.0f;
        default: return static_cast<float>(static_cast<int32_t>((h >> 32) % 200001) - 100000) * 0.125f;
    }
}

inline double doubleValue(size_t col, uint64_t row) {
    if (patternOf(col) == Pattern::Ramp) {
        return static_cast<double>(1000 * col + effectiveRow(row)) * 0.25;
    }
    const uint64_t h = cellHash(col, row);
    switch (h % 13) {
        case 0:  return std::bit_cast<double>(uint64_t{0x7FF8000000012345ULL});
        case 1:  return std::bit_cast<double>(uint64_t{0xFFF8000000000001ULL});
        case 2:  return std::numeric_limits<double>::infinity();
        case 3:  return -std::numeric_limits<double>::infinity();
        case 4:  return -0.0;
        case 5:  return std::numeric_limits<double>::denorm_min();
        case 6:  return std::numeric_limits<double>::max();
        case 7:  return 0.0;
        default: return static_cast<double>(static_cast<int64_t>((h >> 32) % 2000001) - 1000000) * 0.0625;
    }
}

/// Bytes include NUL, delimiter, quotes, line breaks and multi-byte UTF-8.
inline std::string stringOfLength(size_t len, uint64_t offset) {
    static constexpr char PATTERN[] =
        "abc,\"';\n\r\t\0\xC3\xA9\xE9\x80\x9F\xF0\x9F\x9A\x80 XYZ0123456789";
    constexpr size_t N = sizeof(PATTERN) - 1;
    std::string s(len, '\0');
    for (size_t i = 0; i < len; ++i) s[i] = PATTERN[(offset + i) % N];
    return s;
}

inline std::string stringValue(Schema schema, size_t col, uint64_t row) {
    const uint64_t h = cellHash(col, row);
    if (schema == Schema::LongStrings) {
        static constexpr size_t LONG[] = {65535, 16384, 16383, 0, 65534, 65535, 256, 32768, 1, 127};
        // the row number decides the length, so each length occurs
        const uint64_t r = effectiveRow(row);
        return stringOfLength(LONG[(r + 3 * col) % 10], h % 41);
    }
    if (schema != Schema::String1 && patternOf(col) == Pattern::Ramp) {
        return "s" + std::to_string(effectiveRow(row));
    }
    static constexpr size_t SHORT[] = {0, 1, 3, 8, 0, 5, 127, 1, 2, 128, 0, 4, 255, 1, 256, 7};
    size_t len = SHORT[(h >> 7) % 16];
    if (schema == Schema::Wide && len > 8) len = 9;
    return stringOfLength(len, h % 41);
}

// ── Row access ──────────────────────────────────────────────────────────────

/// Fill all columns of `row` with the values of row number `r`.
template<typename RowType>
void fillRow(RowType& row, Schema schema, const std::vector<Column>& cols, uint64_t r) {
    using T = bcsv::ColumnType;
    for (size_t c = 0; c < cols.size(); ++c) {
        switch (cols[c].type) {
            case T::BOOL:   row.set(c, boolValue(c, r));                  break;
            case T::UINT8:  row.set(c, integerValue<uint8_t>(c, r));      break;
            case T::UINT16: row.set(c, integerValue<uint16_t>(c, r));     break;
            case T::UINT32: row.set(c, integerValue<uint32_t>(c, r));     break;
            case T::UINT64: row.set(c, integerValue<uint64_t>(c, r));     break;
            case T::INT8:   row.set(c, integerValue<int8_t>(c, r));       break;
            case T::INT16:  row.set(c, integerValue<int16_t>(c, r));      break;
            case T::INT32:  row.set(c, integerValue<int32_t>(c, r));      break;
            case T::INT64:  row.set(c, integerValue<int64_t>(c, r));      break;
            case T::FLOAT:  row.set(c, floatValue(c, r));                 break;
            case T::DOUBLE: row.set(c, doubleValue(c, r));                break;
            case T::STRING: row.set(c, stringValue(schema, c, r));        break;
            default: break;
        }
    }
}

/// Compare `row` with row number `r`; floats by bit pattern. Returns an empty
/// string when equal, else a description of the first difference.
template<typename RowType>
std::string checkRow(const RowType& row, Schema schema, const std::vector<Column>& cols, uint64_t r) {
    using T = bcsv::ColumnType;
    for (size_t c = 0; c < cols.size(); ++c) {
        bool ok = true;
        std::ostringstream got;
        auto integer = [&](auto tag) {
            using V = decltype(tag);
            const V actual = row.template get<V>(c);
            const V want = integerValue<V>(c, r);
            ok = actual == want;
            if (!ok) got << "got " << +actual << ", expected " << +want;
        };
        switch (cols[c].type) {
            case T::BOOL: {
                const bool actual = row.template get<bool>(c);
                ok = actual == boolValue(c, r);
                if (!ok) got << "got " << actual;
                break;
            }
            case T::UINT8:  integer(uint8_t{});  break;
            case T::UINT16: integer(uint16_t{}); break;
            case T::UINT32: integer(uint32_t{}); break;
            case T::UINT64: integer(uint64_t{}); break;
            case T::INT8:   integer(int8_t{});   break;
            case T::INT16:  integer(int16_t{});  break;
            case T::INT32:  integer(int32_t{});  break;
            case T::INT64:  integer(int64_t{});  break;
            case T::FLOAT: {
                const auto actual = std::bit_cast<uint32_t>(static_cast<float>(row.template get<float>(c)));
                const auto want = std::bit_cast<uint32_t>(floatValue(c, r));
                ok = actual == want;
                if (!ok) got << std::hex << "got bits " << actual << ", expected " << want;
                break;
            }
            case T::DOUBLE: {
                const auto actual = std::bit_cast<uint64_t>(static_cast<double>(row.template get<double>(c)));
                const auto want = std::bit_cast<uint64_t>(doubleValue(c, r));
                ok = actual == want;
                if (!ok) got << std::hex << "got bits " << actual << ", expected " << want;
                break;
            }
            case T::STRING: {
                const std::string& actual = row.template get<std::string>(c);
                const std::string want = stringValue(schema, c, r);
                ok = actual == want;
                if (!ok) got << "got length " << actual.size() << ", expected length " << want.size();
                break;
            }
            default: break;
        }
        if (!ok) {
            return "row " + std::to_string(r) + ", column " + std::to_string(c) + " (" +
                   cols[c].expected + "): " + got.str();
        }
    }
    return {};
}

}  // namespace golden
