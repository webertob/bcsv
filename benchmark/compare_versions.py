#!/usr/bin/env python3
"""
Compare several versions of the library with one and the same benchmark harness.

    python3 benchmark/compare_versions.py v1.5.25 WIP
    python3 benchmark/compare_versions.py v1.5.10 v1.5.22 v1.5.25 WIP --rows=200000
    python3 benchmark/compare_versions.py v1.5.25 fix=/path/to/other/checkout

The first version is the baseline. BCSV is header-only, so every version is measured by
compiling the harness of this working tree against the include/ directory of that version,
all with the same compiler, flags and LZ4. The versions then take turns on every profile,
so a slow phase of the machine hits all of them.

By default the baseline takes part a second time as "control". Its deltas are pure
measurement error: a change that is not clearly larger than the control's is not a result.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lib.aggregation import aggregate_macro_payloads, write_json  # noqa: E402
from lib.compare import (  # noqa: E402
    COMPARISON_LEGEND,
    compare,
    comparison_markdown,
    delta_cells,
    largest_changes_markdown,
    summarize_modes,
)
from lib.discovery import git_state, load_json_dict, project_root  # noqa: E402
from lib.platform_info import platform_info  # noqa: E402
from lib.runner import parse_pin, pin_cmd  # noqa: E402
from lib.status import strip_non_ok_rows  # noqa: E402

ROOT = project_root()
CXX = os.environ.get("CXX", "g++")
CC = os.environ.get("CC", "gcc")
FLAGS = ["-O3", "-DNDEBUG"]
# The harness is one large translation unit. Past GCC's default inlining budget, any new function
# can change how unrelated code is inlined, and so shift results that the library did not touch.
GCC_FLAGS = ["--param", "inline-unit-growth=1000"]
CONTROL = "control"


@dataclass
class Version:
    name: str
    tree: Path
    source: dict            # git state of the tree
    binary: Path | None = None


def resolve(spec: str, cache: Path) -> Version:
    """WIP, name=/path/to/tree or a git ref."""
    if spec == "WIP":
        return Version("WIP", ROOT, git_state(ROOT))
    if "=" in spec:
        name, path = spec.split("=", 1)
        tree = Path(path).resolve()
        if not (tree / "include" / "bcsv").is_dir():
            raise ValueError(f"{tree} contains no include/bcsv")
        return Version(name, tree, {"path": str(tree)})
    result = subprocess.run(["git", "rev-parse", "--verify", "--quiet", spec + "^{commit}"],
                            cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    if result.returncode != 0:
        raise ValueError(f"unknown git ref: {spec}")
    sha = result.stdout.strip()
    tree = cache / "trees" / sha
    if not tree.is_dir():
        archive = subprocess.run(["git", "archive", sha, "include", "cmake", "VERSION.txt"],
                                 cwd=ROOT, capture_output=True, check=True).stdout
        tree.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tree.parent) as tmp:
            with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
                tar.extractall(tmp, filter="data")
            shutil.copytree(tmp, tree)
    return Version(spec, tree, {"git_head": sha, "git_dirty": False})


def content_hash(paths: list[Path], extra: str) -> str:
    digest = hashlib.sha256(extra.encode())
    for top in paths:
        for path in sorted(top.rglob("*")) if top.is_dir() else [top]:
            if path.is_file():
                digest.update(str(path.relative_to(top.parent)).encode() + b"\0" + path.read_bytes())
    return digest.hexdigest()[:16]


def compile_checked(cmd: list, log: Path) -> None:
    result = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                            encoding="utf-8", errors="replace")
    log.write_text(" ".join(map(str, cmd)) + "\n" + result.stdout + result.stderr, encoding="utf-8")
    if result.returncode != 0:
        raise RuntimeError(f"compilation failed, see {log}:\n{result.stderr[:2000]}")


def build_lz4(cache: Path, compiler: str) -> list[Path]:
    """The LZ4 copy of this working tree, used by every version."""
    source = ROOT / "include" / "lz4-1.10.0"
    out = cache / "lz4" / content_hash([source], compiler)
    objects = [out / f"{name}.o" for name in ("lz4", "lz4hc", "lz4frame", "xxhash")]
    if not all(o.exists() for o in objects):
        out.mkdir(parents=True, exist_ok=True)
        for obj in objects:
            partial = obj.with_suffix(".tmp.o")
            compile_checked([CC, *FLAGS, "-DXXH_NAMESPACE=LZ4_", "-c", source / f"{obj.stem}.c", "-o", partial],
                            out / f"{obj.stem}.log")
            partial.replace(obj)
    return objects


def build_flags(compiler: str, cxxflags: tuple[str, ...]) -> list[str]:
    """compiler: first line of `$CXX --version`."""
    return [*FLAGS, *([] if "clang" in compiler else GCC_FLAGS), *cxxflags]


def build(version: Version, cache: Path, compiler: str, lz4: list[Path],
          program: str = "bench_macro_datasets", cxxflags: tuple[str, ...] = ()) -> None:
    """Compile a harness program against the version's headers, unless already done."""
    include = version.tree / "include"
    harness = [ROOT / "benchmark" / "src", ROOT / "src" / "shared"]
    number = re.match(r"v?(\d+)\.(\d+)\.(\d+)", version.name) or \
        re.match(r"(\d+)\.(\d+)\.(\d+)", (version.tree / "VERSION.txt").read_text(encoding="utf-8"))
    if number is None:
        raise RuntimeError(f"{version.name}: no version number in VERSION.txt")
    flags = build_flags(compiler, cxxflags)
    out = cache / "bin" / content_hash([include / "bcsv", *harness], f"{compiler} {flags} {number[0]}")
    version.binary = out / program
    if version.binary.exists():
        return
    header = (version.tree / "cmake" / "version.h.in").read_text(encoding="utf-8")
    for key, value in (("MAJOR", number[1]), ("MINOR", number[2]), ("PATCH", number[3]),
                       ("STRING", ".".join(number.groups()))):
        header = header.replace(f"@VERSION_{key}@", value)
    (out / "gen" / "bcsv").mkdir(parents=True, exist_ok=True)
    (out / "gen" / "bcsv" / "version_generated.h").write_text(header, encoding="utf-8")

    started = time.time()
    partial = out / f"partial_{id(version)}"   # two names can stand for the same sources
    compile_checked([CXX, "-std=c++20", *flags, "-DBCSV_HAS_BATCH_CODEC=1", "-DXXH_INLINE_ALL",
                     "-I", out / "gen", "-I", include, "-I", include / "xxHash-0.8.3",
                     "-I", ROOT / "include" / "lz4-1.10.0", *(arg for h in harness for arg in ("-I", h)),
                     harness[0] / f"{program}.cpp", *lz4, "-o", partial, "-lpthread"],
                    out / f"{program}.log")
    partial.replace(version.binary)
    print(f"  built {version.name} in {time.time() - started:.0f} s", flush=True)


def turn_order(count: int, repetition: int, profile_index: int) -> list[int]:
    """Every version starts equally often, and neighbours swap in every second repetition."""
    first = (repetition + profile_index) % count
    order = [(first + i) % count for i in range(count)]
    return order[::-1] if repetition % 2 else order


def measure(versions: list[Version], profiles: list[str], args, cpus: list[int]) -> tuple[dict, list[str]]:
    """{version name: [payload per repetition]} and the failures."""
    payloads = {v.name: [{"results": []} for _ in range(args.repetitions)] for v in versions}
    failures = []
    with tempfile.TemporaryDirectory(prefix="bcsv_versions_") as tmp:
        output = Path(tmp) / "result.json"
        for rep in range(args.repetitions):
            started = time.time()
            for index, profile in enumerate(profiles):
                for i in turn_order(len(versions), rep, index):
                    version = versions[i]
                    output.unlink(missing_ok=True)
                    cmd = [str(version.binary), f"--profile={profile}", f"--rows={args.rows}",
                           f"--iterations={args.iterations}", f"--storage={args.storage}",
                           f"--codec={args.codec}", f"--data={args.data}", "--quiet", f"--output={output}"]
                    if rep:
                        cmd.append("--no-validate")   # the files are the same in every repetition
                    result = subprocess.run(pin_cmd(cmd, cpus), capture_output=True, text=True,
                                            encoding="utf-8")
                    payload = strip_non_ok_rows(load_json_dict(output))
                    if result.returncode != 0 or not payload.get("results"):
                        failures.append(f"{version.name}, {profile}, repetition {rep + 1}: "
                                        f"exit code {result.returncode} {result.stderr.strip()[-300:]}")
                    payloads[version.name][rep]["results"] += payload.get("results", [])
            print(f"  repetition {rep + 1}/{args.repetitions}: {time.time() - started:.0f} s", flush=True)
    return payloads, failures


def newest_against_all(versions: list[Version], payloads: dict) -> list[str]:
    """One table per metric: the last version relative to every other one."""
    rows = {name: [p["results"] for p in reps] for name, reps in payloads.items()}
    names = [v.name for v in versions if v.name != CONTROL]
    newest = names[-1]
    columns = {f"vs {name}": compare(rows[name], rows[newest]) for name in names[:-1]}
    if CONTROL in rows:
        columns[CONTROL] = compare(rows[names[0]], rows[CONTROL])
    lines = [f"## {newest} relative to every other version", "",
             "Median over the profiles of the per-profile change; positive = "
             f"{newest} is slower. *{CONTROL}* is what this measurement shows for no change at all.", ""]
    modes = list(dict.fromkeys(r.mode for results in columns.values() for r in results))
    for label in ("write", "read"):
        lines += [f"| {label.capitalize()} | " + " | ".join(columns) + " |", "|------|" + "--:|" * len(columns)]
        for mode in modes:
            cells = []
            for results in columns.values():
                result = next((r for r in results if r.mode == mode), None)
                cells.append("—" if result is None else "not comparable" if result.problem
                             else delta_cells(result.deltas.get(label))[0])
            lines.append(f"| {mode} | " + " | ".join(cells) + " |")
        lines.append("")
    return lines


def report(versions: list[Version], payloads: dict, failures: list[str], header: list[str]) -> str:
    lines = ["# BCSV version comparison", "", *header, ""]
    if failures:
        lines += [f"**{len(failures)} failed measurement(s) are missing below:**", "",
                  *(f"- {f}" for f in failures), ""]
    lines += ["## Medians over the profiles", "",
              "| Version | Mode | Codec | Size vs CSV | Write (krows/s) | Read (krows/s) |",
              "|---------|------|-------|------------:|----------------:|---------------:|"]
    for version in versions:
        for e in summarize_modes(aggregate_macro_payloads(payloads[version.name], "MACRO")["results"]):
            ratio = "—" if e["ratio_median"] is None else f"{e['ratio_median']:.3f}"
            speeds = ["—" if e[k] is None else f"{e[k] / 1000:,.0f}" for k in ("write_median", "read_median")]
            lines.append(f"| {version.name} | {e['mode']} | {e['identity']} | {ratio} | {' | '.join(speeds)} |")
    baseline = versions[0].name
    lines += ["", *newest_against_all(versions, payloads)]
    lines += [f"## Changes relative to {baseline}", "", COMPARISON_LEGEND, ""]
    for version in versions[1:]:
        results = compare([p["results"] for p in payloads[baseline]], [p["results"] for p in payloads[version.name]])
        title = f"{version.name} ({baseline} again: measurement error)" if version.name == CONTROL else version.name
        lines += [f"### {title}", ""] + comparison_markdown(results) + largest_changes_markdown(results, 5)
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("versions", nargs="+", metavar="VERSION",
                        help="git ref, WIP or name=/path/to/tree; the first one is the baseline")
    parser.add_argument("--rows", type=int, default=200_000)
    parser.add_argument("--repetitions", type=int, default=5, help="interleaved repetitions (default: 5)")
    parser.add_argument("--iterations", type=int, default=3, help="passes per process, fastest counts (default: 3)")
    parser.add_argument("--profiles", default="", help="comma-separated (default: all)")
    parser.add_argument("--storage", default="flexible", choices=("all", "flexible", "static"),
                        help="all also measures CSV, needed for sizes relative to CSV (default: flexible)")
    parser.add_argument("--codec", default="all", choices=("all", "default", "dense", "zoh", "delta"))
    parser.add_argument("--data", default="timeseries", choices=("timeseries", "volatile"))
    parser.add_argument("--pin", default="AUTO", help="AUTO (two physical cores), NONE or CPU<id>[,<id>...]")
    parser.add_argument("--no-control", action="store_true", help="do not measure the baseline twice")
    parser.add_argument("--out", default=None,
                        help="result directory (default: benchmark/results/<host>/compare_versions/<time>)")
    parser.add_argument("--build-cache", default=str(ROOT / "build" / "compare_versions"))
    parser.add_argument("--program", default="bench_macro_datasets",
                        choices=("bench_macro_datasets", "bench_gate_workloads"), help="harness to measure")
    parser.add_argument("--cxxflags", default="",
                        help="extra compiler flags for every version, e.g. --cxxflags='-falign-functions=64'")
    parser.add_argument("--build-only", action="store_true",
                        help="compile into the cache and stop, so that a later run only measures")
    parser.add_argument("-j", "--jobs", type=int, default=4, help="parallel compilations (default: 4)")
    args = parser.parse_args()

    cache = Path(args.build_cache).resolve()
    cxxflags = tuple(args.cxxflags.split())
    try:
        cpus = parse_pin(args.pin)
        versions = [resolve(spec, cache) for spec in args.versions]
        if not args.no_control:
            versions.append(Version(CONTROL, versions[0].tree, versions[0].source))
        if len({v.name for v in versions}) != len(versions) or len(versions) < 2:
            raise ValueError("give at least two versions with different names"
                             f" ('{CONTROL}' is reserved unless --no-control)")
        if min(args.rows, args.repetitions, args.iterations, args.jobs) < 1:
            raise ValueError("--rows, --repetitions, --iterations and --jobs must be >= 1")
    except ValueError as exc:
        parser.error(str(exc))

    compiler = subprocess.run([CXX, "--version"], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", check=True).stdout.splitlines()[0]
    print(f"Build with {compiler} (cache: {cache})", flush=True)
    # The control shares its binary with the baseline.
    unique = versions if args.no_control else versions[:-1]
    try:
        lz4 = build_lz4(cache, compiler)
        with ThreadPoolExecutor(args.jobs) as pool:
            list(pool.map(lambda v: build(v, cache, compiler, lz4, args.program, cxxflags), unique))
    except (RuntimeError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    if args.build_only:
        return 0
    if not args.no_control:
        versions[-1].binary = versions[0].binary

    known = subprocess.run([str(versions[0].binary), "--list"], capture_output=True, text=True,
                           encoding="utf-8", check=True).stdout.split()
    profiles = [p.strip() for p in args.profiles.split(",") if p.strip()] or known
    if set(profiles) - set(known):
        parser.error(f"unknown profile(s): {', '.join(sorted(set(profiles) - set(known)))}")

    print(f"Measure {len(profiles)} profiles × {args.repetitions} repetitions on CPUs {cpus or 'not pinned'}", flush=True)
    started = time.time()
    payloads, failures = measure(versions, profiles, args, cpus)

    host = {k: v for k, v in platform_info().items() if k != "hostname"}
    header = [f"{host['cpu_model']}, {compiler}, `{' '.join(build_flags(compiler, cxxflags))}`, CPUs {', '.join(map(str, cpus)) or 'not pinned'}.",
              f"{len(profiles)} profiles × {args.rows:,} rows ({args.data}), {args.repetitions} interleaved repetitions, "
              f"fastest of {args.iterations} passes each; {(time.time() - started) / 60:.1f} minutes."]
    text = report(versions, payloads, failures, header)

    out = Path(args.out) if args.out else (ROOT / "benchmark" / "results" / socket.gethostname() /
                                           "compare_versions" / f"{datetime.now():%Y%m%d_%H%M%S}")
    out.mkdir(parents=True, exist_ok=True)
    write_json(out / "versions.json", {
        "host": host, "compiler": compiler, "flags": build_flags(compiler, cxxflags), "pin_cpus": cpus,
        "options": {k: v for k, v in vars(args).items() if k not in ("out", "build_cache", "jobs")},
        "harness": git_state(ROOT), "versions": {v.name: v.source for v in versions},
        "failures": failures, "payloads": payloads,
    })
    (out / "comparison.md").write_text(text, encoding="utf-8")
    print("\n" + text + f"\nWritten: {out}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
