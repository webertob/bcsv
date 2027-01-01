# BCSV 1.6.1 — CLI Tools Architecture

**Status:** draft — 2027-01-01
**Scope:** architecture, shared components, synergies, data flows, contracts.
Feature-level specification and usage live in
[BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md](BCSV_V1.6.1_CLI_TOOLS_REQUIREMENTS_AND_DOCUMENTATION.md);
the discussion summary is in [BCSV_V1.6.1_CLI_TOOLS.md](BCSV_V1.6.1_CLI_TOOLS.md).

---

## 1. Goals and quality attributes

| Attribute | Requirement | Mechanism |
|---|---|---|
| **Speed** | Metadata query over N files ≈ N × probe cost, not N × open cost; payload query ≈ decode-speed + metadata gate; diff of near-identical files ≈ copy speed | Probe API (§4.1), metadata gate (§5.2), packet-bytes fast path (§4.3), packet-parallel workers (§5.4) |
| **Low memory (streaming)** | Peak RSS independent of file size; O(packet + window) for diff/merge/patch | Fixed-window hash alignment (§4.6), streaming copy in patch apply (§4.7) |
| **Deduplication** | Every behaviour that ≥2 tools need lives in exactly one place | Layer split L0/L1/L2 (§2) + synergy matrix (§6) |
| **Unix composability** | Text on stdout, exit codes of the imitated tool, `--null`, `--files-from -`, `--jsonl` | L1 Output/FileList (§5.1, §5.5) |
| **Safety** | No damaged output, no partial write without a documented recovery route | Write tiers (§4.5), `writeViaTemp`, read-back verification |
| **Determinism** | Same inputs → identical bytes and identical ordering | Sorted traversal, `creation_time = 0` in patches, stable JSON |
| **Portability** | Linux, Windows, macOS; no POSIX-only APIs in L0/L1 | §8, existing `std::filesystem` + `#ifdef _WIN32` conventions |
| **Maintainability** | Each tool file 150–300 lines; no new mega-file (LEAN_CHECKLIST) | Tools are orchestration only |

Non-goals (1.6.1): wire-format changes, JSON parsing in C++, regex engine for rows,
column pruning, per-packet statistics, in-place row rewrites.

---

## 2. Layer map

```mermaid
flowchart TB
  subgraph L2["L2 · tools — src/tools/*.cpp (new + extended)"]
    G[bcsvGrep]
    S[bcsvSed]
    C[bcsvCompare --diff]
    P[bcsvPatch]
    M[bcsvMerge]
    K[bcsvCatalog optional]
  end
  subgraph L1["L1 · CLI kit — src/tools/bcsv_cli/*.h (header-only)"]
    FL[file_list.h]
    MF[meta_filter.h]
    SC[row_scanner.h]
    OUT[output.h]
    RK[row_sink.h]
  end
  subgraph L0["L0 · library — include/bcsv/*.h/.hpp (public API)"]
    PR[probe.h/.hpp]
    FP[fingerprint.h/.hpp]
    VM[sampler/*: string fns, params, assign]
    PT[patch.h/.hpp: BCVP container, apply]
    DF[diff.h/.hpp: alignment, hunks, 3-way]
    E7[stream_io.h/.hpp: StreamReader/StreamWriter — WP8]
  end
  subgraph EX["existing, reused unchanged or extended"]
    CC[cli_common.h: printMetadata, metadataJson, metadataDifferences, addMetadata, copyMetadata, writeViaTemp]
    CA[cli_app.h: setupVersionFlag, parseHandled, addCodecOptions]
    SM[sampler parser/compiler/VM]
    FC[file_convert: convertFile/ConvertOptions]
    MD[metadata.h: Metadata, encode/decode, selectColumns]
    RD[ReaderDirectAccess]
  end
  L2 --> L1
  L1 --> L0
  L2 --> EX
  L1 --> EX
  L0 --> EX
```

**Placement rule.** Put code in **L0** when a non-CLI consumer benefits (Python, C#,
Unity, C API) or when it is format logic (patch container, fingerprint, probe). Put code
in **L1** when it is CLI policy (option semantics, output formats, traversal). Put code
in a **tool** only when it is argument parsing and a pipeline of L1 calls.

**Duplication guard.** Add something to L1 only when it has ≥2 current consumers; the
synergy matrix (§6) is the evidence. L0 follows the same rule with its consumers listed
there.

---

## 3. Existing building blocks and how the new tools use them

| Existing piece | Location | Used by | How |
|---|---|---|---|
| `bcsv::Metadata` (+ `encode`, `decode`, `selectColumns`, `merge`, `userPairs`) | `include/bcsv/metadata.h/.hpp` | all | Editing, filtering, patch manifest, catalog, merge |
| `convertFile()` + `ConvertOptions` | `include/bcsv/file_convert.h/.hpp` | `bcsvSed`, `bcsvPatch` | Tier-3 metadata edits and non-row-aligned rewrites; packet copy at 1.3 GB/s |
| `Metadata::userPairs` / `metadataDifferences` / `metadataJson` | `metadata.h`, `src/tools/cli_common.h` | `bcsvCompare --diff`, `bcsvGrep --meta`, `bcsvSed` | Compare, diff, emit |
| `addMetadata()` / `copyMetadata()` | `src/tools/cli_common.h` | `bcsvSed`, `bcsvPatch`, `bcsvMerge` | KEY=VALUE parsing, column-attribute remapping |
| `writeViaTemp()` | `src/tools/cli_common.h` | `bcsvSed`, `bcsvPatch`, `bcsvMerge` | Atomic output |
| `setupVersionFlag`, `parseHandled`, `addCodecOptions` | `src/tools/cli_app.h` | all | Uniform CLI |
| Sampler parser/compiler/VM | `include/bcsv/sampler/` | `bcsvGrep`, `bcsvSed` | Predicate + assignment; compile-time `min_offset`/`max_offset` also decides packet parallelism |
| `ReaderDirectAccess` | `include/bcsv/reader.h` | `bcsvGrep`, `bcsvCompare`, `bcsvPatch` | `--rows` probes; packet contents for diff |
| `bcsv_compare` cell comparators | `src/shared/comparison.h` | `bcsvCompare --diff` | Reuse cell equality semantics (tolerance, coercion) |
| `json_escape.h` | `src/shared/json_escape.h` | all JSON-ish output | JSON string escaping |
| `bcsv::FileFooter` / `FileHeader` / section codec | `file_footer.h`, `file_header.h`, `section.h` | probe, patch tier, patch container | Sections and checksums |

---

## 4. L0 — library additions

### 4.1 `probeMetadata()` — the probe path

New header `include/bcsv/probe.h` (+ `.hpp`).

```cpp
namespace bcsv {

struct ProbeOptions {
    bool verify_checksums = true;   ///< metadata section xxh64 + header xxh32; false = parse only
    bool read_footer_index = false; ///< default false: skip the packet index entirely
};

struct MetadataProbe {
    bool                ok = false;
    std::string         error;              ///< library text when !ok (or empty file not probed)
    std::string         warning;            ///< e.g. "footer metadata damaged: ignored"
    uint16_t            version_major = 0, version_minor = 0, version_patch = 0;
    uint16_t            flags = 0;          ///< FileFlags
    uint64_t            creation_time = 0;
    uint64_t            row_count = 0;      ///< from footer when present; 0 when no footer
    bool                has_footer = false; ///< valid footer present
    uint32_t            column_count = 0;
    bool                header_metadata_damaged = false;
    bool                footer_metadata_damaged = false;
    Metadata            header_metadata;    ///< empty if none
    Metadata            footer_metadata;    ///< empty if none
};

/// Reads the header (and footer metadata when present) minimally:
/// one open, sequential reads of fixed header, schema and METADATA sections,
/// one seek to EOF-24 and one backward read of the footer metadata section.
/// No std::filesystem status calls, no codec setup, no packet index read.
/// Returns ok=false with error for missing/unreadable files and non-BCSV data;
/// damaged optional parts (footer metadata) are reported in `warning`.
MetadataProbe probeMetadata(const std::filesystem::path& file, const ProbeOptions& = {});
}
```

Implementation notes:

- Follows `FileHeader::readHeader()` rules (magic/version gate, section size limits
  from `FORMAT.md` §4, `MAX_METADATA_BYTES`) but stops after the metadata section —
  it never builds the `Layout` object unless needed for `column_count` checks.
- Footer: reads `ConstSection` at EOF-24, validates `EIDX` magic and size bounds, reads
  only `"BID2"` magic + METADATA section + its `xxh64`; skips index bytes.
- Stream-mode files (`STREAM_MODE`): no footer by format; header metadata only.
- Interrupted files: no valid footer → `has_footer=false`, header metadata returned.
- One `std::ifstream` per file; no stat calls (the open itself reports missing files).
- `bcsv_probe_file()` C API wrapper (out: optional struct, same semantics) — plan in
  WP0.5, after the C++ API stabilises.

Performance gate: ≥1 000 files/s/core at 100 columns, warm cache, on the Linux test
corpus; RSS < 20 MiB for the `bcsvGrep --meta` process.

### 4.2 Sampler VM extensions

Additions in `include/bcsv/sampler/` (tokenizer, parser, compiler, VM):

| Feature | Form | Notes |
|---|---|---|
| String functions | `contains(X[0]["msg"], "FAULT")`, `starts_with(...)`, `ends_with(...)`, `glob(X[0]["file"], "run-*")` | BMH for literal substring; `glob` = `*`/`?` matcher, no character classes |
| Parameters | CLI `--param NAME=VALUE`; expression references `$name` or `X["@name"]` | Compiled as constants; type inferred from literal syntax; documented in `bcsvSampler` too |
| Assignment (row edits) | `X[0]["col"] = EXPR`, multiple targets comma-separated; new `Sampler::applyEdits()` | Extends `bcsvSampler`'s selection machinery: output layout is the identity selection; every row is re-encoded through the same writer (there is no in-place cell write) |
| Delete rows | `--delete X[0]["quality"] < 0.1` | Equivalent to sampler's negative condition; thin build on the same VM |
| Metadata accessors | not in the VM | Metadata stays a first-class CLI/section concern (`--meta`), not a row expression |

Compile-time outputs reuse `TypeResolveResult::min_offset`/`max_offset`: both zero →
the predicate is window-free → safe for packet-parallel evaluation.

Constraints: no regex engine; string pool/dedup stays as implemented; VM additions must
not slow the existing scalar path (gate: `bcsvSampler` benchmark within noise).

### 4.3 Row fingerprint and packet identity

New header `include/bcsv/fingerprint.h` (+ `.hpp`):

```cpp
namespace bcsv {
/// Stable content hash of one row: xxh64 over a canonical byte encoding of each cell
/// (type tag + value bytes; strings length-prefixed; NaN canonicalised).
/// Independent of row codec, compression and encoder version.
uint64_t rowFingerprint(const Row& row, const Layout& layout);

/// Streaming variant over many rows in order (chain: h = xxh64_update(h, fp_i)).
struct RowFingerprinter { uint64_t update(...); uint64_t finalize() const; };

/// Fingerprint of the whole content stream (row count + all row fingerprints).
uint64_t contentFingerprint(Reader<Layout>& reader);
}
```

Rules:

- **Canonical encoding** means two files with identical logical values give identical
  fingerprints regardless of `delta`/`zoh`/`flat`/`delta_sparse`, compression level,
  packet size or library version. Floats: `-0.0` normalised to `+0.0`; NaN bits
  normalised (payload differences are not a value difference).
- **Packet bytes** are used only as a *fast path*: `ReaderDirectAccess` stores the raw
  compressed packet in its cache; if two files have the same schema, codec flags,
  level and packet size, equal bytes ⇒ equal rows. Any mismatch falls back to row
  fingerprints. Packet identity is an optimisation, not a contract.
- Row-level fingerprints align with hunks: a hunk stores fingerprints of its base rows
  so `bcsvPatch` can refuse a mismatching base.

### 4.4 E7 stream I/O (optional WP8)

New `include/bcsv/stream_io.h` (+ `.hpp`), optionally in 1.6.1:

- `StreamReader` over `std::istream` (stdin): forward-only. Header metadata available
  immediately (it precedes the rows in the file). Footer (row count, footer metadata)
  only at EOF. No `ReaderDirectAccess`, no `--rows`, no `--in-place`.
- `StreamWriter` over `std::ostream` (stdout): writes header (including metadata) at
  open, footer at close. Packet index accumulates in memory (~16 B/packet).
- Codecs: all row codecs; file codecs packet/stream; batch LZ4/zstd when a block
  buffering layer is acceptable (they already buffer whole packets).
- This is the only way to get **BCSV→BCSV pipes**; without it pipes carry text formats.

### 4.5 Metadata edit tiers (in-place strategy)

Used by `bcsvSed` and by metadata-only `bcsvPatch` paths. Implemented as one L0 helper
`editMetadataInFile(path, plan)` in `metadata_edit.h`:

| Tier | When | Operation | Cost | Crash exposure |
|---|---|---|---|---|
| **T1 footer rewrite** | target key(s) only in footer, or stream-mode is not involved | Seek to footer start, write new footer (metadata changed, same index), truncate | O(footer) + 1 write | File momentarily has no valid footer → looks interrupted; `bcsvRepair` rebuilds footer; rows intact |
| **T2 header same-size patch** | target keys in header, the **stored** METADATA section keeps its size (`encode()` → same bytes length; with LZ4 the compressed size also identical), creation time untouched | Overwrite the METADATA section bytes in place, recompute the header `xxh32` over fixed + schema + metadata, write | O(header) | Single sector write; partial write detected by the header checksum → `bcsvRepair --ignore-header-checksum` recovers rows |
| **T3 convertFile** | any size change in header metadata, schema edits, or user forces `--safe` | `convertFile()` copies packets (1.3 GB/s), rewrites header+footer, read-back verify, temp+rename | O(file) ~copy speed | Atomic rename; input untouched on failure |
| **T4 column remap** | `--remove-meta` of a column attribute where count changes attribute set only | T1/T2/T3 as applicable; `Metadata::selectColumns` not needed (same columns) | as above | as above |

Rules:

- **T2 is a bcsv-internal rewrite, not a byte patch.** `docs/MIGRATION_1.6.md` states that
  the header of a 1.6 file "can no longer be patched or masked" by external programs
  because the trailing checksum covers everything before it, the creation time included.
  T2 rewrites the complete METADATA section and then recomputes the header `xxh32` in
  the same operation, keeping the creation time and the schema bytes unchanged, so the
  resulting file is a fully valid 1.6 file; the rule for third-party byte patchers stays
  intact.
- Automatic tier selection; `--stats` and the normal report say which tier ran
  ("footer metadata edited in place (2 keys), 0 rows read").
- A key present in header that is being moved to footer is T1 (remove header entry
  needs header shrink/grow → T3 unless same encoded size) — documented.
- `--safe` always forces T3.
- Never write a key into both sections: check before writing, error with the library's
  message.

### 4.6 Diff / merge engine

New `include/bcsv/diff.h` (+ `.hpp`). **No file-format involvement** — pure algorithm
over readers:

```cpp
namespace bcsv {

struct Hunk {
    uint64_t base_start;       // first base row index
    uint64_t base_count;       // rows replaced (0 = pure insert)
    uint64_t new_start;        // first row index of the replacement in the newer file
    uint64_t new_count;        // replacement rows (0 = pure delete)
    std::vector<uint64_t> base_fingerprints; // optional: per replaced base row
};

struct RowDiff {
    uint64_t rows_base = 0, rows_new = 0;
    bool     equal = false;
    std::vector<Hunk> hunks;   // sorted, non-overlapping, gap >= merge window when possible
    uint64_t base_content_hash = 0, new_content_hash = 0;
};

/// Bounded-memory row alignment between two readers with compatible layouts.
RowDiff diffRows(Reader<Layout>& base, Reader<Layout>& newer, const DiffOptions& = {});

/// Three-way combine of two diffs against a common base.
struct MergeResult { bool clean; std::vector<Hunk> hunks; std::vector<Conflict> conflicts; };
MergeResult mergeRows(const RowDiff& ours, const RowDiff& theirs, const MergeOptions& = {});
}
```

Phases (cheapest first; each phase reports work done for `--stats`):

1. **Metadata/schema compare** — flags, layout, header/footer metadata (probe-level,
   no rows). Differences go into the metadata diff, not into hunks.
2. **Row count + prefix/suffix trim on fingerprints** — hash rows from both ends until
   they differ. The dominant "appended/extended recording" case costs O(differing rows).
3. **Packet identity skip** — when codecs/level/packet size/schema match, read raw packet
   bytes from both files at the same packet boundaries; equal bytes ⇒ skip the packet
   without decompression. Metadata-only edits and copy-equivalent files are found here
   (≈ copy speed, 29 MiB peak).
4. **Bounded-window alignment on fingerprints** — for the differing middle: stream
   fingerprints of base and new, keep a fixed-size ring of the last W = 1 024 rows from
   each side, build a hash map (fingerprint → positions), find the longest match,
   emit a hunk and resync. Constant memory O(W); linear streaming time. Reordering
   within the window is detected as delete+insert; beyond the window it degrades to a
   larger replace hunk, which is correct, just coarser.
5. **Hunk records** — carry base fingerprints for the replaced range (bounded by
   `--fingerprint-limit`, default all; can be disabled for small patches on huge ranges
   with a full-content hash as fallback).

`mergeRows` combines two `RowDiff`s: walk hunks in base order; non-overlapping →
apply; identical ranges with identical replacement (by fingerprint stream equality) →
apply once; overlapping with different replacements → `Conflict{base_start, base_len,
ours_hunk, theirs_hunk}`. `--prefer ours|theirs` resolves conflicts by taking that side.

**Metadata merge** (used by `bcsvMerge` and consistent with `convertFile` merge rules):

- Union of keys across `base`, `ours`, `theirs` per section (header/footer). Key removed
  on one side and unchanged on the other → removed. Removed on one side and modified on
  the other → conflict. Changed identically on both → take once. Changed differently →
  conflict (or `--prefer`). A key present in header on one side and footer on the other →
  conflict.
- Reserved `bcsv.col.<i>.*` attributes are reconciled after the schema merge: column
  added on one side → its attributes carried; added on both differently → conflict;
  removed vs. modified → conflict; reordered on one side only → attributes follow the
  column (`selectColumns` with the identity on the other side).

**Schema merge**: columns matched by name (`--by-name`, default) or by position
(`--by-index`). Added column → appended (types must match if both add it). Type changed
on both sides differently → conflict. Column removed vs. row data that references it:
the reader on the modified side already failed; report missing column.

### 4.7 Patch container (`BCVP`) and apply

New `include/bcsv/patch.h` (+ `.hpp`). **Separate file format**, not a BCSV section.

```
patch := "BCVP" u16 version(=1) u16 flags
       | u64 base_row_count | u64 base_content_hash | u64 new_content_hash
       | u32 layout_len | layout_block                     (schema block, FORMAT.md §3)
       | u32 metadata_len | metadata_payload               (Metadata::encode: header metadata of the patch:
                                                            base/new metadata hashes + new metadata pairs)
       | u32 hunk_count | hunk_record[hunk_count]          (fixed 40 B each:
                                                            base_start, base_len, blob_first_row, row_count, base_fp_seed)
       | u32 blob_len | blob_bytes                         (a plain BCSV file holding the replacement rows)
       | u64 xxh64(all bytes before)
```

- The manifest scalars live in `Metadata` (STRING hashes, UINT64 row counts) so no JSON
  parser and no new encoding is needed (ADR-0015). `bcsvPatch --describe` renders them
  as text/JSON for humans and agents.
- The blob is written with the **normal `Writer`**, `creation_time = 0`, codecs inherited
  from the patch creator's choice (`--blob-codec`), deterministic: same inputs → same
  bytes. Its layout equals the target layout, so `bcsvPatch` decodes replacement rows
  with the ordinary reader and writes them with the ordinary writer.
- Apply algorithm (streaming): open base with `ReaderDirectAccess` (or sequential when
  hunks are sorted and non-decreasing and memory is tight); iterate base rows; when a
  hunk starts, copy base rows before it (packet copy where aligned), decode the hunk's
  rows from the blob and write them, skip `base_len` base rows; verify each skipped base
  row's fingerprint against the patch (when present). Write through `RowSink`
  (temp+rename, read-back compare of row count + content hash).
- **Metadata-only patches**: blob empty, hunks empty, patch carries the new metadata;
  applied through §4.5 tiers (no rows touched).
- Corruption/truncation: any length mismatch, checksum failure or base fingerprint
  mismatch → refuse (exit 1) with the input untouched.

---

## 5. L1 — shared CLI kit (`src/tools/bcsv_cli/`)

Header-only, included by tools exactly like `cli_common.h` today.

### 5.1 `file_list.h` — file discovery

| Responsibility | Contract |
|---|---|
| Inputs | positional paths (files or directories; `-` = stdin list when allowed), `--files-from FILE\|-`, `--recursive`/`-r`, `--glob PATTERN` (fnmatch-style, applied to basename/path), `--null` (NUL-delimited lists and output) |
| Ordering | **sorted** (byte order of the full path) for determinism; `--no-sort` skips |
| Symlinks | followed for files; **not** followed for directories unless `--follow-links` (avoids cycles) |
| Hidden files | included when the directory is named explicitly; skipped in recursion unless `--hidden` |
| Errors | non-existent explicit path → error exit 2; unreadable file during scan → recorded, `--stats` counts, tool continues (grep-like) |
| Output | `std::vector<std::filesystem::path>` (bounded by file count) or streaming callback for very large lists |

Shared by `bcsvGrep`, `bcsvSed`, `bcsvMerge --scan` (no), `bcsvCatalog`, and diff driver.

### 5.2 `meta_filter.h` — metadata gate / match

```cpp
struct MetaPredicate {          // parsed from --where-meta KEY=VALUE / --key / --value
    std::optional<Glob> key;    // "*" globs allowed; "bcsv." prefix allowed for reading
    std::optional<Glob> value;  // text form of the value (string form for numbers/bools)
    std::optional<MetaType> type;
    MetaSection section = MetaSection::Both;  // header | footer | both
    bool user_only = false;     // --user: hide reserved bcsv.* keys
};
bool matches(const MetadataProbe& probe, const MetaPredicate&);  // evaluates on probe only
```

- Value comparison: strings glob/substring; numbers/floats parsed from `VALUE` when the
  metadata type is numeric; bool `true`/`false`; JSON compared as text (not parsed);
  BYTES as hex with `0x` prefix.
- `--where-meta KEY=VALUE` on a **row tool** runs `matches(probe)` first: false ⇒ file
  never opened for rows (the decode counter in tests proves it).
- Used by `bcsvGrep --meta`, `bcsvSed` (target selection `--where-meta`), `bcsvCatalog`
  filtering, `bcsvMerge` (metadata unit).

### 5.3 `row_scanner.h` — traversal

```cpp
struct ScanOptions {
    std::optional<bcsv_cli::IndexRangeSet> rows;   // --rows (uses ReaderDirectAccess + rebuild if needed)
    size_t jobs = 1;                                // --jobs (files and/or packets)
    bool parallel_packets = false;                  // enabled when predicate is window-free
    bool count_columns = ...;                       // etc.
};
```

- Sequential path: `Reader` + codec dispatch, exactly like `bcsvSampler` today.
- Range path: `ReaderDirectAccess`, open with `rebuild_footer=false`; refuses
  stream-mode/interrupted files with a clear message (library text + tool hint).
- Parallel over files: work queue sorted by input order; results emitted in input order
  (deterministic) unless `--unordered`.
- Parallel over packets: `ReaderDirectAccess` or raw packet reads dispatched to worker
  threads; each worker decodes its packet with its own codec state (window-free
  predicate only; the compiled expression's `min_offset == max_offset == 0` guarantees
  it). Output is assembled in packet order.
- **Decode counter**: a `ScanStats` field `rows_decoded`, `packets_decoded`,
  `files_probed`, `files_skipped_by_gate` — the contract used by tests and `--stats`.

### 5.4 `output.h` — output formats

| Format | Used by | Contract |
|---|---|---|
| `text` | grep/sed/patch/merge defaults | grep-like `file:row:text`, `key (type) = value` line from `printMetadata`; colour only on tty |
| `jsonl` | grep/sed/patch/catalog | One JSON object per event, keys sorted, compact; `{"tool":"bcsvGrep","schema":1,...}` |
| `csv` | grep (key rows), catalog | RFC 4180 with header row on first write, `\n` endings |
| `unified` | `bcsvCompare --diff`, merge conflict report | Line-oriented textual hunks (see requirements doc) |
| `patch` | `bcsvCompare --diff` | Binary `.bcsvpatch` written to `-o`, nothing on stdout except summary |
| `quiet`/`list`/`count` | grep `-q`, `-l`, `-c` | The Unix conventions; `-l` lines are paths (NUL-terminated with `--null`) |

All output goes through `Output` so diagnostics never mix: **stdout = data, stderr =
errors + `--stats` + progress (progress only on tty)**.

### 5.5 `row_sink.h` — writing a new BCSV

Wraps the existing `addCodecOptions` + `copyMetadata` + `writeViaTemp`:

- Options: codecs/level/block size (same option names as `bcsvSampler`), `--overwrite`.
- Applies `copyMetadata`-style remap when columns changed (sed delete/reorder, merge
  schema append).
- **No-rewrite-if-equal**: when the tool computed no change (grep-like equality hash,
  empty hunk set, no metadata delta), the sink reports "(no changes)" and writes
  nothing — keeps inotify/build tools and mtimes quiet.
- Read-back verification for patch apply and convert-tier operations (the tool opens the
  output and compares row count + content fingerprint).

---

## 6. Synergy matrix

Every component and its consumers — the evidence required by the LEAN checklist
("2 current call sites") and the map to spot duplication before it starts.

| Component | Layer | `bcsvGrep` | `bcsvSed` | `bcsvCompare --diff` | `bcsvPatch` | `bcsvMerge` | `bcsvCatalog` | Existing tools |
|---|---|---|---|---|---|---|---|---|
| `probeMetadata()` | L0 | gate + `--meta` | gate | phase 1 | apply check, `--describe` | phase 0 | build/update | `bcsvHeader` (new fast path), `bcsvValidate` |
| `Metadata` encode/decode | existing | value render | edit | metadata diff | manifest | metadata merge | rows | everywhere |
| `MetaFilter` | L1 | `--key --value --meta` | `--where-meta` | `--where-meta` | — | — | filter | — |
| `FileList` | L1 | `-r --files-from --null` | `-r --in-place` | — | — | — | `-r` | could replace ad-hoc loops in scripts |
| sampler VM + string fns + params | existing+L0 | `--conditional -e --param` | `-c -e -d --param` | — | — | — | — | `bcsvSampler` (string fns/params benefit it too) |
| `RowScanner` | L1 | payload scan | payload edit | step 2–4 hashing | apply iteration | merge write pass | probe walk | `bcsvSampler` (candidate to migrate later) |
| `rowFingerprint()` | L0 | — | — | alignment, equality | base verify | identical-change detection | schema hash | tests (golden stability) |
| delta/hunk engine | L0 | — | — | output | apply hunks | 3-way combine | — | — |
| `BCVP` container | L0 | — | — | emit (`--format patch`) | read/apply | — | — | — |
| `editMetadataInFile` tiers | L0 | — | `--in-place` | — | metadata-only patch | metadata fast path | — | `bcsvConvert` (could adopt tiers later) |
| `RowSink` | L1 | — | row edits | — | apply output | merged output | — | `bcsvSampler`, `bcsvCast` (candidates) |
| `Output` formats | L1 | all | report | diff formats | describe/report | conflict report | export | — |
| `json_escape.h` | existing | JSONL | JSONL | JSON | JSON | JSON | JSON | `bcsvValidate --json` |
| E7 stream I/O (WP8) | L0 | stdin/stdout | stdin/stdout | — | — | — | — | future `bcsvCat/More` |

**Duplication avoided so far** (what NOT to build):

- No second expression parser or regex engine; `-e` lowers to VM `contains()`.
- No per-tool metadata parsing/printing: reuse `printMetadata`, `metadataJson`,
  `addMetadata`, `copyMetadata`, `metadataDifferences`.
- No per-tool diff format: one `Hunk` model serves text, JSON, patch and merge conflict
  output.
- No per-tool writer: one `RowSink`.
- No per-tool atomic write: `writeViaTemp` / `convertFile` only.
- No per-tool JSON writer: `json_escape.h` + `Output`.

**Estimated code size** (to validate the "thin tool" claim in WP7):

| Piece | Lines (est.) |
|---|---|
| L0: probe, fingerprint, VM additions, diff/merge, patch, metadata edit tiers | 1 800–2 300 |
| L1: file_list, meta_filter, row_scanner, output, row_sink | 900–1 300 |
| L2: `bcsvGrep`, `bcsvSed`, `bcsvPatch`, `bcsvMerge` (~200–300 each) | 900–1 200 |
| `bcsvCompare --diff` additions | 250–400 |
| E7 (WP8, optional) | 350–500 |
| Tests (unit + corpus + perf gates) | ~as much as code |

---

## 7. Data flows

### 7.1 `bcsvGrep` with metadata gate

```mermaid
sequenceDiagram
  participant U as user/agent
  participant FL as FileList
  participant PR as probeMetadata
  participant MF as MetaFilter
  participant SC as RowScanner
  participant VM as sampler VM
  U->>FL: -r recordings/ --where-meta converter=mcap2bcsv
  loop each file (sorted, --jobs workers)
    FL->>PR: probe(path)
    PR-->>MF: MetadataProbe
    MF->>MF: gate: key/value match?
    alt gate false
      MF-->>SC: skip (files_skipped_by_gate++)
    else gate true
      MF->>SC: open for rows
      SC->>VM: compiled conditional
      SC-->>U: hits (text/jsonl), or -l / -c / -q
    end
  end
```

### 7.2 `bcsvSed` decision

```mermaid
flowchart TB
  A[bcsvSed args] --> B{row edits? -c/-e/-d}
  B -- yes --> R[RowScanner + vm assignment -> RowSink temp+rename]
  B -- no --> C{metadata edits?}
  C -- yes --> D{tier by target section + size}
  D -- footer only --> T1[T1 footer rewrite in place]
  D -- header same size --> T2[header same-size patch, new xxh32]
  D -- else / --safe --> T3[convertFile packet copy, read-back, atomic rename]
  C -- no --> E[error: nothing to do, exit 2]
```

### 7.3 diff → patch → merge pipeline

```mermaid
flowchart LR
  A[bcsvCompare --diff --format patch base.bcsv new.bcsv -o c.bcsvpatch] --> P[(BCVP)]
  P --> B[bcsvPatch base.bcsv c.bcsvpatch -o patched.bcsv]
  P --> C[bcsvPatch --describe c.bcsvpatch]
  D[bcsvMerge --git %O %A %B] --> M[bcsvMerge: diff base->A, base->B, combine]
  M --> E[merged rows + metadata -> %A, exit 0]
  M --> F[conflicts -> conflict report, exit 1]
```

### 7.4 git driver flow

```
git diff / log -p ──► bcsvCompare --git <old> <new> <label> <path>
git merge/rebase   ──► bcsvMerge --git %O %A %B %L %P
```

Both are thin entry points reusing the same L0/L1; `--git` just fixes the output format
(expected by git) and the argument order.

---

## 8. Platform architecture

| Concern | Linux | Windows | macOS |
|---|---|---|---|
| Paths | UTF-8 bytes; `std::filesystem::path` | UTF-16 `path`; CLI outputs UTF-8 (existing `ensure_utf8(argv)` in tools); filenames with non-ASCII printed best-effort | UTF-8 (normalised); fine |
| Binary stdin/stdout | POSIX `read`/`write` | must call `_setmode(_fileno(stdin/stdout), _O_BINARY)` whenever `-` is used | same as Linux |
| Newlines | LF | output text LF explicitly (already the case in tools); CSV writer must not emit CRLF unless asked | LF |
| Shells | sh/bash/zsh, GNU tools | `cmd` (binary) and PowerShell 5.1 (text-decoding pipes — document `--format jsonl`, `-o`, or Git Bash); PWsh 7 `$PSNativeCommandArgumentPassing` | zsh; BSD tools (`xargs -0`, `find -print0` exist) |
| `--in-place` rename | rename over open file OK | rename over a file held open by another process fails: report the error, delete the temp file, leave the input untouched (existing `TemporaryFile` semantics) | OK |
| Case sensitivity | sensitive | insensitive — duplicate paths differing only in case collapse; `FileList` dedups by canonical path | usually insensitive |
| Symlinks | followed for files, not dirs | junctions/symlinks require privileges; same policy, errors reported | same as Linux |
| Performance noise | page cache; measured baseline | Defender + NTFS latency dominate metadata scans; document `--jobs` and exclusions; do not gate absolute numbers on Windows | close to Linux; CI numbers differ by hardware |
| Toolchain floor | GCC 13+, Clang 16+ | MSVC 2022 17.4+ | Xcode 15.4+ (Apple Clang 16) |
| Build/install of tools | `cmake --preset ninja-release`; `scripts/install.sh` installs all tools to `$PREFIX/bin` | existing CMake presets; `.exe` suffix must be included in docs and git config commands | CMake/Make; no `ldconfig`; docs avoid Linux-only flags |

---

## 9. Extension points (after 1.6.1)

- **E2 per-packet min/max statistics** — diff/grep can skip packets whose statistics
  cannot match; hooks at `RowScanner` (a packet filter callback).
- **E6 sparse-column read** — `RowScanner` projects only referenced columns once the
  reader supports it; no tool-side change.
- **Packet002** — only a new file codec behind unchanged APIs; `RowScanner` and the
  packet-identity fast path work as-is (identity check hashes the stored packet bytes).
- **`bcsvCatalog`** — uses `FileList` + `probeMetadata`; no new L0 code.
- **C API / Python / C# bindings** — probe, fingerprint, patch apply and diff are plain
  functions in `include/bcsv/`, so bindings are additive after stabilisation.

---

## 10. Testing architecture

| Test class | What it proves | Where |
|---|---|---|
| Unit (GTest) | probe on every layout variant (header-only, footer-only, both, none, stream, interrupted, damaged footer, 1.5 file); fingerprint stability across codecs; `Metadata::encode` round-trip for patch manifest; hunk alignment on synthetic sequences; 3-way merge truth table | `tests/` (GTest) |
| Corpus tests | generated profiles + metadata matrix (`bcsvGenerator` extended with `--metadata` and a `--metadata-matrix` mode); grep/sed/diff/patch/merge over the corpus, comparison with expected outputs | `tests/integration/` (Python) |
| Properties | `apply(base, diff(base, a))` equals `a` (rows + metadata) for every profile/pair; merge symmetric in ours/theirs; merge no-op leaves `ours` byte-identical; determinism (same inputs → same bytes) | Python property tests |
| Parallel parity | `--jobs 1` vs `--jobs N` produce identical output and ordering; window predicates force sequential | corpus tests |
| Gate test | `--where-meta` skips files: decode counter (`--stats`) proves 0 packets decoded for non-matching files | unit + integration |
| Crash tests | kill between footer truncate and append, inject short write in header patch → `bcsvRepair` recovers; `--safe` leaves input untouched | integration |
| Performance gates | metadata probe ≥1 000 files/s/core (Linux, warm); grep metadata-only RSS <20 MiB; packet-identity diff ≥0.8 GB/s; grep/sed decode path within 5% of `bcsvSampler` on the same file; peak RSS independent of file size (e.g. 1 GB file <64 MiB, except `ReaderDirectAccess` DA known packet caveat) | `benchmark/` gate script |
| Platform CI | Ubuntu, Windows, macOS build + gtest + tool smoke tests; Linux perf gates; Windows smoke tests exercise `-` and jsonl | `.github/workflows/ci.yml` (on-demand) |

---

## 11. Changelog / documentation touchpoints

- `src/tools/CLI_TOOLS.md`: add `bcsvGrep`, `bcsvSed`, `bcsvPatch`, `bcsvMerge`,
  `bcsvCatalog` sections; extend `bcsvCompare` with `--diff`; extend `bcsvHeader` note
  on the probe path.
- `docs/API_OVERVIEW.md`: metadata probe, fingerprint, diff/merge, patch APIs.
- `docs/FORMAT.md`: **unchanged** (BCVP is a separate container; a short section or
  `docs/BCVP_FORMAT.md` if patches are specified in detail).
- `README.md`: tool table + `git` integration snippet.
- `CHANGELOG.md` (1.6.1): Added/Changed entries.
- `ToDo.md`: remove "bcsvSed (needs E7)" note or narrow it to binary-pipe form.
