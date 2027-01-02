/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file cli_expressions.h  The expressions of bcsvSampler, bcsvGrep and bcsvSed on the command line. */

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.h>
#include <bcsv/sampler/sampler.hpp>
#include "cli_app.h"

namespace bcsv_cli {

/// What --help says about expressions.
inline constexpr const char* EXPRESSION_HELP =
    "Expressions: column names (voltage, imu.acc_x), or X[0][\"any name\"], X[0][2];\n"
    "  + - * / %  == != < <= > >=  && || !  'text' or \"text\"  true false\n"
    "  of integers / has no fraction: 7 / 2 is 3, and 7 / 2.0 is 3.5\n"
    "  contains(text, part) starts_with() ends_with() glob(text, 'a*b?')\n";

/// An expression that does not compile: exit code 2.
struct ExpressionError : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

inline void requireCompiled(const std::string& option, const std::string& expression, const bcsv::SamplerCompileResult& result) {
    if (result.success) return;
    const size_t position = std::min(result.error_position, expression.size());
    const auto columns = std::count_if(expression.begin(), expression.begin() + static_cast<std::ptrdiff_t>(position),
                                       [](char c) { return (c & 0xC0) != 0x80; });   // characters, not bytes
    throw ExpressionError(option + ": " + result.error_msg + "\n  " + expression + "\n  " +
                          std::string(static_cast<size_t>(columns), ' ') + "^");
}

/// For the syntax alone, before the columns are known.
inline void requireCompiled(const std::string& option, const std::string& expression, const bcsv::SamplerParseResult& parsed) {
    requireCompiled(option, expression, bcsv::SamplerCompileResult{parsed.success, parsed.error_msg, parsed.error_position});
}

inline CLI::Option* addParameterOption(CLI::App& app, std::vector<std::string>& pairs) {
    return app.add_option("--param", pairs, "Value of $NAME in the expressions: a number, true, false or a text (repeatable)")
        ->type_name("NAME=VALUE")->allow_extra_args(false);
}

/// The pairs of --param. A value that is no number, true, false or quoted text is a text as it is.
inline bcsv::SamplerParameters parseParameters(const std::vector<std::string>& pairs) {
    bcsv::SamplerParameters parameters;
    for (const std::string& pair : pairs) {
        const size_t eq = pair.find('=');
        if (eq == std::string::npos || eq == 0) throw ExpressionError("--param: expected NAME=VALUE, got '" + pair + "'");
        const std::string text = pair.substr(eq + 1);
        bcsv::LiteralValue value = text;
        const bool negative = text.starts_with('-');
        const auto [ast, parsed] = bcsv::SamplerParser::parseConditional(negative ? text.substr(1) : text);
        if (ast && ast->is_literal()) {
            bcsv::LiteralValue& literal = ast->as_literal().value;
            if (!negative) value = literal;
            else if (const auto* integer = std::get_if<int64_t>(&literal)) value = -*integer;
            else if (const auto* number = std::get_if<double>(&literal)) value = -*number;
        }
        parameters[pair.substr(0, eq)] = std::move(value);
    }
    return parameters;
}

/// The columns that a condition uses, which compiles for `layout`.
inline std::vector<bool> columnsIn(const std::string& condition, const bcsv::SamplerParameters& parameters, const bcsv::Layout& layout) {
    std::vector<bool> used(layout.columnCount());
    const auto ast = bcsv::SamplerParser::parseConditional(condition, parameters).first;
    bcsv::TypeResolver<bcsv::Layout>(layout).resolve(*ast);
    const auto visit = [&used](const auto& self, const bcsv::AstNode& node) -> void {
        if (node.is_cell_ref()) used[node.as_cell_ref().col_index] = true;
        if (node.is_unary()) self(self, *node.as_unary().operand);
        if (node.is_binary()) {
            self(self, *node.as_binary().left);
            self(self, *node.as_binary().right);
        }
    };
    visit(visit, *ast);
    return used;
}

} // namespace bcsv_cli
