# BCSV — Copilot Instructions

Binary-CSV (BCSV): C++20 header-based library (CMake package; generated
`version_generated.h` + bundled LZ4/xxHash compiled/linked) for fast, compact
time-series storage. Streaming row-by-row I/O, constant-time writes, crash
resilient. Targets STM32 to desktop.

Minimum toolchains: GCC 13+, Clang 16+/libstdc++13, MSVC 2022 17.4+, Xcode 15.4+,
Arm GNU 13.2+ (STM32 Linux), Vitis/PetaLinux 2024.1+ (AMD/Xilinx Linux).
CMake 3.20+ (oldest version tested — `cmake --preset` needs 3.21+; verified by the
`min-cmake` job in ci.yml, which runs weekly/on-demand).
Python: pybcsv ships cp311–cp314 wheels; free-threaded cp314t is not built yet.

## Build & Test Commands

```bash
# Debug build + unit tests
cmake --preset ninja-debug && cmake --build --preset ninja-debug-build -j$(nproc)
./build/ninja-debug/bin/bcsv_gtest

# Release build
cmake --preset ninja-release && cmake --build --preset ninja-release-build -j$(nproc)

# Run ALL tests (unit + integration via CTest)
ctest --test-dir build/ninja-debug --output-on-failure

# Filter specific test suite
./build/ninja-debug/bin/bcsv_gtest --gtest_filter="ComprehensiveTest.*"

# C API tests (all four executables are also registered with CTest)
./build/ninja-debug/bin/test_c_api && ./build/ninja-debug/bin/test_row_api \
  && ./build/ninja-debug/bin/test_c_api_full && ./build/ninja-debug/bin/test_c_api_defects_1520

# Quick micro benchmark
python3 benchmark/run.py wip --type=MICRO --no-report

# Macro benchmark (15 profiles)
python3 benchmark/run.py wip --type=MACRO-SMALL

# Codec parity investigation (Flexible vs Static)
./build/ninja-release/bin/bench_codec_compare \
    --rows=50000 --iterations=5 --profile=measurement_campaign \
    --storage=both --json=tmp/parity_investigation.json

# Build single CLI tool
cmake --build --preset ninja-release-build --target bcsvSampler -j$(nproc)

# Clean rebuild
rm -rf build/ninja-debug && cmake --preset ninja-debug && cmake --build --preset ninja-debug-build -j$(nproc)

# System-wide install (Ubuntu / CachyOS — requires sudo)
bash scripts/install.sh                  # installs to /usr/local (uses sudo if needed)
bash scripts/install.sh --prefix ~/.local # user-local install, no sudo/ldconfig
bash scripts/install.sh --prefix ~/.local --uninstall
```

The install script does a minimal raw CMake Release build in `build/install` (tools ON,
tests/benchmarks/examples OFF so it does not fetch GTest/Benchmark; works on CMake 3.20),
then runs `cmake --install` and updates `ldconfig` only for system prefixes.
Installed locations: `$PREFIX/bin/` (11 CLI tools), `$PREFIX/lib/libbcsv_c_api.so`,
`$PREFIX/include/bcsv/`, `$PREFIX/lib/cmake/bcsv/`, `$PREFIX/share/doc/bcsv/LICENSE`.

## Project Layout

```
include/bcsv/         # C++20 headers (.h = declarations, .hpp = implementations); version_generated.h is generated into build tree/release zip
  codec_row/           # Row codecs (flat001, zoh001, delta002) + dispatch
  codec_file/          # File codecs (stream, packet, LZ4 variants) + packet_scan
  sampler/             # Bytecode VM for row filtering/projection
include/lz4-1.10.0/   # Bundled LZ4 (compiled/linked by CMake; system liblz4 >= 1.9.4 used if found)
include/xxHash-0.8.3/ # Bundled xxHash (XXH_INLINE_ALL)
include/CLI11-2.6.2/  # Bundled CLI11 (tools only)
src/tools/             # 11 CLI tools (csv2bcsv, bcsv2csv, bcsvHead/Tail/Header, bcsvSampler, bcsvGenerator, bcsvValidate, bcsvRepair, bcsvCast, bcsvCompare)
src/shared/            # Shared test/benchmark datasets, validation/comparison helpers
tests/                 # GTest suite (41 compiled .cpp, three of them in `v16/`; optional lz4_stress_test.cpp; vle_test.cpp is orphaned/not built) + C API tests (4 .c) + Python integration tests (9 pytest modules)
benchmark/             # Python orchestrator + benchmark executables + 1.5.26 report
python/                # nanobind bindings + pandas/Polars/Parquet integration
csharp/                # C# / NuGet bindings (P/Invoke)
unity/                 # Unity bindings (same C# code in BCSV namespace)
examples/              # 11 C++ example programs
```

## Naming Conventions

| Element | Convention | Example |
|---------|-----------|---------|
| Private members | `snake_case_` (trailing `_`) | `file_path_`, `row_count_` |
| Public members | `snake_case` | `version_major`, `name` |
| Functions/methods | `lowerCamelCase` | `addColumn()`, `readNext()` |
| Classes/structs | `UpperCamelCase` | `Layout`, `FileHeader` |
| Constants/enums | `CAPITAL_SNAKE_CASE` | `MAX_COLUMNS`, `ZERO_ORDER_HOLD` |
| C API | `bcsv_snake_case` | `bcsv_reader_open()` |

## File Organization

- `.h` = concise declarations, human-readable
- `.hpp` = implementations, detailed logic
- Header guard: `#pragma once`
- Include order: standard library (`<>`) first, then project headers (`""`)

## Error Handling

- I/O operations (`open`, `readNext`, `writeRow`): return `bool`, use `getErrorMsg()` for details
- Logic errors (out-of-range, type mismatch): throw exceptions
- Debug output: controlled by `DEBUG_OUTPUTS` constexpr in `definitions.h`

## Key Design Patterns

- **Streaming I/O**: never load entire file — row-by-row read/write
- **Observer pattern**: `Layout` notifies attached `Row` objects of schema changes
- **Codec-based design**: row encoding (Flat/ZoH/Delta) and file codec (stream/packet) are orthogonal template axes
- **Three-container Row**: `bits_` (Bitset), `data_` (byte vector), `strg_` (string vector)
- **Codec separation**: wire-format lives in codec classes, not in Row
- **LayoutGuard**: RAII lock prevents layout mutation while a codec is active

## Temporary Files Policy

Use `tmp/` under project root for scratch work — it's gitignored.

## Release Workflow (hub-and-spoke ship gate)

Version bumps start from `VERSION.txt` (single source of truth): run
`scripts/update_version.sh X.Y.Z` to update `VERSION.txt`, `README.md`'s
`**Current Version:**` banner and version badge, `unity/package.json` and
`csharp/src/Bcsv/Bcsv.csproj` (plus generated `python/VERSION.txt` if present)
and verify stamps; update `CHANGELOG.md` in the same commit, and `git add` new
files explicitly (`git commit -a` skips them; `check_versions.py` warns). Tag
`vX.Y.Z` **after** the bump commit (see `VERSIONING.md`). Follow [Keep a Changelog](https://keepachangelog.com/)
format (Added/Changed/Fixed/Removed sections).

Pipeline layout (rationale: header comment of `release-publish.yml`):

- **Spokes** (`build-and-publish.yml`, `csharp-nuget.yml`, `unity-package.yml`) are
  build-test-archive only — they never publish. Triggers: `vX.Y.Z` and `vX.Y.Z-rc.N`
  tags, PRs, manual. One exception: `vX.Y.Z` tags also upload the wheels to TestPyPI.
- **Hub** (`release-publish.yml`, display name "Release Ship") is the *single* publisher:
  a gate job polls all three spokes' tag runs and refuses to ship unless every one is
  green; then publishes GitHub Release (include zip with generated header + `LICENSE`
  and the Unity `.tgz`), PyPI, and NuGet (in parallel, after the gate).
- `upm-branch.yml` follows the hub (never a spoke alone). Every tag trigger carries
  `'!v*-*'` so the CI-authored `*-upm` tags never start a run — keep it. In the spokes
  `'v*-rc.[0-9]+'` follows it: the last matching pattern decides.
- **Release candidates** (`vX.Y.Z-rc.N`) start the three spokes and publish nothing: the
  hub ignores the tag, the TestPyPI job skips it, `upm-branch.yml` skips it.
  Push the tag by name, never with `--tags`.
- `ci.yml` is **on-demand only** (manual dispatch, weekly cron, push to a `ci/**` branch):
  no other push and no PR starts it, so a branch with no CI runs is not a red flag. To
  check a commit on every platform: `git push origin HEAD:refs/heads/ci/<topic>`. That
  starts `ci.yml` only. Benchmarks run on release tags + manual only.
- **Retry a failed ship:** fix on master, then move the tag (`git tag -f -a vX.Y.Z <sha>`,
  `git push -f origin vX.Y.Z`). Re-shipping is safe — every publish step skips files that
  already landed. The hub runs its YAML from the tag commit; `upm-branch.yml` from master.

Invariants when editing any workflow: a spoke must never gain a publish job; no
branch-push trigger should be re-added to the packagers; only a `vX.Y.Z` tag may
publish, no release candidate and no branch.
`tests/integration/test_publishing_guards.py` (CTest, `ci.yml`, wheels spoke) checks all
three: a new publishing job or trigger has to be added there.

## Architectural Decision Records (ADRs)

Design decisions that were explicitly evaluated and accepted (or deferred) are
recorded in `docs/adr/`. Before proposing changes to error handling, wire format,
buffer strategies, or type widths, **read the relevant ADR first** to avoid
re-litigating settled decisions.

## Deep Reference

- `SKILLS.md` — public API classes, source-file inventory, CMake options/presets, codec-registry recipe
- `ARCHITECTURE.md` — design philosophy, binary format spec, roadmap
- `docs/adr/README.md` — architectural decision records (ADRs)
- `src/tools/CLI_TOOLS.md` — all 11 CLI tools with options and examples
- `tests/README.md` — test infrastructure details and current counts
- `benchmark/README.md` — benchmark orchestrator and profiles;
  `benchmark/BENCHMARK_REPORT_1.5.26.md` — current baseline report
- `ToDo.md` — open roadmap items (shipped work lives in `CHANGELOG.md`)
