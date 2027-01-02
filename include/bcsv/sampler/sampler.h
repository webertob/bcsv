/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#pragma once

#include "sampler_ast.h"
#include "sampler_tokenizer.h"
#include "sampler_parser.h"
#include "sampler_types.h"
#include "sampler_compiler.h"
#include "sampler_vm.h"
#include "sampler_window.h"
#include "../reader.h"
#include "../layout.h"
#include "../row.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bcsv {

    // ── Sampler Mode ────────────────────────────────────────────────
    //
    // Mirrors BoundaryMode but uses the plan's public naming.

    enum class SamplerMode : uint8_t {
        TRUNCATE = 0,   // Skip rows where window is incomplete at boundaries
        EXPAND   = 1,   // Clamp out-of-bounds references to edge row
    };

    // ── Compile Result ──────────────────────────────────────────────

    struct SamplerCompileResult {
        bool        success         = true;
        std::string error_msg;           // Empty on success
        size_t      error_position  = 0; // Character offset in expression string
    };

    // ── Sampler ─────────────────────────────────────────────────────
    //
    // Streaming filter-and-project operator. Wraps a Reader and applies
    // a conditional (filter) and/or selection (projection) expression to
    // each row, backed by a bytecode VM and sliding window.
    //
    // Usage:
    //   Reader<Layout> reader;
    //   reader.open("data.bcsv");
    //   Sampler<Layout> sampler(reader);
    //   sampler.setConditional("X[0][0] != X[-1][0]");
    //   sampler.setSelection("X[0][0], X[0][1]");
    //   while (sampler.next()) {
    //       const auto& row = sampler.row();
    //       // use row...
    //   }

    template<LayoutConcept LayoutType = Layout>
    class Sampler {
    public:
        using RowType = typename LayoutType::RowType;

        // ── Construction ────────────────────────────────────────────

        explicit Sampler(Reader<LayoutType>& reader)
            : reader_(reader)
            , mode_(SamplerMode::TRUNCATE)
            , error_policy_(SamplerErrorPolicy::THROW)
            , has_conditional_(false)
            , has_selection_(false)
            , vm_(SamplerErrorPolicy::THROW)
            , source_row_pos_(0)
            , eof_(false)
        {}

        ~Sampler() = default;

        // Non-copyable, movable
        Sampler(const Sampler&) = delete;
        Sampler& operator=(const Sampler&) = delete;
        Sampler(Sampler&&) noexcept = default;
        Sampler& operator=(Sampler&&) noexcept = default;

        // ── Configuration ───────────────────────────────────────────
        //
        // Setting an expression discards the current row; call next() before
        // row(). An expression that does not compile is removed.

        /// The value of $name in expressions that are set after this. `name` has letters, digits and '_'.
        void setParameter(const std::string& name, LiteralValue value) { parameters_[name] = std::move(value); }

        SamplerCompileResult setConditional(std::string_view expr);
        const std::string& getConditional() const { return cond_expr_; }

        SamplerCompileResult setSelection(std::string_view expr);
        const std::string& getSelection() const { return sel_expr_; }

        void setMode(SamplerMode mode) {
            mode_ = mode;
            if (window_) window_->setMode(toBoundaryMode());   // of an expression that is already set
        }
        SamplerMode getMode() const { return mode_; }

        void setErrorPolicy(SamplerErrorPolicy policy) {
            error_policy_ = policy;
            vm_ = SamplerVM(policy);
        }
        SamplerErrorPolicy getErrorPolicy() const { return error_policy_; }

        // ── Output Schema ───────────────────────────────────────────

        const Layout& outputLayout() const { return output_layout_; }

        // ── Iteration ───────────────────────────────────────────────

        bool next();
        /// next() ends behind this many rows of the source, so that it does not go on reading for rows that nobody wants.
        void setRowLimit(uint64_t rows) { row_limit_ = rows; }

        /// The projected row, or without a selection the source row X[0]. With a
        /// lookahead the reader is already further on.
        const Row& row() const {
            // The output row can be left over from an earlier selection.
            if (output_row_ && has_selection_ && (window_ || !sel_passthrough_)) return *output_row_;
            return window_ ? window_->current() : reader_.row();
        }
        /// 1-based position of X[0] in the source.
        size_t sourceRowPos() const { return source_row_pos_; }

        // ── Bulk ────────────────────────────────────────────────────

        std::vector<Row> bulk() {
            std::vector<Row> result;
            while (next()) {
                result.push_back(row());
            }
            return result;
        }

        // ── Fast-path queries ────────────────────────────────────────

        /// True if conditional is trivially always-true (e.g. "true")
        bool isConditionalPassthrough() const { return cond_passthrough_; }

        /// True if selection just copies all columns from current row
        bool isSelectionPassthrough() const { return sel_passthrough_; }

        // ── Diagnostics ─────────────────────────────────────────────

        std::string disassemble() const {
            std::string out;
            if (has_conditional_) {
                out += "=== Conditional Bytecode ===\n";
                out += BytecodeCompiler<LayoutType>::disassemble(cond_bytecode_);
            }
            if (has_selection_) {
                out += "=== Selection Bytecode ===\n";
                out += BytecodeCompiler<LayoutType>::disassemble(sel_bytecode_);
            }
            return out;
        }

        size_t windowCapacity() const { return window_ ? window_->capacity() : 0; }

    private:
        /// reader_.readNext() within the row limit; what the expressions look ahead comes on top of that.
        bool readRow() {
            const uint64_t rows = reader_.rowPos();
            return (rows < row_limit_ || (window_ && rows - row_limit_ < static_cast<uint64_t>(window_->lookahead()))) && reader_.readNext();
        }

        Reader<LayoutType>&    reader_;
        SamplerMode            mode_;
        SamplerErrorPolicy     error_policy_;

        // Expression sources
        std::string            cond_expr_;
        std::string            sel_expr_;

        // Compiled state
        bool                   has_conditional_;
        bool                   has_selection_;
        SamplerBytecode        cond_bytecode_;
        SamplerBytecode        sel_bytecode_;
        SamplerParameters      parameters_;

        // Per-expression offsets for R3 (recalculate on re-set)
        int16_t                cond_min_offset_ = 0;
        int16_t                cond_max_offset_ = 0;
        int16_t                sel_min_offset_  = 0;
        int16_t                sel_max_offset_  = 0;

        // Window
        std::unique_ptr<RowWindow> window_;
        int16_t                min_offset_ = 0;
        int16_t                max_offset_ = 0;

        // VM — reused across next() calls (B4)
        SamplerVM              vm_;

        // Output
        Layout                 output_layout_;
        std::unique_ptr<Row>   output_row_;

        // State
        size_t                 source_row_pos_;
        uint64_t               row_limit_ = std::numeric_limits<uint64_t>::max();
        bool                   eof_;
        bool                   draining_ = false;  // B3: draining phase after EOF

        // Fast-path flags (detected after compilation)
        bool                   cond_passthrough_ = false;  // conditional always true
        bool                   sel_passthrough_  = false;  // selection copies all cols from X[0]

        // ── Internal helpers ────────────────────────────────────────

        void rebuildWindow();
        void dropExpression(bool& has_expression);
        bool evalCurrentRow();
        void recalculateOffsets();

        static void buildOutputLayout(const SelectionExpr& sel,
                                      const LayoutType& src_layout,
                                      Layout& out_layout);

        BoundaryMode toBoundaryMode() const {
            return (mode_ == SamplerMode::EXPAND) ? BoundaryMode::EXPAND : BoundaryMode::TRUNCATE;
        }

        // Fast-path detection
        static bool detectCondPassthrough(const SamplerBytecode& bc);
        static bool detectSelPassthrough(const SamplerBytecode& bc,
                                         size_t col_count);
    };

} // namespace bcsv
