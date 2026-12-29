"""Codec identity, per-mode summaries and paired comparisons of macro results.

Every tool that prints a delta goes through this module:

* Two rows are compared only when they measured the same thing (`identity`).
* A delta is always the median of per-workload ratios, never a ratio of two medians
  taken over different profiles; the latter hides regressions of single profiles.
* Repeat noise (same workload, measured again) and the range across profiles
  (different workloads) are separate numbers.
"""

from __future__ import annotations

import statistics
from dataclasses import dataclass, field

from .constants import MODE_ALIASES, canonical_mode
from .status import filter_ok_rows

IDENTITY_FIELDS = ("harness_revision", "row_codec", "file_codec", "packet_kb",
                   "compression_level", "data")

# (label, row field); all of them are "smaller is better".
METRICS = (("write", "write_time_ms"), ("read", "read_time_ms"), ("size", "file_size"))


def identity(row: dict) -> tuple | None:
    """What a row measured, or None for results written before identities existed."""
    if any(row.get(name) in (None, "") for name in IDENTITY_FIELDS):
        return None
    return tuple(row[name] for name in IDENTITY_FIELDS)


def identity_text(row: dict) -> str:
    if identity(row) is None:
        return "not recorded"
    if row["row_codec"] in ("csv", "parquet"):
        return str(row["file_codec"])
    return (f"{row['row_codec']} + {row['file_codec']}, {row['packet_kb']} KB, "
            f"level {row['compression_level']}")


def identity_mismatch(baseline: dict, candidate: dict) -> str | None:
    """Reason why two rows must not be compared, or None."""
    b, c = identity(baseline), identity(candidate)
    if b is None or c is None:
        side = "both runs" if b is None and c is None else "baseline" if b is None else "candidate"
        return f"codec identity not recorded ({side})"
    diffs = [f"{name} {bv} → {cv}" for name, bv, cv in zip(IDENTITY_FIELDS, b, c) if bv != cv]
    return ", ".join(diffs) or None


def workload_key(row: dict) -> tuple:
    return (str(row.get("dataset", "?")), str(row.get("scenario_id", "baseline")),
            int(row.get("num_rows", 0) or 0))


def rows_by_mode(rows: list[dict]) -> dict[str, dict[tuple, dict]]:
    """{canonical mode: {workload key: ok row}}, known modes first."""
    out: dict[str, dict[tuple, dict]] = {}
    for row in filter_ok_rows(rows):
        out.setdefault(canonical_mode(str(row.get("mode", "?"))), {})[workload_key(row)] = row
    order = {mode: i for i, mode in enumerate(MODE_ALIASES)}
    return dict(sorted(out.items(), key=lambda kv: (order.get(kv[0], len(order)), kv[0])))


def _positive(row: dict, name: str) -> float | None:
    value = row.get(name)
    if isinstance(value, (int, float)) and not isinstance(value, bool) and value > 0:
        return float(value)
    return None


# ---------------------------------------------------------------------------
# Paired comparison
# ---------------------------------------------------------------------------

@dataclass
class Delta:
    """Change in percent; positive = candidate slower or larger."""
    per_workload: dict[tuple, float]     # {workload: median over repetitions}
    per_repetition: list[float] = field(default_factory=list)  # median over workloads, per repetition

    @property
    def median(self) -> float:
        return statistics.median(self.per_workload.values())

    @property
    def noise(self) -> float | None:
        """Width of the range of the median over the repetitions; None for one repetition."""
        if len(self.per_repetition) < 2:
            return None
        return max(self.per_repetition) - min(self.per_repetition)

    @property
    def beyond_noise(self) -> bool:
        return self.noise is not None and abs(self.median) >= 1.0 and abs(self.median) > self.noise


def paired_delta(pairs: list[tuple[int, object, float, float]]) -> Delta | None:
    """Delta from (repetition, workload, baseline value, candidate value) tuples."""
    by_workload: dict = {}
    by_repetition: dict[int, list[float]] = {}
    for repetition, key, baseline, candidate in pairs:
        change = (candidate / baseline - 1.0) * 100.0
        by_workload.setdefault(key, []).append(change)
        by_repetition.setdefault(repetition, []).append(change)
    if not by_workload:
        return None
    return Delta({k: statistics.median(v) for k, v in by_workload.items()},
                 [statistics.median(v) for _, v in sorted(by_repetition.items())])


@dataclass
class ModeComparison:
    mode: str
    identity: str
    problem: str | None = None           # set = refused, no deltas
    workloads: int = 0
    deltas: dict[str, Delta] = field(default_factory=dict)


def compare(baseline_reps: list[list[dict]], candidate_reps: list[list[dict]],
            *, scenario: str = "baseline", require_identity: bool = True) -> list[ModeComparison]:
    """Compare repetition i of the baseline with repetition i of the candidate."""
    base = [rows_by_mode(rows) for rows in baseline_reps]
    cand = [rows_by_mode(rows) for rows in candidate_reps]
    if not base or len(base) != len(cand):
        raise ValueError(f"repetition counts differ: {len(base)} vs {len(cand)}")

    out: list[ModeComparison] = []
    for mode in rows_by_mode([row for rows in candidate_reps for row in rows]):
        pairs = [(rep, key, b[mode][key], row)
                 for rep, (b, c) in enumerate(zip(base, cand))
                 for key, row in c.get(mode, {}).items()
                 if key[1] == scenario and key in b.get(mode, {})]
        if not pairs:
            continue
        result = ModeComparison(mode, identity_text(pairs[0][3]), workloads=len({p[1] for p in pairs}))
        out.append(result)
        if require_identity:
            result.problem = next((m for m in (identity_mismatch(b, c) for _, _, b, c in pairs) if m), None)
            if result.problem:
                continue
        for label, name in METRICS:
            delta = paired_delta([(rep, key, _positive(b, name), _positive(c, name)) for rep, key, b, c in pairs
                                  if _positive(b, name) and _positive(c, name)])
            if delta:
                result.deltas[label] = delta
    return out


COMPARISON_LEGEND = (
    "Δ is the median over profiles of the per-profile change; positive means the candidate is "
    "slower or larger. *Noise* is how far Δ itself moved between repetitions (percentage points; "
    "— with a single repetition), *profiles* is the range over the individual profiles. "
    "**Bold**: at least 1% and larger than the noise."
)


def delta_cells(delta: Delta | None) -> list[str]:
    if delta is None:
        return ["—", "—", "—"]
    text = f"{delta.median:+.1f}%"
    values = delta.per_workload.values()
    return [f"**{text}**" if delta.beyond_noise else text,
            "—" if delta.noise is None else f"{delta.noise:.1f}",
            f"{min(values):+.1f} … {max(values):+.1f}"]


def comparison_markdown(results: list[ModeComparison]) -> list[str]:
    """Markdown table plus one line per refused mode."""
    if not results:
        return ["No workload is present in both runs.", ""]
    lines = []
    usable = [r for r in results if not r.problem]
    if usable:
        lines += ["| Mode | n | Write Δ | noise | profiles | Read Δ | noise | profiles | Size Δ |",
                  "|------|--:|--------:|------:|---------:|-------:|------:|---------:|-------:|"]
        for r in usable:
            size = r.deltas.get("size")
            cells = delta_cells(r.deltas.get("write")) + delta_cells(r.deltas.get("read"))
            cells.append(f"{size.median:+.2f}%" if size else "—")
            lines.append(f"| {r.mode} | {r.workloads} | " + " | ".join(cells) + " |")
        lines.append("")
    refused = [r for r in results if r.problem]
    if refused:
        lines += ["Not comparable, no delta computed:", ""]
        lines += [f"- {r.mode}: {r.problem}" for r in refused] + [""]
    return lines


def largest_changes_markdown(results: list[ModeComparison], limit: int = 10) -> list[str]:
    """The workloads that moved most, so a single bad profile is not lost in a median."""
    items = [(value, r.mode, key[0], label)
             for r in results for label in ("write", "read") if label in r.deltas
             for key, value in r.deltas[label].per_workload.items()]
    items.sort(key=lambda item: -abs(item[0]))
    if not items:
        return []
    lines = [f"Largest single-profile changes ({min(limit, len(items))} of {len(items)}):", "",
             "| Profile | Mode | Metric | Δ |", "|---------|------|--------|--:|"]
    lines += [f"| {dataset} | {mode} | {label} | {value:+.1f}% |" for value, mode, dataset, label in items[:limit]]
    return lines + [""]


# ---------------------------------------------------------------------------
# Single-run summary
# ---------------------------------------------------------------------------

def summarize_modes(rows: list[dict]) -> list[dict]:
    """Per mode: median and range over profiles, and the median repeat spread."""
    out = []
    for mode, workloads in rows_by_mode(rows).items():
        base = [row for key, row in workloads.items() if key[1] == "baseline"]
        if not base:
            continue
        entry = {"mode": mode, "identity": identity_text(base[0]), "profiles": len(base)}
        for label, name in (("write", "write_rows_per_sec"), ("read", "read_rows_per_sec"),
                            ("ratio", "compression_ratio")):
            values = [v for v in (_positive(row, name) for row in base) if v is not None]
            entry[f"{label}_median"] = statistics.median(values) if values else None
            entry[f"{label}_min"] = min(values) if values else None
            entry[f"{label}_max"] = max(values) if values else None
        for label in ("write", "read"):
            name = f"{label}_repeat_spread_pct"
            spreads = [row[name] for row in base if isinstance(row.get(name), (int, float))]
            entry[name] = statistics.median(spreads) if spreads else None
        out.append(entry)
    return out


def paired_speedup(rows: list[dict], mode: str, reference: str, scenario: str = "baseline",
                   reference_scenario: str | None = None) -> dict | None:
    """Median per-profile speed of *mode* relative to *reference* in the same run (>1 = faster)."""
    modes = rows_by_mode(rows)

    def pick(name: str, wanted: str) -> dict[tuple, dict]:
        return {(key[0].split("::")[0], key[2]): row
                for key, row in modes.get(name, {}).items() if key[1] == wanted}

    own, ref = pick(mode, scenario), pick(reference, reference_scenario or scenario)
    keys = [key for key in own if key in ref]
    if not keys:
        return None
    out: dict = {"profiles": len(keys)}
    for label, name in METRICS:
        ratios = [_positive(ref[k], name) / _positive(own[k], name) for k in keys
                  if _positive(own[k], name) and _positive(ref[k], name)]
        out[label] = statistics.median(ratios) if ratios else None
    return out
