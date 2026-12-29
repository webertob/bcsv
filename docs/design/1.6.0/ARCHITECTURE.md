# BCSV 1.6.0 — Architecture

Status: proposed, before implementation. Scope: F1–F9 of
[`DevelopmentTask_1.6.0.md`](../../../DevelopmentTask_1.6.0.md) plus **F10** (owner decision: column
names and types are compressed too, with the same mechanism as the metadata).
Reasons and rejected alternatives are in ADR [0008](../../adr/0008-header-sections-inside-the-legacy-name-block.md)–[0015](../../adr/0015-file-rewrite-and-companion-retirement.md).
Where this document and the brief differ, this document wins; section 11 lists the differences.
The exact file format is in [docs/FORMAT.md](../../FORMAT.md) and only there; this document says how the code is built around it.
Work packages, reviews and gates are in [PLAN.md](PLAN.md). Revised after [REVIEW_ARCHITECTURE.md](REVIEW_ARCHITECTURE.md).

## 1. Overview

Four building blocks carry all of 1.6.0:

| Block | What it is | Used by |
|---|---|---|
| **Section** (`section.h`) | One framed byte block: id, sizes, optional LZ4, checksum | schema (F10), header metadata, footer metadata (F1–F3) |
| **Metadata** (`metadata.h`) | Sorted map of typed key/value pairs. Column attributes are keys in it | F1, F2, F3 |
| **Delta003** (`row_codec_delta003.h`) | One new row codec: idle columns cost nothing, repeated strings are stored once per packet | F4 and F6 |
| **Batch codec with exchangeable block compressor** | The existing batch codec, compressing with LZ4 or zstd | F5 |

F7 adds column types that every codec stores exactly like the unsigned integer of the same size.
F8 moves cell parsing into one file. F9 copies packets unchanged under a new header and footer.

Terms used below: **section**, **slot**, **key row** and `vle` are defined in FORMAT.md. A **carrier** is a pseudo column in the header that holds
section bytes as its "name" (3.2).

## 2. Module map

New files:

| File | Single responsibility | Reuses |
|---|---|---|
| `docs/FORMAT.md` | The file format, with test vectors | – |
| `include/bcsv/section.h` | Encode/decode one section: bounds, checksum, optional LZ4. Knows nothing about contents | `lz4_block.hpp`, `checksum.hpp`, `byte_buffer.h` |
| `include/bcsv/metadata.h` / `.hpp` | `Metadata`, `MetadataValue`: key rules, sorted storage, payload encode/decode | `vle.hpp` |
| `include/bcsv/codec_row/delta_primitives.h` | Per-cell delta, XOR, gradient and byte helpers. **Moved** out of Delta002, not copied | `vle.hpp` (zigzag) |
| `include/bcsv/codec_row/row_codec_delta003.h` / `.hpp` | Delta003 for `Layout` and `LayoutStatic` in **one** implementation | `delta_primitives.h`, `vle.hpp` |
| `include/bcsv/block_codec.hpp` | `BlockCodec`: compress, decompress and size limits of one block, LZ4 or zstd, chosen at run time | `lz4_block.hpp`, `include/zstd-1.6.0/` |
| `include/zstd-1.6.0/`, `scripts/vendor_zstd.sh` | zstd as one generated source file, and the script that generates it (6.3) | – |
| `include/bcsv/small_float.h` | `SmallFloat<Storage, ExpBits, ManBits, HasInf>` and its three aliases | – |
| `include/bcsv/csv_cell.h` | `parseCell<T>()`: the only text-to-value conversion for CSV | `std_charconv_compat.h` |
| `include/bcsv/file_rewrite.h` | `rewriteFile()`: copy packets unchanged under a new header and footer | `FileHeader`, `FileFooter`, `scanPackets()` |
| `src/tools/bcsvConvert.cpp` | CLI for `rewriteFile()` and for codec changes | `cli_common.h` |
| `python/pybcsv/companion.py` | Import a legacy `.meta.json` into a file. The only code left that knows that format | `rewrite_file()` |

Changed files:

| File | Change |
|---|---|
| `definitions.h` | Flags, `ColumnType` values, codec ids; `isFooterMagic()`; `visitColumnType(type, fn)`; codec comment recipes |
| `file_header.h/.hpp` | Version gate inside `readFromBinary()`; one schema parser on a memory span; carriers; `headerSize()`; owns the header `Metadata` |
| `file_footer.h` | `BID2`; keeps the encoded metadata section |
| `reader.h/.hpp` | Gate moves out to `FileHeader`; `file_footer_` and its reading move from `ReaderDirectAccess` to `Reader`; three metadata getters; invariant 7 |
| `writer.h/.hpp` | Metadata and creation-time setters; passes the footer section to `finalize()`; invariant 6 |
| `codec_file/file_codec_*.h`, `file_codec_dispatch.h` | `finalize(os, rows, footerSection = {})`; `isFooterMagic()` |
| `codec_file/file_codec_packet_lz4_batch001.h` → `file_codec_packet_batch001.h` | Uses `BlockCodec`, also in the static `scanPacket()`; the old class name stays as an alias |
| `codec_file/packet_scan.h` | Passes the block algorithm to `scanPacket()`; `fileCodecSupportedInBuild()` covers zstd |
| `codec_row/row_codec_dispatch.h` | One `bind<Codec>()` replaces the hand-written functions per codec |
| `csv_reader.hpp`, `csv_writer.hpp` | Use `csv_cell.h`; format small floats |
| C API, `bindings.cpp`, C#, Unity; tools | Sections 7 and 8 |

Deleted or merged:

- The second copy of the schema parser (`LayoutStatic` overload of `readFromBinary`), the version check in
  `reader.hpp` and the one in `bcsvRepair.cpp`, the static `FileHeader::getBinarySize(layout)`
  and `FileHeader::printBinaryLayout()`, which has no caller.
- The 15 hand-written per-codec functions in `RowCodecDispatch` and the duplicated delta helpers in the two Delta002 classes.
- Eight near-identical integer cases in `CsvReader::parseCells`, and `parseCellChecked` with its bool parser in the tools.
- `BcsvMetadata.ReadCompanion`, `MiniJson` (both C# trees) and `pybcsv.read_metadata_json`; most of the
  companion write/verify code in `parquet_utils.py`.

## 3. Header and sections

Format: FORMAT.md sections 3 and 4.

### 3.1 Section code

```cpp
struct SectionHead {                                                     // the first 12 bytes, checked
    SectionId id; bool lz4; uint32_t raw_size, stored_size;
    static constexpr size_t SIZE = 12;
    static SectionHead parse(std::span<const std::byte, SIZE> head, SectionId expected, uint64_t available);
    size_t bodySize() const { return size_t(stored_size) + 8; }
};
void encodeSection(SectionId id, std::span<const std::byte> raw, ByteBuffer& out);                    // appends
void decodeSection(std::span<const std::byte> section, const SectionHead& head, ByteBuffer& raw);     // checksum, decompress
```

- `parse()` makes all checks that need no payload. A caller that reads from a stream (footer) reads 12 bytes, calls `parse()`, and only
  then allocates and reads `bodySize()` bytes. A caller that has the bytes already (header) uses the same two calls.
- `available` is the number of bytes that really follow in the file.
- The header reader compares the declared size of the name block with the rest of the file before it allocates the buffer (up to 16 MiB).
- Compression is `LZ4_compress_default`: deterministic for one LZ4 version, and without the 256 KB state of LZ4 HC, which matters on small targets.
- Errors: `std::runtime_error("Invalid SCHEMA section: <reason>")` or `… METADATA …`. A damaged section in the header fails `open()`.
- An unknown id is an error, not something to skip. A changed payload gets a new id; there is no version field.

### 3.2 Container of the header sections (open: owner)

Current design: the sections travel as "names" of carrier columns, so to a 1.5 program the header is valid and the first packet is where
it expects it. Whitespace at the ends of a name is trimmed by 1.5, therefore the guard bytes.

| Program (real old builds, prototype files) | Sectioned file |
|---|---|
| 1.5.17, 1.5.25, 1.5.26 `Reader<Layout>`, 1.5.26 `ReaderDirectAccess<Layout>`; all bindings and tools use these | `Incompatible file version: 1.6 (Expected: 1.5 or earlier)` |
| 1.5.0, 1.5.13 | Refuse with their generic text; they print no version text for a merely re-stamped file either |
| 1.5.x `Reader<LayoutStatic<…>>` | Refuses, but with `Column count mismatch` unless the shape is plain |
| `bcsvRepair` 1.5.26 (has the gate) | Refuses, file unchanged |
| `bcsvRepair` 1.5.13 and 1.5.25 (no gate) `--in-place`, LZ4 or uncompressed | All rows kept in 360 of 360 random headers; without guards 197 of 360 files damaged. Footer metadata is lost |
| same, zstd | Last packet lost, so all rows if there is only one |

The alternative is a new file magic, which every old program refuses ([ADR-0008](../../adr/0008-header-sections-inside-the-legacy-name-block.md)). **If the owner chooses it, only this changes:**

| Part | Change |
|---|---|
| FORMAT.md 2.1, 3.1, 3.2 | Second magic for all 1.6 files; the column count is always N; sections follow the fixed header directly; the writer rule loses "a column has a type above 11" |
| Flags | `HEADER_SECTIONS` means "the schema is a section"; bit 0x0100 = "header metadata follows". Until the decision, 0x0100 stays unassigned and must not be used |
| `file_header.hpp` | Packing and unpacking of carriers disappears (about 35 lines); `isValidMagic()` accepts two values |
| Invariant 2 and its tests | "No 1.5 program can open or change a 1.6 file" |

`section.h`, all payloads, the footer, all codecs and all APIs are the same in both cases.

Gain of F10 on 1226 recording headers: 2.55 MB → 0.89 MB; median file 2740 → 1027 bytes.

### 3.3 Reading order and API

```cpp
class FileHeader {
    template<LayoutConcept L> void readFromBinary(std::istream&, L& layout);        // gate and flag check included
    template<LayoutConcept L> void writeToBinary(std::ostream&, const L& layout);
    size_t          headerSize() const;      // offset of the first packet; valid after read or write
    const Metadata& metadata() const;
    void            setMetadata(Metadata);
};
struct IncompatibleVersionError : std::runtime_error { … };
```

`readFromBinary()`: (1) read 24 bytes, check the magic; (2) check the version, throw `IncompatibleVersionError`; (3) `validateFlags()`;
(4) check packet size, read and parse the rest. The gate sits here so that no caller can bypass it. `Reader` prefixes the text with
`Error: ` as today, so the message stays identical.

`HEADER_SECTIONS` is interpreted only when `version_minor >= 6`. In memory, the column count is always the real one.

The schema block is parsed by one function on a memory span that returns types and names. `Layout` then calls
`setColumns()`; `LayoutStatic` compares count and types and calls `setColumnNames()`.

## 4. Metadata

Format: FORMAT.md section 5. There is exactly one encoding for given content, so equal metadata has equal bytes in every language.

### 4.1 Size limit

`MAX_METADATA_BYTES` = 32 MiB limits the sum of (64 + key + value) over all entries. The decoder and `Metadata::set()` use the same rule, so nothing can be
written that cannot be read. The 64 bytes stand for the entry object (72 bytes in the reference build). Both parts are needed, measured:

| Section on disk | Without the rule |
|---|---|
| 78,705 bytes, long front-coded keys | 1478 MiB in memory (review B2) |
| 93,489 bytes, 1.7 million tiny entries | 167 MiB, although keys and values are only 6.4 MiB |

Room for real use: five attributes on each of 65,535 columns need 29.6 MiB. The limit is part of the format; raising it later would break Rule C.

### 4.2 Keys

- 1–1024 bytes, valid UTF-8, no NUL. Everything that starts with `bcsv.` is reserved.
- `Metadata::set()` accepts a `bcsv.*` key only if it is in the table, has the listed type, and writes `<i>` in decimal without leading zeros. Otherwise it throws `std::invalid_argument`.
- The decoder accepts every `bcsv.*` key and type, so a later patch release can register more.
- `Writer::setMetadata()` checks that `<i>` is smaller than the column count. A reader ignores attributes of columns that do not exist.

| Registered key | Type | Meaning |
|---|---|---|
| `bcsv.col.<i>.unit`, `.description` | STRING | User-facing (F2) |
| `bcsv.col.<i>.index`, `.volatile`, `.monotonic`, `.ordered` | BOOL | Hints (F2) |
| `bcsv.col.<i>.source_nullable` | BOOL | The Parquet source field was nullable (F3) |
| `bcsv.col.<i>.nulls_filled` | UINT64 | Nulls replaced by the converter; footer, only if > 0 (F3) |
| `bcsv.provenance.<name>` | any | Written by converters: `source_path`, `source_sha256`, `converter`, `null_policy` |

**Copying.** A program must be able to copy keys that it does not know, for example those of a newer patch release. So copying never goes through `set()`: a `Metadata` object is
copied as a whole, and `selectColumns(sources)` returns a copy in which output column k has the attributes, known or not, of source column `sources[k]`. Every binding has a call that uses these two (7.1).

**Hints are stored in rc.1 but no codec uses them** (invariant 10). A later patch release can add that, with a benchmark that shows the gain.

`parquet_to_bcsv` refuses a source whose own metadata uses the prefix `bcsv.`; `bcsv_to_parquet` does not export `bcsv.*`.

### 4.3 Header and footer

- **Header metadata** is set before `open()` and written with the schema. It exists in every file mode and survives a crash.
- **Footer metadata** is set any time before `close()`. It needs a footer: with stream mode the setter, or `open()` if it was set before, fails.
- A key may be in one of the two, not in both; the writer refuses a duplicate. If a foreign file has one, the footer wins.
- `metadata()` returns the user pairs of both (no `bcsv.*`). `headerMetadata()` and `footerMetadata()` return everything.
- After `close()` the writer forgets both, so a reused writer does not leak metadata into the next file.

## 5. Footer

Format: FORMAT.md section 8.

- `Reader::open()` reads and verifies the whole footer once, before the file codec starts to use the stream. `ReaderDirectAccess` uses that result instead of reading
  it again. Cost, measured on the 1.5.26 code: 1.3 µs for a small file, 3.6 µs with 779 packets; an `open()` takes about 7 µs.
- **A missing or damaged footer does not stop sequential reading:** `open()` succeeds, `hasFooter()` is false and `footerMetadata()` is empty. `hasFooter()` is true only if
  the whole footer is valid. `ReaderDirectAccess::open()` still fails without a valid footer, with its text of today, and `bcsvValidate` names the problem.
- `FileFooter` keeps the section bytes and writes them unchanged; repair and rewrite carry footer metadata without decoding it.
- `NO_FILE_INDEX` keeps its 1.5 behaviour. Only the documentation is corrected.
- Code that detects the end of the packets compares with `isFooterMagic()`: `file_codec_packet001.h`,
  `file_codec_packet_batch001.h`, `bcsvRepair.cpp`. There is no other place.

## 6. Codecs and types

### 6.1 Flags and codec selection

Bits and combinations: FORMAT.md 2.2. The caller of `Writer::open()` may set `ZSTD_COMPRESS`; `HEADER_SECTIONS` and the row-codec bits come from the writer.

**Validation.** `validateFlags(minor, level, flags)` in `definitions.h` is the only place with these rules.
`FileHeader::readFromBinary()` and `writeToBinary()` call it, so neither side can produce or accept a wrong combination.

- Files older than 1.6: never an error. 1.5 writers stored whatever bits the caller passed (tested: `0xE8` is stored as `0xF8`). `readFromBinary()` clears bits 5–15 in memory,
  so no codec sees them and `rewriteFile()` does not carry them into a 1.6 file, where they would select other codecs.
- 1.6 files: an unknown bit or an impossible combination throws. Combinations that 1.5 writers do produce stay valid, for example `STREAM_MODE | BATCH_COMPRESS`.
- `Writer::open()` replaces the row-codec bits and `HEADER_SECTIONS` as today; for any other violation it returns `false` with a text.

**Flags select the codec, never the minor version.** A flag combination that is valid in 1.5 selects the same codec in 1.6.
`rewriteFile()` depends on that: it puts unchanged Delta002 packets into a file stamped 1.6. The recipe in `SKILLS.md`
and in the comments of `definitions.h` (`fileMinor >= 7 ? DELTA003 : DELTA002`) says the opposite and is replaced together
with the first new flag. The `resolve…CodecId()` functions lose their unused `fileMinor` parameter.

**Defaults do not change:** Delta002 with batch LZ4, level 6. Switching the default to `delta_sparse` later would not
change the format and could be done in a 1.6.x patch release.

Names of the new codecs everywhere: row codec `delta_sparse`, file codec `packet_zstd_batch`.

### 6.2 Row codec Delta003 (F4 and F6)

Format: FORMAT.md section 7. The brief describes a bitmap of idle columns per packet. A writer knows that bitmap only at the end of a packet, but rows are written immediately in
the uncompressed packet mode, which is exactly where the feature pays. Delta003 therefore starts every packet with all columns idle and *activates* a column in the first row in
which it changes.

**Buffering, crashes, stream mode.**

- Nobody buffers a packet. Work per row is O(columns), plus the bytes of changed strings. The file codecs and `flush()` do not change.
- A crash loses exactly what it loses with Delta002. `bcsvRepair` still salvages the complete rows of a cut packet: it walks row lengths and does not need to know the row codec.
- A stream file never resets the codec. A column that was active once stays active. The dictionary limits are therefore limits for the whole codec: 65,536 entries and 4 MiB of text,
  and per column 4096 entries and 64 KiB. They are part of the format. The limit for the whole codec changed no result in the measurements below.

**Size against Delta002.** Measured with a prototype encoder that gives the same bytes as a second one written from FORMAT.md:

| Data | Uncompressed | LZ4 HC |
|---|---|---|
| Recordings with 680, 428, 114 columns | −24.7, −14.3, −33.1 % | −6.4, −1.0, −2.8 % |
| Recordings with 64, 29, 18 columns | −1.5, 0.0, −6.7 % | 0.0, 0.0, −0.7 % |
| Profiles `event_log`, `financial_orders`, `iot_fleet` (repeated strings) | −77.6, −45.5, −35.0 % | −67.7, −10.6, −4.6 % |
| The other 12 profiles | −8.0 to 0.0 % | −30 to +0.4 % |
| 2 × DOUBLE, 4 × INT16 or 8 × BOOL, all changing | 0.0 % | – |

A row head is never larger than in Delta002. A row can still be larger: by 2–4 bytes, once per packet, for each column that becomes active (plus 1–3 bytes for their number), and by one byte for a new string of 8192 bytes or more.

**Not measured: speed.** Expectation: decoding gets faster with idle columns; encoding costs one compare per idle column, as in Delta002.

**Code structure.**

- One implementation for both layouts; Delta002 has two. Cells are addressed as base pointer plus offset. For `RowStatic` the offsets of the tuple elements are computed once in
  `setup()`; a small private accessor hides where strings and bools are stored.
- The decoder does not touch idle cells; like Delta002 for strings, it needs the same `Row` object for every row of a packet.
- Dictionary text lies in one buffer and entries are offsets into it, not pointers or `string_view`s: `RowCodecDispatch` copies codec objects.
- `delta_primitives.h` holds the arithmetic used by both Delta002 classes and Delta003. If moving it slows Delta002 (gate B1), Delta002 stays untouched and Delta003 gets its own copy.

### 6.3 File codec with zstd (F5)

The batch codec keeps its threads, buffers and packet framing. It calls the compressor once per packet, so the algorithm is a run-time value and not a template parameter; the
class exists once.

```cpp
class BlockCodec {                                                       // block_codec.hpp
public:
    void init(BlockAlgorithm algorithm, int level);                      // LZ4 or ZSTD; throws if not in this build
    void compress(std::span<const std::byte> raw, ByteBuffer& out);
    static void     decompress(BlockAlgorithm, std::span<const std::byte> stored, std::span<std::byte> raw);   // fills raw exactly
    static uint64_t maxExpanded(BlockAlgorithm, uint64_t stored_size);   // zstd: (stored_size / 4 + 1) * 128 KiB
};
```

- Both callers check `raw_size` against the packet limit and `maxExpanded()` before they allocate. zstd has such a limit too: a block gives at most 128 KiB and takes at least 4 bytes.
- zstd is decompressed in one call into the buffer of known size, so the window size in a hostile frame allocates nothing. The block must be exactly one frame that states its content size.
- `compression_level` 1–9 is the zstd level.

**Build.** CMake option `BCSV_ENABLE_ZSTD`, default ON like `BCSV_ENABLE_BATCH_CODEC`, which it needs. All shipped artifacts use ON.
Embedded builds switch it OFF; such a build refuses a zstd file with
`file uses zstd packets, but this build has no zstd support (BCSV_ENABLE_ZSTD)`.

**Sources** are vendored like LZ4 and xxHash: `include/zstd-1.6.0/` holds `zstd.c` (one generated file, without dictionary
builder and threads), `zstd.h`, `zstd_errors.h` and `LICENSE`. `sync_headers.py` copies them, so the sdist builds offline.
`scripts/vendor_zstd.sh` downloads the release, checks its SHA-256 and generates the file; nobody edits it by hand.
Compile it with hidden visibility and empty `ZSTDLIB_VISIBLE` and `ZSTDERRORLIB_VISIBLE`, so that it cannot clash with
the zstd inside PyArrow. There is no search for a system zstd. Cost, measured: 1.96 MB source (0.43 MB compressed), 17 s
compile time, 0.74 MB per native library.

On one recorded 8 MiB packet: level 1 ratio 2.01 at 434 MB/s, level 3 ratio 2.19 at 189 MB/s, level 6 ratio 2.35 at
68 MB/s; decompression 0.6–1.0 GB/s. So the general default 6 is slow for zstd; gate B6 of the plan chooses the recommended level.

Known limit: an ungated old `bcsvRepair` (≤ 1.5.25) drops the last packet of a zstd file, because it verifies that packet as
LZ4 (tested). A file with one packet loses all rows. LZ4 files are not affected.

### 6.4 Small float types (F7)

| `ColumnType` | Value | C++ type | Format | Stored like |
|---|---|---|---|---|
| `FLOAT16` | 12 | `bcsv::float16` | IEEE 754 binary16 | UINT16 |
| `FLOAT8_E4M3` | 13 | `bcsv::float8_e4m3` | OCP E4M3: no infinity, NaN = 0x7F/0xFF, max 448 | UINT8 |
| `FLOAT8_E5M2` | 14 | `bcsv::float8_e5m2` | OCP E5M2: IEEE-like, with infinity, max 57344 | UINT8 |

**Every codec stores a small float exactly like the unsigned integer of the same size** (`storageType(type)`): same
group, same slot order, same delta. That needs no new arithmetic in any codec and keeps every bit pattern by construction.

Conversion from `float`: round to nearest even. Overflow gives infinity, or NaN for E4M3, which has none.
Conversion to `float` is exact. Text: written as the shortest `float`, parsed as `double`, then rounded.

First step of this work: `visitColumnType(type, fn)` in `definitions.h` calls `fn.template operator()<T>()`. Convert the
existing 12-case switches whose cases do the same, so that a new type is added in one place instead of about 40.

### 6.5 CSV cells (F8)

```cpp
enum class CellStatus : uint8_t { OK, EMPTY, INEXACT, OUT_OF_RANGE, INVALID };
template<typename T> CellStatus parseCell(std::string_view cell, char decimalSeparator, T& out, std::string& scratch);
```

One rule set for library and tools: spaces around non-string cells are ignored; quoted numbers are unquoted; bools are
`1`, `0`, `true`, `false` in any case; an empty cell gives the default value and is no error. `CsvReader` counts every
status except OK, EMPTY and INEXACT as a parse error and stores the default, as today. `csv2bcsv` maps INEXACT and
OUT_OF_RANGE to its own clamp/tolerance policy; that policy stays in the tool.

## 7. Public API

### 7.1 One naming scheme

| Purpose | C++ | C API | pybcsv | C# and Unity |
|---|---|---|---|---|
| User pairs of header and footer | `reader.metadata()` | `bcsv_reader_copy_metadata` | `reader.metadata()` | `reader.Metadata` |
| All header / footer pairs | `headerMetadata()`, `footerMetadata()` | `…_copy_header_metadata`, `…_copy_footer_metadata` | `header_metadata()`, `footer_metadata()` | `HeaderMetadata`, `FooterMetadata` |
| Footer usable? | `hasFooter()` | `bcsv_reader_has_footer` | `has_footer()` | `HasFooter` |
| Column attributes, read | `metadata.column(i, "unit")` | key `bcsv.col.<i>.unit` | `reader.column_metadata()` | `metadata.TryGetColumn(i, "unit", out v)` |
| Set before open | `writer.setMetadata(m)` | `bcsv_writer_set_metadata` | `writer.open(…, metadata=, column_metadata=)` | `writer.SetMetadata(m)` |
| Set before close | `writer.setFooterMetadata(m)` | `bcsv_writer_set_footer_metadata` | `writer.set_footer_metadata(d)` | `writer.SetFooterMetadata(m)` |
| Copy header metadata, also unknown keys; optional list of source columns | `writer.setMetadata(m.selectColumns(c))` | `bcsv_metadata_select_columns`, then set | `writer.open(…, metadata_from=reader, metadata_columns=)` | `writer.CopyMetadata(reader, columns)` |
| Fixed creation time (0 = unknown) | `writer.setCreationTime(t)` | `bcsv_writer_set_creation_time` | `writer.open(…, creation_time=)` | `writer.SetCreationTime(t)` |
| Sparse delta writer | `WriterDeltaSparse<L>` | `bcsv_writer_create_ex(layout, "delta_sparse")` | `row_codec="delta_sparse"` | `rowCodec: "delta_sparse"` |
| Copy under a new header | `rewriteFile(in, out, options)` | `bcsv_file_rewrite` | `pybcsv.rewrite_file(…)` | `BcsvFile.Rewrite(…)` |
| Parse errors in CSV | `parseErrorCount()` (exists) | `bcsv_csv_reader_parse_error_count` | `parse_error_count()` | `ParseErrorCount` |
| Header size | `fileHeader().headerSize()` | – | – | – |

`bcsv_writer_create_ex()` takes the row codec by name (`flat`, `zoh`, `delta`, `delta_sparse`) and rejects unknown names. The three older constructors stay. C# passes its string through instead of
mapping it, so the names exist once.

Setters called in the wrong state (metadata after `open()`, footer metadata in stream mode) are logic errors and throw (ADR-001).

### 7.2 C++

```cpp
struct Json { std::string text; };
using MetadataValue = std::variant<std::monostate, bool, int64_t, uint64_t, double, std::string, Json, std::vector<std::byte>>;
                                                        // variant index == wire type code
class Metadata {                                        // sorted std::vector<std::pair<std::string, MetadataValue>>
public:
    void                 set(std::string key, MetadataValue value);          // throws std::invalid_argument
    bool                 erase(std::string_view key);
    const MetadataValue* find(std::string_view key) const noexcept;
    void                 setColumn(size_t column, std::string_view attribute, MetadataValue value);
    const MetadataValue* column(size_t column, std::string_view attribute) const;
    Metadata             selectColumns(std::span<const size_t> sources) const;   // npos: no source column
    static bool          isReserved(std::string_view key) noexcept;
    size_t size() const; bool empty() const; auto begin() const; auto end() const; auto& operator[](size_t) const;
    void                 encode(ByteBuffer& payload) const;
    static Metadata      decode(std::span<const std::byte> payload);
};
```

### 7.3 C API

A metadata handle is an independent object (`HandleKind::Metadata`). **Every `bcsv_metadata_t` belongs to the caller** and is freed with `bcsv_metadata_destroy`. The reader functions
are called `…_copy_…` because of that; `bcsv_reader_layout()` and `bcsv_reader_row()` return borrowed handles. Setters on a writer copy. Getters take an index; `bcsv_metadata_find()` turns a key into one.

```c
bcsv_metadata_t  bcsv_metadata_create(void);
void             bcsv_metadata_destroy(bcsv_metadata_t);
size_t           bcsv_metadata_count(const_bcsv_metadata_t);
size_t           bcsv_metadata_find(const_bcsv_metadata_t, const char* key, size_t key_len);        // SIZE_MAX: absent
const char*      bcsv_metadata_key(const_bcsv_metadata_t, size_t index, size_t* len);
bcsv_meta_type_t bcsv_metadata_type(const_bcsv_metadata_t, size_t index);
bool             bcsv_metadata_get_bool|int64|uint64|double(const_bcsv_metadata_t, size_t index, T* out); // exact type
const void*      bcsv_metadata_get_data(const_bcsv_metadata_t, size_t index, size_t* len);          // STRING, JSON, BYTES
bool             bcsv_metadata_set_null|bool|int64|uint64|double(bcsv_metadata_t, const char* key, size_t key_len, T value);
bool             bcsv_metadata_set_data(bcsv_metadata_t, const char* key, size_t key_len, bcsv_meta_type_t, const void*, size_t len);
bool             bcsv_metadata_remove(bcsv_metadata_t, const char* key, size_t key_len);
bool             bcsv_metadata_select_columns(bcsv_metadata_t, const size_t* sources, size_t count);   // in place; SIZE_MAX: none
```

Small floats: `float bcsv_row_get_float16(row, col)`, `void bcsv_row_set_float16(row, col, float)`, and the same pair
`…_float8`, where the type of the column decides between E4M3 and E5M2 (say so in the header); each has its `try_get` twin. They convert natively, so no binding needs a half type.
`bcsv_row_get_double` widens them too. Columnar buffers and array calls hold the raw 16- or 8-bit patterns.

### 7.4 pybcsv

Metadata is a plain `dict`. Mapping: `None`, `bool`, `int` (INT64, or UINT64 above 2^63−1), `float`, `str`, `bytes`;
`dict` and `list` become JSON and are returned parsed. `write_columns`, `write_from_arrow` and the Parquet converters take `metadata=` too.

- `column_metadata` is `{column name or index: {attribute: value}}`.
- Cell reads check index and type explicitly in every build and raise instead of returning 0 (ADR-006).
- FP16 maps to `numpy.float16` and Arrow `halffloat`; FP8 is returned as `float32`, which is exact.
- Dictionary output for Arrow: `read_to_arrow(…, dictionary=True)` calls pyarrow's `dictionary_encode()`. Wire ids stay inside the codec.

F3: `parquet_to_bcsv` writes `source_nullable` to the header and `nulls_filled` to the footer. `bcsv_to_parquet(restore_nulls=True)`
first counts the NaNs of each such column. It restores nulls only if `null_policy` was `nan` and the counts are equal; otherwise it raises and names the column.

### 7.5 C# and Unity

- `BcsvMetadata` is a managed dictionary (`object this[string]`, `TryGet<T>`, `SetColumn`, `TryGetColumn<T>`, enumeration).
  It is copied from native memory once, so no metadata handle outlives a call. JSON values use a small struct `BcsvJson { string Text }`.
- `ReadNext()`, `foreach` and `ReadBatch()` on `BcsvReader`, `BcsvCsvReader` and `BcsvSampler` throw `BcsvException` with the native
  text if a row cannot be read. `false`, end of loop and `null` mean end of data only.
- Close the known differences: `RowDataSize`, `ColumnCountByType` and the null-layout check exist in both trees; empty `KNOWN_DIVERGENCE`.
- `BcsvRecorder` gets optional metadata; `BcsvPlayer` and the samples handle the exception.

## 8. Tools and conversion

`rewriteFile()` (F9 fast path):

```cpp
struct RewriteOptions { std::optional<Metadata> header_metadata, footer_metadata;   // empty optional: keep
                        bool salvage = false; };                                    // accept a file without a valid footer
RewriteReport rewriteFile(const std::filesystem::path& in, const std::filesystem::path& out, const RewriteOptions&);
```

1. Read the header (1.5 or 1.6; bits 5–15 of a 1.5 file are already cleared). Packet files: read the footer; if it is missing or damaged, refuse unless `salvage`, then use `scanPackets()`.
   Stream files never have a footer: no `salvage` needed.
2. Write a header with the current version, the old creation time, flags, level and packet size, and the metadata.
3. Copy the bytes from `headerSize()` to the end of the last packet in 1 MiB pieces, hashing them. Stream files: copy to the end of the file, a cut last row included.
4. Write a footer whose offsets are shifted by the difference of the two header sizes. Packets contain no file offsets, so nothing else changes.
5. Read the output back: header, footer, row count, and hash of the copied region must match. For stream files the report says that the row count is unknown.

Memory use is the copy buffer plus the index. The output is a different path. In-place use is the caller's temp file and rename.

`bcsvConvert IN OUT | --in-place`: uses `rewriteFile()` unless `--row-codec`, `--file-codec`, `--compression-level` or
`--block-size` asks for a change; then it reads and writes rows (`withWriter`) and compares all values afterwards. Options:
`--metadata key=value` (STRING), `--metadata-json key=text` (JSON), the same two with `--footer-`, `--remove-metadata key`,
`--salvage`, `--overwrite`. Running it without changes on a file of the same version gives identical bytes.

A legacy `.meta.json` is imported by `pybcsv.import_companion(bcsv_path)` and the console script `bcsv-import-companion`: only
pybcsv ever wrote that file, and Python has a JSON parser. Mapping: `key_value_metadata.*` → user keys; `source_path`,
`source_sha256` → `bcsv.provenance.*`; `bcsv_sha256`, `bcsv_bytes`, `bcsv_rows` are verified, then dropped.

| Tool | Change |
|---|---|
| `bcsvHeader` | Version, header shape and sizes with `-v`; `-m` prints metadata and column attributes |
| `bcsvRepair` | `headerSize()`; copies the header unchanged; keeps footer metadata when the old footer is readable, else warns |
| `bcsvValidate`, `bcsvCompare` | Report sections; compare metadata with `--metadata` |
| `bcsvCast` | Copies all metadata (columns keep their index) |
| `bcsvSampler` | Copies metadata with `selectColumns()`; drops `nulls_filled` because rows are dropped |
| `csv2bcsv` | `--metadata`, `--metadata-json`; `csv_cell.h` |
| `bcsv2csv`, `bcsvHead`, `bcsvTail` | New column types only |

`writeViaTemp()` moves from `bcsvCast` to `cli_common.h`.

## 9. Invariants

1. **Gate first.** Nothing after byte 23 is interpreted before the version check. No caller reads a header except through `FileHeader::readFromBinary()`.
2. **A 1.6 header is a valid 1.5 header** (as long as 3.2 stays). The 1.5 size formula applied to it gives the offset of the first packet. CI runs 1.5.25 and 1.5.26 tools against 1.6 files to prove it.
3. **No metadata, no cost.** Without metadata and new column types the file is never larger than the 1.5 file, and packets, footer and per-row work are unchanged.
4. **Old flags, old codecs.** A flag combination valid in 1.5 means the same codec and bytes in 1.6. Delta002, ZoH001 and Flat001 output stays identical.
5. **Check before allocating.** Every size from a file is compared with its limit and with the bytes really present before memory is requested. Data that expands while it is decoded (keys, dictionary) is counted, and has a limit too.
6. **Writer: a row that failed poisons the packet.** `writeRow()` sets `write_poisoned_` before `serialize()` and clears it after the file codec has taken the row. So every exception in between leaves
   the writer poisoned, whatever the codec did to its state. Setters reject bad metadata at once; `close()` cannot fail because of it.
7. **Reader: a row that failed invalidates the packet.** After an exception from a row, each further `readNext()` in that packet throws again, until a packet starts and the codec is reset.
   Flat001 has no state and is exempt. `deserializeCachedRow()` sets `cached_decode_pos_ = SIZE_MAX` before it decodes and restores it on success.
   1.5.26 continues instead and delivers wrong values (tested: one damaged row in a stream file, then 27007 instead of 36007).
8. **Rows are written as they come.** No codec may need a whole packet before it can write a row. Work per row is O(columns).
9. **Packets are independent.** All row codec state, including active sets and dictionaries, resets at a packet boundary.
10. **Decoders do not read metadata.** A hint may only influence which valid encoding an encoder picks, so no hint can make a file unreadable.
11. **One owner.** `FileHeader` owns header metadata and header size; `FileFooter` owns the footer section; the caller owns C handles.
12. **Same bytes from every binding** for the same input, creation time and LZ4 version. Compressed bytes may differ between LZ4 versions.
13. **The format freezes at rc.1.** `docs/FORMAT.md` must be final and tested by then. Files of rc builds are still declared unsupported.
14. **`VERSION.txt` is 1.6.0 before the first format change lands.** Otherwise development files are stamped 1.5.x and 1.5 readers accept them.
15. **`docs/FORMAT.md` and the code change together.** Its examples are tests. A rule that is only in the code is a defect of the document.

## 10. Budget and input for the plan

Net production lines, without tests (estimates; removed lines counted). If a package needs 50 % more, stop and report instead of growing it.

| Feature | Core | Bindings | Tools, build | Net |
|---|---|---|---|---|
| F10 | `section.h` 130, header −30 | – | – | +100 |
| F1 + F2 | metadata 360, footer/reader/writer 150 | C 250, Python 180, C# −280 | 110 | +770 |
| F3 | – | Python 90, companion −170 | – | −80 |
| F4 + F6 | codec 600, primitives moved −100, dispatch −60 | 30 | 10 | +480 |
| F5 | `block_codec` 110, batch codec and scan 20 | 20 | CMake/CI 80 | +230 |
| F7 | `small_float` 110, `visitColumnType` −100, sites 150 | 200 | 80 | +440 |
| F8 | `csv_cell` 150, reader −170 | C# 80, Python 40 | −90 | +10 |
| F9 | `file_rewrite` 180 | 60 | `bcsvConvert` 260 | +500 |
| **Total** | | | | **about +2450** |

Constraints for the packages in [PLAN.md](PLAN.md):

- F4 and F6 are one codec and are built one after the other. Both must land before rc.1.
- The poison rule of invariant 6 touches `writer.hpp` before Delta003 exists. It has no format effect and belongs to the early packages.
- Invariant 7 changes `reader.hpp` and is a defect of 1.5.26 as well.
- The version text for a static-layout reader is **not** achievable for sectioned files; test for a clean refusal there.
- Without metadata and without new column types, no file is larger than with 1.5.26 as long as the row codec is the same.
- `Reader::open()` gets about 1–4 µs slower because it now verifies the footer. The open-time gate must allow for that.

Tests beyond the brief and the plan: old readers and repair tools on random sections that start and end with whitespace bytes, and
with K > 1; Delta003 with a flush after every row, backward direct access, a row rejected for its length, a dictionary exactly at both
limits, and a long stream file; random row data decoded under ASan; `rewriteFile()` on every golden file, and twice in a row with equal bytes.

## 11. Differences from the brief

| Brief | Here | Reason |
|---|---|---|
| Do not compress the schema; metadata after the name block | F10; sections inside the name block | Owner decision; container see 3.2 |
| `readFromBinary` stays structure-only | Contains the gate | Removes the bypass instead of documenting it |
| Section has `section_version` | New `id` for a new payload | One number, not two |
| I8…U64, F32, F64 value types | INT64, UINT64, DOUBLE, shortest bytes | Same size on disk, fewer types in five APIs |
| Unknown value types are skippable | Rejected | Cannot occur in a file the gate accepts |
| 1 MiB metadata cap | 32 MiB, counted after expansion | Raising it later would break Rule C; a cap on the stored size alone does not stop bombs |
| "Codecs honour hints where safe" (F2) | Hints are stored; no codec uses them in rc.1 | No measured gain yet; can come in a patch release |
| Unknown flag bits are ignored (1.5 behaviour) | Rejected in 1.6 files | Within a minor they can only be damage |
| Per-packet idle bitmap (E1) | Activation list | Works without buffering a packet (6.2) |
| zstd is an optional external dependency | Vendored, ON by default | Files stay exchangeable between all packages; offline sdist |
| E1 and E4 as separate features | One codec | Avoids four codec combinations |
| Dictionary also for numbers | Strings only | Delta codes already cover repeated numbers; no measurement asks for more |
| Zero-copy Arrow dictionaries | pyarrow encodes after reading | Keeps wire ids inside the codec |
| `bcsvConvert --from-companion`, `--metadata @json` | Import in pybcsv; JSON value as opaque text | No JSON parser in C++ |

## 12. Open decisions for the owner

1. **Container of the header sections: carriers or a new file magic** (3.2, ADR-0008). Carriers keep the version text in 1.5 readers; a new magic makes old repair tools harmless. The review recommends the new magic.
2. **Gate in 1.5.x.** With carriers, a 1.5 program with `Reader<LayoutStatic<…>>` reports "Column count mismatch" for a sectioned file. With a new magic, every 1.5 reader reports "Invalid magic number".
   A small change in a 1.5.x patch gives the version text in both cases from that patch on: check version (and the new magic, if chosen) before anything else in the header.
   *Recommendation: put it into 1.5.27 if that is still possible.* It needs the answer to 1 only if the new magic is chosen.

Decided: FP8 ships with both types. zstd is in every shipped artifact. Defaults stay Delta002 with batch LZ4.

## 13. Scope risk

| Item | Size | Risk | Justification | Comment |
|---|---|---|---|---|
| F1 metadata | large | medium: five surfaces at once | strong: three consumers | The core of the release |
| F2 attributes | small | low | good for `unit`/`description` | Hints ship as data only |
| F3 nullability | small | low | one requester, not blocking | Cheap after F1 |
| F4 idle columns | large: about 600 lines with F6 | medium: new hot path, speed unmeasured | good for uncompressed packets, small with LZ4 (0–6 %) | |
| F5 zstd | small code, 2 MB vendored source | medium: every native build changes | good: 3–15 % smaller than LZ4 HC (ToDo.md, levels 1–9) | The thread code stays shared |
| F6 dictionary | small on top of F4 | low | strong for categorical strings | Generalisation to numbers is not justified |
| F7 small floats | medium, touches about 40 places and all bindings | medium | **weak**: no consumer; not a size gain (ToDo.md, E9) | Kept by the owner. Adding a type later would need another minor |
| F8 CSV, strictness, C# exceptions | medium | medium: behaviour changes for callers | good: removes a duplicate parser | Needs clear release notes |
| F9 conversion | medium | low: packets are not touched | good | |
| F10 compressed schema | small | low after the old-reader tests | weak in size: about 1.3 KB per file | Shares all code with F1 |
