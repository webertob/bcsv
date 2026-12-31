# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""The Python side of the cross-language matrix (tests/matrix/README.md).

Every writer of pybcsv makes what the committed fixtures hold, every reader reads them
and the golden files of released versions, and convert_file() downgrades them to 1.5.
"""

import math
import struct
import zlib
from pathlib import Path

import pytest

import pybcsv

TESTS = Path(__file__).resolve().parents[2] / 'tests'
MATRIX = TESTS / 'matrix'
GOLDEN = TESTS / 'golden' / 'data'
if not MATRIX.is_dir():                       # an sdist has no fixtures
    pytest.skip('needs tests/matrix of the repository', allow_module_level=True)

CT = pybcsv.ColumnType
F = pybcsv.FileFlags
CREATION_TIME = 1700000000
FLUSH_AFTER = 8
ROW_CODECS = ('flat', 'zoh', 'delta', 'delta_sparse')
# name: (flags, compression level, the bytes do not depend on a library version, also without metadata)
FILE_CODECS = {
    'stream': (F.STREAM_MODE, 0, True, True),
    'stream_lz4': (F.STREAM_MODE, 1, False, False),
    'packet': (F.NONE, 0, True, True),
    'packet_lz4': (F.NONE, 1, False, False),
    'packet_lz4_batch': (F.BATCH_COMPRESS, 6, False, False),
    'packet_zstd_batch': (F.BATCH_COMPRESS | F.ZSTD_COMPRESS, 3, True, True),
}
CASES = [(rc, fc, plain) for rc in ROW_CODECS for fc, spec in FILE_CODECS.items()
         for plain in (False, True)[:1 + spec[3]]]

HEADER = {'test.null': None, 'test.bool': True, 'test.int': -2**63, 'test.uint': 2**64 - 1, 'test.double': 0.1,
          'test.string': 'Grüße\0€', 'test.json': {'a': [1, 2.5, True, None], 'ü': 'x'},
          'test.bytes': b'\x00\x01\xff\x00'}
COLUMNS = {'flag': {'index': True}, 'f32': {'unit': 'm/s', 'description': 'speed'}}
FOOTER = {'test.rows': 20, 'test.note': 'done', 'bcsv.col.9.nulls_filled': 3}

# ── data.tsv ─────────────────────────────────────────────────────────

TYPES = {pybcsv.type_to_string(t): t for t in (CT.BOOL, CT.UINT8, CT.UINT16, CT.UINT32, CT.UINT64, CT.INT8,
                                               CT.INT16, CT.INT32, CT.INT64, CT.FLOAT, CT.DOUBLE, CT.STRING,
                                               CT.FLOAT16, CT.FLOAT8_E4M3, CT.FLOAT8_E5M2)}
SMALL = (CT.FLOAT16, CT.FLOAT8_E4M3, CT.FLOAT8_E5M2)
_lines = (MATRIX / 'data.tsv').read_text(encoding='utf-8').split('\n')[:-1]
NAMES = _lines[0].split('\t')
COLUMN_TYPES = [TYPES[name] for name in _lines[1].split('\t')]


def _value(ctype, text):
    if ctype == CT.BOOL:
        return text == '1'
    if ctype == CT.STRING:
        return text
    if ctype in (CT.FLOAT, CT.DOUBLE) + SMALL:
        return float(text)
    return int(text)


ROWS = [[_value(t, cell) for t, cell in zip(COLUMN_TYPES, line.split('\t'))] for line in _lines[2:]]


def layout():
    result = pybcsv.Layout()
    for name, ctype in zip(NAMES, COLUMN_TYPES):
        result.add_column(name, ctype)
    return result


# ── The canonical form of a row, the same in every language ──────────

FORMATS = {CT.UINT8: '<B', CT.UINT16: '<H', CT.UINT32: '<I', CT.UINT64: '<Q', CT.INT8: '<b', CT.INT16: '<h',
           CT.INT32: '<i', CT.INT64: '<q', CT.FLOAT: '<f', CT.DOUBLE: '<d', CT.FLOAT16: '<f',
           CT.FLOAT8_E4M3: '<f', CT.FLOAT8_E5M2: '<f'}
NAN = {'<f': bytes.fromhex('0000c07f'), '<d': bytes.fromhex('000000000000f87f')}


def canonical(types, row):
    out = bytearray()
    assert len(row) == len(types)
    for ctype, value in zip(types, row):
        if ctype == CT.BOOL:
            assert value in (True, False)
            out.append(1 if value else 0)
        elif ctype == CT.STRING:
            if value is None:                 # bytes that are not UTF-8, see golden_row()
                out += struct.pack('<I', 0xFFFFFFFF)
                continue
            data = value.encode('utf-8')
            out += struct.pack('<I', len(data)) + data
        else:
            form = FORMATS[ctype]
            if form in NAN and math.isnan(value):
                out += NAN[form]
            else:
                out += struct.pack(form, value)
    return bytes(out)


EXPECTED = [canonical(COLUMN_TYPES, row) for row in ROWS]


def check_rows(rows, types=COLUMN_TYPES):
    rows = [canonical(types, row) for row in rows]
    assert len(rows) == len(EXPECTED)
    for index, (actual, expected) in enumerate(zip(rows, EXPECTED)):
        assert actual == expected, f'row {index}'


def fixture(rc, fc, plain=False):
    return MATRIX / 'files' / f"{rc}_{fc}{'_plain' if plain else ''}.bcsv"


def exact(value):
    """A value with its type, all the way down: 1, 1.0 and True are not the same."""
    if isinstance(value, dict):
        return {k: exact(v) for k, v in value.items()}
    if isinstance(value, list):
        return [exact(v) for v in value]
    return type(value), value


def check_same_file(actual, expected):
    """Equal, but for what a patch release changes: the patch byte at offset 14 and the header checksum."""
    a, b = Path(actual).read_bytes(), Path(expected).read_bytes()
    assert len(a) == len(b), expected.name
    differ = [i for i in range(len(a)) if a[i] != b[i]]
    assert not differ or (differ[0] == 14 and len(differ) <= 5 and (len(differ) == 1 or differ[-1] - differ[1] < 4)), \
        f'{expected.name}: bytes {differ[:10]} differ'


def open_reader(path, cls=pybcsv.Reader):
    reader = cls()
    assert reader.open(str(path)), path
    return reader


def check_metadata(reader, plain, stream, creation_time=CREATION_TIME):
    header = {} if plain else HEADER
    footer = {} if plain or stream else FOOTER
    columns = {} if plain else {name: dict(attributes) for name, attributes in COLUMNS.items()}
    if footer:
        columns['f32']['nulls_filled'] = 3
    pairs = dict(header)
    pairs.update((k, v) for k, v in footer.items() if not k.startswith('bcsv.'))
    assert exact(reader.metadata()) == exact(pairs)
    assert exact({k: v for k, v in reader.header_metadata().items() if not k.startswith('bcsv.')}) == exact(header)
    assert exact(reader.footer_metadata()) == exact(footer)
    assert exact(reader.column_metadata()) == exact(columns)
    assert reader.has_footer() is (not stream)
    if creation_time is not None:
        assert reader.creation_time() == creation_time
    assert bool(reader.file_flags() & F.HEADER_METADATA) is (not plain)


# ── Readers ──────────────────────────────────────────────────────────

def arrow_rows(table):
    assert table.column_names == NAMES
    columns = [table.column(i).to_pylist() for i in range(table.num_columns)]
    return [list(row) for row in zip(*columns)]


def column_rows(columns):
    assert list(columns) == NAMES
    return [list(row) for row in zip(*(columns[name] for name in NAMES))]


def check_every_reader(path, stream, types=COLUMN_TYPES):
    def check(rows):
        check_rows(rows, types)

    reader = open_reader(path)
    assert reader.layout().get_column_names() == NAMES
    assert reader.layout().get_column_types() == types
    by_value, by_dict = [], []
    while reader.read_next():
        by_value.append([reader.row_value(c) for c in range(len(NAMES))])
        row = reader.row_dict()
        by_dict.append([row[name] for name in NAMES])
    check(by_value)
    check(by_dict)
    check(list(open_reader(path)))
    batched = open_reader(path)
    rows = []
    while (batch := batched.read_batch(7)) is not None:   # by column, None at the end
        rows += column_rows(batch)
    check(rows)

    sampler = pybcsv.Sampler(open_reader(path))
    assert sampler.set_selection('X[0][*]')
    check(sampler.bulk())

    if not stream:
        direct = open_reader(path, pybcsv.ReaderDirectAccess)
        assert len(direct) == len(ROWS)
        check([direct[i] for i in reversed(range(len(direct)))][::-1])
        check([direct.read(i) for i in range(len(direct))])

    check(column_rows(pybcsv.read_columns(str(path))))


def check_arrow_readers(path, stream, types=COLUMN_TYPES):
    pytest.importorskip('pyarrow')
    check_rows(arrow_rows(pybcsv.read_to_arrow(str(path))), types)
    check_rows(arrow_rows(pybcsv.read_to_arrow(str(path), chunk_size=7, dictionary=True)), types)
    if not stream:
        direct = open_reader(path, pybcsv.ReaderDirectAccess)
        rows = []
        for batch in pybcsv.iter_arrow_batches(direct, batch_size=7):
            columns = [batch.column(i).to_pylist() for i in range(batch.num_columns)]
            rows += [list(row) for row in zip(*columns)]
        check_rows(rows, types)


def frame_rows(frame):
    assert list(frame.columns) == NAMES
    return [list(row) for row in zip(*(frame[name].tolist() for name in NAMES))]


def polars_rows(frame):
    assert frame.columns == NAMES
    return [list(row) for row in frame.iter_rows()]


@pytest.mark.parametrize('rc, fc, plain', CASES)
def test_every_reader_reads_the_fixture(rc, fc, plain):
    path = fixture(rc, fc, plain)
    stream = fc.startswith('stream')
    check_every_reader(path, stream)
    check_metadata(open_reader(path), plain, stream)
    if not stream:
        check_metadata(open_reader(path, pybcsv.ReaderDirectAccess), plain, stream)


@pytest.mark.parametrize('rc, fc', [(rc, fc) for rc in ROW_CODECS for fc in FILE_CODECS])
def test_arrow_readers(rc, fc):
    check_arrow_readers(fixture(rc, fc), fc.startswith('stream'))


@pytest.mark.parametrize('rc', ROW_CODECS)
def test_pandas_and_polars_readers(rc):
    pytest.importorskip('pandas')
    pytest.importorskip('polars')
    pytest.importorskip('pyarrow')
    for fc in ('packet', 'stream'):
        check_rows(frame_rows(pybcsv.read_dataframe(str(fixture(rc, fc)), optimize_dtypes=False)))
        check_rows(frame_rows(pybcsv.read_dataframe(str(fixture(rc, fc)))))
        check_rows(polars_rows(pybcsv.read_polars(str(fixture(rc, fc)))))


# ── Writers ──────────────────────────────────────────────────────────

def open_writer(path, rc, fc, plain):
    flags, level = FILE_CODECS[fc][:2]
    writer = pybcsv.Writer(layout(), rc)
    metadata = {} if plain else {'metadata': HEADER, 'column_metadata': COLUMNS}
    assert writer.open(str(path), True, level, 64, flags, creation_time=CREATION_TIME, **metadata)
    if not plain and not fc.startswith('stream'):
        writer.set_footer_metadata(FOOTER)
    return writer


def record_batch(rows):
    import pyarrow as pa
    arrow = {CT.BOOL: pa.bool_(), CT.UINT8: pa.uint8(), CT.UINT16: pa.uint16(), CT.UINT32: pa.uint32(),
             CT.UINT64: pa.uint64(), CT.INT8: pa.int8(), CT.INT16: pa.int16(), CT.INT32: pa.int32(),
             CT.INT64: pa.int64(), CT.FLOAT: pa.float32(), CT.DOUBLE: pa.float64(), CT.STRING: pa.string(),
             CT.FLOAT16: pa.float16(), CT.FLOAT8_E4M3: pa.float32(), CT.FLOAT8_E5M2: pa.float32()}
    import numpy as np                       # older pyarrow takes halffloat from numpy only
    arrays = [pa.array(np.array([row[c] for row in rows], np.float16) if t == CT.FLOAT16 else [row[c] for row in rows],
                       arrow[t]) for c, t in enumerate(COLUMN_TYPES)]
    return pa.record_batch(arrays, names=NAMES)


def by_row(writer, rows):
    for row in rows:
        writer.write_row(row)


def by_rows(writer, rows):
    writer.write_rows(rows)


def by_batch(writer, rows):
    pytest.importorskip('pyarrow')
    writer.write_batch(record_batch(rows))


@pytest.mark.parametrize('write', [by_row, by_rows, by_batch])
@pytest.mark.parametrize('rc, fc, plain', CASES)
def test_writer_makes_the_fixture(tmp_path, rc, fc, plain, write):
    path = tmp_path / 'x.bcsv'
    with open_writer(path, rc, fc, plain) as writer:
        write(writer, ROWS[:FLUSH_AFTER])
        writer.flush()
        write(writer, ROWS[FLUSH_AFTER:])
    if FILE_CODECS[fc][2]:
        check_same_file(path, fixture(rc, fc, plain))
    reader = open_reader(path)
    assert reader.compression_level() == FILE_CODECS[fc][1]
    assert reader.file_flags() == open_reader(fixture(rc, fc, plain)).file_flags()
    check_metadata(reader, plain, fc.startswith('stream'))
    check_rows(list(reader))


def numpy_columns():
    import numpy as np
    dtypes = {CT.BOOL: np.bool_, CT.UINT8: np.uint8, CT.UINT16: np.uint16, CT.UINT32: np.uint32,
              CT.UINT64: np.uint64, CT.INT8: np.int8, CT.INT16: np.int16, CT.INT32: np.int32,
              CT.INT64: np.int64, CT.FLOAT: np.float32, CT.DOUBLE: np.float64, CT.FLOAT16: np.float16,
              CT.FLOAT8_E4M3: np.float32, CT.FLOAT8_E5M2: np.float32}
    return {name: [row[c] for row in ROWS] if ctype == CT.STRING else np.array([row[c] for row in ROWS], dtypes[ctype])
            for c, (name, ctype) in enumerate(zip(NAMES, COLUMN_TYPES))}


HINTS = dict(zip(NAMES, COLUMN_TYPES))


def check_columnar_file(path, rc, level=6, types=COLUMN_TYPES):
    """Of a writer that opens the file itself: header metadata only, the time of now."""
    reader = open_reader(path)
    assert reader.layout().get_column_names() == NAMES
    assert reader.layout().get_column_types() == types
    assert exact(reader.header_metadata()) == exact(HEADER)
    assert reader.has_footer() and reader.compression_level() == level
    bit = {'flat': F.NONE, 'zoh': F.ZERO_ORDER_HOLD, 'delta': F.DELTA_ENCODING, 'delta_sparse': F.DELTA_SPARSE}[rc]
    assert reader.file_flags() & (F.ZERO_ORDER_HOLD | F.DELTA_ENCODING | F.DELTA_SPARSE) == bit
    check_rows(list(reader), types)


@pytest.mark.parametrize('rc', ROW_CODECS)
def test_write_columns(tmp_path, rc):
    pytest.importorskip('numpy')
    path = tmp_path / 'x.bcsv'
    pybcsv.write_columns(str(path), numpy_columns(), NAMES, COLUMN_TYPES, rc, metadata=HEADER)
    check_columnar_file(path, rc)


@pytest.mark.parametrize('rc', ROW_CODECS)
def test_write_from_arrow(tmp_path, rc):
    pa = pytest.importorskip('pyarrow')
    path = tmp_path / 'x.bcsv'
    # Arrow has no 8-bit float and BCSV takes a column's type from the table: FLOAT for those.
    types = [CT.FLOAT if t in (CT.FLOAT8_E4M3, CT.FLOAT8_E5M2) else t for t in COLUMN_TYPES]
    table = pa.Table.from_batches([record_batch(ROWS)])
    pybcsv.write_from_arrow(table, str(path), rc, metadata=HEADER)
    check_columnar_file(path, rc, types=types)


@pytest.mark.parametrize('rc', ROW_CODECS)
def test_write_dataframe(tmp_path, rc):
    pd = pytest.importorskip('pandas')
    path = tmp_path / 'x.bcsv'
    pybcsv.write_dataframe(pd.DataFrame(numpy_columns()), str(path), row_codec=rc, type_hints=HINTS, metadata=HEADER)
    check_columnar_file(path, rc)


@pytest.mark.parametrize('rc', ROW_CODECS)
def test_write_polars(tmp_path, rc):
    pl = pytest.importorskip('polars')
    pytest.importorskip('pyarrow')
    path = tmp_path / 'x.bcsv'
    kinds = {CT.BOOL: pl.Boolean, CT.UINT8: pl.UInt8, CT.UINT16: pl.UInt16, CT.UINT32: pl.UInt32,
             CT.UINT64: pl.UInt64, CT.INT8: pl.Int8, CT.INT16: pl.Int16, CT.INT32: pl.Int32, CT.INT64: pl.Int64,
             CT.FLOAT: pl.Float32, CT.DOUBLE: pl.Float64, CT.STRING: pl.String}
    types = [CT.FLOAT if t in SMALL else t for t in COLUMN_TYPES]
    frame = pl.DataFrame([pl.Series(name, [row[c] for row in ROWS], kinds[types[c]]) for c, name in enumerate(NAMES)])
    pybcsv.write_polars(frame, str(path), row_codec=rc, metadata=HEADER)
    check_columnar_file(path, rc, types=types)


# ── Downgrade to 1.5 (K5) ────────────────────────────────────────────

@pytest.mark.parametrize('rc', ROW_CODECS)
def test_downgrade(tmp_path, rc):
    path = tmp_path / 'x.bcsv'
    report = pybcsv.convert_file(fixture(rc, 'packet'), path, to='1.5', drop_metadata=True, widen_small_floats=True)
    assert report['rows'] == len(ROWS) and report['changes']
    expected = MATRIX / 'files' / f'{rc}_v15.bcsv'
    check_same_file(path, expected)
    types = [CT.FLOAT if t in SMALL else t for t in COLUMN_TYPES]
    reader = open_reader(expected)
    assert reader.version_string() == '1.5.0'
    assert reader.creation_time() == CREATION_TIME and reader.metadata() == {}
    check_every_reader(expected, False, types)
    check_arrow_readers(expected, False, types)


# ── Golden files of released versions (K4, K5) ───────────────────────

GOLDEN_DIGESTS = dict(line.split('\t', 1)
                      for line in (MATRIX / 'golden.tsv').read_text(encoding='utf-8').splitlines())


def golden_row(reader, types):
    """The current row, with None for a string that a str cannot hold."""
    row = []
    for c in range(len(types)):
        try:
            row.append(reader.row_value(c))
        except UnicodeDecodeError:
            row.append(None)
    return row


def has_bytes_no_str_holds(path, types):
    reader = open_reader(path)
    while reader.read_next():
        if None in golden_row(reader, types):
            return True
    return False


def check_bulk_reader(read, types, expected, not_text, what):
    if not_text:
        with pytest.raises(UnicodeDecodeError):
            read()
    else:
        assert [canonical(types, row) for row in read()] == expected, what


def golden_rows(path):
    reader = open_reader(path)
    types = reader.layout().get_column_types()
    rows = []
    while reader.read_next():
        rows.append(canonical(types, golden_row(reader, types)))
    return types, rows


def test_golden_digests_list_every_file():
    files = {f'{p.parent.name}/{p.name}' for p in GOLDEN.glob('*/*.bcsv')}
    assert set(GOLDEN_DIGESTS) == files
    refused = {name for name, digest in GOLDEN_DIGESTS.items() if digest == 'refused'}
    assert refused == {name for name in files if name.startswith(('1.0', '1.1'))}


@pytest.mark.parametrize('name', [n for n, d in GOLDEN_DIGESTS.items() if d == 'refused'])
def test_golden_of_1_0_and_1_1_is_refused(name, tmp_path):
    with pytest.raises(RuntimeError, match=r'1\.[01]'):
        pybcsv.Reader().open(str(GOLDEN / name))
    with pytest.raises(RuntimeError):
        pybcsv.convert_file(GOLDEN / name, tmp_path / 'x.bcsv', to='1.5')


@pytest.mark.parametrize('release', sorted({n.split('/')[0] for n, d in GOLDEN_DIGESTS.items() if d != 'refused'}))
def test_golden_files(release, tmp_path):
    names = [n for n, d in GOLDEN_DIGESTS.items() if d != 'refused' and n.startswith(release + '/')]
    assert names
    for name in names:
        rows, _, _, digest, _ = GOLDEN_DIGESTS[name].split('\t')
        path = GOLDEN / name
        types, sequential = golden_rows(path)
        crc = 0
        for row in sequential:
            crc = zlib.crc32(row, crc)
        assert (len(sequential), format(crc, '08x')) == (int(rows), digest), name

        # A reader that hands out more than one cell raises for a string that a str cannot hold.
        not_text = has_bytes_no_str_holds(path, types)
        check_bulk_reader(lambda: list(zip(*pybcsv.read_columns(str(path)).values())), types, sequential, not_text,
                          f'{name}: read_columns')
        reader = open_reader(path)
        if not reader.file_flags() & F.STREAM_MODE:
            direct = open_reader(path, pybcsv.ReaderDirectAccess)
            check_bulk_reader(lambda: [direct[i] for i in range(len(direct))], types, sequential, not_text,
                              f'{name}: by index')

        for to in ('1.5', '1.6'):
            out = tmp_path / 'x.bcsv'
            out.unlink(missing_ok=True)
            assert pybcsv.convert_file(path, out, to=to)['rows'] == int(rows), name
            assert golden_rows(out)[1] == sequential, f'{name}: to {to}'
