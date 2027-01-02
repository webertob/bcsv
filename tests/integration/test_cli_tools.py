"""Integration tests for BCSV CLI tools.

Port of tests/test_cli_tools.sh — CSV round-trip, codec variants, head/tail,
header display, generator, pipeline, and edge cases.
"""
import csv
import io
import json
import os
import re
import struct
import subprocess
import sys
import pytest
from pathlib import Path
from helpers import (
    run_tool, csv_rows, csv_cell, csv_header_col1,
    csv_equal, expect_fail, line_count,
)

# ── Canonical dataset (20 rows × 4 columns) ─────────────────────────

CANON_CSV_DATA = """\
id,name,temperature,active
1,alpha,23.5,true
2,bravo,18.2,false
3,charlie,31.0,true
4,delta,27.8,true
5,echo,15.6,false
6,foxtrot,22.1,true
7,golf,29.4,false
8,hotel,33.7,true
9,india,20.3,true
10,juliet,25.9,false
11,kilo,19.1,true
12,lima,28.6,false
13,mike,24.0,true
14,november,21.5,true
15,oscar,30.2,false
16,papa,17.8,true
17,quebec,26.3,false
18,romeo,32.1,true
19,sierra,23.9,true
20,tango,16.4,false
"""

CANON_ROWS = 20


@pytest.fixture(scope="module")
def canon_csv(tmp_path_factory, tools):
    """Create canonical CSV and default BCSV files."""
    d = tmp_path_factory.mktemp("cli")
    csv_path = d / "canon.csv"
    csv_path.write_text(CANON_CSV_DATA)

    bcsv_path = d / "default.bcsv"
    run_tool(tools["csv2bcsv"], "-f", csv_path, bcsv_path)

    return {"csv": csv_path, "bcsv": bcsv_path, "dir": d}


# ═══════════════════════════════════════════════════════════════════════
# csv2bcsv tests
# ═══════════════════════════════════════════════════════════════════════

class TestCsv2Bcsv:
    def test_default_creates_file(self, canon_csv):
        assert canon_csv["bcsv"].stat().st_size > 0

    def test_roundtrip_row_count(self, tools, canon_csv, tmp_path):
        out = tmp_path / "rt.csv"
        run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", out)
        assert csv_rows(out) == CANON_ROWS

    def test_roundtrip_data_parity(self, tools, canon_csv, tmp_path):
        out = tmp_path / "rt.csv"
        run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", out)
        assert csv_equal(canon_csv["csv"], out)

    def test_roundtrip_header(self, tools, canon_csv, tmp_path):
        out = tmp_path / "rt.csv"
        run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", out)
        assert csv_header_col1(out) == "id"

    @pytest.mark.parametrize("rcodec", ["flat", "zoh", "delta", "delta_sparse"])
    def test_row_codec_roundtrip(self, tools, canon_csv, tmp_path, rcodec):
        bcsv = tmp_path / f"rc_{rcodec}.bcsv"
        out = tmp_path / f"rt_{rcodec}.csv"
        run_tool(tools["csv2bcsv"], "--row-codec", rcodec,
                 "--file-codec", "packet_lz4", "-f", canon_csv["csv"], bcsv)
        assert f"Row codec: {rcodec}\n" in run_tool(tools["bcsvHeader"], "-v", bcsv).stdout
        run_tool(tools["bcsv2csv"], bcsv, "-o", out)
        assert csv_rows(out) == CANON_ROWS

    @pytest.mark.parametrize("fcodec", [
        "stream", "stream_lz4", "packet", "packet_lz4", "packet_lz4_batch", "packet_zstd_batch",
    ])
    def test_file_codec_roundtrip(self, tools, canon_csv, tmp_path, fcodec):
        bcsv = tmp_path / f"fc_{fcodec}.bcsv"
        out = tmp_path / f"rt_{fcodec}.csv"
        run_tool(tools["csv2bcsv"], "--file-codec", fcodec, "-f", canon_csv["csv"], bcsv)
        # The codec really used, not only a file with the right values.
        assert f"File codec: {fcodec}\n" in run_tool(tools["bcsvHeader"], "-v", bcsv).stdout
        run_tool(tools["bcsv2csv"], bcsv, "-o", out)
        assert csv_rows(out) == CANON_ROWS

    @pytest.mark.parametrize("rcodec", ["flat", "zoh", "delta", "delta_sparse"])
    @pytest.mark.parametrize("fcodec", [
        "stream", "stream_lz4", "packet", "packet_lz4", "packet_lz4_batch", "packet_zstd_batch",
    ])
    def test_codec_matrix_parity(self, tools, canon_csv, tmp_path, rcodec, fcodec):
        bcsv = tmp_path / f"matrix_{rcodec}_{fcodec}.bcsv"
        out = tmp_path / f"rt_matrix_{rcodec}_{fcodec}.csv"
        run_tool(tools["csv2bcsv"], "--row-codec", rcodec, "--file-codec", fcodec,
                 "-f", canon_csv["csv"], bcsv)
        run_tool(tools["bcsv2csv"], bcsv, "-o", out)
        assert csv_equal(canon_csv["csv"], out)

    def test_invalid_row_codec(self, tools, canon_csv, tmp_path):
        assert expect_fail(tools["csv2bcsv"], "--row-codec", "bogus",
                           "-f", canon_csv["csv"], tmp_path / "bad.bcsv")

    def test_invalid_file_codec(self, tools, canon_csv, tmp_path):
        assert expect_fail(tools["csv2bcsv"], "--file-codec", "bogus",
                           "-f", canon_csv["csv"], tmp_path / "bad.bcsv")

    def test_help_exits_zero(self, tools):
        run_tool(tools["csv2bcsv"], "--help")

    def test_missing_input(self, tools):
        assert expect_fail(tools["csv2bcsv"])

    def test_compression_ratio_of_larger_output(self, tools, tmp_path):
        csv_path, path = tmp_path / "tiny.csv", tmp_path / "tiny.bcsv"
        csv_path.write_text("a\n1\n")
        r = run_tool(tools["csv2bcsv"], "--benchmark", "--json", csv_path, path)
        stats = json.loads(next(line for line in r.stderr.splitlines() if line.startswith("{")))
        before, after = csv_path.stat().st_size, path.stat().st_size
        assert after > before
        assert stats["compression_ratio"] == pytest.approx((before - after) / before * 100, abs=0.1)


# ═══════════════════════════════════════════════════════════════════════
# bcsv2csv tests
# ═══════════════════════════════════════════════════════════════════════

class TestBcsv2Csv:
    def test_basic_output(self, tools, canon_csv, tmp_path):
        out = tmp_path / "basic.csv"
        run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", out)
        assert csv_rows(out) == CANON_ROWS

    def test_stdout_mode(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", "-")
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == CANON_ROWS  # subtract header

    def test_stdout_verbose_clean(self, tools, canon_csv, tmp_path):
        """B1 fix: verbose must NOT corrupt stdout data."""
        r = run_tool(tools["bcsv2csv"], "-v", canon_csv["bcsv"], "-o", "-")
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == CANON_ROWS

    def test_stdout_benchmark_json_no_leak(self, tools, canon_csv, tmp_path):
        """B3 fix: JSON must NOT appear in stdout."""
        r = run_tool(tools["bcsv2csv"], "--benchmark", "--json",
                     canon_csv["bcsv"], "-o", "-", check=False)
        assert '"tool":"bcsv2csv"' not in r.stdout

    def test_stdout_benchmark_row_count(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsv2csv"], "--benchmark", "--json",
                     canon_csv["bcsv"], "-o", "-", check=False)
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == CANON_ROWS

    def test_no_header(self, tools, canon_csv, tmp_path):
        out = tmp_path / "noheader.csv"
        run_tool(tools["bcsv2csv"], "--no-header", canon_csv["bcsv"], "-o", out)
        assert line_count(out) == CANON_ROWS

    def test_slice(self, tools, canon_csv, tmp_path):
        out = tmp_path / "slice.csv"
        run_tool(tools["bcsv2csv"], "--slice", "5:10", canon_csv["bcsv"], "-o", out)
        assert csv_rows(out) == 5

    def test_first_last_row(self, tools, canon_csv, tmp_path):
        out = tmp_path / "range.csv"
        run_tool(tools["bcsv2csv"], "--firstRow", "2", "--lastRow", "4",
                 canon_csv["bcsv"], "-o", out)
        assert csv_rows(out) == 3

    def test_semicolon_delimiter(self, tools, canon_csv, tmp_path):
        out = tmp_path / "semi.csv"
        run_tool(tools["bcsv2csv"], "-d", ";", canon_csv["bcsv"], "-o", out)
        header = out.read_text(encoding="utf-8").splitlines()[0]
        assert ";" in header

    def test_help_exits_zero(self, tools):
        run_tool(tools["bcsv2csv"], "--help")

    def test_missing_input(self, tools):
        assert expect_fail(tools["bcsv2csv"])

    def test_nonexistent_file(self, tools, tmp_path):
        assert expect_fail(tools["bcsv2csv"], "nonexistent_file_xyz.bcsv",
                           "-o", tmp_path / "nope.csv")


# ═══════════════════════════════════════════════════════════════════════
# bcsvHead tests
# ═══════════════════════════════════════════════════════════════════════

class TestBcsvHead:
    def test_default_10_rows(self, tools, canon_csv, tmp_path):
        out = tmp_path / "head.csv"
        run_tool(tools["bcsvHead"], canon_csv["bcsv"], check=False,
                 timeout=10)  # stdout mode
        r = run_tool(tools["bcsvHead"], canon_csv["bcsv"])
        (tmp_path / "head.csv").write_text(r.stdout)
        assert csv_rows(tmp_path / "head.csv") == 10

    def test_header_preserved(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHead"], canon_csv["bcsv"])
        (tmp_path / "head.csv").write_text(r.stdout)
        assert csv_header_col1(tmp_path / "head.csv") == "id"

    def test_n5(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHead"], "-n", "5", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 5

    def test_n_larger_than_file(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHead"], "-n", "100", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == CANON_ROWS

    def test_no_header(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHead"], "--no-header", "-n", "5", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) == 5

    def test_first_row_value(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHead"], canon_csv["bcsv"])
        f = tmp_path / "head.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 1, 1) == "1"

    def test_help_exits_zero(self, tools):
        run_tool(tools["bcsvHead"], "--help")

    def test_unknown_option(self, tools, canon_csv):
        assert expect_fail(tools["bcsvHead"], "--bogus", canon_csv["bcsv"])


# ═══════════════════════════════════════════════════════════════════════
# bcsvTail tests
# ═══════════════════════════════════════════════════════════════════════

class TestBcsvTail:
    def test_default_10_rows(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], canon_csv["bcsv"])
        f = tmp_path / "tail.csv"
        f.write_text(r.stdout)
        assert csv_rows(f) == 10

    def test_header_preserved(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], canon_csv["bcsv"])
        f = tmp_path / "tail.csv"
        f.write_text(r.stdout)
        assert csv_header_col1(f) == "id"

    def test_last_row_id(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], canon_csv["bcsv"])
        f = tmp_path / "tail.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 10, 1) == "20"

    def test_first_displayed_row_id(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], canon_csv["bcsv"])
        f = tmp_path / "tail.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 1, 1) == "11"

    def test_n3(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], "-n", "3", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 3

    def test_sequential_fallback(self, tools, canon_csv, tmp_path):
        """Stream-mode file has no footer → sequential path."""
        stream = tmp_path / "stream.bcsv"
        run_tool(tools["csv2bcsv"], "--file-codec", "stream", "-f",
                 canon_csv["csv"], stream)
        r = run_tool(tools["bcsvTail"], "-n", "5", stream)
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 5

    def test_sequential_last_row(self, tools, canon_csv, tmp_path):
        stream = tmp_path / "stream.bcsv"
        run_tool(tools["csv2bcsv"], "--file-codec", "stream", "-f",
                 canon_csv["csv"], stream)
        r = run_tool(tools["bcsvTail"], "-n", "5", stream)
        f = tmp_path / "tail_seq.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 5, 1) == "20"

    def test_sequential_header_b4(self, tools, canon_csv, tmp_path):
        """B4 fix: sequential path must preserve header."""
        stream = tmp_path / "stream.bcsv"
        run_tool(tools["csv2bcsv"], "--file-codec", "stream", "-f",
                 canon_csv["csv"], stream)
        r = run_tool(tools["bcsvTail"], "-n", "5", stream)
        f = tmp_path / "tail_seq.csv"
        f.write_text(r.stdout)
        assert csv_header_col1(f) == "id"

    def test_n_larger_than_file(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], "-n", "999", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == CANON_ROWS

    def test_no_header(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvTail"], "--no-header", "-n", "5", canon_csv["bcsv"])
        lines = r.stdout.strip().splitlines()
        assert len(lines) == 5

    def test_help_exits_zero(self, tools):
        run_tool(tools["bcsvTail"], "--help")

    def test_unknown_option(self, tools, canon_csv):
        assert expect_fail(tools["bcsvTail"], "--bogus", canon_csv["bcsv"])

    def test_direct_access_delta(self, tools, canon_csv, tmp_path):
        bcsv = tmp_path / "da_delta.bcsv"
        run_tool(tools["csv2bcsv"], "--row-codec", "delta", "--file-codec",
                 "packet_lz4", "-f", canon_csv["csv"], bcsv)
        r = run_tool(tools["bcsvTail"], "-n", "1", bcsv)
        f = tmp_path / "tail_da.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 1, 1) == "20"

    def test_direct_access_zoh(self, tools, canon_csv, tmp_path):
        bcsv = tmp_path / "da_zoh.bcsv"
        run_tool(tools["csv2bcsv"], "--row-codec", "zoh", "--file-codec",
                 "packet_lz4", "-f", canon_csv["csv"], bcsv)
        r = run_tool(tools["bcsvTail"], "-n", "1", bcsv)
        f = tmp_path / "tail_zoh.csv"
        f.write_text(r.stdout)
        assert csv_cell(f, 1, 1) == "20"


# ═══════════════════════════════════════════════════════════════════════
# bcsvHeader tests
# ═══════════════════════════════════════════════════════════════════════

class TestBcsvHeader:
    def test_column_names(self, tools, canon_csv):
        r = run_tool(tools["bcsvHeader"], canon_csv["bcsv"])
        assert "id" in r.stdout and "temperature" in r.stdout

    def test_column_count(self, tools, canon_csv):
        r = run_tool(tools["bcsvHeader"], canon_csv["bcsv"])
        assert "4" in r.stdout

    def test_verbose_row_info(self, tools, canon_csv):
        r = run_tool(tools["bcsvHeader"], "-v", canon_csv["bcsv"], check=False)
        combined = r.stdout + r.stderr
        assert "row" in combined.lower()

    def test_verbose_codec_names(self, tools, canon_csv):
        r = run_tool(tools["bcsvHeader"], "-v", canon_csv["bcsv"], check=False)
        combined = r.stdout + r.stderr
        assert "Row codec: delta" in combined
        # A build without the batch codec has packet_lz4 as its default.
        help_text = run_tool(tools["csv2bcsv"], "--help").stdout
        default = re.search(r"--file-codec.*?\[(\w+)\]", help_text, re.S).group(1)
        assert default in ("packet_lz4_batch", "packet_lz4")
        assert f"File codec: {default}\n" in combined

    def test_verbose_flat_stream(self, tools, canon_csv, tmp_path):
        bcsv = tmp_path / "flat_stream.bcsv"
        run_tool(tools["csv2bcsv"], "--row-codec", "flat", "--file-codec",
                 "stream", "-f", canon_csv["csv"], bcsv)
        r = run_tool(tools["bcsvHeader"], "-v", bcsv, check=False)
        combined = r.stdout + r.stderr
        assert "Row codec: flat" in combined
        assert "File codec: stream" in combined

    def test_help_exits_zero(self, tools):
        run_tool(tools["bcsvHeader"], "--help")

    def test_unknown_option(self, tools, canon_csv):
        assert expect_fail(tools["bcsvHeader"], "--bogus", canon_csv["bcsv"])

    def test_nonexistent_file(self, tools):
        assert expect_fail(tools["bcsvHeader"], "nonexistent_xyz.bcsv")


# ═══════════════════════════════════════════════════════════════════════
# bcsvGenerator tests
# ═══════════════════════════════════════════════════════════════════════

class TestBcsvGenerator:
    def test_basic_generation(self, tools, tmp_path):
        out = tmp_path / "gen.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", out, "-f", "-n", "100")
        assert out.stat().st_size > 0

    def test_roundtrip_100_rows(self, tools, tmp_path):
        bcsv = tmp_path / "gen.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", bcsv, "-f", "-n", "100")
        csv_out = tmp_path / "gen.csv"
        run_tool(tools["bcsv2csv"], bcsv, "-o", csv_out)
        assert csv_rows(csv_out) == 100

    def test_flat_codec(self, tools, tmp_path):
        bcsv = tmp_path / "gen_flat.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", bcsv, "-f", "-n", "50",
                 "--row-codec", "flat")
        csv_out = tmp_path / "gen_flat.csv"
        run_tool(tools["bcsv2csv"], bcsv, "-o", csv_out)
        assert csv_rows(csv_out) == 50

    def test_stream_file_codec(self, tools, tmp_path):
        bcsv = tmp_path / "gen_stream.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", bcsv, "-f", "-n", "50",
                 "--file-codec", "stream")
        csv_out = tmp_path / "gen_stream.csv"
        run_tool(tools["bcsv2csv"], bcsv, "-o", csv_out)
        assert csv_rows(csv_out) == 50

    def test_list_profiles(self, tools):
        r = run_tool(tools["bcsvGenerator"], "--list")
        assert "mixed_generic" in r.stdout

    def test_random_mode(self, tools, tmp_path):
        bcsv = tmp_path / "gen_random.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", bcsv, "-f", "-n", "30",
                 "-d", "random")
        csv_out = tmp_path / "gen_random.csv"
        run_tool(tools["bcsv2csv"], bcsv, "-o", csv_out)
        assert csv_rows(csv_out) == 30

    def test_invalid_profile(self, tools, tmp_path):
        assert expect_fail(tools["bcsvGenerator"], "-o",
                           tmp_path / "bad.bcsv", "-p", "nonexistent_profile")

    def test_invalid_codec(self, tools, tmp_path):
        assert expect_fail(tools["bcsvGenerator"], "-o",
                           tmp_path / "bad.bcsv", "--row-codec", "bogus")

    def test_help_exits_zero(self, tools):
        run_tool(tools["bcsvGenerator"], "--help")

    @pytest.mark.parametrize("tool", ["bcsvGenerator", "bcsvSampler"])
    def test_writer_open_error_is_reported(self, tools, canon_csv, tmp_path, tool):
        out = tmp_path / "bad.bcsv"
        args = (["-o", out, "-n", "10"] if tool == "bcsvGenerator"
                else ["-c", "true", canon_csv["bcsv"], out])
        r = run_tool(tools[tool], *args, "--file-codec", "packet_zstd_batch",
                     "--compression-level", "0", check=False)
        assert r.returncode != 0
        assert "File is not open" not in r.stderr
        assert "zstd" in r.stderr.lower()

    def test_overwrite_protection(self, tools, tmp_path):
        out = tmp_path / "prot.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", out, "-f", "-n", "10")
        assert expect_fail(tools["bcsvGenerator"], "-o", out, "-n", "10")


# ═══════════════════════════════════════════════════════════════════════
# Pipeline tests
# ═══════════════════════════════════════════════════════════════════════

class TestPipeline:
    def test_generator_head(self, tools, tmp_path):
        bcsv = tmp_path / "pipe1.bcsv"
        run_tool(tools["bcsvGenerator"], "-o", bcsv, "-f", "-n", "50",
                 "--file-codec", "packet_lz4")
        r = run_tool(tools["bcsvHead"], "-n", "5", bcsv)
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 5

    def test_csv2bcsv_stdout_pipe(self, tools, canon_csv, tmp_path):
        bcsv = tmp_path / "pipe2.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--file-codec", "packet_lz4",
                 canon_csv["csv"], bcsv)
        r = run_tool(tools["bcsv2csv"], bcsv, "-o", "-")
        lines = r.stdout.strip().splitlines()
        assert len(lines) == CANON_ROWS + 1  # rows + header

    def test_head_tail_coverage(self, tools, canon_csv, tmp_path):
        r_head = run_tool(tools["bcsvHead"], "-n", "5", "--no-header",
                          canon_csv["bcsv"])
        r_tail = run_tool(tools["bcsvTail"], "-n", "15", "--no-header",
                          canon_csv["bcsv"])
        head_lines = len(r_head.stdout.strip().splitlines())
        tail_lines = len(r_tail.stdout.strip().splitlines())
        assert head_lines + tail_lines == CANON_ROWS

    def test_header_column_count(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvHeader"], canon_csv["bcsv"])
        out = tmp_path / "rt.csv"
        run_tool(tools["bcsv2csv"], canon_csv["bcsv"], "-o", out)
        header = out.read_text(encoding="utf-8").splitlines()[0]
        rt_cols = len(header.split(","))
        assert str(rt_cols) in r.stdout


# ═══════════════════════════════════════════════════════════════════════
# Edge cases
# ═══════════════════════════════════════════════════════════════════════

class TestEdgeCases:
    def test_special_column_name_head(self, tools, tmp_path):
        csv_path = tmp_path / "special.csv"
        csv_path.write_text('"col,one","col""two",normal\n1,2,3\n4,5,6\n7,8,9\n')
        bcsv = tmp_path / "special.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--file-codec", "packet_lz4",
                 csv_path, bcsv)
        r = run_tool(tools["bcsvHead"], "-n", "1", bcsv)
        assert '"col,one"' in r.stdout

    def test_special_column_name_tail_sequential(self, tools, tmp_path):
        """B4 fix: sequential path quotes column name with comma."""
        csv_path = tmp_path / "special.csv"
        csv_path.write_text('"col,one","col""two",normal\n1,2,3\n4,5,6\n7,8,9\n')
        bcsv = tmp_path / "special_stream.bcsv"
        run_tool(tools["csv2bcsv"], "--file-codec", "stream", "-f", csv_path, bcsv)
        r = run_tool(tools["bcsvTail"], "-n", "1", bcsv)
        assert '"col,one"' in r.stdout

    def test_single_row_head(self, tools, tmp_path):
        csv_path = tmp_path / "single.csv"
        csv_path.write_text("x,y\n42,99\n")
        bcsv = tmp_path / "single.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--file-codec", "packet_lz4",
                 csv_path, bcsv)
        r = run_tool(tools["bcsvHead"], "-n", "10", bcsv)
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 1

    def test_single_row_tail(self, tools, tmp_path):
        csv_path = tmp_path / "single.csv"
        csv_path.write_text("x,y\n42,99\n")
        bcsv = tmp_path / "single.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--file-codec", "packet_lz4",
                 csv_path, bcsv)
        r = run_tool(tools["bcsvTail"], "-n", "10", bcsv)
        lines = r.stdout.strip().splitlines()
        assert len(lines) - 1 == 1

    def test_empty_file_rejected(self, tools, tmp_path):
        csv_path = tmp_path / "empty.csv"
        csv_path.write_text("a,b,c\n")
        assert expect_fail(tools["csv2bcsv"], "-f", csv_path,
                           tmp_path / "empty.bcsv")

    def test_precision_roundtrip(self, tools, tmp_path):
        csv_path = tmp_path / "precision.csv"
        csv_path.write_text("val\n-42\n-3.14\n0.001\n12345678\n0.1\n0.3\n")
        bcsv = tmp_path / "precision.bcsv"
        rt = tmp_path / "precision_rt.csv"
        run_tool(tools["csv2bcsv"], "-f", "--file-codec", "packet_lz4",
                 csv_path, bcsv)
        run_tool(tools["bcsv2csv"], bcsv, "-o", rt)
        assert csv_equal(csv_path, rt)


# ═══════════════════════════════════════════════════════════════════════
# csv2bcsv: inference widening, header/name/type flags, row/col selection
# ═══════════════════════════════════════════════════════════════════════

class TestCsv2BcsvInference:
    def test_widening_after_sample(self, tools, tmp_dir):
        """Headline regression: a value past the inference sample that overflows
        the sampled type must widen the column, not silently write 0."""
        csv_path = tmp_dir / "widen.csv"
        lines = ["id,val"] + [f"{i},{i % 60000}" for i in range(1400)]
        lines.append("1400,70000")  # past the 1000-row sample; overflows uint16
        lines += [f"{i},{i % 100}" for i in range(1401, 1500)]
        csv_path.write_text("\n".join(lines) + "\n")

        bcsv_path = tmp_dir / "widen.bcsv"
        run_tool(tools["csv2bcsv"], "-f", csv_path, bcsv_path)

        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "uint32" in header  # widened from uint16

        out_csv = tmp_dir / "widen_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_cell(out_csv, 1401, 2) == "70000"

    def test_overflow_to_string_with_warning(self, tools, tmp_dir):
        """A number beyond uint64/double keeps the column STRING + warning."""
        csv_path = tmp_dir / "huge.csv"
        lines = ["id,big"] + [f"{i},{i}" for i in range(50)]
        lines.append("50,99999999999999999999")
        csv_path.write_text("\n".join(lines) + "\n")

        bcsv_path = tmp_dir / "huge.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--sample", "10", csv_path, bcsv_path)
        assert "Warning" in result.stderr and "STRING" in result.stderr

        out_csv = tmp_dir / "huge_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_cell(out_csv, 51, 2) == "99999999999999999999"  # preserved verbatim

    def test_late_string_no_warning(self, tools, tmp_dir):
        """A clearly non-numeric late cell widens to STRING silently."""
        csv_path = tmp_dir / "latestr.csv"
        lines = ["id,v"] + [f"{i},{i}" for i in range(50)]
        lines.append("50,hello")
        csv_path.write_text("\n".join(lines) + "\n")

        bcsv_path = tmp_dir / "latestr.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--sample", "10", csv_path, bcsv_path)
        assert "Warning" not in result.stderr

        out_csv = tmp_dir / "latestr_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_cell(out_csv, 51, 2) == "hello"

    def test_sample_zero_full_scan(self, tools, tmp_dir):
        """--sample 0 scans everything up front — single write pass, exact types."""
        csv_path = tmp_dir / "full.csv"
        lines = ["v"] + ["1"] * 100 + ["70000"]
        csv_path.write_text("\n".join(lines) + "\n")

        bcsv_path = tmp_dir / "full.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--sample", "0", "--benchmark", "--json",
                          csv_path, bcsv_path)
        assert '"passes":2' in result.stderr  # no rescue needed
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "uint32" in header

    def test_uint64_precision_preserved(self, tools, tmp_dir):
        """Integers in (int64max, uint64max] must infer UINT64, not DOUBLE."""
        csv_path = tmp_dir / "u64.csv"
        csv_path.write_text("v\n18446744073709551615\n1\n")
        bcsv_path = tmp_dir / "u64.bcsv"
        run_tool(tools["csv2bcsv"], "-f", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "uint64" in header
        out_csv = tmp_dir / "u64_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_cell(out_csv, 1, 1) == "18446744073709551615"


class TestCsv2BcsvHeaderFlags:
    CSV = "colA,colB\n1,2.5\n3,4.5\n"

    def test_skip_header_auto_names(self, tools, tmp_dir):
        csv_path = tmp_dir / "sh.csv"
        csv_path.write_text(self.CSV)
        bcsv_path = tmp_dir / "sh.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--skip-header", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "column_1" in header and "colA" not in header
        out_csv = tmp_dir / "sh_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_rows(out_csv) == 2  # header row consumed, not data

    def test_skip_header_with_names(self, tools, tmp_dir):
        csv_path = tmp_dir / "shn.csv"
        csv_path.write_text(self.CSV)
        bcsv_path = tmp_dir / "shn.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--skip-header", "--names", "x,y",
                 csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "x" in header and "y" in header

    def test_names_map_override(self, tools, tmp_dir):
        csv_path = tmp_dir / "nm.csv"
        csv_path.write_text(self.CSV)
        bcsv_path = tmp_dir / "nm.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--names", "colB=renamed", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "renamed" in header and "colA" in header

    def test_names_list_wrong_count_fails(self, tools, tmp_dir):
        csv_path = tmp_dir / "nc.csv"
        csv_path.write_text(self.CSV)
        result = run_tool(tools["csv2bcsv"], "-f", "--names", "onlyone",
                          csv_path, tmp_dir / "nc.bcsv", check=False)
        assert result.returncode == 2

    def test_duplicate_names_fail(self, tools, tmp_dir):
        csv_path = tmp_dir / "dup.csv"
        csv_path.write_text(self.CSV)
        result = run_tool(tools["csv2bcsv"], "-f", "--names", "same,same",
                          csv_path, tmp_dir / "dup.bcsv", check=False)
        assert result.returncode == 2

    def test_no_header_and_skip_header_conflict(self, tools, tmp_dir):
        csv_path = tmp_dir / "conf.csv"
        csv_path.write_text(self.CSV)
        result = run_tool(tools["csv2bcsv"], "-f", "--no-header", "--skip-header",
                          csv_path, tmp_dir / "conf.bcsv", check=False)
        assert result.returncode == 2


class TestCsv2BcsvForcedTypes:
    def test_types_map_by_name(self, tools, tmp_dir):
        csv_path = tmp_dir / "tm.csv"
        csv_path.write_text("a,b\n1,2\n3,4\n")
        bcsv_path = tmp_dir / "tm.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--types", "b=double", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "double" in header and "uint8" in header

    def test_types_list_with_auto(self, tools, tmp_dir):
        csv_path = tmp_dir / "tl.csv"
        csv_path.write_text("a,b\n1,2\n")
        bcsv_path = tmp_dir / "tl.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--types", "int32,auto", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "int32" in header and "uint8" in header

    def test_forced_misfit_clamps_with_warning(self, tools, tmp_dir):
        csv_path = tmp_dir / "cl.csv"
        csv_path.write_text("x\n300\n")
        bcsv_path = tmp_dir / "cl.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--types", "0=uint8", csv_path, bcsv_path)
        assert result.returncode == 0
        assert "clamped" in result.stderr
        out_csv = tmp_dir / "cl_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_cell(out_csv, 1, 1) == "255"  # saturated, bcsvCast --static semantics

    @pytest.mark.parametrize("ctype, cell", [
        ("uint64", "18446744073709551616"), ("uint64", "99999999999999999999999"), ("uint64", "1e400"),
        ("int64", "9223372036854775808.0"), ("uint64", "18446744073709551616.0")])
    def test_strict_aborts_above_the_64_bit_range(self, tools, tmp_dir, ctype, cell):
        """The first value above the range was stored as the maximum without a count."""
        csv = tmp_dir / "above.csv"
        csv.write_text(f"x\n{cell}\n")
        args = ("-f", "--types", ctype, csv, tmp_dir / "above.bcsv")
        assert "1 value(s) clamped" in run_tool(tools["csv2bcsv"], *args).stderr
        assert run_tool(tools["csv2bcsv"], "--strict", *args, check=False).returncode != 0

    def test_strict_aborts_on_forced_misfit(self, tools, tmp_dir):
        csv_path = tmp_dir / "st.csv"
        csv_path.write_text("x\n300\n")
        result = run_tool(tools["csv2bcsv"], "-f", "--strict", "--types", "0=uint8",
                          csv_path, tmp_dir / "st.bcsv", check=False)
        assert result.returncode == 1
        assert not (tmp_dir / "st.bcsv").exists()  # temp cleaned up, no partial output

    def test_bad_spec_fails(self, tools, tmp_dir):
        csv_path = tmp_dir / "bs.csv"
        csv_path.write_text("a,b\n1,2\n")
        result = run_tool(tools["csv2bcsv"], "-f", "--types", "0=notatype",
                          csv_path, tmp_dir / "bs.bcsv", check=False)
        assert result.returncode == 2


class TestCsv2BcsvSelection:
    CSV = "a,b,c\n0,10,x0\n1,11,x1\n2,12,x2\n3,13,x3\n4,14,x4\n"

    def _write(self, tmp_dir):
        p = tmp_dir / "sel.csv"
        p.write_text(self.CSV)
        return p

    def test_rows_and_cols(self, tools, tmp_dir):
        csv_path = self._write(tmp_dir)
        bcsv_path = tmp_dir / "sel.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--rows", "1:3", "--cols", "a,c",
                 csv_path, bcsv_path)
        out_csv = tmp_dir / "sel_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_rows(out_csv) == 3
        assert csv_cell(out_csv, 1, 1) == "1"
        assert csv_cell(out_csv, 1, 2) == "x1"

    def test_cols_merged_ranges(self, tools, tmp_dir):
        csv_path = self._write(tmp_dir)
        bcsv_path = tmp_dir / "selm.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--cols", "0:1,1:2", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "a" in header and "b" in header and "c" in header

    def test_negative_rows_rejected(self, tools, tmp_dir):
        csv_path = self._write(tmp_dir)
        result = run_tool(tools["csv2bcsv"], "-f", "--rows", "-5:",
                          csv_path, tmp_dir / "neg.bcsv", check=False)
        assert result.returncode == 2

    def test_types_key_outside_cols_fails(self, tools, tmp_dir):
        csv_path = self._write(tmp_dir)
        result = run_tool(tools["csv2bcsv"], "-f", "--cols", "a", "--types", "b=int32",
                          csv_path, tmp_dir / "out.bcsv", check=False)
        assert result.returncode == 2

    def test_open_ended_rows(self, tools, tmp_dir):
        csv_path = self._write(tmp_dir)
        bcsv_path = tmp_dir / "open.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--rows", "3:", csv_path, bcsv_path)
        out_csv = tmp_dir / "open_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out_csv)
        assert csv_rows(out_csv) == 2


class TestBcsv2CsvSelection:
    @pytest.fixture()
    def sel_bcsv(self, tools, tmp_dir):
        csv_path = tmp_dir / "sel.csv"
        csv_path.write_text("a,b,c\n0,10,x0\n1,11,x1\n2,12,x2\n3,13,x3\n4,14,x4\n")
        bcsv_path = tmp_dir / "sel.bcsv"
        run_tool(tools["csv2bcsv"], "-f", csv_path, bcsv_path)
        return bcsv_path

    def test_rows_ranges(self, tools, tmp_dir, sel_bcsv):
        out = tmp_dir / "rows.csv"
        run_tool(tools["bcsv2csv"], "--rows", "1:2,4", sel_bcsv, out)
        assert csv_rows(out) == 3
        assert csv_cell(out, 1, 1) == "1"
        assert csv_cell(out, 3, 1) == "4"

    def test_rows_negative(self, tools, tmp_dir, sel_bcsv):
        out = tmp_dir / "neg.csv"
        run_tool(tools["bcsv2csv"], "--rows", "-2:", sel_bcsv, out)
        assert csv_rows(out) == 2
        assert csv_cell(out, 1, 1) == "3"

    def test_cols_by_name_and_index(self, tools, tmp_dir, sel_bcsv):
        out = tmp_dir / "cols.csv"
        run_tool(tools["bcsv2csv"], "--cols", "a,2", sel_bcsv, out)
        first_line = out.read_text(encoding="utf-8").splitlines()[0]
        assert "a" in first_line and "c" in first_line and "b" not in first_line

    def test_rows_conflicts_with_legacy(self, tools, tmp_dir, sel_bcsv):
        result = run_tool(tools["bcsv2csv"], "--rows", "0:1", "--slice", "::2",
                          sel_bcsv, tmp_dir / "x.csv", check=False)
        assert result.returncode == 2
        result = run_tool(tools["bcsv2csv"], "--rows", "0:1", "--firstRow", "0",
                          sel_bcsv, tmp_dir / "y.csv", check=False)
        assert result.returncode == 2

    def test_unknown_col_name_fails(self, tools, tmp_dir, sel_bcsv):
        result = run_tool(tools["bcsv2csv"], "--cols", "nope",
                          sel_bcsv, tmp_dir / "z.csv", check=False)
        assert result.returncode == 2

    def test_legacy_slice_unchanged(self, tools, tmp_dir, sel_bcsv):
        out = tmp_dir / "step.csv"
        run_tool(tools["bcsv2csv"], "--slice", "::2", sel_bcsv, out)
        assert csv_rows(out) == 3  # rows 0, 2, 4


class TestCsv2BcsvPartialRows:
    """Field-count mismatches abort by default (likely corrupt CSV);
    --skip-partial-rows / --pad-partial-rows opt into tolerant behavior."""

    SHORT = "a,b,c\n1,2,3\n4,5\n6,7,8\n"
    LONG = "a,b\n1,2\n3,4,5\n"

    def test_short_row_aborts_by_default(self, tools, tmp_dir):
        csv_path = tmp_dir / "short.csv"
        csv_path.write_text(self.SHORT)
        result = run_tool(tools["csv2bcsv"], "-f", csv_path, tmp_dir / "s.bcsv", check=False)
        assert result.returncode == 1
        assert "partial" in result.stderr and "row 1" in result.stderr
        assert not (tmp_dir / "s.bcsv").exists()

    def test_long_row_aborts_by_default(self, tools, tmp_dir):
        csv_path = tmp_dir / "long.csv"
        csv_path.write_text(self.LONG)
        result = run_tool(tools["csv2bcsv"], "-f", csv_path, tmp_dir / "l.bcsv", check=False)
        assert result.returncode == 1

    def test_skip_partial_rows(self, tools, tmp_dir):
        csv_path = tmp_dir / "skip.csv"
        csv_path.write_text(self.SHORT)
        bcsv_path = tmp_dir / "skip.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--skip-partial-rows", csv_path, bcsv_path)
        assert "skipped 1 partial row" in result.stderr  # reported even without -v
        out = tmp_dir / "skip_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out)
        assert csv_rows(out) == 2

    def test_pad_partial_rows(self, tools, tmp_dir):
        csv_path = tmp_dir / "pad.csv"
        csv_path.write_text(self.SHORT)
        bcsv_path = tmp_dir / "pad.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--pad-partial-rows", csv_path, bcsv_path)
        assert "padded 1 short row" in result.stderr
        out = tmp_dir / "pad_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out)
        assert csv_rows(out) == 3
        assert csv_cell(out, 2, 3) == "0"  # padded cell stored as default

    def test_pad_does_not_cover_long_rows(self, tools, tmp_dir):
        csv_path = tmp_dir / "padlong.csv"
        csv_path.write_text(self.LONG)
        result = run_tool(tools["csv2bcsv"], "-f", "--pad-partial-rows",
                          csv_path, tmp_dir / "pl.bcsv", check=False)
        assert result.returncode == 1

    def test_pad_and_skip_combine(self, tools, tmp_dir):
        csv_path = tmp_dir / "mixed.csv"
        csv_path.write_text("a,b\n1,2\n3\n4,5,6\n7,8\n")
        bcsv_path = tmp_dir / "mixed.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--pad-partial-rows",
                          "--skip-partial-rows", csv_path, bcsv_path)
        assert "padded 1" in result.stderr and "skipped 1" in result.stderr
        out = tmp_dir / "mixed_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out)
        assert csv_rows(out) == 3  # 1,2 / 3,<pad> / 7,8 — 4,5,6 skipped

    def test_trailing_delimiter_still_tolerated(self, tools, tmp_dir):
        csv_path = tmp_dir / "trail.csv"
        csv_path.write_text("a,b\n1,2,\n3,4\n")
        bcsv_path = tmp_dir / "trail.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", csv_path, bcsv_path)
        assert "Warning" not in result.stderr
        out = tmp_dir / "trail_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out)
        assert csv_rows(out) == 2

    def test_headerless_trailing_delimiter_column_count(self, tools, tmp_dir):
        """Regression: --no-header with trailing delimiters must not grow a
        phantom all-empty trailing column."""
        csv_path = tmp_dir / "hless.csv"
        csv_path.write_text("1,2,3,\n4,5,6,\n")
        bcsv_path = tmp_dir / "hless.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--no-header", csv_path, bcsv_path)
        header = run_tool(tools["bcsvHeader"], bcsv_path).stdout
        assert "Columns: 3" in header


# ═══════════════════════════════════════════════════════════════════════
# csv2bcsv: line endings and the last column
# ═══════════════════════════════════════════════════════════════════════
#
# Regression: the CSV reader split records at '\n' only and stripped one
# trailing '\r'. A lone-CR file failed ("No valid data rows found"), a file
# mixing lone CRs with LF/CRLF merged lines, and "\r\r\n" left a '\r' on the
# last field, so the column became STRING ("7\r") or, with --types, 0
# ("unparseable value(s) stored as defaults"). The files are written as bytes,
# so Windows, Linux and macOS convert the same input.

LINE_ENDINGS = {
    "LF": [b"\n"],
    "CRLF": [b"\r\n"],
    "CR": [b"\r"],
    "CRCRLF": [b"\r\r\n"],
    "mixed": [b"\n", b"\r\n", b"\r"],   # used in turn, line by line
}

# name: (last-column cells, extra csv2bcsv args, expected type, expected values)
LAST_COLUMN = {
    "int": (["7", "-8", "9"], [], "int8", ["7", "-8", "9"]),
    "double": (["1e3", "2.5e-3", "-4E+2"], [], "double", ["1000", "0.0025", "-400"]),
    "bool": (["true", "false", "TRUE"], [], "bool", ["true", "false", "true"]),
    "quoted": (['"a,b"', '"say ""hi"""', "c"], [], "string", ["a,b", 'say "hi"', "c"]),
    "empty": (["5", "6", ""], [], "uint8", ["5", "6", "0"]),
    "trailing_delim": (["7,", "8,", "9,"], [], "uint8", ["7", "8", "9"]),
    "forced": (["7", "8", "9"], ["--types", "2=double"], "double", ["7", "8", "9"]),
}


def csv_bytes(lines, eols, trailing_eol, bom):
    data = b"\xef\xbb\xbf" if bom else b""
    for i, line in enumerate(lines):
        data += line
        if i + 1 < len(lines) or trailing_eol:
            data += eols[i % len(eols)]
    return data


class TestCsv2BcsvLineEndings:
    @pytest.mark.parametrize("content", LAST_COLUMN)
    @pytest.mark.parametrize("bom,header", [(False, True), (True, True), (True, False)],
                             ids=["header", "bom-header", "bom-noheader"])
    @pytest.mark.parametrize("trailing_eol", [True, False], ids=["eol", "noeol"])
    @pytest.mark.parametrize("eol", LINE_ENDINGS)
    def test_last_column(self, tools, tmp_dir, eol, trailing_eol, bom, header, content):
        cells, args, want_type, want = LAST_COLUMN[content]
        lines = [b"id,val,last"] if header else []
        lines += [f"{i + 1},{i + 0.5},{cell}".encode() for i, cell in enumerate(cells)]
        csv_path = tmp_dir / "in.csv"
        csv_path.write_bytes(csv_bytes(lines, LINE_ENDINGS[eol], trailing_eol, bom))
        bcsv_path = tmp_dir / "out.bcsv"

        r = run_tool(tools["csv2bcsv"], "-f", *([] if header else ["--no-header"]),
                     *args, csv_path, bcsv_path)
        assert "Warning" not in r.stderr, r.stderr
        last_type = re.search(r"^\s*2 \|.*\|\s*(\w+)\s*$", r.stderr, re.M)
        assert last_type and last_type.group(1) == want_type, r.stderr

        back = tmp_dir / "back.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, "-o", back)
        with open(back, newline="", encoding="utf-8") as f:
            rows = list(csv.reader(f))
        assert rows[0] == (["id", "val", "last"] if header
                           else ["column_1", "column_2", "column_3"])
        assert rows[1:] == [[str(i + 1), str(i + 0.5), v] for i, v in enumerate(want)]

    def test_cr_only_semicolon_file_detects_delimiter(self, tools, tmp_dir):
        """Delimiter detection reads the first line only, also in a CR-only file
        (German Excel "CSV (Macintosh)"): it used to read the whole file as one
        line and pick ',' from the decimal commas."""
        csv_path = tmp_dir / "de_mac.csv"
        csv_path.write_bytes(b"Zeit;Wert\r0,5;1,25\r1,5;2,5\r2,5;-3,75\r")
        bcsv_path = tmp_dir / "de_mac.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--decimal-separator", ",", csv_path, bcsv_path)
        back = tmp_dir / "de_mac_back.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, "-o", back)
        with open(back, newline="", encoding="utf-8") as f:
            rows = list(csv.reader(f))
        assert rows == [["Zeit", "Wert"], ["0.5", "1.25"], ["1.5", "2.5"], ["2.5", "-3.75"]]

    def test_headerless_decimal_comma_detects_semicolon(self, tools, tmp_dir):
        """With --decimal-separator ',' the comma is not a delimiter candidate. A
        headerless line "1;0,5;20,1" has as many commas as semicolons and used to
        split at the commas."""
        csv_path = tmp_dir / "de_noheader.csv"
        csv_path.write_bytes(b"1;0,5;20,1\r\n2;-1,25;30,2\r\n3;2,5;-4,5\r\n")
        bcsv_path = tmp_dir / "de_noheader.bcsv"
        run_tool(tools["csv2bcsv"], "-f", "--no-header", "--decimal-separator", ",",
                 csv_path, bcsv_path)
        back = tmp_dir / "de_noheader_back.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, "-o", back)
        with open(back, newline="", encoding="utf-8") as f:
            rows = list(csv.reader(f))
        assert rows == [["column_1", "column_2", "column_3"],
                        ["1", "0.5", "20.1"], ["2", "-1.25", "30.2"], ["3", "2.5", "-4.5"]]


class TestReviewRegressions:
    """Regressions from the 2026-07-13 critical review."""

    def test_textual_bool_column_widens_to_string(self, tools, tmp_dir):
        """A bool-looking column with a later non-bool value must widen to
        STRING, not abort the conversion (settled() regression)."""
        csv_path = tmp_dir / "tbool.csv"
        lines = ["flag"] + ["true", "false"] * 30 + ["N/A"]
        csv_path.write_text("\n".join(lines) + "\n")
        bcsv_path = tmp_dir / "tbool.bcsv"
        result = run_tool(tools["csv2bcsv"], "-f", "--sample", "10", csv_path, bcsv_path)
        assert result.returncode == 0
        out = tmp_dir / "tbool_out.csv"
        run_tool(tools["bcsv2csv"], bcsv_path, out)
        assert csv_rows(out) == 61
        assert csv_cell(out, 61, 1) == "N/A"

    def test_malformed_spec_key_rejected(self, tools, tmp_dir):
        """'1+2' must not silently resolve to column 1 (strict index parse)."""
        csv_path = tmp_dir / "key.csv"
        csv_path.write_text("a,b,c\n1,2,3\n")
        for bad in ("1+2=double", "5-=double"):
            result = run_tool(tools["csv2bcsv"], "-f", "--types", bad,
                              csv_path, tmp_dir / "key.bcsv", check=False)
            assert result.returncode == 2, bad
        result = run_tool(tools["csv2bcsv"], "-f", csv_path, tmp_dir / "key.bcsv")
        result = run_tool(tools["bcsv2csv"], "--cols", "1+2",
                          tmp_dir / "key.bcsv", tmp_dir / "key_out.csv", check=False)
        assert result.returncode == 2

    def test_rows_dash_typo_message_mentions_colon(self, tools, tmp_dir):
        csv_path = tmp_dir / "typo.csv"
        csv_path.write_text("a\n1\n")
        result = run_tool(tools["csv2bcsv"], "-f", "--rows", "5-10",
                          csv_path, tmp_dir / "typo.bcsv", check=False)
        assert result.returncode == 2
        assert "5:10" in result.stderr  # points at the ':' syntax


# ═══════════════════════════════════════════════════════════════════════
# Exit codes: parse and argument errors (2), runtime/file errors (1)
# ═══════════════════════════════════════════════════════════════════════

ALL_TOOLS = [
    "csv2bcsv", "bcsv2csv", "bcsvHead", "bcsvTail", "bcsvHeader",
    "bcsvGenerator", "bcsvSampler", "bcsvValidate", "bcsvCompare",
    "bcsvCast", "bcsvRepair", "bcsvConvert", "bcsvGrep", "bcsvSed", "bcsvPatch", "bcsvMerge",
]


class TestExitCodes:
    @pytest.mark.parametrize("tool", ALL_TOOLS)
    def test_unknown_option_exits_2(self, tools, tool):
        r = run_tool(tools[tool], "--definitely-not-an-option", check=False)
        assert r.returncode == 2, (
            f"{tool}: expected exit 2 for parse error, got {r.returncode}\n"
            f"stderr: {r.stderr}"
        )

    @pytest.mark.parametrize("tool", [
        "csv2bcsv", "bcsv2csv", "bcsvHead", "bcsvTail", "bcsvHeader",
        "bcsvSampler",
    ])
    def test_missing_required_input_exits_2(self, tools, tool):
        r = run_tool(tools[tool], check=False)
        assert r.returncode == 2, (
            f"{tool}: expected exit 2 for missing input, got {r.returncode}\n"
            f"stderr: {r.stderr}"
        )

    def test_bcsv2csv_firstrow_gt_lastrow_exits_2(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsv2csv"], "--firstRow", "5", "--lastRow", "2",
                     canon_csv["bcsv"], "-o", tmp_path / "bad.csv", check=False)
        assert r.returncode == 2
        assert "firstRow" in r.stderr

    @pytest.mark.parametrize("bad_slice", ["bogus", "1:2:0", "1:2:-1"])
    def test_bcsv2csv_invalid_slice_exits_2(self, tools, canon_csv, tmp_path,
                                            bad_slice):
        r = run_tool(tools["bcsv2csv"], "--slice", bad_slice,
                     canon_csv["bcsv"], "-o", tmp_path / "bad.csv", check=False)
        assert r.returncode == 2

    def test_csv2bcsv_invalid_argument_exits_2(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["csv2bcsv"], "--row-codec", "bogus",
                     canon_csv["csv"], tmp_path / "bad.bcsv", check=False)
        assert r.returncode == 2

    def test_generator_missing_output_exits_2(self, tools):
        r = run_tool(tools["bcsvGenerator"], check=False)
        assert r.returncode == 2

    def test_generator_invalid_profile_exits_2(self, tools, tmp_path):
        r = run_tool(tools["bcsvGenerator"], "-o", tmp_path / "gen.bcsv",
                     "-p", "no_such_profile", check=False)
        assert r.returncode == 2

    def test_sampler_missing_expression_exits_2(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvSampler"], canon_csv["bcsv"],
                     tmp_path / "out.bcsv", check=False)
        assert r.returncode == 2

    def test_sampler_bad_expression_exits_2(self, tools, canon_csv, tmp_path):
        r = run_tool(tools["bcsvSampler"], "-c", "X[0][999] > 0",
                     canon_csv["bcsv"], tmp_path / "out.bcsv", check=False)
        assert r.returncode == 2

    def test_compare_missing_files_exits_2(self, tools):
        r = run_tool(tools["bcsvCompare"], check=False)
        assert r.returncode == 2

    def test_cast_conflicting_modes_exits_2(self, tools, canon_csv):
        r = run_tool(tools["bcsvCast"], "--scan", "--optimize",
                     canon_csv["bcsv"], check=False)
        assert r.returncode == 2

    def test_validate_missing_input_exits_2(self, tools):
        r = run_tool(tools["bcsvValidate"], check=False)
        assert r.returncode == 2

    def test_bcsvtail_missing_file_nonzero(self, tools, tmp_path):
        missing = tmp_path / "does_not_exist_xyz.bcsv"
        r = run_tool(tools["bcsvTail"], missing, check=False)
        assert r.returncode != 0, "bcsvTail must not exit 0 on a missing input"
        assert "Cannot open BCSV file" in r.stderr


# ═══════════════════════════════════════════════════════════════════════
# Files of a newer bcsv version
# ═══════════════════════════════════════════════════════════════════════

class TestNewerFile:
    """Every tool that reads BCSV names the version and leaves the file alone."""

    @pytest.fixture
    def newer(self, tools, tmp_path):
        path = tmp_path / "newer.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "200", "-o", path, "-f")
        data = bytearray(path.read_bytes())
        data[13] += 1
        data[18:24] = b"\xff" * 6      # column count and packet size: anything in a newer version
        path.write_bytes(data[:-10])    # and what looks like a damaged end
        return path

    @pytest.mark.parametrize("tool, args", [
        ("bcsv2csv", ["IN", "OUT"]), ("bcsvHead", ["IN"]), ("bcsvTail", ["IN"]),
        ("bcsvHeader", ["IN"]), ("bcsvSampler", ["-s", "X[0][0]", "IN", "OUT"]),
        ("bcsvValidate", ["-i", "IN"]), ("bcsvValidate", ["-i", "IN", "-p", "mixed_generic"]),
        ("bcsvValidate", ["-i", "IN", "--compare", "GOOD"]),
        ("bcsvValidate", ["-i", "GOOD", "--compare", "IN"]),
        ("bcsvCompare", ["IN", "GOOD"]), ("bcsvCompare", ["GOOD", "IN"]),
        ("bcsvCast", ["--scan", "IN"]), ("bcsvCast", ["--optimize", "IN", "OUT"]),
        ("bcsvRepair", ["-i", "IN", "--dry-run"]), ("bcsvRepair", ["-i", "IN", "--dry-run", "--json"]),
        ("bcsvRepair", ["-i", "IN", "-o", "OUT"]), ("bcsvRepair", ["-i", "IN", "--in-place"]),
        ("bcsvRepair", ["-i", "IN", "--in-place", "--backup", "--deep"]),
        ("bcsvConvert", ["IN", "OUT"]), ("bcsvConvert", ["IN", "--in-place"]),
        ("bcsvGrep", ["--conditional", "true", "IN"]), ("bcsvGrep", ["--meta", "IN"]),
        ("bcsvSed", ["-d", "true", "-i", "IN"]), ("bcsvSed", ["--footer-metadata", "a=1", "-i", "IN"]),
        ("bcsvCompare", ["--diff", "GOOD", "IN"]), ("bcsvPatch", ["GOOD", "IN", "-o", "OUT"]),
        ("bcsvMerge", ["GOOD", "GOOD", "IN", "-o", "OUT"]), ("bcsvMerge", ["GOOD", "IN", "GOOD", "-i"]),
    ])
    def test_refused(self, tools, newer, tmp_path, tool, args):
        good = tmp_path / "good.bcsv"
        out = tmp_path / "out"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "20", "-o", good, "-f")
        before = newer.read_bytes()
        names = {"IN": newer, "OUT": out, "GOOD": good}
        r = run_tool(tools[tool], *[names.get(a, a) for a in args], check=False)
        assert r.returncode in (1, 2), r.stdout + r.stderr
        assert "Incompatible file version: 1.7 (Expected: 1.6 or earlier)" in r.stdout + r.stderr
        assert "upgrade bcsv to 1.7 or later" in r.stdout + r.stderr
        assert newer.read_bytes() == before
        assert sorted(p.name for p in tmp_path.iterdir()) == ["good.bcsv", "newer.bcsv"]


# ═══════════════════════════════════════════════════════════════════════
# bcsvRepair when the disk is full
# ═══════════════════════════════════════════════════════════════════════

@pytest.mark.skipif(sys.platform == "win32",
                    reason="needs POSIX resource.setrlimit (RLIMIT_FSIZE)")
class TestRepairDiskFull:
    """A file size limit stands in for a full disk: writes beyond it fail.

    The other repair tests are in tests/repair_test.cpp.
    """

    @staticmethod
    def _run_limited(limit, *args):
        import json
        import signal
        import subprocess
        import resource

        def limit_file_size():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)   # fail the write, do not kill
            resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

        r = subprocess.run([str(a) for a in args], preexec_fn=limit_file_size,
                           capture_output=True, text=True, encoding="utf-8")
        return r, json.loads(r.stdout)

    @pytest.fixture
    def no_footer(self, tools, tmp_path):
        """A file that has lost its footer, and only that."""
        path = tmp_path / "broken.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "2000",
                 "--file-codec", "packet", "--block-size", "64", "-o", path, "-f")
        data = path.read_bytes()
        path.write_bytes(data[:data.rindex(b"BIDX")])
        return path

    def test_copy_without_room_for_the_footer_fails(self, tools, no_footer, tmp_path):
        """The rows fit, the footer does not: exit code 0 and no footer, before 1.5.26."""
        out = tmp_path / "repaired.bcsv"
        size = no_footer.stat().st_size
        r, report = self._run_limited(size + 10, tools["bcsvRepair"],
                                      "-i", no_footer, "-o", out, "--json")
        assert r.returncode == 1
        assert report["success"] is False
        assert "disk full" in report["error"]
        assert not out.exists(), "half a repair must not pass for a repaired file"

        r, report = self._run_limited(size + 10_000, tools["bcsvRepair"],
                                      "-i", no_footer, "-o", out, "--json")
        assert r.returncode == 0
        assert report["success"] is True
        r = run_tool(tools["bcsvRepair"], "-i", out, "--dry-run", "--json")
        assert '"had_damage": false' in r.stdout

    def test_in_place_without_room_changes_nothing(self, tools, no_footer):
        before = no_footer.read_bytes()
        r, report = self._run_limited(len(before) + 10, tools["bcsvRepair"],
                                      "-i", no_footer, "--in-place", "--json")
        assert r.returncode == 1
        assert report["success"] is False
        assert no_footer.read_bytes() == before

        r = run_tool(tools["bcsvRepair"], "-i", no_footer, "--in-place")
        assert r.returncode == 0
        r = run_tool(tools["bcsvRepair"], "-i", no_footer, "--dry-run", "--json")
        assert '"had_damage": false' in r.stdout
        assert '"rows_recovered": 2000,' in r.stdout

    def test_failed_backup_leaves_the_file_alone(self, tools, no_footer):
        before = no_footer.read_bytes()
        r, report = self._run_limited(len(before) // 2, tools["bcsvRepair"],
                                      "-i", no_footer, "--in-place", "--backup", "--json")
        assert r.returncode == 1
        assert "backup" in report["error"]
        assert no_footer.read_bytes() == before
        assert [p.name for p in no_footer.parent.iterdir()] == [no_footer.name]


# ═══════════════════════════════════════════════════════════════════════
# CSV output when the disk is full
# ═══════════════════════════════════════════════════════════════════════

class TestCsvDiskFull:
    """Half a CSV file with exit code 0, before 1.5.26."""

    @staticmethod
    def _recording(tools, path, *extra):
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "500",
                 *extra, "-o", path, "-f")
        return path

    @pytest.mark.skipif(sys.platform == "win32",
                        reason="needs POSIX resource.setrlimit (RLIMIT_FSIZE)")
    def test_bcsv2csv_to_a_file(self, tools, tmp_path):
        import signal
        import subprocess
        import resource
        path = self._recording(tools, tmp_path / "in.bcsv")
        full = tmp_path / "full.csv"
        run_tool(tools["bcsv2csv"], path, full)

        def limit_file_size():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            half = full.stat().st_size // 2
            resource.setrlimit(resource.RLIMIT_FSIZE, (half, half))

        cut = tmp_path / "cut.csv"
        r = subprocess.run([str(tools["bcsv2csv"]), str(path), str(cut)],
                           preexec_fn=limit_file_size, capture_output=True, text=True,
                           encoding="utf-8")
        assert r.returncode == 1
        assert "I/O failure" in r.stderr
        assert "Successfully" not in r.stderr

    @pytest.mark.parametrize("tool, mode, output", [
        ("bcsv2csv", "packet", ["-"]), ("bcsvHead", "packet", []), ("bcsvTail", "packet", []),
        ("bcsvTail", "stream", []),   # no footer: rows are buffered and printed at the end
        ("bcsvGrep", "packet", ["--conditional", "true"]), ("bcsvSed", "packet", ["-d", "false"]), ("bcsvSed", "packet", ["--metadata", "a=1"]),
        ("bcsvConvert", "packet", ["-"]), ("bcsvSampler", "packet", ["-", "-c", "true"]),
    ])
    @pytest.mark.skipif(not Path("/dev/full").exists(),
                        reason="needs POSIX /dev/full device for disk-full simulation")
    def test_to_stdout(self, tools, tmp_path, tool, mode, output):
        import subprocess
        path = self._recording(tools, tmp_path / "in.bcsv", "--file-codec", mode)
        with open("/dev/full", "w") as disk:
            r = subprocess.run([str(tools[tool]), str(path), *output], stdout=disk,
                               stderr=subprocess.PIPE, text=True, encoding="utf-8")
        assert r.returncode == (2 if tool == "bcsvGrep" else 1)
        assert any(text in r.stderr for text in ("I/O failure", "disk full", "write failed"))


# ═══════════════════════════════════════════════════════════════════
# Small floats through every tool
# ═══════════════════════════════════════════════════════════════════

class TestSmallFloats:
    TYPES = "h=float16,a=float8_e4m3,b=float8_e5m2"
    ROWS = ["h,a,b", "1.5,-448,0.25", "65504,3.25,inf", "-0.5,0.001953125,57344"]

    @staticmethod
    def rows(text):
        return text.replace('"', "").split()

    @pytest.fixture(params=["flat", "zoh", "delta", "delta_sparse"])
    def files(self, tools, tmp_path, request):
        source = tmp_path / "in.csv"
        source.write_text("\n".join(self.ROWS) + "\n")
        bcsv = tmp_path / "x.bcsv"
        run_tool(tools["csv2bcsv"], "--types", self.TYPES, "--strict", "--row-codec", request.param, source, bcsv)
        return tmp_path, source, bcsv

    def test_text_output(self, tools, files):
        tmp, _, bcsv = files
        run_tool(tools["bcsv2csv"], bcsv, tmp / "out.csv")
        assert self.rows((tmp / "out.csv").read_text(encoding="utf-8")) == self.ROWS
        assert self.rows(run_tool(tools["bcsvHead"], bcsv).stdout) == self.ROWS
        assert self.rows(run_tool(tools["bcsvTail"], bcsv).stdout) == self.ROWS
        header = run_tool(tools["bcsvHeader"], bcsv).stdout
        assert all(name in header for name in ("float16", "float8_e4m3", "float8_e5m2"))

    def test_loss_is_reported(self, tools, files):
        """1000 is too large for float8_e4m3, 0.1 is rounded in float16."""
        tmp, source, _ = files
        source.write_text("h,a\n0.1,1000\n")
        args = (tools["csv2bcsv"], "--types", "h=f16,a=float8_e4m3", source, tmp / "y.bcsv")
        assert run_tool(args[0], "--strict", *args[1:], check=False).returncode != 0
        run_tool(*args)
        header, row = self.rows(run_tool(tools["bcsvHead"], tmp / "y.bcsv").stdout)
        h, a = row.split(",")
        assert (header, a) == ("h,a", "nan")
        # by value: the digit count of the text differs between standard libraries
        assert float(h) == pytest.approx(0.0999755859375, rel=1e-7)

    def test_cast_compare_and_sample(self, tools, files):
        tmp, _, bcsv = files
        run_tool(tools["bcsvCast"], "--dynamic", "0=double,1=float,2=float", bcsv, tmp / "wide.bcsv")
        run_tool(tools["bcsvCast"], "--dynamic", self.TYPES, tmp / "wide.bcsv", tmp / "back.bcsv")
        run_tool(tools["bcsvCompare"], bcsv, tmp / "back.bcsv")
        run_tool(tools["bcsvSampler"], "-c", "X[0][1] > 0", "-s", "X[0][2], X[0][0]", bcsv, tmp / "s.bcsv")
        assert self.rows(run_tool(tools["bcsvHead"], tmp / "s.bcsv").stdout) == ["b,h", "inf,65504", "57344,-0.5"]
        run_tool(tools["bcsvCast"], "--static", "0=float16,1=float8_e4m3,2=float8_e4m3", bcsv, tmp / "other.bcsv")
        assert run_tool(tools["bcsvCompare"], bcsv, tmp / "other.bcsv", check=False).returncode != 0


# ═══════════════════════════════════════════════════════════════════════
# Files of 1.6: new codecs, header and footer metadata, interrupted files
# ═══════════════════════════════════════════════════════════════════════

GOLDEN = Path(__file__).resolve().parents[1] / "golden" / "data"


@pytest.fixture(scope="module")
def reference_files(bin_dir, tmp_path_factory):
    """Files with every column type, header and footer metadata and a column
    unit, one for each row and file codec (tests/v16/support)."""
    writer = bin_dir / "write_reference_files"
    if not writer.is_file():
        writer = writer.with_suffix(".exe")
    if not writer.is_file():
        pytest.skip("write_reference_files is not built (BUILD_TESTS)")
    directory = tmp_path_factory.mktemp("reference")
    r = run_tool(writer, directory, check=False)
    if "zstd" in r.stderr.lower():
        pytest.skip("this build has no zstd")
    assert r.returncode == 0, r.stderr
    return directory


def validate_json(tools, path, *args):
    r = run_tool(tools["bcsvValidate"], "--json", "-i", path, *args, check=False)
    assert r.returncode in (0, 1), r.stderr
    return json.loads(r.stdout)


def metadata_lines(tools, path):
    """The metadata part of bcsvHeader -m."""
    out = run_tool(tools["bcsvHeader"], "-m", path).stdout
    return [line for line in out.split("\nLayout")[0].splitlines()[2:] if line]


def xxh64(data):
    """xxHash64 with seed 0, the checksum of sections and footers."""
    p1, p2, p3 = 11400714785074694791, 14029467366897019727, 1609587929392839161
    p4, p5, mask = 9650029242287828579, 2870177450012600261, (1 << 64) - 1

    def rotl(x, r):
        return ((x << r) | (x >> (64 - r))) & mask

    def lane(acc, value):
        return rotl((acc + value * p2) & mask, 31) * p1 & mask

    pos = 0
    if len(data) >= 32:
        acc = [(p1 + p2) & mask, p2, 0, -p1 & mask]
        while pos + 32 <= len(data):
            for i in range(4):
                acc[i] = lane(acc[i], int.from_bytes(data[pos:pos + 8], "little"))
                pos += 8
        h = sum(rotl(a, r) for a, r in zip(acc, (1, 7, 12, 18))) & mask
        for a in acc:
            h = ((h ^ lane(0, a)) * p1 + p4) & mask
    else:
        h = p5
    h = (h + len(data)) & mask
    for size, factor, r, p, q in ((8, None, 27, p1, p4), (4, p1, 23, p2, p3), (1, p5, 11, p1, 0)):
        while pos + size <= len(data):
            value = int.from_bytes(data[pos:pos + size], "little")
            h ^= lane(0, value) if factor is None else value * factor & mask
            h = (rotl(h, r) * p + q) & mask
            pos += size
    h = (h ^ (h >> 33)) * p2 & mask
    h = (h ^ (h >> 29)) * p3 & mask
    return h ^ (h >> 32)


def add_footer_metadata(path, entries):
    """Give a file without footer metadata some: entries are (key, type, value
    bytes), sorted by key, keys and values below 64 bytes (docs/FORMAT.md 4, 5, 8)."""
    data = path.read_bytes()
    size, rows = struct.unpack_from("<IQ", data, len(data) - 20)
    footer = data[len(data) - size:]
    assert footer[:4] == b"BIDX"
    payload = struct.pack("<I", len(entries))
    previous = ""
    for key, kind, value in entries:
        # Keys are front-coded. A length below 64 takes one byte: length << 2.
        shared = len(os.path.commonprefix([previous, key]))
        payload += bytes([shared << 2, (len(key) - shared) << 2]) + key[shared:].encode()
        payload += bytes([kind, len(value) << 2]) + value
        previous = key
    section = struct.pack("<BBHII", 2, 0, 0, len(payload), len(payload)) + payload
    section += struct.pack("<Q", xxh64(section))
    footer = b"BID2" + section + footer[4:-24]
    footer += b"EIDX" + struct.pack("<IQ", len(footer) + 24, rows)
    footer += struct.pack("<Q", xxh64(footer))
    path.write_bytes(data[:len(data) - size] + footer)


class TestMetadata:
    CSV = "time,speed,temp\n1,10,20\n2,11,21\n3,12,22\n"
    UNITS = ["--metadata", "bcsv.col.0.unit=s", "--metadata", "bcsv.col.1.unit=m/s",
             "--metadata", "bcsv.col.2.unit=degC", "--metadata", "car=a=b \"c\"\x01"]

    @pytest.fixture
    def source(self, tools, tmp_path):
        csv_path = tmp_path / "m.csv"
        csv_path.write_text(self.CSV)
        out = tmp_path / "m.bcsv"
        # INPUT_FILE after --metadata: one option takes one pair
        run_tool(tools["csv2bcsv"], *self.UNITS, "--metadata-json",
                 'setup={"gear": 3}', csv_path, out)
        return out

    def test_csv2bcsv_writes_header_metadata(self, tools, source):
        report = validate_json(tools, source)
        header = report["header_metadata"]
        assert header["car"] == {"type": "string", "value": "a=b \"c\"\x01"}
        assert header["setup"] == {"type": "json", "value": '{"gear": 3}'}
        assert header["bcsv.col.1.unit"]["value"] == "m/s"
        assert report["footer_metadata"] == {}
        assert '  bcsv.col.2.unit (string) = "degC"' in metadata_lines(tools, source)

    @pytest.mark.parametrize("pair", ["novalue", "=x", "bcsv.unknown=1", "bcsv.col.3.unit=m",
                                      "bcsv.col.0.index=true"])
    def test_csv2bcsv_refuses_bad_metadata(self, tools, tmp_path, pair):
        csv_path = tmp_path / "m.csv"
        csv_path.write_text(self.CSV)
        out = tmp_path / "bad.bcsv"
        r = run_tool(tools["csv2bcsv"], "--metadata", pair, csv_path, out, check=False)
        assert r.returncode == 2, r.stderr
        assert "--metadata" in r.stderr
        assert list(tmp_path.iterdir()) == [csv_path]

    def test_creation_time_0_gives_equal_bytes(self, tools, source, tmp_path):
        outputs = [tmp_path / "a.bcsv", tmp_path / "b.bcsv"]
        commands = [["csv2bcsv", "--creation-time", "0", tmp_path / "m.csv"],
                    ["bcsvConvert", "--creation-time", "0", "--overwrite", source]]
        for tool, *args in commands:
            for out in outputs:
                run_tool(tools[tool], *args, out)
                assert validate_json(tools, out)["creation_time"] == 0
            assert outputs[0].read_bytes() == outputs[1].read_bytes()
            outputs[0].unlink()     # csv2bcsv does not replace it
            outputs[1].unlink()
            assert run_tool(tools[tool], *[a if a != "0" else "-1" for a in args], outputs[0], check=False).returncode == 2

    def test_bcsvConvert_merges_and_removes_metadata(self, tools, source, tmp_path):
        out = tmp_path / "c.bcsv"
        run_tool(tools["bcsvConvert"], "--metadata", "car=b", "--remove-metadata", "setup", source, out)
        header = validate_json(tools, out)["header_metadata"]
        assert header["car"]["value"] == "b" and "setup" not in header and header["bcsv.col.1.unit"]["value"] == "m/s"
        run_tool(tools["bcsvConvert"], "--metadata", "new=1", "--overwrite", source, out)
        assert {"car", "setup", "new"} <= validate_json(tools, out)["header_metadata"].keys()
        run_tool(tools["bcsvConvert"], "--drop-metadata", "--metadata", "car=c", "--overwrite", source, out)
        assert list(validate_json(tools, out)["header_metadata"]) == ["car"]
        r = run_tool(tools["bcsvConvert"], "--to", "1.5", "--remove-metadata", "setup", source,
                     tmp_path / "d.bcsv", check=False)
        assert r.returncode == 1 and "--drop-metadata" in r.stderr

    def test_header_shows_version_and_sections(self, tools, source):
        out = run_tool(tools["bcsvHeader"], "-v", source).stdout
        assert "(magic BCS1)" in out
        assert re.search(r"Created: \d{4}-\d\d-\d\d \d\d:\d\d:\d\d UTC", out)
        assert re.search(r"header \d+ bytes \(schema 22, metadata \d+\), footer \d+ bytes", out)
        old = run_tool(tools["bcsvHeader"], "-v", GOLDEN / "1.5.26" / "core_zoh_packet.bcsv").stdout
        assert "(magic BCSV)" in old

    def test_header_size_of_a_compressed_schema(self, tools, reference_files):
        path = reference_files / "delta_packet.bcsv"
        out = run_tool(tools["bcsvHeader"], "-v", path).stdout
        total, schema, metadata = map(int, re.search(
            r"header (\d+) bytes \(schema (\d+) compressed, metadata (\d+)\)", out).groups())
        data = path.read_bytes()
        assert data[24] == 1 and data[24 + schema] == 2       # the two sections
        assert total == 24 + schema + metadata + 4
        assert re.search(r"footer \d+ bytes \(metadata \d+\)", out)

    @pytest.mark.parametrize("name", ["delta_sparse_packet_zstd_batch", "flat_stream",
                                      "zoh_packet_lz4"])
    def test_cast_keeps_metadata_and_codecs(self, tools, reference_files, tmp_path, name):
        source = reference_files / f"{name}.bcsv"
        out = tmp_path / "cast.bcsv"
        run_tool(tools["bcsvCast"], "--optimize", source, out)
        assert metadata_lines(tools, out) == metadata_lines(tools, source)
        assert len(metadata_lines(tools, out)) >= 3
        before, after = validate_json(tools, source), validate_json(tools, out)
        for key in ("row_codec", "file_codec", "header_metadata", "footer_metadata"):
            assert after[key] == before[key]
        run_tool(tools["bcsvCast"], "--in-place", "--static", "0=int8", out)
        assert metadata_lines(tools, out) == metadata_lines(tools, source)

    @pytest.mark.parametrize("selection,units", [
        ('X[0][2], X[0][0] + X[0][1], X[0]["speed"], X[-1][0]', {0: "degC", 2: "m/s", 3: "s"}),
        ("X[0][1], X[0][*]", {0: "m/s", 1: "s", 2: "m/s", 3: "degC"}),
        ("X[0], X[0][2]", {0: "s", 1: "m/s", 2: "degC", 3: "degC"}),
        (None, {0: "s", 1: "m/s", 2: "degC"}),
    ])
    def test_sampler_renumbers_columns(self, tools, source, tmp_path, selection, units):
        out = tmp_path / "s.bcsv"
        args = ["-s", selection] if selection else ["-c", "X[0][0] > 1"]
        run_tool(tools["bcsvSampler"], *args, source, out)
        header = validate_json(tools, out)["header_metadata"]
        found = {int(key.split(".")[2]): entry["value"]
                 for key, entry in header.items() if key.startswith("bcsv.col.")}
        assert found == units
        assert header["car"]["value"] == "a=b \"c\"\x01"

    @pytest.mark.parametrize("file_codec", ["packet_lz4_batch", "stream"])
    def test_sampler_drops_nulls_filled(self, tools, tmp_path, file_codec):
        csv_path = tmp_path / "m.csv"
        csv_path.write_text(self.CSV)
        source, out = tmp_path / "m.bcsv", tmp_path / "s.bcsv"
        run_tool(tools["csv2bcsv"], csv_path, source)
        add_footer_metadata(source, [("bcsv.col.1.nulls_filled", 3, b"\x02"),
                                     ("bcsv.col.1.unit", 5, b"m"), ("end", 5, b"ok")])
        assert len(validate_json(tools, source)["footer_metadata"]) == 3
        run_tool(tools["bcsvSampler"], "-s", "X[0][1]", "--file-codec", file_codec, source, out)
        report = validate_json(tools, out)
        # A stream file has no footer: the pairs are in its header then.
        kept, empty = (("header_metadata", "footer_metadata") if file_codec == "stream"
                       else ("footer_metadata", "header_metadata"))
        assert sorted(report[kept]) == ["bcsv.col.0.unit", "end"]
        assert report[empty] == {}

    @pytest.mark.parametrize("tool", ["bcsvCompare", "bcsvValidate"])
    def test_compare_metadata(self, tools, source, tmp_path, tool):
        other = tmp_path / "other.bcsv"
        csv_path = tmp_path / "m.csv"
        run_tool(tools["csv2bcsv"], "--metadata", "car=other", csv_path, other)

        def compare(a, b, *args):
            files = [a, b] if tool == "bcsvCompare" else ["-i", a, "--compare", b]
            return run_tool(tools[tool], *files, "-v", *args, check=False)

        assert compare(source, other).returncode == 0
        assert compare(source, source, "--metadata").returncode == 0
        r = compare(source, other, "--metadata")
        assert r.returncode == 1
        output = r.stdout + r.stderr
        assert 'header metadata differs: "car"' in output
        assert 'header metadata differs: "bcsv.col.0.unit"' in output
        assert "identical" not in output and "PASSED" not in output.split("Result:")[-1]

    def test_validate_metadata_needs_two_bcsv_files(self, tools, source, tmp_path):
        for args in (["--metadata"], ["--metadata", "--compare", tmp_path / "m.csv"]):
            r = run_tool(tools["bcsvValidate"], "-i", source, *args, check=False)
            assert r.returncode == 2 and "--metadata" in r.stderr


def csv_records(tools, tool, path, *args):
    """Header and rows that a tool prints. Strings can hold line ends and bytes
    that are not UTF-8."""
    r = subprocess.run([str(tools[tool]), *args, str(path)], capture_output=True, timeout=30)
    assert r.returncode == 0, (tool, r.stderr)
    text = r.stdout.decode("utf-8", errors="surrogateescape")
    return list(csv.reader(io.StringIO(text, newline="")))


class TestEveryToolReads:
    """Each reading tool on files of 1.2, 1.5 and 1.6, complete and interrupted."""

    def check(self, tools, path, tmp_path, complete):
        """All tools succeed and see the same rows; returns header and rows."""
        lines = csv_records(tools, "bcsv2csv", path, "-o", "-")
        rows = len(lines) - 1
        assert csv_records(tools, "bcsvHead", path, "-n", "1000000") == lines
        assert csv_records(tools, "bcsvTail", path, "-n", "1000000") == lines
        assert csv_records(tools, "bcsvTail", path, "-n", "1")[1:] == lines[1:][-1:]
        # Nor may an interrupted file cause an alarm: a note at most, also in Debug builds.
        for args in (["bcsvHeader", "-v", "-m", path], ["bcsvHead", path], ["bcsvTail", path], ["bcsv2csv", path, "-o", "-"],
                     ["bcsvCompare", "--metadata", path, path], *([["bcsvCompare", "--rows", "-1:", path, path]] if rows else [])):
            r = subprocess.run([str(tools[args[0]]), *map(str, args[1:])], capture_output=True, timeout=30)
            assert r.returncode == 0 and b"error" not in r.stderr.lower(), (args, r.stderr)
        for i, args in enumerate((["bcsvSampler", "-c", "true"], ["bcsvCast", "--optimize"])):
            out = tmp_path / f"out{i}.bcsv"
            out.unlink(missing_ok=True)
            run_tool(tools[args[0]], *args[1:], path, out)
            assert len(csv_records(tools, "bcsv2csv", out, "-o", "-")) == len(lines), args[0]
        run_tool(tools["bcsvCast"], "--scan", path)

        # bcsvValidate is the one that reports an interrupted file.
        report = validate_json(tools, path)
        assert report["row_count"] == rows
        assert report["valid"] is complete
        r = run_tool(tools["bcsvValidate"], "-i", path, "--compare", path, "--metadata", check=False)
        assert r.returncode == 0 or (not complete and r.returncode == 1), r.stderr
        return lines

    @pytest.mark.parametrize("name,complete", [
        ("1.2.0/core_zoh_packetlz4", True), ("1.2.0/core_flat_stream", True),
        ("1.2.0/crash_flat_packet", False), ("1.2.0/crash_zoh_packetlz4", False),
        ("1.5.26/core_flat_packet", True), ("1.5.26/core_delta_stream", True),
        ("1.5.26/crash_delta_batch", False), ("1.5.26/crash_delta_packetlz4", False),
    ])
    def test_old_files(self, tools, tmp_path, name, complete):
        self.check(tools, GOLDEN / f"{name}.bcsv", tmp_path, complete)

    @pytest.mark.parametrize("name", ["delta_sparse_packet_zstd_batch", "delta_packet_lz4",
                                      "zoh_stream_lz4", "flat_packet"])
    def test_file_cut_at_many_positions(self, tools, reference_files, tmp_path, name):
        data = (reference_files / f"{name}.bcsv").read_bytes()
        full = self.check(tools, reference_files / f"{name}.bcsv", tmp_path, True)
        assert len(full) == 2001
        start = validate_json(tools, reference_files / f"{name}.bcsv")["header_size"]
        cuts = [start, start + 1, start + 9, start + 30, len(data) - 30, len(data) - 1]
        cuts += [start + (len(data) - start) * k // 7 for k in range(1, 7)]
        path = tmp_path / "cut.bcsv"
        previous = 1
        for cut in sorted(cuts):
            path.write_bytes(data[:cut])
            stream = "stream" in name
            # A stream file that ends with a row is complete: it never has a footer.
            complete = validate_json(tools, path)["valid"] if stream else False
            lines = self.check(tools, path, tmp_path, complete)
            assert lines == full[:len(lines)], cut
            assert len(lines) >= previous, cut
            previous = len(lines)

    @pytest.mark.parametrize("directory", ["1.0.3", "1.1.0"])
    def test_files_of_1_0_and_1_1_are_refused_by_name(self, tools, directory):
        files = sorted((GOLDEN / directory).glob("*.bcsv"))
        assert files, directory
        for tool, args in (("bcsvHeader", []), ("bcsvHead", []), ("bcsv2csv", ["-o", "-"])):
            r = run_tool(tools[tool], files[0], *args, check=False)
            assert r.returncode == 1
            assert "1.0" in r.stderr and "1.1" in r.stderr, r.stderr


@pytest.mark.skipif(sys.platform == "win32", reason="needs POSIX file mode bits (umask, chmod)")
class TestFileModes:
    """Files that are written through a temp file, private up to 1.5.27."""

    def test_new_and_replaced_files(self, tools, tmp_path):
        csv_path = tmp_path / "m.csv"
        csv_path.write_text("a\n1\n300\n")
        plain = tmp_path / "plain"
        plain.touch()                       # what the umask of this process gives
        out, cast = tmp_path / "m.bcsv", tmp_path / "cast.bcsv"
        run_tool(tools["csv2bcsv"], csv_path, out)
        run_tool(tools["bcsvCast"], out, cast)
        assert out.stat().st_mode == cast.stat().st_mode == plain.stat().st_mode
        out.chmod(0o640)
        run_tool(tools["bcsvCast"], "--in-place", out)
        assert out.stat().st_mode & 0o777 == 0o640
        run_tool(tools["csv2bcsv"], "-f", csv_path, out)
        assert out.stat().st_mode & 0o777 == 0o640


@pytest.mark.skipif(sys.platform == "win32", reason="needs POSIX file mode bits (umask, chmod)")
def test_mode_of_new_and_replaced_files(tools, tmp_path):
    """csv2bcsv and bcsvCast made their files private (0600) up to 1.5.27."""
    csv_path = tmp_path / "m.csv"
    csv_path.write_text("a\n1\n300\n")
    plain = tmp_path / "plain"
    plain.touch()                       # what the umask of this process gives
    out, cast = tmp_path / "m.bcsv", tmp_path / "cast.bcsv"
    run_tool(tools["csv2bcsv"], csv_path, out)
    run_tool(tools["bcsvCast"], "--optimize", out, cast)
    assert out.stat().st_mode == cast.stat().st_mode == plain.stat().st_mode
    out.chmod(0o640)
    run_tool(tools["bcsvCast"], "--static", "0=int64", "--in-place", out)
    assert out.stat().st_mode & 0o777 == 0o640
    run_tool(tools["csv2bcsv"], "-f", csv_path, out)
    assert out.stat().st_mode & 0o777 == 0o640


@pytest.mark.parametrize("tool,args", [("bcsvSampler", ["-c", "true", "-f"]), ("bcsv2csv", []), ("csv2bcsv", ["-f"])])
def test_output_must_not_be_the_input(tools, tmp_path, tool, args):
    """Up to 1.5.27 the input was truncated while it was read."""
    path = tmp_path / "in.bcsv"
    run_tool(tools["bcsvGenerator"], "-o", path, "-n", "20000", "--block-size", "64")
    before = path.read_bytes()
    for output in (path, f"{tmp_path}/./in.bcsv"):
        r = run_tool(tools[tool], *args, path, output, check=False)
        assert r.returncode == 1 and "input file" in r.stderr, r.stderr
        assert path.read_bytes() == before


READING_TOOLS = ["2csv", "head", "tail", "compare_good_bad", "compare_bad_good", "validate",
                 "validate_compare", "sampler", "cast", "cast_static", "grep", "sed", "diff", "merge"]


def reading_command(tool, bad, good, out):
    return {
        "2csv": ["bcsv2csv", bad, "-o", "-"],
        "head": ["bcsvHead", "-n", "1000000", bad],
        "tail": ["bcsvTail", "-n", "1000000", bad],
        "compare_good_bad": ["bcsvCompare", good, bad],
        "compare_bad_good": ["bcsvCompare", bad, good],
        "validate": ["bcsvValidate", "-i", bad],
        "validate_compare": ["bcsvValidate", "-i", good, "--compare", bad],
        "sampler": ["bcsvSampler", "-c", "true", bad, out],
        "cast": ["bcsvCast", "--optimize", bad, out],
        "cast_static": ["bcsvCast", "--static", "0=int8", bad, out],
        "grep": ["bcsvGrep", "-c", "--conditional", "true", bad],
        "sed": ["bcsvSed", "-d", "false", bad, "-o", out],
        "diff": ["bcsvCompare", "--diff", good, bad],
        "merge": ["bcsvMerge", good, good, bad, "-o", out],
    }[tool]


def damage_spots(data, stream):
    """Where to flip a bit: in packets and their checksums, or in rows, and in the footer."""
    if stream:
        return {"middle row": len(data) // 2, "last row": len(data) - 2}
    size = struct.unpack_from("<I", data, len(data) - 20)[0]
    footer = len(data) - size
    offsets = [struct.unpack_from("<Q", data, i)[0] for i in range(footer + 4, len(data) - 24, 16)]
    assert len(offsets) > 3
    middle = len(offsets) // 2
    return {
        "first packet": offsets[0] + 40,
        "middle packet": (offsets[middle] + offsets[middle + 1]) // 2,
        "middle packet header": offsets[middle] + 1,
        "middle packet checksum": offsets[middle + 1] - 1,
        "last packet checksum": footer - 1,
        "footer index": len(data) - 32,
        "footer row count": len(data) - 16,
        "footer checksum": len(data) - 1,
    }


@pytest.mark.parametrize("row_codec", ["flat", "delta_sparse"])
@pytest.mark.parametrize("file_codec", ["packet", "packet_lz4", "packet_lz4_batch",
                                        "packet_zstd_batch", "stream", "stream_lz4"])
def test_damage_is_an_error_in_every_reading_tool(tools, tmp_path, row_codec, file_codec):
    """The other side of the rule for interrupted files (TestEveryToolReads)."""
    good, bad, out = tmp_path / "good.bcsv", tmp_path / "bad.bcsv", tmp_path / "out.bcsv"
    r = run_tool(tools["bcsvGenerator"], "-o", good, "-n", "20000", "--block-size", "64",
                 "--row-codec", row_codec, "--file-codec", file_codec, check=False)
    if "BCSV_ENABLE_ZSTD=OFF" in r.stderr:
        pytest.skip("this build has no zstd")
    assert r.returncode == 0, r.stderr
    for tool in READING_TOOLS:   # what fails below is the damage, not the command
        command = reading_command(tool, good, good, out)
        out.unlink(missing_ok=True)
        r = subprocess.run([str(tools[command[0]]), *map(str, command[1:])], capture_output=True, timeout=30)
        assert r.returncode == 0, (tool, r.stderr)
    data = good.read_bytes()
    for where, position in damage_spots(data, file_codec.startswith("stream")).items():
        damaged = bytearray(data)
        damaged[position] ^= 0x10
        bad.write_bytes(damaged)
        for tool in READING_TOOLS:
            command = reading_command(tool, bad, good, out)
            out.unlink(missing_ok=True)
            r = subprocess.run([str(tools[command[0]]), *map(str, command[1:])], capture_output=True,
                               timeout=30)
            assert r.returncode != 0, (where, tool)
            text = r.stderr.lower()
            assert any(word in text for word in (b"error", b"failed", b"checksum", b"damaged", b"corrupt")), (where, tool, r.stderr)
            if tool in ("sampler", "cast", "cast_static", "sed", "merge"):
                assert not out.exists(), (where, tool)
        if where.startswith("footer"):   # bcsvHeader reads no rows
            assert run_tool(tools["bcsvHeader"], bad, check=False).returncode == 1


def test_json_output_with_control_characters(tools, tmp_path):
    """They have to be escaped in JSON; so do quotes.

    Runs on Windows too: the file name is legal there, the control characters and
    the quote are column names (POSIX file names with them are tested separately)."""
    csv_path, path, out = (tmp_path / "control_chars.csv", tmp_path / "control_chars.bcsv",
                           tmp_path / "out.csv")
    names = ("x\x02y", 'a"b')
    csv_path.write_text(f'"{names[0]}","a""b"\n1,2\n', encoding="utf-8")

    def json_line(text):
        line = next(line for line in text.splitlines() if line.startswith("{"))
        return line, json.loads(line)

    r = run_tool(tools["csv2bcsv"], "--benchmark", "--json", csv_path, path)
    line, blob = json_line(r.stderr)
    assert (blob["input_file"], blob["output_file"], blob["columns"]) == (
        str(csv_path), str(path), 2)
    assert json.dumps(str(csv_path), ensure_ascii=False) in line   # backslashes escaped on Windows
    assert json.dumps(str(path), ensure_ascii=False) in line

    r = run_tool(tools["bcsv2csv"], "--benchmark", "--json", path, out)
    line, blob = json_line(r.stderr)
    assert (blob["input_file"], blob["output_file"], blob["columns"]) == (str(path), str(out), 2)
    assert json.dumps(str(path), ensure_ascii=False) in line
    assert json.dumps(str(out), ensure_ascii=False) in line

    first_line = out.read_text(encoding="utf-8").splitlines()[0]
    assert first_line == '"x\x02y","a""b"'   # RFC 4180: a"b becomes "a""b"
    with open(out, newline="", encoding="utf-8") as f:
        assert next(csv.reader(f)) == list(names)

    raw = run_tool(tools["bcsvValidate"], "-i", path, "--json").stdout
    info = json.loads(raw)
    assert info["file"] == str(path)
    assert [c["name"] for c in info["columns"]] == list(names)
    assert json.dumps(str(path), ensure_ascii=False) in raw
    for name in names:
        assert json.dumps(name, ensure_ascii=False) in raw

    raw = run_tool(tools["bcsvCast"], "--scan", "--json", path).stdout
    plan = json.loads(raw)
    assert plan["input"] == str(path)
    assert [c["name"] for c in plan["columns"]] == list(names)
    assert json.dumps(str(path), ensure_ascii=False) in raw
    for name in names:
        assert json.dumps(name, ensure_ascii=False) in raw

    raw = run_tool(tools["bcsvRepair"], "-i", path, "--dry-run", "--json").stdout
    assert json.loads(raw)["input"] == str(path)
    assert json.dumps(str(path), ensure_ascii=False) in raw


@pytest.mark.skipif(sys.platform == "win32",
                    reason="Windows file names may not hold control characters or quotes")
def test_posix_file_name_with_control_characters(tools, tmp_path):
    """A POSIX path with control characters and quotes is escaped as well."""
    name = 'a\x01\x1f"b'
    csv_path, path = tmp_path / f"{name}.csv", tmp_path / f"{name}.bcsv"
    csv_path.write_text("x\x02y\n1\n2\n", encoding="utf-8")

    def blob(r):
        return json.loads(next(line for line in r.stderr.splitlines() if line.startswith("{")))

    r = run_tool(tools["csv2bcsv"], "--benchmark", "--json", csv_path, path)
    assert blob(r)["output_file"] == str(path)
    r = run_tool(tools["bcsv2csv"], "--benchmark", "--json", path, tmp_path / "out.csv")
    assert blob(r)["input_file"] == str(path)
    info = json.loads(run_tool(tools["bcsvValidate"], "-i", path, "--json").stdout)
    assert (info["file"], info["columns"][0]["name"]) == (str(path), "x\x02y")
    assert json.loads(run_tool(tools["bcsvRepair"], "-i", path, "--dry-run", "--json").stdout)["input"] == str(path)


# Columns a INT32, void VOID, s STRING; rows (7, x0), (8, x1), (9, x2); flat, not compressed.
# No tool writes a VOID column.
VOID_FILE = bytes.fromhex(
    "42435356f8e2356b0000000001051c00000003000000010007ff0b01000400010061766f696473504b435400000000000000"
    "00a428bfb8400700000002007830400800000002007831400900000002007832fcffffff01fe4841da98019a3b4249445827"
    "000000000000000000000000000000454944582c0000000300000000000000413dcea53bf46719"
)


def test_void_column(tools, tmp_path):
    """The tools stopped with "a VOID column has no value"."""
    path = tmp_path / "void.bcsv"
    path.write_bytes(VOID_FILE)
    header, rows = '"a","void","s"', ['7,"","x0"', '8,"","x1"', '9,"","x2"']
    assert run_tool(tools["bcsvHead"], "-n", "2", path).stdout.splitlines() == [header, *rows[:2]]
    assert run_tool(tools["bcsvTail"], "-n", "2", path).stdout.splitlines() == [header, *rows[1:]]
    assert run_tool(tools["bcsv2csv"], path, "-").stdout.splitlines() == [header, *rows]
    assert run_tool(tools["bcsv2csv"], "--cols", "1,2", path, "-").stdout.splitlines() == [
        '"void","s"', '"","x0"', '"","x1"', '"","x2"']

    cut = tmp_path / "cut.bcsv"   # without a footer
    cut.write_bytes(VOID_FILE[:VOID_FILE.rindex(b"BIDX")])
    assert run_tool(tools["bcsvTail"], "-n", "1", cut).stdout.splitlines() == [header, rows[2]]

    cast, sampled = tmp_path / "cast.bcsv", tmp_path / "sampled.bcsv"
    run_tool(tools["bcsvCast"], "--static", "0=int64", path, cast)
    run_tool(tools["bcsvSampler"], "-c", "X[0][0] >= 8", path, sampled)
    assert run_tool(tools["bcsv2csv"], cast, "-").stdout.splitlines() == [header, *rows]
    assert run_tool(tools["bcsv2csv"], sampled, "-").stdout.splitlines() == [header, *rows[1:]]


def test_json_output_of_a_name_that_is_not_utf8(tools, tmp_path):
    """JSON is UTF-8: each byte that belongs to no character becomes U+FFFD."""
    path = tmp_path / "names.bcsv"
    for name, shown in ((b"\xff\xc3\xa9d", "\ufffd\u00e9d"), (b"ab\xe2\x82", "ab\ufffd\ufffd"),
                        (b"\xed\xa0\x80d", "\ufffd\ufffd\ufffdd"), (b"\xf0\x9f\x98\x80", "\U0001f600")):
        path.write_bytes(VOID_FILE.replace(b"void", name, 1))
        # Raw bytes first: strict UTF-8 decoding must fail on a raw 0xff/0xed, not
        # be hidden behind the locale's replacement characters.
        raw = subprocess.run([str(tools["bcsvValidate"]), "-i", str(path), "--json"],
                             capture_output=True, timeout=30)
        assert raw.returncode == 0, raw.stderr
        info = json.loads(raw.stdout.decode("utf-8"))
        assert info["columns"][1]["name"] == shown
        assert json.loads(run_tool(tools["bcsvValidate"], "-i", path, "--json").stdout)["columns"][1]["name"] == shown
