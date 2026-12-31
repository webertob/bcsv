# BCSV Test Suite Documentation

## Overview

Tests for the BCSV C++20 library, C API and CLI tools.

- **Framework:** Google Test (GTest) for C++ tests; standalone C programs for
  the C API; pytest for CLI integration.
- **What CTest registers:** every GTest case (the sources listed in
  `tests/CMakeLists.txt` and those in `v16/`, plus `lz4_stress_test.cpp` with
  `BCSV_ENABLE_STRESS_TESTS=ON`), the C API programs, an ELF export-surface
  script test, the self-validating examples and the Python integration tests
  (plus the skip-audit self-tests `pytest_check_test_skips`). `ctest -N` prints
  the exact list.
- **Sources compiled into `bcsv_gtest`:** 61 `.cpp` files — 40 listed in
  `TEST_SOURCES`, plus 21 globbed from `v16/` (including the `allocations.cpp`
  support TU), and optional `lz4_stress_test.cpp` with
  `BCSV_ENABLE_STRESS_TESTS=ON`. W6 adds `csv_writer_fail_test.cpp` (+1) when
  merged. `tests/rebuild_child.cpp` builds the separate `bcsv_rebuild_child`
  helper executable used by the footer-rebuild timeout test.
- **Test executables:** `bcsv_gtest`, `bcsv_rebuild_child`, `write_reference_files`,
  `test_c_api`, `test_row_api`, `test_c_api_full`, `test_c_api_defects_1520`,
  `test_c_api_matrix` (built into `build/<preset>/bin/` or `build/bin/` for a
  plain `-B build`).
- **Release gate and skip policy:** see [docs/RELEASE_GATE.md](../docs/RELEASE_GATE.md)
  and the skip allowlist [tests/known_skips.txt](known_skips.txt), checked by
  `scripts/check_test_skips.py` against direct gtest XML and pytest JUnit XML.

---

## Test Files

### GTest sources

| Area | Sources |
|------|---------|
| Row/Layout/API | `row_parameterized_test.cpp`, `vectorized_access_test.cpp`, `visit_test.cpp`, `layout_sync_test.cpp`, `layout_guard_test.cpp`, `bitset_test.cpp`, `nan_inf_test.cpp`, `charconv_compat_test.cpp`, `type_probe_test.cpp` |
| Integration/format | `bcsv_comprehensive_test.cpp`, `writer_reader_test.cpp`, `csv_reader_writer_test.cpp`, `file_header_byte_buffer_test.cpp`, `file_footer_test.cpp`, `format_hardening_test.cpp`, `version_gate_test.cpp`, `golden_compat_test.cpp`, `golden_legacy_test.cpp` |
| Codecs | `row_codec_flat001_test.cpp`, `row_codec_zoh001_test.cpp`, `row_codec_delta002_test.cpp`, `codec_dispatch_test.cpp`, `file_codec_test.cpp`, `lz4_stream_test.cpp`, `batch_codec_recovery_test.cpp`, `vle_template_test.cpp` |
| Random access/recovery | `direct_access_test.cpp`, `repair_test.cpp`, `unclosed_file_test.cpp`, `flush_async_test.cpp`, `failed_row_test.cpp`, `defects_1528_test.cpp` |
| Features/validation | `sampler_test.cpp`, `stream_operator_test.cpp`, `error_handling_test.cpp`, `review_fixes_test.cpp`, `bcsv_coverage_gaps_test.cpp`, `test_cast.cpp`, `bench_dataset_profiles_test.cpp`, `json_escape_test.cpp`, `csv_writer_fail_test.cpp` (portable CsvWriter failure contract; added by W6) |
| Optional stress | `lz4_stress_test.cpp` (only with `-DBCSV_ENABLE_STRESS_TESTS=ON`) |

Shared test helpers in this directory: `test_temp_utils.h` (cwd-independent
`tool_path()`/`run_tool()`, unique temp dirs, `ScopedTempDir`) and
`test_packet_corruption.h` (packet checksum corruption helper for direct-access
and locality tests). `rebuild_child.cpp` is the child process for the
footer-rebuild timeout in `unclosed_file_test.cpp`.

Notable contracts pinned by these files:

- **Released-version compatibility** (`golden_compat_test.cpp`): reads the
  committed files in `golden/data/<version>/`, written by the released sources of
  1.5.0, 1.5.15, 1.5.17 and 1.5.26 (all row codecs x all file codecs, all column
  types, `NO_FILE_INDEX`, empty packets, narrow/wide/long-string layouts, crashed
  writers). Values are checked against the formula in `golden/golden_spec.hpp`;
  row and packet counts and CSV hashes against `golden/data/reference_1.5.26.tsv`;
  `bcsvRepair`/`bcsvValidate` run on the crashed files. The files are frozen:
  a failure means the reader changed. `golden/generate_golden.sh` regenerates
  them (only needed when the cases change).
- **Releases before 1.5.0** (`golden_legacy_test.cpp`, cases in
  `golden/golden_legacy_spec.hpp`): files of 1.2.0, 1.3.0, 1.4.0, 1.4.3 and of
  1.5.0 built without git must be read; files of 1.0 and 1.1 must be refused.
  Every reading tool must give for a file of 1.2.0 what it gives for a file of
  today with the same rows, after `bcsvRepair` for the crashed ones.
  `golden/generate_golden_legacy.sh` regenerates the files.
- **Version gate** (`version_gate_test.cpp`): Rule A (major must match), Rule B
  (newer minor refused before anything behind the version is read), Rule C (patch
  accepted in both directions); magic and version must fit together; which flags
  are ignored in files of 1.5 and refused in files of 1.6.
- **Codecs/limits:** compression levels 0–9 (default 6, LZ4HC on the default
  batch codec for 6–9); maximum 65,535 columns; max row length 16 MB; NaN payload
  bits/signed zero/subnormals preserved on all row codecs (CSV bridge preserves
  values but not NaN payload bits).
- **Crash recovery** (`unclosed_file_test.cpp`, `repair_test.cpp`,
  `batch_codec_recovery_test.cpp`): complete-packet recovery, footer rebuild in
  a child process with a hard timeout (`RebuildIndexesTheCompleteRows`,
  `bcsv_rebuild_child`), `bcsvRepair`, and footer/packet disagreement handling.
  The interrupted-file tests are split into two parameterized suites sharing
  one fixture: `PacketInterruptedFileTest` (all 8 methods over packet codecs)
  and `StreamInterruptedFileTest` (6 methods over stream codecs; no footer, no
  packets) — no `GTEST_SKIP` instances remain.
- **C API** (`bcsv_c_api_test.c`, `bcsv_c_api_row_test.c`,
  `bcsv_c_api_full_test.c`, `bcsv_c_api_defects_1520_test.c`,
  `bcsv_c_api_matrix_test.c`): layout/row/writer/
  reader/CSV/sampler APIs, error channel, idempotent destroy/`bcsv_shutdown()`,
  checked getters and the full getter × type matrix (ADR-0006), plus
  `bcsv_c_api_export_test.cmake` checking the ELF export surface is `bcsv_*` only
  (ADR-0007).
- **Examples** (`quickstart`, `example*`, `c_api_vectorized_example`,
  `visitor_examples`, `example_sampler`) are registered as self-validating CTest
  entries when `BUILD_EXAMPLES=ON`.

### Python integration tests (`tests/integration/`)

Registered with CTest when Python3 and pytest are available; CLI tools are read
from `BCSV_BUILD_DIR` (`build/<preset>/bin/`):

| Module | Covers |
|--------|--------|
| `test_cli_tools.py` | csv2bcsv, bcsv2csv, bcsvHead, bcsvTail, bcsvHeader, bcsvGenerator round-trips |
| `test_sampler.py` | `bcsvSampler` conditional/selection expressions |
| `test_validate.py` | `bcsvValidate` structure/pattern/comparison modes |
| `test_cast.py` | `bcsvCast` type conversion/narrowing |
| `test_compare.py` | `bcsvCompare` tolerance/compare modes |
| `test_parquet_tools.py` | Parquet transcoders (skips with exit code 5 when pyarrow/pybcsv absent; **required** in the release gate with pyarrow+pybcsv installed) |
| `test_versions.py` | One version number in every manifest, and the rule for release candidates (`test_update_version_*` skip on Windows: needs a Unix shell for `scripts/update_version.sh`) |
| `test_publishing_guards.py` | No workflow publishes a release candidate or a `ci/**` branch (needs PyYAML; **required** in the gate) |
| `test_check_test_skips.py` | Self-tests of `scripts/check_test_skips.py` with synthetic gtest/pytest XML (injected skip, deselection, missing suite, stale allowlist entry, all-green); needs no build |
| `test_installed_package.py` | Installs the build to a temporary prefix, then builds and runs a separate project against it (`bcsv`, `bcsv::bcsv`, `bcsv_c_api`, `$<TARGET_FILE:bcsv_c_api>`), checks the same names for `add_subdirectory()` and that the parent project keeps its own `CMAKE_CXX_SCAN_FOR_MODULES`, and runs `install.sh --uninstall` on the result. Offline, a few seconds. Not registered on Windows or for cross builds |
| `test_stdout_failures.py` | Optional Windows stdout-pipe failure test (W6); registered and added to the gate manifest if it lands |

Run them directly from the repository root after building:

```bash
python3 -m pytest tests/integration/ -v
```

Python binding tests live separately in [`python/tests/`](../python/tests/README.md)
(not registered with CTest; CI has a dedicated `pybcsv` job).

### Fuzzers and the cross-language matrix

- `fuzz/`: libFuzzer targets for the file header, the footer, the sections, Delta003 rows, batch packets and `convertFile()`
  (clang presets).
- [`matrix/`](matrix/README.md): committed fixtures that the C, Python, C# and
  Unity suites write and read.

---

## 1.6 tests (`v16/`, `compat/`)

`tests/CMakeLists.txt` compiles every `v16/*.cpp` into `bcsv_gtest`: add a test
by adding a file there, without editing the list. Shared helpers are headers in
`v16/support/`:

- `allocations.hpp`: counts the memory requested with `new`, and lets a request
  fail to test what follows a `std::bad_alloc`.
- `byte_strings.hpp`: bytes from and to hex text, for test vectors, and
  `errorOf(call)`, the text of the exception that `call` throws.
- `corruption.hpp`: reads a file into bytes and flips a bit, truncates, or
  overwrites a little-endian length field with `hostileValues()`.
- `header_bytes.hpp`: makes the header checksum right again after a test changed the header, and turns a file into one of 1.5.
- `metadata_helpers.hpp`: metadata as text, to compare it, and the metadata of the example in `docs/FORMAT.md`.
- `run_program.hpp`: runs a program, with its exit code and output.
- `old_reader.hpp`: `readWithOldReader("1.5.27", file)` gives what a **released
  reader** (`Reader` and `ReaderDirectAccess`) says about a file: opened, its
  exact message, rows and all values (as text, see `compat/row_text.hpp`, which
  prints them for today's reader too). `repairWithOldTool("1.5.27", file)` runs
  the released `bcsvRepair`. Use them to prove that 1.5 refuses a 1.6 file, or
  that it reads a downgraded one correctly.

The program `write_reference_files <directory>` (`v16/support/write_reference_files.cpp`) writes files with
every codec and prints their hashes: run it on two platforms to prove that both write the same bytes.

`compat/CMakeLists.txt` lists the releases (readers 1.5.0, 1.5.26, 1.5.27; repair
1.5.25, 1.5.27) and builds each program from `git archive` of its tag into
`build/<preset>/bin/bcsv_old_<reader|repair>_<version>`,
so it runs in its own process and sees the old headers only. Without the tags (the default
shallow checkout of `actions/checkout`, a source archive) none is built and the 7 tests that start with
`SKIP_WITHOUT_OLD_READER()` (`OldReader.*` and `FileConvert`) are reported as skipped.
The release gate configures with `-DBCSV_REQUIRE_OLD_READER=ON`, which makes a
missing tag a configure error instead; the four required tags are `v1.5.0`,
`v1.5.25`, `v1.5.26`, `v1.5.27` (fetched explicitly and non-forced in a separate
gate clone — see [docs/RELEASE_GATE.md](../docs/RELEASE_GATE.md) §1.1). CI needs
`fetch-depth: 0` for them to run.

---

## Building and Running Tests

```bash
# Configure and build (CMake >= 3.20; presets need >= 3.21)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j

# All CTest entries (unit + C API + examples + integration)
ctest --test-dir build --output-on-failure

# GTest executable directly
./build/bin/bcsv_gtest

# Optional stress test source
cmake -B build -S . -DBCSV_ENABLE_STRESS_TESTS=ON

# Filters
./build/bin/bcsv_gtest --gtest_filter="RowTypedTest.*"
./build/bin/bcsv_gtest --gtest_filter="*Vectorized*"
./build/bin/bcsv_gtest --gtest_filter="RowTypedTest/0.*"   # first type
./build/bin/bcsv_gtest --gtest_list_tests
```

Using presets (`ninja-debug`, `ninja-release`, etc.), paths are
`build/<preset>/bin/...`; the C API shared library is
`build/<preset>/libbcsv_c_api.so|.dylib` on Unix or `build/<preset>/bin/bcsv_c_api.dll`
on Windows.

### Sanitizers

Dedicated presets exist for ASan (memory errors and leaks), TSan (background
threads of the batch codec and of `convertFile()`) and UBSan (hostile decode paths). Run all three before a
release:

```bash
# AddressSanitizer + LeakSanitizer (clang, RelWithDebInfo)
cmake --preset clang-asan
cmake --build --preset clang-asan-build -j$(nproc)
ctest --test-dir build/clang-asan --output-on-failure

# ThreadSanitizer (clang, RelWithDebInfo)
cmake --preset clang-tsan
cmake --build --preset clang-tsan-build --target bcsv_gtest bcsvRepair -j$(nproc)
./build/clang-tsan/bin/bcsv_gtest --gtest_filter='*Batch*:*LZ4*:FileCodec*:*Convert*'

# UndefinedBehaviorSanitizer (clang, RelWithDebInfo, halt on first error)
cmake --preset clang-ubsan
cmake --build --preset clang-ubsan-build --target bcsv_gtest -j$(nproc)
./build/clang-ubsan/bin/bcsv_gtest
```

If clang cannot find the C++ standard headers or `-lstdc++`, it has picked a
GCC installation without libstdc++. Name another one in `CMAKE_C_FLAGS` and
`CMAKE_CXX_FLAGS` together with the sanitizer flags of the preset:
`--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/<version>`.

### Valgrind

```bash
valgrind --leak-check=full --show-leak-kinds=all ./build/bin/bcsv_gtest
```

### Coverage

```bash
cmake -B build-cov -S . -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_CXX_FLAGS="--coverage -g" -DCMAKE_C_FLAGS="--coverage -g"
cmake --build build-cov -j
ctest --test-dir build-cov --output-on-failure
lcov --capture --directory build-cov --output-file coverage.info
lcov --remove coverage.info '/usr/*' '*/googletest/*' --output-file coverage_filtered.info
genhtml coverage_filtered.info --output-directory coverage_html
```

---

## Test Categories

- **Unit tests:** Row/Layout/Visitor/Bitset/VLE/codecs/checksums/header/footer.
- **Integration tests:** Writer↔Reader, CSV round-trips, codec dispatch/file
  codecs, direct access, repair, sampler, flushAsync, C API wrappers.
- **Boundary/robustness tests:** 65,535-column limit, 16 MB row limit, zero rows/
  columns, malformed headers/footers, corrupt/truncated packets, unclosed files,
  NaN/Inf/±0/subnormal bit exactness, error paths.
- **Cross-platform/CI:** Linux GCC/Clang, Windows MSVC, macOS Apple Clang, CMake
  3.20 floor; sanitizer presets; Python/C#/Unity package tests in CI/packaging.

## Configuration options relevant to tests

| Option | Default | Purpose |
|--------|---------|---------|
| `BUILD_TESTS` | ON | Build GTest suite + C API tests + CTest integration |
| `BCSV_ENABLE_STRESS_TESTS` | OFF | Add `lz4_stress_test.cpp` |
| `BUILD_EXAMPLES` | ON | Build examples (also registered as CTest tests) |
| `BUILD_TOOLS` | ON | Build CLI tools used by integration tests |
| `BUILD_BENCHMARKS` | ON | Adds `benchmark/` (benchmark options are in `benchmark/CMakeLists.txt`: `BCSV_BUILD_BENCHMARKS`, `BCSV_BUILD_MICRO_BENCHMARKS`, `BCSV_ENABLE_EXTERNAL_CSV_BENCH`, `BCSV_ENABLE_EXTERNAL_PARQUET_BENCH`; see [SKILLS.md](../SKILLS.md)) |

For benchmark operation, profiles and the current 1.5.26 report, see
[benchmark/README.md](../benchmark/README.md) and
[benchmark/BENCHMARK_REPORT_1.5.26.md](../benchmark/BENCHMARK_REPORT_1.5.26.md).

## Debugging Failed Tests

1. **Floating-point comparisons** — use `EXPECT_FLOAT_EQ`/`EXPECT_DOUBLE_EQ` or
   `EXPECT_NEAR`; bit-exact tests compare bit patterns.
2. **Type mismatch/out-of-range** — check `ColumnType`/layout order and index.
3. **Serialization failures** — verify layout compatibility, buffer sizes and
   UTF-8/string lengths.
4. **Debug assertions** — run a Debug build to enable alignment, bounds and
   type checks; use `--gtest_filter` to isolate, `--gtest_brief=0` for verbosity.
5. **Temporary directories** — tests use per-process PID/random temp dirs via
   `tests/test_temp_utils.h` (or test-local unique dirs), so parallel CTest runs
   and concurrent Debug/Release suites no longer collide on fixed paths.

## Adding Tests

Tests of 1.6 work go to `v16/` (picked up automatically). Otherwise pick the
nearest existing file (or add a focused one and add it to `TEST_SOURCES` in
`tests/CMakeLists.txt`), use per-test unique temp directories, and cover both
success and failure paths. Update this README if the source list/counts change.
For new behaviour, add a regression test; for bug fixes include the triggering
edge case and deterministic inputs.

Do not add new `GTEST_SKIP()`/`pytest.skip()` for known platform limits: guard
the test out with `#ifdef __linux__` (compiled out, visible in the per-profile
test count) or use an explicit `skipif(..., reason="...")`, and add the skip to
`tests/known_skips.txt` for the affected profile (a skip that stops happening
makes its entry stale and fails the gate). Run
`python3 scripts/check_test_skips.py --self-test` after editing the script or
manifest. The full gate procedure is in
[docs/RELEASE_GATE.md](../docs/RELEASE_GATE.md).
