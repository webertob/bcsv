# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""FLOAT16 and both FLOAT8 types through every way to write and read them."""

import math

import numpy as np
import pytest

import pybcsv

# numpy reports a signalling NaN; FLOAT8_E5M2 has one per sign.
pytestmark = pytest.mark.filterwarnings('ignore:invalid value:RuntimeWarning')

CT = pybcsv.ColumnType
CODECS = ('flat', 'zoh', 'delta', 'delta_sparse')



def e4m3(bits):
    sign, exponent, mantissa = bits >> 7, bits >> 3 & 15, bits & 7
    if exponent == 15 and mantissa == 7:
        return math.nan
    return (-1.0) ** sign * (mantissa + 8 * (exponent > 0)) * 2.0 ** (max(exponent, 1) - 10)


# Every value of each type. FLOAT8_E5M2 is the upper byte of a FLOAT16.
E4M3 = np.array([e4m3(bits) for bits in range(256)], dtype=np.float32)
E5M2 = (np.arange(256, dtype=np.uint16) << 8).view(np.float16).astype(np.float32)
HALF = np.arange(65536, dtype=np.uint16).view(np.float16)

ALL = [(CT.FLOAT16, HALF), (CT.FLOAT8_E4M3, E4M3), (CT.FLOAT8_E5M2, E5M2)]
ids = lambda v: getattr(v, 'name', None)


def limits(ctype):
    return {CT.FLOAT16: 65504.0, CT.FLOAT8_E4M3: 448.0, CT.FLOAT8_E5M2: 57344.0}[ctype]


@pytest.fixture
def path(tmp_path):
    return str(tmp_path / 'x.bcsv')


@pytest.mark.parametrize('ctype, values', ALL, ids=ids)
@pytest.mark.parametrize('codec', CODECS)
def test_columns_hold_every_value(path, ctype, values, codec):
    pybcsv.write_columns(path, {'x': values}, ['x'], [ctype], row_codec=codec)
    got = pybcsv.read_columns(path)['x']
    assert got.dtype == values.dtype
    np.testing.assert_array_equal(got, values)
    np.testing.assert_array_equal(np.signbit(got), np.signbit(values))
    if ctype == CT.FLOAT16:                 # NaN payloads too
        np.testing.assert_array_equal(got.view(np.uint16), values.view(np.uint16))


@pytest.mark.parametrize('ctype, values', ALL, ids=ids)
def test_rows_hold_every_value(path, ctype, values):
    layout = pybcsv.Layout()
    layout.add_column('i', CT.INT32)
    layout.add_column('x', ctype)
    with pybcsv.Writer(layout) as writer:
        writer.open(path)
        writer.write_rows([[i, v] for i, v in enumerate(values.tolist())])
    with pybcsv.Reader() as reader:
        reader.open(path)
        assert reader.layout().column_type(1) == ctype
        rows = reader.read_all()
    assert all(type(x) is float for _, x in rows)
    np.testing.assert_array_equal([x for _, x in rows], values)
    batch = pybcsv.Reader()
    batch.open(path)
    np.testing.assert_array_equal(batch.read_batch(100)['x'], values[:100])
    batch.close()


@pytest.mark.parametrize('ctype', [ct for ct, _ in ALL], ids=ids)
@pytest.mark.parametrize('source', [list, np.array, lambda v: np.array(v, dtype=object)], ids=['list', 'float64', 'object'])
def test_values_are_rounded_once(path, ctype, source):
    """Between 1 and the next value: a float32 in between would turn the last one into a tie."""
    step = {CT.FLOAT16: 2.0 ** -10, CT.FLOAT8_E4M3: 2.0 ** -3, CT.FLOAT8_E5M2: 2.0 ** -2}[ctype]
    pybcsv.write_columns(path, {'x': source([1.0, 1 + step / 2, 1 + step / 2 + 2.0 ** -40])}, ['x'], [ctype])
    assert pybcsv.read_columns(path)['x'].tolist() == [1.0, 1.0, 1 + step]


def write_rows(path, ctype, value):
    layout = pybcsv.Layout()
    layout.add_column('col', ctype)
    with pybcsv.Writer(layout) as writer:
        writer.open(path, True)
        writer.write_row([value])


def write_array(path, ctype, value):
    with np.errstate(over='ignore'):
        pybcsv.write_columns(path, {'col': np.array([0.0, value])}, ['col'], [ctype])


@pytest.mark.filterwarnings('ignore:overflow:RuntimeWarning')
@pytest.mark.parametrize('write', [write_rows, write_array])
@pytest.mark.parametrize('ctype', [ct for ct, _ in ALL], ids=ids)
def test_what_does_not_fit_is_an_error(path, ctype, write):
    write(path, ctype, -limits(ctype))
    write(path, ctype, math.nan)
    for value in [limits(ctype) * 1.2, -1e300]:
        with pytest.raises(RuntimeError, match=rf"Column 'col' \({ctype.name}\): cannot store .*, it is out of range"):
            write(path, ctype, value)
    if ctype == CT.FLOAT8_E4M3:             # it has no infinity
        with pytest.raises(RuntimeError, match='cannot store inf'):
            write(path, ctype, math.inf)
    else:
        write(path, ctype, math.inf)


@pytest.mark.parametrize('ctype, values', ALL, ids=ids)
def test_arrow(path, ctype, values):
    pa = pytest.importorskip('pyarrow')
    pybcsv.write_columns(path, {'x': values}, ['x'], [ctype])
    for chunk_size in (0, 100):
        table = pybcsv.read_to_arrow(path, chunk_size=chunk_size)
        assert table.schema.field('x').type == (pa.float16() if ctype == CT.FLOAT16 else pa.float32())
        np.testing.assert_array_equal(table['x'].to_numpy(), values)
    pybcsv.write_from_arrow(table, path)
    with pybcsv.Reader() as reader:
        reader.open(path)
        assert reader.layout().column_type(0) == (CT.FLOAT16 if ctype == CT.FLOAT16 else CT.FLOAT)
    np.testing.assert_array_equal(pybcsv.read_columns(path)['x'], values)


def test_pandas(path):
    pd = pytest.importorskip('pandas')
    df = pd.DataFrame({'h': np.array([1.5, np.nan], np.float16), 'b': [0.5, 2.0]})
    pybcsv.write_dataframe(df, path, type_hints={'b': CT.FLOAT8_E4M3})
    with pybcsv.Reader() as reader:
        reader.open(path)
        assert reader.layout().get_column_types() == [CT.FLOAT16, CT.FLOAT8_E4M3]
    got = pybcsv.read_dataframe(path)
    assert [str(t) for t in got.dtypes] == ['float16', 'float32']
    pd.testing.assert_frame_equal(got, df.astype({'b': np.float32}))


def test_pandas_arrow_float16(path):
    pd = pytest.importorskip('pandas')
    pa = pytest.importorskip('pyarrow')
    df = pd.DataFrame({'h': pd.array([1.5, None], dtype=pd.ArrowDtype(pa.float16()))})
    pybcsv.write_dataframe(df, path)
    got = pybcsv.read_dataframe(path)
    assert got['h'].dtype == np.float16
    np.testing.assert_array_equal(got['h'], np.array([1.5, np.nan], np.float16))


@pytest.mark.parametrize('ctype, values', ALL, ids=ids)
def test_csv(tmp_path, ctype, values):
    layout = pybcsv.Layout()
    layout.add_column('x', ctype)
    file = str(tmp_path / 'x.csv')
    with pybcsv.CsvWriter(layout) as writer:
        writer.open(file)
        writer.write_rows([[v] for v in values.tolist()])
    with pybcsv.CsvReader(layout) as reader:
        reader.open(file)
        np.testing.assert_array_equal([x for x, in reader.read_all()], values)


def test_parquet(tmp_path):
    pa = pytest.importorskip('pyarrow')
    pq = pytest.importorskip('pyarrow.parquet')
    source, bcsv, back = (str(tmp_path / name) for name in ('a.parquet', 'a.bcsv', 'b.parquet'))
    table = pa.table({'x': pa.array(HALF)})
    pq.write_table(table, source)
    pybcsv.parquet_to_bcsv(source, bcsv)
    with pybcsv.Reader() as reader:
        reader.open(bcsv)
        assert reader.layout().column_type(0) == CT.FLOAT16
    pybcsv.bcsv_to_parquet(bcsv, back)
    got = pq.read_table(back)['x']
    assert got.type == pa.float16()
    np.testing.assert_array_equal(got.to_numpy(), HALF)
