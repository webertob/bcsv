# Floor 3.19: execute_process(COMMAND_ERROR_IS_FATAL) in the nanobind probe
# below is a 3.19 addition — the real bound (FindPython's Development.Module
# is older). The wheel builds never see this number anyway: scikit-build-core
# injects a current CMake; the floor only bounds direct standalone builds.
cmake_minimum_required(VERSION 3.19...3.30)
project(pybcsv LANGUAGES C CXX)

# No C++20 modules in here; see the same setting in the project root.
if(NOT DEFINED CMAKE_CXX_SCAN_FOR_MODULES)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()

# ── Version from VERSION.txt ────────────────────────────────────────────
# VERSION.txt is the single source of truth, mirroring cmake/GetGitVersion.cmake.
# Deriving this from `git describe` instead meant a wheel built where git was
# unavailable silently stamped whatever the last committed fallback happened to
# be. sync_headers.py copies VERSION.txt next to this file for sdist builds, so
# both the full checkout and the sdist find it.
set(_PY_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION.txt")
if(NOT EXISTS "${_PY_VERSION_FILE}")
    set(_PY_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt")
endif()
if(NOT EXISTS "${_PY_VERSION_FILE}")
    message(FATAL_ERROR
        "[pybcsv] VERSION.txt not found in either ${CMAKE_CURRENT_SOURCE_DIR}/.. or "
        "${CMAKE_CURRENT_SOURCE_DIR}. Run sync_headers.py or build from the project root.")
endif()

file(READ "${_PY_VERSION_FILE}" _PY_FILE_VERSION)
string(STRIP "${_PY_FILE_VERSION}" _PY_FILE_VERSION)
# Same pattern as cmake/GetGitVersion.cmake, which an sdist does not contain.
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)(-rc\\.(0|[1-9][0-9]*))?$" _PY_FV_MATCH "${_PY_FILE_VERSION}")
if(NOT _PY_FV_MATCH)
    message(FATAL_ERROR
        "[pybcsv] ${_PY_VERSION_FILE} contains '${_PY_FILE_VERSION}', not a valid X.Y.Z or X.Y.Z-rc.N version.")
endif()

set(BCSV_VERSION_MAJOR ${CMAKE_MATCH_1})
set(BCSV_VERSION_MINOR ${CMAKE_MATCH_2})
set(BCSV_VERSION_PATCH ${CMAKE_MATCH_3})
set(BCSV_VERSION_STRING "${_PY_FILE_VERSION}")

message(STATUS "[pybcsv] Version: ${BCSV_VERSION_STRING}")

# Set variables expected by cmake/version.h.in template
set(VERSION_MAJOR ${BCSV_VERSION_MAJOR})
set(VERSION_MINOR ${BCSV_VERSION_MINOR})
set(VERSION_PATCH ${BCSV_VERSION_PATCH})
set(VERSION_STRING ${BCSV_VERSION_STRING})

# Generate version_generated.h into build dir
set(VERSION_TEMPLATE "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/version.h.in")
if(EXISTS "${VERSION_TEMPLATE}")
    configure_file("${VERSION_TEMPLATE}"
        "${CMAKE_CURRENT_BINARY_DIR}/include/bcsv/version_generated.h" @ONLY)
else()
    # Fallback for standalone / sdist builds where ../cmake/ doesn't exist
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include/bcsv/version_generated.h"
        "// Auto-generated version header\n"
        "#ifndef BCSV_VERSION_GENERATED_H\n"
        "#define BCSV_VERSION_GENERATED_H\n"
        "namespace bcsv { namespace version {\n"
        "constexpr int MAJOR = ${BCSV_VERSION_MAJOR};\n"
        "constexpr int MINOR = ${BCSV_VERSION_MINOR};\n"
        "constexpr int PATCH = ${BCSV_VERSION_PATCH};\n"
        "constexpr const char* STRING = \"${BCSV_VERSION_STRING}\";\n"
        "} }\n"
        "#endif\n"
    )
endif()

# ── Find nanobind ───────────────────────────────────────────────────────
find_package(Python 3.11 COMPONENTS Interpreter Development.Module REQUIRED)

# Detect nanobind CMake dir via Python
execute_process(
    COMMAND ${Python_EXECUTABLE} -m nanobind --cmake_dir
    OUTPUT_VARIABLE NB_DIR
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY
)
list(APPEND CMAKE_PREFIX_PATH "${NB_DIR}")
find_package(nanobind CONFIG REQUIRED)

# ── Keep the bundled copies fresh ───────────────────────────────────────
# python/include/ and python/src/ are generated (gitignored) copies of the
# project headers and CLI sources; they are what an sdist ships, and therefore
# what a standalone build compiles.  Nothing but this step keeps them in step
# with include/ — a header change committed without re-running sync_headers.py
# used to produce an sdist that would not compile, while builds from the project
# root stayed green because CMake prefers the parent include/ below.  Syncing at
# configure time (with sdist.cmake = true in pyproject.toml, so this runs before
# an sdist is assembled) removes the chance to forget.
set(SYNC_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/sync_headers.py")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../include/bcsv/bcsv.h" AND EXISTS "${SYNC_SCRIPT}")
    execute_process(
        COMMAND ${Python_EXECUTABLE} "${SYNC_SCRIPT}" --force
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE _SYNC_RESULT
        OUTPUT_VARIABLE _SYNC_OUTPUT
        ERROR_VARIABLE _SYNC_OUTPUT
    )
    if(NOT _SYNC_RESULT EQUAL 0)
        message(FATAL_ERROR "[pybcsv] sync_headers.py failed:\n${_SYNC_OUTPUT}")
    endif()
    message(STATUS "[pybcsv] Synced bundled headers and CLI sources")
endif()

# ── Source files ────────────────────────────────────────────────────────
# Prefer parent project's include/ (always available in full checkout / CI).
# Fall back to local python/include/ (populated by sync_headers.py for standalone builds).
set(PARENT_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include")
set(LOCAL_INCLUDE_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(EXISTS "${PARENT_INCLUDE_DIR}/bcsv/bcsv.h")
    set(BCSV_INCLUDE_DIR "${PARENT_INCLUDE_DIR}")
    message(STATUS "[pybcsv] Using parent include: ${BCSV_INCLUDE_DIR}")
elseif(EXISTS "${LOCAL_INCLUDE_DIR}/bcsv/bcsv.h")
    set(BCSV_INCLUDE_DIR "${LOCAL_INCLUDE_DIR}")
    message(STATUS "[pybcsv] Using local include: ${BCSV_INCLUDE_DIR}")
else()
    message(FATAL_ERROR "[pybcsv] Cannot find bcsv headers. Run sync_headers.py or build from the project root.")
endif()

set(LZ4_DIR "${BCSV_INCLUDE_DIR}/lz4-1.10.0")

# zstd, compiled once for the extension and the tools. Hidden symbols, because
# PyArrow brings another zstd into the process.
add_library(pybcsv_zstd STATIC "${BCSV_INCLUDE_DIR}/zstd-1.6.0/zstd.c")
target_compile_definitions(pybcsv_zstd
    PRIVATE ZSTDLIB_VISIBLE= ZSTDERRORLIB_VISIBLE=
    INTERFACE BCSV_HAS_ZSTD=1)
set_target_properties(pybcsv_zstd PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 99
    C_VISIBILITY_PRESET hidden
)

set(BCSV_SOURCES
    pybcsv/bindings.cpp
)

set(LZ4_SOURCES
    ${LZ4_DIR}/lz4.c
    ${LZ4_DIR}/lz4file.c
    ${LZ4_DIR}/lz4frame.c
    ${LZ4_DIR}/lz4hc.c
    ${LZ4_DIR}/xxhash.c
)

# XXH_INLINE_ALL makes checksum.hpp's xxHash calls inline in the bindings TU,
# independent of LZ4's private namespaced copy. LZ4's internal xxhash.c must
# not export unprefixed XXH_* symbols alongside the inline xxHash used by BCSV.
set_source_files_properties(${BCSV_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "XXH_INLINE_ALL")
set_source_files_properties(${LZ4_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "XXH_NAMESPACE=LZ4_")

# ── Build the extension module ──────────────────────────────────────────
nanobind_add_module(_bcsv STABLE_ABI ${BCSV_SOURCES} ${LZ4_SOURCES})

target_include_directories(_bcsv PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}/include
    ${BCSV_INCLUDE_DIR}
    ${LZ4_DIR}
)

set_target_properties(_bcsv PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    C_STANDARD 11
)

# ── Platform-specific flags ─────────────────────────────────────────────
if(MSVC)
    target_compile_options(_bcsv PRIVATE
        /O2
        /std:c++20
        /bigobj
    )
elseif(APPLE)
    # Apple Clang ships LLVM 18-era libc++ where jthread/stop_token are
    # still experimental (guarded by _LIBCPP_HAS_NO_EXPERIMENTAL_STOP_TOKEN).
    # The -fexperimental-library flag enables these features.
    target_compile_options(_bcsv PRIVATE
        -O3 -Wall -Wextra
        -fexperimental-library
        -mmacosx-version-min=13.3
    )
else()
    # Linux: full C++20 with pthreads
    target_compile_options(_bcsv PRIVATE
        -O3 -Wall -Wextra
    )
    target_link_libraries(_bcsv PRIVATE pthread)
endif()

target_link_libraries(_bcsv PRIVATE pybcsv_zstd)
target_compile_definitions(_bcsv PRIVATE BCSV_HAS_BATCH_CODEC=1 BCSV_HAS_ASYNC_WRITER=1)

# ── Install ─────────────────────────────────────────────────────────────
install(TARGETS _bcsv LIBRARY DESTINATION pybcsv)

# ── Bundled CLI tools ───────────────────────────────────────────────────
# A curated subset of the BCSV CLI tools is compiled into the wheel and
# installed into the environment's scripts dir (on PATH in every venv), so
# `pip install pybcsv` ships the high-performance converters with a version
# that always matches the bundled library. Sources come from the parent
# checkout (CI / full clone) or from the copies sync_headers.py places under
# python/src/ for standalone sdist builds.
option(PYBCSV_BUILD_TOOLS "Build and bundle the BCSV CLI tools" ON)

set(PARENT_TOOLS_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/../src/tools")
set(LOCAL_TOOLS_DIR   "${CMAKE_CURRENT_SOURCE_DIR}/src/tools")
set(PARENT_SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src/shared")
set(LOCAL_SHARED_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/src/shared")

if(EXISTS "${PARENT_TOOLS_DIR}/csv2bcsv.cpp")
    set(BCSV_TOOLS_DIR  "${PARENT_TOOLS_DIR}")
    set(BCSV_SHARED_DIR "${PARENT_SHARED_DIR}")
elseif(EXISTS "${LOCAL_TOOLS_DIR}/csv2bcsv.cpp")
    set(BCSV_TOOLS_DIR  "${LOCAL_TOOLS_DIR}")
    set(BCSV_SHARED_DIR "${LOCAL_SHARED_DIR}")
else()
    set(BCSV_TOOLS_DIR "")
endif()

set(CLI11_INCLUDE_DIR "${BCSV_INCLUDE_DIR}/CLI11-2.6.2")

if(PYBCSV_BUILD_TOOLS AND BCSV_TOOLS_DIR AND EXISTS "${CLI11_INCLUDE_DIR}/CLI11.hpp")
    # Keep in sync with pybcsv/tools.py::TOOLS.
    set(PYBCSV_TOOLS
        csv2bcsv bcsv2csv bcsvHeader bcsvCast bcsvValidate
        bcsvHead bcsvTail bcsvSampler bcsvCompare bcsvRepair bcsvGenerator bcsvConvert
        bcsvGrep bcsvSed bcsvPatch bcsvMerge)

    # Compile the vendored LZ4 once, shared by every tool (the extension
    # module compiles its own copy because nanobind owns that target).
    add_library(pybcsv_tools_lz4 STATIC ${LZ4_SOURCES})
    target_include_directories(pybcsv_tools_lz4 PUBLIC ${LZ4_DIR})
    target_compile_definitions(pybcsv_tools_lz4 PRIVATE XXH_NAMESPACE=LZ4_)

    foreach(tool IN LISTS PYBCSV_TOOLS)
        add_executable(${tool} "${BCSV_TOOLS_DIR}/${tool}.cpp")
        target_include_directories(${tool} PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/include
            ${BCSV_INCLUDE_DIR}
            ${BCSV_TOOLS_DIR}
            ${BCSV_SHARED_DIR}
        )
        target_include_directories(${tool} SYSTEM PRIVATE ${CLI11_INCLUDE_DIR})
        target_link_libraries(${tool} PRIVATE pybcsv_tools_lz4 pybcsv_zstd)
        target_compile_definitions(${tool} PRIVATE BCSV_HAS_BATCH_CODEC=1 XXH_INLINE_ALL)
        set_target_properties(${tool} PROPERTIES
            CXX_STANDARD 20
            CXX_STANDARD_REQUIRED ON
        )
        if(MSVC)
            # /bigobj: bcsvCast exceeds the COFF section limit on ARM64 (C1128)
            target_compile_options(${tool} PRIVATE /O2 /std:c++20 /bigobj)
            target_sources(${tool} PRIVATE "${BCSV_TOOLS_DIR}/utf8.manifest")
        elseif(APPLE)
            target_compile_options(${tool} PRIVATE
                -O3 -fexperimental-library -mmacosx-version-min=13.3)
        else()
            target_compile_options(${tool} PRIVATE -O3)
            target_link_libraries(${tool} PRIVATE pthread)
            target_link_options(${tool} PRIVATE -s)   # strip: ~60% smaller wheels
        endif()
    endforeach()

    if(DEFINED SKBUILD_SCRIPTS_DIR)
        install(TARGETS ${PYBCSV_TOOLS} RUNTIME DESTINATION "${SKBUILD_SCRIPTS_DIR}")
    else()
        install(TARGETS ${PYBCSV_TOOLS} RUNTIME DESTINATION bin)
    endif()
    message(STATUS "[pybcsv] Bundling CLI tools: ${PYBCSV_TOOLS}")
else()
    message(STATUS "[pybcsv] CLI tools not bundled (sources or CLI11 not found, or disabled)")
endif()
