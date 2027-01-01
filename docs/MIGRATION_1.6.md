# Upgrading from BCSV 1.5 to 1.6

1.6 reads your 1.5 files as they are. The other direction does not work: **no 1.5
program reads a file that 1.6 has written**. So upgrade the readers first.

The list of all changes is in the [changelog](../CHANGELOG.md).

## Which program reads which file

The same holds for every language and tool of a release.

| File written by | 1.5.0 to 1.5.26 | 1.5.27 and later 1.5 | 1.6 |
|---|---|---|---|
| 1.0, 1.1 | not supported² | refused | refused |
| 1.2 | not supported² | refused | read |
| 1.3, 1.4 | read | read | read |
| 1.5 | read | read | read |
| 1.6 | refused¹ | refused, names the version³ | read |
| 1.6, converted [to 1.5](#going-back-to-15) | read | read | read |

¹ "Invalid magic number in BCSV header"; 1.5.0 to 1.5.13 only say that the file
cannot be opened. `bcsvRepair` of these releases refuses such a file and leaves it
unchanged.

² Refused, except that some of them open with a wrong layout and no rows.

³ Some of pybcsv's bulk readers of 1.5, such as `read_columns()`, only say
"Failed to open file".

A file of 1.0 or 1.1 has to be read with a release of that time and written again
with 1.2 or later. Files written by a release candidate of 1.6.0 are not
supported.

Writers of 1.6 write only 1.6 files, also if they use no new feature.

## Order of the upgrade

1. Update the programs that stay on 1.5 for now to 1.5.28. They then say which
   version a 1.6 file has, instead of "Invalid magic number", and read interrupted
   recordings.
2. Upgrade every program that reads the files, and check it on your 1.5 files.
3. Upgrade the writers.
4. Old files need no conversion. Convert those that shall get metadata or other
   codecs: `bcsvConvert old.bcsv new.bcsv`. If your files have `.meta.json`
   companions, [import them](#metajson-companions).

Keep those programs below 1.6, or a routine update installs 1.6 and they write files the
others cannot read: `pip install "pybcsv>=1.5.28,<1.6"`, NuGet `Version="[1.5.28,1.6.0)"`, the Unity
package URL ending in `#v1.5.28-upm`. With CMake, `find_package(bcsv 1.5)` also accepts 1.6;
fetch a `v1.5` tag or check `bcsv_VERSION`.

## Going back to 1.5

Only 1.6 has `bcsvConvert`: keep a 1.6 installation until the files are converted.

`bcsvConvert --to 1.5 in.bcsv out.bcsv`, or `convertFile()` with `FormatTarget::V1_5`
(C++), `bcsv_convert_file()` (C), `pybcsv.convert_file(..., to="1.5")`,
`BcsvFile.Convert` with `Target = BcsvFormat.V1_5` (C#, Unity).

Values never change. `delta_sparse` becomes `delta`, and zstd packets become LZ4
packets. What 1.5 cannot hold is refused unless you allow to change it:

| The file has | 1.5 gets it with |
|---|---|
| metadata | `--drop-metadata` / `drop_metadata`: left out |
| `FLOAT16` or `FLOAT8` columns | `--widen-floats` / `widen_small_floats`: stored as `FLOAT`, which is exact |

The report of the conversion lists everything that differs from the input.

## Behaviour that changes

**Interrupted and damaged files.** A file whose writer never reached `close()` is
read without an error: all complete rows. A packet, row or footer that is all
there but does not match its checksum is an error, in every language and tool
([details](ERROR_HANDLING.md#interrupted-and-damaged-files)). Up to 1.5.27 an
interrupted file often ended in an error, and some damage went unnoticed.

**C# and Unity: rows that cannot be read throw.** A loop that used to end now
raises. Rows you have copied stay valid:

```csharp
var values = new List<double>();
try
{
    while (reader.ReadNext()) values.Add(reader.Row.GetDouble(0));
}
catch (BcsvException ex)
{
    Console.Error.WriteLine($"the file is damaged: {ex.Message}");   // values holds what was read before
}
```

A check of `ErrorMessage` after the loop is not reached any more; move it into the
`catch`. After the exception, sequential reading stays failed until `Close()` or
the next successful open. `Read(index)` still returns `false`. `ReadNext()` after
`Read(index)` throws.

**C# and Unity: rows of readers are read-only.** Copy the values into `writer.Row`
instead of changing `reader.Row`. A reader's row can still be passed to
`writer.Write()`.

**`Writer::open()`** fails for unknown flag bits and impossible combinations,
which 1.5 ignored.

**Header bytes can no longer be patched or masked.** The header of a 1.6 file ends
in a checksum that covers everything before it, the creation time included; a
changed byte is an error. Programs that identify files by a hash write them with
creation time 0 (unknown): `creation_time=0`, `setCreationTime(0)`,
`--creation-time 0`. For `parquet_to_bcsv()` also pass `source_hash=False`
(`--no-source-hash`) and keep the name of the input file, which is stored. Then
equal data gives equal bytes; the hashes still change with a release of bcsv.

**Tools in scripts**, as since 1.5.28: `bcsvRepair --in-place` without `--backup` refuses a repair
that drops rows, `bcsvValidate` reads every row, and `bcsvTail` fails on damage.

## `.meta.json` companions

pybcsv 1.5 wrote the metadata of a converted Parquet file to
`<file>.bcsv.meta.json`. 1.6 keeps metadata in the BCSV file and does not read the
companion. Import it once:

```bash
bcsv-import-companion recordings/*.bcsv      # or the *.meta.json files
```

The files become 1.6 files; upgrade their readers first. The companion must match
its file in size, SHA-256 and number of rows, and have no other keys than pybcsv
1.5 wrote, else the file stays as it is. `--dry-run` says what would happen to
each file, and writes nothing. The command does not delete companions.

| In the companion | In the BCSV file |
|---|---|
| `key_value_metadata` | metadata of the file, under the same keys |
| `source_path`, `source_sha256` | `bcsv.provenance.source_path`, `bcsv.provenance.source_sha256` |

C# and Unity projects need Python once for this.

## Changes to your code

### C++

A `switch` over `ColumnType` needs cases for `FLOAT16`, `FLOAT8_E4M3` and
`FLOAT8_E5M2`. A visitor for `Row::visit()` that names each type needs them too;
`std::is_arithmetic_v` is false for them.

| 1.5 | 1.6 |
|---|---|
| `FileHeader::getBinarySize(layout)` | `headerSize()` of the header that was read or written |
| `FileHeader::setVersion()`, version parameters of its constructor | removed; the library stamps its own version |
| `FileHeader::printBinaryLayout()`, `COLUMN_TYPE_SIZE`, `COLUMN_LENGTH_SIZE` | removed |
| Parameter `fileMinor` of `resolveRowCodecId()`, `resolveFileCodecId()`, `RowCodecDispatch::selectCodec()`, `FileCodecDispatch::select()` | removed; the flags select the codec |
| `GetTypeT`, `toColumnType(string)`, `toColumnType(ValueType)` | `visitColumnType()`; `toColumnType<T>()` stays |
| `wireSizeOf()`, `defaultValue()`, `defaultValueT()`, `isType()`, `setTupleValue()`, `getTupleValue()`, `MAGIC_BYTES_BCSV`, `ROW_CODEC_COUNT`, `FILE_CODEC_COUNT` | removed |
| `RowCodecDispatch::isDelta()` | `codecId()` |
| `LZ4BlockDecompressor` | `BlockCodec::decompress()` |
| `FileFooter::hasValidIndex()` | removed; a failed `read()` leaves an empty footer |
| `MAGIC_BYTES_FOOTER_BIDX`, `MAGIC_BYTES_FOOTER_EIDX` | `FOOTER_BIDX_MAGIC`, `FOOTER_EIDX_MAGIC` |
| `codec_file/file_codec_packet_lz4_batch001.h` | `codec_file/file_codec_packet_batch001.h` |
| `PacketHeader::readNext()` | removed |
| `bcsv/bcsv.hpp`: `is_fstream`, `is_ifstream`, `is_ofstream`, `has_open_method`, `has_close_method`, `has_is_open_method` | removed |
| `unalignedWrite()`, `MAX_COLUMN_LENGTH` | removed |
| `LZ4BlockCompressor::isInitialized()`, `isHC()`, `FileCodecDispatch::supportsSeek()` | removed |
| `NUMERIC_COUNT` of the static DELTA002 codec, `SCALAR_COUNT` of the static ZOH001 codec | removed |
| `scanPackets()`, `scanStreamRows()` and their results in `codec_file/packet_scan.h` | internal, in `bcsv::detail` |
| `parseCsvIntegerCell()` | `parseCell<T>()` in `csv_cell.h` |

Code that uses `FileFooter` or a file codec directly: `FileFooter::read()` takes
the header size and no longer restores the stream position, and `finalize()` takes
the footer metadata.

Building without CMake: zstd is optional. Compile `zstd.c` and define
`BCSV_HAS_ZSTD=1`, or leave both out ([README](../README.md#installation)).

### C

No existing function changed. Enum arguments outside the C++ enums are refused.

### Python

| 1.5 | 1.6 |
|---|---|
| `write_from_arrow(filename, table)` | `write_from_arrow(table, filename)`; the old order warns |
| `parquet_to_bcsv(metadata2json=False)`, `--no-metadata2json` | `metadata={}`, `--no-metadata` |
| `parquet_to_bcsv(bcsv_hash=...)`, `--no-bcsv-hash` | removed |
| `bcsv_to_parquet(json2metadata=False)`, `--no-json2metadata` | `metadata={}`, `--no-metadata` |
| `result["metadata_json"]` | removed |
| `read_metadata_json()`, `metadata_json_path()` | `Reader.metadata()` after the import above |
| `float16` data arrives as `FLOAT` or `DOUBLE` | `FLOAT16` |

`parquet_to_bcsv()` now computes the SHA-256 of every source;
`source_hash=False` or `--no-source-hash` saves that pass over the file.

### C# and Unity

Besides the two changes of behaviour above: `BcsvMetadata` is now the metadata of a
file. `ReadCompanion`, `CompanionSuffix` and `CompanionPath` are removed.

## CSV input

`CsvReader` (the CSV readers of all languages) and `csv2bcsv` now read cells by
the same rules. These cells give another result:

`CsvReader`, against 1.5:

| Cell | Column | 1.5 | 1.6 |
|---|---|---|---|
| quoted: `"7"`, `"1.5"`, `"true"` | number, bool | 0 / false, parse error | the value |
| quoted and empty: `""` | number, bool | 0 / false, parse error | 0 / false, no error |
| `+7`, `+1.5`, `+inf` | number | 0, parse error | the value |
| `tRUE` and other mixed case | bool | false, parse error | the value |
| just below the `INT64` range | `INT64` | minimum, no error | 0, parse error |
| too few or too many cells in a line | | skipped, not counted | skipped and counted |

`csv2bcsv`:

| Cells | Column | 1.5 | 1.6 |
|---|---|---|---|
| `0`/`1` values spelled `1.0`, `01`, `+1`, `-0` | inferred | `BOOL` | `UINT8` |
| `1.0`, `01`, `+1`, or `0.9999` with a tolerance | forced to bool | true/false, silent | same value, counted as clamped |
| integer above 2^53 that a double cannot hold, behind the sampled rows | inferred float | rounded, silent | column becomes `STRING`, with a warning |
| the same, or an integer above 64 bits | forced to float | rounded, silent | rounded, counted as clamped |
| underflow such as `1e-400` | inferred | 0 | column becomes `STRING`, with a warning |
| | forced to float | 0, silent | 0, counted as clamped |
| beyond the range of the type | forced to integer | clamped, sometimes not counted | clamped and counted |

`--strict` stops at every cell that is counted as clamped.
