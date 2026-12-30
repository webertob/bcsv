# BCSV Architecture & Requirements

**Binary CSV for Time-Series Data**  
Technical design, requirements, and implementation roadmap

---

## Table of Contents

1. [Design Philosophy](#design-philosophy)
2. [Performance Requirements](#performance-requirements)
3. [User Requirements](#user-requirements)
4. [File Format Specification](#file-format-specification)
5. [Implementation Roadmap](#implementation-roadmap)
6. [Design Decisions](#design-decisions)
7. [Optimization Techniques](#optimization-techniques)
8. [Platform & Toolchain Requirements](#platform--toolchain-requirements)

---

## Design Philosophy

### Core Principles

**1. Simplicity First**
- No schema definition files (unlike Protocol Buffers, FlatBuffers)
- Define data structures directly in code (C++, Python, C#)
- Self-documenting files (header contains all type information)
- Feel natural to programmers familiar with CSV

**2. Streaming Architecture**
- Process files larger than available RAM
- Read/write row-by-row without full file buffering
- Constant-time operations for real-time recording
- Support embedded platforms with limited memory

**3. Time-Series Optimized**
- Efficient compression for constant values (Zero-Order Hold)
- Binary waveform compression
- Sparse recording/event-based data
- Timestamp and counter column optimizations

**4. Crash Resilience**
- Retrieve data from incomplete/interrupted writes
- Read up to last fully written packet
- Packet-based architecture for fault isolation
- Checksum validation for data integrity

**5. Performance Balance**
- Compression vs computation trade-off
- Storage efficiency vs access speed
- Sequential optimization with acceptable random access

---

## Performance Requirements

### Target Platforms & Workloads

| Platform | CPU | RAM | Target Workload |
|----------|-----|-----|-----------------|
| **STM32F4** | 168 MHz Cortex-M4 | 192 KB | 1000 channels @ 1 KHz |
| **STM32F7** | 216 MHz Cortex-M7 | 512 KB | 1000 channels @ 10 KHz |
| **Zynq-7000** | Dual ARM A9 @ 866 MHz | 512 MB | 1000 channels @ 10 KHz |
| **Raspberry Pi** | ARM A53/A72 | 1-8 GB | 1000 channels @ 10 KHz |
| **Desktop (Zen3)** | 3.5+ GHz | 16+ GB | ≥1M rows/sec processing |

### Performance Targets

#### Sequential Recording

| Metric | Target | Status | Notes |
|--------|--------|--------|-------|
| **STM32F4 throughput** | 1000 ch @ 1 KHz | ✅ Achievable | 32-bit float per channel |
| **STM32F7 throughput** | 1000 ch @ 10 KHz | ✅ Achievable | With streaming compression |
| **Zynq/RPi throughput** | 1000 ch @ 10 KHz | ✅ Achievable | Dual-core ARM |
| **Write latency (P99)** | <1 ms | ✅ v1.3.0 | Streaming LZ4 |
| **Write latency (mean)** | <100 μs | ✅ Current | Batch compression |

#### File Size Efficiency

| Metric | Target | Status | Implementation |
|--------|--------|--------|----------------|
| **Idle file growth** | <1 KB/s (1000ch@10KHz) | ✅ With ZoH | Counter-only recording |
| **Compression ratio** | <30% of CSV | ✅ 12% default, 16–35% other codecs (medians, 1.5.26 report) | LZ4 + delta/ZoH |
| **ZoH compression** | <5% of CSV | ✅ 3-4% typical | Sparse/constant data |
| **Packet overhead** | <2% | ✅ 0.3-1% | 16-byte header per 8MB |

#### Read Performance

| Metric | Target | Status | Platform |
|--------|--------|--------|----------|
| **Desktop sequential** | ≥1M rows/sec | ✅ 5–14M (median per mode), 1.5M slowest | Zen3 CPU, 1.5.26 report |
| **Random access latency** | <10 ms | ✅ v1.3.0 | FileFooter + ReaderDirectAccess |
| **Decompression speed** | ≥500 MB/s | ✅ ~650 MB/s | LZ4 decompression |
| **Checksum validation** | ≥10 GB/s | ✅ ~13 GB/s | xxHash64 |

### Computational Complexity

| Operation | Complexity | Time (typical) | Memory |
|-----------|-----------|----------------|--------|
| **Write row** | O(columns) | 0.5-1.5 μs | Row buffer only |
| **Read row** | O(columns) | 0.4-1.0 μs | Row buffer only |
| **Compress packet** | O(packet_size) | 10-30 ms | 16 MB peak |
| **Decompress packet** | O(packet_size) | 5-15 ms | 16 MB peak |
| **Count rows** | O(packets) | <1 ms | Header only |
| **Random seek** | O(log packets) | <10 ms | Index + packet |

---

## User Requirements

### Functional Requirements

#### FR1: Schema Definition
- ✅ Define layout in code (no external schema files)
- ✅ Support 15 data types (bool, int8-64, uint8-64, float, double, string, float16, float8_e4m3, float8_e5m2)
- ✅ Column names embedded in file header
- ✅ Type enforcement for all rows (no mixed types per column)
- ✅ Maximum 65,535 columns per file

#### FR2: Data I/O
- ✅ Sequential row-by-row read/write
- ✅ Files larger than available RAM
- ✅ Random access by row index (`ReaderDirectAccess`)
- ✅ Crash recovery (read last complete packet)
- ✅ Append to existing files

#### FR3: Data Integrity
- ✅ Checksum validation (xxHash64)
- ✅ Packet-based fault isolation
- ✅ Detect corrupted packets
- ✅ Resilient mode (skip bad packets, continue reading)

#### FR4: Compression
- ✅ Automatic LZ4 compression
- ✅ Zero-Order Hold (ZoH) for constant values
- ✅ Streaming compression (v1.3.0)
- ✅ Variable-Length Encoding (via RowCodecDelta002)
- 🔄 Generic per-packet dictionary encoding, starting with strings (planned for v1.6.0; see `ToDo.md` / `DevelopmentTask_1.6.0.md`)

#### FR5: Multi-Language Support
- ✅ C++ (header-based C++20 library; CMake package + bundled LZ4/xxHash)
- ✅ C API (shared library `libbcsv_c_api` .dll/.so/.dylib)
- ✅ Python (pandas integration)
- ✅ C# (Unity integration)
- ✅ CLI tools (csv2bcsv, bcsv2csv)

### Non-Functional Requirements

#### NFR1: Usability
- **No external tools required** for schema generation
- **Single header include** for C++ usage
- **Self-documenting files** (schema in header)
- **Intuitive API** similar to CSV workflows
- **Comprehensive examples** and documentation

#### NFR2: Portability
- **C++20 standard** (no compiler-specific extensions)
- **Cross-platform** (Windows, Linux, macOS, embedded)
- **No external dependencies** (LZ4 and xxHash embedded)
- **Little-endian** file format (dominant platform)

#### NFR3: Maintainability
- **Header-based C++ library** (CMake target `bcsv::bcsv`, generated version header, bundled LZ4/xxHash)
- **Modern C++** (concepts, templates, smart pointers)
- **Comprehensive tests** (CI on manual dispatch/weekly schedule and every release packaging tag run)
- **Automated versioning** (`VERSION.txt` verified against git tags; release stamps checked)
- **CI/CD pipeline** (GitHub Actions hub-and-spoke release pipeline)

#### NFR4: Performance
- **Zero-copy design** where possible
- **Template metaprogramming** for compile-time optimization
- **Memory pooling** for packet buffers
- **SIMD-friendly** data layouts (future)
- **Profiling hooks** for optimization

---

## File Format Specification

### Wire format 1.5.x

Unchanged across every 1.5 release. Files of 1.6 start with the magic `BCS1`
instead of `BCSV`; everything else that 1.6 adds is in [docs/FORMAT.md](docs/FORMAT.md),
the reference for writing a decoder.

```
┌─────────────────────────────────────────────────────────┐
│                   File Header (24 + variable bytes)     │
│ ┌─────────────────────────────────────────────────────┐ │
│ │ Magic: "BCSV" (0x56534342)           4 bytes        │ │
│ │ Creation time: Unix epoch            8 bytes        │ │
│ │ Version: major.minor.patch           3 bytes        │ │
│ │ Compression level: 0-9               1 byte         │ │
│ │ Flags: FileFlags bitfield            2 bytes        │ │
│ │ Column count: N                      2 bytes        │ │
│ │ Packet size (bytes)                  4 bytes        │ │
│ │ ─── ConstSection (24 bytes) ─────────────────────── │ │
│ │ Column types: [UINT8] × N                           │ │
│ │ Column name lengths: [UINT16] × N                   │ │
│ │ Column names: concatenated UTF-8 strings            │ │
│ └─────────────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│                 Packet 1                                │
│ ┌─────────────────────────────────────────────────────┐ │
│ │ Packet Header (16 bytes)                            │ │
│ │  Magic: "PKCT" (0x54434B50)          4 bytes        │ │
│ │  First row index: UINT64             8 bytes        │ │
│ │  Checksum: xxHash32                  4 bytes        │ │
│ └─────────────────────────────────────────────────────┘ │
│                                                         │
│ ┌─────────────────────────────────────────────────────┐ │
│ │       Streaming LZ4 Compressed Payload              │ │
│ │  ┌───────────────────────────────────────────────┐  │ │
│ │  │  BLE(row_length) + Row 1 data                 │  │ │
│ │  │  BLE(row_length) + Row 2 data                 │  │ │
│ │  │  ...                                          │  │ │
│ │  │  BLE(row_length) + Row N data                 │  │ │
│ │  │  PCKT_TERMINATOR (0x3FFFFFFF)                 │  │ │
│ │  └───────────────────────────────────────────────┘  │ │
│ │  Each row: [bits_][data_][strg_lengths][strg_data]  │ │
│ │  ZoH rows: length = 0 (repeat previous)             │ │
│ └─────────────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────────────┘
[Packet 2 ... N — same structure]
┌─────────────────────────────────────────────────────────┐
│               File Footer (optional, 28 + N×16 bytes)   │
│ ┌─────────────────────────────────────────────────────┐ │
│ │ "BIDX" magic                         4 bytes        │ │
│ │ PacketIndexEntry × N:                               │ │
│ │   byte_offset (UINT64)              8 bytes each    │ │
│ │   first_row_index (UINT64)          8 bytes each    │ │
│ │ ─── ConstSection (24 bytes) ─────────────────────── │ │
│ │ "EIDX" magic                         4 bytes        │ │
│ │ start_offset (UINT32): footer size   4 bytes        │ │
│ │ row_count (UINT64)                   8 bytes        │ │
│ │ checksum (xxHash64)                  8 bytes        │ │
│ └─────────────────────────────────────────────────────┘ │
└─────────────────────────────────────────────────────────┘
```

**Key format changes in v1.3.0:**
- **Streaming LZ4**: Rows are individually length-prefixed (BLE encoding) within a
  continuous LZ4 stream. No separate row-length array. `PCKT_TERMINATOR` marks end of packet.
- **PacketHeader slim-down**: 16 bytes (was 20). Removed `rowCount` (derived from next
  packet or terminator) and `payloadSize` (streaming format). Checksum is xxHash32.
- **FileHeader**: 24-byte ConstSection includes `creation_time` and `packet_size` fields.
- **FileFooter**: Appended at EOF on `Writer::close()` for packet codecs (stream
  codecs write no footer). `NO_FILE_INDEX` skips packet-index entries but still
  writes the minimal 28-byte footer (BIDX + EIDX ConstSection, row count only);
  the 24-byte ConstSection is always at `EOF - 24` when a footer exists. In 1.6 a
  footer with metadata starts with `BID2`, and the metadata precede the entries.
- **start_offset** is `uint32_t` — it measures the footer size (from its start to EOF), not a
  file position. This allows ~4 GB footers (~268 M packets), well beyond practical limits.
  File-level addressing uses `PacketIndexEntry::byte_offset` (`uint64_t`).

### Data Alignment

**Design Decision**: **8-bit (1-byte) alignment** for file format

**Rationale**:
- Minimize file size (primary goal)
- Simple offset calculation
- Portable across all platforms
- Higher-order alignment used only for temporary/in-memory data

### Row Wire Format (Flat Encoding)

Each row is serialized as four consecutive sections:

```
[bits_][data_][strg_lengths][strg_data]
```

| Section | Size | Content |
|---------|------|---------|
| `bits_` | ⌈bool_count / 8⌉ bytes | Bit-packed boolean values in layout order |
| `data_` | Σ sizeOf(scalar_type) | Tightly packed scalars (no alignment padding) |
| `strg_lengths` | string_count × 2 bytes | uint16_t length per string column |
| `strg_data` | Σ string lengths | Concatenated string payloads |

Sections with zero elements contribute zero bytes.
Scalar values are packed with no alignment — access uses memcpy.
Boolean values use 1 bit each (not 1 byte). String offsets are
derived from cumulative sum of lengths (no explicit offsets stored).

**In-memory processing**:
- Row buffers use natural alignment (8/16-byte)
- Compiler optimizations enabled
- SIMD-friendly layouts (future)

### Row Codec Layer

Serialization and deserialization of rows is handled by codec classes that are
separate from `Row` and `Layout`. This decouples wire-format knowledge from
in-memory data storage.

#### Architecture

The file codec determines how rows are encoded on disk:

```
Writer ──── RowCodec template parameter ──▶ RowCodecDelta002 (default), Flat001, ZoH001 or Delta003
            (compile-time)                    (Writer knows what it writes)

Reader ──── RowCodecDispatch ──▶ RowCodecFlat001, RowCodecZoH001, RowCodecDelta002 or RowCodecDelta003
            (runtime)            (file flags determine codec; type-erased heap context + function pointers)
```

#### Codec Classes

| Class | File | Encoding | State |
|-------|------|----------|-------|
| `RowCodecFlat001<Layout>` | `codec_row/row_codec_flat001.h/.hpp` | Dense flat encoding | Wire metadata + per-column offsets |
| `RowCodecZoH001<Layout>` | `codec_row/row_codec_zoh001.h/.hpp` | Zero-Order-Hold delta | Composes `RowCodecFlat001` for first-row; internal `wire_bits_` for change header |
| `RowCodecDelta002<Layout>` | `codec_row/row_codec_delta002.h/.hpp` | Delta + VLE encoding | Type-grouped loops, combined header codes, per-column gradient/prev state |
| `RowCodecDelta003<Layout>` | `codec_row/row_codec_delta003.h/.hpp` | As Delta002, idle columns cost nothing | Lists of active and idle columns, per-column gradient/prev state |
| `RowCodecDispatch<Layout>` | `codec_row/row_codec_dispatch.h` | Runtime dispatch | Type-erased heap context + function pointers (not a union) |

Each codec provides:
- `setup(layout)` — compute wire-format metadata from the layout
- `serialize(row, buffer) → span<byte>` — encode a row to wire format
- `deserialize(span, row)` — decode wire format into a row
- `reset()` — clear per-packet state (ZoH previous-row buffer, Delta gradient buffers)

#### Codec Lifecycle

All codecs follow the same state machine:

```
[Constructed] ──setup(layout)──▶ [Ready] ──reset()──▶ [Active] ⇄ serialize()/deserialize()
                                    ▲                     │
                                    └─────── reset() ─────┘  (new packet)
```

Invariants:
- `setup(layout)` must be called exactly once before any operation.
- `reset()` must be called at each packet start (before the first row).
- Codec is single-stream stateful — not thread-safe. One codec per Writer/Reader.
- `RowCodecFlat001`: stateless between rows — `reset()` is a no-op.
- `RowCodecZoH001`: `reset()` clears `prev_buffer_`, sets `is_first_row_`, marks all columns changed.
- `RowCodecDelta002`: `reset()` clears prev/gradient buffers and resets row counter.
- `RowCodecDelta003`: `reset()` marks the next row as a key row, which codes all columns and makes them idle.

`setup()` also acquires a `LayoutGuard` (RAII, defined in `layout_guard.h`)
that increments a reference counter on `Layout::Data`.  While any guard is
held, the six structural mutation methods (`addColumn`, `removeColumn`,
`setColumnType`, `setColumns`, `clear`) throw `std::logic_error`.
`setColumnName` is excluded — it does not affect wire metadata.  The guard is
released automatically when the codec is destroyed or move-assigned.

Wire-format metadata (`rowHeaderSize`, `wireDataSize`, `wireStrgCount`,
`wireFixedSize`, per-column `offsets_[]`) is owned exclusively by the codec.
`Layout` and `Row` classes contain no wire-format knowledge.

#### Codec Selection

**Writer** holds its `RowCodec` template instantiation — a compile-time selected
codec, defaulting to `RowCodecDelta002<Layout>`. The Writer knows what format it
writes. All serialize calls are direct member function calls, fully inlined.

**Reader** holds `RowCodecDispatch<Layout>` — runtime codec selection via
function pointers. At `open()` time, `selectCodec(flags, layout)` selects the
codec by the flags of the file header.  The selected codec is
constructed on the heap via `new`, and function pointers (`serialize_fn_`,
`deserialize_fn_`, `reset_fn_`, `destroy_fn_`, `clone_fn_`) are wired.
Subsequent `deserialize()` calls go through a single indirect call — branch
predictor learns the target after the first row.

#### Codec Selection Flow

**Writer** — compile-time selection via template parameter/type aliases:
- `Writer<Layout>` → `Writer<Layout, RowCodecDelta002<Layout>>` (**default: delta encoding**)
- `WriterFlat<Layout>` → `Writer<Layout, RowCodecFlat001<Layout>>` (flat encoding)
- `WriterZoH<Layout>` → `Writer<Layout, RowCodecZoH001<Layout>>` (ZoH encoding)
- `WriterDelta<Layout>` → `Writer<Layout, RowCodecDelta002<Layout>>` (same as default)
- `WriterDeltaSparse<Layout>` → `Writer<Layout, RowCodecDelta003<Layout>>`
- `Writer::open()` defaults to flags `BATCH_COMPRESS | DELTA_ENCODING`; the
  writer strips the row-codec bits (`ROW_CODEC_FLAGS_MASK`) from
  caller flags and sets them from its compile-time codec (`RowCodecFileFlags`),
  so the header flags always match the encoded rows. The file codec is then
  selected at runtime from the compression level and the remaining flags.

**Reader** — runtime selection from the flags of the file header, never from the
version. See `resolveRowCodecId()` and `resolveFileCodecId()` in `definitions.h`
and the tables in `VERSIONING.md` § Codec Registry.

#### Naming Convention

`RowCodec` + `Format` + `Version`:
- `Flat001` — dense flat encoding, version 001
- `ZoH001` — zero-order-hold, version 001
- `Delta002` — delta + VLE encoding with type-grouped loops
- `Delta003` — as Delta002, without cost for idle columns; repeated strings become references
- Future formats follow the same pattern.

#### Row ↔ Codec Access Pattern

Codecs access Row internals (`bits_`, `data_`, `strg_`) via `friend`
declarations. This narrow internal boundary avoids polluting Row's public API
with wire-format-specific accessors. Each codec class is tightly co-designed
with Row's three-container storage layout.

Static-layout codecs (`RowCodecFlat001<LayoutStatic<Ts...>, P>`) use
`constexpr` wire metadata computed at compile time — zero runtime setup cost.

### Source Layout

```
include/bcsv/           C++20 headers (generated version_generated.h lives in build tree / release zip)
  bcsv.h                 Umbrella include
  definitions.h          Constants, enums (ColumnType, FileFlags, format version), codec registry
  small_float.h          SmallFloat: float16, float8_e4m3, float8_e5m2
  layout.h / layout.hpp  Layout, LayoutStatic — column schema
  layout_guard.h         LayoutGuard — RAII structural lock
  row.h / row.hpp        Row, RowStatic — in-memory storage
  row_visitors.h         Row visitor concepts (ConstRowVisitor, MutableRowVisitor)
  reader_concept.h, writer_concept.h  Reader/Writer concepts
  writer.h / writer.hpp  Writer (default Delta002) and the aliases WriterFlat, WriterZoH, WriterDelta, WriterDeltaSparse
  reader.h / reader.hpp  Reader, ReaderDirectAccess
  codec_names.h          Names of the row and file codecs
  file_convert.h / .hpp  convertFile: other codecs or metadata, downgrade to 1.5
  section.h              Framed byte block with checksum and optional LZ4 (schema, metadata)
  metadata.h / .hpp      Metadata: typed key/value pairs, column attributes
  csv_cell.h             parseCell: typed CSV cells
  csv_reader.h / .hpp    CsvReader
  csv_writer.h / .hpp    CsvWriter
  file_header.h / file_header.hpp  FileHeader (24-byte ConstSection, schema, header metadata)
  legacy_1x.h            Header of files of release 1.2; refuses those of 1.0 and 1.1
  packet_header.h        PacketHeader (16-byte struct)
  file_footer.h          FileFooter (footer metadata, PacketIndex, 24-byte ConstSection)
  codec_row/             Row codec headers/implementations: flat001, zoh001, delta002, delta003, dispatch
  codec_file/            File codec headers: concept, dispatch, stream/packet/LZ4/batch, packet_scan.h
  sampler/               Sampler API (compiler, parser, tokenizer, VM, window)
  lz4_stream.hpp         LZ4CompressionStream, LZ4DecompressionStream (non-movable)
  lz4_block.hpp          Stateless LZ4 block compressor
  block_codec.hpp        BlockCodec: one LZ4 or zstd block (batch codec)
  vle.hpp                Variable-Length / Block-Length Encoding
  bitset.h / bitset.hpp  Dynamic & static bitset with SOO
  byte_buffer.h          ByteBuffer utility
  column_name_index.h/.hpp  Name → index flat map
  checksum.hpp           Checksum / Checksum::Streaming — xxHash64/32 wrapper
  std_charconv_compat.h  std::to_chars/from_chars compatibility
  bcsv_c_api.h           C API header (C99; bcsv_* export surface)
  version_generated.h    Generated only: <build>/include/bcsv/version_generated.h from VERSION.txt
include/lz4-1.10.0/     Bundled LZ4 sources/headers (compiled/linked by CMake)
include/xxHash-0.8.3/   Bundled xxHash sources/headers (compiled/linked by CMake)
include/CLI11-2.6.2/    Bundled CLI11 (CLI tools only)

src/
  bcsv_c_api.cpp         C API shared library implementation
  tools/                 CLI tools (11 utilities: csv2bcsv, bcsv2csv, bcsvHead, bcsvTail, bcsvHeader, bcsvSampler, bcsvGenerator, bcsvValidate, bcsvRepair, bcsvCompare, bcsvCast)
  shared/                Shared test/benchmark datasets, validation, comparison helpers

examples/               Usage examples (flexible, static, ZoH, visitors, sampler)
tests/                  GTest suite, C API tests, Python integration tests
benchmark/              Macro/micro benchmarks, Python orchestrator, 1.5.26 report
python/pybcsv/          nanobind Python bindings
csharp/                 C# bindings (NuGet)
unity/                  Unity package (same C# bindings in BCSV namespace)
```

### Packet Size Strategy

| Size | Sequential | Random | Compression | Decision |
|------|-----------|---------|-------------|----------|
| 16 KB | ✅ Fast | ❌ Poor | ⚠️ OK | Too small |
| 32-64 KB | ⚠️ Neither | ⚠️ Neither | ⚠️ OK | **Avoid** |
| 256 KB | ✅ Good | ⚠️ Fair | ✅ Good | v1.1.x default |
| 4 MB | ✅ Excellent | ✅ Good | ✅ Excellent | v1.2.0+ default |
| 8 MB | ✅ Excellent | ✅ Excellent | ✅ Excellent | **v1.3.0+ default** |

**Current implementation** (since v1.3.0): 8 MB default (`FileHeader` ConstSection), configurable via `Writer::open(blockSizeKB)`.
Clamped to `MIN_PACKET_SIZE` (64 KB) – `MAX_PACKET_SIZE` (1 GB).

---

## Implementation Roadmap

### Phase 1: Foundation (v1.2.0) ✅ **Complete**

**Status**: Complete (Nov 2025)

**Changes**:
- ✅ Replaced CRC32 with xxHash64 (3-5x faster)
- ✅ Removed Boost dependency (zero external deps)
- ✅ Upgraded to C++20 (concepts, requires)
- ✅ Fixed all tests (59/59 passing)
- ✅ Updated documentation

**Breaking changes**: File format incompatible with v1.1.x (checksum algorithm)

---

### Phase 2: Streaming Compression (v1.3.0) ✅ **Complete**

**Status**: Complete (Feb 2026)

**Delivered**:
- ✅ Stream-based LZ4 compression (`LZ4CompressionStream`, `LZ4DecompressionStream`)
- ✅ Constant-time `writeRow()` — no batch compression spikes
- ✅ Per-row BLE length prefix within continuous LZ4 stream
- ✅ `PCKT_TERMINATOR` (0x3FFFFFFF) marks end of packet
- ✅ ZoH rows encoded as length = 0 (repeat previous)
- ✅ Slim PacketHeader (16 bytes): magic + firstRowIndex + xxHash32 checksum
- ✅ Row codec extraction: `RowCodecFlat001`, `RowCodecZoH001`, `RowCodecDispatch`
- ✅ `LayoutGuard` — RAII structural lock for Layout during Writer/Reader lifetime
- ✅ LZ4 stream classes are non-movable (internal pointers into ring buffer)

**Breaking changes**: File format incompatible with v1.2.x (24-byte fixed header with creation time)

---

### Phase 3: File Indexing (v1.3.0) ✅ **Complete**

**Status**: Complete (Feb 2026) — delivered together with Phase 2 in v1.3.0

**Delivered**:
- ✅ `FileFooter` with `PacketIndex` appended at EOF on `Writer::close()`
- ✅ 24-byte `ConstSection`: EIDX magic + start_offset (uint32) + row_count (uint64) + checksum (xxHash64)
- ✅ `PacketIndexEntry`: byte_offset (uint64) + first_row_index (uint64) = 16 bytes per packet
- ✅ Total footer size = 28 + N×16 bytes; since 1.6 plus the metadata section of a `BID2` footer ([docs/FORMAT.md](docs/FORMAT.md), section 8)
- ✅ O(log N) random access via binary search (`ReaderDirectAccess`)
- ✅ Instant row count (no file scan)
- ✅ `FileFlags::NO_FILE_INDEX` skips packet-index entries; packet codecs still write the minimal 28-byte footer (BIDX + EIDX ConstSection with row count; no random-access index entries); stream codecs write no footer
- ✅ Backward compatible (Reader detects footer presence via EIDX magic at EOF - 24)

---

### Phase 4: File Codecs & Backward Compatibility (v1.4.0) ✅

**Goal**: Support multiple compression/packaging strategies and read older file formats

**Implemented file codecs** (v1.2.0):
- `Stream-Raw` — no packets, no compression, per-row XXH32 checksums (embedded hard-RT)
- `Stream-LZ4` — no packets, streaming LZ4, per-row XXH32 checksums
- `Packet-Raw` — packet framing + checksums, no compression
- `Packet-LZ4-Streaming` — packet framing + streaming LZ4 (used when `BATCH_COMPRESS` is off)
- `Packet-LZ4-Batch` — packet framing + batch LZ4, async double-buffered I/O (selected by `BATCH_COMPRESS` + level > 0; default in `Writer::open`)
- `Packet-Zstd-Batch` (v1.6.0) — the same with zstd, selected by `ZSTD_COMPRESS` in addition

**Batch codec wire format** (per packet):
```
PacketHeader (16 B) | uint32_t uncompressed_size | uint32_t compressed_size
                    | LZ4 or zstd block (compressed_size B)
                    | uint64_t payload_checksum (xxHash64 of uncompressed payload)
```

**Benefits**:
- Application selects codec to match environment (embedded vs desktop, real-time vs archival)
- Reader auto-detects codec from file header flags
- Batch codec: writeRow() = O(memcpy), readRow() = O(VLE decode) — flat call-time profile
- Enables reading files created by older library versions

---

### Phase 5: Delta Encoding (v1.5.0) ✅ **Complete**

**Status**: Complete (Feb 2026)

**Delivered** (`RowCodecDelta002`):
- ✅ Combined mode+length header field per column (ZoH/FoC/delta + byte count in one code)
- ✅ Type-grouped column loops via `forEachScalarType` (compile-time dispatch, no runtime branching)
- ✅ Float XOR + leading-zero byte stripping (VLE byte packing)
- ✅ Integer zigzag + VLE byte packing
- ✅ First-order prediction (FoC) for linear trends (zero data bytes emitted)
- ✅ Zero-order hold (ZoH) for unchanged values (zero data bytes emitted)
- ✅ 39 unit tests + 5 file-codec integration tests
- ✅ `WriterDelta<Layout>` compile-time writer alias
- ✅ `DELTA_ENCODING` file flag (bit 4) for reader auto-detection

**Historical performance** (pre-1.5.25 measurement, median across the then 14
profiles, 50K rows — superseded by the 15-profile report):
- StrmLZ4+Delta: 1,238 Krow/s write, 1,861 Krow/s read, 2.3% of CSV file size
- Comparable throughput to ZoH with better compression (0.023 vs 0.030 ratio)
- Current 1.5.26 numbers and conditions: `benchmark/BENCHMARK_REPORT_1.5.26.md`

**Wire format**: See `codec_row/row_codec_delta002.h/.hpp` and `VERSIONING.md`
§ Codec Registry (the old `PHASE3_DELTA_REPORT.md` link is gone).

**Design decisions**:
- CHIMP/GORILLA bit-level encoding rejected (designed for columnar stores, poor fit for row-major format)
- Column hints deferred (not needed for current compression levels)

---

### Phase 5.5: Release 1.6.0 📌 **Planned**

Planned as the coordinated format/API release scoped in
`DevelopmentTask_1.6.0.md` (F1–F9) and tracked in `ToDo.md`: in-format typed
metadata + column attributes, source-nullability provenance, idle-column
elision, optional zstd codec, generic per-packet dictionary encoding (strings
first), FP16/FP8 types, unified typed CSV parsing, and a 1.5 → 1.6 conversion
tool. 1.6 readers read 1.5.x files; 1.5 readers reject 1.6 files under Rule B.
(Deferred: E2 stats, E6/E7/E14 APIs, legacy header/name compression.)

### Phase 6: Stable Release (v2.0.0) 📌 **Reserved — not scheduled**

**Goal**: Production-ready with compatibility guarantees

**Changes**:
- Change magic to "BCS2" (indicate v2.0 format)
- Establish semantic versioning guarantee
- Create v1.x → v2.0 migration tools
- Full documentation overhaul
- Performance validation against all targets
- Community feedback integration
- SIMD gradient computation (layout memory is SIMD-ready)
- (String dictionary encoding moved to the planned v1.6.0 scope, not v2.0.0.)

**Compatibility policy**:
- v2.x.y: Patch versions fully compatible
- v2.x: Minor versions backward compatible (read older files)
- v3.0: Major version may break compatibility (provide migration)

---

## Design Decisions

### 1. Why xxHash64 over CRC32?

| Metric | CRC32 | xxHash64 | Winner |
|--------|-------|----------|--------|
| **Speed (desktop)** | ~3-4 GB/s | ~13 GB/s | xxHash64 (3-5x) |
| **Speed (STM32F4)** | ~3-8 MB/s | ~15-25 MB/s | xxHash64 (3-5x) |
| **Collision resistance** | Good | Excellent | xxHash64 |
| **Output size** | 32-bit | 64-bit | xxHash64 |
| **Dependencies** | Boost | None | xxHash64 |

**Decision**: xxHash64 for all versions ≥1.2.0

---

### 2. Why LZ4 over other compressors?

| Compressor | Speed | Ratio | Embedded | Decision |
|------------|-------|-------|----------|----------|
| **LZ4** | ✅ Very fast | ✅ Good | ✅ Yes | **Selected** |
| zstd | ⚠️ Medium | ✅ Excellent | ⚠️ Maybe | Option of the batch codec since 1.6.0 ([ADR-0013](docs/adr/0013-zstd-as-block-compressor.md)) |
| gzip | ❌ Slow | ✅ Good | ✅ Yes | Too slow |
| bzip2 | ❌ Very slow | ✅ Excellent | ❌ No | Too slow |
| Snappy | ✅ Fast | ⚠️ Fair | ✅ Yes | Similar to LZ4 |

**Decision**: LZ4 is the default, zstd an option

---

### 3. Why a header-based C++ library?

**Advantages**:
- ✅ Easy integration via headers + CMake target (generated version header and
  bundled LZ4/xxHash are handled by CMake)
- ✅ No ABI compatibility issues for the C++ API
- ✅ Compiler can optimize across boundaries
- ✅ Template metaprogramming (compile-time optimization)

**Disadvantages**:
- ⚠️ Longer compile times
- ⚠️ Code bloat if used in many translation units
- ⚠️ Binary size increase
- ⚠️ Not a dependency-free single header: generated `version_generated.h` and
  compiled/linked LZ4/xxHash are required

**Mitigation**:
- Provide CMake package (`bcsv::bcsv`), installed headers/targets and release include zip
- Provide C API shared library (`libbcsv_c_api` .dll/.so) for:
  - Other languages (Python, C#)
  - Reducing binary size
  - Stable C ABI for plugins

---

### 4. Why packet-based architecture?

**Advantages**:
- ✅ Fault isolation (corrupted packet doesn't affect others)
- ✅ Random access (seek to packet boundary)
- ✅ Streaming (process one packet at a time)
- ✅ Parallel processing (decompress packets concurrently)
- ✅ Crash recovery (last complete packet readable)

**Disadvantages**:
- ⚠️ Packet header overhead (~16 bytes per packet)
- ⚠️ Compression boundary (reset LZ4 context)

**Trade-off**: 8 MB packets = 16 bytes / 8 MB = 0.00019% overhead

---

## Optimization Techniques

### 1. Zero-Order Hold (ZoH)

**Use case**: Constant or sparse data

**Implementation** (`RowCodecZoH001`):
- Change detection via per-column bitset (`wire_bits_`)
- First row in packet: full-row emit semantics
- Subsequent rows: only changed columns serialized
- Byte-identical serialized rows emit BLE length = 0 (repeat previous)
- Bool values stored directly in `wire_bits_` (not as change flags)
- Writer selects ZoH at compile time: `WriterZoH<Layout>`

**Results**:
- ✅ 96% compression for constant data
- ✅ Minimal CPU overhead
- ✅ Works with all data types

---

### 2. Type Optimization

**Use case**: CSV conversion with unknown types

**Strategy**:
- Analyze all values in column
- Select smallest type that fits all values
- Example: "255" → UINT8 instead of INT64

**Results**:
- ✅ 87.5% space reduction for small integers
- ✅ Automatic in csv2bcsv tool
- ✅ Manual override available

---

### 3. Template Metaprogramming

**Use case**: Known schema at compile time

**Strategy**:
- `LayoutStatic<int32_t, std::string, float>`
- Compiler generates optimal code
- No runtime type checks

**Results**:
- ✅ 4-5x faster than flexible interface
- ✅ Zero runtime overhead
- ✅ Type safety at compile time

---

### 4. Memory Pooling (Future)

**Use case**: Reduce allocation overhead

**Strategy**:
- Pre-allocate packet buffers
- Reuse between packets
- Thread-local pools for parallelism

**Expected results**:
- ✅ 10-20% faster writes
- ✅ Reduced memory fragmentation
- ✅ Better cache locality

---

## Profiling & Benchmarking

### Benchmark Suite

**Macro benchmarks** (`benchmark/src/bench_macro_datasets.cpp`):
- 15 dataset profiles (`src/shared/test_datasets.hpp`), including
  `measurement_campaign` (84 columns), `bool_heavy` (132 columns) and the
  string-heavy reference workloads (`event_log`, `iot_fleet`, `financial_orders`)
- Mode families: storage (flexible/static) × codec (dense/zoh/delta), plus a CSV
  baseline; static modes require a compile-time layout dispatch
- Configurable row count: `--size=S|M|L|XL` (10K/100K/500K/2M)

**Micro benchmarks** (`benchmark/src/bench_micro_types.cpp`):
- Google Benchmark per-type Get/Set/Visit/Serialize
- Codec-level serialize/deserialize throughput

**Orchestrator**: `benchmark/run.py` — builds, runs, generates reports
- CPU pinning (two physical cores by default), JSON output, repetitions
- Result persistence under `benchmark/results/<hostname>/<timestamp>/`

**Version comparison**: `benchmark/compare_versions.py` — same harness built against
several library versions, interleaved, with the baseline measured twice as a control

**Key metrics / current baseline**:
- Rows per second (read/write), compression ratio, speedup vs CSV baseline
- 1.5.26 baseline report: `benchmark/BENCHMARK_REPORT_1.5.26.md` (15 profiles,
  100,000 rows, sizes at 10,000 rows, 5-rep median on an AMD Ryzen 9 5900X
  (Zen 3); see report for conditions and caveats)

### Platform-Specific Testing

**Required platforms**:
- ✅ Desktop (Zen3) - performance baseline
- 🔄 STM32F4 - embedded minimum target
- 🔄 STM32F7 - embedded typical target
- 🔄 Raspberry Pi - embedded maximum target
- ✅ Python - pandas integration
- ✅ Unity - C# integration

---

## Platform & Toolchain Requirements

### C++20 Library Features Used

BCSV requires a C++20 compiler **and** standard library with the following headers:

| Header | Feature | Usage in BCSV |
|--------|---------|---------------|
| `<span>` | `std::span` | Row codecs, file codecs, LZ4, reader/writer interfaces |
| `<bit>` | `std::popcount`, `std::bit_cast` | Bitset, definitions, packet header, delta codec |
| `<concepts>` | `concept` keyword | Reader/Writer/FileCodec/Layout concepts, row visitors |
| `<stop_token>` | `std::jthread`, `std::stop_token` | Background thread of the batch file codec |
| `<thread>`, `<mutex>`, `<condition_variable>` | Threading primitives | Only the batch file codec |
| `<fstream>` | `std::ifstream`, `std::ofstream` | Reader and Writer I/O (core dependency) |

### Desktop / Server Platforms

| Platform | Compiler | Minimum Version | Verified | Flags |
|----------|----------|-----------------|----------|-------|
| Linux x86/x64 | GCC | **13.1+** | GCC 13 `-Werror` | `-std=c++20 -pthread` |
| Linux x86/x64 | Clang + libstdc++ | **Clang 16+**, libstdc++ 13+ | Clang 18 `-Werror` | `-std=c++20 -fbracket-depth=512` |
| Windows x64 | MSVC | **VS 2022 17.4+** (v19.34+) | MSVC 2022 v143 `/W4 /WX` | `/std:c++20` |
| macOS x64/ARM | Apple Clang | **Xcode 15.4+** | CI (macos-latest) | `-std=c++20` |
| macOS x64/ARM | Homebrew LLVM | **17+** | — | Alternative to Apple Clang |
| macOS x64/ARM | Homebrew GCC | **13+** | — | Alternative to Apple Clang |

**Why GCC 13+ (not 12)?** libstdc++ shipped `<stop_token>` / `std::jthread` starting with
GCC 13. GCC 12 has `<span>`, `<bit>`, `<concepts>` but lacks `<stop_token>`.

**Why Xcode 15.4+ (not 15.0)?** Apple's libc++ added `std::jthread` / `<stop_token>` in
Xcode 15.4 (May 2024). Prior Xcode 15.x releases lack these headers entirely.

### Embedded Linux Platforms

| Platform | CPU | Toolchain | Minimum Version | Notes |
|----------|-----|-----------|-----------------|-------|
| **STM32MP1/MP2** | Cortex-A7/A35 | Arm GNU + Yocto/Buildroot | GCC 13.2+ (CubeIDE 1.14+) | Full BCSV support |
| **Zynq-7000** | Dual Cortex-A9 (32-bit) | Vitis / PetaLinux | **2024.1+** (GCC 13+) | Full BCSV support |
| **ZynqMP / Kria** | Quad Cortex-A53 (64-bit) | Vitis / PetaLinux | **2024.1+** (GCC 13+) | Full BCSV support, typical Kria deployment |
| **Versal** | Cortex-A72 (64-bit) | Vitis / PetaLinux | **2024.1+** (GCC 13+) | Full BCSV support on A72 cluster |
| **Raspberry Pi** | Cortex-A53/A72/A76 | Raspberry Pi OS (Debian) | GCC 13+ | Full BCSV support |

On all embedded Linux targets, BCSV uses the same header-based C++20 sources:
install `include/bcsv/` (including generated `version_generated.h`), `include/lz4-1.10.0/`
and `include/xxHash-0.8.3/`, add them to the include path, and compile with
`-std=c++20 -pthread` plus LZ4/xxHash compiled/linked (CMake generates the version
header and handles both). It is not a dependency-free copy of `include/` alone: a
clean checkout lacks `version_generated.h`, and LZ4/xxHash must be compiled (or a
system liblz4 >= 1.9.4 linked). CMake cross-compilation is the recommended path;
CMake is not needed on the target at runtime.

### Baremetal / RTOS Targets (Not Currently Supported)

BCSV **does not build** on baremetal or RTOS targets without modifications. The blockers are
architectural, not compiler-version-related:

| Blocker | Reason | Affected Code |
|---------|--------|---------------|
| **`std::fstream`** | No filesystem on baremetal; `newlib`/`newlib-nano` lacks `<fstream>` | Reader, Writer, CsvReader, CsvWriter |
| **`<iostream>`** | Pulls 60–100 KB code + ~10 KB RAM on Cortex-M | Included in core headers for error output |
| **C++ exceptions** | Many embedded projects use `-fno-exceptions` | Logic errors throw `std::out_of_range`, `std::runtime_error` |
| **`<thread>`** | `newlib` has no POSIX threads; no threading on baremetal Cortex-M | Batch file codec (single file) |
| **Dynamic allocation** | `std::vector`, `std::string` throughout; heap fragmentation risk | Row, Layout, codecs |

**Affected targets:**

| Target | CPU | RAM | Status |
|--------|-----|-----|--------|
| STM32F4 | 168 MHz Cortex-M4 | 192–320 KB | Not supported (baremetal) |
| STM32F7 | 216 MHz Cortex-M7 | 320–512 KB | Not supported (baremetal) |
| STM32H7 | 480 MHz Cortex-M7 | 564 KB–1 MB | Not supported (baremetal) |
| ZynqMP Cortex-R5F | 600 MHz Cortex-R5F | TCM + DDR | Not supported (baremetal) |
| Versal Cortex-R5F | Cortex-R5F | TCM + DDR | Not supported (baremetal) |

Note: The `std::jthread` vs `std::thread` choice is irrelevant on these targets — there is
no threading support at all. The primary blocker is the `std::fstream` I/O dependency.

**Future embedded profile** would require:
1. Abstract I/O via a stream concept (backed by FatFS, SPI flash, UART, DMA)
2. Remove or `#ifdef`-guard `<iostream>` includes
3. Error-code alternative to exceptions (`-fno-exceptions` support)
4. Optional: static allocation mode (fixed-size buffers, no heap)

### Vitis / STM32CubeIDE Version Mapping

For quick reference when selecting IDE versions:

**STM32CubeIDE → GCC version:**

| CubeIDE | Arm GNU Toolchain | GCC | `std::jthread`? |
|---------|-------------------|-----|-----------------|
| 1.12–1.13 (2023) | 12.2–12.3 | GCC 12 | No |
| **1.14–1.15 (2024)** | **13.2** | **GCC 13** | **Yes** |
| 1.16+ (2025) | 13.3+ | GCC 13+ | Yes |

**Vitis / PetaLinux → GCC version:**

| Vitis | GCC (aarch64) | `std::jthread`? |
|-------|---------------|-----------------|
| 2022.x | GCC 11 | No |
| 2023.x | GCC 12 | No |
| **2024.1+** | **GCC 13+** | **Yes** |
| 2025.x | GCC 13–14 | Yes |

---

## Future Considerations

### Embedded Portability

BCSV is a header-based C++20 library (with generated version header and bundled
LZ4/xxHash compiled/linked via CMake). On any platform with a conforming C++20
standard library and a filesystem, the CMake target or the installed headers plus
those dependencies are sufficient.

Baremetal and RTOS targets present specific challenges that are documented in the
[Platform & Toolchain Requirements](#platform--toolchain-requirements) section. A future
embedded profile (abstracted I/O, no-exceptions mode) would address these.

### Potential Features (Post v2.0)

1. **SIMD Optimization**
   - Vectorized compression/decompression
   - Parallel checksum computation
   - Requires 16-byte alignment

2. **Async I/O**
   - Background compression thread
   - Overlapped disk I/O
   - Double-buffering

3. **Network Streaming**
   - TCP/UDP transport
   - Packet-based protocol
   - Real-time telemetry

4. **Advanced Indexing**
   - Secondary indices (column values)
   - Time-range queries
   - Metadata queries

5. **Platform Integrations**
   - ROS/ROS2 topics
   - MQTT publish/subscribe
   - Kafka producer/consumer

---

## References

- [LZ4 Specification](https://github.com/lz4/lz4)
- [xxHash](https://github.com/Cyan4973/xxHash)
- [CHIMP Compression](https://github.com/panagiotisl/chimp)
- [GORILLA Compression](https://github.com/keisku/gorilla)
- [Protocol Buffers](https://protobuf.dev/)
- [Apache Parquet](https://parquet.apache.org/)

---

**Last Updated**: 2026-12-30  
**Version**: 1.5.27  
**Status**: Active Development
