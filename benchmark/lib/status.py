"""Validation status normalization shared by runners and report tools.

Contract: stored result rows are expected to have ``status == "ok"``.
Legacy rows without a ``status`` field are treated as ``ok``.  All other
statuses (``skipped``, ``error``, ...) are non-ok and must not be included in
summary metrics.
"""

from __future__ import annotations

from collections import Counter


def normalize_status(row: dict) -> str:
    """Return a lower-case status string; missing/empty means ``ok``."""
    if not isinstance(row, dict):
        return "error"
    raw = row.get("status")
    if raw is None:
        return "ok"
    text = str(raw).strip().lower()
    return text or "ok"


def is_ok_row(row: dict) -> bool:
    """Return True only for ok rows (legacy rows without status count as ok)."""
    return normalize_status(row) == "ok"


def filter_ok_rows(rows):
    """Filter an iterable of rows to ok-row dicts."""
    if not isinstance(rows, list):
        return []
    return [row for row in rows if isinstance(row, dict) and is_ok_row(row)]


def count_statuses(rows) -> dict[str, int]:
    """Count statuses in a raw row list (plus any non-ok/unknown bucket)."""
    counts: Counter[str] = Counter()
    if not isinstance(rows, list):
        return {}
    for row in rows:
        if not isinstance(row, dict):
            counts["invalid"] += 1
            continue
        counts[normalize_status(row)] += 1
    return dict(counts)


def strip_non_ok_rows(payload: dict, *, max_error_samples: int = 20) -> dict:
    """Strip non-ok result rows from *payload* and record counts.

    Adds/preserves ``skipped_count`` and ``error_count`` and records a small
    ``error_samples`` list describing removed error rows.  Returns *payload*.
    """
    if not isinstance(payload, dict):
        return payload
    rows = payload.get("results")
    if not isinstance(rows, list):
        return payload

    ok_rows: list[dict] = []
    skipped = 0
    errors = 0
    error_samples: list[dict] = []
    for row in rows:
        if not isinstance(row, dict):
            errors += 1
            continue
        status = normalize_status(row)
        if status == "ok":
            ok_rows.append(row)
        elif status == "skipped":
            skipped += 1
        else:
            errors += 1
            if len(error_samples) < max_error_samples:
                sample = {
                    "dataset": row.get("dataset"),
                    "mode": row.get("mode"),
                    "scenario_id": row.get("scenario_id", "baseline"),
                }
                for field in ("status", "validation_error", "error"):
                    if row.get(field) not in (None, ""):
                        sample[field] = row[field]
                error_samples.append(sample)

    previous_skipped = int(payload.get("skipped_count", 0) or 0)
    previous_errors = int(payload.get("error_count", 0) or 0)
    total_skipped = previous_skipped + skipped
    total_errors = previous_errors + errors

    payload["results"] = ok_rows
    # Always present, so that "0 errors" and "nobody counted" stay distinguishable.
    payload["skipped_count"] = total_skipped
    payload["error_count"] = total_errors
    if error_samples:
        existing = payload.get("error_samples")
        merged = list(existing) if isinstance(existing, list) else []
        merged.extend(error_samples[:max(0, max_error_samples - len(merged))])
        payload["error_samples"] = merged[:max_error_samples]
    return payload


def payload_status_counts(payload: dict, rows_key: str = "results") -> dict[str, int]:
    """Return {ok, skipped, error, ...} for a stored payload.

    Handles both already-stripped payloads (which only carry count fields)
    and legacy payloads that still contain non-ok rows.
    """
    if not isinstance(payload, dict):
        return {"ok": 0, "skipped": 0, "error": 0}
    rows = payload.get(rows_key, [])
    counts = count_statuses(rows if isinstance(rows, list) else [])
    ok = counts.pop("ok", 0)
    skipped = counts.pop("skipped", 0) + int(payload.get("skipped_count", 0) or 0)
    errors = sum(counts.values()) + int(payload.get("error_count", 0) or 0)
    return {"ok": ok, "skipped": skipped, "error": errors}
