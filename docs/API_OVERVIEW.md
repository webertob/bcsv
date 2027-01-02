# BCSV API Overview

The APIs of C++, C, Python, C# and Unity, and what they share. All of them write
the same file format.

| | C++ | C | Python | C# / Unity |
|---|---|---|---|---|
| **Comes as** | C++20 headers + CMake package | shared library `libbcsv_c_api` | `pip install pybcsv` | NuGet `Bcsv`, Unity package |
| **Types checked** | at compile time (static layout) or run time | run time | run time | run time |
| **Memory** | RAII | create / destroy | automatic | `IDisposable` |

[C++](#c-api-native) · [C](#c-api) · [Python](#python-api) · [C#](#c-api-net) ·
[Unity](#unity-plugin) · [Metadata](#metadata) · [Converting files](#converting-files) ·
[Small floats](#small-floats) · [Codecs and flags](#codecs-and-file-flags) ·
[Feature matrix](#feature-matrix)

---

## C++ API (Native)

Header-based C++20, CMake target `bcsv::bcsv`. See the
[README](../README.md#installation) for installation and
[examples/](../examples/README.md).

Two interfaces, which write the same files: flexible (`Layout`, schema at run
time) and static (`LayoutStatic<Types...>`, schema at compile time).

```cpp
#include <bcsv/bcsv.h>
#include <iostream>
#include <string>

using Layout = bcsv::LayoutStatic<int32_t, double, std::string>;

int main() {
    Layout layout({"id", "value", "name"});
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

    bcsv::Reader<Layout> reader;
    if (!reader.open("data.bcsv")) {
        std::cerr << reader.getErrorMsg() << "\n";
        return 1;
    }
    while (reader.readNext()) {
        std::cout << reader.row().get<0>() << " " << reader.row().get<2>() << "\n";
    }
    return 0;
}
```

`bcsv::ReaderDirectAccess` reads rows by index, `bcsv::Sampler` filters and
projects, `bcsv::CsvReader` / `CsvWriter` use the same rows for CSV.

---

## C API

`#include <bcsv/bcsv_c_api.h>` (C99), library target `bcsv::bcsv_c_api`. The
header documents every function. Only `bcsv_*` symbols are exported
([ADR-0007](adr/0007-c-api-hidden-symbol-visibility.md)).

```c
#include <stdio.h>
#include <bcsv/bcsv_c_api.h>

int main(void) {
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "value", BCSV_TYPE_DOUBLE);

    bcsv_writer_t writer = bcsv_writer_create_ex(layout, "delta");
    if (!bcsv_writer_open(writer, "data.bcsv", true, 6, 8192, BCSV_FLAG_BATCH_COMPRESS)) {
        fprintf(stderr, "%s\n", bcsv_last_error());
        return 1;
    }
    bcsv_row_t row = bcsv_writer_row(writer);
    bcsv_row_set_int32(row, 0, 42);
    bcsv_row_set_double(row, 1, 3.14);
    bcsv_writer_next(writer);

    bcsv_writer_close(writer);      /* writes the last packet and the footer: a full disk shows here */
    if (bcsv_last_error()[0] != '\0') fprintf(stderr, "%s\n", bcsv_last_error());
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
    return 0;
}
```

What to know:

- **Errors.** `bcsv_last_error()` is the thread-local text of the last failure.
  Row getters and setters start a fresh one with every call
  ([error handling](ERROR_HANDLING.md#5-c-api-error-channel)).
- **Checked getters.** A getter of the wrong type gives the fallback value and an
  error; `bcsv_row_get_double` also reads the types that a `double` holds exactly.
  The `bcsv_row_try_get_*` functions return `false` and leave the target alone
  ([ADR-0006](adr/0006-c-api-type-safe-access-and-handle-lifecycle.md)).
- **Row codecs.** `bcsv_writer_create_ex(layout, name)`, or `bcsv_writer_create`
  (flat), `_create_zoh`, `_create_delta`.
- **Settings out of range** are clamped by `bcsv_writer_open()`: the compression
  level to 0–9, the block size to 64–1048576 KB.
- **Reading.** `bcsv_reader_next()` reads in sequence, `bcsv_reader_read(reader, index)`
  by index. `bcsv_reader_open_ex(..., true)` also opens a damaged file that
  `bcsv_reader_open()` refuses; reading fails where the damage is.
- **Row position.** `bcsv_reader_index()` is the number of rows consumed after
  `bcsv_reader_next()` (the current row is that minus 1), and the 0-based index
  after `bcsv_reader_read()`. `bcsv_sampler_source_row_pos()` and Python's
  `row_pos()` count like the former.
- **Handles.** A layout given to a writer and a reader given to a sampler are
  borrowed: keep the owner alive. Rows from `bcsv_writer_row()` and
  `bcsv_reader_row()` must not be destroyed, and a reader's row must not be
  changed: the reader reuses cells. Destroying twice is reported and does nothing;
  `bcsv_shutdown()` closes and destroys everything at exit.
- **Row visitor:** `bcsv_row_visit_const(row, start, count, callback, user_data)`
  calls `callback(column, type, value, user_data)` for a range of columns.

### Sampler

Filters and projects the rows of an open reader with expressions over a window of
rows (`X[row_offset][column]`):

```c
bcsv_reader_t reader = bcsv_reader_create();
bcsv_reader_open(reader, "data.bcsv");
bcsv_sampler_t sampler = bcsv_sampler_create(reader);

bcsv_sampler_set_conditional(sampler, "X[0][1] > 1.0");    /* filter */
bcsv_sampler_set_selection(sampler, "X[0][0], X[0][1]");   /* columns */

while (bcsv_sampler_next(sampler)) {
    const_bcsv_row_t out = bcsv_sampler_row(sampler);
    printf("%d %f\n", bcsv_row_get_int32(out, 0), bcsv_row_get_double(out, 1));
}
bcsv_sampler_destroy(sampler);
bcsv_reader_destroy(reader);
```

Set the expressions before the first `next()`. Setting one later discards the
current row, and a window that looks ahead starts again at the reader's position,
so rows that were already read ahead are not delivered.

---

## Python API

```bash
pip install pybcsv
```

```python
import pybcsv

layout = pybcsv.Layout()
layout.add_column("id", pybcsv.INT32)
layout.add_column("name", pybcsv.STRING)

with pybcsv.Writer(layout) as writer:
    writer.open("data.bcsv", overwrite=True)
    writer.write_row([42, "Alice"])

with pybcsv.Reader() as reader:
    reader.open("data.bcsv")
    for row in reader:
        print(row)
```

pandas, Polars, Arrow, Parquet, CSV, columnar access and the bundled
command-line tools: [python/README.md](../python/README.md).

---

## C# API (.NET)

```bash
dotnet add package Bcsv
```

```csharp
using Bcsv;

using var layout = new BcsvLayout();
layout.AddColumn("timestamp", ColumnType.Double);
layout.AddColumn("label", ColumnType.String);

using (var writer = new BcsvWriter(layout))
{
    writer.Open("data.bcsv", overwrite: true);
    writer.Row.SetDouble(0, 1.0);
    writer.Row.SetString(1, "sensor-A");
    writer.WriteRow();
    writer.Close();
}

using var reader = new BcsvReader();
reader.Open("data.bcsv");
while (reader.ReadNext())
{
    double timestamp = reader.Row.GetDouble(0);
    string label = reader.Row.GetString(1);
}
```

Random access, columnar bulk I/O, sampler and CSV:
[csharp/README.md](../csharp/README.md).

---

## Unity Plugin

The C# API in the namespace `BCSV`, with the components `BcsvRecorder` and
`BcsvPlayer`: [unity/README.md](../unity/README.md).

---

## Metadata

A file can hold typed key/value pairs in its header and in its footer.

```cpp
bcsv::Metadata metadata;
metadata.set("test_bench", "B7");            // text, bool, int64_t, uint64_t, double, bytes,
metadata.set("run", int64_t{42});            // bcsv::Json (stored as text, not checked) or std::monostate
metadata.setColumn(1, "unit", "m/s");        // attribute of a column

bcsv::Writer<bcsv::Layout> writer(layout);
writer.setMetadata(metadata);                // before open()
writer.open("data.bcsv", true);
// ... rows ...
bcsv::Metadata results;
results.set("finished", "limit reached");
writer.setFooterMetadata(results);           // any time before close()
writer.close();

bcsv::Reader<bcsv::Layout> reader;
reader.open("data.bcsv");
for (const auto& [key, value] : reader.metadata()) { /* the user's pairs of both */ }
if (const auto* run = reader.headerMetadata().find("run")) { std::get<int64_t>(*run); }
if (const auto* unit = reader.headerMetadata().column(1, "unit")) { std::get<std::string>(*unit); }
```

| | Write header / footer | Read |
|---|---|---|
| C++ | `setMetadata()`, `setFooterMetadata()` | `metadata()`, `headerMetadata()`, `footerMetadata()` |
| C | `bcsv_writer_set_metadata()`, `bcsv_writer_set_footer_metadata()` | `bcsv_reader_copy_metadata()`, `…_copy_header_metadata()`, `…_copy_footer_metadata()`; destroy each copy |
| Python | `open(..., metadata=, column_metadata=)`, `set_footer_metadata()` | `metadata()`, `header_metadata()`, `footer_metadata()`, `column_metadata()` |
| C#, Unity | `SetMetadata()`, `SetFooterMetadata()`, `CopyMetadata()` | `Metadata`, `HeaderMetadata`, `FooterMetadata` |
| Tools | `csv2bcsv --metadata`, `bcsvConvert --metadata` / `--footer-metadata` | `bcsvHeader -m` |

In C:

```c
bcsv_metadata_t metadata = bcsv_metadata_create();
bcsv_metadata_set_int64(metadata, "run", 3, 42);
bcsv_metadata_set_data(metadata, "bcsv.col.1.unit", 15, BCSV_META_STRING, "m/s", 3);
bcsv_writer_set_metadata(writer, metadata);              /* before bcsv_writer_open(); copies */
bcsv_metadata_destroy(metadata);

/* later, from an open reader */
metadata = bcsv_reader_copy_metadata(reader);            /* the user's pairs of header and footer */
for (size_t i = 0; i < bcsv_metadata_count(metadata); ++i) {
    int64_t number;
    if (bcsv_metadata_type(metadata, i) == BCSV_META_INT64 && bcsv_metadata_get_int64(metadata, i, &number)) {
        printf("%s = %lld\n", bcsv_metadata_key(metadata, i, NULL), (long long)number);
    }
}
bcsv_metadata_destroy(metadata);
```

The rules:

- **Header metadata** survives a crash and works with every file codec. **Footer
  metadata** is for what is known at the end: it is lost if the writer crashes,
  and stream files, which have no footer, refuse it. A key is in one of the two,
  not in both.
- **Keys** are 1 to 1024 bytes of UTF-8. Those that start with `bcsv.` are
  reserved; `metadata` leaves them out, header and footer metadata return them.
- **Column attributes** are reserved keys: `unit`, `description` (text), `index`,
  `volatile`, `monotonic`, `ordered`, `source_nullable` (bool) and `nulls_filled`
  (unsigned integer). They describe the data; BCSV does not act on them. They
  belong to column numbers.
- **Size:** at most 32 MiB each for header and footer, where a pair counts 64
  bytes besides its key and value.
- **Copying** from another file: copy the whole object, or `selectColumns()` (C:
  `bcsv_metadata_select_columns`, C#: `CopyMetadata(reader, columns)`, Python:
  `metadata_from=`) if the columns differ. That keeps reserved keys of newer
  releases.
- A writer forgets the metadata at `close()`.
- `hasFooter()` is false for stream files, interrupted files and a damaged footer.
- **Creation time:** `setCreationTime()` (`bcsv_writer_set_creation_time`,
  `creation_time=`, `SetCreationTime`) replaces the time in the header, for example
  by 0 (unknown) for files that must be equal byte for byte. The Python functions
  that write a file take `creation_time=` too, as do `BcsvColumns.WriteColumns`
  (`creationTime:`) and the tools `csv2bcsv`, `parquet2bcsv` and `bcsvConvert`
  (`--creation-time`).

---

## Converting files

A file of any readable version can be written again: as 1.6, with other codecs or
metadata, or as a file that every program of bcsv 1.5 can read.

```cpp
bcsv::convertFile("old.bcsv", "new.bcsv");                               // any version to 1.6

bcsv::ConvertOptions options;
options.target = bcsv::FormatTarget::V1_5;
options.drop_metadata = true;                                            // else refused if there is any
const bcsv::ConvertReport report = bcsv::convertFile("new.bcsv", "for_1_5.bcsv", options);
for (const std::string& change : report.changes) std::puts(change.c_str());   // "row codec: delta_sparse -> delta"
```

The same as `bcsv_convert_file()` (C; zero-initialise both structs and set their
`struct_size`, or pass NULL), `pybcsv.convert_file()`, `BcsvFile.Convert()` and
the tool [`bcsvConvert`](../src/tools/CLI_TOOLS.md#bcsvconvert--convert-between-formats-and-codecs).

- Packets are copied as they are if the codecs, the level, the packet size and
  the column types stay the same; otherwise all rows are written again. Values
  never change.
- The creation time stays, unless `creation_time` is given (`CreationTime` in C#).
- Given header and footer metadata are merged into those of the input: a pair
  replaces that of its key. A key that the input has in the other section is
  refused. `drop_metadata` leaves the metadata of the input out, so the given
  pairs are all there is.
- For 1.5, `delta_sparse` becomes `delta` and `packet_zstd_batch` becomes
  `packet_lz4_batch`, unless other codecs are named. Metadata and FLOAT16 or
  FLOAT8 columns are refused, before anything is written, without
  `drop_metadata` and `widen_small_floats`.
- The output is read back and compared before it gets its name. A failure leaves
  no output, and an existing one, which needs `overwrite`, unchanged.
- An interrupted recording is converted without any option: all complete rows,
  and `changes` says that data may be missing.
- Damage is an error. All checksums are compared before anything is written. With
  `salvage` the rows before the first damage are converted.

---

## Small floats

| Column type | Format | Largest value | Too large becomes |
|---|---|---|---|
| `FLOAT16` | IEEE 754 binary16 | 65504 | infinity |
| `FLOAT8_E4M3` | OCP E4M3, no infinity | 448 | NaN |
| `FLOAT8_E5M2` | OCP E5M2 | 57344 | infinity |

They only store: calculate with `float` or `double`. Reading is exact, writing
rounds to the nearest value, ties to even.

| | One cell | Whole columns |
|---|---|---|
| C++ | `bcsv::float16`, `float8_e4m3`, `float8_e5m2`; explicit conversion: `row.set(0, bcsv::float16(0.1f))`, `static_cast<float>(row.get<bcsv::float16>(0))` | – |
| C, C#, Unity | as `float`: `bcsv_row_get_float16()`, `bcsv_row_get_float8()`, `GetFloat16()`, `GetFloat8()` and the setters. The `float8` functions serve both FLOAT8 types. `bcsv_row_get_double()` and `GetDouble()` read them too | raw bits: `uint16_t` / `ushort`, `uint8_t` / `byte` |
| Python | `float` | `FLOAT16`: `numpy.float16`, Arrow `halffloat`. FLOAT8: `float32`, because neither has an 8-bit float |

pybcsv raises for a value that is too large, as for all types. In CSV files they
are written like a `float`; a cell that is too large, or nonzero but rounds to 0,
counts as a parse error. The tools name them `float16` (or `f16`, `half`),
`float8_e4m3` and `float8_e5m2`; `csv2bcsv` and `bcsvCast` use them only on
request.

---

## Codecs and file flags

The **row codec** is chosen where the writer is constructed:

| Name | |
|---|---|
| `delta` | default |
| `delta_sparse` | for files with many columns of which most rarely change: such a column costs nothing in a row, and a string that comes again in a packet is a short reference |
| `zoh` | stores only values that changed |
| `flat` | stores every value |

`delta_sparse` keeps the string dictionary of a packet in memory: up to about
12 MiB per writer or reader, much less for few or short strings.

```cpp
bcsv::WriterDeltaSparse<bcsv::Layout> writer(layout);    // C++: a template argument
```

```csharp
new BcsvWriter(layout, "delta_sparse");                  // C#
```

```python
pybcsv.Writer(layout, "delta_sparse")                    # Python
```

The **file codec** follows from the flags and the compression level given to
`open()` (0 = none, default 6 with `BATCH_COMPRESS`; see
[compression](INTEROPERABILITY.md#compression)).

`FileFlags` are stored in the header. Only some are settings; a writer replaces
the others by its own:

| Flag | Value | Settable at `open()` |
|---|---:|---|
| `NO_FILE_INDEX` | 2 | yes |
| `STREAM_MODE` | 4 | yes |
| `BATCH_COMPRESS` | 8 | yes (default) |
| `ZSTD_COMPRESS` | 128 | yes, with `BATCH_COMPRESS` and a level of at least 1 |
| `ZERO_ORDER_HOLD` | 1 | no: follows from the row codec |
| `DELTA_ENCODING` | 16 | no: follows from the row codec |
| `DELTA_SPARSE` | 64 | no: follows from the row codec |
| `SCHEMA_SECTION` | 32 | no: set if compressing the column names pays off |
| `HEADER_METADATA` | 256 | no: set if the header has metadata |

So `flags: FileFlags.ZeroOrderHold` compiles and has no effect. A combination that
no file can have, or an unknown bit, makes `open()` fail before an existing file
is overwritten. The flags of the file are `fileFlags()` on a writer or reader
(`bcsv_writer_file_flags`, `FileFlags`, `file_flags()`).

### Flushing without waiting

A flush closes the current packet, which makes every row written so far readable
after a crash. With the batch codec (the default) the caller waits for the
compression and the write, unless it uses the non-blocking variant:

| | waits | returns at once |
|---|---|---|
| C++ | `writer.flush()` | `writer.flushAsync()` |
| C | `bcsv_writer_flush(writer)` | `bcsv_writer_flush_async(writer)` |
| C#, Unity | `writer.Flush()` | `writer.Flush(wait: false)` |
| Python | `writer.flush()` | `writer.flush(wait=False)` |

At most one packet is in flight. A failed write is reported by the next call that
waits for that packet. Rows reach the operating system when the background write
completes. Without a background thread (no `BATCH_COMPRESS`, stream mode) a
flush always waits.

After a row that could not be written, `isPoisoned()` is true and further rows are
refused until a flush starts a new packet; a stream file has to be closed.

### Writing from a worker thread

`bcsv::AsyncWriter<LayoutType, RowCodec>` (C++ and `pybcsv.AsyncWriter`) runs row
encoding, packet compression and file I/O on one worker thread over a bounded
ring of rows. `writeRow()` copies the row into the ring and returns; it blocks
only while the ring is full, and `tryWriteRow()` refuses instead of blocking.
`flush()` waits until every earlier row is in the OS; `flushAsync()` queues the
flush point. Files are byte-identical to `Writer`. The default queue holds 1024
rows; `queueRows = 0` is a synchronous pass-through without a thread. Worker
errors are sticky and reported by the next call and by `close()`. Compiled with
`BCSV_ENABLE_ASYNC_WRITER` (default ON). See
[ADR-0017](adr/0017-async-writer.md).

### Reading only selected columns

`Reader::setDecodeMask(const std::vector<bool>&)` (call after `open()` and
before the first `readNext()`) lets the `delta` row codec skip the columns not
selected; masked columns keep stale values in `row()`. Other row codecs fall
back to decoding all columns. pybcsv `read_to_arrow(columns=...)` and
`read_dataframe(columns=...)` use it; the packet is still read and decompressed
whole. See [ADR-0018](adr/0018-column-projected-decode.md).

### Pipes

`Reader::open(std::istream&)` and `Writer::open(std::ostream&, level, blockSizeKB, flags)` take
any stream, also one that cannot seek, such as a pipe or a socket. All codecs work, and everything that takes a
`Reader`, such as `Sampler`. About one packet is held in memory. Of a pipe `hasFooter()` and
`footerMetadata()` are known only after the last row. See [ADR-0019](adr/0019-pipes.md).

### Expressions

`Sampler::setConditional()` and `setSelection()` take column names (`voltage > 12`), `X[0]["any name"]` or
`X[0][2]`, and other rows as `X[-1]["voltage"]`; the [syntax](../src/tools/CLI_TOOLS.md#expression-syntax)
is that of the tools. `setParameter("limit", 12.0)` gives `$limit` a value. `SamplerEdits`
(`bcsv/sampler/sampler_edits.h`) deletes rows and assigns values to cells:

```cpp
bcsv::SamplerEdits<bcsv::Layout> edits(reader.layout());
edits.setConditional("status == 'FAULT'");
edits.addAssignment("retries = retries + 1");
while (reader.readNext()) {
    writer.row() = reader.row();
    if (edits.apply(writer.row())) writer.writeRow();   // false: to be deleted
}
```

---

## Feature Matrix

| Feature | C++ | C | Python | C# / Unity |
|---------|-----|---|--------|-----|
| Sequential write and read | ✅ | ✅ | ✅ | ✅ |
| Random access | ✅ | ✅ | ✅ | ✅ |
| All row and file codecs | ✅ | ✅ | ✅ | ✅ |
| Metadata, column attributes | ✅ | ✅ | ✅ | ✅ |
| Small floats | ✅ | ✅ | ✅ | ✅ |
| Converting files, downgrade to 1.5 | ✅ | ✅ | ✅ | ✅ |
| CSV read/write | ✅ | ✅ | ✅ | ✅ |
| Non-blocking flush | ✅ | ✅ | ✅ | ✅ |
| Writing from a worker thread (`AsyncWriter`) | ✅ | ❌ | ✅ | ❌ |
| Column-projected decode (`delta`) | ✅ | ❌ | ✅ | ❌ |
| Pipes and other streams | ✅ | ❌ | ❌ | ❌ |
| Sampler (filter/project) | ✅ | ✅ | ✅ | ✅ |
| Changing rows by expressions (`SamplerEdits`) | ✅ | ❌ | ❌ | ❌ |
| Row visitor | ✅ | ✅ | ❌ | ❌ |
| Static typing | ✅ | ❌ | ❌ | ❌ |
| Columnar bulk I/O | ❌ | ✅ | ✅ | ✅ |
| pandas, Polars, Arrow, Parquet | ❌ | ❌ | ✅ | ❌ |
| Recorder and player components | ❌ | ❌ | ❌ | Unity |

A `❌` means "not offered in this language", not "the format cannot do it". Files
made from Parquet are ordinary BCSV files.
