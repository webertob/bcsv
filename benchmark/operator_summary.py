"""Terminal summary printed at the end of a benchmark run."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.compare import rows_by_mode, summarize_modes  # noqa: E402
from lib.discovery import load_json_dict  # noqa: E402
from lib.micro import micro_named_medians  # noqa: E402
from lib.status import payload_status_counts  # noqa: E402


def _cell(value: float | None, width: int, decimals: int = 0) -> str:
    return f"{'-' if value is None else format(value, f',.{decimals}f'):>{width}}"


def print_operator_summary(out_dir: Path, macro_payloads: dict[str, dict], *, detail: bool = False) -> None:
    print("\nOperator Summary")
    for run_type, payload in macro_payloads.items():
        rows = payload.get("results", [])
        counts = payload_status_counts(payload)
        print(f"  {run_type}: ok={counts['ok']} skipped={counts['skipped']} errors={counts['error']} "
              "(median over profiles)")
        print(f"    {'Mode':<21}{'Size/CSV':>9}{'Write rows/s':>15}{'Read rows/s':>15}{'Profiles':>10}")
        for e in summarize_modes(rows):
            print(f"    {e['mode']:<21}{_cell(e['ratio_median'], 9, 3)}{_cell(e['write_median'], 15)}"
                  f"{_cell(e['read_median'], 15)}{e['profiles']:>10}")
        if detail:
            for mode, workloads in rows_by_mode(rows).items():
                print(f"\n    {mode}")
                for (dataset, scenario, _), row in sorted(workloads.items()):
                    if scenario == "baseline":
                        print(f"      {dataset:<40}{_cell(row.get('write_rows_per_sec'), 15)}"
                              f"{_cell(row.get('read_rows_per_sec'), 15)}")
        print()

    micro = micro_named_medians(load_json_dict(out_dir / "micro_results.json"))
    if micro:
        print("  MICRO (ns):")
        for name, value in micro.items():
            print(f"    {name:<34}{value:>10.1f}")
    for name in ("report.md", "condensed_metrics.json"):
        if (out_dir / name).exists():
            print(f"  {out_dir / name}")
