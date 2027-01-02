# BCSV - Binary CSV for Time-Series Data

> **Fast, compact, and easy-to-use binary format for time-series data**  
> Combines CSV simplicity with binary performance and compression

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/)
[![Version](https://img.shields.io/badge/version-1.6.0-orange.svg)](VERSIONING.md)

> **Versioning:** Since v1.5.0, library version and file format version are **unified**.
> A single version from [`VERSION.txt`](VERSION.txt) (verified against git tags at
> configure/release time) is stamped into every `.bcsv` file header.
> Package versions (PyPI, NuGet, Unity) track the same version.
> See [VERSIONING.md](VERSIONING.md) for details.

---

> **Upgrading from 1.5:** 1.6 reads 1.5 files, but 1.5 programs do not read what
> 1.6 writes. Read the [migration guide](docs/MIGRATION_1.6.md) first.

---

## What is BCSV?

**BCSV combines the ease of use of CSV files with the performance and storage efficiency of binary formats.** It's specifically designed for time-series data on both high-performance and embedded platforms.

### Key Features

- 📦 **Compact**: 12% of the CSV size with the default settings (median of 15 dataset
  profiles, at most 28%; see [benchmark/BENCHMARK_REPORT_1.5.26.md](benchmark/BENCHMARK_REPORT_1.5.26.md))
- 🚀 **Fast**: the default settings write 0.9 million and read 14 million rows/second
  (median of the same profiles with 22–290 columns); lighter compression writes about
  3 million rows/second
- 🎯 **Self-documenting format** - no separate schema files needed; typed metadata and
  units in the file
- 🌊 **Streaming I/O** - process datasets larger than available RAM
- 🛡️ **Crash-resilient** - an interrupted recording is read without repair
- 🌍 **Multi-language** - C++, C, Python, C#/Unity
- 🧰 **[Command-line tools](src/tools/CLI_TOOLS.md)** - search, edit, compare, patch and merge
  recordings like text files, also in pipes and with git
- ⚡ **Real-time capable** - constant-time operations for embedded systems

### Target Users

Anyone running **metrology, data acquisition, or telemetry** tasks - from embedded systems to HPC clusters.

---

## Quick Start

### Installation

BCSV's C++ API is **header-based C++20**, not a dependency-free single header:
the sources need a generated `<bcsv/version_generated.h>` and compiled/linked
LZ4, zstd and xxHash. CMake handles all of it. The target is `bcsv::bcsv` (C API:
`bcsv::bcsv_c_api`), whether you use `add_subdirectory()`/FetchContent or an
installed package with `find_package(bcsv CONFIG REQUIRED)`.

**Recommended: CMake (add_subdirectory or installed package)**

```cpp
#include <bcsv/bcsv.h>  // C++ API
```

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

To install and consume it from another CMake project:

```bash
cmake --install build --prefix "$HOME/.local"
```

```cmake
find_package(bcsv CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE bcsv::bcsv)
```

`scripts/install.sh` wraps a minimal Release configure/build (in `build/install`,
tools enabled, tests/benchmarks/examples off), `cmake --install`, and `ldconfig`
only for system prefixes. A writable prefix such as `~/.local` needs no sudo:
`bash scripts/install.sh --prefix ~/.local`.

**Manual headers / GitHub Release include zip**

Each release attaches `bcsv-include-vX.Y.Z.zip`, built from `include/` with
`version_generated.h` stamped for that release. Using it without CMake still
requires compiling and linking the bundled dependencies:

- add `include/` to the include path (and `<build>/include` if you configured
  CMake yourself);
- compile and link `lz4.c` and `lz4hc.c`, and define `XXH_INLINE_ALL` (or
  compile `xxhash.c` as well);
- **define `BCSV_HAS_BATCH_CODEC=1`** and link threads. Only CMake sets this
  define for you. Without it, files with the default settings can neither be
  written nor read (`open()` fails with
  `PACKET_LZ4_BATCH_001 requires BCSV_HAS_BATCH_CODEC`);
- compile and link `zstd.c` and define `BCSV_HAS_ZSTD=1`, or leave both out;

  ```bash
  cc  -O2 -c include/lz4-1.10.0/lz4.c include/lz4-1.10.0/lz4hc.c include/zstd-1.6.0/zstd.c
  c++ -std=c++20 -O2 -pthread -DBCSV_HAS_BATCH_CODEC=1 -DBCSV_HAS_ZSTD=1 -DXXH_INLINE_ALL \
      -Iinclude app.cpp lz4.o lz4hc.o zstd.o -o app
  ```

- a clean git checkout does **not** contain `version_generated.h`: CMake writes
  it to `<build>/include/bcsv/version_generated.h` from `VERSION.txt`, and the
  release zip includes its copy. An ignored stale copy in `include/bcsv/` is a
  known local hazard — delete it or let the build-tree include shadow it.

License: MIT in [LICENSE](LICENSE), including the bundled LZ4/zstd/xxHash/CLI11
notices. The release include zip contains `include/` **and** `LICENSE`; CMake
install also places `LICENSE` under `share/doc/bcsv`. Redistributions must
reproduce those notices.

### 5-Minute Example

```cpp
#include <bcsv/bcsv.h>
#include <iostream>

int main() {
    // Define schema
    bcsv::Layout layout;
    layout.addColumn({"timestamp", bcsv::ColumnType::DOUBLE});
    layout.addColumn({"temperature", bcsv::ColumnType::FLOAT});
    layout.addColumn({"sensor_id", bcsv::ColumnType::UINT16});

    // Write data
    bcsv::Writer<bcsv::Layout> writer(layout);
    if (!writer.open("measurements.bcsv", true)) {
        std::cerr << writer.getErrorMsg() << "\n";
        return 1;
    }

    writer.row().set(0, 1234567890.0);
    writer.row().set(1, 23.5f);
    writer.row().set(2, uint16_t{42});
    writer.writeRow();
    writer.close();

    // Read data
    bcsv::Reader<bcsv::Layout> reader;
    if (!reader.open("measurements.bcsv")) {
        std::cerr << reader.getErrorMsg() << "\n";
        return 1;
    }

    while (reader.readNext()) {
        auto timestamp = reader.row().get<double>(0);
        auto temp = reader.row().get<float>(1);
        auto id = reader.row().get<uint16_t>(2);
        std::cout << "Sensor " << id << ": " << temp << "°C @ " << timestamp << "\n";
    }
}
```

> See [examples/quickstart.cpp](examples/quickstart.cpp) for a self-contained runnable version.
> For delta encoding, direct access, and error handling examples, see [examples/](examples/README.md).

---

## Documentation

| | |
|---|---|
| [docs/API_OVERVIEW.md](docs/API_OVERVIEW.md) | C++, C, Python and C# APIs, feature matrix |
| [docs/MIGRATION_1.6.md](docs/MIGRATION_1.6.md) | upgrading from 1.5, which program reads which file |
| [docs/ERROR_HANDLING.md](docs/ERROR_HANDLING.md) | errors, interrupted and damaged files |
| [docs/INTEROPERABILITY.md](docs/INTEROPERABILITY.md) | types, strings, compression across languages |
| [docs/FORMAT.md](docs/FORMAT.md) | the file format |
| [ARCHITECTURE.md](ARCHITECTURE.md) | how the library is built |
| [docs/THREAD_SAFETY.md](docs/THREAD_SAFETY.md) | threading model |
| [VERSIONING.md](VERSIONING.md) | version and compatibility rules |
| [CHANGELOG.md](CHANGELOG.md) | what changed |
| [src/tools/CLI_TOOLS.md](src/tools/CLI_TOOLS.md) | command-line tools, pipes, git |
| [examples/](examples/README.md) | C++ examples |
| [python/README.md](python/README.md), [csharp/README.md](csharp/README.md), [unity/README.md](unity/README.md) | the packages |

### 📊 Performance & Benchmarks

- **[benchmark/README.md](benchmark/README.md)** - Benchmark quick-start, methodology and run options
- **[benchmark/BENCHMARK_REPORT_1.6.0.md](benchmark/BENCHMARK_REPORT_1.6.0.md)** - 1.6.0 compared with 1.5.26
- **[benchmark/BENCHMARK_REPORT_1.5.26.md](benchmark/BENCHMARK_REPORT_1.5.26.md)** -
  results of 1.5.26, compared with 1.5.10 to 1.5.25 (15 profiles, 100,000 rows).
  Medians:

  | | Size vs CSV | Write (rows/s) | Read (rows/s) |
  |---|---:|---:|---:|
  | CSV | 100% | 0.8 M | 0.8 M |
  | **BCSV default** (Delta, LZ4 level 6) | 12% | 0.9 M | 13.8 M |
  | Delta, LZ4 level 1 | 16% | 3.1 M | 6.3 M |
  | ZoH, LZ4 level 1 | 35% | 2.8 M | 5.5 M |
  | Flat, LZ4 level 1 | 32% | 3.6 M | 8.1 M |

  Numbers published for 1.5.25 and earlier also timed the generation and checking of the
  test data, so they are lower and cannot be compared with these.

To run the benchmarks or compare two versions, see
[benchmark/README.md](benchmark/README.md).

---

## Supported Platforms & Languages

| Language | Integration | Best For | Guide |
|----------|-------------|----------|-------|
| **C++** | C++20 headers + CMake package (bundled LZ4/zstd/xxHash) | Maximum performance (static API) | [examples/](examples/) |
| **Python** | `pip install pybcsv` | Pandas workflows, prototyping | [python/README.md](python/README.md) |
| **C#** | `dotnet add package Bcsv` | .NET services, Sampler, columnar I/O | [csharp/README.md](csharp/README.md) |
| **Unity** | UPM Git URL or tarball | Game development, recording | [unity/README.md](unity/README.md) |
| **C** | Shared library (`libbcsv_c_api`) | FFI bindings, embedded systems | [docs/API_OVERVIEW.md](docs/API_OVERVIEW.md#c-api) |

All of them write the same format: a file written by one is read by all others of
the same or a later minor version.

### Minimum Toolchain Requirements

BCSV requires **C++20** with full library support for `<span>`, `<bit>`, `<concepts>`, and `<stop_token>`.

| Platform | Compiler / Toolchain | Minimum Version | Notes |
|----------|----------------------|-----------------|-------|
| **Linux x86/x64** | GCC | **13.1+** | `-std=c++20 -pthread` |
| **Linux x86/x64** | Clang + libstdc++ | **16+** with libstdc++ 13+ | `-std=c++20 -fbracket-depth=512` |
| **Windows x64** | MSVC (Visual Studio) | **VS 2022 17.4+** (MSVC 19.34+) | `/std:c++20 /W4` |
| **macOS x64/ARM** | Apple Clang (Xcode) | **Xcode 15.4+** | `-std=c++20`; Xcode 15.0–15.3 lacks `<stop_token>` |
| **macOS** | Homebrew Clang/GCC | GCC 13+ or LLVM 17+ | Alternative to Apple Clang |
| **STM32 (Linux)** | Arm GNU Toolchain | **GCC 13.2+** (CubeIDE 1.14+) | Embedded Linux on STM32MP1/MP2 |
| **AMD/Xilinx (Linux)** | Vitis / PetaLinux | **2024.1+** (GCC 13+) | Zynq, ZynqMP, Kria, Versal with Linux |

**Build system:** CMake ≥ 3.20 (≥ 3.21 to use the `cmake --preset` workflow), Ninja (recommended) or Make. The floor is the oldest version tested and is re-verified by the weekly `min-cmake` job in `ci.yml`; the 3.28-era gate came from a CI image, not from a feature, and blocked stock Debian bookworm (CMake 3.25.1) users.

> **Embedded baremetal note:** BCSV uses iostreams for I/O and C++
> exceptions for logic errors. Baremetal/RTOS targets (STM32 F4/F7/H7, Zynq without Linux)
> lack filesystem and POSIX threading support, so BCSV does not build there. See [ARCHITECTURE.md](ARCHITECTURE.md#embedded-portability) for details.

---

## Project Status

**Current Version:** v1.6.0

New in 1.6: typed metadata in header and footer, the `delta_sparse` row codec,
zstd packets, `FLOAT16` and `FLOAT8` columns, and conversion between 1.6 and 1.5
(`bcsvConvert`). Open work and ideas: [ToDo.md](ToDo.md).

⚠️ **Development Notice:** A MINOR release may change the wire format (new
codecs, flags or header sections). Readers enforce the version gate in
[VERSIONING.md](VERSIONING.md), so mixing library versions across
writers and readers requires planning. Use for experimentation and non-critical
storage until compatibility guarantees are declared.

---

## Project Structure

```text
bcsv/
├── include/bcsv/          # 📦 C++20 headers (build generates version_generated.h; release zip ships it)
│   ├── bcsv.h             #    Main include file
│   ├── reader.hpp         #    Reader implementation
│   ├── writer.hpp         #    Writer implementation
│   ├── codec_row/         #    Flat001, ZoH001, Delta002, Delta003 + dispatch
│   ├── codec_file/        #    Stream / packet / LZ4 / zstd codecs + packet scan
│   └── ...                #    Supporting headers
├── include/lz4-1.10.0/    #    Bundled LZ4 (compiled/linked by CMake)
├── include/zstd-1.6.0/    #    Bundled zstd, generated by scripts/vendor_zstd.sh
├── include/xxHash-0.8.3/  #    Bundled xxHash (compiled/linked by CMake)
├── include/CLI11-2.6.2/   #    Bundled CLI11 (CLI tools only)
│
├── docs/                  # 📚 Documentation, format and design decisions
├── examples/              # 🎯 C++ and C examples
├── src/tools/             # 🔧 16 CLI tools (csv2bcsv, bcsv2csv, bcsvConvert, bcsvHeader,
│                          #    bcsvHead, bcsvTail, bcsvSampler, bcsvGrep, bcsvSed, bcsvCast,
│                          #    bcsvValidate, bcsvRepair, bcsvCompare, bcsvPatch, bcsvMerge,
│                          #    bcsvGenerator)
├── tests/                 # ✅ GTest suite, C API, CLI and package tests
├── python/                # 🐍 Python package (pip install pybcsv)
├── csharp/                # 💼 C# NuGet package (dotnet add package Bcsv)
├── unity/                 # 🎮 Unity UPM integration
├── benchmark/             # 📊 Benchmark harness + reports
├── cmake/                 # 🔧 Build system utilities + CMake package config
│
├── ARCHITECTURE.md        # 🏗️  Design and technical specification
├── VERSIONING.md          # 📋 Version management
└── README.md              # 👋 This file
```

---

## Key Concepts

### Data Types

Supports 15 types: `BOOL`, `UINT8/16/32/64`, `INT8/16/32/64`, `FLOAT`, `DOUBLE`, `STRING` and, since 1.6, the small floats
`FLOAT16`, `FLOAT8_E4M3`, `FLOAT8_E5M2` ([how each language handles them](docs/API_OVERVIEW.md#small-floats))

All types are stored in **little-endian** format with **IEEE 754** for floating point. See [docs/INTEROPERABILITY.md](docs/INTEROPERABILITY.md#types).

**Bit-exactness guarantee:** the binary format round-trips every IEEE-754 bit
pattern — `NaN` (including payload bits), `±Inf`, signed zero (`-0.0`), and
subnormals — through all row codecs on both the flexible
and static APIs. The CSV bridge (`csv2bcsv`/`bcsv2csv`, `CsvWriter`/`CsvReader`)
preserves special *values* (`nan`, `inf`, `-inf`, `-0`) but not NaN payload bits.

### Flexible vs Static API

- **Flexible (Runtime):** Dynamic schemas, runtime validation
- **Static (Compile-Time):** Type-safe templates, compile-time validation

Throughput is workload- and codec-dependent; see
[benchmark/BENCHMARK_REPORT_1.5.26.md](benchmark/BENCHMARK_REPORT_1.5.26.md) for
measured 1.5.26 macro/micro results and their conditions.

See [docs/API_OVERVIEW.md](docs/API_OVERVIEW.md) for detailed comparison.

### Error Handling

- **`open()` and `readNext()` return `bool`** - check it and use `getErrorMsg()`; `readNext()` also throws on damaged data
- **Writing throws** - `writeRow()`, `write()`, `flush()` and `close()` return nothing
- **Row access throws exceptions** - catch `std::out_of_range` and `std::runtime_error`
- **An interrupted file is no error**, a damaged one is

See [docs/ERROR_HANDLING.md](docs/ERROR_HANDLING.md).

---

## Building & Testing

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

./build/bin/example
./build/bin/csv2bcsv data.csv
```

The Python package from a checkout: `pip install -e python` in a virtualenv. Build
options and presets: [SKILLS.md](SKILLS.md#cmake-options--presets).

---

## Dependencies

- **LZ4** (v1.10.0) — bundled in `include/lz4-1.10.0/`; CMake builds/links it
  (or uses a system `liblz4 >= 1.9.4` when found via pkg-config)
- **zstd** (v1.6.0) — bundled in `include/zstd-1.6.0/`; CMake builds/links it
  unless `BCSV_ENABLE_ZSTD=OFF` (saves about 0.7 MB in embedded builds)
- **xxHash** (v0.8.3) — bundled in `include/xxHash-0.8.3/`; built with
  `XXH_INLINE_ALL` by CMake
- **C++20 Standard Library** — `<span>`, `<bit>`, `<concepts>`, `<stop_token>`, `<thread>`, `<fstream>`
- **Generated version header** — `<build>/include/bcsv/version_generated.h` is
  written by CMake from `VERSION.txt`; release include zips ship a stamped copy
- **No external runtime dependencies** beyond the C++ standard library; integrating
  manually requires compiling/linking the bundled LZ4/zstd/xxHash sources (or a system
  liblz4) and supplying `version_generated.h` — CMake is the supported path

**Build/test only:**

- Google Test and Google Benchmark (fetched via CMake FetchContent when not found)
- nanobind + scikit-build-core (Python bindings)
- CLI11 (bundled in `include/CLI11-2.6.2/`, CLI tools only)

---

## License & Contributing

**MIT License** - Copyright (c) 2025 Tobias Weber. See [LICENSE](LICENSE).

BCSV bundles third-party components under permissive BSD licenses — LZ4,
xxHash (BSD-2-Clause) and zstd (BSD-3-Clause) in the library, and CLI11
(BSD-3-Clause) in the CLI tools.
Their copyright notices are reproduced in the [LICENSE](LICENSE) file.

**Contributions welcome!** Please open issues for bugs/features and include tests with PRs.

---

**Ready to start?** Check out [examples/](examples/) or [docs/API_OVERVIEW.md](docs/API_OVERVIEW.md) for detailed API documentation.
