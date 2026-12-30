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
 * @file cli_common.h
 * @brief Shared utilities for BCSV CLI tools
 *
 * Provides standardised helpers used across all CLI tools:
 *   - columnTypeStr()           — ColumnType → human-readable string
 *   - formatBytes()             — byte count → "1.23 MB" / "456 KB" / "789 bytes"
 *   - encodingDescription()     — row/file codec + level → summary string
 *   - printLayoutSummary()      — tabular layout dump to any ostream
 *   - resolveCodecFlags()       — file codec string → FileFlags + compression level
 *   - printMetadata(), copyMetadata() — header and footer metadata of a file
 *   - writeViaTemp()            — write beside the target, then rename
 *   - VALID_FILE_CODECS / VALID_ROW_CODECS — canonical string lists
 *
 * Tools opt-in to specific helpers via ordinary #include.
 */

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>   // mkstemp (POSIX), std::stod
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <bcsv/bcsv.h>

#ifdef __has_include
#  if __has_include(<unistd.h>)
#    include <sys/stat.h>  // stat, fchmod, umask
#    include <unistd.h>
#    define BCSV_CLI_HAS_MKSTEMP 1
#  endif
#endif

#ifndef BCSV_CLI_HAS_MKSTEMP
#  include <io.h>  // Windows/MSVC: _mktemp_s
#endif

namespace bcsv_cli {

// ── Canonical codec string constants ───────────────────────────────

inline constexpr const char* VALID_FILE_CODECS[] = {
    "packet_lz4_batch", "packet_zstd_batch", "packet_lz4", "packet", "stream_lz4", "stream"
};

inline constexpr const char* VALID_ROW_CODECS[] = {
    "delta", "delta_sparse", "zoh", "flat"
};

inline constexpr const char* DEFAULT_FILE_CODEC = "packet_lz4_batch";
inline constexpr const char* DEFAULT_ROW_CODEC  = "delta";

// ── Small shared string helpers ────────────────────────────────────

/// Trim ASCII whitespace from both ends (in place).
inline void trimAscii(std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    s = s.substr(a, b - a);
}

/// Split on commas (no quoting/escaping — the SPEC/range grammars have none).
inline std::vector<std::string> splitOnComma(const std::string& s) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    return parts;
}

/// CLI11 ->check() validator shared by every tool with a --tolerance option.
inline std::string validateToleranceArg(const std::string& s) {
    try {
        size_t pos = 0;
        double v   = std::stod(s, &pos);
        if (pos != s.size())
            return "--tolerance requires a numeric argument, got '" + s + "'";
        if (!std::isfinite(v) || v < 0.0)
            return "--tolerance must be a finite non-negative number";
        return {};
    } catch (...) {
        return "--tolerance requires a numeric argument, got '" + s + "'";
    }
}

// ── Version / program identity ─────────────────────────────────────

/// Derive a clean tool name from argv[0]: strips the directory prefix
/// and a trailing ".exe" (Windows), e.g. "C:\bin\bcsvHead.exe" → "bcsvHead".
inline std::string programName(const char* argv0) {
    std::string name = (argv0 && *argv0) ? argv0 : "bcsv";
    // Strip directory (handle both '/' and '\\').
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string::npos)
        name = name.substr(slash + 1);
    // Strip a trailing ".exe" (case-insensitive).
    if (name.size() > 4) {
        std::string ext = name.substr(name.size() - 4);
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".exe")
            name = name.substr(0, name.size() - 4);
    }
    return name;
}

/// One-line identity string, e.g. "bcsvHead (BCSV 1.5.1)".
inline std::string versionTag(const std::string& tool) {
    return tool + " (BCSV " + bcsv::getVersion() + ")";
}

/// Print the full --version block to `os`.
inline void printVersion(const std::string& tool, std::ostream& os = std::cout) {
    os << versionTag(tool) << "\n"
       << "Binary-CSV command-line tools\n"
       << "Copyright (c) 2025-2026 Tobias Weber\n"
       << "License: MIT\n";
}

// ── columnTypeStr ──────────────────────────────────────────────────

/// Convert ColumnType to human-readable string.
inline std::string columnTypeStr(bcsv::ColumnType type) {
    return type == bcsv::ColumnType::VOID ? "unknown" : std::string(bcsv::toString(type));
}

// ── formatBytes ────────────────────────────────────────────────────

/// Format a byte count as human-readable string.
inline std::string formatBytes(uintmax_t bytes) {
    std::ostringstream oss;
    if (bytes >= 1024 * 1024) {
        oss << std::fixed << std::setprecision(2)
            << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MB";
    } else if (bytes >= 1024) {
        oss << std::fixed << std::setprecision(2)
            << (static_cast<double>(bytes) / 1024.0) << " KB";
    } else {
        oss << bytes << " bytes";
    }
    return oss.str();
}

// ── printLayoutSummary ─────────────────────────────────────────────

/// Print vertical layout table: type histogram + full column listing.
inline void printLayoutSummary(const std::string& label,
                               const bcsv::Layout& layout,
                               std::ostream& os = std::cerr) {
    const size_t n = layout.columnCount();
    if (n == 0) {
        os << label << ": (empty)\n";
        return;
    }

    // Build type histogram
    std::map<std::string, size_t> type_counts;
    size_t max_name_len = 4;   // minimum width for "Name" header
    size_t max_type_len = 4;   // minimum width for "Type" header
    for (size_t i = 0; i < n; ++i) {
        const std::string name = layout.columnName(i);
        const std::string type = columnTypeStr(layout.columnType(i));
        type_counts[type]++;
        if (name.size() > max_name_len) max_name_len = name.size();
        if (type.size() > max_type_len) max_type_len = type.size();
    }

    // Type histogram line
    os << label << " (" << n << " columns)  [ ";
    bool first = true;
    for (const auto& [tname, cnt] : type_counts) {
        if (!first) os << ", ";
        os << cnt << "x" << tname;
        first = false;
    }
    os << " ]\n";

    // Column index width
    size_t idx_width = 1;
    for (size_t v = n - 1; v >= 10; v /= 10) ++idx_width;
    if (idx_width < 3) idx_width = 3;

    // Table header
    os << "  " << std::right << std::setw(static_cast<int>(idx_width)) << "Idx"
       << "  " << std::left  << std::setw(static_cast<int>(max_name_len)) << "Name"
       << "  " << std::left  << std::setw(static_cast<int>(max_type_len)) << "Type"
       << "\n";

    // Separator
    os << "  " << std::string(idx_width, '-')
       << "  " << std::string(max_name_len, '-')
       << "  " << std::string(max_type_len, '-')
       << "\n";

    // Column rows
    for (size_t i = 0; i < n; ++i) {
        os << "  " << std::right << std::setw(static_cast<int>(idx_width)) << i
           << "  " << std::left  << std::setw(static_cast<int>(max_name_len)) << layout.columnName(i)
           << "  " << std::left  << std::setw(static_cast<int>(max_type_len)) << columnTypeStr(layout.columnType(i))
           << "\n";
    }
}

// ── Codec mapping ─────────────────────────────────────────────────

/// Result of parsing file-codec settings into FileFlags + compression level.
struct FileCodecSettings {
    bcsv::FileFlags flags       = bcsv::FileFlags::NONE;
    size_t          comp_level  = bcsv::DEFAULT_COMPRESSION_LEVEL;
};

/// Map (file_codec string, user compression_level) → FileFlags + effective comp_level.
/// The flag of the row codec is not among them: the writer sets it.
inline FileCodecSettings resolveCodecFlags(const std::string& file_codec,
                                           size_t compression_level) {
    FileCodecSettings s;

    const bool has_zstd  = (file_codec == "packet_zstd_batch");
    const bool has_batch = (file_codec == "packet_lz4_batch" || has_zstd);
    const bool compressed = (has_batch ||
                            file_codec == "packet_lz4" ||
                            file_codec == "stream_lz4");
    const bool is_stream = (file_codec == "stream_lz4" ||
                            file_codec == "stream");

    if (has_batch) {
#ifdef BCSV_HAS_BATCH_CODEC
        s.flags = s.flags | bcsv::FileFlags::BATCH_COMPRESS;
#else
        throw std::runtime_error(
            "Batch codec not available (BCSV_ENABLE_BATCH_CODEC=OFF). "
            "Use --file-codec packet_lz4 instead.");
#endif
    }
    if (has_zstd)
        s.flags = s.flags | bcsv::FileFlags::ZSTD_COMPRESS;
    if (is_stream)
        s.flags = s.flags | bcsv::FileFlags::STREAM_MODE;

    s.comp_level = compressed ? compression_level : 0;
    return s;
}

/// Build a short encoding description string for summary output.
inline std::string encodingDescription(const std::string& row_codec,
                                       const std::string& file_codec,
                                       size_t compression_level) {
    return row_codec + " + " + file_codec
         + " (level " + std::to_string(compression_level) + ")";
}

/// Reverse-map FileFlags + compression level back to human-readable codec names.
struct CodecNames {
    std::string row_codec;
    std::string file_codec;
};

inline CodecNames codecNamesFromFlags(bcsv::FileFlags flags, uint8_t comp_level) {
    CodecNames names;

    switch (bcsv::resolveRowCodecId(flags)) {
        case bcsv::RowCodecId::FLAT001:  names.row_codec = "flat"; break;
        case bcsv::RowCodecId::ZOH001:   names.row_codec = "zoh"; break;
        case bcsv::RowCodecId::DELTA002: names.row_codec = "delta"; break;
        case bcsv::RowCodecId::DELTA003: names.row_codec = "delta_sparse"; break;
    }

    // File codec — mirrors resolveFileCodecId() logic
    const bool stream    = (flags & bcsv::FileFlags::STREAM_MODE) != bcsv::FileFlags::NONE;
    const bool batch     = (flags & bcsv::FileFlags::BATCH_COMPRESS) != bcsv::FileFlags::NONE;
    const bool compressed = comp_level > 0;

    if (stream) {
        names.file_codec = compressed ? "stream_lz4" : "stream";
    } else if (batch && compressed) {
        const bool zstd = (flags & bcsv::FileFlags::ZSTD_COMPRESS) != bcsv::FileFlags::NONE;
        names.file_codec = zstd ? "packet_zstd_batch" : "packet_lz4_batch";
    } else {
        names.file_codec = compressed ? "packet_lz4" : "packet";
    }

    return names;
}

// ── Writer dispatch helper ────────────────────────────────────────

/// Open the appropriate Writer type based on the row_codec
/// string and call `action(writer)`.  The caller provides a generic
/// lambda that works with any Writer type (via auto&).
///
/// Usage:
///     bcsv_cli::withWriter(layout, row_codec, [&](auto& writer) {
///         writer.open(path, overwrite, comp_level, block_kb, flags);
///         // … write loop …
///         writer.close();
///     });
template<typename LayoutType, typename Action>
void withWriter(const LayoutType& layout,
                const std::string& row_codec,
                Action&& action) {
    if (row_codec == "delta") {
        bcsv::WriterDelta<LayoutType> writer(layout);
        action(writer);
    } else if (row_codec == "delta_sparse") {
        bcsv::WriterDeltaSparse<LayoutType> writer(layout);
        action(writer);
    } else if (row_codec == "zoh") {
        bcsv::WriterZoH<LayoutType> writer(layout);
        action(writer);
    } else {
        bcsv::WriterFlat<LayoutType> writer(layout);
        action(writer);
    }
}

// ── Index range parsing ───────────────────────────────────────────

/// A set of sorted, merged, inclusive index ranges (e.g. columns or rows).
struct IndexRangeSet {
    std::vector<std::pair<size_t, size_t>> ranges; // sorted, non-overlapping

    /// Returns true if `idx` falls within at least one range.
    /// Empty ranges → match-all (no user scope requested).
    bool contains(size_t idx) const noexcept {
        if (ranges.empty())
            return true;
        for (const auto& [lo, hi] : ranges)
            if (idx >= lo && idx <= hi)
                return true;
        return false;
    }

    /// Returns true if a non-empty user scope was provided.
    bool active() const noexcept { return !ranges.empty(); }

    /// Materialise the selected indices in ascending order.
    /// Empty ranges (no scope) → all indices [0, total).
    /// Ranges are pre-sorted and merged, so the result is ascending and unique.
    std::vector<size_t> toIndices(size_t total) const {
        std::vector<size_t> out;
        if (ranges.empty()) {
            out.reserve(total);
            for (size_t i = 0; i < total; ++i)
                out.push_back(i);
            return out;
        }
        for (const auto& [lo, hi] : ranges)
            for (size_t i = lo; i <= hi; ++i)
                out.push_back(i);
        return out;
    }
};

/** Parse "0:99,200:-10,3" → sorted, merged, inclusive ranges.
 * Single values ("3") expand to a one-element range. Negative indices
 * count from the end (`idx + total`). Open ends (":5", "2:") default to
 * 0 / total-1. Empty spec or total == 0 → empty ranges (match-all).
 * Throws std::runtime_error if a spec is given but no ranges are valid
 * or an index is out of bounds. */
inline IndexRangeSet parseIndexRanges(const std::string& spec, size_t total) {
    IndexRangeSet r;
    bool          specified = !spec.empty();
    if (!specified || total == 0)
        return r;

    // Strict index parse: the whole token must be a (possibly negative)
    // integer. std::stoll's junk tolerance silently turned typos like '1+2'
    // or '5-' into index 1 / 5 — a data-shaping tool must error instead.
    auto parseIndex = [&spec](const std::string& tok) -> int64_t {
        int64_t v = 0;
        auto [p, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), v);
        if (ec != std::errc{} || p != tok.data() + tok.size())
            throw std::runtime_error("Invalid index '" + tok + "' in '" + spec +
                                     "' (ranges use ':', e.g. '5:10')");
        return v;
    };

    std::vector<std::string> parts = splitOnComma(spec);

    for (auto& p : parts) {
        auto p0 = p;
        trimAscii(p0);
        if (p0.empty())
            continue;

        int64_t lo, hi;
        auto    colon = p0.find(':');
        if (colon == std::string::npos) {
            lo = hi = parseIndex(p0);
        } else {
            std::string ls = p0.substr(0, colon);
            std::string hs = p0.substr(colon + 1);
            lo             = ls.empty() ? 0 : parseIndex(ls);
            hi             = hs.empty() ? static_cast<int64_t>(total) - 1 : parseIndex(hs);
        }

        if (lo < 0)
            lo += static_cast<int64_t>(total);
        if (hi < 0)
            hi += static_cast<int64_t>(total);

        if (lo < 0 || lo > hi || hi >= static_cast<int64_t>(total)) {
            throw std::runtime_error("Range [" + std::to_string(lo) + ":" + std::to_string(hi) +
                                     "] is out of bounds (0-" + std::to_string(total - 1) + ")");
        }
        r.ranges.emplace_back(static_cast<size_t>(lo), static_cast<size_t>(hi));
    }

    if (r.ranges.empty()) {
        throw std::runtime_error("No valid " + std::string(specified && parts.size() > 1 ? "range elements" : "ranges") +
                                 " found for spec '" + spec + "'");
    }

    std::sort(r.ranges.begin(), r.ranges.end());
    {
        std::vector<std::pair<size_t, size_t>> merged;
        for (auto& el : r.ranges) {
            if (merged.empty())
                merged.push_back(el);
            else if (el.first <= merged.back().second + 1)
                merged.back().second = std::max(merged.back().second, el.second);
            else
                merged.push_back(el);
        }
        r.ranges = std::move(merged);
    }
    return r;
}

/** Streaming variant of parseIndexRanges for inputs whose total count is not
 * known up front (e.g. CSV data rows). Negative indices are rejected with a
 * clear message; an open upper end ("100:") extends to SIZE_MAX. */
inline IndexRangeSet parseIndexRangesUnbounded(const std::string& spec) {
    // Negatives count from the end, which is meaningless while streaming —
    // reject them up front by spec text (the range grammar has no other
    // legitimate use for '-'). Mention the ':' syntax too: '5-10' is the
    // most common typo for '5:10' and would otherwise get a confusing
    // negative-index complaint.
    if (spec.find('-') != std::string::npos)
        throw std::runtime_error("'" + spec + "': negative indices (counting from the end) "
                                 "are not supported here because the total count is unknown "
                                 "while streaming — and note ranges use ':' (e.g. '5:10'), "
                                 "not '-'");
    constexpr size_t UNBOUNDED = std::numeric_limits<int64_t>::max();
    IndexRangeSet    r = parseIndexRanges(spec, UNBOUNDED);
    // Open upper ends were folded to UNBOUNDED-1; widen them to SIZE_MAX.
    for (auto& [lo, hi] : r.ranges)
        if (hi >= UNBOUNDED - 1)
            hi = std::numeric_limits<size_t>::max();
    return r;
}

/// Monotone membership cursor over an IndexRangeSet: contains(idx) must be
/// called with non-decreasing idx and is O(1) amortised (plain
/// IndexRangeSet::contains is O(#ranges) per call). exhausted(idx) tells a
/// streaming caller it is past the last selected index and may stop reading.
struct IndexRangeCursor {
    const IndexRangeSet& set;
    size_t               pos = 0;   // current range index

    explicit IndexRangeCursor(const IndexRangeSet& s) : set(s) {}

    bool contains(size_t idx) noexcept {
        if (set.ranges.empty())
            return true;   // no scope → match-all
        while (pos < set.ranges.size() && idx > set.ranges[pos].second)
            ++pos;
        return pos < set.ranges.size() &&
               idx >= set.ranges[pos].first && idx <= set.ranges[pos].second;
    }

    bool exhausted(size_t idx) const noexcept {
        if (set.ranges.empty())
            return false;
        return idx > set.ranges.back().second;
    }
};

// ── JSON string escaping ──────────────────────────────────────────

/// Escape a string as a JSON string literal (including the surrounding quotes).
inline std::string jsonStr(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {   // not allowed as it is
                    out += "\\u00";
                    out += "01"[c >> 4];
                    out += "0123456789abcdef"[c & 15];
                } else {
                    out += c;
                }
                break;
        }
    }
    out += '"';
    return out;
}

// ── Header and footer ─────────────────────────────────────────────

/// Creation time of a file header as text.
inline std::string formatTimestamp(uint64_t epoch) {
    if (epoch == 0) return "(not set)";
    constexpr uint64_t YEAR_10000 = 253402300800;   // more is no date: another unit, or damage
    if (epoch >= YEAR_10000) return std::to_string(epoch) + " (out of range)";
    const std::chrono::sys_seconds tp{std::chrono::seconds{epoch}};
    auto dp = std::chrono::floor<std::chrono::days>(tp);
    std::chrono::year_month_day ymd{dp};
    std::chrono::hh_mm_ss hms{tp - dp};
    std::ostringstream ss;
    ss << std::setfill('0')
       << static_cast<int>(ymd.year()) << '-'
       << std::setw(2) << static_cast<unsigned>(ymd.month()) << '-'
       << std::setw(2) << static_cast<unsigned>(ymd.day()) << ' '
       << std::setw(2) << hms.hours().count() << ':'
       << std::setw(2) << hms.minutes().count() << ':'
       << std::setw(2) << hms.seconds().count() << " UTC";
    return ss.str();
}

/// Sizes of the header and the footer in words. `footer` is nullptr without a valid one.
inline std::string sectionSummary(const std::string& path, const bcsv::Reader<bcsv::Layout>& reader,
                                  const bcsv::FileFooter* footer) {
    const bcsv::FileHeader& header = reader.fileHeader();
    std::string text = "header " + std::to_string(header.headerSize()) + " bytes";
    if (header.getMagic() == bcsv::BCSV_MAGIC_1_6) {
        // Fixed part, names and types (plain or a section), metadata, checksum
        const bool packed = header.hasFlag(bcsv::FileFlags::SCHEMA_SECTION);
        size_t schema = 0;
        if (packed) {
            uint32_t stored = 0;   // at byte 8 of the section, which follows the fixed part
            std::ifstream is(path, std::ios::binary);
            is.seekg(bcsv::FileHeader::FIXED_HEADER_SIZE + 8);
            is.read(reinterpret_cast<char*>(&stored), sizeof(stored));
            schema = bcsv::SectionHead::SIZE + stored + bcsv::SectionHead::CHECKSUM_SIZE;
        } else {
            for (size_t i = 0; i < reader.layout().columnCount(); ++i)
                schema += 3 + reader.layout().columnName(i).size();
        }
        text += " (schema " + std::to_string(schema) + (packed ? " compressed" : "");
        if (header.hasFlag(bcsv::FileFlags::HEADER_METADATA))
            text += ", metadata " + std::to_string(header.headerSize() - schema - 4 -
                                                   bcsv::FileHeader::FIXED_HEADER_SIZE);
        text += ")";
    }
    if (!footer) return text + ", no footer";
    text += ", footer " + std::to_string(footer->encodedSize()) + " bytes";
    if (!footer->metadataSection().empty())
        text += " (metadata " + std::to_string(footer->metadataSection().size()) + ")";
    return text;
}

// ── Damaged files ─────────────────────────────────────────────────

/// Whether the file ends with a footer that does not verify. That is damage,
/// unlike a footer that is missing or cut off (an interrupted file).
inline bool footerIsDamaged(const std::string& path) {
    std::ifstream is(path, std::ios::binary);
    uint32_t magic = 0;   // of the last part of a footer
    is.seekg(-static_cast<std::streamoff>(sizeof(bcsv::FileFooter::ConstSection)), std::ios::end);
    is.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    return is && magic == bcsv::FOOTER_EIDX_MAGIC && !bcsv::FileFooter().read(is);
}

/// For the tools that read a file: damage is an error, also where the rows look fine.
inline void requireIntactFooter(const std::string& path) {
    if (footerIsDamaged(path))
        throw std::runtime_error("Damaged file footer in " + path +
                                 ": it does not match its checksum (bcsvRepair writes a new one)");
}

// ── Metadata ──────────────────────────────────────────────────────

/// A metadata value as JSON text. Bytes are hex; JSON metadata is stored unchecked,
/// so it is a string here.
inline std::string metadataValue(const bcsv::MetadataValue& value) {
    std::ostringstream os;
    os << std::boolalpha << std::setprecision(std::numeric_limits<double>::max_digits10);
    std::visit([&os](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) os << "null";
        else if constexpr (std::is_same_v<T, std::string>) os << jsonStr(v);
        else if constexpr (std::is_same_v<T, bcsv::Json>) os << jsonStr(v.text);
        else if constexpr (std::is_same_v<T, std::vector<std::byte>>) {
            os << '"' << std::hex << std::setfill('0');
            for (std::byte b : v) os << std::setw(2) << std::to_integer<int>(b);
            os << '"';
        } else if constexpr (std::is_same_v<T, double>) {
            const char* quote = std::isfinite(v) ? "" : "\"";
            os << quote << v << quote;
        } else os << v;   // bool and integers
    }, value);
    return os.str();
}

/// The type of a metadata value, by the index of the variant.
inline const char* metadataType(const bcsv::MetadataValue& value) {
    static constexpr const char* NAMES[] = {"null", "bool", "int64", "uint64",
                                            "double", "string", "json", "bytes"};
    return NAMES[value.index()];
}

/// One line per pair: "  key (type) = value". Nothing is printed for no pairs.
inline void printMetadata(std::ostream& os, const char* label, const bcsv::Metadata& metadata) {
    if (!metadata.empty()) os << label << ":\n";
    for (const auto& [key, value] : metadata) {
        const std::string quoted = jsonStr(key);   // no control characters on the terminal
        os << "  " << quoted.substr(1, quoted.size() - 2) << " (" << metadataType(value)
           << ") = " << metadataValue(value) << "\n";
    }
}

/// {"key": {"type": "double", "value": 1.5}, ...}
inline std::string metadataJson(const bcsv::Metadata& metadata) {
    std::string out;
    for (const auto& [key, value] : metadata)
        out += (out.empty() ? "" : ", ") + jsonStr(key) + ": {\"type\": \"" + metadataType(value) +
               "\", \"value\": " + metadataValue(value) + "}";
    return "{" + out + "}";
}

/// What differs between the header and footer metadata of two files, one line per key.
inline std::vector<std::string> metadataDifferences(const bcsv::Reader<bcsv::Layout>& a,
                                                    const bcsv::Reader<bcsv::Layout>& b) {
    std::vector<std::string> out;
    const auto compare = [&out](const char* part, const bcsv::Metadata& ma, const bcsv::Metadata& mb) {
        std::map<std::string, std::string> of_a, of_b;
        // As text, not by operator==: a NaN equals itself then.
        for (const auto& [key, value] : ma) of_a[key] = metadataType(value) + metadataValue(value);
        for (const auto& [key, value] : mb) of_b[key] = metadataType(value) + metadataValue(value);
        for (const auto& [key, text] : of_b) of_a.try_emplace(key);
        for (const auto& [key, text] : of_a)
            if (of_b[key] != text)
                out.push_back(std::string(part) + " metadata differs: " + jsonStr(key));
    };
    compare("header", a.headerMetadata(), b.headerMetadata());
    compare("footer", a.footerMetadata(), b.footerMetadata());
    return out;
}

/// Give `writer`, before open(), the metadata of the file that `reader` has open. Output column k
/// gets the attributes of source column sources[k], or none for SIZE_MAX. The attribute `drop`
/// is left out. Without a footer in the output (stream mode), its pairs go into the header.
template<typename Writer>
void copyMetadata(const bcsv::Reader<bcsv::Layout>& reader, Writer& writer,
                  std::span<const size_t> sources, bool stream = false, const char* drop = nullptr) {
    bcsv::Metadata header = reader.headerMetadata().selectColumns(sources);
    bcsv::Metadata footer = reader.footerMetadata().selectColumns(sources);
    for (size_t k = 0; drop && k < sources.size(); ++k)
        footer.erase("bcsv.col." + std::to_string(k) + "." + drop);
    for (const auto& [key, value] : footer) {
        if (stream) header.set(key, value);
        else header.erase(key);   // in both only in foreign files: the footer wins
    }
    writer.setMetadata(std::move(header));
    if (!stream) writer.setFooterMetadata(std::move(footer));
}

// ── Type-name parsing (canonical names + aliases) ─────────────────

/// Parse a type name (canonical or alias, case-insensitive) into a ColumnType.
/// `allow_void` permits the literal "void" (for positional-list slots that must
/// cover an already-VOID column); otherwise VOID is rejected as non-castable.
/// Throws std::runtime_error on an empty or unknown name.
inline bcsv::ColumnType parseColumnType(std::string s, bool allow_void = false) {
    // trim
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    s = s.substr(a, b - a);
    // lower-case
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (s.empty())
        throw std::runtime_error("Empty type name");

    if (s == "void") {
        if (allow_void)
            return bcsv::ColumnType::VOID;
        throw std::runtime_error("'void' is not a castable type");
    }

    static const std::map<std::string, bcsv::ColumnType> ALIASES = {
        {"bool", bcsv::ColumnType::BOOL},     {"b", bcsv::ColumnType::BOOL},
        {"int8", bcsv::ColumnType::INT8},     {"i8", bcsv::ColumnType::INT8},   {"sbyte", bcsv::ColumnType::INT8},
        {"int16", bcsv::ColumnType::INT16},   {"i16", bcsv::ColumnType::INT16}, {"short", bcsv::ColumnType::INT16},
        {"int32", bcsv::ColumnType::INT32},   {"i32", bcsv::ColumnType::INT32}, {"int", bcsv::ColumnType::INT32},
        {"int64", bcsv::ColumnType::INT64},   {"i64", bcsv::ColumnType::INT64}, {"long", bcsv::ColumnType::INT64},
        {"uint8", bcsv::ColumnType::UINT8},   {"ui8", bcsv::ColumnType::UINT8}, {"u8", bcsv::ColumnType::UINT8},
        {"uchar", bcsv::ColumnType::UINT8},   {"char", bcsv::ColumnType::UINT8}, {"ch", bcsv::ColumnType::UINT8}, {"byte", bcsv::ColumnType::UINT8},
        {"uint16", bcsv::ColumnType::UINT16}, {"ui16", bcsv::ColumnType::UINT16}, {"u16", bcsv::ColumnType::UINT16}, {"ushort", bcsv::ColumnType::UINT16},
        {"uint32", bcsv::ColumnType::UINT32}, {"ui32", bcsv::ColumnType::UINT32}, {"u32", bcsv::ColumnType::UINT32}, {"uint", bcsv::ColumnType::UINT32},
        {"uint64", bcsv::ColumnType::UINT64}, {"ui64", bcsv::ColumnType::UINT64}, {"u64", bcsv::ColumnType::UINT64}, {"ulong", bcsv::ColumnType::UINT64},
        {"float", bcsv::ColumnType::FLOAT},   {"f", bcsv::ColumnType::FLOAT}, {"f32", bcsv::ColumnType::FLOAT}, {"single", bcsv::ColumnType::FLOAT},
        {"double", bcsv::ColumnType::DOUBLE}, {"d", bcsv::ColumnType::DOUBLE}, {"f64", bcsv::ColumnType::DOUBLE},
        {"float16", bcsv::ColumnType::FLOAT16}, {"f16", bcsv::ColumnType::FLOAT16}, {"half", bcsv::ColumnType::FLOAT16},
        {"float8_e4m3", bcsv::ColumnType::FLOAT8_E4M3}, {"float8_e5m2", bcsv::ColumnType::FLOAT8_E5M2},
        {"string", bcsv::ColumnType::STRING}, {"str", bcsv::ColumnType::STRING}, {"s", bcsv::ColumnType::STRING},
    };
    auto it = ALIASES.find(s);
    if (it != ALIASES.end())
        return it->second;

    throw std::runtime_error(
        "Unknown type '" + s + "'. Valid: bool int8 int16 int32 int64 "
        "uint8 uint16 uint32 uint64 float double string float16 float8_e4m3 float8_e5m2 "
        "(aliases: i8..i64, ui8..ui64/u8..u64, b, ch/char/byte, f/f32, d/f64, f16/half, "
        "str/s, int=int32, long=int64, uint=uint32, short, ushort, ulong)");
}

// ── Crash-safe output: temp sibling for atomic rename ─────────────

/// Create an empty temp file next to `target` (same directory, so the final
/// rename stays on one filesystem) and return its path. Callers write into the
/// temp file, then fs::rename() it over `target`; on failure they remove it.
inline std::filesystem::path makeTempSibling(const std::filesystem::path& target,
                                             const std::string&           prefix) {
    const std::filesystem::path dir  = target.parent_path();
    std::string                 tmpl = (dir / (prefix + "_XXXXXX")).string();
#ifdef BCSV_CLI_HAS_MKSTEMP
    int fd = mkstemp(tmpl.data());   // POSIX: creates + opens atomically
    if (fd == -1)
        throw std::runtime_error("Cannot create temp file in " +
                                 (dir.empty() ? std::string(".") : dir.string()));
    // mkstemp() makes a private file. Give it the mode of the file that it will
    // replace, else that of any new file.
    const mode_t mask = ::umask(0);
    ::umask(mask);
    struct stat old {};
    (void)::fchmod(fd, ::stat(target.c_str(), &old) == 0 ? (old.st_mode & 0777) | S_IWUSR
                                                         : 0666 & ~mask);
    ::close(fd);  // writers overwrite via writer.open(..., true)
#else
    if (_mktemp_s(tmpl.data(), tmpl.size() + 1) != 0)  // Windows: name only (minor TOCTOU)
        throw std::runtime_error("Cannot create temp file name in " +
                                 (dir.empty() ? std::string(".") : dir.string()));
#endif
    return std::filesystem::path(tmpl);
}

/// Let write(temp_path) create a file beside `target`, then rename it over
/// `target`. If it throws, the temp file is removed and `target` stays as it was.
template<typename Write>
void writeViaTemp(const std::filesystem::path& target, const std::string& prefix,
                  Write&& write) {
    const std::filesystem::path tmp = makeTempSibling(target, prefix);
    try {
        write(tmp);
        std::filesystem::rename(tmp, target);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        throw;
    }
}

} // namespace bcsv_cli

