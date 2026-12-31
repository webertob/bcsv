#!/usr/bin/env python3
"""
Unified BCSV benchmark CLI.

Subcommands
-----------
wip         Run benchmarks against the current working tree.
baseline    Clone a git ref, build, and run benchmarks into a clean baseline
            directory. The ref must contain this harness (1.5.26 or later);
            older versions are measured with compare_versions.py.
compare     Generate a markdown comparison report between two run directories
            (wraps report.py).
interleaved Run head-to-head interleaved pairs and produce a comparison report
            (wraps run_interleaved_pairs.py + interleaved_compare.py).

Examples
--------
    python3 benchmark/run.py wip --type=MICRO,MACRO-SMALL --repetitions=3
    python3 benchmark/run.py baseline --git-ref=HEAD
    python3 benchmark/run.py compare <run_dir> --baseline <baseline_dir>
    python3 benchmark/run.py interleaved --baseline-bin build_clean/bin --candidate-bin build/ninja-release/bin
"""

from __future__ import annotations

import argparse
import os
import shutil
import socket
import subprocess
import sys
import tempfile
from datetime import datetime
from pathlib import Path

# --- shared library imports ------------------------------------------------
sys.path.insert(0, str(Path(__file__).resolve().parent))

from lib.aggregation import (
    aggregate_macro_payloads,
    aggregate_micro_payloads,
    merge_macro_payloads,
    write_json,
)
from lib.constants import LANGUAGE_SIZE_BY_TYPE, MACRO_FILE_STEMS, TYPE_ROWS
from lib.discovery import (
    discover_build_dir,
    discover_executables,
    ensure_output_dir,
    git_state,
    project_root,
    resolve_git_label,
)
from lib.runner import (
    parse_languages,
    parse_pin,
    parse_types,
    pin_cmd,
    run_build,
    run_macro,
    run_micro,
    write_manifest,
    write_platform_json,
)

from operator_summary import print_operator_summary


# ======================================================================
# Helpers shared by multiple subcommands
# ======================================================================

def _run_report(out_dir: Path) -> bool:
    """Invoke ``report.py``; it finds the baseline and the lane results itself."""
    cmd = [sys.executable, str(Path(__file__).resolve().parent / "report.py"), str(out_dir), "--summary-only"]
    result = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8")
    if result.returncode != 0:
        print(f"ERROR: report generation failed: {(result.stderr or result.stdout).strip()}", file=sys.stderr)
    return result.returncode == 0


def _run_shell(cmd, cwd=None):
    """Run a command, raise on failure, return stdout."""
    result = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, encoding="utf-8")
    if result.returncode != 0:
        raise RuntimeError(
            f"Command failed ({result.returncode}): {' '.join(str(c) for c in cmd)}\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
    return result.stdout.strip()


def _choose_language_size(run_types: list[str]) -> str:
    if "MACRO-LARGE" in run_types:
        return LANGUAGE_SIZE_BY_TYPE["MACRO-LARGE"]
    if "MACRO-SMALL" in run_types:
        return LANGUAGE_SIZE_BY_TYPE["MACRO-SMALL"]
    return "S"


def _run_python_lane(root: Path, out_dir: Path, size_token: str) -> Path:
    script = root / "python" / "benchmarks" / "run_pybcsv_benchmarks.py"
    if not script.exists():
        raise RuntimeError("Missing python/benchmarks/run_pybcsv_benchmarks.py")
    python_exe = root / ".venv" / "bin" / "python"
    interpreter = str(python_exe) if python_exe.exists() else sys.executable
    target = out_dir / "py_macro_results.json"
    cmd = [interpreter, str(script), f"--size={size_token}", f"--output={target}"]
    result = subprocess.run(cmd, cwd=str(root), capture_output=True, text=True, encoding="utf-8")
    (out_dir / "python_bench_stdout.log").write_text(result.stdout or "", encoding="utf-8")
    (out_dir / "python_bench_stderr.log").write_text(result.stderr or "", encoding="utf-8")
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "Python benchmark lane failed")
    if not target.exists():
        raise RuntimeError("Python benchmark lane completed without py_macro_results.json")
    return target


def _run_csharp_lane(root: Path, out_dir: Path, size_token: str) -> Path:
    project = root / "csharp" / "benchmarks" / "Bcsv.Benchmarks.csproj"
    if not project.exists():
        raise RuntimeError("Missing csharp/benchmarks/Bcsv.Benchmarks.csproj")
    if shutil.which("dotnet") is None:
        raise RuntimeError("dotnet not found in PATH")
    target = out_dir / "cs_macro_results.json"

    framework = None
    try:
        info = subprocess.run(["dotnet", "--list-runtimes"], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", check=False)
        text = info.stdout or ""
        if "Microsoft.NETCore.App 8." in text:
            framework = "net8.0"
        elif "Microsoft.NETCore.App 10." in text:
            framework = "net10.0"
    except Exception:
        pass

    cmd = ["dotnet", "run", "--project", str(project)]
    if framework:
        cmd.extend(["-f", framework])
    cmd.extend(["--", f"--size={size_token}", "--flags=none", f"--output={target}"])

    env = dict(os.environ)
    lib_dirs = [root / "build" / "ninja-release", root / "build" / "ninja-release" / "lib"]
    lib_dir = next((d for d in lib_dirs if d.exists()), None)
    if lib_dir:
        existing = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = f"{lib_dir}:{existing}" if existing else str(lib_dir)

    result = subprocess.run(cmd, cwd=str(root), capture_output=True, text=True,
                            encoding="utf-8", errors="replace", env=env)
    (out_dir / "csharp_bench_stdout.log").write_text(result.stdout or "", encoding="utf-8")
    (out_dir / "csharp_bench_stderr.log").write_text(result.stderr or "", encoding="utf-8")
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "C# benchmark lane failed")
    if not target.exists():
        raise RuntimeError("C# lane completed without cs_macro_results.json")
    return target


def _parse_external_lanes(value: str) -> list[str]:
    if not value:
        return []
    items = [token.strip().lower() for token in value.split(",") if token.strip()]
    allowed = {"parquet"}
    invalid = [token for token in items if token not in allowed]
    if invalid:
        raise ValueError(f"Unsupported external lane(s): {', '.join(invalid)}")
    seen: set[str] = set()
    return [token for token in items if not (token in seen or seen.add(token))]


_PARQUET_SUPPORTED_SCENARIOS = {
    "baseline",
    "sparse_columns_k1",
    "sparse_columns_k3",
    "sparse_columns_k8",
    "predicate_selectivity_1",
    "predicate_selectivity_10",
    "predicate_selectivity_25",
}


def _translate_parquet_scenarios(value: str) -> str:
    """Validate/translate the macro scenario filter for bench_external_parquet."""
    if not value or not value.strip():
        return ""
    token = value.strip()
    if token.lower() == "all":
        return "all"
    items = [part.strip() for part in token.split(",") if part.strip()]
    unsupported = [item for item in items if item not in _PARQUET_SUPPORTED_SCENARIOS]
    if unsupported:
        sample = [item for item in unsupported if item.startswith("sample_every_n")]
        hint = ""
        if sample:
            hint = " `sample_every_n*` scenarios are macro-only and have no Parquet read-path equivalent."
        raise RuntimeError(
            "Parquet lane does not support scenario(s): "
            f"{', '.join(unsupported)}.{hint} "
            f"Supported Parquet scenarios: {', '.join(sorted(_PARQUET_SUPPORTED_SCENARIOS))}."
        )
    return ",".join(items)


def _run_parquet_lane(executables: dict[str, Path], out_dir: Path, size_token: str,
                      build_type: str, profile: str, scenario: str, compression: str,
                      row_group_size: int, cpus: list[int], cwd: Path,
                      timeout: int = 1800) -> Path:
    parquet_exe = executables.get("bench_external_parquet")
    if parquet_exe is None:
        raise RuntimeError(
            "Parquet lane requested but bench_external_parquet is unavailable. "
            "Reconfigure with -DBCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON and build that target first."
        )

    size_to_rows = {
        "S": 10000,
        "M": 100000,
        "L": 500000,
        "XL": 2000000,
    }
    rows = size_to_rows.get(size_token.upper())
    if rows is None:
        raise RuntimeError(f"Unsupported parquet size token: {size_token}")
    parquet_scenario = _translate_parquet_scenarios(scenario)

    target = out_dir / "parquet_macro_results.json"
    stdout_log = out_dir / "parquet_bench_stdout.log"
    stderr_log = out_dir / "parquet_bench_stderr.log"

    cmd = [
        str(parquet_exe),
        f"--rows={rows}",
        f"--build-type={build_type}",
        f"--parquet-compression={compression}",
        f"--output={target}",
    ]
    if profile:
        cmd.append(f"--profile={profile}")
    if parquet_scenario:
        cmd.append(f"--scenario={parquet_scenario}")
    if row_group_size > 0:
        cmd.append(f"--parquet-row-group-size={row_group_size}")
    cmd = pin_cmd(cmd, cpus)

    try:
        result = subprocess.run(
            cmd, cwd=str(cwd), capture_output=True, text=True, encoding="utf-8", timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        raise RuntimeError(f"Parquet benchmark lane timed out after {timeout}s")
    stdout_log.write_text(result.stdout or "", encoding="utf-8")
    stderr_log.write_text(result.stderr or "", encoding="utf-8")

    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "Parquet benchmark lane failed")
    if not target.exists():
        raise RuntimeError("Parquet benchmark lane completed without parquet_macro_results.json")
    return target


# ======================================================================
# Campaign shared by wip and baseline
# ======================================================================

class UsageError(Exception):
    """Bad arguments or a missing prerequisite; reported without a traceback, exit code 2."""


def _campaign_config(args, types: str) -> dict:
    """Validated settings; everything a result depends on goes into the manifest from here."""
    if args.repetitions < 1:
        raise UsageError("--repetitions must be >= 1")
    try:
        config = {
            "run_types": parse_types(types),
            "repetitions": args.repetitions,
            "pin": args.pin,
            "pin_cpus": parse_pin(args.pin),
            "build_type": args.build_type,
            "languages": parse_languages(getattr(args, "languages", "")),
            "external": _parse_external_lanes(args.external),
        }
    except ValueError as exc:
        raise UsageError(str(exc)) from exc
    for key in ("macro_profile", "macro_scenario", "macro_storage", "macro_codec",
                "parquet_compression", "parquet_row_group_size", "parquet_timeout"):
        config[key] = getattr(args, key)
    return config


def _find_executables(build_dir: Path, config: dict) -> dict[str, Path]:
    executables = discover_executables(build_dir)
    needed = {"bench_micro_types" if t == "MICRO" else "bench_macro_datasets" for t in config["run_types"]}
    if "parquet" in config["external"]:
        needed.add("bench_external_parquet")
    missing = sorted(needed - set(executables))
    if missing:
        raise UsageError(f"{', '.join(missing)} not found in {build_dir / 'bin'}; build first "
                         "(bench_external_parquet needs -DBCSV_ENABLE_EXTERNAL_PARQUET_BENCH=ON)")
    return executables


def _run_campaign(root: Path, out_dir: Path, executables: dict[str, Path], config: dict, metadata: dict,
                  *, report: bool, detail: bool) -> int:
    """Run all types and lanes, then write metadata, summary and report into *out_dir*.

    Error rows and failed lanes do not stop the campaign, but make it exit nonzero.
    """
    run_types, repetitions, cpus = config["run_types"], config["repetitions"], config["pin_cpus"]
    platform = {**config, **metadata, "execution_mode": "sequential"}
    write_platform_json(out_dir, **platform)
    print(f"Run {', '.join(run_types)} × {repetitions} on CPUs {cpus or 'not pinned'}")

    payloads: dict[str, list[dict]] = {rt: [] for rt in run_types}
    for rep in range(repetitions):
        run_out = out_dir if repetitions == 1 else out_dir / "repeats" / f"run_{rep + 1:03d}"
        run_out.mkdir(parents=True, exist_ok=True)
        for rt in run_types:
            print(f"  - {rt} ({rep + 1}/{repetitions})", flush=True)
            if rt == "MICRO":
                payload = run_micro(executables["bench_micro_types"], run_out, cpus)
            else:
                payload = run_macro(executables["bench_macro_datasets"], run_out, rt, TYPE_ROWS[rt],
                                    config["build_type"], cpus,
                                    profile=config["macro_profile"], scenario=config["macro_scenario"],
                                    storage=config["macro_storage"], codec=config["macro_codec"])
            payloads[rt].append(payload)

    macro: dict[str, dict] = {}
    for rt in run_types:
        if rt == "MICRO":
            write_json(out_dir / "micro_results.json", aggregate_micro_payloads(payloads[rt]))
        else:
            macro[rt] = aggregate_macro_payloads(payloads[rt], rt)
            write_json(out_dir / f"{MACRO_FILE_STEMS[rt]}_results.json", macro[rt])
    if macro:
        write_json(out_dir / "macro_results.json", merge_macro_payloads(macro))

    size = _choose_language_size(run_types)
    lanes = {
        "python": lambda: _run_python_lane(root, out_dir, size),
        "csharp": lambda: _run_csharp_lane(root, out_dir, size),
        "parquet": lambda: _run_parquet_lane(
            executables, out_dir, size, config["build_type"], config["macro_profile"],
            config["macro_scenario"], config["parquet_compression"], config["parquet_row_group_size"],
            cpus, root, timeout=config["parquet_timeout"]),
    }
    failed_lanes: dict[str, str] = {}
    for lane in config["languages"] + config["external"]:
        print(f"  - {lane} lane (size={size})", flush=True)
        try:
            lanes[lane]()
        except (RuntimeError, OSError) as exc:
            failed_lanes[lane] = str(exc)
            print(f"ERROR: {lane} lane failed: {exc}", file=sys.stderr)

    write_platform_json(out_dir, **platform, failed_lanes=failed_lanes)
    write_manifest(out_dir, **platform, failed_lanes=failed_lanes)
    report_ok = _run_report(out_dir) if report else True
    print_operator_summary(out_dir, macro, detail=detail)
    print(f"Output: {out_dir}")

    errors = sum(payload["error_count"] for payload in macro.values())
    if errors:
        print(f"ERROR: {errors} error row(s) were excluded from the results.", file=sys.stderr)
    return 1 if errors or failed_lanes or not report_ok else 0


def cmd_wip(args) -> int:
    """Run benchmarks against the current working-tree build."""
    config = _campaign_config(args, args.type)
    root = project_root()
    build_dir = discover_build_dir(root)
    if not args.no_build:
        print("Configure + build benchmark targets")
        run_build(root, build_dir, args.build_type, enable_external_parquet="parquet" in config["external"])
    executables = _find_executables(build_dir, config)

    git_label = resolve_git_label(root, args.git)
    out_dir = ensure_output_dir(root, args.results, git_label)
    # With --no-build nobody knows which sources the binaries came from: never a clean baseline.
    metadata = {"git_label": git_label, "built_from_tree": not args.no_build, **git_state(root)}
    return _run_campaign(root, out_dir, executables, config, metadata,
                         report=not args.no_report, detail=args.detail)


def cmd_baseline(args) -> int:
    """Clone a git ref into a temp directory, build, and run benchmarks."""
    config = _campaign_config(args, args.types)
    repo_root = project_root()
    temp_root = Path(args.temp_root) if args.temp_root else Path(tempfile.gettempdir()) / "bcsv"
    results_root = Path(args.results_root or repo_root / "benchmark" / "results" / socket.gethostname())
    if not results_root.is_absolute():
        results_root = repo_root / results_root

    sha = _run_shell(["git", "rev-parse", "--short", args.git_ref + "^{commit}"], cwd=str(repo_root)).lower()
    harness = subprocess.run(["git", "show", f"{sha}:benchmark/src/bench_common.hpp"],
                             cwd=str(repo_root), capture_output=True, text=True,
                             encoding="utf-8").stdout
    if "HARNESS_REVISION" not in harness:
        raise UsageError(f"{args.git_ref} has an older benchmark harness whose results cannot be compared. "
                         f"Use: python3 benchmark/compare_versions.py {args.git_ref} WIP")

    clone_dir = temp_root / sha
    if clone_dir.exists():
        shutil.rmtree(clone_dir)
    clone_dir.parent.mkdir(parents=True, exist_ok=True)
    print(f"Clone {args.git_ref} into {clone_dir}, configure + build")
    _run_shell(["git", "clone", "--quiet", "--no-hardlinks", str(repo_root), str(clone_dir)])
    _run_shell(["git", "checkout", "--quiet", sha], cwd=str(clone_dir))
    metadata = {"git_label": sha, "git_ref": args.git_ref, "built_from_tree": True, **git_state(clone_dir)}

    build_dir = clone_dir / "build" / ("ninja-release" if args.build_type.lower() == "release" else "ninja-debug")
    run_build(clone_dir, build_dir, args.build_type, enable_external_parquet="parquet" in config["external"])
    executables = _find_executables(build_dir, config)

    out_dir = results_root / sha / datetime.now().strftime("%Y%m%d_%H%M%S")
    out_dir.mkdir(parents=True, exist_ok=True)
    return _run_campaign(clone_dir, out_dir, executables, config, metadata, report=True, detail=False)


# ======================================================================
# Sub-command: compare
# ======================================================================

def cmd_compare(args) -> int:
    """Generate a markdown comparison report between two run directories."""
    cmd = [sys.executable, str(Path(__file__).resolve().parent / "report.py"), args.run_dir]
    if args.baseline:
        cmd += ["--baseline", args.baseline]
    if not args.full:
        cmd.append("--summary-only")
    return subprocess.run(cmd).returncode


# ======================================================================
# Sub-command: interleaved
# ======================================================================

def cmd_interleaved(args) -> int:
    """Run interleaved head-to-head pairs, then write one comparison per run type."""
    try:
        run_types = parse_types(args.types)
    except ValueError as exc:
        raise UsageError(str(exc)) from exc
    scripts_dir = Path(__file__).resolve().parent
    root = Path(args.results_root or
                project_root() / "benchmark" / "results" / socket.gethostname() / "interleaved_h2h")
    root = root if root.is_absolute() else project_root() / root

    rc = subprocess.run([
        sys.executable, str(scripts_dir / "run_interleaved_pairs.py"),
        "--baseline-bin", args.baseline_bin, "--candidate-bin", args.candidate_bin,
        "--baseline-label", args.baseline_label, "--candidate-label", args.candidate_label,
        "--types", args.types, "--repetitions", str(args.repetitions),
        "--build-type", args.build_type, "--pin", args.pin, "--order", args.order,
        "--timeout", str(args.timeout), "--results-root", str(root),
    ]).returncode
    if rc == 2:
        return rc   # rejected arguments, nothing was run
    for run_type in run_types:
        rc = subprocess.run([
            sys.executable, str(scripts_dir / "interleaved_compare.py"),
            "--baseline-root", str(root / args.baseline_label),
            "--candidate-root", str(root / args.candidate_label),
            "--run-type", run_type, "--expected-pairs", str(args.repetitions),
        ]).returncode or rc
    return rc


# ======================================================================
# Argument parser
# ======================================================================

def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="benchmark/run.py",
        description="Unified BCSV benchmark CLI",
    )
    sub = parser.add_subparsers(dest="command")

    def add_campaign_options(p) -> None:
        p.add_argument("--repetitions", type=int, default=1)
        p.add_argument("--pin", default="AUTO", help="AUTO (two physical cores), NONE or CPU<id>[,<id>...]")
        p.add_argument("--build-type", default="Release")
        p.add_argument("--external", default="", help="parquet")
        p.add_argument("--macro-profile", default="")
        p.add_argument("--macro-scenario", default="", help="default: baseline; all = every read scenario")
        p.add_argument("--macro-storage", default="all", choices=("all", "flexible", "static"))
        p.add_argument("--macro-codec", default="all", choices=("all", "default", "dense", "zoh", "delta"))
        p.add_argument("--parquet-compression", default="snappy")
        p.add_argument("--parquet-row-group-size", type=int, default=0)
        p.add_argument("--parquet-timeout", type=int, default=1800,
                       help="Parquet lane timeout in seconds (default: 1800)")

    # ---- wip ----
    p_wip = sub.add_parser("wip", help="Run benchmarks against the current working-tree build")
    p_wip.add_argument("--type", default="MACRO-SMALL",
                       help="Comma-separated: MICRO,MACRO-SMALL,MACRO-LARGE (default: MACRO-SMALL)")
    p_wip.add_argument("--git", default="WIP", help="Logical run label")
    p_wip.add_argument("--results", default=None, help="Result base directory")
    p_wip.add_argument("--no-build", action="store_true")
    p_wip.add_argument("--no-report", action="store_true")
    p_wip.add_argument("--languages", default="", help="python,csharp")
    p_wip.add_argument("--detail", action="store_true",
                       help="Show per-profile breakdown in operator summary")
    add_campaign_options(p_wip)
    p_wip.set_defaults(func=cmd_wip)

    # ---- baseline ----
    p_base = sub.add_parser("baseline", help="Clone a git ref, build, and benchmark")
    p_base.add_argument("--git-ref", default="HEAD", help="Git ref to benchmark")
    p_base.add_argument("--types", default="MICRO,MACRO-SMALL", help="Comma-separated types")
    p_base.add_argument("--temp-root", default=None)
    p_base.add_argument("--results-root", default=None)
    add_campaign_options(p_base)
    p_base.set_defaults(func=cmd_baseline)

    # ---- compare ----
    p_cmp = sub.add_parser("compare", help="Generate comparison report between two run dirs")
    p_cmp.add_argument("run_dir", help="Run directory")
    p_cmp.add_argument("--baseline", default=None, help="Baseline run directory")
    p_cmp.add_argument("--full", action="store_true", help="Include detail tables")
    p_cmp.set_defaults(func=cmd_compare)

    # ---- interleaved ----
    p_ilv = sub.add_parser("interleaved", help="Run interleaved head-to-head pairs")
    p_ilv.add_argument("--baseline-bin", required=True)
    p_ilv.add_argument("--candidate-bin", required=True)
    p_ilv.add_argument("--baseline-label", required=True)
    p_ilv.add_argument("--candidate-label", default="WIP")
    p_ilv.add_argument("--types", default="MICRO,MACRO-SMALL")
    p_ilv.add_argument("--repetitions", type=int, default=5)
    p_ilv.add_argument("--results-root", default=None)
    p_ilv.add_argument("--build-type", default="Release")
    p_ilv.add_argument("--pin", default="AUTO", help="AUTO (two physical cores), NONE or CPU<id>[,<id>...]")
    p_ilv.add_argument("--order", choices=("alternate", "ab", "ba"), default="alternate",
                       help="Pair order: alternate AB/BA (default), always A then B, or always B then A")
    p_ilv.add_argument("--timeout", type=int, default=3600,
                       help="Per-process timeout in seconds (default: 3600)")
    p_ilv.set_defaults(func=cmd_interleaved)

    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    if args.command is None:
        parser.print_help()
        return 0
    try:
        return args.func(args)
    except UsageError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as exc:
        print(f"ERROR: {' '.join(map(str, exc.cmd))} failed:\n{(exc.stderr or exc.stdout or '').strip()}",
              file=sys.stderr)
        return 1
    except RuntimeError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
