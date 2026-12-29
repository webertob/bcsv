# BCSV 1.5.26 Benchmark Report

**Result:** compared with 1.5.25, files are the same size and no mode is slower by more than the
effects of code placement. Reading files of the default writer takes 2% less time in the median, up
to 31% less with many strings, and a third less than with 1.5.22. Writing with the Delta codec takes
5–6% less time, reading CSV 42% less, sampler expressions about 10% less.

What the modes are, what is timed and how to read Δ, noise and control is described in
[`README.md`](README.md). In short: only `write()`/`readNext()` plus `close()` are inside the timers,
all modes write the same time-series rows, every version is measured with the same harness,
compiler, flags and LZ4, and a change only counts if it is clearly larger than what the control
(the baseline measured a second time) shows.

Benchmark numbers published for 1.5.25 and earlier used a harness that timed row generation and
validation too and labelled the default Delta writer as "Flexible". They cannot be compared
with the tables below.

## 1. Setup

| Property | Value |
|----------|-------|
| CPU | AMD Ryzen 9 5900X (12 cores), pinned to two physical cores |
| OS | Linux (x86_64) |
| Compiler | GCC 16.2.1, `-O3`; LZ4 1.10.0 from the repository for every version |
| Source of 1.5.26 | working tree on top of `1d89d24`, before the release commit |
| Rows, repetitions | 100,000 rows; median of 5 interleaved repetitions, each the faster of 2 passes |
| Largest deviation of the control | medians 0.3% write, 0.4% read; single profile 7.7% |

## 2. 1.5.26 compared with earlier versions

Change in time relative to the named version, median over 15 profiles; positive = 1.5.26 is slower.
The *control* column shows the same calculation for two
measurements of one and the same binary.
*BCSV Default* cannot be compared with 1.5.10, whose default compression level was 1 instead of 6.

### Write

| Mode | vs 1.5.10 | vs 1.5.19 | vs 1.5.22 | vs 1.5.24 | vs 1.5.25 | control |
|------|----------:|----------:|----------:|----------:|----------:|--------:|
| BCSV Default | not comparable | -1.0% | -1.0% | -1.7% | -0.9% | +0.2% |
| BCSV Flexible Dense | +0.2% | +0.5% | +0.0% | +0.3% | +0.1% | +0.3% |
| BCSV Flexible ZoH | +1.3% | +0.8% | +0.5% | +0.5% | -0.1% | +0.1% |
| BCSV Flexible Delta | -3.4% | -5.7% | -5.7% | -5.7% | -4.9% | +0.0% |
| BCSV Static Dense | – | – | – | – | +0.2% | -0.3% |
| BCSV Static ZoH | – | – | – | – | +0.3% | -0.3% |
| BCSV Static Delta | – | – | – | – | -6.4% | -0.1% |
| CSV | – | – | – | – | +0.5% | +0.1% |

### Read

| Mode | vs 1.5.10 | vs 1.5.19 | vs 1.5.22 | vs 1.5.24 | vs 1.5.25 | control |
|------|----------:|----------:|----------:|----------:|----------:|--------:|
| BCSV Default | not comparable | -31.0% | -32.1% | -2.2% | -2.4% | +0.1% |
| BCSV Flexible Dense | -4.6% | -4.5% | -5.8% | -5.6% | -2.2% | +0.2% |
| BCSV Flexible ZoH | -0.4% | +1.5% | +1.7% | +0.9% | +2.1% | +0.0% |
| BCSV Flexible Delta | -21.3% | -23.5% | -22.3% | -5.8% | -2.1% | +0.2% |
| BCSV Static Dense | – | – | – | – | +0.6% | -0.1% |
| BCSV Static ZoH | – | – | – | – | +2.6% | -0.3% |
| BCSV Static Delta | – | – | – | – | +0.6% | +0.2% |
| CSV | – | – | – | – | -41.6% | -0.4% |

**File sizes** are identical in all versions, except for *BCSV Default* against 1.5.10 (level 1).

**Single profiles.** The largest improvements over 1.5.25:

| Profile | Mode | |
|---|---|--:|
| `high_cardinality_string` | CSV read | −63% |
| `high_cardinality_string` | Default read | −31% |
| `arithmetic_wide` | Static Delta write / read | −25% / −24% |
| `mixed_generic` | Static Delta write | −23% |
| `financial_orders` | Default read | −14% |

**What looks slower.** `string_heavy`, `high_cardinality_string` and `bool_heavy` read
5–11% slower in *Flexible ZoH* in this campaign, in both runs. Built with three different code
alignments, the same source is between 8% faster and 13% slower than 1.5.25, at most 2.5% slower on
average. The change is where the compiler puts the code, not what the code does.

The same check of all 15 profiles in all 7 BCSV modes gives medians between −6.6% and +0.2% for writing
and between −4.2% and −0.2% for reading. No read is more than 1.5% slower in all three builds. Of the
105 writes, five are: `weather_timeseries`, `simulation_smooth` and `sensor_noisy` in Flexible Dense
(+5%, +3%, +3% on average), `realistic_measurement` in Static Dense (+3%), and `rtl_waveform` in Static
ZoH (+11%, but one and the same binary scatters between 78 and 101 ms there).

## 3. Throughput and size of 1.5.26

Median over the 15 profiles, full files, all columns.

| Mode | Size vs CSV (10,000 rows) | Write (krows/s, 100,000 rows) | Read (krows/s, 100,000 rows) |
|------|----:|----:|----:|
| CSV | 1.000 | 820 | 754 |
| BCSV Default | 0.124 | 926 | 13,755 |
| BCSV Flexible Dense | 0.319 | 3,625 | 8,052 |
| BCSV Flexible ZoH | 0.347 | 2,822 | 5,476 |
| BCSV Flexible Delta | 0.161 | 3,066 | 6,262 |
| BCSV Static Dense | 0.319 | 3,946 | 11,312 |
| BCSV Static ZoH | 0.347 | 2,231 | 6,969 |
| BCSV Static Delta | 0.161 | 3,138 | 5,061 |

Sizes are taken at 10,000 rows because longer runs replay a pool of 16,384 rows.
The profiles range from 22 to 290 columns, so the medians describe this set of
profiles, not a typical file. Per profile, the default writer reaches 0.2 to 9 million rows/s
and its files read at 3 to 37 million rows/s.

Static compared with flexible layouts, speed ratio (median of per-profile ratios):

| Codec | Write | Read |
|---|--:|--:|
| Dense | 1.11× | 1.58× |
| ZoH | 1.03× | 1.37× |
| Delta | 1.05× | 0.76× |

The static Delta reader is slower than the flexible one because it copies the whole row, unchanged
strings included, for every row. That was already so in earlier versions.

## 4. Sampler, C API and micro benchmarks

Change in time against 1.5.25, average of three code alignments (range in brackets):

| Benchmark | Δ |
|---|--:|
| Sampler, filter on a float column | −9% (−10 … −9) |
| Sampler, filter on a string column | −11% (−13 … −8) |
| Sampler, gradient | −14% (−16 … −13) |
| Sampler, moving average | −9% (−11 … −8) |
| Sampler, compiling an expression (5.7 µs) | +2% (+1 … +4) |
| C API sampler: filter / projection / both | −6% / −5% / −9% |
| C API CSV round trip | −18% (−20 … −17) |
| C API row reader | −5% (−8 … −2) |
| C API writers: Flat / ZoH / Delta | +1% / +2% / −2% |

Single operations of `bench_micro_types`, measured the same way:

| Operation | 1.5.26 (ns) | Δ |
|-----------|---:|--:|
| `BM_SerializeTo_12col` | 28.0 | +1% (0 … +1) |
| `BM_DeserializeFrom_12col` | 20.0 | 0% (0 … +1) |
| `BM_VisitConst_12col` | 17.8 | 0% (0 … 0) |
| `BM_VisitConst_72col` | 115.6 | +4% (−2 … +12) |
| `BM_Visit_String8col/8` | 8.9 | 0% (−4 … +4) |
| `BM_Visit_String8col/40` | 8.8 | +1% (−3 … +3) |
| `BM_CsvWriteRow_12col` | 217 | +2% (0 … +6) |
| `BM_CsvWriteRow_72col` | 1,248 | +1% (−2 … +5) |

## 5. Commands

On an idle machine, nothing else running. About 10 minutes for the first command and 8 for the
second, plus about 10 minutes to compile the first time:

```bash
# Section 2, flexible layouts (table "WIP relative to every other version")
python3 benchmark/compare_versions.py v1.5.10 v1.5.19 v1.5.22 v1.5.24 v1.5.25 WIP \
    --rows=100000 --iterations=2 --repetitions=5

# Section 2, static layouts; section 3, throughput ("WIP" rows of the first table)
python3 benchmark/compare_versions.py v1.5.25 WIP --storage=all \
    --rows=100000 --iterations=2 --repetitions=5

# Section 3, sizes; section 4
python3 benchmark/run.py wip --type=MICRO,MACRO-SMALL --repetitions=5
```
