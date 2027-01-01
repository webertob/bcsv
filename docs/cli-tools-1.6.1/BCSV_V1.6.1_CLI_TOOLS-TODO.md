# BCSV 1.6.1 — CLI Tools TODO and Development Plan

**Status:** actionable plan — 2027-01-01
**Target:** BCSV 1.6.1, tools + library additions, no wire-format change
**Related:** [discussion](BCSV_V1.6.1_CLI_TOOLS.md) ·
[architecture](BCSV_V1.6.1_CLI_TOOLS_ARCHITECTURE.md) ·
[requirements and usage](BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md)

---

## 1. Platform strategy — where to start

**Decision: develop and performance-gate on Linux x86_64 first; keep Windows and macOS
building and smoke-tested from the first work package; do platform-specific polish last.**

| Order | Platform | Role in the plan |
|---|---|---|
| 1 | **Linux x86_64** | Primary development and performance-gate platform |
| 2 | **Windows** (native, and WSL2/container when the developer laptop is Windows) | Secondary, must stay green; gets explicit binary-stdio, argv-encoding and PowerShell tests in WP7 |
| 3 | **macOS** (CI `macos-latest` ARM64) | POSIX-like; smoke tests only; docs examples checked for BSD-tool differences |

### Why Linux first

1. **The performance baseline exists there.** All numbers the gates are calibrated
   against (`benchmark/BENCHMARK_REPORT_1.6.0.md`: `open()` µs table, 1.3 GB/s
   `convertFile`, 17 ms / 0.13 ms random row, 29–34 MiB RSS) were measured on Linux
   x86_64 with GCC. Comparing a Windows NTFS+Defender run against a Linux baseline mixes
   the implementation with the filesystem — gates would need per-OS baselines before any
   tuning is trustworthy.
2. **The reference pipelines are shell pipelines.** `grep`/`xargs -0`/`jq`/`git` merge
   drivers are the intended usage. Developing in bash with GNU tools makes the
   integration tests (and the documentation examples) the primary test surface; on
   Windows those pipelines need a translation layer (Git Bash or PowerShell) that
   obscures pipeline bugs (PowerShell 5.1 text-decodes native stdout).
3. **Low-noise measurements.** Metadata probes at ~10 µs/file are dominated by
   filesystem and antivirus latency on Windows. Scanning 10 000 files on Linux gives
   reproducible numbers to tune `FileList` and `probeMetadata`.
4. **Filesystem semantics are predictable.** Case sensitivity, symlinks without
   privileges, rename over an open file — the design's assumptions hold; Windows
   divergences become explicit, testable exceptions instead of surprises.
5. **Standards compliance is configurable.** `-Wall -Wextra -Wpedantic -Werror` on GCC
   and Clang catches portability problems in header-only L1 code early; MSVC and Apple
   Clang run in CI afterwards.

### Why Windows must stay green from day one, not be left to the end

- The developer's working machine is Windows; a tool the author cannot run locally while
  developing is a tool developed blind. Two options, both acceptable:
  - **WSL2 or a Linux container on the laptop** for the primary loop (recommended: build
    in `build/linux-*` inside WSL/container, run gates there), plus a **native Windows
    build** in the same work package so both compile paths are never more than one
    change apart; or
  - Native Windows development with Linux gates run in CI (`ci.yml` supports on-demand
    dispatch on `ubuntu-latest`, `windows-latest`, `macos-latest` — push a `ci/<topic>`
    branch to run it).
- The known Windows-specific surface is small but real and is scheduled explicitly in
  **WP7**: `_setmode` for `-`, UTF-8 argv/output, `--null` handling, rename-over-open-file
  behaviour for `--in-place`, CRLF-free JSONL/CSV, docs and git config commands.
- `scripts/install.sh` installs tools to `$PREFIX/bin` on Linux; Windows ships the
  binaries built by the existing CMake presets (no new installer work needed).

### Why macOS last

macOS is POSIX and shares nearly all of Linux's behaviour; the differences are tooling
in documentation examples (`/usr/bin/time -l` vs `-v`, BSD `stat`, no `ldconfig`,
`brew` paths) and Apple Clang warnings. CI `macos-latest` already builds the project;
adding the tool smoke tests to it is enough for 1.6.1, and the docs' "macOS" notes are
written in WP7 with the documentation pass.

---

## 2. Synergy-first sequencing — how the plan cuts development time

The plan is ordered so that **nothing is built twice**. The dependencies below make the
tools thin; building tools before the shared pieces would multiply their cost by 3–5×.

### 2.1 Synergy ledger

| Shared piece | Built in | Without sharing | With sharing | Saves |
|---|---|---|---|---|
| `probeMetadata()` | WP0 | `bcsvGrep`, `bcsvSed`, `bcsvCompare`, `bcsvPatch`, `bcsvMerge`, `bcsvCatalog` each open with `Reader::open()` (slow: footer verify + codec + stats) or reimplement header parsing | one probe, one cost model, one test suite | 5× duplicate implementation; and 2–5× runtime of every metadata scan |
| `MetaFilter` (`--where-meta`, `--key/--value`) | WP1 | flag parsing + glob/value/type semantics in grep, sed, compare, catalog | one parser, one filter | ~3× of one component (~200 lines) |
| Sampler VM string functions + `--param` | WP1 | a grep-specific matcher and sed-specific parser | VM compiles once for grep (`-c`), sed edits and `bcsvSampler` | 1 parser/compiler instead of 2–3; `bcsvSampler` gains features for free |
| `FileList` | WP1 | dir walk in grep, sed, catalog; ad-hoc in user scripts | one walker with `--null`, `--files-from -`, sorting, symlink policy | 3 identical walkers (~150 lines each) → 1 |
| `RowScanner` (seq, `--rows`, parallel) | WP1 | sequential loop in grep, diff, hash pass, patch apply, merge write | one traversal core; range and parallel support added once | the hard part (parallel packets, window predicates, stats) once rather than 4× |
| `Output` (text/jsonl/csv) + `json_escape.h` | WP1 | JSON emit code in each tool | one emitter, stable schema, one set of tests | ~4 × 100 lines + consistent agent contract |
| `RowSink` + `writeViaTemp` + read-back verify | WP1/WP3 | output plumbing in sed, patch, merge | one writer wrapper, one no-rewrite-if-equal rule | ~3 × 120 lines |
| `rowFingerprint()` | WP2 | diff alignment, patch base check, merge identical-change test each need "same row?" (possibly different, incompatible definitions) | one definition, codec-independent, tested for stability | correctness risk removed; ~150 lines × 3 |
| `Hunk` model + alignment engine | WP2 | diff output, patch apply, merge combine each inventing hunk semantics | one model used by all three | the largest single saving: alignment + hunk math ~600 lines shared by 3 tools |
| `Metadata::encode` as patch manifest | WP2 | JSON manifest + hand-written JSON parser for apply | reuse existing encode/decode (derived from `Metadata` type rules) | avoids a JSON parser (ADR-0015) and its tests; determinism free |
| Metadata edit tiers (`editMetadataInFile`) | WP0/WP3 | sed implements in-place logic; patch reimplements metadata-only apply | one tier chooser used by both; crash semantics tested once | ~250 lines + crash tests × 2 → 1 |
| `bcsvPatch` metadata-only apply | WP3 | patch apply rewrites the whole file for a metadata change | routes through tiers (T1/T2), 1 000× faster on GB files | also a feature differentiator |
| `bcsvMerge` metadata merge | WP4 | merge tool keeps metadata opaque → users re-edit by hand | key-wise 3-way merge in the engine (shared conflict model with rows) | usability; conflict report reused |
| Packet identity fast path | WP2 | diff decodes both sides always | equal packets skipped by bytes; same code used by fingerprint pass | diff/patch/merge on near-identical GB files run at copy speed |
| `bcsvGenerator --metadata` / `--metadata-matrix` | WP5 | each tool test creating fixture files differently | one generator option makes the whole corpus | test-fixture code across 5 tools |

**Order rule that follows from the ledger:** WP0 (probe) → WP1 (kit + VM) → WP2
(fingerprint + diff engine + `bcsvCompare --diff`) → then the three editing tools
(sed, patch, merge) become thin orchestration over tested pieces. `bcsvGrep` is
delivered first (WP0/WP1) because it is small and exercises probe + filter + scanner +
output end to end; it is the vertical slice that validates the kit.

### 2.2 Critical path and parallel work

```
WP0 ──► WP1 ──► WP2 ──► WP3(compare --diff output) ──► WP4(patch) ──► WP5(merge)
 │        │        │
 │        └─► grep row mode (WP1b)
 └─► grep meta mode (WP0b)                       WP6 (tests/corpus) runs from WP2 on
                                                  WP7 (platform/docs) runs from WP2 on
```

After WP2 the three consumers (`sed` row edits, `patch`, `merge`) and the test corpus
work can be parallelised between people without touching the same files.

---

## 3. Work packages

Estimates are **focused developer-days** for one developer familiar with the codebase;
they exclude review latency. "Files" are the expected touch points.

### WP0 — Probe API and `bcsvGrep --meta` (vertical slice)

| | |
|---|---|
| **Estimate** | 2.0–2.5 d |
| **Depends on** | — |
| **Files** | `include/bcsv/probe.h`, `include/bcsv/probe.hpp`, `include/bcsv/bcsv.h` (include), `src/tools/bcsv_cli/file_list.h`, `src/tools/bcsv_cli/meta_filter.h`, `src/tools/bcsv_cli/output.h`, `src/tools/bcsvGrep.cpp`, `src/tools/CMakeLists.txt`, `tests/probe_test.cpp`, `tests/integration/test_bcsvgrep_meta.py` |

Tasks:

- [ ] `probeMetadata()` per architecture §4.1: header + header metadata section;
      footer metadata section without the packet index; checksum verification optional;
      stream/interrupted/no-footer/1.5 handling; warnings for damaged optional sections.
- [ ] Unit tests: every metadata layout (none, header-only, footer-only, both, stream
      mode, interrupted, damaged footer section, 1.5 file, unknown reserved keys).
- [ ] `bcsv_cli/file_list.h`: positional paths, `-r`, `--glob`, `--files-from -`,
      `--null`, sorted, symlink policy.
- [ ] `bcsv_cli/meta_filter.h`: key glob, value glob/typed compare, section selector,
      `--user`.
- [ ] `bcsv_cli/output.h` text + jsonl (grep subset).
- [ ] `bcsvGrep --meta`: `--key`, `--value`, `--type`, `--section`, `-l`, `-c` (count),
      `-q`, `-m`, `--jsonl`, `-r`, `--jobs`, `--null`, `--files-from`, `--stats`;
      exit codes 0/1/2.
- [ ] `bcsvHeader -m`: switch to the probe path when `-m` is given without `-v`
      (measure; revert if no measurable gain — keeps one behaviour).
- [ ] Perf gate script (`benchmark/cli_tools.py` or extend `gates.py`): generate 10 000
      small files once; measure `bcsvGrep --meta` files/s and RSS on Linux.

**Done when:** metadata scan over the 10 000-file corpus ≥1 000 files/s/core, RSS
<20 MiB, output identical on Linux and Windows (text + jsonl), all unit tests pass.

### WP0b — VM string functions and parameters

| | |
|---|---|
| **Estimate** | 1.5–2.0 d |
| **Depends on** | — (parallel with WP0) |
| **Files** | `include/bcsv/sampler/sampler_tokenizer.h`, `sampler_parser.h`, `sampler_compiler.h`, `sampler_vm.h/.hpp`, `tests/sampler_*_test.cpp` (existing), `src/tools/CLI_TOOLS.md` |

Tasks:

- [ ] Tokenizer/parser: function-call syntax `contains(a, b)`, `starts_with`, `ends_with`,
      `glob`; `$name` / parameter literal; assignment targets parsed only in `bcsvSed`
      context (parser flag or separate entry point).
- [ ] Compiler: opcodes `STR_CONTAINS`, `STR_STARTS_WITH`, `STR_ENDS_WITH`, `STR_GLOB`;
      BMH substring; glob matcher (`*`, `?`).
- [ ] `Sampler::setParameters()` / `--param NAME=VALUE`; typed parameter literal syntax.
- [ ] Tests: type errors (string functions need strings), unicode bytes pass-through,
      empty needle, param substitution, no regression in VM benchmarks.

**Done when:** `bcsvSampler -c 'contains(X[0]["msg"], "x")'` works; existing sampler
benchmark within noise.

### WP1 — `bcsvGrep` row mode + shared scanner

| | |
|---|---|
| **Estimate** | 2.5–3.0 d |
| **Depends on** | WP0 (file list, filter, output subset), WP0b (string fns) |
| **Files** | `src/tools/bcsv_cli/row_scanner.h`, `src/tools/bcsvGrep.cpp`,
      `tests/integration/test_bcsvgrep_rows.py`, `benchmark/` gate |

Tasks:

- [ ] `RowScanner`: sequential scan, `--rows` via `ReaderDirectAccess` (with clear
      refusal on stream/interrupted), `--jobs` across files (deterministic order),
      packet-parallel workers when compiled predicate has `min_offset == max_offset == 0`.
- [ ] Decode counters (`files_probed`, `files_skipped_by_gate`, `packets_decoded`,
      `rows_decoded`) exposed via `--stats`.
- [ ] `--conditional` expression, `-e` literal substring over selected/all string
      columns via VM, `--cols`, `--where-meta`, `--param`, `-n` (row number in output),
      `-m`, `-l`, `-L`, `-q`, `--jsonl`, `-r`, `--jobs`, `--files-from -`, `--null`.
      (`-c` is `--count`, `-e` the pattern: grep flag meanings — see requirements §1.3/§2.4.)
- [ ] Output records and `bcsvGrep --format csv`.
- [ ] Tests: gate proven by decode counters; window predicate forces sequential;
      `--jobs 1` vs `--jobs N` identical; exit codes; damaged/interrupted files reported
      to stderr but scan continues (grep-like).

**Done when:** payload scan of a 1 GB file stays <64 MiB RSS; throughput within 5% of
`bcsvSampler` on the same condition; gate test shows zero packets decoded for
non-matching files.

### WP2 — Fingerprints, diff engine, `bcsvCompare --diff`

| | |
|---|---|
| **Estimate** | 3.0–4.0 d |
| **Depends on** | WP0 (probe), WP1 (scanner, output) |
| **Files** | `include/bcsv/fingerprint.h/.hpp`, `include/bcsv/diff.h/.hpp`,
      `src/tools/bcsvCompare.cpp`, `src/shared/comparison.h` (reuse), `tests/fingerprint_test.cpp`,
      `tests/diff_engine_test.cpp`, `tests/integration/test_compare_diff.py` |

Tasks:

- [ ] `rowFingerprint()` + streaming pair + `contentFingerprint()`; canonical encoding
      rules (NaN, -0.0, strings, bools, FLOAT16/FLOAT8 raw bits); stability test across
      codecs (`flat`, `zoh`, `delta`, `delta_sparse`) and levels.
- [ ] Packet identity reader: compare stored packet bytes when codecs match; test that
      mismatching byte sizes/levels fall back cleanly.
- [ ] Diff phases 1–5 (architecture §4.6): metadata compare, prefix/suffix trim, packet
      skip, bounded-window alignment (W = 1 024), hunk emission with fingerprints.
- [ ] `bcsvCompare --diff`: keep existing mode output identical; add `--diff`,
      `--format unified|json|patch`, `-o`, `--max-hunks`, `--context N`,
      `--jobs`; patch output needs only the emitter if WP4 is done after — implement
      `--format patch` once the container exists (WP3), or emit the container in WP2 and
      let WP3 be apply/describe. **Preferred:** define `BCVP` write in WP2 (diff already
      has the rows), apply in WP3.
- [ ] Diff report must say which phases ran and how many packets were skipped
      (`--stats` / `--json`).

**Done when:** identical files diff at ≥0.8 GB/s (packet skip); differing files at
≤2× one decode pass; memory O(window); `--format unified|json` stable and tested;
existing `bcsvCompare` tests unchanged and green.

### WP3 — Patch container and `bcsvPatch` apply

| | |
|---|---|
| **Estimate** | 2.5–3.0 d |
| **Depends on** | WP2 (hunk model, fingerprints, `BCVP` emit), WP0 (edit tiers) |
| **Files** | `include/bcsv/patch.h/.hpp`, `include/bcsv/metadata_edit.h/.hpp`,
      `src/tools/bcsv_cli/row_sink.h`, `src/tools/bcsvPatch.cpp`,
      `tests/patch_test.cpp`, `tests/integration/test_patch.py` |

Tasks:

- [ ] `BCVP` read/write/validate (magic, version, bounds, xxh64); manifest scalars in
      `Metadata::encode`; fixed hunk records; blob = ordinary BCSV written with
      `creation_time = 0`.
- [ ] Apply: streaming copy of untouched ranges + blob rows; per-hunk base fingerprint
      verification; read-back verify; temp+rename; `--dry-run`, `--in-place`, `--verify`.
- [ ] `--describe` (text and `--json`): base/new identity, hunks with row ranges and
      counts, metadata delta — the human/agent preview.
- [ ] Metadata-only patch path through `editMetadataInFile` tiers (T1/T2/T3).
- [ ] `editMetadataInFile` tier helper + crash tests (kill between footer truncate and
      append → `bcsvRepair` recovers; short header patch → checksum detects).
      T2 must rewrite the whole METADATA section and recompute the header `xxh32`
      (creation time and schema untouched), consistent with `docs/MIGRATION_1.6.md`
      (no external header byte patches in 1.6).
- [ ] Property test (Python): `apply(base, diff(base, a)) == a` for rows and metadata,
      across all generator profiles and metadata matrix; corrupted/truncated patch refused,
      input untouched.

**Done when:** properties pass; metadata-only patch on a 1 GB file <100 ms; corrupted
patch exits 1 with input unchanged.

### WP4 — `bcsvSed`

| | |
|---|---|
| **Estimate** | 2.0–2.5 d |
| **Depends on** | WP0 (tiers), WP0b (assignment), WP1 (scanner, sink), WP3 (tier helper) or WP0 tier helper |
| **Files** | `src/tools/bcsvSed.cpp`, `tests/integration/test_bcsvsed.py` |

Tasks:

- [ ] Metadata mode: reuse existing option *names* from `bcsvConvert`/`csv2bcsv`
      (`--metadata`, `--metadata-json`, `--footer-metadata`, `--footer-metadata-json`,
      `--remove-metadata`, `--drop-metadata`) plus typed setters
      (`--metadata-int`, `--metadata-bool`, `--metadata-float`, `--metadata-file` for
      bytes); `--in-place`, `--safe`, `-o`, `--dry-run`.
- [ ] Tiers chosen automatically, tier reported; `--remove-metadata` from both sections;
      refuse key in both; reserved keys validated by `Metadata::set`.
- [ ] Row mode: `-c` condition, `-e` assignment(s), `-d` delete, `--param`, reuses
      `RowScanner` + `RowSink`; metadata copied with column remap (`copyMetadata`).
- [ ] `--dry-run` summary (keys, row counts, tier, estimated bytes); no-rewrite-if-equal.
- [ ] Tests: each tier selected as expected (spy via `--stats`); byte-identical no-op;
      reserved-key preservation from a foreign file; crash recovery; Windows rename test.

**Done when:** footer metadata edit on a 1 GB file is O(footer) (measured µs–ms);
row edit correctness on corpus; all tier selections covered by tests.

### WP5 — `bcsvMerge` (three-way + git driver)

| | |
|---|---|
| **Estimate** | 2.5–3.0 d |
| **Depends on** | WP2 (diff), WP3 (patch apply pieces, RowSink), WP4 (metadata edit for fast paths) |
| **Files** | `include/bcsv/merge.h/.hpp` (or inside `diff.h/.hpp`), `src/tools/bcsvMerge.cpp`,
      `tests/merge_test.cpp`, `tests/integration/test_merge.py`, docs git setup |

Tasks:

- [ ] `mergeRows`: combine two diffs; non-overlapping, identical, conflict rules;
      `--prefer ours|theirs|fail`.
- [ ] Schema merge (`--by-name` default, `--by-index`) and metadata merge (§4.6 rules),
      including column attributes and move between header/footer conflict.
- [ ] Output through `RowSink`; `--conflicts-out FILE` (CSV or JSON); `--json` summary;
      no-op detection (result equals ours → leave ours untouched, exit 0).
- [ ] `--git` driver mode: `%O %A %B %L %P`, exit 0/non-zero, conflict text for git.
- [ ] Tests: truth-table of metadata merge (10 cases); row conflict ranges; symmetry;
      property: merging a file with itself gives the same file; driver invoked through
      `git merge` in a temp repo.

**Done when:** all merge properties pass; `git merge` in a test repo merges a BCSV file
cleanly and reports conflicts precisely.

### WP6 — Corpus, tests and gates (parallel from WP2)

| | |
|---|---|
| **Estimate** | 2.0 d (spread across WP2–WP5) |
| **Depends on** | — |
| **Files** | `src/tools/bcsvGenerator.cpp` (`--metadata`, `--metadata-matrix`), `src/tools/CMakeLists.txt`, `benchmark/cli_tools.py` (new gate runner), `tests/integration/…`, `.github/workflows/ci.yml` |

Tasks:

- [ ] `bcsvGenerator --metadata KEY=VALUE` (repeatable), `--metadata-matrix` (writes a
      family covering all 8 metadata types, header/footer, none), `--creation-time 0`
      for determinism in tests.
- [ ] Integration harness: one script per tool over the corpus; parity of parallel
      output; Windows smoke variants; crash-injection tests.
- [ ] Bench gate script with thresholds from the architecture §10; wired into CI
      (on-demand `ci.yml`), Linux perf, all-OS smoke.
- [ ] Registered CTest targets so `ctest` runs them.

**Done when:** `ctest` on Linux passes with the new suites; CI dispatch on
ubuntu/windows/macos builds and smoke-tests all new tools.

### WP7 — Platform polish and documentation

| | |
|---|---|
| **Estimate** | 1.5–2.0 d |
| **Depends on** | WP1+ (incremental) |
| **Files** | `src/tools/*.cpp` (Windows branches), `src/tools/CLI_TOOLS.md`,
      `docs/API_OVERVIEW.md`, `README.md`, `CHANGELOG.md`, this folder, `ToDo.md`,
      `docs/BCVP_FORMAT.md` (new, short) |

Tasks:

- [ ] Windows: `_setmode` binary stdio for `-`; verify `ensure_utf8(argv)` covers
      `--files-from` paths; rename-over-open error message; test PowerShell/Git Bash
      recipes in docs.
- [ ] macOS: check docs examples (BSD tools); CI smoke.
- [ ] Documentation pass: `CLI_TOOLS.md` sections for the 5 tools + `bcsvCompare --diff`;
      update `README.md` docs table (link these 4 documents + BCVP format); `CHANGELOG.md`
      1.6.1 entries; `ToDo.md`: remove or narrow `bcsvSed (needs E7)`; `docs/API_OVERVIEW.md`
      for probe/fingerprint/diff/patch APIs.
- [ ] `--help` text review for every new/changed tool against the requirements document.
- [ ] `VERSION.txt` bump handled by the normal release workflow (`scripts/update_version.sh`)
      — **not** part of this WP.

### WP8 — E7 stream I/O (optional; only if schedule allows)

| | |
|---|---|
| **Estimate** | 2.5–3.5 d |
| **Depends on** | WP1 (scanner abstraction points) |
| **Files** | `include/bcsv/stream_io.h/.hpp`, `tests/stream_io_test.cpp`, tool `-` support |

Tasks: `StreamReader`/`StreamWriter` over `std::istream`/`std::ostream`; forward-only
rules; tool `-` input/output; CRLF-free; tests on Linux and Windows.

Decision point at WP5 completion: if the five tools and their gates are done and
released as 1.6.1-rc, E7 ships in 1.6.2 or the minor after.

### WP9 — `AsyncWriter` (library + pybcsv; confirmed 2027-01-01, **done**)

| | |
|---|---|
| **Estimate** | 0.5–1.5 d |
| **Depends on** | — (runs alongside WP0–WP5) |
| **Files** | `include/bcsv/async_writer.h/.hpp`, `include/bcsv/bcsv.h`, `CMakeLists.txt`, `python/CMakeLists.txt`, `python/pybcsv/bindings.cpp`, `python/pybcsv/_bcsv.pyi`, `tests/v16/async_writer_test.cpp`, `python/tests/test_async_writer.py`, `docs/adr/0017-async-writer.md`, `docs/API_OVERVIEW.md`, `CHANGELOG.md` |

Tasks:

- [x] Port part B of the `study/async-writer` prototype (bounded SPSC ring, one
      worker thread driving an unchanged `Writer`, `queueRows == 0` pass-through,
      sticky worker errors); `Writer::flushAsync()` and the batch-codec race fix
      already shipped in 1.6.0.
- [x] Carry the 1.6.0 features: `setMetadata()` / `setCreationTime()` before
      `open()`, `setFooterMetadata()` before or during open (queued to the
      worker), codec aliases including `delta_sparse`, `detail::DEFAULT_WRITE_FLAGS`.
- [x] CMake `BCSV_ENABLE_ASYNC_WRITER` (default ON, defines
      `BCSV_HAS_ASYNC_WRITER`) and the pybcsv compile definition.
- [x] pybcsv `AsyncWriter` binding with the `Writer` codec names, `metadata=`
      and `creation_time=` on `open()`, `set_footer_metadata()`, and `_bcsv.pyi`
      stubs.
- [x] Tests: byte equivalence across codecs/levels/flags (with `creation_time=0`),
      durability, disk full, oversized row, close under load, stalled FIFO,
      metadata/footer metadata; Python equivalence, error and GC tests; clean
      under TSan (17 tests; full gtest 3041/3041 and pytest `test_async_writer.py`
      green on 2027-01-01).

**Done when:** files are byte-identical to synchronous `Writer` for the same
inputs; all C++ and Python tests pass; TSan is clean; ADR and docs updated.

### WP10 — Column-projected Delta002 decode (confirmed 2027-01-01, **done**)

| | |
|---|---|
| **Estimate** | 0.5–1.0 d |
| **Depends on** | — (runs alongside WP0–WP5) |
| **Files** | `include/bcsv/codec_row/row_codec_delta002.h/.hpp`, `include/bcsv/codec_row/row_codec_dispatch.h`, `include/bcsv/reader.h`, `python/pybcsv/bindings.cpp`, `tests/v16/column_projection_test.cpp`, `docs/adr/0018-column-projected-decode.md`, `docs/API_OVERVIEW.md`, `CHANGELOG.md` |

Tasks:

- [x] `setDecodeMask()` in `RowCodecDelta002` for `Layout` and `LayoutStatic`,
      validating payload lengths of skipped columns; forwarding in
      `RowCodecDispatch`; `Reader::setDecodeMask()` (after `open()`, before the
      first `readNext()`).
- [x] Hook pybcsv `read_to_arrow(columns=...)` / `read_dataframe(columns=...)`
      (dynamic `Layout`, Delta002 only; other codecs fall back to full decode).
- [x] Tests: masked equals unmasked values on all column types, packets,
      unchanged/empty strings, first row, damaged skipped lengths; mask-size
      errors; other codecs ignore the mask; `LayoutStatic` coverage; pybcsv
      column selection (5 C++ tests and 16 Python cases; TSan clean; full gtest
      3041/3041 green on 2027-01-01).
- [ ] Record the ec_repo measurement on the 1.6.0 baseline (optional; correctness
      is the gate) — not run in this pass.

**Done when:** outputs are identical to full decode, all row codecs remain
correct, and the narrow slice adds no C/C#/Unity surface. Broader E6 (I/O
pruning, Delta003) stays deferred to 1.7.

---

## 4. Schedule view (one developer, focused days)

| Week | Work |
|---|---|
| 1 | WP0 (probe + grep --meta) · WP0b (VM string fns) · WP9/WP10 (library, parallel) |
| 2 | WP1 (grep rows, scanner) · WP6 start (generator metadata, harness) |
| 3 | WP2 (fingerprints, diff engine, compare --diff) |
| 4 | WP3 (patch container + apply + tiers) |
| 5 | WP4 (sed) · WP5 (merge) |
| 6 | WP5 finish · WP6 gates green · WP7 platform/docs · release candidate |

Total focused effort: **~18–22 developer-days** excluding review. The critical path is
WP0 → WP1 → WP2 → WP3 → WP4/WP5; WP0b and WP6 can run alongside.

With two developers: person A takes WP0 + WP1 + WP0b; person B takes WP6 harness and
the `bcsvGenerator` metadata options, then WP2. After WP2, A takes WP4 and B takes
WP3 + WP5. Wall time drops to ~3–4 weeks.

---

## 5. Definition of done (per tool)

- [ ] Requirements in [BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md](BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md)
      implemented, option names and exit codes match.
- [ ] Unit + integration tests green on Linux, Windows, macOS CI dispatch.
- [ ] `--stats` decode counters prove the claimed fast path (gate skip, packet skip,
      tier selection).
- [ ] Memory gate: RSS independent of file size (except documented `ReaderDirectAccess`
      packet cache caveat).
- [ ] Determinism: same inputs → same stdout and same output bytes (`creation_time = 0`
      where applicable).
- [ ] `--help` and `CLI_TOOLS.md` section updated; examples tested verbatim on Linux and
      Windows (Git Bash + `cmd`).
- [ ] `CHANGELOG.md` entry; `ToDo.md` item removed or narrowed.

---

## 6. Risks and mitigations

| Risk | Likelihood / impact | Mitigation |
|---|---|---|
| Probe API drifts from `FileHeader`/`FileFooter` parsing rules | medium / high (format bugs) | reuse `detail::readSection`/`decodeSection`; add `probe` to the format-hardening test matrix; golden files from `tests/matrix` |
| Packet identity fast path changes behaviour on codec edge cases | medium / medium | only as fast path; always fall back to fingerprints; tests with mismatched levels/codecs |
| Parallel packet scan wrong when predicate uses windows | medium / high (wrong results) | compile-time `min_offset/max_offset` guard; parity tests `--jobs 1` vs N with mixed predicates |
| Bounded-window alignment too coarse for interleaved edits | low / medium | documented limitation (large replace hunk); Phase 5 fingerprints allow refinement later; `--window N` option |
| Footer in-place edits crash window | medium / medium | T1 documented, `--safe` forces atomic, crash-injection tests, `bcsvRepair` recovery verified |
| Windows pipes/argv misbehaved despite CI | medium / medium | WP7 explicit test matrix and docs; `--format jsonl`/`-o` recommended forms |
| JSON output contract breaks agents | low / medium | `"schema": 1` field; contract tests assert exact keys |
| Scope creep (regex, catalog, E7, Packet002) | high / medium | non-goals in the discussion document; WP8 explicitly optional; `bcsvCatalog` deferred |
| Decode mask leaves stale values if read on unselected columns | medium / medium | documented contract; only pybcsv's columnar reader sets it and reads selected columns; tests assert selected outputs equal full decode; no C/C#/Unity surface |
| AsyncWriter worker deadlock or lost wake-up under stall | low / high | SPSC ring with seq_cst sleep/wake, FIFO-stalled and close-under-load tests, TSan gate; `queueRows=0` pass-through |

---

## 7. Open decisions to close before coding starts

1. **Footer edit default** — T1 auto (proposal) vs always `--safe` for `--in-place`.
   *Blocking for WP4.*
2. **Patch extension and magic** — `.bcsvpatch` / `BCVP` (proposal). *Blocking for WP2/WP3.*
3. **`BCVP` layout freeze** — hunk record fields (base_start, base_len, blob_first_row,
   row_count, seed) sufficient? Review before WP2 emits patches. *Blocking for WP2.*
4. **`bcsvCatalog`** — after 1.6.1 (proposal). *Not blocking.*
5. **C API for probe** — in 1.6.1 after C++ API stabilises (WP0.5) or later? *Not blocking.*
6. **`bcsvHeader -m` on probe path** — keep after measuring (WP0). *Not blocking.*
