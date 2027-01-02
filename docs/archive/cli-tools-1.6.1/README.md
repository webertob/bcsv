# The plan for the tools of 1.6.1

Written on 2027-01-01, before the work. What exists is described in [CLI_TOOLS.md](../../../src/tools/CLI_TOOLS.md),
[ADR-0019](../../adr/0019-pipes.md) and [ADR-0020](../../adr/0020-diff-patch-merge.md). All work packages are done but the
optional `bcsvCatalog`. Differences from the plan:

| Plan | Built | Why |
|---|---|---|
| `probeMetadata()` API (WP0) | `bcsvGrep` uses the header and footer classes | 8 to 14 µs per file instead of 4, 40 times faster than the gate, and no second parser of the format |
| Row fingerprint API (WP2) | bytes of the flat codec | 4 times faster, and -0.0 is a change |
| Container `BCVP` for patches (WP2, WP3) | a patch is a BCSV file | no new format; every tool reads it; patches can be undone |
| `StreamReader`, `StreamWriter` (WP8) | `Reader` and `Writer` open streams | one implementation for files and pipes |
| Same-size patch of the header, tier T2 (WP3) | header changes copy the file | values of the same length are rare, and a damaged header costs the column names |
| Diff, patch and merge in `include/bcsv/` | in `src/tools/` | no consumer but the tools yet |
| Fixed window for the alignment of rows (WP2) | rows that both files have once as anchors, and a window that grows up to 256 MB | with a fixed one merges lost changes after larger insertions |
| `bcsvSed --row-codec`, `--file-codec`, ... | the encoding stays | `bcsvSed ... \| bcsvConvert --row-codec flat - out.bcsv` does it |
| `bcsvMerge --by-name`, `--by-index`; merging columns | one side may change the columns if the other one changes only metadata | rows without a value for a new column need a decision of the user |
| `bcsvGrep`: `-e, --expr`; `--cols` also limits the search | `-e, --pattern`; `--cols` only selects what is printed | `--expr` for a text, beside `--conditional` for an expression, misleads; a search that is limited by what is printed finds nothing without a word |
| `--jobs` in all tools, packets in parallel, `--unordered`, `--conflicts-out`, `--hidden`, `BCSV_JOBS` | `bcsvGrep --jobs` over files | `xargs -P` and `--json` do the rest |
| `X[0]["name"]` only | also `name`, and `'text'` | double quotes inside an argument get lost in Windows PowerShell 5.1 |
| `bcsvGenerator --metadata`, `--metadata-matrix` | `--creation-time` | `bcsvSed` sets metadata of all types |
