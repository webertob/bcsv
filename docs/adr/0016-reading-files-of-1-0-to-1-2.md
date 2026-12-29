# ADR-0016: Files of the releases 1.0 to 1.2 are read through one isolated adapter

**Status:** Proposed. **Open:** whether 1.0 and 1.1 are needed at all (owner)
**Date:** 2026-12-29
**Features:** compatibility contract, K4

## Context

The owner demands that 1.6 reads every 1.x file. Tested with files from the real old releases, today's library (1.5.26) does this only from release 1.3.0 on:

| Written by release | Header | Version in the file | Packets | 1.5.26 |
|---|---|---|---|---|
| 1.0.0 | 12 bytes, types as u16 | 1.1.0 | old, CRC-32, no footer | refuses |
| 1.1.0, 1.1.2 | 16 bytes, types as u16 | that of the build; 1.0.3 without git | as 1.0 | refuses |
| 1.2.0 | 16 bytes, types as u8 | 1.3.0 | as today | refuses because of the header |
| 1.3.0, 1.4.0, 1.4.3 | 24 bytes | 1.4.0 | as today | reads |

Rule B of `VERSIONING.md` implies that every older minor is readable; nothing tested it before 1.5.

## Decision

1. All knowledge of these formats is in `legacy_1x.h`. It only reads.
2. **1.2:** the short header is parsed into the fields of the 24-byte header. Everything after it uses the normal codecs.
3. **1.0 and 1.1:** a read-only file codec takes the old packets apart and hands out each row in FLAT001 form. Row codecs, `Row`, readers, bindings and tools do not change.
4. The header layout is recognised by its structure, not by its version bytes, because these are ambiguous: 1.0.0 and 1.1.0 can both say 1.1.0.
5. The index for direct access is built from the packet headers. A missing footer is normal for these files.
6. The golden corpus gets files of 1.0 to 1.4. No code writes these formats.

## Options considered

- **Only `bcsvConvert` reads them.** Rejected: the requirement speaks of all tools, and the adapter costs the same in both places.
- **Restoring the old reader classes.** Rejected: several hundred lines of old code with its own `Row` type and Boost CRC.
- **Selecting the layout by version.** Rejected, see decision 4.
- **Not reading 1.0 and 1.1.** Saves about 250 of 320 lines. Recommended if no such files exist; the recording archive on the development computer has none (1241 files, all 1.5).

## Consequences

- A prototype decoder read files of 1.0.0, 1.1.0 and 1.1.2, with and without zero-order hold, without a wrong value. 1.2.0 files were readable after rewriting the header.
- The CRC-32 is a few lines; no dependency is added.
- Only the files of the corpus prove more than the four column types tested so far.
