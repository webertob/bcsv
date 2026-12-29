# BCSV 1.6.0 — Development Task Report

**Status:** planning / implementation brief for a dedicated session  
**Target release:** `bcsv` 1.6.0 (library, file format and all bindings in lockstep)  
**Current baseline:** 1.5.26 (`VERSION.txt`), wire format 1.5.x  
**Primary goal:** make 1.6.0 the **single coordinated breaking wire-format and API release** for the features below, while keeping 1.6 readers fully able to read 1.5.x files and providing efficient, verified 1.5 → 1.6 conversion for files and programs.

This document defines *what* the dedicated session must plan, implement, test and document. It does not prescribe every code detail; where a decision is required, the decision must be recorded as an ADR before implementation.

---

## 1. Executive summary

BCSV's versioning policy treats a **MINOR** release as a wire-format change: 1.6 readers read 1.5 files, but 1.5 readers refuse *every* 1.6.x file (Rule B in `VERSIONING.md`). That makes 1.6.0 a coordinated consumer-upgrade event. We should use that single upgrade window to land the format/API changes our projects already need rather than causing several future upgrade waves.

**1.6.0 must deliver:**

1. **In-format typed metadata** (header + optional footer metadata), with optional LZ4 compression of metadata only, reserved namespaces and per-column attributes.
2. **Source-nullability provenance** for Parquet transcodes (E13) and a checkable opt-in reverse restore.
3. **Column modifiers/attributes** (encoding hints + units/description) in the metadata schema (E5).
4. **Per-packet idle-column elision** (E1) as a new row-codec version.
5. **Optional zstd batch file codec** (E3) and **generic per-packet dictionary encoding** (E4).
6. **FP16 and FP8 column types** (E9; FP128 deferred unless a concrete consumer is confirmed before implementation freeze; exact FP8 wire encoding must be an explicit ADR).
7. **Unified typed CSV parsing** (E10) and strict type checking in pybcsv, plus fixing the known NuGet/Unity binding divergences and making C#/Unity readers throw on a corrupt row (F8) — bundled into the same breaking API window.
8. **Retirement of the transitional metadata companion API** (`BcsvMetadata` / `ReadCompanion` / `MiniJson` and `pybcsv.read_metadata_json`), replaced by the in-format metadata API in all bindings in the same release.
9. **1.5 → 1.6 conversion path**: a fast streaming migration/convert tool/API that can upgrade files without unnecessary re-encoding (when only header/metadata changes) or perform a full transcode, with verification and atomic output; plus a documented program migration/rollout order.
10. **Robust 1.5 compatibility** for every existing codec/file format, including golden-file CI from released 1.5 versions, and clean rejection of 1.6 files by 1.5 readers.

**Explicitly not in 1.6.0:** Packet002/“BCS2” (reserved for 2.0.0), first-class null type, FP128, per-packet min/max statistics (E2 — can later reuse the extension mechanism; defer), E6/E7/E14 additive APIs (may land as additive patch/minor later), compressing the legacy schema/name block or the footer index, removing the ZoH codec (1.6 must still read 1.5 files).

---

## 2. Background and evidence

### 2.1 Current format and versioning constraints

- Wire 1.5.x: fixed 24-byte `FileHeader::ConstSection` → `N` type bytes → `N × uint16` name lengths → concatenated UTF-8 names → packets → optional footer (`BIDX` magic + `N_packets × 16` bytes + `EIDX` 24-byte trailer at `EOF - 24`). There is no header length field, no header checksum, no user metadata, no column attributes and no null type.
- `FileFlags` uses bits 0–4 (`ZERO_ORDER_HOLD`, `NO_FILE_INDEX`, `STREAM_MODE`, `BATCH_COMPRESS`, `DELTA_ENCODING`); bits 5–15 are free. New flags must be mirrored in the C API, pybcsv stubs, C#/Unity enums and docs.
- Version gate: `Reader::readFileHeader()` rejects `major != version::MAJOR` or `minor > version::MINOR`; Rule A/B/C are tested in `tests/version_gate_test.cpp`. **The gate runs after `FileHeader::readFromBinary()` parses the header**, so new sections must be appended after the legacy schema/name bytes to preserve clean old-reader rejection.
- `Writer::open()` writes the header immediately; header metadata must be supplied before `open()`. Footer is written at `Writer::close()`; crashed/unclosed files have no footer. `FileHeader` stamps `creation_time` from wall clock, so identical logical data is not byte-identical across writes unless creation time is controlled.
- **Known traps the new implementation must fix/account for:**
  - `FileHeader::getBinarySize(layout)` is layout-only and is used as first-packet offset by `ReaderDirectAccess::buildFileFooter()` and `src/tools/bcsvRepair.cpp`; a metadata section invalidates it. Add an instance `headerSize()` (or metadata-aware size) and update every caller.
  - `bcsvRepair` calls `readFromBinary()` directly, outside the version gate; old 1.5 repair binaries can truncate/corrupt a 1.6 header/metadata file. New repair must handle both 1.5 and 1.6 formats and preserve metadata/footer; release notes must warn that old repair binaries must not touch 1.6 files.
  - `NO_FILE_INDEX` in packet codecs currently writes a valid 28-byte empty-index footer even though documentation says it suppresses the footer; stream codecs write no footer. Decide, implement consistently and document in 1.6.
  - `LayoutStatic::readFromBinary` currently lacks the cumulative column-name cap present in the `Layout` path; factor shared header/metadata parsing.
  - `docs/adr/0002-no-version-compatibility-check-on-read.md` is stale and contradicts current code/VERSIONING Rule B/tests; reconcile or supersede it before relying on the gate as the compatibility guarantee.
  - `FileFlags` bit `0x0020` is used as a hypothetical unknown flag in `tests/version_gate_test.cpp`; assigning it or another bit requires updating that test.
  - The writer/header/repair changes must preserve crash-resilient reading of unclosed files up to the last complete packet.

### 2.2 Measurements from our data (do not redo these studies)

**Header/footer compression** (6,243 unique BCSV files, 346 GB scanned header/footer only):

- Median header sizes: 1.6–3.0 KB (a 243-column file: 2.2 KB); footers 76–732 B; total header bytes 15.44 MB (0.0045%), names 12.80 MB (0.0037%), footers 3.47 MB (0.0010%).
- LZ4 on variable schema (types+lengths+names) saves 9.79 MB total (0.0028%); median per-file ~1.2 KB; break-even ~100–120 B raw with framing; tiny files lose. Fixed 24 B contributes nothing. Do **not** compress the legacy schema/name block in place: old readers parse it before the version gate and would fail structurally/misparse rather than cleanly report version mismatch.
- LZ4 on footer index entries saves only ~0.93 MB over 346 GB (0.00027%); loses on single-packet files after framing; `EIDX` 24 B expands. If footer size ever matters for many packets, **delta-VLE** encoding of index entries is better (3.29 MB → 1.07 MB raw, all files win) and needs no decompressor. Never compress EIDX (fixed `EOF-24` seek anchor).
- **Metadata compression with LZ4 is worthwhile**: break-even ~256 B raw universally (4 KB → ~1.76 KB, 16 KB → ~7.4 KB, 64 KB → ~27 KB, 256 KB → ~107 KB; store raw below ~96–128 B or whenever compressed ≥ raw+framing). zstd3 gives further ~2× better metadata ratio but adds optional-codec complexity; LZ4 is already bundled (measured 16 KB decompress ~2 µs). Keep metadata a separate framed section so it can be skipped lazily and does not force decompressing schema+metadata together.

**Metadata pair survey** (216,227 flattened leaves across the projects that use BCSV today):

- Values: 61.6% string, 16.7% float (64.7% need f64), 8.2% uint, 5.6% JSON array, 4.6% null, 3.0% bool; keys max 97 B observed; **1.2% of values exceed 255 B** (up to 165 KB); fixed-width integer widths: 38% fit u8, 55.5% u16.
- Full sidecars are large/nested (12–308 KB; one settings file up to 4.4 MB); curated flat file metadata is typically 0.6–6 KB (one proposed sidecar: 35 pairs/756 B JSON). Keep large nested docs external or as a single capped `JSON`/`BYTES` value.
- A literal `[type u8][key_len u8][type u8][val_len u8]` per pair is inefficient: key type is redundant (keys are UTF-8 strings), 1-byte length is insufficient (1.2% values >255 B), and fixed-width values need no length. Typed binary saves only ~1–3% over text after LZ4 on JSON-derived metadata; **sorted-key front-coding** is the dominant win (10–63% raw, ~4–6% after LZ4; that 35-pair sidecar 852/685 naive u16 map vs **621/589 robust typed+front-coded** raw/LZ4, plus ~7–20 B section framing).
- Recommended TLV: varint lengths, optional front-coding flag, type enum (`NULL/FALSE/TRUE`, i8/i16/i32/i64, u8/u16/u32/u64, f32/f64, STRING/JSON/BYTES; reserved future types), little-endian fixed-width payloads, sorted unique UTF-8 keys, no JSON parser in core. CBOR/MessagePack beat flattening only on large nested docs and are not justified as a core dependency.

**Use-case evidence** (three consuming projects; T13 is the request cited in `ToDo.md`):

- T13 requested file-level Parquet footer key/value metadata in BCSV (10 provenance pairs: conventions, and hashes of the producing code, the source and the calibration); the `.bcsv.meta.json` companion is a stopgap that caused stale-sidecar and two-level key namespace-collision defects. T13 also measured BCSV random access ~5 MB resident vs 9.11 GB Parquet on a 2.28M × 1052 file and requested C#, Unity and pybcsv metadata in the same release as C++.
- A recording archive has 1,545 `.meta.json` sidecars plus further settings sidecars, tracks units and hashes in sidecars/manifest, and had a real drift incident where 152/283 sidecar column maps described older stage output; payloads are gitignored because wall-clock `creation_time` changes bytes on rebuild, so content identity uses a hash with that field masked.
- A third project needs a few dozen per-file metadata pairs (hashes, geometry, flags, counts, linkage between files) next to 243-column rows; many of its values are known only when the file is closed, so it needs close-time metadata.
- Known consumers pin `pybcsv >=1.5.17,<1.6`, or are still on 1.5.13 or 1.5.17; one uses `com.bcsv.unity`. Do not move any writer to 1.6 before the reader cluster is upgraded.

---

## 3. Release policy and compatibility contract

### 3.1 Single breaking window

1.6.0 is the coordinated breaking release for both **wire format** and **API**. It must not be followed by a staged second breaking removal that could have been done here. Specifically:

- 1.6 readers **read all 1.5.x files** through the existing version-gated codec registry.
- 1.5 readers **reject every 1.6.x file cleanly at open with the version-mismatch message** (all 1.6 files stamp 1.6.0, even if they use only legacy features). The new metadata/extension sections must be placed after the legacy schema so 1.5 readers hit the version gate before packet parsing.
- 1.6 writers always write 1.6 files; **do not add a hidden “write 1.5” mode**. The upgrade order is: upgrade all readers/tools/bindings first, validate golden files/compatibility, then enable 1.6 writers in production pipelines.
- The live consumer cluster is explicitly out of scope to change here, but the 1.6 release notes/README must state the rollout rule and provide a consumer compatibility matrix (which reader and binding versions can open 1.6 files).

### 3.2 Required 1.5 reading and 1.6 → 1.5 detection

- `Reader` / `ReaderDirectAccess` / C API / pybcsv / C# / Unity must transparently read 1.5.0–1.5.26 files, all existing file/row codecs (`Flat001`, `ZoH001`, `Delta002`, stream/packet/LZ4/batch), flags, no-index/minimal-footer and unclosed files (up to last complete packet; repair/rebuild footer as today).
- Reading a 1.5 file exposes an empty metadata map (`metadata()` empty; `footerMetadata()` empty; `hasMetadata()` false), rejects no new API calls, and produces byte-identical values/CSV/Arrow as 1.5.26 for the same input.
- Add a golden-file compatibility harness: store/retrieve real files from released 1.5 versions covering all codecs/flags/edge cases, and run current tests against them in CI. Also test a 1.5-era reader against a 1.6 file (compile/run the previous release or a small compatibility harness) to verify the exact version-message behavior (not a structural parse error).
- `FileHeader::readFromBinary` remains structure-only for tests; new `Reader` parsing should read the fixed 24-byte header and validate magic/major/minor **before** parsing variable schema/metadata, so future minor sections cannot produce structural errors before the gate.

---

## 4. Required feature scope for 1.6.0

Each row is a **must-have deliverable** unless marked deferred.

| ID | Feature | Required deliverables / notes |
|---|---|---|
| **F1** | **In-format metadata (E12) — typed TLV container, header + footer, optional LZ4** | New optional header metadata section after column names; optional footer metadata section in a versioned footer extension (`BID2` start magic or equivalent) preserving fixed `EIDX` at `EOF-24`; same typed TLV container for both. Optional per-section LZ4 block compression with raw/stored lengths + checksum, store raw when smaller. Reserved `bcsv.*` namespace. All bindings (C++, C API, pybcsv, C#/Unity) in same release; Parquet round-trip; CLI inspect/write; tools preserve/copy metadata; repair preserves/rebuilds; remove transitive companion API (`BcsvMetadata`/`ReadCompanion`/`MiniJson`, `pybcsv.read_metadata_json`) and provide migration tool from `.meta.json`. |
| **F2** | **Column attributes (E5): encoding hints + typed column metadata** | Per-column attributes in the metadata container keyed by column index: at minimum encoding hints (`index`, `volatile`, `monotonic`, `ordered`), and user-facing `unit`/`description` fields (used by pipelines that check units). APIs to set/get attributes; codecs honor hints where safe (e.g. skip XOR-delta for volatile floats); deterministic schema/header binding; no per-row bloat. |
| **F3** | **Source nullability provenance (E13)** | `parquet_to_bcsv` records per column `source_nullable` (bool) and `nulls_filled` count in typed metadata; `bcsv_to_parquet` never restores nulls by default; opt-in restore only when column was source-nullable and current NaN count equals recorded fill count, otherwise refuse naming the column. Tests with genuine-NaN and nullable columns. |
| **F4** | **Per-packet idle-column elision (E1)** | New row-codec version (Delta003 or a new row-codec ID/flag, version-gated) with per-packet bitmap of columns entirely ZoH within the packet; header bits omitted for those columns. Decoder accepts both Delta002 and new codec; writer option/flag. Target: on 950-col real recording, uncompressed packet mode ~30% smaller, raw row header ~60% smaller; compressed delta mode no regression >1%. |
| **F5** | **zstd batch file codec (E3)** | New FileFlags bit + `FileCodecPacketZstdBatch` behind CMake option (optional dependency; LZ4 remains default). Version-gated registry; writer/reader/CLI/bindings; benchmarks vs Parquet+ZSTD and LZ4; corruption/footer behavior preserved. |
| **F6** | **Generic per-packet dictionary encoding (E4)** | Start with string columns (generalize internally to low-cardinality numeric/FP types where justified); store distinct values once per packet + integer IDs; exact round-trip including strings > uint16 nuance; Arrow export dictionary arrays; size/speed benchmark on string-heavy data. |
| **F7** | **FP16 / FP8 column types (E9)** | Add `ColumnType` values and wire/row-codec support for IEEE binary16 and FP8; exact FP8 layout is a wire-format commitment — record an ADR before coding and name exact variants (recommend distinct types for E4M3 and E5M2 rather than ambiguous `FP8`); preserve all bit patterns (NaN payloads, Inf, ±0); update `csv2bcsv`, `bcsvCast`, `bcsv2csv`/`CsvWriter`, `bcsvHeader`, pybcsv/C#/Unity; add nan/inf test matrix. FP128 deferred unless a concrete consumer is confirmed before implementation freeze. |
| **F8** | **Unified typed CSV parsing (E10) + strict binding typing + binding parity** | Move checked/typed cell parsing into `CsvReader` as single semantics (bool tokens, quoted numerics, float parsing for new types); expose `parseErrorCount()` through C API and bindings; update tools/docs. Mirror C API strict type checks in pybcsv cell reads (raise instead of silent zero). Close known C#/Unity divergences (`BcsvLayout.RowDataSize`, `ColumnCountByType`, null layout behavior) and update parity CI. **C#/Unity: throw on a corrupt row** instead of ending the loop (see §5.2); behavior change, so not in 1.5.x. |
| **F9** | **1.5 → 1.6 conversion tool/API + program migration path** | New `bcsvConvert` CLI (or explicitly justified extension to `bcsvCast`/new tool) and programmatic API: fast path when only header/version/metadata changes (copy packets unchanged, rewrite header/footer offsets/checksums/metadata, no row re-encode); full streaming transcode path for codec/dictionary/zstd/type/hint changes; optionally import legacy `.meta.json` companion into metadata; verify rows/columns/values/checksums by default; atomic temp+replace; handles valid and unclosed (salvage) 1.5 files; idempotent for already-1.6 files; streaming bounded memory. Update `bcsvRepair`, `bcsvHeader`, `bcsvValidate`, `bcsvSampler`, `bcsvCast`, `bcsvCompare`, Python converters, C#/Unity parity. |

**Deferred / out of scope (record in ToDo, do not implement in 1.6.0):**
- E2 per-packet min/max statistics (future footer extension can reuse F1 container; not required by current pipeline break).
- E6 sparse-column read API, E7 stream I/O API, E14 read prefetch/strides (additive APIs; can land in a later patch/minor as they do not require a new wire break unless combined with future format work).
- E11 compression of legacy file-header schema/names (not worth it per measurements and conflicts with clean old-reader rejection); row-header narrowing after E1 deferred.
- Footer index LZ4 compression; EIDX compression; Packet002 columnar chunks / `BCS2` magic / first-class null type / 2.0.0 items.
- ZoH write removal; existing 1.5 codecs remain readable and available for compatibility tests.
- Any change to `NO_FILE_INDEX` semantics that would break 1.5 behavior unless explicitly planned with compatibility tests and release notes (recommend preserve minimal-footer behavior and fix docs).

---

## 5. Wire-format requirements (F1/F2/F4/F5/F6/F7)

### 5.1 Metadata container (header and footer)

1. **Placement:** immediately after the existing column-name block and before the first packet. Never alter/compress the fixed 24-byte header or legacy schema bytes. Footer metadata lives in a new footer grammar (`BID2` start magic or versioned extension) while keeping `EIDX` 24 bytes at `EOF - 24` with unchanged seek semantics; old 1.5 readers reject by minor gate; 1.6 readers accept legacy `BIDX` footer and new footer.
2. **Framing:** each section length-prefixed with `section_version`, `encoding` (`raw`, `LZ4-block`), `stored_size`, `raw_size`, section checksum (xxHash64 recommended), with hard caps checked before allocation (suggest default/cap `MAX_METADATA_BYTES = 1 MiB` uncompressed per section; `MAX_METADATA_ENTRIES`, key/value length caps; document and make compile-time/configurable if needed). Reject truncated/overlong/invalid UTF-8/duplicate keys/unsorted keys/trailing bytes. Verify decoded size exactly and checksum.
3. **Typed TLV payload (deterministic):**
   - `u32 entry_count`, entries sorted bytewise by UTF-8 key (or front-coded with a flag; keys unique, non-empty, no NUL; validate UTF-8).
   - Each entry: optional front-coding (`varint shared_prefix`, `varint suffix_len`, suffix bytes) or `varint key_len + key`; `u8 value_type`; payload per type:
     - `NULL`, `FALSE`, `TRUE` (no payload)
     - `I8/I16/I32/I64`, `U8/U16/U32/U64` (little-endian two's complement; exact width chosen by writer; optional typed API)
     - `F32/F64` (IEEE-754 little-endian, bit-preserving; writer emits f32 only when exact or caller explicitly types it)
     - `STRING` (varint len + UTF-8), `JSON` (varint len + compact UTF-8 JSON, opaque to core), `BYTES` (varint len + raw)
     - Reserved future type codes: unknown types must be skippable via length field; do not silently coerce.
   - No JSON parser or external dependency in core. Dates/timestamps remain strings or reserved future types; do not auto-convert.
4. **Compression:** separate section compression using one-shot LZ4 block (existing bundled LZ4; no streaming frame). Store raw if compressed ≥ raw + framing. Do not compress schema names in 1.6. LZ4 fixed settings must be deterministic/pinned for reproducible output tests; document that compressed bytes may vary across LZ4 versions or keep raw when byte-stability required.
5. **Namespaces/roles:**
   - `bcsv.*` reserved for library/provenance/column attributes; user/Parquet metadata keys must not start with `bcsv.` (writer rejects).
   - User metadata map remains UTF-8 strings (`STRING` entries) for Parquet footer round-trip verbatim; converter provenance lives under `bcsv.provenance.*` (`source_path`, `source_sha256`, converter version/options, etc.) so the existing `source_sha256` two-level collision cannot recur. Exclude `bcsv.*` from Parquet footer output.
   - Column attributes keyed by column index (`bcsv.col.<index>.<attr>`) to avoid dotted-name ambiguity; attributes include hints (`index`, `volatile`, `monotonic`, `ordered`), `unit`, `description`, and E13 `source_nullable`/`nulls_filled`. Expose typed getters and schema-aware resolution to column names.
6. **Header vs footer:** header metadata is immutable/open-time; footer metadata is close-time/final (e.g. finish reason, final counts, late-bound E13 null counts, close-time hashes). `Reader::metadata()` returns merged/defined view; expose separate `headerMetadata()`/`footerMetadata()` or conflict rule (reject duplicate/reserved conflicts). Footer metadata is absent for stream/no-footer files; header metadata works there. For E13 null counts computed during streaming, either do a pre-pass/buffer or require footer metadata; choose and document in plan.
7. **Determinism/size:** absent metadata must write **no flag, no bytes, no extra allocations**; a 1.6 no-metadata file with legacy codec has the same layout/size as 1.5 except version stamp (and controllable creation time if added). Typed+front-coded map should beat naive u16 string map by target metrics in §7; large nested documents stay external/referenced by hash or one capped JSON/BYTES value.

### 5.2 Required API changes (all bindings same release)

- New C++ core: `MetadataValue`/typed entry view, `Reader::metadata()` (user/string and typed views), `Reader::headerMetadata()`, `Reader::footerMetadata()`, `Writer::setMetadata(...)` **before open** (header), `Writer::setFooterMetadata(...)` before close; metadata mutation after open rejected; non-throwing lookup variants; explicit `headerSize()`/metadata-aware header size replacing layout-only assumptions.
- C API: stable ABI additions following ADR-0006 (no exceptions across `extern "C"`, fresh error channel, handle lifecycle, `bcsv_*` exports per ADR-0007): count/iterate entries, key/type/value accessors with lengths (not NUL-only), typed getters, reader metadata views, writer pre-open/metadata + footer setters.
- pybcsv: `Reader.metadata()`/typed/column access; writer metadata/footer args/pre-open setters; `.pyi` stubs; strict cell type checking (raise instead of silent zero); `read_metadata_json` removed per F1 transition (or migration helper clearly separated as legacy utility — document decision); Parquet converters read/write in-format metadata and merge legacy companion only via migration path.
- C#/Unity: `BcsvReader.Metadata`/typed accessors and writer metadata APIs in **both** NuGet and Unity namespaces; remove `BcsvMetadata`/`ReadCompanion`/`MiniJson`; sync `FileFlags`; update `scripts/check_csharp_parity.py`, P/Invoke declarations and tests; ensure feature matrix/docs current.
- C#/Unity, reading failures (**behavior change**, decided 2026-12-29): `ReadNext()` and `foreach` on `BcsvReader`, `BcsvCsvReader` and `BcsvSampler` throw `BcsvException` with the native error text when a row or packet cannot be read. `false`/end of loop then means end of data only. In 1.5.x both simply stop, and a caller who does not look at `ErrorMessage` afterwards takes a damaged file for a complete one. The C API already tells the two cases apart (`bcsv_last_error` is empty at the end of the data). Same change in both namespaces; rows delivered before the failure stay valid; check that Unity components (`BcsvRecorder` and samples) handle the exception; list it in the migration guide and release notes.
- Tools: `csv2bcsv` metadata/footer args and typed options; `bcsv2csv`; `bcsvHeader` display metadata/attributes/compression info (`-m`); `bcsvValidate`; `bcsvRepair` supports 1.5 and 1.6 and preserves metadata/footer; `bcsvCast`/`bcsvSampler`/`bcsvCompare` preserve metadata or explicitly copy/drop with flags; new/updated conversion CLI from F9.
- `creation_time`: add optional writer control (explicit value or zero/unknown) and document content-hash implications; don't break default behavior unless planned.

---

## 6. 1.5 → 1.6 migration requirements (files and programs)

### 6.1 Reading 1.5 files (no conversion required)

- 1.6 library reads 1.5 files transparently; metadata APIs return empty; all 1.5 codecs/flags/stream/no-index/unclosed behaviors preserved.
- Add golden corpus tests: files produced by each released 1.5 line (at least 1.5.0, 1.5.15, 1.5.17, 1.5.26) covering flat/ZoH/delta, all file codecs, wide/narrow, stream mode, `NO_FILE_INDEX`, crashed files; compare all values and CSV output to 1.5.26.
- Keep 1.5 readers rejecting 1.6 files with the version message; verify with an old-reader test binary/harness and the existing `tests/version_gate_test.cpp`.

### 6.2 Conversion tool/API (F9)

- CLI `bcsvConvert` (or approved alternative) supports:
  - `--to 1.6` (default upgrade), optional `--metadata key=value`/`@json`, `--footer-metadata`, `--from-companion` (read legacy `.meta.json`, namespace mapping), `--codec`/`--row-codec`/dictionary/zstd/type options for full transcode;
  - **fast path:** when no row/file codec/type/layout changes are requested, copy packet payloads unchanged (streaming), rewrite header with 1.6 metadata/section and footer offsets/checksums, preserve row data bit-exact; no full decoder/re-encoder needed;
  - **full path:** stream read/write with target codecs/features; bounded memory (packet-sized, no full-file load);
  - **verification default:** row count, column schema/types/names, sample or full value equality (or checksum equivalence) before atomic replace; `--verify` behavior documented; never overwrite source until verified; temp file + atomic rename; handle unclosed 1.5 files via packet scan/salvage flag;
  - idempotent on already-1.6 files; clear errors and stats/progress.
- Programmatic equivalent in pybcsv (and C++ API) for pipelines; C#/Unity can invoke CLI or native API; conversion docs/migration guide list mapping of old companion metadata fields to `bcsv.*`/user keys.
- Program migration guide:
  1. Upgrade all readers/bindings/tools/consumers to 1.6; validate golden 1.5 files.
  2. Convert representative files with `bcsvConvert --verify`; compare values/hashes.
  3. Switch writers to 1.6 only after consumer cluster is ready (explicit warning for 1.5 lockout).
  4. Convert archives lazily or in bulk; companion `.meta.json` imported/retired; no runtime dual-path after 1.6.
  5. C#/Unity: loops over `ReadNext()`/`foreach` need a `catch (BcsvException)` where damaged files are expected; checks of `ErrorMessage` after the loop become unnecessary.
- `bcsvRepair`/`bcsvHeader`/`bcsvValidate`/`bcsvCast`/`bcsvSampler`/`bcsvCompare` support both formats, preserve metadata and 1.5 fields, and report format version clearly. Old 1.5 repair binaries warned not to run on 1.6 files.

---

## 7. Performance, file-size and usability requirements

### 7.1 Performance (acceptance criteria)

| Area | Requirement |
|---|---|
| Hot row path | No measurable regression (>1% on benchmark suite) vs 1.5.26 for existing no-metadata files/profiles; constant-time `writeRow`/`readRow`, no extra per-row allocations when metadata absent. |
| Header/metadata open | Fixed header + metadata parse bounded; target ≤1% of file open time for typical metadata; measured target: ≤10 µs added for ≤1 KiB metadata, ≤25 µs for ≤16 KiB (incl. LZ4 decode) on reference Zen3; decompression uses bounded `raw_size` buffer, never allocates before cap checks. |
| Random access | `ReaderDirectAccess::open` reads index eagerly as today; metadata/footer extension does not change O(log packets) seek or row cache behavior; seek latency within noise of 1.5.26. |
| Streaming/memory | Reader/Writer/converters peak memory O(packet size) (≤64 MiB default for metadata/convert), independent of file size; unclosed-file repair bounded. |
| E1 | Uncompressed packet mode ~30% smaller on 950-col benchmark; row header ~60% smaller; compressed delta mode ≤1% regression. |
| E3 zstd | Default level ratio target close to Parquet+ZSTD (measured zstd-3 ~1.18×, zstd-9 ~1.09×; choose default with documented ratio/speed trade-off); decompression ~2 GB/s class; optional dependency, LZ4 default unchanged. |
| E4 dictionary | String-heavy benchmark closes most of 2–3× string gap vs Parquet; zero-copy/dictionary Arrow export; no regression on non-string profiles. |
| E9 | Exact round-trip and CSV formatting for FP16/FP8; no NaN/Inf/±0 loss; no size-performance claim for FP16 on wide data. |
| Conversion | Fast path streaming copy: peak memory ≤~2 packets + metadata (≤64 MiB), throughput target ≥1 GB/s on NVMe for default 8 MiB packets (disk-bound), no full decode; full transcode no slower than comparable 1.5 rewrite/compression path; concurrent jobs supported via streaming design. |
| Metadata compression | LZ4 used only when beneficial (measured threshold ~256 B; store raw otherwise); metadata ≤~5% of file for typical curated metadata; compressed/decompressed correctness verified; anti-bomb caps enforced. |

### 7.2 File size (acceptance criteria)

- **No-metadata 1.6 file:** same header/schema/footer/payload byte counts as 1.5 for same layout/data/options (only version bytes / optional creation-time difference); no flag/bloat.
- **Metadata:** typed+front-coded TLV with optional LZ4 must be ≤ naive u16 string map on benchmark curated metadata (target median ≥5% smaller after LZ4; worst-case fallback raw/flag avoids regression); the 35-pair sidecar expected ~0.6–0.7 KB raw/compressed (plus section framing). Large full sidecars (settings and similar) remain external or as one capped blob.
- **Codecs:** E1/E3/E4/E9 meet the measured benchmark targets above; do not claim FP16 as wide-sensor size lever; no global file-size regression on existing benchmark profiles when new codecs not selected.
- **Metadata caps:** enforced per section/entry/key/value; oversized/unknown metadata rejected before allocation with clear errors.

### 7.3 Usability and compatibility

- All five surfaces (C++, C API, pybcsv, C#/NuGet, Unity) expose the same metadata/attribute semantics in the **same minor release**, cross-checked by CI/parity scripts and feature matrix docs.
- Identical binary output from all writers for the same schema/data/options (deterministic metadata ordering; document LZ4/creation-time determinism limits).
- Clear error messages for version mismatch, malformed metadata/compression, unknown required features, caps exceeded, conversion/verification failures; preserve 1.5.17's improved version-message propagation.
- New features are opt-in for file size/codecs; existing 1.5 file behavior untouched for readers; no external dependency in core (zstd optional CMake feature; LZ4/xxHash already bundled; no JSON parser required for core metadata).
- CLI tools discoverable and updated (`bcsvHeader -m`, `bcsvConvert --help`, `bcsvValidate`, `bcsvRepair`, `bcsvCast`, `bcsvSampler`, `bcsvCompare`); examples in README/API docs.
- Documentation deliverables: ADRs for wire spec (header/footer sections, typed TLV, compression, FP8 layout, footer grammar), updated `ARCHITECTURE.md`, `VERSIONING.md` (ADR-0002 reconciliation), `docs/INTEROPERABILITY.md`, `docs/API_OVERVIEW.md` feature matrix, `CHANGELOG.md`, `ToDo.md` status, migration guide for pipeline consumers, benchmark report, and release notes explicitly warning 1.5 readers/repair tools.

---

## 8. Testing and verification matrix (minimum)

- **Header/footer/metadata:** parse/write all types, varint boundaries, 255/65535 caps, front-coding on/off, unknown future types, duplicate/out-of-order keys, invalid UTF-8/NUL, max entries, max uncompressed/compressed sizes, malformed LZ4, checksum mismatch, truncated sections, hostile size fields (no allocate-before-check), lazy skip/raw fallback.
- **Compatibility:** golden 1.5 files all codecs/flags/versions; 1.5 reader rejects 1.6 with version message; 1.6 reads 1.5; no-metadata 1.6 size/layout; `ReaderDirectAccess` footer rebuild; `bcsvRepair` on 1.5 and 1.6 (closed/unclosed, metadata preserved/rebuild); stream/no-index cases.
- **New codecs/types:** E1 Delta003/flag cross-implementation, E3 zstd optional on/off, E4 dictionary all string edge cases/dictionary IDs, E9 bit-exact float/NaN/Inf/±0 and CLI round-trips, E10 parser semantics/errors.
- **Metadata/API:** all bindings read/write identical bytes; C API ABI/lifetime/error tests; C#/Unity parity tests; C#/Unity readers throw on a corrupt row and end normally at the end of the data (`BcsvLifecycleTests`, `BcsvWrapperTests`); Parquet metadata round-trip (10 pairs byte-identical), E13 nullability round-trip and refusal on NaN-count mismatch, namespace collision/converter provenance; companion removal/migration tests.
- **Conversion:** fast path value/bit equality and footer offset/checksum correctness; full path all codecs; interrupted conversion leaves source intact; atomic replace; companion import; unclosed file salvage; idempotence.
- **Performance/size:** benchmark harness vs 1.5.26 baseline and Parquet/ZSTD references; record results in report; ASan/TSan/UBSan presets; fuzz headers/metadata/sections; multi-platform build checks (MSVC/Apple Clang as feasible); Python/C#/Unity test suites in CI.

---

## 9. Suggested work order and decisions for the planning session

1. **Write ADRs/contracts first:** precise wire layout for header/footer metadata sections and footer `BID2` grammar; typed TLV type enum/limits/front-coding/compression framing; namespace/provenance rules; FP8 exact encoding/type names; E1 row-codec version/flag; version-gate refactor and `headerSize()` API; companion removal/migration policy; conversion CLI/API contract.
2. **Core format plumbing:** header/footer write/read, metadata container, compression, bounds/checksums, version gate, header-size API, repair/direct-access updates, shared parser for Layout/LayoutStatic.
3. **Codec/type features:** E1, E3, E4, E9, E10 and tool/parser updates; codec registry additions.
4. **Bindings and metadata features:** C++ API, C API, pybcsv, C#/Unity, E12/E13/E5 integration, Parquet converters, companion removal.
5. **Conversion/migration tool and docs:** fast/full converter, verification, migration guide, examples.
6. **Verification/release:** golden 1.5 corpus, cross-binding/parity/sanitizers/fuzz, benchmark and size report, docs/CHANGELOG/ToDo updates, release 1.6.0.

**Definition of done:** all F1–F9 deliverables implemented and documented; acceptance criteria in §7 measured and recorded; golden compatibility and cross-binding tests green; dedicated planning session's ADRs accepted; `ToDo.md` updated with remaining deferred items and `VERSION.txt`/release metadata switched to 1.6.0 only at release time.
