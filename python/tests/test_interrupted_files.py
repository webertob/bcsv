# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Interrupted recordings are read without an error or a warning (1.5.28).

A writer that is interrupted leaves a file without a footer that ends anywhere.
Up to 1.5.27 most of the calls below raised RuntimeError and returned nothing.
Every one must return the same rows: the complete ones, from the first on.
"""

import functools
import random
import struct
import warnings

import pytest

import pybcsv

F = pybcsv.FileFlags
FILE_CODECS = {'batch': (F.BATCH_COMPRESS, 6), 'packet_lz4': (F.NONE, 6), 'packet': (F.NONE, 0),
               'stream_lz4': (F.STREAM_MODE, 6), 'stream': (F.STREAM_MODE, 0)}
N_ROWS = 6000


def rows_written():
    rnd = random.Random(1)
    return [[i, rnd.random(), f's{i % 97}', rnd.getrandbits(64)] for i in range(N_ROWS)]


ROWS = rows_written()


@pytest.fixture(scope='module', params=[(f, r) for f in FILE_CODECS for r in ('flat', 'zoh', 'delta')],
                ids=lambda p: '-'.join(p))
def recording(request, tmp_path_factory):
    file_codec, row_codec = request.param
    layout = pybcsv.Layout()
    for name, t in zip('ivsh', (pybcsv.INT64, pybcsv.DOUBLE, pybcsv.STRING, pybcsv.UINT64)):
        layout.add_column(name, t)
    path = str(tmp_path_factory.mktemp('interrupted') / 'full.bcsv')
    flags, level = FILE_CODECS[file_codec]
    w = pybcsv.Writer(layout, row_codec)
    w.open(path, overwrite=True, compression_level=level, block_size_kb=64, flags=flags)
    w.write_rows(ROWS)
    w.close()
    with open(path, 'rb') as f:
        return file_codec, f.read()


def by_loop(path, checked=N_ROWS):
    """checked: the values of the rows before this one are compared."""
    r = pybcsv.Reader()
    r.open(path)
    n = 0
    while r.read_next():
        assert n >= checked or r.row_value(0) == n
        n += 1
    assert not r.read_next()
    return n


def by_read_row(path):
    with pybcsv.Reader() as r:
        r.open(path)
        rows = []
        while (row := r.read_row()) is not None:
            rows.append(row)
    assert rows == ROWS[:len(rows)]
    return len(rows)


def by_read_all(path):
    with pybcsv.Reader() as r:
        r.open(path)
        rows = r.read_all()
    assert rows == ROWS[:len(rows)]
    return len(rows)


def by_count_rows(path):
    with pybcsv.Reader() as r:
        r.open(path)
        return r.count_rows()


def by_read_batch(path):
    with pybcsv.Reader() as r:
        r.open(path)
        ids = []
        while (batch := r.read_batch(1000)) is not None:
            ids.extend(batch['i'].tolist())
    assert ids == list(range(len(ids)))
    return len(ids)


def by_sampler(path):
    with pybcsv.Reader() as r:
        r.open(path)
        return len(pybcsv.Sampler(r).bulk())


def by_columns(path):
    c = pybcsv.read_columns(path)
    n = len(c['i'])
    assert c['v'].tolist() == [row[1] for row in ROWS[:n]] and c['s'] == [row[2] for row in ROWS[:n]]
    return n


def by_dataframe(path):
    pytest.importorskip('pandas')
    return len(pybcsv.read_dataframe(path))


def by_arrow(path):
    pytest.importorskip('pyarrow')
    n = pybcsv.read_to_arrow(path).num_rows
    if n:
        assert pybcsv.read_to_arrow(path, chunk_size=700).num_rows == n
    return n


def by_polars(path):
    pytest.importorskip('polars')
    return len(pybcsv.read_polars(path))


def by_index(path):
    da = pybcsv.ReaderDirectAccess()
    da.open(path)
    n = da.row_count()
    if n and not (da.file_flags() & F.STREAM_MODE):
        assert da.read(n - 1) == ROWS[n - 1]
        assert da.read(n // 2) == ROWS[n // 2]
        with pytest.raises(IndexError):
            da.read(n)
    return n


def by_arrow_batches(path):
    pytest.importorskip('pyarrow')
    da = pybcsv.ReaderDirectAccess()
    da.open(path)
    if da.file_flags() & F.STREAM_MODE:
        return da.row_count()           # no packets, so no access by index
    return sum(b.num_rows for b in pybcsv.iter_arrow_batches(da, batch_size=700))


READERS = [by_read_row, by_read_all, by_count_rows, by_read_batch, by_sampler, by_columns,
           by_dataframe, by_arrow, by_polars, by_index, by_arrow_batches]


def test_every_reader_delivers_the_complete_rows(recording, tmp_path):
    file_codec, data = recording
    path = str(tmp_path / 'cut.bcsv')
    header = len(data) // 100 if file_codec == 'batch' else 120
    counts = []
    with warnings.catch_warnings():
        warnings.simplefilter('error')
        for k in range(24):
            size = header + (len(data) - header) * k // 24 + k
            with open(path, 'wb') as f:
                f.write(data[:size])
            n = by_loop(path)
            for read in READERS:
                assert read(path) == n, f'{read.__name__}, cut at {size} of {len(data)}'
            counts.append(n)
    assert counts == sorted(counts)
    if file_codec != 'batch':           # a cut batch packet has no rows
        assert all(b > a for a, b in zip(counts, counts[1:]))
    assert N_ROWS // 2 < counts[-1] < N_ROWS or file_codec == 'batch'


def test_parquet_conversion(recording, tmp_path):
    pq = pytest.importorskip('pyarrow.parquet')
    file_codec, data = recording
    if file_codec.startswith('stream'):
        pytest.skip('needs access by index, which stream files do not have')
    path = str(tmp_path / 'cut.bcsv')
    with open(path, 'wb') as f:
        f.write(data[:len(data) * 9 // 10])
    out = str(tmp_path / 'out.parquet')
    assert pybcsv.bcsv_to_parquet(path, out)['rows'] == by_loop(path)
    assert pq.read_metadata(out).num_rows == by_loop(path)


def first_row_of_packet_at(data, position):
    """Rows before this one are in packets in front of `position`. Stream files check every row by itself."""
    if data[-24:-20] != b'EIDX':
        return N_ROWS
    footer = data[-int.from_bytes(data[-20:-16], 'little'):]
    entries = [struct.unpack_from('<QQ', footer, at) for at in range(4, len(footer) - 24, 16)]
    return max(row for offset, row in entries if offset <= position)


def test_damage_is_still_an_error(recording, tmp_path):
    file_codec, data = recording
    bad = bytearray(data)
    bad[len(bad) // 3] ^= 0x55
    # A packet is verified at its end, so a damaged one may hand out wrong rows before the error.
    loop = functools.partial(by_loop, checked=first_row_of_packet_at(data, len(bad) // 3))
    path = str(tmp_path / 'bad.bcsv')
    for size in (len(bad), len(bad) - 40):      # closed, and interrupted later on
        with open(path, 'wb') as f:
            f.write(bad[:size])
        for read in (loop, by_columns, by_dataframe, by_arrow):
            with pytest.raises(RuntimeError):
                read(path)


def test_damage_in_the_last_unit_or_the_footer_is_an_error(recording, tmp_path):
    file_codec, data = recording
    stream = file_codec.startswith('stream')
    footer = len(data) if stream else data.rindex(b'BIDX')
    path = str(tmp_path / 'bad.bcsv')
    cases = {'last checksum, no footer': (footer - 2, data[:footer]),
             'last checksum, zero bytes behind': (footer - 2, data[:footer] + bytes(5000))}
    if not stream:
        cases['last checksum, closed'] = (footer - 2, data)
        cases['footer'] = (len(data) - 3, data)
    for name, (at, content) in cases.items():
        bad = bytearray(content)
        bad[at] ^= 0x55
        with open(path, 'wb') as f:
            f.write(bad)
        for read in (by_loop, by_read_all, by_count_rows, by_columns, by_dataframe, by_arrow, by_index):
            if read is by_count_rows and name == 'last checksum, closed':
                assert read(path) == N_ROWS     # from the intact footer, without reading a packet
                continue
            with pytest.raises(RuntimeError):
                read(path)
                pytest.fail(f'{read.__name__}: {name} not reported')
