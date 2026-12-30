/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

/* This file holds all constants and definitions used throughout the BCSV library */
#include <cstdint>
#include <cstdio>
#include <string>
#include <cstddef>
#include <array>
#include <bit>
#include <variant>
#include <limits>
#include <cstring>
#include <stdexcept>
#include <type_traits>

// Include auto-generated version information.
// Use angle-bracket form so the compiler searches -I paths (including
// CMAKE_BINARY_DIR/include) with the bcsv/ prefix, which is required
// when building from a clean clone where the header lives only in the
// build tree at <build>/include/bcsv/version_generated.h.
#include <bcsv/version_generated.h>

// Force-inline macro for hot-path accessors (get/set/ref/visit).
// Without this, GCC's inlining heuristic may arbitrarily chose which
// template instantiations to inline, causing inconsistent benchmark
// results and sub-optimal performance in real workloads.
#if defined(_MSC_VER)
    #define BCSV_ALWAYS_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
    #define BCSV_ALWAYS_INLINE __attribute__((always_inline)) inline
#else
    #define BCSV_ALWAYS_INLINE inline
#endif

// Cold-path counterpiece: keeps an outlined helper OUT of the caller's inline
// budget (see e.g. row_cell_widen in the C API). Same rationale as
// BCSV_ALWAYS_INLINE — the portable spelling compiles on MSVC, GCC and Clang.
#if defined(_MSC_VER)
    #define BCSV_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
    #define BCSV_NOINLINE __attribute__((noinline))
#else
    #define BCSV_NOINLINE
#endif

// For a small hot function that must compile to the same code in every program:
// it is not inlined, and everything it calls is inlined into it. Without this,
// GCC decides about those calls by what else the translation unit contains.
#if defined(__GNUC__) || defined(__clang__)
    #define BCSV_SELF_CONTAINED __attribute__((noinline, flatten))
#else
    #define BCSV_SELF_CONTAINED
#endif

namespace bcsv {

    // The wire format is written by memcpy of native integers and documented
    // as little-endian.  Until explicit byte-order conversion exists, refuse
    // to compile on big-endian targets rather than silently producing files
    // no other platform can read.
    static_assert(std::endian::native == std::endian::little,
                  "BCSV wire format requires a little-endian target");

    /// Value equality with bit-exact semantics for floating-point types:
    /// NaN equals NaN (same bit pattern) and -0.0 does NOT equal +0.0.
    /// Codec change detection (ZoH/Delta) must use this instead of
    /// operator== so signed zeros round-trip exactly and repeated NaNs
    /// hold — IEEE operator== breaks both (NaN != NaN; -0.0 == +0.0).
    /// Non-floating types fall back to operator==.
    /// BCSV_ALWAYS_INLINE: without it, the extra call in the templated
    /// serialize fold-expressions perturbs GCC's TU-wide inlining budget and
    /// measurably degrades unrelated (decode) hot loops — see
    /// docs/archive/B2_VALIDATION_COST_INVESTIGATION.md for the same effect class.
    template<typename T>
    [[nodiscard]] BCSV_ALWAYS_INLINE bool bitEqual(const T& a, const T& b) {
        if constexpr (std::is_same_v<T, float>) {
            return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
        } else if constexpr (std::is_same_v<T, double>) {
            return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
        } else {
            return a == b;
        }
    }

    // Configuration
    constexpr bool RANGE_CHECKING = true;
    constexpr bool STRING_OVERFLOW_THROWS = true;  // true = throw std::length_error on string > MAX_STRING_LENGTH, false = silently truncate (legacy behavior)
#ifndef NDEBUG
    constexpr bool DEBUG_OUTPUTS  = true;       // sends information to std::cerr and std::cout to support development and debugging
#else
    constexpr bool DEBUG_OUTPUTS  = false;      // disabled in release builds
#endif             

    // Version information (from auto-generated header)
    constexpr int VERSION_MAJOR = version::MAJOR;
    constexpr int VERSION_MINOR = version::MINOR;
    constexpr int VERSION_PATCH = version::PATCH;
    
    inline std::string getVersion() {
        return version::STRING;
    }

    // Since v1.5.0, library version and wire-format version are unified.
    // The library version (from git tags) IS the file format version.
    // See VERSIONING.md for compatibility rules (A/B/C).

    // Constants for the binary file format
    // uint32 constants store magic as little-endian integers; char arrays hold the on-disk byte order.
    constexpr uint32_t BCSV_MAGIC     = 0x56534342;     // LE bytes: "BCSV" - files up to 1.5
    constexpr uint32_t BCSV_MAGIC_1_6 = 0x31534342;     // LE bytes: "BCS1" - files of 1.6 and later 1.x, so that older programs refuse them
    static_assert(version::MAJOR == 1 && version::MINOR >= 6,
                  "Magic BCS1 needs a version of at least 1.6: VERSION.txt was reset, e.g. by a merge from the 1.5 line");
    // NOTE: PCKT_MAGIC on-disk bytes read "PKCT" (K/C transposed vs the intended "PCKT").
    // Kept as-is to avoid invalidating all existing files; correct in the next breaking change.
    constexpr uint32_t PCKT_MAGIC = 0x54434B50;         // LE bytes: "PKCT"
    constexpr uint32_t FOOTER_BIDX_MAGIC = 0x58444942;  // LE bytes: "BIDX"
    constexpr uint32_t FOOTER_EIDX_MAGIC = 0x58444945;  // LE bytes: "EIDX"
    constexpr char MAGIC_BYTES_PCKT[4] = { 'P', 'K', 'C', 'T' };  // matches LE of PCKT_MAGIC
    constexpr char MAGIC_BYTES_FOOTER_BIDX[4] = { 'B', 'I', 'D', 'X' };
    constexpr char MAGIC_BYTES_FOOTER_EIDX[4] = { 'E', 'I', 'D', 'X' };
    constexpr uint32_t PCKT_TERMINATOR = 0x3FFFFFFF ;    // Marker value to indicate end of packet data (no more rows to come)
    constexpr size_t MAX_COLUMN_COUNT  = std::numeric_limits<uint16_t>::max();  // Maximum number of columns
    constexpr size_t MAX_COLUMN_LENGTH = std::numeric_limits<uint16_t>::max();  // Maximum width of column content
    constexpr size_t MAX_STRING_LENGTH = std::numeric_limits<uint16_t>::max(); // Maximum length of string data (wire format uses uint16_t lengths)
    constexpr size_t MAX_ROW_LENGTH    = (1ULL << 24) - 2 ;                     // ~16 MB maximum row size, 4b BLE encoding (2 bits for length); safely below PCKT_TERMINATOR (0x3FFFFFFF) so a row length can never collide with the terminator marker.
    constexpr size_t MAX_HEADER_NAME_BYTES = 16 * 1024 * 1024;              // Cumulative cap on column-name bytes in a file header (hostile-input guard)
    constexpr size_t MIN_PACKET_SIZE         = 64 * 1024;                       // 64KB minimum packet size
    constexpr size_t DEFAULT_PACKET_SIZE_KB  = 8192;                            // 8MB default packet size (in KB, for Writer::open blockSizeKB param)
    constexpr size_t MAX_PACKET_SIZE         = 1024 * 1024 * 1024;              // 1GB maximum packet size

    /**
     * @brief Default LZ4 compression level for Writer::open().
     *
     * "Level" is not a smooth 1-9 dial — it selects between two different LZ4
     * compressors, and which one depends on the file codec:
     *
     *   FileCodecPacketLZ4Batch001 (the default codec, whole-packet blocks)
     *     levels 1-5 : LZ4_compress_fast, acceleration = 10 - level
     *     levels 6-9 : LZ4HC,             hc level     = level + 3
     *
     *   FileCodecPacketLZ4001 / FileCodecStreamLZ4001 (per-row blocks)
     *     levels 1-9 : LZ4_compress_fast, acceleration = 10 - level  (never HC)
     *
     * The jump from 5 to 6 on the batch codec is therefore a step change, not an
     * increment: on wide sensor recordings levels 1-5 are within 4% of each other
     * while level 6 is ~27% smaller.  6 is the default because that is where the
     * ratio is; 7-9 cost significantly more CPU for well under 1% further gain.
     *
     * Compression level does not affect the wire format — LZ4HC emits ordinary
     * LZ4 blocks, and LZ4BlockDecompressor reads both without being told which.
     * Only `level > 0` is meaningful to a reader (see resolveFileCodecId).
     */
    constexpr size_t DEFAULT_COMPRESSION_LEVEL = 6;
    /**
     * @brief Feature flag bit positions (Reserved for future optional features)
     * 
     * Note: Core features (CHECKSUMS, ROW_INDEX, ALIGNED, COMPRESSED) are now
     * mandatory in v1.0+ and no longer require flag bits.
     */
    enum class FileFlags : uint16_t {
        // All bits currently reserved for future optional features
        NONE                = 0x0000,                  ///< No special features enabled
        ZERO_ORDER_HOLD     = 0x0001,                  ///< Bit 0: Indicates this file uses zero-order hold compression (v1.2.0, will be always-on in v1.3.0)
        NO_FILE_INDEX       = 0x0002,                  ///< Bit 1: File has no index (sequential scan only, minimal footer) - for embedded platforms
        STREAM_MODE         = 0x0004,                  ///< Bit 2: File uses stream mode (no packets/checksums/footer). Default (0) = packet mode.
        BATCH_COMPRESS      = 0x0008,                  ///< Bit 3: Packet payload is batch-compressed as a single LZ4 block (async double-buffered I/O).
        DELTA_ENCODING      = 0x0010,                  ///< Bit 4: Delta + VLE row encoding (type-grouped, combined header codes, ZoH/FoC/VLE for numerics).
        // Bits 5-15 reserved for future use
    };

    // Enable bitwise operations for FileFlags
    constexpr FileFlags operator|(FileFlags lhs, FileFlags rhs) {
        return static_cast<FileFlags>(static_cast<uint16_t>(lhs) | static_cast<uint16_t>(rhs));
    }

    constexpr FileFlags operator&(FileFlags lhs, FileFlags rhs) {
        return static_cast<FileFlags>(static_cast<uint16_t>(lhs) & static_cast<uint16_t>(rhs));
    }

    constexpr FileFlags operator~(FileFlags flag) {
        return static_cast<FileFlags>(~static_cast<uint16_t>(flag));
    }

    /// Mask of flags that select the row codec.  Writer strips these from
    /// user-provided flags and sets them exclusively via RowCodecFileFlags
    /// to guarantee the file header matches the compile-time codec.
    inline constexpr FileFlags ROW_CODEC_FLAGS_MASK =
        FileFlags::ZERO_ORDER_HOLD | FileFlags::DELTA_ENCODING;

    namespace detail {
        /// All flags of the enum above.  Writer drops any other bit, so a new flag
        /// must be added here too (tests/version_gate_test.cpp checks that).
        inline constexpr FileFlags DEFINED_FILE_FLAGS =
            ROW_CODEC_FLAGS_MASK | FileFlags::NO_FILE_INDEX | FileFlags::STREAM_MODE | FileFlags::BATCH_COMPRESS;

        /// The flags of files up to 1.5. Writers up to 1.5.26 also stored any other
        /// bit the caller passed, so readers ignore the rest in those files.
        inline constexpr FileFlags FILE_FLAGS_1_5 = static_cast<FileFlags>(0x001F);

        /// The rules for the flags of a file with the magic BCS1 (docs/FORMAT.md 2.2),
        /// for reading and for writing. Throws std::runtime_error.
        inline void validateFlags(FileFlags flags) {
            const auto fail = [&](const char* reason) {
                char hex[8];
                std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(flags));
                throw std::runtime_error(std::string("Invalid file flags ") + hex + ": " + reason);
            };
            if ((flags & ~DEFINED_FILE_FLAGS) != FileFlags::NONE)
                fail("unknown bits");
            if (std::popcount(static_cast<uint16_t>(flags & ROW_CODEC_FLAGS_MASK)) > 1)
                fail("more than one row codec");
        }
    }

    /**
     * @brief Identifies the row-level codec used for serialization/deserialization.
     *
     * Each ID maps to a concrete RowCodec class.  The ID is derived from
     * FileHeader flags and file minor version via resolveRowCodecId().
     */
    enum class RowCodecId : uint8_t {
        FLAT001,    ///< Dense flat binary: raw column data, no delta/compression
        ZOH001,     ///< Zero-Order-Hold: detects unchanged columns
        DELTA002,   ///< Delta + VLE: type-grouped, combined header codes
    };

    // When adding a new RowCodecId value, this static_assert will fire.
    // Follow the checklist in the recipe comment above resolveRowCodecId().
    constexpr size_t ROW_CODEC_COUNT = 3;
    static_assert(static_cast<int>(RowCodecId::DELTA002) + 1 == ROW_CODEC_COUNT,
        "New RowCodecId added \u2014 update resolveRowCodecId(), ROW_CODEC_COUNT, "
        "and RowCodecDispatch::setup(). See VERSIONING.md \u00a7Codec Registry.");

    // \u2500\u2500 HOW TO ADD A NEW ROW CODEC \u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\n    // 1. Add enum value to RowCodecId (and bump ROW_CODEC_COUNT)
    // 2. Add version threshold in resolveRowCodecId(): if (minor >= N) return new codec
    // 3. Add case to RowCodecDispatch::setup() switch
    // 4. Bump version::MINOR via git tag
    // 5. See VERSIONING.md \u00a7Codec Registry for full details
    // \u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500

    /**
     * @brief Derive the RowCodecId from file header fields.
     *
     * Uses file minor version and FileFlags to select the row codec.
     * The fileMinor parameter enables version-gated codec selection
     * for backward compatibility.
     *
     * @param fileMinor  Minor version from the file header
     * @param flags  Feature flags from the file header
     */
    inline constexpr RowCodecId resolveRowCodecId([[maybe_unused]] uint8_t fileMinor,
                                                  FileFlags flags) noexcept {
        if ((flags & FileFlags::DELTA_ENCODING) != FileFlags::NONE)
            return RowCodecId::DELTA002;
        else if ((flags & FileFlags::ZERO_ORDER_HOLD) != FileFlags::NONE)
            return RowCodecId::ZOH001;
        else
            return RowCodecId::FLAT001;
    }

    /**
     * @brief Identifies the file-level codec used for framing, compression and I/O.
     *
     * Each ID maps to a concrete FileCodec class.  The ID is derived from
     * FileHeader fields (compression_level, FileFlags::STREAM_MODE) — it is
     * NOT stored explicitly in the file.
     *
     * Naming: FileCodec + Structure + [Compression] + Version
     */
    enum class FileCodecId : uint8_t {
        STREAM_001,             ///< Stream-Raw: no packets, no compression, per-row XXH32 checksums
        STREAM_LZ4_001,         ///< Stream-LZ4: no packets, streaming LZ4 compression, per-row XXH32 checksums
        PACKET_001,             ///< Packet-Raw: packet framing + checksums, no compression
        PACKET_LZ4_001,         ///< Packet-LZ4-Streaming: packet framing + streaming LZ4 (v1.3.0 default)
        PACKET_LZ4_BATCH_001,   ///< Packet-LZ4-Batch: packet framing + batch LZ4, async double-buffered I/O
    };

    // When adding a new FileCodecId value, this static_assert will fire.
    // Follow the checklist in the recipe comment above resolveFileCodecId().
    constexpr size_t FILE_CODEC_COUNT = 5;
    static_assert(static_cast<int>(FileCodecId::PACKET_LZ4_BATCH_001) + 1 == FILE_CODEC_COUNT,
        "New FileCodecId added — update resolveFileCodecId(), FILE_CODEC_COUNT, "
        "and FileCodecDispatch::setup(). See VERSIONING.md §Codec Registry.");

    // ── HOW TO ADD A NEW FILE CODEC ──────────────────────────────────
    // 1. Add enum value to FileCodecId (and bump FILE_CODEC_COUNT)
    // 2. Add version threshold below: if (fileMinor >= N) return new codec
    // 3. Add case to FileCodecDispatch::setup() switch
    // 4. Bump version::MINOR via git tag
    // 5. See VERSIONING.md §Codec Registry for full details
    // ─────────────────────────────────────────────────────────────────────

    /**
     * @brief Derive the FileCodecId from file header fields.
     *
     * Uses file minor version, compression_level and the STREAM_MODE /
     * BATCH_COMPRESS flags to select the codec.  The fileMinor parameter
     * enables version-gated codec selection for backward compatibility.
     *
     * @param fileMinor  Minor version from the file header (for version-gated dispatch)
     * @param compressionLevel  Compression level from the file header
     * @param flags  Feature flags from the file header
     */
    inline constexpr FileCodecId resolveFileCodecId([[maybe_unused]] uint8_t fileMinor,
                                                    uint8_t compressionLevel, FileFlags flags) noexcept {
        const bool stream = (flags & FileFlags::STREAM_MODE) != FileFlags::NONE;
        const bool compressed = compressionLevel > 0;
        const bool batch = (flags & FileFlags::BATCH_COMPRESS) != FileFlags::NONE;
        if (stream) {
            return compressed ? FileCodecId::STREAM_LZ4_001 : FileCodecId::STREAM_001;
        } else if (batch && compressed) {
            return FileCodecId::PACKET_LZ4_BATCH_001;
        } else {
            return compressed ? FileCodecId::PACKET_LZ4_001 : FileCodecId::PACKET_001;
        }
    }

    /** Column data type enumeration (stored as uint8_t in file) 
     * Ensure the order matches ValueType variant! As we rely on index() to match @see isType()
     */
    enum class ColumnType : uint8_t {
        BOOL,
        UINT8,
        UINT16,
        UINT32,
        UINT64,
        INT8,
        INT16,
        INT32,
        INT64,
        FLOAT,
        DOUBLE,
        STRING,
        VOID = 255
    };
    /** Variant type representing all possible column value types
     *  Ensure the order matches ColumnType enum! As we rely on index() to match @see isType()
     */
    using ValueType = std::variant< bool, 
                                    uint8_t, 
                                    uint16_t, 
                                    uint32_t, 
                                    uint64_t, 
                                    int8_t, 
                                    int16_t, 
                                    int32_t, 
                                    int64_t, 
                                    float, 
                                    double, 
                                    std::string>;

    inline bool isType(const ValueType& value, const ColumnType& type) {
        return value.index() == static_cast<size_t>(type);
    }

    // Helper template for static_assert
    template<typename T>
    constexpr bool ALWAYS_FALSE = false;

    // Convert C++ type to ColumnType enum
    template<typename T>
    constexpr ColumnType toColumnType() {
        if      constexpr (std::is_same_v<T, bool>)     return ColumnType::BOOL;
        else if constexpr (std::is_same_v<T, int8_t>)   return ColumnType::INT8;
        else if constexpr (std::is_same_v<T, int16_t>)  return ColumnType::INT16;
        else if constexpr (std::is_same_v<T, int32_t>)  return ColumnType::INT32;
        else if constexpr (std::is_same_v<T, int64_t>)  return ColumnType::INT64;
        else if constexpr (std::is_same_v<T, uint8_t>)  return ColumnType::UINT8;
        else if constexpr (std::is_same_v<T, uint16_t>) return ColumnType::UINT16;
        else if constexpr (std::is_same_v<T, uint32_t>) return ColumnType::UINT32;
        else if constexpr (std::is_same_v<T, uint64_t>) return ColumnType::UINT64;
        else if constexpr (std::is_same_v<T, float>)    return ColumnType::FLOAT;
        else if constexpr (std::is_same_v<T, double>)   return ColumnType::DOUBLE;
        else if constexpr (std::is_same_v<T, std::string>)   return ColumnType::STRING;
        else if constexpr (std::is_same_v<T, std::string_view>) return ColumnType::STRING;
        else static_assert(ALWAYS_FALSE<T>, "Unsupported type");
    };

    // Base template
    template<ColumnType Type>
    struct GetTypeT {
        using type = void; // Invalid by default
    };

    // Specializations
    template<> struct GetTypeT< ColumnType::BOOL   > { using type = bool;     };
    template<> struct GetTypeT< ColumnType::UINT8  > { using type = uint8_t;  };
    template<> struct GetTypeT< ColumnType::UINT16 > { using type = uint16_t; };
    template<> struct GetTypeT< ColumnType::UINT32 > { using type = uint32_t; };
    template<> struct GetTypeT< ColumnType::UINT64 > { using type = uint64_t; };
    template<> struct GetTypeT< ColumnType::INT8   > { using type = int8_t;   };
    template<> struct GetTypeT< ColumnType::INT16  > { using type = int16_t;  };
    template<> struct GetTypeT< ColumnType::INT32  > { using type = int32_t;  };
    template<> struct GetTypeT< ColumnType::INT64  > { using type = int64_t;  };
    template<> struct GetTypeT< ColumnType::FLOAT  > { using type = float;    };
    template<> struct GetTypeT< ColumnType::DOUBLE > { using type = double;   };
    template<> struct GetTypeT< ColumnType::STRING > { using type = std::string; };

    inline constexpr ColumnType toColumnType(const ValueType& value) {
        return std::visit([](auto&& arg) -> ColumnType {
            using T = std::decay_t<decltype(arg)>;
            return toColumnType<T>();
        }, value);
    }

    // Helper functions for type conversion
    inline constexpr ColumnType toColumnType(const std::string& typeString) {
        if (typeString == "bool")   return ColumnType::BOOL;
        if (typeString == "uint8")  return ColumnType::UINT8;
        if (typeString == "uint16") return ColumnType::UINT16;
        if (typeString == "uint32") return ColumnType::UINT32;
        if (typeString == "uint64") return ColumnType::UINT64;
        if (typeString == "int8")   return ColumnType::INT8;
        if (typeString == "int16")  return ColumnType::INT16;
        if (typeString == "int32")  return ColumnType::INT32;
        if (typeString == "int64")  return ColumnType::INT64;
        if (typeString == "float")  return ColumnType::FLOAT;
        if (typeString == "double") return ColumnType::DOUBLE;
        if (typeString == "string") return ColumnType::STRING;
        if (typeString == "void" || typeString.empty())  return ColumnType::VOID;
        throw std::invalid_argument("Unknown type: " + typeString);  // Fail loud
    }

    inline constexpr size_t alignOf(ColumnType type) {
        switch (type) {
            case ColumnType::BOOL:   return alignof(bool);
            case ColumnType::UINT8:  return alignof(uint8_t);
            case ColumnType::UINT16: return alignof(uint16_t);
            case ColumnType::UINT32: return alignof(uint32_t);
            case ColumnType::UINT64: return alignof(uint64_t);
            case ColumnType::INT8:   return alignof(int8_t);
            case ColumnType::INT16:  return alignof(int16_t);
            case ColumnType::INT32:  return alignof(int32_t);
            case ColumnType::INT64:  return alignof(int64_t);
            case ColumnType::FLOAT:  return alignof(float);
            case ColumnType::DOUBLE: return alignof(double);
            case ColumnType::STRING: return alignof(std::string);
            default: return 1; // Default to 1 for unknown types
        }
    }

    inline constexpr size_t sizeOf(ColumnType type) {
        switch (type) {
            case ColumnType::BOOL:   return sizeof(bool);
            case ColumnType::UINT8:  return sizeof(uint8_t);
            case ColumnType::UINT16: return sizeof(uint16_t);
            case ColumnType::UINT32: return sizeof(uint32_t);
            case ColumnType::UINT64: return sizeof(uint64_t);
            case ColumnType::INT8:   return sizeof(int8_t);
            case ColumnType::INT16:  return sizeof(int16_t);
            case ColumnType::INT32:  return sizeof(int32_t);
            case ColumnType::INT64:  return sizeof(int64_t);
            case ColumnType::FLOAT:  return sizeof(float);
            case ColumnType::DOUBLE: return sizeof(double);
            case ColumnType::STRING: return sizeof(std::string);
            default: return 0; // Default to 0 for unknown types
        }
    }

    inline constexpr std::string_view toString(ColumnType type) {
        switch (type) {
            case ColumnType::BOOL:   return "bool";
            case ColumnType::UINT8:  return "uint8";
            case ColumnType::UINT16: return "uint16";
            case ColumnType::UINT32: return "uint32";
            case ColumnType::UINT64: return "uint64";
            case ColumnType::INT8:   return "int8";
            case ColumnType::INT16:  return "int16";
            case ColumnType::INT32:  return "int32";
            case ColumnType::INT64:  return "int64";
            case ColumnType::FLOAT:  return "float";
            case ColumnType::DOUBLE: return "double";
            case ColumnType::STRING: return "string";
            default: return "UNKNOWN";
        }
    }

    // Stream operator for ColumnType
    inline std::ostream& operator<<(std::ostream& os, ColumnType type) {
        return os << toString(type);
    }

    /**
     * @brief Get default value for a given column data type
     * @param type The column data type
     * @return Default ValueType for the specified type
     */
    inline ValueType defaultValue(ColumnType type) {
        switch (type) {
            case ColumnType::BOOL:   return ValueType{bool{false}};
            case ColumnType::UINT8:  return ValueType{uint8_t{0} };
            case ColumnType::UINT16: return ValueType{uint16_t{0}};
            case ColumnType::UINT32: return ValueType{uint32_t{0}};
            case ColumnType::UINT64: return ValueType{uint64_t{0}};
            case ColumnType::INT8:   return ValueType{int8_t{0}  };
            case ColumnType::INT16:  return ValueType{int16_t{0} };
            case ColumnType::INT32:  return ValueType{int32_t{0} };
            case ColumnType::INT64:  return ValueType{int64_t{0} };
            case ColumnType::FLOAT:  return ValueType{float{0.0f}};
            case ColumnType::DOUBLE: return ValueType{double{0.0}};
            case ColumnType::STRING: return ValueType{std::string{}};
            default: throw std::runtime_error("Unknown column type");
        }
    }

    template<typename Type>
    constexpr Type defaultValueT() {
        if constexpr (std::is_same_v<Type, bool>) {
            return bool{false};
        } else if constexpr (std::is_same_v<Type, uint8_t> ) {
            return uint8_t{0};
        } else if constexpr (std::is_same_v<Type, uint16_t>) {
            return uint16_t{0};
        } else if constexpr (std::is_same_v<Type, uint32_t>) {
            return uint32_t{0};
        } else if constexpr (std::is_same_v<Type, uint64_t>) {
            return uint64_t{0};
        } else if constexpr (std::is_same_v<Type, int8_t>  ) {
            return int8_t{0};
        } else if constexpr (std::is_same_v<Type, int16_t> ) {
            return int16_t{0};
        } else if constexpr (std::is_same_v<Type, int32_t> ) {
            return int32_t{0};
        } else if constexpr (std::is_same_v<Type, int64_t> ) {
            return int64_t{0}; 
        } else if constexpr (std::is_same_v<Type, float>   ) {
            return float{0.0f};
        } else if constexpr (std::is_same_v<Type, double>  ) {
            return double{0.0};
        } else if constexpr (std::is_same_v<Type, std::string>) {
            return std::string{};  // Empty string
        } else {
            static_assert(ALWAYS_FALSE<Type>, "Unsupported type for defaultValueT");
        }
    }
        
    template<typename T>
    constexpr uint8_t wireSizeOf() {
        if      constexpr (std::is_same_v<T, bool>    ) return sizeof(bool);
        else if constexpr (std::is_same_v<T, uint8_t> ) return sizeof(uint8_t);
        else if constexpr (std::is_same_v<T, uint16_t>) return sizeof(uint16_t);
        else if constexpr (std::is_same_v<T, uint32_t>) return sizeof(uint32_t);
        else if constexpr (std::is_same_v<T, uint64_t>) return sizeof(uint64_t);
        else if constexpr (std::is_same_v<T, int8_t>  ) return sizeof(int8_t);
        else if constexpr (std::is_same_v<T, int16_t> ) return sizeof(int16_t);
        else if constexpr (std::is_same_v<T, int32_t> ) return sizeof(int32_t);
        else if constexpr (std::is_same_v<T, int64_t> ) return sizeof(int64_t);
        else if constexpr (std::is_same_v<T, float>   ) return sizeof(float);
        else if constexpr (std::is_same_v<T, double>  ) return sizeof(double);
        else if constexpr (std::is_same_v<T, std::string>) return sizeof(uint16_t);    // wire format: uint16_t length prefix
        else static_assert(ALWAYS_FALSE<T>, "Unsupported type");
    }

    // Helper function to get size for each column type
    constexpr uint8_t wireSizeOf(ColumnType type) {
        switch (type) {
            case ColumnType::BOOL:   return sizeof(bool);
            case ColumnType::UINT8:  return sizeof(uint8_t);
            case ColumnType::UINT16: return sizeof(uint16_t);
            case ColumnType::UINT32: return sizeof(uint32_t);
            case ColumnType::UINT64: return sizeof(uint64_t);
            case ColumnType::INT8:   return sizeof(int8_t);
            case ColumnType::INT16:  return sizeof(int16_t);
            case ColumnType::INT32:  return sizeof(int32_t);
            case ColumnType::INT64:  return sizeof(int64_t);
            case ColumnType::FLOAT:  return sizeof(float);
            case ColumnType::DOUBLE: return sizeof(double);
            case ColumnType::STRING: return sizeof(uint16_t);    // wire format: uint16_t length prefix
            default: throw std::runtime_error("Unknown column type");
        }
    }

    template<size_t candidate, typename ...T>
    void setTupleValue(std::tuple<T...>& tuple, size_t index, const ValueType& value) {
        if constexpr(candidate >= sizeof...(T)) {
            throw std::out_of_range("Index out of range");
        } else {
            if(candidate == index) {
                using TargetType = std::tuple_element_t<candidate, std::tuple<T...>>;
                if (std::holds_alternative<TargetType>(value)) {
                    std::get<candidate>(tuple) = std::get<TargetType>(value);
                } else {
                    throw std::runtime_error("Type mismatch in setTupleValue");
                }
            } else {
                setTupleValue<candidate + 1, T...>(tuple, index, value);
            }
        }
    }

    template<size_t candidate, typename ...T>
    std::variant<T...> getTupleValue(const std::tuple<T...>& tuple, size_t index) {
        if constexpr(candidate >= sizeof...(T)) {
            throw std::out_of_range("Index out of range");
        } else {
            if(candidate == index) {
                return std::get<candidate>(tuple);
            } else {
                return getTupleValue<candidate + 1, T...>(tuple, index);
            }
        }
    } 

    // convertValueType removed — zero callers in codebase (dead code since 2026-02-25 review).
    // Retrievable from git history if ever needed.

    template<typename T>
    inline T unalignedRead(const void *src) {
        static_assert(std::is_trivially_copyable_v<T>, "unalignedRead requires trivially copyable type");
        std::array<std::byte, sizeof(T)> raw{};
        std::memcpy(raw.data(), src, sizeof(T));
        return std::bit_cast<T>(raw);
    }

    template<typename T>
    inline void unalignedWrite(void *dst, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>, "unalignedWrite requires trivially copyable type");
        const auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
        std::memcpy(dst, raw.data(), sizeof(T));
    }

    namespace detail {
        // Validation helper: allows templates to check if type is std::variant
        template<typename T> struct is_variant : std::false_type {};
        template<typename... Args> struct is_variant<std::variant<Args...>> : std::true_type {};

        template<typename T>
        inline constexpr bool is_variant_v = is_variant<T>::value;

        // Validation helper: Checks if T is an alternative in std::variant<Types...>
        template <typename T, typename Variant> struct is_in_variant;

        template <typename T, typename... Ts>
        struct is_in_variant<T, std::variant<Ts...>> : std::disjunction<std::is_same<T, Ts>...> {};

        template <typename T, typename Variant>
        constexpr bool is_in_variant_v = is_in_variant<T, Variant>::value;

        // Helper to check if a type is supported by BCSV (primitive types only, no string)
        template<typename T>
        struct is_primitive : std::false_type {};

        template<> struct is_primitive<bool>     : std::true_type {};
        template<> struct is_primitive<int8_t>   : std::true_type {};
        template<> struct is_primitive<int16_t>  : std::true_type {};
        template<> struct is_primitive<int32_t>  : std::true_type {};
        template<> struct is_primitive<int64_t>  : std::true_type {};
        template<> struct is_primitive<uint8_t>  : std::true_type {};
        template<> struct is_primitive<uint16_t> : std::true_type {};
        template<> struct is_primitive<uint32_t> : std::true_type {};
        template<> struct is_primitive<uint64_t> : std::true_type {};
        template<> struct is_primitive<float>    : std::true_type {};
        template<> struct is_primitive<double>   : std::true_type {};

        template<typename T>
        inline constexpr bool is_primitive_v = is_primitive<T>::value;

        // Helper to check if a type is a string-like type
        template<typename T>
        struct is_string_like : std::false_type {};

        template<> struct is_string_like<std::string> : std::true_type {};
        template<> struct is_string_like<std::string_view> : std::true_type {};
        //template<> struct is_string_like<const char*> : std::true_type {};

        template<typename T>
        inline constexpr bool is_string_like_v = is_string_like<T>::value;

        // C++20 Concept: Types that can be assigned to BCSV columns
        // Must be defined AFTER the helper traits it uses
        template<typename T>
        concept BcsvAssignable = 
            is_primitive_v<std::decay_t<T>> ||
            is_string_like_v<std::decay_t<T>> ||
            (std::is_convertible_v<std::decay_t<T>, bool> && !std::is_arithmetic_v<std::decay_t<T>>);  // For std::_Bit_reference
    }    

} // namespace bcsv