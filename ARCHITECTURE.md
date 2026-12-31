# BCSV Architecture

How the library is built, and why. The bytes of a file are specified in
**[docs/FORMAT.md](docs/FORMAT.md)**; this document adds only the two row
encodings that FORMAT.md leaves to it ([FLAT001 and ZOH001](#row-encodings-flat001-and-zoh001)).

| For | Read |
|---|---|
| The file format: header, metadata, packets, footer, DELTA003 | [docs/FORMAT.md](docs/FORMAT.md) |
| The APIs of C++, C, Python and C# | [docs/API_OVERVIEW.md](docs/API_OVERVIEW.md) |
| Which header does what | [SKILLS.md](SKILLS.md#source-file-inventory-includebcsv) |
| Version and compatibility rules | [VERSIONING.md](VERSIONING.md) |
| Single decisions with their alternatives | [docs/adr/](docs/adr/README.md) |

## Goals

- **As simple as CSV.** The schema is in the file; there are no schema files.
- **Streaming.** Rows are written and read one at a time, in memory that does not
  grow with the file.
- **Constant time per row**, for recording in real time.
- **Crash resilient.** What was written before an interruption can be read.
- **Small** for time series: values that repeat or change little cost little.
- **Portable** C++20, down to embedded Linux.

Design targets: 1000 channels at 1 kHz on a Cortex-M4, at 10 kHz on a Cortex-M7
or a small ARM Linux board, and a million rows per second on a desktop. The
microcontroller targets need an [embedded profile](#embedded-portability) that
does not exist yet. Measured figures are in
[benchmark/](benchmark/README.md).

## Parts

```text
Writer ── Layout + Row ──▶ row codec ──▶ file codec ──▶ stream
Reader ◀─ Layout + Row ◀── row codec ◀── file codec ◀── stream
                 FileHeader (schema, metadata)     FileFooter (index, metadata)
```

- **`Layout` and `Row`** hold the schema and the values in memory: bits for BOOL,
  one byte buffer for numbers, one vector for strings. They know nothing about the
  format on disk. `LayoutStatic` and `RowStatic` do the same with types that are
  known at compile time.
- **Row codecs** turn a row into bytes and back.
- **File codecs** frame those bytes in packets or as a stream, compress them, and
  add checksums.
- **Header and footer** are read and written by `FileHeader` and `FileFooter`.
- **`convertFile()`** writes a file again with other codecs or metadata, and is
  the only code that writes a header of 1.5.

The flags and the compression level in the header select both codecs, never the
version number.

### Row codecs

| Codec | Name | Stores per row |
|---|---|---|
| `RowCodecFlat001` | `flat` | every value |
| `RowCodecZoH001` | `zoh` | the values that changed |
| `RowCodecDelta002` | `delta` (default) | for each column nothing (same value, or same step as before) or the shortest difference |
| `RowCodecDelta003` | `delta_sparse` | as `delta`; nothing for a column that has not changed in this packet, and a reference for a string that comes again |

A writer takes its row codec as a template argument (`visitWriter()` picks one at
run time). A reader picks it from the file flags through `RowCodecDispatch`, one
indirect call per row.

All codecs have the same life cycle: `setup(layout)` once, `reset()` at the start
of each packet, then `serialize()` or `deserialize()` per row. A codec is
stateful and belongs to one writer or reader. While it exists it holds a
`LayoutGuard`, so the columns of the layout cannot be added, removed or retyped.

### File codecs

| Codec | Name | Selected by | Framing and compression |
|---|---|---|---|
| `FileCodecStream001` | `stream` | `STREAM_MODE`, level 0 | rows with a checksum each |
| `FileCodecStreamLZ4001` | `stream_lz4` | `STREAM_MODE` | the same, each row an LZ4 block that may refer to earlier rows |
| `FileCodecPacket001` | `packet` | level 0 | packets with a checksum |
| `FileCodecPacketLZ4001` | `packet_lz4` | level > 0 | packets, rows compressed as in `stream_lz4` |
| `FileCodecPacketBatch001` | `packet_lz4_batch` (default) | `BATCH_COMPRESS`, level > 0 | one LZ4 block per packet, on a background thread |
| `FileCodecPacketBatch001` | `packet_zstd_batch` | the same with `ZSTD_COMPRESS` | one zstd frame per packet |

Packets are independent of each other: each starts with fresh codec state, so a
damaged packet does not spoil the next and a reader can seek to any of them. The
default packet size is 8 MiB (`Writer::open(blockSizeKB)`, 64 KiB to 1 GiB).

The batch codec is the only part with a thread of its own; see
[docs/THREAD_SAFETY.md](docs/THREAD_SAFETY.md).

### Reading

`Reader` reads in sequence. `ReaderDirectAccess` also reads by index: it takes
the packet index from the footer, or walks the packets once if a file has none,
and caches one packet.

A file that simply ends was interrupted, and all its complete rows are delivered.
A packet, row or footer that is all there but does not match its checksum is
damaged, and an error. `codec_file/file_end.h` decides between the two, once,
where reading stops.

## Row encodings FLAT001 and ZOH001

Numbers are little-endian and packed without alignment. FLOAT16 is stored as
UINT16 and both FLOAT8 types as UINT8.

### FLAT001

```text
row := bits | scalars | n_strings × u16 length | string bytes
```

- `bits`: one bit per BOOL column, in column order, filled up to whole bytes.
- `scalars`: the values of all other non-string columns, in column order.
- Then the lengths of all string columns, and then their bytes, in column order.

A section without content takes no bytes.

### ZOH001

```text
row := head | cells
```

- `head` has one bit per column, filled up to whole bytes. The first bits are the
  **values** of the BOOL columns, in column order. The following bits say which
  of the other columns changed, grouped by type in the order UINT8, UINT16,
  UINT32, UINT64, INT8, INT16, INT32, INT64, FLOAT, DOUBLE, STRING, and by column
  index within a type.
- `cells` holds the changed values in the order of their bits. A string is
  `u16 length | bytes`.
- The first row of a packet has all change bits set.
- A row that equals the row before it is stored as length 0, without a head.

## Why

- **LZ4 by default, zstd on request.** LZ4 is small enough for embedded targets
  and decompresses fast; zstd makes smaller files
  ([ADR-0013](docs/adr/0013-zstd-as-block-compressor.md)).
- **Packets** isolate damage, allow seeking and bound the memory of a reader.
- **xxHash** checksums on rows or packets, the footer and the header: fast and
  without a dependency.
- **A header-based C++ library** has no C++ ABI to keep and lets the compiler
  optimise across the codecs. It is not a single header: it needs the generated
  version header and the bundled LZ4, zstd and xxHash. For other languages and a
  stable ABI there is the C library.
- **A new feature that changes the file needs a new minor version**, which older
  programs refuse as a whole, so they never misread it.

## Embedded portability

BCSV needs a C++20 standard library with `<span>`, `<bit>`, `<concepts>` and
`<stop_token>` and a filesystem; see the
[toolchain table](README.md#minimum-toolchain-requirements). Embedded Linux
(STM32MP, Zynq, Kria, Versal, Raspberry Pi) is supported. CMake cross-compilation
is the recommended way; `BCSV_ENABLE_ZSTD=OFF` and `BCSV_ENABLE_BATCH_CODEC=OFF`
leave out zstd and the background thread.

Bare metal and RTOS targets (STM32F4/F7/H7, Cortex-R5F) are **not supported**:

| Needed today | Missing there |
|---|---|
| `std::fstream` in readers and writers | a filesystem |
| `<iostream>` in the core headers | flash and RAM for it |
| C++ exceptions | often built with `-fno-exceptions` |
| `std::vector`, `std::string` | a heap that may be used freely |

An embedded profile would need an I/O abstraction, error codes instead of
exceptions, and optionally fixed-size buffers.

## Not decided yet

A columnar packet layout ("Packet002"), a null type and the magic `BCS2` are
reserved for 2.0.0. Open ideas are in [ToDo.md](ToDo.md).
