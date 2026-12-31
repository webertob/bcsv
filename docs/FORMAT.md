# BCSV 1.6 file format

This is the reference for writing a decoder, complete in itself: what 1.6 writes, and every older file that a 1.6 program must read. Reasons are in the [ADRs](adr/README.md), not here.

**Status:** draft for 1.6.0; final when rc.1 is tagged. The hex examples are test vectors.

## 1. Conventions

- All integers are little-endian. Bits are counted from the least significant bit of the first byte.
- `a | b` means b follows a. `n × x` means x repeated n times. Sizes are in bytes.
- `vle(x)`: the low 2 bits hold the byte count − 1, the remaining bits hold x. 1 byte for x < 2^6, 2 for x < 2^14, 3 for
  x < 2^22, 4 for x < 2^30. A writer uses the shortest form. In code: `vleEncode<uint32_t, true>`.
- `vlen(x)`: the same with 3 length bits, 1–8 bytes, for row lengths. In code: `vleEncode<uint64_t, true>`. A decoder
  accepts longer forms than the shortest, except for `vle` in metadata (5) and for length 0 in a stream (6).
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
| 15 | 1 | compression level 0–9; a decoder only distinguishes 0 = not compressed from the others |
| 16 | 2 | flags |
| 18 | 2 | column count N |
| 20 | 4 | packet size limit, at most 2^30: a packet gets no more rows when its rows with their lengths (batch: before compression) have this size, or earlier |

> **Promise for every later 1.x version:** a file starts with `BCS1`, and the creation time and the three version bytes stay at offsets 4 and 12. So every program from 1.5.27 on can name the
> version of a file that it cannot read. `BCS2` is reserved for 2.0.

Check in this order, and interpret nothing else before the last check:

1. **Magic.** Neither of the two: not a BCSV file.
2. **`BCSV` only:** the file may have one of the headers of the releases 1.0 to 1.2 (appendix A).
3. **Version.** A magic that does not fit the version is damage: `BCS1` stands for 1.6 and later, `BCSV` for 1.0 to 1.5. Then refuse a file
   whose major is not 1 or whose minor is newer than the reader's, and name its version.
4. **Flags** (2.2), then the packet size limit.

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
header          := fixed(24) ( schema_block(N) | section(SCHEMA) ) [ section(METADATA) ] u32 xxh32(all bytes before it)
schema_block(N) := N × u8 type | N × u16 name_length | names (UTF-8)
```

- `SCHEMA_SECTION` says which form the schema has. The payload of the section is `schema_block(N)`; reject it if its size does not match N and the name lengths exactly. A writer uses the section only if it is
  smaller than the plain block.
- `HEADER_METADATA` says whether the metadata section is there.
- An empty name means `Column_<index>`. The names of a file are at most 16 MiB together. A decoder does not check that they are valid UTF-8 or differ.
- Types 12–14 are only in `BCS1` files. Reject them in `BCSV` files, and 15–254 in both.
- **Header checksum.** It protects the flags, the types and the names, without which every value would be wrong. Read the parts by their
  sizes, then check it, and interpret their content only after that. Reject the file if it does not match.
- The first packet, or the first row of a stream, starts right after the checksum.
- `BCSV` files have neither section and no header checksum.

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

A writer does not store a key in both header and footer. If a file has it in both, the footer's value counts.

Keys that start with `bcsv.` are reserved. A decoder accepts all of them, with any type and column index. Known ones: `bcsv.col.<i>.<attribute>` with
`<i>` = column index in decimal without leading zeros, and `bcsv.provenance.<name>`. The keys that writers set today:

| Key | Type |
|---|---|
| `bcsv.col.<i>.unit`, `.description` | STRING |
| `bcsv.col.<i>.index`, `.volatile`, `.monotonic`, `.ordered`, `.source_nullable` | BOOL |
| `bcsv.col.<i>.nulls_filled` | UINT64 |
| `bcsv.provenance.source_path`, `.source_sha256`, `.converter`, `.null_policy` | STRING |

## 6. Rows, packets, blocks

```
packet, row-framed := packet_header | n × ( vlen(length) | row ) | vlen(0x3FFFFFFF) | u64 xxh64
packet, batch      := packet_header | u32 raw_size | u32 stored_size | block | u64 xxh64
packet_header      := "PKCT" | u64 first_row | u32 xxh32(the 12 bytes before)
stream row         := vlen(length) | row | u32 xxh32(the stored bytes of the row)
```

- `first_row` is the number of rows in all packets before. Reject a packet with another one: packets are missing or doubled. A packet can be empty (n = 0).
- Row-framed: the checksum covers everything after the packet header up to and including the end marker. With level > 0, in packets and in streams, each row is one LZ4 block, and `length` is the
  size of the block. It may refer to the last 64 KiB of the decompressed rows before it in the packet or stream, one behind the other without their lengths. The size of the decompressed row is not stored.
- Batch: the block decompresses to `n × ( vlen(length) | row ) | vlen(0x3FFFFFFF)` and nothing more. The checksum covers the decompressed bytes. The rows in it are not compressed one by one.
- **Limits.** A row has at most 2^24 − 2 bytes, and as an LZ4 block at most 16843023. Reject a longer one.
- Length 0, without anything after it (in a stream no checksum either), means "same row as before" in ZOH001 files, but not for the first row of a packet or stream. In a file without columns, or
  with only VOID columns, it is an empty row. Otherwise reject it. In a stream it must be the one byte 00.
- **Batch sizes.** Reject before allocating: `raw_size` = 0 or above packet size limit + 16777230 (one row more); `raw_size` > 255 · `stored_size` + 16 for LZ4, or
  > (`stored_size` / 4 + 1) · 128 KiB for zstd. The block must give exactly `raw_size` bytes.
- **zstd block:** exactly one zstd frame whose content size is stored in the frame and equals `raw_size`. Decompress in one call into a buffer of `raw_size`; then the window size in the frame
  needs no memory.

A packet starts with fresh codec state. A stream file is one packet in this sense.

### 6.1 Row encodings FLAT001 and ZOH001

Numbers have no padding. A VOID column takes no bytes in any row encoding, and no bits except in the head of ZOH001. Strings have at most 65535 bytes of any content.

```
FLAT001 row := bits | scalars | n_strings × u16 length | string bytes
ZOH001 row  := head | cells
```

- **FLAT001.** `bits`: the values of the BOOL columns, one bit each, filled up to whole bytes. `scalars`: the values of all other columns that are not STRING. Everything is in **column order**.
- **ZOH001.** `head` has first the values of the BOOL columns, one bit each in column order, then one bit per slot, 1 = changed, in **slot order** (7.1), then one bit
  per VOID column, which means nothing (writers set it); it is filled up to whole bytes.
  `cells`: the new values of the changed slots, in the same order; a string is `u16 length | bytes`. In the first row of a packet all slots are changed; reject it otherwise. A row that equals the one before
  has length 0. A row in which only a BOOL column changes has a head without changed slots.

A row ends with its last cell. Reject bytes left over, except in a FLAT001 row in which a string has the length 65535: up to 1.5.9, a row with a longer string held the first 65535 bytes of it, but was
as long as with the whole string. The fill bits are 0; readers do not check them.

### 6.2 Where the data end

**A file that simply ends is normal**, not damage: its writer was interrupted. Deliver all complete rows and report no error. This is the case if the file ends

- behind a packet or a row of a stream,
- inside a packet header, packet, row or footer, if everything before is valid. The complete rows of a cut row-framed packet are delivered without its checksum. A cut batch packet has none,
- with zero bytes behind the last complete packet, footer or row of a stream, which a power loss can leave.

A zero byte is a row of length 0. So in a ZOH001 stream, and behind the rows of a cut row-framed ZOH001 packet, such zero bytes cannot be told from repeated rows, and are read as such.

Everything else is damage and must be reported: what is all there but does not match its checksum or this description, such as a batch packet without its end marker; a packet that is cut although another packet or a footer follows; zero bytes where a row or the end
marker of a packet should be; other bytes where a packet or footer should start.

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

Each STRING column has a dictionary. Entries are numbered from 0. After each literal that is not empty both sides do the same:

- If the dictionary is open and with this literal it has at most 4096 entries and 65536 bytes, **and** all dictionaries together have at most 65536 entries and 4 MiB, append the literal.
- Otherwise close this dictionary until the packet ends. It keeps its entries and gets no new ones, even if a later literal would fit.

An empty literal changes nothing: it gets no number and closes no dictionary.

### 7.5 Encoder

An encoder must: use code 0 if the bits are unchanged; else code 1 if it is not the key row, previous + gradient is not NaN and has exactly the new bits; else the fewest delta bytes (at least 1).
It must use a dictionary entry if there is one, and activate only slots that change. The empty string never has an entry, so a change to it is always a literal. NaN sums are excluded because their bits differ between processors.

### 7.6 Decoder checks

Reject: a row that ends too early; bytes left over; fill bits that are not 0; a code above size + 1; code 1 for a numeric slot in the key row; a slot number too large or already active; code 0 in the
activation list; n = 0; a literal above 65535 bytes; a dictionary entry that does not exist.

A decoder accepts every other valid coding that an encoder must not write, e.g. a `vle` or a delta with unneeded bytes, or a literal that is already in the
dictionary; it becomes a further entry (within the limits of 7.4).

After a rejected row the state is unknown. All further rows of the packet are invalid.

### 7.7 Row encoding DELTA002

Slots, codes, cells and gradients are those of DELTA003, but every row codes all slots, as a key row does. There is no activation and no dictionary.

```
row := head | cells of the numeric slots | ( u16 length | bytes ) of each changed string
```

`head`: one bit per BOOL column, one code per numeric slot, one bit per STRING column (1 = changed), all in slot order and filled up with 0 bits to whole bytes. State at the start of a packet: previous
values 0, gradients 0. In the first row all strings are changed; reject it otherwise, and any row with bytes left over.

The gradient of the first row is not used: code 1 occurs only from the third row of a packet on.

## 8. Footer

```
footer  := "BIDX" | P × entry | trailer                         no footer metadata; the 1.5 form
         | "BID2" | section(METADATA) | P × entry | trailer
entry   := u64 packet_offset | u64 first_row
trailer := "EIDX" | u32 footer_size | u64 row_count | u64 xxh64(footer without the last 8 bytes)
```

The trailer is the last 24 bytes of the file. A file without `EIDX` there has no complete footer (6.2). `footer_size` is the size of the whole footer, which is therefore smaller than 4 GiB. P follows from the space left. Reject a remainder that is not a multiple of 16, a first
entry whose row is not 0 or whose offset is not the end of the header, rows that decrease or exceed `row_count`, offsets that do not increase, and packets that reach into the footer.
Several entries with the same row are empty packets. A `row_count` above the rows in the packets is an error, too: packets are missing. A smaller one is not: `bcsvRepair` up to 1.5.24 wrote such footers,
and the packets count. A reader needs the footer only for its metadata and to find a packet by row; the rows before a damaged footer are good.

A writer writes no entries, P = 0, with `NO_FILE_INDEX`. A reader uses entries in such a file like any others: `bcsvRepair` up to 1.5.27 wrote them.

Packets end where, instead of a packet header, `BIDX`, `BID2` or the end of the file follows.

## 9. Example

A complete file, 279 bytes: columns `t` INT64, `on` BOOL, `v` DOUBLE, `state` STRING; DELTA003, not compressed, creation time 0; five rows in one packet.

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

**Header checksum** (offset 118):

```
d6 6c 52 90
```

**Packet** (offset 122): header, five rows with their lengths, end marker, checksum:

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

**Footer** (offset 199) with the metadata `rows_ok` = UINT64 5 and one index entry (packet at 122, first row 0):

```
42 49 44 32
02 00 00 00 10 00 00 00 10 00 00 00 01 00 00 00 00 1c 72 6f 77 73 5f 6f 6b 03 04 05 fd bf c3 4f 28 93 48 66
7a 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
45 49 44 58 50 00 00 00 05 00 00 00 00 00 00 00 00 d2 24 40 f9 0e d6 1c
```

**A SCHEMA section with LZ4**, for decoding only, because the compressed bytes depend on the LZ4 version. Content: 12 DOUBLE columns `sensor_00_x` … `sensor_11_x` (R = 168, 90 bytes in all):

```
01 01 00 00 a8 00 00 00 46 00 00 00 17 0a 01 00 2f 0b 00 02 00 03 b4 73 65 6e 73 6f 72 5f 30 30
5f 78 0b 00 16 31 0b 00 16 32 0b 00 16 33 0b 00 16 34 0b 00 16 35 0b 00 16 36 0b 00 16 37 0b 00
16 38 0b 00 15 39 0b 00 15 31 6e 00 50 5f 31 31 5f 78 08 9e b3 21 f1 6c 71 80
```

## Appendix A. Files of the releases 1.0 to 1.4

All have the magic `BCSV`. **Releases 1.3.0 to 1.4.3** write the 24-byte header with version 1.4.0 and the packets of 1.5; nothing special is needed.
**Releases 1.0 to 1.2** have a shorter header with the version at offset 4. Only release 1.2 is read:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `BCSV` |
| 4 | 3 | version, not reliable |
| 7 | 1 | compression level |
| 8 | 2 | flags: bits 0 to 2 as in 2.2; ignore the others |
| 10 | 2 | column count N, not 0 |
| 12 | 4 | packet size |
| 16 | | N types as u8; then N × u16 name length; then the names |

**Which header is it?** Byte 4 = 0 or 1 and bytes 10–11 not 0: a short header. (In the 24-byte header, bytes 10–11 are the top of the creation time and always 0.) It is a file of release 1.2 if this layout fits: all types are
≤ 11 or VOID, the packet size is within its limit, and a packet header with a correct checksum or the footer follows
the names; in stream mode, which 1.0 and 1.1 did not have, anything may follow. The end of the file is not enough, because files of 1.0 and 1.1 without rows end there and their sizes can fit by chance. Otherwise it is refused as a file of release 1.0 or 1.1, which used 16-bit type codes. The version bytes do not tell: releases built
without git stamp other numbers than tagged ones.

**Release 1.2:** packets, rows and footer are those of 1.5.

## Appendix B. What a 1.5-compatible file is

A file that every 1.5.x program can read: magic `BCSV`, version 1.5.0, flags only from the bits 0–4, plain schema block with types up to 11 or VOID, no header checksum, rows FLAT001, ZOH001 or DELTA002, blocks LZ4 or not compressed, footer `BIDX`.
