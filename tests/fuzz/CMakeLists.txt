# libFuzzer targets, one per source file here. Clang only and off by default:
#
#   cmake --preset clang-asan -DBCSV_BUILD_FUZZERS=ON -DBUILD_BENCHMARKS=OFF
#   cmake --build build/clang-asan --target section_fuzz
#   build/clang-asan/bin/section_fuzz -max_total_time=600 -rss_limit_mb=4096 -max_len=4096 <corpus dir>

option(BCSV_BUILD_FUZZERS "Build the libFuzzer targets (Clang only)" OFF)
if(NOT BCSV_BUILD_FUZZERS)
    return()
endif()
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "BCSV_BUILD_FUZZERS needs Clang")
endif()

foreach(_target section_fuzz header_fuzz footer_fuzz delta003_fuzz packet_fuzz convert_fuzz)
    add_executable(${_target} ${_target}.cpp)
    target_link_libraries(${_target} PRIVATE bcsv)
    target_compile_options(${_target} PRIVATE
        -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined)
    target_link_options(${_target} PRIVATE -fsanitize=fuzzer,address,undefined)
    set_target_properties(${_target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endforeach()
