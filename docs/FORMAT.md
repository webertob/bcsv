# BCSV 1.6 file format

This is the reference for writing a decoder. It covers everything 1.6 adds, the parts of 1.5 around it, and in the appendix the older files that a 1.6 program must read. The row
encodings `FLAT001` and `ZOH001` are described in [ARCHITECTURE.md](../ARCHITECTURE.md). Reasons are in the [ADRs](adr/README.md), not here.

**Status:** draft for 1.6.0; final when rc.1 is tagged. The hex examples are test vectors.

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
| 0 | 4 | file magic: `BCS1` = 42 43 53 31 for 1.6 and later 1.x; `BCSV` = 42 43 53 56 up to 1.5 |
| 4 | 8 | creation time, seconds since 1970, 0 = unknown |
| 12 | 3 | version: major, minor, patch |
| 15 | 1 | compression level 0–9, 0 = not compressed |
| 16 | 2 | flags |
| 18 | 2 | column count N |
| 20 | 4 | packet size limit |

> **Promise for every later 1.x version:** a file starts with `BCS1`, and the creation time and the three version bytes stay at offsets 4 and 12. So every program from 1.5.27 on can name the
> version of a file that it cannot read. `BCS2` is reserved for 2.0.

Check in this order, and interpret nothing else before the last check:

1. **Magic.** Neither of the two: not a BCSV file.
2. **`BCSV` only:** the file may have one of the headers of the releases 1.0 to 1.2 (appendix A).
3. **Version.** `BCS1`: refuse a file whose major is not 1 or whose minor is newer than the reader's, and name its version. Then reject a minor below 6. `BCSV`: reject a major other than 1 and a minor above 5.
   A magic that does not fit the version is damage.
4. **Flags** (2.2).

### 2.2 Flags

| Bit | Name | Meaning |
|---|---|---|
| 0x0001 | `ZERO_ORDER_HOLD` | rows are ZOH001 |
| 0x0002 | `NO_FILE_INDEX` | the footer has no index entries |
| 0x0004 | `STREAM_MODE` | no packets, no footer |
| 0x0008 | `BATCH_COMPRESS` | each packet is one compressed block (if level > 0 and not stream mode) |
| 0x0010 | `DELTA_ENCODING` | rows are DELTA002 |
| 0x0020 | `SCHEMA_SECTION` | the schema is a section (3) |
| 0x0040 | `DELTA_SPARSE` | rows are DELTA003 |
| 0x0080 | `ZSTD_COMPRESS` | the blocks are zstd instead of LZ4 |
| 0x0100 | `HEADER_METADATA` | a METADATA section follows the schema (3) |

Without a row-codec bit, rows are FLAT001. Flags alone select the codecs; the version does not.

- `BCSV` files: ignore bits 5–15; writers up to 1.5.26 stored whatever the caller passed. If `DELTA_ENCODING` and `ZERO_ORDER_HOLD` are both set, `DELTA_ENCODING` wins.
- `BCS1` files: reject unknown bits; more than one of the three row-codec bits; `ZSTD_COMPRESS` unless `BATCH_COMPRESS` is set,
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

```
header          := fixed(24) ( schema_block(N) | section(SCHEMA) ) [ section(METADATA) ]
schema_block(N) := N × u8 type | N × u16 name_length | names (UTF-8)
```

- `SCHEMA_SECTION` says which form the schema has. The payload of the section is `schema_block(N)`; reject it if its size does not match N and the name lengths exactly. A writer uses the section only if it is
  smaller than the plain block.
- `HEADER_METADATA` says whether the metadata section is there.
- An empty name means `Column_<index>`. The names of a file are at most 16 MiB together.
- The first packet, or the first row of a stream, starts right after the header.
- `BCSV` files have neither section.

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
2. R is above the limit: SCHEMA 3 · N + 16 MiB, METADATA 32 MiB;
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

## 9. Example

A complete file, 275 bytes: columns `t` INT64, `on` BOOL, `v` DOUBLE, `state` STRING; DELTA003, not compressed, creation time 0; five rows in one packet.

**Fixed header** (offset 0). Flags 0x0140 = `DELTA_SPARSE`, `HEADER_METADATA`:

```
42 43 53 31 00 00 00 00 00 00 00 00 01 06 00 00 40 01 04 00 00 00 01 00
```

**Schema block** (offset 24), plain:

```
08 00 0a 0b 01 00 02 00 01 00 05 00 74 6f 6e 76 73 74 61 74 65
```

**Header metadata** (offset 45): `bcsv.col.0.unit` = "ms", `bcsv.col.2.unit` = "m/s", `ok` = true, `run` = INT64 −2. RAW section of 73 bytes. The second key shares 9 bytes with the first
(`24` = vle(9)).

```
02 00 00 00 35 00 00 00 35 00 00 00
04 00 00 00
00 3c 62 63 73 76 2e 63 6f 6c 2e 30 2e 75 6e 69 74 05 08 6d 73
24 18 32 2e 75 6e 69 74 05 0c 6d 2f 73
00 08 6f 6b 01 04 01
00 0c 72 75 6e 02 04 03
db 50 11 a5 89 a3 a4 e8
```

**Packet** (offset 118): header, five rows with their lengths, end marker, checksum:

```
50 4b 43 54 00 00 00 00 00 00 00 00 a4 28 bf b8
80 25 03 0a 00 00 00 00 00 00 f8 3f 24 69 64 6c 65
08 01
58 02 08 00 02 04 01 02 1c 72 75 6e
10 22 00
68 63 04 04 09 08 00 00 00 00 00 00 f8 7f
fc ff ff ff 01
c3 75 91 5d 2c 49 4b 6d
```

| Row | Bytes | Reading |
|---|---|---|
| 5, true, 1.5, "idle" | `25 03` `0a` `00 00 00 00 00 00 f8 3f` `24 69 64 6c 65` | key row: bool 1, codes 2, 9, 1; literal of 4 bytes, entry 0 |
| 5, true, 1.5, "idle" | `01` | bool 1, no activation |
| 6, false, 1.5, "run" | `02` `08 00 02 04 01` `02` `1c 72 75 6e` | bool 0, activation: slot 0 with code 2, slot 2 with code 1; delta +1; literal, entry 1 |
| 7, false, 1.5, "idle" | `22` `00` | INT64 code 1 (+1 again), string = entry 0, no activation |
| 8, true, 2.0, "run" | `63` `04 04 09` `08` `00 00 00 00 00 00 f8 7f` | string = entry 1; slot 1 becomes active with code 9 |

After the last row all slots are active, so further rows would have no activation bit.

**Footer** (offset 195) with the metadata `rows_ok` = UINT64 5 and one index entry (packet at 118, first row 0):

```
42 49 44 32
02 00 00 00 10 00 00 00 10 00 00 00 01 00 00 00 00 1c 72 6f 77 73 5f 6f 6b 03 04 05 fd bf c3 4f 28 93 48 66
76 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
45 49 44 58 50 00 00 00 05 00 00 00 00 00 00 00 27 f5 e4 57 f2 39 c1 ee
```

**A SCHEMA section with LZ4**, for decoding only, because the compressed bytes depend on the LZ4 version. Content: 12 DOUBLE columns `sensor_00_x` … `sensor_11_x` (R = 168, 90 bytes in all):

```
01 01 00 00 a8 00 00 00 46 00 00 00 17 0a 01 00 2f 0b 00 02 00 03 b4 73 65 6e 73 6f 72 5f 30 30
5f 78 0b 00 16 31 0b 00 16 32 0b 00 16 33 0b 00 16 34 0b 00 16 35 0b 00 16 36 0b 00 16 37 0b 00
16 38 0b 00 15 39 0b 00 15 31 6e 00 50 5f 31 31 5f 78 08 9e b3 21 f1 6c 71 80
```

## Appendix A. Files of the releases 1.0 to 1.4

All have the magic `BCSV`. **Releases 1.3.0 to 1.4.3** write the 24-byte header with version 1.4.0 and the packets of 1.5; nothing special is needed.
**Releases 1.0 to 1.2** have a shorter header with the version at offset 4:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `BCSV` |
| 4 | 3 | version |
| 7 | 1 | compression level |
| 8 | 2 | flags: bit 0 = `ZERO_ORDER_HOLD`; 1.2 also bits 1 and 2 as in 2.2 |
| 10 | 2 | column count N, not 0 |
| 12 | 4 | packet size; **missing in 1.0** |
| 12 or 16 | | N types, u16 in 1.0 and 1.1, u8 in 1.2; then N × u16 name length; then the names |

**Which header is it?** Byte 4 = 1 and bytes 10–11 not 0: a short header. (In the 24-byte header, bytes 10–11 are the top of the creation time and always 0.) If the version is 1.3, it is a file of release 1.2.
Otherwise it is 1.0 or 1.1: take the one of the two layouts whose types are all ≤ 11 and that ends exactly at `PKCT` or at the end of the file. The version bytes do not tell: release 1.0.0 and release 1.1.0 can both say 1.1.0,
and 1.1 built without git says 1.0.3.

**Release 1.2:** packets, rows and footer are those of 1.5.

**Releases 1.0 and 1.1:** no footer. Packets until the end of the file:

```
packet := "PKCT" | u32 stored_size | u64 first_row | u32 row_count | u32 crc32 | (row_count - 1) × u16 length | block
```

`crc32` (as in zlib) covers the whole packet with this field set to 0. `block` has `stored_size` bytes: one LZ4 block if the level is above 0, else the rows themselves. The last row takes what is left.
A row, columns in their order:

- Without `ZERO_ORDER_HOLD`: all columns with their natural size and without padding, BOOL as one byte, STRING as u32 with the offset from the start of the row in the upper and the length in the lower 16 bits; then the text.
- With `ZERO_ORDER_HOLD`: length 0 = same as the row before, also across packets. Otherwise N bits, padded to bytes: the value of a BOOL column, "changed" for all others; then each changed column, STRING as
  `u16 length | text`. An unchanged column keeps its value, at the start of the file 0 or the empty string.

## Appendix B. What a 1.5-compatible file is

A file that every 1.5.x program can read: magic `BCSV`, version 1.5.0, flags only from the bits 0–4, plain schema block with types up to 11 or VOID, rows FLAT001, ZOH001 or DELTA002, blocks LZ4 or not compressed, footer `BIDX`.
