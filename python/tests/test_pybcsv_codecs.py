#!/usr/bin/env python3
"""
Codec and metadata tests for PyBCSV.
Tests multi-codec Writer (flat/zoh/delta), FileFlags enum,
writer/reader metadata accessors, and all-type codec roundtrips.
"""

# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

import os
import tempfile
import unittest

import pybcsv


def _tmp(suffix=".bcsv"):
    fd, path = tempfile.mkstemp(suffix=suffix, prefix="pybcsv_test_")
    os.close(fd)
    os.unlink(path)
    return path


def _make_layout():
    """Standard 4-column layout for tests."""
    layout = pybcsv.Layout()
    layout.add_column("i32", pybcsv.ColumnType.INT32)
    layout.add_column("f64", pybcsv.ColumnType.DOUBLE)
    layout.add_column("txt", pybcsv.ColumnType.STRING)
    layout.add_column("flag", pybcsv.ColumnType.BOOL)
    return layout


def _sample_rows(n=10):
    return [[i, float(i) * 1.5, f"row_{i}", i % 2 == 0] for i in range(n)]


# ─── Codec selection ─────────────────────────────────────────────────────


class TestCodecSelection(unittest.TestCase):

    def _roundtrip(self, codec, compression=1):
        path = _tmp()
        try:
            layout = _make_layout()
            rows = _sample_rows(20)

            writer = pybcsv.Writer(layout, row_codec=codec)
            self.assertEqual(writer.row_codec(), codec)
            writer.open(path, True, compression)
            writer.write_rows(rows)
            writer.close()

            reader = pybcsv.Reader()
            reader.open(path)
            read_data = reader.read_all()
            reader.close()

            self.assertEqual(len(read_data), 20)
            for orig, read in zip(rows, read_data):
                self.assertEqual(orig[0], read[0])
                self.assertAlmostEqual(orig[1], read[1], places=5)
                self.assertEqual(orig[2], read[2])
                self.assertEqual(orig[3], read[3])
        finally:
            os.unlink(path)

    def test_flat_codec(self):
        self._roundtrip("flat")

    def test_zoh_codec(self):
        self._roundtrip("zoh")

    def test_delta_codec(self):
        self._roundtrip("delta")

    def test_delta_sparse_codec(self):
        self._roundtrip("delta_sparse")

    def test_the_codec_is_in_the_file_flags(self):
        flags = pybcsv.FileFlags
        for codec, flag in (("flat", flags.NONE), ("zoh", flags.ZERO_ORDER_HOLD),
                            ("delta", flags.DELTA_ENCODING), ("delta_sparse", flags.DELTA_SPARSE)):
            with self.subTest(codec=codec):
                path = _tmp()
                try:
                    with pybcsv.Writer(_make_layout(), codec) as writer:
                        writer.open(path, True)
                    with pybcsv.Reader() as reader:
                        reader.open(path)
                        self.assertEqual(reader.file_flags(), flags.BATCH_COMPRESS | flag)
                finally:
                    os.unlink(path)

    def test_flat_uncompressed(self):
        self._roundtrip("flat", compression=0)

    def test_delta_high_compression(self):
        self._roundtrip("delta", compression=5)

    def test_invalid_codec_raises(self):
        layout = _make_layout()
        with self.assertRaises(RuntimeError):
            pybcsv.Writer(layout, row_codec="nonexistent")

    def test_default_codec_is_delta(self):
        layout = _make_layout()
        writer = pybcsv.Writer(layout)
        self.assertEqual(writer.row_codec(), "delta")


# ─── FileFlags ────────────────────────────────────────────────────────────


class TestFileFlags(unittest.TestCase):
    """FileFlags must be able to express a combination, not just one bit.

    Until 1.5.17 it could not.  The binding declared it ``nb::is_arithmetic()``,
    which nanobind maps onto ``enum.IntEnum``, and bound ``__or__`` by hand to
    return a bare ``int``.  So ``BATCH_COMPRESS | NO_FILE_INDEX`` produced ``10``
    rather than a ``FileFlags``, every write function rejected it as the wrong
    argument type, and ``FileFlags(10)`` raised ``ValueError`` — there was no way
    to ask for two flags at once from Python at all.  C# was unaffected.

    The tests that were here passed throughout, because they only asserted that
    a combination differs from ``NONE`` and that ``int()`` of one is non-zero,
    both of which a bare ``int`` satisfies.  These assert the type and the
    round-trip through a real file instead.
    """

    def test_flags_exist(self):
        # The values are those of the C++ enum, and docs/FORMAT.md 2.2.
        self.assertEqual({f.name: f.value for f in pybcsv.FileFlags if f}, {
            "ZERO_ORDER_HOLD": 1, "NO_FILE_INDEX": 2, "STREAM_MODE": 4, "BATCH_COMPRESS": 8,
            "DELTA_ENCODING": 16, "SCHEMA_SECTION": 32, "DELTA_SPARSE": 64,
            "ZSTD_COMPRESS": 128, "HEADER_METADATA": 256})

    def test_what_is_not_implemented_yet_is_refused(self):
        layout = pybcsv.Layout()
        for column_type in (pybcsv.ColumnType.FLOAT16, pybcsv.ColumnType.FLOAT8_E4M3,
                            pybcsv.ColumnType.FLOAT8_E5M2):
            with self.assertRaisesRegex(RuntimeError, "not implemented"):
                layout.add_column("x", column_type)

    def test_zstd(self):
        flags = pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.ZSTD_COMPRESS
        path = _tmp()
        try:
            writer = pybcsv.Writer(_make_layout())
            with self.assertRaisesRegex(RuntimeError, "Invalid file flags"):
                writer.open(path, True, 0, 64, flags)
            self.assertFalse(os.path.exists(path))
            rows = _sample_rows(5000)
            writer.open(path, True, 3, 64, flags)
            writer.write_rows(rows)
            writer.close()
            reader = pybcsv.Reader()
            reader.open(path)
            self.assertEqual(reader.file_flags(), flags | pybcsv.FileFlags.DELTA_ENCODING)
            self.assertEqual([list(row) for row in reader.read_all()], rows)
            reader.close()
        finally:
            if os.path.exists(path):
                os.unlink(path)

    def test_combining_flags_yields_a_FileFlags_not_an_int(self):
        combined = pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.NO_FILE_INDEX
        self.assertIsInstance(combined, pybcsv.FileFlags)
        self.assertEqual(int(combined), 10)

    def test_a_combination_can_be_reconstructed_from_its_value(self):
        self.assertEqual(pybcsv.FileFlags(10),
                         pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.NO_FILE_INDEX)

    def test_flags_bitwise_and(self):
        combined = pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.NO_FILE_INDEX
        self.assertEqual(combined & pybcsv.FileFlags.BATCH_COMPRESS,
                         pybcsv.FileFlags.BATCH_COMPRESS)
        self.assertIn(pybcsv.FileFlags.NO_FILE_INDEX, combined)

    def test_flags_still_convert_to_int(self):
        # IntFlag rather than Flag: callers and the C API both need the integer.
        self.assertEqual(int(pybcsv.FileFlags.BATCH_COMPRESS), 8)

    def test_a_two_bit_combination_survives_a_write_and_a_read(self):
        """The end the defect actually blocked: passing a combination to a writer.

        The row-codec bits are set from the codec rather than from this argument
        (see ``WRITER_OWNED_FLAGS`` in ``definitions.h``), so a delta file always
        reads back with DELTA_ENCODING set whatever was asked for.  What must
        survive is everything outside that mask.
        """
        asked = pybcsv.FileFlags.BATCH_COMPRESS | pybcsv.FileFlags.NO_FILE_INDEX
        path = _tmp()
        try:
            layout = pybcsv.Layout()
            layout.add_column("a", pybcsv.ColumnType.INT32)
            writer = pybcsv.Writer(layout, "delta")
            self.assertTrue(writer.open(path, True, 6, 64, asked))
            for i in range(32):
                writer.write_row([i])
            writer.close()

            reader = pybcsv.Reader()
            reader.open(path)
            got = reader.file_flags()
            reader.close()

            outside_mask = ~(pybcsv.FileFlags.ZERO_ORDER_HOLD
                             | pybcsv.FileFlags.DELTA_ENCODING)
            self.assertEqual(int(got & outside_mask), int(asked & outside_mask))
            self.assertIn(pybcsv.FileFlags.NO_FILE_INDEX, got)
            self.assertIn(pybcsv.FileFlags.BATCH_COMPRESS, got)
        finally:
            os.unlink(path)


# ─── Writer metadata ─────────────────────────────────────────────────────


class TestWriterMetadata(unittest.TestCase):

    def test_row_count(self):
        path = _tmp()
        try:
            layout = _make_layout()
            writer = pybcsv.Writer(layout)
            writer.open(path)
            self.assertEqual(writer.row_count(), 0)
            writer.write_row([1, 2.0, "a", True])
            self.assertEqual(writer.row_count(), 1)
            writer.write_rows([[2, 3.0, "b", False]] * 5)
            self.assertEqual(writer.row_count(), 6)
            writer.close()
        finally:
            os.unlink(path)

    def test_compression_level(self):
        path = _tmp()
        try:
            layout = _make_layout()
            writer = pybcsv.Writer(layout)
            writer.open(path, True, 3)
            self.assertEqual(writer.compression_level(), 3)
            writer.close()
        finally:
            os.unlink(path)


# ─── Reader metadata ─────────────────────────────────────────────────────


class TestReaderMetadata(unittest.TestCase):

    def test_file_flags(self):
        path = _tmp()
        try:
            layout = _make_layout()
            writer = pybcsv.Writer(layout)
            writer.open(path)
            writer.write_row([1, 2.0, "hello", True])
            writer.close()

            reader = pybcsv.Reader()
            reader.open(path)
            flags = reader.file_flags()
            self.assertIsNotNone(flags)
            reader.close()
        finally:
            os.unlink(path)

    def test_version_string(self):
        path = _tmp()
        try:
            layout = _make_layout()
            writer = pybcsv.Writer(layout)
            writer.open(path)
            writer.write_row([1, 2.0, "hello", True])
            writer.close()

            reader = pybcsv.Reader()
            reader.open(path)
            version = reader.version_string()
            self.assertIsInstance(version, str)
            self.assertTrue(len(version) > 0)
            reader.close()
        finally:
            os.unlink(path)


# ─── All-type codec roundtrip ────────────────────────────────────────────


class TestAllTypeRoundtrip(unittest.TestCase):
    """Ensure every ColumnType survives write -> read for every codec."""

    ALL_TYPES = [
        ("bool_col",   pybcsv.ColumnType.BOOL,   True),
        ("int8_col",   pybcsv.ColumnType.INT8,   -42),
        ("int16_col",  pybcsv.ColumnType.INT16,  -1234),
        ("int32_col",  pybcsv.ColumnType.INT32,  100000),
        ("int64_col",  pybcsv.ColumnType.INT64,  2**40),
        ("uint8_col",  pybcsv.ColumnType.UINT8,  200),
        ("uint16_col", pybcsv.ColumnType.UINT16, 50000),
        ("uint32_col", pybcsv.ColumnType.UINT32, 3_000_000_000),
        ("uint64_col", pybcsv.ColumnType.UINT64, 2**50),
        ("float_col",  pybcsv.ColumnType.FLOAT,  3.14),
        ("double_col", pybcsv.ColumnType.DOUBLE, 2.718281828),
        ("str_col",    pybcsv.ColumnType.STRING, "hello world"),
    ]

    def _test_codec(self, codec):
        path = _tmp()
        try:
            layout = pybcsv.Layout()
            for name, ctype, _ in self.ALL_TYPES:
                layout.add_column(name, ctype)

            values = [v for _, _, v in self.ALL_TYPES]

            writer = pybcsv.Writer(layout, row_codec=codec)
            writer.open(path)
            writer.write_rows([values] * 5)
            writer.close()

            reader = pybcsv.Reader()
            reader.open(path)
            data = reader.read_all()
            reader.close()

            self.assertEqual(len(data), 5)
            for row in data:
                for i, (_, ctype, expected) in enumerate(self.ALL_TYPES):
                    if ctype == pybcsv.ColumnType.FLOAT:
                        self.assertAlmostEqual(row[i], expected, places=2)
                    elif ctype == pybcsv.ColumnType.DOUBLE:
                        self.assertAlmostEqual(row[i], expected, places=6)
                    else:
                        self.assertEqual(row[i], expected, f"Mismatch at col {i}")
        finally:
            os.unlink(path)

    def test_flat_all_types(self):
        self._test_codec("flat")

    def test_zoh_all_types(self):
        self._test_codec("zoh")

    def test_delta_all_types(self):
        self._test_codec("delta")

    def test_delta_sparse_all_types(self):
        self._test_codec("delta_sparse")


if __name__ == "__main__":
    unittest.main()
