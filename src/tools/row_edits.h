/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file row_edits.h  Changes rows with the expressions of the Sampler, for bcsvSed: delete rows, assign values to cells. */

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.h>
#include <bcsv/sampler/sampler.hpp>
#include "cli_cells.h"

namespace bcsv_cli {

/// `from` as a value of type To, or nothing if To cannot hold it: floating-point types round, but do not become infinite;
/// integers hold only whole numbers of their range. Texts and bools are not converted.
template<typename To, typename From>
std::optional<To> convert(const From& from) {
    constexpr auto isNumber = []<typename T>() { return !std::is_same_v<T, std::string> && !std::is_same_v<T, bool>; };
    if constexpr (std::is_same_v<From, To>) {
        return from;
    } else if constexpr (!isNumber.template operator()<From>() || !isNumber.template operator()<To>()) {
        return std::nullopt;
    } else if constexpr (bcsv::detail::is_float_v<To>) {
        const double wide = static_cast<double>(from);
        const To to = static_cast<To>(wide);
        return std::isfinite(wide) && !std::isfinite(static_cast<double>(to)) ? std::nullopt : std::optional<To>(to);
    } else if constexpr (std::is_integral_v<From>) {
        return std::in_range<To>(from) ? std::optional<To>(static_cast<To>(from)) : std::nullopt;
    } else {
        const double wide = static_cast<double>(from);
        const bool fits = wide == std::trunc(wide) && wide >= static_cast<double>(std::numeric_limits<To>::min()) &&
                          wide < std::ldexp(1.0, std::numeric_limits<To>::digits);
        return fits ? std::optional<To>(static_cast<To>(wide)) : std::nullopt;
    }
}

/**
 * Changes one row after the other. All expressions see only the row that is being changed, with the changes made to it so
 * far. Integers are exact: what does not fit 64 bits is an error, and so is a value that does not fit its column.
 */
class RowEdits {
public:
    explicit RowEdits(const bcsv::Layout& layout) : layout_(layout) {}

    /// The value of $name in expressions that are set after this.
    void setParameter(const std::string& name, bcsv::LiteralValue value) { parameters_[name] = std::move(value); }

    /// The rows that apply() deletes. Default: none.
    bcsv::SamplerCompileResult setDelete(std::string_view condition) { return compile(condition, delete_); }
    /// The rows that the assignments change. Default: all.
    bcsv::SamplerCompileResult setConditional(std::string_view condition) { return compile(condition, condition_); }
    /// "column = expression". The assignments run in the order in which they are added.
    bcsv::SamplerCompileResult addAssignment(std::string_view assignment) {
        using bcsv::ExprType;
        auto [sides, parsed] = bcsv::SamplerParser::parseAssignment(assignment, parameters_);
        if (!parsed.success) return {false, parsed.error_msg, parsed.error_position};
        const auto result = checkResolved(bcsv::TypeResolver<bcsv::Layout>(layout_, true).resolveSelection(sides));
        if (!result.success) return result;

        const size_t column = sides.items[0]->as_cell_ref().col_index;
        const ExprType to = sides.items[0]->resolved_type;
        sides.items.erase(sides.items.begin());
        bcsv::AstNode& value = *sides.items[0];
        const auto isNumber = [](ExprType type) { return type == ExprType::INT || type == ExprType::UINT || type == ExprType::FLOAT; };
        if (value.resolved_type != to && !(isNumber(value.resolved_type) && isNumber(to))) {
            const char* what = value.resolved_type == ExprType::UNRESOLVED ? "a whole row" : toString(value.resolved_type);
            return {false, std::string("cannot assign ") + what + " to a column of type " + std::string(toString(layout_.columnType(column))), value.source_pos};
        }
        // The result of an uint64 and, for example, -1 is an int64, unless it is for an uint64. Then the whole range can be used.
        const auto isUint = [](const bcsv::AstNode& node) { return node.resolved_type == ExprType::UINT; };
        const bool fits = value.is_unary()  ? value.as_unary().op == bcsv::UnaryOp::NEG
                        : value.is_binary() ? value.as_binary().op <= bcsv::BinaryOp::MOD || isUint(*value.as_binary().left) || isUint(*value.as_binary().right)
                                            : false;
        if (layout_.columnType(column) == bcsv::ColumnType::UINT64 && value.resolved_type == ExprType::INT && fits) value.resolved_type = ExprType::UINT;
        const bcsv::ColumnType type = bcsv::detail::exprTypeToColumnType(value.resolved_type);
        assignments_.push_back({column, bcsv::BytecodeCompiler<bcsv::Layout>(layout_, true).compileSelection(sides), bcsv::Row(bcsv::Layout({{"value", type}}))});
        return {};
    }

    /// Change `row`. False if it is to be deleted. Throws std::runtime_error if a value does not fit.
    bool apply(bcsv::Row& row) {
        const auto current = [&row](int16_t) -> const bcsv::Row& { return row; };
        const auto require = [](const bcsv::SamplerVMResult& result) {
            if (!result.success) throw std::runtime_error(result.error);
        };
        const auto holds = [&](const bcsv::SamplerBytecode& condition) {
            bool result = false;
            require(vm_.evalConditional(condition, current, result));
            return result;
        };
        if (delete_ && holds(*delete_)) return false;
        if (condition_ && !holds(*condition_)) return true;
        for (Assignment& assignment : assignments_) {
            require(vm_.evalSelection(assignment.code, current, assignment.value));
            if (!store(assignment.value, row, assignment.column))
                throw std::runtime_error("The value " + cellText(assignment.value, 0) + " does not fit column " + std::to_string(assignment.column) + " \"" +
                                         std::string(layout_.columnName(assignment.column)) + "\" of type " + std::string(toString(layout_.columnType(assignment.column))));
        }
        return true;
    }

    /// The number of cells that got another value so far.
    uint64_t changedCells() const noexcept { return changed_cells_; }

private:
    struct Assignment {
        size_t                column;
        bcsv::SamplerBytecode code;
        bcsv::Row             value;   ///< one cell with the result of the expression
    };

    bcsv::SamplerCompileResult compile(std::string_view condition, std::optional<bcsv::SamplerBytecode>& code) {
        auto [ast, parsed] = bcsv::SamplerParser::parseConditional(condition, parameters_);
        if (!parsed.success) return {false, parsed.error_msg, parsed.error_position};
        const auto result = checkResolved(bcsv::TypeResolver<bcsv::Layout>(layout_, true).resolve(*ast));
        if (result.success) code = bcsv::BytecodeCompiler<bcsv::Layout>(layout_, true).compileConditional(*ast);
        return result;
    }

    static bcsv::SamplerCompileResult checkResolved(const bcsv::TypeResolveResult& resolved) {
        if (!resolved.success) return {false, resolved.error_msg, resolved.error_position};
        if (resolved.min_offset != 0 || resolved.max_offset != 0)
            return {false, "only the current row X[0] can be used here, no row before or after it", 0};
        return {};
    }

    /// Assigns the only cell of `value` to a cell of `row`. False if the type of that cell cannot hold it.
    bool store(const bcsv::Row& value, bcsv::Row& row, size_t column) {
        bool fits = false;
        value.visitConst(0, [&](size_t, const auto& from) {
            bcsv::visitColumnType(layout_.columnType(column), [&]<typename To>() {
                const std::optional<To> to = convert<To>(from);
                fits = to.has_value();
                if (!fits) return;
                const To old = row.get<To>(column);
                bool same;
                if constexpr (bcsv::detail::is_float_v<To>) same = std::memcmp(&old, &*to, sizeof(To)) == 0;   // NaN, -0.0
                else                                        same = old == *to;
                if (same) return;
                row.set(column, *to);
                ++changed_cells_;
            });
        });
        return fits;
    }

    const bcsv::Layout&                  layout_;
    bcsv::SamplerParameters              parameters_;
    std::optional<bcsv::SamplerBytecode> delete_, condition_;
    std::vector<Assignment>              assignments_;
    bcsv::SamplerVM                      vm_;
    uint64_t                             changed_cells_ = 0;
};

} // namespace bcsv_cli
