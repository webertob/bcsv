# BCSV 1.5.x Pre-1.6.0 Review Report

**Date:** 2026-12-29  
**Reviewed baseline:** v1.5.25 (`1d89d24`, plus uncommitted benchmark work)  
**Final 1.5.x release:** **v1.5.26**  
**Scope:** code safety/security, wire format & recovery, documentation, tests,
benchmark infrastructure, APIs/bindings/CLI, build/packaging/release, and
complexity/refactoring.

## 1. Review Method

Eight independent review workstreams were run in parallel (covering source,
wire codecs, docs, tests, benchmarks, API/bindings/CLI, build/release, and
complexity). Findings were reproduced against the working tree with targeted
probes under `/tmp`, triaged by severity, and verified again after fixes with
clean Release and Debug builds and full test runs. A second, independent pass
then reviewed the resulting changes themselves; what it found is in section 5.

## 2. Release Decision

The review found **real memory-safety, data-corruption, release-packaging, and
benchmark-correctness defects** in 1.5.25. A final 1.5.x patch release is
therefore required: **v1.5.26**. All release-blocking and high-severity items
identified in the first pass were fixed; the remaining medium/low findings are
documented below as deferred to the 1.6.0 cycle.

## 3. Fixed in 1.5.26

### Security, memory safety, and malformed input
- Sampler VM: whole-row/wildcard refs rejected where scalar expressions are
  required; stack bounds checks; 16-bit jump range check + VM `ip` bounds;
  `INT64_MIN / -1`, `% -1`, `-INT64_MIN` error-policy handling; parser
  recursion-depth and literal-range validation.
- `ColumnNameIndex::build` rewritten to linear-time, correct duplicate suffix
  resolution (`a`, `a.1` …), overflow-safe suffix parsing and 65535-byte name
  cap; `Layout::setColumns` rejects `> MAX_COLUMN_COUNT` without `uint16_t`
  loop wrap.
- `Row`/`RowStatic`: string length validated before mutation (a string that a
  visitor made too long is cut to the limit, then `std::length_error`), same limit on static rows, overflow-safe span/visit
  bounds, Delta002 pessimistic sizing clamped.
- `CsvReader`: full-cell consumption for numeric/float cells (trailing garbage
  rejected), invalid bool tokens counted as parse errors, record cap at
  `MAX_ROW_LENGTH`; whole-valued decimals such as `1.0` remain accepted for
  inferred integer columns.
- C API: all failure paths set `g_has_error`; null handles/strings/buffers
  rejected; scalar/array setters validate index/type independent of
  `RANGE_CHECKING`; `bcsv_layout_assign` self-assignment safe; `bcsv_reader_layout`
  null when closed; out-of-range compression levels and block sizes are clamped
  as before.
- Untrusted-file hardening: static `FileHeader` read enforces packet-size and
  cumulative name caps; writer rejects names > `uint16_t`; batch-LZ4 validates
  compressed/remaining/expansion bounds before allocation; footer index
  invariants validated and direct-access cache reserves bounded; VLE errors are
  not swallowed.

### Wire format, codecs, and recovery
- `bcsvRepair`: stream buffer refill fixed for rows crossing the 1 MiB boundary
  (no more silent truncation); refuses batch-LZ4 files when batch codec is
  compiled out; rejects future version files via shared `FileHeader` gate;
  rejects `-o` aliasing input; exact copy/hash reads; output checked
  after the close; loss figures measured against a valid footer, `null` when unknown.
- Per-row LZ4 accepts incompressible rows up to `MAX_ROW_LENGTH` using the LZ4
  compressed bound across stream, packet, scan, and repair paths.
- `NO_FILE_INDEX` direct access: files open without `rebuildFooter`; the first
  `read(index)` builds the index by walking the packets, and refuses a file whose
  packets disagree with the footer's row count. Empty packets from repeated
  `flush()` calls are accepted at any position.
- `Writer::open` clamps compression once for header + codec selection; block
  size overflow clamped; packet index offsets are checked 64-bit values.
- Sequential ZoH repeat on a packet's first row rejected; batch terminator/payload
  consumption exact; sequential checksum-before-delivery remains documented as
  end-of-packet validation for streaming/bounded-memory reasons.

### APIs, CLI, bindings, and Python
- `bcsvTail` exits nonzero on open failure; all tools return code 2 for
  argument/parse errors; `bcsv2csv` shape errors return 2 and `--json` help
  matches stderr; `bcsvGenerator` uses shared codec defaults; `CLI_TOOLS.md`
  updated.
- Python: `read_dataframe` Arrow path honors `optimize_dtypes` and missing-column
  warning/drop/file-order semantics; `parquet_to_bcsv` uses canonical 8192 KB
  packet default; stubs/package exports updated (`metadata_json_path`,
  `read_metadata_json`).
- C#/Unity and Python/Unity/C++ docs corrected (compile-valid examples,
  compression defaults, NaN policy, sampler API, thread-local string lifetime,
  row-position semantics, version handling).

### Build, packaging, CI/release
- Installed CMake package fixed (`bcsv::` namespace with the old names kept as
  aliases, `find_dependency(Threads)`, system-LZ4 config,
  `bcsvConfigVersion.cmake`); `install.sh` works with
  user-local prefixes and lists all 11 tools.
- NuGet `osx-x64` is built as x86_64 on an Intel runner and both macOS
  architectures are tested;
  Linux NuGet natives build on `manylinux_2_28` with static C++ runtime;
  deployment targets pinned.
- License notices synced into `python/LICENSE`, NuGet package, Unity license,
  and release include archive; `check_versions.py` verifies license copies.
- `update_version.sh` updates the README version banner;
  `scripts/check_action_pins.py` pinning gate added (all 66 action references
  SHA-pinned); Unity test action
  pinned; UPM branch requires matching commit artifacts and has `actions: read`;
  CMake 3.20.6 download checksum verified; wheel selection kept in one place (`python/pyproject.toml`); Unity
  Windows x86 metadata disabled for x64-only DLL.
- `ninja-release-min` preset fixed; tests link imported GTest targets and
  `bcsv_gtest` depends on `bcsvRepair`/`bcsvCast`; Python header sync prunes
  stale files and excludes `version_generated.h`; LZ4 private xxHash namespaced,
  system LZ4 floor raised to 1.9.4 (CVE-2021-3520).

### Benchmark harness and report
- Dense/Flat benchmark modes now use `WriterFlat` (Delta mode uses
  `WriterDelta`); typed per-profile static generators restore Static/Flexible
  data parity; `realistic_measurement` generic ZoH validation mismatch fixed and
  dense-only filters no longer run generic ZoH.
- Static-vs-flexible parity uses paired per-profile median speedups; interleaved
  runner is sequential/pinnable; baseline discovery validates compatible runs;
  sparse write uses full written cells and sparse read labels processed
  validation cells; status filtering/error counts consistent; Parquet timing
  regions aligned and platform metadata/status populated.
- `benchmark/README.md` and the 1.5.26 baseline report reflect current behavior
  and methodology.

### Tests and test infrastructure
- Shared PID/random-based temp helpers make CTest parallel-safe across all
  updated tests; C API row test no longer compiles out assertions in Release;
  examples that share a file name no longer run at the same time.
- Python tests converted from print-only/broad-except patterns to real
  assertions (minimal string, error handling, default compression tool lookup,
  interoperability path resolution); added regression tests for pandas Arrow
  path and metadata exports; integration conftest fails fast on invalid
  `BCSV_BUILD_DIR`; malformed CSV tests added.
- CTest count increased from 1033 to **1072** (new hardening/regression tests).

### Documentation
- Corrected single-source-of-truth versioning (`VERSION.txt`, generated header
  path), removed manual header override, accurate header-only prerequisites,
  fixed broken C++/C#/Unity/Python snippets, updated test/profile/option counts,
  architecture/writer defaults, NO_FILE_INDEX footer semantics, ADR-0002
  marked Superseded, Python NaN/test-module docs, C#/Unity READMEs, and
  aligned `ToDo.md` with `DevelopmentTask_1.6.0.md`.

## 4. Validation Evidence for 1.5.26

- Full **Release** and **Debug** builds (GCC 16.2.1, CMake 4.5.2, `BCSV_WERROR=ON`)
  including CLI tools, C API, examples, tests, benchmarks and optional Parquet
  benchmark target.
- **CTest:** `1072/1072` passed in both Release (`4.33 s`) and Debug (`57.67 s`);
  `pytest_parquet_tools` skipped in the CTest interpreter (optional pyarrow not
  installed there).
- **pybcsv:** rebuilt editable; `382 passed, 2 skipped, 31 subtests passed`.
  Integration suite against the Release build: `527 passed, 1 skipped`.
- **C API tests** (standalone, including `RANGE_CHECKING=false` probe):
  `17/17`, `91/91`, `977/977`, `63/63`; export surface test passes.
- `scripts/check_versions.py` PASS (version + license copies);
  `scripts/check_action_pins.py` PASS (66/66 SHA-pinned);
  `scripts/check_csharp_parity.py --verbose` PASS.
- The benchmark baseline of the first pass was measured with a harness that timed
  test data generation; section 5 replaced both.

These figures are from the first pass, before the fixes in section 5.

## 5. Second review pass: problems in the changes above, and their fixes

Core library:

- **Files with repeated `flush()` calls were refused** (blocker): the new footer
  check did not expect the empty packets that such files contain.
- **`NO_FILE_INDEX` files no longer opened for direct access** (blocker), which
  also hit the C API, C#, Unity and Python. They open again, and indexed reads
  build the index on first use.
- **The C API rejected `compress` and `block_size_kb` values that 1.5.25
  clamped** (blocker for existing callers, which pass 0). They are clamped again.
- Mutable visitors copied every string cell twice; the sampler checked every
  instruction at run time; reads with the Flat codec executed up to 28 % more
  instructions; CSV records were assembled one character at a time. All four are
  now at the level of 1.5.25 or faster.
- **Speed depended on the rest of the program.** GCC inlined small functions on
  the hot paths in some programs and not in others: copying a row's strings
  (+10…+19 % write time), the Delta codec's bit fields (+21 % read time with 290
  columns), strings decoded by the default reader (+7…+15 %), the sampler's stack
  (+12 %). Changes elsewhere in the library had tipped these over. All are now
  compiled the same way everywhere.
- The flexible Delta decoder kept a second copy of every string that nothing read
  (also in 1.5.25). Without it, string-heavy files read up to 31 % faster.
- Resolving duplicate column names still took quadratic time.
- Integer cells with a decimal comma (`1,0`) were rejected.
- `CsvWriter::close()` did not notice a full disk; `bcsv2csv` left half a file
  and returned 0. This was already so in 1.5.25.

Tools and bindings:

- **`bcsvRepair --in-place` could drop rows that were still readable by index, and
  reported success for output it could not write** (blocker). See the changelog
  for the new rules on backups, zero fill and loss figures.
- **The Unity plugin did not load in Unity 2022.3** (blocker; also in 1.5.25), see
  the note on plugin sidecars below.
- C#/Unity: `Layout` stayed empty or stale after a reopen, failed opens had an
  empty or old reason, and `Close()` hid a full disk.
- `read_dataframe` returned columns in file order without pyarrow, and
  `optimize_dtypes=False` gave other dtypes with pyarrow than without.

Windows:

- **The weekly CI run was red on Windows since 2026-11-16.** Nine cases of
  `RepairFooterMatchesSequentialAndDryRun` failed because `cmd /c` stripped the
  quotes of their command line; fixed in the test.
- **MSVC 19.52 (toolset 14.52, on GitHub's image since mid-November) compiles a
  bit read wrongly in Release builds.** After `b.set(); b.reset(3);` on a
  `Bitset<8>`, `b[3]` gave `true`. The object code shows a compiler defect: it
  stores the right word (`0xF7`) and returns a constant 1. `Bitset::Reference`
  now loads the word from memory with this and later MSVC versions; other
  compilers build the same code as before. `Row`, the codecs and the C API were
  not affected: their tests passed without the workaround, and the C API library
  contains no such code sequence. `FixedBitsetClearTest` covers the pattern.
- **The C API array functions built a `std::span` before checking `count`**
  (also in 1.5.25). The call was still refused, but the debug standard library
  of MSVC stops the program on such a span: the Windows Debug job hung. Fixed;
  the suite also passes with `-D_GLIBCXX_DEBUG`, which finds the same defect on
  Linux.
- MSVC rejected a length check behind `RowStatic::set()` as unreachable (C4702),
  and the benchmark report could not be written with the Windows code page.
  Both fixed. CI gives every test 300 seconds, so that a hang is reported.

Build, packaging and release:

- **NuGet `osx-x64` could not have shipped** (blocker). The library was
  cross-compiled on an arm64 runner, whose Python cannot load an x86_64 library
  in the version check; the release gate would then have refused every channel.
  The job now runs on `macos-15-intel`.
- **`git commit -a`, as the release instructions said, would have left out 12
  new files that tracked files refer to** (blocker), among them
  `cmake/bcsvConfig.cmake.in`, without which nothing configures. The
  instructions now stage new files explicitly and `check_versions.py` warns.
- The old CMake target names were wrappers on which `$<TARGET_FILE:bcsv_c_api>`
  failed; they are aliases now. `bcsv::bcsv` also exists for
  `add_subdirectory()`.
- musllinux wheels, shipped with 1.5.25, had been dropped unannounced; they are
  built again.
- `install.sh --uninstall` left the last recorded file behind, could remove
  empty shared directories such as `/usr/local/bin`, and did not find
  installations made with the older script.
- Instructions for using the headers without CMake omitted the required
  `BCSV_HAS_BATCH_CODEC=1`.
- CMake 3.28 and later scanned every source for C++20 modules, of which BCSV has
  none: 69 extra scan steps next to 89 compile steps, and a failed build with
  Clang when `clang-scan-deps` is missing. Off now for BCSV's own targets.
- The C API tests and examples ignored `CMAKE_CROSSCOMPILING_EMULATOR`, so a
  cross build could not run them under qemu or wine. They use it now.
- The Unity plugin sidecars used importer format version 3, which Unity
  2022.3 does not read (2021.3 was not tested). They are version 2 now, and
  `scripts/check-unity-package.sh` rejects version 3.
- New regression test: `tests/integration/test_installed_package.py`.

Validation after these fixes:

| Platform | How | Result |
|---|---|---|
| Linux x86-64, GCC 16, Release | native | 1101 of 1101 CTests |
| Linux x86-64, ASan and UBSan | native | 1082 of 1082, no reports (without the Python-driven tests) |
| Linux ARM64, GCC | qemu | 1089 pass, 3 locale tests skipped; `test_c_api_defects_1520` cannot restart itself under qemu |
| Windows x64, MinGW | Wine | all pass except 3: `Writer_NoWritePermission` and `Writer_GetErrorMsg_AllCases`, which fail the same way with 1.5.25 under Wine and pass on GitHub's Windows, and the export check (MinGW exports more symbols than MSVC) |
| Linux x86-64, musl and libc++ | cross build | 1087 pass, 3 locale tests skipped |
| macOS arm64 and x86-64, Clang | cross build | compiles and links; not run |
| Unity 2022.3, 6000.0, 6000.3 (2 builds), 6000.4 | Linux editor | 35 of 35 EditMode tests in each |
| C# on .NET 11 | native | 166 of 166 |
| Python 3.14 | native | 385 pass, 2 skipped |

GitHub CI runs the CTest suite with MSVC on Windows and Apple Clang on macOS,
Debug and Release, and covers the wheel, NuGet and Unity packaging jobs.

Benchmarks: `benchmark/BENCHMARK_REPORT_1.5.26.md`, measured with this code. Harness
changes of the second pass:

- Only writing and reading are timed. Before, the timers included generating and
  checking the rows, which hid most changes of the library.
- "BCSV Flexible" is the Flat codec as its name says, and the library's default
  writer is measured as a mode of its own.
- `benchmark/compare_versions.py` compares versions with one harness, interleaved, and
  measures the baseline twice as a control. `pytest_benchmark_tools` tests the tools.

## 6. Deferred to 1.6.0 / Backlog (documented, non-blocking)

- Sequential packet codecs validate packet payload checksums after delivering
  rows from a packet (end-of-packet) rather than buffering a whole packet before
  first row; direct access and batch codec validate before serving. Full
  buffering would change streaming/constant-memory semantics.
- Row decoders accept trailing bytes inside an already-checksummed row payload
  (canonical writers never emit them); strict exact-consumption validation can
  be added with 1.6 codec work.
- Unify sequential `rowPos()` (rows consumed, 1-based after `readNext()`) and
  direct `read(index)` (0-based) semantics as a documented breaking change in
  1.6; docs/comments now describe current behavior accurately.
- Full typed CSV parsing unification and `parseErrorCount` exposure through C
  API/Python/C#/Unity remain 1.6.0 F8 scope.
- C#/Unity remaining divergences (`RowDataSize`/`ColumnCountByType` NuGet
  parity, null-layout handling, silent setter error propagation,
  stream-mode `Open` convenience, P/Invoke coverage gaps) remain 1.6 binding
  work; current behavior is documented. So does throwing on a corrupt row:
  `ReadNext()` and `foreach` still end there silently, and only `ErrorMessage`
  gives the reason.
- `DevelopmentTask_1.6.0.md` planning items (E11 header-compression policy,
  metadata companion removal ordering, ASan preset, fuzz/property harness,
  full PR/tag CI test gate, dependency pinning/Dependabot expansion, boundary
  test runtime reduction, orphan `tests/vle_test.cpp` disposition) remain for
  the 1.6.0 cycle; `ToDo.md` is aligned with the planning brief.
- Parquet benchmark lane remains optional/experimental; projected/predicate
  scenarios and edge-case reporting are implemented, but it is not part of the
  default cross-format baseline.
