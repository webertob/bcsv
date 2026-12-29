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
 * @file csv_cell.h
 * @brief The one definition of how a CSV cell becomes a typed value.
 *
 * Used by CsvReader and csv2bcsv. Rules for all types except STRING:
 *   - ' ' around the cell is ignored, one pair of quotes is removed, and ' '
 *     inside the quotes is ignored too
 *   - an empty cell is the default value (0 / false) and not an error
 *   - numbers follow std::from_chars (no hex) with an optional leading '+' and must
 *     fill the cell; the first decimal separator counts as '.'
 *   - integers may be spelled as whole decimals ("1.0", "3e2")
 *   - bools are 1, 0, true and false in any case
 * STRING cells keep every character; only quoting is undone.
 */

#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>

#include "definitions.h"
#include "std_charconv_compat.h"

namespace bcsv {

    enum class CellStatus : uint8_t {
        OK,
        EMPTY,         ///< no content: default value
        INEXACT,       ///< rounded to the nearest value: "0.1" as FLOAT, an integer above 2^53 as DOUBLE
        OUT_OF_RANGE,  ///< a number that the type cannot hold: overflow, underflow, "1.5" as an integer, "2" as BOOL
        INVALID        ///< not a number / not a bool
    };

    namespace detail {
        inline std::string_view trimSpaces(std::string_view v) {
            while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
            while (!v.empty() && v.back() == ' ')  v.remove_suffix(1);
            return v;
        }

        inline bool isQuoted(std::string_view v) {
            return v.size() >= 2 && v.front() == '"' && v.back() == '"';
        }

        /// The content of a non-string cell. Doubled quotes stay: they are invalid either way.
        inline std::string_view cellContent(std::string_view cell) {
            cell = trimSpaces(cell);
            return isQuoted(cell) ? trimSpaces(cell.substr(1, cell.size() - 2)) : cell;
        }

        /// A number without its leading '+'. "+", "+-7" and "++7" stay as they are: invalid.
        inline std::string_view withoutPlus(std::string_view cell) {
            if (cell.size() > 1 && cell[0] == '+' && cell[1] != '+' && cell[1] != '-') cell.remove_prefix(1);
            return cell;
        }

        /// `cell` with its first decimal separator replaced by '.'; uses `scratch` only if needed.
        inline std::string_view withDecimalPoint(std::string_view cell, char decimalSeparator, std::string& scratch) {
            if (decimalSeparator == '.') return cell;
            const size_t pos = cell.find(decimalSeparator);
            if (pos == std::string_view::npos) return cell;
            scratch.assign(cell);
            scratch[pos] = '.';
            return scratch;
        }

        /// Undo CSV quoting into `out`, reusing its capacity.
        inline void unquoteCell(std::string_view cell, std::string& out) {
            if (!isQuoted(cell)) {
                out.assign(cell);
                return;
            }
            out.assign(cell.substr(1, cell.size() - 2));
            for (size_t pos = 0; (pos = out.find("\"\"", pos)) != std::string::npos; ++pos) {
                out.erase(pos, 1);
            }
        }

        inline bool isBoolWord(std::string_view cell, std::string_view word) {
            return cell.size() == word.size() &&
                   compat::fallback::startsWithIgnoreCase(cell.data(), cell.data() + cell.size(), word.data());
        }

        /// Is `text`, which parsed as `d`, an integer that a double cannot hold exactly?
        inline bool isRoundedInteger(std::string_view text, double d) {
            if (!(std::fabs(d) >= 9007199254740992.0)) return false;   // 2^53
            if (text.front() == '-') text.remove_prefix(1);
            if (text.find_first_not_of("0123456789") != std::string_view::npos) return false;
            uint64_t u = 0;
            const auto r = std::from_chars(text.data(), text.data() + text.size(), u);
            // Above 64 bits no integer column can hold it either: always reported.
            return r.ec != std::errc{} || std::fabs(d) >= 18446744073709551616.0 ||
                   static_cast<uint64_t>(std::fabs(d)) != u;
        }

        /// The number `d`, written as `text`, as T.
        template<typename T>
        BCSV_ALWAYS_INLINE CellStatus numberFromDouble(std::string_view text, double d, T& out) {
            if constexpr (std::is_integral_v<T>) {
                // Both bounds are exact doubles: lowest() and max() + 1.
                if (!(d >= static_cast<double>(std::numeric_limits<T>::lowest()) &&
                      d < std::ldexp(1.0, std::numeric_limits<T>::digits)) || std::trunc(d) != d) {
                    return CellStatus::OUT_OF_RANGE;
                }
                out = static_cast<T>(d);
                return CellStatus::OK;
            } else {
                out = static_cast<T>(d);
                if (static_cast<double>(out) == d || std::isnan(d)) {
                    return isRoundedInteger(text, d) ? CellStatus::INEXACT : CellStatus::OK;
                }
                // Only FLOAT gets here. Rounding twice (text -> double -> float) can differ
                // from rounding once only half way between two floats or below the normal
                // range; the range itself is that of the direct conversion as well.
                constexpr uint64_t DROPPED_BITS = (uint64_t{1} << 29) - 1;
                constexpr uint64_t HALF_WAY     = uint64_t{1} << 28;
                if ((std::bit_cast<uint64_t>(d) & DROPPED_BITS) == HALF_WAY || std::isinf(out) ||
                    std::fabs(d) < static_cast<double>(std::numeric_limits<float>::min())) [[unlikely]] {
                    out = T{};
                    if (compat::from_chars(text.data(), text.data() + text.size(), out).ec != std::errc{}) {
                        out = T{};
                        return CellStatus::OUT_OF_RANGE;
                    }
                }
                return CellStatus::INEXACT;
            }
        }

        /// A number without spaces and quotes around it. `out` is T{} on entry.
        template<typename T>
        CellStatus parseNumber(std::string_view text, char decimalSeparator, T& out, std::string& scratch) {
            text = withoutPlus(text);
            if constexpr (std::is_integral_v<T>) {
                const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
                if (end == text.data() + text.size()) {
                    return ec == std::errc{} ? CellStatus::OK : CellStatus::OUT_OF_RANGE;
                }
                out = T{};
            }
            text = withDecimalPoint(text, decimalSeparator, scratch);
            double d = 0.0;
            const auto [end, ec] = compat::from_chars(text.data(), text.data() + text.size(), d);
            if (end != text.data() + text.size()) return CellStatus::INVALID;
            if (ec != std::errc{}) return CellStatus::OUT_OF_RANGE;
            return numberFromDouble(text, d, out);
        }

        /// All rules for non-string cells; parseCell() has a shortcut for the usual spellings.
        template<typename T>
        BCSV_NOINLINE CellStatus parseAnyCell(std::string_view cell, char decimalSeparator, T& out, std::string& scratch) {
            out = T{};
            cell = cellContent(cell);
            if (cell.empty()) return CellStatus::EMPTY;
            if constexpr (std::is_same_v<T, bool>) {
                out = cell == "1" || isBoolWord(cell, "true");
                if (out || cell == "0" || isBoolWord(cell, "false")) return CellStatus::OK;
                double number = 0.0;
                return parseNumber(cell, decimalSeparator, number, scratch) == CellStatus::INVALID
                       ? CellStatus::INVALID : CellStatus::OUT_OF_RANGE;
            } else {
                return parseNumber(cell, decimalSeparator, out, scratch);
            }
        }
    } // namespace detail

    /// Parse one cell as T. `out` is the value for OK, EMPTY and INEXACT and T{} otherwise.
    template<typename T>
    BCSV_ALWAYS_INLINE CellStatus parseCell(std::string_view cell, char decimalSeparator, T& out, std::string& scratch) {
        if constexpr (std::is_same_v<T, std::string>) {
            detail::unquoteCell(cell, out);
            return CellStatus::OK;
        } else {
            // Shortcut without a look at spaces and quotes: the usual spellings.
            const char* const last = cell.data() + cell.size();
            if constexpr (std::is_same_v<T, bool>) {
                out = cell == "1" || cell == "true";
                if (out || cell == "0" || cell == "false") return CellStatus::OK;
            } else if constexpr (std::is_integral_v<T>) {
                if (const auto [end, ec] = std::from_chars(cell.data(), last, out);
                    end == last && ec == std::errc{}) [[likely]] {
                    return CellStatus::OK;
                }
            } else if (decimalSeparator == '.') {
                double d = 0.0;
                if (const auto [end, ec] = compat::from_chars(cell.data(), last, d);
                    end == last && ec == std::errc{}) [[likely]] {
                    return detail::numberFromDouble(cell, d, out);
                }
            }
            return detail::parseAnyCell(cell, decimalSeparator, out, scratch);
        }
    }

    namespace detail {
        template<typename T, typename RowType>
        BCSV_ALWAYS_INLINE CellStatus parseAndSet(std::string_view cell, char decimalSeparator,
                                                  RowType& row, size_t column, std::string& scratch) {
            T value{};
            const CellStatus status = parseCell(cell, decimalSeparator, value, scratch);
            row.set(column, value);
            return status;
        }
    } // namespace detail

    /// Parse `cell` as `type` and store the result of parseCell() in column `column` of `row`.
    /// INVALID for a type that is not a column type. (Inlined into the row loops: calls per cell
    /// cost CsvReader about 10 %.)
    template<typename RowType>
    BCSV_ALWAYS_INLINE CellStatus parseCellInto(ColumnType type, std::string_view cell, char decimalSeparator,
                                    RowType& row, size_t column, std::string& scratch) {
        switch (type) {
            case ColumnType::BOOL:   return detail::parseAndSet<bool>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::INT8:   return detail::parseAndSet<int8_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::INT16:  return detail::parseAndSet<int16_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::INT32:  return detail::parseAndSet<int32_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::INT64:  return detail::parseAndSet<int64_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::UINT8:  return detail::parseAndSet<uint8_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::UINT16: return detail::parseAndSet<uint16_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::UINT32: return detail::parseAndSet<uint32_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::UINT64: return detail::parseAndSet<uint64_t>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::FLOAT:  return detail::parseAndSet<float>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::DOUBLE: return detail::parseAndSet<double>(cell, decimalSeparator, row, column, scratch);
            case ColumnType::STRING:
                detail::unquoteCell(cell, scratch);   // reuses the capacity of scratch
                row.set(column, scratch);
                return CellStatus::OK;
            default:                 return CellStatus::INVALID;
        }
    }

} // namespace bcsv
