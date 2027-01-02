/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file sampler_edits.h  Changes rows with the expressions of the Sampler: delete rows, assign values to cells. */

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

#include "../std_charconv_compat.h"
#include "sampler.hpp"

namespace bcsv {

    /**
     * @brief Changes one row after the other.
     *
     * All expressions see only the row that is being changed, X[0], with the changes made to it so far.
     *
     *     SamplerEdits<Layout> edits(reader.layout());
     *     edits.setConditional("status == 'FAULT'");
     *     edits.addAssignment("retries = retries + 1");
     *     if (edits.apply(row)) writer.write(row);
     */
    template<LayoutConcept LayoutType = Layout>
    class SamplerEdits {
    public:
        explicit SamplerEdits(const LayoutType& layout) : layout_(layout) {}

        /// The value of $name in expressions that are set after this.
        void setParameter(const std::string& name, LiteralValue value) { parameters_[name] = std::move(value); }

        /// The rows that apply() deletes. Default: none.
        SamplerCompileResult setDelete(std::string_view condition) { return compile(condition, delete_); }
        /// The rows that the assignments change. Default: all.
        SamplerCompileResult setConditional(std::string_view condition) { return compile(condition, condition_); }
        /// "column = expression". The assignments run in the order in which they are added.
        SamplerCompileResult addAssignment(std::string_view assignment);

        /// Change `row`. False if it is to be deleted.
        /// Throws std::runtime_error if the type of a column cannot hold the value assigned to it.
        bool apply(Row& row);

        /// The number of cells that got another value so far.
        uint64_t changedCells() const noexcept { return changed_cells_; }

    private:
        struct Assignment {
            size_t          column;
            SamplerBytecode code;
            Row             value;   ///< one cell with the result of the expression
        };

        SamplerCompileResult compile(std::string_view condition, std::optional<SamplerBytecode>& code);
        static SamplerCompileResult checkResolved(const TypeResolveResult& resolved);
        template<typename To, typename From>
        static std::optional<To> convert(const From& from);
        bool store(const Row& value, Row& row, size_t column);

        const LayoutType&              layout_;
        SamplerParameters              parameters_;
        std::optional<SamplerBytecode> delete_, condition_;
        std::vector<Assignment>        assignments_;
        SamplerVM                      vm_;
        uint64_t                       changed_cells_ = 0;
    };

    template<LayoutConcept LayoutType>
    SamplerCompileResult SamplerEdits<LayoutType>::checkResolved(const TypeResolveResult& resolved) {
        if (!resolved.success) return {false, resolved.error_msg, resolved.error_position};
        if (resolved.min_offset != 0 || resolved.max_offset != 0) {
            return {false, "only the current row X[0] can be used here, no row before or after it", 0};
        }
        return {};
    }

    template<LayoutConcept LayoutType>
    SamplerCompileResult SamplerEdits<LayoutType>::compile(std::string_view condition, std::optional<SamplerBytecode>& code) {
        auto [ast, parsed] = SamplerParser::parseConditional(condition, parameters_);
        if (!parsed.success) return {false, parsed.error_msg, parsed.error_position};
        const auto result = checkResolved(TypeResolver<LayoutType>(layout_).resolve(*ast));
        if (result.success) code = BytecodeCompiler<LayoutType>(layout_).compileConditional(*ast);
        return result;
    }

    template<LayoutConcept LayoutType>
    SamplerCompileResult SamplerEdits<LayoutType>::addAssignment(std::string_view assignment) {
        auto [sides, parsed] = SamplerParser::parseAssignment(assignment, parameters_);
        if (!parsed.success) return {false, parsed.error_msg, parsed.error_position};
        const auto result = checkResolved(TypeResolver<LayoutType>(layout_).resolveSelection(sides));
        if (!result.success) return result;

        const AstNode& target = *sides.items[0];
        const ExprType to = target.resolved_type, from = sides.items[1]->resolved_type;
        const auto isNumber = [](ExprType type) {
            return type == ExprType::INT || type == ExprType::UINT || type == ExprType::FLOAT;
        };
        if (from != to && !(isNumber(from) && isNumber(to))) {
            const char* what = from == ExprType::UNRESOLVED ? "a whole row" : toString(from);
            return {false, std::string("cannot assign ") + what + " to a column of type " +
                           std::string(toString(layout_.columnType(target.as_cell_ref().col_index))),
                    sides.items[1]->source_pos};
        }
        const size_t column = target.as_cell_ref().col_index;
        sides.items.erase(sides.items.begin());
        assignments_.push_back({column, BytecodeCompiler<LayoutType>(layout_).compileSelection(sides),
                                Row(Layout({ColumnDefinition("value", detail::exprTypeToColumnType(from))}))});
        return {};
    }

    template<LayoutConcept LayoutType>
    bool SamplerEdits<LayoutType>::apply(Row& row) {
        const auto current = [&row](int16_t) -> const Row& { return row; };
        const auto require = [](const SamplerVMResult& result) {
            if (!result.success) throw std::runtime_error(result.error);
        };
        const auto holds = [&](const SamplerBytecode& condition) {
            bool result = false;
            require(vm_.evalConditional(condition, current, result));
            return result;
        };
        if (delete_ && holds(*delete_)) return false;
        if (condition_ && !holds(*condition_)) return true;
        for (Assignment& assignment : assignments_) {
            require(vm_.evalSelection(assignment.code, current, assignment.value));
            if (!store(assignment.value, row, assignment.column)) {
                std::string text;
                assignment.value.visitConst(0, [&text](size_t, const auto& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) {
                        char digits[32];
                        text.assign(digits, compat::to_chars(digits, digits + sizeof(digits), value).ptr);
                    }
                });
                throw std::runtime_error("The value " + text + " does not fit column " + std::to_string(assignment.column) +
                                         " \"" + std::string(layout_.columnName(assignment.column)) + "\" of type " +
                                         std::string(toString(layout_.columnType(assignment.column))));
            }
        }
        return true;
    }

    /// `from` as a value of type To, or nothing if To cannot hold it: floating-point types round, but do not become infinite;
    /// integers hold only whole numbers of their range. Texts and bools are not converted.
    template<LayoutConcept LayoutType>
    template<typename To, typename From>
    std::optional<To> SamplerEdits<LayoutType>::convert(const From& from) {
        constexpr auto isNumber = []<typename T>() { return !std::is_same_v<T, std::string> && !std::is_same_v<T, bool>; };
        if constexpr (std::is_same_v<From, To>) {
            return from;
        } else if constexpr (!isNumber.template operator()<From>() || !isNumber.template operator()<To>()) {
            return std::nullopt;
        } else if constexpr (detail::is_float_v<To>) {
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

    /// Assign the only cell of `value` to a cell of `row`. False if the type of that cell cannot hold it.
    template<LayoutConcept LayoutType>
    bool SamplerEdits<LayoutType>::store(const Row& value, Row& row, size_t column) {
        bool fits = false;
        value.visitConst(0, [&](size_t, const auto& from) {
            visitColumnType(layout_.columnType(column), [&]<typename To>() {
                const std::optional<To> to = convert<To>(from);
                fits = to.has_value();
                if (!fits) return;
                const To old = row.get<To>(column);
                bool same;
                if constexpr (detail::is_float_v<To>) same = std::memcmp(&old, &*to, sizeof(To)) == 0;   // NaN, -0.0
                else                                  same = old == *to;
                if (same) return;
                row.set(column, *to);
                ++changed_cells_;
            });
        });
        return fits;
    }

} // namespace bcsv
