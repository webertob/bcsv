/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include "sampler_vm.h"
#include "../row.h"
#include "../row.hpp"
#include "../definitions.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace bcsv {

    // ── Thin wrappers ───────────────────────────────────────────────

    template<typename Accessor>
    SamplerVMResult SamplerVM::evalConditional(
        const SamplerBytecode& bc, const Accessor& rows, bool& result)
    {
        sp_ = 0;
        strings_.clear();
        string_dedup_.clear();
        return dispatch<EvalMode::CONDITIONAL>(bc, rows, result, nullptr);
    }

    template<typename Accessor>
    SamplerVMResult SamplerVM::evalSelection(
        const SamplerBytecode& bc, const Accessor& rows, Row& output_row)
    {
        sp_ = 0;
        strings_.clear();
        string_dedup_.clear();
        bool dummy = false;
        return dispatch<EvalMode::SELECTION>(bc, rows, dummy, &output_row);
    }

    template<typename Accessor>
    SamplerVMResult SamplerVM::evalValue(
        const SamplerBytecode& bc, const Accessor& rows, SamplerValue& value)
    {
        sp_ = 0;
        strings_.clear();
        string_dedup_.clear();
        bool dummy = false;
        SamplerVMResult result = dispatch<EvalMode::VALUE>(bc, rows, dummy, nullptr);
        value = stack_[0];
        return result;
    }

    // ── Cells ───────────────────────────────────────────────────────

    template<typename T, typename Accessor>
    const uint8_t* SamplerVM::load(const uint8_t* ip, const Accessor& rows, const SamplerBytecode& bc) {
        const int16_t  row_offset = readI16(ip);
        const uint16_t col        = readU16(ip + 2);
        const Row&     row        = rows(row_offset);
        if constexpr (std::is_same_v<T, bool>) {
            push(SamplerValue::makeBool(row.get<bool>(col)));
        } else if constexpr (std::is_same_v<T, std::string>) {
            const std::string& s = row.get<std::string>(col);
            push(SamplerValue::makeString(static_cast<uint16_t>(bc.string_pool.size() + internString(s))));
        } else if constexpr (detail::is_float_v<T>) {
            push(SamplerValue::makeFloat(static_cast<double>(row.get<T>(col))));
        } else if constexpr (std::is_signed_v<T>) {
            push(SamplerValue::makeInt(row.get<T>(col)));
        } else {
            push(SamplerValue::makeUint(row.get<T>(col)));
        }
        return ip + 4;
    }

    inline void SamplerVM::emit(Row& row, uint16_t col, const SamplerValue& value, const SamplerBytecode& bc) {
        visitColumnType(row.layout().columnType(col), [&]<typename T>() {
            if constexpr (std::is_same_v<T, bool>)                row.set(col, value.b);
            else if constexpr (std::is_same_v<T, std::string>)    row.set(col, getString(value.string_idx, bc));
            else if constexpr (detail::is_float_v<T>)             row.set(col, static_cast<T>(value.f));
            else if constexpr (std::is_signed_v<T>)               row.set(col, static_cast<T>(value.i));
            else                                                  row.set(col, static_cast<T>(value.u));
        });
    }

    inline SamplerValue SamplerVM::matchStrings(SamplerOpcode op, SamplerValue a, SamplerValue b,
                                                const SamplerBytecode& bc) const {
        const std::string_view text = getString(a.string_idx, bc), part = getString(b.string_idx, bc);
        switch (op) {
            case SamplerOpcode::STR_CONTAINS:    return SamplerValue::makeBool(text.find(part) != text.npos);
            case SamplerOpcode::STR_STARTS_WITH: return SamplerValue::makeBool(text.starts_with(part));
            case SamplerOpcode::STR_ENDS_WITH:   return SamplerValue::makeBool(text.ends_with(part));
            default:                             return SamplerValue::makeBool(detail::globMatches(part, text));
        }
    }

    // ── Integers of 64 bits ─────────────────────────────────────────

    inline SamplerValue SamplerVM::compareIntegers(BinaryOp op, SamplerValue a, SamplerValue b) {
        const auto compare = [op](auto x, auto y) {
            switch (op) {
                case BinaryOp::EQ: return std::cmp_equal(x, y);
                case BinaryOp::NE: return std::cmp_not_equal(x, y);
                case BinaryOp::LT: return std::cmp_less(x, y);
                case BinaryOp::LE: return std::cmp_less_equal(x, y);
                case BinaryOp::GT: return std::cmp_greater(x, y);
                default:           return std::cmp_greater_equal(x, y);
            }
        };
        const bool a_is_uint = a.tag == SamplerValue::Tag::UINT, b_is_uint = b.tag == SamplerValue::Tag::UINT;
        if (a_is_uint) return SamplerValue::makeBool(b_is_uint ? compare(a.u, b.u) : compare(a.u, b.i));
        return SamplerValue::makeBool(b_is_uint ? compare(a.i, b.u) : compare(a.i, b.i));
    }

    inline SamplerValue SamplerVM::exactInteger(BinaryOp op, SamplerValue a, SamplerValue b) {
        struct Number {
            bool     negative = false;
            uint64_t size = 0;
            explicit Number(SamplerValue v) : negative(v.tag != SamplerValue::Tag::UINT && v.i < 0), size(negative ? 0 - v.u : v.u) {}
            std::string text() const { return (negative ? "-" : "") + std::to_string(size); }
        };
        const Number x(a), y(b);
        Number result = x;
        bool fits = true;
        switch (op) {
            case BinaryOp::BIT_AND:
            case BinaryOp::BIT_OR:
            case BinaryOp::BIT_XOR: {   // as if a negative number had ones in front of its 64 bits without end
                const auto combined = [op](uint64_t p, uint64_t q) { return op == BinaryOp::BIT_AND ? p & q : op == BinaryOp::BIT_OR ? p | q : p ^ q; };
                const uint64_t bits = combined(a.u, b.u);
                result.negative = combined(x.negative, y.negative) != 0;
                result.size = result.negative ? 0 - bits : bits;
                fits = !result.negative || bits != 0;
                break;
            }
            case BinaryOp::SHR:
                if (y.negative) throw std::runtime_error("shift by " + y.text() + " bits");
                if (x.negative) result = Number(SamplerValue::makeInt(a.i >> std::min<uint64_t>(y.size, 63)));
                else            result.size = y.size < 64 ? x.size >> y.size : 0;
                break;
            case BinaryOp::SHL:
                if (y.negative) throw std::runtime_error("shift by " + y.text() + " bits");
                result.size = y.size < 64 ? x.size << y.size : 0;
                fits = y.size < 64 ? result.size >> y.size == x.size : x.size == 0;
                break;
            case BinaryOp::ADD:
            case BinaryOp::SUB:
                if (x.negative == (y.negative != (op == BinaryOp::SUB))) {
                    result.size += y.size;
                    fits = result.size >= x.size;
                } else if (x.size >= y.size) {
                    result.size -= y.size;
                } else {
                    result.size = y.size - x.size;
                    result.negative = !x.negative;
                }
                break;
            case BinaryOp::MUL:
                result.negative = x.negative != y.negative;
                result.size *= y.size;
                fits = x.size == 0 || result.size / x.size == y.size;
                break;
            default:
                if (y.size == 0) throw std::runtime_error("integer division by zero");
                if (op == BinaryOp::MOD) {
                    result.size %= y.size;
                } else {
                    result.negative = x.negative != y.negative;
                    result.size /= y.size;
                }
        }
        constexpr uint64_t LARGEST_INT = std::numeric_limits<int64_t>::max();
        if (!fits || (result.negative && result.size > LARGEST_INT + 1))
            throw std::runtime_error(x.text() + " " + toString(op) + " " + y.text() + " does not fit in 64 bits");
        if (!result.negative && result.size > LARGEST_INT) return SamplerValue::makeUint(result.size);
        return SamplerValue::makeInt(static_cast<int64_t>(result.negative ? 0 - result.size : result.size));
    }

    // ── Unified dispatch loop ───────────────────────────────────────
    //
    // Uses computed goto (GCC/Clang) for ~20% faster opcode dispatch
    // by eliminating the central switch branch. Falls back to switch
    // on compilers that don't support labels-as-values (MSVC).

    template<SamplerVM::EvalMode Mode, typename Accessor>
    SamplerVMResult SamplerVM::dispatch(
        const SamplerBytecode& bc,
        const Accessor& rows,
        bool& cond_result,
        Row* output_row)
    {
        if (!bc.verified) [[unlikely]] {
            SamplerVMResult check = verifyUntrusted<Mode>(bc);
            if (!check.success) return check;
        }
        // From here on the program is known to be well-formed (see
        // verifySamplerBytecode()): no opcode, operand, jump or stack checks.
        const uint8_t* ip = bc.code.data();

#if defined(__GNUC__) || defined(__clang__)    // ── Computed-goto path ──

        // Suppress -Wpedantic for labels-as-values (GCC/Clang extension)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"

        // Dispatch table — one label per opcode, order matches SamplerOpcode enum
        static const void* const dispatch_table[] = {
            &&L_LOAD_BOOL,
            &&L_LOAD_UINT8,     &&L_LOAD_UINT16,    &&L_LOAD_UINT32,
            &&L_LOAD_UINT64,
            &&L_LOAD_INT8,      &&L_LOAD_INT16,     &&L_LOAD_INT32,
            &&L_LOAD_INT64,
            &&L_LOAD_FLOAT,     &&L_LOAD_DOUBLE,    &&L_LOAD_STRING,
            &&L_LOAD_FLOAT16,   &&L_LOAD_FLOAT8_E4M3, &&L_LOAD_FLOAT8_E5M2,
            &&L_CONST_BOOL,     &&L_CONST_INT,      &&L_CONST_UINT,
            &&L_CONST_FLOAT,    &&L_CONST_STRING,
            &&L_ADD_INT,        &&L_ADD_FLOAT,
            &&L_SUB_INT,        &&L_SUB_FLOAT,
            &&L_MUL_INT,        &&L_MUL_FLOAT,
            &&L_DIV_INT,        &&L_DIV_FLOAT,
            &&L_MOD_INT,        &&L_NEG_INT,        &&L_NEG_FLOAT,
            &&L_BIT_AND,        &&L_BIT_OR,         &&L_BIT_XOR,
            &&L_BIT_NOT,        &&L_BIT_SHL,        &&L_BIT_SHR,
            &&L_PROMOTE_INT_TO_FLOAT, &&L_PROMOTE_UINT_TO_INT,
            &&L_PROMOTE_UINT_TO_FLOAT, &&L_PROMOTE_BOOL_TO_INT,
            &&L_CMP_EQ_INT,     &&L_CMP_EQ_FLOAT,  &&L_CMP_EQ_STRING,
            &&L_CMP_NE_INT,     &&L_CMP_NE_FLOAT,  &&L_CMP_NE_STRING,
            &&L_STR_CONTAINS,   &&L_STR_STARTS_WITH, &&L_STR_ENDS_WITH, &&L_STR_GLOB,
            &&L_CMP_LT_INT,     &&L_CMP_LT_FLOAT,
            &&L_CMP_LE_INT,     &&L_CMP_LE_FLOAT,
            &&L_CMP_GT_INT,     &&L_CMP_GT_FLOAT,
            &&L_CMP_GE_INT,     &&L_CMP_GE_FLOAT,
            &&L_CMP_UINT,       &&L_EXACT_INT,      &&L_EXACT_TO_FLOAT,
            &&L_POP,            &&L_BOOL_NOT,       &&L_BOOL_AND,
            &&L_BOOL_OR,
            &&L_JUMP_IF_FALSE,  &&L_JUMP_IF_TRUE,
            &&L_INT_TO_BOOL,    &&L_UINT_TO_BOOL,   &&L_FLOAT_TO_BOOL,
            &&L_HALT_COND,      &&L_EMIT,           &&L_HALT_SEL,
        };

        #define VM_DISPATCH() goto *dispatch_table[*ip++]

        VM_DISPATCH();  // initial dispatch

        // ── Load instructions ───────────────────────────────────────
        L_LOAD_BOOL:   ip = load<bool>(ip, rows, bc);        VM_DISPATCH();
        L_LOAD_INT8:   ip = load<int8_t>(ip, rows, bc);      VM_DISPATCH();
        L_LOAD_INT16:  ip = load<int16_t>(ip, rows, bc);     VM_DISPATCH();
        L_LOAD_INT32:  ip = load<int32_t>(ip, rows, bc);     VM_DISPATCH();
        L_LOAD_INT64:  ip = load<int64_t>(ip, rows, bc);     VM_DISPATCH();
        L_LOAD_UINT8:  ip = load<uint8_t>(ip, rows, bc);     VM_DISPATCH();
        L_LOAD_UINT16: ip = load<uint16_t>(ip, rows, bc);    VM_DISPATCH();
        L_LOAD_UINT32: ip = load<uint32_t>(ip, rows, bc);    VM_DISPATCH();
        L_LOAD_UINT64: ip = load<uint64_t>(ip, rows, bc);    VM_DISPATCH();
        L_LOAD_FLOAT:  ip = load<float>(ip, rows, bc);       VM_DISPATCH();
        L_LOAD_DOUBLE: ip = load<double>(ip, rows, bc);      VM_DISPATCH();
        L_LOAD_STRING: ip = load<std::string>(ip, rows, bc); VM_DISPATCH();
        L_LOAD_FLOAT16:     ip = load<float16>(ip, rows, bc);     VM_DISPATCH();
        L_LOAD_FLOAT8_E4M3: ip = load<float8_e4m3>(ip, rows, bc); VM_DISPATCH();
        L_LOAD_FLOAT8_E5M2: ip = load<float8_e5m2>(ip, rows, bc); VM_DISPATCH();

        // ── Constants ───────────────────────────────────────────────
        L_CONST_BOOL:
            push(SamplerValue::makeBool(*ip++ != 0));
            VM_DISPATCH();
        L_CONST_INT:
            push(SamplerValue::makeInt(readI64(ip))); ip += 8;
            VM_DISPATCH();
        L_CONST_UINT:
            push(SamplerValue::makeUint(readU64(ip))); ip += 8;
            VM_DISPATCH();
        L_CONST_FLOAT:
            push(SamplerValue::makeFloat(readF64(ip))); ip += 8;
            VM_DISPATCH();
        L_CONST_STRING: {
            uint16_t idx = readU16(ip); ip += 2;
            push(SamplerValue::makeString(idx));
            VM_DISPATCH();
        }

        // ── Arithmetic ──────────────────────────────────────────────
        L_ADD_INT:   { auto b = pop(); top().i += b.i; VM_DISPATCH(); }
        L_ADD_FLOAT: { auto b = pop(); top().f += b.f; VM_DISPATCH(); }
        L_SUB_INT:   { auto b = pop(); top().i -= b.i; VM_DISPATCH(); }
        L_SUB_FLOAT: { auto b = pop(); top().f -= b.f; VM_DISPATCH(); }
        L_MUL_INT:   { auto b = pop(); top().i *= b.i; VM_DISPATCH(); }
        L_MUL_FLOAT: { auto b = pop(); top().f *= b.f; VM_DISPATCH(); }
        L_DIV_INT: {
            auto b = pop(); auto& a = top();
            if (b.i == 0) {
                if (policy_ == SamplerErrorPolicy::SATURATE) {
                    a.i = (a.i >= 0) ? std::numeric_limits<int64_t>::max()
                                     : std::numeric_limits<int64_t>::min();
                } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                    return SamplerVMResult{true, true, ""};
                } else {
                    throw std::runtime_error("Sampler: integer division by zero");
                }
            } else if (a.i == std::numeric_limits<int64_t>::min() && b.i == -1) {
                if (policy_ == SamplerErrorPolicy::SATURATE) {
                    a.i = std::numeric_limits<int64_t>::max();
                } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                    return SamplerVMResult{true, true, ""};
                } else {
                    throw std::runtime_error("Sampler: integer division overflow");
                }
            } else {
                a.i /= b.i;
            }
            VM_DISPATCH();
        }
        L_DIV_FLOAT: { auto b = pop(); top().f /= b.f; VM_DISPATCH(); }
        L_MOD_INT: {
            auto b = pop(); auto& a = top();
            if (b.i == 0) {
                if (policy_ == SamplerErrorPolicy::SATURATE) {
                    a.i = 0;
                } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                    return SamplerVMResult{true, true, ""};
                } else {
                    throw std::runtime_error("Sampler: integer modulo by zero");
                }
            } else if (a.i == std::numeric_limits<int64_t>::min() && b.i == -1) {
                if (policy_ == SamplerErrorPolicy::SATURATE) {
                    a.i = 0;
                } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                    return SamplerVMResult{true, true, ""};
                } else {
                    throw std::runtime_error("Sampler: integer modulo overflow");
                }
            } else {
                a.i %= b.i;
            }
            VM_DISPATCH();
        }
        L_NEG_INT: {
            auto& v = top();
            if (v.i == std::numeric_limits<int64_t>::min()) {
                if (policy_ == SamplerErrorPolicy::SATURATE) {
                    v.i = std::numeric_limits<int64_t>::max();
                } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                    return SamplerVMResult{true, true, ""};
                } else {
                    throw std::runtime_error("Sampler: integer negation overflow");
                }
            } else {
                v.i = -v.i;
            }
            VM_DISPATCH();
        }
        L_NEG_FLOAT: top().f = -top().f; VM_DISPATCH();

        // ── Bitwise ─────────────────────────────────────────────────
        L_BIT_AND: { auto b = pop(); top().i &= b.i; VM_DISPATCH(); }
        L_BIT_OR:  { auto b = pop(); top().i |= b.i; VM_DISPATCH(); }
        L_BIT_XOR: { auto b = pop(); top().i ^= b.i; VM_DISPATCH(); }
        L_BIT_NOT: top().i = ~top().i; VM_DISPATCH();
        L_BIT_SHL: {
            auto b = pop();
            int64_t shift = (b.i < 0) ? 0 : (b.i > 63) ? 63 : b.i;
            top().i <<= shift;
            VM_DISPATCH();
        }
        L_BIT_SHR: {
            auto b = pop();
            int64_t shift = (b.i < 0) ? 0 : (b.i > 63) ? 63 : b.i;
            top().i >>= shift;
            VM_DISPATCH();
        }

        // ── Promotions ──────────────────────────────────────────────
        L_PROMOTE_INT_TO_FLOAT: {
            auto& v = top(); v.f = static_cast<double>(v.i);
            v.tag = SamplerValue::Tag::FLOAT; VM_DISPATCH();
        }
        L_PROMOTE_UINT_TO_INT: {
            auto& v = top(); v.i = static_cast<int64_t>(v.u);
            v.tag = SamplerValue::Tag::INT; VM_DISPATCH();
        }
        L_PROMOTE_UINT_TO_FLOAT: {
            auto& v = top(); v.f = static_cast<double>(v.u);
            v.tag = SamplerValue::Tag::FLOAT; VM_DISPATCH();
        }
        L_PROMOTE_BOOL_TO_INT: {
            auto& v = top(); v.i = v.b ? 1 : 0;
            v.tag = SamplerValue::Tag::INT; VM_DISPATCH();
        }

        // ── Comparisons ─────────────────────────────────────────────
        L_CMP_EQ_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i == b.i); VM_DISPATCH(); }
        L_CMP_EQ_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f == b.f); VM_DISPATCH(); }
        L_CMP_EQ_STRING: {
            auto b = pop(); auto a_copy = pop();
            push(SamplerValue::makeBool(getString(a_copy.string_idx, bc) == getString(b.string_idx, bc)));
            VM_DISPATCH();
        }
        L_CMP_NE_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i != b.i); VM_DISPATCH(); }
        L_CMP_NE_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f != b.f); VM_DISPATCH(); }
        L_CMP_NE_STRING: {
            auto b = pop(); auto a_copy = pop();
            push(SamplerValue::makeBool(getString(a_copy.string_idx, bc) != getString(b.string_idx, bc)));
            VM_DISPATCH();
        }
        L_STR_CONTAINS:    { auto b = pop(); top() = matchStrings(SamplerOpcode::STR_CONTAINS, top(), b, bc);    VM_DISPATCH(); }
        L_STR_STARTS_WITH: { auto b = pop(); top() = matchStrings(SamplerOpcode::STR_STARTS_WITH, top(), b, bc); VM_DISPATCH(); }
        L_STR_ENDS_WITH:   { auto b = pop(); top() = matchStrings(SamplerOpcode::STR_ENDS_WITH, top(), b, bc);   VM_DISPATCH(); }
        L_STR_GLOB:        { auto b = pop(); top() = matchStrings(SamplerOpcode::STR_GLOB, top(), b, bc);        VM_DISPATCH(); }
        L_CMP_LT_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i < b.i);  VM_DISPATCH(); }
        L_CMP_LT_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f < b.f);  VM_DISPATCH(); }
        L_CMP_LE_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i <= b.i); VM_DISPATCH(); }
        L_CMP_LE_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f <= b.f); VM_DISPATCH(); }
        L_CMP_GT_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i > b.i);  VM_DISPATCH(); }
        L_CMP_GT_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f > b.f);  VM_DISPATCH(); }
        L_CMP_GE_INT:   { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.i >= b.i); VM_DISPATCH(); }
        L_CMP_GE_FLOAT: { auto b = pop(); auto& a = top(); a = SamplerValue::makeBool(a.f >= b.f); VM_DISPATCH(); }
        L_CMP_UINT:  { auto b = pop(); top() = compareIntegers(static_cast<BinaryOp>(*ip++), top(), b); VM_DISPATCH(); }
        L_EXACT_INT: { auto b = pop(); top() = exactInteger(static_cast<BinaryOp>(*ip++), top(), b); VM_DISPATCH(); }
        L_EXACT_TO_FLOAT: { auto& v = top(); v = SamplerValue::makeFloat(v.tag == SamplerValue::Tag::UINT ? static_cast<double>(v.u) : static_cast<double>(v.i)); VM_DISPATCH(); }

        // ── Boolean / Control ───────────────────────────────────────
        L_POP:      pop(); VM_DISPATCH();
        L_BOOL_NOT: top().b = !top().b; VM_DISPATCH();
        L_BOOL_AND: { auto b = pop(); top().b = top().b && b.b; VM_DISPATCH(); }
        L_BOOL_OR:  { auto b = pop(); top().b = top().b || b.b; VM_DISPATCH(); }
        L_JUMP_IF_FALSE: {
            int16_t offset = readI16(ip); ip += 2;
            if (!top().b) ip += offset;
            VM_DISPATCH();
        }
        L_JUMP_IF_TRUE: {
            int16_t offset = readI16(ip); ip += 2;
            if (top().b) ip += offset;
            VM_DISPATCH();
        }

        // ── Implicit bool conversions ───────────────────────────────
        L_INT_TO_BOOL: {
            auto& v = top(); v.b = v.i != 0;
            v.tag = SamplerValue::Tag::BOOL; VM_DISPATCH();
        }
        L_UINT_TO_BOOL: {
            auto& v = top(); v.b = v.u != 0;
            v.tag = SamplerValue::Tag::BOOL; VM_DISPATCH();
        }
        L_FLOAT_TO_BOOL: {
            auto& v = top(); v.b = v.f != 0.0;
            v.tag = SamplerValue::Tag::BOOL; VM_DISPATCH();
        }

        // ── Terminators ─────────────────────────────────────────────
        L_HALT_COND: {
            if constexpr (Mode == EvalMode::SELECTION) {
                return makeError("Sampler: HALT_COND in selection bytecode");
            } else {
                if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = top().b;
                else                                         stack_[0] = top();
                sp_ = 0;
                return SamplerVMResult{};
            }
        }
        L_EMIT: {
            if constexpr (Mode == EvalMode::SELECTION) {
                const uint16_t out_col = readU16(ip); ip += 2;
                emit(*output_row, out_col, pop(), bc);
                VM_DISPATCH();
            } else {
                return makeError("Sampler: EMIT/HALT_SEL in conditional bytecode");
            }
        }
        L_HALT_SEL: {
            if constexpr (Mode == EvalMode::SELECTION) {
                sp_ = 0;
                return SamplerVMResult{};
            } else {
                return makeError("Sampler: HALT_SEL in conditional bytecode");
            }
        }

        #undef VM_DISPATCH

#pragma GCC diagnostic pop

#else  // ── Switch-based fallback (MSVC, etc.) ──

        while (true) {
            auto op = static_cast<SamplerOpcode>(*ip++);

            switch (op) {

            // ── Load instructions ───────────────────────────────────
            case SamplerOpcode::LOAD_BOOL:   ip = load<bool>(ip, rows, bc);        break;
            case SamplerOpcode::LOAD_INT8:   ip = load<int8_t>(ip, rows, bc);      break;
            case SamplerOpcode::LOAD_INT16:  ip = load<int16_t>(ip, rows, bc);     break;
            case SamplerOpcode::LOAD_INT32:  ip = load<int32_t>(ip, rows, bc);     break;
            case SamplerOpcode::LOAD_INT64:  ip = load<int64_t>(ip, rows, bc);     break;
            case SamplerOpcode::LOAD_UINT8:  ip = load<uint8_t>(ip, rows, bc);     break;
            case SamplerOpcode::LOAD_UINT16: ip = load<uint16_t>(ip, rows, bc);    break;
            case SamplerOpcode::LOAD_UINT32: ip = load<uint32_t>(ip, rows, bc);    break;
            case SamplerOpcode::LOAD_UINT64: ip = load<uint64_t>(ip, rows, bc);    break;
            case SamplerOpcode::LOAD_FLOAT:  ip = load<float>(ip, rows, bc);       break;
            case SamplerOpcode::LOAD_DOUBLE: ip = load<double>(ip, rows, bc);      break;
            case SamplerOpcode::LOAD_STRING: ip = load<std::string>(ip, rows, bc); break;
            case SamplerOpcode::LOAD_FLOAT16:     ip = load<float16>(ip, rows, bc);     break;
            case SamplerOpcode::LOAD_FLOAT8_E4M3: ip = load<float8_e4m3>(ip, rows, bc); break;
            case SamplerOpcode::LOAD_FLOAT8_E5M2: ip = load<float8_e5m2>(ip, rows, bc); break;

            // ── Constants ───────────────────────────────────────────
            case SamplerOpcode::CONST_BOOL:
                push(SamplerValue::makeBool(*ip++ != 0));
                break;
            case SamplerOpcode::CONST_INT:
                push(SamplerValue::makeInt(readI64(ip))); ip += 8;
                break;
            case SamplerOpcode::CONST_UINT:
                push(SamplerValue::makeUint(readU64(ip))); ip += 8;
                break;
            case SamplerOpcode::CONST_FLOAT:
                push(SamplerValue::makeFloat(readF64(ip))); ip += 8;
                break;
            case SamplerOpcode::CONST_STRING: {
                uint16_t idx = readU16(ip); ip += 2;
                push(SamplerValue::makeString(idx));
                break;
            }

            // ── Arithmetic ──────────────────────────────────────────
            case SamplerOpcode::ADD_INT: {
                auto b = pop(); top().i += b.i; break;
            }
            case SamplerOpcode::ADD_FLOAT: {
                auto b = pop(); top().f += b.f; break;
            }
            case SamplerOpcode::SUB_INT: {
                auto b = pop(); top().i -= b.i; break;
            }
            case SamplerOpcode::SUB_FLOAT: {
                auto b = pop(); top().f -= b.f; break;
            }
            case SamplerOpcode::MUL_INT: {
                auto b = pop(); top().i *= b.i; break;
            }
            case SamplerOpcode::MUL_FLOAT: {
                auto b = pop(); top().f *= b.f; break;
            }
            case SamplerOpcode::DIV_INT: {
                auto b = pop(); auto& a = top();
                if (b.i == 0) {
                    if (policy_ == SamplerErrorPolicy::SATURATE) {
                        a.i = (a.i >= 0) ? std::numeric_limits<int64_t>::max()
                                         : std::numeric_limits<int64_t>::min();
                    } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                        if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                        return SamplerVMResult{true, true, ""};
                    } else {
                        throw std::runtime_error("Sampler: integer division by zero");
                    }
                } else if (a.i == std::numeric_limits<int64_t>::min() && b.i == -1) {
                    if (policy_ == SamplerErrorPolicy::SATURATE) {
                        a.i = std::numeric_limits<int64_t>::max();
                    } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                        if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                        return SamplerVMResult{true, true, ""};
                    } else {
                        throw std::runtime_error("Sampler: integer division overflow");
                    }
                } else {
                    a.i /= b.i;
                }
                break;
            }
            case SamplerOpcode::DIV_FLOAT: {
                auto b = pop(); top().f /= b.f;
                break;
            }
            case SamplerOpcode::MOD_INT: {
                auto b = pop(); auto& a = top();
                if (b.i == 0) {
                    if (policy_ == SamplerErrorPolicy::SATURATE) {
                        a.i = 0;
                    } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                        if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                        return SamplerVMResult{true, true, ""};
                    } else {
                        throw std::runtime_error("Sampler: integer modulo by zero");
                    }
                } else if (a.i == std::numeric_limits<int64_t>::min() && b.i == -1) {
                    if (policy_ == SamplerErrorPolicy::SATURATE) {
                        a.i = 0;
                    } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                        if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                        return SamplerVMResult{true, true, ""};
                    } else {
                        throw std::runtime_error("Sampler: integer modulo overflow");
                    }
                } else {
                    a.i %= b.i;
                }
                break;
            }
            case SamplerOpcode::NEG_INT: {
                auto& v = top();
                if (v.i == std::numeric_limits<int64_t>::min()) {
                    if (policy_ == SamplerErrorPolicy::SATURATE) {
                        v.i = std::numeric_limits<int64_t>::max();
                    } else if (policy_ == SamplerErrorPolicy::SKIP_ROW) {
                        if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = false;
                        return SamplerVMResult{true, true, ""};
                    } else {
                        throw std::runtime_error("Sampler: integer negation overflow");
                    }
                } else {
                    v.i = -v.i;
                }
                break;
            }
            case SamplerOpcode::NEG_FLOAT:
                top().f = -top().f; break;

            // ── Bitwise ─────────────────────────────────────────────
            case SamplerOpcode::BIT_AND: {
                auto b = pop(); top().i &= b.i; break;
            }
            case SamplerOpcode::BIT_OR: {
                auto b = pop(); top().i |= b.i; break;
            }
            case SamplerOpcode::BIT_XOR: {
                auto b = pop(); top().i ^= b.i; break;
            }
            case SamplerOpcode::BIT_NOT:
                top().i = ~top().i; break;
            case SamplerOpcode::BIT_SHL: {
                auto b = pop();
                int64_t shift = (b.i < 0) ? 0 : (b.i > 63) ? 63 : b.i;
                top().i <<= shift; break;
            }
            case SamplerOpcode::BIT_SHR: {
                auto b = pop();
                int64_t shift = (b.i < 0) ? 0 : (b.i > 63) ? 63 : b.i;
                top().i >>= shift; break;
            }

            // ── Promotions ──────────────────────────────────────────
            case SamplerOpcode::PROMOTE_INT_TO_FLOAT: {
                auto& v = top();
                v.f = static_cast<double>(v.i);
                v.tag = SamplerValue::Tag::FLOAT;
                break;
            }
            case SamplerOpcode::PROMOTE_UINT_TO_INT: {
                auto& v = top();
                v.i = static_cast<int64_t>(v.u);
                v.tag = SamplerValue::Tag::INT;
                break;
            }
            case SamplerOpcode::PROMOTE_UINT_TO_FLOAT: {
                auto& v = top();
                v.f = static_cast<double>(v.u);
                v.tag = SamplerValue::Tag::FLOAT;
                break;
            }
            case SamplerOpcode::PROMOTE_BOOL_TO_INT: {
                auto& v = top();
                v.i = v.b ? 1 : 0;
                v.tag = SamplerValue::Tag::INT;
                break;
            }

            // ── Comparisons ─────────────────────────────────────────
            case SamplerOpcode::CMP_EQ_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i == b.i); break;
            }
            case SamplerOpcode::CMP_EQ_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f == b.f); break;
            }
            case SamplerOpcode::CMP_EQ_STRING: {
                auto b = pop(); auto a_copy = pop();
                push(SamplerValue::makeBool(
                    getString(a_copy.string_idx, bc) == getString(b.string_idx, bc)));
                break;
            }
            case SamplerOpcode::CMP_NE_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i != b.i); break;
            }
            case SamplerOpcode::CMP_NE_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f != b.f); break;
            }
            case SamplerOpcode::CMP_NE_STRING: {
                auto b = pop(); auto a_copy = pop();
                push(SamplerValue::makeBool(
                    getString(a_copy.string_idx, bc) != getString(b.string_idx, bc)));
                break;
            }
            case SamplerOpcode::STR_CONTAINS:
            case SamplerOpcode::STR_STARTS_WITH:
            case SamplerOpcode::STR_ENDS_WITH:
            case SamplerOpcode::STR_GLOB: {
                auto b = pop(); top() = matchStrings(op, top(), b, bc); break;
            }
            case SamplerOpcode::CMP_LT_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i < b.i); break;
            }
            case SamplerOpcode::CMP_LT_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f < b.f); break;
            }
            case SamplerOpcode::CMP_LE_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i <= b.i); break;
            }
            case SamplerOpcode::CMP_LE_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f <= b.f); break;
            }
            case SamplerOpcode::CMP_GT_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i > b.i); break;
            }
            case SamplerOpcode::CMP_GT_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f > b.f); break;
            }
            case SamplerOpcode::CMP_GE_INT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.i >= b.i); break;
            }
            case SamplerOpcode::CMP_GE_FLOAT: {
                auto b = pop(); auto& a = top();
                a = SamplerValue::makeBool(a.f >= b.f); break;
            }

            // ── Boolean / Control ───────────────────────────────────
            case SamplerOpcode::POP:
                pop(); break;
            case SamplerOpcode::BOOL_NOT:
                top().b = !top().b; break;
            case SamplerOpcode::BOOL_AND: {
                auto b = pop(); top().b = top().b && b.b; break;
            }
            case SamplerOpcode::BOOL_OR: {
                auto b = pop(); top().b = top().b || b.b; break;
            }
            case SamplerOpcode::CMP_UINT: {
                auto b = pop();
                top() = compareIntegers(static_cast<BinaryOp>(*ip++), top(), b);
                break;
            }
            case SamplerOpcode::EXACT_INT: {
                auto b = pop();
                top() = exactInteger(static_cast<BinaryOp>(*ip++), top(), b);
                break;
            }
            case SamplerOpcode::EXACT_TO_FLOAT: {
                auto& v = top();
                v = SamplerValue::makeFloat(v.tag == SamplerValue::Tag::UINT ? static_cast<double>(v.u) : static_cast<double>(v.i));
                break;
            }
            case SamplerOpcode::JUMP_IF_FALSE: {
                int16_t offset = readI16(ip); ip += 2;
                if (!top().b) ip += offset;
                break;
            }
            case SamplerOpcode::JUMP_IF_TRUE: {
                int16_t offset = readI16(ip); ip += 2;
                if (top().b) ip += offset;
                break;
            }

            // ── Implicit bool conversions ───────────────────────────
            case SamplerOpcode::INT_TO_BOOL: {
                auto& v = top();
                v.b = v.i != 0;
                v.tag = SamplerValue::Tag::BOOL;
                break;
            }
            case SamplerOpcode::UINT_TO_BOOL: {
                auto& v = top();
                v.b = v.u != 0;
                v.tag = SamplerValue::Tag::BOOL;
                break;
            }
            case SamplerOpcode::FLOAT_TO_BOOL: {
                auto& v = top();
                v.b = v.f != 0.0;
                v.tag = SamplerValue::Tag::BOOL;
                break;
            }

            // ── Terminators ─────────────────────────────────────────
            case SamplerOpcode::HALT_COND: {
                if constexpr (Mode == EvalMode::SELECTION) {
                    return makeError("Sampler: HALT_COND in selection bytecode");
                } else {
                    if constexpr (Mode == EvalMode::CONDITIONAL) cond_result = top().b;
                    else                                         stack_[0] = top();
                    sp_ = 0;
                    return SamplerVMResult{};
                }
            }

            case SamplerOpcode::EMIT: {
                if constexpr (Mode == EvalMode::SELECTION) {
                    const uint16_t out_col = readU16(ip); ip += 2;
                    emit(*output_row, out_col, pop(), bc);
                } else {
                    return makeError("Sampler: EMIT/HALT_SEL in conditional bytecode");
                }
                break;
            }

            case SamplerOpcode::HALT_SEL: {
                if constexpr (Mode == EvalMode::SELECTION) {
                    sp_ = 0;
                    return SamplerVMResult{};
                } else {
                    return makeError("Sampler: HALT_SEL in conditional bytecode");
                }
            }

            default:
                return makeError("Sampler: unknown bytecode opcode");
            } // switch
        } // while

#endif  // computed-goto vs switch
    }

} // namespace bcsv
