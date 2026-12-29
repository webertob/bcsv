# ADR-0011: The version gate is part of reading the header

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F1, F10. Completes the replacement of [ADR-0002](0002-no-version-compatibility-check-on-read.md)

## Context

In 1.5 `FileHeader::readFromBinary()` parses everything, and each caller checks the version afterwards. `bcsvRepair` missed
that check until 1.5.26. The packet offset comes from `getBinarySize(layout)`, which knows only the layout and becomes
wrong as soon as a header contains anything else.

## Decision

1. `readFromBinary()` reads 24 bytes, checks the magic, checks the version, and only then parses the rest. A mismatch throws
   `IncompatibleVersionError`. The visible text does not change.
2. `headerSize()` of the header that was read or written is the only source of the first packet's offset.
   `getBinarySize(layout)` is removed.
3. One schema parser works on a memory span and serves `Layout` and `LayoutStatic`.
4. `validateFlags()` runs right after the gate. In 1.6 files an unknown bit or an impossible combination is an error: within a minor
   version no new bits can appear, so it means damage. In older files the bits 5–15 are cleared, because 1.5 writers stored any
   bit the caller passed.
5. `VERSION.txt` becomes 1.6.0 before the first format change lands. The format freezes at rc.1.

## Options considered

- **Keep `readFromBinary()` structure-only and add a gated wrapper** (brief). Rejected: the unsafe function stays public,
  and the next tool forgets the check again.

## Consequences

- Two separate version checks and one duplicated parser disappear.
- Readers from 1.6 on report a version mismatch whatever a newer header looks like, for static layouts too.
- Tests that read headers of other versions through `readFromBinary()` must be adapted. `UnknownFlagBitAloneIsNotAGate` splits in
  two: a 1.5 file with an unknown bit is read as if the bit were clear, a 1.6 file is refused.
- Public C++ API break: `FileHeader::getBinarySize()`.
