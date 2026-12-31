"""Unit tests of the benchmark tools: statistics, identities, error counts, baselines.

    python3 -m pytest benchmark/tests -q
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

import pytest

BENCHMARK = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(BENCHMARK))

import compare_versions  # noqa: E402
import interleaved_compare  # noqa: E402
import report  # noqa: E402
import run  # noqa: E402
import run_interleaved_pairs  # noqa: E402
from lib import aggregation, compare, discovery, runner, status  # noqa: E402
from lib.constants import canonical_mode  # noqa: E402


def row(profile="p1", mode="BCSV Default", write=100.0, read=50.0, size=1000, scenario="baseline", **over):
    out = {
        "dataset": profile, "mode": mode, "scenario_id": scenario, "num_rows": 10_000, "num_columns": 5,
        "write_time_ms": write, "read_time_ms": read, "file_size": size, "status": "ok",
        "write_rows_per_sec": 1e7 / write, "read_rows_per_sec": 1e7 / read, "compression_ratio": 0.1,
        "harness_revision": 3, "row_codec": "delta", "file_codec": "packet_batch_lz4",
        "packet_kb": 8192, "compression_level": 1, "data": "timeseries",
    }
    out.update(over)
    return out


def without_identity(r):
    return {k: v for k, v in r.items() if k not in compare.IDENTITY_FIELDS}


# --- identity -------------------------------------------------------------------------

@pytest.mark.parametrize("change", [
    {"harness_revision": 2}, {"row_codec": "flat"}, {"file_codec": "packet_lz4"},
    {"packet_kb": 64}, {"compression_level": 6}, {"data": "volatile"}])
def test_different_identity_is_refused(change):
    result, = compare.compare([[row(**change)]], [[row()]])
    assert result.problem and next(iter(change)) in result.problem
    assert not result.deltas
    assert "Not comparable" in "\n".join(compare.comparison_markdown([result]))


@pytest.mark.parametrize("old_side, text", [(0, "baseline"), (1, "candidate"), (2, "both runs")])
def test_unrecorded_identity_is_refused(old_side, text):
    base, cand = [row()], [row()]
    if old_side in (0, 2):
        base = [without_identity(row())]
    if old_side in (1, 2):
        cand = [without_identity(row())]
    result, = compare.compare([base], [cand])
    assert text in result.problem and not result.deltas


def test_one_bad_row_refuses_the_whole_mode():
    result, = compare.compare([[row("p1"), row("p2", compression_level=6)]], [[row("p1"), row("p2")]])
    assert result.problem


def test_default_and_flat_writer_are_different_modes():
    assert canonical_mode("BCSV Default") != canonical_mode("BCSV Flexible")


# --- paired statistics ----------------------------------------------------------------

def test_delta_is_the_median_of_paired_ratios():
    # The ratio of the two medians is 1 here (100 -> 100) although two of three profiles got slower.
    base = [row("a", write=10), row("b", write=100), row("c", write=1000)]
    cand = [row("a", write=100), row("b", write=200), row("c", write=50)]
    result, = compare.compare([base], [cand])
    assert result.deltas["write"].median == pytest.approx(100.0)
    assert result.deltas["write"].noise is None
    assert not result.deltas["write"].beyond_noise


def test_only_common_workloads_count():
    result, = compare.compare([[row("a"), row("b", write=1)]], [[row("a", write=110), row("c", write=999)]])
    assert result.workloads == 1
    assert result.deltas["write"].median == pytest.approx(10.0)


def test_noise_is_the_range_between_repetitions_not_between_profiles():
    base = [[row("a"), row("b")], [row("a"), row("b")]]
    cand = [[row("a", write=101), row("b", write=119)], [row("a", write=103), row("b", write=121)]]
    delta = compare.compare(base, cand)[0].deltas["write"]
    assert delta.median == pytest.approx(11.0)
    assert delta.noise == pytest.approx(2.0)
    assert delta.beyond_noise
    assert compare.delta_cells(delta)[2] == "+2.0 … +20.0"


def test_change_within_the_noise_is_not_highlighted():
    delta = compare.compare([[row()], [row()]], [[row(write=95)], [row(write=108)]])[0].deltas["write"]
    assert not delta.beyond_noise


def test_unequal_repetition_counts_raise():
    with pytest.raises(ValueError):
        compare.compare([[row()]], [[row()], [row()]])


def test_static_speedup_is_paired():
    rows = [row("a", "BCSV Flexible", write=10), row("b", "BCSV Flexible", write=1000),
            row("a", "BCSV Static", write=20)]
    ratio = compare.paired_speedup(rows, "BCSV Static Dense", "BCSV Flexible Dense")
    assert ratio["profiles"] == 1 and ratio["write"] == pytest.approx(0.5)


# --- error counts ---------------------------------------------------------------------

def test_errors_survive_aggregation_and_merging():
    good = {"results": [row()]}
    bad = {"results": [row(), row("p2", status="error", validation_error="Mismatch")]}
    payloads = [status.strip_non_ok_rows(p) for p in (good, dict(good), bad)]
    small = aggregation.aggregate_macro_payloads(payloads, "MACRO-SMALL")
    assert small["error_count"] == 1              # the median would be 0
    assert small["error_samples"][0]["dataset"] == "p2"
    large = aggregation.aggregate_macro_payloads(payloads[:1], "MACRO-LARGE")
    merged = aggregation.merge_macro_payloads({"MACRO-LARGE": large, "MACRO-SMALL": small})
    assert merged["error_count"] == 1


def test_repeat_spread_is_recorded_per_row():
    payloads = [{"results": [row(write=w)]} for w in (100.0, 110.0, 90.0)]
    merged, = aggregation.aggregate_macro_payloads(payloads, "MACRO-SMALL")["results"]
    assert merged["write_time_ms"] == 100.0
    assert merged["write_repeat_spread_pct"] == pytest.approx(20.0)
    assert merged["repetitions"] == 3


def fake_macro(tmp_path, exit_code, rows):
    """An executable that behaves like bench_macro_datasets."""
    exe = tmp_path / "bin" / "bench_macro_datasets"
    exe.parent.mkdir(parents=True, exist_ok=True)
    exe.write_text(f"#!{sys.executable}\nimport json, sys\n"
                   "out = [a.split('=', 1)[1] for a in sys.argv if a.startswith('--output=')][0]\n"
                   f"json.dump({{'results': {rows!r}}}, open(out, 'w'))\nsys.exit({exit_code})\n", encoding="utf-8")
    exe.chmod(0o755)
    return exe


posix_only = pytest.mark.skipif(
    sys.platform == "win32",
    reason="needs a POSIX executable script (fake tool run through its shebang interpreter)")
sh_script_only = pytest.mark.skipif(
    sys.platform == "win32",
    reason="needs a POSIX /bin/sh executable script (fake compiler)")


@posix_only
def test_run_macro_counts_error_rows_and_rejects_unexplained_failures(tmp_path):
    exe = fake_macro(tmp_path, 1, [row(), row("p2", status="error")])
    assert runner.run_macro(exe, tmp_path, "MACRO-SMALL", 10, "Release", [])["error_count"] == 1
    exe = fake_macro(tmp_path, 1, [row()])
    with pytest.raises(RuntimeError, match="without reporting"):
        runner.run_macro(exe, tmp_path, "MACRO-SMALL", 10, "Release", [])


def campaign(tmp_path, exit_code, rows, *arguments):
    config = run._campaign_config(run.build_parser().parse_args(
        ["wip", "--pin=NONE", "--repetitions=3", *arguments]), "MACRO-SMALL")
    out = tmp_path / "out"
    out.mkdir()
    code = run._run_campaign(tmp_path, out, {"bench_macro_datasets": fake_macro(tmp_path, exit_code, rows)},
                             config, {"git_label": "test"}, report=True, detail=True)
    return code, out


@posix_only
def test_campaign_exit_code_and_report(tmp_path):
    code, out = campaign(tmp_path, 0, [row()])
    assert code == 0 and "BCSV Default" in (out / "report.md").read_text(encoding="utf-8")


@posix_only
def test_campaign_with_error_rows_fails_but_keeps_the_report(tmp_path):
    code, out = campaign(tmp_path, 1, [row(), row("p2", status="error")])
    assert code == 1
    assert "| this run | MACRO-SMALL | 1 | 0 | 3 |" in (out / "report.md").read_text(encoding="utf-8")


@posix_only
def test_failed_parquet_lane_keeps_the_report(tmp_path):
    code, out = campaign(tmp_path, 0, [row()], "--external=parquet")   # no Parquet executable
    assert code == 1
    text = (out / "report.md").read_text(encoding="utf-8")
    assert "Lane `parquet` failed" in text and "BCSV Default" in text
    assert "parquet" in json.loads((out / "manifest.json").read_text(encoding="utf-8"))["failed_lanes"]


# --- Parquet lane ---------------------------------------------------------------------

def test_parquet_rows_join_the_macro_table_without_duplicating_the_default_writer():
    parquet = [row(write=7), row(mode="Parquet Snappy")]
    merged = report.merge_parquet_rows({"MACRO-SMALL": [row()]}, parquet)["MACRO-SMALL"]
    assert [(r["mode"], r["write_time_ms"]) for r in merged] == [("BCSV Default", 100.0), ("Parquet Snappy", 100.0)]
    merged = report.merge_parquet_rows({"MACRO-SMALL": [row(mode="BCSV Flexible")]}, parquet)["MACRO-SMALL"]
    assert {r["mode"] for r in merged} == {"BCSV Flexible", "BCSV Default", "Parquet Snappy"}


# --- baseline discovery ---------------------------------------------------------------

def make_run(root, name, *, rows=None, **platform):
    path = root / "host" / name / "20260101_000000"
    path.mkdir(parents=True)
    info = {"git_head": name, "git_dirty": False, "built_from_tree": True, "git_commit_time": 100,
            "timestamp": "2026-01-01T00:00:00", "execution_mode": "sequential", "cpu_model": "cpu",
            "build_type": "Release", **platform}
    (path / "platform.json").write_text(json.dumps(info), encoding="utf-8")
    (path / "macro_small_results.json").write_text(json.dumps({"results": rows or [row()]}), encoding="utf-8")
    return path


@pytest.fixture
def current(tmp_path):
    return make_run(tmp_path, "wip", git_head="new", git_dirty=True, git_commit_time=200,
                    timestamp="2026-01-10T00:00:00")


def test_newest_older_clean_commit_is_the_baseline(tmp_path, current):
    make_run(tmp_path, "old", git_commit_time=50, timestamp="2026-01-05T00:00:00")
    wanted = make_run(tmp_path, "newer", git_commit_time=150, timestamp="2026-01-02T00:00:00")
    assert discovery.latest_clean_run(current)[0] == wanted.resolve()


@pytest.mark.parametrize("change, reason", [
    ({"git_dirty": True}, "clean, recorded commit"),
    ({"git_dirty": None}, "clean, recorded commit"),
    ({"built_from_tree": False}, "clean, recorded commit"),
    ({"timestamp": "2026-01-11T00:00:00"}, "newer than this run"),
    ({"git_commit_time": 201}, "newer commit"),
    ({"execution_mode": "parallel-sharded"}, "sequential"),
    ({"build_type": "Debug"}, "build_type"),
    ({"cpu_model": "other"}, "cpu_model"),
    ({"rows": [row(compression_level=6)]}, "identity"),
    ({"rows": [without_identity(row())]}, "identity"),
    ({"rows": [row(mode="CSV")]}, "missing"),
])
def test_unsuitable_baselines_are_rejected_with_a_reason(tmp_path, current, change, reason):
    make_run(tmp_path, "candidate", **change)
    found, notes = discovery.latest_clean_run(current)
    assert found is None and len(notes) == 1 and reason in notes[0]


def test_result_files_from_before_git_state_was_recorded_are_rejected(tmp_path, current):
    path = make_run(tmp_path, "legacy")
    (path / "platform.json").write_text(json.dumps({"git_label": "abc1234", "timestamp": "2026-01-01T00:00:00"}), encoding="utf-8")
    assert discovery.latest_clean_run(current)[0] is None


# --- report command -------------------------------------------------------------------

def run_report(monkeypatch, *arguments):
    monkeypatch.setattr(sys, "argv", ["report.py", *map(str, arguments)])
    return report.main()


def test_report_says_when_the_comparison_was_disabled(tmp_path, current, monkeypatch):
    make_run(tmp_path, "base")
    assert run_report(monkeypatch, current, "--no-baseline") == 0
    text = (current / "report.md").read_text(encoding="utf-8")
    assert "Comparison disabled" in text and "No compatible" not in text


def test_report_compares_with_the_discovered_baseline(tmp_path, current, monkeypatch):
    make_run(tmp_path, "base", rows=[row(write=50)])
    assert run_report(monkeypatch, current) == 0
    assert "+100.0%" in (current / "report.md").read_text(encoding="utf-8")


def test_report_rejects_a_mistyped_baseline(current, monkeypatch):
    assert run_report(monkeypatch, current, "--baseline", current / "nope") == 2


# --- interleaved comparison -----------------------------------------------------------

def write_pairs(root, label, payloads):
    for i, rows in enumerate(payloads):
        pair = root / label / f"pair{i + 1:02d}"
        pair.mkdir(parents=True)
        (pair / "macro_small_results.json").write_text(json.dumps({"results": rows}), encoding="utf-8")
    return root / label


def compare_pairs(monkeypatch, base, cand):
    monkeypatch.setattr(sys, "argv", ["x", "--baseline-root", str(base), "--candidate-root", str(cand)])
    return interleaved_compare.main()


def test_interleaved_compare(tmp_path, monkeypatch, capsys):
    base = write_pairs(tmp_path, "a", [[row()], [row()]])
    assert compare_pairs(monkeypatch, base, write_pairs(tmp_path, "b", [[row(write=110)], [row(write=112)]])) == 0
    assert "**+11.0%**" in capsys.readouterr().out
    failed = write_pairs(tmp_path, "c", [[row()], [row(), row("p2", status="error")]])
    assert compare_pairs(monkeypatch, base, failed) == 1
    old = write_pairs(tmp_path, "d", [[without_identity(row())]] * 2)
    assert compare_pairs(monkeypatch, base, old) == 1


@posix_only
def test_failed_pair_fails_the_campaign(tmp_path, monkeypatch):
    good = fake_macro(tmp_path / "good", 0, [row()])
    bad = fake_macro(tmp_path / "bad", 3, [row()])
    for candidate, expected in ((good, 0), (bad, 1)):
        monkeypatch.setattr(sys, "argv", [
            "x", "--baseline-bin", str(good.parent), "--candidate-bin", str(candidate.parent),
            "--baseline-label", "a", "--candidate-label", "b", "--types", "MACRO-SMALL", "--pin", "NONE",
            "--repetitions", "2", "--results-root", str(tmp_path / "results")])
        assert run_interleaved_pairs.main() == expected


# --- pinning and version order --------------------------------------------------------

def test_parse_pin(monkeypatch):
    monkeypatch.setattr(runner.shutil, "which", lambda name: "/usr/bin/taskset")
    assert runner.parse_pin("NONE") == []
    assert runner.parse_pin("CPU2,14") == [2, 14]
    monkeypatch.setattr(runner, "_physical_cpus", lambda: [0, 1, 2, 3, 4])
    assert runner.parse_pin("AUTO") == [2, 3]
    monkeypatch.setattr(runner, "_physical_cpus", lambda: [5])
    assert runner.parse_pin("AUTO") == []
    for wrong in ("2", "CPU", "CPUx", ""):
        with pytest.raises(ValueError):
            runner.parse_pin(wrong)


def test_every_version_goes_first_equally_often():
    orders = [compare_versions.turn_order(3, rep, profile) for rep in range(2) for profile in range(3)]
    assert sorted(o[0] for o in orders) == [0, 0, 1, 1, 2, 2]
    assert all(sorted(o) == [0, 1, 2] for o in orders)


def test_reports_contain_no_host_name(tmp_path, current, monkeypatch):
    for path, name in ((current, "secret-a"), (make_run(tmp_path, "base"), "secret-b")):
        info = json.loads((path / "platform.json").read_text(encoding="utf-8"))
        (path / "platform.json").write_text(json.dumps({**info, "hostname": name}), encoding="utf-8")
    assert run_report(monkeypatch, current) == 0
    text = (current / "report.md").read_text(encoding="utf-8")
    assert "secret" not in text and "different machines" in text


def test_newest_version_is_compared_with_every_other_one():
    versions = [compare_versions.Version(name, Path(), {}) for name in ("old", "mid", "new", "control")]
    payloads = {name: [{"results": [row(write=write, **over)]}] for name, write, over in (
        ("old", 100, {"compression_level": 6}), ("mid", 50, {}), ("new", 75, {}),
        ("control", 100, {"compression_level": 6}))}
    table = compare_versions.newest_against_all(versions, payloads)
    assert "| Write | vs old | vs mid | control |" in table
    assert "| BCSV Default | not comparable | +50.0% | +0.0% |" in table


@sh_script_only
@pytest.mark.parametrize("arguments, exit_code, message", [
    (["a", "b"], 1, "compilation failed"),
    (["a", "a"], 2, "different names"),
    (["a", "b", "--repetitions=0"], 2, "must be >= 1"),
    (["a", "b", "--pin=foo"], 2, "--pin must be"),
    (["a", "missing"], 2, "no include/bcsv"),
])
def test_compare_versions_reports_bad_arguments_and_failed_builds(
        tmp_path, monkeypatch, capsys, arguments, exit_code, message):
    (tmp_path / "a" / "include" / "bcsv").mkdir(parents=True)
    (tmp_path / "a" / "VERSION.txt").write_text("1.2.3", encoding="utf-8")
    compiler = tmp_path / "compiler"
    compiler.write_text('#!/bin/sh\n[ "$1" = --version ] && { echo fake 1.0; exit 0; }\nexit 1\n', encoding="utf-8")
    compiler.chmod(0o755)
    monkeypatch.setattr(compare_versions, "CXX", str(compiler))
    monkeypatch.setattr(compare_versions, "CC", str(compiler))
    trees = {"a": "a", "b": "a", "missing": "nowhere"}
    monkeypatch.setattr(sys, "argv", [
        "compare_versions.py", f"--build-cache={tmp_path / 'cache'}",
        *(f"{a}={tmp_path / trees[a]}" if a in trees else a for a in arguments)])
    try:
        code = compare_versions.main()
    except SystemExit as exc:
        code = exc.code
    assert code == exit_code and message in capsys.readouterr().err
