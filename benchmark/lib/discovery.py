"""Project, run-directory, language-lane and baseline discovery utilities."""

from __future__ import annotations

import json
import os
import subprocess
from collections import Counter
from datetime import datetime
from pathlib import Path

from .compare import identity, rows_by_mode


def project_root(anchor: Path | None = None) -> Path:
    """Walk upward from *anchor* (default: this file) to find the repo root."""
    start = (anchor or Path(__file__)).resolve()
    for parent in [start] + list(start.parents):
        if (parent / "CMakeLists.txt").exists() and (parent / "include").is_dir():
            return parent
    raise RuntimeError(f"Cannot find project root from {start}")


# ------------------------------------------------------------------
# Build-dir discovery
# ------------------------------------------------------------------

_BUILD_DIR_CANDIDATES = [
    "build/ninja-release",
    "build/ninja-debug",
    "build",
    "build_release",
]


def discover_build_dir(root: Path) -> Path:
    """Return the first build directory that contains a ``bin/`` folder."""
    for rel in _BUILD_DIR_CANDIDATES:
        candidate = root / rel
        if (candidate / "bin").exists():
            return candidate
    return root / "build" / "ninja-release"


def discover_executables(build_dir: Path) -> dict[str, Path]:
    """Map executable basenames → absolute paths inside *build_dir*/bin."""
    bin_dir = build_dir / "bin"
    out: dict[str, Path] = {}
    for name in ("bench_macro_datasets", "bench_micro_types", "bench_external_parquet"):
        path = bin_dir / name
        if path.exists() and os.access(path, os.X_OK):
            out[name] = path
    return out


# ------------------------------------------------------------------
# Language-lane sidecar discovery (single source of truth)
# ------------------------------------------------------------------

LANGUAGE_JSON_PATTERNS: dict[str, list[str]] = {
    "python": [
        "py_macro_results.json",
        "py_macro_results_*.json",
        "python/py_macro_results.json",
        "python/py_macro_results_*.json",
    ],
    "csharp": [
        "cs_macro_results.json",
        "cs_macro_results_*.json",
        "csharp/cs_macro_results.json",
        "csharp/cs_macro_results_*.json",
    ],
    "parquet": [
        "parquet_macro_results.json",
        "parquet_macro_results_*.json",
        "parquet/parquet_macro_results.json",
        "parquet/parquet_macro_results_*.json",
    ],
}


def discover_language_json(run_dir: Path, language: str) -> Path | None:
    """Locate the most recent language-lane JSON in *run_dir*."""
    patterns = LANGUAGE_JSON_PATTERNS.get(language)
    if patterns is None or run_dir is None or not run_dir.exists():
        return None

    candidates: list[Path] = []
    for pattern in patterns:
        candidates.extend(run_dir.glob(pattern))
    if not candidates:
        return None
    return max(candidates, key=lambda item: item.stat().st_mtime)


# ------------------------------------------------------------------
# Git helpers
# ------------------------------------------------------------------

def _git(root: Path, *args: str) -> str | None:
    try:
        result = subprocess.run(["git", *args], cwd=str(root), capture_output=True, text=True,
                                encoding="utf-8", timeout=20)
    except (subprocess.TimeoutExpired, OSError):
        return None
    return result.stdout.strip() if result.returncode == 0 else None


def git_state(root: Path) -> dict:
    """HEAD, its commit time and whether the tree differs from it (None = unknown)."""
    head = _git(root, "rev-parse", "HEAD")
    status = _git(root, "status", "--porcelain")
    commit_time = _git(root, "show", "-s", "--format=%ct", "HEAD")
    return {
        "git_head": head,
        "git_dirty": bool(status) if status is not None else None,
        "git_commit_time": int(commit_time) if commit_time else None,
    }


def resolve_git_label(root: Path, git_arg: str = "WIP") -> str:
    """Directory label: an explicit argument, else short HEAD, else "wip" for a dirty tree."""
    arg = (git_arg or "WIP").strip()
    if arg.upper() != "WIP":
        return arg.lower()
    state = git_state(root)
    if state["git_head"] and state["git_dirty"] is False:
        return state["git_head"][:7]
    return "wip"


# ------------------------------------------------------------------
# Output-dir helpers
# ------------------------------------------------------------------

def ensure_output_dir(root: Path, results_arg: str | None, git_label: str) -> Path:
    """Create and return a timestamped run directory under *results_arg*."""
    import socket
    from datetime import datetime

    if results_arg:
        base = Path(results_arg)
        if not base.is_absolute():
            parts = base.parts
            if parts and parts[0] == "benchmark":
                base = root / base
            else:
                base = root / "benchmark" / base
    else:
        base = root / "benchmark" / "results" / socket.gethostname() / git_label

    timestamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    run_dir = base / timestamp
    run_dir.mkdir(parents=True, exist_ok=True)
    return run_dir


# ------------------------------------------------------------------
# Loading a run directory
# ------------------------------------------------------------------

_MACRO_FILES = {
    "MACRO-SMALL": "macro_small_results.json",
    "MACRO-LARGE": "macro_large_results.json",
}


def load_json_dict(path: Path) -> dict:
    """Parse *path*; a missing, broken or non-object file gives an empty dict."""
    try:
        payload = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return payload if isinstance(payload, dict) else {}


def load_macro_payloads(run_dir: Path) -> dict[str, dict]:
    """{run type: payload}; directories without typed files give {"MACRO": ...}."""
    found = {run_type: load_json_dict(run_dir / name) for run_type, name in _MACRO_FILES.items()}
    found = {run_type: p for run_type, p in found.items() if isinstance(p.get("results"), list)}
    if not found:
        legacy = load_json_dict(run_dir / "macro_results.json")
        if isinstance(legacy.get("results"), list):
            found["MACRO"] = legacy
    return found


# ------------------------------------------------------------------
# Baseline discovery
# ------------------------------------------------------------------

def _identities(run_dir: Path) -> dict[tuple[str, str], set]:
    """{(run type, mode): identities} of all ok rows."""
    return {(run_type, mode): {identity(row) for row in workloads.values()}
            for run_type, payload in load_macro_payloads(run_dir).items()
            for mode, workloads in rows_by_mode(payload["results"]).items()}


def _timestamp(platform: dict) -> datetime | None:
    try:
        return datetime.fromisoformat(str(platform.get("timestamp")))
    except ValueError:
        return None


def _rejection(run_dir: Path, platform: dict, current: dict, current_identities: dict,
               require_micro: bool) -> str | None:
    """Why *run_dir* cannot be the baseline of the current run, or None."""
    if platform.get("git_dirty") is not False or platform.get("built_from_tree") is not True:
        return "not built from a clean, recorded commit"
    if platform.get("execution_mode") != "sequential":
        return "not a sequential campaign"
    manifest = load_json_dict(run_dir / "manifest.json")
    if manifest.get("macro_profile") or manifest.get("macro_scenario"):
        return "partial campaign"
    started, current_started = _timestamp(platform), _timestamp(current)
    if started is None or current_started is None or started >= current_started:
        return "newer than this run"
    commit, current_commit = platform.get("git_commit_time"), current.get("git_commit_time")
    if commit is None or current_commit is None or commit > current_commit:
        return "newer commit than this run"
    if current.get("git_dirty") is False and platform.get("git_head") == current.get("git_head"):
        return "same commit as this run"
    for key in ("cpu_model", "build_type"):
        if platform.get(key) != current.get(key):
            return f"different {key}"
    if require_micro and not load_json_dict(run_dir / "micro_results.json").get("benchmarks"):
        return "no micro results"
    found = _identities(run_dir)
    if any(key not in found for key in current_identities):
        return "modes or run types missing"
    if any(None in ids or found[key] != ids for key, ids in current_identities.items()):
        return "different or unrecorded codec identity"
    return None


def latest_clean_run(current_run: Path) -> tuple[Path | None, list[str]]:
    """Newest clean baseline for *current_run* below the same host directory.

    A baseline is a complete sequential run of an older clean commit, measured before the
    current run on the same CPU with the same build type, modes and codec identities.
    Also returns why the other runs were rejected.
    """
    current_run = Path(current_run).resolve()
    current = load_json_dict(current_run / "platform.json")
    identities = _identities(current_run)
    require_micro = bool(load_json_dict(current_run / "micro_results.json").get("benchmarks"))

    candidates: list[tuple[int, datetime, Path]] = []
    rejected: Counter[str] = Counter()
    for path in current_run.parent.parent.glob("*/*/platform.json"):
        run_dir = path.parent
        if run_dir.resolve() == current_run:
            continue
        platform = load_json_dict(path)
        reason = _rejection(run_dir, platform, current, identities, require_micro)
        if reason:
            rejected[reason] += 1
        else:
            candidates.append((platform["git_commit_time"], _timestamp(platform), run_dir))
    notes = [f"{count} run(s) skipped: {reason}" for reason, count in rejected.most_common()]
    return (max(candidates)[2] if candidates else None), notes


# ------------------------------------------------------------------
# Metadata / execution-regime compatibility warnings
# ------------------------------------------------------------------

def compatibility_warnings(candidate_platform: dict, candidate_manifest: dict,
                           baseline_platform: dict, baseline_manifest: dict) -> list[str]:
    """Return human-readable warnings when run metadata/regimes differ."""
    warnings: list[str] = []
    cp = candidate_platform or {}
    bp = baseline_platform or {}
    cm = candidate_manifest or {}
    bm = baseline_manifest or {}

    # No host names in the text: reports get committed.
    if cp.get("hostname") != bp.get("hostname"):
        warnings.append("measured on different machines.")
    for key, label in (("cpu_model", "CPU model"), ("architecture", "architecture")):
        cv, bv = cp.get(key), bp.get(key)
        if cv and bv and str(cv) != str(bv):
            warnings.append(f"{label} differs (candidate `{cv}` vs baseline `{bv}`).")

    cb, bb = cp.get("build_type"), bp.get("build_type")
    if cb and bb and str(cb).lower() != str(bb).lower():
        warnings.append(f"build type differs (candidate `{cb}` vs baseline `{bb}`).")

    c_mode = cp.get("execution_mode", cm.get("execution_mode", "sequential"))
    b_mode = bp.get("execution_mode", bm.get("execution_mode", "sequential"))
    if str(c_mode) != str(b_mode):
        warnings.append(
            f"execution mode differs (candidate `{c_mode}` vs baseline `{b_mode}`); the "
            "deltas below describe the load on the machine, not the code."
        )
    c_rep, b_rep = cp.get("repetitions"), bp.get("repetitions")
    if c_rep is not None and b_rep is not None and c_rep != b_rep:
        warnings.append(f"repetition count differs (candidate {c_rep} vs baseline {b_rep}).")

    c_pin, b_pin = cp.get("pin_cpus", cp.get("pin")), bp.get("pin_cpus", bp.get("pin"))
    if c_pin != b_pin:
        warnings.append(f"CPU pinning differs (candidate `{c_pin}` vs baseline `{b_pin}`).")

    for key, label in (("macro_storage", "macro storage filter"),
                       ("macro_codec", "macro codec filter"),
                       ("macro_profile", "macro profile filter"),
                       ("macro_scenario", "macro scenario filter")):
        cv, bv = cm.get(key), bm.get(key)
        if (cv or "all") != (bv or "all"):
            warnings.append(f"{label} differs (candidate `{cv}` vs baseline `{bv}`).")

    return warnings
