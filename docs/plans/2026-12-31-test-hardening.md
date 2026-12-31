# BCSV — Test & MSVC Build Hardening Plan

**Date:** 2026-12-31
**Status:** **Approved** — review round 3 complete: all three reviewers ACCEPT (iteration 2 accepted)
**Primary branch:** `quality/test-hardening-1.6.0` (base `origin/ci/1.6.0-diag2` @ `a8a3e11`) — pushed at `7ce5660`, tracks `origin/quality/test-hardening-1.6.0`
**Mirror branch:** `quality/test-hardening-1.5.28` (base `origin/ci/1.5.28` @ `7a71d07`) — pushed at `a8dbbe5`, tracks `origin/quality/test-hardening-1.5.28`
**PR targets (provisional):** `quality/test-hardening-1.6.0` → `ci/1.6.0-diag2`; `quality/test-hardening-1.5.28` → `ci/1.5.28`. **Final target is `master`** per `CONTRIBUTING.md`; `ci/*` PRs are interim while those branches are active and require maintainer confirmation that PRs into `ci/*` are wanted and that those branches will be merged forward (see §3.1).
**Origin of findings:** Windows evaluation of 1.5.25 / 1.5.28 / 1.6.0-dev (MSVC 19.44.35228 + MSVC 19.52.37029, Intel Ultra 7 165H, 22 threads, 31.5 GB RAM, Windows 11 10.0.26300).

---

## 1. Goal and definition of done

Make the Windows build and test suite **release-grade** for the active 1.5.28 and 1.6.0 lines, and close the test-quality holes found during the Windows evaluation, without changing library semantics or stepping on active release work.

Done means:

1. **MSVC 19.44 (VS 2022 17.14, the documented minimum toolchain) builds the current trees with the default `/W4 /WX`** — all targets including the benchmark harnesses (`bench_macro_datasets`, `bench_codec_compare`), on 1.6.0 and 1.5.28.
2. **A full Windows test run is green with no unexplained skips**: `bcsv_gtest` 0 failed and 0 unexpected skips (only checked-in, platform/config-keyed allowlist entries), CTest 0 failed (`--no-tests=error`), pytest JUnit 0 failed and 0 unexpected skips, zero timing flakes.
3. **Tests are deterministic and cwd/tool-path independent**: no wall-clock competition assertions; no `_popen`/`std::system` shell quoting; no relative `tmp/`/`bcsv_test_files/` scratch; subprocess output decoded as UTF-8.
4. **The UTF-8 JSON sanitizer has direct unit coverage** on both branches; Windows runs the JSON control-character test instead of skipping it.
5. **All changes are mirrored to the 1.5.28 branch** (common subset), continuously merged with `origin/ci/1.6.0-diag2` and `origin/ci/1.5.28`, pushed frequently, and proposed as PRs against the active integration branches then carried to `master` when they land (or re-targeted if `ci/*` disappears) — with maintainer confirmation of the PR base. No direct pushes to `ci/*` or `master`, no tag changes.
6. **The release gate is documented and enforceable**: build matrix, required dependencies, skip allowlist, per-platform expected test counts, and a self-tested script that fails on unexpected skips, deselection, missing suites and stale allowlist entries.
7. **Approved by reviewers** (recorded in §10) and verified on Linux (HeavyHitter) in addition to local Windows.

Non-goals: new features, performance tuning, rewriting benchmark methodology, C#/Unity runtime execution on Windows (no Unity runtime here), 2.0.0, changing the 1.5.25 tag or any release tag.

---

## 2. Evidence base (findings)

Measured in the Windows evaluation (logs in `tmp/` on the evaluation machine; key facts repeated here so the plan is self-contained) and re-checked against the branch tips fetched on 2026-12-31, plus round-1 reviewer probes. Upstream moved several times during the review session.

| ID | Sev | Finding | Evidence | Status on latest tips (`a8a3e11` / `7a71d07`) | Workstream |
|---|---|---|---|---|---|
| **B1** | P0 | MSVC 19.44 cannot build 1.5.28 / 1.6.0 with default `/WX`: `C4702 unreachable code` at `include/bcsv/layout.h:401` (`LayoutStatic::columnName`) when `LayoutStatic<>` is instantiated (`tests/defects_1528_test.cpp`), reported as `error C2220`. | 1.5.28 `msvc1944` exit 12; 1.6.0-dev `msvc1944` exit 12; `msvc1952` clean. Review: `RANGE_CHECKING=true`, `checkRange` always throws for zero columns; exactly one warning in that TU. Latent same-pattern site: `LayoutStatic::operator==` (`layout.hpp:743-745` / ~`738-741`). | **Still present** — `layout.h:401` identical on both tips. | W1 |
| **B2** | P0 | MSVC 19.44: `bench_macro_datasets.cpp` and `bench_codec_compare.cpp` fail `fatal error C1202` (recursive template dependency at `std::tuple`). **Reviewed root cause (confirmed on both tips):** only `RtlWaveformLayoutStatic` (290 columns: 2×u64 + 256×bool + 16×u8 + 8×u16 + 4×u32 + 4×u64) fails; the “41-type tuple” in the error is the remaining suffix of the 290-element tuple base chain. Failing operations: `RowStatic` copy/move constructors (`row.h:593-594` on 1.6.0, `592-593` on 1.5.28; defaulted recursive `std::tuple` ctor) and copy constructors of `RowCodecZoH001<L>`/`RowCodecDelta002<L>` (tuple members; `row_codec_zoh001.h:277`, `row_codec_delta002.h:233,364-365`). Paths: `bench::toStaticPool` (`std::vector<RowStatic<L>>::reserve/emplace_back` → move ctor) and `RowCodecDispatch<L>::bind<Codec>` clone (`row_codec_dispatch.h:160`; 1.5.28 `cloneZoH`/`cloneDelta` `:255,275`). **`Reader<RtlWaveformLayoutStatic>` cannot be instantiated at all on 19.44** — library compile bug, not just harness. All other 14 layouts compile clean. | Reproduced on `a8a3e11` and `7a71d07` with MSVC 19.44.35228 (a 10-line TU fails in ~58 s); `msvc1952` clean. 1.5.28 harness is the same refactored harness (`bench_macro_datasets.cpp` + `bench_static_layouts.hpp` byte-identical on both branches; `bench_round_trip.hpp` differs by 2 lines, `bench_codec_compare.cpp` by 1 comment line; `bench_gate_workloads` only on 1.6.0). | **Still present on both tips.** | W2 |
| **B3** | P0 (hist.) | 1.6.0-dev snapshot lost the JSON UTF-8 sanitizer during a refactor (`a32e445`): `bcsvValidate --json` emitted raw `0xFF`, invalid UTF-8 JSON, while no test existed on that branch. 1.5.28 snapshot emitted valid `\ufffd`-escaped JSON; its Python test failed only because `run_tool` decoded stdout with the Windows locale (cp1252), turning `é` into `Ã©`. | Raw-byte probe: 1.5.28 `{"name": "\\ufffd\xc3\xa9d"…}`, 1.6.0 snapshot `{"name": "\xff\xc3\xa9d"…}`. | **Resolved upstream:** 1.6.0 tip has `92c435e` (fix) + `ccf705b` (`encoding="utf-8"`); 1.5.28 has `e745516` + `1a37acd`; `src/shared/json_escape.h` is byte-identical on both tips (has `isUtf8` + `\ufffd` sanitizer). **No unit test for `jsonEscape` on either branch.** | W4 |
| **B4** | P2 (hist.) | 1.5.25 is broken with MSVC 19.52: `FixedBitsetTest.Modifiers_Reset` fails due to an MSVC 19.52 codegen defect (`Bitset::Reference::operator bool` constant-folds `true`); 1.5.25's Windows gtest is also red because its `_popen`-based tool runner mangles quoted paths. | 1.5.25 `msvc1952` gtest 917/1008; workaround `2fa1455` present in 1.5.28/1.6.0. | Not fixable in released 1.5.25 without a hotfix; 1.5.26+ fixed. Needs release-note / known-issue note. Also verify `bcsv_old_*` compat binaries built from 1.5.25/1.5.27 tags under MSVC 19.52 (W7). | W8, W7 |
| **T1** | P1 | `DirectAccessTest.Perf_HeadVsSequential`/`Perf_TailVsSequential` are one-shot wall-clock assertions; they fail in isolation on every build on this laptop (3/3). Probe: direct HEAD total 10.6 ms = cold open 8.6 ms + packet load 1.7 ms + 99 rows 13 µs; warm open 0.18 ms; warm direct TAIL 1.1 ms vs sequential 7.5 ms. `Perf_CentralSlice_Delta` asserts nothing. | 1.6.0 m1952 full gtest 3000/3000 passed; m1944 failed `Perf_HeadVsSequential`; isolated reruns fail all builds. | **Still present** on both tips. | W5 |
| **T2** | P1 | Tool-spawning C++ tests use `_popen("tool" -i "path" … 2>NUL")`: cmd.exe quote stripping breaks quoted paths (exit 1, "The system cannot find the path specified"). Tools were fine (manual `bcsvRepair --dry-run` exit 0). 1.5.28/1.6.0 add an extra quote wrapper (workaround). | 1.5.25 9× `UnclosedFileTest.RepairFooterMatchesSequentialAndDryRun/*` failures; fixed test in 1.5.28. | Workaround present; **no argv-based runner**. | W3 |
| **T3** | P1 | Tool lookup and scratch depend on working directory: `test_cast.cpp` searches `current_path()/bin`, `../bin`, `build/ninja-*`, writes `tmp/<suite>_<test>`; other fixtures use relative `tmp/`; `bcsv_comprehensive_test.cpp:108`, `codec_dispatch_test.cpp:70`, `direct_access_test.cpp:61` write `bcsv_test_files/` (root workspace already has a stray `bcsv_test_files/codec_dispatch`). Review also found `tests/v16/csv_cell_test.cpp:201-214` still uses `std::system()` with the cmd.exe quote workaround. | 1.5.25 first run from repo root: 81 `CastTest` + 9 `UnclosedFileTest` false failures; source review list above. | Likely still present; audit on current tips. | W3 (except direct_access/comprehensive scratch → W5) |
| **T4** | P1 | Skipped tests hide coverage. **Complete inventory (reviewed):** (a) `InterruptedFileTest.{Footer,MissingOrDoubledPacket}` skip for stream codecs — 14 skips on 1.6.0 (7 stream cases incl. `Stream_DeltaSparse` × 2), 12 on 1.5.28 (6 × 2); split preserves executed coverage (`8×14+6×7=154` vs `8×21−14=154` on 1.6.0; `8×9+6×6=108` vs `8×15−12=108` on 1.5.28); (b) Windows full-disk: `RepairTest.CopyToAFullDiskFails` (`no /dev/full`) is the only remaining runtime gtest skip after the split; disk-full tests in `flush_async`, `format_hardening`, `batch_codec_recovery` are `#ifdef __linux__` (compiled out, invisible to skip auditing); Python has 3 `pytest.importorskip("resource")` sites (3 `TestRepairDiskFull` incl. `no_footer` fixture, 1 `TestCsvDiskFull` file test, 4 parametrized `test_to_stdout` cases = 8 tests) and `/dev/full` skips; (c) `test_json_output_with_control_characters` skipped on Windows (`skipif os.name == "nt"`, file name); (d) old-reader tests skip if reference binaries absent — 6 `OldReader.*` + `v16/file_convert_test.cpp:419`; existing `BCSV_REQUIRE_OLD_READER` (singular) at `tests/compat/CMakeLists.txt:7`, default OFF, already ON in `ci.yml` for Linux; (e) `pytest_parquet_tools`, `pytest_publishing_guards` module-level skips; (f) other skips: `TestFileModes` (POSIX file modes), `test_versions.py` `stamped_tree` (`test_update_version_*` skip on Windows), 6 `@posix_only` tests in `benchmark/tests/test_benchmark_tools.py`, `charconv_compat_test` 3 locale skips (HeavyHitter may need `de_DE.UTF-8`/`fr_FR.UTF-8`), sanitizer/32-bit allocation skips, zstd/batch-disabled skips, `csv_cell`/golden tool-missing skips. | 1.5.28: 13 gtest skips + 10 pytest skips. 1.6.0: 15 gtest skips + 2 CTest skips + pytest skips. | Expect same on both tips (re-verify). | W7 (a,d,e,f), W4 (c), W6 (b) |
| **T5** | P1 | Other timing/name problems: `LayoutSyncTest.SetColumns_DuplicatesTakeLinearTime` asserts `< 1.0 s`; `BCSVTestSuite.Performance_FlexibleVsStatic` asserts no performance (only equal file sizes and `time > 0`, does not compare layout/rows). **Additional wall-clock assertions found in review:** `VectorizedPerformanceTest.CompareIndividualVsBulk` (`vectorized_access_test.cpp`, `EXPECT_LE(duration_bulk, duration_individual * 2.0)`) and `UnclosedFileTest.RebuildIndexesTheCompleteRows` (`unclosed_file_test.cpp:322-326`, `EXPECT_LT(ms, 5000)` after `rebuildWithin(…, 20s)` whose timeout calls `_Exit(1)` and would abort a directly-run gtest binary). | Source review of tests. | Present. | W5 (W7 for unclosed rebuild bound) |
| **T6** | P2 | Write-failure coverage is POSIX-only; `CsvWriter` has a portable `open(std::ostream&)` hook not exploited (close() flushes, tests `fail()`, clears and throws; `writeRow()`/`writeHeader()` do not check stream state); `Writer` has no stream seam; Windows full-disk footer-flush checks for tools untested. `bcsvHead`/`bcsvTail` have no output-file option (stdout only); `Writer::open`/`CsvWriter::open(path)` pre-check parent/permissions and open/truncate, and Writer needs `tellp()` for the packet index — a `\\.\pipe\…` path is unlikely to work. | `csv_writer.h:89`, `csv_writer.hpp` close semantics; `test_cli_tools.py` `_run_limited` uses `resource` (POSIX only). | Present; add portable CsvWriter test + re-scoped stdout-pipe spike/gap note. | W6 |
| **T7** | P1 | Skip-audit blind spots: `gtest_discover_tests` runs each case as its own CTest process; `GTEST_SKIP` exits 0 so CTest JUnit reports **Passed**, not skipped. pytest internal skips are likewise invisible in `ctest --output-junit`; `PYTEST_ADDOPTS=-k 'not zstd'` deselection could make a “zero skips” check pass while tests do not run; `pytest_cli_tools` lacks `SKIP_RETURN_CODE` while `conftest.py` skips if binaries are not found (`BCSV_BUILD_DIR` must always be set); `helpers.py` turns any tool stderr containing `BCSV_ENABLE_BATCH_CODEC=OFF` into a skip; `ctest -j` can overlap timing tests; `#ifdef __linux__` tests are compiled out and invisible to skip auditing; `ctest --output-junit` needs CMake ≥ 3.21 while project minimum is 3.20. | Reviewer analysis of CMake/test harness. | Present. | W7, §6, §7 |
| **P1** | P1 | No effective Windows release gate: 1.5.25 was tagged with a red Windows gtest suite (real MSVC 19.52 bug + broken harness + timing tests); 1.6.0 lost a feature fix and its test during branch divergence; skips are not audited. | Evaluation results; branch history. | Process gap. | W7, W8, §3–§7 |
| **P2** | P2 | Tag/fetch hazard: local annotated tag `v1.6.0-rc.0` (object `9fdce0a`) points to commit `ccf705b`, while `origin` has `v1.6.0-rc.0` (object `162b841`) → commit `32925e0`; plain `git fetch --tags` fails "would clobber existing tag". Another session is active in this clone. `GetGitVersion.cmake` only fails on an exact tag on HEAD, so dev builds are safe; `git describe` prints misleading `v1.6.0-rc.0-28-g…`. | `git cat-file -p v1.6.0-rc.0`; `git ls-remote --tags origin`; fetch rejected. | Ongoing while branches are active. **Report this evidence to maintainers now** (PR description / comment); release manager fixes tags. | §3, W8 |

Supporting facts:

- Test counts (snapshot): 1.5.25 1008 gtest; 1.5.28 1248 gtest / 1270 ctest; 1.6.0 3015 gtest / 3040 ctest. gtest wall time per build 37 s → ~400 s → ~975 s (subprocess-heavy tests).
- Performance lanes showed 1.6.0 flat/dense read median −22% vs 1.5.25 and serialize/deserialize roughly 2× faster; no perf work in this plan except ensuring the benchmark harness compiles everywhere.
- HeavyHitter is reachable over SSH (Linux x86_64, GCC 16.2.1, Clang 23.1.7, cmake, ninja, python3, jobgate; `~/ws/bcsv` exists at `master`, SSH remote to GitHub works).
- `xavier` (192.168.178.79) and `xavier2` (192.168.178.92) resolve but SSH public-key auth was denied for the tested usernames; optional for ARM/Linux smoke tests once credentials are supplied (ask user now; non-blocking).

---

## 3. Branch, merge and transparency protocol

The 1.5.28 and 1.6.0 branches are actively moving (`origin/ci/1.5.28` at `7a71d07`, `origin/ci/1.6.0-diag2` at `a8a3e11` at plan time — upstream moved several times during the review session). Our work lives on its own branches and must be re-synced frequently.

### 3.1 Branches, PR base and what must never be touched

| Purpose | Branch | Base | PR target |
|---|---|---|---|
| Primary work | `quality/test-hardening-1.6.0` | `origin/ci/1.6.0-diag2` | `ci/1.6.0-diag2` (interim) → `master` (final, per `CONTRIBUTING.md`) |
| Mirror / port | `quality/test-hardening-1.5.28` | `origin/ci/1.5.28` | `ci/1.5.28` (interim) → `master` (final) |
| Per-workstream | `quality/ws-<id>-1.6.0` (optional `…-1.5.28` via integrator) | current primary tip | merged into primary by integrator; never pushed to `ci/*` |

- Worktrees: `tmp/worktrees/hardening-1.6.0`, `tmp/worktrees/hardening-1.5.28`; workers get their own `tmp/worktrees/ws-<id>` (§5.2). Do not switch or modify `C:/ws/bcsv` (another session active there) or existing `tmp/wt/*` worktrees. `git worktree prune`/`gc`, any tag operation, and any repo/global config change are forbidden in the shared clone.
- **Upstream/tracking rule:** a `quality/*` branch may track only its same-name `origin/quality/*` branch, never `ci/*`. At plan time `quality/test-hardening-1.6.0` tracks `origin/quality/test-hardening-1.6.0` (pushed `7ce5660`) and `quality/test-hardening-1.5.28` tracks `origin/quality/test-hardening-1.5.28` (pushed `a8dbbe5`). Always verify with `git status -sb` / `git rev-parse --abbrev-ref '@{u}'` before pushing. Push explicitly (`git push origin quality/<branch>`), never `git push --all/--mirror/--tags`.
- **Never touch:** `origin/ci/*`, `origin/release/*`, `origin/master` (no pushes), any `v*` tag (do not create, move, delete, or force-fetch), repo/global git config (no `remote.origin.tagOpt`), `git pull`, `git fetch --tags`/`--force`, `git tag`/`tag -d`, the main clone index/worktree/config, or `tmp/wt/*`. Fetch with `git fetch origin --prune --no-tags` (no trailing positional refspec; see §3.2).
- **PR base policy:** `CONTRIBUTING.md` says PRs target `master`; PR history contains only dependabot PRs to `master`. `ci/1.6.0-diag2` and `ci/1.5.28` are active integration branches carrying “temporary diagnostic branch” commits. Draft PRs open against the provisional `ci/*` bases and put the base question to the maintainer in the PR description/comment at creation; state in both PRs that `master` is the final target and that maintainers must merge the active `ci/*` lines forward (or tell us the exact release branch to target). If the maintainer prefers `master`, or a `ci/*` branch disappears, re-target the PR (`gh pr edit` or new PR) to the surviving active release branch, `ci/1.6.0-rc.1` (if present), or `master`, and record the change here. Before opening/updating a PR, check the base exists with `git ls-remote --heads origin <base>`. Maintainers merge PRs; we never merge.
- **Maintainer approvals needed before specific work:** PR base policy; any CI-workflow edit (separate PR against `master` after approval); any production test hook (W6 candidate B); any toolset-specific benchmark reduction (W2 fallback B).
- **Scratch/log locations:** writes to the main clone are allowed only under `C:\ws\bcsv\tmp\` (gitignored scratch lane: results/logs) and read-only reuse of `C:\ws\bcsv\build\ninja-msvc-release\_deps`; each worker uses its own worktree's `tmp/` and `build/`. If the `_deps` cache disappears or changes, fetch normally (network works on the laptop). Log results under the worktree's `tmp/results/` or the shared scratch lane; record paths in §9.

### 3.2 Sync with active work (avoid drift)

Syncing is **integrator-only** and event-driven (cap: 45 min of active work): before starting a task, before each push, after each merge batch, and before updating a PR. Never sync mid-edit; workers never merge upstream into their worktrees. Commands verified correct (the previous draft had a broken trailing `origin` and the §9 claim of verification was wrong):

```bash
# primary (1.6.0) — fetch branches only, no tags (avoids the P2 tag clobber)
git -C tmp/worktrees/hardening-1.6.0 fetch origin --prune --no-tags
git -C tmp/worktrees/hardening-1.6.0 merge --no-edit origin/ci/1.6.0-diag2
# mirror (1.5.28)
git -C tmp/worktrees/hardening-1.5.28 fetch origin --prune --no-tags
git -C tmp/worktrees/hardening-1.5.28 merge --no-edit origin/ci/1.5.28
```

- After each sync, re-run a quick compile/focused test on affected areas; record the result in §9 with the merged SHA.
- If an upstream commit already fixes one of our items, **drop our duplicate only after a test proves it** and update the finding status in §2 instead of fighting the merge. (B3 is already in this state; re-check B2/T3/T4 against the merged tip before implementing.)
- Conflicts: for hunks that carry our fix, ours on top of upstream; for upstream-only hunks, upstream wins. Inspect whether upstream already solves the issue, record the resolution in §9, never drop a finding silently. Merge commits only — **anything pushed is never rebased** (including worker branches).
- Port flow (see §5.2): workers never touch the mirror worktree; the integrator cherry-picks/merges common commits from primary to `quality/test-hardening-1.5.28` (or delegates a separate `quality/ws-<id>-1.5.28` branch), applies them on 1.5.28 source, tests, commits. 1.6-only tests (`tests/v16`, golden data, `bench_gate_workloads`) stay on primary. Mark commits with a `Port-1.5.28: yes|no` trailer so port selection is deterministic. “Lockstep” means the same logical commit order, not identical SHAs.
- Order of merge-into-primary (Wave 3): W1 → W4 → W3 → W6 → W2 → W5 → W7 (W7 after W3 because of `unclosed_file_test.cpp`; final order may shift if a worker finishes early, but never merge W7 before W3). Sync upstream again after each batch.

### 3.3 Commit, push, PR visibility

- Commit style: conventional prefixes (`fix(build):`, `fix(layout):`, `test(harness):`, `test:`, `docs:`), one logical change per commit, mention finding ID (e.g. `fix(layout): avoid C4702 for empty LayoutStatic (B1)`), include `Port-1.5.28: yes|no` trailer.
- **Pushing:** every green checkpoint is committed and pushed promptly. Workers push **only their own `quality/ws-<id>-1.6.0` branch** explicitly after each green checkpoint (transparency); integrator pushes `quality/test-hardening-1.6.0` and `quality/test-hardening-1.5.28` after merges/syncs. Never rely on implicit `git push`; verify `@{u}` first. The plan's §9 Status log records SHAs + short results.
- Draft PRs are opened after this plan is accepted by reviewers and the maintainer base-policy question is asked (provisional base `ci/*`, noted in the PR body):
  - `quality/test-hardening-1.6.0` → `ci/1.6.0-diag2`
  - `quality/test-hardening-1.5.28` → `ci/1.5.28`
  - Body links this plan, lists findings + status, test matrix, the **tag mismatch evidence** (P2 — report now, release manager fixes tags), and explicitly says "draft while 1.6.0/1.5.28 are active; will be kept merged with the base; ready for review when the gate in §7 passes; final target master per CONTRIBUTING.md". Any CI workflow change is a separate PR against `master`.
- Mark PR ready only after §7 passes on merged tips; do not merge. If the active branches merge to `master` first (or a `ci/*` branch is deleted), re-target the PR to the surviving release branch or `master` with the same commits.
- Update this plan's §2 status column and §9 after each merge/sync and at the end (commit + push); integrator owns the plan file.

---

## 4. Workstreams

Each workstream produces focused commits, evidence, a verification summary and a `Port-1.5.28: yes|no` trailer. Worker agents get their own worktree + branch off the primary tip; the integrator merges, owns upstream syncing/pushing, ports to 1.5.28 and runs the full matrix.

### W1 — MSVC 19.44 `C4702` in `LayoutStatic` (P0, B1)

**Scope (sole owner):** `include/bcsv/layout.h`, `include/bcsv/layout.hpp`, `tests/defects_1528_test.cpp` on both branches. (Review-verified: `RANGE_CHECKING = true` (`definitions.h:107`), `layout.h` byte-identical on both branches; for `LayoutStatic<>`, `checkRange` at `layout.hpp:667-673` always throws and the `return data_->columnName(index)` is unreachable; that TU emits exactly this one warning on 19.44 at `/W4`.)

**Steps**
1. Reproduce on current tip with MSVC 19.44 (`VS 2022 vcvars64.bat`), default `BCSV_WERROR=ON`: compile `tests/defects_1528_test.cpp` → `C4702 layout.h(401)` (`C2220`).
2. In `LayoutStatic::columnName(size_t)` use a compile-time split for zero columns: `if constexpr (sizeof...(ColumnTypes) == 0) { (void)index; throw std::out_of_range("LayoutStatic::Column index out of range"); } else { checkRange(index); return data_->columnName(index); }`. **Keep the existing exception text** (`checkRange` throws `"LayoutStatic::Column index out of range"`, `layout.hpp:670`); do not introduce a new message. `LayoutStatic::columnType(size_t)` (`layout.h:405`), `Data::columnName`, `Data::setColumnName` did not warn for the empty instantiation in review probes — no change needed there.
3. Fix the **latent same-pattern site** `LayoutStatic::operator==` (`layout.hpp:743-745` on 1.6.0, ~`738-741` on 1.5.28): review probes showed instantiating `operator==` for `LayoutStatic<>` emits the same C4702. Use an **`else`-delimited** compile-time split: `if constexpr (sizeof...(ColumnTypes) == 0) { return true; } else { ...existing loop...; return true; }` — the unbraced early `return true;` followed by the loop re-creates C4702 (review probe: 4 warnings on 19.44 under `/W4 /O2`; the `else` form compiles clean under `/WX`).
4. Add a regression test in `tests/defects_1528_test.cpp` (same suite as `rowsWithoutData`): `EXPECT_THROW(LayoutStatic<>().columnName(0), std::out_of_range)`; keep the call inside `EXPECT_THROW` (an unguarded always-throwing call causes C4702 at following statements on 19.44). Cover `LayoutStatic<>` equality too if fixed. Verify the new test TU with `/WX` on 19.44.
5. Verify the **full all-target build** (`cmake --build <build>`, default all: library, tools, tests incl. `tests/compat`/`tests/fuzz` where present — they exist on 1.6.0 only — examples, all benchmarks) on MSVC 19.44 **and** 19.52, both branches; run full `bcsv_gtest` on both; run `bcsv_gtest --gtest_filter=Defects1528Test.*` (adjust suite name to actual).
6. Port to `quality/test-hardening-1.5.28` (integrator; `Port-1.5.28: yes`), repeat 19.44 + 19.52 full build/gtest.

**Acceptance:** default `/W4 /WX` full all-target build succeeds on MSVC 19.44 and 19.52 on both branches; no API/behavior change; empty `LayoutStatic<>` throws the same type and message; commit references B1.
**Parallel:** independent; ~30–45 min + two full builds (serialized).

---

### W2 — MSVC 19.44 `C1202`: `RowStatic`/codec clone for the 290-column static layout (P0, B2)

**Scope (sole owner):** `include/bcsv/row.h`, `include/bcsv/row.hpp`, `include/bcsv/codec_row/*` (copy constructors / dispatch as needed), benchmark harness files only if needed, on both branches. Do **not** touch `include/bcsv/layout.h`/`layout.hpp` (W1 owns) without integrator approval. `bench_macro_datasets.cpp` and `bench_static_layouts.hpp` are byte-identical on both branches; `bench_round_trip.hpp` differs by 2 lines; `bench_codec_compare.cpp` by 1 comment line; `bench_gate_workloads` exists only on 1.6.0 — no W2a/W2b split.

**Root cause (confirmed by reviewer probes on 19.44.35228, both tips):**
- Only `RtlWaveformLayoutStatic` (290 columns: 2×u64 + 256×bool + 16×u8 + 8×u16 + 4×u32 + 4×u64) fails. The 41-type `std::tuple` in the error is the remaining suffix of the 290-element tuple base chain (`290 − 249 = 41`). The other 14 layouts compile clean on 19.44.
- Failing operations: `RowStatic` copy/move constructors (`row.h:593-594` on 1.6.0, `592-593` on 1.5.28; defaulted recursive `std::tuple` copy ctor) and the copy constructors of `RowCodecZoH001<L>` / `RowCodecDelta002<L>` (tuple members at `row_codec_zoh001.h:277`, `row_codec_delta002.h:233,364-365`). Copy/move assignment and all writer paths compile.
- Path 1 (harness): `bench::toStaticPool` (`std::vector<RowStatic<L>>::reserve/emplace_back` → move ctor). A TU with only `toStaticPool<RtlWaveformLayoutStatic>` fails; a `deque`/`vector<unique_ptr>` pool compiles (probe).
- Path 2 (library): `RowCodecDispatch<L>::bind<Codec>` clone callable (`row_codec_dispatch.h:160`: `new Codec(*static_cast<const Codec*>(c))`; 1.5.28 `cloneZoH`/`cloneDelta` at `:255,275`) instantiates the codec copy ctors. **`bcsv::Reader<RtlWaveformLayoutStatic>` cannot be instantiated at all on 19.44** (`open()` → `readFileHeader()` → `selectCodec` → `setup` → `bind<>` probes).

**Chosen fix — Option A (library, behaviour-preserving, header-only):**
1. `row.h`: replace the defaulted `RowStatic(const RowStatic&)` / `RowStatic(RowStatic&&)` (lines 593-594 on 1.6.0, 592-593 on 1.5.28) with elementwise copy/move over an `index_sequence` copying `std::get<I>(data_)` (review probe: elementwise 290-element tuple copy compiles on 19.44). Preserve noexcept/trivial semantics where possible.
2. `row_codec_zoh001.h` / `row_codec_delta002.h`: explicit elementwise copy constructors for the codec classes (iterate tuple members via `index_sequence`) so the dispatch clone compiles for the 290-column static layout.
3. Check the `RowCodecDispatch` clone path after the copy ctor changes; no dispatch change expected. `RowCodecFlat001` copy is already fine.
4. **Fallback Option B only if Option A is rejected in review:** in `bench_static_layouts.hpp`, make `dispatchStaticLayoutForProfile` return false for `rtl_waveform` under `_MSC_VER < 1950`, preserving the JSON schema via existing `"skipped"` static rows/candidate filtering; add a `benchmark/README.md` note; requires explicit reviewer sign-off. It leaves `Reader<RtlWaveformLayoutStatic>` broken on 19.44 — not preferred.
5. Do **not** split benchmark TUs: a single layout's own library instantiation fails, so splitting does not fix it (and would break `compare_versions.py`'s single-TU compilation). No new TU, so `compare_versions.py` stays unchanged. Option A/B do not change the timed loop/data container, so no `HARNESS_REVISION` bump is needed (bump if that ever changes).
6. Headers differ substantially between branches (`row.hpp`, codec headers ~100–175 diff lines): implement and verify separately on 1.6.0 and 1.5.28 (port via integrator).
7. Verification on MSVC 19.44 and 19.52, both branches:
   - `cmake --build <build>` (all targets) succeeds with default `/W4 /WX`, including `bench_macro_datasets`, `bench_codec_compare`, `bench_gate_workloads` (1.6.0 only), examples, tools, compat/fuzz.
   - `bench_macro_datasets --rows=10000 --iterations=1 --profile=mixed_generic --storage=all --codec=all --quiet --output=…` runs and validates; `--profile=measurement_campaign --rows=10000 --iterations=1 --storage=static --codec=all` and `--profile=rtl_waveform --rows=10000 --iterations=1 --storage=static --codec=all` run.
   - `bench_codec_compare --rows=1000 --iterations=1 --profile=mixed_generic --storage=both --json=…` and `--rows=1000 --iterations=1 --profile=rtl_waveform --storage=static` run.
   - Add/keep a library-level compile check (or rely on the benchmark plus a focused TU) proving `Reader<RtlWaveformLayoutStatic>`/`Writer<…>` compile on 19.44; put in `tests/` only if compile time stays sane.
   - Compare JSON keys/labels before/after on 19.52; run full `bcsv_gtest` after header changes (RowStatic/codec copy semantics).

**Acceptance:** full `/WX` all-target build succeeds on MSVC 19.44 and 19.52 for both branches; benchmark smoke runs validate; JSON schema/result identities unchanged; copy semantics tests pass; commit references B2.
**Parallel:** start first (longest investigation); single worker; ~45–90 min incl. compiles; coordinate local build lock.

---

### W3 — Deterministic, cwd-independent test process harness (P1, T2, T3, T7 part)

**Scope (sole owner):** `tests/test_temp_utils.h`, `tests/unclosed_file_test.cpp` (process runner only; W7 splits parameterization later), `tests/repair_test.cpp`, `tests/test_cast.cpp`, `tests/v16/csv_cell_test.cpp` (shell `std::system` at :201-214), `tests/codec_dispatch_test.cpp` (relative `bcsv_test_files/`), `tests/CMakeLists.txt` only if `BCSV_TOOL_DIR` is missing on 1.5.28 (verify first; 1.6.0 defines it). Do **not** edit `direct_access_test.cpp`/`bcsv_comprehensive_test.cpp` scratch (W5 owns those files and fixes their relative `bcsv_test_files/` scratch); W3's acceptance audit verifies no cwd-created scratch remains after both merge.

**Steps**
1. Audit every `current_path()`, relative `"tmp/"`/`bcsv_test_files/`, `_popen`/`popen`, `system`/`_wsystem`/`std::system`, `executableDir` usage in `tests/`; list them in the commit message/PR (reviewed: `test_cast.cpp`, `unclosed_file_test.cpp`, `repair_test.cpp`, `v16/csv_cell_test.cpp:201-214`, `codec_dispatch_test.cpp:70`; `direct_access_test.cpp:61` & `bcsv_comprehensive_test.cpp:108` are W5).
2. Add to `tests/test_temp_utils.h` (shared by both branches):
   - `tool_path(const char* name)` — from `BCSV_TOOL_DIR` compile definition when defined, else directory of the test executable (`GetModuleFileNameA`/`/proc/self/exe`/`_NSGetExecutablePath`); returns empty path on failure so tests fail loudly.
   - `run_tool(tool, args)` — **argv-based, no shell**: Windows `CreateProcessW` with correct argument quoting (inverse of `CommandLineToArgvW` rules) and stdout/stderr redirected to temp files, wait and read; POSIX `fork`+`execv`/`posix_spawn` with temp files; returns `{exit_code, stdout, stderr}`. No `_popen`, no cmd.exe quoting workaround, no `std::system`.
   - `ScopedTempDir` (already in this header) used for all scratch; unique per process; safe for parallel CTest.
3. Replace `runTool` in `unclosed_file_test.cpp` and `repair_test.cpp`, the cast invocation/`findCastBin()` in `test_cast.cpp` (use `tool_path("bcsvCast")`; move `tmp/<suite>_<test>` scratch to `ScopedTempDir`), `std::system` in `v16/csv_cell_test.cpp`, and the relative fixture in `codec_dispatch_test.cpp`; keep `#ifdef BCSV_TOOL_DIR` guarded tool tests failing (not skipping) when a required tool is absent in a full build. Also guard `RepairTest.CopyToAFullDiskFails` in `repair_test.cpp` with `#ifdef __linux__` (like the other disk-full tests) so the Windows gtest skip disappears (W7 verifies, does not edit repair_test.cpp).
4. Every tool assertion prints stdout/stderr tails (`<< run.stdout << run.stderr`).
5. Verification from three working directories (corrected commands):
   - from `<build>`: `bin\bcsv_gtest.exe --gtest_filter="CastTest.*:PacketCodecs/*:RepairTest.*"`;
   - from `<build>\tests`: `..\bin\bcsv_gtest.exe …` (canonical CTest cwd);
   - from repo root: `<worktree>\build\<config>\bin\bcsv_gtest.exe …`.
   All pass, no `tmp/`/`bcsv_test_files/` created in any cwd. Run full `bcsv_gtest` from `<build>\tests` (canonical) and once from repo root; audit no cwd-created scratch after W5 merges.
6. Linux via HeavyHitter: build + same filters + full gtest (POSIX side of the runner).
7. Port common commits to 1.5.28 (integrator); repeat three-cwd matrix.

**Acceptance:** zero shell-based tool spawning and zero cwd-dependent tool lookup/scratch in gtest after W5 merge; same test set passes from all three cwds; tool failure output captured; both branches; commit references T2/T3/T7.
**Parallel:** independent of W1/W2/W5; merge before W7.

---

### W4 — UTF-8 JSON unit coverage and Python subprocess/file encoding hygiene (P1, B3, T4c)

**Scope (sole owner):** `src/shared/json_escape.h` (verify; restore only if a merge dropped it), new `tests/json_escape_test.cpp` (+ `tests/CMakeLists.txt` TEST_SOURCES append-only), `tests/integration/helpers.py`, `tests/integration/test_cli_tools.py` (JSON tests only), and Python files that decode tool/compiler output or tool-written CSV (`benchmark/compare_versions.py`, `benchmark/run.py`, `benchmark/lib/*.py`, `python/tests/**`, `tests/integration/*.py`).

**Steps**
1. Confirm at start: `json_escape.h` byte-identical on both tips with `isUtf8` + `\ufffd` sanitizer; `helpers.py::run_tool` already uses `encoding="utf-8"` on both branches. If an upstream merge drops it again, restore and note in §9.
2. Table-driven gtest for `bcsv_shared::jsonEscape` (`src/shared` is already on `bcsv_gtest`'s include path on both branches; no CLI/files):
   - ASCII; `"`→`\"`, `\`→`\\`, `\n\r\t`; control chars `0x00`–`0x1F`: `\x01`→`\u0001`, `\x08`→`\u0008`, `\x0c`→`\u000c`, `\x1f`→`\u001f`, NUL in `std::string`→`\u0000`; `0x7f` passes through raw; valid UTF-8 2/3/4-byte (`é` C3 A9, `€` E2 82 AC, `😀` F0 9F 98 80) unchanged; invalid: `\xff`→`\ufffd`; mixed `\xff\xc3\xa9d` → literal `\ufffd` + raw C3 A9 `é` + `d`; truncated `ab\xe2\x82`→`ab\ufffd\ufffd`; lone truncated lead `\xc3`→`\ufffd`; overlong `\xc0\xaf`→2×`\ufffd`; surrogate `\xed\xa0\x80`→3×`\ufffd`; >U+10FFFF `\xf4\x90\x80\x80`→4×`\ufffd`; stray continuation `\x80`→`\ufffd`.
   - Assert exact expected strings (content without quotes; contract) **and** validate the result with an **independent** UTF-8 validator in the test (do not use `bcsv_shared::isUtf8` as the sole oracle — it is the code under test).
   - Add to `TEST_SOURCES` on both branches (1.5.28 explicit list; 1.6.0 top-level explicit list + `v16/` glob).
3. Enable `test_json_output_with_control_characters` on Windows: keep a legal filename; put control chars + quotes in CSV column names; assert RFC-4180 CSV header quoting (`"a""b"` → cell `a"b`). **Tool-JSON field/stream mapping (reviewed):** `bcsvValidate --json` and `bcsvCast --json` emit column names (`columns[i].name`) on stdout; `bcsv2csv --benchmark --json` emits `input_file`/`output_file`/`columns` count and `csv2bcsv --benchmark --json` emits `input_file`/`output_file` on **stderr** (without `--benchmark` they emit no JSON); `bcsvRepair --dry-run --json` emits `"input"`/counts on stdout. Assert control-char/quote column names via `bcsvValidate`/`bcsvCast` (+ `bcsv2csv` CSV header); assert path equality and Windows backslash escaping on the other tools (parse stderr JSON for `csv2bcsv`/`bcsv2csv` benchmark modes). Remove the blanket `skipif(os.name == "nt", ...)` for this test only; keep the POSIX filename test separate/explicit.
4. In the existing UTF-8 test add a raw-bytes assertion: run `bcsvValidate --json` with `capture_output=True` (bytes), decode strictly as UTF-8 (`raw.decode("utf-8")`) and `json.loads`; ensures Python decode cannot mask a regression again.
5. Encoding audit: set `encoding="utf-8"` on all `subprocess.run(..., text=True)` calls that read tool/compiler/JSON output; for compiler/build logs also pass `errors="replace"` so localized MSVC output cannot crash decoding. In `helpers.py`, set `encoding="utf-8"` on `Path.read_text()`/`open()` in `csv_rows`/`csv_cell`/`csv_header_col1`/`csv_normalize`/`line_count` (tool-written CSV; `csv_rows` uses `Path.read_text()`). Check `python/tests` file reads/writes and `benchmark/lib/discovery.py::load_json_dict`.
6. Run `python -m pytest tests/integration/test_cli_tools.py -k "json_output"` on Windows (both JSON tests run, none NT-skipped) and Linux; run new gtest on MSVC 19.44/19.52 and Linux. Port to 1.5.28.

**Acceptance:** new gtest passes both toolsets and Linux; Windows runs the control-char JSON test; raw `bcsvValidate --json` bytes valid UTF-8; no locale-decoded tool output/CSV reads; commit references B3/T4c.
**Parallel:** independent; ~45–60 min.

---

### W5 — Replace wall-clock assertions with deterministic tests (P1, T1, T5, T7 part)

**Scope (sole owner):** `tests/direct_access_test.cpp`, `tests/layout_sync_test.cpp`, `tests/bcsv_comprehensive_test.cpp`, `tests/vectorized_access_test.cpp`; includes fixing their relative `bcsv_test_files/` scratch (`direct_access_test.cpp:61`, `bcsv_comprehensive_test.cpp:108`). `UnclosedFileTest.RebuildIndexesTheCompleteRows` timing change is assigned to W7 because it shares `unclosed_file_test.cpp` with W3/W7.

**Steps**
1. Audit all chrono assertions in tests; classify assertion vs informational; list in the commit. Review found: DirectAccess `Perf_*`, LayoutSync 1 s, `Performance_FlexibleVsStatic` `time > 0`, `VectorizedPerformanceTest.CompareIndividualVsBulk` (`EXPECT_LE(duration_bulk, duration_individual * 2.0)`), `UnclosedFileTest.RebuildIndexesTheCompleteRows` (`EXPECT_LT(ms, 5000)`).
2. **DirectAccessTest**
   - Replace `Perf_HeadVsSequential`/`Perf_TailVsSequential` with deterministic locality tests. Exact semantics: `ReaderDirectAccess::read(mid)` returns **false** (catches exceptions, sets `err_msg_`); sequential `Reader::readNext()` **throws** (and may also throw from `endOfData()`).
   - Parameterize at least over file codecs `PACKET_001` (`compression=0`), `PACKET_LZ4_001` (`compression=1, flags=NONE`), and batch (`BATCH_COMPRESS`, compiled in/out with `#ifdef BCSV_HAS_BATCH_CODEC`, not a runtime skip) and row codecs Flat/Delta. (`writeTestFile(path, TOTAL, 64, 1)` writes `PACKET_LZ4_001` + `Delta002` when flags=NONE — do not assume batch.)
   - Get packet offsets from `fileFooter().packetIndex()` (assert `>= 3` packets). Corrupt the **last byte of the packet's 8-byte checksum** (`next.byte_offset − 1`, or `footerStart − 1` for the last packet) so failure is deterministic across packet codecs.
   - Intact control run: every row validates (or head/tail/mid rows).
   - Corrupt a middle packet: `open()` (valid footer) succeeds; `read(0..99)` and `read(TOTAL-100..TOTAL-1)` succeed with validated values; `EXPECT_FALSE(reader.read(mid))` and non-empty `getErrorMsg()`; direct-access `read` returns false for every codec (checksum verified by `finishPacketRead` before caching). Sequential `Reader` loop in `try/catch` throws; expected delivered count is codec-dependent and must be asserted exactly: for `PACKET_001`/`PACKET_LZ4_001`, sequential streaming delivers **all rows of damaged packet k** (`index[k+1].first_row`, or `rowCount()` if last) before the checksum is read at the terminator (`file_codec_packet001.h:447-461`), then throws; for the batch codec it delivers **rows before packet k** (`index[k].first_row`) and throws at the boundary (`file_codec_packet_batch001.h:845,891`). Asserting the exact count keeps an earlier unrelated failure from making the test pass.
   - Complementary check: corrupt packet `k+1`, prove reading packet `k` still succeeds (`finishPacketRead` stops at its own packet). Put the corrupt-checksum helper in a shared test header (the 1.6-only `tests/v16/support/corruption.hpp` cannot be used directly from the 1.5.28 port).
   - Convert `Perf_CentralSlice_Delta` to `CentralSlice_Delta_ReadsCorrectRows` with real assertions: validate every row in `[35%, 65%)`; add locality check (corrupt outside slice leaves slice reads valid; corrupt inside slice fails).
   - Timing stays in `benchmark/src/bench_direct_access.cpp`; no absolute-time gate.
3. **LayoutSyncTest.SetColumns_DuplicatesTakeLinearTime** — keep correctness checks (12 000 duplicate names, 12 000 suffixed names; all unique/valid; columns construction/uniqueness outside timed region). Replace fixed 1.0 s bound with self-normalising scaling:
   - measure best-of-5 (one warm-up, median/min) for N=2 000 and N=12 000 for **both** `same` and `suffixed`; 6× size ⇒ linear/log-linear ≈7.4×, quadratic ≈36×; assert `T_large <= 15 * max(T_small, 50 µs)` (print both values on failure, justify the floor against measured `T(2000)`). Keep a comment explaining the regression and threshold.
4. **BCSVTestSuite.Performance_FlexibleVsStatic** — rename to `FlexibleAndStaticFilesHaveSameSize` (it checks only equal file size and `time > 0`; it does not compare layout/rows). Either add a real comparison (open both files and verify header/layout/rows equal through readers) or keep file-size equality only; drop `EXPECT_GT(time_us, 0)` / `EXPECT_GT(flex_us, 0)` assertions; update comments/filter names.
5. **VectorizedPerformanceTest.CompareIndividualVsBulk** (`vectorized_access_test.cpp`) — make the timing measurement **informational** (print best-of-5 timings) and remove the `EXPECT_LE(duration_bulk, duration_individual * 2.0)` wall-clock comparison; keep the functional correctness assertions (and document that the speed claim lives in the benchmark suite). This keeps §1.3 literally true: the only sanctioned timing assertion is the LayoutSync scaling check.
6. Verify: affected tests rerun 10× isolated on both toolsets; full gtest green; port common changes to 1.5.28.

**Acceptance:** no wall-clock competition assertions remain in gtest; the single allowed timing check is the LayoutSync scaling ratio (listed explicitly in the commit's grep output); isolated reruns 10/10 pass; deterministic locality/checksum tests pass on both branches; commit references T1/T5/T7.
**Parallel:** independent; safe alongside W3 (disjoint files).

---

### W6 — Portable write-failure coverage and Windows gap decision (P2/P1, T4b, T6)

**Scope (sole owner):** new `tests/csv_writer_fail_test.cpp` (+ `tests/CMakeLists.txt` append-only); optionally a new `tests/integration/test_stdout_failures.py` (new file, not `test_cli_tools.py`, which W4 owns). No `docs/RELEASE_GATE.md` editing (W7 owns); W6 supplies decision text to integrator/W7.

**Steps**
1. **CsvWriter portable failure unit test** (no API change; `CsvWriter::open(std::ostream&, bool)` exists and behaves identically on both branches). Encode the exact contract (reviewed from `csv_writer.hpp`):
   - `close()` flushes, tests `fail()`, clears state and throws `std::runtime_error`; `writeRow()`/`writeHeader()` do **not** check stream state (only `close()` promises error reporting).
   - Assert: `open(failing_stream)` returns true (no state check); `writeRow()` does not throw; `close()` throws `std::runtime_error` with non-empty `getErrorMsg()`; `isOpen()` false; second `close()` is a no-op.
   - Custom `std::streambuf` cases: (a) badbit set during `writeRow` (short `xsputn` or throwing `overflow`); (b) failure only at final flush (`sync()`/`overflow` at flush); (c) document that the owned-file branch (`stream_`) is not covered by this unit test.
   - Add to `TEST_SOURCES` both branches; run Windows + Linux.
2. **Windows tool/Writer full-disk gap (time-boxed 1 h) — re-scoped per review:**
   - Candidate A (pipe output path) is unlikely to work: `bcsvHead`/`bcsvTail` have no output-file option (stdout only); `CsvWriter::open(path)`/`Writer::open` pre-check parent exists/permissions and open/truncate; `\\.\pipe\…` fails those checks, and binary `Writer` needs `tellp()` for the packet index. Do not spend the budget there.
   - Instead spike **closing a stdout pipe early** for `bcsvHead`/`bcsvTail`/`bcsv2csv -o -` via a Python subprocess pipe (reader closes after N bytes) — exercises the same `CsvWriter::close()` → tool exit-1 “I/O failure” path on Windows. If it works, add a Windows integration test (new file `tests/integration/test_stdout_failures.py`) asserting nonzero exit and no success output.
   - Candidate B (test-only failure hook in `Writer`/tools): only with maintainer/reviewer approval; do not add production hooks otherwise.
   - Fallback: document in W7's `docs/RELEASE_GATE.md` (W6 supplies paragraph) that full-disk simulation for `Writer`/`bcsvRepair` file output remains POSIX-only (`/dev/full` + `RLIMIT_FSIZE`); keep those tests in the Linux gate; W7 converts Windows pytest skips to explicit `skipif(sys.platform == "win32", reason="needs POSIX resource.setrlimit (RLIMIT_FSIZE)")`. Record the decision in §9.
3. Port CsvWriter unit test to 1.5.28.

**Acceptance:** portable CsvWriter failure test passes on Windows + Linux; either a working Windows stdout-pipe failure test exists or the gap is documented and listed; no silent skips; no production test hook without approval.
**Parallel:** independent.

---

### W7 — Zero-skip parameterization, old-reader strictness, release gate + skip audit (P1/P2, T4, T7, T5-part, P1)

**Scope (sole owner):** `tests/unclosed_file_test.cpp` (split + `RebuildIndexesTheCompleteRows` timing rework — merge after W3), `tests/v16/old_reader_test.cpp`/compat docs, new `scripts/check_test_skips.py`, `tests/known_skips.txt` (flat text allowlist), `docs/RELEASE_GATE.md` (create; W6/W8 contribute text via integrator), `tests/README.md` (update counts — new test files make the "36 compiled .cpp sources" count stale), Python skip cleanup (explicit `skipif` reasons). Any CI workflow edit is **not** in this PR to `ci/*`: it must be a separate PR against `master` after maintainer approval.

**Steps**
1. **Split `InterruptedFileTest`** into two parameterized suites with disjoint lists and shared helpers (no duplicated bodies; note parameterized test names and gtest totals change):
   - `PacketInterruptedFileTest`: all 8 methods (`CutAnywhere`, `ZeroBytesAtTheEnd`, `DamagedLastUnit`, `ChangedByteAnywhere`, `Footer`, `MissingOrDoubledPacket`, `DamageIsStillAnError`, `Tools`), over packet codec cases.
   - `StreamInterruptedFileTest`: the same minus `Footer` and `MissingOrDoubledPacket`, over stream codec cases.
   Coverage preserved exactly (1.6.0: `8×14+6×7=154` vs `8×21−14=154`; 1.5.28: `8×9+6×6=108` vs `8×15−12=108`). Remove `if (isStream()) GTEST_SKIP()` from packet-only tests. Audit all remaining `GTEST_SKIP()` in `tests/`: W3 adds the `#ifdef __linux__` guard to `RepairTest.CopyToAFullDiskFails` in `repair_test.cpp` (W7 verifies no runtime gtest skips remain on Windows); `charconv_compat_test` locale skips — make locale availability explicit in gate.
2. **Old readers:** reuse existing `BCSV_REQUIRE_OLD_READER` (singular; `tests/compat/CMakeLists.txt:7`, default OFF, FATAL_ERROR at configure on missing tags; already ON in `ci.yml` for Linux). Add `-DBCSV_REQUIRE_OLD_READER=ON` to the Windows gate; document that a fresh gate clone must fetch release tags without `--no-tags` (contradiction with active-branch sync rule: use a **separate gate clone**, not our worktree). Required tags (all four): `v1.5.0`, `v1.5.25`, `v1.5.26`, `v1.5.27` (`_reader_versions 1.5.0 1.5.26 1.5.27`, `_repair_versions 1.5.25 1.5.27` in `tests/compat/CMakeLists.txt`); fetch them explicitly non-forced (`git fetch origin refs/tags/v1.5.0:refs/tags/v1.5.0 refs/tags/v1.5.25:refs/tags/v1.5.25 refs/tags/v1.5.26:refs/tags/v1.5.26 refs/tags/v1.5.27:refs/tags/v1.5.27`). Covers 7 skipped tests when absent (6 `OldReader.*` + `v16/file_convert_test.cpp:419`). Verify compat targets incl. `bcsv_old_repair_1.5.25`/`bcsv_old_repair_1.5.27` compile and tests pass under **both** MSVC 19.44 and 19.52 (MSVC 19.52 codegen defect risk B4).
3. **`UnclosedFileTest.RebuildIndexesTheCompleteRows`** (`unclosed_file_test.cpp:322-326`): remove the `EXPECT_LT(ms, 5000)` wall-clock assert; `rebuildWithin(…, 20s)` currently calls `_Exit(1)` on timeout, which would abort a directly-run gtest binary and truncate the XML/report. Rework deterministically as a **child-process timeout**: run the guarded rebuild in a child process (dedicated helper or a self-invocation with a gtest filter/env switch using the W3 argv-based process helper), wait with the bound, terminate the child and fail the test on timeout; never call `_Exit` in-process. Record the design in the commit.
4. **Skip-audit script `scripts/check_test_skips.py`** (reviewed design — must see the skips it gates):
   - Inputs: direct `bcsv_gtest --gtest_output=xml:<file>` XML; pytest JUnit XML per suite (`--junitxml`); optional CTest results. **Do not rely on `ctest --output-junit` for skips**: `gtest_discover_tests` makes each case a separate CTest test; `GTEST_SKIP` exits 0 → CTest reports Passed. pytest internal skips are likewise invisible in CTest JUnit; CTest `--output-junit` needs CMake ≥ 3.21 while project minimum is 3.20 — use direct gtest/pytest XML, and run CTest with `--no-tests=error` for non-gtest entries.
   - Allowlist keyed by platform+config (`windows-release`, `linux-release`, `sanitizer`), exact node IDs/patterns and reasons; **fail on stale allowlist entries** that no longer skip; fail on any skip not in the allowlist; fail on missing **required suites** per platform/branch (manifest, not optional `--strict`); detect **deselection** (e.g. `PYTEST_ADDOPTS=-k 'not zstd'` when `BCSV_ENABLE_ZSTD=OFF` shows fewer collected tests than expected) and compare executed counts against an expected-test-count manifest per platform/config (`#ifdef __linux__`/zstd-off tests are compiled out and invisible to skip auditing).
   - Self-test the script with synthetic gtest/pytest XML fixtures (injected skip, deselection, missing suite, stale allowlist entry, all-green case) as a pytest module.
   - Wire into gate docs; optionally add a CTest entry invoking it on a saved log directory.
5. **`docs/RELEASE_GATE.md`** (new; W7 owns; W6/W8 contribute paragraphs via integrator):
   - Required configuration per platform: Linux (GCC/Clang on HeavyHitter; zstd ON; comma-decimal locale `de_DE.UTF-8`/`fr_FR.UTF-8` installed or allowed locale skips), Windows MSVC 19.44 (VS 2022 17.14) and MSVC 19.52 (VS 2026 18.12), Release `/WX`, full `BUILD_TESTS/TOOLS/BENCHMARKS` including benchmark target compile, `BCSV_ENABLE_BATCH_CODEC=ON`, `BCSV_ENABLE_ZSTD=ON`, `BCSV_REQUIRE_OLD_READER=ON`; Python extras `pytest`, `pyarrow`, `pandas`, `numpy`, `pyyaml`, built `pybcsv`; state whether `python/tests` (not registered in CTest) and sanitizer presets are in the gate.
   - Commands (configure/build/test), direct `bcsv_gtest --gtest_output=xml`, pytest `--junitxml`, `ctest --test-dir … --output-on-failure --no-tests=error`, `python scripts/check_test_skips.py …`; skip allowlist policy (“0 failed, 0 unexpected skips”); per-platform expected test counts.
   - Document false-positive traps reviewed: CTest JUnit misses gtest skips; `pytest_cli_tools` has no `SKIP_RETURN_CODE` while `conftest.py` skips if binaries not found (ensure `BCSV_BUILD_DIR` always set); `helpers.py` turns any tool stderr containing `BCSV_ENABLE_BATCH_CODEC=OFF` into a skip (ensure batch ON, treat as unexpected); `pytest_parquet_tools`/`pytest_publishing_guards` exit 5 on missing deps ⇒ required-suite failure in gate, never allowlisted; `ctest -j` overlaps timing tests (run timing/perf tests serially or with dedicated label); W6 gap note; W8 tag hygiene; 1.5.25 known issues link.
   - Python skip cleanup: convert `pytest.importorskip("resource")` sites to explicit `skipif(sys.platform == "win32", reason="needs POSIX resource.setrlimit (RLIMIT_FSIZE)")`; precise reasons for `TestFileModes` (POSIX file modes), `test_versions.py` `stamped_tree` (needs Unix shell/`update_version.sh`), `benchmark/tests/test_benchmark_tools.py` 6 `@posix_only` tests; ensure every skip appears in allowlist with reason.
6. **Counts/README:** update `tests/README.md` counts and mentions of new test files (W4/W6) and split suites (W7).
7. Verification: full gtest zero skips on Windows both toolsets (after `#ifdef __linux__` guard/allowlist); pytest JUnit only allowlisted skips; `check_test_skips.py` returns 0 on gate logs and 1 on synthetic injected skip/deselection/missing suite/stale entry; old-reader tests run and pass with `BCSV_REQUIRE_OLD_READER=ON` on both toolsets (1.6.0); port shared pieces to 1.5.28 (old-reader tests 1.6-only; gate script/docs shared).

**Acceptance:** full gtest reports 0 skipped on Windows both toolsets for 1.6.0 (and 1.5.28); CTest/pytest only allowlisted skips or none with gate deps installed; gate script self-tests pass and fail correctly on synthetic regressions; `docs/RELEASE_GATE.md` complete; old readers verified on both toolsets; commit references T4/T7/P1.
**Dependencies:** W3 first (`unclosed_file_test.cpp`), merge after W3/W4.

---

### W8 — Release/process notes: 1.5.25 known issues, tag hygiene (P2, B4, P2)

**Scope (sole owner):** `docs/KNOWN_ISSUES_1.5.25.md`; tag-hygiene paragraphs supplied to W7's `docs/RELEASE_GATE.md`; PR descriptions.

**Steps**
1. Add `docs/KNOWN_ISSUES_1.5.25.md`: 1.5.25 is incompatible with MSVC 19.52 (bitset miscompile; fixed in 1.5.26+); its Windows gtest suite is red because of the `_popen` quoting bug and timing assertions (test fixes in 1.5.28+); users should use 1.5.27/1.5.28; mention the 1.6.0 wire-format gate (1.5 readers refuse 1.6 files). No library/tag changes.
2. **Report tag mismatch now** (not later): in the draft PR descriptions/maintainer comment include: local annotated `v1.6.0-rc.0` object `9fdce0a` → commit `ccf705b` vs `origin` tag object `162b841` → commit `32925e0`; `git fetch --tags` fails "would clobber existing tag"; `GetGitVersion.cmake` only fails on exact tag on HEAD; `git describe` prints misleading `v1.6.0-rc.0-28-g6316049`. Release manager resolves tags; we never touch them.
3. Tag/ref hygiene in `docs/RELEASE_GATE.md`: no `git pull`, `git fetch --tags`/`--force`, `git tag`/`tag -d`, config changes, `git worktree prune`/`gc` in the shared clone while branches are active; fetch branches with `--no-tags`; gate clone (with tags) is separate; release tags belong to the release manager.

**Acceptance:** reviewers accept wording; no tag operations performed; tag evidence included in PR body.

---

## 5. Execution plan, parallel streams and resources

### 5.1 Waves

| Wave | Content | Owner | Parallel with |
|---|---|---|---|
| 0 | Branch creation, plan draft, review iterations (round 1 done), push, draft PRs, maintainer base-policy question, push mirror branch | integrator | — |
| 1 | W2 (start first, long pole), W1 (layout C4702), W3 (test harness), W4 (UTF-8 JSON/Python), W5 (timing tests) | worker agents in separate worktrees | independent; W3 before W7; W5 owns direct_access/comprehensive files, W3 the rest |
| 2 | W6 (CsvWriter/gap), W7 (skip split + gate + unclosed bound) | W7 after W3 merged/branched | W6 parallel with W7 |
| 3 | Merge streams into primary in order W1 → W4 → W3 → W6 → W2 → W5 → W7; sync upstream again; port common commits to 1.5.28; full matrix local + HeavyHitter; update docs/plan §2/§9; final PRs | integrator | — |

Estimated worker time: W1 30–45 min; W2 45–90 min; W3 1.5 h; W4 45–60 min; W5 1–1.5 h; W6 45–90 min; W7 1–1.5 h. Wall-clock with 4–5 parallel workers: ~3–4 h + integration/verification (full builds/tests both toolsets/branches + HeavyHitter ∈ ~1.5–3 h).

### 5.2 Worker agent contract and file ownership

Each worker gets:
- Own git worktree `tmp/worktrees/ws-<id>` on branch `quality/ws-<id>-1.6.0` created from the current primary tip; writes only inside its worktree; old worktrees under `tmp/wt` and the mirror worktree are off-limits.
- The finding IDs, files, steps and acceptance checks from its workstream; the append-only rule for shared files (`tests/CMakeLists.txt`); explicit no-edit list (other workstreams' files, mirror worktree, `docs/plans/2026-12-31-test-hardening.md`, main clone, tags, `ci/*`).
- Local Windows build instructions (Appendix A). Focused target builds only, `--parallel 4`–`6`, one at a time under the build lock (§5.3). Heavy full builds/tests are run by the integrator.
- Commit locally after each green checkpoint and **push only `quality/ws-<id>-1.6.0`** explicitly; report SHAs + commands + evidence + `git status` clean in the final message. Report conflicts/blockers to the integrator; do not sync upstream, do not rebase pushed commits, do not merge into primary.

**File ownership (one owner per file; shared append-only files merged by integrator):**

| File(s) | Owner | Notes |
|---|---|---|
| `include/bcsv/layout.h`, `layout.hpp`, `tests/defects_1528_test.cpp` | W1 | W2 must not edit without approval |
| `include/bcsv/row.h`, `row.hpp`, `include/bcsv/codec_row/*`, `benchmark/src/bench_static_layouts.hpp` (fallback only), `benchmark/src/bench_codec_compare.cpp` (if needed) | W2 | headers differ per branch; verify both |
| `tests/test_temp_utils.h`, `tests/unclosed_file_test.cpp` (runner), `tests/repair_test.cpp` (incl. `#ifdef __linux__` for `CopyToAFullDiskFails`), `tests/test_cast.cpp`, `tests/v16/csv_cell_test.cpp`, `tests/codec_dispatch_test.cpp` | W3 | W7 merges after W3 and owns the split |
| `src/shared/json_escape.h`, `tests/json_escape_test.cpp` (new), `tests/integration/helpers.py`, `tests/integration/test_cli_tools.py` (JSON tests), Python subprocess/file encoding files | W4 | W6 adds a new `test_stdout_failures.py` if needed |
| `tests/direct_access_test.cpp`, `tests/layout_sync_test.cpp`, `tests/bcsv_comprehensive_test.cpp`, `tests/vectorized_access_test.cpp` | W5 | includes their relative scratch fix |
| `tests/csv_writer_fail_test.cpp` (new), optional `tests/integration/test_stdout_failures.py` (new) | W6 | provides gap text to integrator/W7 |
| `tests/unclosed_file_test.cpp` (split + rebuild bound), `tests/v16/old_reader_test.cpp`/compat docs, `scripts/check_test_skips.py` (new), `tests/known_skips.txt` (new), `docs/RELEASE_GATE.md` (new), `tests/README.md`, `tests/integration/test_cli_tools.py` (skip decorators only, after W4), `tests/integration/test_versions.py`, `benchmark/tests/test_benchmark_tools.py` | W7 | sole owner of unclosed split after W3; W6/W8 supply doc paragraphs; W4 must merge before W7 edits the Python skip lines |
| `docs/KNOWN_ISSUES_1.5.25.md` (new) | W8 | docs only |
| `tests/CMakeLists.txt` | shared, append-only | W3 (`BCSV_TOOL_DIR` if missing), W4/W6/W7 append; integrator resolves trivial merges |
| `docs/plans/2026-12-31-test-hardening.md` | integrator | nobody else edits |
| mirror worktree `tmp/worktrees/hardening-1.5.28` | integrator | workers never touch; integrator ports with `Port-1.5.28` trailer |

### 5.3 Support machines, scratch and build serialization

- **Local laptop (Windows 11, MSVC 19.44 + 19.52):** all Windows builds/tests. **One heavy build/test at a time** (~half of 22 threads because the user works on this machine). Build lock: `C:\ws\bcsv\tmp\build.lock` (directory) containing `owner`, `pid`, `started`; acquire by creating it (fail → wait/report), release when done; stale after 60 min may be cleared by the integrator only. Workers run focused target builds with `--parallel 4`–`6`; integrator runs full all-target builds/tests with `--parallel 8`. No two simultaneous builds. Reuse `C:\ws\bcsv\build\ninja-msvc-release\_deps\{googletest-src,googlebenchmark-src}` read-only; fall back to network fetch if absent.
- **Scratch/logs:** worktree-local `build/` and `tmp/` per worker; shared results in `C:\ws\bcsv\tmp\results\...`; never edit the main clone's worktree/config; `C:\ws\bcsv\tmp\` carve-out allowed only.
- **HeavyHitter (Linux x86_64, GCC 16.2.1 / Clang 23.1.7, jobgate):** Linux verification (full build + ctest for gcc and clang on both branches, `/dev/full` tests, installed package test). Use a dedicated checkout (`~/ws/bcsv-hardening` or `~/tmp/bcsv-hardening`), never disturb `~/ws/bcsv` at master. Push branch from origin, fetch with `--no-tags` for branch; for `BCSV_REQUIRE_OLD_READER=ON` fetch release tags explicitly non-forced (`git fetch origin refs/tags/v1.5.0:refs/tags/v1.5.0 refs/tags/v1.5.25:refs/tags/v1.5.25 refs/tags/v1.5.26:refs/tags/v1.5.26 refs/tags/v1.5.27:refs/tags/v1.5.27`) in that dedicated gate checkout. Commands as `ssh HeavyHitter 'bash -c "cd ~/ws/bcsv-hardening && ~/.local/bin/jobgate run --mem 8G --cpus 8 --max-wait 300 -- <cmd>"'`; declare `--mem/--cpus`; copy back only needed logs (`scp`); clean up. If off-LAN, stop and tell the user (WireGuard needs admin).
- **GitHub:** `gh` 2.104.0 authenticated as `webertob`; draft PR creation from pushed branches after plan acceptance + maintainer base-policy question; ask maintainer in PR comment; do not push to base branches.
- **xavier / xavier2 (192.168.178.79 / .92):** network resolves; SSH public-key auth denied for tested users (`xavier`, `tobias@`, `ubuntu@`, `nvidia@`). Ask the user for username/key now; optional ARM/Linux smoke build + gtest, non-blocking.

---

## 6. Verification matrix (per accepted change set)

Run on **both** branches: `quality/test-hardening-1.6.0` and mirror `quality/test-hardening-1.5.28` (where tests exist; 1.5.28 lacks v16/golden suites).

| Platform | Compiler / config | Build | Tests |
|---|---|---|---|
| Windows 11 local | MSVC 19.44.35228 (VS 2022 17.14), Release, `/W4 /WX`, batch+zstd ON, old readers ON (1.6.0) | `cmake --build <build>` (all targets: library, tools, tests, benchmarks, examples, compat, fuzz) | direct `bcsv_gtest --gtest_output=xml` full (0 failed, 0 unexpected skips); ctest `--no-tests=error` for non-gtest entries; pytest with `--junitxml` (pyarrow, pyyaml, pybcsv installed; parquet/publishing not skipped); cwd-independence filters from 3 cwds; timing tests 10× |
| Windows 11 local | MSVC 19.52.37029 (VS 2026 18.12), Release, `/W4 /WX` | all targets | same as above |
| Linux HeavyHitter | GCC 16.2.1 and Clang 23.1.7, Release `/Werror` (project default), zstd ON, old readers ON, locales installed | all targets incl. benchmarks | direct gtest XML + pytest JUnit + ctest full (incl. `/dev/full`, rlimit, installed package); skip audit + expected counts |
| Linux HeavyHitter | Debug or sanitizer if time permits (optional) | `bcsv_gtest` | focused |

- Logs under `tmp/results/<platform-config>/` and summarised in §9.
- Skip audit requirement: after W4/W7, Windows full gtest = 0 skipped (with `#ifdef __linux__` guard for the full-disk test); CTest/pytest only allowlisted skips or none with gate deps installed; `check_test_skips.py` returns 0 and fails on synthetic unexpected skip, deselection, missing suite, stale allowlist entry.
- Per-platform expected test count manifests recorded in `docs/RELEASE_GATE.md`; CTest runs `--no-tests=error`.

---

## 7. Release-gate checklist (definition of release-ready for this work)

- [ ] Findings re-checked on freshly merged `origin/ci/1.6.0-diag2` and `origin/ci/1.5.28`; §2 statuses updated.
- [ ] W1–W8 complete/accepted; worker branches merged; mirror branch contains common fixes (with `Port-1.5.28` trailers); both `quality/*` branches pushed and tracking verified; base branch exists (`git ls-remote`); tag-mismatch evidence reported to maintainers now.
- [ ] MSVC 19.44 and 19.52 Release `/W4 /WX` **all-target** builds pass on both branches (including `bench_macro_datasets`, `bench_codec_compare`, and `tests/compat`/`tests/fuzz` where present — 1.6.0 only).
- [ ] Direct gtest XML on both branches/toolsets: 0 failed, 0 skipped or only checked-in platform/config-keyed allowlist entries; after W7: 0 skips on Windows.
- [ ] CTest (`--no-tests=error`) + pytest JUnit: 0 failed, 0 unexpected skips; required suites (`pytest_parquet_tools`, `pytest_publishing_guards`) run and pass in gate; `/dev/full`/rlimit tests pass on Linux; old-reader tests run with `BCSV_REQUIRE_OLD_READER=ON` on both Windows toolsets; `check_test_skips.py` self-tests pass and rejects injected skip/deselection/missing suite/stale entry; expected test counts match manifest.
- [ ] Linux GCC/Clang full build + ctest on HeavyHitter passes (or documented pre-existing failures with evidence).
- [ ] Timing tests stable (10/10); no wall-clock competition assertions remain in gtest (only the documented LayoutSync scaling-ratio check); cwd matrix passes; no shell-based tool spawning or cwd-created scratch.
- [ ] Plan §2/§9/§10 updated; PR descriptions updated; branches pushed; no tags/`ci/*` branches modified; no maintenance actions outside approved scope; CI-workflow change (if any) is a separate PR to `master`.
- [ ] Maintainer confirmed PR base policy; PRs marked ready only when above gate passes; maintainers merge.
- [ ] Reviewers accepted the final plan and the resulting diff (review log below).

---

## 8. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| Upstream `ci/1.5.28` / `ci/1.6.0-diag2` move frequently (even during this plan) | merge conflicts, stale fixes | integrator-only event-driven sync (§3.2), fetch `--no-tags` without trailing refspec, merge before every push, re-check findings before work, small upstream-first resolution, drop duplicates only after test proof, log every sync. |
| Another session uses the same local clone (`C:/ws/bcsv`) and local tags; `git fetch --tags` conflicts | clobbering tags, branch confusion, interrupted terminal commands | own worktrees; never switch/edit main checkout; `--no-tags`; never modify tags/config; ban `worktree prune`/`gc`; build lock; report tag mismatch to maintainers now and in PR body. |
| W2 Option A touches library headers (`RowStatic`, codec copy ctors) | copy/move semantics regression | elementwise copies verified by probes; full gtest + writer/reader/direct-access tests on both toolsets/branches; `RowCodecFlat001` already fine; fallback Option B documented for review; no bench container changes (`HARNESS_REVISION` unchanged). |
| C4702 fix changes empty-`LayoutStatic` behavior/messages or leaves `operator==` warning | test/build regressions | keep identical exception type/message; fix `operator==`; `EXPECT_THROW` only; `/WX` build of test TU on 19.44; full build both toolsets. |
| Local MSVC builds saturate laptop / time out / conflict with active session | slow workers, flaky timing tests | build lock `tmp/build.lock` (one heavy build at a time; workers focused `--parallel 4`–`6`; integrator full `--parallel 8`); deterministic timing tests; HeavyHitter only for Linux; no simultaneous builds across worktrees. |
| HeavyHitter unreachable (off LAN) or tags missing | no Linux verification / old-reader tests skip | test reachability once; ask user for WireGuard if needed; dedicated gate checkout with explicit non-forced tag refspecs; `jobgate --max-wait 300`; fallback document pending Linux verification. |
| xavier credentials unavailable | no ARM smoke | optional; ask user now; non-blocking. |
| W3/W7 overlap in `unclosed_file_test.cpp`; W4/W5/W6 shared files | merge conflicts | ownership table §5.2; W7 branches after W3 merges; W5 owns its files; W6/W4 append-only shared files; integrator merge order W1→W4→W3→W6→W2→W5→W7. |
| Portable write-failure tests add production hooks or unworkable pipe spike | API/ship cleanliness / wasted time | CsvWriter via existing `open(std::ostream&)`; spike re-scoped to stdout-pipe close; no production hooks without approval; fallback documented POSIX-only gap in `docs/RELEASE_GATE.md`. |
| Skip-audit gives false confidence (CTest JUnit misses gtest skips, pytest skip/deselection invisible) | release gate green while tests skipped | gate script reads direct gtest XML + pytest JUnit XML; detects deselection and expected counts; self-tests with synthetic logs; required suites manifest; no allowlisted module skips for parquet/publishing; `ctest -j` handling for timing tests. |
| CI workflow change destabilizes active branches | interference with release | not included in PR to `ci/*`; separate PR to `master` after maintainer approval; gate script + docs cover the local gate meanwhile. |
| Gate script requires `ctest --output-junit` (CMake ≥ 3.21) while project min is 3.20 | gate fails on floor CMake | use direct gtest/pytest XML for skip detection; CTest only with `--no-tests=error` (available in 3.20) and parse console/return codes or gate docs note ≥3.21 for JUnit. |
| Performance regression from test/build changes | benchmark claims | changes are test/build-only except compile-time `if constexpr` (layout.h) and elementwise copy ctors (row/codecs); run smoke benchmarks + compare_versions if library touched; no methodology change. |

---

## 9. Status / sync log

| Time (local) | Event | Upstream tips merged / SHAs | Result |
|---|---|---|---|
| 2026-12-31 | Plan drafted; branches created from fresh tips; fetch availability checked (the previous entry claimed the broken fetch command was verified — **corrected**: `git fetch origin --prune --no-tags` without trailing `origin` is the verified form) | 1.6.0 `a8a3e11`; 1.5.28 `7a71d07` | Draft commit pushed `6316049` to `origin/quality/test-hardening-1.6.0`; `quality/test-hardening-1.5.28` created, not pushed |
| 2026-12-31 | Review round 1 completed (reviewers #1 REVISE, #2 REVISE, #3 ACCEPT WITH MINOR CHANGES); plan revised (iteration 1); findings re-verified on both tips during review; B2 root cause rewritten; tag-mismatch evidence recorded for maintainers | `a8a3e11` / `7a71d07` (review session observed upstream moving) | Iteration-1 commit `7ce5660` pushed to `origin/quality/test-hardening-1.6.0`; cherry-picked to mirror as `a8dbbe5` and pushed to `origin/quality/test-hardening-1.5.28`; both tracking verified |
| 2026-12-31 | Review round 2 completed: #1 REVISE (W1 `operator==` needs `else` form), #2 REVISE (B1 sequential count per codec, B2 add `v1.5.25` tag, B3 `repair_test.cpp` owner, B4 child-process timeout, minors), #3 ACCEPT (C1–C4 corrections) | `a8a3e11` / `7a71d07` (no merge yet; active branches kept moving — sync before implementation) | Iteration-2 corrections applied (`0164395` primary / `f8e3336` mirror); round 3 acceptance recorded below |
| 2026-12-31 | Review round 3: #1 **ACCEPT**, #2 **ACCEPT**, #3 **ACCEPT**; upstream sync ran (`git fetch origin --prune --no-tags`; both quality branches already up to date with `ci/1.6.0-diag2` `a8a3e11` / `ci/1.5.28` `7a71d07`; `ci/1.6.0-rc.1` `d8e37d1` observed) | `a8a3e11` / `7a71d07` | Plan approved; maintainer base-policy question raised in this session 2026-12-31 (provisional PR bases `ci/1.6.0-diag2` and `ci/1.5.28`, final target `master`); draft PRs opened next, then Wave 1 workers launched |

| 2026-12-31 | Wave 1 workers completed in parallel worktrees: W1 `44a21dc` (B1 layout), W2 `eaf4a8d` (B2 290-col copy ctors), W3 `35052ec` (harness), W4 `e4b5c4d` (JSON UTF-8/Python), W5 `b0d09c7` (deterministic timing). Each pushed to `quality/ws-w*-1.6.0`. Integrator merged them into primary: W1/W4/W3/W2/W5 merges → `f475467`. | bases `a8a3e11` / `7a71d07` | Primary built on MSVC 19.52 had two merge-integration issues: `bcsv_test::detail` clashed with `bcsv::detail` in `tests/v16/footer_metadata_test.cpp` (fixed by renaming helper namespace to `process_detail`) and W7 timeout helper needed the same rename. |
| 2026-12-31 | Wave 2 workers: W6 `44e9cec` (CsvWriter + stdout-pipe failure tests, 4/4 pytest pass both toolchains), W7 `6852fc5` (split + skip gate + child rebuild timeout), merged → `60ce9e9`. Synced `origin/ci/1.6.0-diag2` `3451402` → `6f447bc`. Fixed `process_detail` rename in `test_temp_utils.h`/`unclosed_file_test.cpp` (`83aedc2`); updated gate manifest/docs (`66e87de`, observed Windows gtest count 3034). Pushed primary. | `3451402` merged | **MSVC 19.52 Release `/W4 /WX` all-target build + old-reader compat targets: `build_verify.bat` exit 0** (including `bench_macro_datasets`, `bench_codec_compare`, `bcsv_gtest`, `bcsv_rebuild_child`, 4 old-reader/repair binaries). Focused gtest: 151 tests / 8 suites pass; split/locality/unclosed: 214 tests / 4 suites pass; pytest `test_stdout_failures.py`+`test_check_test_skips.py` 14 pass; `test_cli_tools.py -k json_output` 2 pass (0 skipped). Full gtest/pytest/CTest gate and MSVC 19.44 all-target build still pending. |
| 2026-12-31 | 1.5.28 port worker on `ws-port-1.5.28`: ported W2–W8 common subset (commits `9ee5287` W2, `0519108` W3, `af61f2d` W4, `1ab1610` W5, `cbb3678` W6, `d4e400f` W7, `2e447e1` W8 doc, `7b7ff12` derived Linux count); mirror branch fast-forwarded to `7b7ff12` and pushed (`quality/test-hardening-1.5.28`). 1.5.28 known_skips counts are derived (Windows 1261, Linux 1267, parquet count TODO); full 1.5.28 gate pending. W8 `docs/KNOWN_ISSUES_1.5.25.md` copied to primary. | mirror base `0e590fc` (W1) + port `7b7ff12` | Draft PRs #11 (`ci/1.6.0-diag2`) and #12 (`ci/1.5.28`) opened with plan, findings and maintainer questions (PR base policy, tag mismatch report). Next: full gate both toolsets/branches, HeavyHitter GCC/Clang run (4 tags, linux count), PR body/status updates, maintainer answer on base. |

| 2026-12-31 | Gate run 1.6.0 primary Windows (`quality/test-hardening-1.6.0`): MSVC 19.52.37029 (VS 2026) and MSVC 19.44.35228 (VS 2022), Release `/W4 /WX`, all 206 targets including `bcsv_old_reader_1.5.0/1.5.26/1.5.27` and `bcsv_old_repair_1.5.25/1.5.27` compat binaries | `1dcf776` | Builds both exit 0. Direct gtest XML: MSVC 19.52 **3034/3034 passed, 0 failed, 0 skipped** (1005 s); MSVC 19.44 **3034/3034 passed, 0 failed, 0 skipped** (1150 s). Pytest: 11 suites 0 failed, only 31 allowlisted POSIX skips (`cli_tools` 10, `benchmark_tools` 10, `versions` 11); `pytest_parquet_tools` 42 passed with locally built `pybcsv` 1.6.0rc2.dev42 (`pip install ./python`); non-gtest CTest 16/16 on both. `scripts/check_test_skips.py --profile windows-release`: **RESULT: PASS** on both toolsets. |
| 2026-12-31 | Gate run 1.6.0 primary Linux on HeavyHitter x86_64: GCC 16.2.1 and Clang 23.1.7, Release `-Werror`, all targets incl. benchmarks, old-reader tags `v1.5.0/25/26/27` fetched explicitly into the gate clone | `1dcf776` | GCC build exit 0 (190 targets, 0 warnings); Clang build exit 0 (170 targets) with `-DCMAKE_CXX_FLAGS=-Wno-error=c2y-extensions` because the fetched googlebenchmark v1.9.1 header uses `__COUNTER__` under its own `-Wpedantic -Werror` on Clang 23 (`-Werror,-Wc2y-extensions`; 124 occurrences, all in the third-party header, 0 other Clang warnings; BCSV code `-Werror` clean). Direct gtest XML: GCC **3042/3042 passed, 0 failed, 0 skipped** (45.6 s); Clang **3042/3042 passed, 0 failed, 0 skipped** (48.2 s). Pytest 12 suites incl. `pytest_installed_package` 5 and `pytest_parquet_tools` 42 (pybcsv built from `./python` in `.venv`): all passed, **0 skipped** on both compilers. Non-gtest CTest 17/17 on both. `scripts/check_test_skips.py --profile linux-release`: **RESULT: PASS** on both. |
| 2027-01-01 | Supplementary ARM verification of 1.6.0 primary on aarch64 Jetson Xavier 2 (GCC 13.3.0, Ubuntu 24.04 container `bcsv-ci:noble`, CPUS=4 `MEM=4g` `JOBS=2`, bundle with tags, base commit `1dcf776`) | `1dcf776` | **PASS**: `pip install ./python` (811 s), cmake configure (3 s), Release build `-j2` with `BCSV_REQUIRE_OLD_READER=ON`, benchmarks OFF (3141 s, **0 compiler warnings**), `ctest -j2` **3071/3071 passed** in 744 s (gtest cases, C API, examples, pytest suites incl. pybcsv built from this tree), `python/tests` 1293 passed, 8 skipped (6 stream index-by-stream + 2 optional polars stubs; outside the release gate) in 175 s. Artifacts archived in `tmp/gate/1.6.0-xavier2-arm64/`. `xavier1` (192.168.178.79) is reachable via HeavyHitter ssh with g++-13 + cmake, but has no `bcsv-ci` container image/harness; xavier2 provided the ARM verification (xavier1 not run to save the additional ~1 h build). |

(Filled in during execution: every sync, merge, push, gate result with SHA.)

---

## 10. Review log

| Iteration | Reviewer(s) | Verdict | Key findings / required changes | Disposition |
|---|---|---|---|---|
| 1 | #1 MSVC/build/library correctness | **REVISE** | B2 root cause was wrong: only `RtlWaveformLayoutStatic` (290 cols); `RowStatic` copy/move + `RowCodecZoH001`/`RowCodecDelta002` copy ctors via dispatch clone; 41-type tuple is suffix; `std::vector<RowStatic>` in `toStaticPool`; other 14 layouts fine. Fix strategy: Option A (library elementwise copy ctors) or Option B (19.44 gate for rtl_waveform, signed off). W1 keep existing message `"LayoutStatic::Column index out of range"`, fix latent `operator==` C4702, guard test with `EXPECT_THROW`. Full all-target builds on both toolsets/branches (not just bcsv_gtest). `bench_gate_workloads` 1.6.0-only; `--iterations=1`; App A add VS 2026 vcvars; §3.2 fetch command had trailing `origin`; W7 existing option is `BCSV_REQUIRE_OLD_READER` (singular); 1.5.28 harness is same refactored harness. | Incorporated in iteration 1 (§2, W1, W2, W7, §3.2, Appendix A) |
| 1 | #2 Test design/QA/release gate | **REVISE** | W5 direct-access test semantics: `read()` returns false, `readNext()` throws, parameterize codecs (PACKET/PACKET_LZ4/batch × Flat/Delta; default helper is PACKET_LZ4+Delta), corrupt last byte of 8-byte checksum, add control + complementary packet k+1 check; LayoutSync threshold ≤15× both inputs with median/min 5 + floor; rename `Performance_FlexibleVsStatic`; add missed timing asserts (`CompareIndividualVsBulk`, `RebuildIndexesTheCompleteRows` 5 s/`_Exit`); W4 tool JSON fields (only bcsvValidate has column names), independent UTF-8 oracle, extra cases, csv open encoding; complete skip inventory (resource sites, TestFileModes, test_versions, posix_only benchmark tests, charconv locales, `#ifdef __linux__` invisible, zstd/32-bit/etc.); W7 zero-skip contradiction (RepairTest /dev/full skip); old-reader `BCSV_REQUIRE_OLD_READER`; skip-audit must parse direct gtest XML + pytest JUnit (CTest JUnit misses gtest skips), detect deselection, stale allowlist entries, required suites manifest, self-tests; CsvWriter contract (open true, writeRow no throw, close throws runtime_error + getErrorMsg, idempotent close; timeout/dtests); W6 spike re-scope to stdout pipe; W3 includes `v16/csv_cell_test.cpp` `std::system` and relative scratch in comprehensive/codec_dispatch/direct_access; commands cwd fixes; gate false positives list. | Incorporated in iteration 1 (W3–W7, §2 T4/T5/T7, §6, §7, §8) |
| 1 | #3 Process/git/parallel workflow | **ACCEPT WITH MINOR CHANGES** | Fix fetch command and §9 claim; ban `git pull`/`--tags`/config/worktree prune/gc; upstream rule (only own `origin/quality/*`; 1.6.0 tracks origin/quality after push, 1.5.28 not pushed yet); call out `master` as final target and get maintainer confirmation of PR base, fallback if `ci/*` deleted; port ownership (workers never touch mirror; `Port-1.5.28` trailer; SHAs differ); worker pushes own branch explicitly vs integrator owns primary/mirror pushes; pushed = never rebased; complete per-file ownership table incl. tests/CMakeLists, RELEASE_GATE, tests/README counts; unify build serialization (one heavy build at a time, lock file path/protocol); define scratch/log carve-out; HeavyHitter dedicated checkout, explicit non-forced old-reader tag refspecs, `--max-wait 300`; report tag mismatch now; CI workflow edit separate PR to `master` after approval. | Incorporated in iteration 1 (§3, §5, §8, §9, §10, Appendix B) |
| 2 | #1 MSVC/build/library correctness | **REVISE** (one small blocker) | W1 step 3: unbraced early `return true;` in `operator==` followed by the loop re-creates C4702 (4 warnings on 19.44 `/W4 /O2`); `else`-delimited `if constexpr` compiles clean under `/WX`. Nits: `row.h` line numbers differ per branch; add `--iterations=1` to `bench_codec_compare` smoke commands; stale status text; `benchmark_codec_compare.cpp` → `benchmark/src/bench_codec_compare.cpp`; W1 compat/fuzz tests exist on 1.6.0 only; `bench_codec_compare.cpp` differs by 1 comment line, not 2. | All applied in iteration 2 |
| 2 | #2 Test design/QA/release gate | **REVISE** (4 blockers) | B1: sequential delivered-row count is codec-dependent — `PACKET_001`/`PACKET_LZ4_001` deliver **all rows of damaged packet k** (`index[k+1].first_row`, or `rowCount()` if last) before the checksum is read at the terminator (`file_codec_packet001.h:447-461`), then throw; batch delivers rows before packet k (`index[k].first_row`) and throws at the boundary (`file_codec_packet_batch001.h:845,891`); direct-access `read` returns false for all. B2: old-reader tag fetch needs `v1.5.25` too (four tags: `v1.5.0`, `v1.5.25`, `v1.5.26`, `v1.5.27`). B3: `RepairTest.CopyToAFullDiskFails` guard assigned to W3 (owns `repair_test.cpp`), not W7. B4: W7 must use a child-process timeout, no in-process `_Exit` (truncates direct gtest XML/suite). Minors: `bcsvCast --json` also emits column names; `csv2bcsv`/`bcsv2csv` `--benchmark --json` emit JSON on stderr; `helpers.py::csv_rows` uses `read_text`; make `CompareIndividualVsBulk` informational; put corrupt helper in shared test header (1.6-only v16 helper unavailable on 1.5.28). | All applied in iteration 2 |
| 2 | #3 Process/git/parallel workflow | **ACCEPT** | C1: add `refs/tags/v1.5.25:refs/tags/v1.5.25` to HeavyHitter tag fetch; C2: refresh branch/status SHAs (primary `7ce5660`, mirror `a8dbbe5`, tracking verified); C3/C4: reword base-confirmation sentence (drafts open provisional `ci/*` with question in PR body; re-target on answer), add `ci/1.6.0-rc.1` fallback, add W3 to `tests/CMakeLists.txt` shared row, note W4→W7 handoff on `tests/integration/test_cli_tools.py`; maintainer base question acceptable as documented condition, must not block implementation, must be raised and dated in §9 before workers start. | C1–C4 applied in iteration 2; §10 acceptance recorded after round 3 |
| 3 | #1 MSVC/build/library correctness | **ACCEPT** | All round-2 items verified applied: `operator==` else form, per-branch `row.h` line numbers, `--iterations=1`, status SHAs, paths, 1.6-only compat/fuzz, 1-line codec_compare diff. No contradictions; non-blocking notes only. | Plan approved |
| 3 | #2 Test design/QA/release gate | **ACCEPT** | Verified B1 codec-dependent counts against `file_codec_packet001.h:447-461` and `file_codec_packet_batch001.h:845,891`; B2 four tags; B3 W3 guard; B4 child-process timeout; all minors (bcsvCast columns, stderr JSON, read_text, informational CompareIndividualVsBulk, shared corruption helper). Non-blocking notes only (T4 workstream cell, new helper header ownership). | Plan approved |
| 3 | #3 Process/git/parallel workflow | **ACCEPT** | Verified C1 four tag refspecs; C2 SHAs/tracking clean; C3 base wording + fallback; C4 ownership/handoff. Noted header SHAs lag one commit and §9 push SHA to record at approval commit. | Plan approved |

Reviewer roles (subagents, read-only): #1 MSVC/build/library correctness; #2 test design/QA/release gate; #3 process/git/transparency/parallel workflow. At least two iterations until all accept; acceptance recorded here before implementation workers start.

Mandatory before implementation starts: (a) this §10 records acceptance of all three reviewers; (b) corrected §3.1/§3.2 commands committed and pushed; (c) both `quality/*` branches pushed and tracking verified (mirror branch included); (d) maintainer base-policy question raised and documented (provisional base `ci/*`, final `master`).

---

## Appendix A — Local Windows build/test commands (for workers)

Use VS 2022 `vcvars64.bat` for MSVC 19.44 and VS 2026 `vcvars64.bat` for MSVC 19.52 (`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat`, verified present). Shared terminal can interleave with another session's commands while the other session is active — avoid long foreground compiles there; use own worktree terminal/jobs and the build lock.

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S <worktree> -B <worktree>\build\msvc1944 -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl ^
  -DCMAKE_MAKE_PROGRAM="C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST="C:\ws\bcsv\build\ninja-msvc-release\_deps\googletest-src" ^
  -DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK="C:\ws\bcsv\build\ninja-msvc-release\_deps\googlebenchmark-src" ^
  -DPython3_EXECUTABLE="C:\Users\weber\AppData\Local\Programs\Python\Python313\python.exe"
cmake --build <worktree>\build\msvc1944 --target bcsv_gtest bench_macro_datasets bench_codec_compare --parallel 4
```

- MSVC 19.52: call VS 2026 `vcvars64.bat` and use a separate build dir `build\msvc1952` (same options).
- Final state must be default `BCSV_WERROR=ON`; `-DBCSV_WERROR=OFF` only for diagnosis.
- Canonical CTest cwd for discovered tests is `<build>\tests`; run gtest from `<build>` (`bin\bcsv_gtest.exe`), from `<build>\tests` (`..\bin\bcsv_gtest.exe`), or from repo root (`<worktree>\build\<config>\bin\bcsv_gtest.exe`). `ctest --test-dir <build> --output-on-failure --no-tests=error --timeout 600`; for skip auditing use direct `bcsv_gtest --gtest_output=xml:<file>` + pytest `--junitxml=<file>` (CTest JUnit misses gtest skips).
- Python: `python -m pip install pytest pyarrow pandas numpy pyyaml` already available; pybcsv build optional for parquet module tests.
- Build lock: `C:\ws\bcsv\tmp\build.lock` directory with `owner`/`pid`/`started`; acquire by exclusive create, release when done; stale >60 min cleared by integrator only. One heavy build/test at a time on the laptop; workers `--parallel 4`–`6`; integrator full builds `--parallel 8`.
- Fetch/Lock notes: `git fetch origin --prune --no-tags` (never `--tags`/`git pull`); do not touch `C:/ws/bcsv` worktree/config/tags/tmp/wt; scratch allowed under your worktree `tmp/`/`build/` and `C:\ws\bcsv\tmp\` only.
- HeavyHitter: `ssh HeavyHitter 'bash -c "cd ~/ws/bcsv-hardening && ~/.local/bin/jobgate run --mem 8G --cpus 8 --max-wait 300 -- <cmake/ctest>"'`; explicit non-forced tag fetches for old readers in that dedicated checkout: `git fetch origin refs/tags/v1.5.0:refs/tags/v1.5.0 refs/tags/v1.5.25:refs/tags/v1.5.25 refs/tags/v1.5.26:refs/tags/v1.5.26 refs/tags/v1.5.27:refs/tags/v1.5.27`; `scp` results back; clean up; if off LAN, tell the user.

## Appendix B — Objects for change

| File | Workstream |
|---|---|
| `include/bcsv/layout.h`, `include/bcsv/layout.hpp`, `tests/defects_1528_test.cpp` | W1 |
| `include/bcsv/row.h`, `include/bcsv/row.hpp`, `include/bcsv/codec_row/*`, `benchmark/src/bench_static_layouts.hpp` (fallback only), `benchmark/src/bench_codec_compare.cpp` (if needed) | W2 |
| `tests/test_temp_utils.h`, `tests/unclosed_file_test.cpp` (runner; split in W7), `tests/repair_test.cpp`, `tests/test_cast.cpp`, `tests/v16/csv_cell_test.cpp`, `tests/codec_dispatch_test.cpp`, `tests/CMakeLists.txt` (BCSV_TOOL_DIR if missing) | W3, W7 |
| `src/shared/json_escape.h`, `tests/json_escape_test.cpp` (new), `tests/integration/helpers.py`, `tests/integration/test_cli_tools.py` (JSON tests), `benchmark/**/*.py`, `python/tests/**` | W4 |
| `tests/direct_access_test.cpp`, `tests/layout_sync_test.cpp`, `tests/bcsv_comprehensive_test.cpp`, `tests/vectorized_access_test.cpp` | W5 |
| `tests/csv_writer_fail_test.cpp` (new), optional `tests/integration/test_stdout_failures.py` (new) | W6 |
| `scripts/check_test_skips.py` (new), `tests/known_skips.txt` (new), `docs/RELEASE_GATE.md` (new), `tests/README.md`, `tests/v16/old_reader_test.cpp`/compat docs, `tests/unclosed_file_test.cpp` (split) | W7 |
| `docs/KNOWN_ISSUES_1.5.25.md` (new) | W8 |
| `docs/plans/2026-12-31-test-hardening.md` | integrator |
| mirror worktree `tmp/worktrees/hardening-1.5.28` | integrator only |
