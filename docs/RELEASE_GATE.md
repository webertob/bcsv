# BCSV Release Gate

This document defines the test gate a release (or release candidate) must pass
before it is tagged. It complements [SECURITY.md](../SECURITY.md) and the
release workflow in [`.github/copilot-instructions.md`](../.github/copilot-instructions.md).

**This copy is the 1.5.28 profile** (ported common subset of the test-hardening
work: W1–W8 without the 1.6.0-only suites). 1.5.28 has no `tests/v16`,
`tests/compat`, `tests/fuzz`, golden suites, `benchmark/gates.py`,
`tests/integration/test_versions.py` or `tests/integration/test_publishing_guards.py`,
and no zstd codec or `BCSV_REQUIRE_OLD_READER` option. The shared policy, the
skip audit and the tag hygiene are identical to the 1.6.0 gate.

**Gate rule:** 0 failed tests and **0 skips that are not in
[`tests/known_skips.txt`](../tests/known_skips.txt)**, 0 deselected tests,
all required suites present, and every required test-count expectation met on
every platform in the matrix below. `scripts/check_test_skips.py` enforces the
skip, count, required-suite and stale-allowlist rules mechanically; see
[Skip audit](#3-skip-audit).

---

## 1. Required matrix

| Platform | Compiler / toolset | Build | Required configuration |
|---|---|---|---|
| Windows 11 (laptop) | MSVC 19.44.35228 (VS 2022 17.14, documented minimum) | Release, `/W4 /WX` (`BCSV_WERROR=ON`, default) | all targets (library, tools, tests, benchmarks, examples) |
| Windows 11 (laptop) | MSVC 19.52.37029 (VS 2026 18.12) | Release, `/W4 /WX` | all targets |
| Linux x86_64 (HeavyHitter) | GCC 16.2.1 | Release, `-Werror` (project default) | all targets incl. benchmarks; `/dev/full`, `bash`, `de_DE.UTF-8` or `fr_FR.UTF-8` locale installed |
| Linux x86_64 (HeavyHitter) | Clang 23.1.7 | Release, `-Werror` | same as GCC |

CMake options common to every gate build (all are defaults except the explicit
locale/dependency setup):

| Option | Value | Why |
|---|---|---|
| `BUILD_TESTS` | `ON` | gtest suite, C API tests, Python integration registration |
| `BUILD_TOOLS` | `ON` | CLI tools; defines `BCSV_TOOL_DIR` for the tests (tool tests fail, not skip, when missing) |
| `BUILD_BENCHMARKS` | `ON` | `bench_macro_datasets` and `bench_codec_compare` must compile (they are part of the build gate) |
| `BUILD_EXAMPLES` | `ON` | self-validating example CTest entries |
| `BCSV_ENABLE_BATCH_CODEC` | `ON` | default file codec; without it tools/tests skip or behave differently |
| `BCSV_WERROR` | `ON` (default) | `/WX` on MSVC, `-Werror` on GCC/Clang |

1.6.0-only options not present on 1.5.28: `BCSV_ENABLE_ZSTD` (no zstd codec on
1.5.28) and `BCSV_REQUIRE_OLD_READER` (no `tests/compat` on 1.5.28).

Not part of the release gate:

- `python/tests/` (pybcsv bindings) are not registered with CTest; CI has a
  separate `pybcsv` job. They are not audited by `check_test_skips.py`.
- Sanitizer presets (`clang-asan`, `clang-tsan`, `clang-ubsan`) are an optional
  pre-release lane (see `tests/README.md`); `tests/known_skips.txt` carries a
  `sanitizer` profile for a full `bcsv_gtest` run under ASan/TSan configured
  with the gate options.

### 1.1 Old readers (1.6.0 only; not applicable to 1.5.28)

1.5.28 has no `tests/compat` and therefore no old-reader tests and no required
release tags for the gate. (On 1.6.0 the four tags `v1.5.0`, `v1.5.25`,
`v1.5.26`, `v1.5.27` are required with `BCSV_REQUIRE_OLD_READER=ON` and are
fetched in a separate gate clone; see the 1.6.0 copy of this document.)

### 1.2 Python dependencies

The integration suites registered in CTest require:

- Python 3.11–3.14 (matching the pybcsv wheels) with `pytest`
- `pyarrow` and `pandas` and `numpy` (parquet tools and integration helpers)
- a built `pybcsv` Python package (parquet tools; `python/` — e.g.
  `python -m pip install ./python` or build the wheel)
- `cmake` on `PATH` or `BCSV_CMAKE` pointing at it (`pytest_installed_package`
  on Linux)

`pytest_parquet_tools` is a **required suite** on both release profiles.
Missing dependencies make it skip at collection (`pytest.importorskip` → one
`collection skipped` pseudo-test and 0 collected tests) and/or exit 5; the
skip audit treats that as a failing required suite, never as an allowlisted
skip. (1.6.0 additionally requires `pyyaml` for `pytest_publishing_guards`;
1.5.28 has no publishing-guards or versions test module.)

---

## 2. Configure, build and run

Run on the 1.5.28 branch (`quality/test-hardening-1.5.28` / its port branch)
with the matrix rows above. Use a build directory dedicated to the gate.

### 2.1 Configure and build (Windows example)

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S <gate-clone> -B <gate-build> -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
  -DBUILD_TESTS=ON -DBUILD_TOOLS=ON -DBUILD_BENCHMARKS=ON -DBUILD_EXAMPLES=ON ^
  -DBCSV_ENABLE_BATCH_CODEC=ON ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=<deps>\googletest-src ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=<deps>\googlebenchmark-src ^
  -DPython3_EXECUTABLE=<python.exe>
cmake --build <gate-build> --parallel 8
```

MSVC 19.52: use VS 2026 `vcvars64.bat` and a separate build directory. Linux
(HeavyHitter): use `-DCMAKE_BUILD_TYPE=Release`, GCC or Clang, `-G Ninja`, and
`python3`; configure inside the jobgate allocation
(`~/.local/bin/jobgate run --mem 8G --cpus 8 --max-wait 300 -- <cmd>`).

### 2.2 Direct gtest run (required for skip auditing)

CTest discovers every gtest case as its own CTest test; `GTEST_SKIP()` exits 0,
so CTest reports skipped gtest cases as **Passed**. Always produce the gtest
XML report directly:

```bat
cd <gate-build>\tests
..\bin\bcsv_gtest.exe --gtest_output=xml:<logs>\gtest.xml
```

Expect exit code 0, `[  PASSED  ] <expected> tests`, and no `[  SKIPPED  ]`
lines on the release profiles.

### 2.3 pytest suites (JUnit XML per suite)

Run **from the repository root with relative paths** so pytest's JUnit
`classname` is `tests.integration.<module>` / `benchmark.tests.<module>`
(rootdir-relative; running by absolute path from another cwd changes the
classname and therefore the allowlist node IDs). Set `BCSV_BUILD_DIR` to the
gate build directory and `BCSV_CMAKE` to the CMake executable used at
configure time.

```bash
export BCSV_BUILD_DIR=<gate-build>
export BCSV_CMAKE=$(command -v cmake)
python3 -m pytest -x tests/integration/test_cli_tools.py -v --junitxml=<logs>/pytest_cli_tools.xml
python3 -m pytest -x tests/integration/test_sampler.py -v --junitxml=<logs>/pytest_sampler.xml
python3 -m pytest -x tests/integration/test_validate.py -v --junitxml=<logs>/pytest_validate.xml
python3 -m pytest -x tests/integration/test_cast.py -v --junitxml=<logs>/pytest_cast.xml
python3 -m pytest -x tests/integration/test_compare.py -v --junitxml=<logs>/pytest_compare.xml
python3 -m pytest -x benchmark/tests -q --junitxml=<logs>/pytest_benchmark_tools.xml
python3 -m pytest -x tests/integration/test_parquet_tools.py -v --junitxml=<logs>/pytest_parquet_tools.xml
python3 -m pytest -x tests/integration/test_check_test_skips.py -q --junitxml=<logs>/pytest_check_test_skips.xml
python3 -m pytest -x tests/integration/test_stdout_failures.py -q --junitxml=<logs>/pytest_stdout_failures.xml
# Linux only (not registered on Windows / cross builds):
python3 -m pytest -x tests/integration/test_installed_package.py -v --junitxml=<logs>/pytest_installed_package.xml
```

On Windows use `set BCSV_BUILD_DIR=<gate-build>` and `set BCSV_CMAKE=<cmake.exe>`
in `cmd`, and `python` / `-m pytest`.

### 2.4 CTest (non-gtest entries)

```bash
ctest --test-dir <gate-build> --output-on-failure --no-tests=error --timeout 600
```

`--no-tests=error` is available in CMake 3.20 (the project floor). Avoid
`ctest -j` for the whole suite: parallel CTest workers overlap timing-sensitive
tests (the LayoutSync scaling check and the benchmark-harness smoke entries);
run CTest serially, or isolate timing tests with `ctest -L <label>` /
`-E` exclusions. `--output-junit` requires CMake ≥ 3.21 and is **not** used for
skip auditing (see [False-positive traps](#4-false-positive-traps)).

### 2.5 Not in CTest: Python package tests and sanitizers

- `python/tests/` (pybcsv, pandas/pyarrow/polars integration) is not registered
  with CTest; run it in the pybcsv CI job or manually with a built package. It
  is outside this gate.
- Sanitizer presets are optional; if run as a pre-release check, configure with
  the gate options and audit with `--profile sanitizer`.

---

## 3. Skip audit

`python3 scripts/check_test_skips.py` reads the direct gtest XML and the
per-suite pytest JUnit XML. It fails (exit 1) on:

- any failed test in either XML;
- a gtest test that did not run (`status="notrun"`/`result="suppressed"`, e.g.
  `--gtest_filter` deselection) or a `DISABLED_` test;
- any skip (gtest `<skipped>` / pytest `<skipped>`) with no matching
  `skip <kind> <pattern>` entry for the selected profile;
- a **stale** allowlist entry whose pattern matches no observed skip;
- a missing required suite (`require <suite>`);
- a test count that differs from `expect <suite> <count>` — this catches
  deselection such as `--deselect`, a modified `--gtest_filter`, a pytest
  module skipped at collection (`importorskip` reports one `collection skipped`
  pseudo-test instead of the expected count), or a changed test set;
- an unknown profile or a malformed manifest (exit 2).

Always run the built-in self-test after changing the script or manifest format:

```bash
python3 scripts/check_test_skips.py --self-test
```

It runs 13 synthetic gtest/pytest XML fixtures through the same CLI path:
all-green, allowlisted skips, injected gtest skip, injected pytest skip,
pytest deselection, `--gtest_filter` deselection, missing required suite,
stale allowlist entry, gtest failure, pytest failure, module skipped at
collection, bad manifest, unknown profile. The same fixtures are also covered
by `tests/integration/test_check_test_skips.py` (registered as the CTest entry
`pytest_check_test_skips`; needs no build).

Gate invocation (Windows):

```bat
python scripts\check_test_skips.py --profile windows-release ^
  --manifest tests\known_skips.txt ^
  --gtest-xml <logs>\gtest.xml ^
  --junit pytest_cli_tools=<logs>\pytest_cli_tools.xml ^
  --junit pytest_sampler=<logs>\pytest_sampler.xml ^
  --junit pytest_validate=<logs>\pytest_validate.xml ^
  --junit pytest_cast=<logs>\pytest_cast.xml ^
  --junit pytest_compare=<logs>\pytest_compare.xml ^
  --junit pytest_benchmark_tools=<logs>\pytest_benchmark_tools.xml ^
  --junit pytest_parquet_tools=<logs>\pytest_parquet_tools.xml ^
  --junit pytest_check_test_skips=<logs>\pytest_check_test_skips.xml ^
  --junit pytest_stdout_failures=<logs>\pytest_stdout_failures.xml
```

Linux: same with `--profile linux-release` plus
`--junit pytest_installed_package=<logs>/pytest_installed_package.xml`.
The command must exit 0 and print `RESULT: PASS`.

### 3.1 Allowlist policy

- `tests/known_skips.txt` is keyed by platform + config profile:
  `windows-release`, `linux-release`, `sanitizer`. Every `skip` entry states the
  test node ID (or a narrow glob when a class/parametrized family skips for the
  same reason) and the concrete reason.
- A skip that cannot run on a platform must have one entry there and an
  explicit `skipped` reason in the test itself (`skipif(..., reason="...")`);
  avoid runtime `pytest.skip` / `pytest.importorskip` inside tests for known
  platform limits. `pytest.importorskip` is reserved for genuinely optional
  dependencies, and those suites are **required** in the release gate.
- No blanket or module-level entries for `pytest_parquet_tools`: the gate
  installs the dependencies, so those tests must run.
- A skip that stops happening makes its entry stale and fails the gate: remove
  the entry in the same change that fixes/removes the skip.
- `windows-release` expects **zero gtest skips** (W3 compiles the disk-full
  tests out on non-Linux; W7 split `InterruptedFileTest` into packet and stream
  suites so `Footer` and `MissingOrDoubledPacket` no longer exist for stream
  codecs; Windows has built-in comma-decimal locales). The Windows allowlist
  entries are the POSIX-only pytest skips (rlimit `RLIMIT_FSIZE`, `/dev/full`,
  POSIX file modes, POSIX file names, shebang scripts).
- `linux-release` expects **zero skips** of any kind with the gate dependencies
  and locales installed.

### 3.2 Expected counts manifest

Counts live in `tests/known_skips.txt` (`expect <suite> <n>`) per profile and
are the deselection guard.

Current 1.5.28 port tree (W1–W7 common subset; Release, batch codec ON):

| Suite | `windows-release` | `linux-release` |
|---|---|---|
| gtest (`bcsv_gtest`) | 1262 (observed) | 1268 (observed) |
| `pytest_cli_tools` | 440 | 440 |
| `pytest_sampler` | 38 | 38 |
| `pytest_validate` | 64 | 64 |
| `pytest_cast` | 34 | 34 |
| `pytest_compare` | 45 | 45 |
| `pytest_benchmark_tools` | 51 | 51 |
| `pytest_parquet_tools` | 42 | 42 |
| `pytest_check_test_skips` | 10 | 10 |
| `pytest_stdout_failures` | 4 | 4 |
| `pytest_installed_package` | — (not registered) | 5 |

Notes on the counts:

- Pytest counts were observed with `pytest --collect-only -q` on the port
  branch. `pytest_parquet_tools` was observed at 42 tests with a locally built
  `pybcsv` 1.5.28.dev59 on Windows and Linux.
- gtest counts were observed on the gate builds (2026-12-31): **Windows
  1262** (MSVC 19.52 and MSVC 19.44; direct `--gtest_output=xml`, 0 failed, 0
  skipped, 0 not run) and **Linux 1268** on HeavyHitter GCC 16.2.1 and Clang
  23.1.7 (0 failed, 0 skipped, 0 not run). The earlier derived 1261 / 1267 were
  each off by one from re-counting the baseline plus hardening additions (W1
  +1 `Defects1528Test.EmptyStaticLayoutHasNoColumnName`, W4 +3 `JsonEscapeTest`,
  W5 +16 DirectAccess, W6 +6 `CsvWriterFailTest`, W3 `#ifdef __linux__` guard,
  W7 split −12); observed counts are authoritative. Windows is 6 lower because
  these tests are compiled on Linux but not on Windows in 1.5.28:
  `BatchCodecRecoveryTest.DiskFullIsReported`,
  `FlushAsyncTest.BackgroundWriteFailureIsReported`,
  `FormatHardeningTest.DiskFullSmallFileIsReported`,
  `RepairTest.CopyToAFullDiskFails` (W3 `#ifdef __linux__`),
  `DirectAccessTest.NoFileIndex_IndexIsBuiltWhileReadingAhead`,
  `DirectAccessTest.NoFileIndex_FileRemovedOrReplacedAfterOpen`.
- Gate run results (2026-12-31/2027-01-01, both branches at the gate tips):
  Windows MSVC 19.52 and MSVC 19.44 Release `/W4 /WX` built all 153 targets
  (incl. `bench_macro_datasets`, `bench_codec_compare`); gtest 1262/1262
  passed on both (MSVC 19.52 542.9 s), 0 failed, 0 skipped; 9 pytest suites
  (440 cli_tools with 10 allowlisted POSIX skips, 38 sampler, 64 validate, 34
  cast, 45 compare, 51 benchmark_tools with 10 allowlisted skips, 42
  parquet_tools, 10 check_test_skips, 4 stdout_failures), 0 failed; non-gtest
  CTest 15/15; `windows-release` skip audit PASS on both. Linux HeavyHitter
  GCC 16.2.1 and Clang 23.1.7 built `-Werror` (Clang configured with
  `-DCMAKE_CXX_FLAGS=-Wno-error=c2y-extensions` because the fetched
  googlebenchmark v1.9.1 header uses `__COUNTER__` under its own
  `-Wpedantic -Werror`; 124 occurrences, all in the third-party header, 0
  other warnings; GCC 0 warnings); gtest 1268/1268 passed (24.6 s GCC, 26.6 s
  Clang), 0 skipped; 10 pytest suites incl. installed_package 5, 42
  parquet_tools, 0 skips; non-gtest CTest 16/16; `linux-release` skip audit
  PASS on both.

---

## 4. False-positive traps

These are known ways a "green" gate can be wrong, and how this gate avoids
them:

| Trap | Effect | Gate rule |
|---|---|---|
| CTest JUnit for gtest | `gtest_discover_tests` runs each case as its own CTest process; `GTEST_SKIP()` exits 0, so CTest JUnit reports **Passed**, never skipped. | Audit with direct `bcsv_gtest --gtest_output=xml` (`<skipped>` element + `result="skipped"`). CTest is only used with `--no-tests=error` for non-gtest entries. |
| CTest JUnit for pytest | Pytest internal skips are invisible in `ctest --output-junit`. | Audit per-suite `--junitxml` directly. |
| `ctest --output-junit` on the CMake 3.20 floor | Option requires CMake ≥ 3.21. | Gate uses direct gtest/pytest XML; CTest only gets `--no-tests=error` (3.20). |
| `pytest_cli_tools` has no `SKIP_RETURN_CODE` | `conftest.py` skips if binaries are not found; without `BCSV_BUILD_DIR` CTest could report it skipped. | Always set `BCSV_BUILD_DIR=<gate-build>` (also makes conftest fail loudly if a tool is missing); run pytest directly and require the suite. |
| `helpers.py` batch-codec skip | Any tool stderr containing `BCSV_ENABLE_BATCH_CODEC=OFF` turns into `pytest.skip`. | Configure with `BCSV_ENABLE_BATCH_CODEC=ON`; a skip surfaces in JUnit XML as an unexpected skip. |
| Parquet suite exits 5 on missing deps | CTest `SKIP_RETURN_CODE 5` hides it as skipped. | Required suite in `known_skips.txt`; install `pyarrow`, `pybcsv`; a `collection skipped` pseudo-test and lower count are both gate failures. |
| `--gtest_filter` deselection | Filtered tests still appear in the gtest XML with `status="notrun"`. | Any not-run test fails the audit; `expect gtest` checks the count too. |
| `--deselect` / `-k` selection | Deselected tests silently reduce coverage; a "zero skips" check passes. | JUnit count is compared to `expect` per suite, so deselection fails. |
| `ctest -j` overlap | Parallel CTest workers contend for CPU and can make timing-sensitive tests flaky. | Run CTest serially (or isolate timing tests); the only sanctioned timing assertion is the LayoutSync scaling ratio in gtest, and it is a ratio, not a wall-clock bound. |
| pytest JUnit classnames depend on rootdir | Running pytest by absolute path from another cwd yields `worktrees.<dir>.tests.integration...` classnames; allowlist node IDs would not match. | Run the gate pytest commands from the repository root with relative paths (§2.3). |
| In-process `_Exit` / thread timeouts | Aborting gtest from inside a test truncates the XML before it is written, hiding skips/failures. | `UnclosedFileTest.RebuildIndexesTheCompleteRows` runs the rebuild in the `bcsv_rebuild_child` child process and terminates it on timeout; no `_Exit` in tests. |
| `#ifdef`-compiled-out tests | Disk-full/allocation tests compiled out are invisible to skip auditing. | `expect gtest` counts are per profile (Windows 1262 / Linux 1268 observed); the Linux-only tests are compiled in on the Linux gate, and the Windows-skipped POSIX Python tests are explicitly allowlisted. |

### 4.1 Windows write-failure coverage gap (W6)

**Write-failure coverage (T4b/T6, W6).** The `CsvWriter` stream-failure contract
(short write, throwing `overflow`, `sync()` failure at final flush, open on an
already-failed stream, `close()` throwing `std::runtime_error` with non-empty
getErrorMsg and clearing/being idempotent, reuse after failed close) is
covered portably by `tests/csv_writer_fail_test.cpp` on both platforms. The
owned-file branch of `CsvWriter` (`open(path)`, member `stream_`) and the
binary `Writer` / `bcsvRepair` file-output paths cannot be made to fail
portably from a unit test: full-disk simulation remains **POSIX-only**
(`/dev/full` and `RLIMIT_FSIZE` tests in `tests/integration/test_cli_tools.py`),
so those tests stay mandatory in the Linux gate. On Windows those tests are
skipped with explicit `skipif(sys.platform == "win32", reason="needs POSIX
resource.setrlimit (RLIMIT_FSIZE)")` and allowlisted in `[windows-release]`.
The Windows **stdout** failure path is covered: `tests/integration/test_stdout_failures.py`
(CTest `pytest_stdout_failures`, required on both profiles) closes the stdout
pipe after the CSV header and requires nonzero exit, no success output and
`I/O failure` on stderr (POSIX may instead terminate on SIGPIPE). No production
failure hook was added.

---

## 5. Tag and ref hygiene

While the release branches are active, the shared clones and worktrees are used
by several sessions. In the shared clone:

- **Never** `git pull`, `git fetch --tags`, `git fetch --force`, `git tag`,
  `git tag -d`, `git config` changes, or `git gc` / `git worktree prune`.
- Fetch branches with `git fetch origin --prune --no-tags` (no trailing
  refspec); push only your own `quality/ws-*` or `quality/test-hardening-*`
  branch, explicitly.
- Release tags belong to the release manager. (The 1.6.0 gate clone fetches the
  four old-reader tags explicitly and non-forced; 1.5.28 has no old-reader
  tests.)

**Known tag mismatch (reported to maintainers):** local annotated tag
`v1.6.0-rc.0` (object `9fdce0a`) points at commit `ccf705b`, while `origin` has
`v1.6.0-rc.0` (object `162b841`) pointing at commit `32925e0`; `git fetch --tags`
fails with "would clobber existing tag". `GetGitVersion.cmake` only fails on an
exact tag on HEAD (dev builds are safe), but `git describe` prints a misleading
`v1.6.0-rc.0-28-g…`. Do not fix this from a worker session; the release manager
resolves the tags.

Release notes / known issues for 1.5.25 (MSVC 19.52 bitset miscompile, broken
Windows test harness, use 1.5.27/1.5.28) are in
[KNOWN_ISSUES_1.5.25.md](KNOWN_ISSUES_1.5.25.md) (W8).

---

## 6. What to record for a gate run

For each matrix row, keep under `tmp/results/<platform-config>/` (or the PR
description / plan status log):

- commit SHA and branch, compiler/toolset version, CMake options;
- `bcsv_gtest` XML + summary line (tests/failed/skipped), CTest output
  (`--no-tests=error`), pytest JUnit XML per suite;
- `check_test_skips.py` output ending in `RESULT: PASS` (plus
  `--self-test` output);
- the observed test counts recorded in `tests/known_skips.txt` (gtest
  Windows/Linux and `pytest_parquet_tools`);
- any known issue, with link and evidence.
