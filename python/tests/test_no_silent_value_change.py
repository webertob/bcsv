# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""No write path and no read stores or returns another value without an error.

Up to 1.5.26 a value an integer or BOOL column cannot hold was wrapped (300 -> 44
in INT8), truncated (3.9 -> 3) or replaced by garbage (NaN, Arrow null), and a
finite value beyond the FLOAT range became infinity.
"""

import math
import warnings
from decimal import Decimal
from ipaddress import IPv4Address

import numpy as np
import pytest

import pybcsv

CT = pybcsv.ColumnType
INTS = {CT.INT8: np.int8, CT.INT16: np.int16, CT.INT32: np.int32, CT.INT64: np.int64,
        CT.UINT8: np.uint8, CT.UINT16: np.uint16, CT.UINT32: np.uint32, CT.UINT64: np.uint64}
# numpy raises some of these itself, with its own exception types.
REFUSED = (RuntimeError, OverflowError, ValueError, TypeError)


def ids(v):
    return str(v).split('.')[-1] if isinstance(v, CT) else None


def limits(ctype):
    if ctype == CT.BOOL:
        return 0, 1
    info = np.iinfo(INTS[ctype])
    return int(info.min), int(info.max)


def layout(ctype):
    lay = pybcsv.Layout()
    lay.add_column('col', ctype)
    return lay


def read(path):
    with pybcsv.Reader() as r:
        r.open(path)
        return [row[0] for row in r.read_all()]


def by_row(path, ctype, value):
    with pybcsv.Writer(layout(ctype)) as w:
        w.open(path, overwrite=True)
        w.write_row([value])


def by_rows(path, ctype, value):
    with pybcsv.Writer(layout(ctype)) as w:
        w.open(path, overwrite=True)
        w.write_rows([[value]])


def by_csv_writer(path, ctype, value):
    with pybcsv.CsvWriter(layout(ctype)) as w:
        w.open(path, overwrite=True)
        w.write_row([value])


def by_list(path, ctype, value):
    pybcsv.write_columns(path, {'col': [value]}, ['col'], [ctype])


def by_array(path, ctype, value):
    pybcsv.write_columns(path, {'col': np.array([value])}, ['col'], [ctype])


def by_object_array(path, ctype, value):
    pybcsv.write_columns(path, {'col': np.array([value], dtype=object)}, ['col'], [ctype])


def by_dataframe(path, ctype, value):
    pd = pytest.importorskip('pandas')
    pybcsv.write_dataframe(pd.DataFrame({'col': [value]}), path, type_hints={'col': ctype})


def by_csv_file(path, ctype, value):
    pytest.importorskip('pandas')
    with open(path + '.csv', 'w') as f:
        f.write(f'col\n{value}\n')
    pybcsv.from_csv(path + '.csv', path, type_hints={'col': ctype})


def by_arrow_batch(path, ctype, value):
    pa = pytest.importorskip('pyarrow')
    batch = pa.record_batch({'col': pa.array(np.array([value]))})
    with pybcsv.Writer(layout(ctype)) as w:
        w.open(path, overwrite=True)
        w.write_batch(batch)


PATHS = [by_row, by_rows, by_csv_writer, by_list, by_array, by_object_array,
         by_dataframe, by_csv_file, by_arrow_batch]


@pytest.mark.parametrize('write', PATHS)
@pytest.mark.parametrize('ctype', [CT.BOOL, *INTS], ids=ids)
def test_values_that_do_not_fit_raise(tmp_bcsv, ctype, write):
    lo, hi = limits(ctype)
    bad = [lo - 1, hi + 1, 0.5, 3.9, -0.5, math.inf, -math.inf, 1e30]
    if write is not by_dataframe and write is not by_csv_file:
        bad.append(math.nan)          # pandas: a missing value, filled with a warning
    for value in bad:
        if write is by_arrow_batch and isinstance(value, int) and not -2**63 <= value < 2**64:
            continue                  # not an Arrow value in the first place
        with pytest.raises(REFUSED):
            write(tmp_bcsv, ctype, value)


@pytest.mark.parametrize('write', PATHS)
@pytest.mark.parametrize('ctype', [CT.BOOL, *INTS], ids=ids)
def test_values_that_fit_are_stored(tmp_bcsv, ctype, write):
    lo, hi = limits(ctype)
    for value in [lo, hi, 0, 1, 0.0, 1.0, True, False]:
        with warnings.catch_warnings():
            warnings.simplefilter('error')
            write(tmp_bcsv, ctype, value)
        if write is not by_csv_writer:
            got = read(tmp_bcsv)
            assert got == [value] and type(got[0]) is (bool if ctype == CT.BOOL else int)


@pytest.mark.parametrize('src', [np.int8, np.int16, np.int32, np.int64, np.uint8, np.uint16,
                                 np.uint32, np.uint64, np.float16, np.float32, np.float64,
                                 np.longdouble, np.complex128, '>i4', '>f8', object])
@pytest.mark.parametrize('ctype', [CT.BOOL, *INTS], ids=ids)
def test_every_array_dtype(tmp_bcsv, ctype, src):
    """The limits of the source dtype go into the column exactly or not at all."""
    lo, hi = limits(ctype)
    dtype = np.dtype(src)
    values = [0, 1, 3, 100]
    if dtype.kind in 'iu':
        values += [int(np.iinfo(dtype).min), int(np.iinfo(dtype).max)]
    elif dtype.kind == 'f':
        values += [-1.0, 0.5, float(2**15), 2.0**31, 2.0**32, 2.0**63, 2.0**64, -2.0**63]
    for value in values:
        with np.errstate(over='ignore'), warnings.catch_warnings():
            warnings.simplefilter('ignore')
            data = np.array([0, value, 1], dtype=dtype)
        if data.tolist()[1] != value:
            continue

        def write():
            with warnings.catch_warnings():
                warnings.simplefilter('ignore', RuntimeWarning)      # numpy's own, on the cast
                pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [ctype])

        if lo <= value <= hi and value == int(value):
            write()
            assert read(tmp_bcsv) == [0, value, 1]
        else:
            with pytest.raises(RuntimeError, match=r"'col'.*row 1"):
                write()


@pytest.mark.parametrize('write', [w for w in PATHS if w not in (by_list, by_object_array)])
def test_error_names_column_and_value(tmp_bcsv, write):
    with pytest.raises(RuntimeError, match=r"Column 'col' \(INT8\): cannot store 300 exactly"):
        write(tmp_bcsv, CT.INT8, 300)


def test_numpy_error_gets_the_column_as_a_note(tmp_bcsv):
    with pytest.raises(ValueError) as e:
        by_list(tmp_bcsv, CT.INT8, 'no')
    assert "'col'" in e.value.__notes__[0]


def test_strings(tmp_bcsv):
    for text, want in [('12', 12), (' -12 ', -12), ('3.0', 3), ('3.', 3)]:
        by_row(tmp_bcsv, CT.INT8, text)
        assert read(tmp_bcsv) == [want]
    for text in ['300', '-200', '3.9', '1e3', '12abc', '1,5', '3.0x', '3.01', '', '.', '9' * 30]:
        with pytest.raises(RuntimeError):
            by_row(tmp_bcsv, CT.INT8, text)
    # A non-empty string is True for numpy, whatever it says.
    for write in (by_list, by_array, by_object_array):
        for text in ('True', 'true', '1'):
            write(tmp_bcsv, CT.BOOL, text)
            assert read(tmp_bcsv) == [True]
        for text in ('False', '0', 'no', ''):
            with pytest.raises(REFUSED):
                write(tmp_bcsv, CT.BOOL, text)


def test_none_is_refused(tmp_bcsv):
    for ctype in (CT.BOOL, CT.INT32):
        for write in (by_row, by_rows, by_list, by_object_array):
            with pytest.raises(REFUSED):
                write(tmp_bcsv, ctype, None)


def test_object_values_numpy_accepts(tmp_bcsv):
    """What write_columns took without loss, it still takes."""
    for ctype, value, want in [(CT.INT8, Decimal('3'), 3), (CT.UINT32, IPv4Address('10.0.0.1'), 167772161),
                               (CT.BOOL, np.bool_(True), True), (CT.BOOL, np.int64(1), True),
                               (CT.INT8, np.float32(3.0), 3), (CT.INT8, b'12', 12),
                               (CT.INT64, 2**53 + 1, 2**53 + 1)]:
        for data in ([value], (value,), np.array([value], dtype=object)):
            pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [ctype])
            assert read(tmp_bcsv) == [want]
    for ctype, value in [(CT.INT8, Decimal('3.5')), (CT.INT8, np.float32(3.5)), (CT.BOOL, np.int64(2))]:
        for data in ([value], np.array([value], dtype=object)):
            with pytest.raises(RuntimeError, match="'col'"):
                pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [ctype])
    pybcsv.write_columns(tmp_bcsv, {'col': [2**53 + 1, 1.0]}, ['col'], [CT.INT64])
    assert read(tmp_bcsv) == [2**53 + 1, 1]


def test_datetime64_is_stored_as_its_count(tmp_bcsv):
    stamps = np.array(['1969-12-31', '2026-01-01'], dtype='datetime64[ns]')
    pybcsv.write_columns(tmp_bcsv, {'col': stamps}, ['col'], [CT.INT64])
    assert read(tmp_bcsv) == stamps.astype(np.int64).tolist()
    for ctype in (CT.INT32, CT.UINT64):
        with pytest.raises(RuntimeError, match="'col'"):
            pybcsv.write_columns(tmp_bcsv, {'col': stamps}, ['col'], [ctype])


def test_empty_and_long_columns(tmp_bcsv):
    for data in ([], np.array([], dtype=np.float64), np.array([], dtype=object)):
        pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [CT.INT8])
        assert read(tmp_bcsv) == []
    n = 200_000                       # more than one block of the element check
    for data in ([0] * n, np.zeros(n), np.zeros(n, dtype=object)):
        data[150_000] = 3.5
        with pytest.raises(RuntimeError, match=r"3\.5 .*row 150000"):
            pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [CT.INT8])
        data[150_000] = 7
        pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [CT.INT8])
        assert sum(read(tmp_bcsv)) == 7


@pytest.mark.parametrize('codec', ['delta', 'zoh', 'flat'])
def test_writer_stays_usable(tmp_bcsv, codec):
    """A refused row leaves nothing behind, neither in the file nor in the next row."""
    lay = pybcsv.Layout()
    for name, t in [('a', CT.INT32), ('s', CT.STRING), ('b', CT.INT8), ('f', CT.BOOL)]:
        lay.add_column(name, t)
    good = [[i, f's{i // 3}', i % 5, i % 2 == 0] for i in range(20)]
    with pybcsv.Writer(lay, codec) as w:
        w.open(tmp_bcsv, overwrite=True)
        for row in good[:10]:
            w.write_row(row)
            with pytest.raises(RuntimeError, match="'b'"):
                w.write_row([999, 'refused', 300, True])
        assert w.row_count() == 10
        with pytest.raises(RuntimeError, match="'f'"):
            w.write_rows(good[10:15] + [[999, 'refused', 1, 2]] + good[15:])
        assert w.row_count() == 15    # the rows before the refused one are written
        w.write_rows(good[15:])
    with pybcsv.Reader() as r:
        r.open(tmp_bcsv)
        assert r.read_all() == good


def test_refused_columns_leave_the_file_alone(tmp_bcsv):
    by_list(tmp_bcsv, CT.INT8, 5)
    with pytest.raises(RuntimeError):
        by_array(tmp_bcsv, CT.INT8, 300)
    assert read(tmp_bcsv) == [5]


def test_arrow_nulls(tmp_bcsv):
    pa = pytest.importorskip('pyarrow')
    for ctype, dtype in [(CT.BOOL, pa.bool_()), *((c, pa.from_numpy_dtype(t)) for c, t in INTS.items())]:
        table = pa.table({'col': pa.array([1, None, 0], type=pa.int64()).cast(dtype)})
        with pytest.raises(RuntimeError, match=r"'col'.* 1 null value"):
            pybcsv.write_from_arrow(tmp_bcsv, table)
        with pybcsv.Writer(layout(ctype)) as w:
            w.open(tmp_bcsv, overwrite=True)
            with pytest.raises(RuntimeError, match=r"'col'.* 1 null value"):
                w.write_batch(table.to_batches()[0])
            w.write_batch(table.slice(2).to_batches()[0])      # no null in this part
        assert read(tmp_bcsv) == [0]
    # Float and string columns are as before: NaN and "".
    table = pa.table({'d': pa.array([1.5, None]), 's': pa.array(['x', None])})
    pybcsv.write_from_arrow(tmp_bcsv, table)
    got = pybcsv.read_columns(tmp_bcsv)
    assert got['d'][0] == 1.5 and math.isnan(got['d'][1]) and got['s'] == ['x', '']


def test_polars_nulls(tmp_bcsv):
    pl = pytest.importorskip('polars')
    pytest.importorskip('pyarrow')
    with pytest.raises(RuntimeError, match="'col'.*null"):
        pybcsv.write_polars(pl.DataFrame({'col': [1, None]}), tmp_bcsv)


def test_dataframe_missing_values_still_warn(tmp_bcsv):
    pd = pytest.importorskip('pandas')
    for col in ([1.0, math.nan], pd.array([1, None], dtype='Int64')):
        with pytest.warns(UserWarning, match='NaN/None'):
            pybcsv.write_dataframe(pd.DataFrame({'col': col}), tmp_bcsv, type_hints={'col': CT.INT8})
        assert read(tmp_bcsv) == [1, 0]
    with pytest.warns(UserWarning), pytest.raises(RuntimeError, match='300'):
        pybcsv.write_dataframe(pd.DataFrame({'col': [300, math.nan]}), tmp_bcsv, type_hints={'col': CT.INT8})


FLOAT_MAX = float(np.finfo(np.float32).max)


@pytest.mark.parametrize('write', PATHS)
def test_float_overflow_raises(tmp_bcsv, write):
    for value in (1e39, -1e39, 1e300, 3.5e38):
        with pytest.raises(RuntimeError, match=r"Column 'col' \(FLOAT\): cannot store .*out of range"), \
                warnings.catch_warnings():
            warnings.simplefilter('ignore', RuntimeWarning)      # numpy's own, on the cast
            write(tmp_bcsv, CT.FLOAT, value)
    for value in (FLOAT_MAX, -FLOAT_MAX, 0.1, 1e-50, 3, math.inf, -math.inf, math.nan):
        write(tmp_bcsv, CT.FLOAT, value)
        if write is not by_csv_writer:
            want = float(np.float32(value))
            got = read(tmp_bcsv)[0]
            assert got == want or (got != got and want != want)
    write(tmp_bcsv, CT.DOUBLE, 1e300)


def test_float_overflow_of_other_inputs(tmp_bcsv):
    big = [1e300, np.float64(1e300), 10**60, '1e300', Decimal('1e300')]
    fine = ['inf', '-Infinity', Decimal('Infinity'), np.float32(np.inf), '1.5', None]
    with warnings.catch_warnings():
        warnings.simplefilter('ignore', RuntimeWarning)
        for value in big:
            for data in ([value], [math.inf, value], np.array([math.inf, value], dtype=object)):
                with pytest.raises(REFUSED):
                    pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [CT.FLOAT])
        for value in big[:4]:
            with pytest.raises(REFUSED):
                by_row(tmp_bcsv, CT.FLOAT, value)
        with pytest.raises(RuntimeError, match='row 2'):
            pybcsv.write_columns(tmp_bcsv, {'col': np.array([math.inf, 1, 1e39])}, ['col'], [CT.FLOAT])
    for value in fine:
        for data in ([value], np.array([value], dtype=object)):
            pybcsv.write_columns(tmp_bcsv, {'col': data}, ['col'], [CT.FLOAT])
            got = read(tmp_bcsv)[0]
            assert got == 1.5 if value == '1.5' else not math.isfinite(got)


@pytest.mark.parametrize('ctype', [CT.FLOAT, CT.DOUBLE], ids=ids)
def test_text_into_a_float_column_must_be_a_number(tmp_bcsv, ctype):
    for write in (by_row, by_rows, by_csv_writer, by_list, by_object_array):
        for text in ('2.5abc', '1,5', '1.5 2', '3;', '1e', '1.2.3', 'abc', '', ' '):
            with pytest.raises(REFUSED):
                write(tmp_bcsv, ctype, text)
        for text, want in [('2.5', 2.5), (' 2.5 ', 2.5), ('1e3', 1000.0), ('-.5', -0.5), ('3.', 3.0), ('inf', math.inf)]:
            write(tmp_bcsv, ctype, text)
            if write is not by_csv_writer:
                assert read(tmp_bcsv) == [want]
    by_row(tmp_bcsv, ctype, 'nan')
    assert math.isnan(read(tmp_bcsv)[0])


def test_float_overflow_in_nullable_column(tmp_bcsv):
    pd = pytest.importorskip('pandas')
    for dtype in ('Float64', object):
        for values in ([1e300, None], [1.5, None]):
            df = pd.DataFrame({'col': pd.array(values, dtype=dtype)})
            if values[0] > 2:
                with pytest.raises(RuntimeError, match='out of range'), warnings.catch_warnings():
                    warnings.simplefilter('ignore', RuntimeWarning)
                    pybcsv.write_dataframe(df, tmp_bcsv, type_hints={'col': CT.FLOAT})
            else:
                pybcsv.write_dataframe(df, tmp_bcsv, type_hints={'col': CT.FLOAT})
                got = read(tmp_bcsv)
                assert got[0] == 1.5 and math.isnan(got[1])


# ── from_csv: texts pandas takes for missing values ─────────────────────────

def csv_columns(path, text, **kwargs):
    pytest.importorskip('pandas')
    with open(path + '.csv', 'w') as f:
        f.write(text)
    with warnings.catch_warnings():
        warnings.simplefilter('ignore', UserWarning)
        pybcsv.from_csv(path + '.csv', path, **kwargs)
    return {k: v if isinstance(v, list) else v.tolist() for k, v in pybcsv.read_columns(path).items()}


def test_from_csv_keeps_na_texts_of_string_columns(tmp_bcsv):
    got = csv_columns(tmp_bcsv, 's,x,i,b\nNA,1.5,1,True\nnull,NA,2,NA\nNone,null,3,False\n,,4,\nabc,2.5,5,True\n')
    assert got['s'] == ['NA', 'null', 'None', '', 'abc']
    assert [v if v == v else None for v in got['x']] == [1.5, None, None, None, 2.5]
    assert got['i'] == [1, 2, 3, 4, 5]
    assert got['b'] == ['True', 'NA', 'False', '', 'True']       # not a bool column


def test_from_csv_na_texts_with_hints(tmp_bcsv):
    text = 'a,b\n1,NA\nNA,2\n3,4\n'
    got = csv_columns(tmp_bcsv, text, type_hints={'a': CT.STRING, 'b': CT.INT32})
    assert got == {'a': ['1', 'NA', '3'], 'b': [0, 2, 4]}        # numeric: missing, as before


def test_from_csv_keeps_the_text_of_columns_hinted_as_string(tmp_bcsv):
    text = 'id,n,x\n007,007,1\n1.50,2,2\nTRUE,3,3\n,4,4\nNA,5,5\n'
    hints = {'id': CT.STRING, 'not there': CT.STRING}
    ids_ = ['007', '1.50', 'TRUE', '', 'NA']
    assert csv_columns(tmp_bcsv, text, type_hints=hints) == {'id': ids_, 'n': [7, 2, 3, 4, 5], 'x': [1, 2, 3, 4, 5]}
    zeros = 'id,x\n007,1\n010,2\n'
    hints = {'id': CT.STRING}
    assert csv_columns(tmp_bcsv, zeros, type_hints=hints) == {'id': ['007', '010'], 'x': [1, 2]}
    # What the caller tells pandas about the column goes first.
    dtype = {'x': 'float64'}
    assert csv_columns(tmp_bcsv, zeros, type_hints=hints, dtype=dtype) == {'id': ['007', '010'], 'x': [1.0, 2.0]}
    assert dtype == {'x': 'float64'}
    assert csv_columns(tmp_bcsv, zeros, type_hints=hints, dtype={'id': 'int64'})['id'] == ['7', '10']
    assert csv_columns(tmp_bcsv, zeros, type_hints=hints, converters={'id': lambda s: s + '!'})['id'] == ['007!', '010!']


@pytest.mark.parametrize('blocks', [('007', 'abc'), ('TRUE', '01'), ('TRUE', 'NA'), ('1.50', 'x', 'NA')])
def test_from_csv_keeps_text_in_a_large_file(tmp_bcsv, blocks):
    """pandas decides the type block by block; the text must not depend on it."""
    n = 300_000
    cells = [c for c in blocks for _ in range(n)]
    text = 's,i\n' + ''.join(f'{c},7\n' for c in cells)
    got = csv_columns(tmp_bcsv, text)
    assert got['s'] == cells and set(got['i']) == {7}


def test_from_csv_large_file_with_options_of_the_caller(tmp_bcsv):
    pd = pytest.importorskip('pandas')
    cells = ['007'] * 300_000 + ['abc']
    text = 's,i\n' + ''.join(f'{c},7\n' for c in cells)
    for engine in ('c', 'python'):
        assert csv_columns(tmp_bcsv, text, engine=engine)['s'] == cells
    assert csv_columns(tmp_bcsv, text, low_memory=False)['s'] == cells
    with pytest.warns(pd.errors.DtypeWarning):                   # asked for: pandas decides, and warns
        pybcsv.from_csv(tmp_bcsv + '.csv', tmp_bcsv, low_memory=True)
    # Options that make pandas choose its python engine, which rejects low_memory.
    assert csv_columns(tmp_bcsv, 'a,b\n01,x\n', sep=None) == {'a': [1], 'b': ['x']}


def test_from_csv_na_options_of_the_caller(tmp_bcsv):
    text = 's;t\nNA;-\n-;NA\nx;y\n'
    assert csv_columns(tmp_bcsv, text, sep=';', na_values='-') == {'s': ['NA', '', 'x'], 't': ['', 'NA', 'y']}
    assert csv_columns(tmp_bcsv, text, sep=';', na_values={'s': ['-']}) == {'s': ['NA', '', 'x'], 't': ['-', 'NA', 'y']}
    assert csv_columns(tmp_bcsv, text, sep=';', keep_default_na=True)['s'] == ['', '-', 'x']
    assert csv_columns(tmp_bcsv, text, sep=';', na_filter=False)['s'] == ['NA', '-', 'x']
    # An index with duplicates.
    assert csv_columns(tmp_bcsv, 'i,s\nk,NA\nk,x\n', index_col=0) == {'s': ['NA', 'x']}


# ── Reads that returned a value no row holds ────────────────────────────────

def test_row_access_without_a_row_raises(tmp_bcsv):
    by_list(tmp_bcsv, CT.INT32, 7)
    r = pybcsv.Reader()
    r.open(tmp_bcsv)
    s = pybcsv.Sampler(r)
    s.set_selection('X[0][0]')
    for access in (lambda: r.row_value(0), r.row_dict, s.row):
        with pytest.raises(RuntimeError, match='No current row'):
            access()
    assert r.read_next() and r.row_value(0) == 7 and r.row_dict() == {'col': 7}
    assert not r.read_next() and r.row_value(0) == 7             # the last row stays
    r.close()
    for access in (lambda: r.row_value(0), r.row_dict):
        with pytest.raises(RuntimeError, match='No current row'):
            access()
    r.open(tmp_bcsv)
    s = pybcsv.Sampler(r)
    s.set_selection('X[0][0]')
    assert s.next() and s.row() == [7]
    r.close()


def test_csv_reader_warns_about_cells_it_cannot_read(tmp_dir):
    path = tmp_dir + '/x.csv'
    with open(path, 'w') as f:
        f.write('col\n1\n300\nxx\n\n5\n')
    readers = [lambda r: r.read_all(), lambda r: list(r),
               lambda r: [r.read_row() for _ in range(3)], lambda r: [r.read_next() for _ in range(3)]]
    for read_rows in readers:
        with pybcsv.CsvReader(layout(CT.INT8)) as r:
            r.open(path)
            with pytest.warns(UserWarning, match='Invalid INT8 value at file line 3, column 0') as w:
                read_rows(r)
            assert len(w) == 1
    with open(path, 'w') as f:
        f.write('col\n1\n-2\n')
    with pybcsv.CsvReader(layout(CT.INT8)) as r, warnings.catch_warnings():
        warnings.simplefilter('error')
        r.open(path)
        assert r.read_all() == [[1], [-2]]
