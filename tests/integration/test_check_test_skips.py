"""Self-tests of scripts/check_test_skips.py with synthetic gtest/pytest XML.

Needs no build and no test tools: the fixtures are XML strings in a tmp_path.
"""

import contextlib
import importlib.util
import io
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "scripts" / "check_test_skips.py"

_spec = importlib.util.spec_from_file_location("check_test_skips", SCRIPT)
check = importlib.util.module_from_spec(_spec)
sys.modules["check_test_skips"] = check
_spec.loader.exec_module(check)

MANIFEST = """# synthetic
[selftest]
require gtest
require suite_a
expect gtest 2
expect suite_a 2
"""

GTEST_OK = """<?xml version="1.0" encoding="UTF-8"?>
<testsuites tests="2" failures="0" disabled="0" errors="0" name="AllTests">
  <testsuite name="S" tests="2" failures="0" disabled="0" skipped="0" errors="0">
    <testcase name="T1" status="run" result="completed" classname="S" />
    <testcase name="T2" status="run" result="completed" classname="S" />
  </testsuite>
</testsuites>
"""

GTEST_SKIPPED = """<?xml version="1.0" encoding="UTF-8"?>
<testsuites tests="2" failures="0" disabled="0" errors="0" name="AllTests">
  <testsuite name="S" tests="2" failures="0" disabled="0" skipped="1" errors="0">
    <testcase name="T1" status="run" result="completed" classname="S" />
    <testcase name="T2" status="run" result="skipped" classname="S">
      <skipped message="platform limit">platform limit</skipped>
    </testcase>
  </testsuite>
</testsuites>
"""

JUNIT_OK = """<?xml version="1.0" encoding="utf-8"?>
<testsuites name="pytest tests"><testsuite name="pytest" errors="0" failures="0" skipped="0" tests="2">
  <testcase classname="pkg.mod" name="test_a" time="0.01" />
  <testcase classname="pkg.mod.TestC" name="test_b[p]" time="0.01" />
</testsuite></testsuites>
"""

JUNIT_SKIPPED = """<?xml version="1.0" encoding="utf-8"?>
<testsuites name="pytest tests"><testsuite name="pytest" errors="0" failures="0" skipped="1" tests="2">
  <testcase classname="pkg.mod" name="test_a" time="0.01" />
  <testcase classname="pkg.mod.TestC" name="test_b[p]" time="0.01">
    <skipped type="pytest.skip" message="needs POSIX">needs POSIX</skipped>
  </testcase>
</testsuite></testsuites>
"""

JUNIT_DESELECTED = """<?xml version="1.0" encoding="utf-8"?>
<testsuites name="pytest tests"><testsuite name="pytest" errors="0" failures="0" skipped="0" tests="1">
  <testcase classname="pkg.mod" name="test_a" time="0.01" />
</testsuite></testsuites>
"""


def run_script(tmp_path, manifest, gtest=GTEST_OK, junit=None, extra=None):
    manifest_path = tmp_path / "known_skips.txt"
    manifest_path.write_text(manifest, encoding="utf-8")
    argv = ["--profile", "selftest", "--manifest", str(manifest_path)]
    if gtest is not None:
        gtest_path = tmp_path / "gtest.xml"
        gtest_path.write_text(gtest, encoding="utf-8")
        argv += ["--gtest-xml", str(gtest_path)]
    for suite, text in (junit or {}).items():
        path = tmp_path / f"{suite}.xml"
        path.write_text(text, encoding="utf-8")
        argv += ["--junit", f"{suite}={path}"]
    argv += extra or []
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = check.main(argv)
    return code, out.getvalue()


def test_all_green_passes(tmp_path):
    """All-green synthetic reports pass the gate script."""
    code, out = run_script(tmp_path, MANIFEST, junit={"suite_a": JUNIT_OK})
    assert code == 0, out
    assert "RESULT: PASS" in out


def test_allowlisted_gtest_and_pytest_skips_pass(tmp_path):
    manifest = MANIFEST + (
        "skip gtest S.T2 | platform limit\n"
        "skip pytest pkg.mod.TestC::test_b* | needs POSIX\n")
    code, out = run_script(tmp_path, manifest, gtest=GTEST_SKIPPED,
                           junit={"suite_a": JUNIT_SKIPPED})
    assert code == 0, out
    assert "RESULT: PASS" in out


def test_unexpected_gtest_skip_fails(tmp_path):
    code, out = run_script(tmp_path, MANIFEST, gtest=GTEST_SKIPPED,
                           junit={"suite_a": JUNIT_OK})
    assert code == 1
    assert "unexpected gtest skip: S.T2: platform limit" in out


def test_unexpected_pytest_skip_fails(tmp_path):
    code, out = run_script(tmp_path, MANIFEST, gtest=GTEST_OK,
                           junit={"suite_a": JUNIT_SKIPPED})
    assert code == 1
    assert "unexpected pytest skip: pkg.mod.TestC::test_b[p]" in out


def test_deselection_fails_on_count_mismatch(tmp_path):
    code, out = run_script(tmp_path, MANIFEST, gtest=GTEST_OK,
                           junit={"suite_a": JUNIT_DESELECTED})
    assert code == 1
    assert "count mismatch" in out and "deselection" in out


def test_gtest_filtered_tests_fail(tmp_path):
    filtered = GTEST_OK.replace(
        '<testcase name="T2" status="run" result="completed" classname="S" />',
        '<testcase name="T2" status="notrun" result="suppressed" classname="S" />')
    code, out = run_script(tmp_path, MANIFEST, gtest=filtered, junit={"suite_a": JUNIT_OK})
    assert code == 1
    assert "not run (deselected" in out


def test_missing_required_suite_fails(tmp_path):
    code, out = run_script(tmp_path, MANIFEST, gtest=GTEST_OK, junit={})
    assert code == 1
    assert "missing required suite 'suite_a'" in out


def test_stale_allowlist_entry_fails(tmp_path):
    manifest = MANIFEST + "skip gtest S.Gone | no longer skips\n"
    code, out = run_script(tmp_path, manifest, gtest=GTEST_OK, junit={"suite_a": JUNIT_OK})
    assert code == 1
    assert "stale allowlist entry" in out and "S.Gone" in out


def test_collection_skipped_module_fails(tmp_path):
    skipped_module = """<?xml version="1.0" encoding="utf-8"?>
<testsuites name="pytest tests"><testsuite name="pytest" errors="0" failures="0" skipped="1" tests="1">
  <testcase classname="" name="tests.integration.test_parquet_tools" time="0.0">
    <skipped message="collection skipped">could not import pybcsv</skipped>
  </testcase>
</testsuite></testsuites>
"""
    code, out = run_script(tmp_path, MANIFEST, gtest=GTEST_OK,
                           junit={"suite_a": skipped_module})
    assert code == 1
    assert "collection skipped" in out and "count mismatch" in out


def test_builtin_self_test_passes():
    result = subprocess.run([sys.executable, str(SCRIPT), "--self-test"],
                            capture_output=True, text=True, encoding="utf-8")
    assert result.returncode == 0, result.stdout + result.stderr
    assert "SELF-TEST: PASS" in result.stdout
    for case in ("all_green", "allowlisted_skips", "injected_gtest_skip",
                 "injected_pytest_skip", "deselection", "missing_suite",
                 "stale_allowlist_entry"):
        assert f"self-test {case}: ok" in result.stdout
