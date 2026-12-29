#!/usr/bin/env python3
"""
BCSV benchmark report for one run directory, optionally compared with a baseline.

    python3 benchmark/report.py <run_dir>                            # baseline auto-discovered
    python3 benchmark/report.py <run_dir> --baseline <baseline_dir>
    python3 benchmark/report.py <run_dir> --no-baseline

Deltas are medians of per-profile ratios and are only computed between rows with the
same codec identity; see lib/compare.py.
"""

from __future__ import annotations

import argparse
import json
import sys
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.compare import (  # noqa: E402
    COMPARISON_LEGEND,
    compare,
    comparison_markdown,
    delta_cells,
    largest_changes_markdown,
    paired_delta,
    paired_speedup,
    rows_by_mode,
    summarize_modes,
)
from lib.constants import MICRO_GROUP_ORDER, TYPE_ROWS, classify_micro  # noqa: E402
from lib.discovery import (  # noqa: E402
    compatibility_warnings,
    discover_language_json,
    latest_clean_run,
    load_json_dict,
    load_macro_payloads,
)
from lib.micro import micro_named_medians  # noqa: E402
from lib.status import filter_ok_rows, payload_status_counts  # noqa: E402

LANES = (("python", "Python"), ("csharp", "C#"), ("parquet", "Parquet"))
STATIC_PAIRS = (("BCSV Static Dense", "BCSV Flexible Dense"),
                ("BCSV Static ZoH", "BCSV Flexible ZoH"),
                ("BCSV Static Delta", "BCSV Flexible Delta"))


@dataclass
class Run:
    path: Path
    platform: dict
    manifest: dict
    status: dict[str, dict]
    macro: dict[str, list[dict]]
    micro: dict[str, float]
    lanes: dict[str, list[dict]] = field(default_factory=dict)

    @property
    def label(self) -> str:
        return f"`{self.platform.get('git_label', '?')}` (run `{self.path.name}`)"


def merge_parquet_rows(macro: dict[str, list[dict]], parquet_rows: list[dict]) -> dict[str, list[dict]]:
    """Add the Parquet lane to the macro type with the same row count.

    The lane also measures the default BCSV writer. That row is only taken when the macro
    run has none, so a mode never consists of rows from two different programs.
    """
    out = {run_type: list(rows) for run_type, rows in macro.items()}
    for run_type, rows in out.items():
        wanted = TYPE_ROWS.get(run_type)
        have = set(rows_by_mode(rows))
        rows += [row for mode, workloads in rows_by_mode(parquet_rows).items() if mode not in have
                 for row in workloads.values() if wanted in (None, row.get("num_rows"))]
    return out


def load_run(run_dir: Path, lane_files: dict[str, str | None]) -> Run:
    payloads = load_macro_payloads(run_dir)
    lanes = {}
    for lane, _ in LANES:
        path = lane_files.get(lane) or discover_language_json(run_dir, lane)
        lanes[lane] = filter_ok_rows(load_json_dict(Path(path)).get("results")) if path else []
    return Run(
        path=run_dir,
        platform=load_json_dict(run_dir / "platform.json"),
        manifest=load_json_dict(run_dir / "manifest.json"),
        status={run_type: payload_status_counts(p) for run_type, p in payloads.items()},
        macro=merge_parquet_rows({t: filter_ok_rows(p["results"]) for t, p in payloads.items()},
                                 lanes["parquet"]),
        micro=micro_named_medians(load_json_dict(run_dir / "micro_results.json")),
        lanes=lanes,
    )


# ---------------------------------------------------------------------------
# Sections
# ---------------------------------------------------------------------------

def _num(value: float | None, decimals: int = 0) -> str:
    return "—" if value is None else f"{value:,.{decimals}f}"


def _krows(entry: dict, label: str) -> list[str]:
    values = [entry[f"{label}_{part}"] for part in ("median", "min", "max")]
    if values[0] is None:
        return ["—", "—"]
    median, low, high = (value / 1000 for value in values)
    return [_num(median), f"{_num(low)} … {_num(high)}"]


def host_section(run: Run) -> list[str]:
    p = run.platform
    dirty = {True: " + uncommitted changes", False: ""}.get(p.get("git_dirty"), " (tree state unknown)")
    cpus = p.get("pin_cpus")
    pin = p.get("pin", "N/A") if cpus is None else ", ".join(map(str, cpus)) or "none"
    rows = [
        ("OS", p.get("os", "N/A")),
        ("CPU", p.get("cpu_model", "N/A")),
        ("Build", p.get("build_type", "N/A")),
        ("Git", f"{p.get('git_label', 'N/A')}, HEAD {str(p.get('git_head') or 'unknown')[:12]}{dirty}"),
        ("Run types", ", ".join(p.get("run_types") or []) or "N/A"),
        ("Repetitions", p.get("repetitions", "N/A")),
        ("Pinned to CPUs", pin),
        ("Execution mode", p.get("execution_mode", "N/A")),
    ]
    return ["## Host", "", "| Property | Value |", "|----------|-------|",
            *(f"| {name} | {value} |" for name, value in rows), ""]


def run_warnings(run: Run, baseline: Run | None) -> list[str]:
    out = []
    if run.platform.get("execution_mode") == "parallel-sharded":
        out.append("Parallel campaign: every worker competed for memory bandwidth, cache and clock. "
                   "Use these timings for coverage only, not for performance statements.")
    if len(run.platform.get("pin_cpus") or []) == 1:
        out.append("Pinned to one CPU: the default writer compresses on a background thread, which "
                   "had to share that CPU with the writing thread.")
    failed = run.platform.get("failed_lanes") or {}
    out += [f"Lane `{lane}` failed: {message}" for lane, message in failed.items()]
    if baseline:
        out += compatibility_warnings(run.platform, run.manifest, baseline.platform, baseline.manifest)
    return out


def status_section(runs: list[tuple[str, Run]]) -> list[str]:
    rows = [f"| {name} | {run_type} | {c['ok']} | {c['skipped']} | {c['error']} |"
            for name, run in runs for run_type, c in run.status.items()]
    if not rows:
        return []
    out = ["## Validation", "", "| Run | Type | Ok rows | Skipped | Errors |",
           "|-----|------|--------:|--------:|-------:|", *rows, ""]
    if any(c["error"] for _, run in runs for c in run.status.values()):
        out += ["> **Errors:** rows that failed validation are missing from every table below; "
                "see `error_samples` in the result JSON.", ""]
    return out


def performance_section(run_type: str, summary: list[dict]) -> list[str]:
    out = [f"## Performance ({run_type})", "",
           "| Mode | Codec | Size vs CSV | Write (krows/s) | profiles | repeats | "
           "Read (krows/s) | profiles | repeats |",
           "|------|-------|------------:|----------------:|---------:|--------:|"
           "---------------:|---------:|--------:|"]
    for entry in summary:
        cells = []
        for label in ("write", "read"):
            spread = entry[f"{label}_repeat_spread_pct"]
            cells += _krows(entry, label) + ["—" if spread is None else f"±{spread / 2:.1f}%"]
        out.append(f"| {entry['mode']} | {entry['identity']} | {_num(entry['ratio_median'], 3)} | "
                   + " | ".join(cells) + " |")
    return out + ["", "Full files, all columns; median over the profiles. *profiles* is the range over the "
                  "different profiles, *repeats* half the range over repeated runs of the same profile "
                  "(— for a single repetition).", ""]


def scenario_section(rows: list[dict], modes: list[str]) -> list[str]:
    scenarios = sorted({str(r.get("scenario_id", "baseline")) for r in rows} - {"baseline"})
    if not scenarios:
        return []
    out = ["### Read scenarios", "",
           "Speed of a selective read relative to reading the whole file (median of per-profile ratios).", "",
           "| Mode | " + " | ".join(scenarios) + " |", "|------|" + "--:|" * len(scenarios)]
    for mode in modes:
        ratios = [paired_speedup(rows, mode, mode, s, reference_scenario="baseline") for s in scenarios]
        out.append(f"| {mode} | " + " | ".join(
            f"{r['read']:.2f}×" if r and r["read"] else "—" for r in ratios) + " |")
    return out + [""]


def static_section(rows: list[dict]) -> list[str]:
    table = []
    for static, flexible in STATIC_PAIRS:
        ratio = paired_speedup(rows, static, flexible)
        if ratio:
            table.append(f"| {static} | {flexible} | {ratio['profiles']} | "
                         f"{_num(ratio['write'], 2)}× | {_num(ratio['read'], 2)}× |")
    if not table:
        return []
    return ["### Static versus flexible layout", "",
            "Median of per-profile ratios on identical rows; above 1 the static layout is faster.", "",
            "| Static | Flexible | n | Write | Read |", "|--------|----------|--:|------:|-----:|", *table, ""]


def micro_sections(run: Run, baseline: Run | None, no_baseline_text: str) -> list[str]:
    if not run.micro:
        return []
    out = ["## Micro benchmarks", "", "| Operation | ns |", "|-----------|---:|",
           *(f"| {name} | {value:.2f} |" for name, value in run.micro.items()), "",
           "### Micro comparison", ""]
    if baseline is None:
        return out + [no_baseline_text, ""]
    common = [name for name in run.micro if name in baseline.micro and baseline.micro[name] > 0]
    if not common:
        return out + [f"Baseline {baseline.label} has no common micro benchmarks.", ""]
    out += ["Median over the operations of a group of the per-operation change; positive = slower.", "",
            "| Group | n | Δ | operations |", "|-------|--:|--:|-----------:|"]
    for group in MICRO_GROUP_ORDER:
        delta = paired_delta([(0, n, baseline.micro[n], run.micro[n]) for n in common
                              if classify_micro(n) == group])
        if delta:
            cells = delta_cells(delta)
            out.append(f"| {group} | {len(delta.per_workload)} | {cells[0]} | {cells[2]} |")
    out += ["", "| Operation | Baseline (ns) | Current (ns) | Δ |", "|-----------|---:|---:|--:|"]
    out += [f"| {n} | {baseline.micro[n]:.2f} | {run.micro[n]:.2f} | "
            f"{(run.micro[n] / baseline.micro[n] - 1) * 100:+.1f}% |" for n in common]
    return out + [""]


def lane_section(title: str, rows: list[dict], baseline_rows: list[dict]) -> list[str]:
    summary = summarize_modes(rows)
    if not summary:
        return []
    out = [f"## {title} lane", "", "| Mode | n | Write (krows/s) | profiles | Read (krows/s) | profiles |",
           "|------|--:|--:|--:|--:|--:|"]
    out += [f"| {e['mode']} | {e['profiles']} | " + " | ".join(_krows(e, "write") + _krows(e, "read")) + " |"
            for e in summary] + [""]
    if baseline_rows:
        # The language programs do not record what they measured, so this cannot be checked.
        unchecked = any(r["identity"] == "not recorded" for r in summary)
        out += [f"### {title} comparison", ""]
        if unchecked:
            out += ["This lane records no codec identity: that both sides used the same codec is not checked.", ""]
        out += comparison_markdown(compare([baseline_rows], [rows], require_identity=not unchecked))
    return out


def detail_section(run_type: str, rows: list[dict]) -> list[str]:
    out = [f"## Detail ({run_type})", "",
           "| Dataset | Scenario | Mode | Write (ms) | Read (ms) | Size (KB) |",
           "|---------|----------|------|-----------:|----------:|----------:|"]
    for row in rows:
        out.append(f"| {row.get('dataset', '?')} | {row.get('scenario_id', 'baseline')} | {row.get('mode', '?')} | "
                   f"{_num(row.get('write_time_ms'), 2)} | {_num(row.get('read_time_ms'), 2)} | "
                   f"{_num((row.get('file_size') or 0) / 1024, 1)} |")
    return out + [""]


def build_report(run: Run, baseline: Run | None, no_baseline_text: str, detail: bool) -> tuple[str, dict]:
    lines = ["# BCSV Benchmark Report", "", f"Generated: {datetime.now():%Y-%m-%d %H:%M:%S}", ""]
    lines += host_section(run)
    warnings = run_warnings(run, baseline)
    if warnings:
        lines += ["## Warnings", "", *(f"- {w}" for w in warnings), ""]
    lines += status_section([("this run", run)] + ([("baseline", baseline)] if baseline else []))

    condensed = {}
    for run_type, rows in run.macro.items():
        if not rows:
            continue
        summary = condensed[run_type] = summarize_modes(rows)
        lines += performance_section(run_type, summary)
        lines += scenario_section(rows, [e["mode"] for e in summary])
        lines += static_section(rows)
        lines += [f"### Comparison with the baseline ({run_type})", ""]
        base_rows = baseline.macro.get(run_type, []) if baseline else []
        if baseline is None:
            lines += [no_baseline_text, ""]
        elif not base_rows:
            lines += [f"Baseline {baseline.label} has no {run_type} data.", ""]
        else:
            results = compare([base_rows], [rows])
            lines += [f"Baseline: {baseline.label}", ""] + comparison_markdown(results)
            if any(r.deltas for r in results):
                lines += [COMPARISON_LEGEND, "",
                          "This compares two runs measured at different times; confirm a change with "
                          "`compare_versions.py` or `run.py interleaved` before acting on it.", ""]
                lines += largest_changes_markdown(results)

    lines += micro_sections(run, baseline, no_baseline_text)
    for lane, title in LANES:
        lines += lane_section(title, run.lanes[lane], baseline.lanes[lane] if baseline else [])
    if detail:
        for run_type, rows in run.macro.items():
            lines += detail_section(run_type, rows)
    return "\n".join(lines) + "\n", condensed


def main() -> int:
    parser = argparse.ArgumentParser(description="BCSV benchmark reporting tool")
    parser.add_argument("run_dir", help="Run directory containing platform.json/macro_results.json")
    parser.add_argument("--baseline", default=None, help="Baseline run directory (default: auto-discover)")
    parser.add_argument("--no-baseline", action="store_true", help="Do not compare with a baseline")
    parser.add_argument("--summary-only", action="store_true", help="Omit the per-row detail tables")
    for prefix in ("", "baseline-"):
        for lane, title in LANES:
            parser.add_argument(f"--{prefix}{lane}-json", default=None,
                                help=f"{title} lane results of the {'baseline' if prefix else 'run'} "
                                     "(default: found in its directory)")
    args = parser.parse_args()

    run_dir = Path(args.run_dir)
    if not run_dir.is_dir():
        print(f"ERROR: run directory not found: {run_dir}", file=sys.stderr)
        return 2
    if args.baseline and args.no_baseline:
        parser.error("--baseline and --no-baseline exclude each other")

    baseline_dir = None
    no_baseline_text = "Comparison disabled (`--no-baseline`)."
    if args.baseline:
        baseline_dir = Path(args.baseline)
        if not baseline_dir.is_dir():
            print(f"ERROR: baseline directory not found: {baseline_dir}", file=sys.stderr)
            return 2
    elif not args.no_baseline:
        baseline_dir, notes = latest_clean_run(run_dir)
        no_baseline_text = "No compatible clean baseline found" + (f" ({'; '.join(notes)})." if notes else ".")

    def lanes(prefix: str) -> dict[str, str | None]:
        return {lane: getattr(args, f"{prefix}{lane}_json") for lane, _ in LANES}

    run = load_run(run_dir, lanes(""))
    baseline = load_run(baseline_dir, lanes("baseline_")) if baseline_dir else None
    text, condensed = build_report(run, baseline, no_baseline_text, detail=not args.summary_only)

    label = str(run.platform.get("git_label", "wip")).lower().replace("/", "_")
    report_path = run_dir / f"report_{label}_{datetime.now():%Y%m%d_%H%M%S}.md"
    report_path.write_text(text, encoding="utf-8")
    (run_dir / "report.md").write_text(text, encoding="utf-8")          # stable name for tooling
    if condensed:
        (run_dir / "condensed_metrics.json").write_text(json.dumps({"rows_by_type": condensed}, indent=2), encoding="utf-8")
    print(f"Report written: {report_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
