# Builds old_reader.cpp against the sources of a released tag, taken with
# `git archive`, so that tests can ask the released reader what it says about a
# file. Where the tag is not there (shallow CI checkout, source archive) nothing
# is built and the tests that need it report themselves as skipped. The Linux
# jobs of ci.yml set BCSV_REQUIRE_OLD_READER, so there nothing can be skipped.

option(BCSV_REQUIRE_OLD_READER "Fail the configuration if the released reader cannot be built" OFF)

set(_tag v1.5.26)
set(_version 1.5.26)

if(CMAKE_CROSSCOMPILING)
    message(STATUS "Old reader ${_tag}: not built when cross compiling")
    return()
endif()

find_package(Git QUIET)
set(_result 1)
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} rev-parse -q --verify "${_tag}^{commit}"
        RESULT_VARIABLE _result OUTPUT_QUIET ERROR_QUIET)
endif()
if(NOT _result EQUAL 0)
    if(BCSV_REQUIRE_OLD_READER)
        message(FATAL_ERROR "Old reader ${_tag}: git cannot read the tag, and "
                            "BCSV_REQUIRE_OLD_READER is ON")
    endif()
    message(STATUS "Old reader ${_tag}: tag not available (no git, or a shallow "
                   "checkout without tags); tests that need it are skipped")
    return()
endif()

set(_src ${CMAKE_CURRENT_BINARY_DIR}/${_tag})
if(NOT EXISTS ${_src}/extracted)
    file(REMOVE_RECURSE ${_src})
    file(MAKE_DIRECTORY ${_src})
    execute_process(
        COMMAND ${GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} archive --format=tar
                -o ${_src}/source.tar ${_tag} include cmake/version.h.in
        RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Old reader ${_tag}: git archive failed")
    endif()
    file(ARCHIVE_EXTRACT INPUT ${_src}/source.tar DESTINATION ${_src})
    file(REMOVE ${_src}/source.tar)
    file(TOUCH ${_src}/extracted)
endif()

string(REPLACE "." ";" _parts ${_version})
list(GET _parts 0 VERSION_MAJOR)
list(GET _parts 1 VERSION_MINOR)
list(GET _parts 2 VERSION_PATCH)
set(VERSION_STRING ${_version})
configure_file(${_src}/cmake/version.h.in ${_src}/include/bcsv/version_generated.h @ONLY)

find_package(Threads REQUIRED)

# Does not link the bcsv target: only the released headers may be visible.
add_executable(bcsv_old_reader
    old_reader.cpp
    ${_src}/include/lz4-1.10.0/lz4.c
    ${_src}/include/lz4-1.10.0/lz4hc.c)
target_include_directories(bcsv_old_reader PRIVATE
    ${_src}/include
    ${_src}/include/lz4-1.10.0
    ${_src}/include/xxHash-0.8.3)
target_compile_definitions(bcsv_old_reader PRIVATE BCSV_HAS_BATCH_CODEC=1 XXH_INLINE_ALL)
target_compile_features(bcsv_old_reader PRIVATE cxx_std_20)
target_link_libraries(bcsv_old_reader PRIVATE Threads::Threads)
# Released code is not held to today's warnings.
target_compile_options(bcsv_old_reader PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
    target_compile_options(bcsv_old_reader PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fbracket-depth=512>)
    if(APPLE)
        target_compile_options(bcsv_old_reader PRIVATE -fexperimental-library)
    endif()
endif()
set_target_properties(bcsv_old_reader PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_dependencies(bcsv_gtest bcsv_old_reader)
target_compile_definitions(bcsv_gtest PRIVATE
    BCSV_OLD_READER="$<TARGET_FILE:bcsv_old_reader>")
