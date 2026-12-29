# BCSV 1.6.0 — Architecture

Status: proposed, before implementation. Scope: F1–F9 of
[`DevelopmentTask_1.6.0.md`](../../../DevelopmentTask_1.6.0.md) plus **F10** (owner decision: column
names and types are compressed too, with the same mechanism as the metadata).
Reasons and rejected alternatives are in ADR [0008](../../adr/0008-header-sections-inside-the-legacy-name-block.md)–[0015](../../adr/0015-file-rewrite-and-companion-retirement.md).
Where this document and the brief differ, this document wins; section 11 lists the differences.
Work packages, reviews and gates are in [PLAN.md](PLAN.md).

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

Terms used below:

- **section**: the framed block of 3.2.
- **carrier**: a pseudo column in the header that holds section bytes as its "name" (3.3).
- **slot**: the rank of a non-BOOL column in the Delta003 coding order (6.2).
- **key row**: the first row of a packet, in which Delta003 codes every column (6.2).
- `vle(x)`: `vleEncode<uint32_t, /*Truncated=*/true>` of `vle.hpp`: the low 2 bits hold the byte count − 1,
  then the value; 1–4 bytes, little-endian, x < 2^30.

All integers are little-endian (ADR-003).

## 2. Module map

New files:

| File | Single responsibility | Reuses |
|---|---|---|
| `include/bcsv/section.h` | Encode/decode one section: bounds, checksum, optional LZ4. Knows nothing about contents | `lz4_block.hpp`, `checksum.hpp`, `byte_buffer.h` |
| `include/bcsv/metadata.h` / `.hpp` | `Metadata`, `MetadataValue`: key rules, sorted storage, payload encode/decode | `vle.hpp` |
| `include/bcsv/codec_row/delta_primitives.h` | Per-cell delta, XOR, gradient and byte helpers. **Moved** out of Delta002, not copied | `vle.hpp` (zigzag) |
| `include/bcsv/codec_row/row_codec_delta003.h` / `.hpp` | Delta003 for `Layout` and `LayoutStatic` in **one** implementation | `delta_primitives.h`, `vle.hpp` |
| `include/bcsv/zstd_block.hpp` | Block compressor/decompressor with the interface of `lz4_block.hpp` | `include/zstd-1.6.0/` |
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
| `file_footer.h` | `BID2`; keeps the encoded metadata section; `readMetadata()` |
| `reader.h/.hpp` | Gate moves out to `FileHeader`; reads footer metadata in `open()`; three metadata getters |
| `writer.h/.hpp` | Metadata and creation-time setters; passes the footer section to `finalize()` |
| `codec_file/file_codec_*.h`, `file_codec_dispatch.h` | `finalize(os, rows, footerSection = {})`; `isFooterMagic()` |
| `codec_file/file_codec_packet_lz4_batch001.h` → `file_codec_packet_batch001.h` | Template over the block codec; the old class name stays as an alias |
| `codec_row/row_codec_dispatch.h` | One `bind<Codec>()` replaces the hand-written functions per codec |
| `csv_reader.hpp`, `csv_writer.hpp` | Use `csv_cell.h`; format small floats |
| C API, `bindings.cpp`, C#, Unity; tools | Sections 7 and 8 |

Deleted or merged:

- The second copy of the schema parser (`LayoutStatic` overload of `readFromBinary`), the version check in
  `reader.hpp` and the one in `bcsvRepair.cpp`, and the static `FileHeader::getBinarySize(layout)`.
- The 15 hand-written per-codec functions in `RowCodecDispatch` and the duplicated delta helpers in the two Delta002 classes.
- Eight near-identical integer cases in `CsvReader::parseCells`, and `parseCellChecked` with its bool parser in the tools.
- `BcsvMetadata.ReadCompanion`, `MiniJson` (both C# trees) and `pybcsv.read_metadata_json`; most of the
  companion write/verify code in `parquet_utils.py`.

## 3. Header

### 3.1 Two shapes

```
header    := plain | sectioned
plain     := fixed(24) schema_block(N)                 HEADER_SECTIONS clear, column_count = N
sectioned := fixed(24) carrier_block(K)                HEADER_SECTIONS set,   column_count = K

schema_block(N) := N × u8 type | N × u16 name_length | names (UTF-8, no terminators)
```

`fixed` is unchanged from 1.5. `plain` is byte for byte the 1.5 header. A 1.6 writer chooses:

> **sectioned** if (a) there is header metadata, or (b) a column has a type that 1.5 does not know (`ColumnType` value 12–254),
> or (c) the sectioned header is smaller than the plain one; otherwise **plain**.

(b) is needed because 1.5 checks the type bytes before the version: a plain header with a FLOAT16 column gives
`Invalid column type (12)`, a sectioned one gives the version text (both tested). Files without metadata and without new
types never have a larger header than in 1.5.

### 3.2 Section

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `id`: 1 = SCHEMA, 2 = METADATA |
| 1 | 1 | `encoding`: 0 = RAW, 1 = LZ4 block |
| 2 | 2 | reserved, 0 |
| 4 | 4 | `raw_size` |
| 8 | 4 | `stored_size` = S |
| 12 | S | stored bytes |
| 12+S | 8 | xxHash64, seed 0, of bytes 0 … 12+S−1 |

Overhead: 20 bytes. The writer uses LZ4 only if it is smaller than raw, with `LZ4_compress_default`
(deterministic for one LZ4 version; needs no 256 KB HC state, which matters on small targets).

The decoder checks in this order and allocates nothing before step 5:

1. 20 bytes are available, `id` is the expected one, `encoding` ≤ 1, reserved = 0.
2. `raw_size` ≤ the cap for this id: SCHEMA 2 + 3·65535 + `MAX_HEADER_NAME_BYTES`; METADATA `MAX_METADATA_BYTES` (8 MiB).
3. `stored_size` fits the remaining input. RAW: equal to `raw_size`. LZ4: smaller than `raw_size`, and
   `raw_size` ≤ `lz4MaxExpansionBound(stored_size)`.
4. The checksum matches.
5. Decompress into a buffer of `raw_size`; the result must have exactly that size.

Every failure throws `std::runtime_error("Invalid SCHEMA section: <reason>")` (or METADATA).

A changed payload grammar gets a new `id`; there is no separate version field. An unknown id is an error, not
something to skip: only a newer minor can contain one, and the version gate has already refused that file.

```cpp
enum class SectionId : uint8_t { SCHEMA = 1, METADATA = 2 };
void encodeSection(SectionId id, std::span<const std::byte> raw, ByteBuffer& out);          // appends
size_t decodeSection(SectionId id, std::span<const std::byte> in, ByteBuffer& raw);         // returns bytes consumed
```

### 3.3 Carriers

The sections travel inside the name block of a header that is still valid by the 1.5 grammar:

```
blob             := section(SCHEMA) [ section(METADATA) ]
carrier_block(K) := K × u8 0x0B | K × u16 length | K × ( open_guard chunk close_guard )
```

- `chunk` is the next 65533 bytes of `blob`; the last one is shorter. K = ceil(blob size / 65533), so nearly always 1.
- `open_guard` = `0x80 | (i & 0x7F)` for carrier i; `close_guard` = `0xFF`.
- SCHEMA payload: `u16 N | schema_block(N)`. N is the real column count.
- The sum of the carrier lengths must not exceed `MAX_HEADER_NAME_BYTES` (16 MiB); the writer refuses larger headers.

Reader checks: K ≥ 1, all carrier types `0x0B`, every length ≥ 3, both guards right, `blob` consumed exactly.

Why this shape: to a 1.5 program the header describes K string columns with odd names. It parses, reaches the
version gate, and the first packet is where the 1.5 size formula says it is. The guards are required because
1.5 trims whitespace from column names: without them a section that starts or ends with the byte 09, 0A, 0B, 0D
or 20 changes the size an old tool computes.

Measured with real old builds (prototype files, batch, packet and stream codec):

| Program | Sectioned file |
|---|---|
| 1.5.17, 1.5.25, 1.5.26 `Reader<Layout>`, 1.5.26 `ReaderDirectAccess<Layout>`; all bindings and tools use these | `Incompatible file version: 1.6 (Expected: 1.5 or earlier)` |
| 1.5.0, 1.5.13 | Refuse with their generic text; they print no version text for a merely re-stamped file either |
| 1.5.x `Reader<LayoutStatic<…>>`, also in 1.5.26 | Refuses, but with `Column count mismatch` unless the shape is plain (open decision 1) |
| `bcsvRepair` 1.5.26 (has the gate) | Refuses, file unchanged |
| `bcsvRepair` 1.5.13 and 1.5.25 (no gate) `--in-place` | All packets kept in 360 of 360 random headers; without guards 197 of 360 files damaged |

For comparison, both obvious layouts (`column_count = 0`, or sections after the legacy schema) make the ungated
repair tools cut the file down to its header.

Gain on 1226 recording headers: 2.55 MB → 0.89 MB; median file 2740 → 1027 bytes.

### 3.4 Reading order and API

```cpp
class FileHeader {
    template<LayoutConcept L> void readFromBinary(std::istream&, L& layout);        // gate included
    template<LayoutConcept L> void writeToBinary(std::ostream&, const L& layout);
    size_t          headerSize() const;      // offset of the first packet; valid after read or write
    const Metadata& metadata() const;
    void            setMetadata(Metadata);
};
struct IncompatibleVersionError : std::runtime_error { … };
```

`readFromBinary()` does, in this order: (1) read 24 bytes, check magic; (2) check the version, throw
`IncompatibleVersionError`; (3) check packet size, read the block, parse. The gate sits here so that no caller can
bypass it. `Reader` prefixes the text with `Error: ` as today, so the message stays identical.

`HEADER_SECTIONS` is interpreted only when `version_minor >= 6`. In memory, `column_count` always holds the real
column count; the carrier count exists only on disk.

The schema block is parsed by one function on a memory span that returns types and names. `Layout` then calls
`setColumns()`; `LayoutStatic` compares count and types and calls `setColumnNames()`.

## 4. Metadata

### 4.1 Payload

```
metadata := u32 count | count × entry
entry    := vle(shared) | vle(suffix_len) | suffix | u8 type | vle(value_len) | value
```

Entries are sorted by key (unsigned byte order), keys are unique. `shared` is the number of leading bytes taken
from the previous key (0 for the first entry). All entries use front coding; there is no flag for it.

| Type | Code | Value bytes |
|---|---|---|
| NULL | 0 | none |
| BOOL | 1 | 1 byte, 0 or 1 |
| INT64 | 2 | zigzag, then the fewest little-endian bytes, 1–8 |
| UINT64 | 3 | the fewest little-endian bytes, 1–8 |
| DOUBLE | 4 | 8 bytes, bit-exact |
| STRING | 5 | UTF-8 |
| JSON | 6 | UTF-8 text; the core does not parse it |
| BYTES | 7 | raw |

The decoder rejects: `count` > remaining bytes / 5, `shared` longer than the previous key, a key that is not
greater than the previous one, a key longer than 1024 bytes, NUL or invalid UTF-8 in a key, invalid UTF-8 in
STRING or JSON, a value length that does not fit its type, an unknown type, trailing bytes.

Empty metadata writes nothing: no section, no flag.

### 4.2 Keys

- 1–1024 bytes, valid UTF-8, no NUL.
- The prefix `bcsv.` is reserved. `Metadata::set()` accepts only the registered keys below and throws
  `std::invalid_argument` for any other `bcsv.*` key. The decoder accepts all `bcsv.*` keys, so a later patch
  release can register more.

| Registered key | Type | Meaning |
|---|---|---|
| `bcsv.col.<i>.unit`, `.description` | STRING | User-facing (F2). `<i>` = column index, decimal |
| `bcsv.col.<i>.index`, `.volatile`, `.monotonic`, `.ordered` | BOOL | Hints (F2) |
| `bcsv.col.<i>.source_nullable` | BOOL | The Parquet source field was nullable (F3) |
| `bcsv.col.<i>.nulls_filled` | UINT64 | Nulls replaced by the converter; footer, only if > 0 (F3) |
| `bcsv.provenance.<name>` | any | Written by converters: `source_path`, `source_sha256`, `converter`, `null_policy` |

1.6.0 ships without a codec that reads hints (invariant 10); add one only with a benchmark that shows the gain.

Provenance has its own prefix so that `source_sha256` of the user's pipeline and of our converter cannot collide
again. `parquet_to_bcsv` refuses a source whose own metadata uses the prefix `bcsv.`; `bcsv_to_parquet` does not
export `bcsv.*`.

### 4.3 Header and footer

- **Header metadata** is set before `open()` and written with the schema. It exists in every file mode and survives a crash.
- **Footer metadata** is set any time before `close()`. It needs a footer: with stream mode the setter, or `open()` if it was set before, fails.
- A key may be in one of the two, not in both; the writer refuses a duplicate. If a foreign file has one, the footer wins.
- `metadata()` returns the user pairs of both (no `bcsv.*`). `headerMetadata()` and `footerMetadata()` return everything.
- Writer setters validate completely (keys, size cap, duplicates). Nothing can fail later in `close()`.
- After `close()` the writer forgets both, so a reused writer does not leak metadata into the next file.

## 5. Footer

```
footer := "BIDX" entry × N eidx                          as in 1.5; also 1.6 without footer metadata
        | "BID2" section(METADATA) entry × N eidx
entry  := u64 byte_offset | u64 first_row
eidx   := "EIDX" | u32 start_offset | u64 row_count | u64 xxHash64(start magic … row_count)      24 bytes at EOF-24
```

`start_offset` still counts from EOF to the start magic. The section describes its own length, so N follows from
the remaining size, which must be a multiple of 16.

- `FileFooter::read()` reads the index as today, for both magics, and verifies the `EIDX` checksum. It keeps the section bytes unparsed.
- `FileFooter::readMetadata(stream)` reads only the trailer and the section (its own checksum makes that safe).
  `Reader::open()` calls it once for every packet file, before the file codec starts. `hasFooter()` tells
  "no footer metadata" from "no usable footer" (crashed or stream file).
- `FileFooter` writes the stored section unchanged; repair and rewrite carry footer metadata without decoding it.
- `NO_FILE_INDEX` keeps its 1.5 behaviour: a footer with N = 0. Only the documentation is corrected.
- Code that detects the end of the packets compares with `isFooterMagic()`: `file_codec_packet001.h`,
  `file_codec_packet_batch001.h`, `bcsvRepair.cpp`. There is no other place.

## 6. Codecs and types

### 6.1 Flags and codec selection

| Bit | Name | Set by | Meaning |
|---|---|---|---|
| 0x0001–0x0010 | as in 1.5 | | unchanged |
| 0x0020 | `HEADER_SECTIONS` | writer only | the header is sectioned |
| 0x0040 | `DELTA_SPARSE` | row codec only | Delta003; excludes `DELTA_ENCODING` and `ZERO_ORDER_HOLD` |
| 0x0080 | `ZSTD_COMPRESS` | caller, only with `BATCH_COMPRESS` | packets are zstd blocks |

**Validation.** `validateFlags(minor, level, flags)` in `definitions.h` is the only place with these rules.
`FileHeader::readFromBinary()` and `writeToBinary()` call it, so neither side can produce or accept a wrong combination.

- Files older than 1.6: never an error. Bits 5–15 had no meaning, and 1.5 writers stored whatever the caller passed (tested:
  `0xE8` is stored as `0xF8`). `readFromBinary()` clears these bits in memory, so no codec sees them and `rewriteFile()` does not
  carry them into a 1.6 file, where they would select other codecs.
- 1.6 files, an error: a bit that is not in the table; more than one of `ZERO_ORDER_HOLD`, `DELTA_ENCODING`, `DELTA_SPARSE`;
  `ZSTD_COMPRESS` unless `BATCH_COMPRESS` is set, `STREAM_MODE` is clear and the level is at least 1.
- Combinations that 1.5 writers do produce stay valid and mean the same, for example `STREAM_MODE | BATCH_COMPRESS`, or `BATCH_COMPRESS` with level 0.
- `Writer::open()` replaces the row-codec bits and `HEADER_SECTIONS` as today; for any other violation it returns `false` with a text.

**Flags select the codec, never the minor version.** A flag combination that is valid in 1.5 selects the same codec in 1.6.
`rewriteFile()` depends on that: it puts unchanged Delta002 packets into a file stamped 1.6. The recipe in `SKILLS.md`
and in the comments of `definitions.h` (`fileMinor >= 7 ? DELTA003 : DELTA002`) says the opposite and is replaced together
with the first new flag. The `resolve…CodecId()` functions lose their unused `fileMinor` parameter.

**Defaults do not change:** Delta002 with batch LZ4, level 6. Switching the default to `delta_sparse` later would not
change the format and could be done in a 1.6.x patch release.

Names of the new codecs everywhere: row codec `delta_sparse`, file codec `packet_zstd_batch`.

### 6.2 Row codec Delta003 (F4 and F6)

The brief describes a bitmap of idle columns per packet. A writer knows that bitmap only at the end of a packet,
but rows are written immediately in the uncompressed packet mode, which is exactly where the feature pays.
Delta003 therefore starts every packet with all columns idle and *activates* a column in the first row in which it changes.

**Slots.** Every column except BOOL and VOID is a slot. Slot order: storage type in the order UINT8, UINT16, UINT32,
UINT64, INT8, INT16, INT32, INT64, FLOAT, DOUBLE, STRING; within a type by column index.

**State**, reset at each packet start: previous value and gradient per slot (0), active set (empty), dictionary per
STRING column (empty), row counter.

**Cell codes** are those of Delta002: 0 = unchanged, 1 = previous + gradient, k ≥ 2 = k−1 delta bytes follow. Bits
per code: 2, 2, 3, 4 for 1-, 2-, 4-, 8-byte storage types; 1 for STRING (1 = changed).

```
key row   := head | payload            head: bool bits, code of every slot
other row := head | [activation] | payload
             head: bool bits, code of every ACTIVE slot, 1 marker bit
             activation (only if marker = 1) := vle(n) | n × ( vle(slot - previous_slot - 1) | u8 code )
payload   := cells of the coded slots in slot order, then cells of the newly activated slots in list order
```

- `head` is filled from the least significant bit and padded to whole bytes. `previous_slot` starts at −1; n ≥ 1; codes in the list are ≥ 1.
- Newly activated slots join the active set after the row. The active set is always in slot order.
- After the key row all gradients are 0. An idle slot keeps its value and has gradient 0.
- Numeric cell: k−1 bytes, as in Delta002.
- String cell: `vle(ref)`. ref = 0: a literal `vle(length) | bytes`. It is appended to the column's dictionary
  if that then has at most 4096 entries and 65536 bytes of text. ref ≥ 1: dictionary entry ref−1.

The decoder rejects: slot ≥ slot count, a listed slot that is already active, code 0 in the list, a code too large for
the type, ref beyond the dictionary, and any read past the row.

The decoder does not touch idle cells; like Delta002 for strings, it needs the same `Row` object for every row of a packet.

**Buffering, crashes, stream mode.**

- Nobody buffers a packet. The codec codes each row when it is written, as Delta002 does. `Writer`, the file codecs and
  `flush()` do not change.
- Work per row is O(columns). A row that activates columns also updates the active list, which is O(columns) as well.
- A crash loses exactly what it loses with Delta002. `bcsvRepair` still salvages the complete rows of a cut packet: it walks
  row lengths and does not need to know the row codec.
- Stream files have no packets, so the codec never resets: the whole file is one packet for Delta003. Once active, a column
  stays active; that is never worse than Delta002. The dictionary limits keep the memory bounded: at most 64 KiB of text per string column.

Size against Delta002, measured with a prototype encoder on six recordings and on generated profiles (raw = uncompressed packets):

| File | Row head bytes | Raw | LZ4 HC |
|---|---|---|---|
| 680 columns | 234 → 100 | −24.7 % | −6.4 % |
| 428 columns | 141 → 73 | −14.3 % | −1.0 % |
| 114 columns | 48 → 14 | −33.1 % | −2.8 % |
| 64, 29 and 18 columns | | −1.5, 0.0, −6.7 % | 0.0, 0.0, −0.7 % |
| Profiles `event_log`, `financial_orders`, `iot_fleet` (repeated strings) | | −78, −46, −35 % | −68, −11, −5 % |
| Profile `high_cardinality_string` (unique strings) | | 0.0 % | +0.2 % |

Speed has not been measured. Expectation: decoding gets faster with idle columns, encoding costs a compare per idle column as before.

**One implementation for both layouts.** Delta002 has two (about 1000 lines). Delta003 addresses cells as base pointer
plus offset. For `RowStatic` the offsets of the tuple elements are computed once in `setup()`; a small private accessor
hides where strings and bools are stored. `delta_primitives.h` holds the arithmetic used by both Delta002 classes and Delta003.

### 6.3 File codec with zstd (F5)

```cpp
template<typename BlockCodec> class FileCodecPacketBatch001;            // today's batch codec, otherwise unchanged
using FileCodecPacketLZ4Batch001  = FileCodecPacketBatch001<Lz4Block>;
using FileCodecPacketZstdBatch001 = FileCodecPacketBatch001<ZstdBlock>;  // only with BCSV_HAS_ZSTD
```

A block codec provides `init(level)`, `compress(src, dst)`, `decompress(src, dst, rawSize)`, `maxCompressed(rawSize)`
and `maxExpanded(compressedSize)`. For zstd the last one returns no limit beyond the packet cap, because zstd has
no fixed expansion limit.

Packet framing on disk is that of the LZ4 batch codec; the block is one zstd frame. `compression_level` 1–9 is used
as the zstd level.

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
| User pairs of header and footer | `reader.metadata()` | `bcsv_reader_metadata` | `reader.metadata()` | `reader.Metadata` |
| All header / footer pairs | `headerMetadata()`, `footerMetadata()` | `…_header_metadata`, `…_footer_metadata` | `header_metadata()`, `footer_metadata()` | `HeaderMetadata`, `FooterMetadata` |
| Footer usable? | `hasFooter()` | `bcsv_reader_has_footer` | `has_footer()` | `HasFooter` |
| Column attributes, read | `metadata.column(i, "unit")` | key `bcsv.col.<i>.unit` | `reader.column_metadata()` | `metadata.TryGetColumn(i, "unit", out v)` |
| Set before open | `writer.setMetadata(m)` | `bcsv_writer_set_metadata` | `writer.open(…, metadata=, column_metadata=)` | `writer.SetMetadata(m)` |
| Set before close | `writer.setFooterMetadata(m)` | `bcsv_writer_set_footer_metadata` | `writer.set_footer_metadata(d)` | `writer.SetFooterMetadata(m)` |
| Fixed creation time (0 = unknown) | `writer.setCreationTime(t)` | `bcsv_writer_set_creation_time` | `writer.open(…, creation_time=)` | `writer.SetCreationTime(t)` |
| Sparse delta writer | `WriterDeltaSparse<L>` | `bcsv_writer_create_delta_sparse` | `row_codec="delta_sparse"` | `rowCodec: "delta_sparse"` |
| Copy under a new header | `rewriteFile(in, out, options)` | `bcsv_file_rewrite` | `pybcsv.rewrite_file(…)` | `BcsvFile.Rewrite(…)` |
| Parse errors in CSV | `parseErrorCount()` (exists) | `bcsv_csv_reader_parse_error_count` | `parse_error_count()` | `ParseErrorCount` |
| Header size | `fileHeader().headerSize()` | – | – | – |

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
    static bool          isReserved(std::string_view key) noexcept;
    size_t size() const; bool empty() const; auto begin() const; auto end() const; auto& operator[](size_t) const;
    void                 encode(ByteBuffer& payload) const;
    static Metadata      decode(std::span<const std::byte> payload);
};
```

### 7.3 C API

A metadata handle is an independent object (`HandleKind::Metadata`). **Every `bcsv_metadata_t` belongs to the caller**,
including those returned by a reader, and is freed with `bcsv_metadata_destroy`. Setters on a writer copy.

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
```

Small floats: `float bcsv_row_get_float16(row, col)`, `void bcsv_row_set_float16(row, col, float)`, and the same pair
`…_float8` for both FP8 types; each has its `try_get` twin. They convert natively, so no binding needs a half type.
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

1. Read the header (1.5 or 1.6). Read the footer; if it is missing, refuse unless `salvage`, then use `scanPackets()`.
2. Write a header with the current version, the old creation time, flags, level and packet size, and the metadata.
3. Copy the bytes from `headerSize()` to the end of the last packet in 1 MiB pieces, hashing them. Stream files: copy to the end.
4. Write a footer whose offsets are shifted by the difference of the two header sizes. Packets contain no file offsets, so nothing else changes.
5. Read the output back: header, footer, row count, and hash of the packet region must match.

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
| `bcsvSampler` | Copies metadata, renumbers `bcsv.col.<i>`; drops `nulls_filled` because rows are dropped |
| `csv2bcsv` | `--metadata`, `--metadata-json`; `csv_cell.h` |
| `bcsv2csv`, `bcsvHead`, `bcsvTail` | New column types only |

`copyMetadata(reader, writer, columnMap)` and `writeViaTemp()` (moved from `bcsvCast`) live in `cli_common.h`.

## 9. Invariants

1. **Gate first.** Nothing after byte 23 is interpreted before the version check. No caller reads a header except through `FileHeader::readFromBinary()`.
2. **A 1.6 header is a valid 1.5 header.** The 1.5 size formula applied to it gives the offset of the first packet. CI runs 1.5.25 and 1.5.26 tools against 1.6 files to prove it.
3. **No metadata, no cost.** Without metadata and new column types the file is never larger than the 1.5 file, and packets, footer and per-row work are unchanged.
4. **Old flags, old codecs.** A flag combination valid in 1.5 means the same codec and bytes in 1.6. Delta002, ZoH001 and Flat001 output stays identical.
5. **Check before allocating.** Every size from a file is compared with its cap and with the bytes really present before memory is requested.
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
13. **The format freezes at rc.1.** Everything in sections 3–6 must be final and tested by then. Files of rc builds are still declared unsupported.
14. **`VERSION.txt` is 1.6.0 before the first format change lands.** Otherwise development files are stamped 1.5.26 and 1.5 readers accept them.

## 10. Budget and input for the plan

Net production lines, without tests (estimates; removed lines counted). If a package needs 50 % more, stop and report instead of growing it.

| Feature | Core | Bindings | Tools, build | Net |
|---|---|---|---|---|
| F10 | `section.h` 130, header −30 | – | – | +100 |
| F1 + F2 | metadata 330, footer/reader/writer 150 | C 230, Python 170, C# −300 | 120 | +700 |
| F3 | – | Python 90, companion −170 | – | −80 |
| F4 + F6 | codec 430, primitives moved −100, dispatch −60 | 40 | 10 | +320 |
| F5 | `zstd_block` 80, template 40 | 20 | CMake/CI 80 | +220 |
| F7 | `small_float` 110, `visitColumnType` −100, sites 150 | 200 | 80 | +440 |
| F8 | `csv_cell` 150, reader −170 | C# 80, Python 40 | −90 | +10 |
| F9 | `file_rewrite` 180 | 60 | `bcsvConvert` 260 | +500 |
| **Total** | | | | **about +2200** |

Answers to section 8 of [PLAN.md](PLAN.md), and constraints for the packages:

- **2.2 and 2.3 are one codec** and one file pair, so they are built one after the other by the same agent. Both must land before
  rc.1: the string cell of 6.2 already contains the dictionary reference, so F6 cannot be added to Delta003 after the freeze.
- **2.2 does not touch `writer.hpp`**, because 1.0 has added the poison rule, and does not depend on 2.1. It needs from 1.2 only `storageType()`, which 1.0 can provide.
- **1.0 also takes the changes without format effect:** gate, `validateFlags()`, single schema parser and `headerSize()` in `FileHeader`;
  the poison rule of invariant 6 in `writer.hpp`; `visitColumnType()`; `RowCodecDispatch::bind()`; the new codec recipe. Golden tests must stay green.
- **Invariant 7** (reader after a failed row) belongs to the owner of `reader.hpp`, before 2.2 is merged. It is an existing defect and also fits a 1.5.x patch.
- **1.2:** all row codecs carry the small floats, because they see only the storage type.
- **2.1:** no stream footer; `NO_FILE_INDEX` unchanged. The version text for a static-layout reader is **not** achievable for
  sectioned files (open decision 1); test for a clean refusal there.
- **3.6:** new tool; C++ API in `file_rewrite.h`; the companion import belongs to 3.4 (Python).
- **3.7** has no required content. Start it only with a benchmark that shows a gain.
- **B3:** without metadata and without new column types, no file is larger than with 1.5.26.

Tests beyond the brief and the plan: old readers and repair tools on random sections that start and end with whitespace bytes, and
with K > 1; Delta003 with a flush after every row, backward direct access, a row rejected for its length, a dictionary exactly at both
limits, and a long stream file; `rewriteFile()` on every golden file, and twice in a row with equal bytes.

## 11. Differences from the brief

| Brief | Here | Reason |
|---|---|---|
| Do not compress the schema; metadata after the name block | F10; sections inside the name block | Owner decision; protects files from old repair tools (3.3) |
| `readFromBinary` stays structure-only | Contains the gate | Removes the bypass instead of documenting it |
| Section has `section_version` | New `id` for a new payload | One number, not two |
| I8…U64, F32, F64 value types | INT64, UINT64, DOUBLE, shortest bytes | Same size on disk, fewer types in five APIs |
| Unknown value types are skippable | Rejected | Cannot occur in a file the gate accepts |
| 1 MiB metadata cap | 8 MiB | Raising it later would break Rule C |
| Per-packet idle bitmap (E1) | Activation list | Works without buffering a packet (6.2) |
| zstd is an optional external dependency | Vendored, ON by default | Files stay exchangeable between all packages; offline sdist |
| E1 and E4 as separate features | One codec | Avoids four codec combinations |
| Dictionary also for numbers | Strings only | Delta codes already cover repeated numbers; no measurement asks for more |
| Zero-copy Arrow dictionaries | pyarrow encodes after reading | Keeps wire ids inside the codec |
| `bcsvConvert --from-companion`, `--metadata @json` | Import in pybcsv; JSON value as opaque text | No JSON parser in C++ |

## 12. Open decisions for the owner

1. **Version message for `LayoutStatic` readers of 1.5.x.** With compressed types, a C++ program that opens files with
   `Reader<LayoutStatic<…>>` refuses a sectioned 1.6 file with "Column count mismatch" instead of the version text. No file
   layout avoids this: that reader compares count and types before the gate, so the types would have to stay
   uncompressed. All tools and bindings use the dynamic layout and show the right text.
   *Recommendation: accept and document. If another 1.5.x patch is released anyway, move the gate forward there (about 10 lines).*
2. **FP8.** No consumer has asked for the two FP8 types. They add two more types to five APIs, and neither NumPy nor
   Arrow has a matching type.
   *Recommendation: ship FP16 only and reserve the values 13 and 14.* Adding them later needs another minor release.

## 13. Scope risk

| Item | Size | Risk | Justification | Comment |
|---|---|---|---|---|
| F1 metadata | large | medium: five surfaces at once | strong: three consumers | The core of the release |
| F2 attributes | small | low | good for `unit`/`description` | Codec use of hints is not justified yet; ships as data only |
| F3 nullability | small | low | one requester, not blocking | Cheap after F1 |
| F4 idle columns | medium | medium: new hot path, speed unmeasured | good for uncompressed packets, small with LZ4 (0–6 %) | |
| F5 zstd | small code, 2 MB vendored source | medium: every native build changes | good: 3–15 % smaller than LZ4 HC (ToDo.md, levels 1–9) | The thread code stays shared |
| F6 dictionary | small on top of F4 | low | strong for categorical strings | Generalisation to numbers is not justified |
| F7 small floats | medium, touches about 40 places and all bindings | medium | **weak**: no consumer; not a size gain (ToDo.md, E9) | FP8 first to cut, then FP16. Adding a type later needs another minor |
| F8 CSV, strictness, C# exceptions | medium | medium: behaviour changes for callers | good: removes a duplicate parser | Needs clear release notes |
| F9 conversion | medium | low: packets are not touched | good | |
| F10 compressed schema | small | low after the old-reader tests | weak in size: about 1.3 KB per file | Shares all code with F1; its real value is the header shape that protects files from old tools |
