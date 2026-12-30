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
 * @file validation.h
 * @brief Shared validation utilities for BCSV tools, benchmarks, and tests
 *
 * Provides cell-by-cell row comparison with optional float tolerance,
 * mismatch tracking, and human-readable / JSON reporting.
 *
 * benchmark/compare_versions.py compiles this file with the headers of older releases too,
 * so it may only use what they have.
 */

#include <bcsv/bcsv.h>

#include <cmath>
#include <cstddef>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace bcsv_validation {

struct ValidationMismatch {
    size_t      row;
    size_t      col;
    std::string expected;
    std::string actual;
    std::string type;
};

/// The text of a cell in reports.
inline std::string stringifyCell(const bcsv::Row& row, size_t col) {
    std::ostringstream ss;
    row.visitConst(col, [&](size_t, const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, int8_t> || std::is_same_v<T, uint8_t>) ss << static_cast<int>(v);
        else if constexpr (std::is_same_v<T, bool>)                            ss << (v ? "true" : "false");
        else                                                                   ss << v;
    });
    return ss.str();
}

/// Equal, or at most `tolerance` apart. An infinity equals itself, although inf - inf is NaN.
inline bool equalWithin(double a, double b, double tolerance) {
    return a == b || std::fabs(a - b) <= tolerance;
}

/**
 * @brief Validates that two rows match cell-by-cell with optional float tolerance.
 *
 * Reports the first N mismatches with detailed diagnostic information.
 * Default tolerance is 0.0 (exact match), preserving existing benchmark behaviour.
 */
class RoundTripValidator {
public:
    explicit RoundTripValidator(size_t maxErrors = 10, double floatTol = 0.0)
        : max_errors_(maxErrors), float_tol_(floatTol) {}

    /// Compare a single cell between two rows. Returns true if match.
    bool compareCell(size_t rowIdx, size_t colIdx,
                     const bcsv::Row& expected,
                     const bcsv::Row& actual,
                     const bcsv::Layout& layout)
    {
        bool match = false;
        expected.visitConst(colIdx, [&](size_t, const auto& e) {
            using T = std::decay_t<decltype(e)>;
            const auto& a = actual.get<T>(colIdx);
            match = e == a || (e != e && a != a);   // NaN equals NaN
            if constexpr (!std::is_integral_v<T> && !std::is_same_v<T, std::string>) {
                if (!match && float_tol_ > 0.0)
                    match = equalWithin(static_cast<double>(e), static_cast<double>(a), float_tol_);
            }
        });

        if (!match && mismatches_.size() < max_errors_) {
            recordMismatch(rowIdx, colIdx, layout.columnType(colIdx), expected, actual);
        }
        return match;
    }

    /// Compare all cells of two rows. Returns true if all match.
    bool compareRow(size_t rowIdx,
                    const bcsv::Row& expected,
                    const bcsv::Row& actual,
                    const bcsv::Layout& layout)
    {
        bool all_match = true;
        for (size_t c = 0; c < layout.columnCount(); ++c) {
            if (!compareCell(rowIdx, c, expected, actual, layout))
                all_match = false;
        }
        return all_match;
    }

    bool   passed()     const { return mismatches_.empty(); }
    size_t errorCount() const { return mismatches_.size(); }
    const std::vector<ValidationMismatch>& mismatches() const { return mismatches_; }

    /// Human-readable summary.
    std::string summary() const {
        if (mismatches_.empty()) return "PASSED";
        std::ostringstream ss;
        ss << "FAILED (" << mismatches_.size() << " mismatches)\n";
        for (const auto& m : mismatches_) {
            ss << "  Row " << m.row << " Col " << m.col
               << " [" << m.type << "]: expected=" << m.expected
               << " actual=" << m.actual << "\n";
        }
        return ss.str();
    }

    /// JSON array of mismatches.
    std::string toJson() const {
        std::ostringstream ss;
        ss << "[";
        for (size_t i = 0; i < mismatches_.size(); ++i) {
            const auto& m = mismatches_[i];
            if (i > 0) ss << ",";
            ss << "{\"row\":" << m.row
               << ",\"col\":" << m.col
               << ",\"type\":\"" << m.type << "\""
               << ",\"expected\":\"" << jsonEscape(m.expected) << "\""
               << ",\"actual\":\"" << jsonEscape(m.actual) << "\"}";
        }
        ss << "]";
        return ss.str();
    }

    void reset() { mismatches_.clear(); }

private:
    size_t max_errors_;
    double float_tol_;
    std::vector<ValidationMismatch> mismatches_;

    /// NaN equals NaN, and an infinity itself also with a tolerance.
    bool sameNumber(double a, double b) const {
        return a == b || (std::isnan(a) && std::isnan(b))
            || (float_tol_ > 0.0 && std::fabs(a - b) <= float_tol_);
    }

    void recordMismatch(size_t rowIdx, size_t colIdx, bcsv::ColumnType ct,
                        const bcsv::Row& expected, const bcsv::Row& actual) {
        ValidationMismatch m;
        m.row  = rowIdx;
        m.col  = colIdx;
        m.type = bcsv::toString(ct);

        m.expected = stringifyCell(expected, colIdx);
        m.actual   = stringifyCell(actual, colIdx);
        mismatches_.push_back(std::move(m));
    }

    static std::string jsonEscape(const std::string& s) {
        std::string out;
        out.reserve(s.size());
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
        return out;
    }
};

} // namespace bcsv_validation
