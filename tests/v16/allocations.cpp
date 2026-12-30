/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file allocations.cpp  The operator new of the test program, see support/allocations.hpp. */

#include "support/allocations.hpp"

#include <cstdlib>
#include <new>

namespace bcsv_test {
thread_local size_t allocated_bytes = 0;
thread_local size_t allocations_before_failure = ALLOCATIONS_NEVER_FAIL;
} // namespace bcsv_test

#ifndef BCSV_TEST_SANITIZED
// Not inlined: GCC otherwise sees free() meet a pointer from new and, in a
// Release build, rejects it as mismatched (-Werror=mismatched-new-delete).
// MSVC has no such warning and would object to the attribute here.
#ifdef __GNUC__
#define BCSV_TEST_NOINLINE __attribute__((noinline))
#else
#define BCSV_TEST_NOINLINE
#endif
BCSV_TEST_NOINLINE void* operator new(size_t size) {
    using namespace bcsv_test;
    if (allocations_before_failure != ALLOCATIONS_NEVER_FAIL) {
        if (allocations_before_failure == 0) throw std::bad_alloc();
        --allocations_before_failure;
    }
    allocated_bytes += size;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
BCSV_TEST_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
BCSV_TEST_NOINLINE void operator delete(void* p, size_t) noexcept { std::free(p); }
#endif
