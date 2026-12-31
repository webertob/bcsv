# Builds old_reader.cpp and the released bcsvRepair against the sources of released
# tags, taken with `git archive`, so that tests can ask them about a file. Where a
# tag is not there (shallow CI checkout, source archive) nothing is built and the
# tests that need them report themselves as skipped. The Linux jobs of ci.yml set
# BCSV_REQUIRE_OLD_READER, so there nothing can be skipped.

option(BCSV_REQUIRE_OLD_READER "Fail the configuration if the released readers cannot be built" OFF)

# Up to 1.5.26 they do not know the magic BCS1; 1.5.27 names the version.
set(_reader_versions 1.5.0 1.5.26 1.5.27)
set(_repair_versions 1.5.25 1.5.27)
set(_versions ${_reader_versions} ${_repair_versions})
list(REMOVE_DUPLICATES _versions)

if(CMAKE_CROSSCOMPILING)
    message(STATUS "Old readers: not built when cross compiling")
    return()
endif()

find_package(Git QUIET)
foreach(_version IN LISTS _versions)
    set(_result 1)
    if(GIT_FOUND)
        execute_process(
            COMMAND ${GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} rev-parse -q --verify "v${_version}^{commit}"
            RESULT_VARIABLE _result OUTPUT_QUIET ERROR_QUIET)
    endif()
    if(NOT _result EQUAL 0)
        if(BCSV_REQUIRE_OLD_READER)
            message(FATAL_ERROR "Old reader v${_version}: git cannot read the tag, and "
                                "BCSV_REQUIRE_OLD_READER is ON")
        endif()
        message(STATUS "Old reader v${_version}: tag not available (no git, or a shallow "
                       "checkout without tags); tests that need old readers are skipped")
        return()
    endif()
endforeach()

find_package(Threads REQUIRED)

# Defines bcsv_old_<name>_<version> from `source`, relative to here or to the released sources.
function(add_old_program name version source)
    set(tag v${version})
    set(target bcsv_old_${name}_${version})
    set(src ${CMAKE_CURRENT_BINARY_DIR}/${tag})
    if(NOT EXISTS ${src}/extracted_with_tools)
        file(REMOVE_RECURSE ${src})
        file(MAKE_DIRECTORY ${src})
        execute_process(
            COMMAND ${GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} archive --format=tar
                    -o ${src}/source.tar ${tag} include cmake/version.h.in src/tools
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Old reader ${tag}: git archive failed")
        endif()
        file(ARCHIVE_EXTRACT INPUT ${src}/source.tar DESTINATION ${src})
        file(REMOVE ${src}/source.tar)
        file(TOUCH ${src}/extracted_with_tools)
    endif()

    string(REPLACE "." ";" parts ${version})
    list(GET parts 0 VERSION_MAJOR)
    list(GET parts 1 VERSION_MINOR)
    list(GET parts 2 VERSION_PATCH)
    set(VERSION_STRING ${version})
    configure_file(${src}/cmake/version.h.in ${src}/include/bcsv/version_generated.h @ONLY)

    # Does not link the bcsv target: only the released headers may be visible.
    add_executable(${target}
        ${source}
        ${src}/include/lz4-1.10.0/lz4.c
        ${src}/include/lz4-1.10.0/lz4hc.c)
    target_include_directories(${target} PRIVATE
        ${src}/include
        ${src}/include/lz4-1.10.0
        ${src}/include/xxHash-0.8.3
        ${src}/include/CLI11-2.6.2)
    target_compile_definitions(${target} PRIVATE BCSV_HAS_BATCH_CODEC=1 XXH_INLINE_ALL)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_link_libraries(${target} PRIVATE Threads::Threads)
    # Released code is not held to today's warnings.
    target_compile_options(${target} PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)
    # Nor to today's sanitizers: they would stop at defects that are fixed since.
    if("${CMAKE_C_FLAGS} ${CMAKE_CXX_FLAGS}" MATCHES "-fsanitize=")
        target_compile_options(${target} PRIVATE -fno-sanitize=all)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fbracket-depth=512>)
        if(APPLE)
            target_compile_options(${target} PRIVATE -fexperimental-library)
        endif()
    endif()
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    add_dependencies(bcsv_gtest ${target})
endfunction()

foreach(_version IN LISTS _reader_versions)
    add_old_program(reader ${_version} old_reader.cpp)
endforeach()
foreach(_version IN LISTS _repair_versions)
    add_old_program(repair ${_version} ${CMAKE_CURRENT_BINARY_DIR}/v${_version}/src/tools/bcsvRepair.cpp)
endforeach()

# The path of a program is PREFIX + name_version + SUFFIX (v16/support/old_reader.hpp).
target_compile_definitions(bcsv_gtest PRIVATE
    BCSV_OLD_PROGRAM_PREFIX="$<TARGET_FILE_DIR:bcsv_old_reader_1.5.26>/bcsv_old_"
    BCSV_OLD_PROGRAM_SUFFIX="${CMAKE_EXECUTABLE_SUFFIX}")
