# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""
pybcsv.AsyncWriter (ADR-0017, 1.6.1).

Equivalence is checked byte for byte with creation_time=0.
"""

import math
import os

import pytest

import pybcsv

pytestmark = pytest.mark.skipif(not hasattr(pybcsv, "AsyncWriter"),
                                reason="pybcsv built without AsyncWriter (BCSV_ENABLE_ASYNC_WRITER=OFF)")

N_ROWS = 12000
FLUSH_EVERY = 1000


def make_layout():
    L = pybcsv.Layout()
    L.add_column("t", pybcsv.ColumnType.UINT64)
    for k in range(40):
        L.add_column(f"f{k}", pybcsv.ColumnType.FLOAT)
    L.add_column("d", pybcsv.ColumnType.DOUBLE)
    L.add_column("i16", pybcsv.ColumnType.INT16)
    L.add_column("b", pybcsv.ColumnType.BOOL)
    L.add_column("s", pybcsv.ColumnType.STRING)
    return L


def row(i):
    return ([1000 * i] + [math.sin(i * 0.01 + k) for k in range(40)]
            + [i * 1e-3, (i % 200) - 100, bool((i // 37) % 2), f"mode-{i // 2500}"])


def write(path, w, wait, level=6):
    w.open(str(path), overwrite=True, compression_level=level, creation_time=0)
    buf = row(0)
    for i in range(N_ROWS):
        buf[:] = row(i)          # the recorder refills one list in place
        w.write_row(buf)
        if (i + 1) % FLUSH_EVERY == 0:
            w.flush(wait=wait)
    w.close()


def read_all(path):
    r = pybcsv.Reader()
    r.open(str(path))
    out = []
    while True:
        x = r.read_row()
        if x is None:
            break
        out.append(list(x))
    r.close()
    return out


def test_same_bytes_as_sync_writer(tmp_path):
    L = make_layout()
    for level in (1, 6):
        for codec in ("delta", "delta_sparse", "zoh", "flat"):
            ref = tmp_path / f"ref_{codec}_{level}.bcsv"
            write(ref, pybcsv.Writer(L, codec), True, level)
            variants = {
                "writer_nowait": pybcsv.Writer(L, codec),
                "async_wait": pybcsv.AsyncWriter(L, codec, queue_rows=64),
                "async_nowait": pybcsv.AsyncWriter(L, codec, queue_rows=4096),
                "async_q1": pybcsv.AsyncWriter(L, codec, queue_rows=1),
                "passthrough": pybcsv.AsyncWriter(L, codec, queue_rows=0),
            }
            for name, w in variants.items():
                p = tmp_path / f"{name}_{codec}_{level}.bcsv"
                write(p, w, wait=(name == "async_wait"), level=level)
                assert p.read_bytes() == ref.read_bytes(), (codec, level, name)
            assert pybcsv.AsyncWriter(L, codec, queue_rows=0).is_async() is False
    rows = read_all(tmp_path / "ref_delta_6.bcsv")
    assert len(rows) == N_ROWS
    assert rows[-1][0] == 1000 * (N_ROWS - 1)


def test_metadata_and_creation_time_match_writer(tmp_path):
    L = make_layout()
    meta = {"run": "rec-42", "count": 7, "calibrated": True}
    footer = {"finish": "complete"}
    ref = tmp_path / "ref.bcsv"
    w = pybcsv.Writer(L)
    w.open(str(ref), overwrite=True, compression_level=1,
           metadata=meta, creation_time=123456)
    for i in range(500):
        w.write_row(row(i))
    w.set_footer_metadata(footer)
    w.close()

    p = tmp_path / "async.bcsv"
    aw = pybcsv.AsyncWriter(L, queue_rows=16)
    aw.open(str(p), overwrite=True, compression_level=1,
            metadata=meta, creation_time=123456)
    for i in range(500):
        aw.write_row(row(i))
    aw.set_footer_metadata(footer)       # queued to the worker
    aw.close()

    assert p.read_bytes() == ref.read_bytes()
    r = pybcsv.Reader()
    r.open(str(p))
    assert r.creation_time() == 123456
    assert r.header_metadata().get("run") == "rec-42"
    assert r.footer_metadata().get("finish") == "complete"
    assert r.metadata() == {**meta, **footer}
    r.close()


def test_flush_wait_makes_rows_readable(tmp_path):
    p = tmp_path / "durable.bcsv"
    w = pybcsv.AsyncWriter(make_layout(), queue_rows=256)
    w.open(str(p), overwrite=True, compression_level=1)
    for i in range(3000):
        w.write_row(row(i))
    w.flush()                    # wait=True: the rows are in the OS now
    assert len(read_all(p)) == 3000
    assert w.rows_written() == 3000 and w.pending() == 0
    w.close()


@pytest.mark.skipif(not os.path.exists("/dev/full"), reason="needs /dev/full")
def test_worker_error_is_raised_and_sticky():
    w = pybcsv.AsyncWriter(make_layout(), queue_rows=64)
    w.open("/dev/full", overwrite=True, compression_level=1, block_size_kb=64)
    with pytest.raises(RuntimeError, match="rows accepted"):
        for i in range(200000):
            w.write_row(row(i))
            if (i + 1) % 500 == 0:
                w.flush(wait=False)
    with pytest.raises(RuntimeError):
        w.write_row(row(0))
    with pytest.raises(RuntimeError):
        w.flush()
    with pytest.raises(RuntimeError):
        w.close()
    assert not w.is_open()
    assert "background writer failed" in w.error_msg()


def test_close_under_load_and_context_manager(tmp_path):
    L = make_layout()
    for rep in range(5):
        p = tmp_path / f"load{rep}.bcsv"
        with pybcsv.AsyncWriter(L, queue_rows=4) as w:       # tiny ring, slowest codec level
            w.open(str(p), overwrite=True, compression_level=9)
            for i in range(4000):
                w.write_row(row(i))
        rows = read_all(p)
        assert [r[0] for r in rows] == [1000 * i for i in range(4000)]


def test_unclosed_writer_is_finalized_on_gc(tmp_path):
    p = tmp_path / "gc.bcsv"
    w = pybcsv.AsyncWriter(make_layout(), queue_rows=16)
    w.open(str(p), overwrite=True, compression_level=1)
    for i in range(1000):
        w.write_row(row(i))
    del w
    assert len(read_all(p)) == 1000


def test_row_length_mismatch_is_rejected_synchronously(tmp_path):
    w = pybcsv.AsyncWriter(make_layout())
    w.open(str(tmp_path / "x.bcsv"), overwrite=True)
    with pytest.raises(RuntimeError, match="Row length mismatch"):
        w.write_row([1, 2, 3])
    w.write_row(row(0))
    assert w.row_count() == 1
    w.close()
