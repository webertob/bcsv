# Copyright (c) 2025 Tobias Weber <weber.tobias.md@gmail.com>
# 
# This file is part of the BCSV library.
# 
# Licensed under the MIT License. See LICENSE file in the project root 
# for full license information.

# Floor: the oldest CMake that configures and builds this tree — re-verified
# by the ci.yml `min-cmake` job (weekly/manual; ci.yml runs on-demand only).
# Nothing in here needs more than 3.20: the vendored-header SYSTEM includes
# are accepted at the floor (verified on the official 3.20.6 binary, no
# version guard needed), and FetchContent/PkgConfig/Threads:: all predate it.
# The old flat 3.28 came in with the then-current CI image, not with a
# feature, and blocked stock Debian bookworm (3.25.1).
# 3.20 is not the oldest that might work — it is the oldest we test. Every
# distro we point users at meets or exceeds it with its stock CMake (Ubuntu
# 22.04: 3.22, Debian bookworm: 3.25, RHEL 9: 3.26); a floor machine pairs it
# with a GCC 13+ toolchain (the compiler floor in README.md is an independent
# claim). The ...3.28 cap keeps policy defaults identical to the old flat
# requirement on newer CMake.
# Note: `cmake --preset` needs CMake >= 3.21 (this repo's presets, schema v3);
# plain `cmake -S . -B build` works on the floor.
cmake_minimum_required(VERSION 3.20...3.28)

# Extract version from Git tags before project() call
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(GetGitVersion)

# Generate version header from git-derived version into the build tree.
# Build-tree include paths are listed before source-tree paths below so this
# file always shadows the gitignored source-tree fallback copy.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/bcsv/version_generated.h" @ONLY
)

# project() accepts numbers only, so a release candidate's "-rc.N" stays in
# VERSION_STRING (and so in bcsv::version::STRING).
project(bcsv VERSION ${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH} LANGUAGES CXX C)

# Set C++ standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# No C++20 modules in here. CMake >= 3.28 with Ninja would still scan every
# source for them: almost twice the build steps, and an error with Clang when
# clang-scan-deps is not installed. A value set by the user or by a parent
# project wins, and the variable does not leave this directory scope.
if(NOT DEFINED CMAKE_CXX_SCAN_FOR_MODULES)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()

# Set optimization flags
if(MSVC)
    # The larger tools exceed the COFF section limit on ARM64 (error C1128).
    add_compile_options(/bigobj)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /O2 /Ob2 /DNDEBUG")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} /O2 /Ob2 /DNDEBUG")
else()
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG")
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -O3 -DNDEBUG")
endif()

include(FetchContent)

# ============================================================================
# xxHash Library
# ============================================================================
add_library(xxhash STATIC 
    include/xxHash-0.8.3/xxhash.c
)

target_include_directories(xxhash PUBLIC 
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/xxHash-0.8.3>
    $<INSTALL_INTERFACE:include/xxHash-0.8.3>
)

set_target_properties(xxhash PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 99
)

# Optimize xxHash performance
target_compile_definitions(xxhash PUBLIC
    XXH_INLINE_ALL           # Inline functions for better performance
)

# ============================================================================
# LZ4 Library
# ============================================================================
# Require >= 1.9.4: CVE-2021-3520 (LZ4 heap overflow) was fixed in 1.9.4.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LZ4 QUIET liblz4>=1.9.4)
endif()

if(LZ4_FOUND)
    message(STATUS "Found system LZ4 ${LZ4_VERSION} - using system version")
    add_library(lz4_system INTERFACE IMPORTED)
    target_include_directories(lz4_system INTERFACE ${LZ4_INCLUDE_DIRS})
    target_link_directories(lz4_system INTERFACE ${LZ4_LIBRARY_DIRS})
    target_link_libraries(lz4_system INTERFACE ${LZ4_LIBRARIES})
    target_compile_options(lz4_system INTERFACE ${LZ4_CFLAGS_OTHER})
    set(LZ4_TARGET lz4_system)
    set(USING_SYSTEM_LZ4 TRUE)
else()
    message(STATUS "System LZ4 not found or too old (need >= 1.9.4) - using local copy")
    set(LZ4_LOCAL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include/lz4-1.10.0)
    
    add_library(lz4_local STATIC 
        ${LZ4_LOCAL_DIR}/lz4.c
        ${LZ4_LOCAL_DIR}/lz4hc.c
        ${LZ4_LOCAL_DIR}/lz4frame.c
        ${LZ4_LOCAL_DIR}/xxhash.c  # LZ4's internal xxHash (separate from ours)
    )
    
    target_include_directories(lz4_local PUBLIC 
        $<BUILD_INTERFACE:${LZ4_LOCAL_DIR}>
        $<INSTALL_INTERFACE:include/lz4-1.10.0>
    )
    
    # Namespace LZ4's internal xxHash so its global XXH_* symbols cannot
    # collide with the BCSV xxHash target or an inline xxHash in a consumer TU.
    target_compile_definitions(lz4_local PRIVATE XXH_NAMESPACE=LZ4_)
    
    set_target_properties(lz4_local PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_STANDARD 99
    )
    
    set(LZ4_TARGET lz4_local)
    set(USING_SYSTEM_LZ4 FALSE)
endif()

# ============================================================================
# BCSV Library (Header-only interface)
# ============================================================================
add_library(bcsv INTERFACE)
# Same name as the installed package exports, so add_subdirectory()/FetchContent
# consumers and find_package(bcsv) consumers link the same target.
add_library(bcsv::bcsv ALIAS bcsv)

target_include_directories(bcsv INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>  # generated files (e.g. version_generated.h) take precedence
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

# Link dependencies
target_link_libraries(bcsv INTERFACE 
    xxhash        # xxHash64 for checksums
)

# Link LZ4. The local copy is exported with the package; a system liblz4 is
# only needed while building this tree and is resolved again by the installed
# bcsvConfig.cmake (an IMPORTED target cannot be exported and would otherwise
# be emitted as the invalid link item `-llz4_system`).
if(USING_SYSTEM_LZ4)
    target_link_libraries(bcsv INTERFACE $<BUILD_INTERFACE:${LZ4_TARGET}>)
else()
    target_link_libraries(bcsv INTERFACE lz4_local)
endif()

# Threading (required by FileCodecPacketBatch001)
option(BCSV_ENABLE_BATCH_CODEC "Enable the batch file codec (requires threading)" ON)
if(BCSV_ENABLE_BATCH_CODEC)
    find_package(Threads REQUIRED)
    target_link_libraries(bcsv INTERFACE Threads::Threads)
    target_compile_definitions(bcsv INTERFACE BCSV_HAS_BATCH_CODEC=1)
endif()

# AsyncWriter (1.6.1, ADR-0017): a Writer whose back end runs on a worker thread.
# Off for bare-metal targets without <thread>; Writer itself never uses it.
option(BCSV_ENABLE_ASYNC_WRITER "Enable bcsv::AsyncWriter (requires threading)" ON)
if(BCSV_ENABLE_ASYNC_WRITER)
    find_package(Threads REQUIRED)
    target_link_libraries(bcsv INTERFACE Threads::Threads)
    target_compile_definitions(bcsv INTERFACE BCSV_HAS_ASYNC_WRITER=1)
endif()

# zstd for the batch codec: always the bundled copy (docs/adr/0013). Hidden
# symbols, because the process may contain another zstd (PyArrow brings one).
include(CMakeDependentOption)
cmake_dependent_option(BCSV_ENABLE_ZSTD "Enable zstd in the batch file codec" ON
    "BCSV_ENABLE_BATCH_CODEC" OFF)
if(BCSV_ENABLE_ZSTD)
    add_library(zstd_local STATIC include/zstd-1.6.0/zstd.c)
    target_compile_definitions(zstd_local PRIVATE ZSTDLIB_VISIBLE= ZSTDERRORLIB_VISIBLE=)
    set_target_properties(zstd_local PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_STANDARD 99
        C_VISIBILITY_PRESET hidden
    )
    target_link_libraries(bcsv INTERFACE zstd_local)
    target_compile_definitions(bcsv INTERFACE BCSV_HAS_ZSTD=1)
endif()

# Compiler requirements
target_compile_features(bcsv INTERFACE cxx_std_20)

option(BCSV_WERROR "Treat compiler warnings as errors" ON)

if(MSVC)
    target_compile_options(bcsv INTERFACE $<BUILD_INTERFACE:/W4>)
    if(BCSV_WERROR)
        target_compile_options(bcsv INTERFACE $<BUILD_INTERFACE:/WX>)
    endif()
else()
    target_compile_options(bcsv INTERFACE $<BUILD_INTERFACE:-Wall -Wextra -Wpedantic>)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(bcsv INTERFACE $<BUILD_INTERFACE:-fbracket-depth=512>)
    endif()
    # Apple Clang ships libc++ where jthread/stop_token are still experimental
    # (guarded by _LIBCPP_HAS_NO_EXPERIMENTAL_STOP_TOKEN).
    if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(bcsv INTERFACE -fexperimental-library)
    endif()
    if(BCSV_WERROR)
        target_compile_options(bcsv INTERFACE $<BUILD_INTERFACE:-Werror>)
    endif()
endif()

# Enable generation of compile_commands.json
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ============================================================================
# Build Options
# ============================================================================
option(BUILD_EXAMPLES "Build example programs" ON)
if(BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

option(BUILD_TOOLS "Build CLI tools" ON)
if(BUILD_TOOLS)
    add_subdirectory(src/tools)
endif()

option(BUILD_TESTS "Build test programs" ON)
if(BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_subdirectory(tests)
endif()

# Benchmarks pull googlebenchmark in through FetchContent, which runs its own
# compile-and-run probes at configure time. Those fail under a cross-ish
# toolchain - building the Unity plugin against Unity's Linux sysroot, say - and
# take the whole configure down with them, even though nothing in the benchmark
# tree is wanted there. Default ON so existing builds are unchanged.
option(BUILD_BENCHMARKS "Build benchmark programs" ON)
if(BUILD_BENCHMARKS)
    add_subdirectory(benchmark)
endif()

# ============================================================================
# Installation
# ============================================================================
# Install headers — exclude the gitignored source-tree copy of version_generated.h;
# the build-tree copy (correctly stamped from git tags) is installed separately.
# CLI11 is a tools-only build dependency (not part of the library API), so it is
# not shipped with the installed headers.
install(DIRECTORY include/ DESTINATION include
    PATTERN "version_generated.h" EXCLUDE
    PATTERN "CLI11-2.6.2" EXCLUDE)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/include/bcsv/version_generated.h"
    DESTINATION include/bcsv)

include(CMakePackageConfigHelpers)

set(INSTALL_TARGETS bcsv xxhash)

if(NOT USING_SYSTEM_LZ4)
    list(APPEND INSTALL_TARGETS lz4_local)
endif()
if(BCSV_ENABLE_ZSTD)
    list(APPEND INSTALL_TARGETS zstd_local)
endif()

install(TARGETS ${INSTALL_TARGETS} EXPORT bcsvTargets)
install(EXPORT bcsvTargets
    FILE bcsvTargets.cmake
    NAMESPACE bcsv::
    DESTINATION lib/cmake/bcsv)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bcsvConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/bcsvConfig.cmake"
    INSTALL_DESTINATION lib/cmake/bcsv
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/bcsvConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/bcsvConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/bcsvConfigVersion.cmake"
    DESTINATION lib/cmake/bcsv)

# ============================================================================
# C API Shared Library
# ============================================================================
add_library(bcsv_c_api SHARED
    src/bcsv_c_api.cpp
)
add_library(bcsv::bcsv_c_api ALIAS bcsv_c_api)

target_include_directories(bcsv_c_api
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>  # generated files first
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(bcsv_c_api
    PUBLIC bcsv
    PRIVATE xxhash $<BUILD_INTERFACE:${LZ4_TARGET}>
)

# Own inline header code may be inlined/direct-called instead of reached
# through interposable PLT thunks (the per-cell Range-check calls in the
# cell-dispatch helpers). All BCSV inline functions are stateless, so no
# other DSO's definition could change behaviour here.
# ELF-only in practice: Mach-O two-level namespace already binds direct,
# and AppleClang rejects the flag as unused (with -Werror it breaks the
# macOS package builds — shipped CI 1.5.20).
if(NOT MSVC AND NOT APPLE)
    target_compile_options(bcsv_c_api PRIVATE -fno-semantic-interposition)

    # The library's ABI is the bcsv_* C API and nothing else (docs/adr/0007).
    # Re-exported C++ runtime symbols (static libstdc++, vtables, operator
    # new/delete) are interposed by a host process's own runtime copy: one
    # copy constructs an object the other destroys — heap abort. Binding
    # direct calls (-fno-semantic-interposition above) leaves those exports
    # visible; local definitions are the only defence.
    target_link_options(bcsv_c_api PRIVATE
        -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/bcsv_c_api_exports.lds)
    # A linker script passed as a flag is not a tracked dependency; without
    # this, editing the script would not relink an up-to-date library.
    set_property(TARGET bcsv_c_api APPEND PROPERTY LINK_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/bcsv_c_api_exports.lds)
endif()

# Platform-specific properties
if(WIN32)
    set_target_properties(bcsv_c_api PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        OUTPUT_NAME "bcsv_c_api"
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )
else()
    set_target_properties(bcsv_c_api PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        OUTPUT_NAME "bcsv_c_api"
    )
endif()

install(TARGETS bcsv_c_api
    EXPORT bcsvTargets
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)

# Install CLI tools (built by src/tools/CMakeLists.txt)
if(BUILD_TOOLS)
    install(TARGETS
            csv2bcsv
            bcsv2csv
            bcsvHead
            bcsvTail
            bcsvHeader
            bcsvSampler
            bcsvGenerator
            bcsvValidate
            bcsvRepair
            bcsvCast
            bcsvCompare
            bcsvConvert
            bcsvGrep
            bcsvSed
            bcsvPatch
            bcsvMerge
        RUNTIME DESTINATION bin
    )
endif()

# ============================================================================
# License & third-party attribution
# ============================================================================
# BSD-licensed bundled components (LZ4, zstd, xxHash, CLI11) require their copyright
# notice to be reproduced in binary redistributions; those notices are appended
# to the LICENSE file. Install it alongside the binaries.
install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    DESTINATION share/doc/bcsv
)

# ============================================================================
# Test Programs
# ============================================================================
if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME AND BUILD_TESTS)
    # COMMAND names the target, not $<TARGET_FILE:...>: only then does a cross
    # build run the test through CMAKE_CROSSCOMPILING_EMULATOR (qemu, wine).
    add_executable(test_row_api tests/bcsv_c_api_row_test.c)
    target_link_libraries(test_row_api bcsv_c_api)
    target_include_directories(test_row_api PRIVATE ${PROJECT_SOURCE_DIR})
    add_test(NAME test_row_api COMMAND test_row_api)
    
    add_executable(test_c_api tests/bcsv_c_api_test.c)
    target_link_libraries(test_c_api bcsv_c_api)
    target_include_directories(test_c_api PRIVATE ${PROJECT_SOURCE_DIR})
    if(BCSV_ENABLE_BATCH_CODEC)   # writes files of every codec
        add_test(NAME test_c_api COMMAND test_c_api)
    endif()

    add_executable(test_c_api_full tests/bcsv_c_api_full_test.c)
    target_link_libraries(test_c_api_full bcsv_c_api $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:m>)
    target_include_directories(test_c_api_full PRIVATE ${PROJECT_SOURCE_DIR})
    if(BCSV_ENABLE_ZSTD)
        target_compile_definitions(test_c_api_full PRIVATE BCSV_HAS_ZSTD=1)
    endif()
    if(BCSV_ENABLE_BATCH_CODEC)
        add_test(NAME test_c_api_full COMMAND test_c_api_full)
    endif()

    add_executable(test_c_api_defects_1520 tests/bcsv_c_api_defects_1520_test.c)
    target_link_libraries(test_c_api_defects_1520 bcsv_c_api)
    target_include_directories(test_c_api_defects_1520 PRIVATE ${PROJECT_SOURCE_DIR})
    add_test(NAME test_c_api_defects_1520 COMMAND test_c_api_defects_1520)

    # The C side of the cross-language matrix (tests/matrix/README.md).
    add_executable(test_c_api_matrix tests/bcsv_c_api_matrix_test.c)
    target_link_libraries(test_c_api_matrix bcsv_c_api $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:m>)
    target_include_directories(test_c_api_matrix PRIVATE ${PROJECT_SOURCE_DIR})
    target_compile_definitions(test_c_api_matrix PRIVATE
        BCSV_MATRIX_DIR="${PROJECT_SOURCE_DIR}/tests/matrix"
        BCSV_GOLDEN_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/golden/data"
        $<$<BOOL:${BCSV_ENABLE_ZSTD}>:BCSV_HAS_ZSTD=1>)
    set_target_properties(test_c_api_matrix PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    if(BCSV_ENABLE_BATCH_CODEC AND BCSV_ENABLE_ZSTD)   # reads files of every codec
        add_test(NAME test_c_api_matrix COMMAND test_c_api_matrix)
    endif()

    # Export-surface tripwire (docs/adr/0007). Script mode; ELF hosts only.
    if(NOT MSVC AND NOT APPLE)
        add_test(NAME bcsv_c_api_export_surface
                 COMMAND ${CMAKE_COMMAND}
                         -DBCSV_LIBRARY=$<TARGET_FILE:bcsv_c_api>
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/bcsv_c_api_export_test.cmake)
    endif()

    # Ensure C API test executables are co-located with the DLL
    set_target_properties(test_row_api test_c_api test_c_api_full test_c_api_defects_1520 PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )

    # Register examples as CTest tests (self-validating)
    if(BUILD_EXAMPLES)
        set(_EXAMPLE_TARGETS
            quickstart example example_static example_zoh example_zoh_static
            example_delta example_direct_access example_error_handling
            c_api_vectorized_example visitor_examples example_sampler
        )
        foreach(ex IN LISTS _EXAMPLE_TARGETS)
            add_test(NAME "example_${ex}" COMMAND ${ex}
                     WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
        endforeach()
        # Each pair writes and reads the same file in the working directory.
        set_tests_properties(example_example example_example_zoh PROPERTIES
            RESOURCE_LOCK example_flexible.bcsv)
        set_tests_properties(example_example_static example_example_zoh_static PROPERTIES
            RESOURCE_LOCK example_static.bcsv)
    endif()
endif()