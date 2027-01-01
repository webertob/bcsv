# Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Metadata of Parquet conversions, null restore, read_to_arrow(dictionary=True) and import_companion() (1.6)."""

import hashlib
import json
import math
import os
import subprocess
import sys
import warnings

import pytest

import pybcsv
from pybcsv import companion

CT = pybcsv.ColumnType
NAN = math.nan

TEN_PAIRS = {
    'rotation_contract': 'unit_xyzw_v1', 'release_id': 'rotation-xyzw-v1', 'producer_code_sha256': '497e3acf',
    'source_sha256': 'aa841aee', 'source_path': 'raw/Zürich 世界', 'calibration': '{"gain": [1, 2.50]}',
    'empty': '', 'number': '042', 'raw': b'\xff\x00\xfe', 'with NUL': 'a\0b'}


@pytest.fixture
def pa():
    return pytest.importorskip('pyarrow')


@pytest.fixture
def pq():
    return pytest.importorskip('pyarrow.parquet')


def opened(path, **kwargs):
    reader = pybcsv.ReaderDirectAccess()
    reader.open(str(path), **kwargs)
    return reader


def pairs_of(pq, path):
    """The file-level pairs as bytes, without those of pyarrow."""
    return {k: v for k, v in (pq.ParquetFile(path).metadata.metadata or {}).items() if k != b'ARROW:schema'}


def as_bytes(pairs):
    return {k.encode(): v if isinstance(v, bytes) else v.encode() for k, v in pairs.items()}


class Files:
    """a.parquet -> b.bcsv -> c.parquet"""

    def __init__(self, folder):
        self.source, self.bcsv, self.back = (str(folder / n) for n in ('a.parquet', 'b.bcsv', 'c.parquet'))

    def convert(self, pq, table, **kwargs):
        pq.write_table(table, self.source)
        return pybcsv.parquet_to_bcsv(self.source, self.bcsv, force=True, **kwargs)

    def restore(self, pq, **kwargs):
        pybcsv.bcsv_to_parquet(self.bcsv, self.back, force=True, **kwargs)
        return pq.read_table(self.back)


@pytest.fixture
def files(tmp_path):
    return Files(tmp_path)


# ── Metadata ─────────────────────────────────────────────────────────

@pytest.mark.parametrize('file_codec', ['packet_lz4_batch', 'packet_zstd_batch', 'stream'])
@pytest.mark.filterwarnings('ignore:file_codec')
def test_ten_pairs_in_ten_pairs_out(pa, pq, files, file_codec):
    files.convert(pq, pa.table({'v': [1, 2]}).replace_schema_metadata(TEN_PAIRS), file_codec=file_codec)
    assert opened(files.bcsv, rebuild_footer=True).metadata() == TEN_PAIRS
    assert os.listdir(os.path.dirname(files.bcsv)).count('b.bcsv.meta.json') == 0
    if file_codec != 'stream':
        files.restore(pq)
        assert pairs_of(pq, files.back) == as_bytes(TEN_PAIRS)


def test_provenance(pa, pq, files):
    schema = pa.schema([pa.field('a', pa.int32()), pa.field('b', pa.int32(), nullable=False)])
    files.convert(pq, pa.table({'a': [1], 'b': [2]}, schema=schema))
    reader = opened(files.bcsv)
    with open(files.source, 'rb') as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    assert reader.header_metadata() == {
        'bcsv.provenance.source_path': 'a.parquet', 'bcsv.provenance.source_sha256': digest,
        'bcsv.provenance.converter': f'pybcsv {pybcsv.__version__}', 'bcsv.provenance.null_policy': 'reject',
        'bcsv.col.0.source_nullable': True, 'bcsv.col.1.source_nullable': False}
    assert reader.footer_metadata() == reader.metadata() == {}
    files.restore(pq)
    assert pairs_of(pq, files.back) == {}            # bcsv.* is not exported

    files.convert(pq, pa.table({'a': [1]}), source_hash=False)
    assert 'bcsv.provenance.source_sha256' not in opened(files.bcsv).header_metadata()


def test_given_metadata_replaces_that_of_the_file(pa, pq, files):
    table = pa.table({'v': [1]}).replace_schema_metadata({'old': 'x'})
    given = {'run': 42, 'gain': 0.5, 'ok': True, 'none': None, 'json': {'ü': [1, 'a']}, 'raw': b'\xff', 's': '7'}
    files.convert(pq, table, metadata={**given, 'bcsv.col.0.unit': 'm'})
    reader = opened(files.bcsv)
    assert reader.metadata() == given
    assert reader.column_metadata() == {'v': {'unit': 'm', 'source_nullable': True}}
    files.restore(pq)
    assert pairs_of(pq, files.back) == {
        b'run': b'42', b'gain': b'0.5', b'ok': b'true', b'none': b'null', b'json': '{"ü": [1, "a"]}'.encode(),
        b'raw': b'\xff', b's': b'7'}
    files.restore(pq, metadata={'only': 'this'})
    assert pairs_of(pq, files.back) == {b'only': b'this'}
    files.restore(pq, metadata={})
    assert pairs_of(pq, files.back) == {}


def test_footer_metadata_is_exported(pa, pq, files):
    layout = pybcsv.Layout()
    layout.add_column('v', CT.INT32)
    with pybcsv.Writer(layout) as w:
        w.open(files.bcsv, metadata={'a': '1'})
        w.set_footer_metadata({'end': 'limit'})
    files.restore(pq)                                 # without rows
    assert pairs_of(pq, files.back) == {b'a': b'1', b'end': b'limit'}


@pytest.mark.parametrize('key', ['bcsv.col.0.unit', 'bcsv.x', b'\xff', '', 'k' * 1025])
def test_keys_that_cannot_be_stored_are_refused(pa, pq, files, key):
    table = pa.table({'v': [1]}).replace_schema_metadata({key: 'x'})
    with pytest.raises(ValueError):
        files.convert(pq, table)
    assert not os.path.exists(files.bcsv)
    files.convert(pq, table, metadata={})
    assert opened(files.bcsv).metadata() == {}


def test_metadata_of_the_converter_cannot_be_given(pa, pq, files):
    for key, value in {'bcsv.provenance.null_policy': 'nan', 'bcsv.col.0.source_nullable': False}.items():
        with pytest.raises(ValueError, match=key):
            files.convert(pq, pa.table({'v': [1]}), metadata={key: value})


# ── Nulls ────────────────────────────────────────────────────────────

def nullable(pa, rows=500):
    return pa.table({
        't': pa.array(range(rows), pa.int32()),
        'd': pa.array([None if i % 7 == 0 else i / 3 for i in range(rows)], pa.float64()),
        'f': pa.array([None if i % 11 == 0 else i / 2 for i in range(rows)], pa.float32()),
        'h': pa.array([None if i % 5 == 0 else i % 9 for i in range(rows)], pa.float16()),
        'full': pa.array([float(i) for i in range(rows)], pa.float64()),
        's': pa.array([f's{i % 3}' for i in range(rows)])})


def test_restore_nulls(pa, pq, files):
    table = nullable(pa)
    assert files.convert(pq, table, null_policy='nan', chunk_size=64)['nulls_filled'] == 72 + 46 + 100
    assert opened(files.bcsv).footer_metadata() == {
        'bcsv.col.1.nulls_filled': 72, 'bcsv.col.2.nulls_filled': 46, 'bcsv.col.3.nulls_filled': 100}
    assert files.restore(pq)['d'].null_count == 0     # only on request
    assert files.restore(pq, restore_nulls=True, chunk_size=50).to_pydict() == table.to_pydict()
    assert files.restore(pq, restore_nulls=True, row_slice='5:30', columns=['f', 't']).to_pydict() == \
        table.select(['f', 't']).slice(5, 25).to_pydict()


def test_restore_survives_convert_file(pa, pq, files):
    table = nullable(pa)
    files.convert(pq, table, null_policy='nan')
    other = files.bcsv + '2'
    pybcsv.convert_file(files.bcsv, other, row_codec='zoh', file_codec='packet')
    files.bcsv = other
    assert files.restore(pq, restore_nulls=True).to_pydict() == table.to_pydict()


def test_restore_is_refused_where_a_nan_was_no_null(pa, pq, files):
    schema = pa.schema([('ok', pa.float64()), ('mixed', pa.float32()), pa.field('real', pa.float64(), nullable=False)])
    files.convert(pq, pa.table({'ok': [1., None, 2.], 'mixed': [NAN, None, 1.], 'real': [NAN, 1., 2.]}, schema=schema),
                  null_policy='nan')
    with pytest.raises(ValueError, match="'mixed': it holds 2 NaN, but the file records 1 "):
        files.restore(pq, restore_nulls=True)
    assert not os.path.exists(files.back)
    back = files.restore(pq, restore_nulls=True, columns=['ok', 'real'])
    assert back['ok'].to_pylist() == [1., None, 2.]
    assert back['real'].null_count == 0 and math.isnan(back['real'][0].as_py())


def test_restore_is_refused_without_a_record(pa, pq, files):
    table = pa.table({'v': [1., None]})
    files.convert(pq, table, null_policy='zero')
    with pytest.raises(ValueError, match="'v'.*null_policy='zero'"):
        files.restore(pq, restore_nulls=True)

    # The header alone, as after a crash or a copy with other rows: the count is missing.
    files.convert(pq, table, null_policy='nan')
    copy = files.bcsv + '2'
    with pybcsv.Writer(opened(files.bcsv).layout()) as w:
        w.open(copy, metadata_from=opened(files.bcsv))
        w.write_rows([[1.0], [NAN]])
    files.bcsv = copy
    with pytest.raises(ValueError, match="'v': it holds 1 NaN, but the file records 0 "):
        files.restore(pq, restore_nulls=True)

    pybcsv.write_from_arrow(table, files.bcsv)
    with pytest.raises(ValueError, match='does not record'):
        files.restore(pq, restore_nulls=True)


@pytest.mark.filterwarnings('ignore:file_codec')
def test_stream_files_do_not_count_nulls(pa, pq, files):
    result = files.convert(pq, pa.table({'v': [1., None]}), null_policy='nan', file_codec='stream_lz4')
    assert result['nulls_filled'] == 1
    assert opened(files.bcsv, rebuild_footer=True).header_metadata()['bcsv.provenance.null_policy'] == 'nan'


@pytest.mark.parametrize('leaf_nullable', [True, False])
def test_nulls_of_structs_and_lists_are_nulls_of_their_leaves(pa, pq, files, leaf_nullable):
    """Up to 1.5 a null struct gave 0 without an error if its field was not nullable; a null list an ArrowIndexError."""
    leaf = pa.field('x', pa.float32(), nullable=leaf_nullable)
    for dtype, rows in ((pa.struct([leaf]), [{'x': 1.}, None, {'x': 3.}]),
                        (pa.list_(pa.field('item', pa.float32(), nullable=leaf_nullable), 2), [[1., 2.], None, [3., 4.]]),
                        (pa.list_(pa.struct([leaf]), 2), [[{'x': 1.}, {'x': 2.}], None, [{'x': 3.}, {'x': 4.}]])):
        table = pa.table({'v': pa.array(rows, dtype)})
        with pytest.raises(ValueError, match='Null value detected.* at row 1'):
            files.convert(pq, table)
        leaves = 1 if pa.types.is_struct(dtype) else 2
        assert files.convert(pq, table, null_policy='nan')['nulls_filled'] == leaves
        reader = opened(files.bcsv)
        assert set(reader.column_metadata()) == set(reader.layout().get_column_names())
        assert all(a == {'source_nullable': True, 'nulls_filled': 1} for a in reader.column_metadata().values())
        back = files.restore(pq, restore_nulls=True, unflatten=False)
        assert [c.to_pylist()[1] for c in back.columns] == [None] * leaves
        assert back.column(0).to_pylist() == [1., None, 3.]


def test_command_line(pa, pq, files):
    table = nullable(pa).replace_schema_metadata({'k': 'v'})
    pq.write_table(table, files.source)

    def run(name, *args):
        code = f'from pybcsv.parquet_utils import {name}_cli; {name}_cli()'
        return subprocess.run([sys.executable, '-c', code, *args], capture_output=True, text=True,
                              encoding='utf-8')

    assert run('parquet2bcsv', files.source, '-o', files.bcsv, '--null-policy', 'nan', '-v').returncode == 0
    assert run('bcsv2parquet', files.bcsv, '-o', files.back, '--restore-nulls').returncode == 0
    back = pq.read_table(files.back)
    assert back.to_pydict() == table.to_pydict() and back.schema.metadata == {b'k': b'v'}
    assert run('bcsv2parquet', files.bcsv, '-o', files.back, '-f', '--no-metadata').returncode == 0
    assert pairs_of(pq, files.back) == {}
    assert run('parquet2bcsv', files.source, '-o', files.bcsv, '-f', '--null-policy', 'zero', '--no-metadata',
               '--no-source-hash').returncode == 0
    assert opened(files.bcsv).metadata() == {}
    refused = run('bcsv2parquet', files.bcsv, '-o', files.back, '-f', '--restore-nulls')
    assert refused.returncode == 1 and "column 'h'" in refused.stderr


# ── read_to_arrow(dictionary=True) ───────────────────────────────────

@pytest.mark.parametrize('chunk_size', [0, 40])
def test_dictionary(pa, tmp_path, chunk_size):
    path = str(tmp_path / 'x.bcsv')
    table = pa.table({'i': list(range(100)), 's': [f's{i % 3}' for i in range(100)], 'e': [''] * 100})
    pybcsv.write_from_arrow(table, path)
    plain = pybcsv.read_to_arrow(path, chunk_size=chunk_size)
    coded = pybcsv.read_to_arrow(path, chunk_size=chunk_size, dictionary=True)
    text = pa.dictionary(pa.int32(), pa.string())
    assert plain.schema.types == [pa.int64(), pa.string(), pa.string()]
    assert coded.schema.names == ['i', 's', 'e'] and coded.schema.types == [pa.int64(), text, text]
    assert coded.to_pydict() == plain.to_pydict() == table.to_pydict()
    assert coded['s'].chunk(0).dictionary.to_pylist() == ['s0', 's1', 's2']
    assert pybcsv.read_to_arrow(path, ['e', 'i'], chunk_size, dictionary=True).schema.types == [text, pa.int64()]


def test_dictionary_without_rows(pa, tmp_path):
    path = str(tmp_path / 'x.bcsv')
    pybcsv.write_from_arrow(pa.table({'s': pa.array([], pa.string())}), path)
    table = pybcsv.read_to_arrow(path, dictionary=True)
    assert table.num_rows == 0 and pa.types.is_dictionary(table.schema.field('s').type)


# ── import_companion() ───────────────────────────────────────────────

ROWS = [[i, i / 4] for i in range(100)]
DIGEST = 'ab' * 32


def with_companion(folder, pairs=TEN_PAIRS, to='1.5', name='x.bcsv', **changes):
    """A file that 1.5 can read, and the companion that parquet_to_bcsv() of 1.5 wrote with it."""
    layout = pybcsv.Layout()
    layout.add_column('i', CT.INT64)
    layout.add_column('v', CT.DOUBLE)
    path, new = str(folder / name), str(folder / 'new')
    with pybcsv.Writer(layout) as w:
        w.open(new, overwrite=True, creation_time=1_700_000_000)
        w.write_rows(ROWS)
    pybcsv.convert_file(new, path, to=to, overwrite=True)
    os.remove(new)
    with open(path, 'rb') as f:
        content = f.read()
    doc = {'metadata_json_version': 1, 'source_path': 'a.parquet', 'source_sha256': DIGEST,
           'bcsv_sha256': hashlib.sha256(content).hexdigest(), 'bcsv_bytes': len(content), 'bcsv_rows': len(ROWS),
           'key_value_metadata': {k: v for k, v in pairs.items() if isinstance(v, str)}, **changes}
    with open(path + '.meta.json', 'w', encoding='utf-8') as f:
        json.dump(doc, f, indent=2, sort_keys=True)
    return path, content


def test_import_companion(tmp_path):
    path, _ = with_companion(tmp_path)
    os.chmod(path, 0o640)
    mode = os.stat(path).st_mode
    assert opened(path).version_string().startswith('1.5')
    report = pybcsv.import_companion(tmp_path / 'x.bcsv')
    assert report['rows'] == 100 and report['packets_copied']
    reader = opened(path)
    assert reader.version_string().startswith('1.6') and reader.creation_time() == 1_700_000_000
    assert reader.metadata() == {k: v for k, v in TEN_PAIRS.items() if isinstance(v, str)}
    # source_sha256 of the pipeline and that of the conversion keep apart
    assert reader.metadata()['source_sha256'] == 'aa841aee'
    assert {k: v for k, v in reader.header_metadata().items() if k.startswith('bcsv.')} == {
        'bcsv.provenance.source_path': 'a.parquet', 'bcsv.provenance.source_sha256': DIGEST}
    assert [reader.read(i) for i in range(100)] == ROWS
    assert os.stat(path).st_mode == mode
    assert sorted(os.listdir(tmp_path)) == ['x.bcsv', 'x.bcsv.meta.json']
    with pytest.raises(ValueError, match='does not describe'):      # a second time
        pybcsv.import_companion(path)


def test_import_companion_without_hashes(tmp_path):
    path, _ = with_companion(tmp_path, bcsv_sha256=None, source_sha256=None)
    pybcsv.import_companion(path)
    assert 'bcsv.provenance.source_sha256' not in opened(path).header_metadata()


@pytest.mark.parametrize('changes', [
    {'bcsv_sha256': DIGEST}, {'bcsv_sha256': 42}, {'bcsv_sha256': ''}, {'bcsv_bytes': 1}, {'bcsv_bytes': None},
    {'bcsv_bytes': '100'}, {'bcsv_rows': 99}, {'bcsv_rows': None}, {'bcsv_sha256': None, 'bcsv_rows': 99},
    {'metadata_json_version': 2}, {'key_value_metadata': None}, {'key_value_metadata': {'bcsv.col.0.unit': 'm'}},
    {'source_path': 7}, {'calibration': {'gain': 2}}], ids=str)
def test_wrong_companion_is_not_imported(tmp_path, changes):
    path, content = with_companion(tmp_path, **changes)
    with pytest.raises(ValueError):
        pybcsv.import_companion(path)
    with open(path, 'rb') as f:
        assert f.read() == content
    assert sorted(os.listdir(tmp_path)) == ['x.bcsv', 'x.bcsv.meta.json']


def test_import_companion_names_the_keys_it_would_lose(tmp_path):
    path, _ = with_companion(tmp_path, calibration={'gain': 2}, axes=['x'])
    for dry_run in (False, True):
        with pytest.raises(ValueError, match='not imported: axes, calibration'):
            pybcsv.import_companion(path, dry_run=dry_run)


def test_import_companion_dry_run(tmp_path, monkeypatch, capsys):
    good, content = with_companion(tmp_path, name='good.bcsv')
    report = pybcsv.import_companion(good, dry_run=True)
    assert report['rows'] == 100 and report['metadata']['bcsv.provenance.source_path'] == 'a.parquet'
    bad, _ = with_companion(tmp_path, name='bad.bcsv', bcsv_rows=99)
    wrong, _ = with_companion(tmp_path, name='wrong.bcsv', source_path=7)
    before = {name: (tmp_path / name).read_bytes() for name in os.listdir(tmp_path)}
    monkeypatch.setattr(sys, 'argv', ['bcsv-import-companion', '--dry-run', good, bad, wrong])
    with pytest.raises(SystemExit) as e:
        companion.main()
    out, err = capsys.readouterr()
    assert e.value.code == 1 and out.splitlines() == [f'{good}: would be imported, 100 rows']
    assert 'bad.bcsv' in err and 'wrong.bcsv' in err
    assert {name: (tmp_path / name).read_bytes() for name in os.listdir(tmp_path)} == before


@pytest.mark.parametrize('text', ['{not json', '[]', '1', '{}', ''])
def test_malformed_companion(tmp_path, text):
    path, _ = with_companion(tmp_path)
    (tmp_path / 'x.bcsv.meta.json').write_text(text)
    with pytest.raises(ValueError):
        pybcsv.import_companion(path)


def test_damaged_file_is_not_imported(tmp_path):
    path, content = with_companion(tmp_path, bcsv_sha256=None)
    bad = bytearray(content)
    bad[len(bad) // 2] ^= 1
    (tmp_path / 'x.bcsv').write_bytes(bad)
    with pytest.raises(RuntimeError):
        pybcsv.import_companion(path)
    assert (tmp_path / 'x.bcsv').read_bytes() == bad


def test_import_through_a_symbolic_link(tmp_path):
    (tmp_path / 'store').mkdir()
    path, _ = with_companion(tmp_path / 'store')
    link = tmp_path / 'link.bcsv'
    try:
        link.symlink_to(path)
    except OSError:
        pytest.skip('no symbolic links here')
    os.rename(path + '.meta.json', str(link) + '.meta.json')
    pybcsv.import_companion(link)
    assert link.is_symlink() and opened(path).metadata()


def test_import_command_line(tmp_path, monkeypatch, capsys):
    good, _ = with_companion(tmp_path, name='good.bcsv')
    also, _ = with_companion(tmp_path, name='also.bcsv')
    bad, _ = with_companion(tmp_path, name='bad.bcsv', bcsv_sha256=DIGEST)
    none = str(tmp_path / 'none.bcsv')
    monkeypatch.setattr(sys, 'argv', ['bcsv-import-companion', bad, none, good, also + '.meta.json'])
    with pytest.raises(SystemExit) as e:
        companion.main()
    out, err = capsys.readouterr()
    assert e.value.code == 1
    assert out.splitlines() == [f'{good}: imported, 100 rows', f'{also}: imported, 100 rows']
    assert 'bad.bcsv' in err and 'none.bcsv' in err
    assert opened(good).metadata() and opened(also).metadata() and not opened(bad).metadata()

    good, _ = with_companion(tmp_path, name='good.bcsv')
    monkeypatch.setattr(sys, 'argv', ['bcsv-import-companion', good])
    with pytest.raises(SystemExit) as e:
        companion.main()
    assert not e.value.code


def test_console_script_is_installed():
    from importlib.metadata import entry_points
    script, = entry_points(group='console_scripts', name='bcsv-import-companion')
    assert script.load() is companion.main


def test_a_companion_that_was_not_imported_is_reported(pq, files, tmp_path):
    path, _ = with_companion(tmp_path)
    with pytest.warns(UserWarning, match='bcsv-import-companion'):
        pybcsv.bcsv_to_parquet(path, files.back)
    assert pairs_of(pq, files.back) == {}
    pybcsv.import_companion(path)
    with warnings.catch_warnings():
        warnings.simplefilter('error')
        pybcsv.bcsv_to_parquet(path, files.back, force=True)
    assert len(pairs_of(pq, files.back)) == 9


def test_read_metadata_json_is_gone():
    for name in ('read_metadata_json', 'metadata_json_path'):
        assert not hasattr(pybcsv, name) and name not in pybcsv.__all__
