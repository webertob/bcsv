# Cross-language matrix

Every writer (C++, C, Python, C#, Unity) and every reader gives the same values and metadata. CI jobs share no files,
so the suites meet in committed fixtures: each writer must reproduce them, each reader must read them.

| File | |
|---|---|
| `data.tsv` | names, types and 20 rows, as text; `nan` is the positive quiet NaN |
| `files/<row codec>_<file codec>.bcsv` | those rows with metadata, creation time 1700000000, packet size 64 KiB, `flush()` after row 8 |
| `files/…_plain.bcsv` | without metadata |
| `files/<row codec>_v15.bcsv` | `<row codec>_packet` downgraded to 1.5: metadata dropped, small floats as FLOAT |
| `golden.tsv` | rows and digests of every file in `tests/golden/data` |

`frozen-1.6.0-rc.1/` holds copies of `files/`, taken when the 1.6 format was frozen. The C++ suite reads them as it reads `files/`;
never regenerate them.

Uncompressed and zstd files are compared byte by byte (invariant 12), except for the patch byte of the version and the
header checksum, which change with a patch release. LZ4 files are compared by value.

A digest is CRC-32 (as `zlib.crc32`) over the cells, row by row: bool 1 byte; integers and doubles little-endian; floats, also the
16- and 8-bit ones, as 4 bytes of a float; strings as a 32-bit length and the bytes; NaN as the positive quiet one.

`golden.tsv` has four digests, because the bindings cannot hand out every string that some golden files hold:

| Column | Suite | A string |
|---|---|---|
| 1 | C++ | as it is |
| 2 | C | ends at its first NUL |
| 3 | Python | that is not UTF-8 raises `UnicodeDecodeError`: the length 0xFFFFFFFF and no bytes |
| 4 | C#, Unity | ends at its first NUL; if it is not UTF-8 it arrives with U+FFFD: as in column 3 |

| Suite | File |
|---|---|
| C++ | `tests/v16/cross_language_test.cpp`, also the generator |
| C | `tests/bcsv_c_api_matrix_test.c` |
| Python | `python/tests/test_cross_language_matrix.py` |
| C# | `csharp/tests/Bcsv.Tests/BcsvCrossLanguageTests.cs` |
| Unity | `unity/Tests/Editor/BcsvCrossLanguageTests.cs` |

Regenerate after an intended change of the format, the vendored zstd or the fixtures:

```bash
BCSV_WRITE_MATRIX=1 build/ninja-debug/bin/bcsv_gtest --gtest_filter='CrossLanguage.*'
```
