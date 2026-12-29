# BCSV 1.6.0-rc.1: delivery plan

**Status:** draft 2, matched to [`ARCHITECTURE.md`](ARCHITECTURE.md) and ADRs 0008–0015 as committed in `9de783a`.
An independent architecture review is running; §8 says which packages a change would hit.
**Input:** `DevelopmentTask_1.6.0.md` (F1–F9), owner addition F10 (compressed header definition),
candidates found on 2026-12-29 (issue #10, `write_from_arrow`, `from_csv`).
**Deliverable:** tag `v1.6.0-rc.1` pushed, all GitHub runs for it green, nothing of 1.6 published on
PyPI, TestPyPI, NuGet, GitHub Packages, GitHub Releases or the `upm` branch.
**Running beside it:** patch release 1.5.27 from master (pybcsv writers store wrong integers). It is not
part of this plan, only its merge is (§2).

This plan says who builds what, in which order, and how it is checked. The format and the APIs are defined in
`ARCHITECTURE.md` ("A§n" below). If the two disagree, stop and ask the lead.

Statements marked *verified* were tried on 2026-12-29. Statements marked *unverified* come from
documentation or experience.

---

## 1. Decisions

| # | Decision | By |
|---|---|---|
| D1 | `VERSION.txt` is bumped before any format change lands (package 1.0). It becomes `1.6.0-rc.0`, because the rehearsal tag of D2 must match it; 5.1 sets `1.6.0-rc.1`. The numeric version is 1.6.0 in both. | Lead |
| D2 | Only `ci.yml` gets the branch trigger `ci/**`. The three packagers get the rc tag pattern and no branch trigger, so the written rule stays. The tag pipeline is rehearsed with `v1.6.0-rc.0`. | Lead |
| D3 | F10 replaces "do not compress schema names" in the brief. File size rule: without metadata and new column types never larger than with 1.5.26. | Owner, lead |
| D4 | Every shipped artifact contains zstd (vendored, ADR-0013). Only embedded builds switch it off. | Lead |
| D5 | The format freezes at rc.1. Files of rc builds are declared unsupported. | Lead |
| D6 | `write_from_arrow(table, filename)`. The old order is recognised by type, still works in 1.6 and raises a `DeprecationWarning`. | Lead |
| D7 | `from_csv`: only the empty cell is missing. `NA`, `null`, `None` stay strings. `csv_kwargs` still override. | Lead |
| D8 | win-arm64 as wheel and NuGet native. Unity only if its `.meta` can use the version 2 layout; otherwise deferred. | Lead |
| D9 | FP8 ships with both types, `FLOAT8_E4M3` and `FLOAT8_E5M2`. This settles A§12.2. | Owner |
| D10 | The pybcsv write side is fixed in 1.5.27, not in 1.6. | Owner |

Open:

| # | Question | Who, by when |
|---|---|---|
| O1 | Nulls in `write_from_arrow`: a null in an int32 column is silently stored as −2147483648 (*verified*, 1.5.26). It is the same kind of defect as D10. Recommendation: refuse such nulls in 1.5.27; 0.6 then adds a `null_policy` argument with the values and the default (`reject`) of `parquet_to_bcsv`. | Lead, before 1.5.27 is tagged |
| O2 | 1.5 programs with `Reader<LayoutStatic<…>>` refuse a sectioned 1.6 file with "Column count mismatch" instead of the version text (A§12.1). The architect suggests moving the gate forward if another 1.5.x patch appears anyway. 1.5.27 is that patch, but the owner approved it for the integer fix only. | Owner, before 1.5.27 is tagged; otherwise accept and document |

---

## 2. Rules for all packages

**Branches.** One worktree and branch per package: `tmp/wt/<id>`, `1.6/<id>`. Agents commit on their
branch and never push. The lead merges into `1.6.0-dev`, one package at a time, and reruns the gate
after each merge. Agents rebase before asking for the merge. Where a table says "merged first", that commit is a
merge of its own.

**Merging 1.5.27.** Once `v1.5.27` is tagged and published, the lead merges master into `1.6.0-dev`.

- Best before 1.0 bumps the version. If 1.0 is merged already, keep `1.6.0-rc.0` in `VERSION.txt`, README, `package.json`
  and `Bcsv.csproj`. A stamp of 1.5.27 on this branch would make 1.6 code write files marked 1.5 (risk 1).
  `check_versions.py` only finds a mix, not a consistent wrong version, so look at `VERSION.txt` after the merge.
- The scripts changed by 0.1 win over their 1.5 versions. `CHANGELOG.md` takes the 1.5.27 entry as it is.
- `bindings.cpp` and `pandas_utils.py` change in both lines: **0.6 starts after this merge.** 0.5, 0.4, 1.0 and 1.1 do not wait.
- The golden corpus stays as it is: files and `reference_1.5.26.tsv` from the released versions. 1.5.27 adds a set only if it
  changes the C++ core. The same holds for the benchmark baseline (1.5.26) and the old programs of 1.4 (1.5.25, 1.5.26).
- Untagged Python builds then call themselves `1.5.28.devN` until the first rehearsal tag.

**Line budget.** Net production lines (added minus removed, without tests, docs, comment-only changes and vendored
files), from A§10. An agent that is about to exceed its budget by 50% stops and reports.

**Host.** Development host: 8 physical cores, 16 threads. At most four agents
build at once.

- `-j4`, and `-DBUILD_BENCHMARKS=OFF` unless the package needs benchmarks. The two largest benchmark
  sources take about 110 CPU seconds each of the 677 for a full debug build.
- Builds take a shared lock, benchmarks an exclusive one:
  `flock -s <repo>/tmp/bench.lock cmake --build ...` and `flock -x <repo>/tmp/bench.lock python3 benchmark/...`
  (`<repo>` is the main checkout, so all worktrees use the same file).
- Disk: a full debug tree is 1.9 GB, a release tree 0.36 GB, about 60 GB free. At most six worktrees with
  build trees; delete a worktree when its package is merged. Stop when less than 15 GB is free.
- the ARM64 hosts are not usable from this host today: a second ARM64 host does not resolve, the ARM64 host fails host key
  verification. If the owner fixes this, they take the ARM test runs. Nothing in this plan depends on them.

**Gate G0, for every merge**

```bash
flock -s <repo>/tmp/bench.lock cmake --build --preset ninja-debug-build -j4
ctest --test-dir build/ninja-debug --output-on-failure -j4   # includes golden_compat, version_gate
clang build of the same tree, warnings are errors
python3 scripts/check_versions.py && python3 scripts/check_csharp_parity.py
```

Packages that touch `python/`, `csharp/` or `unity/` also run those suites. `python/tests` is not part of
CTest. Unity EditMode tests run locally with `scripts/run-unity-tests.sh` (editor 6000.3.30f1 is installed;
whether its licence works in batch mode is *unverified*, package 0.5 finds out).

From package 1.4 on, G0 includes the old-program tests of A§9 invariant 2. They skip themselves when the release
tags are missing; a skip counts as a failure in G0 and in the Linux jobs of `ci.yml`.

**Review depth**

- **R1:** the lead reads the diff.
- **R2:** a fresh agent (sonnet, high) reviews the diff against the brief, the ADR and the line budget.
- **R3:** a fresh agent (opus, high) reviews with the task to break it: hostile input, state after an
  exception, threads, old and new files. It gets the code and the ADR, not the author's summary.

### Serialisation points

| File | Order of owners |
|---|---|
| `definitions.h` | 1.0 only: flags, types, codec ids, `isFooterMagic()`, `visitColumnType()`, `storageType()`, recipes. Later changes through the lead. |
| `file_header.*`, `reader.*`, `bcsvRepair.cpp`, `packet_scan.h` | 1.4 → 2.1 (same agent) |
| `writer.*`, `file_footer.h` | 2.1 only |
| `codec_file/*` | 1.3 → 2.1 (footer section, `isFooterMagic()`) |
| `row_codec_dispatch.h` | 1.0 → 2.2 → 2.3 |
| `row_codec_delta002.*` | 2.2a (moves the primitives out) → 1.2 |
| `layout.*`, `row.*` | 1.2. If 2.2 needs access to the `RowStatic` tuple, 1.2 adds the friend line. |
| `csv_reader.*`, `csv_cell.h`, `csv2bcsv.cpp` | 0.4 → 1.2 → 3.5 |
| `cli_common.h`, `src/tools/CMakeLists.txt`, `CLI_TOOLS.md` | 1.2 → 3.5 (3.5a merged first) → 3.6 |
| `bcsv_c_api.h` / `.cpp` | 1.0 (enum values) → 3.1 |
| `python/pybcsv/bindings.cpp`, `*.pyi` | 1.5.27 → 0.6 → 3.2 → 3.4 |
| `python/pyproject.toml` | 0.1 → 0.2 → 3.4 (console script) |
| `csharp/src` and `unity/Runtime/Scripts` | Always the same agent for both trees: 0.5 → 3.3 |
| Root `CMakeLists.txt`, `python/CMakeLists.txt`, `LICENSE` and its two copies | 0.1 → 1.3 |
| `.github/workflows/**` | 0.2 → 1.3 (only if a native build needs it, and the text of the include zip) |
| `src/shared/test_datasets.hpp` | 1.2 only |
| `tests/CMakeLists.txt` | 0.3 adds a glob over `tests/v16/*.cpp`. New tests go there; nobody else edits the file. |
| `benchmark/**` | 0.7. New workloads are new sources; existing ones stay unchanged so that finished baseline binaries remain comparable. |
| `CHANGELOG.md`, `unity/CHANGELOG.md`, `ToDo.md` | The merge of 1.5.27, then only 4.3. Each package adds `docs/design/1.6.0/changes/<id>.md`; 4.3 merges and deletes them. |
| `VERSION.txt` and the manifests | 1.0 and 5.1 only |

---

## 3. Waves

```
wave 0   0.1 → 0.2 │ 0.3 │ 0.7        running: 0.1, 0.3, 0.7
         0.4 │ 0.5 │ 1.1              can start now
         1.5.27 merged → 0.6
wave 1   1.0 → 1.3 │ 1.4 │ 2.2a → 1.2 │ 2.2b
              rehearsal: tag v1.6.0-rc.0
wave 2   2.1 (after 1.1, 1.3, 1.4) → 2.4 │ 2.3 (after 2.2)
wave 3   3.1 → 3.3 │ 3.2 → 3.4 │ 3.5a → 3.5b │ 3.6
              rehearsal: move v1.6.0-rc.0 here
wave 4   4.1 │ 4.3 │ 4.4 │ 4.5, then 4.2 on the idle host
wave 5   5.1 → 5.2 → 5.3
```

The longest chain is 0.1 → 1.0 → 1.4 → 2.1 → 2.4 → 3.1 → 3.3 → wave 4. When slots are short, its packages go first.
1.1 needs only new files, so it can start before 1.0; its limits live in its own headers.

After every wave the lead pushes the merged state to `ci/1.6.0-w<N>` and waits for green. This covers C++ with MSVC and
Apple Clang and pybcsv on Linux. It does **not** cover wheels on Windows and macOS, the NuGet tests and the Unity natives:
these run only for the rc tag, which is why the rehearsal is done twice (§5).

### Wave 0

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **0.1** Pre-release versions (running) | §4 | `scripts/*version*`, `cmake/GetGitVersion.cmake`, version blocks of the CMake files, `tag_regex`, `VERSIONING.md` | – | sonnet, high | – | R2 |
| **0.2** CI without publishing, win-arm64 | §5 | `.github/workflows/**`, `[tool.cibuildwheel]`, `csharp/src/Bcsv/build/Bcsv.targets`, `check_versions.py` (`dumpbin` path only), `copilot-instructions.md` | 0.1 | opus, high | – | R3 |
| **0.3** Test infrastructure (running) | ASan preset, `tests/v16/`, reader of 1.5.26, corruption helper | `CMakePresets.json`, `tests/CMakeLists.txt`, `tests/v16/support/`, `tests/compat/`, `tests/README.md` | – | sonnet, high | – | R2 |
| **0.4** One CSV parser (F8) | `parseCell<T>()` in `csv_cell.h` (A§6.5) used by `CsvReader` and `csv2bcsv`; `parseCellChecked` deleted | `csv_cell.h`, `csv_reader.*`, `csv2bcsv.cpp`, their tests | – | opus, medium | −110 | R2 |
| **0.5** C#/Unity errors and parity (F8) | `ReadNext()`, `foreach` and `ReadBatch()` throw on a corrupt row (A§7.5); `KNOWN_DIVERGENCE` has no open entry | `csharp/**` (not `Bcsv.targets`), `unity/**`, `check_csharp_parity.py` | – | sonnet, high | +80 | R2 |
| **0.6** pybcsv read side and arguments | Cell reads check index and type and raise (A§7.4); D6; D7; `null_policy` (O1); tests skip cleanly without PyArrow | `python/pybcsv/**`, `python/tests/**`, `python/README.md` | 1.5.27 merged | sonnet, high | +40 | R2 |
| **0.7** Benchmark gates (running) | `benchmark/gates.py` for B1, B3, B4; new workloads | `benchmark/**` | – | sonnet, medium | – | R1 |

Tests that must exist and pass:

- **0.1** Unit tests for the version parser. In a scratch clone tagged `v1.6.0-rc.1`: CMake with `BCSV_STRICT_VERSION=ON`,
  `check_versions.py` with `--tag`, `--native` and `--python`, an sdist and a wheel. The same **one commit after** the tag.
- **0.2** The checklist in §5; `check_action_pins.py`; then a green run of `ci/1.6.0-w0`.
- **0.3** `clang-asan` runs the whole suite. A 1.5.26 file with a patched minor version gives "Incompatible file version".
- **0.4** One table of cells × types runs through both the library and `csv2bcsv` with equal results: bool
  tokens, quoted numbers, overflow, decimal comma, empty cells. Gate B1 for CSV.
- **0.5** A damaged packet throws in all three reader classes; a clean end does not; earlier rows stay valid.
  `BcsvRecorder`, `BcsvPlayer` and the samples handle the exception.
- **0.6** Every getter × type. Both argument orders of `write_from_arrow`; nulls in int, bool, float and string columns
  under each `null_policy`. `from_csv` with `NA`, `null`, `None`, `nan` and empty cells in string, int and float columns.
  The writer tests of 1.5.27 still pass.
- **0.7** The gate passes for 1.5.26 against itself, and fails for a build with an artificial slowdown.

### Wave 1: foundations

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **1.0** Registry | First commit: `VERSION.txt` → `1.6.0-rc.0`. Then flags, types, codec ids, helpers and the new codec recipe (A§6.1); `RowCodecDispatch::bind()`; C enum values. Codecs that do not exist yet are refused with a clear text. No format change. | `definitions.h`, `row_codec_dispatch.h`, enum blocks of `bcsv_c_api.h`, `SKILLS.md` (recipe), `version_gate_test.cpp`, `codec_dispatch_test.cpp` | 0.1 | opus, medium | −60 plus enums | R3 |
| **1.1** Section and metadata | A§3.2, A§4. No file I/O. | `section.h`, `metadata.h/.hpp`, `tests/v16/section_*`, `tests/v16/metadata_*` | ADRs | opus, high | +460 | R3 |
| **1.2** Small floats (F7) | Two merges: (a) the equal `ColumnType` switches use `visitColumnType()`, no change in behaviour, merged first; (b) `FLOAT16`, `FLOAT8_E4M3`, `FLOAT8_E5M2` | `small_float.h`, `layout.*`, `row.*`, `row_visitors.h`, the flat, ZoH and Delta002 codecs, `csv_*`, `sampler/**`, `type_probe.h`, `spec_parse.h`, `cli_common.h`, `test_datasets.hpp`, `nan_inf_test.cpp` | 1.0, 0.4, 2.2a | opus, high | +240 | R3 |
| **1.3** zstd (F5) | A§6.3: template over the block codec, vendored `zstd.c`, CMake option | `codec_file/**`, `zstd_block.hpp`, `include/zstd-1.6.0/`, `scripts/vendor_zstd.sh`, root and Python CMake, `bcsvConfig.cmake.in`, `sync_headers.py`, `LICENSE` ×3, build notes in `README.md`, `VERSIONING.md` and the include-zip text of `release-publish.yml` | 1.0 | opus, high | +200 | R3 |
| **1.4** Header reader | No format change: gate inside `readFromBinary()`, one schema parser, `headerSize()`, `getBinarySize()` removed (ADR-0011). Extends `tests/compat` with `bcsvRepair` and the readers of 1.5.25 and 1.5.26 | `file_header.*`, `reader.*`, `packet_scan.h`, `bcsvRepair.cpp`, `tests/compat/`, their tests | 1.0, 0.3 | opus, high | −30 | R3 |

A§10 puts the header work into 1.0. It is split off as 1.4 because it touches other files, so 1.3, 2.2 and 1.2 need not wait for it.

- **1.0** All old tests pass at minor 6; golden files still read; every flag combination valid in 1.5 selects the 1.5 codec at
  minor 5 **and** 6. Files written now are refused by the 1.5.26 reader. Gate B1, because the dispatch is on the hot path.
- **1.1** The header/metadata row of §8 of the brief; every rejection of A§3.2 and A§4.1 has a test; limits checked
  before allocation; equal input gives equal bytes; the 35-pair example within its size target. A libFuzzer
  target runs 10 minutes clean under ASan and UBSan.
- **1.2** All 65,536 FP16 patterns and all 256 of each FP8 type round-trip in every codec; conversion checked exhaustively
  against a reference, with overflow (infinity, NaN for E4M3) and ties; CSV round trip; rows in `nan_inf_test`. Gate B1 after
  each merge.
- **1.3** Round trip, damaged packets, crash recovery and footer rebuild as for LZ4 batch; `clang-tsan`; a build with
  the option OFF refuses a zstd file with the text of A§6.3; the sdist builds without network; PyArrow and pybcsv in one process both
  decompress; `test_installed_package`; export surface unchanged. Gates B1, B6.
- **1.4** Golden files, all of `repair_test`; damaged and cut headers for `Layout` and `LayoutStatic` give the same decision.
  The version text of the reader is unchanged to the byte.

### Wave 2: format

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **2.1** Header and footer (F1, F10, storage for F2/F3) | A§3.1, A§3.3, A§4.3, A§5: carriers, header and footer metadata, `BID2`, creation time, repair | as 1.4, plus `writer.*`, `file_footer.h`, `finalize()` and `isFooterMagic()` in `codec_file/*` | 1.1, 1.3, 1.4 | opus, xhigh; the agent of 1.4 | +150 | R3 + 4.4 |
| **2.2** Delta003: idle columns (F4) | (a) delta primitives move out of Delta002, output unchanged, merged first; (b) the codec of A§6.2. String cells are always literals (`ref` = 0), which is already valid final format | `delta_primitives.h`, `row_codec_delta002.*` (2.2a only), `row_codec_delta003.*`, `row_codec_dispatch.h` | 1.0 | opus, xhigh | +330 with 2.3 | R3 |
| **2.3** Delta003: dictionary (F6) | The encoder writes references, the decoder resolves them | `row_codec_delta003.*` | 2.2 | the agent of 2.2 | in 2.2 | R3 |
| **2.4** `rewriteFile()` (F9) | A§8, C++ API only | `file_rewrite.h`, own tests | 2.1 | opus, high | +180 | R3 |

2.2 starts in wave 1, right after 1.0. It touches neither `writer.hpp` nor the file codecs. The decoder of 2.2 must reject `ref` ≥ 1
until 2.3 is merged. **2.3 must be merged before the freeze:** the dictionary cannot be added to Delta003 later.

- **2.1** Old programs (1.4) on 1.6 files with metadata, compressed schema, each small float type, 1 and 65,535 columns, K > 1, and
  random sections that begin and end with whitespace bytes: version text for dynamic readers, a clean refusal for
  `LayoutStatic`, all packets kept by `bcsvRepair` 1.5.25. Every rule of A§3.3 and A§4.3 has a test. Repair on closed,
  crashed and damaged files of 1.5 and 1.6 keeps the metadata. File cut after every byte of the header. A reused writer
  starts without metadata. Stream files refuse footer metadata; `NO_FILE_INDEX` output is unchanged. Gates B1, B3, B4.
- **2.2a** Delta002 output byte-identical on all profiles. Gate B1.
- **2.2b, 2.3** Values equal to Delta002 on all profiles and on random data, for `Layout` and `LayoutStatic`, with equal bytes from
  both. A flush after every row; backward direct access; a row rejected for its length (writer poisoned, then `flush()`);
  crash and repair; a long stream file; dictionary exactly at both limits; every rejection of A§6.2; fuzzing. Gate B2.
- **2.4** Every golden file; twice in a row with equal bytes; cut and damaged input; failure of the output leaves no file under the
  final name; memory independent of file size. Gate B5.

### Wave 3: surfaces

| ID | Goal | Files owned | Needs | Model, effort | Budget | Review |
|---|---|---|---|---|---|---|
| **3.1** C API | A§7.3 and the C column of A§7.1 | `bcsv_c_api.h/.cpp`, `tests/*.c` | 1.2, 2.3, 2.4 | opus, high | 3.1–3.3 together +420 | R3 |
| **3.2** pybcsv | A§7.4 without Parquet | `bindings.cpp`, `*.pyi`, `pandas_utils.py`, `polars_utils.py`, tests | 0.6, 1.2, 2.3, 2.4 | sonnet, high | (3.1) | R2 |
| **3.3** C# and Unity | A§7.5; `ReadCompanion` and `MiniJson` deleted | `csharp/**`, `unity/**`, `check_csharp_parity.py` | 0.5, 3.1 | sonnet, high | (3.1) | R2 |
| **3.4** Parquet and companion (F3) | Metadata both ways, checked null restore, `dictionary=True`, `companion.py`, `bcsv-import-companion`, `read_metadata_json` removed | `parquet_utils.py`, `companion.py`, `__init__.py(i)`, `[project.scripts]`, `test_parquet_*` | 3.2 | opus, high | −80 | R2 |
| **3.5** Tools | (a) `copyMetadata()` and `writeViaTemp()` in `cli_common.h`, merged first; (b) the table in A§8 | `src/tools/**` except `bcsvRepair.cpp` and `bcsvConvert.cpp`, `CLI_TOOLS.md`, `tests/integration/**` | 1.2, 2.1, 2.3 | sonnet, high | +130 | R2 |
| **3.6** `bcsvConvert` (F9) | A§8. No JSON parser, no companion import | `bcsvConvert.cpp`, its CMake lines and tests, its part of `CLI_TOOLS.md` | 2.3, 2.4, 3.5a | sonnet, high | +260 | R3 |

3.1 and 3.2 run side by side: pybcsv uses the C++ core, not the C API. The +420 are A§10's binding columns for F1, F4, F5, F7
and F9, of which C# gives back 300. The names in A§7.1 are binding for all three.

**Codec use of hints (former 3.7) is not part of rc.1.** Hints ship as data (A§4.2). It can come later in a patch release,
with a benchmark that shows a gain. This is less than F2 of the brief asks for, and A§11 does not list it yet.

- **3.1** Getter × type matrix extended; lifetime and error tests; export surface `bcsv_*` only; values with NUL
  bytes keep their length.
- **3.2–3.4** The same metadata set written by each language is byte-equal. The new types follow the write rules of 1.5.27: a
  value that does not fit raises. Ten Parquet footer pairs come back identical. A restore of nulls is refused when the NaN count
  differs, and names the column. `bcsv.` keys are refused. A companion with a wrong digest is not imported.
- **3.5** Each tool on a 1.5 file, a 1.6 file and a crashed file. Metadata survives, or its loss is requested
  by a flag. `bcsvSampler` renumbers the columns.
- **3.6** Every golden file converts and compares equal with `bcsvCompare`. Killing the process at any time leaves the source
  intact, also with `--in-place`. A second run gives equal bytes. Gate B5 on a file of several GB.

### Wave 4: whole-system verification

| ID | Goal | Needs | Model, effort | Review |
|---|---|---|---|---|
| **4.1** Fuzzing and sanitizers | ASan, UBSan and TSan over the full suite; fuzz header, footer, metadata, Delta003 and zstd packets; fixes go through the lead | wave 3 | opus, high | R2 on fixes |
| **4.2** Benchmark campaign | Report for rc.1 with all gates of §6, exclusive lock | 4.1 merged | sonnet, medium | R1 |
| **4.3** Documentation | Root `ARCHITECTURE.md`, `API_OVERVIEW.md`, `INTEROPERABILITY.md`, `SKILLS.md`, migration guide, compatibility matrix, changelogs, `ToDo.md`, status of the ADRs, differences to the brief | wave 3 | sonnet, medium | R1 |
| **4.4** Two independent reviews | Read-only. First: decode files by hand from `ARCHITECTURE.md` alone, then attack the parser. Second: code growth against A§10, duplication and structure against `LEAN_CHECKLIST.md` | wave 3 | 2 × opus, xhigh | – |
| **4.5** Cross-language matrix | Each writer (C++, C, Python, C#) × each reader × type × codec × metadata; equal bytes (A§9 invariant 11) | wave 3 | sonnet, high | R2 |

Release notes must say: 1.5 readers refuse 1.6 files; `bcsvRepair` up to 1.5.25 must not touch them (it drops footer
metadata and the last packet of a zstd file); a 1.5 `LayoutStatic` reader refuses with "Column count mismatch" (unless O2
changes that for 1.5.27).

`tests/golden/data/1.6.0-rc.1/` is generated after 4.4 and committed with 5.1, not before.

### Wave 5: release candidate (lead)

- **5.1** Format freeze. Master is merged up to the last 1.5.x. Golden files of rc.1. All stamps say `1.6.0-rc.1`.
- **5.2** Push `ci/1.6.0-rc.1` and wait until `ci.yml` is green on exactly this commit.
- **5.3** Push the tag as in §5 and check the list "after the tag".

---

## 4. Version strings

Spelling in `VERSION.txt`, tag, NuGet and Unity: `1.6.0-rc.1`. Python shows the same version as `1.6.0rc1`
(PEP 440). C++ `MAJOR/MINOR/PATCH` and the file header are 1.6.0. The column "Before" is what happened with
`1.6.0-rc.1` before package 0.1.

| Place | Before | Change (package 0.1 unless noted) |
|---|---|---|
| `update_version.sh` | **Refused**, "Invalid version format" (*verified*) | Accept `X.Y.Z` or `X.Y.Z-rc.N` |
| `check_versions.py` | **Refused**, not X.Y.Z (*verified*) | Same pattern; one helper for the PEP 440 form, used by `--python` |
| `GetGitVersion.cmake` | **Fatal error** (*verified*) | Same pattern; numbers from the first three parts. Its tag search already finds rc tags and demands an exact match (*verified*). |
| Root `CMakeLists.txt`, `project(VERSION)` | **Fatal error**, "format invalid" (*verified* with a minimal project) | Pass `MAJOR.MINOR.PATCH`; `version::STRING` keeps the suffix |
| `python/CMakeLists.txt` | Refused, same regular expression (read, not run) | Same pattern |
| `pyproject.toml`, `tag_regex` | **Build fails** at the tag **and on every later commit** (*verified*, setuptools-scm 10.3.4) | New pattern gives `1.6.0rc1` at the tag and `1.6.0rc2.dev1` after it (*verified*) |
| Wheel checks in `build-and-publish.yml` (two places) | Would compare `1.6.0rc1` with `1.6.0-rc.1` and fail | Use the helper of `check_versions.py` (0.2) |
| `run_pybcsv_benchmarks.py` | Same comparison | Same helper |
| README badge | The dash breaks the URL pattern and the regular expressions of both scripts | `1.6.0--rc.1` in the badge |
| NuGet | `dotnet pack` makes `Bcsv.1.6.0-rc.1.nupkg` (*verified*) | None |
| Unity `package.json` | Valid SemVer; not opened in an editor | None; 0.5 imports it once |
| `release-publish.yml` | Accepts only `X.Y.Z` | **Keep.** It is the second lock against publishing an rc. |

From 1.0 until the first rehearsal tag, untagged Python builds are named after the last 1.5 tag (`1.5.27.devN` or
`1.5.28.devN`) while the extension reports `1.6.0-rc.0`; after it, `1.6.0rc1.devN`. That is the known behaviour of
development trees (`VERSIONING.md`), not a defect.

---

## 5. CI and packaging without publishing

### What starts what

| Push | `ci.yml` | wheels, NuGet, Unity | `release-publish.yml` | `benchmark.yml` |
|---|---|---|---|---|
| any branch, today | no | no | no | no |
| branch `ci/**`, after 0.2 | **yes** | no | no | no |
| tag `v1.6.0-rc.N`, today | no | no, excluded by `!v*-*` | no | no |
| tag `v1.6.0-rc.N`, after 0.2 | no | **yes, without TestPyPI** | no | no |
| tag `vX.Y.Z`, such as `v1.5.27` | no | yes, and TestPyPI | **publishes everything** | yes |

A push runs the workflow files of the pushed commit, so nothing has to be merged to master first.
`workflow_dispatch` needs the web page or the API and is not used here.

### Package 0.2

```yaml
# ci.yml                          # the three packagers
on:                               on:
  push:                             push:
    branches: ['ci/**']               tags:
                                        - 'v*.[0-9]*.[0-9]*'   # unchanged
                                        - '!v*-*'              # unchanged
                                        - 'v*-rc.[0-9]+'       # new, after the exclusion: the last match decides
```

1. **`publish-testpypi` in `build-and-publish.yml` runs on every `v*` tag.** With the new pattern it would
   upload the rc. Its condition gets `&& !contains(github.ref_name, '-')`, and so does `smoke-test`.
2. `release-publish.yml` and `upm-branch.yml` keep their triggers. The hub ignores the tag, so no release run exists
   and the `upm` branch does not move. An `*-upm` tag does not match `v*-rc.[0-9]+`.
3. The header comment of `ci.yml` ("never on push") and the workflow section of `copilot-instructions.md` describe the new
   rule: `ci/**` starts `ci.yml` only; rc tags start the packagers and publish nothing; packagers still have no branch trigger.
4. The build jobs of `ci.yml` check out without tags. The old-program tests would skip there, so the Linux jobs get
   `fetch-depth: 0`, and a skip of these tests fails the job.
5. No wrapper workflow that calls the packagers with `workflow_call`: the called file contains a job that asks for
   `id-token: write`, and GitHub refuses the run unless the caller grants it (*unverified*, from experience).
6. No tags such as `ci-1.6.0-3`: setuptools-scm finds every tag that contains a digit and fails (*verified*).
7. win-arm64: runner `windows-11-arm` (*unverified* for this repository). PyArrow has no win_arm64
   wheel for Python 3.11, 3.12 or 3.14; NumPy, pandas and Polars have (*verified* on PyPI). So `test-requires`
   needs a platform marker, and `test_parquet_conversion.py` must skip without PyArrow (0.6). NuGet needs
   `arch: arm64` for MSVC, a `dumpbin` path for arm64 hosts in `check_versions.py`, and the RID in four lists of
   `csharp-nuget.yml`. If the runner is not available, drop the arm64 package, not the release.

Checklist before the first push, by the reviewer of 0.2:

- [ ] Every job with `environment:`, `id-token: write`, `packages: write` or `contents: write` is listed
      with the event that starts it. None starts for `ci/**` or `v*-rc.*`.
- [ ] The tag filters of `release-publish.yml` and the trigger of `upm-branch.yml` are byte-identical to 1.5.26.

### Rehearsal with `v1.6.0-rc.0`

Nothing but the tag runs the packagers, so the tag pipeline is tried before it matters:

| When | What it answers |
|---|---|
| End of wave 1 | Does the pattern start exactly three runs? Does TestPyPI stay out? Do versions agree in all artifacts? Do all native builds compile zstd? Does the arm64 runner exist? |
| End of wave 3 | Do the new APIs pass in the wheels, NuGet and Unity builds on every platform? |

If wave 1 is held up by 1.2, do the first rehearsal as soon as 0.2, 0.6, 1.0 and 1.3 are merged. For the second one the lead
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
- Results without `gh`: run, job and step status should be readable through the public REST API without a login; full
  logs need one (*unverified*). Do not take the token out of the git credential store for API calls; ask the
  owner if logs are needed.

After the tag, rehearsal or real: three packager runs green for the tag commit, and for rc.1 also `ci.yml` green for the same
commit; no run of "Release Ship" or "Update UPM Branch" for it; artifacts named `1.6.0rcN` / `1.6.0-rc.N`; the newest
version on PyPI, TestPyPI and NuGet is still a 1.5.x, and no 1.6.0 pre-release is listed.

If only the tag run of rc.1 fails: fix, get `ci/**` green again, then move the tag, as the repository does for failed
releases. Nothing was published.

Suggestion for the owner (web page only): required reviewers on the environments `pypi`, `testpypi` and
`nuget`, as a third lock.

---

## 6. Benchmark gates

Baseline: `tmp/wt/baseline` (commit `43301a2`, release build, read-only). `benchmark/gates.py` (0.7) measures B1, B3 and B4
with `compare_versions.py`, which compiles the harness against the `include/` of both trees; its cache is `tmp/bench-cache`.
B2, B5 and B6 are measured and reported by their packages.

```bash
flock -x <repo>/tmp/bench.lock python3 benchmark/gates.py
```

The 1.5.26 report was made on a different CPU (Ryzen 9 5900X). Its absolute numbers cannot be used here.

| Gate | When | Pass |
|---|---|---|
| **B1** Existing modes | 0.4, 1.0, 1.2, 1.3, 2.1, 2.2a, final | Median per mode at most 1% slower than the baseline, read and write, beyond the *control*. A single profile above +5% is measured again with three code alignments; the average counts. |
| **B2** Delta003 | 2.2, 2.3, final | **Size** against Delta002: on the recordings and profiles of the table in A§6.2 within 1 percentage point of the prototype; with LZ4 HC nowhere more than 0.5% larger. After 2.2 this applies to the recordings, after 2.3 also to the string profiles. **Speed**, never measured so far: decoding of wide idle data not slower than Delta002. Everything else is reported to the lead, who decides; the codec is not the default. |
| **B3** File size | 2.1, final | Without metadata and new column types no file of any profile and mode is larger than with 1.5.26. |
| **B4** Open time | 2.1, final | At most 10 µs more for 1 KiB of metadata, 25 µs for 16 KiB (limits for Zen 3; record the host). Schema: not slower than the baseline above 100 columns. `open()` now also reads the footer trailer; that cost is part of the measurement. 2.1 adds the metadata cases to the gate program. |
| **B5** Conversion | 2.4, 3.6, final | Fast path at least 1 GB/s or limited by the disk; memory at most 64 MiB. |
| **B6** zstd | 1.3, final | Size and speed for the levels 1, 3, 6 and 9 against LZ4 and Parquet+ZSTD. The documented recommendation is chosen from this table. |

The brief expects F4 to save about 30% of an uncompressed 950-column file and 60% of the row headers. The prototype
reached 25% and 57% on 680 columns. The gate uses the prototype's figures; the report names both.

In the 1.5.26 report the control moved by up to 0.4% in the median but 7.7% in a single profile, and code
placement alone moved single profiles by up to 13%. A gate of 1% is therefore only valid for medians. If the
control itself exceeds 1% on this laptop CPU, the run is repeated, not interpreted.

Real recordings (`<private recordings>`) are read-only inputs for B2 and B6. They and their names stay
out of the repository; only the numbers go into the report. Parquet comparisons use PyArrow, because the
Arrow C++ packages are not installed here.

---

## 7. Risks, in the order to deal with them

| # | Risk | Answer |
|---|---|---|
| 1 | Files stamped 1.5 with 1.6 content, readable by 1.5 without an error. The merge of 1.5.27 could bring this back | Version bump is the first commit of 1.0; look at `VERSION.txt` after every merge from master |
| 2 | Old programs misread or damage 1.6 files. The carrier format rests on tests with prototype files | Real programs of 1.5.25 and 1.5.26 in `tests/compat` (1.4) before 2.1 writes the first sectioned file; they run in CI and may not skip |
| 3 | The rc uploads to TestPyPI, or a stray `v1.6.0` tag publishes everything | §5 item 1; hub unchanged; push tags by name; environment reviewers |
| 4 | Packagers fail at the tag, because nothing else runs them | Two rehearsals with rc.0 |
| 5 | The rc tag breaks all later Python builds | 0.1 is merged before the first rehearsal |
| 6 | Delta003 is too slow. Its speed is unknown and its format freezes at rc.1 | 2.2 starts right after 1.0 and reports first speed numbers before it is finished; a change of the format is still cheap then |
| 7 | F6 misses the freeze and can then never join Delta003 | 2.3 follows 2.2 with the same agent; if it slips, rc.1 waits or the owner drops Delta003 as a whole |
| 8 | MSVC and Apple Clang failures appear late; 1.5.26 needed several fixes | `ci/**` run after every wave |
| 9 | F7 adds three types in about 40 places and five APIs and collides with everything | 1.0 adds all values; the switch clean-up (1.2a) is merged alone |
| 10 | Hot loops get slower through the dispatch, the moved primitives or the batch template | B1 at each of these merges |
| 11 | Hostile sizes in the new sections | One decoder (1.1), fuzzed before 2.1 uses it |
| 12 | zstd clashes with another copy in the process, or is missing in one channel | Hidden symbols, PyArrow test (1.3), rehearsal, 4.5 |
| 13 | 1.5.27 takes long and holds up 0.6, and through it 3.2 and 3.4 | Not on the longest chain; if it is still open at the end of wave 1, 0.6 starts from the release branch |
| 14 | Code grows beyond the plan | Budgets with a stop at +50%; 4.4 checks the total against about +2200 |
| 15 | Benchmarks disturbed by parallel builds or heat; disk full | Exclusive lock, control column, limits in §2 |
| 16 | Unity tests are skipped in CI without a licence | Local run in 0.5, 3.3 and 5.1; otherwise state it in the rc report |

**Next steps:** merge 0.1; start 0.2 and 1.0; in the free slots 1.1, then 0.4, 0.5; 0.6 after the 1.5.27 merge. After 0.2: first
push of `ci/1.6.0-w0`.

**If something has to go,** ask the owner in this order: Unity win-arm64, then win-arm64 as a whole. F1–F10 stay in, FP8 included.

---

## 8. If the architecture review changes something

| Change in | Packages hit | Still cheap until |
|---|---|---|
| Section framing, metadata payload or keys (A§3.2, A§4) | 1.1 | 2.1 starts |
| Carriers, choice of header shape (A§3.1, A§3.3) | 2.1; the tests of 1.4 stay | 2.1 starts |
| Footer (A§5) | 2.1, 2.4 | 2.1 starts |
| Flags, codec selection (A§6.1) | 1.0, then everything after it | 1.0 is merged |
| Delta003 (A§6.2) | 2.2, 2.3 | 2.2b is merged |
| zstd source or framing (A§6.3) | 1.3 | 1.3 is merged |
| API names (A§7) | 3.1–3.4 | 3.1 starts |

So the review should settle A§6.1 first, because 1.0 is next. A§3.2 and A§4 come second, because 1.1 is ready to start.
