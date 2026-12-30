# ADR-0015: Conversion copies packets; downgrade is explicit; the JSON companion is retired

**Status:** Proposed. The downgrade itself is an owner decision (2026-12-29)
**Date:** 2026-12-29
**Features:** F9, retirement part of F1

## Context

Old files stay readable, so an upgrade is needed only to add metadata or change codecs. The way back is needed too: a 1.5 program cannot open any 1.6 file. The companion `.meta.json` is
replaced by in-format metadata in the same release.

## Decision

1. One function, `convertFile()`, does all conversions: 1.0–1.6 to 1.6, and 1.x to a 1.5-compatible file. `bcsvConvert`, pybcsv, C and C# call it.
2. If codecs, sizes and types stay the same, packets are copied unchanged under a new header and footer. That works in both directions, because flags alone select the codec
   ([ADR-0012](0012-row-codec-delta003.md)) and packets contain no file offsets. Otherwise rows are read and written. The output is read back and verified.
3. **Downgrade** happens only with `target = V1_5` or `--to 1.5`. New codecs are replaced by 1.5 codecs without changing a value. Metadata and FP16/FP8 columns are refused, unless `drop_metadata` or `widen_small_floats` is given.
   The report lists every difference.
4. **Writers cannot write 1.5 files.** The only code that writes the old header is the copy step of `convertFile()`. When rows must be recoded, it first makes a temporary 1.6 file with 1.5 codecs.
5. The downgraded file says version 1.5.0 and is readable by every 1.5.x program (Rule C).
6. `bcsvCast` stays the tool for changing column types.
7. `BcsvMetadata.ReadCompanion`, `MiniJson` and `pybcsv.read_metadata_json` are removed. Only pybcsv ever wrote companions, so only pybcsv can import one: `pybcsv.import_companion()` and `bcsv-import-companion`.

## Options considered

- **A version option in `Writer`.** Rejected: it would be used by accident, and every new feature would need a check for it.
- **Dropping metadata silently on downgrade.** Rejected: provenance would disappear without a trace.
- **Refusing Delta003 and zstd on downgrade.** Rejected: changing the codec loses nothing, and the user has asked for a 1.5 file.
- **Companion import and `@json` options in the C++ tool** (brief). Rejected: would add a JSON parser to C++ for one legacy format.
- **Everything in `bcsvCast`.** Rejected: type changes and container changes have different options and different risks.

## Consequences

- Most conversions run at copy speed and cannot change a value.
- Recoding for a downgrade needs space for a second file and takes two passes.
- Order of migration: update to 1.5.27 for the clear message, upgrade all readers, convert and compare samples, then switch writers.
- Undefined flag bits of 1.5 files are cleared first ([ADR-0011](0011-version-gate-inside-the-header-reader.md)). Stream files are copied to their end, a cut last row included.
- A C# or Unity project with companions needs Python once, for the import.
