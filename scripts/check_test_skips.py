#!/usr/bin/env python3
# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Release-gate skip audit: fail on unexpected skips, deselection and stale allowlist entries.

Inputs are the XML reports written directly by the test runners:

* ``bcsv_gtest --gtest_output=xml:<file>`` -- the gtest XML lists every
  reportable test. ``GTEST_SKIP()`` exits 0, so CTest's JUnit output reports
  those tests as *Passed*; gtest's own XML has the ``<skipped>`` element and
  the ``status="notrun"``/``result="suppressed"`` attributes needed here.
* ``python -m pytest ... --junitxml=<file>`` per suite -- pytest's JUnit XML
  lists every selected test, including skipped ones. A deselected test (for
  example ``PYTEST_ADDOPTS=-k 'not zstd'``) is simply absent, so the selected
  test count is compared against the manifest.

The manifest (``tests/known_skips.txt``) is keyed by platform/config profile
(``windows-release``, ``linux-release``, ``sanitizer``) and holds, per profile:

    require <suite>              required input: gtest or a pytest suite name
    expect <suite> <count>       exact expected number of tests (deselection check)
    skip gtest <node-id or glob> | <reason>
    skip pytest <node-id or glob> | <reason>

Checks:

* any failed test in either XML;
* gtest tests that were not run (``--gtest_filter`` deselection) or disabled;
* unexpected skips (no matching ``skip`` entry for the profile);
* stale allowlist entries (an entry that matches no observed skip);
* missing required suites and test-count mismatches (deselection).

Node IDs: gtest ``<classname>.<name>`` (e.g. ``S.T`` or
``PacketCodecs/PacketInterruptedFileTest.Footer/Packet_Flat``); pytest
``<classname>::<name>`` from JUnit XML (e.g.
``tests.integration.test_cli_tools.TestFileModes::test_new_and_replaced_files``).
Patterns use ``fnmatch`` (``*``, ``?``); prefer exact node IDs.

Usage:

    python3 scripts/check_test_skips.py --profile windows-release \\
        --manifest tests/known_skips.txt \\
        --gtest-xml logs/gtest.xml \\
        --junit pytest_cli_tools=logs/pytest_cli_tools.xml \\
        --junit pytest_versions=logs/pytest_versions.xml ...

    python3 scripts/check_test_skips.py --self-test

Exit codes: 0 pass, 1 gate failure, 2 usage or parse error.
"""

from __future__ import annotations

import argparse
import contextlib
import fnmatch
import io
import sys
import tempfile
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

DEFAULT_MANIFEST = Path(__file__).resolve().parent.parent / "tests" / "known_skips.txt"


class GateError(Exception):
    """Manifest or report cannot be read; a configuration/usage error."""


@dataclass
class SkipEntry:
    profile: str
    kind: str          # "gtest" or "pytest"
    pattern: str
    reason: str


@dataclass
class Profile:
    name: str
    required: List[str] = field(default_factory=list)
    expected: Dict[str, int] = field(default_factory=dict)
    skips: List[SkipEntry] = field(default_factory=list)


@dataclass
class GtestSummary:
    total: int = 0
    executed: int = 0
    disabled: int = 0
    failures: List[str] = field(default_factory=list)
    notrun: List[str] = field(default_factory=list)
    skips: List[Tuple[str, str]] = field(default_factory=list)


@dataclass
class PytestSuiteSummary:
    total: int = 0
    failures: List[str] = field(default_factory=list)
    skips: List[Tuple[str, str]] = field(default_factory=list)


# ---------------------------------------------------------------------------
# Manifest


def load_manifest(path: Path) -> Dict[str, Profile]:
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise GateError(f"cannot read manifest {path}: {exc}") from exc
    profiles: Dict[str, Profile] = {}
    current: Optional[Profile] = None
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            name = line[1:-1].strip()
            if not name:
                raise GateError(f"{path}:{lineno}: empty profile name")
            if name in profiles:
                raise GateError(f"{path}:{lineno}: duplicate profile [{name}]")
            current = profiles[name] = Profile(name)
            continue
        if current is None:
            raise GateError(f"{path}:{lineno}: directive before any [profile] section")
        parts = line.split(None, 2)
        directive = parts[0]
        if directive == "require":
            if len(parts) != 2:
                raise GateError(f"{path}:{lineno}: expected 'require <suite>'")
            current.required.append(parts[1])
        elif directive == "expect":
            if len(parts) != 3:
                raise GateError(f"{path}:{lineno}: expected 'expect <suite> <count>'")
            try:
                count = int(parts[2])
            except ValueError as exc:
                raise GateError(f"{path}:{lineno}: count is not an integer: {parts[2]!r}") from exc
            if count < 0:
                raise GateError(f"{path}:{lineno}: negative expected count")
            current.expected[parts[1]] = count
        elif directive == "skip":
            if "|" not in line:
                raise GateError(f"{path}:{lineno}: 'skip' needs '| <reason>'")
            left, reason = line.split("|", 1)
            reason = reason.strip()
            if not reason:
                raise GateError(f"{path}:{lineno}: 'skip' entry has no reason")
            tokens = left.split()
            if len(tokens) != 3 or tokens[1] not in ("gtest", "pytest"):
                raise GateError(f"{path}:{lineno}: expected 'skip gtest|pytest <node-id-or-glob> | <reason>'")
            current.skips.append(SkipEntry(current.name, tokens[1], tokens[2], reason))
        else:
            raise GateError(f"{path}:{lineno}: unknown directive {directive!r}")
    return profiles


# ---------------------------------------------------------------------------
# XML reports


def _int_attr(element: ET.Element, name: str) -> int:
    value = element.get(name)
    if value is None:
        return 0
    try:
        return int(value)
    except ValueError:
        return 0


def parse_gtest_xml(path: Path) -> GtestSummary:
    try:
        root = ET.parse(str(path)).getroot()
    except (OSError, ET.ParseError) as exc:
        raise GateError(f"cannot parse gtest XML {path}: {exc}") from exc
    if root.tag not in ("testsuites", "testsuite"):
        raise GateError(f"{path}: root element is <{root.tag}>, expected <testsuites>")

    summary = GtestSummary()
    suites = [root] if root.tag == "testsuite" else list(root.findall("testsuite"))
    summary.disabled = _int_attr(root, "disabled")
    case_count = 0
    for suite in suites:
        suite_name = suite.get("name", "")
        for case in suite.findall("testcase"):
            case_count += 1
            classname = case.get("classname") or suite_name
            name = case.get("name", "")
            node_id = f"{classname}.{name}" if classname else name
            status = case.get("status", "run")
            result = case.get("result")
            ran = status == "run" and result != "suppressed"
            if ran:
                summary.executed += 1
            else:
                summary.notrun.append(node_id)
            failures = case.findall("failure")
            if failures:
                summary.failures.append(node_id)
            elif case.get("result") == "skipped" or case.findall("skipped"):
                skipped = case.findall("skipped")
                message = ""
                if skipped:
                    message = skipped[0].get("message", "") or (skipped[0].text or "")
                summary.skips.append((node_id, " ".join(message.split())))
    summary.total = _int_attr(root, "tests") or case_count
    return summary


def parse_junit_xml(path: Path) -> PytestSuiteSummary:
    try:
        root = ET.parse(str(path)).getroot()
    except (OSError, ET.ParseError) as exc:
        raise GateError(f"cannot parse pytest JUnit XML {path}: {exc}") from exc
    summary = PytestSuiteSummary()
    for case in root.iter("testcase"):
        summary.total += 1
        classname = case.get("classname", "")
        name = case.get("name", "")
        node_id = f"{classname}::{name}" if classname else name
        if case.find("failure") is not None or case.find("error") is not None:
            summary.failures.append(node_id)
        skipped = case.find("skipped")
        if skipped is not None:
            message = skipped.get("message", "") or ""
            if not message and skipped.text:
                message = skipped.text
            if not classname and message.startswith("collection skipped"):
                # e.g. pytest.importorskip() at module level: the whole module
                # is reported as one skipped pseudo-test named by its module path.
                message = f"collection skipped: {name}"
                node_id = name
            summary.skips.append((node_id, " ".join(message.split())))
    return summary


# ---------------------------------------------------------------------------
# Audit


def _matches(entries: Sequence[SkipEntry], node_id: str) -> bool:
    return any(fnmatch.fnmatchcase(node_id, entry.pattern) for entry in entries)


def evaluate(profile: Profile,
             gtest: Optional[GtestSummary],
             junit: Dict[str, PytestSuiteSummary]) -> Tuple[List[str], List[str]]:
    """Returns (problems, summary lines)."""
    problems: List[str] = []
    lines: List[str] = []

    if "gtest" in profile.required and gtest is None:
        problems.append("missing required suite 'gtest': pass --gtest-xml <file>")

    if gtest is not None:
        lines.append(
            f"gtest: {gtest.total} tests, {gtest.executed} ran, "
            f"{len(gtest.failures)} failed, {len(gtest.skips)} skipped, "
            f"{len(gtest.notrun)} not run")
        for node_id in gtest.failures:
            problems.append(f"gtest failure: {node_id}")
        if gtest.disabled:
            problems.append(
                f"gtest: {gtest.disabled} disabled test(s) are not reported as skips; "
                "run them or remove the DISABLED_ prefix")
        for node_id in gtest.notrun[:20]:
            problems.append(
                f"gtest test not run (deselected by --gtest_filter or sharded?): {node_id}")
        if len(gtest.notrun) > 20:
            problems.append(f"gtest: {len(gtest.notrun) - 20} more tests not run")
        expected = profile.expected.get("gtest")
        if expected is not None and (gtest.total != expected or gtest.executed != expected):
            problems.append(
                f"gtest count mismatch: manifest expects {expected}, XML reports "
                f"{gtest.total} tests / {gtest.executed} ran "
                "(deselection by --gtest_filter or a changed test set)")
        entries = [s for s in profile.skips if s.kind == "gtest"]
        for node_id, message in gtest.skips:
            if not _matches(entries, node_id):
                problems.append(f"unexpected gtest skip: {node_id}: {message}")
        for entry in entries:
            if not any(fnmatch.fnmatchcase(node_id, entry.pattern) for node_id, _ in gtest.skips):
                problems.append(
                    f"stale allowlist entry for [{profile.name}]: gtest {entry.pattern} "
                    f"({entry.reason}) matches no observed skip")

    required_pytest = [suite for suite in profile.required if suite != "gtest"]
    missing_suites = [suite for suite in required_pytest if suite not in junit]
    for suite in missing_suites:
        problems.append(f"missing required suite '{suite}': pass --junit {suite}=<file>")

    pytest_skips: List[Tuple[str, str]] = []
    for suite, summary in sorted(junit.items()):
        lines.append(
            f"pytest {suite}: {summary.total} tests, "
            f"{len(summary.failures)} failed, {len(summary.skips)} skipped")
        for node_id in summary.failures:
            problems.append(f"pytest failure in {suite}: {node_id}")
        pytest_skips.extend(summary.skips)
        expected = profile.expected.get(suite)
        if expected is not None and summary.total != expected:
            hint = ""
            if summary.total < expected:
                hint = (" (deselection: PYTEST_ADDOPTS/-k, --deselect, or a module "
                        "skipped at collection)")
            elif summary.total > expected:
                hint = " (new tests? update the manifest expectation)"
            problems.append(
                f"pytest suite {suite} count mismatch: manifest expects {expected}, "
                f"report has {summary.total}{hint}")

    if junit:
        entries = [s for s in profile.skips if s.kind == "pytest"]
        for node_id, message in pytest_skips:
            if not _matches(entries, node_id):
                problems.append(f"unexpected pytest skip: {node_id}: {message}")
        if not missing_suites:
            for entry in entries:
                if not any(fnmatch.fnmatchcase(node_id, entry.pattern) for node_id, _ in pytest_skips):
                    problems.append(
                        f"stale allowlist entry for [{profile.name}]: pytest {entry.pattern} "
                        f"({entry.reason}) matches no observed skip")

    return problems, lines


def run_gate(profile_name: str, manifest_path: Path,
             gtest_xml: Optional[Path],
             junit_paths: Dict[str, Path]) -> Tuple[int, List[str]]:
    """Loads inputs and evaluates the profile. Returns (exit code, output lines)."""
    output: List[str] = []
    try:
        profiles = load_manifest(manifest_path)
        if profile_name not in profiles:
            known = ", ".join(sorted(profiles)) or "none"
            raise GateError(f"profile [{profile_name}] not found in {manifest_path} (known: {known})")
        profile = profiles[profile_name]
        gtest = parse_gtest_xml(gtest_xml) if gtest_xml is not None else None
        junit = {suite: parse_junit_xml(path) for suite, path in sorted(junit_paths.items())}
    except GateError as exc:
        return 2, [f"ERROR: {exc}"]

    problems, lines = evaluate(profile, gtest, junit)
    output.append(f"Profile: {profile.name} (manifest {manifest_path})")
    output.extend(lines)
    for entry in profile.skips:
        output.append(f"allowlist {entry.kind}: {entry.pattern} -- {entry.reason}")
    for problem in problems:
        output.append(f"ERROR: {problem}")
    if problems:
        output.append(f"RESULT: FAIL ({len(problems)} problem(s))")
        return 1, output
    output.append("RESULT: PASS")
    return 0, output


# ---------------------------------------------------------------------------
# Self-test


def _gtest_xml_string(cases: Sequence[str], total: Optional[int] = None,
                      skipped: int = 0, disabled: int = 0) -> str:
    count = len(cases) if total is None else total
    body = "\n".join(f"    {case}" for case in cases)
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        f'<testsuites tests="{count}" failures="0" disabled="{disabled}" errors="0" name="AllTests">\n'
        f'  <testsuite name="S" tests="{count}" failures="0" disabled="{disabled}" '
        f'skipped="{skipped}" errors="0">\n{body}\n  </testsuite>\n</testsuites>\n')


def _junit_xml_string(cases: Sequence[str], tests: Optional[int] = None,
                      skipped: int = 0, failures: int = 0) -> str:
    count = len(cases) if tests is None else tests
    body = "\n".join(f"    {case}" for case in cases)
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        f'<testsuites name="pytest tests"><testsuite name="pytest" errors="0" '
        f'failures="{failures}" skipped="{skipped}" tests="{count}" time="0.01">\n'
        f"{body}\n</testsuite></testsuites>\n")


def _run_fixture(work: Path, name: str, manifest: str, gtest_xml: Optional[str],
                 junit: Dict[str, str], extra_args: Optional[List[str]] = None
                 ) -> Tuple[int, str]:
    directory = work / name
    directory.mkdir(parents=True, exist_ok=True)
    manifest_path = directory / "known_skips.txt"
    manifest_path.write_text(manifest, encoding="utf-8")
    argv = ["--profile", "selftest", "--manifest", str(manifest_path)]
    if gtest_xml is not None:
        gtest_path = directory / "gtest.xml"
        gtest_path.write_text(gtest_xml, encoding="utf-8")
        argv += ["--gtest-xml", str(gtest_path)]
    for suite, text in junit.items():
        path = directory / f"{suite}.xml"
        path.write_text(text, encoding="utf-8")
        argv += ["--junit", f"{suite}={path}"]
    argv += extra_args or []
    captured = io.StringIO()
    with contextlib.redirect_stdout(captured):
        code = main(argv)
    return code, captured.getvalue()


def run_self_test() -> int:
    base_manifest = (
        "# synthetic self-test manifest\n"
        "[selftest]\n"
        "require gtest\n"
        "require suite_a\n"
        "expect gtest 2\n"
        "expect suite_a 2\n"
    )
    ok_gtest = _gtest_xml_string([
        '<testcase name="T1" status="run" result="completed" classname="S" />',
        '<testcase name="T2" status="run" result="completed" classname="S" />',
    ])
    ok_junit = _junit_xml_string([
        '<testcase classname="pkg.mod" name="test_a" time="0.01" />',
        '<testcase classname="pkg.mod.TestC" name="test_b[p]" time="0.01" />',
    ])
    skipped_gtest = _gtest_xml_string([
        '<testcase name="T1" status="run" result="completed" classname="S" />',
        '<testcase name="T2" status="run" result="skipped" classname="S">'
        '<skipped message="platform limit">platform limit</skipped></testcase>',
    ], skipped=1)
    skipped_junit = _junit_xml_string([
        '<testcase classname="pkg.mod" name="test_a" time="0.01" />',
        '<testcase classname="pkg.mod.TestC" name="test_b[p]" time="0.01">'
        '<skipped type="pytest.skip" message="needs POSIX">needs POSIX</skipped></testcase>',
    ], skipped=1)

    fixtures = [
        ("all_green", base_manifest, ok_gtest, {"suite_a": ok_junit}, 0, []),
        ("allowlisted_skips",
         base_manifest +
         "skip gtest S.T2 | platform limit\n"
         "skip pytest pkg.mod.TestC::test_b* | needs POSIX\n",
         skipped_gtest, {"suite_a": skipped_junit}, 0, ["RESULT: PASS"]),
        ("injected_gtest_skip", base_manifest, skipped_gtest, {"suite_a": ok_junit},
         1, ["unexpected gtest skip: S.T2"]),
        ("injected_pytest_skip", base_manifest, ok_gtest, {"suite_a": skipped_junit},
         1, ["unexpected pytest skip: pkg.mod.TestC::test_b[p]"]),
        ("deselection", base_manifest, ok_gtest,
         {"suite_a": _junit_xml_string([
             '<testcase classname="pkg.mod" name="test_a" time="0.01" />'])},
         1, ["count mismatch", "deselection"]),
        ("gtest_filtered_deselection", base_manifest, _gtest_xml_string([
            '<testcase name="T1" status="run" result="completed" classname="S" />',
            '<testcase name="T2" status="notrun" result="suppressed" classname="S" />',
        ]), {"suite_a": ok_junit}, 1, ["not run (deselected"]),
        ("missing_suite", base_manifest, ok_gtest, {}, 1, ["missing required suite 'suite_a'"]),
        ("stale_allowlist_entry",
         base_manifest + "skip gtest S.Gone | no longer skips\n",
         ok_gtest, {"suite_a": ok_junit}, 1, ["stale allowlist entry", "S.Gone"]),
        ("gtest_failure", base_manifest, _gtest_xml_string([
            '<testcase name="T1" status="run" result="completed" classname="S" />',
            '<testcase name="T2" status="run" result="completed" classname="S">'
            '<failure message="boom">boom</failure></testcase>',
        ]), {"suite_a": ok_junit}, 1, ["gtest failure: S.T2"]),
        ("pytest_failure", base_manifest, ok_gtest, {"suite_a": _junit_xml_string([
            '<testcase classname="pkg.mod" name="test_a" time="0.01" />',
            '<testcase classname="pkg.mod.TestC" name="test_b[p]" time="0.01">'
            '<failure message="boom">boom</failure></testcase>',
        ], failures=1)}, 1, ["pytest failure in suite_a: pkg.mod.TestC::test_b[p]"]),
        ("collection_skipped_module", base_manifest, ok_gtest, {"suite_a": _junit_xml_string([
            '<testcase classname="" name="tests.integration.test_parquet_tools" time="0.0">'
            '<skipped message="collection skipped">could not import pybcsv</skipped></testcase>',
        ], skipped=1)}, 1, ["collection skipped", "count mismatch"]),
        ("bad_manifest", "[selftest]\nbogus directive\n", ok_gtest, {"suite_a": ok_junit},
         2, ["unknown directive"]),
        ("unknown_profile", base_manifest, ok_gtest, {"suite_a": ok_junit}, 2,
         ["profile [nope] not found"], ["--profile", "nope"]),
    ]

    failures = 0
    with tempfile.TemporaryDirectory(prefix="check_test_skips_selftest_") as tmp:
        work = Path(tmp)
        for fixture in fixtures:
            name, manifest, gtest_xml, junit, want_code, want_text = fixture[:6]
            extra = fixture[6] if len(fixture) > 6 else None
            code, output = _run_fixture(work, name, manifest, gtest_xml, junit, extra)
            missing = [text for text in want_text if text not in output]
            if code != want_code or missing:
                failures += 1
                print(f"self-test {name}: FAIL (exit {code}, wanted {want_code}; "
                      f"missing {missing})")
                print(output)
            else:
                print(f"self-test {name}: ok")
    if failures:
        print(f"SELF-TEST: FAIL ({failures} case(s))")
        return 1
    print("SELF-TEST: PASS")
    return 0


# ---------------------------------------------------------------------------
# CLI


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Fail on unexpected test skips, deselection, missing suites and stale allowlist entries.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)
    parser.add_argument("--self-test", action="store_true",
                        help="run the built-in synthetic fixture self-test and exit")
    parser.add_argument("--profile", help="manifest profile, e.g. windows-release")
    parser.add_argument("--manifest", default=str(DEFAULT_MANIFEST),
                        help=f"allowlist manifest (default: {DEFAULT_MANIFEST})")
    parser.add_argument("--gtest-xml", help="XML written by bcsv_gtest --gtest_output=xml:<file>")
    parser.add_argument("--junit", action="append", default=[], metavar="SUITE=FILE",
                        help="pytest JUnit XML for <suite> (repeatable; <suite> is a manifest name)")
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.self_test:
        return run_self_test()
    if not args.profile:
        parser.error("--profile is required (or use --self-test)")
    junit_paths: Dict[str, Path] = {}
    for item in args.junit:
        if "=" not in item:
            parser.error(f"--junit expects SUITE=FILE, got {item!r}")
        suite, _, file = item.partition("=")
        if not suite or not file:
            parser.error(f"--junit expects SUITE=FILE, got {item!r}")
        if suite in junit_paths:
            parser.error(f"--junit suite {suite!r} given twice")
        junit_paths[suite] = Path(file)
    gtest_xml = Path(args.gtest_xml) if args.gtest_xml else None
    code, output = run_gate(args.profile, Path(args.manifest), gtest_xml, junit_paths)
    for line in output:
        print(line)
    return code


if __name__ == "__main__":
    sys.exit(main())
