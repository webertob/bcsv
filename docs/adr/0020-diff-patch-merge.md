# ADR-0020: Diff, patch and merge of rows

**Status:** Accepted
**Date:** 2027-01-02
**Features:** `bcsvCompare --diff`, `bcsvPatch`, `bcsvMerge` (1.6.1)

## Decision

1. **Rows are compared as the bytes of the flat codec**, and by an xxHash of them first. They are equal if and only if all
   values are equal bit by bit, whatever the files' codecs are. So a patch restores every value, also -0.0 and NaN payloads.
2. **Alignment with a window.** Both files are read once. Where they differ, the nearest row that both have is searched,
   row by row in both directions, at most `--window` rows. The work is proportional to the size of the change, and memory
   does not depend on the size of the files.
3. **Packets at the start of both files with the same bytes are skipped.** The alignment would take their rows as equal
   anyway, so this changes no result. Packets further behind are not skipped: after a change their boundaries move.
4. **A patch is a BCSV file** ([PATCH_FORMAT.md](../PATCH_FORMAT.md)): a unified diff as a table, with the changed metadata as
   metadata.
5. **Merge:** changes that share a row collide, and so do changes that both add rows at the same place. Changes of
   neighbouring rows do not, unlike lines in git: rows are records, not text that needs its context.
6. **Columns are not merged.** If one side changed them, the other one may have changed only metadata.
7. This is code of the tools (`src/tools/`), not API of the library, until something else needs it.

## Options considered

- **A container `BCVP`** with binary manifest and hunk records (the plan for 1.6.1). Rejected: a new format to specify, check
  and keep, which only one program could read, for what a table with two more columns does.
- **A fingerprint with its own encoding** of all types, in which 0.0 equals -0.0 (the first draft). Rejected: four times
  slower than the flat codec, and changes between such values would be lost in patches and merges.
- **A diff of the whole files in memory** (Myers). Shorter results for moved blocks, but memory grows with the file.
