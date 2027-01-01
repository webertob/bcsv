# ADR-0016: Files of release 1.2 are read through a small header adapter; 1.0 and 1.1 are refused

**Status:** Accepted (owner decision 2026-12-29: no 1.0 or 1.1 files exist)
**Date:** 2026-12-29
**Features:** compatibility contract, K4

## Context

The owner demands that 1.6 reads every 1.x file. Tested with files from the real old releases, today's library (1.5.26) does this only from release 1.3.0 on:

| Written by release | Header | Packets | 1.5.26 |
|---|---|---|---|
| 1.0.0 | 12 bytes, types as u16 | old, CRC-32, no footer | refuses |
| 1.1.0, 1.1.2 | 16 bytes, types as u16 | as 1.0 | refuses |
| 1.2.0 | 16 bytes, types as u8 | as today | refuses because of the header |
| 1.3.0, 1.4.0, 1.4.3 | 24 bytes | as today | reads |

## Decision

1. **1.2:** the short header is parsed, in `legacy_1x.h`, into the fields of the 24-byte header. Everything after it uses the normal codecs. Read-only.
2. **1.0 and 1.1:** not read. The library says that the file was written by release 1.0 or 1.1 and is not supported.
3. The layout is recognised by its structure, not by its version bytes: releases built without git stamp other numbers.
4. The golden corpus gets files of 1.2 to 1.4, and one file of 1.0 and of 1.1 for the refusal.

## Options considered

- **Reading 1.0 and 1.1 too.** A second packet format and CRC-32, about 250 lines that serve nothing else. Rejected: the owner knows of no such files.
- **Selecting the layout by version.** Rejected, see decision 3.

## Consequences

- A user who finds a 1.0 or 1.1 file after all reads it with a release of that time and writes it again with 1.2 or later.
