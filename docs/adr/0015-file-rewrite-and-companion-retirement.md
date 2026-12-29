# ADR-0015: Conversion copies packets; the JSON companion is retired

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F9, retirement part of F1

## Context

1.5 files stay readable, so conversion is needed only to add metadata or change codecs. The companion `.meta.json` is
replaced by in-format metadata in the same release.

## Decision

1. `rewriteFile()` writes a new header and footer and copies the packets unchanged. Packets contain no file offsets, so
   only the footer index shifts. The output is read back and verified. This works because flags alone select the codec (ADR-0012).
   Undefined flag bits of 1.5 files are cleared first (ADR-0011). Stream files have no footer; they are copied to their end, a cut last row included.
2. `bcsvConvert` uses it whenever no codec change is asked for; otherwise it reads and writes rows. `bcsvCast` stays the
   tool for changing column types. Both share helpers in `cli_common.h`.
3. `BcsvMetadata.ReadCompanion`, `MiniJson` and `pybcsv.read_metadata_json` are removed. Only pybcsv ever wrote companions,
   so only pybcsv can import one: `pybcsv.import_companion()` and `bcsv-import-companion`.
4. There is no mode that writes 1.5 files. Order of migration: upgrade all readers, convert and compare samples, then
   switch writers.

## Options considered

- **Companion import and `@json` options in the C++ tool** (brief). Rejected: would add a JSON parser to C++ for one legacy format.
- **Everything in `bcsvCast`.** Rejected: type changes and container changes have different options and different risks.

## Consequences

- Upgrading a file runs at copy speed and cannot change a value.
- A C# or Unity project with companions needs Python once, for the import.
- Callers of the removed functions get a compile or attribute error; the migration guide names the replacement.
