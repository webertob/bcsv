# BCSV 1.6 file format

This is the reference for writing a decoder. It covers everything 1.6 adds and the parts of 1.5 around it. The row encodings
`FLAT001` and `ZOH001` are described in [ARCHITECTURE.md](../ARCHITECTURE.md). Reasons are in the [ADRs](adr/README.md), not here.

**Status:** draft for 1.6.0; final when rc.1 is tagged. Section 3.2 is still open (see there). The hex examples are test vectors.

## 1. Conventions

- All integers are little-endian. Bits are counted from the least significant bit of the first byte.
- `a | b` means b follows a. `n × x` means x repeated n times. Sizes are in bytes.
- `vle(x)`: the low 2 bits hold the byte count − 1, the remaining bits hold x. 1 byte for x < 2^6, 2 for x < 2^14, 3 for
  x < 2^22, 4 for x < 2^30. Always the shortest form. In code: `vleEncode<uint32_t, true>`.
- `vlen(x)`: the same with 3 length bits, 1–8 bytes, for row lengths. In code: `vleEncode<uint64_t, true>`.
- `xxh64`, `xxh32`: xxHash with seed 0.
- "Reject" means: report an error. A decoder checks every size against its limit **and** against the bytes that are really
  present before it allocates memory.

## 2. File

```
file := header rows [ footer ]
```

`rows` are packets, or a plain sequence of rows in stream mode (section 6). The footer is missing in stream mode and in files whose writer never closed them.

### 2.1 Fixed header, 24 bytes

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `BCSV` |
| 4 | 8 | creation time, seconds since 1970, 0 = unknown |
| 12 | 3 | version: major, minor, patch |
| 15 | 1 | compression level 0–9, 0 = not compressed |
| 16 | 2 | flags |
| 18 | 2 | column count N |
| 20 | 4 | packet size limit |

Check the magic, then the version (major equal, minor not newer than the reader), then the flags. Interpret nothing else before that.

### 2.2 Flags

| Bit | Name | Meaning |
|---|---|---|
| 0x0001 | `ZERO_ORDER_HOLD` | rows are ZOH001 |
| 0x0002 | `NO_FILE_INDEX` | the footer has no index entries |
| 0x0004 | `STREAM_MODE` | no packets, no footer |
| 0x0008 | `BATCH_COMPRESS` | each packet is one compressed block (if level > 0 and not stream mode) |
| 0x0010 | `DELTA_ENCODING` | rows are DELTA002 |
| 0x0020 | `HEADER_SECTIONS` | the header has sections (3.2) |
| 0x0040 | `DELTA_SPARSE` | rows are DELTA003 |
| 0x0080 | `ZSTD_COMPRESS` | the blocks are zstd instead of LZ4 |

Without a row-codec bit, rows are FLAT001. Flags alone select the codecs; the version does not.

- Minor < 6: ignore bits 5–15. If `DELTA_ENCODING` and `ZERO_ORDER_HOLD` are both set, `DELTA_ENCODING` wins.
- Minor 6: reject unknown bits; more than one of the three row-codec bits; `ZSTD_COMPRESS` unless `BATCH_COMPRESS` is set,
  `STREAM_MODE` is clear and the level is at least 1.

### 2.3 Column types

| Value | Type | Value | Type | Value | Type |
|---|---|---|---|---|---|
| 0 | BOOL | 5 | INT8 | 10 | DOUBLE |
| 1 | UINT8 | 6 | INT16 | 11 | STRING |
| 2 | UINT16 | 7 | INT32 | 12 | FLOAT16, IEEE binary16 |
| 3 | UINT32 | 8 | INT64 | 13 | FLOAT8_E4M3, OCP: no infinity, NaN = 7F and FF |
| 4 | UINT64 | 9 | FLOAT | 14 | FLOAT8_E5M2, OCP |

255 is VOID (a column without data). In every row encoding FLOAT16 is stored exactly as UINT16, and both FLOAT8 types as UINT8.

## 3. Header

### 3.1 Shapes

```
header          := plain | sectioned
plain           := fixed(24) schema_block(N)               HEADER_SECTIONS clear
schema_block(N) := N × u8 type | N × u16 name_length | names (UTF-8)

schema payload  := u16 N | schema_block(N)                 payload of the SCHEMA section
```

A writer uses `sectioned` if there is header metadata, or a column has a type above 11 (except VOID), or if it is smaller than `plain`.
An empty name means `Column_<index>`. The names of a file are at most 16 MiB together.

### 3.2 Where the sections are

> **Open.** The owner decides between this layout and a new file magic ([ADR-0008](adr/0008-header-sections-inside-the-legacy-name-block.md)). Only 3.2 and rule 2.1 (magic, meaning of N)
> depend on it; sections, payloads, footer and rows do not.

```
sectioned        := fixed(24) carrier_block(K)              HEADER_SECTIONS set; the column-count field holds K
carrier_block(K) := K × u8 0x0B | K × u16 length | K × ( open_guard chunk close_guard )
blob             := section(SCHEMA) [ section(METADATA) ]
```

`blob` is cut into chunks of 65533 bytes; the last chunk has 1–65533 bytes. Carrier i has the open guard `0x80 | (i & 0x7F)` and the
close guard `0xFF`; its length includes the guards. The lengths add up to at most 16 MiB. Reject: K = 0, a carrier type other than `0x0B`, a chunk before the last one
that is not full, a wrong guard, bytes left over after the sections.

## 4. Section

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | id: 1 = SCHEMA, 2 = METADATA |
| 1 | 1 | encoding: 0 = RAW, 1 = LZ4 block |
| 2 | 2 | 0 |
| 4 | 4 | raw size R |
| 8 | 4 | stored size S |
| 12 | S | stored bytes |
| 12+S | 8 | xxh64 of all bytes before it |

A writer uses LZ4 only if the result is smaller than R. Read the 12-byte head first and reject before reading further:

1. id is not the expected one, encoding > 1, offset 2 is not 0;
2. R is above the limit: SCHEMA 2 + 3 · 65535 + 16 MiB, METADATA 32 MiB;
3. RAW and S ≠ R; LZ4 and (S ≥ R or R > 255 · S + 16);
4. fewer than S + 8 bytes follow.

Then read the rest, check the checksum, decompress into exactly R bytes. Reject any other result size.

## 5. Metadata payload

```
metadata := u32 count | count × entry
entry    := vle(shared) | vle(suffix_length) | suffix | u8 type | vle(value_length) | value
```

The key is the first `shared` bytes of the previous key plus `suffix`. Keys are unique and sorted by unsigned bytes.

| Type | Value |
|---|---|
| 0 NULL | empty |
| 1 BOOL | one byte, 0 or 1 |
| 2 INT64 | zigzag (0, −1, 1, −2 … → 0, 1, 2, 3 …), then as UINT64 |
| 3 UINT64 | the fewest bytes, at least 1, at most 8 |
| 4 DOUBLE | 8 bytes |
| 5 STRING | UTF-8 |
| 6 JSON | UTF-8 text, not checked further |
| 7 BYTES | any |

**Size limit.** The size of metadata is the sum over all entries of 64 + key length + value length, with the full key. It is at most 32 MiB. A decoder adds it up while
decoding and stops as soon as it is exceeded. Without this rule a small file could expand to gigabytes.

**There is one encoding for given content.** Reject: `count` = 0 or more than (remaining bytes / 5); an empty suffix; `shared` longer than the previous key; the first suffix byte not greater than the
byte of the previous key at that position, if there is one (this covers the order, duplicates and a `shared` that is too short); keys above 1024 bytes; NUL or invalid UTF-8 in keys;
invalid UTF-8 in STRING and JSON; an integer or `vle` with unneeded bytes; a value length that does not fit; an unknown type; bytes left over. Empty metadata is not written at all.

Keys that start with `bcsv.` are reserved. A decoder accepts all of them. Known ones: `bcsv.col.<i>.<attribute>` with
`<i>` = column index in decimal without leading zeros, and `bcsv.provenance.<name>`. The list is in [ADR-0009](adr/0009-typed-metadata-and-reserved-keys.md).

## 6. Rows, packets, blocks

```
packet, row-framed := packet_header | n × ( vlen(length) | row ) | vlen(0x3FFFFFFF) | u64 xxh64
packet, batch      := packet_header | u32 raw_size | u32 stored_size | block | u64 xxh64
packet_header      := "PKCT" | u64 first_row | u32 xxh32(the 12 bytes before)
stream row         := vlen(length) | row | u32 xxh32(the stored bytes of the row)
```

- Row-framed: the checksum covers everything after the packet header up to and including the end marker. With level > 0, in packets and in streams, each row is one LZ4 block that may
  refer to earlier rows of the packet or stream.
- Batch: the block decompresses to `n × ( vlen(length) | row ) | vlen(0x3FFFFFFF)`. The checksum covers the decompressed bytes.
- Length 0, without anything after it, means "same row as before" in ZOH001 files, and an empty row in files without columns. Otherwise reject it.
- **zstd block:** exactly one zstd frame whose content size is stored in the frame and equals `raw_size`. Reject before allocating if
  `raw_size` > (`stored_size` / 4 + 1) · 128 KiB, or above packet size limit + 16777230 (one row more). Decompress in one call into a buffer of `raw_size`.

A packet starts with fresh codec state. A stream file is one packet in this sense.

## 7. Row encoding DELTA003

### 7.1 Slots and state

Every column except BOOL and VOID is a **slot**. Slots are ordered by storage type (UINT8, UINT16, UINT32, UINT64, INT8, INT16, INT32, INT64, FLOAT, DOUBLE, STRING), then by column index.

State at the start of a packet: previous value of each slot = 0 or empty string; gradient of each numeric slot = 0; no slot is **active**; all dictionaries are empty and open.

The first row of a packet is the **key row**. It codes all slots. Every other row codes the active slots and may activate more.

### 7.2 Row

```
key row   := head | cells of all slots
other row := head | [ activation ] | cells of the active slots | cells of the new slots
```

`head` is a bit field, filled up with 0 bits to whole bytes:

1. one bit per BOOL column, in column order: its value;
2. one code per slot (key row) or per active slot (other rows), in slot order;
3. other rows only, and only if at least one slot is not active: one bit, 1 = `activation` follows.

```
activation := vle(n) | n × ( vle(gap) | u8 code )          n ≥ 1, code ≥ 1
```

`gap` = slot − previous slot in the list − 1, with −1 before the first. Cells follow in slot order, first the active slots, then the new ones. The new slots are active from the next row on.
A slot that is not active keeps its value.

### 7.3 Codes and cells

| Storage type | Bits per code | Codes |
|---|---|---|
| 1 or 2 bytes | 2 | 0, 1, 2 … size + 1 |
| 4 bytes | 3 | |
| 8 bytes | 4 | |
| STRING | 1 | 0, 1 |

| Code, numeric | Cell | New value | New gradient |
|---|---|---|---|
| 0 | none | previous | 0 |
| 1 | none | previous + gradient | unchanged |
| k ≥ 2 | d, k − 1 bytes | integers: previous + unzigzag(d); FLOAT, DOUBLE: previous XOR d (bit patterns) | new − previous |

After the key row all gradients are set to 0. Integer arithmetic wraps. Sums and differences of FLOAT and DOUBLE are IEEE operations in the column's own type, rounded to nearest even, without
flushing subnormals.

| Code, STRING | Cell |
|---|---|
| 0 | none; the value stays |
| 1 | `vle(t)`. t odd: a literal of t >> 1 bytes follows. t even: the value is dictionary entry t >> 1 |

In the key row "previous" is 0 or the empty string. So code 0 there **sets** the cell to that; the row object of a decoder may still hold a value from the packet before.

### 7.4 Dictionary

Each STRING column has a dictionary. Entries are numbered from 0. After each literal both sides do the same:

- If the dictionary is open and with this literal it has at most 4096 entries and 65536 bytes, **and** all dictionaries together have at most 65536 entries and 4 MiB, append the literal.
- Otherwise close this dictionary until the packet ends. It keeps its entries and gets no new ones, even if a later literal would fit.

### 7.5 Encoder

An encoder must: use code 0 if the bits are unchanged; else code 1 if it is not the key row, previous + gradient is not NaN and has exactly the new bits; else the fewest delta bytes (at least 1).
It must use a dictionary entry if there is one, and activate only slots that change. NaN sums are excluded because their bits differ between processors.

### 7.6 Decoder checks

Reject: a row that ends too early; bytes left over; fill bits that are not 0; a code above size + 1; code 1 for a numeric slot in the key row; a slot number too large or already active; code 0 in the
activation list; n = 0; a literal above 65535 bytes; a dictionary entry that does not exist.

After a rejected row the state is unknown. All further rows of the packet are invalid.

### 7.7 DELTA002, for comparison

One `head` with the bits of all BOOL columns, the codes of all numeric slots and one bit per STRING column; then the numeric cells; then `u16 length | bytes` for each changed string. No activation, no dictionary.
Code 1 is used from the third row of a packet on.

## 8. Footer

```
footer  := "BIDX" | P × entry | trailer                         no footer metadata; the 1.5 form
         | "BID2" | section(METADATA) | P × entry | trailer
entry   := u64 packet_offset | u64 first_row
trailer := "EIDX" | u32 footer_size | u64 row_count | u64 xxh64(footer without the last 8 bytes)
```

The trailer is the last 24 bytes of the file. `footer_size` is the size of the whole footer. P follows from the space left. With `NO_FILE_INDEX`, P = 0. Reject a remainder that is not a multiple of 16, a first
entry whose row is not 0, rows that decrease or exceed `row_count`, offsets that do not increase or lie outside the packets.

Packets end where, instead of a packet header, `BIDX`, `BID2` or the end of the file follows.

## 9. Examples

**Metadata payload** with `bcsv.col.1.unit` = "m/s", `bcsv.col.2.unit` = "Pa", `ok` = true, `run` = INT64 −2 (53 bytes). The second key shares 9 bytes with the first (`24` = vle(9)).

```
04 00 00 00
00 3c 62 63 73 76 2e 63 6f 6c 2e 31 2e 75 6e 69 74 05 0c 6d 2f 73
24 18 32 2e 75 6e 69 74 05 08 50 61
00 08 6f 6b 01 04 01
00 0c 72 75 6e 02 04 03
```

**Section** METADATA, RAW, with this payload (73 bytes): `02 00 00 00  35 00 00 00  35 00 00 00`, the payload, `c4 2f 20 b2 cc 2d 2f bb`.

**Section** SCHEMA for the columns t (INT64), v (DOUBLE), s (STRING) (34 bytes):

```
01 00 00 00  0e 00 00 00  0e 00 00 00  03 00  08 0a 0b  01 00 01 00 01 00  74 76 73  e6 5c d4 1d d2 2b b2 4d
```

**Section** with LZ4, for decoding only, because the compressed bytes depend on the LZ4 version. Content: 20 entries `k00` … `k19`, each the STRING "value" (R = 207, S = 68):

```
02 01 00 00 cf 00 00 00 44 00 00 00 f5 04 14 00 00 00 00 0c 6b 30 30 05 14 76 61 6c 75 65 08 04
31 0a 00 15 32 0a 00 15 33 0a 00 15 34 0a 00 15 35 0a 00 15 36 0a 00 15 37 0a 00 15 38 0a 00 13
39 0a 00 3f 04 08 31 65 00 4a 50 76 61 6c 75 65 6c 52 4a f1 43 28 68 4b
```

**DELTA003**, columns INT64, BOOL, DOUBLE, STRING; five rows of one packet:

| Row | Bytes | Reading |
|---|---|---|
| 5, true, 1.5, "idle" | `25 03` `0a` `00 00 00 00 00 00 f8 3f` `24 69 64 6c 65` | key row: bool 1, codes 2, 9, 1; literal of 4 bytes, entry 0 |
| 5, true, 1.5, "idle" | `01` | bool 1, no activation |
| 6, false, 1.5, "run" | `02` `08 00 02 04 01` `02` `1c 72 75 6e` | bool 0, activation: slot 0 with code 2, slot 2 with code 1; delta +1; literal, entry 1 |
| 7, false, 1.5, "idle" | `22` `00` | INT64 code 1 (+1 again), string = entry 0, no activation |
| 8, true, 2.0, "run" | `63` `04 04 09` `08` `00 00 00 00 00 00 f8 7f` | string = entry 1; slot 1 becomes active with code 9 |

After the last row all slots are active, so rows from here on have no activation bit.
