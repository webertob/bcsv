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
 * @file row_codec_dispatch.h
 * @brief RowCodecDispatch — runtime codec selection with managed lifetime.
 *
 * Runtime codec selection happens once (typically at file-open time) and hot
 * loops dispatch through pre-bound function pointers (serialize/deserialize/reset)
 * without per-row branching.
 *
 * Writer remains compile-time codec bound. This dispatch is intended for Reader
 * side runtime codec selection and similar runtime-driven paths.
 */

#include "row_codec_flat001.h"
#include "row_codec_zoh001.h"
#include "row_codec_delta002.h"
#include "row_codec_delta003.h"
#include "../definitions.h"

#include <cassert>
#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bcsv {

// RowCodecId is defined in definitions.h (alongside resolveRowCodecId)

template<typename LayoutType>
class RowCodecDispatch {
    using RowType = typename LayoutType::RowType;

public:
    using SerializeFn = std::span<std::byte> (*)(void* codec, RowType& row, ByteBuffer& buffer);
    using DeserializeFn = void (*)(void* codec, std::span<const std::byte> buffer, RowType& row);
    using ResetFn = void (*)(void* codec);
    using DestroyFn = void (*)(void* codec);
    using CloneFn = void* (*)(const void* codec);
    using SetDecodeMaskFn = void (*)(void* codec, const std::vector<bool>& wanted);

    RowCodecDispatch() = default;
    explicit RowCodecDispatch(const LayoutType& layout) : layout_(&layout) {}
    ~RowCodecDispatch() { destroy(); }

    RowCodecDispatch(const RowCodecDispatch& other) {
        copyFrom(other);
    }

    RowCodecDispatch& operator=(const RowCodecDispatch& other) {
        if (this != &other) {
            destroy();
            copyFrom(other);
        }
        return *this;
    }

    RowCodecDispatch(RowCodecDispatch&& other) noexcept {
        moveFrom(std::move(other));
    }

    RowCodecDispatch& operator=(RowCodecDispatch&& other) noexcept {
        if (this != &other) {
            destroy();
            moveFrom(std::move(other));
        }
        return *this;
    }

    void setLayout(const LayoutType& layout) noexcept {
        layout_ = &layout;
    }

    void setup(RowCodecId id) {
        if (!layout_) {
            throw std::logic_error("RowCodecDispatch::setup() failed: layout is not set");
        }

        destroy();
        switch (id) {
            case RowCodecId::FLAT001:  return bind<RowCodecFlat001<LayoutType>>(id);
            case RowCodecId::ZOH001:   return bind<RowCodecZoH001<LayoutType>>(id);
            case RowCodecId::DELTA002: return bind<RowCodecDelta002<LayoutType>>(id);
            case RowCodecId::DELTA003: return bind<RowCodecDelta003<LayoutType>>(id);
        }
        throw std::logic_error("RowCodecDispatch::setup() failed: unsupported codec id");
    }

    void setup(RowCodecId id, const LayoutType& layout) {
        layout_ = &layout;
        setup(id);
    }

    void selectCodec(FileFlags flags, const LayoutType& layout) {
        setup(resolveRowCodecId(flags), layout);
    }

    void destroy() noexcept {
        if (ctx_ != nullptr && destroy_fn_ != nullptr) {
            destroy_fn_(ctx_);
        }
        ctx_ = nullptr;
        serialize_fn_ = nullptr;
        deserialize_fn_ = nullptr;
        reset_fn_ = nullptr;
        destroy_fn_ = nullptr;
        clone_fn_ = nullptr;
        set_decode_mask_fn_ = nullptr;
    }

    std::span<std::byte> serialize(RowType& row, ByteBuffer& buffer) const {
        assert(ctx_ != nullptr && serialize_fn_ != nullptr && "RowCodecDispatch::serialize() before setup()");
        return serialize_fn_(ctx_, row, buffer);
    }

    void deserialize(std::span<const std::byte> buffer, RowType& row) const {
        assert(ctx_ != nullptr && deserialize_fn_ != nullptr && "RowCodecDispatch::deserialize() before setup()");
        deserialize_fn_(ctx_, buffer, row);
    }

    void reset() const {
        assert(ctx_ != nullptr && reset_fn_ != nullptr && "RowCodecDispatch::reset() before setup()");
        reset_fn_(ctx_);
    }

    bool isSetup() const noexcept { return ctx_ != nullptr; }
    /// Column-projected decode (ADR-0018, 1.6.1): forward a column mask to the
    /// Delta002 decoder; codecs without a mask decode every column.
    void setDecodeMask(const std::vector<bool>& wanted) const {
        if (ctx_ != nullptr && set_decode_mask_fn_ != nullptr)
            set_decode_mask_fn_(ctx_, wanted);
    }
    bool isZoH() const noexcept { return isSetup() && codec_id_ == RowCodecId::ZOH001; }
    bool isFlat() const noexcept { return isSetup() && codec_id_ == RowCodecId::FLAT001; }
    RowCodecId codecId() const noexcept { return codec_id_; }

private:
    const LayoutType* layout_{nullptr};
    RowCodecId codec_id_{RowCodecId::FLAT001};
    void* ctx_{nullptr};
    SerializeFn serialize_fn_{nullptr};
    DeserializeFn deserialize_fn_{nullptr};
    ResetFn reset_fn_{nullptr};
    DestroyFn destroy_fn_{nullptr};
    CloneFn clone_fn_{nullptr};
    SetDecodeMaskFn set_decode_mask_fn_{nullptr};

    template<typename Codec>
    void bind(RowCodecId id) {
        auto codec = std::make_unique<Codec>();
        codec->setup(*layout_);
        ctx_ = codec.release();
        codec_id_ = id;
        serialize_fn_   = [](void* c, RowType& row, ByteBuffer& buffer) { return static_cast<Codec*>(c)->serialize(row, buffer); };
        deserialize_fn_ = [](void* c, std::span<const std::byte> buffer, RowType& row) { static_cast<Codec*>(c)->deserialize(buffer, row); };
        reset_fn_       = [](void* c) { static_cast<Codec*>(c)->reset(); };
        destroy_fn_     = [](void* c) { delete static_cast<Codec*>(c); };
        clone_fn_       = [](const void* c) -> void* { return new Codec(*static_cast<const Codec*>(c)); };
        if constexpr (requires(Codec& codec, const std::vector<bool>& wanted) {
            codec.setDecodeMask(wanted);
        }) {
            set_decode_mask_fn_ = [](void* c, const std::vector<bool>& wanted) {
                static_cast<Codec*>(c)->setDecodeMask(wanted);
            };
        } else {
            set_decode_mask_fn_ = nullptr;
        }
    }

    void copyFrom(const RowCodecDispatch& other) {
        layout_ = other.layout_;
        codec_id_ = other.codec_id_;
        serialize_fn_ = other.serialize_fn_;
        deserialize_fn_ = other.deserialize_fn_;
        reset_fn_ = other.reset_fn_;
        destroy_fn_ = other.destroy_fn_;
        clone_fn_ = other.clone_fn_;
        set_decode_mask_fn_ = other.set_decode_mask_fn_;

        if (other.ctx_ != nullptr && clone_fn_ != nullptr) {
            ctx_ = clone_fn_(other.ctx_);
        } else {
            ctx_ = nullptr;
        }
    }

    void moveFrom(RowCodecDispatch&& other) noexcept {
        layout_ = other.layout_;
        codec_id_ = other.codec_id_;
        ctx_ = other.ctx_;
        serialize_fn_ = other.serialize_fn_;
        deserialize_fn_ = other.deserialize_fn_;
        reset_fn_ = other.reset_fn_;
        destroy_fn_ = other.destroy_fn_;
        clone_fn_ = other.clone_fn_;
        set_decode_mask_fn_ = other.set_decode_mask_fn_;

        other.ctx_ = nullptr;
        other.set_decode_mask_fn_ = nullptr;
        other.serialize_fn_ = nullptr;
        other.deserialize_fn_ = nullptr;
        other.reset_fn_ = nullptr;
        other.destroy_fn_ = nullptr;
        other.clone_fn_ = nullptr;
    }
};

} // namespace bcsv
