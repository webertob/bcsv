# BCSV 1.6.0-rc.1 Benchmark Report

Compared with 1.5.26:

**Gains**
- The existing row codecs write and read about as fast or faster: medians from −5.8% to +0.9% in time.
- `delta_sparse` (new): on wide recordings with many idle columns, uncompressed files are up to 25%
  smaller and are read up to 38% faster. With the default compression the files are only 0–7% smaller.
- zstd (new), level 6: files 17% smaller on the synthetic profiles, but 4–17% (median 5%) on real
  recordings, and written faster than with the default.
- Opening files with 1,000 or more columns takes 4–6% less time. Without metadata or new column types no
  file is larger.

**Costs**
- Opening a file with few columns takes about 3 µs longer (the footer is now verified).
- zstd files are read at 81–89% of the speed of the default (synthetic median).
- Converting a file runs at about 0.4 GB/s, below the goal of 1 GB/s.
- Reading by index (`ReaderDirectAccess`) can need more than 200 MiB for a packet of nearly constant
  columns.

`delta` with LZ4 level 6 remains the default.

## 1. Setup

| Property | Value |
|----------|-------|
| System | Linux x86_64, laptop CPU, GCC 15.2, `-O3` |
| Against 1.5.26 (section 2) | commit `43301a2`; `benchmark/gates.py`: 100,000 rows, 5 repetitions × 2 passes, with a control |
| Data of sections 3–6 | the 15 synthetic profiles, `wide_idle` (950 columns) and `strings_mixed` (44), 50,000 rows each; six private recordings, named by their column count (18 to 680) |
| Sections 3–8 | 1.6 only; warm page cache; 3 or 5 repetitions, median; bundled LZ4 in the C++ measurements |
| Parquet | PyArrow 26, one thread, default encodings, ZSTD |

## 2. Existing modes against 1.5.26

Change in time, median over 15 profiles; negative = 1.6 is faster.

| Mode | Write | Read |
|------|------:|-----:|
| BCSV Default | −0.1% | −0.8% |
| BCSV Flexible Dense | −4.5% | +0.0% |
| BCSV Flexible ZoH | −0.6% | −3.7% |
| BCSV Flexible Delta | −2.8% | −5.8% |
| BCSV Static Dense | +0.9% | −0.7% (inconclusive) |
| BCSV Static ZoH | −0.9% | −4.5% |
| BCSV Static Delta | −1.7% | −4.2% |
| CSV | −2.2% | −2.2% |

*Static Dense read* is inconclusive: the control moved by 1.3%, more than the limit of 1%.

**File size:** of 266 files (profiles, two workloads, header only) none is larger than with 1.5.26.
Totals differ by less than 0.02%; files without rows are 74% smaller.

**Open time** (µs per `open()`):

| Columns | 1 | 10 | 100 | 1,000 | 10,000 | 65,535 |
|---|--:|--:|--:|--:|--:|--:|
| 1.5.26 | 5.0 | 6.4 | 21.7 | 186 | 2,119 | 16,731 |
| 1.6 | 8.1 | 9.8 | 24.5 | 178 | 2,020 | 15,927 |

The 10,000-column value is inconclusive (control −1.3%).

## 3. `delta_sparse` against `delta`

Change against `delta`, negative = smaller or faster. *Raw* is without compression, *LZ4* is the default
level 6.

| Recording (columns) | Size raw | Size LZ4 | Read raw / LZ4 | Write raw / LZ4 |
|---|--:|--:|--:|--:|
| 680 | −24.8% | −6.5% | −38% / −40% | −48% / −25% |
| 428 | −14.4% | −1.5% | −32% / −27% | −53% / −15% |
| 114 | −7.5% | −0.6% | −11% / −24% | −37% / −15% |
| 64 | −1.3% | 0.0% | +2% / −18% | −37% / −6% |
| 29 | −0.1% | 0.0% | +8% / +5% | −33% / −3% |
| 18 | −3.0% | −0.3% | +11% / +4% | −21% / −5% |

| Profile | Size raw | Size LZ4 |
|---|--:|--:|
| `event_log` | −78% | −65% |
| `financial_orders` | −46% | −11% |
| `iot_fleet` | −35% | −5% |
| `strings_mixed` | −20% | −2% |
| `wide_idle` | −8% | −9% (read −24%) |
| `string_heavy` | −7% | −23% |
| `mixed_generic` | −4% | −0.3% |
| the others | −0.6% to +0.005% | at most +0.4% |

The goal was about 30% on an uncompressed 950-column file; the prototype reached 25% on 680 columns. The
680-column recording gives 24.8%, the synthetic 950-column `wide_idle` only 8%.

## 4. zstd and Parquet

zstd against the default (LZ4 level 6), `delta` rows, median; speed as a factor, above 1 = faster.

| Level | 15 profiles: size / write / read | 6 recordings: size / write / read |
|---|--:|--:|
| LZ4 1 | +24% / 4.1× / 1.10× | +27% / 5.7× / 0.99× |
| zstd 1 | +1% / 3.4× / 0.81× | +3% / 5.0× / 0.83× |
| zstd 3 | −5% / 2.6× / 0.84× | −2% / 3.9× / 0.85× |
| zstd 6 | −17% / 1.4× / 0.83× | −5% / 1.9× / 0.89× |
| zstd 9 | −19% / 1.1× / 0.89× | −6% / 1.3× / 0.88× |

Level 3 writes much faster than the default for about the same size; level 6 is the choice for size.
Level 9 adds little.

**Parquet+ZSTD.** At the same zstd level, the Parquet file is 2.0–2.3 times as large as the BCSV file on
the profiles and 1.4 times on the recordings (medians). Per recording, size against BCSV's default:

| Columns | 680 | 428 | 114 | 64 | 29 | 18 |
|---|--:|--:|--:|--:|--:|--:|
| BCSV zstd 6 | −17% | −8% | −5% | −5% | −4% | −4% |
| Parquet zstd 6 | −17% | −6% | −5% | +75% | +98% | +127% |

On the three wide recordings the two are equally small.

**Speed, both columnar:** the same Arrow table written and read back with `write_from_arrow()` /
`read_to_arrow()` and with PyArrow. BCSV time divided by Parquet time, zstd level 6 on both sides of
Parquet; below 1 = BCSV is faster.

| Data (median) | BCSV LZ4 write / read | BCSV zstd write / read |
|---|--:|--:|
| 15 profiles | 1.15 / 0.92 | 0.74 / 1.12 |
| 6 recordings | 1.33 / 1.78 | 0.71 / 2.10 |

Parquet reads wide data much faster: up to 3.5 times on the 680-column recording and on `wide_idle`.
BCSV is a row format; these calls convert to columns.

## 5. Strings

File size in KB (1,000 bytes), 50,000 rows.

| Profile | `delta` LZ4 | `delta_sparse` LZ4 | `delta_sparse` zstd 6 | Parquet zstd 6 |
|---|--:|--:|--:|--:|
| `string_heavy` | 13 | 10 | 7 | 442 |
| `high_cardinality_string` | 119 | 119 | 75 | 259 |
| `event_log` | 65 | 23 | 22 | 715 |
| `strings_mixed` | 9,496 | 9,268 | 6,763 | 7,883 |

Columnar writing of these four takes 1.3 to 5.9 times as long as with Parquet (`delta`, LZ4), reading
0.7 to 1.6 times.

## 6. Metadata

10 columns, pairs in the header. *Map* is the time to build a `std::map<std::string, std::string>` of the
same pairs, for scale.

| Pairs | Keys + values | Added to the file | Added to `open()` | Map |
|---:|---:|---:|---:|---:|
| 8 | 256 B | 205 B | 2 µs | 0.5 µs |
| 32 | 1 KiB | 704 B | 4 µs | 3 µs |
| 16 | 16 KiB | 15,655 B | 11 µs | 1 µs |
| 512 | 16 KiB | 9,331 B | 43 µs | 50 µs |
| 4,096 | 256 KiB | 211,361 B | 414 µs | 464 µs |

The header is compressed when that makes it smaller.

## 7. Seek latency and memory

**`ReaderDirectAccess::read()`**, 200 random rows:

| File | Packets | Random row, median / 95th percentile | Next row |
|---|--:|--:|--:|
| 72 columns, 2 M rows, default (8 MB packets) | 13 | 17 / 24 ms | 115 ns |
| the same, 64 KB packets | 1,569 | 0.13 / 0.18 ms | 110 ns |
| the same, zstd 6, 8 MB packets | 13 | 20 / 28 ms | 114 ns |
| the same, `delta_sparse` | 12 | 17 / 27 ms | 130 ns |
| `wide_idle`, 200,000 rows, `delta` | 9 | 17 / 30 ms | 1,187 ns |
| `wide_idle`, `delta_sparse` | 8 | 11 / 24 ms | 98 ns |

Use small packets for files that are read by index.

**Peak memory** of the whole process in MiB (an empty program: 4):

| Case | Writer | Sequential reader | By index |
|---|--:|--:|--:|
| 72 columns, `delta` / `delta_sparse` | 45 / 46 | 34 / 34 | 32 / 33 |
| `wide_idle`, `delta` / `delta_sparse` | 41 / 45 | 30 / 30 | 22 / 23 |
| `strings_mixed`, `delta` / `delta_sparse` | 49 / 45 | 34 / 36 | – |
| 10 constant columns, `flat` | 37 | 21 | 25 |
| 10 constant columns, `delta` | 37 | 21 | **94** |
| 10 constant columns, `zoh` | 27 | 15 | **206** |
| 10 constant columns, `delta_sparse` | 37 | 22 | **237** |
| the same plus a counter, `delta` / `zoh` / `delta_sparse` | 43 / 39 / 44 | 29 / 24 / 21 | **94 / 57 / 237** |

Reading by index keeps every row of the packet separately, about 25 bytes per row plus the row. The
smaller the stored rows, the more of them an 8 MB packet holds (files of 10 M rows here).

## 8. Conversion

`bcsvConvert` on a file of 1.15 GB (50 columns, default codecs), median of 3. The input was in the page
cache; neither the tool nor `cp` flushes to disk.

| Conversion | Time | Input GB/s | Peak memory |
|---|--:|--:|--:|
| copy (no options) | 2.9 s | 0.40 | 20 MiB |
| `--to 1.5` (copy) | 3.5 s | 0.33 | 20 MiB |
| 1.5 → 1.6 (copy) | 3.0 s | 0.39 | 20 MiB |
| to zstd 3 (recode) | 13 s | 0.09 | 76 MiB |
| to `delta_sparse` (recode) | 35 s | 0.03 | 75 MiB |
| for scale: `cp` | 0.24 s | 4.8 | 3 MiB |
| for scale: `dd conv=fdatasync` | 1.5–2.7 s | 0.4–0.8 | – |

A copy verifies the input and reads the output back; its CPU time alone is 1.5 s, so a faster disk would
not bring it to 1 GB/s. Recoding needs more than the goal of 64 MiB.

## 9. Gates

| Gate | Result |
|---|---|
| B1 existing modes | **inconclusive**: one row (section 2); all others pass |
| B2 `delta_sparse` | wide idle decoding passes; with LZ4 nowhere more than 0.4% larger. Uncompressed, a few profiles are larger by at most 0.005%, against "no profile larger". Only the 680-column figure of the prototype was available to compare. |
| B3 file size | pass |
| B4 open time | **inconclusive**: the 10,000-column row; all others pass |
| B5 conversion | **fail**: copying 0.33–0.40 GB/s; recoding 75–76 MiB. Memory of a copy passes. |
| B6 zstd | measured (section 4) |

## 10. Published statements

| Statement | Measured |
|---|---|
| [INTEROPERABILITY](../docs/INTEROPERABILITY.md#compression): zstd 1/3/6/9 size +1/−5/−17/−19%, write 3.4/2.5/1.4/1.1× | confirmed |
| the same table: read 0.75–0.76× | 0.81–0.89× here: zstd is less slow to read |
| CHANGELOG: zstd level 6 "about 17 % smaller than with the default" | holds for the synthetic profiles only; recordings: median 5%, range 4–17% |
| INTEROPERABILITY: on wide recordings, LZ4 level 6 is about 27% smaller than 1–5 "for 50 to 70 % more time to write" | **not confirmed for the time**: the writer alone takes 4.6 to 6.7 times as long as at level 5 (680, 428 and 114 columns). Size: 27% on 680 columns, 15% and 18% on the others. |
| the same paragraph: levels 1–5 within 4%, 7–9 less than 1% smaller than 6 | confirmed |
| API_OVERVIEW: the `delta_sparse` dictionary takes up to about 12 MiB | not contradicted; the worst case was not built |

## 11. Commands

Section 2, on an idle machine:

```bash
python3 benchmark/gates.py
```

Sections 3–8 were measured with temporary scripts that are not part of the repository.
