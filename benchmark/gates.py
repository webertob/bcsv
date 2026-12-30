#!/usr/bin/env python3
"""
Release gates B1, B3 and B4: the working tree against the frozen 1.5.26 baseline.

    python3 benchmark/gates.py --build-only    # compile first (minutes)
    python3 benchmark/gates.py                 # measure, on an otherwise idle machine

On the development host both go through tmp/run-limited.sh (PLAN.md §2), `build` for the first
line and `bench` for the second, so that the machine is only reserved while measuring.

compare_versions.py builds and measures; this script only chooses its runs and judges its
versions.json. Each gate prints PASS, FAIL or INCONCLUSIVE with the numbers.

  B1  time per mode: median over the 15 profiles at most 1% above the baseline, beyond the
      control (the baseline measured twice). A profile above +5% beyond its control is measured
      again with three code alignments; the average counts and must not exceed that limit. A
      control above 1% makes the figure inconclusive: repeat the run. So does a slowdown that
      is not larger than the range of the median over the repetitions.
  B3  file size: no file of any profile and mode (time series, volatile, wide_idle,
      strings_mixed, header-only) is more than 4 bytes larger than with the baseline: the
      header of 1.6 ends with a checksum.
  B4  time of Reader::open() for every column count: at most 4 µs + 1% above the baseline,
      beyond the control (1.6 verifies the whole footer in open()). Metadata may add 10 µs for
      1 KiB and 25 µs for 16 KiB in few pairs. 16 KiB in 512 pairs are only reported: the
      time goes by the number of pairs.

Exit code: 0 all pass, 1 a gate failed, 2 the measurement itself did not work,
3 nothing failed but something is inconclusive.
"""

from __future__ import annotations

import argparse
import json
import socket
import statistics
import subprocess
import sys
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.aggregation import write_json  # noqa: E402
from lib.compare import compare, rows_by_mode  # noqa: E402
from lib.discovery import project_root  # noqa: E402

ROOT = project_root()
COMPARE = Path(__file__).resolve().parent / "compare_versions.py"

PASS, FAIL, UNSURE, INFO = "PASS", "FAIL", "INCONCLUSIVE", "info"
TOLERANCE = 1.0          # %, B1 and B4, beyond the control
CONTROL_LIMIT = 1.0      # %, a larger control means the run says nothing
PROFILE_LIMIT = 5.0      # %, above this a profile is measured again (B1)
OPEN_ALLOWANCE_US = 4.0  # µs on top of TOLERANCE, B4: open() verifies the whole footer
ALIGNMENTS = tuple(f"-falign-functions={n} -falign-loops={n}" for n in (16, 32, 64))
DATA_WORKLOADS = ("wide_idle", "strings_mixed")
HEADER_CHECKSUM = 4      # bytes, B3
# Workload: what it has in the header, µs on top of OPEN_ALLOWANCE_US (None: no limit). The baseline has no metadata.
METADATA_WORKLOADS = {"open_meta_1k": ("1 KiB in 32 pairs", 10.0),
                      "open_meta_16k": ("16 KiB in 16 pairs", 25.0),
                      "open_meta_16k_small": ("16 KiB in 512 pairs", None)}
OPEN_WORKLOADS = (*(f"open_{n:05d}" for n in (1, 10, 100, 1000, 10000, 65535)), *METADATA_WORKLOADS)


def worst(verdicts) -> str:
    seen = set(verdicts)
    return FAIL if FAIL in seen else UNSURE if UNSURE in seen else PASS


def judge(delta: float, control: float, spread: float = 0.0) -> str:
    """spread: range of delta over the repetitions; a slowdown inside it is not a result."""
    if abs(control) > CONTROL_LIMIT:
        return UNSURE
    if delta - abs(control) <= TOLERANCE:
        return PASS
    return FAIL if delta > spread else UNSURE


def judge_open(baseline_us: float, delta: float, control: float, spread: float = 0.0, metadata_us: float = 0.0) -> str:
    """As judge(), with OPEN_ALLOWANCE_US: a control only blurs the result when it moved by more."""
    noise_us = abs(control) / 100 * baseline_us
    if abs(control) > CONTROL_LIMIT and noise_us > OPEN_ALLOWANCE_US:
        return UNSURE
    if delta / 100 * baseline_us - noise_us <= OPEN_ALLOWANCE_US + metadata_us + TOLERANCE / 100 * baseline_us:
        return PASS
    return FAIL if delta > spread else UNSURE


# ---------------------------------------------------------------------------
# Evaluation of versions.json
# ---------------------------------------------------------------------------

def split(data: dict) -> tuple[list, list, list | None]:
    """Rows per repetition of baseline, candidate and control (None without one)."""
    names = [n for n in data["versions"] if n != "control"]
    rows = {n: [p["results"] for p in reps] for n, reps in data["payloads"].items()}
    return rows[names[0]], rows[names[1]], rows.get("control")


def time_deltas(data: dict) -> tuple[dict, list[str], dict]:
    """{(mode, metric): {workload: [delta %, control %]}}, why something could not be compared,
    and {(mode, metric): range of the median delta over the repetitions}."""
    base, cand, control = split(data)
    if control is None:
        raise ValueError("a timing run needs the control")
    problems = list(data.get("failures", []))
    results = {r.mode: r for r in compare(base, cand)}
    controls = {r.mode: r for r in compare(base, control)}
    problems += [f"{m}: not measured for the candidate" for m in rows_by_mode(base[0]) if m not in results]
    out, spreads = {}, {}
    for mode, result in results.items():
        if result.problem:
            problems.append(f"{mode}: not comparable ({result.problem})")
            continue
        for metric in ("write", "read"):
            if metric not in result.deltas or mode not in controls or metric not in controls[mode].deltas:
                problems.append(f"{mode}: no {metric} times")
                continue
            noise = controls[mode].deltas[metric].per_workload
            out[mode, metric] = {key: [value, noise.get(key, 0.0)]
                                 for key, value in result.deltas[metric].per_workload.items()}
            spreads[mode, metric] = result.deltas[metric].noise or 0.0
    return out, problems, spreads


def flagged_profiles(deltas: dict, spreads: dict) -> set[str]:
    """Profiles of B1 to measure again; a mode whose median already fails needs no second look."""
    flagged = set()
    for cell, cells in deltas.items():
        if judge(*medians(cells), spreads.get(cell, 0.0)) == FAIL:
            continue
        flagged |= {key[0] for key, (value, noise) in cells.items() if value - abs(noise) > PROFILE_LIMIT}
    return flagged


def medians(cells: dict) -> tuple[float, float]:
    return (statistics.median(v for v, _ in cells.values()),
            statistics.median(n for _, n in cells.values()))


def apply_alignments(deltas: dict, reruns: list[dict]) -> list[str]:
    """Replace every re-measured profile above the limit by its average over the alignments."""
    notes = []
    for (mode, metric), cells in deltas.items():
        for key, (value, noise) in list(cells.items()):
            if value - abs(noise) <= PROFILE_LIMIT:
                continue
            again = [r[mode, metric][key] for r in reruns if key in r.get((mode, metric), {})]
            if len(again) != len(ALIGNMENTS):
                continue
            cells[key] = [statistics.mean(v for v, _ in again), statistics.mean(n for _, n in again)]
            notes.append(f"{key[0]}, {mode}, {metric}: {value:+.1f}% → {cells[key][0]:+.1f}% "
                         f"(average of {len(again)} alignments)")
    return notes


def gate_b1(deltas: dict, problems: list[str], notes: list[str], spreads: dict) -> tuple[str, list[str]]:
    lines = ["| Mode | Metric | Δ median | control | spread | worst profile | verdict |",
             "|------|--------|---------:|--------:|-------:|---------------|---------|"]
    verdicts = [FAIL] if problems or not deltas else []
    for (mode, metric), cells in deltas.items():
        delta, noise = medians(cells)
        key, (value, key_noise) = max(cells.items(), key=lambda kv: kv[1][0] - abs(kv[1][1]))
        spread = spreads.get((mode, metric), 0.0)
        verdict = judge(delta, noise, spread)
        # Still above the limit after apply_alignments(): confirmed, or not measured again.
        if value - abs(key_noise) > PROFILE_LIMIT:
            verdict = FAIL
        verdicts.append(verdict)
        lines.append(f"| {mode} | {metric} | {delta:+.1f}% | {noise:+.1f}% | {spread:.1f} | {key[0]} {value:+.1f}% | {verdict} |")
    for title, items in (("Not comparable or not measured", problems), ("Measured again", notes)):
        if items:
            lines += ["", f"{title}:", *(f"- {i}" for i in items)]
    return worst(verdicts), lines


def gate_b3(runs: dict[str, dict]) -> tuple[str, list[str]]:
    """runs: {label: versions.json}; sizes are exact, so the first repetition is enough."""
    larger, problems, lines = [], [], ["| Run | files | larger | smaller | total bytes Δ |",
                                        "|-----|------:|-------:|--------:|--------------:|"]
    for label, data in runs.items():
        base, cand, _ = split(data)
        problems += [f"{label}: {f}" for f in data.get("failures", [])]
        candidate = rows_by_mode(cand[0])
        count = up = down = old = new = 0
        for mode, workloads in rows_by_mode(base[0]).items():
            for key, row in workloads.items():
                if key[0] in METADATA_WORKLOADS:
                    continue
                other = candidate.get(mode, {}).get(key)
                if other is None or not other.get("file_size"):
                    problems.append(f"{label}: {key[0]}, {mode}: no candidate file")
                    continue
                count += 1
                old += row["file_size"]
                new += other["file_size"]
                down += other["file_size"] < row["file_size"]
                if other["file_size"] > row["file_size"] + HEADER_CHECKSUM:
                    up += 1
                    larger.append(f"{label}: {key[0]}, {mode}: {row['file_size']:,} → {other['file_size']:,} bytes")
        if not count:
            problems.append(f"{label}: nothing measured")
        total = f"{(new / old - 1) * 100:+.3f}%" if old else "—"
        lines.append(f"| {label} | {count} | {up} | {down} | {total} |")
    for title, items in (("Larger files", larger), ("Missing", problems)):
        if items:
            lines += ["", f"{title} ({len(items)}):", *(f"- {i}" for i in items[:20])]
    return (FAIL if larger or problems or not runs else PASS), lines


def gate_b4(data: dict) -> tuple[str, list[str]]:
    base, cand, _ = split(data)
    deltas, problems, _ = time_deltas(data)
    cells = deltas.get(("Open", "read"), {})
    lines = ["| Columns | metadata | baseline µs/open | candidate µs/open | Δ | control | spread | verdict |",
             "|--------:|----------|-----------------:|------------------:|--:|--------:|-------:|---------|"]
    verdicts = [FAIL] if problems or not cells else []

    def microseconds(rows, name):
        return [r["read_time_ms"] / r["num_rows"] * 1000 for r in rows if r["dataset"] == name]

    for key in sorted(cells):
        delta, noise = cells[key]
        befores = [microseconds(rep, key[0]) for rep in base]   # empty where a repetition failed
        afters = [microseconds(rep, key[0]) for rep in cand]
        old = statistics.median(v for values in befores for v in values)
        new = statistics.median(v for values in afters for v in values)
        columns = next(r["num_columns"] for rep in base for r in rep if r["dataset"] == key[0])
        each = [(a[0] / b[0] - 1) * 100 for b, a in zip(befores, afters) if a and b]
        spread = max(each) - min(each)
        metadata, allowed = METADATA_WORKLOADS.get(key[0], ("", 0.0))
        verdict = INFO if allowed is None else judge_open(old, delta, noise, spread, allowed)
        if verdict != INFO:
            verdicts.append(verdict)
        lines.append(f"| {columns:,} | {metadata} | {old:,.1f} | {new:,.1f} | {delta:+.1f}% | {noise:+.1f}% | {spread:.1f} | {verdict} |")
    if problems:
        lines += ["", *(f"- {p}" for p in problems)]
    return worst(verdicts), lines


# ---------------------------------------------------------------------------
# Running compare_versions.py
# ---------------------------------------------------------------------------

def main_checkout() -> Path:
    """The checkout that owns .git; worktrees share its tmp/ directory."""
    common = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                            cwd=ROOT, capture_output=True, text=True)
    return Path(common.stdout.strip()).parent if common.returncode == 0 else ROOT


def run_compare(args, out: Path, label: str, *, profiles: str = "", rows: int, repetitions: int,
                iterations: int, extra: tuple[str, ...] = ()) -> dict:
    candidate = args.candidate
    if candidate != "WIP" and Path(candidate).is_dir():
        candidate = f"cand={Path(candidate).resolve()}"
    target = out / label
    cmd = [sys.executable, str(COMPARE), f"base={args.baseline}", candidate, f"--rows={rows}",
           f"--repetitions={repetitions}", f"--iterations={iterations}", f"--pin={args.pin}",
           f"--jobs={args.jobs}", f"--build-cache={args.build_cache}", f"--out={target}",
           f"--profiles={profiles}", *extra]
    print(f"\n=== {label}: {' '.join(cmd[2:])}", flush=True)
    (target / "versions.json").unlink(missing_ok=True)   # of an earlier run into the same --out
    with (out / f"{label}.log").open("w", encoding="utf-8") as log:
        result = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT)
    build_only = "--build-only" in extra
    if build_only and result.returncode == 0:
        return {}
    # 1 = some measurement failed; versions.json then lists it
    if build_only or result.returncode not in (0, 1) or not (target / "versions.json").is_file():
        tail = (out / f"{label}.log").read_text(encoding="utf-8")[-2000:]
        raise RuntimeError(f"compare_versions.py failed ({label}, exit code {result.returncode}):\n{tail}")
    return json.loads((target / "versions.json").read_text(encoding="utf-8"))


def main() -> int:
    main_tree = main_checkout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline", default=str(main_tree / "tmp" / "wt" / "baseline"), help="tree of 1.5.26")
    parser.add_argument("--candidate", default="WIP", help="WIP (default), a tree or a git ref")
    parser.add_argument("--gates", default="B1,B3,B4")
    parser.add_argument("--rows", type=int, default=100_000, help="rows of the 15 profiles")
    parser.add_argument("--workload-rows", type=int, default=20_000, help="rows of wide_idle and strings_mixed")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--open-repetitions", type=int, default=9)
    parser.add_argument("--iterations", type=int, default=2)
    parser.add_argument("--profiles", default="", help="subset of the 15 profiles (not a gate result then)")
    parser.add_argument("--storage", default="all", choices=("all", "flexible", "static"))
    parser.add_argument("--pin", default="AUTO")
    parser.add_argument("-j", "--jobs", type=int, default=4)
    parser.add_argument("--build-only", action="store_true",
                        help="compile everything a run can need (including the alignments) and stop")
    parser.add_argument("--build-cache", default=str(main_tree / "tmp" / "bench-cache"))
    parser.add_argument("--out", default=None, help="default: benchmark/results/<host>/gates/<time>")
    args = parser.parse_args()
    gates = {g.strip().upper() for g in args.gates.split(",") if g.strip()}
    if not gates or gates - {"B1", "B3", "B4"}:
        parser.error("--gates takes B1, B3, B4")
    if not (Path(args.baseline) / "include" / "bcsv").is_dir():
        parser.error(f"no baseline tree at {args.baseline}")

    out = Path(args.out) if args.out else (ROOT / "benchmark" / "results" / socket.gethostname() /
                                           "gates" / f"{datetime.now():%Y%m%d_%H%M%S}")
    out = out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    gate_program = "--program=bench_gate_workloads"
    storage = f"--storage={args.storage}"
    # The gate workloads have no static layout.
    workload_storage = "--storage=flexible" if args.storage == "static" else storage
    report: list[tuple[str, str, list[str]]] = []
    try:
        if args.build_only:
            builds = [("build_macro", ()), ("build_workloads", (gate_program,))]
            if "B1" in gates:
                builds += [(f"build_align{i}", (f"--cxxflags={flags}",)) for i, flags in enumerate(ALIGNMENTS, 1)]
            for label, extra in builds:
                run_compare(args, out, label, rows=1, repetitions=1, iterations=1,
                            extra=(*extra, "--build-only"))
            return 0
        runs: dict[str, dict] = {}
        # Without B1 only the sizes are needed: one pass, no control.
        timing = "B1" in gates
        quick = () if timing else ("--no-control",)
        reps, its = (args.repetitions, args.iterations) if timing else (1, 1)
        if gates & {"B1", "B3"}:
            runs["profiles"] = run_compare(args, out, "profiles", profiles=args.profiles, rows=args.rows,
                                           repetitions=reps, iterations=its, extra=(storage, *quick))
            runs["workloads"] = run_compare(args, out, "workloads", profiles=",".join(DATA_WORKLOADS),
                                            rows=args.workload_rows, repetitions=reps, iterations=its,
                                            extra=(workload_storage, gate_program, *quick))
        if "B1" in gates:
            deltas, problems, spreads = time_deltas(runs["profiles"])
            flagged = flagged_profiles(deltas, spreads)
            notes = []
            if flagged:
                reruns = []
                for i, flags in enumerate(ALIGNMENTS, 1):
                    again, failed, _ = time_deltas(run_compare(
                        args, out, f"align{i}", profiles=",".join(sorted(flagged)), rows=args.rows,
                        repetitions=args.repetitions, iterations=args.iterations,
                        extra=(storage, f"--cxxflags={flags}")))
                    reruns.append(again)
                    problems += [f"align{i}: {p}" for p in failed]
                notes = apply_alignments(deltas, reruns)
            verdict, lines = gate_b1(deltas, problems, notes, spreads)
            extra, extra_problems, _ = time_deltas(runs["workloads"])
            lines += ["", "New workloads (information, not part of the gate):", "",
                      "| Workload | Mode | Write Δ | control | Read Δ | control |", "|---|---|--:|--:|--:|--:|"]
            for (mode, metric), cells in extra.items():
                if metric != "write":
                    continue
                for key, (w, wn) in cells.items():
                    r, rn = extra.get((mode, "read"), {}).get(key, (float("nan"), float("nan")))
                    lines.append(f"| {key[0]} | {mode} | {w:+.1f}% | {wn:+.1f}% | {r:+.1f}% | {rn:+.1f}% |")
            lines += [f"- {p}" for p in extra_problems]
            if extra_problems:
                verdict = FAIL
            report.append(("B1", verdict, lines))
        if gates & {"B3", "B4"}:
            open_reps = args.open_repetitions if "B4" in gates else 1
            opened = run_compare(args, out, "open", profiles=",".join(OPEN_WORKLOADS), rows=1,
                                 repetitions=open_reps, iterations=args.iterations if "B4" in gates else 1,
                                 extra=(gate_program, *(() if "B4" in gates else ("--no-control",))))
        if "B3" in gates:
            # Volatile data: one pass is enough for sizes.
            for label, profiles, rows, extra in (("volatile", args.profiles, args.rows, (storage,)),
                                                 ("volatile_workloads", ",".join(DATA_WORKLOADS),
                                                  args.workload_rows, (workload_storage, gate_program))):
                runs[label] = run_compare(args, out, label, profiles=profiles, rows=min(rows, 16384),
                                          repetitions=1, iterations=1,
                                          extra=("--data=volatile", "--no-control", *extra))
            report.append(("B3", *gate_b3({**runs, "header_only": opened})))
        if "B4" in gates:
            report.append(("B4", *gate_b4(opened)))
    except (RuntimeError, ValueError, KeyError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    host = json.loads(next(out.glob("*/versions.json")).read_text(encoding="utf-8"))["host"]
    overall = worst(v for _, v, _ in report)
    summary = [f"{name}  {verdict}" for name, verdict, _ in report]
    text = ["# Release gates", "", f"Baseline `{args.baseline}`, candidate `{args.candidate}`, "
            f"{host['cpu_model']}, pin {args.pin}.",
            f"{args.rows:,} rows, {args.repetitions} repetitions, {args.iterations} passes."
            + (f" **Partial run** (profiles: {args.profiles}; storage: {args.storage})."
               if args.profiles or args.storage != "all" else ""), ""]
    for name, verdict, lines in report:
        text += [f"## {name}: {verdict}", "", *lines, ""]
    text += ["## Result", "", "```", *summary, f"overall  {overall}", "```"]
    (out / "gates.md").write_text("\n".join(text) + "\n", encoding="utf-8")
    write_json(out / "gates.json", {"overall": overall, "gates": {n: v for n, v, _ in report},
                                    "args": vars(args)})
    print("\n" + "\n".join(text) + f"\n\nWritten: {out / 'gates.md'}")
    return {PASS: 0, FAIL: 1, UNSURE: 3}[overall]


if __name__ == "__main__":
    sys.exit(main())
