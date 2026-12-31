# Known issues in BCSV 1.5.25

**Status:** historical release notes for the `v1.5.25` tag. No library, workflow
or tag change accompanies this document; the tag is left as released. Users on
1.5.25 should upgrade to 1.5.27 or 1.5.28.

## 1. MSVC 19.52 miscompiles `FixedBitset` — `FixedBitsetTest.Modifiers_Reset` fails

With MSVC 19.52.37029 (VS 2026 18.12) the 1.5.25 library fails
`FixedBitsetTest.Modifiers_Reset`: the compiler constant-folds
`Bitset::Reference::operator bool` to `true`. This is a codegen defect of that
toolset on 1.5.25's bitset code, not a test bug.

- **Affected:** 1.5.25 built with MSVC 19.52.
- **Fixed in:** 1.5.26+ (the workaround is present in 1.5.28 and 1.6.0).
- **Workaround:** build 1.5.25 with MSVC 19.44 (VS 2022 17.14) or upgrade to
  1.5.26/1.5.27/1.5.28. Because a released tag is frozen, 1.5.25 itself was not
  modified.

## 2. The 1.5.25 Windows gtest suite is red — test harness, not the library

On Windows the 1.5.25 `bcsv_gtest` run fails for test-harness reasons that were
fixed in later releases:

- **`_popen` quoting:** the tool-spawning tests used
  `_popen("tool" -i "path" … 2>NUL")`. `cmd.exe` strips quotes when the command
  line starts with one and contains more than two, so quoted paths break
  (`exit 1`, "The system cannot find the path specified"). The tools themselves
  work; e.g. `bcsvRepair --dry-run` exits 0. Fixed in 1.5.26+ (workaround) and
  in 1.5.28 by an argv-based process runner without a shell (W3).
- **Wall-clock assertions:** the `DirectAccessTest.Perf_HeadVsSequential` /
  `Perf_TailVsSequential` one-shot timing tests and the fixed 1.0 s
  `LayoutSyncTest` bound fail under load (including in isolation on this
  machine). They were replaced by deterministic packet-locality and
  self-normalising scaling checks in the test-hardening work (1.6.0 primary,
  ported to 1.5.28) — see `docs/RELEASE_GATE.md`.
- **Relative scratch/tool lookup:** tests searched `current_path()/bin`,
  `../bin`, `build/ninja-*` and wrote `tmp/` / `bcsv_test_files/` relative to
  the working directory, so running from the repository root produced dozens
  of false failures (e.g. `CastTest`, `UnclosedFileTest`). Fixed by
  `test_temp_utils.h::tool_path()`/`run_tool()` and `ScopedTempDir` in the
  hardened suites.

Do not treat the 1.5.25 Windows test failures as release-quality failures of
the library itself; use 1.5.27/1.5.28, which contain both the library fix and
the test-harness fixes, and run the gate in
[`RELEASE_GATE.md`](RELEASE_GATE.md).

## 3. 1.6.0 wire-format gate

1.6.0 files are not readable by 1.5 readers: the version gate (major must
match, newer minor refused) makes every 1.5.x reader refuse a 1.6.0 file. To
move data between the lines, write it with 1.5-compatible settings or use a
1.6 converter to produce a 1.5 file before reading it with 1.5.25–1.5.28. This
is a format rule, not a defect, and is enforced by the version-gate tests.
