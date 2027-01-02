# BCSV — ToDo / Roadmap

Open work only. What shipped is in `CHANGELOG.md`; older task histories and
measurement notes are in `docs/archive/`. No item has a release assigned unless it
says so.

## Deferred from 1.6.0

- **E2, per-packet min/max statistics**: an optional footer section per numeric
  column, so that time ranges and predicates can skip packets.
- **E6, sparse-column read API**: read a subset of the columns. 1.6.1 added a
  narrow decode mask for Delta002 (`Reader::setDecodeMask()`, used by pybcsv
  `columns=`), which skips decoding unselected columns but still reads and
  decompresses whole packets; other row codecs still decode the whole row, and
  real I/O savings need Packet002.
- **Pipes in the other languages**: `Reader::open(std::istream&)` and its counterpart of
  the writer (1.6.1) are C++ only.
- **E14, read-ahead and strided reads** (requested for real-time replay in Unity):
  - The batch codec reads ahead, except for the first packet boundary of a file.
    Starting its thread in `setupRead` is wrong, because `ReaderDirectAccess`
    reads the footer from the same stream; starting it at the first sequential
    `readNext()` could work and needs ThreadSanitizer tests.
  - The other file codecs do not read ahead at all.
  - "Every Nth row" could be a thin layer on `ReaderDirectAccess`; packets are
    still decompressed whole.
- **Column hints**: `index`, `volatile`, `monotonic` and `ordered` are stored, but
  no encoder uses them yet. A hint may only influence the encoder.
- **Unity on Windows ARM64**: the package ships no native library for it.
- **Small floats in `BcsvRecorder` and `BcsvPlayer`**: there are no channels of
  these types.

## 1.7.0 (the next feature lane; formerly `2.0.0-dev`, nothing requires it)

The former `2.0.0-dev` work (unified `_u` C file API, standard LZ4-frame CSV,
removal of the legacy `bcsv_csv_*` family) is rebased onto the 1.6.1 tag and
becomes the basis of this lane (branch `1.7.0-dev`). Reserved items:

- **Packet002, hybrid row-columnar packets**: transpose a packet to per-column
  chunks when it is flushed. Measured on transposed Delta002 output: 16 to 18 %
  smaller on top of zstd. No offset table is needed for the payload, because the
  header gives every length; one is needed if the header is transposed too, which
  real sparse-column reads require. Byte-stream split made the files larger here:
  measure each encoding. To consider with it: a null type, a statement on
  endianness, and the magic `BCS2`.

If Packet002 is only one more file codec behind unchanged APIs, it can be a minor
release.

## Backlog

- Columnar read and write: move it from the C API layer into the C++ library
  (there are three implementations).
- Is the ZoH writer still needed beside `delta_sparse`? Its files stay readable
  either way.
- Sampler: wildcards, index-based conditions; performance phase 2. Arithmetic of
  integers wraps around, also `a - b` of unsigned columns in a selection (as in
  1.6.0); bcsvSed has an exact variant, which a selection could use, too.
- CLI tools: ideas for `bcsvInspect` (validate, repair and info in one), `bcsvMore`, `bcsvCat`, and
  `bcsvCatalog` (the metadata of a directory tree in one BCSV file, for repeated searches).
- `bcsvMerge`: merge rows also if one side added or reordered columns.
- `bcsvGrep`: search the packets of one file with several threads, if the condition has no `X[-1]`.
- C# and Unity: SafeHandle or finaliser fallback; Unity UTF-8 and IL2CPP
  readiness.
- pybcsv free-threaded wheels (`cp314t`): build the extension with nanobind's
  `FREE_THREADED` marker after proving the binding paths safe without the GIL,
  then add `cp314t-*` to `[tool.cibuildwheel] build` in `python/pyproject.toml`.
- CI: the wheel test job installs under one Python 3.12 whatever the matrix
  built. Drop it, or make it a check of the newest version.
- `bench_macro_datasets`: a profile that ends in an exception (`mode == "ERROR"`)
  does not fail the run.
- googlebenchmark headers fail `-Werror` with Clang 21 (`__COUNTER__`): pin a
  newer one, or pass `-Wno-c2y-extensions` to the fetched targets only.
- Line endings: the sources mix CRLF and LF.
- Platforms: performance on STM32, Zynq, Versal and Kria.
- Performance: SIMD serialisation loops, branch prediction, generated code, after
  Packet002; multithreaded filter pipelines.
