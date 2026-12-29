# ADR-002: No Explicit Version Compatibility Check on Read

**Status:** Superseded (2026-12-28)  
**Original status:** Accepted  
**Date:** 2026-04-19  
**Review:** v1.5.6 critical review (finding #12)  
**Superseded by:** [VERSIONING.md](../../VERSIONING.md) § File Format Versioning
(Rules A/B/C) and `tests/version_gate_test.cpp`.

## Supersession Note

The original decision below is preserved for history, but it is **no longer the
current behavior**. `Reader::readFileHeader()` now enforces a version gate before
codec dispatch/deserialization:

```cpp
if (file_header.versionMajor() != version::MAJOR ||     // Rule A: exact major
    file_header.versionMinor() > version::MINOR)         // Rule B: no newer minor
    // reject with "Incompatible file version"
// Rule C: patch is ignored (compatible both ways)
```

- A reader rejects a file with a different major version, or a minor version
  newer than the reader's own (`file_minor > version::MINOR`). It accepts older
  minors (1.6.x reads 1.5.x) and any patch within the same minor.
- `tests/version_gate_test.cpp` covers Rules A/B/C by patching version bytes in
  real files: newer/older major refused, newer minor refused (including with an
  unknown flag bit), older minor accepted, newer/older patch accepted.
- The gate is what makes a MINOR release safe to extend the format: every older
  reader rejects a newer-minor file outright before packet parsing instead of
  misinterpreting a moved header/packet stream. New header sections must be
  appended so they follow the legacy schema bytes parsed before the gate.
- `FileHeader::readFromBinary()` remains structure-only and does not validate
  `FileFlags`; an unknown feature bit alone is not a gate (pinned by
  `UnknownFlagBitAloneIsNotAGate`). A feature bit must ship with the
  `version::MINOR` bump that gates it.
- Direct callers that bypass the gate (`bcsvRepair`, `FileHeader::getBinarySize`
  first-packet offsets, and `ReaderDirectAccess::buildFileFooter`) must be
  updated with any header change; see VERSIONING.md.

The rationale below explains the original pre-gate design and is superseded by
the current gate and tests.

## Context (historical)

When reading a BCSV file, the Reader did not explicitly validate that the
file's `version_major.minor.patch` from the header was one it "understands." A
reviewer suggested adding a compatibility check to reject files from future
versions that might use an incompatible wire format.

## Decision (historical)

**Do not add a version-range check.** Rely on the existing version-gated codec
registry and structural validation instead.

### Rationale (historical)

1. **Version-gated codec registry** (introduced in v1.5.0) already maps
   `(fileMinor, flags)` → concrete codec. If a file uses an unknown codec
   combination, `resolveRowCodecId()` / `resolveFileCodecId()` will return an
   error or fall through to a mismatch, causing a clear read failure.

2. **Structural validation** catches incompatible formats: magic number, column
   type bounds (added in v1.5.6), packet size bounds (added in v1.5.6), and
   column count limits all reject corrupted or incompatible headers.

3. **Hard version checks were considered brittle.** A `if (file.major > MY_MAJOR) reject`
   rule would prevent reading files that are actually compatible (e.g. a v1.6
   file that uses only v1.5 codecs). The wire format was expected to be
   extensible via flags and codec IDs, not via version gating.

4. **Fail-fast on actual incompatibility** was the behavior: if codec dispatch
   failed or deserialization encountered unexpected data, the Reader returned
   `false` with a descriptive error message.

## Consequences (historical)

- A file written by a future version using a new codec failed at codec
  dispatch or deserialization, not at a version check. The error message
  described the structural problem (e.g. "unknown row codec ID") rather than
  "incompatible version."
- At that time BCSV was pre-2.0 and did not yet guarantee backward
  compatibility across minor versions (documented in README).

## Current consequences

- Every newer-minor file (or different-major file) is refused at `open()` with
  an explicit "Incompatible file version" error, before schema/packet parsing.
- Future minor header sections can move the packet stream only because older
  readers refuse newer-minor files by version (Rule B), not because the codec
  registry alone would reject them.
