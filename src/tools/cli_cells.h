/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file cli_cells.h  Cells of a row as text, for bcsvGrep, bcsvCompare --diff, bcsvPatch and bcsvMerge. */

#include <cmath>
#include <string>
#include <type_traits>
#include <vector>

#include <bcsv/bcsv.h>
#include "cli_common.h"
#include "spec_parse.h"

namespace bcsv_cli {

/// The value of a cell as JSON: numbers as short as they can be read back; "nan" and "inf" are texts, as JSON has none.
inline std::string cellText(const bcsv::Row& row, size_t column) {
    if (row.layout().columnType(column) == bcsv::ColumnType::VOID) return "null";
    std::string text;
    row.visitConst(column, [&text](size_t, const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) {
            text = jsonStr(value);
        } else if constexpr (std::is_same_v<T, bool>) {
            text = value ? "true" : "false";
        } else if constexpr (std::is_integral_v<T>) {
            text = std::to_string(value);
        } else {
            char digits[32];
            using Printed = std::conditional_t<std::is_same_v<T, double>, double, float>;
            const Printed number = static_cast<Printed>(value);
            const auto end = bcsv::compat::to_chars(digits, digits + sizeof(digits), number).ptr;
            text.assign(digits, end);
            if (!std::isfinite(number)) text = '"' + text + '"';
        }
    });
    return text;
}

/// name=value name=value ...
inline std::string cellsAsText(const bcsv::Row& row, const std::vector<size_t>& columns) {
    std::string text;
    for (const size_t column : columns)
        text += (text.empty() ? "" : " ") + std::string(row.layout().columnName(column)) + "=" + cellText(row, column);
    return text;
}

/// {"name":value,...}
inline std::string cellsAsJson(const bcsv::Row& row, const std::vector<size_t>& columns) {
    std::string text;
    for (const size_t column : columns)
        text += (text.empty() ? "" : ",") + jsonStr(std::string(row.layout().columnName(column))) + ":" + cellText(row, column);
    return "{" + text + "}";
}

/// The columns of --cols; all without it.
inline std::vector<size_t> selectedColumns(const std::string& spec, const bcsv::Layout& layout) {
    if (spec.empty()) return IndexRangeSet{}.toIndices(layout.columnCount());
    return parseColumnSelection(spec, layout.columnCount(), layout.data()->columnNames()).toIndices(layout.columnCount());
}

} // namespace bcsv_cli
