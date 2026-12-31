# PyBCSV — Python Bindings for BCSV Library

High-performance Python bindings for the [BCSV](https://github.com/webertob/bcsv) (Binary CSV) library — fast, compact time-series storage with pandas integration.

## Features

- **High Performance**: Binary format with optional LZ4 or zstd compression and delta encoding
- **Pandas Integration**: Columnar DataFrame read/write via numpy zero-copy
- **Type Safety**: Preserves column types and data integrity (bool, integers, floats from 8 to 64 bit, strings)
- **Cross-platform**: Linux (x86_64, ARM64), macOS (x86_64, ARM64), Windows (AMD64, ARM64)
- **Context Managers**: All readers/writers support `with` statements
- **Streaming I/O**: Row-by-row read/write, never loads entire file into memory
- **Direct Access**: Random-access reads by row index via `ReaderDirectAccess`
- **Sampler**: Bytecode VM for server-side row filtering and column projection
- **CSV Interop**: Convert between CSV and BCSV via `from_csv()` / `to_csv()`

## Installation

```bash
pip install pybcsv

# With pandas support
pip install pybcsv[pandas]
```

### Developing from a checkout

Install into a virtualenv, never the user site:

```bash
python -m venv .venv
.venv/bin/python -m pip install -e python
```

Two things to know about the editable install:

- After a release bump, **reinstall it**. The compiled extension auto-rebuilds on
  import, but its version string does not, so it keeps reporting the previous
  release while carrying the current code — which then labels benchmark results
  with the wrong version:

  ```bash
  .venv/bin/python -m pip install -e python --no-deps --force-reinstall
  ```

- A stray editable install in `~/.local` shadows the venv for every interpreter
  outside it and puts broken `bcsv2parquet` / `parquet2bcsv` scripts on `PATH`.
  The symptom is an import error naming `DEFAULT_COMPRESSION_LEVEL`.

Verify what is actually installed, and see [VERSIONING.md](../VERSIONING.md) for
the details of both failure modes:

```bash
scripts/check_versions.py --skip-manifests --python .venv/bin/python
```

## Quick Start

### Write and Read

```python
import pybcsv

# Define schema
layout = pybcsv.Layout()
layout.add_column("id", pybcsv.INT32)
layout.add_column("name", pybcsv.STRING)
layout.add_column("value", pybcsv.DOUBLE)

# Write rows (context manager auto-closes)
with pybcsv.Writer(layout) as writer:
    writer.open("data.bcsv")
    writer.write_row([1, "Alice", 123.45])
    writer.write_row([2, "Bob", 678.90])

# Read all rows
with pybcsv.Reader() as reader:
    reader.open("data.bcsv")
    for row in reader:          # iterator protocol
        print(row)
    # or: all_rows = reader.read_all()
```

### Pandas Integration

```python
import pybcsv
import pandas as pd

df = pd.DataFrame({
    'id': [1, 2, 3],
    'name': ['Alice', 'Bob', 'Charlie'],
    'value': [123.45, 678.90, 111.22]
})

# Write DataFrame (columnar path, numpy zero-copy for numerics)
pybcsv.write_dataframe(df, "data.bcsv")

# Read back as DataFrame
df_read = pybcsv.read_dataframe("data.bcsv")
```

### CSV Conversion

```python
import pybcsv

pybcsv.from_csv("input.csv", "output.bcsv")   # CSV → BCSV
pybcsv.to_csv("output.bcsv", "output.csv")    # BCSV → CSV
```

### Polars Integration

Zero-copy Polars DataFrame I/O via the Arrow C Data Interface:

```python
import pybcsv

# Read BCSV → Polars DataFrame (zero-copy via Arrow)
df = pybcsv.read_polars("data.bcsv")

# Write Polars DataFrame → BCSV
pybcsv.write_polars(df, "output.bcsv", row_codec="delta")
```

Install with the optional Polars dependency:

```bash
pip install pybcsv[polars]
```

### Random Access

```python
import pybcsv

with pybcsv.ReaderDirectAccess() as da:
    da.open("data.bcsv")
    print(f"Total rows: {len(da)}")
    row = da[42]         # read row 42 directly (O(1) seek)
    print(da.read(100))  # alternative syntax
```

## Bundled Native CLI Tools

The wheel ships the core BCSV command-line tools as native, version-matched
binaries — installed into the environment's scripts directory, so they are on
PATH in an activated venv with no compiler or CMake required:

| Tool | Purpose |
|------|---------|
| `csv2bcsv` | CSV → BCSV with validated type inference (see the main CLI docs) |
| `bcsv2csv` | BCSV → CSV with row/column selection |
| `bcsvHeader` | Show a file's schema |
| `bcsvHead` / `bcsvTail` | Show the first/last N rows |
| `bcsvConvert` | Other codecs or metadata; a file that bcsv 1.5 can read (`--to 1.5`) |
| `bcsvCast` | Change/narrow column types |
| `bcsvSampler` | Filter/project rows with a condition expression |
| `bcsvValidate` | Integrity-check a file |
| `bcsvRepair` | Give interrupted files a footer, recover data from damaged files |
| `bcsvCompare` | Compare two files (with float tolerance) |
| `bcsvGenerator` | Generate synthetic test datasets |

```bash
csv2bcsv data.csv data.bcsv        # from an activated environment
```

```python
import pybcsv

pybcsv.tools.run("csv2bcsv", "data.csv", "data.bcsv", "--overwrite")
print(pybcsv.tools.run("bcsvHeader", "data.bcsv").stdout)
pybcsv.tools.path("csv2bcsv")      # absolute path, e.g. for custom pipelines
```

Source builds can opt out with `-DPYBCSV_BUILD_TOOLS=OFF`; the full tool suite
(and docs) live in the main repository under `src/tools/`.

## Parquet Conversion Tools (CLI)

Installing `pybcsv` provides two streaming command-line converters (require the
`arrow` extra: `pip install pybcsv[arrow]`). They stream in bounded batches, so
they handle files larger than memory.

```bash
# Parquet → BCSV
parquet2bcsv input.parquet -o output.bcsv
#   --row-codec {delta,delta_sparse,...}   row codec (default: delta)
#   --file-codec {packet_lz4_batch,...}   file codec (default: packet_lz4_batch; packet_zstd_batch is smaller)
#   --chunk-size N                        rows per streamed batch (default: 512000)
#   --null-policy {reject,nan,zero}       Parquet nulls (default: reject)
#   --no-metadata                         do not store the key/value metadata of the source
#   --no-source-hash                      do not record the source's SHA-256 (saves reading it twice)
#   -f/--force                            overwrite an existing output

# BCSV → Parquet
bcsv2parquet input.bcsv -o output.parquet
#   --columns "a,b,c"       select/reorder columns (order is honored)
#   --slice 10:100          Python-style row slice
#   --unflatten (default)   reconstruct nested structs from dotted/bracketed names
#   --no-unflatten          keep flat columns (names like 'a.b', 'vals[0]')
#   --no-metadata           do not write the metadata to the Parquet file
#   --restore-nulls         NaN back to null where '--null-policy nan' filled them; checked, see below
#   --parquet-compression {none,snappy,gzip,zstd,lz4}
```

**Schema mapping.** Parquet structs and fixed-size lists are *flattened* to BCSV
columns using dotted (`location.lat`) and bracketed (`vals[0]`) names;
`bcsv2parquet --unflatten` reverses this. Notes and limitations:

- **Nulls** (`--null-policy`): BCSV has no null representation, so you pick
  what a null becomes:

  | policy | float16/32/64 | integers, bool, string |
  |---|---|---|
  | `reject` *(default)* | abort, naming column and row | abort |
  | `nan` | `NaN` | abort |
  | `zero` | `0.0` | `0` / `False` / `""` |

  `nan` is the honest choice for float columns: `NaN` is a real IEEE-754 value
  BCSV round-trips bit-exactly, and it stays visibly *not a measurement*. It
  aborts on other types because there is no such value for an integer or a bool.
  `zero` fills every type with the BCSV default — what an unset cell already
  holds — and is the only policy that can carry integer, bool or string nulls.

  `zero` is lossy: a filled zero is indistinguishable from a measured zero. Choose
  it only when a consumer genuinely treats `0`/`False`/`""` as absent.

  A null in a struct or fixed-size list is a null of each column made from it.
- **Restoring nulls** (`--restore-nulls`, `restore_nulls=True`): `parquet2bcsv` records
  which columns were nullable and how many nulls it filled. `bcsv2parquet` turns NaN back
  into null in these columns, but only if the policy was `nan` and each column still
  holds exactly that many NaNs. Otherwise a NaN may have been measured, and it raises and
  names the column; leave that column out with `--columns`, or keep the NaNs. The count is in the footer,
  so files of `stream` codecs and interrupted files are refused if they hold NaNs.
- **File-level metadata**: `parquet2bcsv` stores the key/value pairs of the Parquet
  file in the header of the BCSV file, and `bcsv2parquet` writes them back unchanged.
  pyarrow's own keys `ARROW:schema` and `pandas` are left out. A source with a key that starts
  with `bcsv.` or is not UTF-8 is refused; `metadata=` or `--no-metadata` replaces its pairs.
  Parquet metadata has no types: numbers, `bool`, `None` and JSON values that were set in a BCSV
  file become JSON text there. Column attributes such as units are not exported.
- **Provenance:** `reader.header_metadata()` shows where a converted file comes from:
  `bcsv.provenance.source_path` (file name), `.source_sha256`, `.converter`, `.null_policy`.

  pybcsv 1.5 kept all this in `<output>.meta.json`; see
  [below](#importing-metajson-files-of-15) for these files.
- **Random access:** the `packet*` file codecs write a footer index, so
  `ReaderDirectAccess` / `BcsvReader.Read(index)` work on the output. The
  `stream` and `stream_lz4` codecs write no packets and no footer — the result
  is **sequential-only** and `parquet2bcsv` warns when you ask for one.
- **Types:** `float16` stays `FLOAT16`; `bfloat16` widens to `float32`; `large_string`
  maps to `string`. `FLOAT8_*` columns become `float32`, because Parquet has no 8-bit float.
- **Unsupported types** (variable-length lists, maps, timestamps, decimals,
  dictionaries) are rejected with a clear error.
- **Column names ending in `_`** are rejected (the unflatten escape protocol
  reserves trailing underscores).
- **Lists of structs** round-trip: `FixedSizeList<struct<x, y>>` flattens to
  `field[0].x`, `field[0].y`, `field[1].x`, … and `--unflatten` rebuilds the
  nested type, including structs and fixed-size lists nested inside the element.
- **Ambiguous names:** `--unflatten` fails loudly rather than guessing when the
  flat names cannot describe one nested schema — a literal dotted column (`a.b`)
  colliding with a struct path, a name used as both a leaf and a parent (`a` plus
  `a.b`), a name used as both a list and a struct (`a[0]` plus `a.b`), list
  indices with a gap (`x[0]` and `x[2]` but no `x[1]`), or list elements that
  disagree on type. Use `--no-unflatten` to keep the flat columns.

## Available Types

| Constant | Description |
|----------|-------------|
| `pybcsv.BOOL` | Boolean |
| `pybcsv.INT8` / `pybcsv.UINT8` | 8-bit integers |
| `pybcsv.INT16` / `pybcsv.UINT16` | 16-bit integers |
| `pybcsv.INT32` / `pybcsv.UINT32` | 32-bit integers |
| `pybcsv.INT64` / `pybcsv.UINT64` | 64-bit integers |
| `pybcsv.FLOAT` | 32-bit float |
| `pybcsv.DOUBLE` | 64-bit float |
| `pybcsv.STRING` | Variable-length string |
| `pybcsv.FLOAT16` | 16-bit float (1.6) |
| `pybcsv.FLOAT8_E4M3` / `pybcsv.FLOAT8_E5M2` | 8-bit floats (1.6) |

Small floats are read as `float`; whole columns as `numpy.float16` and Arrow `halffloat`, FLOAT8 columns as `float32`,
which is exact. A value that is too large raises.

## API Reference

### Layout

```python
layout = pybcsv.Layout()                              # empty layout
layout = pybcsv.Layout([ColumnDefinition("x", INT32)]) # from list

layout.add_column(name: str, type: ColumnType)
layout.add_column(col: ColumnDefinition)
layout.column_count() -> int
layout.column_name(index: int) -> str
layout.column_type(index: int) -> ColumnType
layout.has_column(name: str) -> bool
layout.column_index(name: str) -> int
layout.get_column_names() -> list[str]
layout.get_column_types() -> list[ColumnType]
layout.get_column(index: int) -> ColumnDefinition
len(layout)           # column count
layout[i]             # ColumnDefinition at index i
```

### Writer

```python
writer = pybcsv.Writer(layout: Layout, row_codec: str = "delta")
writer.open(filename: str, overwrite: bool = False,
            compression_level: int = 6, block_size_kb: int = 8192,
            flags: FileFlags = FileFlags.BATCH_COMPRESS,   # raises RuntimeError on failure
            *, metadata=None, column_metadata=None,        # 1.6, see "Metadata"
            metadata_from=None, metadata_columns=None,
            creation_time=None)                            # seconds since 1970; 0 = unknown; None = now
writer.set_footer_metadata(metadata: dict)  # any time before close()
writer.write_row(values: list)
writer.write_rows(rows: list[list])     # batch write
writer.flush(wait: bool = True)  # wait=False (1.5.23): return without waiting for the compression
writer.close()
writer.is_open() -> bool
writer.row_count() -> int
writer.row_codec() -> str
writer.compression_level() -> int
writer.file_flags() -> FileFlags
writer.layout() -> Layout

# Context manager
with pybcsv.Writer(layout) as w:
    w.open("out.bcsv")
    w.write_row([...])
```

Row codec options: `"delta"` (default), `"delta_sparse"` (1.6; as delta, but columns that rarely change
cost nothing and repeated strings become short references), `"zoh"` (zero-order hold), `"flat"`.

### Reader

```python
reader = pybcsv.Reader()
reader.open(filename: str)              # raises RuntimeError on failure
reader.read_next() -> bool              # advance to next row; False only at the end of the data
reader.read_row() -> list | None        # read+advance, None at EOF
reader.read_all() -> list[list]         # read remaining rows
                                        # every read raises RuntimeError on damaged data
reader.close()
reader.is_open() -> bool
reader.layout() -> Layout
reader.row_pos() -> int                 # 0 before reading; 1-based count of rows consumed after read_next()
reader.row_value(column: int) -> Any    # typed value from current row
reader.row_dict() -> dict               # current row as {name: value}
reader.file_flags() -> FileFlags
reader.compression_level() -> int
reader.version_string() -> str
reader.creation_time() -> int           # Unix epoch seconds from file header (0 = unknown)
reader.has_footer() -> bool             # False: stream mode, no close(), or a damaged footer
reader.metadata() -> dict               # see "Metadata"; also header_metadata(), footer_metadata(), column_metadata()
reader.count_rows() -> int              # row count from the footer; without one, the rows of the complete packets (stream mode: rows counted)

# Iterator protocol
for row in reader:
    print(row)

# Context manager
with pybcsv.Reader() as r:
    r.open("data.bcsv")
    for row in r:
        print(row)
```

### ReaderDirectAccess

Random-access reader — reads any row by index without scanning.

```python
da = pybcsv.ReaderDirectAccess()
da.open(filename: str, rebuild_footer: bool = False)  # rebuild: also open a file with a damaged footer or packet
                                        # (stream mode: rows are counted, there is no index and read(index) fails)
da.read(index: int) -> list             # read row at index
da.row_count() -> int
da.layout() -> Layout
da.close()
da.is_open() -> bool
da.file_flags() -> FileFlags
da.compression_level() -> int
da.version_string() -> str
da.creation_time() -> int               # Unix epoch seconds from file header (0 = unknown)
da.has_footer() -> bool                 # and metadata(), header_metadata(), footer_metadata(), column_metadata()

len(da)               # row count
da[i]                 # read row at index i
```

### Metadata (1.6)

Files can hold typed key/value pairs, in the header and in the footer:

```python
with pybcsv.Writer(layout) as writer:
    writer.open("data.bcsv",
                metadata={"test_bench": "B7", "run": 42, "setup": {"gain": [1, 2]}},
                column_metadata={"speed": {"unit": "m/s"}, 0: {"monotonic": True}})
    writer.write_row([...])
    writer.set_footer_metadata({"finished": "limit reached"})   # what is known at the end

with pybcsv.Reader() as reader:
    reader.open("data.bcsv")
    reader.metadata()           # {"test_bench": "B7", "run": 42, ..., "finished": "limit reached"}
    reader.column_metadata()    # {"t": {"monotonic": True}, "speed": {"unit": "m/s"}}
```

- Values are `None`, `bool`, `int`, `float`, `str`, `bytes`, and `dict` or `list`, which are stored as JSON and
  returned parsed. NumPy numbers count as the Python ones. A value that would read back as another one raises:
  an integer beyond 64 bits, a `tuple`, a dict key in a JSON value that is not a `str`, NaN inside a JSON value.
- **Header metadata** survives a crash. **Footer metadata** is lost with it, and stream files cannot have any.
  A key can be in one of the two, not in both.
- `metadata()` leaves out the reserved keys, which start with `bcsv.`; `header_metadata()` and `footer_metadata()`
  return all. Column attributes are reserved keys: `unit`, `description` (str), `index`, `volatile`, `monotonic`,
  `ordered`, `source_nullable` (bool) and `nulls_filled` (int). BCSV stores them and does not act on them.
- To copy the header metadata of another file, pass its open reader as `metadata_from=`; this keeps reserved keys
  of newer releases. If the columns differ, `metadata_columns=` names the source column of each column of the
  writer, or `None`: `metadata_columns=["speed", None, 0]`. Pairs in `metadata=` and `column_metadata=` are
  set on top of the copy.
- `write_columns()`, `write_dataframe()`, `write_polars()` and `write_from_arrow()` take `metadata=` for the header.
  Column attributes go in there as `"bcsv.col.<index>.<attribute>"`.

### Converting files (1.6)

```python
pybcsv.convert_file("old.bcsv", "new.bcsv")                      # any version to 1.6
report = pybcsv.convert_file("new.bcsv", "for_1_5.bcsv", to="1.5", drop_metadata=True)
report["changes"]                                                # ['row codec: delta_sparse -> delta', ...]

pybcsv.convert_file(src, dst, *, to="1.6", row_codec=None, file_codec=None,
                    compression_level=None, block_size_kb=None,  # None: as in the input
                    metadata=None, footer_metadata=None,         # replace those of the input
                    drop_metadata=False, widen_small_floats=False,   # only for to="1.5"
                    salvage=False, overwrite=False) -> {"rows": int, "packets_copied": bool, "changes": list[str]}
```

- Row codecs: `flat`, `zoh`, `delta`, `delta_sparse`. File codecs: `stream`, `stream_lz4`, `packet`, `packet_lz4`,
  `packet_lz4_batch`, `packet_zstd_batch`. The values never change.
- `metadata=` replaces the whole header metadata, column attributes included. To add a pair, pass
  `{**reader.header_metadata(), "key": value}`.
- For 1.5, `delta_sparse` becomes `delta` and `packet_zstd_batch` becomes `packet_lz4_batch`. Metadata is refused
  without `drop_metadata`, FLOAT16 and FLOAT8 columns without `widen_small_floats`.
- A file of an interrupted recording is converted without any option; `changes` says that the footer is missing.
  A damaged file raises `RuntimeError`; `salvage=True` converts the rows before the damage.
- The output must be another file than the input. An existing one is refused without `overwrite`. After an error
  there is no output.

### Importing `.meta.json` files of 1.5

pybcsv 1.5 wrote the metadata of a converted Parquet file to `<file>.bcsv.meta.json`. 1.6 does not read
this file any more; `bcsv_to_parquet()` warns if it finds one that was not imported. Move it into the BCSV file once:

```bash
bcsv-import-companion recordings/*.bcsv        # or *.bcsv.meta.json
```

```python
pybcsv.import_companion("data.bcsv")           # returns the report of convert_file()
```

- The file becomes a file of version 1.6: **programs of 1.5 cannot read it any more**. Rows, codecs and creation time stay.
- The `.meta.json` must describe the file: size, SHA-256 and number of rows are checked, and nothing is changed if one differs.
  If it was written with `bcsv_hash=False`, there is no SHA-256 to check.
- `key_value_metadata` becomes the metadata of the file, `source_path` and `source_sha256` become `bcsv.provenance.*`.
- The new file replaces the old one after it was verified. The `.meta.json` stays; delete it when you no longer need it.
- The command goes on after an error and then ends with exit code 1.

### Files whose writer never reached close()

A writer ended by a crash or `SIGKILL` leaves no footer, and usually a cut last
packet. This is normal for interrupted measurements: every reader opens such a file
and delivers its complete rows, without an exception or a warning. A row that is cut
is not delivered.

| Reader | Result |
|---|---|
| `Reader`, `Sampler`, `read_to_arrow`, `read_columns`, `read_dataframe`, `read_polars` | the complete rows |
| `ReaderDirectAccess.open(path)`, `Reader.count_rows()` | the same rows, counted and indexed by walking the file once. `iter_arrow_batches` works too. A stream-mode file has no packets: its rows are counted, and `read(index)` fails |

With the default codec (`packet_lz4_batch`) a packet is one compressed block, so the
rows of a cut packet are lost; call `writer.flush()` to limit that. `packet` and
`packet_lz4` also deliver the complete rows of the cut packet. These rows have no
checksum yet: the checksum follows at the end of the packet.

**Interrupted or damaged?** A file that simply ends, inside a packet, row or footer or
with zero bytes behind its last complete packet or stream row, was interrupted: what it holds is
valid. Damage raises `RuntimeError`: a packet, row or footer that is all there but does
not match its checksum or is malformed, and an incomplete one with valid data behind it. A
damaged footer is reported when a reader gets to it, at the end of the data.
`packet` and `packet_lz4` deliver rows before the checksum of their packet is checked, so
the error can come after wrong values. A file without a footer has no checksum over the
whole file; to know whether a file is complete, run `bcsvValidate`
(`pybcsv.tools.run("bcsvValidate", path)`), which reports a missing footer.
`ReaderDirectAccess.open(path, rebuild_footer=True)` opens a damaged file with the rows
before the damage.

`bcsvRepair -o repaired.bcsv broken.bcsv` (or `--in-place --backup`) keeps the complete
packets and writes a footer; afterwards the footer, the sequential reader and
`bcsvRepair --dry-run` report the same row count, and every reader works on the
file. Run it with `pybcsv.tools.run("bcsvRepair", ...)`.

**Footer or packets.** The bulk readers (`read_to_arrow`, `read_columns`,
`read_dataframe`) follow the packets: the footer's row count only sizes their
first allocation, so a footer that disagrees with the packets (or a stream-mode
file, which has none) never decides how many rows they return or how far they
write; if it says more rows than there are, they raise: packets are missing.
`ReaderDirectAccess` and `iter_arrow_batches` address rows through the
footer's index; a packet that holds other rows than the index assigns to it
raises `RuntimeError` (`footer inconsistent with the packets`) rather than
returning wrong rows. Files repaired by bcsvRepair 1.5.24 or older can carry a
footer one batch packet short: repair them again.

### CsvWriter / CsvReader

Native CSV I/O with the same Layout-based schema.

```python
# Write CSV
csv_w = pybcsv.CsvWriter(layout, delimiter=',', decimal_sep='.')
csv_w.open(filename, overwrite=False, include_header=True)
csv_w.write_row(values)
csv_w.write_rows(rows)
csv_w.close()

# Read CSV
csv_r = pybcsv.CsvReader(layout, delimiter=',', decimal_sep='.')
csv_r.open(filename, has_header=True)
for row in csv_r:       # iterator support
    print(row)
csv_r.parse_error_count()   # cells read as 0 or False, and lines skipped
csv_r.close()
```

### Sampler

Bytecode VM for filtering and projecting rows from an open Reader.

```python
reader = pybcsv.Reader()
reader.open("data.bcsv")

sampler = pybcsv.Sampler(reader)
result = sampler.set_conditional('X[0]["col_a"] > 10')  # SamplerCompileResult (bool-testable)
if not result:
    raise RuntimeError(result.error_msg)

result = sampler.set_selection('X[0]["col_a"], X[0]["col_b"]')  # column projection
if not result:
    raise RuntimeError(result.error_msg)

out_layout = sampler.output_layout()   # Layout of projected columns
print(out_layout.column_count())
for row in sampler:                    # iterate matching rows (projected)
    print(row)
```

`set_conditional()` / `set_selection()` return a `SamplerCompileResult` with
`.success`, `.error_msg` and `.error_position`; `output_layout()` returns a
`Layout` (the source layout when no selection is set). Use
`sampler.set_mode(SamplerMode.TRUNCATE)` or `SamplerMode.EXPAND`, and
`sampler.set_error_policy(SamplerErrorPolicy.THROW)` /
`SKIP_ROW` / `SATURATE`, for boundary/runtime behavior;
`sampler.next()` + `sampler.row()` or iteration/bulk retrieve rows, and
`sampler.source_row_pos()` gives the 1-based source row position of the current
match.

### FileFlags

An `enum.IntFlag`, so members combine and the result is still a `FileFlags`:

```python
flags = pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.NO_FILE_INDEX
pybcsv.FileFlags(10)                       # reconstructs the same combination
pybcsv.FileFlags.NO_FILE_INDEX in flags    # True
```

> Combining flags did not work before **1.5.17** — the binding produced a bare
> `int`, which every write function then rejected as the wrong type. Any single
> flag worked; nothing else did. Upgrade if you need more than one.

**Some are settings; the others are outputs.**

| flag | value | settable at `open()`? |
|---|---:|---|
| `NO_FILE_INDEX` | 2 | yes |
| `STREAM_MODE` | 4 | yes |
| `BATCH_COMPRESS` | 8 | yes |
| `ZERO_ORDER_HOLD` | 1 | **no — comes from `row_codec`** |
| `DELTA_ENCODING` | 16 | **no — comes from `row_codec`** |

The flags that 1.6 adds are in [docs/API_OVERVIEW.md](../docs/API_OVERVIEW.md). For zstd pass
`FileFlags.BATCH_COMPRESS | FileFlags.ZSTD_COMPRESS`.

The row-codec bits describe how the rows were actually encoded, so they are not
a request: a writer replaces whatever you pass for them with its own codec's
value, because a header claiming one codec while the rows use another is a file
no reader can trust. Choose the codec where it is actually chosen:

```python
writer = pybcsv.Writer(layout, "zoh")      # here — not in open()'s flags
writer.open(path, flags=pybcsv.FileFlags.BATCH_COMPRESS)
writer.file_flags()                        # what actually reached the header
```

`Writer.file_flags()` is new in 1.5.17; `Reader.file_flags()` has always
reported the same thing for a file it has open. See
[docs/API_OVERVIEW.md](../docs/API_OVERVIEW.md) for the full account.

### Utility Functions

```python
# Pandas integration (requires pandas)
pybcsv.write_dataframe(df, filename,
                       compression_level=6,
                       row_codec="delta",
                       type_hints=None,          # dict[str, ColumnType]
                       strict=False,             # True == nan_policy="raise"
                       nan_policy="preserve",    # "preserve" | "coerce" | "raise"
                       metadata=None)            # pairs for the file header (1.6)
pybcsv.read_dataframe(filename, columns=None,
                      optimize_dtypes=True)      # -> pd.DataFrame
#   columns: names to read, in the order you want them. A name the file does not
#     have raises RuntimeError (without pyarrow: UserWarning, column left out).
#   optimize_dtypes=False: int64/float64 as pandas infers from Python values,
#     instead of the width of the BCSV column types.

# Arrow (requires pyarrow)
pybcsv.read_to_arrow(filename, columns=None, chunk_size=0, *, dictionary=False)   # -> pa.Table
#   dictionary=True: string columns as Arrow dictionary arrays (1.6). Saves memory if values repeat.

# CSV conversion (requires pandas)
pybcsv.from_csv(csv_file, bcsv_file, compression_level=6, type_hints=None)
pybcsv.to_csv(bcsv_file, csv_file)

# Columnar I/O (numpy arrays)
pybcsv.read_columns(filename) -> dict[str, np.ndarray | list[str]]
pybcsv.write_columns(filename, columns, col_order, col_types,
                     row_codec="delta", compression_level=6,
                     flags=FileFlags.BATCH_COMPRESS, *, metadata=None)
# Type utilities
pybcsv.type_to_string(column_type) -> str
```

## Testing

```bash
pip install pybcsv[test]
# from repository root (or python/: python -m pytest tests/ -v)
python -m pytest python/tests/ -v
```

See [python/tests/README.md](tests/README.md) for the test module list and
optional-dependency notes.

## File Structure

```text
python/
├── pybcsv/
│   ├── __init__.py           # Public API and exports
│   ├── __init__.pyi          # Public typing stubs
│   ├── _bcsv.pyi             # Native extension stubs
│   ├── py.typed              # PEP 561 marker
│   ├── __version__.py        # Version shim; _version.py is setuptools-scm generated
│   ├── bindings.cpp          # C++ nanobind bindings
│   ├── pandas_utils.py       # Pandas/CSV integration (write_dataframe/read_dataframe, from_csv/to_csv)
│   ├── polars_utils.py       # Polars integration (read_polars/write_polars)
│   ├── parquet_utils.py      # Parquet ↔ BCSV converters
│   ├── companion.py          # Import of .meta.json files of 1.5
│   └── tools.py              # Bundled CLI tool discovery/run helpers
├── examples/
│   ├── basic_usage.py        # Core BCSV operations
│   ├── pandas_integration.py # DataFrame examples
│   ├── advanced_usage.py     # DirectAccess, Sampler, CSV, columnar I/O
│   └── performance_benchmark.py
├── tests/                    # 29 test modules + conftest.py (pytest)
├── benchmarks/               # Python benchmark runner
├── CMakeLists.txt            # scikit-build-core CMake build + optional CLI tools
├── sync_headers.py           # Syncs ../include and CLI sources for sdist builds
├── pyproject.toml
└── README.md
```

## Known Limitations

- **Arrow string columns: 2 GB per batch.** The Arrow C Data Interface uses
  `utf8` format (`"u"`) with int32 offsets, limiting the total byte size of any
  single string column within one batch to ~2 GB. An `OverflowError` is raised
  at runtime if this limit is exceeded. For most workloads this is not an issue.
  If you hit this limit, consider splitting data into smaller batches.

- **No native null/missing value support.** BCSV has no null bitmap or null
  type. `write_dataframe()` defaults to `nan_policy="preserve"`: float/double
  columns write pandas `NaN` through bit-exactly (pandas cannot distinguish
  `None` from `NaN` in float columns). Non-float columns cannot represent
  NaN/None, so they are coerced to zero/False/empty string with a warning under
  `"preserve"`. `nan_policy="coerce"` replaces NaN/None in *every* column with
  zero/False/empty string (with a warning); `nan_policy="raise"` (equivalent to
  the backward-compatible `strict=True`) raises `ValueError` if any column
  contains NaN/None. Parquet nulls are a separate concept handled by
  `parquet_to_bcsv(null_policy=...)` (`reject` default, `nan`, `zero`).
  `write_from_arrow()`, `write_polars()` and `Writer.write_batch()` refuse nulls
  in integer and bool columns; in float columns they become NaN, in string
  columns the empty string. `write_from_arrow(table, filename, null_policy=...)`
  takes the policies of `parquet_to_bcsv` instead: `reject`, `nan`, `zero`.

- **Integer and bool columns store a value exactly or raise.** Every writer
  refuses a value the column cannot hold (300 or 3.9 in INT8, -1 in UINT8, 2 in
  BOOL); 3.0 in an integer column and 0/1 in BOOL are fine. Float columns round
  to their precision; a finite value beyond the FLOAT range is refused.

- **`from_csv()` and text.** A STRING column, hinted or found to be text, holds
  the text of the file: "NA", "null" and "007" stay as they are. In numeric
  columns pandas decides what is missing. This applies to a regular file and
  calls that pass `read_csv()` at most `sep`, `delimiter`, `quotechar`,
  `encoding`, `encoding_errors` or `compression`. With any other option (`dtype`,
  `na_values`, `engine`, `parse_dates`, ...) the columns are written as pandas
  returns them: "NA" in a text column becomes an empty string.

## Compatibility

- **Python**: 3.11, 3.12, 3.13, 3.14 (cp311–cp314 wheels; free-threaded 3.14 not yet supported)
- **Platforms**: Linux (x86_64, ARM64), macOS (x86_64, ARM64), Windows (AMD64, ARM64; no PyArrow
  wheels exist for Windows ARM64, so the Arrow and Parquet functions are not available there)
- **Compilers**: GCC 13+, Clang 16+, MSVC 2022 17.4+, Apple Clang (Xcode 15.4+)
- **C++ Standard**: C++20
- **Dependencies**:
  - numpy >= 1.19.0 (required)
  - pandas >= 1.0.0 (optional — `pip install pybcsv[pandas]`)

## License

MIT — see [LICENSE](LICENSE) for details.

## Publishing

Releases are tag-driven and use
[Trusted Publishing (OIDC)](https://docs.pypi.org/trusted-publishers/) — no API tokens.
A `vX.Y.Z` tag builds and tests the sdist and all wheels (cibuildwheel,
`build-and-publish.yml`) and uploads them to TestPyPI; the Release Ship workflow
(`release-publish.yml`) uploads the same files to PyPI once the Python, C# and Unity
package builds for that tag are all green.

To check a TestPyPI build by hand:

```bash
# in a fresh virtualenv
python -m venv venv && source venv/bin/activate
pip install --index-url https://test.pypi.org/simple/ --extra-index-url https://pypi.org/simple pybcsv
python -c "import pybcsv; print(pybcsv.__version__)"
```

If the import and version check succeed the wheel is good for release.