"""Multi-repetition aggregation utilities.

Canonical implementations of median-based aggregation for macro and micro
benchmark payloads.  Imported by every orchestrator — no copy-paste.
"""

from __future__ import annotations

import json
import statistics
from pathlib import Path


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def write_json(path: Path, payload) -> None:
    """Write *payload* as indented JSON to *path*."""
    path.write_text(json.dumps(payload, indent=2), encoding="utf-8")


def read_json(path: Path):
    """Read and parse a JSON file."""
    return json.loads(path.read_text(encoding="utf-8"))


def median_value(values):
    """Compute median, preserving int type when all inputs are int."""
    med = statistics.median(values)
    if all(isinstance(v, int) and not isinstance(v, bool) for v in values):
        return int(round(med))
    return float(med)


# ---------------------------------------------------------------------------
# Dict-level aggregation
# ---------------------------------------------------------------------------

def aggregate_dicts(samples: list[dict]) -> dict:
    """Merge a list of structurally-similar dicts using per-key median.

    Only keys present in every sample are retained so a key missing from one
    repetition cannot silently keep repetition 1's value.
    """
    if not samples:
        return {}

    all_keys: set[str] = set()
    for s in samples:
        all_keys.update(s.keys())

    merged: dict = {}
    for key in sorted(all_keys):
        if not all(key in s for s in samples):
            continue
        values = [s[key] for s in samples]
        if all(isinstance(v, bool) for v in values):
            merged[key] = all(values)
        elif all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in values):
            merged[key] = median_value(values)
        else:
            merged[key] = values[0]

    return merged


# Status counts are summed, every other number is a median.
_STATUS_KEYS = ("skipped_count", "error_count")
_TOP_LEVEL_NON_METRIC_KEYS = {"results", "benchmarks", "run_type", "aggregation", *_STATUS_KEYS}


def _sum_status(out: dict, payloads: list[dict], *, max_error_samples: int = 20) -> None:
    """Carry the error/skip counts of every payload over; a median would drop a rare failure."""
    for key in _STATUS_KEYS:
        out[key] = sum(int(p.get(key, 0) or 0) for p in payloads)
    samples = [s for p in payloads for s in p.get("error_samples") or []]
    out.pop("error_samples", None)
    if samples:
        out["error_samples"] = samples[:max_error_samples]


def repeat_spread_pct(values: list[float]) -> float | None:
    """(max - min) / median of repeated measurements of one workload, in percent."""
    if len(values) < 2 or statistics.median(values) <= 0:
        return None
    return round((max(values) - min(values)) / statistics.median(values) * 100.0, 2)


def _aggregate_payload_metadata(out: dict, payloads: list[dict]) -> None:
    """Median-aggregate common scalar top-level metadata (e.g. wall timings)."""
    if not payloads:
        return
    common_keys = set(payloads[0].keys())
    for payload in payloads[1:]:
        common_keys &= set(payload.keys())
    for key in sorted(common_keys - _TOP_LEVEL_NON_METRIC_KEYS):
        values = [payload.get(key) for payload in payloads]
        if all(isinstance(v, bool) for v in values):
            out[key] = all(values)
        elif all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in values):
            out[key] = median_value(values)
        elif all(isinstance(v, str) for v in values) and len(set(values)) == 1:
            out[key] = values[0]


# ---------------------------------------------------------------------------
# Macro aggregation
# ---------------------------------------------------------------------------

def _macro_row_key(row: dict) -> tuple:
    return (
        row.get("dataset", "?"),
        row.get("mode", "?"),
        row.get("scenario_id", "baseline"),
        row.get("access_path", "-"),
        int(row.get("selected_columns", row.get("num_columns", 0)) or 0),
        int(row.get("num_columns", 0) or 0),
        int(row.get("num_rows", 0) or 0),
    )


def aggregate_macro_payloads(payloads: list[dict], run_type: str) -> dict | None:
    """Aggregate multiple macro repetition payloads via median."""
    if not payloads:
        return None

    result_map: dict[tuple, list[dict]] = {}
    for payload in payloads:
        for row in payload.get("results", []):
            result_map.setdefault(_macro_row_key(row), []).append(row)

    merged_rows = []
    for key in sorted(result_map):
        samples = result_map[key]
        merged = aggregate_dicts(samples)
        merged["repetitions"] = len(samples)
        for label in ("write", "read"):
            spread = repeat_spread_pct([float(s.get(f"{label}_time_ms", 0) or 0) for s in samples])
            if spread is not None:
                merged[f"{label}_repeat_spread_pct"] = spread
        merged_rows.append(merged)

    out = dict(payloads[0])
    _aggregate_payload_metadata(out, payloads)
    totals = [
        p.get("total_time_sec")
        for p in payloads
        if isinstance(p.get("total_time_sec"), (int, float))
    ]
    if totals:
        out["total_time_sec"] = float(statistics.median(totals))

    _sum_status(out, payloads)
    out["run_type"] = run_type
    out["results"] = merged_rows
    out["aggregation"] = {"method": "median", "repetitions": len(payloads)}
    return out


def aggregate_micro_payloads(payloads: list[dict]) -> dict | None:
    """Aggregate multiple micro repetition payloads via median."""
    if not payloads:
        return None

    bm_map: dict[str, list[dict]] = {}
    for payload in payloads:
        for bm in payload.get("benchmarks", []):
            bm_map.setdefault(bm.get("name", "?"), []).append(bm)

    merged = [aggregate_dicts(bm_map[k]) for k in sorted(bm_map)]

    out = dict(payloads[0])
    _aggregate_payload_metadata(out, payloads)
    out["benchmarks"] = merged
    out["aggregation"] = {"method": "median", "repetitions": len(payloads)}
    return out


def merge_macro_payloads(payloads_by_type: dict[str, dict]) -> dict | None:
    """Merge MACRO-SMALL + MACRO-LARGE into a single payload."""
    if not payloads_by_type:
        return None

    merged_results: list[dict] = []
    for rt in ("MACRO-SMALL", "MACRO-LARGE"):
        payload = payloads_by_type.get(rt)
        if not payload:
            continue
        for row in payload.get("results", []):
            r = dict(row)
            r["run_type"] = rt
            merged_results.append(r)

    base = dict(next(iter(payloads_by_type.values())))
    _sum_status(base, list(payloads_by_type.values()))
    totals = [
        p.get("total_time_sec")
        for p in payloads_by_type.values()
        if isinstance(p.get("total_time_sec"), (int, float))
    ]
    if totals:
        base["total_time_sec"] = float(sum(totals))

    base["run_types"] = [
        rt for rt in ("MACRO-SMALL", "MACRO-LARGE") if rt in payloads_by_type
    ]
    base["results"] = merged_results
    return base
