"""Build, execute, and pin benchmark binaries."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from datetime import datetime
from pathlib import Path

from .aggregation import read_json, write_json
from .constants import MACRO_FILE_STEMS
from .platform_info import platform_info
from .status import strip_non_ok_rows


# ------------------------------------------------------------------
# Argument parsing helpers
# ------------------------------------------------------------------

def parse_types(value: str) -> list[str]:
    """Parse and deduplicate a comma-separated type list."""
    items = [t.strip().upper() for t in value.split(",") if t.strip()]
    if not items:
        raise ValueError("--type must include at least one type")
    allowed = {"MICRO", "MACRO-SMALL", "MACRO-LARGE"}
    invalid = [t for t in items if t not in allowed]
    if invalid:
        raise ValueError(f"Unsupported type(s): {', '.join(invalid)}")
    seen: set[str] = set()
    return [t for t in items if not (t in seen or seen.add(t))]    # type: ignore[func-returns-value]


def _physical_cpus() -> list[int]:
    """One logical CPU per physical core this process may use."""
    try:
        cpus = sorted(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        return []
    cores: dict[str, int] = {}
    for cpu in cpus:
        try:
            siblings = Path(f"/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list").read_text(encoding="utf-8").strip()
        except OSError:
            siblings = str(cpu)
        cores.setdefault(siblings, cpu)
    return list(cores.values())


def parse_pin(value: str) -> list[int]:
    """Parse ``--pin AUTO|NONE|CPU<id>[,<id>...]`` into a CPU list; empty = not pinned.

    AUTO picks two physical cores, because the default writer compresses on a background
    thread: on one CPU both threads would share it and the result would describe the pinning.
    """
    token = value.strip().upper()
    if token != "NONE" and token != "AUTO":
        ids = token.removeprefix("CPU").split(",")
        if not token.startswith("CPU") or not all(i.strip().isdigit() for i in ids):
            raise ValueError("--pin must be AUTO, NONE or CPU<id>[,<id>...] (e.g. CPU2,3)")
        if shutil.which("taskset") is None:
            raise ValueError(f"--pin={value} needs taskset, which is not installed")
        return [int(i) for i in ids]
    if token == "NONE" or shutil.which("taskset") is None:
        return []
    cores = _physical_cpus()
    if len(cores) < 2:
        return []
    return cores[2:4] if len(cores) >= 4 else cores[-2:]   # core 0 serves most interrupts


def parse_languages(value: str) -> list[str]:
    """Parse optional language-lane list (python, csharp)."""
    if not value:
        return []
    items = [t.strip().lower() for t in value.split(",") if t.strip()]
    allowed = {"python", "csharp"}
    invalid = [t for t in items if t not in allowed]
    if invalid:
        raise ValueError(f"Unsupported language lane(s): {', '.join(invalid)}")
    seen: set[str] = set()
    return [t for t in items if not (t in seen or seen.add(t))]     # type: ignore[func-returns-value]


# ------------------------------------------------------------------
# CPU pinning
# ------------------------------------------------------------------

def pin_cmd(cmd: list[str], cpus: list[int]) -> list[str]:
    """Prepend ``taskset -c <cpus>``; an empty list means not pinned."""
    if not cpus:
        return cmd
    return ["taskset", "-c", ",".join(str(cpu) for cpu in cpus)] + cmd


# ------------------------------------------------------------------
# Build
# ------------------------------------------------------------------

def run_build(root: Path, build_dir: Path, build_type: str = "Release",
              enable_external_parquet: bool = False) -> None:
    """Configure + build bench targets via CMake presets (fallback to raw)."""
    preset = "ninja-release" if build_type.lower() == "release" else "ninja-debug"
    build_preset = f"{preset}-build"
    configure_cmd = ["cmake", "--preset", preset]
    build_targets = ["bench_macro_datasets", "bench_micro_types"]
    if enable_external_parquet:
        configure_cmd.append("-DBCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON")
        build_targets.append("bench_external_parquet")

    try:
        subprocess.run(
            configure_cmd,
            cwd=str(root), check=True, capture_output=True, text=True,
            encoding="utf-8", errors="replace",
        )
        subprocess.run(
            ["cmake", "--build", "--preset", build_preset,
             "-j", str(os.cpu_count() or 1),
             "--target", *build_targets],
            cwd=str(root), check=True, capture_output=True, text=True,
            encoding="utf-8", errors="replace",
        )
    except subprocess.CalledProcessError:
        raw_configure_cmd = [
            "cmake", "-S", str(root), "-B", str(build_dir),
            "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={build_type}",
        ]
        if enable_external_parquet:
            raw_configure_cmd.append("-DBCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON")
        subprocess.run(
            raw_configure_cmd,
            check=True, capture_output=True, text=True,
            encoding="utf-8", errors="replace",
        )
        subprocess.run(
            ["cmake", "--build", str(build_dir),
             "-j", str(os.cpu_count() or 1),
             "--target", *build_targets],
            check=True, capture_output=True, text=True,
            encoding="utf-8", errors="replace",
        )


# ------------------------------------------------------------------
# Execution
# ------------------------------------------------------------------

def run_macro(
    executable: Path,
    out_dir: Path,
    run_type: str,
    rows: int,
    build_type: str,
    cpus: list[int],
    *,
    profile: str = "",
    scenario: str = "",
    storage: str = "all",
    codec: str = "all",
    timeout: int = 3600,
    compression: int | None = None,
) -> dict:
    """Run the macro benchmark binary and return the JSON payload (ok rows + error counts)."""
    stem = MACRO_FILE_STEMS[run_type]
    output_file = out_dir / f"{stem}_results.json"

    cmd = [
        str(executable),
        f"--output={output_file}",
        f"--build-type={build_type}",
        f"--rows={rows}",
        f"--storage={storage}",
        f"--codec={codec}",
    ]
    if profile:
        cmd.append(f"--profile={profile}")
    if scenario:
        cmd.append(f"--scenario={scenario}")
    if compression is not None:
        cmd.append(f"--compression={compression}")

    result = subprocess.run(pin_cmd(cmd, cpus), timeout=timeout, capture_output=True, text=True,
                            encoding="utf-8")
    (out_dir / f"{stem}_stdout.log").write_text(result.stdout or "", encoding="utf-8")
    (out_dir / f"{stem}_stderr.log").write_text(result.stderr or "", encoding="utf-8")

    if not output_file.exists():
        raise RuntimeError(f"{run_type} wrote no {output_file.name} (exit code {result.returncode}): "
                           f"{(result.stderr or '').strip()[-500:]}")
    payload = strip_non_ok_rows(read_json(output_file))
    write_json(output_file, payload)
    errors = payload["error_count"]
    if errors:
        print(f"ERROR: {run_type} recorded {errors} error row(s), excluded from all summaries "
              f"(error_samples in {output_file.name}).", file=sys.stderr)
    elif result.returncode != 0:
        raise RuntimeError(f"{run_type} exited with code {result.returncode} without reporting an "
                           f"error row: {(result.stderr or '').strip()[-500:]}")
    return payload


def run_micro(executable: Path, out_dir: Path, cpus: list[int], timeout: int = 900) -> dict:
    """Run the micro benchmark binary (single-threaded, so on one CPU) and return its JSON."""
    output_file = out_dir / "micro_results.json"
    cmd = pin_cmd([str(executable), "--benchmark_format=json", f"--benchmark_out={output_file}"],
                  cpus[:1])

    result = subprocess.run(cmd, timeout=timeout, capture_output=True, text=True,
                            encoding="utf-8")
    (out_dir / "micro_stdout.log").write_text(result.stdout or "", encoding="utf-8")
    (out_dir / "micro_stderr.log").write_text(result.stderr or "", encoding="utf-8")

    if result.returncode != 0 or not output_file.exists():
        raise RuntimeError(f"Micro benchmark failed with exit code {result.returncode}")
    return read_json(output_file)


# ------------------------------------------------------------------
# Platform / manifest writers
# ------------------------------------------------------------------

def write_platform_json(out_dir: Path, **fields) -> None:
    """Write ``platform.json``: host description plus the given run metadata."""
    write_json(out_dir / "platform.json", {**platform_info(), **fields})


def write_manifest(out_dir: Path, **fields) -> None:
    """Write ``manifest.json`` capturing the CLI arguments."""
    write_json(out_dir / "manifest.json", {"timestamp": datetime.now().isoformat(), **fields})
