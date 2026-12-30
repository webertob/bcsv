# Review of the 1.6.0 delivery plan (draft 3)

**Reviewed:** `PLAN.md` at `ae174d7`, against the development task, `ARCHITECTURE.md`, `docs/FORMAT.md`, the code on
`1.6.0-dev`, the package worktrees (including the uncommitted 1.5.27 core changes) and the host. Nothing was built.

**Verdict: do not start wave 1 from this draft.** The structure holds and no redesign is needed. But several gates
would pass without proving their claim, a few required changes belong to no package, and the host rules would allow
another out-of-memory failure. All fixes are edits to the plan.

Short names: PLAN §n is this plan, A§n the architecture, F§n the format.

---

## Must fix

### M1. The host rules do not protect against out-of-memory

**Evidence.** PLAN §2 "Main host" allows four agents to build at once and gives bare `flock` commands. It has no memory
limit and does not mention `<repo>/tmp/run-limited.sh`, which gives each command its own scope (12 GB default), two build
slots and the benchmark lock. One TSan test program reached 41.8 GB on this 64 GB host. PLAN asks for TSan in 1.3 and
"over the full suite" in 4.1.

**Edit.** Replace the commands and the "four agents" rule in §2 with:
- Every build, test, benchmark, fuzz run, `pip install`, `dotnet test` and Unity run goes through
  `<repo>/tmp/run-limited.sh build|bench <cmd>`. No bare `cmake --build`, `ctest` or `flock`. At most two heavy
  commands run at once. Waiting commands run in the background. Do not nest the wrapper.
- A command killed at the cap is a **failure**: report it, never drop the test from the run silently. Only the lead
  raises `BCSV_MEM_MAX`.
- TSan and ASan runs name their test filter; 4.1 runs the suite in shards and lists every test it had to leave out and
  why. libFuzzer gets `-rss_limit_mb`.
- G0, the gate lines in §2 and the briefs of agents already running are changed accordingly.

### M2. Python gates test the main checkout, not the package

**Evidence.** `python3` is `<repo>/.venv/bin/python3`. It holds an editable install whose import finder maps `pybcsv`
to absolute paths under `<repo>/python/`, with a compiled extension dated 24 November (`1.5.26.dev2`). Tried from a
worktree: `import pybcsv` resolves to `<repo>/python/pybcsv/__init__.py`. So `pytest python/tests`, and CTest's
`pytest_parquet_tools` (which takes `python3` from the PATH), pass or fail regardless of the worktree's code.
`pandas` and `polars` are not installed, so those tests skip. This affects 0.6, 3.2, 3.4, 4.5 and G0.

**Edit.** New rule in §2: each worktree that runs Python makes its own `<worktree>/.venv`, installs `./python`
(not editable) with `pytest numpy pandas pyarrow polars`, and passes `-DPython3_EXECUTABLE=<worktree>/.venv/bin/python`
to CMake. The gate first prints `pybcsv.__file__` and `pybcsv.__version__` and fails if the file is outside that
environment. A skip for a missing dependency fails the gate. Nobody runs `pip install` into `<repo>/.venv`.

### M3. New features can be silently switched off while all gates are green

**Evidence.**
- 1.5.27 adds `DEFINED_FILE_FLAGS` (bits 0–4 only), and `Writer::open()` computes
  `flags & DEFINED_FILE_FLAGS & ~ROW_CODEC_FLAGS_MASK` (`fix/1.5.27-core`, `definitions.h`, `writer.hpp`). After the
  merge a caller's `ZSTD_COMPRESS` is dropped and the file is written with LZ4. A round-trip test still passes, and so
  does "PyArrow and pybcsv both decompress". PLAN §2 says of exactly this code: "No package here changes that code."
- F10, the owner's addition: the SCHEMA section is used "only if it is smaller", but no gate requires that it is ever
  used. B3 ("never larger") passes with the feature dead, and the F§9 example has a plain schema.

**Edit.**
- §2 table: remove the flag mask from "no package changes it". 1.0(b) adds `ZSTD_COMPRESS` to the caller-settable
  bits and `DELTA_SPARSE` to `ROW_CODEC_FLAGS_MASK`; `SCHEMA_SECTION` and `HEADER_METADATA` stay writer-owned (2.1).
  One test per bit: set by the caller, found or not found in the file.
- 1.3b gate: the written header has `ZSTD_COMPRESS` and the block starts with the zstd frame magic `28 B5 2F FD`.
- 2.1 gate: a layout with many similar names gives `SCHEMA_SECTION` with LZ4 and a smaller header than the plain
  block, and `Layout`, `LayoutStatic`, `bcsvRepair` and every reading tool read it.
- 2.4b and 3.1–3.3 gates: for every requested codec, check the flags of the output, not only its values.

### M4. The downgrade cannot be checked with the old reader as it is

**Evidence.** K5 and gate 2.4 say that 1.5.26 and 1.5.0 read a downgraded file with values compared.
`tests/compat/old_reader.cpp` returns only the open result, the messages and a row count. 2.4 does not own
`tests/compat/`. A downgrade that writes wrong values would pass.

**Edit.** 1.4a: the old programs also write every value (canonical text or a hash per column, floats as bit patterns)
and are built for 1.5.0, 1.5.26 and 1.5.27. 2.4 compares that output with the source. Negative test: one changed cell
makes the comparison fail.

### M5. Small floats have sites that no package owns, one of which reports wrong results

**Evidence.**
- `src/shared/comparison.h:247`: `compareCellStrict()` ends in `default: return true`. `bcsvCompare.cpp:236` reaches it
  for every column whose two types are equal. Two files with different FLOAT16 values are reported **identical**.
  `src/shared/` belongs to no package (3.5 owns `src/tools/**`).
- `file_header.hpp:181` rejects types above `STRING`. 1.2 must round-trip the new types through files but does not own
  `file_header.*`; 1.4, which does, runs in parallel.
- 1.2 owns "the flat, ZoH and Delta002 codecs". Delta003 is written in parallel, neither needs the other, and no gate
  puts a small float through Delta003.
- `definitions.h` (`ValueType`, `sizeOf`, `defaultValue`, `toColumnType`) is not in 1.2's list.

**Edit.** 1.0(b) widens the header type check (types 12–14 only in `BCS1` files, with a test for `BCSV`). Add to 1.2:
`definitions.h` (after 1.0) and `src/shared/{comparison,validation}.h`, with a test that `bcsvCompare` reports one
differing bit per new type. 2.3 (or the later of 1.2 and 2.3 to merge) needs the other and tests all patterns through
Delta003 for `Layout` and `LayoutStatic`. An unhandled type in a comparison must count as "different".

### M6. Unity is not proven by the pipeline, and 3.3 has no gate

**Evidence.** In the v1.5.26 tag run of `unity-package.yml` the job "Unity EditMode tests" is green with checkout and
tests **skipped**, because there is no licence secret (public API, run 52579576602). So three green packager runs do
not even show that the Unity C# code compiles. 4.5 lists the writers C++, C, Python and C#, not Unity. The 3.3 row has
no own gate, and risk 18 accepts "otherwise stated in the rc report". The owner requires Unity implemented **and tested**.

**Edit.**
- Gate for 3.3, in both trees: metadata set/read/copy, the three small floats, `delta_sparse` and zstd write and read,
  `Convert` in both directions, `ParseErrorCount`, throwing readers, `BcsvRecorder`/`BcsvPlayer`.
- A local run is a hard gate of 0.5, 3.3 and 5.1:
  `scripts/run-unity-tests.sh <unity-editor> build/ninja-debug`, with
  total > 0, failed = 0, skipped = 0 and the counts recorded in the report. Try it **now**, before wave 1. If batch
  mode has no licence, ask the owner; do not substitute a note.
- 4.5 includes Unity through EditMode tests on the shared fixtures.

### M7. Two surfaces are delivered by no package

**Evidence.**
- Wheels ship a fixed tool list: `PYBCSV_TOOLS` in `python/CMakeLists.txt:218` and `TOOLS` in `pybcsv/tools.py`.
  `bcsvConvert` is in neither; `tools.py` and `python/tests/test_tools.py` have no owner, and `python/CMakeLists.txt`
  belongs to 1.3a, which runs long before 3.6. pip users would get no converter.
- F5 asks for the codecs in the CLI. The tools' accepted names are in `cli_common.h:62` and `resolveCodecFlags()`.
  No package is told to add `delta_sparse` or `packet_zstd_batch` to `csv2bcsv`, `bcsvGenerator`, `bcsvSampler` or
  `bcsvCast`, and A§8.4 does not mention it.

**Edit.** 3.6 also owns the two tool lists and `test_tools.py`, with a gate "`pybcsv.tools.run('bcsvConvert', …)` from
an installed wheel". 3.5 adds both codec names to every tool with codec options, to `resolveCodecFlags()` and to the
codec names printed by `bcsvHeader` and `bcsvValidate`, with a test per tool.

### M8. Nobody may make the writer write DELTA003

**Evidence.** The row-codec flag of a writer comes from the `RowCodecFileFlags` trait in `writer.h:40-52`. A Delta003
writer needs a specialization there (and the `WriterDeltaSparse` alias of A§7.1). `writer.h` is owned by 2.1, then 2.4.
Without it, a `Writer` with the new codec writes no row-codec bit, and 2.2's gates (flush after every row, backward
direct access, poisoned writer, crash and repair, long stream) cannot run.

**Edit.** 2.2b owns this trait and alias as an additive block in `writer.h` (a merge of its own, after 1.0); note it in
the serialisation table.

### M9. Gates that need work which is not among their "needs"

**Evidence.**
- 2.1 must write and read the F§9 file byte for byte. That file is DELTA003 with dictionary references. 2.1 needs
  neither 2.2 nor 2.3.
- 2.1 must test K1/K2 "with each small float type". It does not need 1.2.
- 2.4a converts "every golden file of 1.2–1.5". Reading 1.2 files is 1.4b; 2.4(a) needs only 2.1.

**Edit.** Keep 2.1 independent: its byte-exact test uses a DELTA002 variant; move the F§9 file and the small-float
K1/K2 cases to 2.4b (which already needs 1.2 and 2.3). Add 1.4b to the needs of 2.4a.

### M10. Parallel packages own the same file

**Evidence.** 1.3b owns `codec_file/**`, which contains `packet_scan.h` and must change it (the block algorithm goes to
`scanPacket()`). 1.4 also lists `packet_scan.h`. §3 runs them in parallel; the serialisation table gives no order
between them.

**Edit.** `packet_scan.h`: 1.3b, then 1.4, then 2.1. 1.4 does not touch it until 1.3b is merged.

---

## Should fix

| # | Finding and evidence | Edit |
|---|---|---|
| S1 | 1.0 cannot pass G0 inside its file list. New enum values break `tests/bench_dataset_profiles_test.cpp:58` (switch without `default`, presets use `-Werror`). Removing `fileMinor` changes callers in `reader.hpp:195,288`, `file_codec_dispatch.h:129`, `packet_scan.h:99` and tests (`file_codec`, `codec_dispatch`, `row_codec_delta002`, `layout_guard`). | List them for 1.0 (it merges before their owners start). |
| S2 | G0 has no configure step, so a build tree made without `-DBCSV_REQUIRE_OLD_READER=ON` skips the old-program tests. `dotnet test` finds no native library unless told (CI sets `LD_LIBRARY_PATH`). `run-unity-tests.sh` defaults to `build/`, the presets use `build/ninja-debug/`. | Write G0 as full commands: configure with the option, `LD_LIBRARY_PATH=<worktree>/build/ninja-debug` for .NET, the build directory for Unity. Every skipped test is listed and explained. |
| S3 | the ARM64 host: the source arrives by `git archive`, without tags, so `tests/compat` is silently not built, although §2 says "with golden and compat tests". Nothing produces the files for "equal bytes on ARM64 and x86-64". | Send a `git bundle` with the release tags, or state that compat does not run there. Give one package a script that writes a fixed set of files with creation time 0 and prints their SHA-256. |
| S4 | 1.1, 1.4b and 4.1 require libFuzzer targets. There is no fuzz code or CMake for it, `tests/CMakeLists.txt` is frozen, and the `tests/v16/*.cpp` glob builds gtest sources. | 1.1 (or 0.3 again) adds `tests/fuzz/` with its own CMake file and one `add_subdirectory` line; later packages add targets there. |
| S5 | 2.1 is too large for one agent: schema section, header metadata, `BID2`, footer verification in `open()`, creation time, repair and benchmarks across seven files on the longest chain. | Split: 2.1a header (schema section, header metadata), 2.1b footer and repair. Same agent, two merges, two reviews. |
| S6 | The cross-language matrix (4.5) is an agent task, not a committed test. CI then proves neither invariant 12 nor that the bindings read old files. | 4.5 delivers fixtures and tests in the Python, C, C# and Unity suites (golden files 1.2–1.5, byte equality against committed references). |
| S7 | Gates of 3.1 and 3.2 do not name the new codecs or conversion. | Add `delta_sparse`, zstd, metadata and `convert` in both directions to each, per M3. |
| S8 | "Artifacts named `1.6.0rcN`" cannot be checked: artifact downloads answer 401 without a token and artifact names carry no version. Run, job and step status are readable (60 requests per hour). | List the workflow steps that verify the version inside the run and check that they ran, not skipped. Add such a step where a package type has none. Poll sparingly. |
| S9 | The publishing guards are checked once, by hand, before the first push. 1.3a edits `release-publish.yml` afterwards, and other packages may touch workflows. | 0.2 adds a CTest that asserts the tag filters, the two `!contains(github.ref_name, '-')` conditions and the `upm` refusal. Before each tag push: `git diff v1.5.26 -- .github/workflows`. |
| S10 | Brief §7 criteria without a measurement: dictionary against Parquet on string-heavy data, metadata against the naive map, seek latency, peak memory of reader, writer and converter. The definition of done requires all of them measured. | Add them to the 4.2 report. |
| S11 | B2 compares with "the prototype". No prototype is in the repository or `tmp/`, and the six recordings are identified only by column count. | Name the prototype's location, or give the lead a private list (file to column count) and the baseline numbers for 2.2. |
| S12 | `compare_versions.py` compiles the harness with LZ4 objects only. If the zstd guard is on by default, `gates.py` no longer links after 1.3b, and 1.3 may not change existing benchmark files. | State that the macro is opt-in like `BCSV_HAS_BATCH_CODEC`; 1.3b's gate runs `gates.py`. |
| S13 | K1 compat lists no `bcsvRepair` of 1.5.27, although 1.5.27 changes that tool. | Add it: refuses a 1.6 file, file unchanged to the byte. |
| S14 | The umbrella header `bcsv/bcsv.h` has no owner; new public headers (`metadata.h`, `file_convert.h`, `small_float.h`) may stay unreachable for consumers. | Each package adds its include; `test_installed_package` uses the new API through `<bcsv/bcsv.h>`. |

Minor: the rows of A§10 add up to **+2570**, as PLAN says; A§10's total line says +2820.

## Checked and found sound

- `release-publish.yml` ignores tags containing `-`; the 0.2 branch keeps the rc off TestPyPI and the `upm` branch;
  `ci/**` starts `ci.yml` only. The benchmark workflow excludes rc tags. No publishing path for `v1.6.0-rc.N` was found
  with 0.2 merged.
- `git push` over https with the stored credential and the public REST API for run status are workable without `gh`.
  Whether the token may push workflow files is still unproven; the first `ci/**` push will show it.
- Coverage of F1–F10 and K1–K6 is otherwise complete, including the refusal of 1.0/1.1 and reading 1.2.
