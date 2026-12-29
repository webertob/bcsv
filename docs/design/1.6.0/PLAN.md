# BCSV 1.6.0-rc.1: delivery plan

**Status:** draft 1. Written before `ARCHITECTURE.md` and ADRs 0008+ exist.
**Input:** `DevelopmentTask_1.6.0.md` (F1–F9), owner addition F10 (compressed header definition),
candidates found on 2026-12-29 (issue #10, `write_from_arrow`, `from_csv`).
**Deliverable:** tag `v1.6.0-rc.1` pushed, all GitHub runs for it green, nothing published on
PyPI, TestPyPI, NuGet, GitHub Packages, GitHub Releases or the `upm` branch.

Packages marked **[ARCH]** depend on the architecture: their file lists and split may change when
it arrives. Packages marked **[FREE]** can start now. This plan states requirements for the
format, never its design.

Statements marked *verified* were tried on 2026-12-29 in a scratch clone. Statements marked
*unverified* come from documentation or experience and are tested by the step named next to them.

---

## 1. Decisions needed before wave 1

| # | Question | Recommendation |
|---|---|---|
| D1 | `VERSION.txt` still says 1.5.26, so everything built on `1.6.0-dev` stamps files as 1.5 and a 1.5 reader accepts them. The brief wants the bump "only at release time". | Bump in wave 1, package 1.0, before any format change lands. `version::MINOR` selects codecs and is the only gate. |
| D2 | `copilot-instructions.md` forbids branch-push triggers on the packagers. Without `gh`, a push is the only way to start them. | Allow one reserved namespace, `ci/**`, and update the rule. Reason of the rule (master pushes cost runners and cannot publish) is not affected. |
| D3 | F10 contradicts the brief: §5.1(4) "do not compress schema names in 1.6", the E11 deferral, and §7.2 "same header/schema byte counts as 1.5". | The owner's F10 wins. Restate §7.2 as "never larger than the 1.5 file for the same data". Architect records it in the ADR; package 4.3 edits the brief and `ToDo.md`. |
| D4 | zstd (F5) is an "optional dependency", but a wheel or NuGet native without it cannot read files another channel wrote. | All shipped artifacts build with zstd ON; OFF stays for embedded builds and fails with a clear message. Sources must be vendored or fetched so that the sdist builds offline. The licence notice goes into `LICENSE` and its two copies. |
| D5 | A file from rc.1 is stamped 1.6.0 and cannot be told apart from a final 1.6.0 file. | Format freeze at rc.1. A later format change needs a decision by the owner, and rc files are declared unsupported in the release notes. |
| D6 | `write_from_arrow(filename, table)` is reversed against `write_dataframe(df, filename)` and `write_polars(df, filename)`. | New order `(table, filename)`. The old order is recognised by type, still works in 1.6 and raises a `DeprecationWarning`. |
| D7 | `from_csv` turns the strings `NA`, `null`, `None` into missing values (pandas default). | Only the empty cell is missing by default. `csv_kwargs` still override. Behaviour change, listed in the migration guide. |
| D8 | win-arm64 (issue #10). | Wheel and NuGet native in 1.6.0. Unity plugin only if the `.meta` can be written in the version 2 layout that Unity 2022.3 needs (`check-unity-package.sh`); otherwise defer it. |

### Requirements handed to the architect

These follow from reading the code. Each one must be answered by an ADR.

1. **1.5 readers check the version after parsing the schema.** `FileHeader::readFromBinary` in 1.5.26
   throws "Invalid column type" for any type above `STRING`, and "Column count mismatch" for a
   `LayoutStatic`, before the gate runs. A 1.6 file with an FP16 column (F7), or with a schema block
   a 1.5 reader cannot parse (F10), would therefore not give the version message that §3.1 promises.
2. **The codec recipe in `SKILLS.md` must not be followed literally.** It selects `DELTA003` from
   `fileMinor`. The fast path of F9 puts unchanged Delta002 packets into a file stamped 1.6.0, so
   the choice needs a flag or field, not the minor version.
3. **Rows are serialized before the packet is known.** `Writer::writeRow` serializes each row and
   hands it to the file codec. Idle columns (F4) and dictionaries (F6) are only known at the end of a
   packet. The ADR must say who buffers, what happens to constant-time writes and to rows lost in a
   crash, and what stream mode does.
4. **F4 and F6 both change the row encoding.** One new row codec or two decides whether packages
   2.2 and 2.3 can be separate.
5. **Defaults stay Delta002 + batch LZ4.** Otherwise the benchmark tools refuse to compare
   "BCSV Default" with 1.5.26 (different codec identity).
6. **Hints (F2) should change only the encoder**, so that a hint can never make a file unreadable.

---

## 2. Rules for all packages

**Branches.** One worktree and branch per package: `tmp/wt/<id>`, `1.6/<id>`. Agents commit on their
branch and never push. The lead merges into `1.6.0-dev`, one package at a time, and reruns the gate
after each merge. Agents rebase before asking for the merge.

**Host.** Development host: 8 physical cores, 16 threads. At most four agents
build at once.

- `-j4`, and `-DBUILD_BENCHMARKS=OFF` unless the package needs benchmarks. The two largest benchmark
  sources take about 110 CPU seconds each of the 677 for a full debug build.
- Builds take a shared lock, benchmarks an exclusive one:
  `flock -s tmp/bench.lock cmake --build ...` and `flock -x tmp/bench.lock python3 benchmark/...`
  (absolute path of the main checkout, so all worktrees use the same file).
- Disk: a full debug tree is 1.9 GB, a release tree 0.36 GB, 58 GB free. At most six worktrees with
  build trees; delete a worktree when its package is merged. Stop when less than 15 GB is free.
- the ARM64 hosts are not usable from this host today: a second ARM64 host does not resolve, the ARM64 host
  fails host key verification. If the owner fixes this, they take the ARM test runs of
  waves 2–4. Nothing in this plan depends on them.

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

**Review depth**

- **R1:** the lead reads the diff.
- **R2:** a fresh agent (sonnet, high) reviews the diff against the brief and the ADR.
- **R3:** a fresh agent (opus, high) reviews with the task to break it: hostile input, state after an
  exception, threads, old and new files. It gets the code and the ADR, not the author's summary.

### Serialisation points

| File | Rule |
|---|---|
| `include/bcsv/definitions.h` | Written once by 1.0 (all types, flags, codec IDs). Later changes only through the lead. |
| `include/bcsv/bcsv_c_api.h`, `src/bcsv_c_api.cpp` | 1.0 adds enum values, then only 3.1. |
| `reader.*`, `writer.*`, `file_header.*`, `file_footer.h` | 2.1 only in wave 2. 2.2 waits if it needs packet buffering in `writer.hpp`. |
| `row_codec_dispatch.h` | 1.0 adds the slots, then 2.2 → 2.3 → 3.7. |
| `file_codec_dispatch.h`, root `CMakeLists.txt` | 1.3 only in wave 1. |
| `python/pybcsv/bindings.cpp`, `*.pyi` | One package at a time: 0.6 → 1.0 → 3.2 → 3.4. |
| `csharp/src` and `unity/Runtime/Scripts` | Always the same agent for both: 0.5 → 1.0 (enums) → 3.3. |
| `src/tools/cli_common.h`, `CLI_TOOLS.md` | 0.4 → 1.2 → 3.5. 3.6 sends its text to 3.5. |
| `src/shared/test_datasets.hpp` | 1.2 only. |
| `tests/CMakeLists.txt` | 0.3 adds a glob over `tests/v16/*.cpp`. New tests go there; nobody else edits the file. |
| `CHANGELOG.md`, `unity/CHANGELOG.md`, `ToDo.md` | Nobody edits them before 4.3. Each package adds `docs/design/1.6.0/changes/<id>.md`, and 4.3 merges and deletes these. |
| `VERSION.txt` and the manifests | 1.0 and 5.1 only. |

---

## 3. Waves

```
wave 0 [FREE]   0.1 → 0.2     0.3   0.4   0.5   0.6   0.7
                         ↓ architecture accepted
wave 1 [ARCH]   1.0 (alone) → 1.1   1.2   1.3
wave 2 [ARCH]   2.1 (after 1.1)     2.2 (after 1.2) → 2.3
wave 3 [ARCH]   3.1 → 3.2 → 3.4     3.1 → 3.3     3.5   3.6   3.7
wave 4          4.1   4.3   4.4   4.5     4.2 (needs the idle host)
wave 5          5.1 → 5.2 → 5.3
```

After every wave the lead pushes the merged state to `ci/1.6.0-w<N>` and waits for green before the
next wave starts. MSVC and Apple Clang are only available there, and 1.5.26 needed five MSVC fixes.

### Wave 0: can start now

| ID | Goal | Files owned | Needs | Model, effort | Review |
|---|---|---|---|---|---|
| **0.1** Pre-release versions | `X.Y.Z-rc.N` accepted everywhere (§4) | `scripts/update_version.sh`, `check_versions.py`, `validate_version.sh`, `cmake/GetGitVersion.cmake`, version blocks of `CMakeLists.txt` and `python/CMakeLists.txt`, `tag_regex` in `python/pyproject.toml`, version check in `python/benchmarks/`, `VERSIONING.md` | – | sonnet, high | R2 |
| **0.2** CI without publishing, win-arm64 | Triggers of §5; arm64 wheel and NuGet native | `.github/workflows/**`, `[tool.cibuildwheel]` in `pyproject.toml`, `csharp/src/Bcsv/build/Bcsv.targets`, workflow section of `copilot-instructions.md` | 0.1 | opus, high | R3 |
| **0.3** Test infrastructure | ASan preset; `tests/v16/` glob; old-reader harness; corruption helper (flip, truncate, hostile lengths) usable for any file | `CMakePresets.json`, `tests/CMakeLists.txt`, `tests/v16/support/`, `tests/compat/`, `tests/README.md` | – | sonnet, high | R2 |
| **0.4** One CSV parser (F8/E10) | Typed, checked parsing lives in `CsvReader`; `csv2bcsv` uses it; `parseErrorCount()` in C++ | `csv_reader.h/.hpp`, `src/tools/csv2bcsv.cpp`, `tests/csv_reader_writer_test.cpp`, `tests/integration/test_cli_tools.py` | – | opus, medium | R2 |
| **0.5** C#/Unity parity and errors (F8) | `ReadNext()`/`foreach` throw on a corrupt row; the open `KNOWN_DIVERGENCE` entries are closed | `csharp/**` (not workflows or `Bcsv.targets`), `unity/**`, `check_csharp_parity.py` | – | sonnet, high | R2 |
| **0.6** pybcsv strictness | Cell reads raise on a wrong type; D6; D7; tests skip cleanly without PyArrow (needed by 0.2 for win-arm64) | `python/pybcsv/**`, `python/tests/**`, `python/README.md` | D6, D7 | sonnet, high | R2 |
| **0.7** Benchmark gates | Gate script for §6; new workloads (wide-idle, string-heavy, header/open time) as new sources | `benchmark/**` | – | sonnet, medium | R1 |

Tests that must exist and pass:

- **0.1** Unit tests for the version parser: `1.6.0`, `1.6.0-rc.1`, and rejection of `1.6.0rc1`, `1.6.0-rc`,
  `1.6-rc.1`. In a scratch clone tagged `v1.6.0-rc.1`: CMake with `BCSV_STRICT_VERSION=ON`, all of
  `check_versions.py` with `--tag`, `--native` and `--python`, an sdist and a wheel. The same **one commit
  after** the tag. `update_version.sh` there and back leaves no diff.
- **0.2** The checklist in §5, then a green run of `ci/1.6.0-w0`. `check_action_pins.py` passes.
- **0.3** `clang-asan` runs the whole suite. The harness builds the reader of `v1.5.26` from
  `git archive` and reports its exact message for a given file. A 1.5.26 file with a patched minor version
  gives "Incompatible file version".
- **0.4** One table of cells × types runs through both the library and `csv2bcsv` with equal results: bool
  tokens, quoted numbers, overflow, decimal comma, empty cells. CSV read speed within gate B1.
- **0.5** A damaged packet throws in `ReadNext`, `foreach`, `BcsvCsvReader` and `BcsvSampler`; a clean end does
  not; earlier rows stay valid. `BcsvRecorder`, `BcsvPlayer` and the samples handle the exception.
- **0.6** Every getter × type raises or converts, never returns a silent zero. Both argument orders of
  `write_from_arrow`. `from_csv` with `NA`, `null`, `None`, `nan`, empty cells in string, int and float columns.
- **0.7** The gate passes for 1.5.26 against itself, and fails for a build with an artificial slowdown.
  Existing benchmark sources stay unchanged, otherwise the finished baseline binaries can no longer be
  compared.

### Wave 1: foundations [ARCH]

| ID | Goal | Files owned | Needs | Model, effort | Review |
|---|---|---|---|---|---|
| **1.0** Registry | All new `ColumnType`, `FileFlags`, codec IDs and C/C#/Unity/Python enum values at once; unimplemented ones are refused with a clear message; `VERSION.txt` → `1.6.0-rc.1` (D1) | `definitions.h`, dispatch slots, enum blocks of `bcsv_c_api.h`, `bindings.cpp`, `FileFlags.cs`, `ColumnType.cs`, `BcsvNative.cs` | ADRs, 0.1, 0.5, 0.6 | opus, medium; runs alone | R3 |
| **1.1** Section container | The one implementation of framing, checksum, LZ4-or-raw and limits, plus the typed metadata map. Used by F1, F2, F3 and F10. No file I/O. | new headers named by the architect, `tests/v16/section_*`, `tests/v16/metadata_*` | 1.0 | opus, high | R3 |
| **1.2** FP16/FP8 in the core (F7) | Types in layout, row, the row codecs the ADR names, CSV, sampler, type probe | `layout.*`, `row.*`, `row_visitors.h`, `codec_row/*001*`, `codec_row/*002*`, `csv_*`, `sampler/**`, `type_probe.h`, `spec_parse.h`, `cli_common.h`, `test_datasets.hpp` | 1.0, 0.4 | opus, high | R3 |
| **1.3** zstd codec (F5) | New file codec that shares the packet and thread logic of the LZ4 batch codec | `codec_file/**`, root `CMakeLists.txt`, `python/CMakeLists.txt`, `cmake/bcsvConfig.cmake.in`, `sync_headers.py`, `LICENSE` and copies, `include/zstd*` if vendored | 1.0, D4 | opus, high | R3 |

- **1.0** All old tests pass at minor 6. Files with an unimplemented codec or type are refused at open. Golden
  files still read. Files written now are rejected by the 1.5.26 reader from 0.3.
- **1.1** The first and the malformed-input rows of §8 of the brief, limits checked before allocation, byte-equal
  output for equal input, the 35-pair example within its size target. A libFuzzer target exists and runs
  10 minutes clean under ASan and UBSan.
- **1.2** All 65,536 FP16 and all 256 FP8 values round-trip bit-exactly in every codec; CSV round trip; new
  rows in `nan_inf_test`. Gate B1, because templates in the hot loops change.
- **1.3** Round trip, damaged packets, crash recovery and footer rebuild as for LZ4 batch; `clang-tsan`; build with
  the option OFF; sdist builds offline; `test_installed_package`. Gate B1 for the LZ4 batch codec.

### Wave 2: format [ARCH]

| ID | Goal | Files owned | Needs | Model, effort | Review |
|---|---|---|---|---|---|
| **2.1** Header and footer (F1, F10, F2/F3 storage) | Gate before schema parsing; metadata in header and footer; compressed column definition; `headerSize()`; optional `creation_time`; repair and direct access follow | `file_header.*`, `file_footer.h`, `reader.*`, `writer.*`, `packet_scan.h`, `bcsvRepair.cpp`, their tests | 1.1 | opus, xhigh | R3 + 4.4 |
| **2.2** Idle columns (F4) | New row codec per ADR | new `codec_row/` files, `row_codec_dispatch.h`; packet buffering where the ADR puts it | 1.2; also 2.1 if buffering is in `writer.hpp` | opus, xhigh | R3 |
| **2.3** Dictionary (F6) | Strings first, inside the structure of 2.2 | as 2.2 | 2.2 | opus, high | R3 |

- **2.1** The 1.5.26 reader gives the version message for 1.6 files of every kind: metadata, compressed
  schema, FP16 column, 1 and 65,535 columns, static layout. A file without metadata is never larger than with
  1.5.26. `Layout` and `LayoutStatic` share the parser and the limits. Repair works on closed, crashed and
  damaged files of 1.5 and 1.6 and keeps the metadata. Crash after every byte of the header. Gates B3, B4.
- **2.2** Equality with Delta002 values on all dataset profiles and on random data; columns that turn
  active in the middle of a packet; `flush()`; oversized row (writer poisoned); crash; stream mode.
  Gates B1, B2.
- **2.3** Empty, long and unique strings, dictionary overflow, damaged IDs. Gates B1, B2.

Merge 2.1 first. It defines the file that everything else reads.

### Wave 3: surfaces [ARCH]

| ID | Goal | Files owned | Needs | Model, effort | Review |
|---|---|---|---|---|---|
| **3.1** C API | Metadata, column attributes, new types, codec choice, `parseErrorCount` | `bcsv_c_api.h/.cpp`, `tests/*.c` | 2.1, 2.3 | opus, high | R3 |
| **3.2** pybcsv | The same surface, stubs, NumPy/Arrow types for FP16/FP8 | `bindings.cpp`, `*.pyi`, `pandas_utils.py`, `polars_utils.py`, tests | 2.1, 2.3 | sonnet, high | R2 |
| **3.3** C# and Unity | The same surface in both namespaces; companion classes deleted; NuGet lags closed | `csharp/**`, `unity/**`, `check_csharp_parity.py` | 3.1 | sonnet, high | R2 |
| **3.4** Parquet (F3) | Metadata both ways, nullability record and checked restore, dictionary arrays, companion API removed | `parquet_utils.py`, `__init__.py(i)`, `test_parquet_*` | 3.2 | opus, high | R2 |
| **3.5** Tools | Metadata shown, written and preserved in all tools; new types and codecs | `src/tools/**` except 3.6 and `bcsvRepair.cpp`, `CLI_TOOLS.md`, `tests/integration/**` | 2.1, 2.3 | sonnet, high | R2 |
| **3.6** `bcsvConvert` (F9) | Fast path, full path, verification, atomic replace, companion import; C++ API | `src/tools/bcsvConvert.cpp`, new API header, `src/tools/CMakeLists.txt`, own tests | 2.1, 2.3 | opus, high | R3 |
| **3.7** Hints in the encoder (F2) | `volatile` etc. honoured where safe | row codec encoders | 2.3 | opus, medium | R2 |

3.2 needs the C++ core, not the C API, so it runs beside 3.1. Python access to `bcsvConvert` comes with 3.4.

- **3.1** Getter × type matrix extended; lifetime and error tests; export surface `bcsv_*` only; values with NUL
  bytes keep their length.
- **3.2–3.4** The same metadata set written by each language is byte-equal. Ten Parquet footer pairs come back
  identical. Restore of nulls is refused when the NaN count differs, and names the column. `bcsv.` keys are refused.
- **3.5** Each tool on a 1.5 file, a 1.6 file and a crashed file. Metadata survives or its loss is requested
  by a flag.
- **3.6** Every golden file converts and compares equal with `bcsvCompare`. Killing the process at any
  time leaves the source intact. A second conversion changes nothing. Memory stays within two packets for a
  file of several GB. Gate B5.
- **3.7** Files with and without hints decode to equal values. Without hints the output is byte-identical.

### Wave 4: whole-system verification

| ID | Goal | Needs | Model, effort | Review |
|---|---|---|---|---|
| **4.1** Fuzzing and sanitizers | ASan, UBSan and TSan over the full suite; fuzz header, footer, sections, new codecs; fix what is found through the lead | wave 3 | opus, high | R2 on fixes |
| **4.2** Benchmark campaign | Report for 1.6.0-rc.1 with all gates of §6; exclusive lock | 4.1 merged | sonnet, medium | R1 |
| **4.3** Documentation | `ARCHITECTURE.md`, `API_OVERVIEW.md`, `INTEROPERABILITY.md`, `SKILLS.md`, migration guide, compatibility matrix, changelogs, `ToDo.md`; warning that 1.5 `bcsvRepair` must not touch 1.6 files | wave 3 | sonnet, medium | R1 |
| **4.4** Independent review | Read-only: decode a file by hand from the ADRs alone, then attack the parser. Second reviewer: code growth, duplication and structure against `ARCHITECTURE.md` and `LEAN_CHECKLIST.md` | wave 3 | 2 × opus, xhigh | – |
| **4.5** Cross-language matrix | Each writer (C++, C, Python, C#) × each reader × type × codec × metadata, in `ctest` or `pytest` | wave 3 | sonnet, high | R2 |

`tests/golden/data/1.6.0-rc.1/` is generated after 4.4 and committed with 5.1, not before.

### Wave 5: release candidate (lead)

- **5.1** Format freeze. Golden files of rc.1. All stamps say `1.6.0-rc.1`. `check_versions.py --tag v1.6.0-rc.1`.
- **5.2** Push `ci/1.6.0-rc.1` and wait until all four workflows are green on exactly this commit.
- **5.3** Push the tag as in §5 and check the list "after the tag".

---

## 4. Version strings

Spelling in `VERSION.txt`, tag, NuGet and Unity: `1.6.0-rc.1`. Python shows the same version as `1.6.0rc1`
(PEP 440). C++ `MAJOR/MINOR/PATCH` and the file header are 1.6.0.

| Place | Today with `1.6.0-rc.1` | Change (package 0.1 unless noted) |
|---|---|---|
| `update_version.sh` | **Refused**, "Invalid version format" (*verified*) | Accept `X.Y.Z` or `X.Y.Z-rc.N` |
| `check_versions.py` | **Refused**, not X.Y.Z (*verified*) | Same pattern; one helper that gives the PEP 440 form, used by `--python` |
| `GetGitVersion.cmake` | **Fatal error** (*verified*) | Same pattern; numbers from the first three parts. Its tag search already finds rc tags and then demands an exact match (*verified*). |
| Root `CMakeLists.txt`, `project(VERSION)` | **Fatal error**, "format invalid" (*verified* with a minimal project) | Pass `MAJOR.MINOR.PATCH`; `version::STRING` keeps the suffix. The installed CMake package reports 1.6.0. |
| `python/CMakeLists.txt` | Refused, same regular expression (read, not run) | Same pattern |
| `pyproject.toml`, `tag_regex` | **Build fails** at the tag **and on every later commit**: "Can't parse version from tag" (*verified*, setuptools-scm 10.3.4) | `^v(?P<version>[0-9]+\.[0-9]+\.[0-9]+(?:-rc\.[0-9]+)?)$` gives `1.6.0rc1` at the tag and `1.6.0rc2.dev1` after it (*verified*) |
| Wheel checks in `build-and-publish.yml` (two places) | Would compare `1.6.0rc1` with `1.6.0-rc.1` and fail | Use the helper of `check_versions.py` (0.2) |
| `run_pybcsv_benchmarks.py` | Same comparison | Same helper |
| README badge | The dash breaks the URL pattern of shields.io and the regular expressions of both scripts | Write `1.6.0--rc.1` in the badge and undo it when checking |
| NuGet | `dotnet pack` makes `Bcsv.1.6.0-rc.1.nupkg`; the development form `1.6.0-rc.1-dev.<time>` also works (*verified*) | None |
| Unity `package.json` | Valid SemVer; not opened in an editor | None; 0.5 imports it once |
| `release-publish.yml` | Accepts only `X.Y.Z` | **Keep.** It is the second lock against publishing an rc. |

Between 1.0 and the tag, untagged Python builds call themselves `1.5.27.devN` while the extension reports
`1.6.0-rc.1`. That is the known behaviour of development trees (`VERSIONING.md`), not a defect.

---

## 5. CI and packaging without publishing

### What happens today

| Push | `ci.yml` | wheels, NuGet, Unity | `release-publish.yml` | `benchmark.yml` |
|---|---|---|---|---|
| branch | no | no | no | no |
| tag `v1.6.0-rc.1` | no | **no**, excluded by `!v*-*` | no | no |
| tag `v1.6.0` | no | yes, **and TestPyPI** | **publishes everything** | yes |

So pushing the rc tag today is harmless and also useless. `workflow_dispatch` needs the web page or the
API. A pull request opened by the owner in the browser would start the three packagers on every push
(their path filters match), but not `ci.yml`.

A push runs the workflow files of the pushed commit, so nothing has to be merged to master first.

### Change (package 0.2)

`ci.yml` and the three packagers get:

```yaml
on:
  push:
    branches: ['ci/**']        # ci.yml has no push trigger today
    tags:
      - 'v*.[0-9]*.[0-9]*'     # packagers only, unchanged
      - '!v*-*'                # packagers only, unchanged
      - 'v*-rc.[0-9]+'         # after the exclusion: the last match decides
```

1. **`publish-testpypi` in `build-and-publish.yml` runs on every `v*` tag.** With the new trigger it would
   upload the rc. Its condition gets `&& !contains(github.ref_name, '-')`, and so does `smoke-test`.
2. `release-publish.yml` and `upm-branch.yml` are not changed. The hub ignores the tag, no release run exists,
   so the `upm` branch does not move. An `*-upm` tag does not match `v*-rc.[0-9]+`.
3. Do not build a wrapper that calls the packagers with `workflow_call`. The called file contains a job that asks for
   `id-token: write`; GitHub refuses the whole run unless the caller grants it, even if the job would be
   skipped (*unverified*, from experience). Granting it is what we want to avoid.
4. Do not use tags such as `ci-1.6.0-3`. setuptools-scm finds every tag that contains a digit and fails
   (*verified*). Branches have no such effect.
5. win-arm64: runner `windows-11-arm` (*unverified* for this repository). PyArrow has no win_arm64
   wheel for Python 3.11, 3.12 or 3.14; NumPy, pandas and Polars have (*verified* on PyPI). `test-requires`
   needs a platform marker, and `test_parquet_conversion.py` imports PyArrow without a guard. NuGet needs
   `arch: arm64` for MSVC, a `dumpbin` path for arm64 hosts in `check_versions.py`, and the RID in four lists of
   `csharp-nuget.yml`. If the runner is not available, drop the package part, not the release.

Checklist before the first push, by the reviewer of 0.2:

- [ ] Every job with `environment:`, `id-token: write`, `packages: write` or `contents: write` is listed
      with the event that starts it. None starts for `ci/**` or `v*-rc.*`.
- [ ] The tag filter of `release-publish.yml` is byte-identical to 1.5.26.

### Running it

```bash
git push origin 1.6.0-dev:refs/heads/ci/1.6.0-w0     # repeat as -w1 ... -w4, -rc.1
git push origin 1.6.0-dev                            # the development line
git tag -a v1.6.0-rc.1 -m "BCSV 1.6.0-rc.1" <sha of the green ci run>
git push origin refs/tags/v1.6.0-rc.1
```

- **Never `git push --tags`**, although `VERSIONING.md` and `update_version.sh` print it: it sends every local tag.
- The first push also shows whether the stored token may change workflow files (scope `workflow`).
- Results without `gh`: run, job and step status are readable through the public REST API without a login if
  the repository is public; full logs need a login (*unverified*). Failing tests should therefore
  print a `::error::` line, which shows up as a public annotation. Do not take the token out of the git
  credential store for API calls; ask the owner if logs are needed.

After the tag: four runs green for the tag commit; no run of "Release Ship" or "Update UPM Branch"; artifacts
named `1.6.0rc1` / `1.6.0-rc.1`; PyPI, TestPyPI and NuGet still show 1.5.26 as newest version.

If only the tag run fails: fix, get `ci/**` green again, then move the tag, as the repository does for failed
releases. Nothing was published, so nobody holds the old one.

Suggestion for the owner (web page only): required reviewers on the environments `pypi`, `testpypi` and
`nuget`, as a third lock.

---

## 6. Benchmark gates

Baseline: `tmp/wt/baseline` (commit `43301a2`, release build, read-only). `compare_versions.py` compiles the
harness of the working tree against its `include/`, so nothing is written there as long as the cache is
elsewhere:

```bash
flock -x <repo>/tmp/bench.lock python3 benchmark/compare_versions.py \
    base=<repo>/tmp/wt/baseline WIP --storage=all \
    --rows=100000 --iterations=2 --repetitions=5 --build-cache=<repo>/tmp/bench-cache
```

The 1.5.26 report was made on a different CPU (Ryzen 9 5900X). Its absolute numbers cannot be used here.

| Gate | When | Pass |
|---|---|---|
| **B1** Existing modes | 0.4, 1.2, 1.3, 2.1, 2.2, 2.3, 3.7, final | Median per mode at most 1% slower than the baseline, read and write, beyond the *control*. A single profile above +5% is measured again with three code alignments; the average counts. |
| **B2** F4 and F6 | 2.2, 2.3, final | F4 on 950 columns: packet mode about 30% smaller, row headers about 60%; with compression at most 1% larger or slower. F6: most of the string gap to Parquet closed; no change without strings. |
| **B3** File size | 2.1, final | Without metadata no file of any profile and mode is larger than with 1.5.26. |
| **B4** Open time | 2.1, final | At most 10 µs more for 1 KiB of metadata, 25 µs for 16 KiB. These limits are for Zen 3; record the host. F10: time to open 1, 100, 1,000 and 65,535 columns, no slower than the baseline above 100 columns. |
| **B5** Conversion | 3.6, final | Fast path at least 1 GB/s or limited by the disk; memory at most 64 MiB. |
| **B6** zstd | 1.3, final | Size and speed for the levels 1, 3 and 9 against LZ4 and Parquet+ZSTD; the default level is chosen from this table. |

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
| 1 | Files stamped 1.5 with 1.6 content, readable by 1.5 without an error | D1: 1.0 bumps the version before any format change |
| 2 | 1.5 readers report a parse error instead of the version | Requirement 1; real 1.5.26 reader (0.3) in the gate of 1.0 and 2.1 |
| 3 | F4/F6 need whole packets while rows are written one by one: latency, crash safety, memory | Requirement 3; a prototype of 2.2 before the ADR is accepted, if the architect has no measurement |
| 4 | The rc uploads to TestPyPI, or a stray `v1.6.0` tag publishes everything | §5 item 1; hub unchanged; push tags by name; environment reviewers |
| 5 | The rc tag breaks all later Python builds | 0.1 must be on the branch before the tag |
| 6 | MSVC and Apple Clang failures appear only at the end | `ci/**` run after every wave |
| 7 | F7 touches about 50 files and collides with everything | 1.0 puts all enum values in first; 1.2 is the only core package on rows and codecs in wave 1 |
| 8 | Hot loops get slower through more types or a shared batch codec | B1 at each of these merges, not only at the end |
| 9 | Hostile sizes in the new sections: allocation before check, decompression bombs | One container (1.1), fuzzed before 2.1 uses it |
| 10 | F10 and F1 grow two implementations | Both use 1.1; 4.4 checks it |
| 11 | zstd missing in one channel | D4; 4.5 reads zstd files in every language |
| 12 | Benchmarks disturbed by parallel builds or heat | Exclusive lock, control column |
| 13 | Disk full with parallel worktrees | Limits in §2 |
| 14 | Unity tests are skipped in CI without a licence | Local run in 0.5, 3.3 and 5.1; otherwise state it in the rc report |

**Order at the start:** 0.1 → 0.2 → push `ci/1.6.0-w0` (risks 4, 5, 6 and the token), 0.3 at the same time
(risk 2), then 1.0 as soon as the ADRs are accepted (risk 1). Everything else in wave 0 fills the free slots:
0.4, 0.5, 0.6, 0.7.

**If something has to go,** ask the owner in this order: Unity win-arm64, win-arm64 as a whole, hints used by
the encoder (3.7), dictionary for non-string columns. F1–F10 otherwise stay in.

---

## 8. To finalise when the architecture arrives

- File names of 1.1, 2.2 and 2.3; whether 2.2 and 2.3 are one package.
- Whether 2.2 needs `writer.hpp`; if so, 2.2 starts after 2.1.
- Which row codecs carry FP16/FP8 (scope of 1.2).
- zstd vendored or fetched (files of 1.3).
- `NO_FILE_INDEX` semantics and footer for stream files (tests of 2.1).
- Whether the converter is a new tool (3.6) and where its C++ API lives.
- Final wording of B3 and B4 after F10 has a size threshold.
