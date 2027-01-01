# BCSV Interoperability

A `.bcsv` file written by one API is read by every other, on every supported
platform, without conversion. This page says what to watch for. The APIs are in
[API_OVERVIEW.md](API_OVERVIEW.md), the bytes in [FORMAT.md](FORMAT.md).

## Versions

A reader reads files of the same major and an older or equal minor version; the
patch does not matter. So 1.6 reads 1.5 files, and files of releases 1.2 to 1.4,
but **no 1.5 program reads a 1.6 file**. Which release reads what, and how to
write a file for 1.5 programs: [MIGRATION_1.6.md](MIGRATION_1.6.md).

`open()` checks this and names the version of a file that it refuses. The version
of an open file is `reader.fileHeader().versionString()` in C++ and
`reader.version_string()` in Python.

## Layouts

The file holds the column names and types. A reader takes them from the file, so
nothing has to be declared to read it:

```python
with pybcsv.Reader() as reader:
    reader.open("data.bcsv")
    layout = reader.layout()
    for i in range(layout.column_count()):
        print(layout.column_name(i), layout.column_type(i))
```

Only a C++ reader with a static layout (`LayoutStatic<...>`) requires the column
count and types to match; `open()` fails and says where they differ. It takes the
column names from the file.

## Example: C++ writes, Python reads

```cpp
#include <bcsv/bcsv.h>
#include <string>

int main() {
    bcsv::Layout layout;
    layout.addColumn({"timestamp", bcsv::ColumnType::DOUBLE});
    layout.addColumn({"temperature", bcsv::ColumnType::FLOAT});
    layout.addColumn({"sensor_id", bcsv::ColumnType::STRING});

    bcsv::Writer<bcsv::Layout> writer(layout);
    writer.open("sensor_data.bcsv", true);
    for (int i = 0; i < 1000; ++i) {
        writer.row().set(0, i * 0.01);
        writer.row().set(1, 20.0f + i * 0.001f);
        writer.row().set(2, std::string("SENSOR_01"));
        writer.writeRow();
    }
    writer.close();
}
```

```python
import pybcsv

df = pybcsv.read_dataframe("sensor_data.bcsv")
print(df["temperature"].min(), df["temperature"].max())
```

## Types

| BCSV type | C++ | C | Python | C# | Bytes |
|-----------|-----|---|--------|----|------:|
| BOOL | `bool` | `bool` | `bool` | `bool` | 1 bit per value |
| INT8 … INT64 | `int8_t` … `int64_t` | the same | `int` | `sbyte`, `short`, `int`, `long` | 1, 2, 4, 8 |
| UINT8 … UINT64 | `uint8_t` … `uint64_t` | the same | `int` | `byte`, `ushort`, `uint`, `ulong` | 1, 2, 4, 8 |
| FLOAT | `float` | `float` | `float` | `float` | 4 |
| DOUBLE | `double` | `double` | `float` | `double` | 8 |
| FLOAT16 | `bcsv::float16` | `float` | `float` | `float` | 2 |
| FLOAT8_E4M3, FLOAT8_E5M2 | `bcsv::float8_e4m3`, `float8_e5m2` | `float` | `float` | `float` | 1 |
| STRING | `std::string` | `char*` | `str` | `string` | up to 65535 bytes of UTF-8 |

All numbers are little-endian; floating-point numbers are IEEE 754. The three
small floats need 1.6 ([details](API_OVERVIEW.md#small-floats)).

In C, strings are NUL-terminated UTF-8, and in C, C# and Unity a string cell ends at its
first NUL, on reading and on writing. C++ and Python keep the NUL. A string that is not
UTF-8 (C++ and C can store one) raises `UnicodeDecodeError` in pybcsv and reads with
U+FFFD in C# and Unity.

## Special floating-point values

The format keeps every IEEE 754 bit pattern: `NaN` with its payload, `±Inf`,
`-0.0` and subnormals, through all row codecs. At the boundaries:

- **CSV** (`csv2bcsv`, `bcsv2csv`, `CsvWriter`, `CsvReader`) keeps the values
  `nan`, `inf`, `-inf` and `-0`, not the payload of a NaN.
- **Sampler** expressions may change the payload of a signalling NaN.

## Missing values

BCSV has **no null type**: `NaN` is a value, not a marker for missing data.

| Source | What happens to a missing value |
|---|---|
| `write_dataframe()` | NaN in float columns stays. Other columns cannot hold it and get 0 / False / `""` with a warning; `nan_policy="raise"` refuses |
| `write_from_arrow()`, `write_polars()` | nulls are refused in integer and bool columns, NaN in float, `""` in string columns. `write_from_arrow(null_policy=...)` applies the Parquet policies |
| `parquet_to_bcsv()` | `null_policy`: `"reject"` (default), `"nan"` (float columns only) or `"zero"` |

With `"nan"`, the file records how many nulls each column had, and
`bcsv_to_parquet(restore_nulls=True)` turns them back into nulls if the column
holds no other NaN. Parquet key/value metadata is kept in the BCSV file and
written back ([python/README.md](../python/README.md#parquet-conversion-tools-cli)).

## Compression

The compression level (0–9, default 6) is given to the writer; a reader needs no
setting. With LZ4 the level selects between two compressors:

| Level | `packet_lz4_batch` (default) | `packet_lz4`, `stream_lz4` |
|-------|------------------------------|----------------------------|
| 0 | none | none |
| 1–5 | `LZ4_compress_fast`, acceleration `10 - level` | the same |
| 6–9 | **LZ4HC**, level `level + 3` | still `LZ4_compress_fast` |

So on the default codec the step from 5 to 6 is a change of compressor. On wide
sensor recordings (114 to 680 columns) levels 1 to 5 were within 4 % of each
other, level 6 was 15 to 27 % smaller and took the writer 4 to 7 times as long,
and 7 to 9 were less than 1 % smaller again for much more time.

**zstd** (1.6): with the flags `BATCH_COMPRESS | ZSTD_COMPRESS`, or
`packet_zstd_batch` in the tools, each packet is one zstd frame and the level
(1–9) is the zstd level. Compared with the default (LZ4, level 6), median of the
15 synthetic benchmark profiles, 50,000 rows each, `delta` rows:

| zstd level | file size | write speed | read speed |
|---|---:|---:|---:|
| 1 | +1 % | 3.4 × | 0.81 × |
| 3 | −5 % | 2.6 × | 0.84 × |
| 6 | −17 % | 1.4 × | 0.83 × |
| 9 | −19 % | 1.1 × | 0.89 × |

On six recordings (18 to 680 columns) zstd level 6 saved 5 % in the median (4 to
17 %). Use level 3 where writing speed counts and level 6 where size counts. LZ4 stays
the default: it reads faster, and embedded builds can leave zstd out
(`BCSV_ENABLE_ZSTD=OFF`). Such a build refuses zstd files.

## Put the schema documentation into the file

```python
with pybcsv.Writer(layout) as writer:
    writer.open("sensor_data.bcsv",
                metadata={"sensor_id": "SENSOR_XX, XX = 01 to 99"},
                column_metadata={"timestamp": {"unit": "s", "description": "Unix time"},
                                 "temperature": {"unit": "°C"}})
```

Every API reads it ([metadata](API_OVERVIEW.md#metadata)).
