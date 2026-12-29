"""Micro-benchmark helpers (Google Benchmark JSON)."""

from __future__ import annotations

import statistics


def micro_named_medians(payload: dict) -> dict[str, float]:
    """Median real_time (ns) keyed by benchmark name, in file order."""
    by_name: dict[str, list[float]] = {}
    for row in payload.get("benchmarks") or []:
        name, value = row.get("name"), row.get("real_time")
        if isinstance(name, str) and isinstance(value, (int, float)):
            by_name.setdefault(name, []).append(float(value))
    return {name: statistics.median(values) for name, values in by_name.items()}
