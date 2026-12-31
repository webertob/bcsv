# BCSV — Test & MSVC Build Hardening Plan

**Date:** 2026-12-31  
**Status:** Draft — iteration 0 (review pending)  
**Primary branch:** `quality/test-hardening-1.6.0` (base `origin/ci/1.6.0-diag2` @ `a8a3e11`)  
**Mirror branch:** `quality/test-hardening-1.5.28` (base `origin/ci/1.5.28` @ `7a71d07`)  
**PR targets (draft):** `quality/test-hardening-1.6.0` → `ci/1.6.0-diag2`; `quality/test-hardening-1.5.28` → `ci/1.5.28`  
**Origin of findings:** Windows evaluation of 1.5.25 / 1.5.28 / 1.6.0-dev (MSVC 19.44.35228 + MSVC 19.52.37029, Intel Ultra 7 165H, 22 threads, 31.5 GB RAM, Windows 11 10.0.26300).

---

## 1. Goal and definition of done

Make the Windows build and test suite **release-grade** for the active 1.5.28 and 1.6.0 lines, and close the test-quality holes found during the Windows evaluation, without changing library semantics or stepping on active release work.

Done means:

1. **MSVC 19.44 (VS 2022 17.14, the documented minimum toolchain) builds the current trees with the default `/W4 /WX`** — including the benchmark harnesses (`bench_macro_datasets`, `bench_codec_compare`), on 1.6.0 and 1.5.28.
2. **A full Windows test run is green with no unexplained skips** (`ctest` including gtest discovery + tools + pytest; gtest itself green; zero timing flakes).
3. **Tests are deterministic and cwd/tool-path independent**: no wall-clock competition assertions; no `_popen` shell-quoting; no relative `tmp/` scratch; subprocess output decoded as UTF-8.
4. **The UTF-8 JSON sanitizer has direct unit coverage** on both branches; Windows runs the JSON control-character test instead of skipping it.
5. **All changes are mirrored to the 1.5.28 branch** (common subset), continuously merged with `origin/ci/1.6.0-diag2` and `origin/ci/1.5.28`, pushed frequently, and proposed as PRs against the two active integration branches. No direct pushes to `ci/*` or `master`, no tag changes.
6. **The release gate is documented and enforceable**: build matrix, required dependencies, skip allowlist, and a script that fails on unexpected skips.
7. **Approved by reviewers** (recorded in §10) and verified on Linux (HeavyHitter) in addition to local Windows.

Non-goals: new features, performance tuning, rewriting the benchmark methodology, C#/Unity runtime execution on Windows (no Unity runtime here), 2.0.0, changing the 1.5.25 tag or any release tag.

---

## 2. Evidence base (findings)

Measured in the Windows evaluation; full logs in `tmp/` on the evaluation machine and summarised below so the plan is self-contained. All findings were re-checked against the branch tips fetched on 2026-12-31 unless marked.

| ID | Sev | Finding | Evidence | Status on latest tips (`a8a3e11` / `7a71d07`) | Workstream |
|---|---|---|---|---|---|
| **B1** | P0 | MSVC 19.44 cannot build 1.5.28 / 1.6.0 with default `/WX`: `C4702 unreachable code` at `include/bcsv/layout.h:401` (`LayoutStatic::columnName`) when `LayoutStatic<>` is instantiated (`tests/defects_1528_test.cpp`), reported as `error C2220`. | 1.5.28 `msvc1944` exit 12; 1.6.0-dev `msvc1944` exit 12; `msvc1952` clean. | **Still present** — `layout.h:401` identical on both tips. | W1 |
| **B2** | P0 | MSVC 19.44 cannot compile `benchmark/src/bench_macro_datasets.cpp` or `bench_codec_compare.cpp`: `fatal error C1202: recursive type or function dependency context too complex` at `std::tuple<…42 types…>` (LayoutStatic / RowStatic visit instantiation). With `BCSV_WERROR=OFF` the rest of the tree builds. | 1.5.28 and 1.6.0-dev `msvc1944`; `msvc1952` clean. | **Likely still present** — re-verify after merging fresh tips (harness may have changed in rc.1); no known fix in log. | W2 |
| **B3** | P0 (hist.) | 1.6.0-dev snapshot lost the JSON UTF-8 sanitizer during a refactor (`a32e445`): `bcsvValidate --json` emitted raw `0xFF`, invalid UTF-8 JSON, while no test existed on that branch. 1.5.28 snapshot emitted valid `\ufffd`-escaped JSON. 1.5.28 Python test failed only because `run_tool` decoded stdout with the Windows locale (cp1252), turning `é` into `Ã©`. | Raw-byte probe: 1.5.28 `{"name": "\\ufffd\xc3\xa9d"…}`, 1.6.0 snapshot `{"name": "\xff\xc3\xa9d"…}`. | **Resolved upstream**: 1.6.0 tip contains `92c435e` (fix) + `ccf705b` (`encoding="utf-8"`); 1.5.28 has `e745516` + `1a37acd`. **No unit test for `jsonEscape` on either branch.** | W4 |
| **B4** | P2 (hist.) | 1.5.25 is broken with MSVC 19.52: `FixedBitsetTest.Modifiers_Reset` fails due to an MSVC 19.52 codegen defect (`Bitset::Reference::operator bool` constant-folds `true`); 1.5.25's Windows gtest is also red because its `_popen`-based tool runner mangles quoted paths. | 1.5.25 `msvc1952` gtest 917/1008; workaround `2fa1455` present in 1.5.28/1.6.0. | Not fixable in released 1.5.25 without a hotfix; 1.5.26+ fixed. Needs release-note / known-issue note. | W8 |
| **T1** | P1 | `DirectAccessTest.Perf_HeadVsSequential` and `Perf_TailVsSequential` are one-shot wall-clock assertions; they fail in isolation on every build on this laptop (3/3). Probe shows the failure is cold-file open cost: direct HEAD total 10.6 ms = open 8.6 ms + packet load 1.7 ms + 99 rows 13 µs; warm open 0.18 ms; warm direct TAIL 1.1 ms vs sequential 7.5 ms. `Perf_CentralSlice_Delta` asserts nothing. | 1.6.0 m1952 full gtest 3000/3000 passed; m1944 failed `Perf_HeadVsSequential`; isolated reruns fail all builds. | **Still present** on both tips. | W5 |
| **T2** | P1 | Tool-spawning C++ tests use `_popen("tool" -i "path" … 2>NUL")`: cmd.exe quote stripping breaks quoted paths (exit 1, "The system cannot find the path specified"). Tools were fine (manual `bcsvRepair --dry-run` exit 0). 1.5.28/1.6.0 add an extra quote wrapper (workaround). | 1.5.25 9× `UnclosedFileTest.RepairFooterMatchesSequentialAndDryRun/*` failures; fixed test in 1.5.28. | Workaround present; **no argv-based runner**. | W3 |
| **T3** | P1 | Tool lookup and scratch directories depend on the process working directory: `test_cast.cpp` searches `current_path()/bin`, `../bin`, `build/ninja-*`, writes `tmp/<suite>_<test>`; running `bcsv_gtest.exe` from repo root produced 90 bogus failures with the same binaries that pass under CTest's `WORKING_DIRECTORY=<build>/tests`. Other fixtures also use relative `tmp/`. | 1.5.25 first run: 81 `CastTest` + 9 `UnclosedFileTest` false failures. | Likely still present; needs audit on current tips. | W3 |
| **T4** | P1 | Skipped tests hide coverage: (a) `InterruptedFileTest.{Footer,MissingOrDoubledPacket}` skip for stream codecs (14 skips in 1.6.0, 12 in 1.5.28); (b) full-disk tests skipped on Windows (`no /dev/full`, Python `resource`/`/dev/full`); (c) `test_json_output_with_control_characters` skipped on Windows because of the file name; (d) old-reader tests silently skip if reference binaries are absent; (e) `pytest_parquet_tools`, `pytest_publishing_guards` skip if pybcsv/pyarrow/PyYAML absent. | 1.5.28: 13 gtest skips + 10 pytest skips. 1.6.0: 15 gtest skips + 2 CTest skips + pytest skips. | Expect same on both tips (re-verify). | W7 (a,d,e), W4 (c), W6 (b) |
| **T5** | P1 | Other timing/name problems: `LayoutSyncTest.SetColumns_DuplicatesTakeLinearTime` asserts `< 1.0 s`; `BCSVTestSuite.Performance_FlexibleVsStatic` asserts no performance (only file sizes and `time > 0`). | Source review of tests. | Present. | W5 |
| **T6** | P2 | Write-failure coverage is POSIX-only; `CsvWriter` has a portable `open(std::ostream&)` hook that is not exploited; `Writer` has no stream seam, so full-disk footer-flush checks for tools are untested on Windows. | `csv_writer.h:89`; `writer.h` only file open; `test_cli_tools.py` `_run_limited` uses `resource` (POSIX only). | Present; add portable CsvWriter test + decision/gap note for Writer/tools. | W6 |
| **P1** | P1 | No effective Windows release gate: 1.5.25 was tagged with a red Windows gtest suite (real MSVC 19.52 bug + broken harness + timing tests); 1.6.0 lost a feature fix and its test during branch divergence; skips are not audited. | Evaluation results; branch history. | Process gap. | W7, W8, §4–§5 |
| **P2** | P2 | Tag/fetch hazard: local annotated tag `v1.6.0-rc.0` (object `9fdce0a`) points to commit `ccf705b`, while `origin` has `v1.6.0-rc.0` → `32925e0`; plain `git fetch --tags` fails with "would clobber existing tag". Another session is active in this clone. | `git cat-file -p v1.6.0-rc.0`; `git ls-remote --tags origin`; fetch rejected. | Ongoing while branches are active. | §4, W8 |

Supporting facts:

- Test counts (snapshot): 1.5.25 1008 gtest; 1.5.28 1248 gtest / 1270 ctest; 1.6.0 3015 gtest / 3040 ctest. gtest wall time per build 37 s → ~400 s → ~975 s (subprocess-heavy tests).
- Performance lanes showed 1.6.0 flat/dense read median −22% vs 1.5.25 and serialize/deserialize roughly 2× faster; no perf work in this plan except ensuring the benchmark harness compiles everywhere.
- HeavyHitter is reachable over SSH (Linux x86_64, GCC 16.2.1, Clang 23.1.7, cmake, ninja, python3, jobgate; `~/ws/bcsv` exists at `master`, SSH remote to GitHub works).
- `xavier` (192.168.178.79) and `xavier2` (192.168.178.92) resolve but SSH pubkey auth was denied for the tried usernames; they are optional for ARM/Linux smoke tests once credentials are supplied.

---

## 3. Branch, merge and transparency protocol

The 1.5.28 and 1.6.0 branches are actively moving (`origin/ci/1.5.28` at `7a71d07`, `origin/ci/1.6.0-diag2` at `a8a3e11` at plan time). Our work lives on its own branches and must be re-synced frequently.

### 3.1 Branches

| Purpose | Branch | Base | PR target |
|---|---|---|---|
| Primary work | `quality/test-hardening-1.6.0` | `origin/ci/1.6.0-diag2` | `ci/1.6.0-diag2` |
| Mirror / port | `quality/test-hardening-1.5.28` | `origin/ci/1.5.28` | `ci/1.5.28` |
| Per-workstream (optional) | `quality/ws-<id>-<short>` | current primary tip | merged into primary by integrator |

- Worktrees: `tmp/worktrees/hardening-1.6.0` and `tmp/worktrees/hardening-1.5.28`. Do not switch or modify `C:/ws/bcsv` (other session active there) or existing `tmp/wt/*` worktrees.
- `git branch --unset-upstream` is done on both branches so an implicit `git push` cannot target an active `ci/*` branch. Always push explicitly:
  `git push origin quality/test-hardening-1.6.0` (and `…-1.5.28`).
- Never push to `ci/*` or `master`; never force-push; never create, move, or delete tags. Fetch with `git fetch origin --prune --no-tags <branch>` (or `--no-tags`) to avoid the tag conflict (P2).

### 3.2 Sync with active work (avoid drift)

Run at every checkpoint — at minimum **every 45 minutes of active work, before starting a task, before each push, and before opening/updating a PR**:

```bash
# primary (1.6.0)
git -C tmp/worktrees/hardening-1.6.0 fetch origin --prune --no-tags origin
git -C tmp/worktrees/hardening-1.6.0 merge --no-edit origin/ci/1.6.0-diag2
# mirror (1.5.28)
git -C tmp/worktrees/hardening-1.5.28 fetch origin --prune --no-tags origin
git -C tmp/worktrees/hardening-1.5.28 merge --no-edit origin/ci/1.5.28
```

- After each sync, re-run a quick compile/focused test on affected areas; record the result in §9 (Sync log).
- If an upstream commit already fixes one of our items, **drop our duplicate** and update the finding status in §2 instead of fighting the merge. (B3 is already in this state; check B2/T3/T4 against the merged tip before implementing.)
- Conflicts: upstream wins for release-specific content; re-apply our localized changes on top. Do not rewrite upstream history; use merge commits only (no rebase of pushed commits).
- Port flow: common commits are cherry-picked/merged from primary to mirror (`quality/test-hardening-1.5.28`), then compiled and tested there. 1.6-only tests (e.g. `tests/v16`, golden data) stay on primary. Keep the mirror branch in lockstep with the same commit order so a later PR to 1.5.28 is a small, readable diff.
- Order of merge-into-primary: integrator merges worker branches one at a time, runs focused tests after each, and syncs upstream again after the batch.

### 3.3 Commit, push, PR visibility

- Commit style: conventional prefixes (`fix(build):`, `fix(layout):`, `test(harness):`, `test:`, `docs:`), one logical change per commit, mention finding ID (e.g. `fix(layout): avoid C4702 for empty LayoutStatic (B1)`).
- Every green checkpoint is committed **and pushed immediately** to `origin/quality/…`; the plan's §9 Status log records SHA + short result. This makes work visible to the other session maintainers while they keep editing `ci/*`.
- Draft PRs are opened after this plan is accepted by reviewers:
  - `quality/test-hardening-1.6.0` → `ci/1.6.0-diag2`
  - `quality/test-hardening-1.5.28` → `ci/1.5.28`
  - Body links this plan, lists findings + status, test matrix, and explicitly says "draft while 1.6.0/1.5.28 are active; will be kept merged with the base; ready for review when the gate in §7 passes".
- Mark PR ready only after §7 passes on merged tips; do not merge. If the active branches merge to `master` first, re-target the PR to `master` (same commits).
- Update this plan's §2 status column and §9 after each merge/sync and at the end (commit + push).

---

## 4. Workstreams

Each workstream produces focused commits, evidence, and a verification summary. Worker agents get their own worktree + branch off the primary tip; the integrator merges and owns upstream syncing, pushing, and final verification.

### W1 — MSVC 19.44 `C4702` in `LayoutStatic` (P0, B1)

**Scope:** `include/bcsv/layout.h` (`LayoutStatic::columnName`, line ~401) on both branches; optionally a cold `[[noreturn]]` helper in `layout.hpp` if that is preferred for all toolsets.

**Steps**
1. Reproduce on current tip with MSVC 19.44 (`vcvars64.bat` from VS 2022) and default `BCSV_WERROR=ON`: compile `tests/defects_1528_test.cpp` (instantiates `LayoutStatic<>` in `rowsWithoutData`) → `C4702` at `layout.h:401`.
2. Replace the runtime `checkRange(index); return data_->columnName(index);` with a compile-time split so a zero-column `LayoutStatic<>` does not produce code with an unreachable `return`:
   - `if constexpr (sizeof...(ColumnTypes) == 0) { (void)index; throw std::out_of_range("LayoutStatic::columnName: Index out of range"); } else { checkRange(index); return data_->columnName(index); }`
   - Keep the message identical to the existing `columnType()` runtime overload style; ensure `<stdexcept>`/`<string>` already included.
3. Add/extend a test asserting `LayoutStatic<>::columnName(0)` throws `std::out_of_range` (same suite as `rowsWithoutData` / `layout` tests). Behavior must be unchanged.
4. Verify with MSVC 19.44 **and** 19.52: configure Release `/WX`, build `bcsv_gtest` (plus `bcsv` interface consumers) clean; run full gtest.
5. Cherry-pick to `quality/test-hardening-1.5.28`, repeat the 19.44 + 19.52 build/gtest check.

**Acceptance:** `/W4 /WX` build of all tests succeeds on MSVC 19.44 and 19.52 on both branches; no API/behavior change; targeted + full gtest pass; commit message references B1.

**Parallel:** independent; 30–45 min.

---

### W2 — MSVC 19.44 `C1202` in benchmark harnesses (P0, B2)

**Scope:** `benchmark/src/bench_macro_datasets.cpp`, `benchmark/src/bench_codec_compare.cpp` and the headers they pull in, on both branches (1.6.0 current refactored harness with `bench_round_trip.hpp` / `bench_static_layouts.hpp`; 1.5.28 legacy harness). Split as W2a (1.6.0) and W2b (1.5.28) if the implementations diverge too much; one worker may do both sequentially.

**Steps**
1. Re-check on merged current tip; reproduce:
   - `cl` from VS 2022 (19.44), Release, `BCSV_WERROR=OFF` if needed: `bench_macro_datasets.cpp` and `bench_codec_compare.cpp` fail `fatal error C1202` at `std::tuple<bool,bool,…,uint64_t>::tuple(...)` (42-element static layout: `measurement_campaign` / `mixed_generic` etc.).
   - Identify the exact instantiation chain: `LayoutStatic<Ts…>` (in `include/bcsv/layout.h:362` `using ColTypes = std::tuple<ColumnTypes...>`), `RowStatic` defaulted tuple copy, and the benchmark dispatch (`toStaticPool`, codec mode template operators). Use `/Bt+`/`/d1template...` or bisect by compiling a reduced TU to find the depth hotspot.
2. Fix the harness (and only generic header code if a tiny change clearly helps both branches) so MSVC 19.44 stays under the template-recursion limit while preserving the measured semantics and JSON output:
   - Preferred: split the per-profile / per-codec static-layout benchmark instantiations into several `.cpp` translation units (table-driven dispatch over a small registry, one TU per profile group or per codec family), so no TU instantiates all 42-column layouts × all codecs.
   - Alternative: reduce tuple nesting in the harness binding (`RowStatic` construction/copy) or replace the 42-column `std::tuple` copy in benchmark helpers with direct per-cell initialization; verify this does not change serialized bytes/timings.
   - Do **not** silently drop profiles/codecs or gate features behind `_MSC_VER` in a way that changes results; if a toolset-specific reduction is unavoidable, document it explicitly and keep the same output schema (ask reviewers first).
3. Keep CLI, `--list`, JSON schema and result identities unchanged; compare JSON keys/labels before/after on MSVC 19.52 and 19.44.
4. Acceptance checks on MSVC 19.44 and 19.52:
   - `cmake --build <build> --target bench_macro_datasets bench_codec_compare bench_gate_workloads` succeeds with `/WX`.
   - `bench_macro_datasets --rows=10000 --profile=mixed_generic --storage=all --codec=all --quiet --output=…` runs and validates rows; `--profile=measurement_campaign --storage=static --codec=all` runs (if feasible time).
   - `bench_codec_compare --rows=1000 --profile=mixed_generic --storage=both --json=…` runs.
5. Mirror the needed fix to 1.5.28 (`quality/test-hardening-1.5.28`), verifying the legacy harness's own targets compile under 19.44.

**Acceptance:** both benchmark executables compile/link under MSVC 19.44 with default `/WX` on both branches; smoke runs validate; no schema/semantics change; commit references B2.

**Parallel:** W2a/W2b can run in two worktrees but compile tests must be staggered (2 local `cl` processes max, see §5).

---

### W3 — Deterministic, cwd-independent test process harness (P1, T2, T3)

**Scope:** `tests/test_temp_utils.h`, `tests/unclosed_file_test.cpp`, `tests/repair_test.cpp`, `tests/test_cast.cpp`, and any other gtest that spawns tools or uses relative paths; `tests/CMakeLists.txt` (`BCSV_TOOL_DIR` already defined for gtest on 1.6.0 — confirm/port to 1.5.28).

**Steps**
1. Audit all `current_path()`, relative `"tmp/"`, `_popen`/`popen`, `system`, `executableDir` usages in `tests/` (1.6.0 also has `tests/v16/*` using `BCSV_TOOL_DIR`; 1.5.28 older fixtures). List them in the commit message/PR.
2. Add to `test_temp_utils.h` (shared by both branches):
   - `tool_path(const char* name)` — from `BCSV_TOOL_DIR` if defined, else directory of the test executable (`GetModuleFileNameA`/`/proc/self/exe`/`_NSGetExecutablePath`); returns empty path on failure so tests fail loudly with the expected path.
   - `run_tool(tool, args)` — **argv-based**, no shell: Windows `CreateProcessW` (proper argument quoting via `CommandLineToArgvW` inverse rules) with stdout/stderr redirected to temp files and wait; POSIX `fork`+`execv`/`posix_spawn` with temp files; returns `{exit_code, stdout, stderr}`. No `_popen` quoting rules anywhere.
   - Ensure `ScopedTempDir` already lives here and is used for all scratch (unique per process; safe for parallel CTest).
3. Replace `runTool` in `unclosed_file_test.cpp` and `repair_test.cpp` (and any `run_cast`/tool invocation in `test_cast.cpp` or v16 tests that still use shell or cwd-relative lookup) with the shared helper; remove the cmd.exe extra-quote workaround.
4. `test_cast.cpp`: drop `findCastBin()` path guessing; use `tool_path("bcsvCast")`; move its `tmp/<suite>_<test>` scratch to `ScopedTempDir`. Port the related fixture install/uninstall helpers only where they belong.
5. Include `stdout`/`stderr` tail in every tool assertion message (GTest `<< run.stdout << run.stderr`).
6. Verification:
   - From `C:\…\<build>\tests`, `C:\…\<build>`, and the repo root run:
     `bin\bcsv_gtest.exe --gtest_filter="CastTest.*:PacketCodecs/*:RepairTest.*"` → all pass and no `tmp/` created in cwd.
   - Run the full `bcsv_gtest` from `<build>/tests` (canonical CTest cwd) and from repo root once (or a representative subset if full is too slow) — all pass.
   - On Linux via HeavyHitter: build + run the same filters + full gtest (POSIX path of the runner).
7. Port to 1.5.28 and verify the same three-cwd matrix.

**Acceptance:** zero shell-based tool spawning in gtest; zero cwd-dependent tool lookup/scratch; same test set passes from all cwds; both branches; commit references T2/T3.

**Parallel:** independent of W1/W2/W5. Slight overlap with W7 in `unclosed_file_test.cpp` — integrator merges W3 before W7 (or W7 worker rebases onto W3).

---

### W4 — UTF-8 JSON unit coverage and Python subprocess hygiene (P1, B3, T4c)

**Scope:** `src/shared/json_escape.h`, new `tests/json_escape_test.cpp` (+ `tests/CMakeLists.txt` TEST_SOURCES on both branches), `tests/integration/helpers.py`, `tests/integration/test_cli_tools.py`, and other Python files that decode tool/compiler output (`benchmark/compare_versions.py`, `benchmark/lib/*.py`, `python/tests`, `tests/integration/*`).

**Steps**
1. Confirm on the merged tips: `json_escape.h` on both branches contains `isUtf8` + the `\\ufffd` sanitizer (1.6.0 has it again via `92c435e`; 1.5.28 via `e745516`). If any branch merge drops it again, restore as part of this workstream and note it.
2. Add a table-driven gtest for `bcsv_shared::jsonEscape` (no CLI, no files, runs everywhere):
   - ASCII, `"` and `\` escapes, `\n\r\t`, control chars `0x00`–`0x1F` (e.g. `\x01`, `\x1f` → `\u0001`, `\u001f`; NUL in `std::string` → `\u0000`).
   - Valid UTF-8: 2-byte (`é` C3 A9), 3-byte (e.g. `€` E2 82 AC), 4-byte (`😀` F0 9F 98 80) passed through unchanged.
   - Invalid: single `\xff`, mixed `\xff\xc3\xa9d` → `\\ufffd\xc3\xa9d` (literal backslash-u f f f d followed by raw UTF-8 for é), truncated `ab\xe2\x82` → `ab\ufffd\ufffd`, overlong lead `\xc0\xaf` (each byte U+FFFD), surrogate `\xed\xa0\x80` (per byte), >U+10FFFF `\xf4\x90\x80\x80` (per byte), stray continuation `\x80`.
   - Assert the result is valid UTF-8 (parse with a small validator or reuse `isUtf8` if exported/testable) and exact expected content (without surrounding quotes; `jsonEscape` contract).
   - Add file to `TEST_SOURCES` on both branches (1.5.28 list is explicit; 1.6.0 has explicit list + glob `v16/`; adding at top-level works for both).
3. Enable `test_json_output_with_control_characters` on Windows: keep a legal Windows filename, put control chars + quotes in CSV column names (works on Windows), assert parsed JSON names/paths from `bcsvValidate --json`, `bcsv2csv --benchmark --json`, `bcsvRepair --dry-run --json`. Keep a Windows-only assertion that backslashes in paths are escaped correctly (JSON decodes to the exact Windows path). Remove/adjust the blanket `skipif(os.name == "nt", ...)` for this test only.
4. Audit Python `subprocess.run(..., text=True)` against tool output/JSON and compiler output; pass `encoding="utf-8"` (and `errors` where appropriate). At minimum: `tests/integration/helpers.py` (already fixed upstream — confirm), `benchmark/compare_versions.py`, `benchmark/run.py`, `benchmark/lib/runner.py`, `benchmark/gates.py` (check if they parse JSON only; still set encoding). Add a grep-based CI/check note? Do not break existing behavior for ASCII.
5. Add an integration assertion (in the existing UTF-8 test) that raw stdout bytes of `bcsvValidate --json` for invalid names decode as UTF-8 (`stdout` bytes via `subprocess.run(capture_output=True)`); ensures the Python decode cannot mask a regression again.
6. Port to 1.5.28; run `python -m pytest tests/integration/test_cli_tools.py -k "json_output"` on Windows and Linux.

**Acceptance:** new gtest passes on MSVC 19.44/19.52 and Linux gcc/clang; Windows runs both JSON tests (no NT skip for control chars); no locale-decoded tool output; commit references B3/T4c.

**Parallel:** independent; small.

---

### W5 — Replace wall-clock assertions with deterministic tests (P1, T1, T5)

**Scope:** `tests/direct_access_test.cpp`, `tests/layout_sync_test.cpp`, `tests/bcsv_comprehensive_test.cpp` (and any other chrono assertion found by audit). Do not add library/public API merely for tests.

**Steps**
1. Audit all `high_resolution_clock`/`steady_clock` uses in tests; classify as assertion vs informational print. List in commit message.
2. **DirectAccessTest**
   - Replace `Perf_HeadVsSequential` and `Perf_TailVsSequential` with deterministic locality tests:
     - Write a multi-packet file (e.g. `TOTAL=50000`, 64 KB packets, ~0.6 MB; footer index has ≥3 packets).
     - Corrupt a middle packet's payload/checksum bytes (keep header/footer intact) so reading that packet would throw.
     - Open `ReaderDirectAccess<Layout>` (footer valid) → `read(0..99)` and `read(TOTAL-100..TOTAL-1)` succeed with validated values; reading a row in the corrupted middle packet throws/fails; sequential `Reader` over the whole file fails at the damaged packet. This proves head/tail direct reads do not decode unrelated packets and is independent of CPU/disk speed.
     - Also keep a correctness check that `rowCount()`/`fileFooter()` are intact.
   - Rename/convert `Perf_CentralSlice_Delta`: add real row validation for every row in `[35%, 65%)` on a Delta packet file; add a locality assertion (corrupt outside slice) or drop the "Perf_" name if only correctness — name `CentralSlice_Delta_ReadsCorrectRows`.
   - Timing measurements remain in `benchmark/src/bench_direct_access.cpp` (`BM_DirectAccess_Head/Tail`, `BM_Sequential_ReadNext`); no gate on absolute times.
3. **LayoutSyncTest.SetColumns_DuplicatesTakeLinearTime** — keep the correctness checks for 12 000 duplicate names (all unique, valid). Replace the fixed `EXPECT_LT(build(...), 1.0)` with a self-normalising scaling check:
   - measure best-of-3 time for N=2 000 and N=12 000 on the same machine in the same test; assert `T(12 000) <= 12 * T(2 000) * margin` where `margin` makes the cut clearly exclude the historical O(N²) behaviour (6× size ⇒ quadratic ≈36×; choose threshold 20×, i.e. `EXPECT_LE(T_large, 20 * T_small)`), with a floor to avoid timer granularity (`std::max(T_small, 50 µs)`).
   - Keep test comment explaining the regression it guards; no absolute seconds.
4. **BCSVTestSuite.Performance_FlexibleVsStatic** — rename to `FlexibleAndStaticFilesHaveSameLayout` (or `StaticAndFlexibleFileSizeMatches`) since the test only asserts equal file sizes and `time > 0`; move any performance claim to `benchmark/benchmark` docs. Update any references/filters.
5. Re-run the affected tests 10× in isolation on both toolsets; full gtest green.
6. Port to 1.5.28.

**Acceptance:** no wall-clock comparison without normalisation in gtest; isolated reruns 10/10 pass; both branches; commit references T1/T5.

**Parallel:** independent (tests files disjoint from W3/W4).

---

### W6 — Portable write-failure coverage and Windows gap decision (P2/P1, T4b, T6)

**Scope:** new unit test for `CsvWriter` failing-stream behaviour; spike for `Writer`/tool full-disk coverage on Windows; documentation of remaining gap.

**Steps**
1. **CsvWriter (portable, no API change):** exploit existing `CsvWriter::open(std::ostream&, bool)` with a custom `std::streambuf` that throws/returns short writes after N bytes (override `xsputn`/`overflow` to set badbit or throw). Write enough rows to exceed N; assert the documented failure behaviour on `writeRow()`/`close()` (check `csv_writer.hpp`: `close()` throws when output is lost; `flush()`/`writeRow()` failure semantics — encode exactly what the header promises). Add as `tests/csv_writer_fail_test.cpp` (or into `csv_reader_writer_test.cpp`; new file cleaner) + `TEST_SOURCES` both branches; run Windows + Linux.
2. **Writer/tools full-disk spike (time-boxed 1 h):**
   - Candidate A: Windows named-pipe output path (`\\.\pipe\…`) with a reader that closes after N bytes, for `bcsv2csv`/`bcsvHead` direct file output. Verify whether the tool opens and writes it and fails cleanly on broken pipe; if works, add a Python integration test (Windows) exercising `bcsv2csv` → pipe failure exit != 0 (covers tool stream error propagation).
   - Candidate B (if A is impractical): unit test `Writer` finalisation failure by introducing a **test-only** failure-injection seam only if maintainers approve; otherwise do not add production hooks.
   - If neither is clean: document in `tests/README.md` (or `docs/RELEASE_GATE.md`) that full-disk simulation for `Writer`/`bcsvRepair` file output remains POSIX-only (`/dev/full` + `RLIMIT_FSIZE`), and keep the POSIX tests in the Linux gate. Record the decision + rationale in this plan (Status log).
3. Make existing Windows skips explicit and intentional: keep `skip reason` strings precise (`POSIX rlimit`/`no /dev/full`); include them in the gate allowlist with reasons (W7).
4. Port unit test to 1.5.28.

**Acceptance:** portable CsvWriter failure test passes on Windows and Linux; either a working Windows tool/Writer failure test exists, or the gap is documented and listed; no silent skips.

**Parallel:** independent.

---

### W7 — Zero-skip parameterization, old-reader strictness, release-gate + skip audit (P1/P2, T4, P1)

**Scope:** `tests/unclosed_file_test.cpp` (split parameterization), `tests/v16/old_reader_test.cpp` / `tests/compat` (strict mode), new `scripts/check_test_skips.py` + `docs/RELEASE_GATE.md` (or section in `tests/README.md`), optional CI workflow proposal.

**Steps**
1. **Split `InterruptedFileTest`:** create two parameterized suites with disjoint parameter lists:
   - `PacketInterruptedFileTest` (packet codecs: `Footer`, `MissingOrDoubledPacket`, `ZeroBytesAtTheEnd`, `CutAnywhere`, `ChangedByteAnywhere`, `DamagedLastUnit`, `Tools`, …);
   - `StreamInterruptedFileTest` (stream codecs: only tests that apply; no footer/packet-index tests).
   Keep every existing test case count equivalent where meaningful, remove `if (isStream()) GTEST_SKIP()` inside packet-only tests. Result: **zero gtest skips** in a full run (on both branches; account for any other skips found: audit `GTEST_SKIP()` in `tests/`).
   - Also check `UnclosedFileTest` (all codecs) for any skips introduced in newer commits.
2. **Old readers:** ensure `old_reader_test` cannot silently pass without reference readers. Add CMake option `BCSV_REQUIRE_OLD_READERS` (default OFF to keep developer builds working, ON in release gate) that turns the skip into an explicit test failure (or configure error) when `bcsv_old_*` binaries are missing; document that the gate must have release tags fetched and the `tests/compat` targets built. Verify it passes on 1.6.0 (old readers 1.5.0/1.5.26/1.5.27 exist locally).
3. **Gate script `scripts/check_test_skips.py`:**
   - Inputs: CTest JUnit XML (`ctest --output-junit`) and gtest/xml or console logs from a gate run; CLI args for allowlist file / `--require-no-skips`.
   - Checked-in `tests/known_skips.txt` (or inline allowlist) with entries `test-name: reason`; fail (exit 1) on any failed test or any skipped test not in the allowlist; fail on missing required suites (parquet/publishing) when `--strict` (release gate).
   - Parse gtest `[  SKIPPED ] N tests` and CTest JUnit `<skipped>`; print a table and summary.
   - Unit-test the script (simple pytest in `benchmark/tests` or `tests/integration`) maybe optional; at least self-test with the logs we have.
4. **`docs/RELEASE_GATE.md`** (new) or `tests/README.md` section:
   - Required configuration per platform: Linux (GCC/Clang, HeavyHitter), Windows MSVC 19.44 (VS 2022 17.14), Windows MSVC 19.52 (VS 2026 18.12); Release `/WX`; full `BUILD_TESTS/TOOLS/BENCHMARKS` involving benchmark target compile; Python extra deps (`pytest`, `pyarrow`, `pandas`, `numpy`, `pyyaml`, built `pybcsv`).
   - Exact commands to configure/build/run (including `ctest --output-junit`, `python scripts/check_test_skips.py …`), the skip allowlist policy, and the requirement "zero failures, zero unexplained skips".
   - Note that 1.5.25 is superseded for MSVC 19.52 and Windows gtest (link to W8 note).
   - Optionally propose a CI workflow update (Windows matrix for both MSVC toolsets + skip audit) as a separate commit/PR; do not disrupt active diagnostic workflows while branches are moving — coordinate with maintainers via PR description.
5. Port: apply the split + gate script + docs to 1.5.28 (old_reader part only exists on 1.6.0; gate script shared). Verify full gtest zero skips on both branches.

**Acceptance:** `bcsv_gtest` full run reports `0 skipped` on MSVC 19.44 + 19.52 for 1.6.0 (and 1.5.28); `ctest` has no unexpected skips with gate dependencies installed; `check_test_skips.py` fails if a skip is injected (test with a synthetic log); docs committed; commit references T4/P1.

**Dependencies:** W3 (merging order: W3 first) because both edit `unclosed_file_test.cpp`. Can start after W3 merges or work in a sibling worktree with integrator conflict resolution.

---

### W8 — Release/process notes: 1.5.25 known issues, tag/label hygiene (P2, B4, P2)

**Scope:** documentation only; no release tags touched.

**Steps**
1. Add `docs/KNOWN_ISSUES_1.5.25.md` (or a "Known issues" section in the plan/PR description if reviewers prefer not to add a history doc): 1.5.25 is incompatible with MSVC 19.52 (bitset miscompile; fixed in 1.5.26+), its Windows gtest suite is red due to the `_popen` quoting bug and timing assertions (fixed tests in 1.5.28+), and users should use 1.5.27/1.5.28. Mention the 1.6.0 wire-format gate.
2. Document tag hygiene in `docs/RELEASE_GATE.md`: tags belong to the release manager; use `git fetch origin --prune --no-tags <branch>` while branches are active; do not force-update local tags; record that local `v1.6.0-rc.0` differs from `origin/v1.6.0-rc.0` (local `9fdce0a` → `ccf705b`, origin `162b841` → `32925e0`) and notify maintainers rather than fixing it ourselves.
3. No code changes.

**Acceptance:** reviewers accept wording; no tag operations performed.

---

## 5. Execution plan, parallel streams and resources

### 5.1 Waves

| Wave | Content | Owner | Parallel with |
|---|---|---|---|
| 0 | Branch creation, plan draft, review iterations, push, draft PRs | integrator | — |
| 1 | W1 (layout C4702), W3 (test harness), W4 (UTF-8 JSON/Python), W5 (timing tests), W2 (benchmark C1202, long pole) | worker agents in separate worktrees | all independent (W3 before W7; W2a/W2b stagger compiles) |
| 2 | W6 (CsvWriter/gap), W7 (skip split + gate) | worker agents; W7 after W3 merges | W6 parallel with W7 |
| 3 | Merge streams into primary, port common commits to 1.5.28, full matrix local + HeavyHitter, update docs/plan §2/§9, final PRs | integrator | — |

Estimated worker time: W1 30–45 min; W2 2–3 h (longest); W3 1.5 h; W4 45–60 min; W5 1–1.5 h; W6 45–90 min; W7 1–1.5 h. Wall-clock with 4–5 parallel workers: ~3–4 h + integration/verification.

### 5.2 Worker agent contract

Each worker gets:
- Its own git worktree under `tmp/worktrees/ws-<id>` on a branch `quality/ws-<id>-1.6.0` created from the current primary tip; write only inside its worktree; old worktrees under `tmp/wt` are off-limits.
- The finding IDs, files, step list, and acceptance checks from its workstream above.
- Local Windows build instructions (appendix A) and permission to build with `/W4 /WX` for focused targets; heavy full builds only through the integrator (avoid multiple simultaneous MSVC builds on the 22-thread / 31 GB laptop; at most 2 `cl` jobs, `-j 6` each).
- Requirement: **commit locally on its branch after each green checkpoint**, report commit SHA + test evidence in its final message; do not push (integrator pushes worker branches or merges them to primary and pushes primary so only reviewed commits reach origin). (Optional: integrator pushes worker branches when useful for visibility.)
- Do not edit `tmp/`, tags, `ci/*` branches, `master`, or files outside the workstream scope without asking.

Integrator (me):
- Owns upstream sync (§3.2), merges worker branches, resolves conflicts, runs the full verification matrix, pushes primary + mirror branches after every merge/sync.
- Runs the plan's review loop and keeps §2/§9/§10 current.
- At the end opens/updates PRs and reports the final matrix.

### 5.3 Support machines

- **Local laptop (Windows 11, MSVC 19.44 + 19.52):** all Windows builds/tests. Serialize heavy builds: one full build at a time; limit `-j 8`; reuse FetchContent sources from `C:\ws\bcsv\build\ninja-msvc-release\_deps\{googletest-src,googlebenchmark-src}` to avoid network.
- **HeavyHitter (Linux x86_64, GCC 16.2.1 / Clang 23.1.7, jobgate):** Linux verification (full build + ctest for gcc and clang on both branches, `/dev/full` tests, installed package test). Procedure: push branch → on HeavyHitter clone/fetch `origin` (remote `git@github.com:webertob/bcsv.git` works), use `jobgate run --mem 8G --cpus 8 -- <cmake/ctest>`; fetch result logs back with `scp`; clean up. Must follow `workstation-jobs` skill: declare mem/cpus, no jobgate on the laptop.
- **xavier / xavier2 (ARM/Linux nodes at 192.168.178.79 / .92):** network resolves, SSH public-key auth denied for tested users. Ask the user for the username/key; if supplied, use for ARM smoke build + gtest (secondary, non-blocking). Never block the plan on them.
- **GitHub:** `gh` 2.104.0 authenticated as `webertob`; draft PR creation from pushed branches.

---

## 6. Verification matrix (per accepted change set)

| Platform | Compiler / config | Build | Tests |
|---|---|---|---|
| Windows 11 local | MSVC 19.44.35228 (VS 2022 17.14), Release, `/W4 /WX` | all targets: library, tools, tests, benchmarks, examples, `bcsv_gtest`, `test_*` | `bcsv_gtest` full; ctest non-gtest + pytest integration (pytest, pyarrow installed); filter matrix for cwd independence; perf tests 10× |
| Windows 11 local | MSVC 19.52.37029 (VS 2026 18.12), Release, `/W4 /WX` | all targets | same as above |
| Linux HeavyHitter | GCC 16.2.1 and Clang 23.1.7, Release `/Werror` (project default) | all targets incl. benchmarks | `ctest --output-junit` full (incl. `/dev/full`, installed package), skip audit |
| Linux HeavyHitter | Debug or sanitizer if time permits (optional) | `bcsv_gtest` | focused |

Run on **both** branches: `quality/test-hardening-1.6.0` and mirror `quality/test-hardening-1.5.28` (where tests exist; 1.5.28 lacks v16/golden suites). Capture logs into `tmp/results/` on the laptop and summarise in §9.

Skip audit requirement: after W4/W7, Windows full gtest = 0 skips; CTest skips only allowed list (ideally none when pyarrow/pyyaml/pybcsv built); release gate script must return 0 and fail on a synthetic unexpected skip.

---

## 7. Release-gate checklist (definition of release-ready for this work)

- [ ] Probe findings re-checked on freshly merged `origin/ci/1.6.0-diag2` and `origin/ci/1.5.28`; §2 statuses updated.
- [ ] W1–W8 complete/accepted; worker branches merged; mirror 1.5.28 branch contains common fixes.
- [ ] MSVC 19.44 and 19.52 Release `/W4 /WX` builds of **all** targets pass on both branches (including `bench_macro_datasets` + `bench_codec_compare`).
- [ ] `bcsv_gtest` full: 0 failed, 0 skipped on both branches/toolsets; cwd-independence matrix passes.
- [ ] CTest (all non-gtest entries) + Python integration: 0 failed, unexpected skips 0 (with required extras installed); `/dev/full`/rlimit tests pass on Linux; gate script `check_test_skips.py` passes and rejects injected skips.
- [ ] Linux GCC/Clang full build + ctest on HeavyHitter passes (or known pre-existing failures documented).
- [ ] Timing tests stable (10/10), no unnormalised wall-clock assertions remain in gtest.
- [ ] Plan §2/§9/§10 updated; PR descriptions updated; branches pushed; no tags/ci branches modified.
- [ ] Reviewers accepted the final plan and the resulting diff (review log below).

---

## 8. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| Upstream `ci/1.5.28` / `ci/1.6.0-diag2` move frequently (even during this plan) | merge conflicts, stale fixes | sync cadence §3.2; re-check findings before work; merge before every push; small upstream-first resolution; drop duplicates. |
| Another session uses the same local clone (`C:/ws/bcsv`) and local tags; `git fetch --tags` conflicts | clobbering tags, branch confusion | never switch main checkout; own worktrees; `--no-tags`; never modify tags; report tag mismatch. |
| C1202 benchmark fix balloons (deep template refactor) | slips W2, blocks full `/WX` build | time-box investigation; split harness TUs table-driven; preserve JSON schema; if harness rewrite becomes large, isolate into its own PR/commit series and coordinate with benchmark owners; fallback: minimal per-profile TUs. |
| C4702 fix changes empty-`LayoutStatic` semantics/messages | behavior/test regressions | compile-time branch only; match existing exception type/message; tests for `LayoutStatic<>`; full gtest. |
| Local MSVC builds saturate laptop / time out | slow workers, flaky timing tests | serialize heavy builds with integrity lock; `-j 8`; use focused target builds in workers; HeavyHitter for Linux only; timing tests made deterministic so load does not matter. |
| HeavyHitter unreachable (off LAN) | no cross-platform verification | test once per session; retry only via user WireGuard prompt; local clang/gcc unavailable natively — fallback document Linux verification as pending. |
| xavier credentials unavailable | no ARM smoke | optional; ask user; not blocking. |
| W3/W7 both edit `unclosed_file_test.cpp` | merge conflicts | integrator merges W3 first; W7 rebases its branch on merged primary; coordinate hunk ownership. |
| Portable write-failure hook adds production test code | API/ship cleanliness | prefer existing `CsvWriter::open(std::ostream&)`; no production hooks without reviewer + maintainer approval; otherwise document gap. |
| Release gate script changes CI unexpectedly | interference with active branches | gate script + docs first; CI workflow change separate, optional, clearly flagged in PR; coordinate before marking PR ready. |
| Performance regression from test-only changes | benchmark claims | changes are test/build-only except a compile-time `if constexpr` in `layout.h`; run smoke benchmarks / compare_versions if library touched; rebuild perf report only if asked. |

---

## 9. Status / sync log

| Time (local) | Event | Upstream tips merged / SHAs | Result |
|---|---|---|---|
| 2026-12-31 | Plan drafted; branches created from fresh tips; `git fetch origin --prune --no-tags origin` verified availability | 1.6.0 `a8a3e11`; 1.5.28 `7a71d07` | Draft commit pushed; awaiting review |

(Filled in during execution: every sync, merge, push, gate result with SHA.)

---

## 10. Review log

| Iteration | Reviewer(s) | Verdict | Key findings / required changes | Disposition |
|---|---|---|---|---|
| 0 | pending | — | — | — |

(Reviewers: independent subagent reviews covering (a) build/MSVC/library correctness, (b) test design/QA/release gate, (c) process/branch/PR/parallel execution. At least two iterations until all accept.)

---

## Appendix A — Local Windows build/test commands (for workers)

Use VS 2022 `vcvars64.bat` for MSVC 19.44 and VS 2026 `vcvars64.bat` for MSVC 19.52; Ninja from VS 2022; reuse local FetchContent sources:

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S <worktree> -B <worktree>\build\msvc1944 -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
  -DCMAKE_MAKE_PROGRAM="C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="C:\ws\bcsv\build\ninja-msvc-release\_deps\googletest-src" ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="C:\ws\bcsv\build\ninja-msvc-release\_deps\googlebenchmark-src" ^
  -DPython3_EXECUTABLE="C:\Users\weber\AppData\Local\Programs\Python\Python313\python.exe"
cmake --build <worktree>\build\msvc1944 --target bcsv_gtest bench_macro_datasets bench_codec_compare --parallel 8
```

- For MSVC 19.44 with `/WX` currently failing on B1/B2, set `-DBCSV_WERROR=OFF` only for diagnosis, never as final state.
- Run gtest from `<build>` (canonical CTest cwd is `<build>/tests`); `ctest --test-dir <build> --output-on-failure --timeout 600`.
- Python integration: `python -m pip install pytest pyarrow pyyaml` (already available; pybcsv optional for parquet).
- Do not run more than 2 concurrent MSVC compile jobs across worktrees; prefer `--parallel 8`.
- HeavyHitter: `ssh HeavyHitter 'bash -c "cd ~/ws/... && ~/.local/bin/jobgate run --mem 8G --cpus 8 -- <cmd>"'`; sync via pushed origin branch.

## Appendix B — Objects for change

| File | Workstream |
|---|---|
| `include/bcsv/layout.h` (+ test) | W1 |
| `benchmark/src/bench_macro_datasets.cpp`, `benchmark_codec_compare.cpp`, `bench_static_layouts.hpp`, new harness TU(s) | W2 |
| `tests/test_temp_utils.h`, `tests/unclosed_file_test.cpp`, `tests/repair_test.cpp`, `tests/test_cast.cpp`, `tests/CMakeLists.txt` | W3, W7 |
| `src/shared/json_escape.h`, `tests/json_escape_test.cpp`, `tests/integration/helpers.py`, `tests/integration/test_cli_tools.py`, `benchmark/**/*.py`, `python/tests/**` | W4 |
| `tests/direct_access_test.cpp`, `tests/layout_sync_test.cpp`, `tests/bcsv_comprehensive_test.cpp` | W5 |
| `tests/csv_writer_fail_test.cpp` (new), `tests/CMakeLists.txt`, docs | W6 |
| new `scripts/check_test_skips.py`, `docs/RELEASE_GATE.md` (or `tests/README.md`), `tests/known_skips.txt` | W7, W8 |
| `docs/KNOWN_ISSUES_1.5.25.md` | W8 |
