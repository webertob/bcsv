/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file allocations.hpp  Counts the memory that a test requests with new, or lets a request fail.
 *
 *  ByteBuffer uses malloc and is not covered. Sanitizers bring their own operator new and must
 *  keep it: there ALLOCATIONS_ARE_COUNTED is false, the count stays 0 and nothing fails.
 */

#include <cstddef>
#include <cstdint>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define BCSV_TEST_SANITIZED
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define BCSV_TEST_SANITIZED
#endif
#endif

namespace bcsv_test {

#ifdef BCSV_TEST_SANITIZED
inline constexpr bool ALLOCATIONS_ARE_COUNTED = false;
#else
inline constexpr bool ALLOCATIONS_ARE_COUNTED = true;
#endif

extern thread_local size_t allocated_bytes;                          ///< by the current thread
extern thread_local size_t allocations_before_failure;               ///< each later one throws std::bad_alloc
inline constexpr size_t    ALLOCATIONS_NEVER_FAIL = SIZE_MAX;

} // namespace bcsv_test
