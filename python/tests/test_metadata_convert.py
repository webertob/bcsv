# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Metadata, creation time, has_footer() and convert_file() (1.6)."""

import json
import math
import struct
import warnings

import numpy as np
import pytest

import pybcsv

CT = pybcsv.ColumnType
F = pybcsv.FileFlags
ROW_CODECS = ('flat', 'zoh', 'delta', 'delta_sparse')
FILE_CODECS = {'stream': (F.STREAM_MODE, 0), 'stream_lz4': (F.STREAM_MODE, 1), 'packet': (F.NONE, 0),
               'packet_lz4': (F.NONE, 1), 'packet_lz4_batch': (F.BATCH_COMPRESS, 6),
               'packet_zstd_batch': (F.BATCH_COMPRESS | F.ZSTD_COMPRESS, 6)}

VALUES = {'none': None, 'yes': True, 'no': False, 'int': -5, 'low': -2**63, 'high': 2**64 - 1,
          'real': 1.5, 'one': 1.0, 'inf': math.inf, 'text': 'Zürich', 'empty': '', 'raw': b'\x00\xff', 'nothing': b'',
          'dict': {'a': [1, 2.5, None, True], 'ü': {}}, 'list': [1, 'x']}
ROWS = [[i, i / 4, 'a' if i % 3 else 'b'] for i in range(100)]


def layout(*columns):
    result = pybcsv.Layout()
    for name, ctype in columns or (('i', CT.INT64), ('v', CT.DOUBLE), ('s', CT.STRING)):
        result.add_column(name, ctype)
    return result


def write(path, rows=ROWS, columns=(), row_codec='delta', footer=None, flags=F.BATCH_COMPRESS, level=6, **kwargs):
    with pybcsv.Writer(layout(*columns), row_codec) as writer:
        writer.open(str(path), overwrite=True, flags=flags, compression_level=level, **kwargs)
        writer.write_rows(rows)
        if footer is not None:
            writer.set_footer_metadata(footer)
    return str(path)


def reader(path, cls=pybcsv.Reader):
    result = cls()
    result.open(str(path))
    return result


def exact(value):
    """A value with its type, all the way down: 1, 1.0 and True are not the same."""
    if isinstance(value, dict):
        return {k: exact(v) for k, v in value.items()}
    if isinstance(value, list):
        return [exact(v) for v in value]
    return type(value), value


def both_readers(path):
    da = pybcsv.ReaderDirectAccess()
    da.open(path, rebuild_footer=bool(reader(path).file_flags() & F.STREAM_MODE))
    return reader(path), da


# ── Metadata ─────────────────────────────────────────────────────────

@pytest.mark.parametrize('file_codec', FILE_CODECS)
def test_header_and_footer_round_trip(tmp_path, file_codec):
    flags, level = FILE_CODECS[file_codec]
    stream = file_codec.startswith('stream')
    path = write(tmp_path / 'x.bcsv', flags=flags, level=level, metadata=VALUES,
                 footer=None if stream else {'done': 'yes', 'rows': len(ROWS)})
    for r in both_readers(path):
        assert F.HEADER_METADATA in r.file_flags()
        assert r.has_footer() is (not stream)
        assert exact(r.header_metadata()) == exact(VALUES)
        assert r.footer_metadata() == ({} if stream else {'done': 'yes', 'rows': 100})
        assert r.metadata() == {**r.header_metadata(), **r.footer_metadata()}


def test_without_metadata_and_closed_reader(tmp_path):
    path = write(tmp_path / 'x.bcsv')
    for r in both_readers(path):
        assert F.HEADER_METADATA not in r.file_flags()
        assert r.has_footer()
        assert r.metadata() == r.header_metadata() == r.footer_metadata() == r.column_metadata() == {}
        r.close()
        assert not r.has_footer() and r.metadata() == {}


def test_numpy_scalars_are_their_python_values(tmp_path):
    path = write(tmp_path / 'x.bcsv', metadata={'i': np.int8(-3), 'u': np.uint64(2**64 - 1), 'b': np.bool_(True),
                                               'f': np.float32(0.5), 'd': np.float64(2)})
    assert exact(reader(path).metadata()) == exact({'i': -3, 'u': 2**64 - 1, 'b': True, 'f': 0.5, 'd': 2.0})


@pytest.mark.parametrize('value, error', [
    (2**64, ValueError), (-2**63 - 1, ValueError), ((1, 2), TypeError), ({1: 'a'}, ValueError),
    ({'a': (1,)}, ValueError), ([math.nan], ValueError), ({'a': np.int64(1)}, TypeError), ({'a': b''}, TypeError),
    (bytearray(b'x'), TypeError), (object(), TypeError), (np.datetime64('2026-01-01', 'ns'), TypeError),
    (np.zeros(2), TypeError), ('\ud800', UnicodeError)], ids=repr)
def test_a_value_that_cannot_be_stored_unchanged_raises(tmp_path, value, error):
    path = tmp_path / 'x.bcsv'
    for store in (lambda: write(path, metadata={'k': value}),
                  lambda: pybcsv.write_columns(str(path), {'i': [1]}, ['i'], [CT.INT8], metadata={'k': value}),
                  lambda: pybcsv.Writer(layout()).set_footer_metadata({'k': value})):
        with pytest.raises(error):
            store()
        assert not path.exists()


@pytest.mark.parametrize('metadata, error', [
    ({1: 'a'}, TypeError), ({'': 1}, ValueError), ({'a\0': 1}, ValueError), ({'k' * 1025: 1}, ValueError),
    ({'bcsv.other': 1}, ValueError), ({'bcsv.col.0.unit': 1}, ValueError), ({'bcsv.col.3.unit': 'm'}, ValueError)])
def test_bad_keys_raise_before_the_file_is_created(tmp_path, metadata, error):
    with pytest.raises(error):
        write(tmp_path / 'x.bcsv', metadata=metadata)
    assert not (tmp_path / 'x.bcsv').exists()


def test_column_metadata(tmp_path):
    path = write(tmp_path / 'x.bcsv', column_metadata={'v': {'unit': 'm/s', 'index': False}, 0: {'index': True}},
                 footer={'bcsv.col.1.nulls_filled': 3})
    for r in both_readers(path):
        assert r.column_metadata() == {'i': {'index': True}, 'v': {'unit': 'm/s', 'index': False, 'nulls_filled': 3}}
        assert r.metadata() == {}
        assert r.header_metadata()['bcsv.col.1.unit'] == 'm/s'
        assert r.footer_metadata() == {'bcsv.col.1.nulls_filled': 3}
    # nulls_filled is UINT64 in the file, or set() would refuse the copy
    write(tmp_path / 'y.bcsv', footer=reader(path).footer_metadata(), column_metadata=reader(path).column_metadata()
          | {'v': {'unit': 'm/s'}})


@pytest.mark.parametrize('column_metadata, error', [
    ({'none': {'unit': 'm'}}, ValueError), ({3: {'unit': 'm'}}, ValueError), ({-1: {'unit': 'm'}}, ValueError),
    ({True: {'unit': 'm'}}, ValueError), ({'v': 'm'}, TypeError), ({'v': {'unti': 'm'}}, ValueError),
    ({'v': {'unit': 1}}, ValueError), ({'v': {'unit': 'm'}, 1: {'unit': 'ft'}}, ValueError)])
def test_bad_column_metadata_raises(tmp_path, column_metadata, error):
    with pytest.raises(error):
        write(tmp_path / 'x.bcsv', column_metadata=column_metadata)
    assert not (tmp_path / 'x.bcsv').exists()


def test_footer_metadata_states(tmp_path):
    path = str(tmp_path / 'x.bcsv')
    writer = pybcsv.Writer(layout())
    writer.set_footer_metadata({'before': 1})       # kept by open()
    writer.open(path, overwrite=True)
    with pytest.raises(RuntimeError, match='already open'):
        writer.open(path, overwrite=True, metadata={'a': 1})
    writer.close()
    assert reader(path).footer_metadata() == {'before': 1}

    writer.open(path, overwrite=True)               # close() forgot it
    writer.set_footer_metadata({'a': 1})
    writer.set_footer_metadata({'b': 2})            # replaces
    writer.close()
    assert reader(path).footer_metadata() == {'b': 2}

    writer.set_footer_metadata({'a': 1})
    with pytest.raises(ValueError, match='not in both'):
        writer.open(path, overwrite=True, metadata={'a': 2})
    with pytest.raises(RuntimeError, match='stream'):
        writer.open(path, overwrite=True, flags=F.STREAM_MODE)
    writer.close()
    writer.open(path, overwrite=True, flags=F.STREAM_MODE)
    with pytest.raises(RuntimeError, match='stream'):
        writer.set_footer_metadata({'a': 1})
    writer.close()


def test_nothing_is_left_of_a_failed_open(tmp_path):
    path = write(tmp_path / 'x.bcsv')
    writer = pybcsv.Writer(layout())
    with pytest.raises(RuntimeError):
        writer.open(path, metadata={'a': 1}, creation_time=7)       # exists
    writer.open(path, overwrite=True)
    writer.close()
    r = reader(path)
    assert r.metadata() == {} and r.creation_time() > 7


@pytest.mark.parametrize('time', [0, 1, 2**40])
def test_creation_time(tmp_path, time):
    path = write(tmp_path / 'x.bcsv', creation_time=time)
    for r in both_readers(path):
        assert r.creation_time() == time
    with open(path, 'rb') as f:
        first = f.read()
    with open(write(tmp_path / 'y.bcsv', creation_time=time), 'rb') as f:
        assert f.read() == first


def _write_columns(path, **kwargs):
    pybcsv.write_columns(str(path), {'i': np.arange(100)}, ['i'], [CT.INT64], **kwargs)


def _write_from_arrow(path, **kwargs):
    pa = pytest.importorskip('pyarrow')
    pybcsv.write_from_arrow(pa.table({'i': [1, 2]}), str(path), **kwargs)


def _write_dataframe(path, **kwargs):
    pd = pytest.importorskip('pandas')
    pybcsv.write_dataframe(pd.DataFrame({'i': [1, 2]}), path, **kwargs)


def _write_polars(path, **kwargs):
    pl = pytest.importorskip('polars')
    pytest.importorskip('pyarrow')
    pybcsv.write_polars(pl.DataFrame({'i': [1, 2]}), path, **kwargs)


def _from_csv(path, **kwargs):
    pytest.importorskip('pandas')
    source = path.parent.parent / 'x.csv'
    source.write_text('i\n1\n2\n')
    pybcsv.from_csv(source, path, **kwargs)


def _parquet(path):
    pa = pytest.importorskip('pyarrow')
    source = path.parent.parent / 'x.parquet'
    if not source.exists():
        pytest.importorskip('pyarrow.parquet').write_table(pa.table({'i': [1, 2]}), source)
    return str(source)


def _parquet_to_bcsv(path, **kwargs):
    pybcsv.parquet_to_bcsv(_parquet(path), str(path), **kwargs)


def _parquet2bcsv(path, creation_time):
    source = _parquet(path)
    from pybcsv.parquet_utils import parquet2bcsv_cli
    with pytest.MonkeyPatch.context() as patch:
        patch.setattr('sys.argv', ['parquet2bcsv', source, '-o', str(path), '--creation-time', str(creation_time)])
        parquet2bcsv_cli()


@pytest.mark.parametrize('write_file', [_write_columns, _write_from_arrow, _write_dataframe, _write_polars,
                                        _from_csv, _parquet_to_bcsv, _parquet2bcsv])
def test_creation_time_0_gives_equal_bytes(tmp_path, write_file):
    paths = [tmp_path / folder / 'x.bcsv' for folder in 'ab']
    for path in paths:
        path.parent.mkdir()
        write_file(path, creation_time=0)
        assert reader(path).creation_time() == 0
    assert paths[0].read_bytes() == paths[1].read_bytes()


def test_parquet2bcsv_refuses_a_negative_creation_time(tmp_path):
    (tmp_path / 'a').mkdir()
    with pytest.raises(SystemExit) as e:
        _parquet2bcsv(tmp_path / 'a' / 'x.bcsv', creation_time=-1)
    assert e.value.code == 2 and not (tmp_path / 'a' / 'x.bcsv').exists()


def test_convert_creation_time(tmp_path):
    sources = [write(tmp_path / f'{time}.bcsv', creation_time=time) for time in (1, 2)]
    outputs = [str(tmp_path / f'out{i}.bcsv') for i in (0, 1)]
    for source, output in zip(sources, outputs):
        report = pybcsv.convert_file(source, output, creation_time=0)
        assert report['changes'][0].startswith('creation time: ') and reader(output).creation_time() == 0
    with open(outputs[0], 'rb') as a, open(outputs[1], 'rb') as b:
        assert a.read() == b.read()
    pybcsv.convert_file(outputs[0], sources[0], creation_time=7, overwrite=True)
    pybcsv.convert_file(sources[0], outputs[0], overwrite=True)                   # None: that of the input
    assert reader(outputs[0]).creation_time() == 7


# ── Copying metadata ─────────────────────────────────────────────────

def xxh(data, bits):
    """xxHash with seed 0, to patch a header."""
    p = {32: (2654435761, 2246822519, 3266489917, 668265263, 374761393),
         64: (11400714785074694791, 14029467366897019727, 1609587929392839161,
              9650029242287828579, 2870177450012600261)}[bits]
    mask, word = (1 << bits) - 1, bits // 8
    rot = lambda x, r: (x << r | x >> (bits - r)) & mask
    lane = lambda acc, x: rot((acc + x * p[1]) & mask, 13 if bits == 32 else 31) * p[0] & mask
    get = lambda at, n: int.from_bytes(data[at:at + n], 'little')
    at = 0
    if len(data) >= 4 * word:
        v = [(p[0] + p[1]) & mask, p[1], 0, -p[0] & mask]
        while len(data) - at >= 4 * word:
            v = [lane(v[k], get(at + k * word, word)) for k in range(4)]
            at += 4 * word
        h = sum(rot(x, r) for x, r in zip(v, (1, 7, 12, 18))) & mask
        if bits == 64:
            for x in v:
                h = ((h ^ lane(0, x)) * p[0] + p[3]) & mask
    else:
        h = p[4]
    h = (h + len(data)) & mask
    if bits == 64:
        while len(data) - at >= 8:
            h = (rot(h ^ lane(0, get(at, 8)), 27) * p[0] + p[3]) & mask
            at += 8
        if len(data) - at >= 4:
            h = (rot(h ^ (get(at, 4) * p[0] & mask), 23) * p[1] + p[2]) & mask
            at += 4
    else:
        while len(data) - at >= 4:
            h = rot((h + get(at, 4) * p[2]) & mask, 17) * p[3] & mask
            at += 4
    for byte in data[at:]:
        h = (h + byte * p[4]) & mask if bits == 32 else h ^ byte * p[4] & mask
        h = rot(h, 11) * p[0] & mask
    shifts = (15, 13, 16) if bits == 32 else (33, 29, 32)
    h = (h ^ h >> shifts[0]) * p[1] & mask
    h = (h ^ h >> shifts[1]) * p[2] & mask
    return h ^ h >> shifts[2]


def with_unknown_key(path):
    """A file as a later patch release could write it: 'uniz' is no attribute that set() knows."""
    path = write(path, columns=(('a', CT.INT8), ('b', CT.INT8)), rows=[[1, 2]],
                 metadata={'user': 1}, column_metadata={'b': {'unit': 'm'}})
    with open(path, 'rb') as f:
        data = bytearray(f.read())
    at = 24 + 2 * 1 + 2 * 2 + 2                     # fixed header, types, name lengths, names
    assert data[at] == 2 and data[at + 1] == 0      # a METADATA section, not compressed
    end = at + 12 + struct.unpack_from('<I', data, at + 8)[0]
    assert xxh(bytes(data[at:end]), 64) == struct.unpack_from('<Q', data, end)[0]
    assert xxh(bytes(data[:end + 8]), 32) == struct.unpack_from('<I', data, end + 8)[0]
    data[data.index(b'unit', at) + 3] = ord('z')
    struct.pack_into('<Q', data, end, xxh(bytes(data[at:end]), 64))
    struct.pack_into('<I', data, end + 8, xxh(bytes(data[:end + 8]), 32))
    with open(path, 'wb') as f:
        f.write(data)
    return path


@pytest.mark.parametrize('cls', [pybcsv.Reader, pybcsv.ReaderDirectAccess])
def test_metadata_from_keeps_unknown_keys(tmp_path, cls):
    source = reader(with_unknown_key(tmp_path / 'source.bcsv'), cls)
    assert source.column_metadata() == {'b': {'uniz': 'm'}}

    same = write(tmp_path / 'same.bcsv', columns=(('a', CT.INT8), ('b', CT.INT8)), rows=[[1, 2]],
                 metadata_from=source)
    assert reader(same).header_metadata() == source.header_metadata()

    # Column k gets the attributes of source column metadata_columns[k]; given pairs go on top.
    picked = write(tmp_path / 'picked.bcsv', columns=(('x', CT.INT8), ('y', CT.INT8), ('z', CT.INT8)),
                   rows=[[1, 2, 3]], metadata_from=source, metadata_columns=['b', None, 1],
                   metadata={'user': 2}, column_metadata={'y': {'unit': 's'}})
    assert reader(picked).column_metadata() == {'x': {'uniz': 'm'}, 'y': {'unit': 's'}, 'z': {'uniz': 'm'}}
    assert reader(picked).metadata() == {'user': 2}

    # convert_file() keeps it too.
    converted = str(tmp_path / 'converted.bcsv')
    pybcsv.convert_file(tmp_path / 'source.bcsv', converted, row_codec='flat')
    assert reader(converted).header_metadata() == source.header_metadata()


@pytest.mark.parametrize('arguments, error', [
    ({'metadata_columns': [0, 1, 2]}, ValueError),
    ({'metadata_from': 'source', 'metadata_columns': [0]}, ValueError),
    ({'metadata_from': 'source', 'metadata_columns': [0, 1, 'none']}, ValueError),
    ({'metadata_from': 'closed'}, ValueError),
    ({'metadata_from': {}}, TypeError),
    ({'metadata_from': 'three'}, ValueError)])          # attributes of a column that the writer lacks
def test_bad_metadata_from_raises(tmp_path, arguments, error):
    source = write(tmp_path / 'source.bcsv', column_metadata={'s': {'unit': 'm'}})
    if arguments.get('metadata_from') in ('source', 'closed', 'three'):
        kind = arguments['metadata_from']
        arguments = arguments | {'metadata_from': reader(source)}
        if kind == 'closed':
            arguments['metadata_from'].close()
    columns = (('a', CT.INT8), ('b', CT.INT8), ('c', CT.INT8))
    if 'metadata_columns' not in arguments and error is ValueError:
        columns = columns[:2]
    with pytest.raises(error):
        write(tmp_path / 'x.bcsv', columns=columns, rows=[], **arguments)
    assert not (tmp_path / 'x.bcsv').exists()


def test_a_json_text_that_does_not_parse_raises(tmp_path):
    path = write(tmp_path / 'x.bcsv', creation_time=0, metadata={'k': [1]})
    with open(path, 'rb') as f:
        data = bytearray(f.read())
    at = data.index(b'\x02\x00\x00\x00', 24)
    end = at + 12 + struct.unpack_from('<I', data, at + 8)[0]
    data[data.index(b'[1]', at)] = ord('(')
    struct.pack_into('<Q', data, end, xxh(bytes(data[at:end]), 64))
    struct.pack_into('<I', data, end + 8, xxh(bytes(data[:end + 8]), 32))
    with open(path, 'wb') as f:
        f.write(data)
    with pytest.raises(json.JSONDecodeError) as error:
        reader(path).metadata()
    assert "in metadata 'k'" in error.value.__notes__


# ── metadata= of the columnar writers ────────────────────────────────

def columnar_writers():
    def columns(path, **kwargs):
        pybcsv.write_columns(path, {'i': np.arange(3)}, ['i'], [CT.INT64], **kwargs)

    def dataframe(path, **kwargs):
        pd = pytest.importorskip('pandas')
        pybcsv.write_dataframe(pd.DataFrame({'i': [0, 1, 2]}), path, **kwargs)

    def arrow(path, **kwargs):
        pa = pytest.importorskip('pyarrow')
        pybcsv.write_from_arrow(pa.table({'i': [0, 1, 2]}), path, **kwargs)

    def polars(path, **kwargs):
        pl = pytest.importorskip('polars')
        pybcsv.write_polars(pl.DataFrame({'i': [0, 1, 2]}), path, **kwargs)

    return [columns, dataframe, arrow, polars]


@pytest.mark.parametrize('store', columnar_writers(), ids=lambda f: f.__name__)
def test_columnar_writers_take_metadata(tmp_path, store):
    path = str(tmp_path / 'x.bcsv')
    store(path, metadata={'run': 7, 'bcsv.col.0.unit': 'm'})
    r = reader(path)
    assert F.HEADER_METADATA in r.file_flags()
    assert r.metadata() == {'run': 7} and r.column_metadata() == {'i': {'unit': 'm'}}
    assert r.read_all() == [[0], [1], [2]]


# ── convert_file() ───────────────────────────────────────────────────

SMALL = (('i', CT.INT64), ('h', CT.FLOAT16), ('a', CT.FLOAT8_E4M3), ('b', CT.FLOAT8_E5M2))
SMALL_ROWS = [[i, i / 8, i / 16, i / 4] for i in range(32)]


def magic(path):
    with open(path, 'rb') as f:
        return f.read(4)


def rows(path):
    return reader(path).read_all()


@pytest.mark.parametrize('row_codec', ROW_CODECS)
@pytest.mark.parametrize('file_codec', FILE_CODECS)
def test_convert_to_every_codec_and_to_1_5(tmp_path, row_codec, file_codec):
    source = write(tmp_path / 'source.bcsv')
    new, old = str(tmp_path / 'new.bcsv'), str(tmp_path / 'old.bcsv')
    report = pybcsv.convert_file(source, new, row_codec=row_codec, file_codec=file_codec)
    flags, _ = FILE_CODECS[file_codec]
    row_flags = {'flat': F.NONE, 'zoh': F.ZERO_ORDER_HOLD, 'delta': F.DELTA_ENCODING, 'delta_sparse': F.DELTA_SPARSE}
    assert reader(new).file_flags() == flags | row_flags[row_codec]
    assert rows(new) == ROWS and report['rows'] == 100
    assert report['packets_copied'] is ((row_codec, file_codec) == ('delta', 'packet_lz4_batch'))
    assert any(c.startswith('row codec: delta -> ') for c in report['changes']) is (row_codec != 'delta')

    report = pybcsv.convert_file(new, old, to='1.5')
    expected = flags & ~F.ZSTD_COMPRESS | row_flags[row_codec.replace('_sparse', '')]
    assert magic(old) == b'BCSV' and reader(old).file_flags() == expected
    assert reader(old).version_string().startswith('1.5.')
    assert rows(old) == ROWS
    assert any(c.startswith('file version: ') for c in report['changes'])
    assert ('row codec: delta_sparse -> delta' in report['changes']) is (row_codec == 'delta_sparse')
    assert ('file codec: packet_zstd_batch -> packet_lz4_batch' in report['changes']) \
        is (file_codec == 'packet_zstd_batch')


def test_convert_without_options_gives_identical_bytes(tmp_path):
    source = write(tmp_path / 'source.bcsv', metadata=VALUES, footer={'f': 1})
    report = pybcsv.convert_file(tmp_path / 'source.bcsv', tmp_path / 'copy.bcsv')       # PathLike
    assert report == {'rows': 100, 'packets_copied': True, 'changes': []}
    with open(source, 'rb') as a, open(tmp_path / 'copy.bcsv', 'rb') as b:
        assert a.read() == b.read()


def test_convert_merges_metadata(tmp_path):
    source = write(tmp_path / 'source.bcsv', metadata={'a': 1}, column_metadata={'v': {'unit': 'm'}}, footer={'f': 1})
    out = str(tmp_path / 'out.bcsv')
    report = pybcsv.convert_file(source, out, metadata={'a': 2, 'b': 3})
    assert reader(out).header_metadata() == {'a': 2, 'b': 3, 'bcsv.col.1.unit': 'm'}
    assert reader(out).footer_metadata() == {'f': 1} and report['changes'] == ['header metadata: changed']
    assert pybcsv.convert_file(source, out, metadata={}, footer_metadata={}, overwrite=True)['changes'] == []
    for other_section in ({'metadata': {'f': 2}}, {'footer_metadata': {'a': 2}}):
        with pytest.raises(ValueError, match='not in both'):
            pybcsv.convert_file(source, out, overwrite=True, **other_section)
    report = pybcsv.convert_file(source, out, metadata={'f': 2}, drop_metadata=True, overwrite=True)
    assert reader(out).header_metadata() == {'f': 2} and reader(out).footer_metadata() == {}
    assert 'metadata left out: a' in report['changes'] and 'metadata left out: f' not in report['changes']
    with pytest.raises(ValueError, match='footer'):
        pybcsv.convert_file(source, out, file_codec='stream', overwrite=True)
    pybcsv.convert_file(source, out, file_codec='stream', drop_metadata=True, overwrite=True)
    assert reader(out).metadata() == {}


def test_downgrade_drops_and_widens_only_on_request(tmp_path):
    source = write(tmp_path / 'source.bcsv', columns=SMALL, rows=SMALL_ROWS, row_codec='delta_sparse',
                   flags=F.BATCH_COMPRESS | F.ZSTD_COMPRESS, metadata={'a': 1})
    out = tmp_path / 'out.bcsv'
    with pytest.raises(ValueError, match='drop_metadata'):
        pybcsv.convert_file(source, out, to='1.5', widen_small_floats=True)
    with pytest.raises(ValueError, match='widen_small_floats'):
        pybcsv.convert_file(source, out, to='1.5', drop_metadata=True)
    assert not out.exists() and list(tmp_path.iterdir()) == [tmp_path / 'source.bcsv']
    with pytest.raises(ValueError, match='has no metadata'):
        pybcsv.convert_file(source, out, to='1.5', drop_metadata=True, widen_small_floats=True, metadata={'b': 2})
    report = pybcsv.convert_file(source, out, to='1.5', drop_metadata=True, widen_small_floats=True)
    r = reader(out)
    assert magic(out) == b'BCSV' and r.file_flags() == F.BATCH_COMPRESS | F.DELTA_ENCODING
    assert r.layout().get_column_types() == [CT.INT64] + [CT.FLOAT] * 3 and r.metadata() == {}
    assert r.read_all() == rows(source)
    assert 'metadata left out: a' in report['changes']
    assert sum(c.startswith('column stored as float: ') for c in report['changes']) == 3


def test_convert_keeps_small_floats(tmp_path):
    source = write(tmp_path / 'source.bcsv', columns=SMALL, rows=SMALL_ROWS)
    pybcsv.convert_file(source, tmp_path / 'out.bcsv', row_codec='delta_sparse', file_codec='packet_zstd_batch')
    r = reader(tmp_path / 'out.bcsv')
    assert r.layout().get_column_types() == [t for _, t in SMALL]
    assert r.file_flags() == F.BATCH_COMPRESS | F.ZSTD_COMPRESS | F.DELTA_SPARSE
    assert r.read_all() == rows(source)


def test_convert_arguments_raise(tmp_path):
    source = write(tmp_path / 'source.bcsv')
    out = tmp_path / 'out.bcsv'
    for kwargs in ({'to': '1.4'}, {'row_codec': 'x'}, {'file_codec': 'x'}, {'compression_level': 10},
                   {'block_size_kb': 1}, {'to': '1.5', 'row_codec': 'delta_sparse'},
                   {'metadata': {'k': (1,)}}):
        with pytest.raises((ValueError, TypeError)):
            pybcsv.convert_file(source, out, **kwargs)
    with pytest.raises(TypeError):
        pybcsv.convert_file(source, out, '1.5')                 # keyword only
    with pytest.raises(RuntimeError):
        pybcsv.convert_file(tmp_path / 'none.bcsv', out)
    with pytest.raises(ValueError):
        pybcsv.convert_file(source, source, overwrite=True)
    assert not out.exists()
    out.write_bytes(b'old')
    with pytest.raises(ValueError, match='overwrite'):
        pybcsv.convert_file(source, out)
    assert out.read_bytes() == b'old'


@pytest.mark.parametrize('file_codec', FILE_CODECS)
def test_interrupted_file(tmp_path, file_codec):
    flags, level = FILE_CODECS[file_codec]
    path = str(tmp_path / 'x.bcsv')
    writer = pybcsv.Writer(layout())
    writer.open(path, flags=flags, compression_level=level, metadata={'a': 1})
    writer.write_rows(ROWS[:50])
    writer.flush()
    size = (tmp_path / 'x.bcsv').stat().st_size
    writer.write_rows(ROWS[50:])
    writer.set_footer_metadata({} if file_codec.startswith('stream') else {'f': 1})
    writer.close()
    with open(path, 'r+b') as f:
        f.truncate(size + 7)

    with warnings.catch_warnings():
        warnings.simplefilter('error')
        r = reader(path)
        assert not r.has_footer() and r.metadata() == {'a': 1} and r.footer_metadata() == {}
        report = pybcsv.convert_file(path, tmp_path / 'out.bcsv')
    assert report['rows'] >= 50 and rows(tmp_path / 'out.bcsv') == ROWS[:report['rows']]
    assert any('no valid footer' in c for c in report['changes']) is not file_codec.startswith('stream')
    assert reader(tmp_path / 'out.bcsv').metadata() == {'a': 1}


@pytest.mark.parametrize('file_codec', FILE_CODECS)
def test_damaged_file(tmp_path, file_codec):
    flags, level = FILE_CODECS[file_codec]
    path = write(tmp_path / 'x.bcsv', flags=flags, level=level)
    with open(path, 'rb') as f:
        data = bytearray(f.read())
    stream = file_codec.startswith('stream')
    data[(len(data) if stream else data.rindex(b'BIDX')) - 2] ^= 0x55     # the last checksum
    with open(path, 'wb') as f:
        f.write(data)
    out = tmp_path / 'out.bcsv'
    with pytest.raises(RuntimeError, match='damaged'):
        pybcsv.convert_file(path, out)
    assert not out.exists()
    report = pybcsv.convert_file(path, out, salvage=True)
    assert rows(out) == ROWS[:report['rows']] and report['rows'] < 100


def test_parse_error_count(tmp_path):
    path = tmp_path / 'x.csv'
    path.write_text('i,v,s\n1,2,a\nx,2,b\n')
    r = pybcsv.CsvReader(layout())
    r.open(str(path))
    assert r.parse_error_count() == 0
    with pytest.warns(UserWarning):
        r.read_all()
    assert r.parse_error_count() == 1
