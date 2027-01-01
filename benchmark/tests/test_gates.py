"""Verdicts of the release gates on synthetic measurements.

    python3 -m pytest benchmark/tests -q
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import gates  # noqa: E402

IDENTITY = {"harness_revision": 3, "row_codec": "delta", "file_codec": "packet_batch_lz4",
            "packet_kb": 8192, "compression_level": 1, "data": "timeseries"}


def row(profile="p1", mode="BCSV Default", write=100.0, read=100.0, size=1000, **over):
    return {"dataset": profile, "mode": mode, "scenario_id": "baseline", "num_rows": 1000,
            "num_columns": 1000, "status": "ok", "write_time_ms": write, "read_time_ms": read,
            "file_size": size, **IDENTITY, **over}


def data(base, cand, control=None):
    payloads = {"base": [{"results": base}], "cand": [{"results": cand}],
                "control": [{"results": control or base}]}
    return {"versions": dict.fromkeys(payloads, {}), "payloads": payloads, "failures": []}


def b1(base, cand, control=None, notes=()):
    deltas, problems, spreads = gates.time_deltas(data(base, cand, control))
    return gates.gate_b1(deltas, problems, list(notes), spreads)[0]


def test_judge():
    assert gates.judge(0.9, 0.0) == gates.PASS
    assert gates.judge(1.8, -0.9) == gates.PASS       # within 1% beyond the control
    assert gates.judge(2.0, 0.5) == gates.FAIL
    assert gates.judge(9.0, 1.5) == gates.UNSURE
    assert gates.judge(2.0, 0.0, spread=6.0) == gates.UNSURE   # inside the repetition noise
    assert gates.judge(9.0, 0.0, spread=6.0) == gates.FAIL


def test_b1():
    assert b1([row()], [row()]) == gates.PASS
    assert b1([row()], [row(read=103.0)]) == gates.FAIL
    assert b1([row()], [row(write=90.0)]) == gates.PASS
    assert b1([row()], [row()], control=[row(write=102.0)]) == gates.UNSURE
    assert b1([row()], [row(row_codec="flat")]) == gates.FAIL      # not comparable is not a pass
    assert b1([row(), row(mode="CSV")], [row()]) == gates.FAIL     # a mode is missing


def test_single_profile_is_confirmed_by_the_alignments():
    profiles = [f"p{i}" for i in range(5)]
    base = [row(p) for p in profiles]
    cand = [row(p, write=110.0 if p == "p0" else 100.0) for p in profiles]
    deltas, problems, spreads = gates.time_deltas(data(base, cand))
    assert gates.flagged_profiles(deltas, spreads) == {"p0"}

    for again, expected in ((100.0, gates.PASS), (108.0, gates.FAIL)):
        deltas, problems, spreads = gates.time_deltas(data(base, cand))
        rerun = gates.time_deltas(data(base[:1], [row("p0", write=again)]))[0]
        notes = gates.apply_alignments(deltas, [rerun] * len(gates.ALIGNMENTS))
        assert len(notes) == 1
        assert gates.gate_b1(deltas, problems, notes, spreads)[0] == expected


def test_a_profile_that_was_not_measured_again_fails():
    profiles = [f"p{i}" for i in range(5)]
    base = [row(p) for p in profiles]
    cand = [row(p, write=110.0 if p == "p0" else 100.0) for p in profiles]
    deltas, problems, spreads = gates.time_deltas(data(base, cand))
    notes = gates.apply_alignments(deltas, [{}] * len(gates.ALIGNMENTS))
    assert gates.gate_b1(deltas, problems, notes, spreads)[0] == gates.FAIL


def test_a_failed_alignment_run_fails_b1(tmp_path, monkeypatch):
    profiles = [f"p{i}" for i in range(5)]

    def fake(args, out, label, **_):
        run = data([row(p) for p in profiles],
                   [row(p, write=110.0 if p == "p0" and label == "profiles" else 100.0) for p in profiles])
        if label == "align2":
            run["failures"] = ["cand, p0, repetition 1: exit code 139"]
        (out / label).mkdir(parents=True, exist_ok=True)
        (out / label / "versions.json").write_text(json.dumps({"host": {"cpu_model": "cpu"}}), encoding="utf-8")
        return run

    (tmp_path / "base" / "include" / "bcsv").mkdir(parents=True)
    monkeypatch.setattr(gates, "run_compare", fake)
    monkeypatch.setattr(sys, "argv", ["gates.py", "--gates=B1", f"--baseline={tmp_path / 'base'}",
                                      f"--out={tmp_path / 'out'}"])
    assert gates.main() == 1
    assert "align2: cand, p0" in (tmp_path / "out" / "gates.md").read_text(encoding="utf-8")


@pytest.mark.parametrize("extra", [("--build-only",), ()])
def test_an_earlier_result_does_not_hide_a_failed_run(tmp_path, monkeypatch, extra):
    (tmp_path / "run").mkdir()
    (tmp_path / "run" / "versions.json").write_text("{}", encoding="utf-8")
    monkeypatch.setattr(subprocess, "run", lambda cmd, **_: subprocess.CompletedProcess(cmd, 1))
    args = type("Args", (), {"candidate": "WIP", "baseline": "base", "pin": "NONE", "jobs": 1,
                             "build_cache": str(tmp_path)})()
    with pytest.raises(RuntimeError):
        gates.run_compare(args, tmp_path, "run", rows=1, repetitions=1, iterations=1, extra=extra)


def test_b3():
    assert gates.gate_b3({"r": data([row()], [row()])})[0] == gates.PASS
    assert gates.gate_b3({"r": data([row()], [row(size=999)])})[0] == gates.PASS
    assert gates.gate_b3({"r": data([row()], [row(size=1004)])})[0] == gates.PASS   # the header checksum
    assert gates.gate_b3({"r": data([row()], [row(size=1005)])})[0] == gates.FAIL
    assert gates.gate_b3({"r": data([row()], [])})[0] == gates.FAIL
    assert gates.gate_b3({})[0] == gates.FAIL


def open_row(columns, read=100.0):
    """One open costs read µs: 1000 opens take read ms."""
    return row(f"open_{columns:05d}", mode="Open", read=read, num_columns=columns)


@pytest.mark.parametrize("columns", [1, 100, 65535])
def test_b4_gates_every_column_count(columns):
    def opened(read):
        return gates.gate_b4(data([open_row(columns)], [open_row(columns, read)]))[0]

    assert opened(104.0) == gates.PASS
    assert opened(120.0) == gates.FAIL


def test_b4_metadata_has_its_own_limits_and_no_part_in_b3():
    def opened(name, us, size=1000):
        run = data([row(name, mode="Open", num_columns=10)], [row(name, mode="Open", read=us, num_columns=10, size=size)])
        return run, gates.gate_b4(run)[0]

    assert opened("open_meta_1k", 114.0)[1] == gates.PASS
    assert opened("open_meta_1k", 117.0)[1] == gates.FAIL
    assert opened("open_meta_16k", 129.0)[1] == gates.PASS
    assert opened("open_meta_16k", 132.0)[1] == gates.FAIL
    many, verdict = opened("open_meta_16k_small", 900.0, size=9000)
    assert verdict == gates.PASS   # reported, not judged
    assert "info" in gates.gate_b4(many)[1][2]
    plain = data([row()], [row()])
    for name, reps in many["payloads"].items():
        plain["payloads"][name][0]["results"] += reps[0]["results"]
    assert gates.gate_b3({"r": plain})[0] == gates.PASS


def test_b4_with_a_failed_repetition_fails():
    run = data([open_row(10)], [open_row(10)])
    for name, reps in run["payloads"].items():
        reps.append({"results": [] if name == "cand" else [open_row(10)]})
    run["failures"] = ["cand, open_00010, repetition 2: exit code 1"]
    assert gates.gate_b4(run)[0] == gates.FAIL


def test_b4_allows_4_us_and_1_percent():
    assert gates.judge_open(7.0, 55.0, 0.0) == gates.PASS        # 3.9 µs more
    assert gates.judge_open(7.0, 75.0, 0.0) == gates.FAIL        # 5.3 µs more
    assert gates.judge_open(1000.0, 1.3, 0.0) == gates.PASS      # 13 µs, allowed 14
    assert gates.judge_open(1000.0, 2.0, 0.0) == gates.FAIL
    assert gates.judge_open(10000.0, 0.0, 1.5) == gates.UNSURE   # control moved by 150 µs
