#!/usr/bin/env python3
"""
Compare the pair directories written by run_interleaved_pairs.py.

    python3 benchmark/interleaved_compare.py \
        --baseline-root  benchmark/results/<host>/interleaved_h2h/<baseline label> \
        --candidate-root benchmark/results/<host>/interleaved_h2h/<candidate label>

Pair i of the baseline is compared with pair i of the candidate, profile by profile.
Modes with different or unrecorded codec identities are refused. Exits nonzero when a pair
is missing, a result contains error rows, or nothing could be compared.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.compare import (  # noqa: E402
    COMPARISON_LEGEND,
    compare,
    comparison_markdown,
    delta_cells,
    largest_changes_markdown,
    paired_delta,
)
from lib.constants import MACRO_FILE_STEMS, MICRO_GROUP_ORDER, classify_micro  # noqa: E402
from lib.discovery import load_json_dict  # noqa: E402
from lib.micro import micro_named_medians  # noqa: E402
from lib.status import payload_status_counts  # noqa: E402


def micro_markdown(baseline: list[dict], candidate: list[dict]) -> list[str]:
    pairs = []
    for rep, (b, c) in enumerate(zip(map(micro_named_medians, baseline), map(micro_named_medians, candidate))):
        pairs += [(rep, name, b[name], c[name]) for name in c if b.get(name, 0) > 0]
    if not pairs:
        return []
    out = ["Median over the operations of a group of the per-operation change; positive = slower.", "",
           "| Group | n | Δ | noise | operations |", "|-------|--:|--:|------:|-----------:|"]
    for group in MICRO_GROUP_ORDER:
        delta = paired_delta([p for p in pairs if classify_micro(p[1]) == group])
        if delta:
            out.append(f"| {group} | {len(delta.per_workload)} | " + " | ".join(delta_cells(delta)) + " |")
    out += ["", "| Operation | Δ | noise |", "|-----------|--:|------:|"]
    for name in dict.fromkeys(p[1] for p in pairs):
        delta = paired_delta([p for p in pairs if p[1] == name])
        out.append(f"| {name} | " + " | ".join(delta_cells(delta)[:2]) + " |")
    return out + [""]


def main() -> int:
    parser = argparse.ArgumentParser(description="Compare interleaved benchmark pairs")
    parser.add_argument("--baseline-root", required=True)
    parser.add_argument("--candidate-root", required=True)
    parser.add_argument("--run-type", default="MACRO-SMALL", choices=["MICRO", *MACRO_FILE_STEMS])
    parser.add_argument("--scenario", default="baseline", help="Read scenario to compare (default: baseline)")
    parser.add_argument("--expected-pairs", type=int, default=None, help="Fail unless this many pairs exist")
    parser.add_argument("--output", default=None,
                        help="Markdown file (default: next to the two roots)")
    args = parser.parse_args()

    baseline_root, candidate_root = Path(args.baseline_root), Path(args.candidate_root)
    stem = "micro" if args.run_type == "MICRO" else MACRO_FILE_STEMS[args.run_type]
    sides = []
    for root in (baseline_root, candidate_root):
        if not root.is_dir():
            parser.error(f"directory not found: {root}")
        files = [d / f"{stem}_results.json" for d in sorted(root.iterdir()) if d.is_dir()]
        broken = [f for f in files if not load_json_dict(f)]
        if broken:
            parser.error(f"missing or unreadable: {', '.join(map(str, broken))}")
        sides.append([load_json_dict(f) for f in files])
    baseline, candidate = sides
    if not baseline or len(baseline) != len(candidate) or args.expected_pairs not in (None, len(baseline)):
        parser.error(f"expected {args.expected_pairs or 'equal numbers of'} pairs, "
                     f"got baseline={len(baseline)} candidate={len(candidate)}")

    lines = [f"# {candidate_root.name} versus {baseline_root.name} ({args.run_type})", "",
             f"{len(baseline)} interleaved pairs, scenario `{args.scenario}`.", ""]
    errors = 0
    if args.run_type == "MICRO":
        body = micro_markdown(baseline, candidate)
        compared = bool(body)
    else:
        errors = sum(payload_status_counts(p)["error"] for p in baseline + candidate)
        results = compare([p.get("results", []) for p in baseline], [p.get("results", []) for p in candidate],
                          scenario=args.scenario)
        body = comparison_markdown(results) + [COMPARISON_LEGEND, ""] + largest_changes_markdown(results)
        compared = any(r.deltas for r in results)
    if errors:
        lines += [f"**{errors} error row(s) are missing from the tables below.**", ""]
    lines += body or ["No common benchmarks.", ""]

    output = Path(args.output) if args.output else (
        candidate_root.parent / f"{baseline_root.name}_vs_{candidate_root.name}_{stem}.md")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("\n".join(lines), encoding="utf-8")
    print("\n".join(lines))
    print(f"Written: {output}")
    if errors or not compared:
        print("ERROR: " + (f"{errors} error row(s)" if errors else "nothing comparable"), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
