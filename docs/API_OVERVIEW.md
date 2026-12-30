# BCSV API Overview

This document provides a comprehensive comparison of all BCSV APIs across different programming languages.

---

## API Comparison Matrix

| Feature | C++ API | C API | Python API | C# API |
|---------|---------|-------|------------|--------|
| **Type** | C++20 headers + CMake package (bundled LZ4/zstd/xxHash) | Shared library (`libbcsv_c_api`) | Pip package | NuGet package |
| **Performance** | Fastest | Fast | Fast (native bindings) | Fast (P/Invoke) |
| **Type Safety** | Compile-time (static) / Runtime (flexible) | Runtime | Runtime | Runtime |
| **Memory Management** | RAII / Manual | Manual | Automatic (GC) | Automatic (GC) |
| **Pandas Integration** | N/A | N/A | ✅ Native | N/A |
| **Best For** | High-performance, embedded systems | C projects, language bindings | Data science, scripting | .NET applications, data pipelines |

---

## C++ API (Native)

**Type:** C++20 header-based library (CMake target `bcsv::bcsv`; generated
version header + bundled LZ4/zstd/xxHash linked)  
**Documentation:** [README.md](../README.md), [examples/](../examples/)  
**Performance:** Fastest (zero abstraction overhead)

### Key Features

- **Dual interface**: Flexible (runtime) and Static (compile-time)
- **RAII memory management**: Automatic cleanup
- **Modern C++20**: Concepts, constexpr, std::span
- **Zero-copy reads**: Direct buffer access for strings
- **Template metaprogramming**: Compile-time optimization

### Quick Example

```cpp
#include <bcsv/bcsv.h>
#include <iostream>
#include <string>

// Static interface (compile-time schema)
using Layout = bcsv::LayoutStatic<int32_t, double, std::string>;
Layout layout({"id", "value", "name"});

int main() {
    bcsv::Writer<Layout> writer(layout);
    if (!writer.open("data.bcsv", /*overwrite=*/true)) {
        std::cerr << writer.getErrorMsg() << "\n";
        return 1;
    }
    writer.row().set<0>(42);
    writer.row().set<1>(3.14);
    writer.row().set<2>(std::string("Alice"));
    writer.writeRow();
    writer.close();
    return 0;
}
```

### Metadata (1.6)

Files can hold typed key/value pairs, in the header and in the footer:

```cpp
bcsv::Metadata metadata;
metadata.set("test_bench", "B7");            // text, bool, int64_t, uint64_t, double, bytes,
metadata.set("run", int64_t{42});            // bcsv::Json (stored as text, not checked) or std::monostate
metadata.setColumn(1, "unit", "m/s");        // attribute of a column

bcsv::Writer<Layout> writer(layout);
writer.setMetadata(metadata);                // before open()
writer.open("data.bcsv", true);
// ... rows ...
bcsv::Metadata results;
results.set("finished", "limit reached");
writer.setFooterMetadata(results);           // any time before close()
writer.close();

bcsv::Reader<Layout> reader;
reader.open("data.bcsv");
for (const auto& [key, value] : reader.metadata()) { /* the user's pairs of both */ }
if (const auto* run = reader.headerMetadata().find("run")) { std::get<int64_t>(*run); }
if (const auto* unit = reader.headerMetadata().column(1, "unit")) { std::get<std::string>(*unit); }
```

- **Header metadata** survives a crash and works with every file codec. **Footer metadata** is for what is
  known at the end. It is lost if the writer crashes, and stream-mode files, which have no footer,
  refuse it. A key can be in one of the two, not in both.
- `metadata()` leaves out the reserved keys; `headerMetadata()` and `footerMetadata()` return all.
- `reader.hasFooter()` is false for stream-mode files, after a crash of the writer, and if the footer is damaged.
  Such a file opens and `readNext()` reads its rows, but there is no footer metadata.
- Keys are 1 to 1024 bytes of UTF-8. Those that start with `bcsv.` are reserved: `setColumn()` accepts
  the attributes `unit`, `description` (text), `index`, `volatile`, `monotonic`, `ordered`,
  `source_nullable` (bool) and `nulls_filled` (uint64_t). They describe the data; BCSV does not act on them.
- The limit is 32 MiB for the header and for the footer, where each pair counts 64 bytes in addition to its key and value.
- To copy metadata from another file, copy the whole object, or use `selectColumns()` if the
  columns differ. That keeps reserved keys that this version does not know.
- After `close()` the writer has forgotten the metadata: set it again for the next file.
- Attributes belong to column numbers. If the layout changes between `setMetadata()` and `open()`, they
  describe the columns that have these numbers then; `open()` fails if there are none.
- `writer.setCreationTime(t)` replaces the time in the header, for example with 0 (unknown) for
  files that must be equal byte for byte.

### Converting files (1.6)

`convertFile()` writes a file of any readable version again: in the format of 1.6, with other codecs or metadata, or as a
file that every program of bcsv 1.5 can read.

```cpp
bcsv::convertFile("old.bcsv", "new.bcsv");                               // any version to 1.6

bcsv::ConvertOptions options;
options.target = bcsv::FormatTarget::V1_5;
options.drop_metadata = true;                                            // else refused if there is any
const bcsv::ConvertReport report = bcsv::convertFile("new.bcsv", "for_1_5.bcsv", options);
for (const std::string& change : report.changes) std::puts(change.c_str());   // "row codec: delta_sparse -> delta"
```

- Packets are copied as they are if the codecs, the level, the packet size and the column types stay the same; otherwise all
  rows are written again. The values never change.
- For 1.5, `delta_sparse` becomes `delta` and `packet_zstd_batch` becomes `packet_lz4_batch` with level 6, unless `row_codec` and
  `file_codec` name others. Metadata and the columns FLOAT16 and FLOAT8 are refused, before anything is written, without
  `drop_metadata` and `widen_small_floats`.
- The output is read back and compared before it gets its name. An error is an exception; it leaves no output and no temporary file, and an existing
  output, which needs `overwrite`, unchanged.
- An interrupted recording, which has no footer and simply ends, is converted without any option: all complete rows. `changes` says that the
  footer is missing and how many bytes at the end were incomplete.
- Damage is an error. All checksums are compared before anything is written, also if the packets are only copied. With `salvage` the rows before the
  first damage are converted.

### When to Use

- ✅ High-performance applications (millions of rows/sec)
- ✅ Embedded systems (STM32, Zynq, Raspberry Pi)
- ✅ Real-time data acquisition
- ✅ When you need compile-time type safety
- ✅ C++ native projects

---

## C API

**Type:** Shared library (.dll/.so)  
**Documentation:** [include/bcsv/bcsv_c_api.h](../include/bcsv/bcsv_c_api.h)  
**Performance:** Fast (thin wrapper over C++)

### Key Features

- **C99 compatible**: Uses `<stdbool.h>`, `<stdint.h>` and `//` comments; works with C99+ compilers
- **Opaque handles**: Encapsulated state management
- **Manual memory management**: Explicit create/destroy
- **Language binding foundation**: Base for Python, C#, etc.
- **Stable C ABI**: Only `bcsv_*` symbols are exported from the shared library (ADR-0007); additions follow the C API contract (ADR-0006)

### Quick Example

```c
#include <stdio.h>
#include <bcsv/bcsv_c_api.h>

// Create layout
bcsv_layout_t layout = bcsv_layout_create();
bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);
bcsv_layout_add_column(layout, 1, "value", BCSV_TYPE_DOUBLE);

// Create flat writer (for the other row codecs see "Writer codecs" below)
bcsv_writer_t writer = bcsv_writer_create(layout);
bcsv_writer_open(writer, "data.bcsv", true, /*compress=*/0, /*block_size_kb=*/8192, BCSV_FLAG_NONE);

// Write row
bcsv_row_t row = bcsv_writer_row(writer);
bcsv_row_set_int32(row, 0, 42);
bcsv_row_set_double(row, 1, 3.14);
bcsv_writer_next(writer);

// Cleanup — close first so the file is complete even if destroy is skipped.
// It writes the last packet and the footer: a full disk shows here.
bcsv_writer_close(writer);
if (bcsv_last_error()[0] != '\0') fprintf(stderr, "%s\n", bcsv_last_error());
bcsv_writer_destroy(writer);
bcsv_layout_destroy(layout);
```

Metadata and conversion (1.6):

```c
bcsv_metadata_t metadata = bcsv_metadata_create();
bcsv_metadata_set_int64(metadata, "run", 3, 42);
bcsv_metadata_set_data(metadata, "bcsv.col.1.unit", 15, BCSV_META_STRING, "m/s", 3);
bcsv_writer_set_metadata(writer, metadata);              // before bcsv_writer_open(); copies
bcsv_metadata_destroy(metadata);

metadata = bcsv_reader_copy_metadata(reader);            // the user's pairs of header and footer
for (size_t i = 0; i < bcsv_metadata_count(metadata); ++i) {
    int64_t number;
    if (bcsv_metadata_type(metadata, i) == BCSV_META_INT64 && bcsv_metadata_get_int64(metadata, i, &number)) {
        printf("%s = %lld\n", bcsv_metadata_key(metadata, i, NULL), (long long)number);
    }
}
bcsv_metadata_destroy(metadata);

bcsv_convert_options_t options = { sizeof(options) };    // all others zero: defaults
bcsv_convert_report_t  report  = { sizeof(report) };
options.target = BCSV_FORMAT_1_5;                        // readable by every program of bcsv 1.5
if (!bcsv_convert_file("data.bcsv", "for_1_5.bcsv", &options, &report)) fprintf(stderr, "%s\n", bcsv_last_error());
for (size_t i = 0; i < report.change_count; ++i) puts(report.changes[i]);
```

### When to Use

- ✅ C projects without C++ support
- ✅ Creating language bindings (Python, Ruby, Go, etc.)
- ✅ FFI from other languages
- ✅ When ABI stability is critical
- ✅ Interfacing with legacy C code

### Additional Features

- **Version API**: `bcsv_version()` returns the library version string (unified with file format version since v1.5.0).
- **Metadata** (1.6, see [above](#metadata-16)): fill a `bcsv_metadata_t` and give it to `bcsv_writer_set_metadata()` before open or
  `bcsv_writer_set_footer_metadata()` before close. `bcsv_reader_copy_metadata()`, `…_copy_header_metadata()` and
  `…_copy_footer_metadata()` return a copy. The caller frees every `bcsv_metadata_t` with `bcsv_metadata_destroy()`.
  `bcsv_reader_has_footer()`, `bcsv_reader_creation_time()` and `bcsv_writer_set_creation_time()` belong to it.
- **Converting files** (1.6, see [above](#converting-files-16)): `bcsv_convert_file(in, out, &options, &report)`. Zero-initialise both
  structs and set their `struct_size`; both can be NULL.
- **Writer settings**: `bcsv_writer_open()` clamps out-of-range values instead of rejecting them: `compress` to 0–9 (negative: 9), `block_size_kb` to 64–1048576.
- **Writer codecs**: `bcsv_writer_create(layout)` (flat), `bcsv_writer_create_zoh(layout)` (zero-order hold), `bcsv_writer_create_delta(layout)` (delta + VLE encoding). Since 1.6 `bcsv_writer_create_ex(layout, name)` takes the codec by name: `"flat"`, `"zoh"`, `"delta"` or `"delta_sparse"`.
- **Extended reader**: `bcsv_reader_open_ex(reader, filename, rebuild_footer)` with `true` also opens a file with a damaged footer or packet, with the packets before the damage (a file whose writer never reached close() needs no rebuild); `bcsv_reader_read(reader, index)` provides random-access by row index. A `NO_FILE_INDEX` file needs no rebuild to open: the first `bcsv_reader_read()` builds the index from the packets, and fails with `Cannot build the packet index: ...` if they disagree with the footer's row count.
- **Row position semantics**: `bcsv_reader_index()` returns the core `rowPos()`. It starts at 0; after each successful sequential `bcsv_reader_next()` it is **1-based** (the count of rows consumed, so the current row is `bcsv_reader_index() - 1`), while after random-access `bcsv_reader_read(reader, index)` it is the **0-based** `index` passed to `read()`. `bcsv_sampler_source_row_pos()` follows the sequential convention (1-based after a matching row). Python `Reader.row_pos()` follows the same sequential convention (0 before reading, 1-based count of rows consumed after `read_next()`).
- **Handle ownership**: layout handles passed to writer/CSV-writer creation are borrowed, as is a reader passed to the sampler; keep the owner alive until the borrower is destroyed. `bcsv_writer_row()` / `bcsv_reader_row()` return borrowed handles that must not be destroyed. Do not set values on a reader's row (C API with a cast, C# and Unity `reader.Row`): in zero-order-hold and delta files a value set there can show up in later rows. Clone the row first. `bcsv_shutdown()` closes/destroys all live handles in kind order at exit (ADR-0006).
- **CSV reader/writer**: `bcsv_csv_reader_create(layout, delimiter, decimal_sep)` and `bcsv_csv_writer_create(layout, delimiter, decimal_sep)` for reading and writing plain CSV files through the same row API.
- **File flags**: `bcsv_file_flags_t` enum supports `BCSV_FLAG_NONE`, `BCSV_FLAG_ZOH`, `BCSV_FLAG_NO_FILE_INDEX`, `BCSV_FLAG_STREAM_MODE`, `BCSV_FLAG_BATCH_COMPRESS`, `BCSV_FLAG_DELTA_ENCODING` and, since 1.6, `BCSV_FLAG_SCHEMA_SECTION`, `BCSV_FLAG_DELTA_SPARSE`, `BCSV_FLAG_ZSTD_COMPRESS`, `BCSV_FLAG_HEADER_METADATA`.
- **Error API**: `bcsv_last_error()` returns the thread-local last error string.
  `bcsv_clear_last_error()` explicitly resets error state. Row accessors give a
  fresh error channel per call (`docs/ERROR_HANDLING.md` §5); other functions
  set the channel on failure. Check return values first and consult
  `bcsv_last_error()` for detail.
- **Checked getters** (1.5.20, ADR-0006): every `bcsv_row_get_*` rejects a
  wrong-typed column (fallback value + error) instead of reading mismatched
  bytes as older builds could, and `bcsv_row_get_double` additionally widens
  the exactly-representable types (ADR-0006). `bcsv_row_try_get_*` twins
  return `true`/`false` and leave `*out` untouched on failure — one P/Invoke
  per read for managed bindings.
- **Idempotent destroys + `bcsv_shutdown()`** (1.5.20, ADR-0006): every
  `*_destroy` claims its handle once; a second destroy is a reported no-op
  instead of a double free. `bcsv_shutdown()` closes all open writers and
  destroys all live handles at exit (call it after your last file operation,
  from one thread).
- **Non-blocking flush** (1.5.23): `bcsv_writer_flush_async(writer)` — see
  [Flushing without waiting](#flushing-without-waiting-1523).
- **Poison check**: `bcsv_writer_is_poisoned(writer)` after a failed write —
  with a packet file codec (the default) a flush starts a new packet, clears the
  poison and writing continues. Stream files stay poisoned until closed.

### Row Visitor API

The visitor API iterates over columns in a row without knowing their type at compile time, dispatching each value through a callback:

```c
// Callback signature
void my_visitor(size_t col_index, bcsv_type_t col_type,
                const void* value, void* user_data);

// Visit columns [start_col, start_col + count)
bcsv_row_visit_const(row, 0, bcsv_row_column_count(row),
                     my_visitor, &my_context);
```

- **`bcsv_row_column_count(row)`** returns the number of columns in the row's layout.
- **`bcsv_row_visit_const(row, start, count, cb, user_data)`** invokes `cb` for each column in the range. The `value` pointer points to the native type (`int32_t*`, `double*`, `const char*`, `bool*`, etc.).

### Sampler API (Filter & Project)

The Sampler applies expression-based filtering (conditional) and projection (selection) over a reader, powered by a bytecode VM with sliding-window look-behind/look-ahead:

```c
bcsv_reader_t reader = bcsv_reader_create();
bcsv_reader_open(reader, "data.bcsv");

bcsv_sampler_t sampler = bcsv_sampler_create(reader);

// Filter: only rows where temperature > 25
bcsv_sampler_set_conditional(sampler, "X[0][1] > 25.0");

// Project: timestamp and temperature only
bcsv_sampler_set_selection(sampler, "X[0][0], X[0][1]");

while (bcsv_sampler_next(sampler)) {
    const_bcsv_row_t row = bcsv_sampler_row(sampler);
    double ts   = bcsv_row_get_double(row, 0);
    double temp = bcsv_row_get_double(row, 1);
}

bcsv_sampler_destroy(sampler);
bcsv_reader_close(reader);
bcsv_reader_destroy(reader);
```

**Key functions:**
- `bcsv_sampler_create(reader)` / `bcsv_sampler_destroy(sampler)` — lifecycle
- `bcsv_sampler_set_conditional(sampler, expr)` — compile a filter expression (returns `true` on success)
- `bcsv_sampler_set_selection(sampler, expr)` — compile a projection expression
- `bcsv_sampler_set_mode(sampler, mode)` — set boundary mode (`BCSV_SAMPLER_TRUNCATE` or `BCSV_SAMPLER_EXPAND`)
- `bcsv_sampler_next(sampler)` — advance to next matching row
- `bcsv_sampler_row(sampler)` — access the current output row
- `bcsv_sampler_output_layout(sampler)` — layout of projected columns
- `bcsv_sampler_source_row_pos(sampler)` — position in the source file
- `bcsv_sampler_error_msg(sampler)` — compilation error detail

---

## Python API (PyBCSV)

**Type:** Pip-installable package with native C++ bindings  
**Documentation:** [python/README.md](../python/README.md)  
**Performance:** Fast (native nanobind bindings, minimal overhead)

### Key Features

- **Pandas integration**: Native DataFrame support
- **Pythonic API**: Context managers, iterators, list comprehensions
- **Type hints**: Full typing support
- **NumPy compatible**: Direct array conversion
- **Automatic memory management**: Python GC handles cleanup

### Installation

```bash
pip install pybcsv
```

### Quick Example

```python
import pybcsv

# Create layout
layout = pybcsv.Layout()
layout.add_column("id", pybcsv.ColumnType.INT32)
layout.add_column("value", pybcsv.ColumnType.DOUBLE)
layout.add_column("name", pybcsv.ColumnType.STRING)

# Write data
with pybcsv.Writer(layout) as writer:
    writer.open("data.bcsv", compression_level=6)
    writer.write_row([42, 3.14, "Alice"])
    writer.write_row([43, 2.71, "Bob"])

# Read data
with pybcsv.Reader() as reader:
    reader.open("data.bcsv")
    for row in reader:
        print(f"ID: {row[0]}, Value: {row[1]}, Name: {row[2]}")
```

### Pandas Integration

```python
import pandas as pd
import pybcsv

# Write DataFrame to BCSV
df = pd.DataFrame({
    'id': [1, 2, 3],
    'value': [1.1, 2.2, 3.3],
    'name': ['Alice', 'Bob', 'Charlie']
})
pybcsv.write_dataframe(df, "data.bcsv")

# Read BCSV to DataFrame
df = pybcsv.read_dataframe("data.bcsv")
print(df.head())
```

### When to Use

- ✅ Data science and analysis workflows
- ✅ Pandas/NumPy integration needed
- ✅ Rapid prototyping and scripting
- ✅ Jupyter notebooks
- ✅ Machine learning pipelines

---

## C# API (.NET)

**Type:** NuGet package with P/Invoke to native library  
**Documentation:** [csharp/README.md](../csharp/README.md)  
**Performance:** Fast (minimal marshaling overhead)

### Key Features

- **Full BCSV feature set**: Sequential and random-access I/O, Sampler, CSV interop
- **Columnar bulk I/O**: Read/write entire columns at once with pinned arrays
- **Typed accessors**: `GetInt32()`, `GetDouble()`, `GetString()`, etc.
- **Cross-platform**: Windows x64/ARM64, Linux x64/ARM64, macOS x64/ARM64
- **Minimal GC pressure**: Efficient P/Invoke with unmanaged memory

### Installation

```bash
dotnet add package Bcsv
```

### Quick Example

```csharp
using Bcsv;

// Define schema
var layout = new BcsvLayout();
layout.AddColumn("timestamp", ColumnType.Double);
layout.AddColumn("temperature", ColumnType.Float);
layout.AddColumn("label", ColumnType.String);

// Write data
using var writer = new BcsvWriter(layout);
writer.Open("data.bcsv");
writer.Row.SetDouble(0, 1.0);
writer.Row.SetFloat(1, 23.5f);
writer.Row.SetString(2, "sensor-A");
writer.WriteRow();
writer.Close();

// Read data
using var reader = new BcsvReader();
reader.Open("data.bcsv");
while (reader.ReadNext())
{
    double ts = reader.Row.GetDouble(0);
    float temp = reader.Row.GetFloat(1);
    string label = reader.Row.GetString(2);
}
```

### When to Use

- ✅ .NET desktop and server applications
- ✅ Data pipelines and ETL workflows
- ✅ Time-series storage in C# projects
- ✅ Cross-platform data exchange
- ✅ High-throughput columnar bulk I/O

---

## Unity Plugin

For Unity game engine integration, BCSV provides a dedicated set of C# bindings optimized for the Unity runtime. See **[unity/README.md](../unity/README.md)** for installation, usage examples, platform support, and troubleshooting.

---

## API Selection Guide

### Choose C++ API when:
- You need maximum performance (millions of rows/sec)
- Building embedded systems or real-time applications
- Using C++ already in your project
- Need compile-time type safety
- Want zero abstraction overhead

### Choose C API when:
- Writing pure C code
- Creating bindings for other languages
- Need stable ABI for plugin systems
- Interfacing with legacy C codebases
- Building language-agnostic tools

### Choose Python API when:
- Working with data science/analysis
- Need Pandas/NumPy integration
- Prototyping or scripting
- Using Jupyter notebooks
- Building machine learning pipelines

### Choose C# API when:
- Building .NET desktop or server applications
- Need high-throughput columnar bulk I/O
- Working with data pipelines in C#
- Want Sampler-based filtering and projection
- Need cross-platform .NET 8/10 support

---

## Performance Comparison

The authoritative current numbers are in
[benchmark/BENCHMARK_REPORT_1.5.26.md](../benchmark/BENCHMARK_REPORT_1.5.26.md)
and the operating guide in [benchmark/README.md](../benchmark/README.md).
The report covers the C++ core (15 dataset profiles, all codecs, flexible and static
layouts, CSV for comparison), the sampler and the C API. It has no table for Python
and C#.

Medians on an AMD Ryzen 9 5900X with 100,000 rows per profile:

| | Size vs CSV | Write (rows/s) | Read (rows/s) |
|---|---:|---:|---:|
| CSV | 100% | 0.8 M | 0.8 M |
| Default writer (Delta, LZ4 level 6) | 12% | 0.9 M | 13.8 M |
| Delta, LZ4 level 1 | 16% | 3.1 M | 6.3 M |
| ZoH, LZ4 level 1 | 35% | 2.8 M | 5.5 M |
| Flat, LZ4 level 1 | 32% | 3.6 M | 8.1 M |

Static layouts write 3–11% faster and read 1.4–1.6 times as fast with Flat and ZoH;
with Delta they read slower (0.76 times). To compare library versions, use
`benchmark/compare_versions.py`.

---

## Small floats (since 1.6)

| Column type | Format | Largest value | Too large becomes |
|---|---|---|---|
| `FLOAT16` | IEEE 754 binary16 | 65504 | infinity |
| `FLOAT8_E4M3` | OCP E4M3, no infinity | 448 | NaN |
| `FLOAT8_E5M2` | OCP E5M2 | 57344 | infinity |

They only store: calculate with `float` or `double`. Reading is exact, writing rounds to the nearest value, ties to even.

| | One cell | Whole columns |
|---|---|---|
| C++ | `bcsv::float16`, `float8_e4m3`, `float8_e5m2`; explicit conversion: `row.set(0, float16(0.1f))`, `static_cast<float>(row.get<float16>(0))` | – |
| C, C#, Unity | as `float`: `bcsv_row_get_float16()`, `bcsv_row_get_float8()`, `GetFloat16()`, `GetFloat8()` and the setters. The `float8` functions serve both FLOAT8 types. `bcsv_row_get_double()` and `GetDouble()` read them too | raw bits: `uint16_t` / `ushort`, `uint8_t` / `byte` |
| Python | `float` | `FLOAT16`: `numpy.float16`, Arrow `halffloat`. FLOAT8: `float32`, because neither has an 8-bit float |

pybcsv raises an error for a value that is too large, as for all types. In CSV files they are written like a `float`; a cell that is too
large, or nonzero but rounds to 0, counts as a parse error. The CLI tools name them `float16` (or `f16`, `half`), `float8_e4m3` and `float8_e5m2`; `csv2bcsv` and
`bcsvCast` use them only on request.

## File Flags, and those that are output-only

`FileFlags` is a bit set carried in every file's header, and it is reported by
every binding. Some of its members are settings a caller chooses; **the others are
outputs, and passing them to a writer does nothing.**

| flag | value | settable at open? |
|---|---:|---|
| `NO_FILE_INDEX` | 2 | yes |
| `STREAM_MODE` | 4 | yes |
| `BATCH_COMPRESS` | 8 | yes |
| `ZSTD_COMPRESS` (1.6) | 128 | yes, with `BATCH_COMPRESS` and a compression level of at least 1 |
| `ZERO_ORDER_HOLD` | 1 | **no — set from the row codec** |
| `DELTA_ENCODING` | 16 | **no — set from the row codec** |
| `DELTA_SPARSE` (1.6) | 64 | **no — set from the row codec** |
| `SCHEMA_SECTION` (1.6) | 32 | **no — set if compressing the column names pays off** |
| `HEADER_METADATA` (1.6) | 256 | **no — set if the header has metadata** |

A combination that no file can have, or a bit without a meaning, makes `open()` fail, before an
existing file is overwritten. (1.5 ignored such bits.)

The row-codec bits describe how the rows in a file were actually encoded, so
they cannot be a request. A writer strips them from whatever the caller passed
and sets them from its own codec, because a header claiming one codec while the
rows were produced by another is a file no reader can trust.

That is correct and deliberate. What it is not is visible — so **this compiles,
reads as if it works, and has no effect**:

```csharp
writer.Open(path, flags: FileFlags.ZeroOrderHold | FileFlags.BatchCompress);
```

The codec is chosen where the writer is constructed, and nowhere else. `delta` is the default.
`delta_sparse` (1.6) is for files with many columns of which most rarely change: such a column costs nothing
in a row, so wide recordings are smaller, above all without compression, and faster to write and to read.
It also suits strings that come again, such as states or names: a repeat within a packet is a short reference.

```cpp
bcsv::WriterZoH<bcsv::Layout> writer(layout);    // C++: a template argument
```
```csharp
new BcsvWriter(layout, "zoh");                   // C#
```
```python
pybcsv.Writer(layout, "zoh")                     # Python
```

Asking for `BATCH_COMPRESS` (8) alone gives a different header with each codec:

| row codec | asked | in the file |
|---|---:|---|
| `delta` | 8 | 24 = `BATCH_COMPRESS \| DELTA_ENCODING` |
| `delta_sparse` | 8 | 72 = `BATCH_COMPRESS \| DELTA_SPARSE` |
| `zoh` | 8 | 9 = `ZERO_ORDER_HOLD \| BATCH_COMPRESS` |
| `flat` | 8 | 8 = `BATCH_COMPRESS` |

**Since 1.5.17 a writer will tell you what it actually wrote**, rather than
requiring the file to be closed and reopened to find out:

| API | |
|---|---|
| C++ | `writer.fileFlags()` |
| C | `bcsv_writer_file_flags(writer)` |
| C# / Unity | `writer.FileFlags` |
| Python | `writer.file_flags()` |

The reader has always reported the same thing for a file it has open
(`reader.fileFlags()`, `bcsv_reader_file_flags`, `reader.FileFlags`,
`reader.file_flags()`).

> **Python before 1.5.17 could not express a combination at all.** `FileFlags`
> was bound as an `IntEnum` with hand-written operators returning a bare `int`,
> so `BATCH_COMPRESS | NO_FILE_INDEX` produced `10`, every write function
> rejected it as the wrong type, and `FileFlags(10)` raised `ValueError`. It is
> an `IntFlag` now and combines normally. C# was never affected.

### Flushing without waiting (1.5.23)

A flush closes the current packet, which makes every row written so far
readable after a crash. With the batch codec (the default) the caller used
to wait for that packet's compression and write — milliseconds at level 6, and
hundreds of milliseconds when the disk stalls. The non-blocking variant closes
the same packet, so the file is byte-for-byte identical, and returns once the
packet is handed to the codec's background thread:

| API | blocking (unchanged) | non-blocking |
|---|---|---|
| C++ | `writer.flush()` | `writer.flushAsync()` |
| C | `bcsv_writer_flush(writer)` | `bcsv_writer_flush_async(writer)` |
| C# / Unity | `writer.Flush()` | `writer.Flush(wait: false)` |
| Python | `writer.flush()` | `writer.flush(wait=False)` |

At most one packet is in flight: if the previous one is still being written,
the non-blocking call waits for it. A failed write is reported by the next
call that waits for that packet: a blocking flush, a non-blocking flush with
new rows, a write that crosses a packet boundary, or `close()`. Rows reach
the OS when the background write completes, not when the call returns, so a
process crash right after it can lose that packet. File codecs without a
background thread (`BATCH_COMPRESS` off, stream mode) flush synchronously.

---

## Interoperability

All APIs produce **identical binary format** - files are 100% compatible:

```
C++ Writer → Python Reader ✅
Python Writer → C# Reader ✅
C API Writer → C++ Reader ✅
[Any API] → [Any API] ✅
```

See [INTEROPERABILITY.md](INTEROPERABILITY.md) for cross-language examples and best practices.

---

## Feature Matrix

| Feature | C++ | C | Python | C# |
|---------|-----|---|--------|-----|
| Sequential write | ✅ | ✅ | ✅ | ✅ |
| Sequential read | ✅ | ✅ | ✅ | ✅ |
| Random access | ✅ | ✅ | ✅ | ✅ |
| Compression (LZ4, zstd) | ✅ | ✅ | ✅ | ✅ |
| Zero-Order Hold | ✅ | ✅ | ✅ | ✅ |
| Delta encoding | ✅ | ✅ | ✅ | ✅ |
| CSV read/write | ✅ | ✅ | ✅ | ✅ |
| Checksums (xxHash64) | ✅ | ✅ | ✅ | ✅ |
| Crash recovery | ✅ | ✅ | ✅ | ✅ |
| Non-blocking flush (1.5.23) | ✅ | ✅ | ✅ | ✅ |
| Sampler (filter/project) | ✅ | ✅ | ✅ | ✅ |
| Row visitor | ✅ | ✅ | ❌ | ❌ |
| Static typing | ✅ | ❌ | ❌ | ❌ |
| Columnar bulk I/O | ❌ | ✅ | ✅ | ✅ |
| Pandas integration | N/A | N/A | ✅ | N/A |
| Polars integration | N/A | N/A | ✅ | N/A |
| C++ header API (CMake + generated version header + LZ4/zstd/xxHash) | ✅ | ❌ | ❌ | ❌ |

**Reading this table.** All five distribution channels ship the *same version
number* from `VERSION.txt` — it is also the file-format version (see
[VERSIONING.md](../VERSIONING.md)). Version parity is not feature parity: this
table is the record of what each binding actually exposes at that version. A `❌`
here means "not surfaced in this language", not "the format cannot do it".

**Version checks.** `scripts/check_versions.py` (and wrapper
`scripts/validate_version.sh`) verifies the committed stamps (`README.md` Current
Version, `unity/package.json`, `csharp/src/Bcsv/Bcsv.csproj`, optional
`python/VERSION.txt`) against `VERSION.txt`; `--tag vX.Y.Z`, `--native <lib>` and
`--python <interpreter>` add release/artifact checks. See
[VERSIONING.md](../VERSIONING.md) for the release procedure and troubleshooting.

Notes on the current gaps:

- **Columnar bulk I/O** is implemented in the C API layer and surfaced by C,
  Python (`read_columns` / `write_columns`) and C#. The C++ core has no
  first-class API for it yet — see backlog item 23.a.
- **Row visitor** is a C++/C construct; Python and C# read rows through typed
  accessors instead.
- **Parquet conversion and null policies** are Python-only
  (`parquet2bcsv` / `bcsv2parquet`). Files they produce are ordinary BCSV and are
  readable from every binding.
- **File-level metadata** rides in a `<file>.bcsv.meta.json` companion, written by
  Python and readable from Python (`read_metadata_json`) and C#/Unity
  (`BcsvMetadata.ReadCompanion`). C and C++ have no reader for it. The companion
  records a SHA-256 of the BCSV file as its identity check; verifying it costs a
  full read of that file, so `ReadCompanion(path, expectedRows, verifyDigest:
  false)` keeps only the cheap `bcsv_bytes` / `bcsv_rows` pre-checks for callers
  who open a large recording through random access. Verify once at ingest, skip
  it per open. **Both readers return only the document's `key_value_metadata`
  object**, which is copied verbatim out of the source Parquet footer; the
  document level around it (`metadata_json_version`, `source_path`,
  `source_sha256`, `bcsv_sha256`, `bcsv_bytes`, `bcsv_rows`) is consumed by the
  binding check and is not exposed. The two levels share one namespace, so the
  same key can appear at both and mean different things — at the document level
  `source_sha256` is the digest of the *Parquet input*, while a pipeline whose
  earlier stage stamped `source_sha256` into that Parquet's footer leaves a
  second, different digest under that name inside `key_value_metadata`. Parse
  the JSON directly when you need the document level. All of this is a stopgap:
  the format gains an in-format metadata section in 1.6.0, and the transitional
  companion APIs (`BcsvMetadata`/`ReadCompanion`, `pybcsv.read_metadata_json`)
  are retired in that same release with a migration path from `.meta.json` — see
  item E12 in `ToDo.md` and `DevelopmentTask_1.6.0.md` F1. Do not build long-lived
  code against the companion.

---

## Getting Help

- **C++ API**: [examples/](../examples/), [tests/](../tests/)
- **C API**: [include/bcsv/bcsv_c_api.h](../include/bcsv/bcsv_c_api.h)
- **Python API**: [python/README.md](../python/README.md), [python/examples/](../python/examples/)
- **C# API**: [csharp/README.md](../csharp/README.md)
- **Unity Plugin**: [unity/README.md](../unity/README.md)
- **Issues**: [GitHub Issues](https://github.com/webertob/bcsv/issues)
