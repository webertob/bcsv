# BCSV CLI Tools

Command-line utilities for CSV ↔ BCSV conversion, data inspection, search, filtering, editing, validation, comparison, patching, merging, and synthetic dataset generation.
All tools are built from `src/tools/` and output to `<build-dir>/bin/` (for the
`ninja-release` preset: `build/ninja-release/bin/`).

## Overview

| Tool | Purpose | Input | Output |
|------|---------|-------|--------|
| **csv2bcsv** | Convert CSV to BCSV | CSV | BCSV |
| **bcsv2csv** | Convert BCSV to CSV | BCSV | CSV |
| **bcsvConvert** | Other codecs or metadata, format 1.6 or 1.5 | BCSV | BCSV |
| **bcsvHeader** | Display file schema | BCSV | Text |
| **bcsvHead** | Display first N rows | BCSV | CSV |
| **bcsvTail** | Display last N rows | BCSV | CSV |
| **bcsvSampler** | Filter & project rows | BCSV | BCSV |
| **bcsvGrep** | Search rows or metadata, in many files | BCSV × n | Text, JSON lines, CSV |
| **bcsvSed** | Change metadata or rows, in many files | BCSV × n | BCSV |
| **bcsvGenerator** | Generate synthetic datasets | — | BCSV |
| **bcsvCompare** | Compare two files; `--diff`: show the differences, or make a patch | BCSV × 2 | Exit code, text, JSON, patch |
| **bcsvPatch** | Apply a patch, or undo it | BCSV + patch | BCSV |
| **bcsvMerge** | Combine the changes of two files to a common base | BCSV × 3 | BCSV |
| **bcsvCast** | Cast column types (scan / narrow / static / dynamic) | BCSV | BCSV |
| **bcsvValidate** | Validate structure & content | BCSV (+CSV) | Report |
| **bcsvRepair** | Repair damaged/interrupted files | BCSV | BCSV |

## Common Options

Every tool accepts these two flags:

| Flag | Description |
|------|-------------|
| `-h, --help` | Show the tool's help message and exit |
| `-V, --version` | Show version information (`<tool> (BCSV <version>)`) and exit |

A tool that writes one file takes its name as the last argument or with `-o`.

Run `<tool> -V` (or `--version`) to print the tool name, BCSV version, and
license. Argument parsing, help text, and validation are provided by the
bundled [CLI11](https://github.com/CLIUtils/CLI11) parser (BSD-3-Clause;
see [LICENSE](../../LICENSE)).

**Interrupted files.** A file that ends early (no footer, a cut last packet or
row) is normal for a recording that was stopped. The reading tools process all
complete data and succeed. Only `bcsvValidate` reports such a file.

**Damaged files.** A packet, row or footer that does not match its checksum is
an error: a tool that reads it says so and exits non-zero (`bcsvCompare`,
`bcsvValidate`: 2, or 1 where `bcsvValidate` reports the footer). The tools
check what they read, so `bcsvHead` or `--rows` can stop in front of damage.
`packet` and `packet_lz4` files hand out the rows of a packet before its
checksum is reached. To check a whole file, use `bcsvValidate`.

## Quick Start

```bash
csv2bcsv data.csv data.bcsv            # Convert CSV → BCSV
bcsvHeader data.bcsv                    # Inspect schema
bcsvHead data.bcsv -n 5                 # Preview first rows
bcsvTail data.bcsv -n 5                 # Preview last rows
bcsv2csv data.bcsv output.csv           # Convert back to CSV
bcsvConvert --to 1.5 data.bcsv old.bcsv  # For programs of bcsv 1.5
bcsvSampler -c 'X[0][0] > 100' data.bcsv filtered.bcsv  # Filter rows
bcsvGrep overcurrent data.bcsv                         # Rows with a text
bcsvGrep --conditional 'voltage > 12' -r recordings/   # Rows by a condition, in all files
bcsvGrep --meta --key operator --value me -l -r .      # Files by their metadata
bcsvSed --metadata operator=me -i data.bcsv            # Change metadata
bcsvSed -c "status == 'bad'" -e 'value = 0' -i data.bcsv  # Change rows
bcsvGenerator -p sensor_noisy -n 100000 -o sensor.bcsv   # Generate test data
bcsvValidate -i data.bcsv                              # Validate structure
bcsvValidate -i data.bcsv --compare source.csv         # Compare files
bcsvCompare a.bcsv b.bcsv                              # Deterministic comparison (strict)
bcsvCompare --diff a.bcsv b.bcsv                       # Show which rows and metadata differ
bcsvCompare --mode values a.bcsv b.bcsv                 # Compare values only (coercion)
bcsvCompare --mode types,values --tolerance 1e-6 a.bcsv b.bcsv # Compatible mode
bcsvCast data.bcsv                                # Scan for narrowing
bcsvCast data.bcsv narrow.bcsv                     # Apply narrowing
bcsvCast --in-place data.bcsv                      # In-place overwrite
bcsvRepair -i broken.bcsv --dry-run                    # Analyze damage
bcsvRepair -i broken.bcsv -o repaired.bcsv             # Repair to new file
```

## Pipes, Other Programs and git

`-` is standard input or standard output, in all tools but bcsvRepair, and the input can be a pipe
with a name (`<(command)` in bash, FIFOs). If the input is `-` and no output is given, the output
is standard output.

```bash
ssh host cat run.bcsv | bcsvSampler -c 'voltage > 12' - | bcsv2csv --no-header - | awk -F, '{s += $2} END {print s / NR}'
zcat data.csv.gz | csv2bcsv - data.bcsv
tail -c +1 -f live.bcsv | bcsvGrep --conditional "status == 'FAULT'" -        # while it is recorded
bcsvGrep --meta --key operator --value me -l --null -r . | xargs -0 -r bcsvSed --footer-metadata seen=yes -i
find . -name '*.bcsv' -mtime -1 -print0 | bcsvGrep --files-from - --null -l --conditional 'rpm > 9000'
bcsvGrep --jsonl --conditional 'rpm > 9000' -r . | jq -r '[.file, .row, .match.rpm] | @tsv'
bcsvGrep --meta --key 'bcsv.col.*.unit' --jsonl -r . | jq -r .value | sort | uniq -c
bcsvCompare --diff <(git show HEAD~1:data.bcsv) data.bcsv
```

- Data goes to standard output, everything else to standard error. In a pipe the tools are silent.
- bcsv2csv, bcsvHead, bcsvTail, bcsvSampler, bcsvGrep and the row edits of bcsvSed
  work while the other program still writes. Rows come when the packet that has them is complete, from
  `stream` files at once. Text is passed on at once, BCSV data packet by packet, or row by row with
  `--file-codec stream`. The other tools, csv2bcsv among them, and negative `--rows` copy the pipe to a
  temporary file first (`TMPDIR`).
- The metadata of the footer comes behind the rows. In a pipe it is passed on, except to an output
  without packets (`stream`), which has no footer. `bcsvGrep --where-meta` has to copy the input to see it.
- If a tool stops with an error, its output has no footer: the next one sees an interrupted file. The exit
  code of a pipe is that of its last program; `set -o pipefail` in bash tells of errors in all.
- BCSV data is not written to a terminal.
- For outputs with the same bytes every time use `--creation-time 0`.
- `-r` takes `*.bcsv` (`--glob`), in sorted order, without hidden files and directories and without links.
- So that `file` knows BCSV, put these two lines into `~/.magic`:

  ```text
  0  string  BCS1  BCSV data, version 1.6 or later
  0  string  BCSV  BCSV data, up to version 1.5
  ```

### git

```bash
echo '*.bcsv diff=bcsv merge=bcsv' >> .gitattributes
git config diff.bcsv.command 'bcsvCompare --git'
git config merge.bcsv.name   'BCSV rows and metadata'
git config merge.bcsv.driver 'bcsvMerge --git %O %A %B %P'
```

`git diff` then shows [changed rows and metadata](#--diff-show-the-differences), and `git merge`,
`rebase` and `cherry-pick` [merge them](#bcsvmerge--combine-changes). `git log -p` and `git show`
need `--ext-diff`. After a conflict the file has all changes that do not contradict each other, and our side
where they do (the branch that is checked out; in a rebase the one that is rebased onto). git names it as not
merged until `git add`. git does not tell a driver of `-X theirs`; to take their side:

```bash
bcsvMerge <(git show :1:FILE) <(git show :2:FILE) <(git show :3:FILE) --prefer theirs --overwrite -o FILE
```

For `git show`, `git log -p` and `git grep --textconv` without further options there is another way,
which compares the files as CSV and does not show metadata:
`git config diff.bcsv.textconv 'bcsv2csv -o -'` instead of `diff.bcsv.command`.

### Windows

| Shell | Pipes with BCSV data | Quotes in expressions |
|---|---|---|
| Git Bash | as on Linux, but not `<(command)` | as on Linux |
| cmd | work | `"status == 'FAULT'"` |
| PowerShell 7.4 and later | work | `"status == 'FAULT'"` |
| PowerShell up to 7.3, with Windows PowerShell 5.1 | **are damaged**: use files, or `cmd /c "... \| ..."` | `"status == 'FAULT'"`; double quotes inside get lost |

Expressions with column names and single quotes in a pair of double quotes work in every shell.
Only `$name` of `--param` needs single quotes outside, except in cmd. JSON lines and CSV can be
piped in every shell. Where the shell does not expand `*.bcsv`, bcsvGrep and bcsvSed do. In git's
configuration write the path of a tool that is not on the `PATH` with `/`, and in quotes if it
has spaces. Windows does not remove open files: after Ctrl-C a `*.tmp` can stay beside the output.
`scripts/demo_tools.ps1` is a tour of these tools in PowerShell; CI runs it, and its job
"Tools in the shells of Windows" has the tools as an artifact.

## Build

```bash
# Build all tools (BUILD_TOOLS=ON by default)
cmake --preset ninja-release && cmake --build --preset ninja-release-build -j$(nproc)

# Build a single tool
cmake --build --preset ninja-release-build --target bcsvSampler -j$(nproc)

# Binaries land in the configure preset's binary dir:
build/ninja-release/bin/csv2bcsv data.csv data.bcsv
```

## Source Structure

| File | Description |
|------|-------------|
| `csv2bcsv.cpp` | CSV → BCSV converter |
| `bcsv2csv.cpp` | BCSV → CSV converter |
| `bcsvConvert.cpp` | Format and codec conversion, a shell around `convertFile()` |
| `bcsvHead.cpp` | First-N-rows display |
| `bcsvTail.cpp` | Last-N-rows display |
| `bcsvHeader.cpp` | Schema display |
| `bcsvSampler.cpp` | Expression-based filter & project |
| `bcsvGenerator.cpp` | Synthetic dataset generator |
| `bcsvValidate.cpp` | Structure & content validation |
| `bcsvRepair.cpp` | Repair damaged/interrupted BCSV files |
| `bcsvCompare.cpp` | Deterministic file comparison (combining modes: names, types, values) |
| `bcsvCast.cpp` | Column type cast: scan / narrow / static / dynamic |
| `bcsvGrep.cpp`, `bcsvSed.cpp` | Search and change, many files |
| `bcsvPatch.cpp`, `bcsvMerge.cpp` | Shells around `file_patch.h` and `file_merge.h` |
| `cli_app.h` | Shared CLI11 layer (version flag, parse handling, codec options) |
| `cli_common.h` | Shared CLI utilities (codec dispatch, formatting, type/range parsing) |
| `cli_io.h` | `-` and pipes |
| `cli_files.h`, `cli_expressions.h`, `cli_cells.h` | File lists and `--where-meta`; expressions; cells as text |
| `cli_edit.h`, `row_edits.h` | Writing a changed file, or only its footer; changing rows by expressions |
| `alignment.h`, `row_diff.h`, `change_set.h`, `file_diff.h`, `file_patch.h`, `file_merge.h` | Which rows differ; how that is printed; patches; three-way merge |
| `CMakeLists.txt` | Build definitions for all 16 tools |

---

## csv2bcsv — CSV to BCSV Converter

Convert CSV files to BCSV format with automatic delimiter detection, validated type
inference with automatic widening, per-column name/type overrides, row/column
selection, and compression.

### Usage

```bash
csv2bcsv [OPTIONS] INPUT_FILE [OUTPUT_FILE]
csv2bcsv data.csv                                    # Auto-detect, default output
csv2bcsv data.csv output.bcsv                         # Custom output
csv2bcsv -d ';' --decimal-separator ',' german.csv    # European format
csv2bcsv -w padded_columns.txt                        # Space/tab-padded columns
csv2bcsv --skip-header --names 'time,value' data.csv  # Replace a junk header
csv2bcsv --types 'id=uint64,3:5=float' data.csv       # Force column types
csv2bcsv --rows '0:9999' --cols '0:3,temp' data.csv   # Convert a subset
csv2bcsv --sample 0 data.csv                          # Full pre-scan (one write pass)
csv2bcsv --row-codec delta_sparse wide.csv out.bcsv   # Many columns that rarely change, or repeated strings; reading needs 1.6
csv2bcsv --benchmark data.csv output.bcsv             # Measure throughput
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-d, --delimiter CHAR` | Field delimiter (auto-detected if omitted) | auto |
| `-w, --whitespace` | Treat runs of spaces/tabs as a single delimiter | |
| `--decimal-separator CHAR` | Decimal separator: `.` or `,` | `.` |
| `--no-header` | CSV file has no header row (first row is data) | |
| `--skip-header` | Consume and **discard** the header row | |
| `--names SPEC` | Column names (map or list form, see SPEC below) | header / auto |
| `--types SPEC` | Force column types (`auto` = infer) | infer all |
| `--rows RANGES` | Convert only these data rows (0-based, no negatives) | all |
| `--cols RANGES` | Convert only these columns (index ranges or names), in file order | all |
| `--sample N` | Rows sampled for inference; `0` = scan whole file first | `1000` |
| `--tolerance X` | Absolute epsilon for float narrowing/round-trip tests | `0` |
| `--strict` | Abort instead of clamping forced-type misfits | |
| `--skip-partial-rows` | Skip rows whose field count mismatches (default: abort) | |
| `--pad-partial-rows` | Pad short rows with empty cells (default: abort) | |
| `--row-codec CODEC` | Row codec: `delta`, `delta_sparse`, `zoh`, `flat` | `delta` |
| `--file-codec CODEC` | File codec: `packet_lz4_batch`, `packet_zstd_batch`, `packet_lz4`, `packet`, `stream_lz4`, `stream` | `packet_lz4_batch` |
| `--compression-level N` | Compression level, 0-9 (`packet_lz4_batch`: 6+ = LZ4HC; `packet_zstd_batch`: the zstd level, at least 1) | `6` |
| `--block-size N` | Block size in KB | `8192` |
| `--metadata KEY=VALUE` | Add a text to the metadata in the file header; repeatable | |
| `--metadata-json KEY=JSON` | The same for JSON text, which is stored unchecked | |
| `--creation-time N` | Creation time in the header, seconds since 1970, 0 = unknown | now |
| `-f, --overwrite` | Overwrite an existing output file | |
| `-v, --verbose` | Verbose output | |
| `--benchmark` | Print timing stats to stderr | |
| `--json` | With `--benchmark`: emit JSON timing blob to stderr | |
| `-h, --help` | Show help message | |

Exit codes: 0 = success, 1 = runtime error, 2 = argument error.

**Metadata** (files of 1.6) is written into the header, so it survives a crash
and works with every file codec. A key that starts with `bcsv.` is reserved;
of those, `bcsv.col.<i>.unit` and `bcsv.col.<i>.description` (column `<i>` of the
output, from 0) and `bcsv.provenance.*` take a text.

```bash
csv2bcsv --metadata car=A7 --metadata bcsv.col.1.unit=m/s run.csv run.bcsv
```

### SPEC grammar (shared with bcsvCast)

Quote the SPEC — shells expand unquoted `{ }`:

- **map form** `'0=int32,price=float,7:8=double'` — key is a 0-based index, an
  inclusive `i:j` range (negatives count from the end), or a column **name**;
  numeric-looking names must be addressed by index.
- **list form** `'int32,auto,double,...'` — one entry per column, covering all
  columns; `auto` keeps inference for that column (`--types` only).

`--names` map keys resolve against the original (header/auto) names, e.g.
`'temp=temperature'`; `--types`/`--cols` keys resolve against the final names.

### Header semantics

| Flags | First row is | Column names |
|-------|--------------|--------------|
| *(default)* | header | from header (overridable per-entry with `--names` map) |
| `--no-header` | data | `column_1..N`, or `--names` |
| `--skip-header` | discarded | `column_1..N`, or `--names` |

`--no-header --skip-header` is a contradiction (exit 2). Delimiter auto-detection
always uses the first physical row, even when it is skipped.

### Type inference & automatic widening

Types are inferred from the first `--sample` rows (default 1000) with round-trip
verification (shared with `bcsvCast --scan`): booleans from `true/false/1/0`
tokens, exact 64-bit integer parsing (large IDs in `(int64 max, uint64 max]`
become `UINT64`, not a lossy `DOUBLE`), whole-number columns narrow to the
smallest integer type, and `FLOAT` is chosen over `DOUBLE` only when every value
survives the double→float round-trip (within `--tolerance`).

**Cell rules** (the same as in the library's `CsvReader`, defined in `csv_cell.h`):
spaces around a non-string cell are ignored and quoted numbers are unquoted;
bools are `1`, `0`, `true` and `false` in any case, so a column of `1.0`/`0.0` is
`UINT8`, not `BOOL`; numbers may have a leading `+`.

**Every row is validated during conversion.** If a later cell exceeds the
inferred type, csv2bcsv re-scans the whole file and converts once more with the
widened types (at most one retry; expect roughly one extra read+write of the
file, reported as `"passes":3` in the benchmark JSON):

- integers widen along `UINT8→…→UINT64` / `INT8→…→INT64`, floats to `DOUBLE`;
- a numeric value that fits no 64-bit integer nor a double (also one that would
  underflow to 0, and an integer that a `DOUBLE` column would round) keeps the
  column `STRING` **with a warning** (the text is preserved verbatim);
- a clearly non-numeric cell widens the column to `STRING` silently.

For known-hostile data (e.g. auto-incrementing IDs that outgrow the sample),
`--sample 0` scans the whole file before writing — guaranteeing a single write
pass. Forced `--types` columns never widen: a misfitting cell is stored with a
warning summary, or aborts the conversion under `--strict`. An integer column
takes the saturated value; in a float column a value that is too large becomes
infinity (`NaN` in `float8_e4m3`, which has no infinity).

The output is written to a temp file and atomically renamed, so a failed or
aborted conversion never destroys an existing output file.

### Partial / malformed rows

A row whose field count does not match the columns almost always indicates a
corrupt CSV (or the wrong delimiter), so csv2bcsv **aborts by default** with
the offending data row and file line. To convert anyway:

- `--skip-partial-rows` — skip every mismatched row (short or long);
- `--pad-partial-rows` — pad **short** rows with empty cells (stored as
  0/false/empty); rows with excess non-empty fields still abort unless
  `--skip-partial-rows` is also given.

Both report the number of skipped/padded rows on stderr. Extra fields that are
all empty (trailing delimiters) are always tolerated, and for headerless files
the column count is taken from the first data row with trailing empty fields
trimmed.

| Input Data | Detected Type | Savings vs INT64 |
|------------|---------------|-------------------|
| `0, 1, 255` | `UINT8` | 87.5% |
| `-100, 0, 100` | `INT8` | 87.5% |
| `1000, 50000` | `UINT16` | 75% |
| `3.14, 2.71` | `FLOAT` | 50% |
| `3.141592653589793` | `DOUBLE` | — |
| `9999999999999999999` | `UINT64` | exact (was DOUBLE) |
| `true, false, 1, 0` | `BOOL` | 87.5% |

### Delimiter Auto-Detection

When `-d` is omitted, scans the first line and takes the delimiter found most often outside
quotes; on a tie the priority is comma → semicolon → tab → pipe. The decimal separator is
never detected as the delimiter, so with `--decimal-separator ,` a headerless German line
such as `1;0,5;20,1` splits at `;`.

### Line Endings & Encoding

Lines may end in LF, CRLF or a lone CR (classic Mac OS, Excel "CSV (Macintosh)"),
also mixed within one file, and the last line needs no line end; this is the same
on Windows, Linux and macOS. A line break inside a quoted field is part of the
value. The input is read as UTF-8/ASCII; a UTF-8 BOM (Excel "CSV UTF-8") is
skipped. An empty cell in a numeric or bool column is stored as 0/false (BCSV has
no null value).

### Whitespace-Collapse Mode (`-w`)

Use `-w` for files whose columns are separated by variable-width runs of spaces
and/or tabs (e.g. fixed-width, space-padded exports). Any run of spaces/tabs is
treated as one separator, and leading/trailing whitespace on each line is ignored.
A single trailing delimiter (e.g. a line-ending tab) is tolerated automatically
even without `-w`.

> **Caveat:** `-w` also splits the header row on whitespace, so it is not suitable
> for files whose column names contain spaces (e.g. `OCP Time`). For tab-delimited
> files that merely pad values with spaces, prefer the default auto-detection
> (which selects the tab) — the padding is trimmed during type conversion.

---

## bcsv2csv — BCSV to CSV Converter

Convert BCSV files to CSV format with RFC 4180 compliance. Supports row/column
selection, custom delimiters, and all BCSV codecs.

### Usage

```bash
bcsv2csv [OPTIONS] INPUT_FILE [OUTPUT_FILE]
bcsv2csv data.bcsv output.csv                  # Basic conversion
bcsv2csv -d ';' data.bcsv euro.csv             # European format
bcsv2csv --rows '0:99,-10:' data.bcsv          # Rows 0-99 and the last 10
bcsv2csv --cols '0:2,temp' data.bcsv           # Columns 0-2 and 'temp'
bcsv2csv -d $'\t' --no-header data.bcsv        # Tab-separated, no header
```

The output must not be the input file.

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-o, --output FILE` | Output CSV file (alias for `OUTPUT_FILE`; use `-` for stdout) | `<input>.csv` in the current directory, which is replaced |
| `-d, --delimiter CHAR` | Output field delimiter | `,` |
| `--no-header` | Omit header row in output | |
| `--rows RANGES` | Export only these rows (0-based inclusive ranges, negatives from end) | all |
| `--cols RANGES` | Export only these columns (index ranges or names), in file order | all |
| `--firstRow N` | Start from row N (0-based) *(legacy — prefer `--rows`)* | `0` |
| `--lastRow N` | End at row N (0-based, inclusive) *(legacy — prefer `--rows`)* | last |
| `--slice SLICE` | Python-style slice *(legacy; still the only way to step)* | |
| `-v, --verbose` | Verbose output | |
| `--benchmark` | Print timing stats to stderr | |
| `--json` | With `--benchmark`: emit JSON timing blob to stderr | |
| `-h, --help` | Show help message | |

Exit codes: 0 = success, 1 = runtime error, 2 = argument error (including
`--firstRow > --lastRow`, invalid `--slice` and conflicting selection flags).

### Row & Column Selection

`--rows`/`--cols` use the shared index-range grammar (same as bcsvCompare and
bcsvCast): comma-separated single indices or inclusive `i:j` ranges, open ends
(`:99`, `100:`), negatives counting from the end. `--cols` entries may also be
column names (numeric-looking names must be addressed by index).

`--cols` selects a *set* of columns: the CSV keeps the file's column order,
whatever order they are listed in, and a column listed twice appears once
(`--cols 'b,a'` writes `a,b` when `a` comes first in the file). csv2bcsv's
`--cols` behaves the same. To reorder columns, use `bcsvSampler -s`, which
writes them in the order of the selection.

```bash
bcsv2csv --rows 0:99 data.bcsv       # First 100 rows
bcsv2csv --rows '-10:' data.bcsv     # Last 10 rows (quote the leading '-')
bcsv2csv --cols 'time,3:5' data.bcsv # Column 'time' plus columns 3-5
bcsv2csv --slice ::2 data.bcsv       # Every 2nd row (stepping is --slice-only)
```

`--rows` conflicts with the legacy `--firstRow/--lastRow/--slice` flags (exit 2).
Negative `--rows` indices need the row count: direct-access files answer it from
the footer; files without one (stream mode, interrupted) cost one extra counting pass.

---

## bcsvConvert — Convert Between Formats and Codecs

Write a BCSV file of any readable version again: as a file of 1.6, with other codecs or metadata, or as a file that every
program of bcsv 1.5 can read. The tool is the command line of `convertFile()`
([API overview](../../docs/API_OVERVIEW.md), "Converting files").

### Usage

```bash
bcsvConvert [OPTIONS] INPUT_FILE OUTPUT_FILE
bcsvConvert [OPTIONS] --in-place INPUT_FILE
bcsvConvert old.bcsv new.bcsv                                    # A file of 1.2 to 1.5 as 1.6
bcsvConvert --file-codec packet_zstd_batch --in-place data.bcsv  # Recompress
bcsvConvert --to 1.5 --drop-metadata new.bcsv for15.bcsv         # Downgrade
bcsvConvert --metadata operator=me --in-place data.bcsv          # Add metadata
bcsvConvert --salvage damaged.bcsv rest.bcsv                     # The rows before the damage
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `--to 1.6\|1.5` | Format of the output | `1.6` |
| `--in-place` | Replace the input by its conversion, via a temporary file; a link stays a link | |
| `--overwrite` | Replace an existing `OUTPUT_FILE` | |
| `--row-codec NAME` | `delta`, `delta_sparse`, `zoh`, `flat` | as in the input |
| `--file-codec NAME` | `packet_lz4_batch`, `packet_zstd_batch`, `packet_lz4`, `packet`, `stream_lz4`, `stream` | as in the input |
| `--compression-level N` | 1-9 | as in the input; 6 if the input is not compressed or changes between LZ4 and zstd |
| `--block-size KB` | Packet size | as in the input |
| `--creation-time N` | Creation time in the header, seconds since 1970, 0 = unknown | as in the input |
| `--metadata KEY=VALUE` | Set a text in the header metadata (repeatable) | |
| `--metadata-json KEY=JSON` | The same for JSON text, stored unchecked | |
| `--footer-metadata KEY=VALUE`, `--footer-metadata-json KEY=JSON` | The same for the footer | |
| `--remove-metadata KEY` | Remove a key from header and footer, before any key is set; a warning if there is none | |
| `--drop-metadata` | Leave out the metadata of the input; only pairs given here remain. `--to 1.5`, which has none, needs it | kept; `--to 1.5` refuses |
| `--widen-floats` | With `--to 1.5`: store `float16` and `float8` columns as `float`, which is exact | refused |
| `--salvage` | Damaged input: convert the rows before the first damage. Not with `--in-place` | refused |
| `--json` | Report as JSON on stdout | |

`--to 1.5` turns `delta_sparse` into `delta` and `packet_zstd_batch` into `packet_lz4_batch`.
A key is in the header or in the footer, not in both; `--remove-metadata k --metadata k=v` moves it.

### Report

On stdout: the number of rows, whether the data was copied or the rows were encoded again, and one line for everything
that differs from the input, for example `row codec: delta_sparse -> delta`, `metadata left out: operator` or, for an
interrupted input, that its footer is missing. With `--json`:

```json
{
  "input": "new.bcsv",
  "output": "for15.bcsv",
  "rows": 1000,
  "packets_copied": true,
  "changes": ["file version: 1.6.0 -> 1.5.0"]
}
```

An interrupted recording (no footer, a cut last packet or row) is converted without any option; all complete rows are kept.
A damaged file is refused without `--salvage`, and a damaged file header always. The output is read back and compared
before it gets its name. After an error, or if the process is killed, the input is as it was; a killed process can leave
temporary files beside the output.

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Converted |
| 1 | Not converted: refused, damaged input, or an error while reading or writing |
| 2 | Argument error |

---

## bcsvHeader — Display File Schema

Display column index, name, and type. Header-only read — works instantly on any file size.

### Usage

```bash
bcsvHeader data.bcsv          # Display schema
bcsvHeader -v data.bcsv       # Version, creation time, sizes, codecs, row count
bcsvHeader -m data.bcsv       # Metadata and column attributes
```

### Options

| Option | Description |
|--------|-------------|
| `-v, --verbose` | Additional details (file version and magic, creation time, file size, sizes of header and footer, compression level, row/file codecs, row count when available) |
| `-m, --metadata` | Metadata of header and footer, column attributes included, as `key (type) = value` |
| `-h, --help` | Show help message |

### Output

```text
BCSV Header Structure: dataset.bcsv
Columns: 4

Layout (4 columns)  [ 1xbool, 1xfloat, 1xint32, 1xstring ]
  Idx  Name    Type
  ---  ------  ------
  0    id      int32
  1    name    string
  2    score   float
  3    active  bool
```

With `-v`, the header also prints:

```text
File version: 1.6.0 (magic BCS1)
Created: 2026-12-30 10:00:00 UTC
File size: 4.12 KB
Sections: header 112 bytes (schema 29, metadata 55), footer 44 bytes
Compression level: 6
Row codec: delta
File codec: packet_lz4_batch
Row count: 1000
```

Without a footer (stream mode, interrupted) the file is walked once to count its rows.
A schema that is marked `compressed` is stored as a section. With `-m` the
metadata follows:

```text
Header metadata:
  bcsv.col.2.unit (string) = "m/s"
  car (string) = "A7"
```

---

## bcsvHead — Display First N Rows

Display the first rows of a BCSV file in CSV format. Memory efficient — only loads requested rows.

### Usage

```bash
bcsvHead data.bcsv               # First 10 rows (default)
bcsvHead -n 5 data.bcsv          # First 5 rows
bcsvHead --no-header data.bcsv   # Data only (no column header)
bcsvHead data.bcsv | grep "Alice"          # Pipe to grep
bcsvHead -n 100 data.bcsv | awk -F, '{sum+=$3} END {print sum}'  # Pipe to awk
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-n, --lines N` | Number of rows to display | `10` |
| `-d, --delimiter CHAR` | Field delimiter | `,` |
| `--no-header` | Omit header row | |
| `-v, --verbose` | Verbose output | |
| `-h, --help` | Show help message | |

---

## bcsvTail — Display Last N Rows

Display the last rows of a BCSV file in CSV format. Uses a circular buffer — constant memory regardless of file size.

### Usage

```bash
bcsvTail data.bcsv               # Last 10 rows (default)
bcsvTail -n 5 data.bcsv          # Last 5 rows
bcsvTail --no-header data.bcsv   # Data only
bcsvTail -n 500 --no-header data.bcsv | awk -F, '$4 > 1000 {print $2, $4}'
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-n, --lines N` | Number of rows to display | `10` |
| `-d, --delimiter CHAR` | Field delimiter | `,` |
| `--no-header` | Omit header row | |
| `-v, --verbose` | Verbose output | |
| `-h, --help` | Show help message | |

---

## bcsvSampler — Filter & Project BCSV Files

Apply conditional filters and column projections using the Sampler bytecode VM. Writes matching rows to a new BCSV file.

### Usage

```bash
bcsvSampler -c 'voltage > 100' data.bcsv                           # Filter rows
bcsvSampler -s 'time, voltage * current' data.bcsv power.bcsv      # Project columns
bcsvSampler -c 'X[0][1] > 0' -s 'X[0][0], X[0][1]' data.bcsv out.bcsv  # Both, by index
```

Without an output file the rows go to `<input>_sampled.bcsv` in the current directory; `-` is
standard output. The output must not be the input file, also with `-f`.

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-c, --conditional EXPR` | Row filter (boolean expression) | none (pass all) |
| `-s, --selection EXPR` | Column projection (comma-separated) | none (all) |
| `--param NAME=VALUE` | Value of `$NAME` in the expressions: a number, `true`, `false` or a text (repeatable) | |
| `-m, --mode MODE` | Boundary mode: `truncate` or `expand` | `truncate` |
| `--creation-time N` | Creation time in the header, seconds since 1970, 0 = unknown | now |
| `--row-codec CODEC` | Row codec: `delta`, `delta_sparse`, `zoh`, `flat` | `delta` |
| `--file-codec CODEC` | File codec: `packet_lz4_batch`, `packet_zstd_batch`, `packet_lz4`, `packet`, `stream_lz4`, `stream` | `packet_lz4_batch` |
| `--compression-level N` | Compression level, 0-9 (`packet_lz4_batch`: 6+ = LZ4HC; `packet_zstd_batch`: the zstd level, at least 1) | `6` |
| `--block-size N` | Block size in KB | `8192` |
| `-f, --overwrite` | Overwrite output file | |
| `--disassemble` | Print compiled bytecode and exit | |
| `-v, --verbose` | Verbose progress output | |
| `-h, --help` | Show help message | |

Exit codes: 0 = success, 1 = runtime error, 2 = argument error (missing or
unparseable expression, bad options).

The metadata of the input is copied. Column attributes follow their column: a
selected column (`X[0][2]`, `X[-1][0]`, `X[0]`) keeps them, a computed one has
none. `nulls_filled` is left out, because rows are dropped. A stream-mode output
has no footer, so the pairs of the footer go into its header.

### Expression Syntax

The same for bcsvSampler, bcsvGrep and bcsvSed.

| | |
|---|---|
| Columns | `voltage`, `imu.acc_x`, or `X[0]["any name"]`, `X[0][2]` (by index, from 0) |
| Other rows | `X[-1]["voltage"]` the row before, `X[1]["voltage"]` the next one; not in bcsvSed |
| Values | `12`, `0x1F`, `1.5e3`, `true`, `false`, `'text'`, `"text"`, `$name` (`--param name=VALUE`) |
| Operators, as in C | `+ - * / %` `== != < <= > >=` `&& \|\| !` `& \| ^ ~ << >>` `( )` |
| Texts | `==`, `!=`, `contains(text, part)`, `starts_with(text, part)`, `ends_with(text, part)`, `glob(text, 'a*b?')` |

- Of integers `/` has no fraction: `7 / 2` is 3, and `7 / 2.0` is 3.5. Arithmetic of integers has 64 bits. What
  does not fit wraps around in bcsvSampler and bcsvGrep. bcsvSed is exact from -2^63 to 2^64 - 1, and beyond that it is
  an error.
- A number that is compared with a float column is rounded like its values: `gain == 0.1` finds 0.1.
- A range is `12 < x && x < 13`; `12 < x < 13` is an error.
- In single quotes each character stands for itself (`'D:\new'`), and `''` for one quote. In double quotes
  there are `\"`, `\\`, `\n` and `\t`.
- Texts are compared byte by byte, with a difference between upper and lower case. In `glob`
  `*` stands for any characters and `?` for one byte; there are no regular expressions.

**Conditional examples:**

```bash
bcsvSampler -c 'X[0][0] > 100' data.bcsv                    # Threshold
bcsvSampler -c 'X[0][1] != X[-1][1]' data.bcsv              # Edge detection
bcsvSampler -c 'X[0][0] > 10 && X[0][1] < 50' data.bcsv     # Boolean logic
```

**Selection examples:**

```bash
bcsvSampler -s 'X[0][0], X[0][2]' data.bcsv                 # Pick columns
bcsvSampler -s 'X[0][0], X[0][1] - X[-1][1]' data.bcsv      # Gradient
bcsvSampler -s 'X[0][0], (X[-1][1] + X[0][1] + X[1][1]) / 3.0' data.bcsv  # Moving avg
```

**Boundary mode:** `truncate` (default) skips rows with incomplete windows; `expand` clamps to edge row.

---

## bcsvGrep — Search Rows or Metadata

Prints the rows with a text, or for which a condition is true, or metadata entries. Flags and exit
codes are those of `grep`; the text is always taken literally, as with `grep -F`.

### Usage

```bash
bcsvGrep overcurrent run07.bcsv                                  # text in any string column
bcsvGrep --conditional "status == 'FAULT' && voltage > 12" -r recordings/
bcsvGrep --where-meta operator=me --where-meta firmware=2.1 -r .  # files with this metadata
bcsvGrep --where-meta operator=me --conditional 'rpm > 9000' -l -r .   # and with such rows
bcsvGrep --meta --key 'bcsv.col.*.unit' --value 'km/h' -r .      # metadata; no row is read
```

```text
run07.bcsv:1234: voltage=14.2 status="FAULT"                     FILE:ROW: name=value ..., rows from 0
run07.bcsv:header: operator (string) = "me"                      --meta: FILE:SECTION: key (type) = value
```

Rows are counted from 0. `FILE:` is left out if only one file is searched, as grep does; `-H` prints it. Without `-e`,
`--conditional`, `--meta` and `--where-meta` the first argument is the text. `--where-meta` alone prints the
names of the files for which it holds. Without files the input is standard input, and with `-r` the
current directory.

### Options

| Option | Description |
|--------|-------------|
| `-e, --pattern TEXT` | Rows with this text in a string column; repeatable: one of them |
| `--conditional EXPR` | Rows for which the [expression](#expression-syntax) is true; with `-e`: both. `--param NAME=VALUE` |
| `-i`, `-v` | A-Z and a-z are the same in texts and metadata; the rows that do not match |
| `--cols RANGES` | Columns to print (default: those of the condition, and those that have the text) |
| `--rows RANGES` | Only these rows, e.g. `0:99,1000:`; not from the end |
| `--where-meta KEY[=VALUE]` | Only files with this metadata. `*` and `?` are wildcards; `header:` or `footer:` in front selects the part; repeatable, all must hold |
| `--meta` | Search metadata: `--key PATTERN`, `--value PATTERN`, `--type TYPE`, `--section header\|footer`, `--user` (without `bcsv.*`) |
| `-l`, `-L`, `-c`, `-q`, `-m N`, `-H` | Files with, or without, a match; number of matches; nothing; at most N matches per file; always the file name |
| `--format text\|jsonl\|csv`, `--jsonl` | `{"tool":"bcsvGrep","schema":1,"file":...,"row":...,"match":{...}}` per row, or `"section"`, `"key"`, `"type"`, `"value"` per entry |
| `-r`, `--glob`, `--files-from FILE`, `--null` | Directories; names to take in them (`*.bcsv`); a list of files; names end with NUL |
| `-j, --jobs N` | Files to search at the same time; the order of the output stays |
| `--stats` | Counters on standard error |

`--format csv` prints a new header line where the columns of the next file are others. A file that cannot be
read is reported, and the search goes on. Files without the columns of the condition have no match; how many
there are is said at the end. Exit codes: 0 = found, 1 = not found, 2 = an error, also if something was
found (but not with `-q`), or no file has the columns.

Metadata is found without reading rows: about 40 000 files per second. A condition reads 10 million rows
of 25 columns per second. For a BCSV file with the rows found use bcsvSampler.

---

## bcsvSed — Change Metadata or Rows

Changes files in place with `-i`, otherwise writes the result to `-o FILE` or to standard output.
One call changes either metadata or rows.

### Usage

```bash
bcsvSed --metadata operator=me --metadata-int run=42 -i data.bcsv
bcsvSed --footer-metadata checked=yes -i -r recordings/           # fast, however large the files are
bcsvSed --remove-metadata operator --dry-run -i data.bcsv
bcsvSed -c "status == 'FAULT'" -e 'retries = retries + 1' -i run07.bcsv
bcsvSed -d 'quality < 0.1' run07.bcsv -o good.bcsv
```

### Options

| Option | Description |
|--------|-------------|
| `--metadata KEY=TEXT` | Set an entry in the header. Other types: `--metadata-json`, `-int`, `-uint`, `-float`, `-bool`, `-null`, `-file` (bytes of a file) |
| `--footer-metadata KEY=TEXT` | The same in the footer, with the same types |
| `--remove-metadata KEY`, `--drop-metadata` | Remove an entry, or all, before any is set |
| `--where-meta KEY[=VALUE]` | Only files with this metadata, as in bcsvGrep |
| `-e, --edit "column = EXPR"` | Assign a value; repeatable, each sees the results of those before |
| `-c, --conditional EXPR` | `-e` only in rows for which this is true |
| `-d, --delete EXPR` | Delete the rows for which this is true |
| `--rows RANGES`, `--param NAME=VALUE` | Only these rows; values for `$NAME` |
| `-i`, `-o FILE`, `--overwrite`, `-n, --dry-run` | Change the files; write to FILE; replace it; only report |
| `--creation-time N` | Default: as in the input |
| `-q`, `--json` | No report; one JSON object per file: `file`, `metadata_changed`, `rows`, `cells_changed`, `rows_deleted`, `dry_run`, `how` |
| `-r`, `--glob`, `--files-from`, `--null` | As in bcsvGrep |

### How files are changed

- **Footer metadata** is replaced in place. If the machine stops in that moment, the file can have no valid
  footer, like an interrupted recording: all rows are there, and `bcsvRepair --in-place` writes a new one,
  but the footer metadata is lost. `--safe` copies the file instead.
- **Header metadata:** the file is copied, without decoding the rows, and the copy replaces it.
- **Rows** are all written again, into a temporary file that replaces the input at the end.
- A file that would stay the same is not written. Codecs, permissions and the creation time stay. A file of
  BCSV 1.5 becomes one of 1.6.
- A file that another program is writing is left alone. Windows tells, and Linux for local disks. Edits of one file
  at the same time come one after the other.

`-d` comes before `-e`. A value that does not fit its column (`300` for uint8, `2.5` for an integer) is an error, and the
file stays as it was; bcsvCast changes the type of a column. Expressions see only the current row. An error
in one file, such as a missing column, does not stop the others; one in the syntax is found before any is changed.

Exit codes: 0 = done, 1 = not all files could be changed, 2 = argument error.

---

## bcsvPatch — Apply a Patch

Makes the changes of a patch from `bcsvCompare --diff --format patch`, or undoes them with `-R`.

```bash
bcsvCompare --diff --format patch -o fix.bcsvpatch old.bcsv new.bcsv
bcsvPatch --describe fix.bcsvpatch              # what it changes; --json for programs
bcsvPatch old.bcsv fix.bcsvpatch -n             # does it fit?
bcsvPatch old.bcsv fix.bcsvpatch -o new.bcsv    # or -i
bcsvPatch -R -i new.bcsv fix.bcsvpatch
```

Without `-o` and `-i` the result goes to standard output. `--overwrite` replaces the FILE of `-o`, and `-q` leaves
out the report.

The patch has every row that it removes, one row around each change, and the old metadata values. All of
them must be in the file, and the number of rows must fit; otherwise nothing is written. Changes in other places of
the file do not matter. The result has the encoding of the file. A patch is a BCSV file
([format](../../docs/PATCH_FORMAT.md)), so that `bcsv2csv fix.bcsvpatch -` shows it, too.

Exit codes: 0 = done, 1 = the patch does not fit, 2 = error.

---

## bcsvMerge — Combine Changes

Takes two files that were made from the same base, and makes the changes of both.

```bash
bcsvMerge base.bcsv ours.bcsv theirs.bcsv -o merged.bcsv         # or -i: into ours.bcsv
bcsvMerge base.bcsv ours.bcsv theirs.bcsv -n                     # are there conflicts?
bcsvMerge base.bcsv ours.bcsv theirs.bcsv -o merged.bcsv --prefer theirs
```

| Both sides | Result |
|---|---|
| changed, deleted or added different rows | both changes, also of rows next to each other |
| made the same change | once |
| changed the same row differently, or one deleted it | conflict |
| added rows at the same place, also at the end | conflict: their order is unknown |
| added the same row, next to changes that differ | conflict: it can be one row or two |
| metadata | key by key, by the same rules |
| one changed the columns | taken, if the other one changed only metadata; else a conflict |

With a conflict nothing is written, and the report names the rows and keys. `--prefer ours|theirs` decides
them, row by row if both sides only changed rows. `--json` gives `clean`, `written`, `rows`, `changes_from_ours`,
`changes_from_theirs` and `conflicts`, each with `kind` and the values of all three files. `--overwrite` replaces the
FILE of `-o`, and `-q` reports only conflicts. The result has the encoding of OURS. For git see [above](#git).

OURS and THEIRS must be complete: rows that an interrupted file lacks would count as deleted. So a file without a
footer is refused, and a stream file that ends inside a row; one that ends between two rows looks complete. In data
without a column such as the time, in which many rows are equal, it is not always clear which of them was deleted or
inserted, as with equal lines in git.

Exit codes: 0 = merged, 1 = conflicts, 2 = error.

---

## bcsvGenerator — Generate Synthetic Datasets

Generate BCSV files from 15 built-in dataset profiles with configurable row count, data mode, and encoding.

### Usage

```bash
bcsvGenerator -o test.bcsv                                  # Default: 10K mixed_generic
bcsvGenerator -p sensor_noisy -n 100000 -o sensor.bcsv      # 100K sensor data
bcsvGenerator --list                                        # List profiles
bcsvGenerator -p weather_timeseries -d random -o stress.bcsv  # Random (stress test)
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-o, --output FILE` | Output BCSV file (required) | |
| `-p, --profile NAME` | Dataset profile | `mixed_generic` |
| `-n, --rows N` | Number of rows | `10000` |
| `-d, --data-mode MODE` | `timeseries` or `random` | `timeseries` |
| `--row-codec CODEC` | Row codec: `delta`, `delta_sparse`, `zoh`, `flat` | `delta` |
| `--file-codec CODEC` | File codec (see below) | `packet_lz4_batch` |
| `--compression-level N` | Compression level, 0-9 (`packet_lz4_batch`: 6+ = LZ4HC; `packet_zstd_batch`: the zstd level, at least 1) | `6` |
| `--block-size N` | Block size in KB | `8192` |
| `--creation-time N` | Creation time in the header, seconds since 1970, 0 = unknown | now |
| `-f, --overwrite` | Overwrite output file | |
| `-v, --verbose` | Verbose output | |
| `--list` | List all profiles and exit | |
| `-h, --help` | Show help message | |

Exit codes: 0 = success, 1 = runtime error, 2 = argument error.

### File Codecs

| Value | Description |
|-------|-------------|
| `packet_lz4_batch` | One LZ4 block per packet, written by a background thread (default, best throughput) |
| `packet_zstd_batch` | The same with zstd: smaller files; readable from 1.6 on |
| `packet_lz4` | Packet LZ4 |
| `packet` | Packet, no compression |
| `stream_lz4` | Streaming LZ4 |
| `stream` | Streaming, no compression |

### Dataset Profiles (15)

| Profile | Cols | Description |
|---------|------|-------------|
| `mixed_generic` | 72 | All 12 types (6 each) — baseline |
| `sparse_events` | 100 | ~1% activity — ZoH best-case |
| `sensor_noisy` | 50 | Float/double Gaussian noise |
| `string_heavy` | 30 | Varied string cardinality |
| `bool_heavy` | 132 | 128 bools + 4 scalars |
| `arithmetic_wide` | 200 | 200 numeric columns, no strings |
| `simulation_smooth` | 100 | Slow linear drift — ideal for ZoH |
| `weather_timeseries` | 40 | Realistic weather pattern |
| `high_cardinality_string` | 50 | Near-unique UUIDs |
| `event_log` | 27 | Backend event stream |
| `iot_fleet` | 25 | Fleet telemetry |
| `financial_orders` | 22 | Order/trade feed |
| `realistic_measurement` | 38 | DAQ session with phases |
| `rtl_waveform` | 290 | RTL digital waveform capture |
| `measurement_campaign` | 84 | Float and double groups of a measurement campaign |

---

## bcsvValidate — Validate BCSV Structure & Content

Validate BCSV files in three modes: structure inspection, pattern validation against benchmark profiles, and file-to-file comparison.

### Usage

```bash
bcsvValidate -i data.bcsv                                   # Structure check
bcsvValidate -i data.bcsv --deep                             # Also check the packet index
bcsvValidate -i data.bcsv -p sensor_noisy -n 10000           # Pattern validation
bcsvValidate -i a.bcsv --compare b.bcsv                      # File comparison
bcsvValidate -i a.bcsv --compare b.csv --tolerance 1e-6      # With float tolerance
bcsvValidate -i data.bcsv -p mixed_generic --json            # JSON output for CI
bcsvValidate --list                                          # List profiles
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-i, --input FILE` | Input BCSV file (required) | |
| `-p, --profile NAME` | Benchmark profile name | |
| `-n, --rows N` | Expected row count | profile default |
| `-d, --data-mode MODE` | `timeseries` or `random` | `timeseries` |
| `--compare FILE` | Second file for comparison (BCSV or CSV) | |
| `--metadata` | With `--compare`: header and footer metadata must be equal too (BCSV only) | |
| `--tolerance TOL` | Float/double comparison tolerance | `0.0` |
| `--max-errors N` | Maximum mismatches to report | `10` |
| `--deep` | Also read every row by index (every row is read once without it) | |
| `--json` | Machine-readable JSON output | |
| `--list` | List available profiles and exit | |
| `-v, --verbose` | Verbose output | |
| `-h, --help` | Show help message | |

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Validation passed |
| 1 | Validation failed (mismatches found, or the file is incomplete) |
| 2 | Error (file not found, bad arguments, unreadable data) |

The structure check fails for a file that is not complete: a packet-mode file
without a valid footer (cut off, or its writer was never closed), or a stream-mode
file that ends inside a row. `--compare` and `--profile` fail for a file that ends inside a
row or packet. The rows it holds are still counted and readable;
`"error"` in the JSON output says what is missing. See `bcsvRepair`.

The structure check also shows the sizes of header and footer and their
metadata; in JSON they are `header_size`, `header_metadata` and
`footer_metadata` (`{"key": {"type": ..., "value": ...}}`, bytes as hex, JSON
metadata as a string).

---

## bcsvRepair — Repair Damaged BCSV Files

Recover data from BCSV files where the writer was interrupted before completing the write (crash, power loss, killed process). Supports all file codecs and all row codecs.

**Packet-mode** files (packet, packet_lz4, packet_lz4_batch, packet_zstd_batch): walks the packet chain at the exact offsets its framing gives, keeps every complete packet, salvages the complete rows of a cut `packet`/`packet_lz4` packet, and writes a footer. It is the same walk `ReaderDirectAccess` uses to index a file without a footer (Python `Reader.count_rows()`), so after a repair the footer's row count, the rows the sequential reader delivers and the `--dry-run` count are the same number. Every packet is checksummed. A file without any complete packet gets an empty footer, as if its writer had closed with zero rows.

**Stream-mode** files (stream, stream_lz4): walks row-by-row using per-row XXH32 checksums, truncates at the last valid row.

### Usage

```bash
bcsvRepair -i broken.bcsv --dry-run                      # Analyze — report damage without modifying
bcsvRepair -i broken.bcsv --dry-run --json               # Machine-readable damage report
bcsvRepair -i broken.bcsv -o repaired.bcsv               # Copy repaired data to new file
bcsvRepair -i broken.bcsv -o repaired.bcsv -v            # Show progress
bcsvRepair -i broken.bcsv --in-place --backup            # Replace the damaged end of the file itself
bcsvRepair -i broken.bcsv -o rows.bcsv --ignore-header-checksum   # Save the rows behind a damaged header
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-i, --input FILE` | Input BCSV file (required) | |
| `-o, --output FILE` | Write repaired file to new location (copy mode) | |
| `--in-place` | Modify input file directly (replace its damaged end); see the notes | |
| `--backup` | With `--in-place`: copy original to `FILE.bak` first, or to `FILE.bak.1`, `.2`, ... if that exists | |
| `--deep` | No effect: every packet is always checked. Kept for compatibility | |
| `--ignore-header-checksum` | With `-o` or `--dry-run`: accept a damaged file header and write a new one; see the notes | |
| `--dry-run` | Analyze only — report what the same command would write, modify nothing | |
| `--json` | Machine-readable JSON output to stdout | |
| `-v, --verbose` | Print progress (packets scanned, rows counted) | |
| `-h, --help` | Show help message | |

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Repair successful (or file already valid) |
| 1 | Repair failed (also: could not write the whole result), refused, or file not repairable |
| 2 | Argument error |

### Notes

- The batch codecs (`packet_lz4_batch`, the default, and `packet_zstd_batch`) compress an entire packet as one block; if the block is cut, zero rows can be recovered from that packet. `packet`/`packet_lz4` recover the complete rows of a packet in which the file simply ends. A packet whose checksum fails, or with a damaged row length, is discarded together with everything after it.
- A writer ended by a crash or `SIGKILL` leaves no footer and a cut last packet. No repair is needed to read it: every reader and tool delivers its complete rows without an error (the tools print one line on stderr). A repair gives it a footer: it then opens without a walk through the file, and `bcsvValidate` accepts it.
- Files repaired by bcsvRepair 1.5.24 or older can carry a footer one batch packet short; repair them again. Direct access refuses a packet that disagrees with the footer (`footer inconsistent with the packets`) instead of serving wrong rows.
- Use `--dry-run --json` in CI pipelines to detect interrupted writes.
- **Metadata.** The header with its metadata stays as it is. The metadata in the footer has its own checksum: it is kept unless it is damaged itself, or cannot be found because the end of the file is damaged too. A warning says so.
- **Damaged header.** Files of 1.6 have a header checksum, and every reader refuses a file whose header is damaged. If the header can still be parsed, `--ignore-header-checksum` copies the rows to a new file with a new header. A warning says that column names, types and flags, and so all values, can be wrong: compare them with what you expect. Metadata in the header is left out if it is damaged. In files up to 1.5 only a contradiction with the footer shows such damage; the file is then refused.
- `rows_discarded` and `recovery_pct` in JSON output say how many rows the repair drops and what share it keeps. With a valid footer they are measured against the footer's row count. Without one they are `null` ("unknown" in the text output) when data follows that cannot be read, for example a cut batch packet, because nobody can tell how many rows it held. A row cut by the end of the file never was complete and does not count.
- `--in-place` writes the new end of the file first and changes the length last. If a write fails, for example because the disk is full, the file is put back as it was and the exit code is 1.
- **Damage in front of readable data.** The sequential reader stops at the first damaged packet, and a repair keeps what it can read. But as long as the footer is valid, `ReaderDirectAccess` still reads the packets behind the damage by index. A repair lists such rows as a warning.
- **Interrupted recordings are a normal case.** A file that just ends early (no footer, a cut last packet or row, zero bytes at the end) is repaired with `--in-place` alone. Exception: zero bytes at the end of a compressed flat file of 1.5, whose header has no checksum. If that header had lost its zero-order-hold flag, they would be rows. (In an uncompressed file the first row shows whether it is flat.) The other exception: a file of 1.5 that ends in its first packet, inside a row more than twice as long as the longest row before it. The length of that row may be damaged.
- **`--in-place` without `--backup` refuses** to cut off what may still be rows: behind damage that more packets, rows or a footer follow, all of the file (then the header may be damaged), or rows that a valid footer counts. Use `-o`, or `--backup`, and keep the original.
- **Zero bytes behind the data.** After a power loss the end of a file can be filled with zero bytes. They are never counted as rows, and a row that ends in them is dropped as incomplete, except in a zero-order-hold file, where a zero byte means "same as the row before": there the rows are kept, and a warning gives their number if there are 512 or more.
- `backup` in JSON output is the path of the copy `--backup` made.

---

## bcsvCompare — Deterministic File Comparison

Compare two BCSV files and return exit code 0 (identical) or 1 (different). Supports combining check modes (names, types, values) for flexible comparison.
[`--diff`](#--diff-show-the-differences) shows the differences, also inserted and deleted rows.

### Mode Selection

Modes are comma-separated (no spaces):

| Aspect | What it checks |
|--------|---------------|
| `names` | Column names must match (header-only, fast) |
| `types` | Column types must match (header-only, fast) |
| `values` | Cell values must match (streams row data) |

**Default** (no `--mode` flag): `all` — equivalent to `names,types,values` (legacy `strict`).

Any combination is valid: `names`, `types`, `values`, `names,types`, `names,values`,
`types,values`, `names,types,values` (or `all`).

Legacy aliases cannot be combined:

| Alias | Expands to |
|-------|-----------|
| `strict` | `all` (names,types,values) |
| `compatible` | `types,values` |
| `value` | `values` |

### Value Coercion Semantics

Whether values are compared strictly or with cross-type coercion depends on whether `types` is also selected:

| `types` selected? | Value comparison strategy |
|------------------|--------------------------|
| **Yes** (`types,values` or `all`) | Types already match — use **strict** per-cell comparison |
| **No** (`values` alone or `names,values`) | Types may differ — use **coerced** cross-type comparison |

### Value Coercion Matrix (when types may differ)

| Comparison | Mechanism | Precision |
|-----------|-----------|-----------|
| int vs int (BOOL included) | `std::cmp_equal` (C++20) | Lossless, handles all signedness |
| BOOL–UINT32 vs float | Both widened to `double` | Always exact |
| INT64/UINT64 vs float | Both widened to `double` | Exact only within ±2^53 |
| float vs float | Both widened to `double` | Always exact |
| STRING vs STRING | Exact string match | — |
| STRING vs numeric | Mismatch (use `--string-to-value` to parse string as number) | — |

"float" stands for FLOAT16, FLOAT8_E4M3, FLOAT8_E5M2, FLOAT and DOUBLE. `NaN` equals `NaN` between two float columns, and never an integer or a string. `--tolerance` applies to every comparison with a float column and to STRING vs numeric; integers compare exactly. An infinity equals the same infinity at any tolerance.

For INT64/UINT64 vs float: if the integer exceeds `±2^53`, default behavior is to report as mismatch. Use `--allow-imprecise` to proceed with double comparison.

String-to-value (`--string-to-value`): trims leading/trailing whitespace, then attempts to parse as number. If parse fails (e.g. `"12x"`), the cells are a mismatch.

### Usage

```bash
bcsvCompare a.bcsv b.bcsv                              # default: all (strict)
bcsvCompare --mode names a.bcsv b.bcsv                 # names only (header-only)
bcsvCompare --mode names,types a.bcsv b.bcsv           # names + types only
bcsvCompare --mode values a.bcsv b.bcsv                # values only (cross-type coercion)
bcsvCompare --mode values --string-to-value a.bcsv b.bcsv # allow string↔number
bcsvCompare --mode types,values a.bcsv b.bcsv          # types + values (compatible)
bcsvCompare --rows 0:99 --cols 2:5 a.bcsv b.bcsv      # compare subset
bcsvCompare -v a.bcsv b.bcsv                           # verbose mismatch report
```

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `--mode MODE` | Comma-separated: `names`, `types`, `values`, `all`, `strict`, `compatible`, `value` | `all` |
| `--string-to-value` | In values mode: parse STRING cells as numbers for comparison | off |
| `--allow-imprecise` | Allow INT64/UINT64 vs float/double beyond ±2^53 | off |
| `--tolerance TOL` | Float/double comparison epsilon | `0.0` |
| `--rows RANGES` | Row indices to compare (inclusive, e.g. `0:99,-10:`) | all rows |
| `--cols RANGES` | Column indices to compare (inclusive, e.g. `2:5`) | all columns |
| `--metadata` | Header and footer metadata must be equal too | off |
| `-v, --verbose` | Report mismatch details to stdout | off |
| `-h, --help` | Show help message | — |

### `--diff`: show the differences

```text
$ bcsvCompare --diff -U 1 old.bcsv new.bcsv
--- old.bcsv
+++ new.bcsv
 header metadata:
-  operator (string) = "me"
+  operator (string) = "you"
@@ -1199,3 +1199,4 @@
 [1199] time=11.99 voltage=12.4
-[1200] time=12 voltage=12.5
+[1200] time=12 voltage=14.2
+[1201] time=12.005 voltage=14.1
 [1201] time=12.01 voltage=12.5
```

The form is that of `diff -u`, but rows are counted from 0. The number in brackets is that in the old
file, for `+` in the new one. If as many rows come as go they are shown in pairs, with only the columns that differ
and the first one; `--cols :` shows all. Columns that only one file has are listed, and the rows are compared by
the others. The exit code is 1 if there are differences, also when a patch is written.

| Option | Description | Default |
|--------|-------------|---------|
| `--format unified\|json\|patch` | Text, one JSON object, or a patch for [bcsvPatch](#bcsvpatch--apply-a-patch) | `unified` |
| `-o, --output FILE`, `--overwrite` | Write to FILE; replace it | standard output |
| `-U, --context N` | Equal rows around differences; a patch needs at least 1 | `3`, patch: `1` |
| `--max-hunks N` | Stop after N places with differences | all |
| `--cols RANGES` | Compare only these columns, by index or name | all |
| `--color auto\|always\|never` | `NO_COLOR` turns it off | `auto` |
| `--git` | For `diff.<name>.command` of git, see [above](#git) | |

The JSON object has `base`, `new`, `rows_base`, `rows_new`, `creation_time` (`from`, `to`), `columns` (`removed`, `added`),
`metadata` (`header` and `footer`, each with `removed`, `added`, `changed`), `hunks` (`base_start`, `base_len`, `new_start`,
`new_len`, `base_rows`, `new_rows`), `truncated` and `equal`.

Values are compared bit by bit: 0.0 is not -0.0. Packets at the start of both files that have the same
bytes are not decoded, so files that differ only in metadata or at their end are compared at 2 GB/s.

### Range Syntax

Ranges use inclusive indexing and support comma-separated, disjoint ranges:

| Example | Meaning |
|---------|---------|
| `5` | Single index 5 |
| `0:99` | Indices 0 through 99 |
| `:100` | First 101 indices (0:100) |
| `-10:` | Last 10 indices |
| `0:9,50:59` | Two disjoint ranges |

### Exit Codes

0 (identical), 1 (different), 2 (argument / file error).

### Examples

```bash
# CI guard: fail the pipeline if outputs differ
bcsvCompare --mode compatible release.bcsv staging.bcsv

# Compare only column names (fast, header-only — ignores row data)
bcsvCompare --mode names a.bcsv b.bcsv

# Compare only the first 100 rows, columns 0-4
bcsvCompare --rows :99 --cols 0:4 a.bcsv b.bcsv

# Cross-type value comparison with tolerance
bcsvCompare --mode value --tolerance 0.001 a.bcsv b.bcsv

# Verbose report of which columns are different
bcsvCompare -v a.bcsv b.bcsv
```

### Differences from bcsvValidate --compare

`bcsvValidate --compare` is a sub-mode of the validation tool, focused on structural validation and pattern matching.  `bcsvCompare` is a dedicated, faster diff tool with:

- Combining mode selection (names, types, values) for flexible checking
- Header-only fast path when only names and/or types are checked
- Cross-type value coercion with precise lossless comparison (`std::cmp_equal`, float vs double widening)
- String-to-value parsing for STRING ↔ numeric comparisons
- Precision guard for INT64/UINT64 vs float/double (`--allow-imprecise`)
- Row/column range scoping for targeted comparisons
- Cleaner exit-code semantics (0 = same, 1 = different)
- No CSV input support (both files must be BCSV)
- NaN values compare equal (NaN == NaN)
- Out-of-range `--rows`/`--cols` exits with code 2

---

## bcsvCast — Column Type Cast (Scan / Narrow / Static / Dynamic)

Change BCSV column types. **Auto** modes derive the smallest lossless type by scanning the data; **explicit** modes apply a caller-supplied type SPEC. Replaces the former `bcsvNarrowType` (whose behavior is now `bcsvCast --optimize`).

**Note:** With the default codec (delta + packet_lz4_batch), narrowing may yield little or no on-disk savings because integers use zigzag + VLE and floats use XOR + zero-stripping before LZ4. The primary beneficiaries are **flat**-codec files, or fixed-width consumers (C API, Unity P/Invoke, mmap). Reported savings are **max theoretical (flat codec)**.

### Usage

```bash
bcsvCast data.bcsv                          # Scan: report smallest lossless types (read-only)
bcsvCast data.bcsv out.bcsv                 # Narrow + apply (default when an output is given)
bcsvCast --optimize --in-place data.bcsv      # Auto-narrow in place
bcsvCast --static '0=int32,3=float' data.bcsv out.bcsv   # Force these casts (clamp lossy)
bcsvCast --dynamic '0=int32,3=float' data.bcsv out.bcsv  # Cast if lossless, else skip the column
bcsvCast --scan --json data.bcsv            # Machine-readable plan (agent-friendly)
```

### Modes

| Mode | Target types | Writes? | On loss |
|------|--------------|---------|---------|
| `--scan` | auto-derived | never (read-only) | reports smallest lossless types |
| `--optimize` | auto-derived | if output given | lossless by construction |
| `--dynamic SPEC` | from SPEC | if output given | skips any column that would lose data |
| `--static SPEC` | from SPEC | if output given | applies anyway; clamps lossy cells |

Default mode (no flag): `--optimize` when an output path is present, else `--scan`.

The output keeps the codecs, the packet size and all metadata of the input. Its
creation time is the time of the conversion.

### Type SPEC

Quote it (shells expand unquoted `{ }`). Two mutually exclusive forms:

- **Map** — `'0=int32,price=uint64,7:8=float,-1=bool'` (index, `i:j` range, or column **name** `=` type; negative-from-end indices allowed; a subset of columns; numeric-looking names must be addressed by index).
- **List** — `'int32,uint64,bool,...'` (one type per column, covering **every** column).

Type names: `bool int8 int16 int32 int64 uint8 uint16 uint32 uint64 float double string float16 float8_e4m3 float8_e5m2`, plus aliases `i8..i64`, `ui8..ui64`/`u8..u64`, `b`, `ch`/`char`/`byte` (→uint8), `f`/`f32`, `d`/`f64`, `f16`/`half`, `str`/`s`, `int`=int32, `long`=int64, `short`, `ushort`, `uint`=uint32, `ulong`.

### Options

| Option | Description | Default |
|--------|-------------|---------|
| `-o, --output FILE` | Output BCSV file (enables apply) | — |
| `--in-place` | Rewrite `INPUT_FILE` in place (temp + atomic rename) | — |
| `--overwrite` | Allow overwriting an existing `OUTPUT_FILE` | — |
| `--cols SPEC` | Restrict `--scan`/`--optimize` to columns, by index range or name (`0:3,temp,7:-1`) | all |
| `--tolerance TOL` | Absolute epsilon for float/int loss tests | 0.0 |
| `--string-to-value` | `--scan`/`--optimize` also consider STRING→numeric | off |
| `--json` | Emit the plan/result as JSON on stdout | — |
| `-v, --verbose` | Per-column details and progress to stderr | — |
| `-h, --help` | Show help message | — |

### Force semantics (`--static`)

Non-representable cells are made deterministic rather than rejected. Integer targets: out-of-range → **saturate/clamp** to the target min/max; float→int → round to nearest (`std::round`); `NaN`→0; `±Inf`→min/max. A BOOL target takes every nonzero value, `NaN` included, as true. Float targets round to the nearest value of the type: too large → infinity, or `NaN` in `float8_e4m3`, which has no infinity; `NaN` stays `NaN`. A non-numeric **string** is a hard error (exit 1). Each affected column is reported on stderr.

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Success (lossy `--static`/`--dynamic` still exit 0; loss is reported on stderr) |
| 1 | Runtime error (invalid file, unparseable forced string, write failure) |
| 2 | Argument error (bad flags/SPEC, conflicting modes) |

### Examples

```bash
# Discover what would narrow (read-only)
bcsvCast sensor.bcsv
bcsvCast --scan --json sensor.bcsv        # → suggested_spec for reuse

# Auto-narrow and verify values round-trip
bcsvCast sensor.bcsv narrow.bcsv
bcsvCompare --mode value sensor.bcsv narrow.bcsv

# Force an id column to int32 and a noisy sensor to float32
bcsvCast --static '0=int32,3=float' sensor.bcsv out.bcsv --overwrite

# Same, but skip any column that would lose data
bcsvCast --dynamic '0=int32,3=float' sensor.bcsv out.bcsv
```
