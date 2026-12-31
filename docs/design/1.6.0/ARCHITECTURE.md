# BCSV 1.6.0 — Architecture

Status: proposed, before implementation. Scope: F1–F9 of
[`DevelopmentTask_1.6.0.md`](../../../DevelopmentTask_1.6.0.md) plus **F10** (owner decision: column
names and types are compressed too, with the same mechanism as the metadata).
Reasons and rejected alternatives are in ADR [0008](../../adr/0008-file-magic-and-header-sections.md)–[0016](../../adr/0016-reading-files-of-1-0-to-1-2.md).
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
F8 moves cell parsing into one file. F9 converts files in both directions, mostly by copying packets unchanged under a new header.
**section**, **slot**, **key row** and `vle` are defined in FORMAT.md.

### 1.1 Compatibility contract (owner decision)

| # | Requirement | Where it is tested |
|---|---|---|
| K1 | A 1.5.x program never reads a 1.6.x file. 1.5.27 and later say `Incompatible file version: 1.6 (Expected: 1.5 or earlier)`, for static layouts too | `tests/compat/`: programs of 1.5.27 on 1.6 files of every kind |
| K2 | 1.5.26 and older refuse with `Invalid magic number in BCSV header` (1.5.0 to 1.5.13: a generic text). **Accepted**: released programs cannot be changed. Their `bcsvRepair` refuses too and leaves the file unchanged | `tests/compat/`: 1.5.26 reader, 1.5.25 `bcsvRepair` |
| K3 | Every later 1.x file starts with `BCS1` and has creation time and version at the same offsets (FORMAT.md 2.1), so that K1 also holds for 1.7 and later | `version_gate_test.cpp`: a file with a higher minor and otherwise random bytes after the header |
| K4 | 1.6 programs read every file that a 1.2 to 1.6 release wrote, in all bindings and tools. Files of 1.0 and 1.1 are refused with a clear message (owner: none exist) | `tests/golden_compat_test.cpp` with the corpus extended to 1.0–1.4 |
| K5 | A 1.6 file can be converted into a file that 1.5 programs read, only on explicit request (section 8.2) | `tests/compat/`: 1.5.26 and 1.5.0 read the result, values compared |
| K6 | Writers never write a 1.5 file. There is no option for it in any writer | `static_assert` next to the magic; no writer API takes a version |

**K4:** 1.5.26 reads files of 1.3.0, 1.4.0 and 1.4.3 but refuses those of 1.2.0, whose header differs. Section 3.3 has the solution.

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
| `include/bcsv/small_float.h` | `SmallFloat<Storage, MANTISSA_BITS, HAS_INFINITY>` and its three aliases | – |
| `include/bcsv/csv_cell.h` | `parseCell<T>()`: the only text-to-value conversion for CSV | `std_charconv_compat.h` |
| `include/bcsv/file_convert.h` | `convertFile()`: upgrade, downgrade, codec change, metadata change. The only code that can write a 1.5 header | `FileHeader`, `FileFooter`, `scanPackets()`, `Reader`, `Writer` |
| `include/bcsv/codec_names.h` | The names of the codecs and their flags, for `convertFile()`, tools and bindings | `definitions.h` |
| `include/bcsv/legacy_1x.h` | Parse the short header of release 1.2 and recognise files of 1.0/1.1 to refuse them. Read-only; nothing else knows these layouts | – |
| `src/tools/bcsvConvert.cpp` | CLI for `convertFile()` | `cli_app.h` |
| `python/pybcsv/companion.py` | Import a legacy `.meta.json` into a file. The only code left that knows that format | `convert_file()` |

Changed files:

| File | Change |
|---|---|
| `definitions.h` | Flags, `ColumnType` values, codec ids; `isFooterMagic()`; `visitColumnType(type, fn)`; codec comment recipes |
| `file_header.h/.hpp` | New magic; version gate inside `readFromBinary()`; one schema parser on a memory span; `headerSize()`; owns the header `Metadata` |
| `file_footer.h` | `BID2`; keeps the encoded metadata section |
| `reader.h/.hpp` | Gate moves out to `FileHeader`; `file_footer_` and its reading move from `ReaderDirectAccess` to `Reader`; three metadata getters |
| `writer.h/.hpp` | Metadata and creation-time setters; passes the footer section to `finalize()`; `visitWriter(layout, RowCodecId, fn)`, moved from `withWriter()` in `cli_common.h` |
| `codec_file/file_codec_*.h`, `file_codec_dispatch.h` | `finalize(os, rows, footerSection = {})`; `isFooterMagic()` |
| `codec_file/file_codec_packet_lz4_batch001.h` → `file_codec_packet_batch001.h` | Uses `BlockCodec`, also in the static `scanPacket()`; the old class name stays as an alias |
| `codec_file/packet_scan.h` | Passes the block algorithm to `scanPacket()`; `detail::missingFileCodec()` covers zstd |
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
    static SectionHead parse(std::span<const std::byte, SIZE> head, SectionId expected,
                             uint64_t max_raw_size, uint64_t available);
    size_t bodySize() const { return size_t(stored_size) + 8; }
};
void encodeSection(SectionId id, std::span<const std::byte> raw, ByteBuffer& out);                    // appends
void decodeSection(std::span<const std::byte> section, const SectionHead& head, ByteBuffer& raw);     // checksum, decompress
ByteBuffer readSection(std::istream&, SectionId expected, uint64_t max_raw_size, uint64_t available); // as it is stored
ByteBuffer decodeSection(std::span<const std::byte> section, SectionId id);                           // the payload of that
```

- `parse()` makes all checks that need no payload. `readSection()` reads 12 bytes, calls `parse()`, and only
  then allocates and reads `bodySize()` bytes. It is the one reader for schema, header metadata and footer metadata.
- `max_raw_size` is the limit of FORMAT.md section 4. The caller passes it, because the one for SCHEMA depends on the column count.
- `available` is the number of bytes that really follow the head in the file. The header reader compares the declared size of the names with it before it allocates (up to 16 MiB).
- Compression is `LZ4_compress_default`: deterministic for one LZ4 version, and without the 256 KB state of LZ4 HC, which matters on small targets.
- Errors: `std::runtime_error("Invalid SCHEMA section: <reason>")` or `… METADATA …`. A damaged section in the header fails `open()`.
- An unknown id is an error, not something to skip. A changed payload gets a new id; there is no version field.

### 3.2 Header reading and writing

A 1.6 file starts with `BCS1` (`BCSV_MAGIC_1_6` = 0x31534342). The header is the 24 fixed bytes, the schema as plain block or as section, the metadata section if there is one, and a checksum of all of it. The column
count always means the columns. Tested with the magic changed in a real file: the readers of 1.5.0, 1.5.13, 1.5.17, 1.5.25 and 1.5.26 and `bcsvRepair` of 1.5.13, 1.5.25 and 1.5.26 refuse it, and the file stays unchanged.

```cpp
class FileHeader {
    template<LayoutConcept L> void readFromBinary(std::istream&, L& layout, bool ignoreDamage = false);  // gate and flag check included
    template<LayoutConcept L> void writeToBinary(std::ostream&, const L& layout);   // always BCS1 and the version of this library
    size_t          headerSize() const;      // offset of the first packet; valid after read or write
    const Metadata& metadata() const;
    void            setMetadata(Metadata);
};
struct IncompatibleVersionError : std::runtime_error { … };
```

- `readFromBinary()` makes the checks of FORMAT.md 2.1 in that order, then `validateFlags()`, then reads and parses the rest. The gate sits here so that no caller can bypass it. `Reader` prefixes
  the text with `Error: ` as today, so the message stays identical.
- Magic and version must fit together (`BCS1` from minor 6, `BCSV` up to minor 5); anything else is damage. The magic and the version bump therefore land in the same commit, with
  `static_assert(version::MINOR >= 6)` next to the magic. That also stops a merge from the 1.5 line that would reset the version.
- **Header checksum.** One flipped bit in the type of a column gave wrong values without an error. So the header ends with an xxh32 (found by the review of 2.1). The reader takes all
  bytes by their sizes, checks it, and only then parses the content. It costs 4 bytes per file, also in stream files. `ignoreDamage` is for `bcsvRepair --ignore-header-checksum`.
- The schema block is parsed by one function on a memory span that returns types and names. `Layout` then calls `setColumns()`; `LayoutStatic` compares count and types and calls `setColumnNames()`.
- `writeToBinary()` uses the SCHEMA section only if it is smaller. Gain of F10 on 1226 recording headers: 2.55 MB → 0.88 MB; median file 2740 → 1022 bytes.

### 3.3 Files of the releases 1.0 to 1.4 (K4)

Format: FORMAT.md appendix A. Files of 1.3 and 1.4 need nothing.

- **1.2:** only the header differs. `readFromBinary()` recognises the short header, lets `legacy_1x.h` parse it, and fills the fields of the 24-byte header in memory. Packets, rows and footer use the codecs of today. Tested: with a
  rewritten header, 1.5.26 reads real 1.2.0 files (packet LZ4, with and without ZoH) with equal values.
- **1.0 and 1.1:** refused with a text that names these releases. Their headers have 16-bit type codes, so the layout of 1.2 does not fit them.
- The version bytes of these files are not reliable (FORMAT.md appendix A), so the layout is recognised by structure.
- Everything is in `legacy_1x.h`, about 60 lines. Removing it means deleting the file and one branch in `readFromBinary()`.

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
| `bcsv.provenance.source_path`, `.source_sha256`, `.converter`, `.null_policy` | STRING | Written by converters (F3, F9) |

**Copying.** A program must be able to copy keys that it does not know, for example those of a newer patch release. So copying never goes through `set()`: a `Metadata` object is
copied as a whole, and `selectColumns(sources)` returns a copy in which output column k has the attributes, known or not, of source column `sources[k]`. Every binding has a call that uses these two (7.1).

**Hints are stored in rc.1 but no codec uses them** (invariant 10). A later patch release can add that, with a benchmark that shows the gain.

`parquet_to_bcsv` refuses a source whose own metadata uses the prefix `bcsv.`; `bcsv_to_parquet` does not export `bcsv.*`.

### 4.3 Header and footer

- **Header metadata** is set before `open()` and written with the schema. It exists in every file mode and survives a crash.
- **Footer metadata** is set any time before `close()`. It needs a footer: with stream mode the setter, or `open()` if it was set before, fails.
- A key may be in one of the two, not in both; the writer refuses a duplicate. If a foreign file has one, the footer wins.
- `metadata()` returns the user pairs of both (no `bcsv.*`). `headerMetadata()` and `footerMetadata()` return everything.
- After `close()` the writer forgets both, so a reused writer does not leak metadata into the next file. A failed `open()` keeps them for the next attempt.
- `open()` checks both again, because the layout can change after the setter, and it completes the header before it touches the file. Attributes belong to column numbers.

## 5. Footer

Format: FORMAT.md section 8.

- `Reader::open()` reads and verifies the whole footer once, before the file codec starts to use the stream. `ReaderDirectAccess` uses that result instead of reading
  it again. Cost, measured on the 1.5.26 code: 1.3 µs for a small file, 3.6 µs with 779 packets; an `open()` takes about 7 µs.
- **A missing or damaged footer does not stop sequential reading:** `open()` succeeds, `hasFooter()` is false and `footerMetadata()` is empty. `hasFooter()` is true only if
  the whole footer is valid. `ReaderDirectAccess::open()` still fails without a valid footer, with its text of today. `bcsvValidate` reports the file as incomplete ("no valid file footer").
- `Reader` drops the packet index after the check; only `ReaderDirectAccess` keeps it.
- `FileFooter` keeps the section bytes and writes them unchanged; repair and rewrite carry footer metadata without decoding it.
- `NO_FILE_INDEX` keeps its 1.5 behaviour, and `bcsvRepair` no longer adds an index to such a file.
- Code that detects the end of the packets compares with `isFooterMagic()`: `file_codec_packet001.h`,
  `file_codec_packet_batch001.h`, `bcsvRepair.cpp`. There is no other place.

## 6. Codecs and types

### 6.1 Flags and codec selection

Bits and combinations: FORMAT.md 2.2. The caller of `Writer::open()` may set `ZSTD_COMPRESS`; `SCHEMA_SECTION`, `HEADER_METADATA` and the row-codec bits come from the writer.

**Validation.** `validateFlags(level, flags)` in `definitions.h` is the only place with these rules.
`FileHeader::readFromBinary()` and `writeToBinary()` call it, so neither side can produce or accept a wrong combination.

- `BCSV` files: never an error, so it is not called for them. Writers up to 1.5.26 stored whatever bits the caller passed (tested: `0xE8` is stored as `0xF8`); 1.5.27 fixes the writer, but the files exist. `readFromBinary()` clears
  bits 5–15 in memory, so no codec sees them and `convertFile()` does not carry them into a 1.6 file, where they would select other codecs.
- `BCS1` files: an unknown bit or an impossible combination throws. Combinations that 1.5 writers do produce stay valid, for example `STREAM_MODE | BATCH_COMPRESS`.
- `Writer::open()` replaces the bits it owns as today; for any other violation it returns `false` with a text.

**Flags select the codec, never the minor version.** A flag combination that is valid in 1.5 selects the same codec in 1.6.
`convertFile()` depends on that: it copies Delta002 packets unchanged between 1.5 and 1.6 files, in both directions. The recipe is in `SKILLS.md`.
The `resolve…CodecId()` functions lose their unused `fileMinor` parameter.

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

**Speed.** Measured by package 2.2 against Delta002: recordings with 114 to 680 columns encode about twice as fast and decode 24–42 % faster; some narrow rows are 1–10 ns slower. Table: `changes/2.2.md`.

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
Embedded builds switch it OFF; such a build refuses to read or write a zstd file with
`zstd packets are not supported by this build (BCSV_ENABLE_ZSTD=OFF)`.

**Sources** are vendored like LZ4 and xxHash: `include/zstd-1.6.0/` holds `zstd.c` (one generated file, without dictionary
builder and threads), `zstd.h`, `zstd_errors.h` and `LICENSE`. `sync_headers.py` copies them, so the sdist builds offline.
`scripts/vendor_zstd.sh` downloads the release, checks its SHA-256 and generates the file; nobody edits it by hand.
Compile it with hidden visibility and empty `ZSTDLIB_VISIBLE` and `ZSTDERRORLIB_VISIBLE`, so that it cannot clash with
the zstd inside PyArrow. There is no search for a system zstd. Cost, measured: 1.96 MB source (0.43 MB compressed), 17 s
compile time, 0.74 MB per native library.

On one recorded 8 MiB packet: level 1 ratio 2.01 at 434 MB/s, level 3 ratio 2.19 at 189 MB/s, level 6 ratio 2.35 at
68 MB/s; decompression 0.6–1.0 GB/s. Gate B6 of the plan compared the levels with LZ4: level 3 is recommended for speed, 6 for size
([INTEROPERABILITY.md](../../INTEROPERABILITY.md), "Compression levels").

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
| Creation time, read | `fileHeader().getCreationTime()` | `bcsv_reader_creation_time` | `reader.creation_time()` | `reader.CreationTime` |
| Sparse delta writer | `WriterDeltaSparse<L>` | `bcsv_writer_create_ex(layout, "delta_sparse")` | `row_codec="delta_sparse"` | `rowCodec: "delta_sparse"` |
| Convert a file (section 8) | `convertFile(in, out, options)` | `bcsv_convert_file` | `pybcsv.convert_file(…)` | `BcsvFile.Convert(…)` |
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
    Metadata             selectColumns(std::span<const size_t> sources) const;   // SIZE_MAX: no source column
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
`bcsv_row_get_double` widens them too. Columnar buffers and the visitor hold the raw 16- or 8-bit patterns.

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

### 8.1 `convertFile()`

```cpp
enum class FormatTarget { V1_6, V1_5 };
struct ConvertOptions {
    FormatTarget            target = FormatTarget::V1_6;
    std::string             row_codec, file_codec;                  // by name; empty: keep, if the target can hold it
    std::optional<int>      compression_level, block_size_kb;       // empty: keep
    std::optional<Metadata> header_metadata, footer_metadata;       // empty: keep
    bool                    drop_metadata = false;                  // V1_5 only
    bool                    widen_small_floats = false;             // V1_5 only: FLOAT16 and FLOAT8 become FLOAT
    bool                    salvage = false;                        // accept damage inside the data: convert the rows before it
    bool                    overwrite = false;                      // replace an existing output file
};
struct ConvertReport { uint64_t rows; bool packets_copied; std::vector<std::string> changes; };
ConvertReport convertFile(const std::filesystem::path& in, const std::filesystem::path& out, const ConvertOptions& = {});
```

1. Read the header. Packet files: read the footer; if it is missing or damaged, use `scanPackets()`. Stream files never have a footer; `scanStreamRows()` finds
   their rows. An interrupted recording is converted without an option; damage is refused unless `salvage` (see below).
2. Compare the input with the target and the options. Refuse here, before the output is created, if something cannot be held (8.2).
3. **Copy**, if row codec, file codec, level, packet size and column types stay the same: write the new header with the old creation time; copy the bytes from `headerSize()` to the end of the last packet in 1 MiB
   pieces, hashing them (stream files: to the end of the last complete row); write a footer whose offsets are shifted by the difference of the header sizes. Packets contain no file offsets.
4. **Recode** otherwise: read and write rows with `visitWriter()`. For `V1_5` this makes a temporary 1.6 file with 1.5 codecs next to the output, and step 3 turns it into the final file. So there is one place that writes a
   1.5 header, and `Writer` has no option for it.
5. Read the output back. After a copy, header, footer, row count and the hash of the whole file must match; after recoding, a hash over the values of all rows (as Flat001 bytes).

The output is written to a temporary file next to it, which gets its name, and the permissions of a file that it replaces, after step 5. So a failure leaves neither of them, and an existing output unchanged.

Memory use is a few packets plus the index. The output is a different path; in-place use is the caller's temp file and rename (`overwrite` accepts a temp file that exists). `changes` lists in words what is different, for example `row codec: delta_sparse -> delta`.
Converting a file of the same version without options gives identical bytes.

**Interrupted or damaged** (owner's rule, PLAN.md). Before anything is written, all packets and rows are compared with their checksums, also if they are only copied. A file is an interrupted
recording, and converted without an option, if it has no footer and simply ends: behind its last complete packet or row there is nothing, or only zero bytes, or a packet, row or footer that does not
fit into the file. Everything else is damage and refused without `salvage`: a wrong checksum, also of the last packet or row and with zero bytes behind it; a complete footer that is not valid; more data behind the spot.

- The complete rows of a cut row-framed packet are kept, as the readers do; the copy adds the end marker and the checksum. A cut batch packet has no readable rows. Without any complete row the output has none.
- A damaged size can make the last packet or row look cut. It is damage if a right checksum is found at the end of the file nevertheless, or if a valid packet or row follows. In the last
  row-framed packet of a file without footer, a damaged row length cannot be told from a cut row: the bytes of an end marker can be data.
- In a row-framed packet with zero bytes at the end, a row whose last bytes are part of them is left out, because the zeros may have replaced its end, unless it ends exactly with the file. In ZOH001 zero bytes are repeats
  of the row before and are kept; from 512 on `changes` has a hint.
- A damaged file header (its checksum fails) is always refused: `salvage` is for rows. The output for 1.5 has no header checksum.
- This is decided in `codec_file/file_end.h`, for the readers, `convertFile()` and `bcsvRepair` alike. `walkCutPacket()` in `packet_scan.h` finds the rows of a cut packet for all of them.

### 8.2 Downgrade to a 1.5-compatible file (K5)

`target = V1_5` writes the file of FORMAT.md appendix B. What 1.5 cannot hold:

| Input has | Without a further option | With |
|---|---|---|
| Row codec `delta_sparse`, zstd packets | Recoded to `delta` and to batch LZ4 level 6: all values stay equal, `changes` reports it | `row_codec`, `file_codec` choose another 1.5 codec; a 1.6 codec is an error |
| SCHEMA section | Written as plain schema | – |
| Header or footer metadata, including column attributes | **Refused**, the error lists the keys | `drop_metadata`: left out, `changes` lists the keys |
| FLOAT16 or FLOAT8 columns | **Refused**, the error names the columns | `widen_small_floats`: stored as FLOAT, which is exact |

Nothing is ever left out without an option and a line in the report. A file that already uses 1.5 codecs is copied, not recoded: Delta002, ZoH001 and Flat001 packets are the same bytes in both versions (invariant 4).

The error messages of `convertFile()` are written for `bcsvConvert` users and name the option.

### 8.3 `bcsvConvert` and the bindings

`bcsvConvert IN OUT | --in-place`: `--to 1.6` (default) or `--to 1.5`, `--row-codec`, `--file-codec`, `--compression-level`, `--block-size`, `--metadata key=value` (STRING), `--metadata-json key=text` (JSON), the same
two with `--footer-`, `--remove-metadata key`, `--drop-metadata`, `--widen-floats`, `--salvage`, `--overwrite`. It prints the report.

pybcsv: `convert_file(src, dst, *, to="1.6", row_codec=None, file_codec=None, metadata=None, drop_metadata=False, widen_small_floats=False, salvage=False)` returns the report as a `dict`. The C function takes a struct
`bcsv_convert_options_t` whose first field is its size, so that later patch releases can add fields.

A legacy `.meta.json` is imported by `pybcsv.import_companion(bcsv_path)` and the console script `bcsv-import-companion`: only
pybcsv ever wrote that file, and Python has a JSON parser. Mapping: `key_value_metadata.*` → user keys; `source_path`,
`source_sha256` → `bcsv.provenance.*`; `bcsv_sha256`, `bcsv_bytes`, `bcsv_rows` are verified, then dropped.

### 8.4 Other tools

| Tool | Change |
|---|---|
| `bcsvHeader` | File version, magic and section sizes with `-v`; `-m` prints metadata and column attributes |
| `bcsvRepair` | `headerSize()`; copies the header unchanged; keeps footer metadata if its section is intact, else warns. Refuses in place without `--backup` if rows may be lost, and a header that the footer contradicts. `--ignore-header-checksum` saves the rows behind a damaged header into a new file. Refuses 1.0/1.1 files and points to `bcsvConvert --salvage` |
| `bcsvValidate`, `bcsvCompare` | Report sections; compare metadata with `--metadata` |
| `bcsvCast` | Copies all metadata (columns keep their index) |
| `bcsvSampler` | Copies metadata with `selectColumns()`; drops `nulls_filled` because rows are dropped |
| `csv2bcsv` | `--metadata`, `--metadata-json`; `csv_cell.h` |
| `bcsv2csv`, `bcsvHead`, `bcsvTail` | New column types only |

`writeViaTemp()` moves from `bcsvCast` to `cli_common.h`.

## 9. Invariants

1. **Gate first.** Nothing after byte 23 is interpreted before the version check. No caller reads a header except through `FileHeader::readFromBinary()`.
2. **The compatibility contract of 1.1 holds.** Released programs of 1.5 run in CI against 1.6 files and against downgraded files. New reads of old files never change how they are written: no code writes 1.0–1.4 formats.
3. **No metadata, no cost.** Without metadata and new column types the file is at most the 4 bytes of the header checksum larger than the 1.5 file, and packets, footer and per-row work are unchanged.
4. **Old flags, old codecs.** A flag combination valid in 1.5 means the same codec and bytes in 1.6. Delta002, ZoH001 and Flat001 output stays identical.
5. **Check before allocating.** Every size from a file is compared with its limit and with the bytes really present before memory is requested. Data that expands while it is decoded (keys, dictionary) is counted, and has a limit too.
6. **Writer: a row that failed poisons the packet** (fixed in 1.5.27, comes with the merge; keep it). `writeRow()` sets `write_poisoned_` before `serialize()` and clears it after the file codec has taken the row. So every exception in between leaves
   the writer poisoned, whatever the codec did to its state. Setters reject bad metadata at once; `close()` cannot fail because of it.
7. **Reader: a row that failed invalidates the packet** (fixed in 1.5.27, comes with the merge; keep it). After an exception from a row, each further `readNext()` in that packet throws again, until a packet starts and the codec is reset.
   Flat001 has no state and is exempt. `deserializeCachedRow()` sets `cached_decode_pos_ = SIZE_MAX` before it decodes and restores it on success.
   1.5.26 continued and delivered wrong values. Delta003 has more state than Delta002, so its tests must cover both rules.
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
| F10 | `section.h` 130, header −60 | – | – | +70 |
| K4: files of 1.2 | `legacy_1x.h` 60, header branch 10 | – | – | +70 |
| F1 + F2 | metadata 360, footer/reader/writer 150 | C 250, Python 180, C# −280 | 110 | +770 |
| F3 | – | Python 90, companion −170 | – | −80 |
| F4 + F6 | codec 600, primitives moved −100, dispatch −60 | 30 | 10 | +480 |
| F5 | `block_codec` 110, batch codec and scan 20 | 20 | CMake/CI 80 | +230 |
| F7 | `small_float` 110, `visitColumnType` −100, sites 150 | 200 | 80 | +440 |
| F8 | `csv_cell` 150, reader −170 | C# 80, Python 40 | −90 | +10 |
| F9 with downgrade | `file_convert` 300 | 110 | `bcsvConvert` 200, `cli_common` −30 | +580 |
| **Total** | | | | **about +2820** |

Constraints for the packages in [PLAN.md](PLAN.md):

- F4 and F6 are one codec and are built one after the other. Both must land before rc.1.
- Invariants 6 and 7, the cleared unknown flag bits in the writer and the early version check come from the merge of 1.5.27. 1.6 adds `validateFlags()` and the new magic on top. Merge before the header package starts.
- The new magic and the version bump are one commit (3.2). Between them, files would claim to be 1.6 with the magic of 1.5.
- `tests/compat/` needs programs of 1.5.27 (K1), 1.5.26 (K2, K5), 1.5.25 `bcsvRepair` (K2) and 1.5.0 (K5).
- `legacy_1x.h` depends only on the header package and touches no other new feature.
- Without metadata and without new column types, no file is more than 4 bytes larger than with 1.5.26 (the header checksum) as long as the row codec is the same.
- `Reader::open()` gets about 1–4 µs slower because it now verifies the footer. The open-time gate must allow for that.

Tests beyond the brief and the plan: Delta003 with a flush after every row, backward direct access, a row rejected for its length, a dictionary exactly at both
limits, and a long stream file; random row data decoded under ASan; `convertFile()` on every golden file, twice in a row with equal bytes,
and to 1.5 and back to 1.6 with equal values.

## 11. Differences from the brief

| Brief | Here | Reason |
|---|---|---|
| Do not compress the schema | F10: one section mechanism for schema and metadata | Owner decision |
| Every 1.5 reader reports the version mismatch | 1.5.27 and later do; released ones say "Invalid magic number" | Owner decision: a new magic keeps old tools from damaging files |
| No "write 1.5" mode | None in the writers; an explicit downgrade in `convertFile()` | Owner decision |
| 1.6 reads 1.5 files | 1.6 reads the files of all 1.x releases | Owner decision |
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

None at the moment.

Decided: new file magic instead of carriers. Explicit downgrade. FP8 ships with both types. zstd is in every shipped artifact. Defaults stay Delta002 with batch LZ4.

## 13. Scope risk

| Item | Size | Risk | Justification | Comment |
|---|---|---|---|---|
| F1 metadata | large | medium: five surfaces at once | strong: three consumers | The core of the release |
| F2 attributes | small | low | good for `unit`/`description` | Hints ship as data only |
| F3 nullability | small | low | one requester, not blocking | Cheap after F1 |
| F4 idle columns | large: about 600 lines with F6 | medium: new hot path | good for uncompressed packets, small with LZ4 (0–6 %) | |
| F5 zstd | small code, 2 MB vendored source | medium: every native build changes | good: 3–15 % smaller than LZ4 HC (ToDo.md, levels 1–9) | The thread code stays shared |
| F6 dictionary | small on top of F4 | low | strong for categorical strings | Generalisation to numbers is not justified |
| F7 small floats | medium, touches about 40 places and all bindings | medium | **weak**: no consumer; not a size gain (ToDo.md, E9) | Kept by the owner. Adding a type later would need another minor |
| F8 CSV, strictness, C# exceptions | medium | medium: behaviour changes for callers | good: removes a duplicate parser | Needs clear release notes |
| F9 conversion and downgrade | medium | low: packets are copied, or recoded with tested codecs | good | The downgrade is the way back for users who upgraded too early |
| K4 files of 1.2 | small, about 70 lines | low: read-only header adapter | fine |
| F10 compressed schema | small | low | weak in size: about 1.3 KB per file | Shares all code with F1 |
