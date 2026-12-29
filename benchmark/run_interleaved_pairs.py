#!/usr/bin/env python3
"""
Run two sets of benchmark binaries head to head in alternating order (AB, BA, AB, ...).

Only one process runs at a time. Writes <results-root>/<label>/pairNN/ directories for
interleaved_compare.py. Both sides must be built from the same benchmark sources, or the
comparison is refused; to compare library versions use compare_versions.py instead.
"""

from __future__ import annotations

import argparse
import shutil
import socket
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.constants import TYPE_ROWS  # noqa: E402
from lib.discovery import project_root  # noqa: E402
from lib.runner import parse_pin, parse_types, run_macro, run_micro, write_platform_json  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description="Run alternating head-to-head benchmark pairs")
    parser.add_argument("--baseline-bin", required=True, help="Directory with the baseline bench executables")
    parser.add_argument("--candidate-bin", required=True, help="Directory with the candidate bench executables")
    parser.add_argument("--baseline-label", required=True, help="Baseline label (e.g. git-46662e9-clean)")
    parser.add_argument("--candidate-label", default="WIP", help="Candidate label (default: WIP)")
    parser.add_argument("--types", default="MICRO,MACRO-SMALL", help="Comma-separated types")
    parser.add_argument("--repetitions", type=int, default=5, help="Number of pairs (default: 5)")
    parser.add_argument("--results-root", default=None,
                        help="Result root (default: benchmark/results/<host>/interleaved_h2h)")
    parser.add_argument("--build-type", default="Release", help="Recorded in the result files")
    parser.add_argument("--baseline-compression", type=int, default=None, help="--compression for the baseline")
    parser.add_argument("--candidate-compression", type=int, default=None, help="--compression for the candidate")
    parser.add_argument("--pin", default="AUTO", help="AUTO (two physical cores), NONE or CPU<id>[,<id>...]")
    parser.add_argument("--order", choices=("alternate", "ab", "ba"), default="alternate")
    parser.add_argument("--timeout", type=int, default=3600, help="Per-process timeout in seconds")
    args = parser.parse_args()

    try:
        cpus = parse_pin(args.pin)
        run_types = parse_types(args.types)
    except ValueError as exc:
        parser.error(str(exc))
    if args.repetitions < 1:
        parser.error("--repetitions must be >= 1")
    if args.baseline_label == args.candidate_label:
        parser.error("--baseline-label and --candidate-label must differ")

    repo = project_root()
    root = Path(args.results_root or repo / "benchmark" / "results" / socket.gethostname() / "interleaved_h2h")
    root = root if root.is_absolute() else repo / root
    sides = []
    for label, bin_dir, compression in (
            (args.baseline_label, args.baseline_bin, args.baseline_compression),
            (args.candidate_label, args.candidate_bin, args.candidate_compression)):
        bin_path = Path(bin_dir) if Path(bin_dir).is_absolute() else repo / bin_dir
        needed = {"bench_micro_types" if t == "MICRO" else "bench_macro_datasets" for t in run_types}
        for name in sorted(needed):
            if not (bin_path / name).is_file():
                parser.error(f"executable not found: {bin_path / name}")
        sides.append((label, bin_path, compression))

    # Only this label pair is replaced, never other campaigns below the root.
    for label, _, _ in sides:
        shutil.rmtree(root / label, ignore_errors=True)
        (root / label).mkdir(parents=True)
        write_platform_json(root / label, git_label=label, run_types=run_types, build_type=args.build_type,
                            repetitions=args.repetitions, pin=args.pin, pin_cpus=cpus,
                            execution_mode="interleaved")

    print(f"{args.baseline_label} vs {args.candidate_label}: {', '.join(run_types)}, "
          f"{args.repetitions} pairs, order={args.order}, CPUs={cpus or 'not pinned'}")
    failures = 0
    for rep in range(args.repetitions):
        for type_index, run_type in enumerate(run_types):
            swap = args.order == "ba" or (args.order == "alternate" and (rep + type_index) % 2 == 1)
            for label, bin_path, compression in (reversed(sides) if swap else sides):
                out_dir = root / label / f"pair{rep + 1:02d}"
                out_dir.mkdir(exist_ok=True)
                print(f"  pair {rep + 1}/{args.repetitions} {run_type} {label}", flush=True)
                try:
                    if run_type == "MICRO":
                        run_micro(bin_path / "bench_micro_types", out_dir, cpus, timeout=args.timeout)
                    else:
                        payload = run_macro(bin_path / "bench_macro_datasets", out_dir, run_type,
                                            TYPE_ROWS[run_type], args.build_type, cpus,
                                            timeout=args.timeout, compression=compression)
                        failures += payload["error_count"]
                except (RuntimeError, OSError, subprocess.TimeoutExpired) as exc:
                    print(f"ERROR: {label} {run_type} pair {rep + 1}: {exc}", file=sys.stderr)
                    failures += 1

    print(f"Results: {root / args.baseline_label} and {root / args.candidate_label}")
    if failures:
        print(f"ERROR: {failures} failed process(es) or error row(s).", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
