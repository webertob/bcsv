# BCSV Interoperability Guide

This guide demonstrates cross-language interoperability and best practices for working with BCSV files across different APIs.

---

## Core Principle

**All BCSV APIs produce identical binary format.** Files written by any API can be read by any other API without conversion.

```
┌─────────┐
│ C++     │────┐
├─────────┤    │
│ C API   │────┼────► .bcsv file ◄────┬────┤ Python  │
├─────────┤    │      (binary)        │    ├─────────┤
│ Python  │────┘                      └────┤ C#      │
├─────────┤                                └─────────┘
│ C#      │
└─────────┘
   Write                                      Read
```

---

## Cross-Language Examples

### Example 1: C++ Writer → Python Reader

**Data acquisition in C++:**

```cpp
// sensor_recorder.cpp
#include <bcsv/bcsv.h>

int main() {
    bcsv::Layout layout;
    layout.addColumn({"timestamp", bcsv::ColumnType::DOUBLE});
    layout.addColumn({"temperature", bcsv::ColumnType::FLOAT});
    layout.addColumn({"humidity", bcsv::ColumnType::FLOAT});
    layout.addColumn({"sensor_id", bcsv::ColumnType::STRING});
    
    bcsv::Writer<bcsv::Layout> writer(layout);
    writer.open("sensor_data.bcsv", true, 6);
    
    // Record 1000 samples
    for (int i = 0; i < 1000; i++) {
        writer.row().set(0, getCurrentTime());
        writer.row().set(1, readTemperature());
        writer.row().set(2, readHumidity());
        writer.row().set(3, std::string("SENSOR_01"));
        writer.writeRow();
    }
    
    writer.close();
    return 0;
}
```

**Analysis in Python:**

```python
# analyze_sensors.py
import pybcsv
import pandas as pd
import matplotlib.pyplot as plt

# Read C++-generated file
df = pybcsv.read_dataframe("sensor_data.bcsv")

# Pandas analysis
print(f"Temperature range: {df['temperature'].min():.1f} to {df['temperature'].max():.1f}°C")
print(f"Average humidity: {df['humidity'].mean():.1f}%")

# Plot
df.plot(x='timestamp', y=['temperature', 'humidity'], subplots=True)
plt.show()
```

---

### Example 2: Python Writer → C# Unity Reader

**ML model output in Python:**

```python
# train_model.py
import pybcsv
import pandas as pd

# Train model and generate predictions
predictions = model.predict(test_data)

# Save predictions to BCSV
df = pd.DataFrame({
    'player_id': test_data['player_id'],
    'predicted_score': predictions,
    'confidence': confidence_scores,
    'recommendation': recommendations
})

pybcsv.write_dataframe(df, "ml_predictions.bcsv", compression_level=6)
print(f"Saved {len(df)} predictions to ml_predictions.bcsv")
```

**Load in Unity game:**

```csharp
// PredictionLoader.cs
using System.IO;
using UnityEngine;
using BCSV;

public class PredictionLoader : MonoBehaviour
{
    void LoadPredictions()
    {
        string path = Path.Combine(Application.streamingAssetsPath, "ml_predictions.bcsv");
        using (var reader = new BcsvReader())
        {
            if (!reader.TryOpen(path))
            {
                Debug.LogError("Failed to load predictions: " + reader.ErrorMessage);
                return;
            }

            while (reader.ReadNext())
            {
                // pandas int64/float64 columns map to BCSV INT64/DOUBLE.
                long playerId = reader.Row.GetInt64(0);
                double score = reader.Row.GetDouble(1);
                double confidence = reader.Row.GetDouble(2);
                string recommendation = reader.Row.GetString(3);

                ApplyPrediction(playerId, score, confidence, recommendation);
            }

            Debug.Log("Predictions loaded successfully");
        }
    }
}
```

---

### Example 3: C API Writer → C++ Reader

**Data logger in C:**

```c
// embedded_logger.c
#include <bcsv/bcsv_c_api.h>

void log_system_metrics(void) {
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "timestamp", BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 1, "cpu_usage", BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 2, "memory_mb", BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 3, "error_code", BCSV_TYPE_INT32);
    
    bcsv_writer_t writer = bcsv_writer_create(layout);
    bcsv_writer_open(writer, "system_metrics.bcsv", true, 6, 8192, BCSV_FLAG_NONE);
    
    for (int i = 0; i < 10000; i++) {
        bcsv_row_t row = bcsv_writer_row(writer);
        bcsv_row_set_uint64(row, 0, get_timestamp_us());
        bcsv_row_set_float(row, 1, get_cpu_usage());
        bcsv_row_set_uint32(row, 2, get_memory_usage_mb());
        bcsv_row_set_int32(row, 3, get_last_error());
        bcsv_writer_next(writer);
    }
    
    bcsv_writer_close(writer);   // complete the file (footer) before teardown
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}
```

**Analysis tool in C++:**

```cpp
// metric_analyzer.cpp
#include <bcsv/bcsv.h>

int main() {
    bcsv::Reader<bcsv::Layout> reader;
    if (!reader.open("system_metrics.bcsv")) {
        std::cerr << "Error: " << reader.getErrorMsg() << "\n";
        return 1;
    }
    
    double maxCpu = 0.0;
    uint32_t maxMemory = 0;
    int errorCount = 0;
    
    while (reader.readNext()) {
        auto cpu = reader.row().get<float>(1);
        auto memory = reader.row().get<uint32_t>(2);
        auto error = reader.row().get<int32_t>(3);
        
        maxCpu = std::max(maxCpu, static_cast<double>(cpu));
        maxMemory = std::max(maxMemory, memory);
        if (error != 0) errorCount++;
    }
    
    std::cout << "Max CPU: " << maxCpu << "%\n";
    std::cout << "Max Memory: " << maxMemory << " MB\n";
    std::cout << "Error count: " << errorCount << "\n";
    
    return 0;
}
```

---

## Type Compatibility

### Numeric Types

All numeric types are **bit-compatible** across languages:

| BCSV Type | C++ | C | Python | C# | Size | Endianness |
|-----------|-----|---|--------|-----|------|------------|
| BOOL | bool | uint8_t | bool | bool | 1 byte | N/A |
| UINT8 | uint8_t | uint8_t | int | byte | 1 byte | N/A |
| UINT16 | uint16_t | uint16_t | int | ushort | 2 bytes | Little |
| UINT32 | uint32_t | uint32_t | int | uint | 4 bytes | Little |
| UINT64 | uint64_t | uint64_t | int | ulong | 8 bytes | Little |
| INT8 | int8_t | int8_t | int | sbyte | 1 byte | N/A |
| INT16 | int16_t | int16_t | int | short | 2 bytes | Little |
| INT32 | int32_t | int32_t | int | int | 4 bytes | Little |
| INT64 | int64_t | int64_t | int | long | 8 bytes | Little |
| FLOAT | float | float | float | float | 4 bytes | IEEE 754 |
| DOUBLE | double | double | float | double | 8 bytes | IEEE 754 |
| FLOAT16 | bcsv::float16 | float | float | float | 2 bytes | IEEE 754 |
| FLOAT8_E4M3, FLOAT8_E5M2 | bcsv::float8_e4m3, float8_e5m2 | float | float | float | 1 byte | N/A |

**All platforms use little-endian and IEEE 754 floating point.**

### Special Floating-Point Values

The binary format is **bit-exact** for every IEEE-754 pattern: `NaN`
(including payload bits), `±Inf`, signed zero (`-0.0`), and subnormals
round-trip unchanged through all row codecs on both the
flexible and static APIs. ZoH/Delta change detection compares bit patterns,
so repeated NaNs compress via ZoH hold, and `-0.0` vs `+0.0` counts as a
change (the sign bit is never lost).

Caveats at the boundaries:

- **CSV bridge** (`csv2bcsv`/`bcsv2csv`, `CsvWriter`/`CsvReader`): special
  *values* are preserved (`nan`, `inf`, `-inf`, `-0`), NaN payload bits are
  not (text has no representation for them).
- **Sampler**: a sampler expression may change the payload of a signalling `NaN`.
- **pandas** (`pybcsv.write_dataframe`): float `NaN` is preserved by default
  (`nan_policy="preserve"`). pandas cannot distinguish `None` from `NaN` in
  float columns — both are written as `NaN`. Non-float columns cannot
  represent missing values and are coerced with a warning (or use
  `nan_policy="raise"`).
- **Arrow** (`pybcsv.write_from_arrow`): nulls are refused in integer and bool
  columns, and become NaN in float and `""` in string columns. Its `null_policy`
  argument applies the Parquet policies below instead.
- **Parquet** (`pybcsv.parquet_utils`): NaN values pass through. Parquet
  *nulls* are a distinct concept; `parquet_to_bcsv(null_policy=...)` decides
  what happens to them — `"reject"` (the default) aborts naming the column and
  row; `"nan"` fills **float** columns (float16/32/64, i.e. C++ `float` and
  `double`) with NaN and still aborts on every other type; `"zero"` fills every
  column with the BCSV default (`0` / `False` / `""`), which is what an unset
  BCSV cell already holds. Both filling policies lose information: `"nan"` only
  where a column also holds genuine NaNs (the two collapse and
  `bcsv_to_parquet` cannot separate them), `"zero"` unconditionally — a filled
  zero is indistinguishable from a measured zero.
- Parquet **file-level key/value metadata** has no home in the BCSV header, so
  the transcoders carry it in a `<output>.meta.json` companion file — written by
  `parquet_to_bcsv(metadata2json=True)`, read back by
  `bcsv_to_parquet(json2metadata=True)`, both on by default and both optional,
  and readable from C#/Unity via `BcsvMetadata.ReadCompanion`. The document
  records the BCSV file's SHA-256 and is refused if it does not match, so
  provenance cannot attach to data it does not describe. Both readers hand back
  only the `key_value_metadata` object — the Parquet footer pairs — and not the
  document level that surrounds it (`source_path`, `source_sha256`,
  `bcsv_sha256`, `bcsv_bytes`, `bcsv_rows`, `metadata_json_version`). The two
  levels share a namespace: `source_sha256` at the document level is the digest
  of the Parquet *input*, so a chain that already recorded a `source_sha256` in
  the Parquet footer ends up with two different digests under one name at two
  levels, describing two different links. Parse the JSON yourself for the
  document level. An in-format channel is planned for 1.6.0; the transitional
  companion APIs (`BcsvMetadata`/`ReadCompanion`, `pybcsv.read_metadata_json`)
  are retired in that same release with a migration path from `.meta.json`
  (see `DevelopmentTask_1.6.0.md` F1). Do not build long-lived code against the
  companion.
- BCSV has **no null type**: `NaN` is a value, not a missing-data marker.

### String Types

Strings are stored as **UTF-8 encoded byte sequences** with length prefix:

- **C++**: `std::string` (UTF-8)
- **C**: `char*` (null-terminated UTF-8)
- **Python**: `str` (automatically UTF-8)
- **C#**: `string` (converted to/from UTF-8)

**Cross-language string example:**

```cpp
// C++: Write emoji and Unicode
writer.row().set(0, std::string("Hello 世界 🌍"));
```

```python
# Python: Read Unicode perfectly (after read_next()/iteration)
text = reader.row_value(0)
print(text)  # "Hello 世界 🌍"
```

```csharp
// C#/Unity: Read Unicode perfectly (after ReadNext())
string text = reader.Row.GetString(0);
Debug.Log(text);  // "Hello 世界 🌍"
```

---

## Layout Compatibility

### Schema Must Match

All APIs require **identical layouts** (same column count, types, and order):

✅ **Compatible:**
```python
# Python writer
layout.add_column("id", ColumnType.INT32)
layout.add_column("name", ColumnType.STRING)
```

```cpp
// C++ reader
bcsv::Layout layout;
layout.addColumn({"id", bcsv::ColumnType::INT32});
layout.addColumn({"name", bcsv::ColumnType::STRING});
```

❌ **Incompatible:**
```python
# Python writer (INT32, STRING)
layout.add_column("id", ColumnType.INT32)
layout.add_column("name", ColumnType.STRING)
```

```cpp
// C++ reader (INT32, INT32) - Type mismatch!
bcsv::Layout layout;
layout.addColumn({"id", bcsv::ColumnType::INT32});
layout.addColumn({"age", bcsv::ColumnType::INT32});  // ❌ Wrong type
```

### Runtime Validation

All APIs validate layout compatibility at `open()`:

```cpp
// C++
if (!reader.open("data.bcsv")) {
    std::cerr << reader.getErrorMsg() << "\n";
    // "Column type mismatch at index 1. Expected STRING, got INT32"
}
```

```python
# Python
try:
    reader.open("data.bcsv")
except RuntimeError as e:
    print(e)  # "Column type mismatch..."
```

---

## Compression Compatibility

All APIs support the **same compression levels** (0-9) and, since 1.6, zstd instead of LZ4:

```cpp
// C++: Write with compression level 6
writer.open("data.bcsv", true, 6);
```

```python
# Python: Read compressed file (automatic)
reader.open("data.bcsv")  # Decompression automatic
```

```csharp
// C#: Read compressed file (automatic)
reader.Open("data.bcsv");  // Decompression automatic
```

**Compression levels** (default: **6**):

With LZ4, `level` is not a smooth dial — it selects between two compressors, and which
one depends on the file codec:

| level | `packet_lz4_batch` (default codec) | `packet_lz4`, `stream_lz4` |
|-------|-----------------------------------|----------------------------|
| 0     | no compression                    | no compression             |
| 1-5   | `LZ4_compress_fast`, acceleration `10 - level` | `LZ4_compress_fast`, acceleration `10 - level` |
| 6-9   | **LZ4HC**, hc level `level + 3`   | still `LZ4_compress_fast` (per-row blocks are too small for HC) |

So on the default codec the step from 5 to 6 is a change of compressor, not an
increment. Measured on wide sensor recordings (650-1052 columns): levels 1-5 land
within 4% of each other, level 6 is ~27% smaller for ~50-70% more write CPU, and
levels 7-9 add well under 1% for substantially more CPU again.

The level is written into the file header but a reader only tests `level > 0` to
decide whether the payload is compressed. LZ4HC emits ordinary LZ4 blocks, so
**every reader that knows the file's version reads every level** — the level is a
writer-side choice with no wire-format consequence.

**zstd** (since 1.6): with the flags `BATCH_COMPRESS | ZSTD_COMPRESS`, or `packet_zstd_batch`
in the tools, each packet is one zstd block and `level` (1-9) is the zstd level. Compared with the
default (LZ4, level 6), median over the 15 synthetic benchmark profiles, 50,000 rows each, Delta rows:

| zstd level | file size | write speed | read speed |
|---|---:|---:|---:|
| 1 | +1% | 3.4 × | 0.75 × |
| 3 | −5% | 2.5 × | 0.75 × |
| 6 (default level) | −17% | 1.4 × | 0.76 × |
| 9 | −19% | 1.1 × | 0.76 × |

Use level 3 where writing speed counts and level 6 where file size counts. LZ4 stays the default,
because it reads faster and embedded builds can leave zstd out (`BCSV_ENABLE_ZSTD=OFF`).

---

## Best Practices

### 1. Establish Schema Convention

Document your schema in a central location:

```markdown
# sensor_data.bcsv Schema

| Column | Type | Description |
|--------|------|-------------|
| timestamp | DOUBLE | Unix timestamp (seconds) |
| temperature | FLOAT | Temperature in Celsius |
| humidity | FLOAT | Relative humidity (0-100%) |
| sensor_id | STRING | Sensor identifier |
```

### 2. Use Header Inspection

Before reading, inspect the file header to understand the schema:

**C++:**
```cpp
bcsv::Reader<bcsv::Layout> reader;
reader.open("unknown.bcsv");
const auto& layout = reader.layout();

for (size_t i = 0; i < layout.columnCount(); i++) {
    std::cout << layout.columnName(i) << ": " 
              << toString(layout.columnType(i)) << "\n";
}
```

**Python:**
```python
reader = pybcsv.Reader()
reader.open("unknown.bcsv")
layout = reader.get_layout()

for i in range(layout.column_count()):
    print(f"{layout.column_name(i)}: {layout.column_type(i)}")
```

### 3. Handle Version Differences

The file's `major.minor.patch` is stored in the header. Do **not** compare for
exact equality: a 1.5.25 reader opens a 1.5.0 file (and a 1.6.x reader opens every
file of release 1.2 and later). `Reader::open()` already enforces the compatibility gate
(`VERSIONING.md` Rules A/B/C): the major version must match exactly, the file's
minor version must be `<=` the reader's minor version, and patch is ignored.
Inspect or log the header with:

```cpp
#include <bcsv/bcsv.h>

bcsv::Reader<bcsv::Layout> reader;
if (!reader.open("data.bcsv")) {
    // Includes incompatible-version errors from the gate
    std::cerr << reader.getErrorMsg() << "\n";
    return 1;  // inside a function returning int
}
const auto& header = reader.fileHeader();
std::cout << "file " << header.versionString()
          << ", library " << bcsv::getVersion() << "\n";
```

### 4. Use Consistent Naming

Establish naming conventions across teams:

- **snake_case**: Python-style (recommended for cross-language)
- **camelCase**: C#/JavaScript-style
- **PascalCase**: C#-style

```python
# Recommended: snake_case (works everywhere)
layout.add_column("player_id", ColumnType.INT32)
layout.add_column("score_value", ColumnType.FLOAT)
layout.add_column("player_name", ColumnType.STRING)
```

### 5. Document Units and Ranges

Add metadata in an application sidecar or comments (until 1.6 in-format
metadata lands; distinct from the transitional BCSV `.bcsv.meta.json` companion):

```python
# Write metadata file
metadata = {
    "timestamp": "Unix seconds since epoch",
    "temperature": "Celsius, typical range -40 to 85",
    "humidity": "Percentage, 0-100",
    "sensor_id": "Format: SENSOR_XX where XX is 01-99"
}
with open("sensor_data.meta.json", "w") as f:
    json.dump(metadata, f)
```

---

## Workflow Examples

### Data Pipeline: C++ → Python → C#

```
┌──────────────┐
│ C++ Sensor   │  Collect data (high-speed)
│ Recorder     │  Write: sensor_raw.bcsv
└──────┬───────┘
       │
       ▼
┌──────────────┐
│ Python ML    │  Feature engineering
│ Pipeline     │  Train model
└──────┬───────┘  Write: features.bcsv, predictions.bcsv
       │
       ▼
┌──────────────┐
│ Unity Game   │  Load predictions
│ Client       │  Apply AI behaviors
└──────────────┘
```

### ETL Pipeline: Any API → Python → Database

```python
# etl_pipeline.py
import pybcsv
import pandas as pd
import sqlalchemy

# Step 1: Read BCSV (from any source)
df = pybcsv.read_dataframe("data.bcsv")

# Step 2: Transform
df['timestamp'] = pd.to_datetime(df['timestamp'], unit='s')
df['category'] = df['value'].apply(categorize)

# Step 3: Load to database
engine = sqlalchemy.create_engine('postgresql://...')
df.to_sql('sensor_data', engine, if_exists='append')
```

---

## Troubleshooting

### Problem: "Column type mismatch"

**Cause:** Writer and reader have different schemas

**Solution:** Inspect file header and match layout exactly

```python
# Inspect existing file
reader = pybcsv.Reader()
reader.open("data.bcsv")
layout = reader.get_layout()

# Print schema
for i in range(layout.column_count()):
    print(f"{i}: {layout.column_name(i)} ({layout.column_type(i)})")
```

### Problem: Unicode/encoding issues

**Cause:** C API requires manual UTF-8 handling

**Solution:** Ensure UTF-8 encoding in C:

```c
// C: Ensure UTF-8
const char* utf8_string = "Hello 世界";
bcsv_row_set_string(row, 0, utf8_string);
```

### Problem: Performance slower than expected

**Cause:** Wrong compression level or API choice

**Solution:**
- Use compression level 0 (no compression) for the fastest writes, or levels 1-5
  (`LZ4_compress_fast`); on the default batch codec level 6 switches to LZ4HC
  and is a size/CPU step change (default: 6)
- Use the C++ static API for maximum performance when the schema is fixed
- Profile your specific use case, and see
  [benchmark/BENCHMARK_REPORT_1.5.26.md](../benchmark/BENCHMARK_REPORT_1.5.26.md)
  for measured conditions and caveats

---

## File Format Specification

For implementers creating new language bindings, see:
- [ARCHITECTURE.md](../ARCHITECTURE.md) - Binary format details
- [include/bcsv/file_header.h](../include/bcsv/file_header.h) - Header structure
- [tests/](../tests/) - Reference test cases

---

## Summary

✅ **All APIs produce identical binary format**  
✅ **Files are 100% cross-compatible**  
✅ **Layout must match exactly**  
✅ **UTF-8 strings work everywhere**  
✅ **Compression transparent to reader**  
✅ **Best practice: Document your schema**

For specific API documentation:
- [API_OVERVIEW.md](API_OVERVIEW.md) - Compare all APIs
- [C++ examples/](../examples/)
- [Python python/README.md](../python/README.md)
- [C# unity/README.md](../unity/README.md)
