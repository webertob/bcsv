# PyBCSV Test Suite

Pytest/unittest suite for the Python bindings (`pybcsv`). It validates the
native extension, type conversions, codec/flag behavior, Arrow/pandas/Polars
integration, Parquet conversion, crash/unclosed-file handling and bundled CLI
tools. Optional dependencies (pandas, pyarrow, polars) are guarded; tests that
need them skip when they are not installed.

## Running Tests

Install a build with test extras (from the repository root):

```bash
python -m venv .venv
.venv/bin/python -m pip install -e "python[test,pandas,arrow,polars]"
# Or against a built wheel: pip install "pybcsv[test,pandas,arrow,polars]"

# From repository root
python -m pytest python/tests/ -v

# From python/
cd python && python -m pytest tests/ -v

# One module / one test
python -m pytest python/tests/test_pybcsv_sampler.py -v
python -m pytest python/tests/test_pybcsv_core.py -k layout -v

# Coverage
python -m pytest python/tests/ --cov=pybcsv --cov-report=html
```

`PYTHONPATH` is handled by `conftest.py`, which prefers an installed extension
with `_BINDINGS_AVAILABLE` and otherwise adds `python/` to `sys.path`. Never
install an editable `pybcsv` into the user site (`~/.local`); see
[`../../python/README.md`](../README.md#developing-from-a-checkout) and
[`../../VERSIONING.md`](../../VERSIONING.md).

In CI, the `pybcsv` job in `.github/workflows/ci.yml` runs the suite, and
cibuildwheel's test step runs `pytest {package}/tests/ -x -q --tb=short` per
wheel. There is no `run_all_tests.py` runner any more; invoke pytest directly.

## Test Modules

| Module | Covers |
|--------|--------|
| `test_basic_functionality.py` | Core layout/read/write, all types, context managers, compression, file operations |
| `test_count_rows.py` | `Reader.count_rows()` with footer and footer-less/complete-packet files |
| `test_cross_language_matrix.py` | The Python side of `tests/matrix/`: fixtures written and read, golden files, downgrade to 1.5 |
| `test_csv_writer_reader.py` | `CsvWriter`/`CsvReader` round-trips, delimiters, decimal separator, errors |
| `test_cycle4_python_hardening.py` | `strict=True`/NaN mode, `pathlib.Path` support, `__repr__` |
| `test_data_types.py` | Per-type value handling and round-trips |
| `test_default_compression_level.py` | Every writer entry point defaults to `DEFAULT_COMPRESSION_LEVEL` (6) |
| `test_flush_async.py` | `Writer.flush(wait=False)` non-blocking flush semantics |
| `test_interoperability.py` | Python ↔ C++ tool/file interoperability (needs built tools) |
| `test_interrupted_files.py` | Interrupted recordings: every reader returns the complete rows without an error |
| `test_metadata_convert.py` | Metadata, creation time, `has_footer()` and `convert_file()` |
| `test_minimal_string.py` | Large string/row-size edge cases |
| `test_parquet_conversion.py` | Parquet flatten/unflatten, schema mapping, null policies |
| `test_parquet_metadata.py` | Metadata of Parquet conversions, null restore, `read_to_arrow(dictionary=True)`, `import_companion()` |
| `test_performance_edge_cases.py` | Boundary values, large datasets, memory/performance edge cases |
| `test_pybcsv_arrow.py` | Arrow C Data Interface (`read_to_arrow`, `write_from_arrow`) |
| `test_pybcsv_codecs.py` | Flat/ZoH/Delta codecs, `FileFlags`, version/metadata accessors, type round-trips |
| `test_pybcsv_columnar.py` | `read_columns` / `write_columns` columnar I/O |
| `test_pybcsv_core.py` | Core API, layout/read/write/context managers/batch, pandas-gated tests |
| `test_pybcsv_direct_access.py` | `ReaderDirectAccess`: random access, `len`/`[]`, metadata accessors |
| `test_pybcsv_errors.py` | Missing/corrupt files, layout mismatch, wrong types, concurrent access, invalid args |
| `test_pybcsv_pandas.py` | pandas DataFrame round-trips, dtypes, missing values, Unicode, CSV conversion |
| `test_pybcsv_performance.py` | Batch vs individual operations, DataFrame I/O timing, memory efficiency |
| `test_pybcsv_polars.py` | `read_polars` / `write_polars` via Arrow |
| `test_pybcsv_sampler.py` | Sampler expressions, projection, compile results, iteration, modes, passthrough |
| `test_small_floats.py` | `FLOAT16` and both `FLOAT8` types through every way to write and read them |
| `test_streaming_bindings.py` | Arrow streaming: `read_arrow_batch`, `write_batch`, `iter_arrow_batches` |
| `test_tools.py` | Bundled CLI tools (`pybcsv.tools.run`/`path`); skips when tools absent |
| `test_unclosed_files.py` | Unclosed/cut files, footer rebuild, bulk readers vs footer/packet disagreement |
| `test_no_silent_value_change.py` | Every writer stores a value or raises (integer, BOOL, FLOAT range), "NA" texts in `from_csv`, reads without a row, bad CSV cells |
| `test_write_row_conversion.py` | `Writer.write_row()` Python-to-column conversion rules and errors |

`conftest.py` provides shared fixtures (`tmp_bcsv`, `tmp_dir`) and path setup.

## Dependencies

- Required: `pybcsv` (built extension), `numpy >= 1.19.0`, `pytest >= 6`
- Optional: `pandas >= 2` (pandas tests), `pyarrow >= 12` (Arrow/Parquet/streaming),
  `polars >= 0.20` (Polars tests)
- Interoperability/CLI-tool tests may require a built C++ tree (tools under
  `build/<preset>/bin/` or `build/bin/`); they skip or fail clearly when absent

## Troubleshooting

1. **`ModuleNotFoundError: No module named 'pybcsv'` / partially initialized module** —
   install the package or use the repository root with pytest; remove any stray
   editable install in `~/.local` (see `python/README.md`).
2. **Interoperability tests skipped/failing** — build the tools (`cmake --build build`)
   and ensure `bcsv2csv`/`csv2bcsv` are in the expected build `bin/` directory.
3. **Optional integration modules skipped** — install `pandas`, `pyarrow`, `polars`
   as needed; `test_parquet_tools.py` in CTest intentionally skips with exit code 5
   when pyarrow is absent.
4. **Permission/root fixtures** — the permission tests account for root in
   containers; run as a normal user or keep the test's temp-dir paths.

## Adding Tests

Choose the closest existing module (or create a focused one), use
`tmp_path`/`tmp_bcsv` for isolation, clean up temporary files, and include both
success and failure paths. Use descriptive names and assert exact values/types
where the binding contract is strict.
