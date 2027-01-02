/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include "sampler_compiler.h"
#include "sampler_ast.h"
#include "../row.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <functional>
#include <stdexcept>
#include <array>
#include <unordered_map>

namespace bcsv {

    // ── VM Value ────────────────────────────────────────────────────
    //
    // Raw discriminated union — std::variant rejected for hot-loop
    // performance. The VM already knows the exact type of each stack
    // slot from bytecode compilation, so variant's safety overhead
    // provides no benefit.

    struct SamplerValue {
        enum class Tag : uint8_t { BOOL, INT, UINT, FLOAT, STRING };
        Tag tag;
        union {
            bool     b;
            int64_t  i;
            uint64_t u;
            double   f;
        };
        uint16_t string_idx = 0;  // valid when tag == STRING

        static SamplerValue makeBool(bool v)     { SamplerValue s; s.tag = Tag::BOOL;  s.b = v; return s; }
        static SamplerValue makeInt(int64_t v)   { SamplerValue s; s.tag = Tag::INT;   s.i = v; return s; }
        static SamplerValue makeUint(uint64_t v) { SamplerValue s; s.tag = Tag::UINT;  s.u = v; return s; }
        static SamplerValue makeFloat(double v)  { SamplerValue s; s.tag = Tag::FLOAT; s.f = v; return s; }
        static SamplerValue makeString(uint16_t idx) { SamplerValue s; s.tag = Tag::STRING; s.string_idx = idx; s.i = 0; return s; }
    };

    namespace detail {
    /// Whether all of `text` matches `pattern`: * stands for any characters, ? for one byte.
    inline bool globMatches(std::string_view pattern, std::string_view text) {
        size_t p = 0, t = 0;
        size_t star = pattern.npos, resume = 0;   // the last *, and where in text it ends
        while (t < text.size()) {
            if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                resume = t;
            } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
                ++p;
                ++t;
            } else if (star != pattern.npos) {
                p = star + 1;
                t = ++resume;
            } else {
                return false;
            }
        }
        return pattern.find_first_not_of('*', p) == pattern.npos;
    }
    } // namespace detail

    // ── Error Policy ────────────────────────────────────────────────

    enum class SamplerErrorPolicy : uint8_t {
        THROW,      // Throw std::runtime_error on runtime errors (div by zero)
        SKIP_ROW,   // Skip the current row (conditional → false, selection → skip)
        SATURATE,   // Replace with max/min value (div by zero → INT64_MAX / ±Inf)
    };

    // ── VM Result ───────────────────────────────────────────────────

    struct SamplerVMResult {
        bool     success    = true;
        bool     skip_row   = false;
        std::string error;
    };

    // ── Forward declarations ────────────────────────────────────────
    class Row;

    // ── Row Accessor ────────────────────────────────────────────────
    //
    // The VM needs a way to access rows by offset. This is provided
    // by the RowWindow (sampler_window.h), but the VM interface is
    // generic: any callable that returns a const Row& given an offset.

    using RowAccessor = std::function<const Row&(int16_t row_offset)>;

    // ── VM Class ────────────────────────────────────────────────────

    class SamplerVM {
    public:
        explicit SamplerVM(SamplerErrorPolicy policy = SamplerErrorPolicy::THROW)
            : policy_(policy) {}

        /// Evaluate a conditional bytecode program. Returns true if the row passes.
        template<typename Accessor>
        SamplerVMResult evalConditional(
            const SamplerBytecode& bc,
            const Accessor& rows,
            bool& result);

        /// Evaluate a selection bytecode program, writing output values to output_row.
        template<typename Accessor>
        SamplerVMResult evalSelection(
            const SamplerBytecode& bc,
            const Accessor& rows,
            Row& output_row);

        /// Evaluate a program of BytecodeCompiler::compileValue().
        template<typename Accessor>
        SamplerVMResult evalValue(
            const SamplerBytecode& bc,
            const Accessor& rows,
            SamplerValue& value);

        /// The text of a STRING from `bc`, until the next evaluation.
        const std::string& text(const SamplerValue& value, const SamplerBytecode& bc) const { return getString(value.string_idx, bc); }

    private:
        SamplerErrorPolicy policy_;

        // Value stack — fixed-size, typical depth 4–8
        static constexpr size_t MAX_STACK = SAMPLER_MAX_STACK;
        std::array<SamplerValue, MAX_STACK> stack_;
        size_t sp_ = 0;  // stack pointer (points to next free slot)

        // String working set — strings referenced during evaluation
        std::vector<std::string> strings_;
        // Dedup map: maps source string → index in strings_ (I4)
        std::unordered_map<std::string, uint16_t> string_dedup_;

        // ── Eval mode (I1) ──────────────────────────────────────────

        enum class EvalMode : uint8_t { CONDITIONAL, SELECTION, VALUE };   // a VALUE stays in stack_[0]

        /// Unified dispatch loop for all of them
        template<EvalMode Mode, typename Accessor>
        SamplerVMResult dispatch(
            const SamplerBytecode& bc,
            const Accessor& rows,
            bool& cond_result,
            Row* output_row);

        /// Runs LOAD_xxx for a column of type T with the operands at `ip`. Returns their end.
        template<typename T, typename Accessor>
        BCSV_ALWAYS_INLINE const uint8_t* load(const uint8_t* ip, const Accessor& rows, const SamplerBytecode& bc);

        /// Runs EMIT: stores `value` in a cell of the output row.
        void emit(Row& row, uint16_t col, const SamplerValue& value, const SamplerBytecode& bc);

        /// Runs CMP_UINT: compares two integers, int64 or uint64, by their values.
        static SamplerValue compareIntegers(BinaryOp op, SamplerValue a, SamplerValue b);

        /// Runs EXACT_INT: `a` op `b` as an int64 or, if it is larger, as an uint64. Throws if neither can hold it.
        static SamplerValue exactInteger(BinaryOp op, SamplerValue a, SamplerValue b);

        /// Runs STR_xxx: whether string `a` contains, starts with, ends with or matches string `b`.
        SamplerValue matchStrings(SamplerOpcode op, SamplerValue a, SamplerValue b, const SamplerBytecode& bc) const;

        // ── Stack operations ────────────────────────────────────────

        // No checks here: dispatch() only runs verified programs, and
        // verifySamplerBytecode() has proven the stack depth of every instruction.
        // Always inline: dispatch() has more than 50 calls, and GCC otherwise makes
        // some of them real calls, which ones depending on the rest of the program.
        BCSV_ALWAYS_INLINE void push(SamplerValue v)  { stack_[sp_++] = v; }
        BCSV_ALWAYS_INLINE SamplerValue pop()         { return stack_[--sp_]; }
        BCSV_ALWAYS_INLINE SamplerValue& top()        { return stack_[sp_ - 1]; }
        const SamplerValue& top() const { return stack_[sp_ - 1]; }

        /// Verify a program that did not come from BytecodeCompiler. Stack
        /// violations throw, anything else malformed is returned as an error.
        template<EvalMode Mode>
        SamplerVMResult verifyUntrusted(const SamplerBytecode& bc) {
            constexpr bool cond = Mode != EvalMode::SELECTION;
            switch (verifySamplerBytecode(bc)) {
                case SamplerBytecodeError::NONE:
                    return SamplerVMResult{};
                case SamplerBytecodeError::EMPTY:
                    return makeError(cond ? "Sampler: empty conditional bytecode"
                                          : "Sampler: empty selection bytecode");
                case SamplerBytecodeError::UNKNOWN_OPCODE:
                    return makeError("Sampler: unknown bytecode opcode");
                case SamplerBytecodeError::TRUNCATED:
                    return makeError("Sampler: truncated bytecode instruction");
                case SamplerBytecodeError::BAD_JUMP:
                    return makeError("Sampler: invalid jump target in bytecode");
                case SamplerBytecodeError::BAD_STRING_INDEX:
                    return makeError("Sampler: string constant index out of range");
                case SamplerBytecodeError::STACK_UNDERFLOW:
                    throw std::runtime_error("Sampler VM: stack underflow");
                case SamplerBytecodeError::STACK_OVERFLOW:
                    throw std::runtime_error("Sampler: stack overflow (depth exceeds 32)");
                case SamplerBytecodeError::NOT_TERMINATED:
                    break;
            }
            return makeError(cond
                ? "Sampler: conditional bytecode did not terminate with HALT_COND"
                : "Sampler: selection bytecode did not terminate with HALT_SEL");
        }

        // ── Inline read helpers ─────────────────────────────────────

        static int16_t readI16(const uint8_t* p) {
            uint16_t u = static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
            int16_t v; std::memcpy(&v, &u, 2); return v;
        }

        static uint16_t readU16(const uint8_t* p) {
            return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
        }

        static int64_t readI64(const uint8_t* p) {
            int64_t v; std::memcpy(&v, p, 8); return v;
        }

        static uint64_t readU64(const uint8_t* p) {
            uint64_t v; std::memcpy(&v, p, 8); return v;
        }

        static double readF64(const uint8_t* p) {
            double v; std::memcpy(&v, p, 8); return v;
        }

        // ── Runtime error handling ──────────────────────────────────

        SamplerVMResult makeError(const std::string& msg) {
            SamplerVMResult r;
            r.success = false;
            r.error = msg;
            return r;
        }

        // ── String pool helpers (I4: dedup via hash map) ────────────

        uint16_t internString(const std::string& s) {
            auto it = string_dedup_.find(s);
            if (it != string_dedup_.end())
                return it->second;
            if (strings_.size() >= std::numeric_limits<uint16_t>::max()) [[unlikely]]
                throw std::runtime_error("Sampler VM: runtime string pool overflow");
            uint16_t idx = static_cast<uint16_t>(strings_.size());
            strings_.push_back(s);
            string_dedup_[s] = idx;
            return idx;
        }

        const std::string& getString(uint16_t idx, const SamplerBytecode& bc) const {
            // String indices < bc.string_pool.size() refer to constants
            if (idx < bc.string_pool.size())
                return bc.string_pool[idx];
            // Indices beyond refer to runtime strings
            const size_t runtime_idx = static_cast<size_t>(idx) - bc.string_pool.size();
            if (runtime_idx >= strings_.size()) [[unlikely]]
                throw std::runtime_error("Sampler VM: string index out of range");
            return strings_[runtime_idx];
        }
    };

} // namespace bcsv
