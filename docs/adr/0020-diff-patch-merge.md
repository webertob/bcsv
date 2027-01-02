# ADR-0020: Diff, patch and merge of rows

**Status:** Accepted
**Date:** 2027-01-02
**Features:** `bcsvCompare --diff`, `bcsvPatch`, `bcsvMerge` (1.6.1)

## Decision

1. **Rows are compared as the bytes of the flat codec**, and by an xxHash of them first. They are equal if and only if all
   values are equal bit by bit, whatever the files' codecs are. So a patch restores every value, also -0.0 and NaN payloads.
2. **Alignment from change to change.** Both files are read once. From the first row that differs on, the next rows of both
   are aligned. Anchors are rows, or sequences of up to 64 rows, that each side has exactly once (as in a patience diff), if
   more of them have the same order than chance would give; between them the shortest way is searched (Myers, as in git). This
   window of 128 rows doubles until what follows cannot change the result: until there are 64 equal rows in sequence or 32
   anchors, or, where rows repeat so much that there are no anchors, at 131072 rows. So the work and the memory go by the
   size of the change, not of the files. 256 MB of rows that have none in common are one change.
3. **Packets at the start of both files with the same bytes are skipped.** The alignment would take their rows as equal
   anyway, so this changes no result. Packets further behind are not skipped: after a change their boundaries move.
4. **A patch is a BCSV file** ([PATCH_FORMAT.md](../PATCH_FORMAT.md)): a unified diff as a table, with the changed metadata as
   metadata.
5. **Merge:** changes that share a row collide, and so do changes that both add rows at the same place. Changes of
   neighbouring rows do not, unlike lines in git: rows are records, not text that needs its context. But they do if both add
   the same row, as it can be one that both sides have. Where both sides only changed rows, each row is decided for itself.
   If 256 MB of rows have none in common, a merge is refused: nobody can say where the changes of the other side belong.
6. **Columns are not merged.** If one side changed them, the other one may have changed only metadata.
7. This is code of the tools (`src/tools/`), not API of the library, until something else needs it.

## Options considered

- **A container `BCVP`** with binary manifest and hunk records (the plan for 1.6.1). Rejected: a new format to specify, check
  and keep, which only one program could read, for what a table with two more columns does.
- **A fingerprint with its own encoding** of all types, in which 0.0 equals -0.0 (the first draft). Rejected: four times
  slower than the flat codec, and changes between such values would be lost in patches and merges.
- **A diff of the whole files in memory.** Shorter results for moved blocks, but memory grows with the file.
- **The nearest row that both have, at most 1024 rows ahead** (the second draft). Rejected: after more inserted rows the
  files were compared out of step, and merges could lose changes; in data with many equal rows also after few.
- **The shortest way without anchors** (the third draft). Rejected: if many rows differ and values repeat, as states do, it
  took more than a minute and gave one change for everything.
