# ADR-0008: New file magic; schema and metadata as sections

**Status:** Accepted for the magic (owner decision, 2026-12-29), proposed for the rest
**Date:** 2026-12-29
**Features:** F1 (metadata), F10 (compressed schema), compatibility contract

## Context

1.6 adds metadata and a compressed schema to the header. Old programs meet such files:

- Readers up to 1.5.26 parse the schema **before** they check the version.
- `bcsvRepair` up to 1.5.25 has no version check. With `--in-place` it cuts or rewrites files it does not understand.

The owner demands that a 1.5 program never reads a 1.6 file and says so clearly, based on the version in the file.

## Decision

1. Files of 1.6 and every later 1.x version start with the magic `BCS1` (42 43 53 31, 0x31534342). `BCSV` stays for files up to 1.5. `BCS2` stays reserved for 2.0.
2. **Promise:** the creation time and the three version bytes stay at offsets 4 and 12 in every 1.x file. 1.5.27 knows the magic `BCS1` and prints the version it finds there. So does every later version for files that are newer than itself.
3. Magic and version must fit together. `BCS1` with a minor below 6, or `BCSV` with a minor above 5, is damage.
4. After the 24 fixed bytes: the schema, as plain block or as section; then the metadata section, if there is metadata. Two flags say which parts are there. One section code, `section.h`, serves schema, header metadata and footer metadata.
5. The header ends with an xxh32 over all bytes before it. Up to 1.5 nothing protected flags, types and names: a flipped bit in a type gave wrong values without an error.

The exact grammar is in [FORMAT.md](../FORMAT.md), sections 2 to 4.

## Options considered

All tested with prototype files against real builds of 1.5.0, 1.5.13, 1.5.17, 1.5.25 and 1.5.26, as far as the program exists in that version.

| Option | Text in 1.5.17–1.5.26 | Healthy file, `bcsvRepair` ≤ 1.5.25 `--in-place` | Compresses types |
|---|---|---|---|
| **New magic** | `Invalid magic number in BCSV header` | refuses, file unchanged | yes |
| Sections after the uncompressed schema (brief) | version text | all rows lost | no |
| `column_count = 0`, then sections | version text | all rows lost | yes |
| Sections disguised as names of pseudo columns ("carriers") | version text | rows kept with LZ4 or no compression; footer metadata lost; with zstd the last packet or all rows lost | yes |

Carriers were the first proposal. They keep the version text in released programs, but protect data only in part, and they need guard bytes, chunks and a second meaning of the column count.
A wrong text can be repaired by an update, lost rows cannot.

## Consequences

- **Accepted:** 1.5.26 and older can only say "Invalid magic number", and 1.5.0 to 1.5.13 only that the file cannot be opened. From 1.5.27 on the text names the version, also for `LayoutStatic`.
- Users who need 1.5 programs can downgrade a file explicitly ([ADR-0015](0015-conversion-and-downgrade.md)).
- External tools that recognise `.bcsv` files by the magic must learn a second one.
- A file without metadata and with few columns is 4 bytes larger than with 1.5. A damaged header stops every reader; `bcsvRepair --ignore-header-checksum` copies the rows to a new file.
- Gain of the compressed schema: 65 % of the header bytes on 1226 real files, about 1.4 KB per file.
