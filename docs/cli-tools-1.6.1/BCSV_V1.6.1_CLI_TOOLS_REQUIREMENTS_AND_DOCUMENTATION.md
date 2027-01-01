# BCSV 1.6.1 — CLI Tools: Requirements and Documentation

**Status:** specification — 2027-01-01
**Scope:** feature requirements, option reference, outputs, examples and operating-system
behaviour for the 1.6.1 CLI tools. This document is the source for `--help` texts and the
`src/tools/CLI_TOOLS.md` sections; implementers tick it off in
[BCSV_V1.6.1_CLI_TOOLS-TODO.md](BCSV_V1.6.1_CLI_TOOLS-TODO.md).

Tools covered: `bcsvGrep`, `bcsvSed`, `bcsvCompare --diff`, `bcsvPatch`, `bcsvMerge`,
optional `bcsvCatalog`; notes on existing tools.

Requirement IDs (`GR-*`, `SD-*`, `DF-*`, `PT-*`, `MG-*`, `CT-*`, `CM-*`) are referenced
by tests and gates.

---

## 1. Conventions for all new tools

### 1.1 Invocation

```text
bcsv<Name> [OPTIONS] [FILES...]
```

- `-h, --help` prints usage; `-V, --version` prints `bcsv<Name> (BCSV 1.6.1)` and the
  licence block (existing `setupVersionFlag`).
- Option names follow the existing tools where a feature exists
  (`--metadata`, `--footer-metadata`, `--metadata-json`, `--remove-metadata`,
  `--drop-metadata`, `--row-codec`, `--file-codec`, `--compression-level`,
  `--block-size`, `--overwrite`, `--in-place`, `--dry-run`).
- Positions stay Unix-style on Windows too (`allow_windows_style_options(false)`, already
  the convention in `cli_app.h`), so `/path/to/file` is never read as an option.
- **`-` as a positional means stdin** (list of paths or BCSV stream depending on the
  option, see each tool); `-o -` means stdout where a tool writes one stream.

### 1.2 Streams, output and colour

| Rule | Requirement |
|---|---|
| stdout | Data only. Every tool writes its result or report here. |
| stderr | Errors, progress, `--stats`, warnings. Never mixed into stdout. |
| `--stats` | One summary block on stderr; always machine-readable key=value lines; also included in `--json`/`--jsonl` output when that is used. |
| Colour | `--color=auto\|always\|never` (default `auto`, i.e. only when stdout is a tty and `NO_COLOR` is unset); colour never appears in `--jsonl`/`--csv`/`--format patch`. |
| Output encoding | UTF-8 everywhere; Windows binary mode where bytes are written (`_setmode`). |

### 1.3 Common options

| Option | Applies to | Meaning |
|---|---|---|
| `-r, --recursive` | grep, sed, catalog | Directories are walked recursively |
| `--glob PATTERN` | grep, sed, catalog | Filter file names while walking (fnmatch: `*`, `?`, `[..]`) |
| `--files-from FILE\|-` | grep, sed, catalog | Read file paths from FILE (one per line; NUL-terminated with `--null`) instead of/in addition to positionals |
| `--null` | grep, sed, catalog | NUL-terminated input lists and `-l`/`-L` output (for `xargs -0`) |
| `-j, --jobs N` | grep, sed, compare, patch, merge | Worker threads; `0` = hardware concurrency; default `1`. Output order stays input order unless `--unordered`. |
| `--unordered` | grep | Allow output in completion order (faster) instead of input order |
| `--stats` | all | Counters on stderr: files probed, files skipped by gate, packets/rows decoded, bytes read, time, tier used |
| `--json` | compare, patch, merge, sed | Machine-readable whole-result report on stdout (schema per tool) |
| `--jsonl` | grep | One JSON object per event on stdout (schema per tool) |
| `--format text\|jsonl\|csv\|unified` | grep/compare/merge as listed per tool | Output format selector |
| `--where-meta PRED` | grep, sed | Metadata gate evaluated on the probe; files that fail are not opened for rows (see §1.5) |
| `--rows RANGES` | grep, sed, compare | Row index ranges, existing grammar (`0:99,200:-10`); uses `ReaderDirectAccess`; refuses stream mode / interrupted files |
| `--cols SPEC` | grep, sed | Column names or indices (existing sampler SPEC-compatible list) |
| `--param NAME=VALUE` | grep, sed | VM parameter, repeatable |
| `--version`, `-h/--help` | all | Standard |

Environment variables: `BCSV_JOBS` (default for `--jobs`), `NO_COLOR` (disables colour),
`BCSV_NO_COLOR` (same). Nothing else; no config files.

### 1.4 Result record envelope

All `--jsonl`/`--json` outputs carry `"tool"` and `"schema": 1` for versioning. An agent
may rely on exact key names; new optional keys may be added within a schema version,
keys are never renamed or removed.

### 1.5 Metadata predicate syntax (`--where-meta`, `--key`, `--value`)

| Form | Meaning |
|---|---|
| `--where-meta KEY=VALUE` | File passes when any entry of either section has key matching `KEY` (glob if it contains `*`/`?`) and value matching `VALUE` (glob for strings, numeric/bool comparison when the entry's type is numeric/bool) |
| `--where-meta KEY` | File passes when the key exists in either section |
| `--where-meta section:KEY=VALUE` | `header:` or `footer:` prefix restricts the section |
| `--where-meta user:KEY=VALUE` | Reserved `bcsv.*` keys are ignored |

Repeatable; all predicates must match (AND). Value text form is the same as
`bcsvHeader -m` prints: strings unquoted, bool `true`/`false`, integers decimal, doubles
shortest round-trip, JSON as its text, BYTES as `0x` + hex.

### 1.6 Exit codes

| Tool | 0 | 1 | 2 |
|---|---|---|---|
| `bcsvGrep` | ≥1 match | no match | error (arguments, unreadable input when strict) |
| `bcsvSed` | done (changed or unchanged) | runtime error | argument error |
| `bcsvCompare` | identical | different | error |
| `bcsvPatch` | applied / verified / identical | refused (base mismatch, corrupt patch) | argument or I/O error |
| `bcsvMerge` | clean merge | conflicts remain | argument or I/O error |
| `bcsvCatalog` | done | runtime error | argument error |

`bcsvGrep` continues past unreadable files (greps behaviour): the failure is reported on
stderr and counted in `--stats`; the exit code reflects matches. A damaged BCSV file
(checksum failure) is reported, not fatal; use `bcsvValidate`/`bcsvRepair` on it.

---

## 2. `bcsvGrep`

### 2.1 Purpose

Search metadata (`--meta`) or rows (`--conditional`, `-e`) across one or many files.
Metadata mode never decodes rows; row mode gates files with `--where-meta` first.

### 2.2 Synopsis

```text
bcsvGrep --meta   [META-OPTIONS] [COMMON] [FILES...]
bcsvGrep          [ROW-OPTIONS]  [COMMON] [FILES...]
```

### 2.3 Options — metadata mode

| Option | Req | Description |
|---|---|---|
| `--meta` | GR-1 | Search metadata only; no rows are read. Requires `--key` and/or `--value` |
| `--key PATTERN` | GR-2 | Key pattern (glob). Repeatable; a file matches the key part if any entry matches any pattern |
| `--value PATTERN` | GR-3 | Value pattern applied to the entries whose key matched (or any entry if only `--value` given) |
| `--type TYPE` | GR-4 | Restrict to a type: `null bool int64 uint64 double string json bytes` |
| `--section header\|footer\|both` | GR-5 | Default `both` |
| `--user` | GR-6 | Hide reserved `bcsv.*` entries (except when a `--key` pattern explicitly starts with `bcsv.`) |
| `-l, --files-with-matches` | GR-7 | Print only file names |
| `-L, --files-without-match` | GR-8 | Print names of files with no matching entry |
| `-c, --count` | GR-9 | Count matching entries per file (`file:count`, one line per file; only files with count > 0 unless `-L`) |
| `-q, --quiet` | GR-10 | Print nothing; exit 0 on first match, 1 otherwise |
| `-m, --max-count N` | GR-11 | Stop after N matching entries per file |

### 2.4 Options — row mode

| Option | Req | Description |
|---|---|---|
| `--conditional EXPR` | GR-20 | Sampler VM boolean expression; a row matches when it is true. Long-only in `bcsvGrep` (`-c` is count, as in grep) |
| `-e, --expr PATTERN` | GR-21 | Literal substring search over STRING columns (Boyer–Moore–Horspool; no regex). With `--conditional`, both must hold |
| `-i, --ignore-case` | GR-22 | Case-insensitive `-e` (ASCII case folding; UTF-8 bytes otherwise) |
| `--cols SPEC` | GR-23 | Restrict `-e` to these columns and project the printed output to them |
| `--where-meta PRED` | GR-24 | Metadata gate (§1.5); files failing it are never opened for rows |
| `--rows RANGES` | GR-25 | Restrict to row indices (direct access; refuses stream/interrupted files) |
| `--param NAME=VALUE` | GR-26 | VM parameter, substitute `$NAME` in `--conditional` |
| `-m, --max-count N` | GR-27 | Stop scanning a file after N matches |
| `-l/-L/-c/-q` | GR-28 | As in metadata mode, counting matching rows |

### 2.5 Output

**Metadata mode, text (default)** — one line per matching entry:

```
recordings/run07.bcsv:operator (string) = "me"
recordings/run07.bcsv:bcsv.col.2.unit (string) = "m/s"
```

(built with the existing `printMetadata` value formatting so `bcsvHeader -m` and
`bcsvGrep --meta` print identical values).

**Row mode, text (default)** — `file:row:column=value` pairs of the matched columns, or
the whole row when neither `--conditional` nor `--cols` narrows it:

```
rec/run07.bcsv:1234 status="FAULT" voltage=14.2
```

With `--conditional` only, all columns the expression references are printed (plus
`--cols` if given); values use the same formatting as `bcsvHead` CSV for numbers and
quoted strings.

**JSONL** (`--jsonl`):

```json
{"tool":"bcsvGrep","schema":1,"mode":"meta","file":"recordings/run07.bcsv","section":"header","key":"operator","type":"string","value":"me"}
{"tool":"bcsvGrep","schema":1,"mode":"row","file":"rec/run07.bcsv","row":1234,"match":{"status":"FAULT","voltage":14.2}}
```

- With `-l`, emits `{"tool":"bcsvGrep","schema":1,"file":"..."}` once per matching file
  (still one JSON object per line; `--null` does not apply in JSONL).
- With `-c`, emits `{"tool":"bcsvGrep","schema":1,"file":"...","count":5}` per file
  (count 0 files included).
- `--format csv`: header
  `file,section,key,key_type,value,value_type` in metadata mode; rows as
  `file,row,<selected columns>` in row mode.

### 2.6 Usage

```bash
# find files by a metadata key/value (probe only, no rows decoded)
bcsvGrep --meta --key operator --value me -r recordings/

# all files whose converter provenance is mcap2bcsv, then tag them
bcsvGrep --meta --key bcsv.provenance.converter --value mcap2bcsv -l --null -r recordings/ \
  | xargs -0 bcsvSed --metadata triaged=1 --in-place

# unique units across a corpus (counts)
bcsvGrep --meta --key 'bcsv.col.*.unit' --jsonl -r . | jq -r '.value' | sort | uniq -c

# count files with any user metadata
bcsvGrep --meta --key '*' --user -l -r . | wc -l

# payload search, gated by metadata
bcsvGrep --where-meta 'bcsv.provenance.converter=mcap2bcsv' \
         --conditional 'X[0]["status"] == "FAULT" && X[0]["voltage"] > 12' \
         --jsonl -r recordings/ \
  | jq -r 'select(.match.voltage > 14) | .file'

# literal substring in any string column, stop at first hit per file
bcsvGrep -e overcurrent -l -m 1 recordings/run07.bcsv

# count matching rows around a range, small-packet file
bcsvGrep --conditional 'X[0]["ok"] == false' --rows 1000000:1001000 --stats run07.bcsv
```

### 2.7 Performance requirements

| Req | Requirement |
|---|---|
| GR-30 | `--meta` reads only header/footer metadata; no packet decode. Gate: ≥1 000 files/s/core (100-column files, warm cache, Linux); RSS <20 MiB |
| GR-31 | `--where-meta` failure ⇒ zero packets decoded for that file (proved by `--stats`) |
| GR-32 | Packet-parallel scan enabled only when the compiled expression is window-free (`min_offset == max_offset == 0`); output identical to sequential |
| GR-33 | `-m`/`-l`/`-q` stop reading a file as soon as the answer is decided |
| GR-34 | Row scan throughput within 5% of `bcsvSampler` with the same condition; RSS independent of file size (<64 MiB on a 1 GB file) |

### 2.8 Errors and edge cases

- `--meta` without `--key`/`--value` → exit 2 ("--meta needs --key and/or --value").
- BCSV 1.5 files have no metadata: in `--meta` mode they simply do not match (not an
  error); with `--stats` they count as probed without metadata.
- Stream-mode files: no footer metadata; header metadata still searched.
- Interrupted file (no footer): header metadata searched; `--stats` notes missing footer;
  row mode reads complete rows to the cut (library behaviour).
- Damaged footer metadata: a warning to stderr; the file is treated as having no footer
  metadata (matches `bcsvHeader`/`bcsvValidate` behaviour).
- `--rows` on stream/interrupted file → error message with the library's reason; other
  files continue, exit status follows matches (tool reports on stderr).
- Reserved keys `bcsv.*` are readable (e.g. `bcsv.col.0.unit`, provenance); unknown keys
  from newer releases are matched and printed like any other.
- A key in header **and** footer (foreign file): both entries are searched; output names
  the section.

---

## 3. `bcsvSed`

### 3.1 Purpose

Change metadata or rows of existing BCSV files in a scriptable, atomically safe way.
Metadata edits use the cheapest safe tier (footer rewrite, same-size header patch,
`convertFile` copy). Row edits rewrite the file through the normal writer.

### 3.2 Synopsis

```text
bcsvSed [METADATA-OPTIONS] [COMMON] [FILE...]                 # metadata edits
bcsvSed [ROW-OPTIONS]      [COMMON] FILE                       # row edits (one file)
```

### 3.3 Options — metadata edits

Option names continue the existing `csv2bcsv`/`bcsvConvert` vocabulary.

| Option | Req | Description |
|---|---|---|
| `--metadata KEY=VALUE` | SD-1 | Set a STRING in the header (repeatable) |
| `--metadata-json KEY=JSON` | SD-2 | Set a JSON value (text not parsed) in the header |
| `--metadata-int KEY=N`, `--metadata-uint KEY=N`, `--metadata-float X`, `--metadata-bool KEY=true\|false`, `--metadata-null KEY`, `--metadata-file KEY=PATH` | SD-3 | Typed setters in the header (INT64, UINT64, DOUBLE, BOOL, NULL, BYTES read from file) |
| `--footer-metadata KEY=VALUE`, `--footer-metadata-json KEY=JSON`, `--footer-metadata-int`, `--footer-metadata-uint`, `--footer-metadata-float`, `--footer-metadata-bool`, `--footer-metadata-null`, `--footer-metadata-file` | SD-4 | The same for the footer |
| `--remove-metadata KEY` | SD-5 | Remove KEY from header and footer (warning if absent: "no metadata key=… to remove") |
| `--drop-metadata` | SD-6 | Drop all metadata of the input; only pairs given on this command line remain |
| `--where-meta PRED` | SD-7 | Only files passing the gate are edited (with `-r`); others are left untouched and counted |
| `-i, --in-place` | SD-8 | Replace the input file (via temp sibling + rename, or the safe in-place tier; see §3.6) |
| `--safe` | SD-9 | Force the atomic `convertFile` tier even when a cheaper in-place tier exists |
| `-o FILE` | SD-10 | Write the result to FILE (single input only); `--overwrite` replaces an existing FILE |
| `--dry-run` | SD-11 | Report what would change (keys, tier, estimated bytes); write nothing |
| `--creation-time N` | SD-12 | Creation time for rewritten files (default: as in the input) |
| `--stats` | SD-13 | Include the tier used and bytes written |

Typed `--metadata-*` values are validated by the same rules as `Metadata::set`:
reserved keys only with their registered type (`bcsv.col.<i>.unit` STRING, …); a key may
not be in header and footer at the same time (error naming the library's message).

### 3.4 Options — row edits

| Option | Req | Description |
|---|---|---|
| `-c, --conditional EXPR` | SD-20 | Selector: only rows where EXPR is true are targets of `-e` |
| `-e, --edit ASSIGNMENT` | SD-21 | Assignment `X[0]["col"] = EXPR` (or column index `X[0][1] = EXPR`); repeatable, applied in order, sees the previous edits |
| `-d, --delete EXPR` | SD-22 | Delete rows where EXPR is true (independent of `-c`/`-e`; can be combined) |
| `--param NAME=VALUE` | SD-23 | VM parameter |
| `--rows RANGES` | SD-24 | Restrict row edits to these rows |
| `--row-codec`, `--file-codec`, `--compression-level`, `--block-size` | SD-25 | Output encoding (default: as in the input when unchanged? see below) |
| `-i, --in-place`, `-o FILE`, `--overwrite`, `--dry-run`, `--stats` | SD-26 | As above; row edits always write to a temp file and rename |
| `--creation-time N` | SD-27 | Default: preserved from the input |

Output encoding: when `-i` and no codec option is given, the input's row codec, file
codec, compression level and packet size are preserved (like `convertFile`). If any is
given, the file is re-encoded with it. Metadata is copied with `copyMetadata`
(column attributes follow their columns; with `-d`, `nulls_filled` is dropped as in
`bcsvSampler`).

If no row matches any `-c`/`-e`/`-d`, the file is **not rewritten** ("no changes").

### 3.5 Usage

```bash
# metadata: add or modify (insert-or-replace)
bcsvSed --metadata operator=me -i data.bcsv
bcsvSed --metadata operator=you -o copy.bcsv data.bcsv
bcsvSed --metadata-json run='{"id":7,"tags":["night"]}' -i data.bcsv
bcsvSed --metadata-int run=42 -i data.bcsv
bcsvSed --metadata-bool bcsv.col.3.monotonic=true -i data.bcsv

# footer metadata (O(footer) in-place), end-of-run status
bcsvSed --footer-metadata finished=ok -i data.bcsv

# delete a key, delete all metadata
bcsvSed --remove-metadata car -i data.bcsv
bcsvSed --drop-metadata --metadata keep=this -o clean.bcsv noisy.bcsv

# move a key between sections: remove, then set on the other side
bcsvSed --remove-metadata car --footer-metadata car=A7 -i data.bcsv

# bulk edit over a corpus, gated by metadata
bcsvGrep --meta --key operator --value me -l --null -r recordings/ \
  | xargs -0 bcsvSed --metadata triaged=1 --in-place

# force the atomic path (convertFile, read-back verified)
bcsvSed --safe --metadata operator=me -i data.bcsv

# rows: fix one column on fault rows
bcsvSed -c 'X[0]["status"] == "FAULT"' \
        -e 'X[0]["retries"] = X[0]["retries"] + 1' -i run07.bcsv

# delete low-quality rows
bcsvSed -d 'X[0]["quality"] < 0.1' -i run07.bcsv

# preview
bcsvSed --dry-run --metadata operator=me -i data.bcsv
```

### 3.6 Edit tiers and crash semantics

| Tier | Selected when | Report line example |
|---|---|---|
| T1 | All changes are footer entries and the footer exists | `footer metadata edited in place (2 keys, 0 rows read)` |
| T2 | All changes are header entries and the **stored** METADATA section keeps its size (encoded payload — and with LZ4 its compressed size — identical) | `header metadata patched in place (1 key, 0 rows read)` |
| T3 | Header size changes, `--drop-metadata`, `--safe`, or row edits | `file rewritten (convertFile copy, 1.3 GB/s)` / `rows re-encoded (N rows changed)` |

T2 is a controlled rewrite, not an external byte patch: the whole METADATA section is
written again and the header `xxh32` is recomputed in the same operation (creation time
and schema untouched). `docs/MIGRATION_1.6.md` explains why third-party programs cannot
patch header bytes of a 1.6 file; `bcsvSed` keeps that invariant valid.

- T1 truncates the file at the footer start and appends the new footer. If the process is
  killed between the two steps the file loses its footer; **all rows are intact** and
  `bcsvRepair -i file.bcsv --in-place` writes a new footer. This is the only in-place
  write; `--safe` avoids it.
- T2 overwrites the metadata bytes and the header checksum; a damaged write is detected
  by the header `xxh32` and `bcsvRepair --ignore-header-checksum` recovers the rows.
- T3 is transactional: temp sibling, read-back verify, rename; the input stays untouched
  on any failure.
- `--dry-run` reports the tier that would be used without doing it.

### 3.7 Exit codes and errors

- 0 on success (changed or unchanged), 1 on runtime errors (write failure, damaged input
  that cannot be read, refusal to overwrite without `--overwrite`), 2 on argument errors.
- Metadata options and row options in one invocation are refused (exit 2: "metadata and
  row edits cannot be combined; run two commands") — keeps semantics and tiers clear.
- Multiple inputs require `-i` (or `-r` with `-i`); `-o` with more than one input → exit 2.
- Input must not equal `-o` without `--in-place` (`_in_`-place message as in `convertFile`).
- A key set in both header and footer by the same command → exit 2 before any write.

---

## 4. `bcsvCompare --diff` (extension)

### 4.1 Purpose

Existing comparison stays byte-for-byte compatible in default mode. `--diff` adds a
semantic diff of metadata, schema and rows, with bounded memory, and can emit a
`.bcsvpatch` file.

### 4.2 New options

| Option | Req | Description |
|---|---|---|
| `--diff` | DF-1 | Enable semantic diff output (implies metadata comparison) |
| `--format unified\|json\|patch` | DF-2 | Output format with `--diff`; default `unified` |
| `-o FILE` | DF-3 | With `--format patch`: write the patch to FILE (`--overwrite` to replace) |
| `--context N` | DF-4 | Rows of context around each hunk in `unified` (default 3) |
| `--max-hunks N` | DF-5 | Stop after N hunks; report truncation (`truncated: true`); 0 = unlimited |
| `--window N` | DF-6 | Alignment window size in rows (default 1024) |
| `-j, --jobs N` | DF-7 | Worker threads over packet pairs |
| `--stats` | DF-8 | Phase report: packets skipped by identity, rows hashed, time per phase |

Existing options (`--mode`, `--tolerance`, `--rows`, `--cols`, `--metadata`,
`--string-to-value`, `--allow-imprecise`, `-v`) keep their meaning; `--diff` and
`--mode` are independent (a diff always compares values; `--mode` still controls the
classic exit-code comparison when no `--diff` is used).

### 4.3 Output — `--format unified`

```text
# bcsvCompare --diff: base.bcsv -> new.bcsv
# rows: 100000 -> 100005; metadata: header 1 changed, footer 1 added
header metadata:
- operator (string) = "me"
+ operator (string) = "you"
+ run (int64) = 42
footer metadata:
+ finished (string) = "ok"
@@ base 1200..1202 -> new 1200..1200 (3 rows replaced by 1)
- [1200] id=7 v=12.5 status="OK"
- [1201] id=8 v=13.0 status="OK"
- [1202] id=9 v=13.5 status="OK"
+ [1200] id=7 v=14.2 status="FAULT"
@@ base 99998..99999 -> new 99998..100004 (0 base rows, 5 rows added)
+ [99998] ...
```

- Metadata lines: `-` removed, `+` added, `-` then `+` for changed (value from
  `printMetadata` formatting).
- Hunk header: `@@ base A..B -> new C..D (N rows replaced by M)`; pure insert/delete
  wording `(0 base rows, M rows added)` / `(N rows removed, 0 new rows)`.
- Row lines with `--cols` restrict columns; `--context N` prints unchanged rows around
  hunks inside the hunk block.
- Values are shown with the same rules as `bcsvHead`/`bcsvCompare -v`.

### 4.4 Output — `--format json`

```json
{
  "tool":"bcsvCompare","schema":1,
  "base":"base.bcsv","new":"new.bcsv",
  "equal":false,
  "rows_base":100000,"rows_new":100005,
  "metadata":{
    "header":{"changed":{"operator":{"from":"me","to":"you"}},"added":{"run":{"type":"int64","value":42}},"removed":{}},
    "footer":{"added":{"finished":{"type":"string","value":"ok"}},"changed":{},"removed":{}}
  },
  "hunks":[
    {"base_start":1200,"base_len":3,"new_start":1200,"new_len":1,
     "base_rows":[1200,1201,1202],
     "new_rows":[{"id":7,"v":14.2,"status":"FAULT"}]}
  ],
  "truncated":false
}
```

- Row objects carry all compared columns unless `--cols` narrows them; `new_rows` is
  always complete for an included hunk; `--max-hunks` bounds the total size.
- Byte values are hex strings (`0x…`), JSON metadata is its text.

### 4.5 Output — `--format patch`

Writes a `BCVP` patch (§5.2) to `-o`; to stdout only a one-line report or JSON summary
with `--json`. **Requirement DF-10:** the generated patch is deterministic — same base
and new files give identical bytes, independent of time and locale.

### 4.6 Git external diff driver mode

```bash
git config diff.bcsv.command "bcsvCompare --git"
```

`bcsvCompare --git PATH OLD-FILE OLD-HEX OLD-MODE NEW-FILE NEW-HEX NEW-MODE` is invoked
by git with 7 arguments.

- Prints the `unified` diff labelled `a/PATH` and `b/PATH` (git-style headers).
- **Always exits 0 when the diff was produced** (git treats a non-zero exit of an
  external diff command as a driver failure). Internal errors exit 2 with a message on
  stderr.
- For added/removed files (`OLD-HEX`/`NEW-HEX` all-zero) prints a short
  "(new file, N rows)" / "(deleted, N rows)" summary.

### 4.7 Performance requirements

| Req | Requirement |
|---|---|
| DF-20 | Identical files (or files differing only in metadata) diff at ≥0.8 GB/s on Linux via packet identity; memory ≤35 MiB |
| DF-21 | Differing files: ≤2× the cost of one full decode pass plus the packet hash pass; memory O(window) |
| DF-22 | `--jobs` output identical to `--jobs 1` |

---

## 5. `bcsvPatch`

### 5.1 Purpose

Describe, verify and apply `.bcsvpatch` files produced by `bcsvCompare --diff --format patch`.
Applying copies untouched base ranges in packet order and splices replacement rows from
an embedded BCSV blob. Metadata-only patches never read rows.

### 5.2 Patch file format (`BCVP`, summary — full spec in `docs/BCVP_FORMAT.md`)

```text
"BCVP" | u16 version=1 | u16 flags
       | u64 base_row_count | u64 base_content_hash | u64 new_content_hash
       | u32 layout_len  | layout_block
       | u32 meta_len    | metadata_payload      (Metadata::encode: manifest scalars)
       | u32 hunk_count  | hunk_record × hunk_count    (40 B: base_start, base_len,
                                                       blob_first_row, row_count, base_fp_seed)
       | u32 blob_len    | blob_bytes           (BCSV file with the replacement rows)
       | u64 xxh64(all bytes before)
```

- No JSON in the file (ADR-0015); `--describe --json` renders a JSON view for tools.
- Blob written with `creation_time = 0`; deterministic.
- A metadata-only patch has `hunk_count = 0`, `blob_len = 0` and carries the new metadata
  pairs in the manifest.

### 5.3 Synopsis and options

```text
bcsvPatch --describe PATCH [--json]
bcsvPatch --verify BASE PATCH
bcsvPatch BASE PATCH (-o OUT | -i) [--overwrite] [--dry-run] [--json] [--stats]
```

| Option | Req | Description |
|---|---|---|
| `--describe` | PT-1 | Print what the patch does: base/new row counts, content hashes, hunk list (ranges and counts), metadata delta. Text or `--json` |
| `--verify` | PT-2 | Check that the patch applies to BASE without writing (header identity, each hunk's base fingerprints, checksums). Exit 0/1 |
| `-o FILE` | PT-3 | Output path; must differ from BASE (unless `--in-place`); refuses existing FILE without `--overwrite` |
| `-i, --in-place` | PT-4 | Replace BASE via temp + rename or safe tier (metadata-only) |
| `--dry-run` | PT-5 | Print the plan (hunks, bytes to copy, tier) and exit without writing |
| `--json` | PT-6 | Machine-readable report: `{tool, schema, base, patch, rows, hunks_applied, metadata_changed, tier, changes}` |
| `--stats` | PT-7 | Rows copied, rows spliced, packets copied, bytes, time, memory tier |
| `--no-fingerprint-check` | PT-8 | Skip per-hunk base fingerprint verification (fast, unsafe; refuses nothing) |

### 5.4 Usage

```bash
# preview a patch someone sent
bcsvPatch --describe fix.bcsvpatch
bcsvPatch --describe --json fix.bcsvpatch | jq '.metadata.header.changed'

# check before applying
bcsvPatch --verify data.bcsv fix.bcsvpatch && bcsvPatch data.bcsv fix.bcsvpatch -o fixed.bcsv

# apply in place (atomic via temp+rename)
bcsvPatch data.bcsv fix.bcsvpatch --in-place

# metadata-only patch on a huge file: applies in milliseconds
bcsvPatch big.bcsv tag.bcsvpatch --in-place --stats
# -> footer metadata edited in place (1 key, 0 rows read)

# dry run for an agent to decide
bcsvPatch data.bcsv fix.bcsvpatch --dry-run --json
```

### 5.5 Behaviour

- Identity checks in cost order (the full content hash costs a decode pass, so it is
  not computed during a plain apply): (1) layout must match; (2) row count must match;
  (3) metadata hashes from the manifest versus the BASE probe; (4) per-hunk base
  fingerprints as hunks are visited during apply. A corruption of an untouched region
  is not detected unless `--verify` is used, which hashes the whole base (documented
  cost).
- Hunk rows are read from the blob with an ordinary `Reader`, written with an ordinary
  `Writer` through `RowSink`; output codecs default to the BASE's codecs (packet-copy
  path when the target region is untouched) — output is byte-identical to the new file
  only if codecs/level/packet size/creation time match; the patch records the intended
  output row codec/file codec/level/packet size in the manifest and `bcsvPatch` uses
  them, so a patch from `bcsvCompare` reproduces the new file byte-for-byte when the
  creation time is also recorded (it is).
- Read-back verification of the output (row count + `contentFingerprint`) before rename.
- Exit codes: 0 applied/verified/identical; 1 refused (identity mismatch, missing hunk
  fingerprint, corrupt/truncated patch); 2 argument or I/O error.
- Never touches BASE when writing to `-o`; `--in-place` uses temp+rename except the
  metadata-only T1/T2 tiers (as `bcsvSed`, `--safe` not offered here; use `-o` + rename
  externally or `--verify` first).

---

## 6. `bcsvMerge`

### 6.1 Purpose

Three-way merge of rows, schema and metadata, with a git merge driver mode. Rows merge
as sequences with the same bounded-memory alignment as the diff; metadata merges
key-wise; columns merge by name (default) or index.

### 6.2 Synopsis

```text
bcsvMerge BASE OURS THEIRS -o OUT [--prefer fail|ours|theirs] [--by-name|--by-index]
                                               [--conflicts-out FILE] [--json] [--stats]
bcsvMerge --git %O %A %B %L %P                    # git merge driver
```

| Option | Req | Description |
|---|---|---|
| `-o FILE` | MG-1 | Output path; refused if it equals OURS unless `--in-place` |
| `-i, --in-place` | MG-2 | Write the result into OURS (temp+rename) |
| `--prefer fail\|ours\|theirs` | MG-3 | Conflict policy; default `fail` (report and exit 1) |
| `--by-name` | MG-4 | Match columns by name (default) |
| `--by-index` | MG-5 | Match columns by position (types must match) |
| `--conflicts-out FILE` | MG-6 | Write conflict details (CSV or JSON by extension) |
| `--json` | MG-7 | JSON summary on stdout: `{tool, schema, clean, rows, merges, metadata, conflicts}` |
| `--stats` | MG-8 | Phase counters |
| `--git` | MG-9 | Git driver mode (below) |

### 6.3 Merge rules

**Rows**

| Situation | Result |
|---|---|
| Only ours changed a range | ours |
| Only theirs changed a range | theirs |
| Both changed the same rows identically | result once |
| Both changed overlapping rows differently | conflict |
| Both inserted rows at the same base position | conflict unless identical |
| Adjacent non-overlapping hunks | both applied |
| No changes on either side | ours unchanged (no rewrite) |

**Metadata** (per section header/footer, key-wise):

| Situation | Result |
|---|---|
| Key unchanged on both | base value |
| Changed one side only | changed value |
| Changed both to the same value | that value |
| Changed both differently | conflict (or `--prefer`) |
| Removed one side, unchanged other | removed |
| Removed one side, changed other | conflict |
| Key moved header↔footer on one side | after removal as above; both-side moves to different sections → conflict |
| Reserved `bcsv.col.<i>.*` | reconciled after schema merge (attribute follows its column; two different attribute sets → conflict) |

**Schema**: a column added on one side is appended with its attributes; added differently
on both sides → conflict; removed on one side and modified on the other → conflict;
reordered on one side only → the order wins, attributes follow columns (`--by-name`
mapping); both reorder differently → conflict.

### 6.4 Git merge driver

```gitattributes
*.bcsv merge=bcsv
```

```bash
git config merge.bcsv.name   "BCSV row and metadata merge"
git config merge.bcsv.driver "bcsvMerge --git %O %A %B %L %P"
```

- `%O` base, `%A` ours (result written here), `%B` theirs, `%L` conflict marker size,
  `%P` path.
- Clean merge: write result into `%A`, exit 0.
- Conflict: `%A` keeps ours (binary rows cannot carry text conflict markers); a precise
  report (row ranges, keys) goes to stderr; exit 1. Git marks the file conflicted and
  keeps the conflict stages so `git checkout --ours/--theirs` or `bcsvMerge --prefer`
  resolves it.

### 6.5 Usage

```bash
bcsvMerge base.bcsv ours.bcsv theirs.bcsv -o merged.bcsv
bcsvMerge base.bcsv ours.bcsv theirs.bcsv -i --prefer theirs
bcsvMerge base.bcsv ours.bcsv theirs.bcsv --prefer fail --conflicts-out conflicts.json
git merge feature-branch        # via the configured driver

# normal git workflow under the hood: base = merge-base, ours = HEAD, theirs = branch
```

### 6.6 Exit codes and tests

- 0 clean, 1 conflicts remain, 2 argument/IO error.
- Properties: merge is symmetric in ours/theirs (output equal when both clean); merging
  a file with itself yields it unchanged (no rewrite); a merge in which theirs is already
  contained yields ours untouched; conflict reports cover every conflicting hunk/key.

---

## 7. `bcsvCatalog` (optional, after the five tools)

### 7.1 Purpose

Materialise metadata of a directory tree into one BCSV file so repeated corpus searches
are a single scan. The catalog is a normal BCSV file — query it with `bcsvGrep` row mode
or `pybcsv`.

### 7.2 Layout

| Column | Type | Meaning |
|---|---|---|
| `path` | STRING | File path (as given by the walk root, UTF-8) |
| `section` | STRING | `header`, `footer`, or `file` (file-level row) |
| `key` | STRING | Metadata key; empty for `file` rows |
| `type` | STRING | `null bool int64 uint64 double string json bytes`, or `file` |
| `value` | STRING | Text form (`bcsvHeader -m` formatting; bytes as `0x…`) |
| `num` | DOUBLE | Numeric value for numeric types, `NaN` otherwise |
| `rows` | UINT64 | File row count (0 when no footer) |
| `size` | UINT64 | File size in bytes |
| `mtime` | INT64 | Modification time, seconds since 1970 |

### 7.3 Usage

```bash
bcsvCatalog build -r recordings/ -o catalog.bcsv          # probe every file
bcsvCatalog update -r recordings/ -o catalog.bcsv         # incremental (size+mtime)
bcsvGrep --conditional 'X[0]["key"] == "operator" && X[0]["value"] == "me"' catalog.bcsv
bcsvGrep --conditional 'X[0]["type"] == "file" && X[0]["rows"] > 100000' catalog.bcsv
```

- `build`: new file; `update`: rewrites the catalog, re-probing only files whose size or
  mtime changed, adds new files, removes gone files.
- Exit codes 0/1/2 standard.

---

## 8. Notes on existing tools

| Tool | Change in 1.6.1 |
|---|---|
| `bcsvHeader` | `-m` may use the probe path (measure first); output unchanged; `-v` unchanged |
| `bcsvValidate` | unchanged; `--metadata` with `--compare` continues to report `metadata_differences` |
| `bcsvCompare` | default modes unchanged; `--diff` added (§4) |
| `bcsvConvert` | unchanged; remains the explicit way to change codecs with metadata edits |
| `bcsvSampler` | benefits from VM string functions and `--param` |
| `bcsvRepair` | unchanged; its footer recovery is the documented fallback after an interrupted T1 edit |
| `csv2bcsv`, `bcsv2csv` | unchanged |

---

## 9. Operating-system guide

### 9.1 Linux (primary development platform)

Install with `scripts/install.sh` (tools land in `$PREFIX/bin`, default `/usr/local/bin`)
or run from `build/ninja-release/bin`. Modern distro with bash/zsh.

```bash
# pipelines
bcsvGrep --meta --key operator --value me -l --null -r recordings/ \
  | xargs -0 bcsvSed --metadata triaged=1 --in-place

bcsvGrep --where-meta 'bcsv.provenance.converter=mcap2bcsv' \
         --conditional 'X[0]["status"] == "FAULT"' --jsonl -r recordings/ \
  | jq -r '.file' | sort -u

# timing with the GNU tool
/usr/bin/time -v bcsvGrep --meta --key operator -l -r recordings/

# git drivers
git config diff.bcsv.command "bcsvCompare --git"
git config merge.bcsv.driver "bcsvMerge --git %O %A %B %L %P"
```

Notes: `find -print0`/`xargs -0` and `bcsvGrep --null` compose directly; `bcsvGrep -r`
avoids `find | xargs` for the common case. `--jobs` uses hardware threads; on servers
pin with `taskset` if needed. `ctest` runs the new integration suites.

### 9.2 macOS

Install with Homebrew or build with CMake (Apple Clang 16+, Xcode 15.4+ tools). Same
POSIX pipelines as Linux; differences are in the surrounding BSD utilities:

```bash
# timing (GNU /usr/bin/time -v does not exist)
/usr/bin/time -l bcsvGrep --meta --key operator -l -r recordings/

# binary mode of stdio: identical to Linux; 'gtimeout' is brew coreutils if needed
bcsvGrep --meta --key operator -l -r recordings/ | xargs -0 echo
```

Notes: `xargs -0`, `find -print0`, `git`, `jq` (brew) work as on Linux; `/usr/bin/sed -i`
in scripts is BSD sed — use `bcsvSed --in-place` instead of translating. Architecture is
ARM64 (universal binaries not built in 1.6.1; CI builds `macos-latest` naturally).
Default shell is zsh; quote globs (`--key 'bcsv.col.*.unit'`) because zsh expands
unquoted globs.

### 9.3 Windows

Three shells matter; binary/text handling differs — this is the main portability risk.

**PowerShell (pwsh 7 recommended; 5.1 has caveats)**

```powershell
# text pipelines are safe
bcsvGrep --meta --key operator --value me -l -r recordings | ForEach-Object { bcsvSed --metadata triaged=1 --in-place $_ }

# JSONL into PowerShell objects (one object per line)
bcsvGrep --meta --key 'bcsv.col.*.unit' --jsonl -r . | ForEach-Object { $_ | ConvertFrom-Json } | Group-Object value

# metadata view
bcsvHeader -m data.bcsv | Select-String '^  operator'
```

- PowerShell 5.1 (Windows PowerShell) decodes native program stdout as **text**; binary
  data on stdout is corrupted. Therefore on Windows: never pipe BCSV bytes between
  tools; use `-o FILE` or `--jsonl`/`--format csv`. pwsh 7 keeps binary bytes when
  redirected.
- `-` (stdin) works in `cmd.exe` and Git Bash; in PowerShell 5.1 pipe-to-stdin text works
  for `--files-from -` (paths) but not for BCSV data.
- Set UTF-8 console: `chcp 65001` (or `[Console]::OutputEncoding = [Text.Encoding]::UTF8`).

**cmd.exe**

```bat
chcp 65001
bcsvGrep --meta --key operator --value me -l -r recordings > files.txt
for /f "usebackq tokens=*" %f in ("files.txt") do bcsvSed --metadata triaged=1 --in-place "%f"
```

**Git Bash (Git for Windows)** — the closest to the Linux recipes:

```bash
bcsvGrep --meta --key operator --value me -l --null -r recordings/ | xargs -0 bcsvSed --metadata triaged=1 --in-place
```

Windows specifics:

- `--in-place` renames over the target; if another process holds the file open,
  `MoveFileEx` fails and the tool reports the error leaving the input untouched (delete
  the handle and retry).
- Filesystem is case-insensitive: paths differing only in case are the same file;
  `FileList` de-duplicates by canonical path.
- Antivirus (Defender) adds latency to metadata scans; add the working tree to
  exclusions for throughput work, and expect lower absolute numbers than Linux.
- `git config` for the drivers uses the shell Git runs them in (sh):

```bash
git config diff.bcsv.command "\"C:/Program Files/bcsv/bin/bcsvCompare.exe\" --git"
git config merge.bcsv.driver "\"C:/Program Files/bcsv/bin/bcsvMerge.exe\" --git %O %A %B %L %P"
```

- Use forward slashes in git driver commands and quote paths containing spaces.
- `.exe` suffix: on PATH as `bcsvGrep.exe` / `bcsvGrep` (PATHEXT resolves it).

---

## 10. Documentation deliverables

| File | Update |
|---|---|
| `src/tools/CLI_TOOLS.md` | New sections: `bcsvGrep`, `bcsvSed`, `bcsvPatch`, `bcsvMerge`, `bcsvCatalog`; extend `bcsvCompare` with `--diff`; note probe path in `bcsvHeader` |
| `docs/API_OVERVIEW.md` | `probeMetadata()`, `rowFingerprint()`, diff/merge, patch API |
| `docs/BCVP_FORMAT.md` | New: full patch container specification (magic, fields, validation, determinism) |
| `README.md` | Tool table rows + git integration snippet; docs table links to this folder |
| `CHANGELOG.md` | Added/Changed entries under 1.6.1 |
| `ToDo.md` | Replace "bcsvSed (needs E7)" with the 1.6.1 scope; note E7/E2/E6 hooks |
| `docs/FORMAT.md` | Unchanged (BCVP is a separate container; link to its spec) |

Help texts: every tool's `--help` follows the option tables in this document; the
`Examples:` block in the footer uses the usage examples of §2–§7.

---

## 11. Requirements traceability summary

| Area | Requirement IDs | Verified by |
|---|---|---|
| grep metadata | GR-1..GR-11, GR-30, GR-31 | `tests/integration/test_bcsvgrep_meta.py`, perf gate |
| grep rows | GR-20..GR-28, GR-32..GR-34 | `test_bcsvgrep_rows.py`, parity tests, `--stats` gate test |
| sed metadata | SD-1..SD-13, tiers §3.6 | `test_bcsvsed.py`, crash-injection tests |
| sed rows | SD-20..SD-27 | `test_bcsvsed_rows.py`, `bcsvSampler` parity benchmark |
| compare diff | DF-1..DF-10, DF-20..DF-22 | `test_compare_diff.py`, diff perf gate |
| patch | PT-1..PT-8, §5.5 | `test_patch.py`, property tests, corrupted patch tests |
| merge | MG-1..MG-9, §6.3 rules | `test_merge.py`, truth-table, git driver test |
| catalog | CT-* | `test_catalog.py` |
| common | §1 conventions | shared harness tests, Windows/macOS CI smoke |
