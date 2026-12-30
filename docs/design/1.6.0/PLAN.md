# BCSV 1.6.0-rc.1: delivery plan

**Status:** draft 4, matched to [`ARCHITECTURE.md`](ARCHITECTURE.md), [`docs/FORMAT.md`](../../FORMAT.md) and ADRs 0008–0016 as of `33c90c3`.
The architecture review and the plan review ([`REVIEW_PLAN.md`](REVIEW_PLAN.md)) are worked in; §9 says where this plan differs from the latter.
**Input:** `DevelopmentTask_1.6.0.md` (F1–F9), owner additions: F10 (compressed header definition), the compatibility
contract K1–K6 (A§1.1), the downgrade to 1.5.
**Deliverable:** tag `v1.6.0-rc.1` pushed, all GitHub runs for it green, nothing of 1.6 published on
PyPI, TestPyPI, NuGet, GitHub Packages, GitHub Releases or the `upm` branch.
**Running beside it:** patch release 1.5.27 from master. Only its merge is part of this plan (§2).

This plan says who builds what, in which order, and how it is checked. The file format is defined in `docs/FORMAT.md`
("F§n" below), code structure and APIs in `ARCHITECTURE.md` ("A§n"). If they disagree with this plan, stop and ask the lead.

Statements marked *verified* were tried on 2026-12-29. Statements marked *unverified* come from
documentation or experience.

---

## 1. Decisions

| # | Decision | By |
|---|---|---|
| D1 | The new file magic `BCS1` and the version bump are **one commit**, the first of package 1.0. `VERSION.txt` becomes `1.6.0-rc.0`, because the rehearsal tag of D2 must match it; 5.1 sets `1.6.0-rc.1`. The numeric version is 1.6.0 in both. | Lead, architect |
| D2 | Only `ci.yml` gets the branch trigger `ci/**`. The three packagers get the rc tag pattern and no branch trigger, so the written rule stays. The tag pipeline is rehearsed with `v1.6.0-rc.0`. | Lead |
| D3 | F10 replaces "do not compress schema names" in the brief. File size rule: without metadata and new column types, and with the same codec, never larger than with 1.5.26, except for the 4 bytes of the header checksum. | Owner, lead |
| D4 | Every shipped artifact contains zstd (vendored, ADR-0013). Only embedded builds switch it off. | Lead |
| D5 | The format freezes at rc.1. Files of rc builds are declared unsupported. | Lead |
| D6 | `write_from_arrow(table, filename)`. The old order is recognised by type, still works in 1.6 and raises a `DeprecationWarning`. | Lead |
| D7 | `from_csv` and the texts `NA`, `null`, `None`: see O1. | Lead |
| D8 | win-arm64 as wheel and NuGet native ships in 1.5.27; the commit is also in 0.2. Unity on win-arm64 is deferred unless its `.meta` can use the version 2 layout. | Lead |
| D9 | FP8 ships with both types, `FLOAT8_E4M3` and `FLOAT8_E5M2`. | Owner |
| D10 | 1.5 programs never read 1.6 files and say so clearly. 1.6 programs read the files of release 1.2 and later, and refuse 1.0 and 1.1 with a clear text, because no such files exist. A downgrade to 1.5 exists only on explicit request. (K1–K6) | Owner |
| D11 | All bugs that can be fixed without breaking 1.5 are fixed in 1.5.27, not here. | Owner |

Open:

| # | Question | Who, by when |
|---|---|---|
| O1 | The first decision for D7 was "only the empty cell is missing, in every column". 1.5.27 now has its own rule in work: such texts are missing in numeric columns and stay text in string columns. Recommendation: 1.6 keeps the rule of 1.5.27. A second change right after it would only confuse users. | Lead, before 0.6 starts |

---

## 2. Rules for all packages

### Starting an agent

An agent that is started or resumed by a lead whose shell sits in a worktree can inherit that directory. So every brief

- uses **absolute paths** only and names the worktree (`<repo>/tmp/wt/<id>`) and the branch (`1.6/<id>`);
- starts with a check that must print the branch: `git -C <repo>/tmp/wt/<id> rev-parse --abbrev-ref HEAD`;
- names the files the agent owns, and the F§/A§ sections that apply.

`<repo>` below stands for `<repo>`.

### Branches

One worktree and branch per package. Agents commit on their branch and never push. The lead merges into `1.6.0-dev`,
one package at a time, and reruns the gate after each merge. Agents rebase before asking for the merge. Where a table says
"merged first", that commit is a merge of its own.

### Merging 1.5.27

1.5.27 is built in two parts, `release/1.5.27` (Python bindings) and `fix/1.5.27-core` (C++ core), and is merged into `1.6.0-dev`
**before package 1.0 starts**. 1.0, 1.4 and 0.6 build on it.

| 1.5.27 brings | Effect here |
|---|---|
| Version check before the schema is parsed; `BCS1` refused with the version text | 1.0 and 1.4 extend `requireReadable()` and `IncompatibleVersionError` instead of writing them. Keep the names of 1.5.27. |
| Reader and writer refuse to go on after a failed row | Invariants 6 and 7 hold from the start. No package here changes that code; the tests of Delta003 must cover both. |
| The writer drops every flag bit outside `DEFINED_FILE_FLAGS` (bits 0–4) | **1.0(b) must change this.** Otherwise a caller's `ZSTD_COMPRESS` disappears without an error, LZ4 is written, and every round-trip test passes. |
| Writers and readers of pybcsv never change a value silently; Arrow nulls refused | 0.6 shrinks to the read side and D6 |
| win-arm64 | The runner is proven before our rehearsal |

- `VERSION.txt` then says 1.5.27. That is correct until the first commit of 1.0. After it, any later merge from master must keep
  `1.6.0-rc.0` in all manifests; `static_assert(version::MINOR >= 6)` next to the magic stops a mistake at compile time.
- Expected conflicts: `tests/CMakeLists.txt` (0.3), `VERSIONING.md` and the version scripts (0.1), workflows and `Bcsv.targets` (0.2),
  `test_parquet_conversion.py` (0.2). The 1.6 side wins in the version scripts and workflows.
- The golden corpus keeps the files of released versions. Benchmark baseline stays 1.5.26. `tests/compat` additionally gets
  the programs of 1.5.27 (1.4).

### Defects that also affect 1.5

`release/1.5.28` is developed alongside 1.6.0 and takes bugfixes only. Every defect found while building, reviewing or
validating 1.6.0 is checked against 1.5; if it applies and can be fixed without changing the format or the public API, it is
fixed there too, with a test. Reviewers and authors name such defects in their reports. 1.5.28 is released after 1.6.0.

### Interrupted and damaged files (owner's rule)

- **Interrupted:** a file that simply ends (no footer, a cut last packet or row) is a normal case, recordings get
  interrupted. Every reader and tool, in every language, returns all complete data and succeeds; at most an information
  that the footer is missing and data may be missing. `convertFile()` handles it without extra options. Zero bytes behind
  the last complete packet or row are padding.
- **Damaged:** a broken packet, or a checksum that does not match its content, means corruption. It is severe and must be
  reported as an error, also for the last packet of a file without footer. Rows in front of it may be delivered first.
  A complete footer with a wrong checksum is damage too; a sequential reader reports it at the latest when it gets there.
- Every package that reads files tests both: cutting files at many positions, and changing bytes.

### Nothing about the hosts in committed files

The repository is public. No CPU model, host name, address or home path goes into a committed file or commit message; write
"the development host" or "the ARM64 host".

### Line budget

Net production lines (added minus removed, without tests, docs, comment-only changes and vendored
files), from A§10; the sum over all packages is about +2570. An agent that is about to exceed its budget by 50% stops and reports.

### Main host

Development host: 8 physical cores, 16 threads, 64 GB. On 2026-12-29 one ThreadSanitizer test program grew to 41.8 GB
and took the whole host down. Therefore:

**Every heavy command goes through `<repo>/tmp/run-limited.sh`**: configure and build, `ctest`, test programs, sanitizers, fuzzers, benchmarks, `pip install`,
`pytest`, `dotnet`, Unity.

| Call | Effect |
|---|---|
| `run-limited.sh build <cmd…>` | Waits for one of **two** slots, takes the shared benchmark lock, runs the command in its own scope with at most 12 GB (0.5 GB swap) |
| `run-limited.sh bench <cmd…>` | Waits until nothing else runs, then runs alone; same memory limit |

- It sets `-j4` for CMake and CTest (`CMAKE_BUILD_PARALLEL_LEVEL`, `CTEST_PARALLEL_LEVEL`). Do not pass a higher `-j`; a bare `ninja` ignores the setting.
- No bare `cmake --build`, `ctest` or `flock`. One command per call; a list of commands is a list of calls.
- **Never nest it.** A script that calls the wrapper inside the wrapper waits for a slot it occupies itself.
- Waiting for a slot can take longer than a foreground command may last, so start it in the background.
- **A run that hits the limit is a failure.** The signs are a "Killed" line, exit code 137 or 143, or a test that ends by signal 9. Report the test and
  the limit. Do not leave the test out, and do not raise `BCSV_MEM_MAX`; only the lead does that.
- `bench` needs all slots free at one moment, and builds that start meanwhile can overtake it. The lead starts no new build while a gate run waits.
- `-DBUILD_BENCHMARKS=OFF` unless the package needs benchmarks. `dotnet` always with `--disable-build-servers`: a leaked server
  has already blocked the benchmark lock.
- At most six agents are active at once: two run something, the others read or write.
- Sanitizer runs name their test filter. libFuzzer gets `-rss_limit_mb=4096`.
- The script is in `tmp/`, which git ignores. If it is missing, stop and tell the lead.
- Disk: a full debug tree is 1.9 GB, a release tree 0.36 GB, 59 GB free. Delete a worktree when its package is
  merged. Stop when less than 15 GB is free.

### Python in a worktree

`python3` on the PATH is `<repo>/.venv/bin/python3`. Its `pybcsv` is an editable install of the **main checkout**, so tests in a worktree
would test the wrong code and pass (*verified*). `pandas` and `polars` are missing there, so their tests skip. Every worktree that runs Python makes its own environment:

```bash
python3 -m venv <worktree>/.venv
<repo>/tmp/run-limited.sh build <worktree>/.venv/bin/pip install <worktree>/python pytest numpy pandas pyarrow polars pyyaml
<worktree>/.venv/bin/python -c "import pybcsv; print(pybcsv.__file__, pybcsv.__version__)"     # must lie in <worktree>/.venv
```

- Not editable (`-e`), and again after every change of the C++ or Python code. CMake gets `-DPython3_EXECUTABLE=<worktree>/.venv/bin/python`.
- The path check is part of the gate. A test skipped for a missing package fails the gate.
- Nobody installs anything into `<repo>/.venv`.

### ARM64 host the ARM64 host

aarch64, 8 cores, 14 GB of memory of which about 4 GB were free (*verified*). It runs the owner's services, so it gets test runs only:

- Everything runs inside one Docker container with fixed limits, started by the lead: `--cpus=4 --memory=4g --memory-swap=4g`, `-j2`,
  `BUILD_BENCHMARKS=OFF`, files under `~/bcsv-ci`. Nothing is installed on the host, and no other container or process is touched.
- One run at a time. The source comes as a `git bundle` **with the release tags** (a `git archive` has none, and then `tests/compat` is silently not built);
  configure with `-DBCSV_REQUIRE_OLD_READER=ON`. Results come back as text.
- **When:** 1.5.27 before its tag; the merged state after every wave; in addition 1.2 and 2.3 before their merge, because they contain
  floating-point rules.
- **What:** CTest with golden and compat tests, and pybcsv once per wave. From wave 2 on also: the same input written on ARM64 and x86-64 gives **equal bytes**
  (F§7.5 forbids NaN predictions for this reason; `char` is unsigned there). The program `tests/v16/support/write_reference_files.cpp` (2.1a, extended by 2.3)
  writes a fixed set with creation time 0 and prints the SHA-256 of each file. Both sides are configured with
  `-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON`, so that both use the bundled LZ4: another LZ4 version may give other bytes.
- Its timings are no gate. The rc.1 report may quote them as information.
- a second ARM64 host does not resolve and is not used. If the ARM64 host is busy or gone, the GitHub ARM64 runners of the rehearsal cover Linux ARM64 later.

### Gate G0, for every merge

In the worktree; `RL` is `<repo>/tmp/run-limited.sh build`:

```bash
RL cmake --preset ninja-debug -DBUILD_BENCHMARKS=OFF -DBCSV_REQUIRE_OLD_READER=ON -DPython3_EXECUTABLE=<worktree>/.venv/bin/python
RL cmake --build build/ninja-debug
RL ctest --test-dir build/ninja-debug --output-on-failure          # with golden_compat, version_gate, compat
RL cmake --preset clang-debug -DBUILD_BENCHMARKS=OFF
RL cmake --build build/clang-debug                                 # warnings are errors
python3 scripts/check_versions.py && python3 scripts/check_csharp_parity.py
# python/ touched:
RL <worktree>/.venv/bin/python -m pytest python/tests
# csharp/ touched, or the C API:
RL env LD_LIBRARY_PATH=<worktree>/build/ninja-debug dotnet test csharp/tests/Bcsv.Tests/Bcsv.Tests.csproj -f net10.0 --disable-build-servers
# unity/ touched, or the C API from wave 3 on:
RL scripts/run-unity-tests.sh <unity-editor> build/ninja-debug
```

- **The report lists every skipped test with its reason.** An unexplained skip fails the gate.
- Unity: total > 0, failed = 0, skipped = 0, and the numbers are in the report. The library directory must be given: the script looks in `build/` otherwise.
- **For every codec or feature that is requested, a test checks the flags in the written file**, not only that the values come back.
  A feature that is silently not used gives correct values too.
- Whoever changes the format changes `docs/FORMAT.md` in the same commit (invariant 15). Its hex examples are tests.
- A package that adds a public header adds it to `include/bcsv/bcsv.h`; `test_installed_package` uses it from there.

### Review depth

- **R1:** the lead reads the diff.
- **R2:** a fresh agent (sonnet, high) reviews the diff against the brief, F§/A§ and the line budget.
- **R3:** a fresh agent (opus, high) reviews with the task to break it: hostile input, state after an
  exception, threads, old and new files. It gets the code and the documents, not the author's summary.

### Serialisation points

| File | Order of owners |
|---|---|
| `definitions.h` | 1.5.27 → 1.0 → 1.2 (small float types only), then only through the lead |
| `file_header.*` | 1.5.27 → 1.0 (magic, flags) → 1.4 → 2.1a |
| `reader.*` | 1.5.27 → 1.0 (codec call only) → 1.4 → 2.1a → 2.1b |
| `bcsvRepair.cpp` | 1.5.27 → 1.4 → 2.1b |
| `writer.*` | 1.5.27 → 1.0 (flag mask) → 2.2b (one added block in `writer.h`, merged by itself) → 2.1a → 2.1b → 2.4 (`visitWriter()`) |
| `file_footer.h` | 2.1b only |
| `codec_file/*`, with `packet_scan.h` | 1.0 (calls without `fileMinor`) → 1.3b → 2.1b (footer section, `isFooterMagic()`). Not 1.4 (§9). |
| `row_codec_dispatch.h` | 1.0 → 2.2b → 2.3 |
| `row_codec_delta002.*` | 2.2a (moves the primitives out) → 1.2 |
| `layout.*`, `row.*` | 1.2. If 2.2 needs access to the `RowStatic` tuple, 1.2 adds the friend line. |
| `csv_reader.*`, `csv_cell.h`, `csv2bcsv.cpp`, `type_probe.h` | 0.4 → 1.2 → 3.5 |
| `cli_common.h`, `src/tools/CMakeLists.txt`, `CLI_TOOLS.md` | 1.2 → 2.4 (`withWriter()` moves out) → 3.5 → 3.6 |
| `src/shared/{comparison,validation}.h`, `test_datasets.hpp` | 1.2 only |
| `bcsv_c_api.h` / `.cpp` | 1.5.27 → 1.0 (enum values) → 3.1 |
| `python/pybcsv/bindings.cpp`, `*.pyi` | 1.5.27 → 0.6 → 3.2 → 3.4 |
| `python/pyproject.toml` | 0.2 → 3.4 (console script) |
| `csharp/src` and `unity/Runtime/Scripts` | Always the same agent for both trees: 0.5 → 3.3 |
| Root `CMakeLists.txt`, `python/CMakeLists.txt`, `LICENSE` and its two copies | 1.3a; then 3.6 adds one name to the tool list in `python/CMakeLists.txt` |
| `.github/workflows/**` | 0.2 → 1.3a (only if a native build needs it, and the text of the include zip) |
| `tests/compat/` | 0.3 → 0.2 → 1.4 |
| `tests/golden/` | 0.8 → 1.4b (expectations) → 5.1 |
| `tests/CMakeLists.txt` | 1.5.27 merge → 1.1 (one line: `add_subdirectory(fuzz)`). New tests go to `tests/v16/*.cpp`, which are found by a glob. |
| `tests/fuzz/` | 1.1 creates it; later packages add one target each |
| `benchmark/**` | 0.7, then only new sources; existing ones stay unchanged so that finished baseline binaries remain comparable. Exception: the B4 cases of 2.1a. |
| `CHANGELOG.md`, `unity/CHANGELOG.md`, `ToDo.md` | The merge of 1.5.27, then only 4.3. Each package adds `docs/design/1.6.0/changes/<id>.md`; 4.3 merges and deletes them. |
| `VERSION.txt` and the manifests | 1.0 and 5.1 only |

---

## 3. Waves

```
wave 0   merged:   0.1, 0.3
         open:     0.2 │ 0.4 │ 0.5 │ 0.7 │ 0.8 │ (1.5.27)
         can start before 1.5.27:  1.1 │ 2.2a → 2.2b │ 1.3a
         ── 1.5.27 merged ──
wave 1   1.0 → 1.4a → 1.4b │ 1.3b │ 1.2 │ 0.6
               rehearsal: tag v1.6.0-rc.0
wave 2   2.1a (after 1.1, 1.4a) → 2.1b (after 1.3b) → 2.4a (after 1.4b)
         2.3 (after 2.2b, 1.2) → 2.4b
wave 3   3.1 → 3.3 │ 3.2 → 3.4 │ 3.5 → 3.6
               rehearsal: move v1.6.0-rc.0 here
wave 4   4.1 │ 4.3 │ 4.4 │ 4.5, then 4.2 on the idle host
wave 5   5.1 → 5.2 → 5.3
```

**Longest chain:** 1.5.27 → 1.0 → 1.4a → 2.1a → 2.1b → 2.4 → 3.1 → 3.3 → wave 4. When slots are short, its packages go first.

**Order of the next starts:** (1) 1.1, (2) 2.2, (3) 1.3a; as soon as 1.5.27 is merged: (4) 1.0 before everything else, (5) 1.4,
(6) 1.3b, (7) 1.2, (8) 0.6, (9) 2.1a. Finish the open packages of wave 0 first; the limit is two build slots, not the number of agents.

**Before wave 1:** one trial of the Unity run in G0. If the editor has no licence in batch mode, only the owner can solve that, and Unity cannot be proven without it.

The first three need no change to an existing 1.5 interface: 1.1 and 1.3a are new files, 2.2a moves code within the Delta codec, and 2.2b is
developed and tested on the codec class alone. Its flag and dispatch entry come from 1.0.

After every wave the lead pushes the merged state to `ci/1.6.0-w<N>` and waits for green, and runs it on the ARM64 host. This covers C++ with MSVC and
Apple Clang, C++ on ARM64, and pybcsv on Linux. It does **not** cover wheels on Windows and macOS, the NuGet tests and the Unity natives:
these run only for the rc tag, which is why the rehearsal is done twice (§5).

### Wave 0

| ID | Goal | State | Model, effort | Budget | Review |
|---|---|---|---|---|---|
| **0.1** Pre-release versions | §4 | merged | – | – | – |
| **0.2** CI without publishing | §5 | on its branch | opus, high | – | R3 |
| **0.3** Test infrastructure | ASan preset, `tests/v16/`, reader of 1.5.26, corruption helper | merged | – | – | – |
| **0.4** One CSV parser (F8) | A§6.5: `csv_cell.h` used by `CsvReader` and `csv2bcsv`; `parseCellChecked` deleted | running | opus, medium | −110 | R2 |
| **0.5** C#/Unity errors and parity (F8) | A§7.5: throw on a corrupt row; no known divergence | running | sonnet, high | +80 | R2 |
| **0.6** pybcsv read side | A§7.4: cell reads check index and type and raise; D6; `null_policy` for `write_from_arrow` as in `parquet_to_bcsv` | after the 1.5.27 merge | sonnet, medium | +40 | R2 |
| **0.7** Benchmark gates | `benchmark/gates.py` for B1, B3, B4; new workloads | running | sonnet, medium | – | R1 |
| **0.8** Golden files 1.0–1.4 | Files written by the real releases, branch `1.6/golden-1x` | running | sonnet, high | – | R2 |

- **0.2** The checklist in §5; `check_action_pins.py`; then a green run of `ci/1.6.0-w0`. A test in
  `tests/integration/test_versions.py`, which CTest already runs, asserts the publishing guards 1–3 of §5, so that a later edit cannot remove them.
- **0.4** One table of cells × types runs through both the library and `csv2bcsv` with equal results: bool
  tokens, quoted numbers, overflow, decimal comma, empty cells. Gate B1 for CSV.
- **0.5** A damaged packet throws in all three reader classes; a clean end does not; earlier rows stay valid.
  `BcsvRecorder`, `BcsvPlayer` and the samples handle the exception. The Unity run of G0 passes.
- **0.6** Every getter × type. Both argument orders of `write_from_arrow`; nulls in int, bool, float and string columns
  under each `null_policy`. All tests of 1.5.27 still pass.
- **0.7** The gate passes for 1.5.26 against itself, and fails for a build with an artificial slowdown. The allowance of B4 (§6) is in.
- **0.8** Full set for 1.2.0, 1.3.0 and 1.4.x: all their column types, with and without `ZERO_ORDER_HOLD`, compressed and not, more than
  one packet, crashed writers. For 1.0 and 1.1 one file each, for the refusal. Expected values come from a formula, not from a reader.
  Until 1.4b is merged, the test expects a refusal for 1.2.0.

### Wave 1: foundations

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **1.0** Magic, version, registry | (a) **one commit, merged first:** `BCS1`, `VERSION.txt` → `1.6.0-rc.0`, `static_assert`, magic/version check of F§2.1, `validateFlags()` called on reading and writing (A§6.1). (b) Flags, types, codec ids, `isFooterMagic()`, `visitColumnType()`, `storageType()`, new codec recipe; `ZSTD_COMPRESS` may be set by the caller, `DELTA_SPARSE` belongs to `ROW_CODEC_FLAGS_MASK`; the header's type check becomes `requireKnownType(type, magic)` in `definitions.h`; `RowCodecDispatch::bind()`; `resolve…CodecId()` without `fileMinor`; C enum values | `definitions.h`, magic, flag and type check in `file_header.*`, `row_codec_dispatch.h`, the callers in `reader.hpp`, `writer.hpp`, `file_codec_dispatch.h`, `packet_scan.h`, enum blocks of `bcsv_c_api.h`, `SKILLS.md`; tests: version gate, codec dispatch, file codec, Delta002, layout guard, `bench_dataset_profiles_test.cpp` (a switch without `default`) | 1.5.27 merged | opus, high | −60 plus enums | R3 |
| **1.1** Section and metadata | A§3.1, A§4, F§4, F§5. No file I/O. Limits live in these headers | `section.h`, `metadata.h/.hpp`, `tests/v16/section_*`, `tests/v16/metadata_*`, `tests/fuzz/` with its CMake file | – | opus, high | +490 | R3 |
| **1.2** Small floats (F7) | A§6.4: (a) equal `ColumnType` switches use `visitColumnType()`, no change in behaviour, merged first; (b) `FLOAT16`, `FLOAT8_E4M3`, `FLOAT8_E5M2` | `small_float.h`, `layout.*`, `row.*`, `row_visitors.h`, the flat, ZoH and Delta002 codecs, `csv_*`, `sampler/**`, `type_probe.h`, `spec_parse.h`, `cli_common.h`, `definitions.h` (type traits, `requireKnownType()`), `src/shared/{comparison,validation}.h`, `test_datasets.hpp`, `nan_inf_test.cpp` | 1.0, 0.4, 2.2a | opus, high | +240 | R3 |
| **1.3** zstd (F5) | A§6.3: (a) vendored `zstd.c`, build option, `BlockCodec` as a unit; (b) the batch codec and `scanPacket()` use it, file renamed | (a) `block_codec.hpp`, `include/zstd-1.6.0/`, `scripts/vendor_zstd.sh`, root and Python CMake (extension **and** the tools of the wheel), `bcsvConfig.cmake.in`, `sync_headers.py`, `LICENSE` ×3, build notes in `README.md`, `VERSIONING.md` and the include-zip text of `release-publish.yml`; (b) `codec_file/**` | (b) 1.0 | opus, high | +210 | R3 |
| **1.4** Header reader and old headers | (a) A§3.2: one schema parser on a memory span, `headerSize()`; `getBinarySize()` and `printBinaryLayout()` removed; `tests/compat` gets the programs of A§10: 1.5.27, 1.5.26, 1.5.25 and 1.5.27 `bcsvRepair`, 1.5.0, and the readers also print every value. (b) K4, A§3.3, F§A: the short header of release 1.2 is read, 1.0 and 1.1 are refused by name | `file_header.*`, `reader.*`, `bcsvRepair.cpp`, `legacy_1x.h`, `tests/compat/`, `golden_compat_test.cpp` | 1.0; (b) 0.8 | opus, high | +10 (−60 and +70) | R3 |

A§10 names one header package. Here the magic is in 1.0, because it cannot be separated from the version, and the rest is 1.4, so that 1.2 and
1.3b need not wait for it. 1.4b is small and touches the same function as 1.4a, so it is not a package of its own; 2.1a needs only 1.4a.

- **1.0** Golden files read as before; new files start with `BCS1`; the 1.5.26 reader refuses them with "Invalid magic number".
  `BCS1` with minor 5 and `BCSV` with minor 6 are rejected. A file with a higher minor and random bytes after the header gives the
  version text (K3). Every flag combination that 1.5 writers produce is accepted and selects the same codec; every other one of F§2.2 is
  rejected in `BCS1` files and cleared in `BCSV` files. One test per bit: set by the caller of `open()`, then found or not found in the file. A type or codec that is
  registered but not built yet is refused with a clear text. Packets written now equal those of 1.5.26. Gate B1.
- **1.1** The examples of F§9 as test vectors; every rejection of F§4 and F§5 has a test; the bomb of the review (78,705 bytes) and the one with tiny
  entries are refused with bounded memory; nothing is allocated before the size checks; five attributes on 65,535 columns fit; `selectColumns()`
  keeps unknown keys; equal content gives equal bytes. A libFuzzer target runs 10 minutes clean under ASan and UBSan.
- **1.2** All 65,536 FP16 patterns and all 256 of each FP8 type round-trip in every codec; conversion checked exhaustively
  against a reference, with overflow (infinity, NaN for E4M3) and ties, also on ARM64; CSV round trip; rows in `nan_inf_test`.
  `FLOAT16` in a `BCSV` file is refused. `bcsvCompare` finds one changed bit in each new type: today `compareCellStrict()` ends in `default: return true`, so two
  different files would count as **equal**; an unknown type must count as different. Gate B1 after each merge.
- **1.3** The written header has `ZSTD_COMPRESS`, and each block starts with `28 B5 2F FD`. Round trip, damaged packets, crash recovery and footer rebuild as for LZ4 batch; a frame with a wrong or missing content size, two
  frames, a hostile window size, `raw_size` above the expansion limit; `clang-tsan`; a build with the option OFF refuses a zstd file with the text of
  A§6.3; the sdist builds without network; PyArrow and pybcsv in one process both decompress; `test_installed_package`; export surface unchanged.
  `BCSV_HAS_ZSTD` is opt-in like `BCSV_HAS_BATCH_CODEC`, so that headers without zstd still compile; `gates.py` proves that, because its harness links only LZ4. Gates B1, B6.
- **1.4a** Golden files, all of `repair_test`; damaged and cut headers for `Layout` and `LayoutStatic` give the same decision; declared name
  sizes are compared with the file size before allocation. **K1:** 1.5.27 programs, static layouts included, refuse 1.6 files with the version text.
  **K2:** the 1.5.26 reader and `bcsvRepair` of 1.5.25 and 1.5.27 refuse, and the file stays unchanged to the byte. The old readers print all values as text, floats as bit
  patterns; a file with one changed cell gives a different output (today they print only a row count).
- **1.4b** Every 1.2.0 file of 0.8 through `Reader`, `ReaderDirectAccess` and each reading tool, all values compared, also after `bcsvRepair` of a crashed one.
  1.0 and 1.1 files get the text that names these releases. A 1.5 file is never taken for an old one. Cut and damaged short headers; fuzzing of the recognition.

### Wave 2: format

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **2.1a** Header (F1, F10, storage for F2/F3) | F§3, A§3.2, A§4.3: schema section, header metadata, creation time | `file_header.*`, header parts of `reader.*` and `writer.*`, metadata cases of the open-time benchmark, `write_reference_files.cpp` | 1.1, 1.4a | opus, xhigh; the agent of 1.4 | 2.1a and b: +150 | R3 |
| **2.1b** Footer and repair (F1) | F§8, A§5: `BID2`, footer metadata, footer verified in `open()`, repair | `file_footer.h`, footer parts of `reader.*` and `writer.*`, `finalize()` and `isFooterMagic()` in `codec_file/*`, `bcsvRepair.cpp` | 2.1a, 1.3b | the same agent | (2.1a) | R3 + 4.4 |
| **2.2** Delta003: idle columns (F4) | (a) delta primitives move out of Delta002, output unchanged, merged first; (b) F§7 with string cells always as literals, which is valid final format; after 1.0 the dispatch entry, and in `writer.h` the `RowCodecFileFlags` trait and the alias `WriterDeltaSparse`, merged by themselves | `delta_primitives.h`, `row_codec_delta002.*` (2.2a only), `row_codec_delta003.*`, `row_codec_dispatch.h`, that block of `writer.h` | (a) –; (b) hook-up: 1.0 | opus, xhigh | +500 with 2.3 | R3 |
| **2.3** Delta003: dictionary (F6) | F§7.4: the encoder writes references, the decoder resolves them | `row_codec_delta003.*` | 2.2, 1.2 | the agent of 2.2 | in 2.2 | R3 |
| **2.4** `convertFile()` (F9, K5) | A§8.1, A§8.2, C++ API: (a) copy in both directions with a new header and footer; (b) recode, for new codecs and for the downgrade | `file_convert.h`, `visitWriter()` in `writer.*` (moved from `cli_common.h`), own tests | (a) 2.1b, 1.4b; (b) 1.2, 1.3b, 2.3 | opus, high | +300 | R3 |

Delta003 is about 600 lines, the largest single piece. If moving the primitives slows Delta002 down (gate B1), 2.2a is dropped and Delta003 gets its own
copy (A§6.2); that adds about 100 lines and is no reason to stop. The decoder of 2.2 must reject references until 2.3 is merged.
**2.3 must be merged before the freeze:** the dictionary cannot be added to Delta003 later.

- **2.1a** `Writer::open()` closes the stream when writing the header fails (today `isOpen()` stays true). Every rule of F§3 and A§4.3 has a test. The header bytes of F§9 are written and read exactly. **The schema section is really used:** 200 columns
  with similar names give `SCHEMA_SECTION` with LZ4 and a header smaller than the plain one, and `Layout`, `LayoutStatic`, `ReaderDirectAccess`, `bcsvRepair` and every reading
  tool read the file; two short names give the plain form. File cut after every byte of the header. A reused writer starts without metadata. K1 and K2 again, with schema
  section and metadata. Gates B1, B3, B4.
- **2.1b** Every rule of F§8 has a test. The file of F§9 in a DELTA002 variant, footer metadata included, is written and read byte for byte. A damaged or missing footer: `open()` succeeds, `hasFooter()` is false, `ReaderDirectAccess` fails with its text of today.
  Repair on closed, crashed and damaged files of 1.5 and 1.6 keeps the metadata. Stream files refuse footer metadata; `NO_FILE_INDEX` output is unchanged. Gates B1, B3, B4.
- **2.2a** Delta002 output byte-identical on all profiles. Gate B1.
- **2.2b, 2.3** The rows of F§9 (2.2b those without references). The written file has `DELTA_SPARSE` and no other row-codec bit. After 1.2: all patterns of the small floats. Values equal to Delta002 on all profiles and on random data, for `Layout` and `LayoutStatic`, with equal bytes from
  both and on ARM64. A flush after every row; backward direct access; a row rejected for its length (writer poisoned, then `flush()`); after a
  damaged row the rest of the packet is refused, the next packet reads correctly; crash and repair; a long stream file; dictionary exactly at each of the
  four limits and closed for good after the first refused literal; every rejection of F§7.6; random rows under ASan. Gate B2.
- **2.4** Every golden file of 1.2–1.5 to 1.6, twice with equal bytes. **K5:** to 1.5 and back with equal values; the old readers of
  1.5.26 and 1.5.0 print **the same values** as the source. The flags of every output are the requested ones. In 2.4b also: the complete file of F§9 byte for byte, and K1/K2 on
  files with each small float type. Metadata and small floats are refused without their option, before an output exists, and the error names them. Unknown flag
  bits of old files are not carried over. Cut and damaged input; a full disk; a failure leaves no file under the final name and no temporary
  file. Memory independent of file size. Gate B5.

### Wave 3: surfaces

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **3.1** C API | A§7.3 and the C column of A§7.1, with `bcsv_convert_file` and `bcsv_writer_create_ex` | `bcsv_c_api.h/.cpp`, `tests/*.c` | 1.2, 2.3, 2.4 | opus, high | 3.1–3.3 together +510 | R3 |
| **3.2** pybcsv | A§7.4 without Parquet, `convert_file()` | `bindings.cpp`, `*.pyi`, `pandas_utils.py`, `polars_utils.py`, tests | 0.6, 1.2, 2.3, 2.4 | sonnet, high | (3.1) | R2 |
| **3.3** C# and Unity | A§7.5, `BcsvFile.Convert`; `ReadCompanion` and `MiniJson` deleted | `csharp/**`, `unity/**`, `check_csharp_parity.py` | 0.5, 3.1 | sonnet, high | (3.1) | R2 |
| **3.4** Parquet and companion (F3) | Metadata both ways, checked null restore, `dictionary=True`, `companion.py`, `bcsv-import-companion`, `read_metadata_json` removed | `parquet_utils.py`, `companion.py`, `__init__.py(i)`, `[project.scripts]`, `test_parquet_*` | 3.2 | opus, high | −80 | R2 |
| **3.5** Tools | A§8.4; `writeViaTemp()` moves to `cli_common.h`, merged first; `delta_sparse` and `packet_zstd_batch` in every tool with codec options, in `resolveCodecFlags()`, and in the output of `bcsvHeader` and `bcsvValidate` | `src/tools/**` except `bcsvRepair.cpp` and `bcsvConvert.cpp`, `CLI_TOOLS.md`, `tests/integration/**` | 1.2, 1.3b, 2.1b, 2.3 | sonnet, high | +90 | R2 |
| **3.6** `bcsvConvert` (F9, K5) | A§8.3: `--to 1.6` and `--to 1.5`. A thin shell around `convertFile()`; no conversion logic of its own | `bcsvConvert.cpp`, its CMake lines and tests, its part of `CLI_TOOLS.md`; the tool lists of the wheel (`PYBCSV_TOOLS` in `python/CMakeLists.txt`, `TOOLS` in `pybcsv/tools.py`) and `test_tools.py` | 2.4, `writeViaTemp()` | sonnet, medium | +200 | R2 |

3.1 and 3.2 run side by side: pybcsv uses the C++ core, not the C API. The +510 are A§10's binding columns for F1, F4, F5, F7
and F9, of which C# gives back 280. The names in A§7.1 are binding for all three. Codecs do not use hints in rc.1 (A§11).

- **All of 3.1–3.3** write and read `delta_sparse`, zstd, metadata in header and footer, each small float type; convert to 1.6 and to 1.5; report what changed; and check the
  **flags of the file**, not only the values. A failed row raises or throws.
- **3.1** Getter × type matrix extended; lifetime and error tests; `bcsv_convert_options_t` with a smaller size field is accepted; export surface
  `bcsv_*` only; values with NUL bytes keep their length.
- **3.2, 3.4** Copying keeps unknown `bcsv.*` keys. The new types follow the write rules of 1.5.27: a value that does not fit raises. Ten Parquet
  footer pairs come back identical. A restore of nulls is refused when the NaN count differs, and names the column. A companion with a wrong digest is not imported.
- **3.3** The list above in **both** trees: `dotnet test` for NuGet, the Unity run of G0 for Unity. In addition `ParseErrorCount`, `CopyMetadata`,
  metadata of `BcsvRecorder`, and `BcsvPlayer` on a file with the new codecs. Unity counts recorded.
- **3.5** Each tool on a 1.2, a 1.5, a 1.6 and a crashed file. Metadata survives, or its loss is requested by a flag. `bcsvSampler` renumbers the columns.
  One test per tool and new codec name.
- **3.6** Every option of A§8.3. Killing the process at any time leaves the source intact, also with `--in-place`. The report of a downgrade names
  everything that changed. `pybcsv.tools.run('bcsvConvert', …)` works from an installed wheel. Gate B5 on a file of several GB.

### Wave 4: whole-system verification

| ID | Goal | Needs | Model, effort | Review |
|---|---|---|---|---|
| **4.1** Fuzzing and sanitizers | ASan, UBSan and TSan over the full suite, in parts that fit into the memory limit; the report lists every test that did not run and why; fuzz header (short ones too), footer, metadata, Delta003 and zstd packets; fixes go through the lead | wave 3 | opus, high | R2 on fixes |
| **4.2** Benchmark campaign | Report for rc.1 with all gates of §6. Also the other criteria of §7 of the brief: string-heavy data with dictionary against Parquet, metadata against a naive map, seek latency, peak memory of reader, writer and converter | 4.1 merged | sonnet, medium | R1 |
| **4.3** Documentation | Root `ARCHITECTURE.md` points to `FORMAT.md`, `API_OVERVIEW.md`, `INTEROPERABILITY.md`, `SKILLS.md`, `VERSIONING.md` (Rule B, magic), migration guide, compatibility matrix, changelogs, `ToDo.md`, status of the ADRs | wave 3 | sonnet, medium | R1 |
| **4.4** Two independent reviews | Read-only. First: write a small decoder from `FORMAT.md` alone and read real files with it, then attack the parser. Second: code growth against A§10, duplication and structure against `LEAN_CHECKLIST.md` | wave 3 | 2 × opus, xhigh | – |
| **4.5** Cross-language matrix | Each writer (C++, C, Python, C#, Unity) × each reader × type × codec × metadata; equal bytes (invariant 12); every binding reads the golden files of 1.2–1.5 (K4) and downgrades (K5). **Delivered as committed fixtures and tests** in the C, Python, C# and Unity suites, so that CI repeats them | wave 3 | sonnet, high | R2 |

Byte references in committed tests are uncompressed or zstd files. LZ4 output depends on the LZ4 version, and builds may use the one of the system (Linux with
`liblz4` ≥ 1.9.4), so LZ4 files are compared by value.

The migration guide and the release notes must say:

- No 1.5 program reads 1.6 files. **Update to 1.5.27 first:** it says so with the version. Older ones say "Invalid magic number", and their
  `bcsvRepair` refuses and leaves the file alone.
- The way back is `bcsvConvert --to 1.5` or the function of the binding; it refuses metadata and small floats unless told otherwise.
- 1.6 reads the files of release 1.2 and later. A file of 1.0 or 1.1 has to be read with a release of that time.
- C# and Unity readers throw where a loop used to end.

`tests/golden/data/1.6.0-rc.1/` is generated after 4.4 and committed with 5.1, not before.

### Wave 5: release candidate (lead)

- **5.1** Format freeze; `FORMAT.md` loses its draft mark. Master is merged up to the last 1.5.x. Golden files of rc.1. All stamps say `1.6.0-rc.1`.
  The Unity run of G0 passes on this commit; without it there is no rc.1.
- **5.2** Push `ci/1.6.0-rc.1` and wait until `ci.yml` is green on exactly this commit; the same commit passes on the ARM64 host.
- **5.3** Push the tag as in §5 and check the list "after the tag".

---

## 4. Version strings

Done by 0.1, checked by `tests/integration/test_versions.py`; the rules are in `VERSIONING.md`, "Release candidates".
`VERSION.txt`, tag, `bcsv_version()`, NuGet and Unity say `1.6.0-rc.1`, Python says `1.6.0rc1`, the file header and
`MAJOR/MINOR/PATCH` say 1.6.0. `release-publish.yml` accepts only `X.Y.Z`; **keep it so**, it is the second lock against
publishing an rc.

From the magic commit until the first rehearsal tag, untagged Python builds are named after the last 1.5 tag
(`1.5.28.devN`) while the extension reports `1.6.0-rc.0`; after it, `1.6.0rc1.devN`. That is the known behaviour of
development trees, not a defect.

---

## 5. CI and packaging without publishing

### What starts what

| Push | `ci.yml` | wheels, NuGet, Unity | `release-publish.yml` | `benchmark.yml` |
|---|---|---|---|---|
| branch `ci/**` (with 0.2) | **yes** | no | no | no |
| any other branch | no | no | no | no |
| tag `v1.6.0-rc.N` (with 0.2) | no | **yes, without TestPyPI** | no | no |
| tag `vX.Y.Z`, such as `v1.5.27` | no | yes, and TestPyPI | **publishes everything** | yes |

A push runs the workflow files of the pushed commit, so nothing has to be merged to master first.

### Package 0.2

What must be true, whoever changes the workflows later:

1. The packagers match `v*-rc.[0-9]+` after the exclusion `!v*-*`; the last matching pattern decides.
2. `publish-testpypi` and `smoke-test` in `build-and-publish.yml` need a tag **without** `-`. Otherwise the rc lands on TestPyPI.
3. `release-publish.yml` keeps its triggers. `upm-branch.yml` starts only after the hub or by hand, and refuses an rc version and `ci/` branches.
4. The Linux jobs of `ci.yml` fetch the tags and require the old programs.
5. No wrapper that calls the packagers with `workflow_call`: the called file contains a job that asks for
   `id-token: write`, and GitHub refuses the run unless the caller grants it (*unverified*, from experience).
6. No tags such as `ci-1.6.0-3`: setuptools-scm finds every tag that contains a digit and fails (*verified*).
7. PyArrow has no win_arm64 wheel (*verified* on PyPI for Python 3.11, 3.12, 3.14), so its tests skip there.

Checklist before the first push, by the reviewer of 0.2:

- [ ] Every job with `environment:`, `id-token: write`, `packages: write` or `contents: write` is listed
      with the event that starts it. None starts for `ci/**` or `v*-rc.*`.
- [ ] The tag filters of `release-publish.yml` and the triggers of `upm-branch.yml` are byte-identical to 1.5.26.
- [ ] **Before every tag push again**, by the lead: read `git diff v1.5.26 -- .github/workflows`. 1.3a edits the text of `release-publish.yml` later.

### Rehearsal with `v1.6.0-rc.0`

Nothing but the tag runs the packagers, so the tag pipeline is tried before it matters:

| When | What it answers |
|---|---|
| End of wave 1 | Does the pattern start exactly three runs? Does TestPyPI stay out? Do versions agree in all artifacts? Do all native builds compile zstd? |
| End of wave 3 | Do the new APIs pass in the wheels and NuGet packages on every platform? Does the Unity package build? |

**A green Unity run on GitHub does not test Unity.** Without a licence secret the job skips its tests and is green all the same; for v1.5.26 it did. Not even the C# code of the
package is compiled there. The local run of G0 is the only proof.

If wave 1 is held up, do the first rehearsal as soon as 0.2, 0.6, 1.0 and 1.3 are merged. For the second one the lead
moves the tag (`git tag -f -a v1.6.0-rc.0 <sha>`, `git push -f origin refs/tags/v1.6.0-rc.0`). `VERSION.txt` stays
`1.6.0-rc.0` until 5.1.

### Commands

```bash
git push origin 1.6.0-dev:refs/heads/ci/1.6.0-w0     # repeat as -w1 ... -w4, -rc.1
git push origin 1.6.0-dev                            # the development line
git tag -a v1.6.0-rc.1 -m "BCSV 1.6.0-rc.1" <sha of the green ci run>
git push origin refs/tags/v1.6.0-rc.1
```

- **Never `git push --tags`, also not for 1.5.27.** It sends every local tag.
- The first push also shows whether the stored token may change workflow files (scope `workflow`).
- Results without `gh`: run, job and step status are readable through the public REST API without a login (60 requests per hour, so poll rarely); logs and
  artifacts are not. Do not take the token out of the git credential store for API calls; ask the
  owner if logs are needed.

After the tag, rehearsal or real: three packager runs green for the tag commit, and for rc.1 also `ci.yml` green for the same
commit; no run of "Release Ship" or "Update UPM Branch" for it; in each packager the steps that check the version
(`check_versions.py --tag/--native/--python`) ran and were not skipped; the newest
version on PyPI, TestPyPI and NuGet is still a 1.5.x, and no 1.6.0 pre-release is listed.

If only the tag run of rc.1 fails: fix, get `ci/**` green again, then move the tag, as the repository does for failed
releases. Nothing was published.

Suggestion for the owner (web page only): required reviewers on the environments `pypi`, `testpypi` and
`nuget`, as a third lock.

---

## 6. Benchmark gates

Baseline: `tmp/wt/baseline` (1.5.26, commit `43301a2`, release build, read-only). `benchmark/gates.py` (0.7) measures B1, B3 and B4
with `compare_versions.py`, called as `run-limited.sh bench python3 benchmark/gates.py`; it compiles the harness against the `include/` of both trees; its cache is `tmp/bench-cache`.
B2, B5 and B6 are measured and reported by their packages. The lead bundles gate runs, because each one stops all builds.

| Gate | When | Pass |
|---|---|---|
| **B1** Existing modes | 0.4, 1.5.27 merge, 1.0, 1.2, 1.3b, 2.1a, 2.1b, 2.2a, final | Median per mode at most 1% slower than the baseline, read and write, beyond the *control*. A single profile above +5% is measured again with three code alignments; the average counts. |
| **B2** Delta003 | 2.2b, 2.3, final | **Size** against Delta002: on the recordings and profiles of the table in A§6.2 within 1 percentage point of the prototype; uncompressed no profile larger; with LZ4 HC nowhere more than 0.5% larger. After 2.2b this applies to data without strings, after 2.3 to all. **Speed**, never measured so far: decoding of wide idle data not slower than Delta002. Everything else is reported to the lead, who decides; the codec is not the default. |
| **B3** File size | 1.0, 2.1a, 2.1b, final | Without metadata and new column types no file of any profile and mode is more than 4 bytes larger than with 1.5.26. The 4 bytes are the header checksum, which finds a damaged column type or flag. |
| **B4** Open time | 1.4a, 2.1a, 2.1b, final | `open()` now verifies the whole footer, which costs about 1–4 µs of about 7 µs (A§5). So: at most **4 µs + 1%** slower than the baseline for every column count. On top of that at most 10 µs for 1 KiB of metadata and 25 µs for 16 KiB in few pairs (limits for Zen 3; record the host). Many small pairs take about 0.13 µs each: accepted, reported and not judged. |
| **B5** Conversion | 2.4, 3.6, final | Copying at least 1 GB/s or limited by the disk; memory at most 64 MiB plus the index. |
| **B6** zstd | 1.3, final | Size and speed for the levels 1, 3, 6 and 9 against LZ4 and Parquet+ZSTD. The documented recommendation is chosen from this table. |

**Input for B2.** No prototype encoder is left in the repository, `tmp/` or the scratch directory; the table in A§6.2 is left, and it names the six recordings by their column count. Before 2.2b is
measured, the lead gets the file names from the architect into a private list, `tmp/recordings.tsv` (column count, path, Delta002 size). If they cannot be
recovered, 2.2 chooses one recording per column count, and the gate becomes: never larger than Delta002 by more than the limits above, and the savings are reported.

The brief expects F4 to save about 30% of an uncompressed 950-column file. The prototype reached 25% on 680 columns. The gate uses the
prototype's figures; the report names both.

In the 1.5.26 report the control moved by up to 0.4% in the median but 7.7% in a single profile, and code
placement alone moved single profiles by up to 13%. A gate of 1% is therefore only valid for medians. If the
control itself exceeds 1% on this laptop CPU, the run is repeated, not interpreted. That report comes from another CPU; its
absolute numbers cannot be used here.

Real recordings (`<private recordings>`) are read-only inputs for B2 and B6. They and their names stay
out of the repository and off the ARM64 host; only the numbers go into the report. Parquet comparisons use PyArrow, because the
Arrow C++ packages are not installed here.

---

## 7. Risks, in the order to deal with them

| # | Risk | Answer |
|---|---|---|
| 1 | Everything on the longest chain waits for 1.5.27 | 1.1, 2.2 and 1.3a do not; start them now. Merge the release as soon as it is tagged |
| 2 | Files with 1.6 content that 1.5 programs accept, or a magic that does not fit the version | One commit for both, `static_assert`, both wrong combinations tested (1.0) |
| 3 | The rc uploads to TestPyPI, or a stray `v1.6.0` tag publishes everything | §5; hub unchanged; push tags by name; environment reviewers |
| 4 | Packagers fail at the tag, because nothing else runs them | Two rehearsals with rc.0 |
| 5 | Delta003 is too slow. Its speed is unknown and its format freezes at rc.1 | 2.2 starts now and reports first speed numbers before it is finished; a change of the format is still cheap then |
| 6 | F6 misses the freeze and can then never join Delta003 | 2.3 follows 2.2 with the same agent; if it slips, rc.1 waits or the owner drops Delta003 as a whole |
| 7 | A downgrade loses something silently | Refusal by default, report of every change, 1.5.26 and 1.5.0 read the result (2.4) |
| 8 | An old or a damaged file is taken for one of 1.2, because its version bytes are unreliable | Recognition by structure, files from the real releases with values from a formula (0.8), fuzzing (1.4b) |
| 9 | MSVC, Apple Clang and ARM64 failures appear late; 1.5.26 needed several fixes | `ci/**` and the ARM64 host after every wave |
| 10 | F7 adds three types in about 40 places and five APIs and collides with everything | 1.0 adds all values; the switch clean-up (1.2a) is merged alone |
| 11 | Hot loops get slower through the dispatch, the moved primitives or the block codec | B1 at each of these merges |
| 12 | Hostile sizes in the new sections, expansion in metadata, dictionary and zstd | One section decoder, fuzzed before 2.1a uses it; limits are part of the format |
| 13 | zstd clashes with another copy in the process, or is missing in one channel | Hidden symbols, PyArrow test (1.3), rehearsal, 4.5 |
| 14 | `file_header.*` and `reader.*` pass through many hands | Fixed order in §2; 1.4, 2.1a and 2.1b by the same agent |
| 15 | Code grows beyond the plan | Budgets with a stop at +50%; 4.4 checks the total against about +2570 |
| 16 | Agents work in the wrong directory or test the wrong `pybcsv` | Brief rules, own environment and path check in §2 |
| 17 | A test run disturbs the owner's services on the ARM64 host | One container with fixed limits, one run at a time |
| 18 | The host runs out of memory again | `run-limited.sh` for everything; a run at the limit is a failure, not a skip |
| 19 | A feature is silently not used and all tests are green | Flags of the written file are checked (G0, 1.0, 1.3, 2.1a, 2.2b, 2.4, 3.1–3.3) |
| 20 | Unity has no licence in batch mode | One trial before wave 1, then the owner |
| 21 | Two build slots become the bottleneck | Longest chain first; no benchmarks in normal builds; gate runs bundled |
| 22 | Benchmarks disturbed by heat; disk full | Control column; limits in §2 |

**If something has to go,** only Unity on win-arm64 is optional. F1–F10 stay in, FP8 included; anything else is a question for the owner.

---

## 8. Where the compatibility contract is built and proven

| | Built in | Proven in |
|---|---|---|
| K1: 1.5.27 names the version of a 1.6 file | release 1.5.27 | 1.4a, 2.1a with every header form, 2.4b with small floats |
| K2: 1.5.26 and older refuse, repair leaves the file alone | 1.0 (magic) | 1.0, 1.4a, 2.1a, 2.4b |
| K3: later 1.x files keep magic, time and version offsets | 1.0 | 1.0 |
| K4: 1.6 reads files of 1.2 and later, refuses 1.0 and 1.1 | 1.4b | 0.8 + 1.4b, tools in 3.5, all bindings in 4.5 |
| K5: downgrade on explicit request | 2.4, 3.1–3.3, 3.6 | 2.4 with the values printed by old readers, all bindings in 4.5 |
| K6: writers never write 1.5 | 1.0 (`static_assert`) | 4.4 (no writer API takes a version) |

---

## 9. Differences from the plan review

All must-fix and should-fix findings of [`REVIEW_PLAN.md`](REVIEW_PLAN.md) are worked in. Three are solved differently:

| Finding | Here | Evidence |
|---|---|---|
| M10: `packet_scan.h` first 1.3b, then 1.4 | 1.4 does not touch the file at all, so both stay parallel. With the proposed order the longest chain would wait for 1.3b. | The file mentions the header size only in a comment (line 90); the offset is a parameter. Its one call that changes (line 99, `resolveFileCodecId`) is in 1.0. 1.3b corrects the comment. |
| M5: 1.0(b) accepts the types 12–14 in the header | 1.0(b) moves the check into `requireKnownType()` in `definitions.h`, which `Layout` uses too; 1.2 lets the new types in. | Between 1.0 and 1.2 neither `Layout` nor a codec can hold these types; the header must refuse them until then. The parallel owner of `file_header.*` is still not disturbed. |
| S6: byte equality against committed references | Only for uncompressed and zstd files. | `CMakeLists.txt` prefers a system `liblz4` ≥ 1.9.4 to the bundled 1.10.0; invariant 12 promises equal bytes only for one LZ4 version. |
