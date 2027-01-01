# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""
Column-projected decode through pybcsv read_to_arrow(columns=...) (ADR-0018,
1.6.1). The mask applies to the delta row codec; other row codecs decode all
columns and must give the same outputs.
"""

import pytest

import pybcsv

pytest.importorskip("pyarrow")

N_ROWS = 2000
COLUMNS = ["t", "d", "b", "s0", "s1", "i"]


def make_layout():
    L = pybcsv.Layout()
    L.add_column("t", pybcsv.ColumnType.UINT64)
    L.add_column("d", pybcsv.ColumnType.DOUBLE)
    L.add_column("b", pybcsv.ColumnType.BOOL)
    L.add_column("s0", pybcsv.ColumnType.STRING)
    L.add_column("s1", pybcsv.ColumnType.STRING)
    L.add_column("i", pybcsv.ColumnType.INT16)
    return L


def row(i):
    return [1000 * i, (i // 50) * 0.5, (i // 37) % 2 != 0,
            f"kind-{(i // 250) % 4}", "" if i % 97 == 0 else f"val-{i % 7}",
            (i % 200) - 100]


def write(path, codec):
    L = make_layout()
    w = pybcsv.Writer(L, codec)
    w.open(str(path), overwrite=True, compression_level=1, block_size_kb=64,
           creation_time=0)
    for i in range(N_ROWS):
        w.write_row(row(i))
    w.close()


@pytest.mark.parametrize("codec", ["delta", "delta_sparse", "zoh", "flat"])
@pytest.mark.parametrize("columns", [
    ["t"],
    ["s0", "s1"],
    ["b", "i"],
    COLUMNS,
])
def test_read_to_arrow_columns_matches_full_read(tmp_path, codec, columns):
    path = tmp_path / f"{codec}.bcsv"
    write(path, codec)
    full = pybcsv.read_to_arrow(str(path))
    part = pybcsv.read_to_arrow(str(path), columns=columns)

    assert part.column_names == columns
    assert part.num_rows == N_ROWS
    for name in columns:
        assert part.column(name).to_pylist() == full.column(name).to_pylist(), name


def test_chunked_and_full_projection_agree(tmp_path):
    path = tmp_path / "chunked.bcsv"
    write(path, "delta")
    cols = ["s1", "t", "b"]
    full = pybcsv.read_to_arrow(str(path), columns=cols)
    chunked = pybcsv.read_to_arrow(str(path), columns=cols, chunk_size=333)
    assert chunked.column_names == cols
    for name in cols:
        assert chunked.column(name).to_pylist() == full.column(name).to_pylist(), name


def test_projection_values_are_exact(tmp_path):
    path = tmp_path / "exact.bcsv"
    write(path, "delta")
    table = pybcsv.read_to_arrow(str(path), columns=["i", "s1"])
    assert table.column("i").to_pylist() == [(i % 200) - 100 for i in range(N_ROWS)]
    assert table.column("s1").to_pylist() == [
        "" if i % 97 == 0 else f"val-{i % 7}" for i in range(N_ROWS)
    ]
