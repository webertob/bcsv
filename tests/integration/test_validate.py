"""Integration tests for bcsvValidate CLI.

Port of tests/test_bcsvValidate.sh — structure validation (Mode 1),
pattern validation (Mode 2), file comparison (Mode 3), and error handling.
"""
import pytest
from pathlib import Path
from helpers import run_tool, expect_fail

# ═══════════════════════════════════════════════════════════════════════
# Fixtures
# ═══════════════════════════════════════════════════════════════════════


@pytest.fixture(scope="module")
def validate_data(tmp_path_factory, tools):
    """Prepare test files for validation tests."""
    d = tmp_path_factory.mktemp("validate")

    # Generate sensor_noisy (500 rows)
    sensor = d / "sensor.bcsv"
    run_tool(tools["bcsvGenerator"], "-p", "sensor_noisy", "-n", "500",
             "-o", sensor)

    # Copy for identical comparison
    sensor_copy = d / "sensor_copy.bcsv"
    run_tool(tools["bcsvGenerator"], "-p", "sensor_noisy", "-n", "500",
             "-o", sensor_copy)

    # Different profile for mismatch tests
    mixed = d / "mixed.bcsv"
    run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "200",
             "-o", mixed)

    # Export sensor to CSV
    sensor_csv = d / "sensor.csv"
    run_tool(tools["bcsv2csv"], sensor, sensor_csv)

    # Small CSV → BCSV
    small_csv = d / "small.csv"
    small_csv.write_text("time,value,label\n1.0,10.5,foo\n2.0,20.1,bar\n3.0,30.9,baz\n")
    small_bcsv = d / "small.bcsv"
    run_tool(tools["csv2bcsv"], small_csv, small_bcsv)

    return {
        "sensor": sensor, "sensor_copy": sensor_copy,
        "mixed": mixed, "sensor_csv": sensor_csv,
        "small_csv": small_csv, "small_bcsv": small_bcsv, "dir": d,
    }


# ═══════════════════════════════════════════════════════════════════════
# Help and list
# ═══════════════════════════════════════════════════════════════════════

class TestValidateHelp:
    def test_help(self, tools):
        r = run_tool(tools["bcsvValidate"], "--help")
        assert "Validate BCSV files" in r.stdout or "Validate" in r.stdout

    def test_list(self, tools):
        r = run_tool(tools["bcsvValidate"], "--list")
        assert "sensor_noisy" in r.stdout


# ═══════════════════════════════════════════════════════════════════════
# Mode 1 — Structure validation
# ═══════════════════════════════════════════════════════════════════════

class TestMode1Structure:
    def test_basic_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     check=False)
        assert r.returncode == 0

    def test_passed(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "PASSED" in (r.stdout + r.stderr)

    def test_row_count(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "500" in (r.stdout + r.stderr)

    def test_format_version(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        combined = r.stdout + r.stderr
        assert "Format version:" in combined

    def test_packet_size(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "Packet size:" in (r.stdout + r.stderr)

    def test_total_packets(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "Total packets:" in (r.stdout + r.stderr)

    def test_avg_rows_per_packet(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "Avg rows/packet:" in (r.stdout + r.stderr)

    def test_footer_present(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"])
        assert "Footer present:" in (r.stdout + r.stderr)

    def test_deep_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--deep", check=False)
        assert r.returncode == 0

    def test_deep_passed(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--deep")
        assert "Deep check:" in (r.stdout + r.stderr)
        assert "PASSED" in (r.stdout + r.stderr)

    def test_json_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json", check=False)
        assert r.returncode == 0

    def test_json_valid(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"valid": true' in r.stdout

    def test_json_row_count(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"row_count": 500' in r.stdout

    def test_json_packet_size(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"packet_size":' in r.stdout

    def test_json_total_packets(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"total_packets":' in r.stdout

    def test_json_avg_rows(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"avg_rows_per_packet":' in r.stdout

    def test_json_columns(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--json")
        assert '"columns":' in r.stdout


# ═══════════════════════════════════════════════════════════════════════
# Mode 2 — Pattern validation
# ═══════════════════════════════════════════════════════════════════════

class TestMode2Pattern:
    def test_match_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "sensor_noisy", "-n", "500", check=False)
        assert r.returncode == 0

    def test_match_passed(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "sensor_noisy", "-n", "500")
        assert "PASSED" in (r.stdout + r.stderr)

    def test_match_json(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "sensor_noisy", "-n", "500", "--json",
                     check=False)
        assert r.returncode == 0
        assert '"valid": true' in r.stdout

    def test_wrong_rowcount(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "sensor_noisy", "-n", "999", check=False)
        assert r.returncode == 1
        assert "MISMATCH" in (r.stdout + r.stderr) or \
               "FAILED" in (r.stdout + r.stderr)

    def test_wrong_profile(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "mixed_generic", check=False)
        assert r.returncode != 0

    def test_unknown_profile(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "nonexistent_profile", check=False)
        assert r.returncode == 2

    def test_unknown_profile_message(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "-p", "nonexistent_profile", check=False)
        combined = r.stdout + r.stderr
        assert "Unknown profile" in combined or "--list" in combined


# ═══════════════════════════════════════════════════════════════════════
# Mode 3 — BCSV vs BCSV comparison
# ═══════════════════════════════════════════════════════════════════════

class TestMode3BcsvVsBcsv:
    def test_identical_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_copy"], check=False)
        assert r.returncode == 0

    def test_identical_passed(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_copy"])
        assert "PASSED" in (r.stdout + r.stderr)

    def test_layout_mismatch(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["mixed"], check=False)
        assert r.returncode == 1
        combined = r.stdout + r.stderr
        assert "MISMATCH" in combined or "FAILED" in combined

    def test_identical_json(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_copy"], "--json",
                     check=False)
        assert r.returncode == 0
        assert '"valid": true' in r.stdout


# ═══════════════════════════════════════════════════════════════════════
# Mode 3 — BCSV vs CSV comparison
# ═══════════════════════════════════════════════════════════════════════

class TestMode3BcsvVsCsv:
    def test_roundtrip_exit_0(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_csv"], check=False)
        assert r.returncode == 0

    def test_roundtrip_passed(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_csv"])
        assert "PASSED" in (r.stdout + r.stderr)

    def test_roundtrip_json(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", validate_data["sensor_csv"], "--json",
                     check=False)
        assert r.returncode == 0

    def test_small_dataset(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["small_bcsv"],
                     "--compare", validate_data["small_csv"], check=False)
        assert r.returncode == 0
        assert "PASSED" in (r.stdout + r.stderr)


# ═══════════════════════════════════════════════════════════════════════
# Error handling
# ═══════════════════════════════════════════════════════════════════════

class TestValidateErrors:
    def test_missing_file(self, tools):
        r = run_tool(tools["bcsvValidate"], "-i",
                     "/tmp/nonexistent_file_12345.bcsv", check=False)
        assert r.returncode == 2

    def test_no_input(self, tools):
        r = run_tool(tools["bcsvValidate"], check=False)
        assert r.returncode == 2

    def test_unknown_option(self, tools):
        r = run_tool(tools["bcsvValidate"], "--unknown-option", check=False)
        assert r.returncode == 2

    def test_compare_missing_file_b(self, tools, validate_data):
        r = run_tool(tools["bcsvValidate"], "-i", validate_data["sensor"],
                     "--compare", "/tmp/nonexistent_12345.bcsv", check=False)
        assert r.returncode == 2


# ═══════════════════════════════════════════════════════════════════════
# Pipeline: generate → validate
# ═══════════════════════════════════════════════════════════════════════

class TestValidatePipeline:

    def test_structure_deep(self, tools, tmp_path):
        bcsv = tmp_path / "pipeline.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "1000",
                 "-o", bcsv)
        r = run_tool(tools["bcsvValidate"], "-i", bcsv, "--deep")
        assert "PASSED" in (r.stdout + r.stderr)

    def test_pattern_match(self, tools, tmp_path):
        bcsv = tmp_path / "pipeline.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "1000",
                 "-o", bcsv)
        r = run_tool(tools["bcsvValidate"], "-i", bcsv, "-p", "mixed_generic",
                     "-n", "1000")
        assert "PASSED" in (r.stdout + r.stderr)

    def test_bcsv_vs_csv_roundtrip(self, tools, tmp_path):
        bcsv = tmp_path / "pipeline.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "1000",
                 "-o", bcsv)
        csv = tmp_path / "pipeline.csv"
        run_tool(tools["bcsv2csv"], bcsv, csv)
        r = run_tool(tools["bcsvValidate"], "-i", bcsv, "--compare", csv)
        assert "PASSED" in (r.stdout + r.stderr)


# ═══════════════════════════════════════════════════════════════════════
# Incomplete files
# ═══════════════════════════════════════════════════════════════════════

class TestValidateIncomplete:
    """A file that was cut off is not valid, wherever the cut is.

    The reader delivers what is there and may end without an error; up to 1.5.26
    the structure check then passed with exit code 0.
    """

    @pytest.mark.parametrize("codec", ["packet", "packet_lz4", "packet_lz4_batch", "packet_zstd_batch",
                                       "stream", "stream_lz4"])
    def test_every_cut_is_reported(self, tools, tmp_path, codec):
        import json
        path = tmp_path / "full.bcsv"
        csv = tmp_path / "full.csv"
        csv.write_text("time,value,label\n" + "".join(f"{i * i}.5,{i * 7},n{i}\n" for i in range(12)))
        run_tool(tools["csv2bcsv"], "--file-codec", codec, csv, path)
        assert run_tool(tools["bcsvValidate"], "-i", path).returncode == 0
        data = path.read_bytes()
        cut = tmp_path / "cut.bcsv"
        complete_rows = []
        for size in range(len(data) - 150, len(data)):
            cut.write_bytes(data[:size])
            r = run_tool(tools["bcsvValidate"], "-i", cut, "--json", check=False)
            if r.returncode == 0:
                complete_rows.append(json.loads(r.stdout)["row_count"])
            elif r.returncode == 1:
                report = json.loads(r.stdout)
                assert report["valid"] is False
                assert report["error"]
            else:
                assert r.returncode == 2 and "Error:" in r.stderr
        if codec.startswith("stream"):
            # A stream file has no end mark: cut exactly between two rows it is
            # a complete file with fewer rows. Each such cut has its own count.
            assert 0 < len(complete_rows) < 12
            assert complete_rows == sorted(set(complete_rows))
        else:
            assert complete_rows == []

    @pytest.mark.parametrize("file_codec", ["stream", "stream_lz4"])
    @pytest.mark.parametrize("row_codec", ["flat", "zoh", "delta", "delta_sparse"])
    @pytest.mark.parametrize("rows", [1, 3000])
    def test_healthy_stream_file_passes(self, tools, tmp_path, file_codec, row_codec, rows):
        """Stream files never have a footer: that alone is no damage."""
        path = tmp_path / "stream.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "event_log", "-n", str(rows), "-o", path, "-f",
                 "--file-codec", file_codec, "--row-codec", row_codec)
        for extra in ([], ["--deep"], ["--json"]):
            r = run_tool(tools["bcsvValidate"], "-i", path, *extra, check=False)
            assert r.returncode == 0, r.stdout + r.stderr
            assert str(rows) in r.stdout + r.stderr

    def test_text_output(self, tools, tmp_path):
        path = tmp_path / "cut.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "sensor_noisy", "-n", "100",
                 "--file-codec", "packet", "-o", path, "-f")
        data = path.read_bytes()
        path.write_bytes(data[:data.rindex(b"BIDX")])
        r = run_tool(tools["bcsvValidate"], "-i", path, check=False)
        assert r.returncode == 1
        assert "Row count:       100" in r.stderr
        assert "no valid file footer" in r.stderr
        assert "Result: FAILED" in r.stderr
        run_tool(tools["bcsvRepair"], "-i", path, "--in-place")
        assert run_tool(tools["bcsvValidate"], "-i", path).returncode == 0


# ═══════════════════════════════════════════════════════════════════════
# Defects fixed in 1.5.28
# ═══════════════════════════════════════════════════════════════════════

class TestDefects1528:
    @pytest.mark.parametrize("tolerance", [(), ("--tolerance", "0.1")])
    @pytest.mark.parametrize("tool", ["bcsvValidate", "bcsvCompare"])
    def test_nan_and_infinity_equal_themselves(self, tools, tmp_path, tool, tolerance):
        files = []
        for name, value in (("a", "nan"), ("b", "nan"), ("c", "2.5")):
            csv = tmp_path / f"{name}.csv"
            csv.write_text(f"x,y\n1.5,inf\n{value},-inf\n")
            files.append(tmp_path / f"{name}.bcsv")
            run_tool(tools["csv2bcsv"], "--types", "double,float", csv, files[-1])
        args = ("-i", files[0], "--compare") if tool == "bcsvValidate" else (files[0],)
        run_tool(tools[tool], *args, files[1], *tolerance)
        r = run_tool(tools[tool], *args, files[2], *tolerance, check=False)
        assert r.returncode == 1

    def test_creation_time_beyond_the_clock(self, tools, tmp_path, validate_data):
        old = tmp_path / "old.bcsv"   # a 1.5 header has no checksum that the patch would break
        run_tool(tools["bcsvConvert"], "--to", "1.5", validate_data["small_bcsv"], old)
        data = bytearray(old.read_bytes())
        path = tmp_path / "time.bcsv"
        for seconds, text in ((10413792000, "2300-01-01 00:00:00 UTC"),
                              (253402300799, "9999-12-31 23:59:59 UTC"),
                              (2**47, "(out of range)"), (2**64 - 1, "(out of range)")):
            data[4:12] = seconds.to_bytes(8, "little")
            path.write_bytes(data)
            r = run_tool(tools["bcsvValidate"], "-i", path)
            created = next(line for line in r.stderr.splitlines() if line.startswith("Created:"))
            assert text in created, seconds
