# Copyright (c) 2025 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

# ============================================================================
# Modular Benchmark Suite
# ============================================================================
# C++ sources live in benchmark/src/ and are orchestrated by the Python
# harness in benchmark/run.py.
#
# Targets:
#   bench_macro_datasets   – write and read time per dataset profile and mode
#   bench_micro_types      – per-type latency via Google Benchmark
#   bench_generate_csv     – CSV generator for CLI-tool round-trip tests
#   bench_external_csv     – (optional) external CSV library comparison

option(BCSV_BUILD_BENCHMARKS "Build the modular benchmark suite" ON)

if(BCSV_BUILD_BENCHMARKS)
    # Shared dataset profiles (src/shared/test_datasets.hpp)
    # benchmark/src/bench_datasets.hpp is a forwarding include
    set(BCSV_SHARED_DIR ${CMAKE_SOURCE_DIR}/src/shared)

    # --- Macro benchmark: write and read time per dataset profile and mode ---
    add_executable(bench_macro_datasets src/bench_macro_datasets.cpp)
    target_link_libraries(bench_macro_datasets PRIVATE bcsv)
    target_compile_features(bench_macro_datasets PRIVATE cxx_std_20)
    target_include_directories(bench_macro_datasets PRIVATE ${BCSV_SHARED_DIR})
    set_target_properties(bench_macro_datasets PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )
    if(MSVC)
        target_compile_options(bench_macro_datasets PRIVATE /bigobj)
    endif()

    # --- Release gate workloads (wide-idle, string-heavy, open time); see gates.py ---
    add_executable(bench_gate_workloads src/bench_gate_workloads.cpp)
    target_link_libraries(bench_gate_workloads PRIVATE bcsv)
    target_compile_features(bench_gate_workloads PRIVATE cxx_std_20)
    target_include_directories(bench_gate_workloads PRIVATE ${BCSV_SHARED_DIR})
    set_target_properties(bench_gate_workloads PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )
    if(MSVC)
        target_compile_options(bench_gate_workloads PRIVATE /bigobj)
    endif()

    # --- CSV generator for CLI-tool round-trip benchmarks ---
    add_executable(bench_generate_csv src/bench_generate_csv.cpp)
    target_link_libraries(bench_generate_csv PRIVATE bcsv)
    target_compile_features(bench_generate_csv PRIVATE cxx_std_20)
    target_include_directories(bench_generate_csv PRIVATE ${BCSV_SHARED_DIR})
    set_target_properties(bench_generate_csv PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )

    # --- Micro benchmarks: per-type latency via Google Benchmark ---
    option(BCSV_BUILD_MICRO_BENCHMARKS "Build micro-benchmarks (requires Google Benchmark)" ON)

    if(BCSV_BUILD_MICRO_BENCHMARKS)
        find_package(benchmark QUIET)
        if(NOT benchmark_FOUND)
            message(STATUS "Google Benchmark not found, using FetchContent to download...")
            include(FetchContent)
            FetchContent_Declare(
                googlebenchmark
                GIT_REPOSITORY https://github.com/google/benchmark.git
                GIT_TAG v1.9.1
                GIT_SHALLOW TRUE
            )
            set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
            set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
            # Save/restore CMAKE_MODULE_PATH — Google Benchmark ships a
            # GetGitVersion.cmake that collides with the project's one.
            set(_saved_module_path "${CMAKE_MODULE_PATH}")
            set(CMAKE_MODULE_PATH "")
            FetchContent_MakeAvailable(googlebenchmark)
            set(CMAKE_MODULE_PATH "${_saved_module_path}")
        endif()

        add_executable(bench_micro_types src/bench_micro_types.cpp)
        target_link_libraries(bench_micro_types PRIVATE bcsv benchmark::benchmark)
        target_compile_features(bench_micro_types PRIVATE cxx_std_20)
        target_include_directories(bench_micro_types PRIVATE ${BCSV_SHARED_DIR})
        set_target_properties(bench_micro_types PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )

        add_executable(bench_micro_bitset src/bench_micro_bitset.cpp)
        target_link_libraries(bench_micro_bitset PRIVATE bcsv benchmark::benchmark)
        target_compile_features(bench_micro_bitset PRIVATE cxx_std_20)
        set_target_properties(bench_micro_bitset PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )

        add_executable(bench_direct_access src/bench_direct_access.cpp)
        target_link_libraries(bench_direct_access PRIVATE bcsv benchmark::benchmark)
        target_compile_features(bench_direct_access PRIVATE cxx_std_20)
        set_target_properties(bench_direct_access PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )

        add_executable(bench_c_api src/bench_c_api.cpp)
        target_link_libraries(bench_c_api PRIVATE bcsv bcsv_c_api benchmark::benchmark)
        target_compile_features(bench_c_api PRIVATE cxx_std_20)
        target_include_directories(bench_c_api PRIVATE ${CMAKE_SOURCE_DIR})
        set_target_properties(bench_c_api PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )

        add_executable(bench_sampler src/bench_sampler.cpp)
        target_link_libraries(bench_sampler PRIVATE bcsv benchmark::benchmark)
        target_compile_features(bench_sampler PRIVATE cxx_std_20)
        set_target_properties(bench_sampler PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )
    endif()

    # --- Codec comparison benchmark ---
    add_executable(bench_codec_compare src/bench_codec_compare.cpp)
    target_link_libraries(bench_codec_compare PRIVATE bcsv)
    target_compile_features(bench_codec_compare PRIVATE cxx_std_20)
    target_include_directories(bench_codec_compare PRIVATE ${BCSV_SHARED_DIR})
    set_target_properties(bench_codec_compare PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )
    if(MSVC)
        target_compile_options(bench_codec_compare PRIVATE /bigobj)
    endif()

    # --- External CSV library comparison (optional) ---
    option(BCSV_ENABLE_EXTERNAL_CSV_BENCH "Build external CSV library comparison benchmark" OFF)

    if(BCSV_ENABLE_EXTERNAL_CSV_BENCH)
        include(FetchContent)
        FetchContent_Declare(
            csv_parser
            GIT_REPOSITORY https://github.com/vincentlaucsb/csv-parser.git
            GIT_TAG 2.3.0
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(csv_parser)

        add_executable(bench_external_csv src/bench_external_csv.cpp)
        target_link_libraries(bench_external_csv PRIVATE bcsv csv)
        target_compile_features(bench_external_csv PRIVATE cxx_std_20)
        target_include_directories(bench_external_csv PRIVATE ${BCSV_SHARED_DIR})
        set_target_properties(bench_external_csv PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )
    endif()

    # --- External Parquet comparison (optional, system Arrow/Parquet required) ---
    option(BCSV_ENABLE_EXTERNAL_PARQUET_BENCH "Build native Parquet comparison benchmark" OFF)

    if(BCSV_ENABLE_EXTERNAL_PARQUET_BENCH)
        find_package(Arrow CONFIG QUIET)
        find_package(Parquet CONFIG QUIET)

        set(_bcsv_arrow_target "")
        foreach(_candidate Arrow::arrow_shared Arrow::arrow_static)
            if(TARGET ${_candidate})
                set(_bcsv_arrow_target ${_candidate})
                break()
            endif()
        endforeach()

        set(_bcsv_parquet_target "")
        foreach(_candidate Parquet::parquet_shared Parquet::parquet_static)
            if(TARGET ${_candidate})
                set(_bcsv_parquet_target ${_candidate})
                break()
            endif()
        endforeach()

        if(_bcsv_arrow_target STREQUAL "" OR _bcsv_parquet_target STREQUAL "")
            message(FATAL_ERROR
                "BCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON requires Arrow and Parquet C++ development packages "
                "with CMake config files exporting Arrow::arrow_{shared,static} and "
                "Parquet::parquet_{shared,static} targets.")
        endif()

        add_executable(bench_external_parquet src/bench_external_parquet.cpp)
        target_link_libraries(bench_external_parquet PRIVATE bcsv ${_bcsv_arrow_target} ${_bcsv_parquet_target})
        target_compile_features(bench_external_parquet PRIVATE cxx_std_20)
        target_include_directories(bench_external_parquet PRIVATE ${BCSV_SHARED_DIR})
        set_target_properties(bench_external_parquet PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
        )
    endif()
endif()
