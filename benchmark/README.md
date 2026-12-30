# Benchmark Suite

How to run the benchmarks, what the numbers mean and when two of them may be compared.

| Question | Tool |
|----------|------|
| Does the working tree pass the release gates? | [`gates.py`](#release-gates-gatespy) |
| Did a library change make BCSV faster or slower? | [`compare_versions.py`](#comparing-library-versions) |
| How fast is the working tree, per mode and profile? | [`run.py wip`](#measuring-one-version-runpy) |
| How does BCSV compare with Parquet? | `run.py wip --external=parquet` |
| Which file codec × row codec × layout combination is best? | [`bench_codec_compare`](#codec-cross-product-bench_codec_compare) |

Results of the current release: [`BENCHMARK_REPORT_1.5.26.md`](BENCHMARK_REPORT_1.5.26.md).

## What is measured

`bench_macro_datasets` writes the rows of a dataset profile to a file and reads it back, for
15 profiles and these modes:

| Mode (name in reports) | Row codec | File codec | Packets | Opened with |
|------|------|------|------|------|
| CSV | – | – | – | `CsvWriter` / `CsvReader` |
| **BCSV Default** | Delta | batch LZ4 | 8 MB | `Writer(layout).open(path, true)`: the library defaults, including the compression level |
| BCSV Flexible (Flexible Dense) | Flat | batch LZ4 | 8 MB | `WriterFlat`, level 1 |
| BCSV Flexible ZoH | ZoH | packet LZ4 | 64 KB | `WriterZoH`, level 1 |
| BCSV Flexible Delta | Delta | packet LZ4 | 64 KB | `WriterDelta`, level 1 |
| BCSV Static, Static ZoH, Static Delta | as Flexible | as Flexible | as Flexible | the same writers with a compile-time `LayoutStatic` |

*BCSV Default* is what a user gets without choosing anything. The other modes use LZ4 level 1
because at the default level the LZ4HC compressor takes most of the time and hides changes in
the row codecs.

**Timed:** `writer.write(row)` for every row plus `close()`; `reader.readNext()` for every row plus
`close()`. **Not timed:** generating the rows, opening the file, validating. Validation is a
separate read of the file that compares every cell with the source row; a mismatch makes the
result an error row and the program exit with 1. The fastest of `--iterations` passes (default 3)
is reported.

All modes write the same rows (`--data=timeseries`, or `volatile` for data without temporal
correlation, the worst case for ZoH and Delta). Rows come from a pool of at most 16,384 rows that
is generated up front and replayed for longer files. Generating blocks in between would be wrong:
the batch codec compresses on a background thread, which would catch up while the timer is
stopped. Because the pool repeats, file sizes of longer runs differ a little from data without
repetition (up to 18%, for files that compress to less than 60 KB); they are comparable
between versions, but quote sizes from a run with `--rows` ≤ 16384.

Read scenarios other than `baseline` (`--scenario=all`, see `--list-scenarios`) add a column,
stride or predicate selection on top of the full read. BCSV always decodes complete rows, so they
only matter for comparisons with formats that can skip data.

`bench_micro_types` measures single operations (get, set, visit, serialize, ...) with Google
Benchmark.

## When numbers may be compared

Every result row records what was measured: harness revision, row codec, file codec, packet size,
compression level (all read back from the file header) and data set. **The tools refuse to
compare rows that differ in any of these, and rows of older result files that lack them.** Up to
1.5.25 the timers included row generation and validation, and "BCSV Flexible" was the default
Delta writer; such files cannot be compared with current ones. Measure the old library version
again with `compare_versions.py` instead.

Who changes the harness so that numbers shift must raise `HARNESS_REVISION` in
`src/bench_common.hpp`.

How to read a comparison table:

- **Δ** is the median over the profiles of the per-profile change in time or size. Positive means
  slower or larger.
- **noise** is how far Δ moved between repetitions of the whole measurement.
- **profiles** is the range over the profiles. It says how different the workloads are, not how
  exact the measurement is.
- *Bold* marks changes of at least 1% that exceed the noise. With few repetitions that still
  happens by chance: check the *control* table and the list of the largest single-profile changes.
- Writes of semantically identical builds can differ by a few percent because of code placement.

For a usable result: idle machine, no other builds, at least 5 repetitions, at least 100,000 rows
(with fewer, most profiles fit into one 8 MB packet and the background compression never
overlaps with writing).

**Pinning.** `--pin=AUTO` (default) pins to two physical cores. The default writer needs two
threads; pinned to one CPU they share it, and the result describes the pinning. Reports warn
about single-CPU pinning. Without `taskset` (macOS, Windows) nothing is pinned, which is recorded.
Micro benchmarks use only the first of the CPUs.

## Comparing library versions

BCSV is header-only, so `compare_versions.py` compiles the harness of the working tree against
the `include/` directory of each version, with the same compiler, flags and LZ4, and lets the
versions take turns on every profile:

```bash
# What did the uncommitted changes do?
python3 benchmark/compare_versions.py v1.5.25 WIP

# A series of releases; the first version is the baseline
python3 benchmark/compare_versions.py v1.5.10 v1.5.19 v1.5.22 v1.5.24 v1.5.25 WIP \
    --rows=100000 --iterations=2 --repetitions=5

# Static layouts, one codec, another checkout
python3 benchmark/compare_versions.py v1.5.25 fix=/path/to/checkout --storage=static --codec=delta
```

The baseline takes part twice; its second entry, `control`, shows what this machine reports when
nothing changed (`--no-control` turns it off). A version is a git ref, `WIP` or
`name=/path/to/tree`. The oldest version the harness compiles against is 1.5.10.

The output contains the absolute medians of every version, the last version relative to each other
one, and every version relative to the first with noise, range and the largest single-profile
changes.

Compiling takes 2 to 5 minutes per version, up to `-j` (default 4) at a time, and is cached in
`build/compare_versions/`. Measuring takes about 20 s per version and repetition with the
options of the second example, and about 30 s with `--storage=all` (Ryzen 9 5900X). Results go
to `benchmark/results/<hostname>/compare_versions/<time>/` (`comparison.md`, `versions.json`) or
`--out`. The exit code is 1 when any measurement failed.

`--program=bench_gate_workloads` measures the gate workloads instead of the dataset profiles, and
`--cxxflags` adds compiler flags for every version (e.g. another code alignment). GCC builds always use
`--param inline-unit-growth=1000` (see `GCC_FLAGS`).

## Release gates (`gates.py`)

```bash
python3 benchmark/gates.py --build-only   # compile first (minutes)
python3 benchmark/gates.py                # B1, B3, B4 on an otherwise idle machine
python3 benchmark/gates.py --gates=B3     # sizes only, no timing
```

`--build-only` fills the build cache, so that the second call only measures. On the development
host the calls go through `tmp/run-limited.sh` (`docs/design/1.6.0/PLAN.md` §2): `build` for the
first, `bench` for the measurement.

It runs `compare_versions.py` with a frozen 1.5.26 tree as baseline (`--baseline`, default
`tmp/wt/baseline` of the main checkout, only read) and judges the result:

| Gate | Passes when |
|------|------|
| **B1** time | per mode, the median over the 15 profiles is at most 1% above the baseline beyond the control. A profile above +5% beyond its control is measured again with code alignments of 16, 32 and 64 bytes; the average counts and must not exceed that limit. |
| **B3** size | no file is more than 4 bytes larger, which is the header checksum of 1.6: 15 profiles and the two new workloads, time-series and volatile data, and header-only files of 1 to 65,535 columns. |
| **B4** open time | `Reader::open()` with 1 to 65,535 columns takes at most 4 µs + 1% longer than the baseline, beyond the control (1.6 verifies the whole footer in `open()`). Metadata in the header may add 10 µs for 1 KiB and 25 µs for 16 KiB in 16 pairs; 16 KiB in 512 pairs are only reported. |

A control above 1% makes a timing figure INCONCLUSIVE (B4: only if it also moved by more than
4 µs), and so does a slowdown that is not larger than the *spread*, the range of the delta over
the repetitions: repeat the run on an idle machine.
Exit code 0 pass, 1 fail, 2 the measurement did not work, 3 inconclusive. The report is
`gates.md` in `benchmark/results/<hostname>/gates/<time>/` (or `--out`), next to the raw data.

The additional workloads are in `src/bench_gate_workloads.cpp`: `wide_idle` (950 columns, 50
changing), `strings_mixed` (40 string columns) and `open_N`. Their times are printed under B1 for
information and are not part of that gate.

## Measuring one version (`run.py`)

```bash
python3 benchmark/run.py wip                                          # MACRO-SMALL
python3 benchmark/run.py wip --type=MICRO,MACRO-SMALL,MACRO-LARGE --repetitions=5
python3 benchmark/run.py wip --macro-storage=static --macro-codec=zoh # one mode
python3 benchmark/run.py wip --type=MACRO-SMALL --external=parquet
```

`MACRO-SMALL` is 10,000 rows per profile, `MACRO-LARGE` 500,000.

| `wip` option | Default | |
|---|---|---|
| `--type` | `MACRO-SMALL` | list of `MICRO`, `MACRO-SMALL`, `MACRO-LARGE` |
| `--repetitions` | 1 | results are medians; the raw data stays in `repeats/` |
| `--pin` | `AUTO` | `AUTO`, `NONE` or `CPU<id>[,<id>...]` |
| `--macro-storage` | `all` | `all` (with CSV), `flexible`, `static` |
| `--macro-codec` | `all` | `all`, `default`, `dense`, `zoh`, `delta` |
| `--macro-profile`, `--macro-scenario` | all, `baseline` | makes the run a partial one, never a baseline |
| `--git`, `--results` | | label and directory; default `benchmark/results/<hostname>/<label>/` |
| `--languages` | | `python`, `csharp` lanes |
| `--external` | | `parquet` lane, with `--parquet-compression`, `--parquet-row-group-size`, `--parquet-timeout` |
| `--no-build`, `--no-report`, `--build-type`, `--detail` | | |

A failed lane or an error row does not stop the campaign: the remaining results and the report are
written, the failure is listed in the report and in `manifest.json`, and the exit code is 1.
Wrong arguments give exit code 2.

### Reports and automatic baselines

`run.py` calls `report.py`, which can also be used directly:

```bash
python3 benchmark/report.py <run_dir>                            # finds a baseline itself
python3 benchmark/report.py <run_dir> --baseline=<run_dir>
python3 benchmark/report.py <run_dir> --no-baseline
```

A run is used as automatic baseline only if it was built by `run.py` from a clean commit that is
not newer than the current one, was measured before it, is complete, and has the same CPU, build
type, modes and codec identities. The report says how many runs were skipped and why. To create a
baseline:

```bash
python3 benchmark/run.py baseline --git-ref=HEAD --types=MICRO,MACRO-SMALL --repetitions=5
```

It clones the ref, builds and measures it. Refs from before 1.5.26 contain the old harness and are
refused; use `compare_versions.py`. A report compares runs made at different times; confirm
what it shows with an interleaved measurement.

### Interleaved pairs of finished builds

`run.py interleaved` alternates two existing sets of binaries, including the micro benchmarks. Both
must be built from the same benchmark sources.

```bash
python3 benchmark/run.py interleaved --types=MICRO,MACRO-SMALL --repetitions=5 \
    --baseline-bin=/path/to/baseline/bin --baseline-label=before \
    --candidate-bin=build/ninja-release/bin --candidate-label=after
```

This writes `benchmark/results/<hostname>/interleaved_h2h/` and one
`<baseline>_vs_<candidate>_<type>.md` per type. A previous result with the same label is replaced.

### Files in a run directory

`report.md` (and a copy with a time stamp), `condensed_metrics.json`, `platform.json` (host, git HEAD,
dirty state, CPUs), `manifest.json` (arguments), `macro_small_results.json`,
`macro_large_results.json`, `macro_results.json` (both), `micro_results.json`,
`parquet_macro_results.json`, the program output as `*.log`, and `repeats/run_NNN/`.

Result files contain only rows with `status == "ok"`. Removed rows are counted in `error_count` and
`skipped_count` (summed over repetitions) and described in `error_samples`.

## Using the programs directly

```bash
cmake --preset ninja-release
cmake --build --preset ninja-release-build -j$(nproc) --target bench_macro_datasets bench_micro_types

build/ninja-release/bin/bench_macro_datasets --help
build/ninja-release/bin/bench_macro_datasets --profile=rtl_waveform --rows=10000 --scenario=all
```

Unknown options are rejected. The benchmark files are written to a directory of the process below
`TMPDIR` and removed at exit; put `TMPDIR` on a RAM disk to keep the disk out of the numbers.

### Codec cross product (`bench_codec_compare`)

Every file codec × row codec × layout on the same rows, in interleaved iterations:

```bash
cmake --build --preset ninja-release-build --target bench_codec_compare -j$(nproc)
build/ninja-release/bin/bench_codec_compare --rows=50000 --iterations=5 \
    --profile=measurement_campaign --storage=both --json=tmp/codecs.json
```

### Parquet (`bench_external_parquet`)

Optional, needs the Arrow and Parquet C++ development packages:

```bash
cmake --preset ninja-release -DBCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON
cmake --build --preset ninja-release-build --target bench_external_parquet -j$(nproc)
build/ninja-release/bin/bench_external_parquet --profile=weather_timeseries --rows=10000 --scenario=all
```

It compares the default BCSV writer with Parquet (`--parquet-compression=snappy|zstd|none`) on the
same rows, with generation and validation outside the timers. Parquet reads selected columns
only where the scenario allows it; predicates are applied after reading, there is no
row-group pushdown. The `sample_every_n*` scenarios have no Parquet equivalent and are rejected.

### Third-party CSV library (`bench_external_csv`)

A one-time reference measurement; not part of any campaign.

### Python and C#

```bash
python3 python/benchmarks/run_pybcsv_benchmarks.py --size=S

cmake --build --preset ninja-release-build -j$(nproc) --target bcsv_c_api
export LD_LIBRARY_PATH="$PWD/build/ninja-release/lib:$LD_LIBRARY_PATH"
dotnet run --project csharp/benchmarks/Bcsv.Benchmarks.csproj -- --size=S
```

These programs do not record a codec identity; reports compare them with a note saying so.

## Reference workloads

Mapping of the profiles to open data sets: [`REFERENCE_WORKLOADS.md`](REFERENCE_WORKLOADS.md),
`reference_workloads.json`. `python3 benchmark/fetch_reference_datasets.py` downloads them to
`tmp/reference_datasets`.

## Tests of the tools

```bash
python3 -m pytest benchmark/tests -q
```
