# Google Test Framework
find_package(GTest QUIET)
if(NOT GTest_FOUND)
    message(STATUS "Google Test not found, using FetchContent to download...")
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()

# Copyright (c) 2025 Tobias Weber <weber.tobias.md@gmail.com>
# 
# This file is part of the BCSV library.
# 
# Licensed under the MIT License. See LICENSE file in the project root 
# for full license information.

# Tests CMakeLists.txt

option(BCSV_ENABLE_STRESS_TESTS "Enable time-consuming stress tests and benchmarks" OFF)

set(TEST_SOURCES
    bcsv_comprehensive_test.cpp
    vectorized_access_test.cpp
    row_parameterized_test.cpp
    vle_template_test.cpp
    lz4_stream_test.cpp
    file_footer_test.cpp
    error_handling_test.cpp
    layout_sync_test.cpp
    bitset_test.cpp
    visit_test.cpp
    row_codec_flat001_test.cpp
    row_codec_zoh001_test.cpp
    row_codec_delta002_test.cpp
    codec_dispatch_test.cpp
    layout_guard_test.cpp
    review_fixes_test.cpp
    writer_reader_test.cpp
    file_codec_test.cpp
    csv_reader_writer_test.cpp
    bench_dataset_profiles_test.cpp
    file_header_byte_buffer_test.cpp
    direct_access_test.cpp
    stream_operator_test.cpp
    sampler_test.cpp
    defects_1528_test.cpp
    bcsv_coverage_gaps_test.cpp
    repair_test.cpp
    unclosed_file_test.cpp
    batch_codec_recovery_test.cpp
    flush_async_test.cpp
    format_hardening_test.cpp
    failed_row_test.cpp
    version_gate_test.cpp
    nan_inf_test.cpp
    charconv_compat_test.cpp
    test_cast.cpp
    type_probe_test.cpp
    golden_compat_test.cpp
    golden_legacy_test.cpp
    json_escape_test.cpp
    csv_writer_fail_test.cpp
)

if(BCSV_ENABLE_STRESS_TESTS)
    list(APPEND TEST_SOURCES lz4_stress_test.cpp)
    set_source_files_properties(v16/footer_metadata_test.cpp PROPERTIES COMPILE_DEFINITIONS BCSV_ENABLE_STRESS_TESTS)
endif()

# Tests of the 1.6 development go to v16/; new files there are picked up without
# editing this list. Shared helpers are headers in v16/support/.
file(GLOB V16_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/v16/*.cpp")
list(APPEND TEST_SOURCES ${V16_TEST_SOURCES})
# GCC gives the warnings that this file checks for only with -O2.
set_source_files_properties(v16/row_codec_delta003_small_layouts_test.cpp PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-O2>")

add_executable(bcsv_gtest ${TEST_SOURCES})

# Link the bcsv library and Google Test (imported targets; both find_package
# and FetchContent's googletest provide GTest::gtest / GTest::gtest_main).
if(TARGET GTest::gtest AND TARGET GTest::gtest_main)
    target_link_libraries(bcsv_gtest PRIVATE
        bcsv
        GTest::gtest
        GTest::gtest_main
    )
else()
    target_link_libraries(bcsv_gtest PRIVATE
        bcsv
        gtest
        gtest_main
    )
endif()

# Abort on an index outside of a container, e.g. &buffer[0] of an empty one.
target_compile_definitions(bcsv_gtest PRIVATE $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)

# The tests run the CLI tools; make sure building the test target alone builds
# them too (when tools are enabled).
if(TARGET bcsvRepair)
    add_dependencies(bcsv_gtest csv2bcsv bcsv2csv bcsvHead bcsvTail bcsvHeader bcsvSampler
                     bcsvValidate bcsvRepair bcsvCompare bcsvCast bcsvConvert)
    target_compile_definitions(bcsv_gtest PRIVATE BCSV_TOOL_DIR="$<TARGET_FILE_DIR:bcsvRepair>")
endif()

# golden_compat_test.cpp and golden_legacy_test.cpp read the committed files of
# released versions, also with the tools.
target_compile_definitions(bcsv_gtest PRIVATE
    BCSV_GOLDEN_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/data")

# Prints hashes of files that must have the same bytes on every platform.
add_executable(write_reference_files v16/support/write_reference_files.cpp)
target_link_libraries(write_reference_files PRIVATE bcsv)
set_target_properties(write_reference_files PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Readers of released versions for the tests in v16/ (skipped without the tags)
add_subdirectory(compat)
add_subdirectory(fuzz)

include(GoogleTest)
gtest_discover_tests(bcsv_gtest DISCOVERY_TIMEOUT 60)

# Cross-platform integration tests (pytest)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    add_test(NAME pytest_cli_tools
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_cli_tools.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_cli_tools PROPERTIES
        TIMEOUT 900   # hundreds of tool runs; a Debug build on a slow host needs minutes
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )

    add_test(NAME pytest_sampler
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_sampler.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_sampler PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )

    add_test(NAME pytest_validate
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_validate.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_validate PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )

    # Without zstd the tools cannot write the files of the zstd cases.
    if(NOT BCSV_ENABLE_ZSTD)
        set_property(TEST pytest_cli_tools pytest_validate APPEND PROPERTY
            ENVIRONMENT "PYTEST_ADDOPTS=-k 'not zstd'")
    endif()

    add_test(NAME pytest_cast
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_cast.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_cast PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )

    add_test(NAME pytest_compare
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_compare.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_compare PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )

    # The benchmark scripts decide what counts as a regression. Tests of the
    # Python code only: nothing is built or timed.
    add_test(NAME pytest_benchmark_tools
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${PROJECT_SOURCE_DIR}/benchmark/tests" -q
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_benchmark_tools PROPERTIES TIMEOUT 120)

    # The version spelling (X.Y.Z and X.Y.Z-rc.N) is repeated in CMake, Python
    # and the packaging scripts; this holds the copies to the same cases.
    add_test(NAME pytest_versions
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_versions.py" -q
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_versions PROPERTIES TIMEOUT 120
        ENVIRONMENT "BCSV_CMAKE=${CMAKE_COMMAND}")

    # Only a vX.Y.Z tag may publish. Skipped without PyYAML; ci.yml has it.
    add_test(NAME pytest_publishing_guards
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_publishing_guards.py" -q
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_publishing_guards PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 5)

    # Installs this build to a temporary prefix and consumes it from a separate
    # project. Needs a native Unix toolchain, so it is not registered for
    # Windows or cross builds; the consumer uses the batch codec and zstd.
    if(NOT WIN32 AND NOT CMAKE_CROSSCOMPILING AND BUILD_TOOLS AND BCSV_ENABLE_ZSTD)
        add_test(NAME pytest_installed_package
            COMMAND ${Python3_EXECUTABLE} -m pytest -x
                "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_installed_package.py" -v
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        )
        set(_BCSV_CONSUMER_ENV
            "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}" "BCSV_CMAKE=${CMAKE_COMMAND}")
        foreach(_var
                CMAKE_GENERATOR CMAKE_MAKE_PROGRAM CMAKE_BUILD_TYPE
                CMAKE_C_COMPILER CMAKE_CXX_COMPILER CMAKE_C_FLAGS CMAKE_CXX_FLAGS
                CMAKE_EXE_LINKER_FLAGS CMAKE_OSX_ARCHITECTURES CMAKE_OSX_DEPLOYMENT_TARGET)
            string(REPLACE ";" "\\;" _value "${${_var}}")
            list(APPEND _BCSV_CONSUMER_ENV "BCSV_${_var}=${_value}")
        endforeach()
        set_tests_properties(pytest_installed_package PROPERTIES
            TIMEOUT 300
            ENVIRONMENT "${_BCSV_CONSUMER_ENV}"
            SKIP_RETURN_CODE 5
        )
    endif()

    # Skips itself when pyarrow/pybcsv are not installed -- see SKIP_RETURN_CODE below.
    add_test(NAME pytest_parquet_tools
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_parquet_tools.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_parquet_tools PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
        # test_parquet_tools.py guards its optional deps with
        # pytest.importorskip, so where pyarrow is absent the whole module is
        # skipped, pytest collects nothing and exits 5 ("no tests collected").
        # Without this, that correct skip reads as a ctest failure -- which is
        # why CI was red on machines without pyarrow while passing locally.
        SKIP_RETURN_CODE 5
    )

    # Closing the stdout pipe early must fail the CSV-writing tools
    # (Windows counterpart of the POSIX /dev/full stdout tests).
    add_test(NAME pytest_stdout_failures
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_stdout_failures.py" -v
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_stdout_failures PROPERTIES
        TIMEOUT 300
        ENVIRONMENT "BCSV_BUILD_DIR=${CMAKE_BINARY_DIR}"
    )
endif()

# Set output directory
set_target_properties(bcsv_gtest PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# Enable C++20 standard
target_compile_features(bcsv_gtest PRIVATE cxx_std_20)

# bench_dataset_profiles_test.cpp includes src/shared/test_datasets.hpp;
# type_probe_test.cpp includes src/tools/type_probe.h + spec_parse.h
target_include_directories(bcsv_gtest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/shared
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/tools
)

# MSVC: heavy template instantiation in bitset_test.cpp exceeds default section limit
if(MSVC)
    target_compile_options(bcsv_gtest PRIVATE /bigobj)
endif()

# Child process for the footer-rebuild timeout test in unclosed_file_test.cpp.
# The test terminates it on timeout, so a stuck rebuild cannot hang the suite or
# end the gtest process before it writes its XML report.
add_executable(bcsv_rebuild_child rebuild_child.cpp)
target_link_libraries(bcsv_rebuild_child PRIVATE bcsv)
target_compile_features(bcsv_rebuild_child PRIVATE cxx_std_20)
set_target_properties(bcsv_rebuild_child PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)
add_dependencies(bcsv_gtest bcsv_rebuild_child)

# Self-tests of the skip-audit script (scripts/check_test_skips.py). Pure XML
# fixtures, no build or CLI tools needed.
if(Python3_FOUND)
    add_test(NAME pytest_check_test_skips
        COMMAND ${Python3_EXECUTABLE} -m pytest -x
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_check_test_skips.py" -q
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    set_tests_properties(pytest_check_test_skips PROPERTIES TIMEOUT 120)
endif()