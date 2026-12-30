/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/// @file row_codec_delta003_small_layouts_test.cpp
/// @brief Small static layouts with Delta003, compiled with -O2 in every build (tests/CMakeLists.txt).
///
/// The build is the test: with -O2, GCC reports impossible overflows (-Wstringop-overflow) if the
/// codec compiles the loops of types that the layout does not have.

#include <bcsv/bcsv.h>
#include <bcsv/codec_row/row_codec_delta003.hpp>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace {

using namespace bcsv;

template<typename LayoutT>
class CodecDelta003SmallLayouts : public ::testing::Test {};

using SmallLayouts = ::testing::Types<LayoutStatic<int8_t>, LayoutStatic<bool, bool>, LayoutStatic<float>,
                                      LayoutStatic<uint8_t, int16_t>, LayoutStatic<std::string>>;
TYPED_TEST_SUITE(CodecDelta003SmallLayouts, SmallLayouts);

TYPED_TEST(CodecDelta003SmallLayouts, RoundTrip) {
    using RowType = typename TypeParam::RowType;
    const TypeParam layout;
    RowCodecDelta003<TypeParam> encoder, decoder;
    encoder.setup(layout);
    decoder.setup(layout);
    RowType row(layout), decoded(layout);
    ByteBuffer buffer;
    for (int i = 0; i < 5; ++i) {
        row.visit([&](size_t, auto& cell) {
            using T = std::decay_t<decltype(cell)>;
            if constexpr (std::is_same_v<T, std::string>) cell = std::to_string(i / 2);
            else cell = static_cast<T>(i / 2);
        });
        decoder.deserialize(encoder.serialize(row, buffer), decoded);
        row.visitConst([&](size_t column, const auto& value) {
            EXPECT_EQ(decoded.template get<std::decay_t<decltype(value)>>(column), value) << "row " << i;
        });
    }
}

} // namespace
