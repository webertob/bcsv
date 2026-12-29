# ADR-0008: Header sections travel inside the legacy name block

**Status:** Proposed. **Point 2 is open:** the owner decides between carriers and a new file magic
**Date:** 2026-12-29
**Features:** F1 (metadata), F10 (compressed schema), F7 (new column types)

## Context

1.6 adds two things to the file header: metadata, and by owner decision a compressed schema (column names and types).
Two kinds of old programs meet such files:

- 1.5 readers parse the schema **before** they check the version. If the schema makes no sense to them, they report a
  structural error instead of the version mismatch. A single FLOAT16 column is enough: `Invalid column type (12)`.
- `bcsvRepair` 1.5.x computes the first packet's offset from the schema. Up to 1.5.25 it has no version check at all
  (1.5.26 has one). A wrong offset means it finds no packets and cuts the file down to its header.

## Decision

1. One framing for every section, `section.h`: id, encoding, sizes, xxHash64, optional LZ4. Schema, header metadata and
   footer metadata all use it.
2. A header with sections is still a valid 1.5 header. It declares K string columns ("carriers") whose names are the
   section bytes. Each name starts and ends with a fixed guard byte. The real column count is in the SCHEMA section.
3. The writer uses this shape if there is metadata, if a column type is unknown to 1.5, or if the header gets smaller.
   Otherwise it writes the 1.5 header.

The exact grammar is in [FORMAT.md](../FORMAT.md), sections 3 and 4.

## Options considered

Tested with prototype files against builds of 1.5.0, 1.5.13, 1.5.17, 1.5.25 and 1.5.26, unless marked.

| Option | 1.5 dynamic readers | `bcsvRepair` ≤ 1.5.25 `--in-place` | Compresses types |
|---|---|---|---|
| Sections after the uncompressed schema (brief) | version message | **all rows lost** | no |
| `column_count = 0`, then sections | version message | **all rows lost** | yes |
| Only names in a section, types and empty names in the old place | version message (not run) | wrong offset: 1.5 replaces empty names by `Column_<i>` (not run) | no |
| **Carriers with guards** | version message | **all packets kept** (360 of 360 files) | yes |
| Carriers without guards | version message | 197 of 360 files damaged | yes |
| **New magic for every 1.6 file**, sections directly after the fixed header | `Invalid magic number in BCSV header` | refuses, file unchanged | yes |

The guards are needed because 1.5 trims whitespace from column names and then computes the size from the trimmed names.
Half of the 360 test sections were built to start and end with whitespace.

### Carriers or a new magic

Proposed by the architecture review; the version texts and the refusals were tested again for this ADR (1.5.13, 1.5.17, 1.5.25, 1.5.26).

| | Carriers | New magic |
|---|---|---|
| Text in 1.5.17–1.5.26 readers | the version text, as the brief demands | "Invalid magic number": a refusal with a misleading reason |
| `LayoutStatic` readers of 1.5 | "Column count mismatch" | "Invalid magic number" |
| Healthy file, `bcsvRepair` ≤ 1.5.25 `--in-place` | rows kept with LZ4 or no compression; **footer metadata lost; with zstd the last packet or all rows lost** | file unchanged in all cases |
| Can a later 1.5.x patch repair the weakness? | For the text of `LayoutStatic` yes, for the lost data no | yes: check the new magic first and print the version text |
| Code and concepts | carriers, guards, chunks, two meanings of the column count, about 35 lines more | a second magic value and one more flag |

The damage needs somebody to run an old repair tool with `--in-place` on a 1.6 file. The wrong text appears whenever a 1.5 reader without the patch opens one.
Mixing both (new magic only for zstd files) is rejected: it is the most complex variant and still loses footer metadata.
The magic must not be `BCS2`, which is reserved for 2.0.

## Consequences

- 1.5 programs with `Reader<LayoutStatic<…>>` refuse a sectioned file with "Column count mismatch", not with the version
  text. No layout with compressed types can avoid that: they compare count and types before the version.
- 1.5.0 to at least 1.5.13 never show the version text, whatever the header looks like; 1.5.17 and later do.
- With carriers, old repair tools drop footer metadata, and in zstd files the last packet. The release notes must warn.
- Cost: 20 bytes per section and 5 per carrier. Gain: 65 % of the header bytes on 1226 real files, about 1.3 KB per file.
- `HEADER_SECTIONS` (0x0020) marks the shape. The bit alone is no gate; the minor version is.
