# Bcsv — C# Bindings for Binary CSV

Fast, compact time-series storage with streaming row-by-row I/O, columnar bulk access, Sampler filtering, and CSV interop.

**Bcsv** provides C# bindings for the [BCSV](https://github.com/webertob/bcsv) library via P/Invoke to the native `bcsv_c_api` shared library. The NuGet package includes pre-built native binaries for Windows x64/ARM64, Linux x64/ARM64, and macOS x64/ARM64.

## Features

- **Sequential & Random Access I/O** — stream rows or jump to any row by its index
- **Columnar Bulk I/O** — read/write entire columns at once with pinned arrays (`BcsvColumns`)
- **Sampler** — bytecode VM for expression-based row filtering and column projection (`BcsvSampler`)
- **CSV Interop** — read/write plain CSV files through the same row API (`BcsvCsvReader`/`BcsvCsvWriter`)
- **Typed Accessors** — `GetInt32()`, `GetDouble()`, `GetString()`, generic `Get<T>()`, vectorized `GetDoubles()`, etc. Wrong-typed reads throw `BcsvException`; `GetDouble()` also reads the types that a `double` holds exactly.
- **LZ4 Compression** — transparent compression, levels 0–9 (default 6; 6–9 use LZ4HC on the default batch codec); zstd with `FileFlags.ZstdCompress`
- **Row codecs** — `"delta"` (default), `"delta_sparse"` for many columns that rarely change or for repeated strings, `"zoh"` (zero-order hold), `"flat"`
- **Metadata** — typed key/value pairs and column attributes in the file
- **Checksums** — damaged data is reported
- **Crash resilient** — an interrupted recording is read without repair
- **Cross-platform** — Windows x64/ARM64, Linux x64/ARM64, macOS x64/ARM64

## Installation

```bash
dotnet add package Bcsv
```

## Quick Start

```csharp
using Bcsv;

// Define a schema
using var layout = new BcsvLayout();
layout.AddColumn("timestamp", ColumnType.Double);
layout.AddColumn("temperature", ColumnType.Float);
layout.AddColumn("label", ColumnType.String);

// Write rows
using var writer = new BcsvWriter(layout);
writer.Open("data.bcsv", overwrite: true);
writer.Row.SetDouble(0, 1.0);
writer.Row.SetFloat(1, 23.5f);
writer.Row.SetString(2, "sensor-A");
writer.WriteRow();
writer.Close();

// Read rows
using var reader = new BcsvReader();
reader.Open("data.bcsv");
while (reader.ReadNext())
{
    double ts = reader.Row.GetDouble(0);
    float temp = reader.Row.GetFloat(1);
    string label = reader.Row.GetString(2);
}
```

## Random Access

Read any row by its index (the first access to a packet decodes it):

```csharp
using System;
using Bcsv;

using var reader = new BcsvReader();
reader.Open("data.bcsv");

// Jump directly to row 1000
if (reader.Read(1000))
{
    double ts = reader.Row.GetDouble(0);
    Console.WriteLine($"Row 1000 timestamp: {ts}");
}

Console.WriteLine($"Total rows: {reader.RowCount}");
```

## Columnar Bulk I/O

For high-throughput scenarios, use `BcsvColumns` to read/write entire columns at once with pinned arrays and a single P/Invoke call:

```csharp
using System;
using System.Collections.Generic;
using Bcsv;

using var layout = new BcsvLayout();
layout.AddColumn("timestamp", ColumnType.Double);
layout.AddColumn("temperature", ColumnType.Float);
layout.AddColumn("label", ColumnType.String);

// Write columnar data: dictionary is column index -> array of the column's type
double[] timestamps = { 1.0, 2.0, 3.0 };
float[] temperatures = { 20.1f, 21.3f, 19.8f };
string[] labels = { "a", "b", "c" };
var columns = new Dictionary<int, Array>
{
    [0] = timestamps,
    [1] = temperatures,
    [2] = labels,
};
BcsvColumns.WriteColumns("data.bcsv", layout, columns, rowCount: 3, overwrite: true);

// Read columnar data: returns ColumnData (owns its Layout; dispose when done)
using var data = BcsvColumns.ReadColumns("data.bcsv");
double[] ts = data.GetColumn<double>(0);
float[] temps = data.GetColumn<float>(1);
string[] names = data.GetStringColumn(2);
Console.WriteLine($"Read {data.RowCount} rows × {data.ColumnCount} columns");
```

## Sampler (Filter & Project)

Apply expression-based filtering and column projection over a reader, powered by a bytecode VM:

```csharp
using System;
using Bcsv;

using var reader = new BcsvReader();
reader.Open("data.bcsv");

using var sampler = new BcsvSampler(reader);

// Filter: column names, or X[0]["any name"], X[0][1] (by index), X[-1][1] (the row before)
sampler.SetConditional("temperature > 25.0 && contains(label, 'sensor')");

// Project: timestamp and temperature only
sampler.SetSelection("timestamp, temperature");

while (sampler.Next())
{
    double ts = sampler.Row.GetDouble(0);
    double temp = sampler.Row.GetDouble(1);
    Console.WriteLine($"{ts}: {temp}°C");
}
```

## Metadata and Converting Files

A file carries typed key/value pairs in its header (set before `Open`, survives a crash)
and in its footer (set any time before `Close`).

```csharp
var header = new BcsvMetadata { ["operator"] = "anna" };
header.SetColumn(0, "unit", "s");

writer.SetMetadata(header);
writer.Open("data.bcsv", overwrite: true);
// ... rows ...
writer.SetFooterMetadata(new BcsvMetadata { ["passed"] = true });
writer.Close();

reader.Open("data.bcsv");
var all = reader.Metadata;                       // both, without the reserved "bcsv." keys
reader.HeaderMetadata.TryGetColumn(0, "unit", out string unit);
bool complete = reader.HasFooter;                // false: interrupted or stream-mode file
long written = reader.CreationTime;              // seconds since 1970, 0 = unknown
```

`writer.CopyMetadata(otherReader, columns)` takes over the header metadata of another file.
`BcsvFile.Convert` writes a file again with other codecs or metadata, or for programs of bcsv 1.5:

```csharp
var report = BcsvFile.Convert("data.bcsv", "old.bcsv", new BcsvConvertOptions
{
    Target = BcsvFormat.V1_5,
    DropMetadata = true,          // 1.5 has none: without this the call fails
    WidenSmallFloats = true,      // Float16/Float8 columns become Float
});
foreach (var change in report.Changes) Console.WriteLine(change);
```

An interrupted recording is converted like any other, and `Changes` says that data may be missing.
A damaged file is refused unless `Salvage` is set.

**Upgrading from 1.5:** programs with 1.5 cannot read what 1.6 writes, rows of
readers are read-only, rows that cannot be read throw, and `ReadCompanion` is
gone. See the
[migration guide](https://github.com/webertob/bcsv/blob/master/docs/MIGRATION_1.6.md).

**Read-only rows.** The rows of `BcsvReader`, `BcsvCsvReader` and `BcsvSampler` cannot be changed:
their setters and `Clear()` throw `InvalidOperationException`. A reader reuses the cells that did not
change, so a value set there would reappear in later rows. Set values on `writer.Row`.

## Errors and closing files

Failures throw `BcsvException` with the native library's reason. `TryOpen` returns
`false` instead; `ErrorMessage` then holds the reason.

`BcsvWriter.Close()` writes the last packet and the footer, so a full disk often
shows only there: it throws `BcsvException` when the file could not be finished.
`Dispose()`, and so the end of a `using` block, closes the file as well but never
throws. Call `Close()` yourself when you need to know that the file is complete.

`BcsvReader.Layout` stays readable after `Close()`, until the reader is disposed or
opens another file.

**Reading.** `false`, `null` and the end of a `foreach` mean the end of the data
only. `ReadNext()`, `ReadBatch()` and `foreach` on `BcsvReader`, `BcsvSampler`
and `BcsvCsvReader` throw `BcsvException` with the native error text when a row or
packet cannot be read. What you copied out of earlier rows stays valid. Sequential
reading of that file is then over: further calls throw the same error until
`Close()` or the next successful open. `Read(index)` still returns `false` on failure, and still reaches
the rows of intact packets. `ReadNext()` cannot continue after `Read(index)` and throws:
use one of the two per open file.

**Interrupted or damaged.** A file whose writer never reached `Close()` is read
without an exception: all its complete rows, and `HasFooter` is false. Damage, a
packet, row or footer that does not match its checksum, throws. `Open` may already
refuse a damaged file without a footer; `Open(path, rebuildFooter: true)` opens it,
and reading throws where the damage is.

`BcsvCsvReader` does not throw for a line with the wrong number of cells (it is
skipped) or a cell that does not parse (it gets the default value).

## CSV Interop

Read and write plain CSV files through the same row API:

```csharp
using Bcsv;

using var layout = new BcsvLayout();
layout.AddColumn("id", ColumnType.Int32);
layout.AddColumn("name", ColumnType.String);
layout.AddColumn("value", ColumnType.Double);

// Read CSV
using var csvReader = new BcsvCsvReader(layout, delimiter: ',', decimalSep: '.');
csvReader.Open("input.csv", hasHeader: true);
while (csvReader.ReadNext())
{
    int id = csvReader.Row.GetInt32(0);
    string name = csvReader.Row.GetString(1);
    double value = csvReader.Row.GetDouble(2);
}

// Write CSV
using var csvWriter = new BcsvCsvWriter(layout, delimiter: ',', decimalSep: '.');
csvWriter.Open("output.csv", overwrite: true);
var row = csvWriter.Row;
row.SetInt32(0, 42);
row.SetString(1, "Alice");
row.SetDouble(2, 3.14);
csvWriter.WriteRow();
```

## API Reference

| Class | Purpose |
|-------|---------|
| `BcsvLayout` | Define column schema (name, type) |
| `BcsvWriter` | Sequential row-by-row writing |
| `BcsvReader` | Sequential and random-access reading |
| `BcsvRow` | Typed accessors (`Get<T>`/`Set<T>`, `GetInt32`/`SetInt32`, vectorized arrays) |
| `BcsvSampler` | Expression-based filter/project over a reader |
| `BcsvCsvReader` | Read CSV files through the BCSV row API |
| `BcsvCsvWriter` | Write CSV files through the BCSV row API |
| `BcsvColumns` | Columnar bulk read/write with pinned arrays (`WriteColumns`/`ReadColumns` → `ColumnData`) |
| `BcsvMetadata` | Typed key/value metadata of header and footer, column attributes (`BcsvJson` for JSON values) |
| `BcsvFile` | `Convert`: other codecs or metadata, downgrade to 1.5 (`BcsvConvertOptions` → `BcsvConvertReport`) |

## Supported Platforms

| Runtime ID  | OS             | Architecture |
|-------------|----------------|--------------|
| win-x64     | Windows 10+    | x86-64       |
| win-arm64   | Windows 11     | ARM64        |
| linux-x64   | Linux (glibc)  | x86-64       |
| linux-arm64 | Linux (glibc)  | ARM64        |
| osx-x64     | macOS 13.3+    | x86-64       |
| osx-arm64   | macOS 13.3+    | ARM64        |

## Requirements

- .NET 8.0 or .NET 10.0
- Native library is bundled in the NuGet package — no separate installation needed

## Maintaining the bindings

`csharp/src/Bcsv/` and `unity/Runtime/Scripts/` are the same code twice. Fifteen files
share a name and, modulo the namespace form, a body.

They cannot be merged into one physical source. The NuGet package publishes
`namespace Bcsv;` (file-scoped) and Unity's `BCSV.asmdef` publishes `namespace BCSV { }`
(block-scoped), so unifying them would rename every public type in a published package.

**So: a change to one side must be applied to the other.** `scripts/check_csharp_parity.py`
enforces that in CI — it compares the P/Invoke entry points and, after normalising away
the namespace form, indentation, comments, line wrapping, member order and the nullable
annotations Unity does not use, the statements of every shared file:

```bash
python3 scripts/check_csharp_parity.py --verbose   # what it compared
python3 scripts/check_csharp_parity.py --diff      # the drifting statements
```

Differences that are deliberate live in `WHOLE_FILE_EXEMPT` and `KNOWN_DIVERGENCE` in that
script, each with its reason. Add an entry there — with the reason — rather than loosening
the comparison.

## Documentation

- [API Overview](https://github.com/webertob/bcsv/blob/master/docs/API_OVERVIEW.md)
- [Architecture](https://github.com/webertob/bcsv/blob/master/ARCHITECTURE.md)
- [Full README](https://github.com/webertob/bcsv)

## License

MIT — see [LICENSE](https://github.com/webertob/bcsv/blob/master/LICENSE)
