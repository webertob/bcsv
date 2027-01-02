# Changelog

All notable changes to BCSV are documented in this file.

Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
This project uses [Semantic Versioning](https://semver.org/).

> **Maintenance:** This changelog is maintained manually. When tagging a release,
> update this file with the changes since the last tag.

---

## [Unreleased]

### Added

- **`bcsv::AsyncWriter`** (C++ and `pybcsv.AsyncWriter`): a `Writer` whose row
  encoding, compression and file I/O run on one worker thread over a bounded
  queue. `writeRow()` blocks only when the queue is full (`tryWriteRow()` refuses
  instead); `flush()` waits for durability and `flushAsync()` enqueues; worker
  errors are sticky; `queueRows = 0` is a synchronous pass-through. Files are
  byte-identical to `Writer`. Opt-in at compile time with
  `BCSV_ENABLE_ASYNC_WRITER` ([ADR-0017](docs/adr/0017-async-writer.md)).
- **Column-projected decode of `delta` files**: `Reader::setDecodeMask()` and
  `RowCodecDelta002::setDecodeMask()` skip unselected columns while decoding;
  pybcsv `read_to_arrow(columns=...)` and `read_dataframe(columns=...)` use it.
  No format change and no I/O reduction; other row codecs decode all columns
  ([ADR-0018](docs/adr/0018-column-projected-decode.md)).
- **Four command-line tools** ([CLI_TOOLS.md](src/tools/CLI_TOOLS.md)):
  - `bcsvGrep` searches the rows or the metadata of many files, with the flags and exit codes of grep;
  - `bcsvSed` changes metadata or rows, in place or to standard output;
  - `bcsvPatch` applies a patch, or undoes it;
  - `bcsvMerge` combines the changes that two files made to a common base.
- **`bcsvCompare --diff`** shows the rows and metadata that differ, also inserted and
  deleted rows, as text or JSON, or writes a patch. A patch is a BCSV file
  ([PATCH_FORMAT.md](docs/PATCH_FORMAT.md), [ADR-0020](docs/adr/0020-diff-patch-merge.md)).
- **git**: `bcsvCompare --git` and `bcsvMerge --git` as diff and merge drivers.
- **Pipes**: `Reader::open(std::istream&)` and `Writer::open(std::ostream&)` for streams that
  cannot seek ([ADR-0019](docs/adr/0019-pipes.md)). All tools but `bcsvRepair` take `-` for
  standard input and output.
- **Expressions** of the sampler, in all languages: column names without `X[0][...]`
  (`voltage > 12`), texts in single quotes, `contains()`, `starts_with()`, `ends_with()`,
  `glob()`. C++ and the tools: `$parameters` (`--param`).
- `bcsvSampler`, `bcsvGenerator` and `bcsvCast`: `--creation-time`, for the same bytes every time.
- `bcsvHead -5` and `bcsvTail -5`, as for head and tail; `-o` in all tools that write one file.

### Changed

- `bcsvHead` stops after the last row that it shows; it read one more.
- An expression that is not valid is reported with its position also if a type does not fit.
- Expressions: a number that is compared with a column of 32, 16 or 8 bit floats is rounded like its
  values, so that `gain == 0.1` finds 0.1. `12 < x < 13`, which was always true, is an error.
- Conversions in place keep the owner and read-only permissions of the file, and rewrite the file that a
  link points to. On Linux they refuse a file on a local disk that another program is writing.

### Fixed

- Expressions: uint64 values from 2^63 on were compared as negative numbers.
- Expressions: a bool with an unsigned column (`flag == count`, `count + flag`) gave wrong results.
- `csv2bcsv -f x x` destroyed its input.
- Tools: a value like `[a]` of an option that can be repeated was taken for a list.

---

## [1.6.0] - 2027-01-01

A new file format, typed metadata, a row codec for wide files, zstd, small
floats, and conversion between 1.6 and 1.5. How to upgrade, and which program
reads which file: [docs/MIGRATION_1.6.md](docs/MIGRATION_1.6.md). The format:
[docs/FORMAT.md](docs/FORMAT.md).

### Breaking changes

- **Files.** Everything that 1.6 writes starts with `BCS1`, with or without new
  features, and no 1.5 program reads it. 1.5.27 and later 1.5 releases name the
  version of such a file; older ones say "Invalid magic number". 1.6 reads the
  files of release 1.2 and later. For 1.5 readers convert with
  `bcsvConvert --to 1.5`; writers cannot write 1.5.
- **C#/Unity: a row that cannot be read throws.** `ReadNext()`, `ReadBatch()` and
  `foreach` on `BcsvReader`, `BcsvSampler` and `BcsvCsvReader` throw
  `BcsvException`, where they ended like the end of the file. Sequential reading
  of that file is then over. Calls on a disposed reader or sampler throw too.
- **C#/Unity: rows of readers are read-only.** Setters and `Clear()` on
  `reader.Row` throw `InvalidOperationException`. A value set there reappeared in
  later rows.
- **`.meta.json` companions are gone.** Metadata lives in the BCSV file.
  `pybcsv.read_metadata_json`, `metadata_json_path`, the arguments
  `metadata2json`, `bcsv_hash` and `json2metadata`, and C#/Unity
  `BcsvMetadata.ReadCompanion`, `CompanionSuffix` and `CompanionPath` are
  removed. Import old companions with `bcsv-import-companion` (`--dry-run` shows
  what would happen; a companion with keys of its own is refused).
- **`Writer::open()` refuses flags that no file can have**, before it touches an
  existing file (1.5 ignored unknown bits).
- **Layouts accept only known column types.** `ColumnType` has three new values:
  a `switch` over it, or a C++ row visitor that names each type, needs cases for
  them.
- **C++ API:** removed and renamed symbols, listed with their replacements in the
  [migration guide](docs/MIGRATION_1.6.md#c).

### Added

- **Metadata** in the header and footer of a file: typed key/value pairs, column
  attributes such as `unit` and `description`, and provenance. In C++, C, Python,
  C#, Unity and the tools ([overview](docs/API_OVERVIEW.md#metadata)).
- **`delta_sparse` row codec** (flag `DELTA_SPARSE`): a column that does not
  change costs nothing in a row, and a string that comes again in a packet is a
  short reference. For files with many columns of which most rarely change.
  `delta` stays the default.
- **zstd packets** (`BATCH_COMPRESS | ZSTD_COMPRESS`, `packet_zstd_batch`): at
  level 6, files smaller than with the default (17 % on synthetic data, 5 % in the
  median on recordings) and faster to write, but slower to read
  ([levels](docs/INTEROPERABILITY.md#compression)). LZ4 stays the default. zstd is
  bundled; `BCSV_ENABLE_ZSTD=OFF` leaves it out. The C library, the Python
  extension and each tool grow by about 0.7 MB.
- **Column types `FLOAT16`, `FLOAT8_E4M3`, `FLOAT8_E5M2`**
  ([how each language handles them](docs/API_OVERVIEW.md#small-floats)).
- **Converting files:** `convertFile()`, `bcsv_convert_file()`,
  `pybcsv.convert_file()`, `BcsvFile.Convert` and the tool `bcsvConvert` write a
  file again with other codecs or metadata, as 1.6 or as a file that every 1.5
  program reads. A file that is replaced keeps its permissions. Given metadata is
  merged into that of the input; `drop_metadata` leaves the input's out.
  Without new codecs the data is copied, checked on a second thread
  ([speed](benchmark/BENCHMARK_REPORT_1.6.0.md#8-conversion)).
- **Header checksum** and **compressed column names and types**. A damaged header
  is now an error; up to 1.5 a flipped bit in a column type gave wrong values.
  A file grows by 4 bytes unless the compressed names save more.
  `bcsvRepair --ignore-header-checksum` recovers the rows.
- **Release 1.2 files** are read.
- **C API:** `bcsv_writer_create_ex()` (row codec by name), metadata, creation
  time, `bcsv_reader_has_footer()`, `bcsv_convert_file()`,
  `bcsv_csv_reader_parse_error_count()`, getters and setters for small floats.
- **pybcsv:** `metadata=` and `column_metadata=`, `has_footer()`,
  `set_footer_metadata()`, `write_from_arrow(null_policy=)`,
  `bcsv_to_parquet(restore_nulls=True)`, `read_to_arrow(dictionary=True)`,
  `CsvReader.parse_error_count()`, `import_companion()`.
- **Creation time** can be set for files that must be equal byte for byte (0 =
  unknown): `creation_time=` of the Python functions that write or convert a file,
  `--creation-time` of `csv2bcsv`, `parquet2bcsv` and `bcsvConvert`, the field
  `creation_time` of the conversion options (C#, Unity: `CreationTime`) and
  `BcsvColumns.WriteColumns(creationTime:)`.
- **C#/Unity:** `BcsvMetadata`, `HasFooter`, `CreationTime`, `ParseErrorCount`,
  `BcsvRecorder.Metadata`; NuGet `BcsvLayout` has `RowDataSize`,
  `ColumnCountByType()` and the `GetColumn…` aliases of Unity.
- **Tools:** `bcsvHeader -v` and `-m`, `csv2bcsv --metadata`,
  `bcsvCompare --metadata`; `bcsvValidate` shows metadata; `bcsvCast`,
  `bcsvSampler` and `bcsvRepair` keep it.

### Changed

- **`parquet_to_bcsv()` and `bcsv_to_parquet()`** keep the key/value metadata of
  the Parquet file in the BCSV file and write it back byte for byte. A source
  with a key that starts with `bcsv.` or is not UTF-8 is refused.
- **`write_from_arrow(table, filename)`**: the table comes first. The old order
  works and raises a `DeprecationWarning`.
- **`float16` stays `FLOAT16`** from Parquet, pandas and Arrow (was `FLOAT` or
  `DOUBLE`).
- **One CSV cell parser** for `CsvReader` and `csv2bcsv`. Some cells now give
  another value, column type or error
  ([table](docs/MIGRATION_1.6.md#csv-input)). `parseErrorCount()` also counts
  skipped lines.
- **`bcsvCast`** without a SPEC leaves a `FLOAT` column `FLOAT` where the integer
  type would be larger.
- **`Reader::open()`** reads and checks the footer; `hasFooter()` tells the result.
- **Faster:** `CsvWriter` writes text columns faster (same output), and reading
  the rows of packet files is faster.
- `FileCodecPacketLZ4Batch001` is now `FileCodecPacketBatch001`; the old name is
  an alias.

### Fixed

- Everything under [1.5.28](#1528---2027-01-01) is fixed in 1.6.0 too.
- A footer of more than 4 GiB made an unreadable file; `close()` fails now.
- **Python:** `read_columns()`, `read_to_arrow()`, `read_dataframe()` and
  `read_polars()` say why a file cannot be opened.

---

## [1.5.28] - 2027-01-01

Fixes for defects found while 1.6.0 was developed. No change of the file format;
the API stays compatible.

### Fixed

- **Interrupted files are read without an error.** A file whose writer never reached
  `close()` has no footer and may end inside a packet or row. Every reader (C++, C,
  Python, C#, Unity) and every reading tool now opens it, delivers its complete rows
  and ends normally. Before, a row loop raised at the cut packet,
  `read_columns()`, `read_dataframe()` and the other bulk readers returned nothing,
  a file cut in its first packet did not open, and `ReaderDirectAccess::open()`,
  `bcsv_reader_open()` and C#'s `Open()` refused a file without a footer;
  `bcsv_reader_open_ex(..., false)` and `TryOpen(path, rebuildFooter: false)`
  refused a stream-mode file that `Open()` read.
  `rowCount()` and `read(index)` include the complete rows of a cut
  `packet`/`packet_lz4` packet. This applies to a file that simply ends, or has zero
  bytes behind its last complete packet or row.
- **Damage is an error:** a packet, row or footer that is all there but
  does not match its checksum or is malformed. New errors: a damaged footer (a row
  loop ignored it), a wrong row length in a stream file with valid rows behind it (it
  looked like the end), pybcsv `count_rows()` on a damaged file without a valid
  footer (it counted the rows before the damage), and Unity's `BcsvPlayer`, which plays no damaged recording.
  Also zero bytes where the end marker of a packet should be (`packet` and
  `packet_lz4` without zero-order hold): the row in front of them can hold wrong
  values, and the checksum behind the marker is never reached.
  Also a missing or doubled packet, and a footer that says more rows than the packets
  hold: `readNext()` delivered the other rows without an error, and `read(index)`
  could return a row of the wrong packet. (A footer that says
  fewer, as `bcsvRepair` up to 1.5.24 could write it, is still read.) And a damaged
  repeat in a zero-order-hold stream file: a changed byte could drop rows.
- **Malformed rows and packets are an error**, also if the checksum is right: a row
  with bytes left over, the first row of a packet that leaves cells unchanged (they
  kept a value of the packet before), and a batch packet without its end marker (all
  packets behind it were dropped without an error, or `readNext()` threw the same
  exception forever). This also finds many damaged column types in the header of a
  1.5 file, which has no checksum; they gave wrong values.
- **Tools:** the reading tools print one line on stderr for an interrupted file;
  `bcsvValidate` reports it as before.
- **`bcsvRepair --in-place`** without `--backup` refuses a repair that drops rows,
  or that cannot tell whether it does: exit code 1, the file is not touched. With
  one damaged bit in the file header it replaced an intact file by an empty one
  and reported success. A crashed file is repaired in place as before,
  also if its last batch packet is cut. Only if no row is left, or if
  a compressed flat file ends with zero bytes right behind a row, does it now need
  `--backup` or `-o`.
- **`bcsvRepair`:** `rows_discarded` is no longer 0 for a stream file in which a
  damaged row length hides complete rows, and no longer unknown for a file
  that ends with zero bytes.
- **`bcsvRepair`** keeps the rows that the readers deliver from an interrupted
  `packet`/`packet_lz4` file with zero bytes at its end. It dropped all rows of the
  last packet if zeros had replaced its end marker or checksum, and could keep a row
  that cannot be decoded, and the zeros behind it as rows; the repaired file then
  raised an error when it was read.
- **Tools, damaged files:** `bcsvValidate` passed a damaged packet in a file with a
  footer; it now reads every row, also without `--deep`, and so takes longer.
  `bcsvTail` only warned about rows that it could not read and exited with 0.
  `bcsvCompare` called files identical if the last packet checksum of the second one
  was wrong. `bcsvSampler` left an output behind that looked complete.
- **`bcsvSampler -f`, `bcsv2csv`** refuse to write over their input; they destroyed it.
- **`csv2bcsv`, `bcsvCast`:** files get the usual permissions, and a file that is
  replaced keeps its own. They were readable by their owner only (mode 0600).
- **`--json`** output is valid JSON also for names with control characters, and for
  text that is not UTF-8 (U+FFFD in place of each wrong byte).
- **Files with a VOID column:** `bcsvHead`, `bcsvTail` and `bcsv2csv` print an empty
  string for it, and `bcsvCast` and `bcsvSampler` copy it. They stopped with an error.
- **Sampler (C++, C, Python, C#, Unity):** setting an expression on a `Sampler`
  that has delivered rows discards the current row. It could go on returning the
  row, or the columns, of the previous selection. `sourceRowPos()` is 0 and
  Python's `row()` raises until the next row is read; an expression that does not
  compile is removed.
- **C#/Unity Sampler:** when `Next()` returns false because of an error, the
  `ErrorMessage` of the sampler's `Reader` says why; it is empty at the end of the
  data. A `BcsvRow` that is kept while an expression is set throws
  `ObjectDisposedException` (it could read freed memory).
- **pybcsv, Parquet to BCSV:** a null struct became 0 without an error, with every
  `null_policy`, if its field was declared not nullable, and a null fixed-size list
  ended with `ArrowIndexError`. Both are now nulls of each of their columns and follow
  `null_policy`.
- **pybcsv `read_arrow_batch()`,** and so `iter_arrow_batches()` and
  `bcsv_to_parquet()`, reserved memory for a whole batch (512,000 rows by default)
  also if the file had fewer: more than 12 GB for 20,000 columns and 2 rows.
- **C#/Unity `BcsvLayout`:** on the layout of an open reader, `RemoveColumn()` and
  `Clear()` did nothing without an error. They now throw `BcsvException`, as
  `AddColumn()` and `SetColumnType()` do; to change the columns, change a `Clone()`.
- **C#/Unity strings:** a string with a NUL inside moved the values of all following
  rows of its column, without an error, in `BcsvColumns.ReadColumns()` and
  `BcsvReader.ReadBatch()`; every row now has its own value, cut at its first NUL as
  `GetString()` gives it. In Unity, `GetString()` of a string that is not UTF-8 ended
  with `ExecutionEngineException`; it reads with U+FFFD, as in the NuGet package.
- **`csv2bcsv --benchmark --json`:** `compression_ratio` was a huge number if the
  output was larger than the input.
- **Writer:** an `open()` that is refused (column names too long, a codec this
  build lacks) leaves an existing file as it is, creates neither file nor
  directory, and can be repeated.
- **`ReaderDirectAccess::read()`** refuses a row of length 0 in a file that is not
  zero-order-hold, as `readNext()` does (it returned the row before). For a row that
  cannot be decoded it returns false also if the packet is already loaded (it threw).
- **`Row::get(index, value)`** into an integer returns false for a floating-point
  cell that is NaN, infinite or out of range (undefined behaviour before).
- **Rows without data:** files whose columns are all VOID can be read, and
  `ReaderDirectAccess::read()` works on files without columns. No undefined
  behaviour for layouts without columns.
- **`bcsvRepair`** checks every packet. Without `--deep` it reported "no damage" for a
  damaged batch packet in the middle of a file, and wrote a wrong row count if one was
  missing or doubled. `--deep` has no effect any more.
- **`bcsvRepair`** drops a `packet`/`packet_lz4` packet with a damaged row length. It
  took the packet for one cut by the end of the file and kept rows with wrong values,
  with a new, valid checksum.
- **`bcsvRepair`** writes no packet index into a file with `NO_FILE_INDEX`.
- **`bcsvCompare`** opens stream-mode files.
- **`bcsvValidate --compare`, `bcsvCompare`:** NaN equals NaN, and an infinity
  equals itself also with `--tolerance`.
- **`bcsvValidate`** prints creation times after 2262 correctly.
- **`bcsvGenerator`, `bcsvSampler`** fail when the output cannot be opened, also if
  there is no row to write.
- **`csv2bcsv`, `bcsvCast`:** values just above the 64-bit range that are stored as
  the maximum are counted as clamped, so `--strict` stops at them.
- **`CsvReader`:** an integer just below the INT64 range is a parse error (it was
  stored as the minimum).
- **Builds with `BCSV_ENABLE_BATCH_CODEC=OFF`:** `Writer::open()` without flags and
  the tools without `--file-codec` failed; they now write `packet_lz4`.
- **C API, C#, Unity:** a column type or sampler mode out of range is refused
  (column type 256 became BOOL). In C# and Unity, `AddColumn()` and
  `SetColumnType()` throw `BcsvException` when the library refuses the column.
- **`bcsv_c_api.h` in C++:** the enums have the underlying type `int`. An invalid value
  was undefined behaviour before the library could refuse it. No change for C or the ABI.
- **pybcsv without PyArrow** (as on Windows ARM64): `read_dataframe()` raised a
  pandas deprecation warning.
- **Windows (MSVC):** code with an empty `LayoutStatic<>` compiles with warnings as errors
  (C4702), and static layouts with a few hundred numeric and BOOL columns compile (C1202 in
  `Reader` and in row and codec copies). With hundreds of STRING columns MSVC 19.44 still
  reports C1202; 19.52 compiles them.

---

## [1.5.27] - 2026-12-30

Fixes for silent data corruption and silent data loss. No change of the file
format; the API stays compatible.

### Read before upgrading

Calls that stored or returned wrong data without an error now report an error:

- **pybcsv, writing:** a value that an integer or BOOL column cannot hold
  unchanged (300 or 1.5 into INT8, -1 into an unsigned column, NaN, an Arrow or
  Polars null, `"no"` or 2 into BOOL) raises instead of being wrapped, truncated
  or turned into `True`. A finite value beyond the FLOAT range raises instead of
  becoming inf, and text that is only partly a number (`"2.5abc"`, `"1,5"`) is
  refused. Integral floats such as 3.0 and in-range numpy integers are stored as
  before.
- **Reading a damaged file:** after a row that cannot be read, further rows are
  no longer delivered with wrong values; the reader reports an error until the
  next packet starts. In pybcsv every read path raises where it looked like the
  end of the data.
- **`read(index)` followed by `readNext()`:** returns false with an error message
  (before: a silent end, or rows from the middle of a packet). Reopen the file
  or keep reading by index.
- **A writer whose row failed** refuses further rows until `flush()`; in stream
  mode, close it.
- **`bcsvValidate`** exits with 1 for a packet file without a footer (also one
  that is still being written) and for a stream file that ends inside a row.

### Fixed

- **pybcsv `from_csv()`:** STRING columns keep the text of the file: `"NA"`,
  `"null"`, `"None"` stay text (they became empty strings), a STRING hint keeps
  `"007"` and `"1.50"`, and a large file no longer stores `"7"` in some rows and
  `"007"` in others. INT64/UINT64 columns with a blank cell keep integers above
  2^53. This applies to a regular file read with at most `sep`, `delimiter`,
  `quotechar`, `encoding`, `encoding_errors` or `compression`; a call with any
  other `read_csv` option behaves as in 1.5.26.
- **pybcsv:** `Reader.row_value()`, `row_dict()` and `Sampler.row()` raise while
  there is no current row (they returned zeros). `CsvReader` warns once per file
  when it reads an unparsable cell as 0 or False.
- **Sampler:** with an expression that looks ahead (`X[1][0]`) and no selection,
  `row()` returned the newest row instead of the current one, so the filtered
  output held wrong rows; `sourceRowPos()` and EXPAND mode were wrong too, and
  a mode set after the expression had no effect.
- **Newer files are refused before anything is parsed**, with a message naming
  the file's version, by every reader, binding and tool; a 1.6 file is left
  untouched by `bcsvRepair`. Files of releases 1.0 to 1.2 are reported as not
  supported (some of them opened with a wrong layout and no rows).
- **C#/Unity:** using a row, a borrowed layout or a sampler after the object it
  came from was disposed throws `ObjectDisposedException` instead of reading
  freed native memory.
- **Writer:** any failure while a row is written poisons the writer; a failure
  of the background thread of the batch codec is reported until the file is
  closed (before, `close()` could succeed for a broken file); undefined flag bits
  are no longer written to the header.
- **Reader:** the index of a `NO_FILE_INDEX` file is built without disturbing the
  background thread (it could cause wrong errors, crashes or unbounded memory
  use); `rebuildFooter` on a stream-mode file reports the row count (it now
  reads the whole file to count them).
- **C API:** `bcsv_reader_read_columns()` and `bcsv_sampler_next()` say why they
  stopped short.
- **C API, C#, Unity:** a plain open of a stream-mode file works; it failed with
  "FileFooter missing or invalid" unless the footer rebuild was asked for.
  Opening such a file reads it once to count the rows, so the time grows with
  its size.

### Known limitation

- The `packet` and `packet_lz4` file codecs check a packet at its end, so
  sequential reading can deliver wrong rows of a damaged packet before the
  error. The default batch codec and direct access check first.

### Added

- **Windows ARM64** wheel and NuGet native library (issue #10). PyArrow has no
  Windows ARM64 wheel, so the Arrow and Parquet functions are not available
  there.

---

## [1.5.26] - 2026-12-29

Final 1.5.x hardening release from the pre-1.6.0 review (security, memory safety,
wire compatibility, tests, benchmark harness, documentation, build/release).

### Security & memory safety

- **Sampler VM hardened** against malformed/out-of-range expressions: whole-row
  and wildcard references cannot compile into unbalanced bytecode; every program
  is verified once (opcodes, operands, jump targets, string constants, stack
  depth) before the VM runs it without per-instruction checks;
  `INT64_MIN / -1`, `% -1`, and `-INT64_MIN` follow the configured error policy
  instead of UB/SIGFPE; parser depth/row-offset/column-index limits added.
- **Column-name index** conflict resolution takes linear instead of quadratic
  time in the number of duplicates (16,000 equal names: milliseconds instead of
  19 s), resolves duplicate suffixes correctly (`a`, `a.1` … `a.19`), handles
  suffix overflow safely, and caps generated names at `MAX_STRING_LENGTH`. `Layout::setColumns` rejects
  more than `MAX_COLUMN_COUNT` columns instead of looping on `uint16_t`.
- **Row/RowStatic safety**: `set()` checks the length of a string before it
  changes the cell; a string that a visitor made too long is cut to
  `MAX_STRING_LENGTH` before `std::length_error` is thrown, so the row stays
  serializable; static rows enforce the same limit, and span/visit index checks
  are overflow-safe. Delta002 pessimistic sizing clamps
  oversized strings.
- **CSV parsing**: integer/float cells must be fully consumed (`12abc` is a
  parse error, not `12`); invalid bool tokens count as parse errors; record
  length is capped at `MAX_ROW_LENGTH`. Whole-valued decimal spellings such as
  `1.0` (`1,0` with a decimal comma) remain accepted for integer columns.
- **C API boundary**: all error paths set the error channel (`bcsv_last_error`
  no longer empty after failed opens/reads); null handles/strings/buffers are
  rejected instead of crashing; scalar/array setters validate index/type
  unconditionally (independent of `RANGE_CHECKING`); `bcsv_layout_assign` is
  self-assignment safe; `bcsv_reader_layout` matches its NULL-when-closed
  contract. `bcsv_reader_next` and `bcsv_sampler_next` clear the error channel at
  the end of the data, so a loop can tell the end from a failure. Out-of-range
  compression levels and block sizes are still clamped, not rejected (a negative
  block size now gives 64 KB packets instead of 1 GB). The
  array functions (`bcsv_row_get_*_array`, `bcsv_row_set_*_array`) check `count`
  before they build a view of the buffer.
- **Malformed-file hardening**: `FileHeader` static-layout reads now enforce
  `MAX_PACKET_SIZE` and cumulative name limits; names longer than `uint16_t`
  are rejected instead of corrupting headers; batch-LZ4 decompression validates
  compressed/remaining-file/expansion bounds before allocation and rejects
  decompression bombs; footer index invariants and direct-access cache reserves
  are bounded; payload/header VLE errors are no longer swallowed.

### Wire format, codecs & recovery

- **`bcsvRepair`** no longer truncates valid stream files when a row crosses the
  1 MiB buffer boundary; refuses batch-LZ4 files in builds with
  `BCSV_ENABLE_BATCH_CODEC=OFF`; rejects future-major/minor files via the shared
  version gate; rejects `-o` aliasing the input file; verifies exact copy/hash
  byte counts.
- **`bcsvRepair` no longer reports success for an incomplete result**: output is
  checked after the close, a failed `-o` removes the partial file, and a failed
  `--in-place` leaves the file as it was.
- **`bcsvRepair --in-place` refuses to drop rows that are still readable by index**
  through a valid footer, unless `--backup` is given. `--backup` no longer
  overwrites an existing `.bak`; it uses `.bak.1`, `.bak.2`, ...
- **`bcsvRepair` loss figures**: `rows_discarded` and `recovery_pct` are measured
  against a valid footer, and are `null` in JSON ("unknown" in text) when they
  cannot be known.
- **`bcsvRepair` and zero bytes**: zero fill left by a crash is no longer counted
  as rows. In zero-order-hold files, where it looks like repeated rows, a long
  run gives a warning.
- **`bcsvRepair` on stream-mode zero-order-hold files** no longer cuts a valid
  file inside a constant run longer than 64 K rows at a 1 MiB buffer boundary.
- **`CsvWriter::close()` throws when output was lost** (full disk), like
  `Writer::close()`. `bcsv2csv`, `bcsvHead` and `bcsvTail` now exit 1 in that
  case; `bcsv2csv` used to exit 0 and leave a truncated CSV file.
- **Per-row LZ4** accepts incompressible rows up to `MAX_ROW_LENGTH` using the
  LZ4 compressed bound instead of rejecting valid files; packet/stream/scan and
  repair paths agree.
- **`NO_FILE_INDEX` direct access**: such files open as before, and `read(index)`
  now works: the first indexed read builds the packet index by walking the
  packets once (`rebuildFooter=true` builds it while opening). Before, every
  indexed read failed. A file whose packets do not hold the rows that the footer
  states is refused with an error. This also applies to the C API and the C#,
  Unity and Python readers.
- Footer checks accept the empty packets that repeated `flush()` calls write at
  any position in a file.
- `Writer::open` clamps the compression level once and uses the same value for
  the header and codec selection (fixes unreadable files at level ≥256);
  block-size overflow is clamped safely. Packet index offsets use checked
  64-bit values on 32-bit targets.
- Sequential reading rejects a ZoH repeat on the first row of any packet and
  batch payloads require exact terminator/payload consumption.

### Performance

Compared with 1.5.25; see `benchmark/BENCHMARK_REPORT_1.5.26.md`.

- Files from the default writer read 2 % faster in the median and up to 31 % faster
  with many strings: the Delta decoder no longer keeps a second copy of every string.
- Writing with the Delta codec takes 5–6 % less time (static layouts up to 25 % less).
- `CsvReader` takes 42 % less time (median of 15 profiles; 35–63 %): it reads the
  file in chunks instead of one character at a time.
- Sampler expressions take 9–14 % less time.
- Other modes are unchanged within the measurement error, and files have the same size.
- Speed depends less on the surrounding program: small functions on the hot paths
  (row copy, bit fields, decoded strings, sampler stack) are now always compiled the
  same way. GCC used to inline them in some programs and not in others, which cost up
  to 21 %.

### Fixed (CLI, bindings, packaging, build)

- **CLI**: `bcsvTail` exits nonzero when the input cannot be opened; all tools
  return documented exit code 2 on argument/parse errors; `bcsv2csv` shape
  errors exit 2 and `--json` help matches stderr output; `bcsvGenerator` uses
  shared codec defaults; CLI option docs updated.
- **C#/Unity/Python docs and behavior**: NuGet README examples compile against
  the actual wrapper API; Unity/Python/C++ docs corrected for compression
  defaults, NaN policy, sampler API, thread-local buffers, version handling,
  and row-position semantics. `read_dataframe` honors `optimize_dtypes=False`
  with pyarrow installed, and returns the requested column order without pyarrow
  too; `parquet_to_bcsv` uses the
  canonical 8192 KB packet default; type stubs updated.
- **Build/package**: installed CMake package now works (`bcsv::` namespace,
  `find_dependency(Threads)`, system-LZ4 config, version file; the old
  un-namespaced target names remain as aliases, and `bcsv::bcsv` /
  `bcsv::bcsv_c_api` also exist with `add_subdirectory()`); NuGet builds
  `osx-x64` as x86_64 on an Intel runner, tests both macOS architectures, and builds Linux natives
  on manylinux_2_28 with static C++ runtime; PyPI/NuGet/include-zip/Unity carry
  complete third-party license notices; `update_version.sh` updates the README
  version banner and badge; `ninja-release-min` preset fixed; LZ4 private xxHash is
  namespaced and BCSV includes xxHash 0.8.3 explicitly; system LZ4 floor raised
  to 1.9.4 (CVE-2021-3520).
- **CI/release integrity**: Unity test action pinned by commit SHA; UPM branch
  requires matching-commit artifacts and has `actions: read`; all GitHub
  Actions are SHA-pinned (checked by new `scripts/check_action_pins.py`); CMake
  3.20.6 tarball SHA-256 verified; wheel selection
  now lives only in `python/pyproject.toml` (musllinux x86_64/aarch64 wheels are
  still built);
  cibuildwheel macOS x86_64 test matrix added; Unity Windows x86 plugin metadata
  disabled for the x64-only DLL.
- **Install and cross builds**: `install.sh --uninstall` removes every recorded
  file, finds installations made by older versions of the script, and no longer
  touches shared directories. C++20 module scanning is off for BCSV's own targets
  (fewer build steps with CMake >= 3.28 and Ninja; Clang builds no longer need
  `clang-scan-deps`). C API tests and examples honour
  `CMAKE_CROSSCOMPILING_EMULATOR`. Using the headers without CMake: the required
  `BCSV_HAS_BATCH_CODEC=1` is now documented.
- **MSVC 19.52** (toolset 14.52): works around an optimizer defect in Release
  builds. Reading a bit of a fixed-size `bcsv::Bitset` through `b[i]` right after
  filling it and clearing that bit could give `true`. `Row`, the codecs and the C
  API were not affected.
- **Release checks**: `check_versions.py` warns about untracked files that tracked
  files refer to; `check-unity-package.sh` rejects plugin sidecars in importer
  format version 3; the new CTest `pytest_installed_package` builds a separate
  project against the installed package and tests `install.sh --uninstall`.
- **C#/Unity lifecycle**: `BcsvWriter.Close()`, `BcsvCsvWriter.Close()` and
  `BcsvColumns.WriteColumns` throw when the file could not be finished (full
  disk) and `BcsvRecorder` logs an error; `Dispose()` stays silent. Failed opens
  always say why, and `ErrorMessage` also names the reason when `ReadNext()` stops
  at a corrupt row. `Layout` follows a reopened file.
- **Windows tests**: `RepairFooterMatchesSequentialAndDryRun` failed on every
  Windows run because `cmd /c` stripped the quotes of its command line.
- **Unity**: the native plugin now loads in Unity 2021.3 and 2022.3. The plugin
  import settings used a format that only Unity 6 reads, so older editors never
  enabled the plugin and every call failed with `DllNotFoundException` (verified
  with 2022.3 and 6000.0/6000.3/6000.4).
- **Benchmark harness**: only writing/encoding and reading/decoding are timed; row
  generation and validation moved out of the timers. "BCSV Default" measures the
  library default writer; "BCSV Flexible Dense" is the Flat row codec. All modes write
  the same rows. Results record codec, packet size, level and harness revision, and
  the tools refuse to compare results that differ in them, including all results from
  1.5.25 and earlier. Regressions are medians of per-profile ratios with the noise
  shown separately; error rows and failed lanes give a nonzero exit code.
- **New `benchmark/compare_versions.py`** measures several library versions with the
  same harness, interleaved, with the baseline measured twice as a control.
- **Benchmark options changed**: `--scenario` defaults to `baseline`, `--pin` to two
  physical cores; `--codec=flat|primary|both`, `--storage=both` (macro) and
  `--bcsv-compression-level` are gone; unknown options are rejected.
- **Documentation**: corrected versioning/`VERSION.txt` single-source-of-truth
  guidance, header-only prerequisites, compile-valid examples, test/profile
  counts, CMake options, architecture/writer defaults, ADR-0002 superseded
  status, stale 1.6 planning conflicts, and Python/C#/Unity README drift.

### Added

- **Python 3.14 wheels.** `pybcsv` on PyPI stopped at cp313 because the
  wheel pipeline pins `cibuildwheel` and its `build` list is an explicit
  allow-list that was never widened when 3.14 shipped. cp314 wheels now
  build for all matrix platforms (Linux x86_64/aarch64, Windows AMD64,
  macOS x86_64/arm64). Free-threaded `cp314t` is deliberately excluded:
  the extension does not carry nanobind's free-threaded marker yet, so
  CPython 3.14 free-threaded would refuse to import it.
- **cibuildwheel now actually tests the wheels it builds.** The container
  test step pointed at `{project}/tests` — the repo-root CLI integration
  suite, which skips wholesale when no build tree is present, vacuously
  green for every wheel, on every Python. It now runs the pybcsv binding
  suite (`{package}/tests`, ~370 tests + subtests) against each freshly
  installed wheel, every Python and platform. Three wheel-test fixtures
  assumed an unprivileged caller (`Writer::open` creates parent dirs on
  every platform, so the old "invalid path" cases succeed as root — the
  uid inside manylinux/musllinux containers); they now use a `/proc` path
  that even root cannot create, and `test_permission_denied` skips when euid
  is 0. Verified green in-container: cp311/cp313/cp314 (manylinux) and
  cp314 (musllinux).

### Changed

- **CMake minimum lowered 3.28 → 3.20.** The old floor came in with a CI
  image, not with a feature that needed it — a Debian bookworm user on stock
  CMake 3.25.1 had to disable the version check to build. Nothing in the tree
  needs more than 3.20: the `SYSTEM` keyword on `target_include_directories`
  (the only construct suspected of being newer) is in the documented v3.20
  signature and was verified accepted, without a version guard, on the
  official CMake 3.20.6 binary — in both `src/tools/CMakeLists.txt` and `python/CMakeLists.txt`. `python/CMakeLists.txt`'s own floor rose
  3.15 → 3.19, the real bound being `execute_process(COMMAND_ERROR_IS_FATAL)`
  in its nanobind probe (wheel builds never see it: scikit-build-core injects
  a current CMake). The compiler floor (GCC 13+) is unaffected and separate: a
  CMake-3.20-era distro build is expected to use a modern toolchain, and distro
  pairings below it (e.g. bookworm's GCC 12) fail on C++20 library features
  that arrived with GCC 13. Policy defaults are capped at 3.28
  (`VERSION 3.20...3.28`), so configure behaviour on current CI is
  bit-for-bit unchanged. `cmake --preset` additionally requires CMake ≥ 3.21
  (presets schema v3) — plain `cmake -S . -B build` works on the floor. Guarded
  by a new `min-cmake` job in `ci.yml`: Ubuntu 24.04 container (gcc-13) with
  the official CMake 3.20.6 binary, full build + ctest.

- **cibuildwheel pinned version 2.22.0 → 4.3.5** in `build-and-publish.yml`.
  2.22.0 predates Python 3.14 entirely; cibuildwheel ≥ 3.1.0 builds cp314 by
  default. 4.x additionally bundles extension DLLs via delvewheel on Windows
  by default and audits abi3 wheels post-repair.

## [1.5.25] - 2026-11-15

### Fixed

Files whose writer never reached `close()` (crash, `SIGKILL`, power loss: no
footer, a cut last packet), and footers that disagree with the packets.

- **Footer rebuild no longer runs without bound.** `ReaderDirectAccess::open(path,
  true)` — and with it Python `Reader.count_rows()`, `ReaderDirectAccess.open(path,
  rebuild_footer=True)`, C `bcsv_reader_open_ex(..., true)` and C#/Unity
  `BcsvColumns.ReadColumns` — re-found the same packet header forever on a file
  without a footer, growing the index until memory ran out. The rebuild now walks
  the packet chain at the exact offsets the framing gives (new
  `bcsv::scanPackets()`, `codec_file/packet_scan.h`) and indexes the complete
  packets: `rowCount()` is the number of rows the sequential reader delivers before
  the cut packet.
- **bcsvRepair: footer, sequential reader and `--dry-run` agree.** The repair wrote
  a footer one packet short on batch-LZ4 files (the last complete packet's rows were
  not counted), and `--dry-run` (which implied `--deep`) counted differently. The
  repair now keeps exactly what `scanPackets()` finds, the walk the reader uses;
  `--dry-run` reports what the same command writes and no longer implies `--deep`;
  `--deep` additionally checksums every batch packet (the last complete one always
  is). A packet whose checksum fails is discarded, no longer re-certified by partial
  recovery; a file without a complete packet gets an empty footer. The codec is
  taken from the header as the reader does (a batch flag at compression level 0 is
  the `packet` codec).
- **pybcsv bulk readers: memory safety no longer depends on the footer.**
  `read_to_arrow`, `read_columns` and `read_dataframe` sized their buffers by the
  footer's row count and wrote past them when the packets held more rows (heap
  corruption, `munmap_chunk(): invalid pointer`, e.g. on files repaired by
  bcsvRepair 1.5.24 or on stream-mode files, which have no footer); with fewer rows
  `read_columns` returned uninitialised values. They now return the rows the packets
  hold — what the sequential `Reader` delivers; the footer's count only sizes the
  first allocation. `read_to_arrow(chunk_size=...)` (and `read_polars`) no longer
  stop at the footer's count. C#/Unity `BcsvColumns.ReadColumns` likewise reads past
  the footer's count (it returned 0 rows for stream-mode files) and throws when the
  native read fails instead of returning 0 rows.
- **Direct access refuses a packet that disagrees with the footer** instead of
  serving rows from the wrong packet or silently dropping rows: a packet must hold
  exactly the rows the index assigns to it (`... footer inconsistent with the
  packets; repair with bcsvRepair`). Python `ReaderDirectAccess.read()`/`[]` and
  `read_arrow_batch()`/`iter_arrow_batches` raise `RuntimeError` for such a row
  instead of `IndexError` or a silent end of data. Files repaired by bcsvRepair
  1.5.24 or older can carry a footer one batch packet short: repair them again.
  A direct read loads one packet and stops at its end, so with the batch codec a
  `readNext()` after `read()` ends there as with the other packet codecs, instead of
  running into the next packet with the direct reader's row-codec state. The check
  costs nothing per row (direct-access benchmark within 0.4 % of 1.5.24).
- **A failed `ReaderDirectAccess::open()` leaves nothing open**, so a retry with
  `rebuildFooter=true` works (it failed with "File is already open").
- **Batch codec**: a packet that decompresses to fewer bytes than declared is an
  error (its checksum was computed over the declared size).

### Changed (documentation)

- `src/tools/CLI_TOOLS.md` (bcsvRepair) and `python/README.md` ("Files whose writer
  never reached close()") state what each reader does with such a file, and which
  readers follow the footer and which the packets.
- `bcsv2csv`/`csv2bcsv --cols` select a set of columns and keep the file's order
  (documented; `bcsvSampler -s` reorders). `bcsvSampler --help` no longer shows a
  call without `-c`/`-s`, which the tool refuses. The `SKILLS.md` example compiles
  against the current API.

## [1.5.24] - 2026-11-09

### Fixed

- **Delta002 reads bool-heavy rows at least as fast as 1.5.22 again** (1.5.23: 4–11 %
  slower): header codes are read in place instead of from a per-row copy of the header,
  whose 8-byte reads the CPU could not forward from its store buffer; with clang the
  decode loop's state now stays in registers and empty type groups are skipped.
- **CSV reader / csv2bcsv: the last column with CR line endings.** Lines now end at LF, CRLF or a lone CR on every OS, so lone-CR and mixed files convert instead of failing, and `\r\r\n` no longer leaves a `\r` on the last field (which made the column STRING, a bool `false`, or 0 under `--types`).
- **csv2bcsv: delimiter detection with decimal commas.** The decimal separator is no longer a
  delimiter candidate, so `--decimal-separator ,` on a headerless `1;0,5;20,1` splits at `;`
  instead of tying with the commas and splitting at them. A tie now follows the documented
  priority (comma, semicolon, tab, pipe); a tab used to win a tie against a comma.

### Changed (performance; wire format and public APIs unchanged)

- **Delta002 decode, measured side by side against 1.5.23** (macro benchmark, Zen 3 and Zen 5,
  per CCD): with clang 5–46 % faster on every profile but one (high_cardinality_string through
  the default writer, −10 % on Zen 3); with GCC bool-heavy rows at least as fast as 1.5.22
  again, while numeric Delta profiles give back up to 5 % of the 1.5.23 gain (Zen 5:
  mixed_generic −4 %, the others within 1 %), still 20–47 % faster than 1.5.22. The cost is a
  bounds check per numeric column for reading header codes in place. The write path is
  unchanged; measured writes move by up to ±7 % with code layout alone.

## [1.5.23] - 2026-11-09

### Added

- **Non-blocking flush.** A flush closes the current packet so the rows written
  so far survive a crash; with the batch-LZ4 codec (the default) the caller then
  waited for that packet's compression and write — about 5 ms per flush at
  level 6, hundreds of ms when the disk stalls (437 ms measured at 1 kHz with
  315 columns). The new variant closes the same packet — the file is byte for
  byte the same — and returns once the packet is handed to the codec's
  background thread (0.01 ms). At most one packet is in flight; a failed write
  is reported by the next call that waits for it (a blocking flush, a
  non-blocking one with new rows, a packet boundary or close). File codecs without
  a background thread flush synchronously. Wire format unchanged.
  C++ `Writer::flushAsync()`, C `bcsv_writer_flush_async()`, Python
  `Writer.flush(wait=False)`, C#/Unity `BcsvWriter.Flush(wait: false)`; the
  existing blocking calls are unchanged.

### Fixed

- **Batch codec: `flush()` could race the background write.** When a row was
  rejected for `MAX_ROW_LENGTH` right after the packet before it had been
  handed to the background thread, the `flush()` the error message asks for
  flushed the file stream on the caller's thread while that thread was still
  writing to it (a data race ThreadSanitizer reports in
  `std::streambuf::xsputn`). The flush now waits for the background thread
  first. Bytes written are unchanged.
- **`Row::visit<T>()` / `visitConst<T>()` read past the column-offset table**
  for a range beyond the last column before throwing `std::out_of_range`
  (AddressSanitizer: heap-buffer-overflow). The offset is now read after the
  range check.

### Changed (performance; wire format and public APIs unchanged)

- **Delta002 decode ~40 % faster** (dynamic `Layout`): hot-loop state kept in
  locals instead of re-read after every `std::byte` store, header codes read
  with one 64-bit load, delta payloads with one load + mask. 665 -> 395 ns per
  315-column row; macro suite (flexible delta) read +24 % median. Decoded
  values bit-identical to 1.5.22 on 197 real files.
- **`Layout` index checks inline** (`checkRange()` throws from a cold helper),
  removing two calls per `Row::get<T>()`/`set<T>()`.
- **pybcsv `Writer.write_row()` 2.5x faster on wide rows**: exact
  `float`/`int`/`bool`/`str` values are converted on a fast path with the same
  semantics as before (pinned by `test_write_row_conversion.py`); unchanged
  strings are not re-assigned. A row list shrunk by a value's own conversion
  code now raises instead of reading past the list (crashed in 1.5.22).
- **pybcsv reads**: string columns are collected without a `std::string` per
  cell (`read_columns`/`read_batch` share one `str` object per run of equal
  values; Arrow buffers are built in place), and `read_batch`/`read_columns`
  allocate their numpy arrays without per-column Python calls - small
  `read_batch()` calls on wide files up to 3x faster.

## [1.5.22] - 2026-09-14

### Fixed

- **Shared C library exports C++ runtime symbols (ELF).** A host with its own
  libstdc++ copy (Unity player, Mono, an embedded Python) interposed the
  library's `std::` calls: one runtime constructed an object the other freed —
  a heap abort (`free(): invalid size`, SIGABRT) on the second destroy of any
  C++ state, first seen as a Unity player-exit crash. An ELF version script
  (`cmake/bcsv_c_api_exports.lds`) now exports exactly the `bcsv_*` C API;
  every other symbol is local to the library. Applies to all ELF builds
  (system install, NuGet, Unity), not just one package.
  `docs/adr/0007` records the decision.

### Added

- **Export-surface guard**: the C API is now a tested contract on every ELF
  build. CTest `bcsv_c_api_export_surface` covers the unit tree;
  `scripts/check_versions.py --native` (run by every packaging workflow,
  local or CI) loads the artifact, verifies the `bcsv_*`-only export surface,
  and with `--self-contained` that it carries its own C++ runtime — the
  checks the Unity pipeline used to carry as bespoke shell.

## [1.5.21] - 2026-09-14

### Fixed

- **macOS package builds of `libbcsv_c_api` failed with AppleClang
  `-Werror`**: the 1.5.20 `-fno-semantic-interposition` option is a
  no-op flag on Mach-O (two-level namespaces already bind non-exported
  inline code directly). It is now applied only on non-MSVC,
  non-Apple toolchains, which unblocks the NuGet and Unity
  package pipelines for macOS natives. No source or behaviour change.

## [1.5.20] - 2026-09-14

### Added

- **C API: `bcsv_shutdown()`** — deterministic bulk teardown: closes every
  open writer (files land with a flushed footer), then destroys all live
  handles in kind order, borrowers before lenders. Never throws, idempotent;
  for hosts whose managed layer cannot guarantee disposal order.
- **C API: checked getter twins** `bcsv_row_try_get_*` (12 functions) —
  `true` + `*out` on success, `false` + `bcsv_last_error()` on a bad index or
  type mismatch, `*out` untouched. One P/Invoke per read for bindings; the
  C# and Unity layers now use them exclusively.
- **C API: `bcsv_writer_is_poisoned()`** and `Writer::isPoisoned()` — after a
  failed write, tells whether the stream codec gave up on the file, instead
  of failing every later call identically.
- **`docs/adr/0006`** — the type-safety and handle-lifecycle decisions behind
  both fixes in this release, including the rejected options.
- **`tests/bcsv_c_api_defects_1520_test.c`** — the 144-cell getter ×
  column-type contract matrix plus exit-time double-destroy and shutdown
  children, locking both defect fixes.

### Fixed

- **Exit-time double free in `bcsv_writer_destroy`** (consumer abort
  `free(): invalid size`, SIGABRT, buffered rows lost). Every handle kind is
  now registered at creation behind a process-wide lock, and every
  `*_destroy` claims the handle exactly once: a second destroy — from a GC
  finalizer racing a manual dispose, a foreign pointer, or a borrowed row
  handle — is a logged no-op instead of a double `delete`. Fixes 1 and 2 of
  the com.bcsv.unity 1.5.19 defect reports.
- **Wrong-typed `bcsv_row_get_*` could silently return 0** (consumer saw
  `get_double` on a FLOAT column return `0.0` with no error). The C API no
  longer inherits the `RANGE_CHECKING` knob from the C++ core: every scalar
  getter verifies the column type before touching the cell, in every build
  configuration, and the mismatch path never reinterprets bytes.
- **Batch-LZ4 writers stayed poisoned after a clean-boundary flush**: with
  the batch file codec (the default), `flush()` landing on an empty packet
  boundary resynced the packet window and cleared the poison, so recording
  continues after a transient write failure, as the header documented.

### Changed

- **`bcsv_row_get_double` widens lossless types**: every integer or float
  type that converts exactly to `double` is delivered (set enumerated in
  ADR-0006); int64/uint64 (>2^53 is inexact) and string stay errors. The
  numeric-union read a Unity consumer already performs becomes correct
  instead of erroring — a deliberate contract relaxation (ADR-0006).
- **Row accessors are a fresh error channel per call**:
  `bcsv_row_get_*`/`try_get_*`/`set_*` leave the thread-local error string
  describing THAT call — cleared on success, set on failure — so a
  check-after-call host never mistakes a stale error for a fresh one.
- **C#/Unity typed getters now throw** `BcsvException` on a wrong-typed
  column (previously silent 0/false/null in some builds); `GetDouble`
  follows the widening rule above. Disposal in both bindings is a claimed
  one-shot on the managed side too, closing before destroying.

### Notes

- Both fixes and their measurements are the subject of ADR-0006; the getter
  hot path is one enum compare plus a TLS store over the 1.5.19 baseline
  (matched getters +~0.2 ns — the type check that caused the defect is the
  cost), and formerly-throwing reads on widened columns went from ~600 ns to
  ~5 ns. ASan/UBSan/TSan sweeps are clean and the full CTest suite is green.

## [1.5.19] - 2026-09-07

### Added

- **Unity: `IBcsvPacer`** - a marker interface for a component that paces a
  `BcsvRecorder` on the same GameObject: it produces the rows through `Advance` or
  `Trigger` and opens the file with `BeginRecording` once its columns are
  subscribed. Its presence turns the recorder pacing off `FixedUpdate` and switches
  `recordOnStart` off. Detected in `Awake` and again in `BeginRecording`, so a pacer
  added at run time is seen.

### Changed

- **Unity: the recorder `pacing` dropdown is no longer drawn.** The components on
  the GameObject are the choice: a pacer beside the recorder means external pacing,
  none means the physics step. The field stays, hidden, so a script that set
  `Pacing.External` keeps working.

### Notes

- 1.5.18 was released twice, from two machines: the parity-guard line (tagged and
  pushed) and the pacer line (never pushed). 1.5.19 is their merge, and the Unity
  package on the `upm` branch gains the pacer here for the first time.

## [1.5.18] - 2026-09-07

### Added

- **`scripts/check_versions.py --python [INTERPRETER]`** — verifies the pybcsv an
  interpreter actually imports, the way `--native` verifies a built shared
  library. An installed Python package is a build artifact too, and it drifts in
  two ways no manifest check can see.

  *A stale label.* scikit-build-core's editable install auto-rebuilds the
  compiled extension on import but does not regenerate `_version.py`, so after a
  release bump the extension carries the new code under the old version string.
  A v1.5.17 checkout reported `pybcsv.__version__ == '1.5.16'` while
  `check_versions.py` said "all version stamps agree" — the binary was correct
  and only its label was wrong, which is the hardest kind of drift to notice
  because nothing misbehaves; it just mislabels every benchmark result.

  *A shadowing install.* A stray `pip install -e` into the user site leaves a
  `.pth` pointing at `python/`, so every interpreter outside the venv imports the
  source tree without the built extension and dies with `partially initialized
  module 'pybcsv' ... has no attribute 'DEFAULT_COMPRESSION_LEVEL'`. Its
  `bcsv2parquet` / `parquet2bcsv` scripts install into `~/.local/bin` and win on
  `PATH` whenever the venv is inactive. The check names it by the distribution's
  install path rather than `pybcsv.__file__`, because an editable install
  resolves `__file__` into the source tree whether it is the venv's own or a
  stray one — the `.dist-info` location is what tells them apart. It also
  deliberately imports the way a real caller does rather than isolating the
  interpreter, because isolation would hide the shadowing it exists to catch.

  Opt-in, like `--native`, and exact-match: a dev tree resolves to the *next*
  version (`1.5.18.dev1` one commit past `v1.5.17`), so a `.devN` string is
  normal there and a version *behind* `VERSION.txt` is what means staleness.

- **The Python benchmark lane records the build it measured.**
  `run_pybcsv_benchmarks.py` now stamps `pybcsv_version`, `pybcsv_module`,
  `declared_version` and `version_drift` into its results payload, which
  previously carried no version at all and so could not be attributed to a build
  after the fact. It refuses to run when the installed pybcsv disagrees with
  `VERSION.txt`; `--allow-version-drift` downgrades that to a recorded warning
  for dev trees.

- **The release workflow holds the sdist-built wheel to its tag.**
  `build-and-publish.yml` printed the wheel's version and moved on; on a tagged
  build it now asserts equality, so a wheel that resolved a different version
  than the tag fails in CI rather than on PyPI.

- **`scripts/update_version.sh` warns that editable installs are now stale.** The
  bump is the moment their version strings become wrong, so it prints the
  reinstall and verify commands.

- **`scripts/check_csharp_parity.py` stops the NuGet and Unity C# bindings
  drifting apart** (with a `csharp-binding-parity` job in `ci.yml`): the two
  trees are the same code in two namespaces — NuGet publishes `namespace Bcsv;`,
  Unity's asmdef publishes `namespace BCSV` — and cannot be merged, so the check
  notices when they stop agreeing; it had found five places already out of sync
  before it ran. It compares the declared `bcsv_*` P/Invoke entry points and,
  after normalising away namespace form, indentation and blank lines, the bodies
  of the shared wrapper files.

- **The metadata-companion docs call out a namespace collision they had been
  hiding** — Python `parquet_utils.read_metadata_json`, C# `BcsvMetadata`, and
  Unity `BcsvMetadata`. The companion JSON has a document level and an inner
  `key_value_metadata` level, and the readers return only the inner one. The two
  levels share keys with nothing to keep them apart — most damagingly
  `source_sha256`, which at the document level is the digest of the Parquet
  input while an upstream stage that stamped it into the footer leaves a second,
  different digest under the same name — so a key in the returned pairs does not
  necessarily mean what the same key one level up. Behaviour is unchanged; the
  collision is now documented at the points it will be read.

---

## [1.5.17] - 2026-08-25

### Added

- **`BcsvMetadata.ReadCompanion` can skip the SHA-256 verification**
  (C# and Unity): `ReadCompanion(path, expectedRows, verifyDigest: false)` keeps
  the cheap `bcsv_bytes` / `bcsv_rows` pre-checks and never reads the BCSV file.
  Requested by a consumer whose replay path opens multi-gigabyte recordings
  through random access: hashing to establish provenance made a windowed reader
  read the whole file on every open — 948 MB, ~0.5 s warm, per scene load — which
  is the exact cost `Read(long index)` exists to avoid. The digest remains the
  identity check and remains the default; skipping it leaves a heuristic, since
  two recordings of the same shape can share size and row count. Verify once
  where a file enters a project, skip it per open.

  Added as a separate three-argument overload rather than a third optional
  parameter: C# bakes default argument values into the call site, so an added
  optional parameter would break callers already compiled against the assembly.

- **`BCSV.BcsvPlayer`, the recorder's mirror** (Unity package only) — plays a
  recording back into a running scene, driven by the same `BcsvSampleClock` and
  the same `Advance(dt)` / `Trigger()` pacing, with channels bound by name to
  setters. It deliberately does not read the recording's own timestamps: a
  recording's time channel is a column like any other and the component cannot
  know which one, so rows are presented at the rate asked for and the file's time
  arrives as an ordinary binding. Execution order -1000, the mirror of the
  recorder's +1000. See `unity/CHANGELOG.md` for the full entry.

- **`BCSV.BcsvRecorder`, a supported Unity Runtime component** (Unity package
  only) — promoted from `Samples~`, where using it meant copying it and a copy
  stopped receiving fixes. Adds a first-class `sampleRateHz` backed by
  `BcsvSampleClock`, `[DefaultExecutionOrder(1000)]` so it runs last in a
  `FixedUpdate` step, and external pacing via `Advance(dt)` / `Trigger()`. It
  writes no time column: that is a channel the caller defines. Sampling is chosen
  per channel — zero-order hold by default, or a boxcar average that genuinely
  anti-aliases when recording slower than the host runs, or linear interpolation
  onto the sample instant. See
  `unity/CHANGELOG.md` for the full entry, including the three sample defects it
  does not carry forward.

- **`BcsvSampleClock`** (C# and Unity) — the decimator every recorder built on
  this library was writing for itself. `Advance(dt)` reports how many sample
  instants fell inside the host step just taken: 0 on most steps when recording
  slower than the simulation, 1 when the rates match, k when a step spans several
  periods. Callers loop over the count and never branch on the regime.

  It exists because the naive version of this is wrong in a way nothing reports.
  Resetting the accumulator to zero on each edge — rather than carrying the
  remainder — silently rounds the requested rate down to a divisor of the host
  step rate: on a 1 kHz simulation, 300 Hz becomes 250 Hz, 400 Hz becomes 333 Hz,
  and 999 Hz becomes 500 Hz. That defect has now been written at least twice by
  consumers of this library, once by re-implementing a recorder rather than using
  the packaged sample that already avoided it. Carrying the remainder makes the
  individual intervals uneven and the mean rate exact, which is the trade a
  recording wants.

  No time base, no time column, no file access: a recording's time channel stays
  the caller's to define, in whatever unit and width it wants. The phase is
  single-precision, which is sufficient *because* the clock advances by relative
  intervals only and never accumulates absolute time — the error is a bounded
  random walk of about 2e-7 s over an hour at 1 kHz, not a drift. That stops
  holding the moment a clock wants a ppm-class rate offset, which this one does
  not.

  `EdgeFraction(index, dt)` reports where an edge fell inside the step it was
  advanced by, which is what a caller sampling once per step needs in order to
  place a row at the sample instant rather than at the step boundary.

- **A writer can now report the flags it actually wrote** — `Writer::fileFlags()`
  (C++), `bcsv_writer_file_flags` (C), `BcsvWriter.FileFlags` (C# and Unity),
  `Writer.file_flags()` (Python). Until now only a *reader* could answer that, so
  checking what a file carried meant closing it and reopening it.

  This exists because the answer is not the question. `Open`'s `flags` argument
  does not decide the row codec — the writer strips those bits and sets them from
  its own codec, so a header can never claim a codec the rows were not written
  with. That is deliberate and correct; what it was not is visible. Asking for
  `BATCH_COMPRESS` alone gives a header of 24 with the delta codec, 9 with zoh
  and 8 with flat, and nothing said so. Documented under "File Flags, and the two
  that are output-only" in `docs/API_OVERVIEW.md`, on the enum members
  themselves, and in XML docs on `Open`/`TryOpen`, which had none.

- `tests/version_gate_test.cpp` — the file-format version rules (VERSIONING.md
  Rules A/B/C) had no test. Eight cases stamp patched version bytes into real
  files and assert the reader's verdict, including the case a MINOR relies on: a
  file from a newer minor is refused outright rather than parsed to the point
  where a new header section has moved the packet stream. One case pins the
  boundary deliberately — an unknown `FileFlags` bit on its own is *not* a gate,
  so a feature bit must ship with the `version::MINOR` bump that gates it.

### Fixed

- **`BcsvSampleClock.TryFromRate`** — a non-throwing counterpart to `FromRate`,
  for a caller holding a rate it did not choose. The inline test it replaces,
  `hertz > 0 ? FromRate(hertz) : EveryStep()`, is wrong at both ends: a negative
  rate and a NaN both fail the comparison and come back as "every step", while an
  infinite one passes it and throws. Both Unity components used that pattern and
  built their clock *after* opening the file, so an infinite rate threw with a
  native handle already in hand.

- **`scripts/check-unity-package.sh` now rejects duplicate asset guids**, and
  `.gitattributes` gained Unity YAML handling. A `.meta` file's guid is how every
  scene and prefab in a consuming project refers to an asset, and a duplicate is
  the one `.meta` fault nothing reports at import time — references simply rebind
  to whichever asset resolves first, in someone else's project, weeks later.
  `.meta` files are also near-identical to each other apart from that guid, which
  makes git pair them across unrelated paths as renames; that was observed while
  moving the recorder out of `Samples~` in this release, not hypothesised. Scene,
  prefab and `.asset` files are now routed to `UnityYAMLMerge`, with the
  per-machine merge-driver configuration written down beside the rule, since the
  attribute does nothing without it.

- **`bcsv_writer_create` returned a delta writer, so the flat row codec was
  unreachable from the C API and from both C# bindings.** It is documented as the
  flat writer and tagged its handle `Type::Flat`, but constructed
  `bcsv::Writer<bcsv::Layout>` — which takes the *default* template argument,
  `RowCodecDelta002`. `bcsv_writer_create_zoh` and `_delta` name their codecs
  explicitly; this one did not, and picked up delta by omission.

  `new BcsvWriter(layout, "flat")` therefore produced a delta-encoded file, in
  both the NuGet and Unity packages, which route `"flat"` through this entry
  point. Python was unaffected — its binding constructs `WriterFlat` directly,
  which is why `pybcsv` could produce flat files and nothing else could.

  **No data was ever wrong and no file needs re-encoding.** The output was a
  valid delta file whose header honestly said delta; the request was what got
  lost. Only someone comparing a file's flags against what they asked for would
  have noticed, and before this release there was no writer-side way to do that.
  Guarded now on both paths: a C API test asserting the three constructors
  produce three different codecs and that writer and reader agree on each, and
  `WriteRead_AllCodecs` in the C# suite, which round-tripped all three codecs
  throughout without noticing — every codec reproduces the data correctly, so
  only the header distinguishes them. It checks the header now.

- **`BcsvWriter` rejects an unknown row codec instead of silently using delta.**
  The C# constructors mapped `"flat"` and `"zoh"` and sent *everything else* to
  delta, so `"Delta"`, `"zho"` or a typo recorded happily in a codec nobody asked
  for. It throws `ArgumentException` now, which is what `pybcsv` has always done
  — the two bindings disagreed, and C# was the one that was wrong.

- **`pybcsv.FileFlags` could not express a combination of flags at all.** It was
  bound with `nb::is_arithmetic()`, which nanobind maps onto `enum.IntEnum`, and
  bound `__or__`/`__and__`/`__invert__` by hand to return a bare `int`. So
  `BATCH_COMPRESS | NO_FILE_INDEX` produced `10`, the `FileFlags` parameter of
  every write function rejected that as the wrong type, and `FileFlags(10)`
  raised `ValueError`. There was no way to ask for two flags at once from Python.

  It is now `nb::is_flag(), nb::is_arithmetic()`, which nanobind maps onto
  `enum.IntFlag` — the one shape that both holds a combination and remains an
  `int`. The hand-written operators are gone; `IntFlag` supplies them. Unknown
  bits are preserved rather than rejected, so a file written by a newer minor
  version still reads. `Reader.file_flags()` returns a `FileFlags` rather than a
  bare `int`, so the round-trip is symmetric. C# was never affected.

  The tests that were here passed throughout, because they only asserted that a
  combination differs from `NONE` and that `int()` of one is non-zero — both true
  of a bare `int`. They assert the type and a round-trip through a real file now.

- **`Reader::open` no longer replaces the reason a header was rejected with a
  generic message.** `readFileHeader()` records the specific failure —
  `"Error: Incompatible file version: 1.6 (Expected: 1.5 or earlier)"`,
  `"Invalid magic number..."`, `"Column type mismatch at index N..."` — and
  `open()` then threw `"Failed to read file header"`, whose text overwrote it in
  the catch. Every caller of `getErrorMsg()`, in every binding, saw the generic
  string; `docs/ERROR_HANDLING.md` has documented the specific ones as
  observable since 1.5.0. Found by the version-gate test above.

---

## [1.5.16] - 2026-08-25

### Changed

- **The default LZ4 compression level is now 6 (was 1).** This changes the bytes every
  BCSV writer produces, so it is called out first. On a 23.2 GB corpus of wide sensor
  recordings (300-1052 columns) the default output went from **1.49x the size of the
  equivalent Parquet to 1.08x** — the reported "BCSV files are 30-50 % larger" gap, closed
  by a configuration change.

  The old default was the weakest setting LZ4 offers. `compression_level` selects between
  two different compressors, and level 1 meant `LZ4_compress_fast` at *acceleration 9*.
  Levels 1-5 land within 4 % of each other on real data; the step from 5 to 6 is where
  `LZ4BlockCompressor` switches to LZ4HC, and it is worth ~27 % on its own. Levels 7-9 add
  well under 1 % for substantially more CPU, so 6 is the knee of the curve, not the maximum.

  **The wire format is unchanged and this is backward compatible in both directions.**
  LZ4HC emits ordinary LZ4 blocks; `LZ4BlockDecompressor` reads both kinds without being
  told which, and a reader only ever tests `level > 0` (`resolveFileCodecId`). Verified by
  having a **BCSV 1.5.10** binary read files written at the new default and render
  byte-identical CSV. Nothing needs re-encoding, and older readers are unaffected.

  **Both the win and the cost scale with how wide and idle the data is**, so quote the range,
  not a single number. On the wide sensor corpus above (650-1052 columns, most channels
  constant) level 6 is **-28 % size for +48 % write CPU** — the long-range redundancy is
  exactly what LZ4HC's larger search window finds. On the synthetic macro benchmark profiles
  (50-84 columns, mostly changing) the same switch is **-5 % size for +7 % write CPU**: little
  redundancy to find, so little to pay for. Narrow, fast-changing writers barely notice this
  change in either direction.

  Read speed is not affected: a full sequential decode of the 950-column file takes 0.20 s at
  level 1, at level 9 and uncompressed alike, because LZ4 decompression is not the bottleneck.
  Callers who need the old write throughput can pass `compression_level=1` explicitly; the new
  default is exposed as `bcsv::DEFAULT_COMPRESSION_LEVEL`.

  The `packet_lz4` and `stream_lz4` codecs compress per row and never reach LZ4HC, so for
  them the new default means acceleration 4 instead of 9: measured at -3.9 % size for
  +1.3-2.0 % write time. They were left on the same dial rather than special-cased.

- The level -> compressor mapping is now documented where users can see it
  (`docs/INTEROPERABILITY.md`, `bcsv::DEFAULT_COMPRESSION_LEVEL`). "Level 1-9" reads like a
  smooth dial and is not: it is two compressors with a cliff at 6, and which one you get
  depends on the file codec. `src/tools/CLI_TOOLS.md` also carried a stale `--block-size`
  default of 64 KB; the tools have used 8192 KB for some time.


- **The charconv fallback now accepts exactly what `std::from_chars` accepts.**
  `strtod` is more permissive than `from_chars`: it skips leading whitespace,
  takes a leading `'+'`, and reads hex literals such as `0x1p3`. So the same CSV
  cell could parse on macOS and be rejected on Linux. The fallback now scans the
  input against the `from_chars` grammar first and hands `strtod` only the
  matched prefix. **This makes macOS stricter**, matching the behaviour Linux and
  Windows have always had — a file that relied on `+1.5`, a leading space, or a
  hex literal parsing on macOS was already failing everywhere else. Verified
  against `std::from_chars` over 400 000 randomised inputs with no divergence.
- **The fallback no longer allocates per parsed value.** It built a
  `std::string` for `strtod`'s null termination on every cell. The grammar scan
  gives the length up front, so short numbers now use a stack buffer and only
  pathological literals reach the heap — measured at zero allocations for 9 000
  parses. This matters most on the embedded targets, which are the platforms
  that actually take this path.
- **The charconv fallback is now compiled on every platform**, not just the ones
  that use it. It previously lived inside `#if !BCSV_HAS_FLOAT_CHARCONV`, so on
  Linux it was never even parsed — which is how both bugs above survived a green
  CI. The implementations moved to `bcsv::compat::fallback`, the feature test
  now only selects a dispatcher, and `BCSV_HAS_FLOAT_CHARCONV` is overridable so
  a build can force the fallback path. New `tests/charconv_compat_test.cpp`
  exercises it directly on all platforms, including a differential suite that
  pins it against `std::from_chars`/`to_chars` wherever both exist.

### Performance

- **The Python Arrow and columnar read paths are roughly 2x faster on wide files.** Building
  column-major output from a row-wise file ran a `switch` over `ColumnType` for every single
  cell — 132 M dispatches for a 950-column x 139 464-row recording, with the types
  interleaved within each row so the indirect branch mispredicted constantly. Columns are now
  bucketed by type once per batch and each bucket drained by a loop with a compile-time type,
  mirroring what the row codecs already do with `forEachScalarType`.

  Measured on that file: full `iter_arrow_batches` scan **0.98 s -> 0.46 s**, `read_to_arrow`
  0.91 s -> 0.43 s, and the columnar write path 1.43 s -> 1.17 s. Applies to `read_batch`,
  `read_arrow_batch`, `read_columns`, `read_to_arrow`, `write_columns` and
  `write_from_arrow`. No API change.

  For reference the underlying format decodes the same file in 0.20 s using 9 MB of RSS, so
  the Arrow bridge is now ~2.3x the raw decode rather than ~4.8x. The remainder is the
  transpose itself — 950 concurrent output streams — which needs a tiled copy to improve
  further.

### Fixed

- **The new default compression level was not actually applied everywhere.** The first pass
  changed `Writer::open` and `BcsvWriter.Open` but left several user-facing entry points
  writing level 1, so the same data compressed differently depending on which API you
  called: `BcsvColumns.WriteColumns` (C# and Unity), `parquet2bcsv --compression-level`
  (whose argparse default said 1 while the `parquet_to_bcsv()` function default said 6), and
  the pandas/polars wrappers. Every one of them now resolves the level from a single named
  constant — `BcsvDefaults.CompressionLevel` in C#/Unity, `pybcsv.DEFAULT_COMPRESSION_LEVEL`
  (newly exported from the native `bcsv::DEFAULT_COMPRESSION_LEVEL`) in Python — so there is
  no literal left to drift. `python/README.md`'s documented signatures still showed level 1
  and were corrected.

  The regression tests assert on the **written file header** (`Reader.compression_level()`,
  `BcsvReader.CompressionLevel`) rather than on source literals, since a source-literal check
  is exactly what would have passed while the files disagreed. See
  `python/tests/test_default_compression_level.py` and
  `csharp/tests/Bcsv.Tests/BcsvDefaultsTests.cs`.

  The benchmark harness (`bench_macro_datasets.cpp`) deliberately keeps level 1, documented
  in place: every stored baseline under `benchmark/results/` was produced at that level.

- **The source distribution did not compile.** `python/include/` and `python/src/` are
  generated copies of the project headers and CLI sources — they are what an sdist ships and
  therefore what a standalone build compiles, but nothing kept them in step with `include/`.
  A header change committed without re-running `sync_headers.py` left the packaged copy
  without `bcsv::DEFAULT_COMPRESSION_LEVEL` while the packaged `bindings.cpp` referenced it,
  so building a wheel from the sdist failed. Builds from the project root stayed green
  because CMake prefers the parent `include/`, which is precisely what hid it.

  `python/CMakeLists.txt` now re-runs `sync_headers.py` at configure time, and
  `sdist.cmake = true` makes that happen before an sdist is assembled, so the bundled copies
  cannot lag. A new `test-sdist` CI job builds a wheel from the generated sdist and runs the
  suite against it — the only job that compiles what we publish as source — and publishing
  now depends on it.

  While there: the sdist no longer ships `python/dist/`, which was carrying stale build
  output (a 1.5.7 wheel inside a 1.5.16 sdist). 2.1 MB → 632 KB.

- **`bcsv_to_parquet` could not reconstruct `FixedSizeList<struct<...>>` columns.**
  `parquet_to_bcsv` flattens a list of structs into `field[i].subfield` columns, but the
  reverse direction never learned that shape, so any BCSV holding one failed to convert
  with `ValueError: Cannot find array for 'imu[0]'`. Present since the Parquet bridge
  landed; the two directions were asymmetric. No data was ever lost or silently corrupted
  — the flat columns in the `.bcsv` were always correct and readable via
  `read_to_arrow()`; only the conversion back to nested Parquet failed, and it failed
  loudly. Two defects had to be fixed together:
  - `_trie_to_arrow_field` guessed `pa.int64()` for any list element it could not read as
    a scalar type, quietly rebuilding `list<struct<x, y>>` as `list<int64>`. Element types
    are now built by recursion, so structs, nested structs, and lists inside list elements
    all reconstruct; there is no fallback type left to guess wrong.
  - `_build_nested_array` looked for one flat column per list element, which cannot exist
    when the element is a struct. It now recurses into nested element types, exactly as
    the struct branch already did.
- **Four silently-wrong unflatten shapes now raise instead.** Each produced a confusing
  downstream error or dropped a column: list indices with a gap (`x[0]`, `x[2]`) claimed a
  dense size and then failed looking for `x[1]`; a name used as both list and struct
  (`a[0]` plus `a.b`) dropped the indexed columns; a name that is both a leaf and a path
  prefix (`a` plus `a.b`) either crashed with an opaque `TypeError` or discarded one of the
  two columns; and elements of one list disagreeing on type took element 0's type for all
  of them. All four now say what is wrong and point at `--no-unflatten`.

- **Two silent wrong-value bugs in the float charconv fallback**
  (`bcsv::compat`, used for CSV parsing and formatting). Both were reachable
  only where the standard library lacks the floating-point `std::from_chars` /
  `std::to_chars` overloads — Apple libc++, and likely the STM32/Zynq toolchains
  BCSV targets. Linux and Windows dispatch to `std::` and were never affected.
  - **A representable subnormal was discarded.** C permits `strtod`/`strtof` to
    raise `ERANGE` when the result underflows to a subnormal, and both glibc and
    Apple's libc do. The shim treated any `ERANGE` as fatal and returned
    `result_out_of_range` without assigning the value, so `CsvReader` kept its
    zero-initialised `0` *and* counted a parse error. Now only overflow to ±inf
    and flush-to-zero are reported, matching `std::from_chars`, which also leaves
    the caller's value untouched on a genuine range error. Caught by macOS CI as
    `NanInfFileTest.CsvBridgeSpecialValues`.
  - **Parsing and formatting followed the process locale.** `strtod` and
    `snprintf("%g")` read and write the *locale's* decimal point, while this
    shim's contract — like `std::from_chars` — is always `'.'`. Under a
    comma-decimal locale `strtod("1.5")` returns `1` and `to_chars(1.5)` emitted
    `"1,5"` into CSV. This collided directly with the `decimal_sep_` feature,
    which normalises the user's separator *to* `'.'` before parsing. Both
    directions now translate at the boundary rather than touching the process
    locale, which is global and unsafe for a library to change.

---

## [1.5.15] - 2026-08-24

Answers all of R1–R4 of the `diss-digital-twin` T13 requirements: a null policy
for the Parquet transcoder, a file-level metadata JSON companion readable from
Python and C#/Unity, a corrected feature matrix, and a seekability guard.
**The wire format is unchanged** — every 1.5.x reader opens files written by
this code, so this is a PATCH under the clarified rule in `VERSIONING.md`.

### Added

- **`parquet_to_bcsv(null_policy=...)` / `parquet2bcsv --null-policy`** — BCSV
  has no null type, and until now a single Parquet null aborted the whole
  conversion. `"reject"` (the default) keeps exactly that behaviour and its
  message. `"nan"` fills nulls in **float** columns with `NaN` — a real
  IEEE-754 value BCSV already round-trips bit-exactly — and still aborts on
  every other type, naming the column and row, because there is no such value
  for an integer or a bool. `"zero"` fills **every** column with the BCSV
  default (`0` / `False` / `""`) — what an unset BCSV cell already holds — and
  is the only policy that can carry integer, bool or string nulls; it is
  unconditionally lossy, since a filled zero is indistinguishable from a
  measured one. The fill is explicit rather than left to `write_batch`'s
  `to_numpy()` conversion, which would turn an integer null into `INT_MIN`
  rather than `0`. The returned dict gains `nulls_filled`.
- **File-level metadata JSON companion** — `parquet_to_bcsv` writes the
  source's Parquet key/value metadata (minus pyarrow's internal `ARROW:schema`)
  to `<output>.meta.json` together with the source's SHA-256, and
  `bcsv_to_parquet` restores it into the output footer. The document records
  the BCSV file's SHA-256 and is refused if it does not match, so it cannot be
  applied to data it does not describe. Controlled by `metadata2json=` /
  `--no-metadata2json` on the writer and `json2metadata=` / `--no-json2metadata`
  on the reader, plus `source_hash=` / `--no-source-hash`, `bcsv_hash=` /
  `--no-bcsv-hash` (skips the digest, leaving only a size-and-row-count
  heuristic), and `metadata=` for an explicit override. Optional in both directions: the
  `.bcsv` never depends on it, and a conversion back to Parquet without one
  simply carries no key/value metadata. BCSV's 24-byte header has no key/value
  section; an in-format channel is planned for 1.6.0 and this one will keep
  working when it lands.

- **`BcsvMetadata.ReadCompanion()` for C# and Unity** — reads the
  `<file>.bcsv.meta.json` companion, so a C#/Unity consumer can check a file's
  provenance (release id, contract marker) without a Python round trip. Returns
  `null` when absent, throws `BcsvException` when malformed or when the document
  does not describe the file beside it. No third-party dependency: Unity 2021.3
  has no `System.Text.Json`, so the JSON reader is hand-rolled and internal.
  **Transitional — scheduled for deletion.** It exists only because the format
  has no metadata section; 1.6.0 adds one as `BcsvReader.Metadata` and this class
  goes with it, after a deprecation release. See item E12 in `ToDo.md`. Point one
  call site at it rather than building a layer on top.

### Changed

- **`parquet_to_bcsv` warns when the output is not randomly addressable** — the
  `stream` and `stream_lz4` file codecs write no packets and no footer, so
  `ReaderDirectAccess` / `BcsvReader.Read(index)` fail on the result and cannot
  rebuild an index. The `packet*` codecs (including the default) always wrote
  one and still do; only the warning is new.
- **CI runs the pybcsv test suite on every push and pull request** — a new
  `pybcsv` job builds the bindings and runs `python/tests/`. That directory is
  not registered with ctest (only `tests/integration/*.py` is), so the entire
  Python suite, including the Parquet transcoders, previously ran only in the
  tag-driven publish workflow: a regression landed on master and surfaced in the
  middle of a release.
- **`docs/API_OVERVIEW.md` and `VERSIONING.md` now say what lock step means** —
  all five channels ship one version number because it is also the file-format
  version, so version parity is not feature parity, and the feature matrix is
  the record of what each binding actually exposes.
- **`VERSIONING.md` now states the rule the project actually follows** — MINOR
  is for changes that move the wire format; additive API surface that leaves it
  untouched (a keyword argument, a CLI flag, a binding method) ships as PATCH.
  Because the version number is also the file-format version, spending a MINOR
  on a language-binding addition would falsely signal a format change to every
  reader. Adds the deciding question and a worked example.

### Fixed

- **A stale `<file>.meta.json` could stamp unrelated data with someone else's
  provenance** — the document is addressed only by path, so re-converting to an
  existing output name while suppressing metadata left the previous document in
  place, and `bcsv_to_parquet` then applied it to the new data. Writing a BCSV
  file without a new document now deletes any stale one, and each document
  records the BCSV file's SHA-256 (plus byte size and row count as cheap
  pre-checks) so a mismatched one is refused rather than applied. Size and rows
  alone were a heuristic — two recordings of the same shape share both — which
  is why the digest is the actual binding. Found in review before release.
- **`python/VERSION.txt` was committed and three releases stale (1.5.11)** while
  `check_versions.py` reported "all version stamps agree". It is a
  `sync_headers.py` artifact consumed only by sdist builds, where it is the
  fallback `python/CMakeLists.txt` reads — so an sdist built without running
  `sync_headers.py` first stamped 1.5.11 silently. This is the same shape as the
  v1.5.12 incident documented in `VERSIONING.md`. The file is now gitignored,
  `check_versions.py` fails on a stale copy if one is present, and
  `update_version.sh` refreshes it when it exists.
- **Documentation: `Columnar bulk I/O` was marked unsupported for C and Python**
  in the `docs/API_OVERVIEW.md` feature matrix. Both have it — C through
  `bcsv_reader_read_columns` and the vectorized bulk get/set block, Python
  through `read_columns` / `write_columns` (covered by
  `test_pybcsv_columnar.py`). Only the C++ core genuinely lacks a first-class
  API, per backlog item 23.a. Found by auditing the whole matrix after the delta
  row below turned out to be wrong.
- **Two pandas tests failed instead of skipping when pandas was absent** —
  `test_pandas_roundtrip` and `test_csv_conversion` in
  `python/tests/test_pybcsv_pandas.py` are plain pytest functions, so the
  `skipUnless` on the surrounding TestCase class did not cover them. They now
  carry their own guard, which is the correct behaviour for an optional
  dependency.
- **Documentation: the C# feature matrix wrongly showed delta encoding as
  unsupported** (`docs/API_OVERVIEW.md`). C# contains no codec logic at all —
  `BcsvWriter` selects the codec through `bcsv_writer_create_delta` and reading
  dispatches natively from the file header flags. Covered by existing tests in
  `csharp/tests/Bcsv.Tests/BcsvTests.cs` and `tests/bcsv_c_api_full_test.c`.

---

## [1.5.14] - 2026-08-22

Unity package hygiene. The package no longer logs a warning on every domain
reload, and packing now decides what ships instead of copying a directory and
hoping.

### Changed
- `unity/tools/build-windows.ps1` moved to `scripts/build-unity-windows.ps1`.
  It is a repository build script, not package content, and living under
  `unity/` meant it shipped to consumers without a `.meta` — logging "has no
  meta file, but it's in an immutable folder" on every domain reload for anyone
  who installed the package. `unity/` now holds only what a consumer installs,
  and `scripts/pack-unity.sh` selects that content explicitly while
  `scripts/check-unity-package.sh` refuses to ship a package whose `.meta` files
  are missing, orphaned, or malformed.

### Fixed
- **`.gitignore` no longer swallows Unity's hidden package directories.** The
  editor-backup rule `*~` matches directories as well as files, so everything
  under `unity/Samples~/` was ignored and files added to a sample never reached
  the repository — which is why the Basic sample shipped without `.meta` files.
  A `!*~/` negation re-includes the directories while still ignoring backups.

---

## [1.5.13] - 2026-08-21

Version-stamping fix. `VERSION.txt` is now the single source of truth for every
distribution channel, and builds that cannot verify their own version fail
instead of guessing.

### Fixed
- **Native libraries could ship stamped with the wrong version.** The version was
  derived from `git describe` with `VERSION.txt` as a *silent* fallback, so any
  build environment where git was unavailable produced a wrong-but-plausible
  version with no warning. The v1.5.12 Unity package shipped both Linux natives
  (`x86_64` and `arm64`) stamped `1.5.11` for this reason: those jobs build
  inside a manylinux container, git refused to read the workspace ("detected
  dubious ownership"), and the build fell through to a `VERSION.txt` that
  release tagging never updated. Windows and macOS, which build on the bare
  runner, were correct — so the same recorder produced different header bytes
  per platform. Payload data was unaffected: only the three header bytes
  covering the patch version and the checksum that follows from it differed.
- **The Unity `upm` branch was stamped `1.5.3` for nine releases.**
  `upm-branch.yml` read its version from the *committed* `unity/package.json`,
  which is only patched during packing. Every `-upm` tag from `v1.5.4` onwards
  carries `package.json` version `1.5.3`. It now reads `VERSION.txt`.
- **Stale committed manifests.** `unity/package.json` (`1.5.3`) and
  `csharp/src/Bcsv/Bcsv.csproj` (`1.5.7`) had drifted from the shipped versions.
  Both now mirror `VERSION.txt` and are checked on every push.

### Changed
- **`VERSION.txt` is the single source of truth.** Git tags no longer supply the
  version; they are verified against it. A tagged build whose tag disagrees with
  `VERSION.txt` is now a hard configure error, which is precisely the condition
  that produced the v1.5.12 mismatch. This matters beyond provenance:
  `version::MINOR` selects the file codec, so a guessed version can change how
  data is encoded, not just how it is labelled.
- **`scripts/update_version.sh` now sets the release version everywhere**
  (`VERSION.txt`, `unity/package.json`, `Bcsv.csproj`) so the bump lands in one
  commit before tagging. It no longer writes the gitignored
  `include/bcsv/version_generated.h`.
- `scripts/validate_version.sh` is now a wrapper around `check_versions.py`; it
  previously compared against a header that does not exist in a clean checkout.
- `VERSIONING.md` rewritten: it described tag-as-truth and referenced a
  `release.yml` workflow and an auto-commit step that do not exist.

### Added
- **`BCSV_STRICT_VERSION` CMake option.** When on, a build that cannot verify its
  version against git fails rather than falling back. Enabled in every release
  and packaging workflow; off by default for local and tarball builds.
- **`scripts/check_versions.py`** — one implementation, used by developers and
  every CI workflow. Verifies the committed manifests, optionally cross-checks a
  git tag, and loads a **built** shared library to confirm the version it
  actually reports. Every packaging workflow now runs this against each native
  before uploading it, so the artifact is checked rather than the build inputs.
- A `version-consistency` job on `ci.yml` and `build-and-publish.yml` catches
  manifest drift on every push instead of at release time.
- Linux container build jobs now mark the workspace `safe.directory`, fixing the
  underlying git failure, and all packaging checkouts use `fetch-depth: 0` so
  tags are visible.

## [1.5.12] - 2026-08-21

Unity native packaging. No library or format changes.

### Fixed
- Linux natives are built in `manylinux_2_28` and link the C++ runtime
  statically, so the Unity package no longer requires a matching `libstdc++` or
  a glibc as new as the CI runner's.
- Windows natives link the static MSVC runtime, removing the Visual C++
  Redistributable requirement.

### Known issue
- Both Linux natives in this release report version `1.5.11`. Data written is
  fully portable — only the version stamp in the file header is wrong. Fixed in
  1.5.13.

### Added
- `unity/tools/build-windows.ps1` for local Windows plugin builds.
- Benchmarks are now optional at configure time (`-DBUILD_BENCHMARKS=OFF`).

---

## [1.5.11] - 2026-07-13

CSV converter rework: validated type inference with automatic widening (no more
silently zeroed cells), strict partial-row handling, per-column name/type
overrides, row/column selection — plus pybcsv wheels that now ship the full
native CLI tool suite.

### Added
- **pybcsv wheels bundle the full CLI tool suite.** `pip install pybcsv` now
  also installs all eleven BCSV tools (csv2bcsv, bcsv2csv, bcsvHeader,
  bcsvHead, bcsvTail, bcsvCast, bcsvSampler, bcsvValidate, bcsvRepair,
  bcsvCompare, bcsvGenerator) into the environment's scripts directory (on
  PATH in an activated venv), so Python users get the high-performance,
  version-matched toolchain with no compiler or CMake required. Programmatic
  access via `pybcsv.tools.run("csv2bcsv", ...)` / `pybcsv.tools.path(...)`.
  Adds ~5 MB to the wheel; opt out of a source build with
  `-DPYBCSV_BUILD_TOOLS=OFF`. (`sync_headers.py` now also copies
  `src/tools`/`src/shared` and the CLI11 header for standalone sdist builds.)
- **csv2bcsv: validated type inference with automatic widening.** Types are still
  inferred from a sample (default 1000 rows, configurable via `--sample N`, `0` =
  full pre-scan), but every row is now checked during conversion: a later cell
  that does not fit the inferred type triggers a full-file re-scan and one retry
  with the widened type (ints grow to int64/uint64, floats to double; numbers
  beyond those stay STRING with a warning; clearly non-numeric cells widen to
  STRING silently). Previously such cells were **silently written as 0**.
  Inference now parses integers exactly (values in `(int64 max, uint64 max]` become
  UINT64 instead of a lossy DOUBLE) and uses round-trip verification for
  FLOAT vs DOUBLE (the dead FLOAT16/FLOAT128 decimal-place heuristics are gone).
  Output is written via a temp file + atomic rename, so a failed conversion
  never destroys an existing output.
- **csv2bcsv: partial rows abort by default.** A row whose field count does not
  match the columns is treated as a corrupt-CSV indicator and stops the
  conversion with the offending row/line. `--skip-partial-rows` skips such rows
  and `--pad-partial-rows` pads short rows with empty cells; both always report
  the affected row count. Trailing all-empty fields (trailing delimiters)
  remain tolerated, and headerless files take their column count from the
  first data row with trailing empty fields trimmed (no more phantom trailing
  column).
- **csv2bcsv: `--skip-header`, `--names SPEC`, `--types SPEC`, `--tolerance`,
  `--strict`.** Names/types use the bcsvCast SPEC grammar (map form
  `0=int32,price=float,7:8=double` with index, range, or column-name keys; list
  form covering all columns, `auto` = infer). Forced types never widen: misfits
  clamp with a warning summary (bcsvCast `--static` semantics); `--strict`
  aborts instead. `--skip-header` consumes and discards the header row.
- **csv2bcsv & bcsv2csv: `--rows` / `--cols` selection** using the shared
  index-range grammar (`0:99,200,-10:`); `--cols` also accepts column names.
  bcsv2csv's `--firstRow/--lastRow/--slice` remain as legacy flags (stepping is
  still `--slice`-only) and conflict with `--rows`. csv2bcsv `--rows` addresses
  0-based data rows after the header and rejects negative indices (streaming).
- **bcsvCast: column names as SPEC keys and in `--cols`** (e.g.
  `--static 'price=float'`, `--cols temp`); numeric-looking names must be
  addressed by index.
- **CsvReader: raw-cells mode and parse-error visibility** — `readNextRaw()` /
  `rawCells()` expose split, untyped cells; `parseErrorCount()` counts typed-cell
  parse failures (previously an unprinted, per-cell-allocated message);
  `unquote()` is public/static. The UTF-8 BOM is now stripped for headerless
  files too, and `\r`-only lines are skipped like empty lines.
- Shared tool headers `src/tools/type_probe.h` (bcsvCast's `ColumnProbeState`,
  loss model, and the new CSV cell classifier/probe) and `src/tools/spec_parse.h`
  (SPEC grammar with name+index keys), plus direct unit tests
  (`tests/type_probe_test.cpp`).
- Third-party component notices (LZ4, xxHash, CLI11) are now reproduced in the
  `LICENSE` file and installed with the binaries (`share/doc/bcsv/LICENSE`).

### Fixed
- **CsvReader silently truncated out-of-range INT8/UINT8 cells** (e.g. `300` in an
  INT8 column stored as `44`): INT8/UINT8 now parse into their exact type and
  report out-of-range like the other integer widths (value stays the default 0,
  and the failure is visible via `parseErrorCount()`).

### Changed
- **CLI tools now use the CLI11 argument parser** (bundled under `include/CLI11-2.6.2/`,
  BSD-3-Clause). All 11 tools share a thin layer (`src/tools/cli_app.h`) for the
  `-V/--version` flag, `--help`, validation, and the common encoding options,
  replacing ~800 lines of hand-rolled per-tool parsing. Behavior and flags are
  preserved. CLI11 is a tools-only build dependency and is **not** installed with
  the library headers.
- **Argument-error exit codes** for the converter/inspection tools (csv2bcsv,
  bcsv2csv, bcsvHead, bcsvTail, bcsvHeader, bcsvSampler, bcsvGenerator) are now the
  parser's codes (non-zero) rather than always `1`. bcsvCompare, bcsvValidate,
  bcsvRepair, and bcsvCast keep their documented `2 = argument error` code.
- `--help` output leads with the tool description; the BCSV version is available
  via `-V/--version` (previously the version tag also prefixed `--help`).

---

## [1.5.10] - 2026-07-12

Includes MSVC/Windows build and test portability fixes.

### Added
- **Benchmark: `--no-validate` flag** — `bench_macro_datasets` can now time pure
  decode throughput (the default timed read loops include per-row validation,
  which understates decode speed several-fold — e.g. Flexible Delta reads
  1.15 M rows/s validated vs 7.0 M rows/s pure decode). Use for absolute
  claims and cross-format comparisons.
- **Benchmark: measurement methodology documented** — noise-floor study
  (`docs/archive/NOISE_FLOOR_2026-07-12.md`) quantifying repetition noise,
  warm-up effects, and the parallel-vs-solo regime offset; rules of thumb in
  `benchmark/README.md`; generated reports footnote the mixed-generator
  compression column and the validation-inclusive read timings.
- **NaN/±Inf bit-exactness guarantee, tested and documented** — the binary
  format round-trips every IEEE-754 bit pattern (NaN payloads, ±Inf, signed
  zero, subnormals) through all codecs × both layout APIs; 17-test matrix in
  `tests/nan_inf_test.cpp`, guarantee documented in README and
  `docs/INTEROPERABILITY.md`.
- **pybcsv: `write_dataframe(nan_policy=...)`** — new default `"preserve"`
  writes float NaN through bit-exactly (previously coerced to `0.0` with a
  warning — a silent data corruption for legitimate NaN data). `"coerce"`
  restores the legacy behavior; `"raise"` rejects NaN/None (equivalent to
  `strict=True`, which is retained). Non-float columns are still coerced with
  a warning under `"preserve"` (BCSV has no null type). Handles pandas
  nullable Float dtypes (`pd.NA` → `NaN`).

- **Sanitizer presets** — `clang-tsan` and `clang-ubsan` CMake presets
  (ThreadSanitizer / UndefinedBehaviorSanitizer, RelWithDebInfo). The batch
  codec's threading contract is documented in `docs/THREAD_SAFETY.md` and
  guarded by the TSan preset.
- **`--version` / `-V` flag for all CLI tools** — every tool now reports its name and
  the BCSV version (`<tool> (BCSV <version>)`) plus copyright/license. The same version
  tag is also printed as the header of each tool's `--help` output. Shared helpers
  (`programName`, `versionTag`, `printVersion`) live in `src/tools/cli_common.h` to
  avoid duplication.
- **`bcsvCast` CLI tool** — generalizes column re-typing with four modes: `--scan`
  (report the smallest lossless type per column, read-only), `--optimize`
  (auto-derive and apply — the former `bcsvNarrowType` behavior), `--static SPEC`
  (apply caller-chosen types, saturating/rounding lossy cells), and `--dynamic SPEC`
  (apply a SPEC per column, skipping any column that would lose data). Adds a quoted
  type SPEC grammar (`'0=int32,7:8=float'` map form or `'int32,uint64,…'` positional
  list) with canonical + short type aliases, `--tolerance` (absolute epsilon; a larger
  tolerance lets `--optimize` narrow more aggressively — `|orig − new| ≤ tol` counts as
  lossless), and `--json` output (with a ready-to-reuse `suggested_spec`).
  Default mode: `--optimize` when an output path is given, else `--scan`.

### Changed
- **`bcsvNarrowType` removed — replaced by `bcsvCast`** (breaking, tooling). Migration:
  `bcsvNarrowType in out` → `bcsvCast in out` (or `--optimize`); `--stringsToValue` →
  `--string-to-value`; all other flags (`--cols`, `-o`, `--in-place`, `--overwrite`,
  `-v`) are unchanged. Library and wire format are unchanged (patch release).
- **`bcsvCast` apply always writes an output** — a no-op plan now still produces the
  output file (previously `bcsvNarrowType` skipped the write when nothing narrowed),
  so pipelines get a deterministic output path.

- `bcsv2parquet`: corrected the `--row-group-size` help text (the parameter is
  applied per streamed batch and is honored, not ignored).
- Documented `parquet2bcsv`/`bcsv2parquet` (usage, schema mapping, limitations) in
  the Python README; hardened the conversion + narrowing test suites with
  per-element, multi-batch, collision, ordering, empty-file, type/value-fidelity,
  and packet-size regression tests.

### Fixed
- **Batch codec: lost-wakeup hang on close** — `request_stop()` sets the stop
  flag outside the codec mutex, so the stop callback's CV notification could
  land while the background thread held the mutex between its (pre-stop)
  predicate check and going to sleep; the notification was lost and `close()`
  blocked forever in `join()`. Readily reproduced by rapid open()+close()
  cycles under load (empty-file tests hung ~30 % of parallel CI runs). The
  callback now takes the mutex before notifying.
- **Direct access: corrupt neighbor packets no longer poison valid reads** —
  the packet-checksum validation added earlier in this release read *through*
  the terminator into the next packet, so corruption in packet N+1 made the
  fully valid packet N unreadable; and a checksum failure left stale row-cache
  metadata that could serve the corrupt packet's rows under the previous
  packet's indices (or index out of bounds). New codec entry point
  `finishPacketRead()` consumes terminator + checksum and stops; the row cache
  is invalidated before any mutation.
- **Writer: rejected oversized rows poison the codec state — now enforced** —
  the `MAX_ROW_LENGTH` check runs after the serializer has committed the row
  into the ZoH/Delta reference state, so continuing to write after the throw
  silently corrupted the stream (a retry became a 0-byte ZoH repeat). The
  writer now refuses further rows until `flush()` resynchronizes at a packet
  boundary (or the file is closed; rows written before the rejection stay
  valid).
- **Writer: disk-full is reported for small (fully buffered) files** —
  `close()` now flushes before inspecting stream state and throws on failure;
  previously the physical write happened inside `stream_.close()` after the
  check, and a full disk was completely silent. Sync packet codec also
  verifies its footer write (parity with the batch codec).
- **pybcsv: `nan_policy="preserve"` handles object columns with `pd.NA`** —
  an object-dtype column containing `pd.NA` with a float `type_hint` crashed
  with a raw `TypeError`; it is now converted (`pd.NA`/`None` → `NaN`) like
  nullable extension dtypes.
- **Static-layout ZoH/Delta: `-0.0` silently became `+0.0`** — change detection
  used IEEE `operator==`, which treats `-0.0 == +0.0`, so a sign flip was
  encoded as "unchanged" and the decoder held the previous `+0.0`. Both static
  codecs now compare bit patterns (`bcsv::bitEqual`), matching the dynamic
  layouts' `memcmp` semantics. Side benefit: repeated NaN rows now compress
  via ZoH hold instead of being re-serialized every row (`NaN != NaN`).
- **Delta002: no FoC predictions through NaN arithmetic** — the encoder now
  declines first-order-constant encoding when the prediction is NaN, because
  NaN *payload* propagation through `prev + grad` is implementation-defined
  and the decoder recomputes that expression; the XOR-delta path taken instead
  is bit-exact on every platform. Encoder-only change, wire format unchanged.
- **csv2bcsv: a single `nan` cell no longer forces a column to DOUBLE** —
  the float-compatibility probe (`(double)(float)v != v`) is always true for
  NaN; non-finite values are now skipped (`std::isfinite` guard).

- **Writer now enforces `MAX_ROW_LENGTH`** — `writeRow()` throws when a serialized
  row exceeds the 16 MiB format limit. Previously the writer happily produced
  files that every read path rejects (and a row length could in principle
  collide with the packet terminator marker).
- **Flat001 no longer writes uninitialized memory for oversized strings** — the
  serialize pre-scan now clamps each string to `MAX_STRING_LENGTH` (64 KiB, the
  documented truncation), so the emitted row span contains exactly the bytes
  written. Previously a string > 64 KiB left uninitialized heap bytes in the
  row (written to disk — an information leak) and desynced the row framing.
- **Delta002 rejects invalid header length codes** — crafted input could
  declare more delta bytes than the column type holds, causing undefined
  behavior (shift past 64-bit width). Two-layer fix: `decodeDelta()` clamps
  its loop bound (total by construction — UB impossible regardless of caller;
  the provable trip count also lets the compiler fully unroll the loop), plus
  a cold-path validation that reports malformed files cleanly. Net effect
  measured **faster** than the unchecked baseline (decode −6 %, file-level
  delta reads +3.8 %); methodology and variant comparison in
  `docs/archive/B2_VALIDATION_COST_INVESTIGATION.md`.
- **Direct access validates packet checksums** — `ReaderDirectAccess::loadPacket()`
  now consumes the packet terminator + checksum for synchronous packet codecs,
  so random access rejects the same corrupt packets a sequential read would
  (the batch codec already validated whole packets on seek).
- **Hostile-input hardening** — `FileFooter::read()` validates `start_offset`
  before use (a crafted value < 28 underflowed `size_t`; large values could
  trigger multi-GiB allocations); the batch codec bounds declared packet sizes
  by the file header's packet size instead of the absolute 1 GiB limit (a
  40-byte crafted file could previously trigger ~2 GiB of allocations);
  `FileHeader` enforces a cumulative column-name cap (`MAX_HEADER_NAME_BYTES`,
  16 MiB) symmetrically on write and read.
- **Zero-length UB fixes** — `Row::clear()` and `Bitset::readFrom()/writeTo()`
  no longer call `memset`/`memcpy` with null pointers on empty layouts/bitsets
  (flagged by UBSan; full test suite is now UBSan-clean).
- **Compile-time endianness guard** — the wire format is little-endian;
  `definitions.h` now refuses to compile on big-endian targets instead of
  silently producing incompatible files. Stale comments fixed (packet-header
  checksum coverage, terminator value).
- **Benchmark: expected static-layout skips no longer fail the run** —
  profiles without a compile-time `LayoutStatic` reported `status: "error"`
  and forced exit code 1 (every full macro run "failed" cosmetically). They
  now report `status: "skipped"` and the exit code is 0 when only skips occur.
- **Batch codec: silent loss of the last packet on footer-less (crashed) files** —
  the background pre-read thread and the reader main loop raced on the shared
  stream state (`Reader::readNext()` polled `stream_.good()` while the background
  thread was reading). On crash-recovered files without a footer this dropped
  every row of the final complete packet; under ThreadSanitizer the reader could
  deadlock. `Reader::readNext()` now queries liveness through the codec
  (`FileCodecDispatch::readGood()`); the batch codec answers from main-thread-owned
  state and its background thread restores a defined stream state on every exit.
  Regression tests: `tests/batch_codec_recovery_test.cpp`.
- **Batch codec: data race on the background exception slot** — `bg_exception_`
  was read/written without synchronization (UB; errors could be missed). It is
  now guarded by the codec mutex and checked only at packet boundaries, flush,
  and finalize — never on the per-row fast path.
- **Batch codec: background write failures could be swallowed at close** —
  `finalize()` now rethrows a pending background exception unconditionally
  before writing the footer (a file with a failed packet never gets a clean
  footer), and verifies the footer write itself. `Writer::close()` records the
  error in `getErrorMsg()`, performs full cleanup, then propagates the exception.

- **`bcsvCast` double→int64/uint64 boundary (inherited from `bcsvNarrowType`)** —
  the range check compared against `static_cast<double>(INT64_MAX)`/`UINT64_MAX`,
  which round up to 2⁶³/2⁶⁴, so a value of exactly 2⁶³/2⁶⁴ passed the guard and
  overflowed (UB) on cast. Both the scan ladder and the coercion path now exclude
  `≥ 2⁶³` / `≥ 2⁶⁴` strictly.
- **parquet2bcsv/bcsv2parquet: FixedSizeList columns were transposed** — element
  `i` of a fixed-size list was extracted as a contiguous block
  (`child[i*N:(i+1)*N]`) instead of a strided per-element gather, scrambling the
  flat BCSV columns and corrupting streamed round-trips when read/write batch
  boundaries differ. Both the flatten and unflatten paths now use the correct
  (offset-safe) strided transform.
- **parquet2bcsv: name-collision escaping was one-way** — a struct path escaped to
  `a_.b` (because a literal `a.b` column existed) failed to extract with
  `Column 'a_' not found`. Escape suffixes are now stripped when navigating.
  `bcsv2parquet --unflatten` now fails loudly on truly ambiguous collisions instead
  of silently merging columns.
- **bcsv2parquet: `--columns` reordering was ignored on the default (unflatten)
  path** — output followed file order and disagreed with `--no-unflatten` and the
  empty-file fallback. The requested column order is now honored consistently.
- **parquet2bcsv: null-rejection reported a wrong (sometimes negative) row number**
  for sliced arrays with a non-zero offset. Null location is now offset-safe.
- **bcsvNarrowType: `--stringsToValue` could narrow strings to `FLOAT` losing
  precision** — the string path skipped the `double->float` round-trip check, so e.g.
  `"0.1"` became `0.1f`. It now falls back to `DOUBLE` when a value doesn't survive
  float32.
- **bcsvNarrowType: signed columns flipped to same-width unsigned for 0 bytes saved**
  — an all-non-negative `INT8/16/32` was "narrowed" to `UINT8/16/32` (a pointless
  signedness change). Same-width lateral flips are now suppressed (mirrors the
  existing `INT64->UINT64` guard).
- **bcsvNarrowType: source packet/block size was not preserved** — conversion reset
  the packet size to the default; it now reuses the input file's packet size,
  honoring the encoding-preservation invariant.

## [1.5.8] - 2026-07-04

### Added
- **CLI: `parquet2bcsv` and `bcsv2parquet`** — Streaming Parquet <-> BCSV conversion
  tools. `parquet2bcsv` converts Parquet files to BCSV with schema flattening,
  type widening (float16 -> float32), and NULL rejection. `bcsv2parquet` converts
  BCSV back to Parquet with optional schema unflattening, column selection, and
  row slicing. Both support `--benchmark` and `--json` timing output.

### Fixed
- `bcsvNarrowType` and `bcsvCompare` were missing from the CMake `install()` target;
  `bash scripts/install.sh` now deploys both tools.
- **bcsv2parquet: `--row-group-size` was ignored** — The CLI flag was accepted but
  silently discarded with a warning. The parameter is now passed through to
  `ParquetWriter.write_batch()`.
- **parquet2bcsv: nested field names ending with '_' were not rejected** — A Parquet
  struct field like `loc_` with child `lat` would flatten to `loc_.lat` which bypassed
  the trailing-underscore check. The check is now enforced on every path component
  in both flat and nested schemas.
- **bcsv2parquet: dead code after return** — Removed unreachable `unflatten_batch`
  call after function return.

### Changed
- **CLI: `bcsvNarrowType` argument redesign** — Mode is now inferred from positional
  arguments: `bcsvNarrowType INPUT` analyzes, `bcsvNarrowType INPUT OUTPUT` converts.
  The `--analyze` and `--convert` flags and `-f/--force` were removed (`-o/--output`
  is kept as an alias for the output positional). Added `--in-place` for in-place
  conversion (temp + atomic rename), `--overwrite` to permit replacing an existing
  output (an existing output now errors without it), and `--cols SPEC` to restrict
  narrowing to selected column indices (e.g. `0:3,5,7:-1`, negative indices count
  from the end).
- CLI: Promoted the index-range parser (`IndexRangeSet` / `parseIndexRanges`) into
  `cli_common.h`; `bcsvCompare` now shares it.

## [1.5.7] - 2026-04-19

### Fixed
- **C++: Writer codec/flag mismatch** — When `DELTA_ENCODING` was passed in `FileFlags` but the
  Writer's compile-time codec was `RowCodecFlat001`, the file header advertised delta encoding
  while rows were serialized as flat. The Reader's runtime dispatch (`RowCodecDispatch`) would
  select Delta002 for deserialization, causing data corruption after ~128 rows and
  "Buffer too small for string payload" crashes. `Writer::open()` now strips row-codec flags
  from user input and sets them exclusively via `RowCodecFileFlags<CodecType>`, guaranteeing the
  header always matches the actual codec.
- CLI: `withWriter()` in `cli_common.h` now uses explicit `WriterFlat<>` for the flat codec
  path instead of bare `Writer<>`, ensuring `--row-codec flat` produces flat-encoded files
- Tests: `CoverageGapsTest.Delta002SpecialFloats_FullFileIO` now uses explicit
  `Writer<Layout, RowCodecDelta002<Layout>>` instead of the default Writer (was accidentally
  testing flat, not delta)
- Tests: Adjusted file-size regression threshold in `Ref_WriteThroughFileRoundTrip` from 1000
  to 500 bytes (delta encoding produces smaller files)
- Python: Synced Python include headers with main library headers

### Changed
- **C++: Default row codec is now Delta002** — `Writer<Layout>` uses `RowCodecDelta002` as its
  default template parameter instead of `RowCodecFlat001`. All new files written with the default
  Writer get delta encoding automatically. Use `WriterFlat<Layout>` for explicit flat encoding.
- C++: Added `ROW_CODEC_FLAGS_MASK` constant to `definitions.h` for safe flag manipulation
- Docs: README, ARCHITECTURE.md version references updated to 1.5.7

## [1.5.6] - 2026-04-19

### Added
- Docs: Architectural Decision Records system (`docs/adr/`) with 5 initial ADRs covering
  error model, version checks, endianness, uint32_t offsets, and VLE buffer strategy
- CI: Dependabot configuration for weekly GitHub Actions version updates (`.github/dependabot.yml`)
- C++: ColumnType bounds validation on file read — rejects values outside the defined enum range
- C++: Packet size validation on file read — rejects values outside `MIN_PACKET_SIZE..MAX_PACKET_SIZE`
- C++: Debug assertion in Delta002 serialize loop to catch buffer overruns during development

### Changed
- C++: `Writer::open()` default flags changed from `NONE` to `BATCH_COMPRESS` — new files
  use packet-mode compression by default, harmonizing with Python and C# bindings
- CLI: `csv2bcsv`, `bcsvGenerator`, `bcsvSampler` now use `DEFAULT_PACKET_SIZE_KB` constant
  instead of hard-coded `64`
- CI: All 9 GitHub Actions pinned to commit SHAs for supply-chain security
- CI: Cache keys now use `hashFiles('**/CMakeLists.txt')` to bust on any CMakeLists.txt change
- CMake: Warning/error flags wrapped with `$<BUILD_INTERFACE:...>` to avoid leaking into
  downstream consumers (except `-fexperimental-library` needed by Apple targets)
- Docs: README, ARCHITECTURE.md, SECURITY.md version references updated to 1.5.6
- Docs: SKILLS.md and copilot-instructions.md updated with ADR references

### Removed
- CMake: Removed dead-end `ninja-asan` and `ninja-coverage` presets from CMakePresets.json
  (no CI jobs used them)

## [1.5.5] - 2026-04-19

### Fixed
- CMake: `GetGitVersion.cmake` now uses `CMAKE_CURRENT_SOURCE_DIR` instead of `CMAKE_SOURCE_DIR`,
  fixing version detection when bcsv is consumed via `FetchContent` or `add_subdirectory`
- Python: pybcsv wheels on PyPI now embed the correct version instead of `0.0.0` — added `VERSION.txt`
  file as single source of truth for non-git builds (sdist, FetchContent without git tags)
- CMake: `install(TARGETS ...)` for CLI tools is now guarded by `if(BUILD_TOOLS)`, preventing
  configure failure when `BUILD_TOOLS=OFF`
- CI: Fixed C++ CI failures on Windows MSVC and macOS Apple Clang — `python3` replaced with
  portable `python` command, and `Python3_ROOT_DIR` hint added to CMake configure step to ensure
  CTest uses the same Python interpreter as pip

## [1.5.4] - 2026-04-12

### Fixed
- C++/Python: Default packet size corrected from 64 KB to 8 MB (`DEFAULT_PACKET_SIZE_KB = 8192`)
  — `Writer::open()` `blockSizeKB` default, pybcsv `Writer.open()` default, and `write_columnar_core`
    all now consistently use the new named constant

## [1.5.3] - 2026-03-22

### Fixed
- Unity: `BCSV.asmdef` now sets `allowUnsafeCode: true` for Span-based BcsvRow array accessors

## [1.5.2] - 2026-03-22

### Fixed
- Unity: `ColumnDefinition` reverted from `readonly record struct` to `readonly struct` for C# 9.0 / Mono compatibility
- C#: `BcsvColumns.WriteColumns` now accepts an `overwrite` parameter (default `false`)
- C#: `PtrToStringAuto` helper for cross-platform filename marshalling (Windows `wchar_t*` vs Unix `char*`)

## [1.5.0] - 2026-03-22

### Changed
- C++: Unified library version and file format version — single version from git tags stamped into every `.bcsv` header (see VERSIONING.md)
- C++: Version-gated codec registry — `resolveRowCodecId(fileMinor, flags)` and `resolveFileCodecId(fileMinor, ...)` enable backward-compatible codec selection from file header
- C++: `static_assert` guardrails on `ROW_CODEC_COUNT` / `FILE_CODEC_COUNT` break the build when a codec enum is added without updating the registry
- Docs: VERSIONING.md rewritten with A/B/C compatibility rules and Codec Registry section
- Docs: ARCHITECTURE.md codec dispatch section updated for version-gated selection
- Docs: SKILLS.md codec recipe added ("Adding a New Codec — Version-Gated Registry")

### Removed
- C API: `bcsv_format_version()` — superseded by unified `bcsv_version()` (library = format)
- C#: `BcsvVersion.FormatVersion` property and its P/Invoke binding

### Added
- C++: Delta002 row codec now supports `LayoutStatic` (compile-time static layouts) — full serialize/deserialize with recursive template iteration, multi-bit headers, ZoH/FoC/VLE delta tiers
- Benchmark: Delta002 codec included in all 14 macro benchmark profiles for both Flexible and Static layouts
- Benchmark: `--codec=delta` and `--codec=primary` (Dense + ZoH + Delta) selection modes
- Benchmark: unified measurement campaign data generator (`generateTimeSeries`) with 70% active / 30% standstill pattern for fair codec comparison
- Benchmark: codec recommendation table in report output
- Benchmark: Delta mode aliases and interleaved comparison metrics in Python reporting
- Test coverage: 8 new LayoutStatic Delta002 tests (round-trip, ZoH, FoC, all-types, file I/O, reset)
- Test coverage: version compatibility, architecture boundaries, Unicode, Delta002 special floats, golden-file wire format, VLE malformed encoding, crash resilience expansion (Cycle 5)
- Python: type stubs (.pyi), strict NaN mode for `write_dataframe()`, `pathlib.Path` support, `__repr__` methods (Cycle 4)
- C#: complete P/Invoke array declarations for all numeric types (Cycle 3)

### Removed
- Benchmark: `--tracking` CLI flag, `TrackingSelection` enum, and all related dead code from `bench_macro_datasets`
- Benchmark: `--macro-tracking` flag from `run.py` orchestrator
- Benchmark: `_TRK_SUFFIX` legacy label stripping regex from `constants.py`
- CLI: `--no-zoh` deprecated alias from `csv2bcsv`
- CLI: `--no-batch`, `--no-delta`, `--no-lz4` deprecated aliases from `bcsvSampler`
- C++: unused `bool silent` parameter from `PacketHeader::read()`
- Docs: stale "tracking" references from ARCHITECTURE.md, README.md, benchmark/README.md

### Fixed
- C++: string exceeding `MAX_STRING_LENGTH` now throws `std::length_error` instead of silent truncation (Cycle 2)
- C++: `Writer::close()` detects I/O errors during footer write (Cycle 2)
- C++: Sampler VM stack underflow guard (Cycle 2)
- C++: ZoH001 `reset()` clears reference state (Cycle 2)
- C++: Sampler compiler guards against string pool uint16_t overflow (Cycle 2)
- C#/Unity: added finalizers to all IDisposable classes (Cycle 3)
- Unity: replaced `PtrToStringAnsi` with `PtrToStringUTF8` at 6 locations (Cycle 3)
- Unity: added `[Preserve]` attributes for IL2CPP compatibility (Cycle 3)
- Docs: fixed broken URLs, corrected forward-compatibility documentation (Cycle 1)
- CI: benchmark workflow scoped ctest to only run built targets (exclude examples/pytest)
- CI: pybcsv publish workflow added `skip-existing` to PyPI publish step
- Unity: double-free in `BcsvRowBase.Layout` (now uses non-owning handle)
- Unity: replaced `UIntPtr.MaxValue` with .NET Standard 2.1 compatible cast

### Added (Unity / CI)
- Unity: UPM package structure (`package.json`, assembly definition, Samples~, .meta files)
- Unity: `FileFlags` enum entries: `NoFileIndex`, `StreamMode`, `BatchCompress`, `DeltaEncoding`
- CI: `unity-package.yml` — multi-platform native builds (win-x64, linux-x64/arm64, osx-arm64) with `.tgz` packaging
- CI: `upm-branch.yml` — auto-updates `upm` branch with pre-built native binaries for Git URL installs

---

## [1.4.3] - 2026-03-14

### Fixed
- CI: remove `branches-ignore` from release.yml to stop phantom failures

## [1.4.2] - 2026-03-13

### Fixed
- CI: smoke test uses `mkdtemp` to avoid file-exists error

## [1.4.1] - 2026-03-09

### Fixed
- CI: upgrade macOS to macos-15 runners (macos-14 deprecated July 2026)

## [1.4.0] - 2026-03-09

### Added
- Python: nanobind migration with Arrow C Data Interface, cross-platform CI
- Python: Polars integration via Arrow zero-copy (`read_polars`, `write_polars`)
- Python: `ReaderDirectAccess` for O(1) random access by row index
- Python: Sampler support (bytecode VM filter/projection)
- Python: CSV interop (`from_csv`, `to_csv`)

### Changed
- CI: use `uv` build frontend for Linux wheel builds
- Centralized `charconv` compatibility into `std_charconv_compat.h`

### Fixed
- macOS: Apple libc++ compatibility for `from_chars`/`to_chars`, `constexpr`, `static_assert`

## [1.3.0] - 2026-03-08

### Added
- Python (pybcsv): complete PyPI package with 128 tests, 22 exports, 4 examples
- Python: pandas DataFrame integration (zero-copy for numerics)

## [1.2.0] - 2026-02-28

### Changed
- Refactored FileCodec concept — slimmer Writer/Reader, internalized buffers & packet lifecycle
- Delta002 row codec with VLE encoding
- Footer index for random access

### Added
- xxHash64 checksums for data integrity
- Streaming LZ4 compression (batch mode)
- New PacketHeader format

## [1.1.2] - 2025-10-13

### Changed
- Updated ToDo.txt with benchmarking insights and streaming analysis

## [1.1.1] - 2025-10-04

### Added
- Python: `count_rows()` method

## [1.1.0] - 2025-10-04

### Added
- CLI tools: `bcsvHead`, `bcsvTail`, `bcsvHeader`

### Fixed
- Compiler issue in `bcsv_c_api.h`

## [1.0.3] - 2025-10-01

### Fixed
- CI: trigger on tag pushes for releases

## [1.0.2] - 2025-10-01

### Fixed
- CI: fetch Git tags for setuptools-scm version detection

## [1.0.0] - 2025-09-28

### Added
- Initial public release
- C++20 header-only library with streaming row-by-row I/O
- C API (`bcsv_c_api`) for language bindings
- Flat001 and ZoH001 row codecs
- Stream and packet file codecs
- 9 CLI tools (csv2bcsv, bcsv2csv, bcsvSampler, bcsvGenerator, bcsvValidate, bcsvHead, bcsvTail, bcsvHeader, bcsvRepair)
- Sampler bytecode VM for row filtering and column projection
- GTest suite with crash resilience tests

---

[1.5.17]: https://github.com/webertob/bcsv/compare/v1.5.16...v1.5.17
[1.5.16]: https://github.com/webertob/bcsv/compare/v1.5.15...v1.5.16
[1.5.6]: https://github.com/webertob/bcsv/compare/v1.5.5...v1.5.6
[1.5.5]: https://github.com/webertob/bcsv/compare/v1.5.4...v1.5.5
[1.5.4]: https://github.com/webertob/bcsv/compare/v1.5.3...v1.5.4
[1.5.3]: https://github.com/webertob/bcsv/compare/v1.5.2...v1.5.3
[1.5.2]: https://github.com/webertob/bcsv/compare/v1.5.1...v1.5.2
[1.5.1]: https://github.com/webertob/bcsv/compare/v1.5.0...v1.5.1
[1.5.0]: https://github.com/webertob/bcsv/compare/v1.4.3...v1.5.0
[1.4.3]: https://github.com/webertob/bcsv/compare/v1.4.2...v1.4.3
[1.4.2]: https://github.com/webertob/bcsv/compare/v1.4.1...v1.4.2
[1.4.1]: https://github.com/webertob/bcsv/compare/v1.4.0...v1.4.1
[1.4.0]: https://github.com/webertob/bcsv/compare/v1.3.0...v1.4.0
[1.3.0]: https://github.com/webertob/bcsv/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/webertob/bcsv/compare/v1.1.2...v1.2.0
[1.1.2]: https://github.com/webertob/bcsv/compare/v1.1.1...v1.1.2
[1.1.1]: https://github.com/webertob/bcsv/compare/v1.1.0...v1.1.1
[1.1.0]: https://github.com/webertob/bcsv/compare/v1.0.3...v1.1.0
[1.0.3]: https://github.com/webertob/bcsv/compare/v1.0.2...v1.0.3
[1.0.2]: https://github.com/webertob/bcsv/compare/v1.0.0...v1.0.2
[1.0.0]: https://github.com/webertob/bcsv/releases/tag/v1.0.0
