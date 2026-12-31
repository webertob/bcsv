#!/usr/bin/env python3
"""
Pandas integration tests for PyBCSV.
Tests DataFrame roundtrips, dtype preservation, large datasets,
missing values, Unicode, column order, special values, compression,
CSV conversion, and error handling.
"""

# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

import contextlib
import os
import tempfile
import time
import unittest
import warnings
from unittest import mock

import numpy as np
import pytest

try:
    import pandas as pd

    HAS_PANDAS = True
except ImportError:
    pd = None
    HAS_PANDAS = False

import pybcsv


@unittest.skipUnless(HAS_PANDAS, "pandas not installed")
class TestPandasIntegration(unittest.TestCase):
    """Test pandas DataFrame integration with PyBCSV."""

    def setUp(self):
        self.temp_files = []

    def tearDown(self):
        for fp in self.temp_files:
            if os.path.exists(fp):
                os.unlink(fp)

    def _tmp(self, suffix=".bcsv"):
        fd, fp = tempfile.mkstemp(suffix=suffix)
        os.close(fd)
        os.unlink(fp)
        self.temp_files.append(fp)
        return fp

    def test_basic_dataframe_roundtrip(self):
        filepath = self._tmp()
        df_original = pd.DataFrame(
            {
                "id": [1, 2, 3, 4, 5],
                "name": ["Alice", "Bob", "Charlie", "Diana", "Eve"],
                "score": [95.5, 87.2, 92.1, 98.7, 89.3],
                "active": [True, False, True, True, False],
            }
        )
        pybcsv.write_dataframe(df_original, filepath)
        df_read = pybcsv.read_dataframe(filepath)

        self.assertEqual(len(df_read), len(df_original))
        self.assertEqual(list(df_read.columns), list(df_original.columns))
        pd.testing.assert_frame_equal(df_read, df_original, check_dtype=False)

    def test_dataframe_dtypes(self):
        filepath = self._tmp()
        df_original = pd.DataFrame(
            {
                "int8_col": np.array([1, 2, 3], dtype=np.int8),
                "int16_col": np.array([100, 200, 300], dtype=np.int16),
                "int32_col": np.array([1000, 2000, 3000], dtype=np.int32),
                "int64_col": np.array([10000, 20000, 30000], dtype=np.int64),
                "uint8_col": np.array([10, 20, 30], dtype=np.uint8),
                "uint16_col": np.array([1000, 2000, 3000], dtype=np.uint16),
                "uint32_col": np.array([100000, 200000, 300000], dtype=np.uint32),
                "uint64_col": np.array([1000000, 2000000, 3000000], dtype=np.uint64),
                "float32_col": np.array([1.5, 2.5, 3.5], dtype=np.float32),
                "float64_col": np.array([1.25, 2.25, 3.25], dtype=np.float64),
                "bool_col": np.array([True, False, True], dtype=bool),
                "string_col": ["hello", "world", "test"],
            }
        )
        pybcsv.write_dataframe(df_original, filepath)
        df_read = pybcsv.read_dataframe(filepath)

        self.assertEqual(len(df_read), len(df_original))
        self.assertEqual(list(df_read.columns), list(df_original.columns))
        for col in df_original.columns:
            if df_original[col].dtype == object:
                self.assertTrue(df_read[col].equals(df_original[col]))
            else:
                np.testing.assert_array_equal(
                    df_read[col].values, df_original[col].values
                )

    def test_empty_dataframe(self):
        filepath = self._tmp()
        df_empty = pd.DataFrame(columns=["id", "name", "value"])
        pybcsv.write_dataframe(df_empty, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(len(df_read), 0)
        self.assertEqual(list(df_read.columns), ["id", "name", "value"])

    def test_large_dataframe(self):
        filepath = self._tmp()
        n_rows = 10000
        df_large = pd.DataFrame(
            {
                "id": range(n_rows),
                "category": [f"cat_{i % 100}" for i in range(n_rows)],
                "value1": np.random.random(n_rows),
                "value2": np.random.random(n_rows),
                "active": [i % 2 == 0 for i in range(n_rows)],
            }
        )
        pybcsv.write_dataframe(df_large, filepath)
        df_read = pybcsv.read_dataframe(filepath)

        self.assertEqual(len(df_read), n_rows)
        self.assertEqual(list(df_read.columns), list(df_large.columns))
        pd.testing.assert_frame_equal(
            df_read.head(), df_large.head(), check_dtype=False
        )
        pd.testing.assert_frame_equal(
            df_read.tail(), df_large.tail(), check_dtype=False
        )

    def test_dataframe_with_missing_values(self):
        # Default nan_policy="preserve": float NaN round-trips bit-exactly;
        # non-float columns (which cannot represent None) are coerced with
        # a warning.
        filepath = self._tmp()
        df_with_na = pd.DataFrame(
            {
                "id": [1, 2, 3, 4],
                "name": ["Alice", None, "Charlie", "Diana"],
                "score": [95.5, np.nan, 92.1, 98.7],
                "active": [True, None, True, False],
            }
        )
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)  # non-float coercion
            pybcsv.write_dataframe(df_with_na, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(len(df_read), len(df_with_na))
        self.assertTrue(np.isnan(df_read["score"].iloc[1]))
        self.assertEqual(df_read["score"].iloc[0], 95.5)
        self.assertEqual(df_read["name"].iloc[1], "")  # coerced (no null strings)

    def test_nan_policy_preserve_floats(self):
        # Pure float frame: preserve must neither warn nor alter values;
        # NaN and +/-inf round-trip.
        filepath = self._tmp()
        df = pd.DataFrame(
            {
                "f64": [1.5, np.nan, -np.inf, np.inf, -0.0],
                "f32": np.array([np.nan, 2.5, np.inf, -np.inf, 0.0], dtype=np.float32),
            }
        )
        with warnings.catch_warnings():
            warnings.simplefilter("error", UserWarning)  # preserve must not warn
            pybcsv.write_dataframe(df, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        np.testing.assert_array_equal(df_read["f64"].to_numpy(), df["f64"].to_numpy())
        np.testing.assert_array_equal(
            df_read["f32"].to_numpy(dtype=np.float32), df["f32"].to_numpy()
        )
        # -0.0 must keep its sign bit
        self.assertTrue(np.signbit(df_read["f64"].iloc[4]))

    def test_nan_policy_preserve_nullable_float_dtype(self):
        # pandas nullable Float64 (pd.NA) is converted to np.nan on write.
        filepath = self._tmp()
        df = pd.DataFrame({"v": pd.array([1.0, pd.NA, 3.0], dtype="Float64")})
        with warnings.catch_warnings():
            warnings.simplefilter("error", UserWarning)
            pybcsv.write_dataframe(df, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(df_read["v"].iloc[0], 1.0)
        self.assertTrue(np.isnan(df_read["v"].iloc[1]))
        self.assertEqual(df_read["v"].iloc[2], 3.0)

    def test_nan_policy_preserve_object_column_with_na(self):
        # Object-dtype column containing pd.NA, forced to a float type via
        # type_hints: preserve must convert NA -> NaN instead of crashing in
        # np.ascontiguousarray (regression: raw TypeError pre-fix).
        filepath = self._tmp()
        df = pd.DataFrame({"v": pd.Series([1.5, pd.NA, 2.5], dtype=object)})
        with warnings.catch_warnings():
            warnings.simplefilter("error", UserWarning)
            pybcsv.write_dataframe(
                df, filepath, type_hints={"v": pybcsv.ColumnType.DOUBLE}
            )
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(df_read["v"].iloc[0], 1.5)
        self.assertTrue(np.isnan(df_read["v"].iloc[1]))
        self.assertEqual(df_read["v"].iloc[2], 2.5)

    def test_nan_policy_coerce_legacy(self):
        filepath = self._tmp()
        df = pd.DataFrame({"score": [95.5, np.nan, 92.1]})
        with self.assertWarns(UserWarning):
            pybcsv.write_dataframe(df, filepath, nan_policy="coerce")
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(df_read["score"].iloc[1], 0.0)  # legacy coercion

    def test_nan_policy_raise(self):
        filepath = self._tmp()
        df = pd.DataFrame({"score": [95.5, np.nan, 92.1]})
        with self.assertRaises(ValueError):
            pybcsv.write_dataframe(df, filepath, nan_policy="raise")
        # strict=True keeps its historical meaning (same as raise)
        with self.assertRaises(ValueError):
            pybcsv.write_dataframe(df, filepath, strict=True)

    def test_nan_policy_invalid_value(self):
        filepath = self._tmp()
        df = pd.DataFrame({"score": [1.0]})
        with self.assertRaises(ValueError):
            pybcsv.write_dataframe(df, filepath, nan_policy="bogus")

    def test_dataframe_index_handling(self):
        filepath = self._tmp()
        df_original = pd.DataFrame(
            {
                "name": ["Alice", "Bob", "Charlie"],
                "score": [95.5, 87.2, 92.1],
            },
            index=["A", "B", "C"],
        )

        pybcsv.write_dataframe(df_original, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(list(df_read.index), [0, 1, 2])
        np.testing.assert_array_equal(
            df_read["name"].values, df_original["name"].values
        )
        np.testing.assert_array_equal(
            df_read["score"].values, df_original["score"].values
        )

    def test_unicode_in_dataframe(self):
        filepath = self._tmp()
        df_unicode = pd.DataFrame(
            {
                "id": [1, 2, 3, 4],
                "name": ["Alice", "José", "\u5317\u4eac", "\U0001f680 Rocket"],
                "description": [
                    "Regular text",
                    "Acentos en español",
                    "\u4e2d\u6587\u63cf\u8ff0",
                    "Emoji test \U0001f389 \U0001f31f \U0001f680",
                ],
            }
        )
        pybcsv.write_dataframe(df_unicode, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        pd.testing.assert_frame_equal(df_read, df_unicode, check_dtype=False)

    def test_dataframe_column_order(self):
        filepath = self._tmp()
        column_order = ["z_last", "a_first", "m_middle", "b_second"]
        df_original = pd.DataFrame(
            {col: [f"{col}_{i}" for i in range(3)] for col in column_order}
        )
        pybcsv.write_dataframe(df_original, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(list(df_read.columns), column_order)
        pd.testing.assert_frame_equal(df_read, df_original, check_dtype=False)

    def test_dataframe_special_values(self):
        filepath = self._tmp()
        df_special = pd.DataFrame(
            {
                "id": [1, 2, 3, 4, 5],
                "value": [1.5, float("inf"), float("-inf"), 0.0, -0.0],
            }
        )
        pybcsv.write_dataframe(df_special, filepath)
        df_read = pybcsv.read_dataframe(filepath)
        self.assertEqual(len(df_read), 5)
        self.assertEqual(df_read.iloc[0]["value"], 1.5)
        self.assertTrue(
            np.isinf(df_read.iloc[1]["value"]) and df_read.iloc[1]["value"] > 0
        )
        self.assertTrue(
            np.isinf(df_read.iloc[2]["value"]) and df_read.iloc[2]["value"] < 0
        )
        self.assertEqual(df_read.iloc[3]["value"], 0.0)

    def test_dataframe_mixed_types_error(self):
        filepath = self._tmp()
        df_mixed = pd.DataFrame({"mixed_col": [1, "string", 3.14, True]})
        try:
            pybcsv.write_dataframe(df_mixed, filepath)
            df_read = pybcsv.read_dataframe(filepath)
            self.assertEqual(len(df_read), len(df_mixed))
        except (ValueError, TypeError, RuntimeError):
            pass

    def test_dataframe_performance_comparison(self):
        filepath_df = self._tmp(".df.bcsv")
        filepath_manual = self._tmp(".manual.bcsv")
        n_rows = 1000
        test_data = {
            "id": list(range(n_rows)),
            "value": [i * 1.5 for i in range(n_rows)],
            "category": [f"cat_{i % 10}" for i in range(n_rows)],
        }
        df = pd.DataFrame(test_data)

        pybcsv.write_dataframe(df, filepath_df)
        df_read = pybcsv.read_dataframe(filepath_df)

        layout = pybcsv.Layout()
        layout.add_column("id", pybcsv.INT32)
        layout.add_column("value", pybcsv.DOUBLE)
        layout.add_column("category", pybcsv.STRING)
        manual_data = [
            [row["id"], row["value"], row["category"]] for _, row in df.iterrows()
        ]

        writer = pybcsv.Writer(layout)
        writer.open(filepath_manual)
        writer.write_rows(manual_data)
        writer.close()

        reader = pybcsv.Reader()
        reader.open(filepath_manual)
        manual_read_data = reader.read_all()
        reader.close()

        manual_df = pd.DataFrame(manual_read_data, columns=["id", "value", "category"])
        pd.testing.assert_frame_equal(df_read, manual_df, check_dtype=False)

    def test_dataframe_compression_levels(self):
        df = pd.DataFrame(
            {
                "data": ["repetitive " * 50] * 100,
                "id": range(100),
            }
        )
        for level in [1, 5, 9]:
            filepath = self._tmp(f".comp{level}.bcsv")
            pybcsv.write_dataframe(df, filepath, compression_level=level)
            df_read = pybcsv.read_dataframe(filepath)
            pd.testing.assert_frame_equal(df_read, df, check_dtype=False)
            self.assertGreater(os.path.getsize(filepath), 0)

    def test_dataframe_error_handling(self):
        df = pd.DataFrame({"test": [1, 2, 3]})
        # On Windows, Writer::open creates directories, so Unix-style paths
        # may succeed. Use a non-existent drive letter on Windows.
        if os.name == "nt":
            bad_write = "Q:\\nonexistent\\dir\\file.bcsv"
            bad_read = "Q:\\nonexistent\\nofile.bcsv"
        else:
            # /proc paths survive the containerized (root) wheel-test runs:
            # the filesystem implements no create op, so Writer::open's
            # parent-dir creation cannot succeed — verified uid 0 in manylinux.
            # (A missing file for the READ side works regardless of uid.)
            bad_write = "/proc/self/no_such_dir/file.bcsv"
            bad_read = "/path/does/not/exist.bcsv"
        with self.assertRaises((IOError, OSError, RuntimeError)):
            pybcsv.write_dataframe(df, bad_write)
        with self.assertRaises((IOError, OSError, RuntimeError)):
            pybcsv.read_dataframe(bad_read)

        text_file = self._tmp(".txt")
        with open(text_file, "w") as f:
            f.write("This is not a BCSV file")
        with self.assertRaises((IOError, OSError, RuntimeError)):
            pybcsv.read_dataframe(text_file)

    # read_dataframe(columns=..., optimize_dtypes=...): with and without pyarrow

    def _paths(self):
        import pybcsv.pandas_utils as pu

        return [True, False] if pu._ARROW_AVAILABLE else [False]

    @contextlib.contextmanager
    def _using(self, arrow):
        """Run a subtest on the Arrow path, or as if pyarrow were missing."""
        with self.subTest(arrow=arrow), \
                mock.patch("pybcsv.pandas_utils._ARROW_AVAILABLE", arrow):
            yield

    def _abc_file(self):
        filepath = self._tmp()
        pybcsv.write_dataframe(pd.DataFrame({
            "a": np.array([1, 2, 3], dtype=np.int32),
            "b": ["x", "y", "z"],
            "c": np.array([1.5, 2.5, 3.5], dtype=np.float64),
        }), filepath)
        return filepath

    def test_read_dataframe_columns_come_in_the_requested_order(self):
        filepath = self._abc_file()
        for arrow in self._paths():
            with self._using(arrow):
                for optimize in (True, False):
                    df = pybcsv.read_dataframe(filepath, columns=["c", "a"],
                                               optimize_dtypes=optimize)
                    self.assertEqual(list(df.columns), ["c", "a"])
                    self.assertEqual(df["a"].tolist(), [1, 2, 3])
                    self.assertEqual(df["c"].tolist(), [1.5, 2.5, 3.5])
                    df = pybcsv.read_dataframe(filepath, columns=["b", "a", "b"],
                                               optimize_dtypes=optimize)
                    self.assertEqual(list(df.columns), ["b", "a", "b"])

    def test_read_dataframe_missing_column(self):
        filepath = self._abc_file()
        for arrow in self._paths():
            with self._using(arrow):
                for optimize in (True, False):
                    if arrow:
                        with self.assertRaisesRegex(RuntimeError, "missing"):
                            pybcsv.read_dataframe(filepath, columns=["c", "missing", "a"],
                                                  optimize_dtypes=optimize)
                        continue
                    with self.assertWarnsRegex(UserWarning, "missing"):
                        df = pybcsv.read_dataframe(filepath, columns=["c", "missing", "a"],
                                                   optimize_dtypes=optimize)
                    self.assertEqual(list(df.columns), ["c", "a"])
                    self.assertEqual(len(df), 3)

    def test_read_dataframe_refuses_a_single_string(self):
        filepath = self._abc_file()
        for arrow in self._paths():
            with self._using(arrow):
                with self.assertRaises(TypeError):
                    pybcsv.read_dataframe(filepath, columns="a")

    def _all_types_file(self, rows):
        types = [pybcsv.ColumnType.BOOL, pybcsv.ColumnType.UINT8,
                 pybcsv.ColumnType.UINT16, pybcsv.ColumnType.UINT32,
                 pybcsv.ColumnType.UINT64, pybcsv.ColumnType.UINT64,
                 pybcsv.ColumnType.INT8, pybcsv.ColumnType.INT16,
                 pybcsv.ColumnType.INT32, pybcsv.ColumnType.INT64,
                 pybcsv.ColumnType.FLOAT, pybcsv.ColumnType.DOUBLE,
                 pybcsv.ColumnType.STRING]
        layout = pybcsv.Layout()
        for i, column_type in enumerate(types):
            layout.add_column(f"c{i}", column_type)
        filepath = self._tmp()
        writer = pybcsv.Writer(layout)
        writer.open(filepath)
        for row in rows:
            writer.write_row(row)
        writer.close()
        return filepath

    def test_read_dataframe_plain_dtypes_do_not_depend_on_pyarrow(self):
        import pybcsv.pandas_utils as pu

        row = [True, 1, 2, 3, 4, 5, -1, -2, -3, -4, 1.5, float("nan"), "x"]
        big = list(row)
        big[5] = 2**64 - 1            # does not fit int64: the column stays uint64
        for name, rows in (("small", [row, row]), ("big", [row, big]), ("empty", [])):
            with self.subTest(file=name):
                filepath = self._all_types_file(rows)
                with mock.patch.object(pu, "_ARROW_AVAILABLE", False):
                    plain = pybcsv.read_dataframe(filepath, optimize_dtypes=False)
                self.assertEqual(len(plain), len(rows))
                if rows:
                    self.assertEqual(plain["c8"].dtype, np.dtype("int64"))
                    self.assertEqual(plain["c10"].dtype, np.dtype("float64"))
                    self.assertEqual(plain["c5"].dtype,
                                     np.dtype("uint64" if name == "big" else "int64"))
                if pu._ARROW_AVAILABLE:
                    pd.testing.assert_frame_equal(
                        pybcsv.read_dataframe(filepath, optimize_dtypes=False), plain)

    def test_read_dataframe_optimized_dtypes_keep_the_bcsv_width(self):
        filepath = self._all_types_file(
            [[True, 1, 2, 3, 4, 5, -1, -2, -3, -4, 1.5, 2.5, "x"]])
        expected = ["bool", "uint8", "uint16", "uint32", "uint64", "uint64",
                    "int8", "int16", "int32", "int64", "float32", "float64"]
        for arrow in self._paths():
            with self._using(arrow):
                df = pybcsv.read_dataframe(filepath)
                self.assertEqual([str(t) for t in df.dtypes][:-1], expected)

    def test_read_dataframe_plain_dtypes_do_not_build_python_rows(self):
        """With pyarrow, optimize_dtypes=False went through Reader.read_all()."""
        import pybcsv.pandas_utils as pu

        if not pu._ARROW_AVAILABLE:
            self.skipTest("pyarrow not installed")
        filepath = self._abc_file()
        with mock.patch.object(pu, "Reader", side_effect=AssertionError("row reader used")):
            df = pybcsv.read_dataframe(filepath, columns=["c", "a"], optimize_dtypes=False)
        self.assertEqual(df["a"].dtype, np.dtype("int64"))


# ---------------------------------------------------------------------------
# CSV conversion tests (originally from test_pandas.py)
#
# These are plain pytest functions, so they need their own guard -- the
# skipUnless on TestPandasIntegration above does not cover them, and without it
# they FAIL rather than skip when the optional pandas dependency is absent.
# ---------------------------------------------------------------------------

requires_pandas = pytest.mark.skipif(not HAS_PANDAS, reason="pandas not installed")


@requires_pandas
def test_pandas_roundtrip():
    """Test pandas DataFrame roundtrip (pytest-style)."""
    df = pd.DataFrame(
        {
            "id": [1, 2, 3, 4, 5],
            "name": ["Alice", "Bob", "Charlie", "Diana", "Eve"],
            "age": [25, 30, 35, 28, 32],
            "salary": [50000.0, 60000.0, 70000.0, 55000.0, 65000.0],
            "active": [True, False, True, True, False],
        }
    )

    fd, filename = tempfile.mkstemp(suffix=".bcsv")
    os.close(fd)
    try:
        pybcsv.write_dataframe(df, filename)
        df_read = pybcsv.read_dataframe(filename)

        assert len(df_read) == len(df)
        assert list(df_read.columns) == list(df.columns)
    finally:
        os.unlink(filename)


@requires_pandas
def test_csv_conversion():
    """Test CSV to BCSV and back conversion."""
    csv_data = "id,name,value\n1,Alice,123.45\n2,Bob,678.90\n3,Charlie,111.22"

    fd_csv, csv_filename = tempfile.mkstemp(suffix=".csv")
    os.close(fd_csv)
    fd_bcsv, bcsv_filename = tempfile.mkstemp(suffix=".bcsv")
    os.close(fd_bcsv)
    fd_out, csv_out_filename = tempfile.mkstemp(suffix=".csv")
    os.close(fd_out)

    try:
        with open(csv_filename, "w") as f:
            f.write(csv_data)

        pybcsv.from_csv(csv_filename, bcsv_filename)
        pybcsv.to_csv(bcsv_filename, csv_out_filename)

        # Verify the output file exists and has content
        # (exact float formatting may differ, e.g. 678.90 vs 678.9)
        assert os.path.getsize(csv_out_filename) > 0
    finally:
        for fp in [csv_filename, bcsv_filename, csv_out_filename]:
            if os.path.exists(fp):
                os.unlink(fp)


@pytest.mark.skipif(not HAS_PANDAS, reason="pandas not installed")
def test_read_dataframe_without_pyarrow(tmp_path, monkeypatch):
    """The path taken without PyArrow, as on Windows ARM64, raises no warning."""
    path = str(tmp_path / "a.bcsv")
    pybcsv.write_dataframe(pd.DataFrame({"i": [1, 2], "s": ["a", "b"]}), path)
    monkeypatch.setattr(pybcsv.pandas_utils, "_ARROW_AVAILABLE", False)
    with warnings.catch_warnings():
        warnings.simplefilter("error")
        df = pybcsv.read_dataframe(path)
    assert df["i"].tolist() == [1, 2] and df["s"].tolist() == ["a", "b"]


if __name__ == "__main__":
    unittest.main()
