"""The version spelling, X.Y.Z or X.Y.Z-rc.N, in every tool that parses it.

VERSION_RE in scripts/check_versions.py is the rule. CMake and setuptools-scm
cannot import it, so they are held to the same cases here.

Needs no build: python3 -m pytest tests/integration/test_versions.py
"""

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))
from check_versions import VERSION_RE, pep440_version  # noqa: E402

VALID = ["1.5.26", "1.6.0", "1.6.0-rc.0", "1.6.0-rc.1", "10.20.30-rc.12"]
INVALID = ["1.6.0rc1", "1.6.0-rc", "1.6-rc.1", "1.6.0-rc.", "1.6.0-RC.1",
           "1.6.0-beta.1", "1.6.0-rc.01", "1.6.0-rc.1-dev", "1.6", "v1.6.0"]

# Everything update_version.sh writes or its closing check_versions.py reads
STAMPED = ["VERSION.txt", "README.md", "unity/package.json",
           "csharp/src/Bcsv/Bcsv.csproj"]
NEEDED = STAMPED + ["LICENSE", "python/LICENSE", "unity/LICENSE.md",
                    "scripts/check_versions.py", "scripts/update_version.sh"]


def read(rel):
    return (REPO / rel).read_text(encoding="utf-8")


@pytest.mark.parametrize("version", VALID)
def test_rule_accepts(version):
    assert VERSION_RE.fullmatch(version)


@pytest.mark.parametrize("version", INVALID)
def test_rule_rejects(version):
    assert not VERSION_RE.fullmatch(version)


@pytest.mark.parametrize("version", VALID + INVALID)
def test_tag_regex_follows_the_rule(version):
    """setuptools-scm reads the tags; a tag it cannot parse fails the build."""
    quoted = re.search(r'^tag_regex = (".*")$', read("python/pyproject.toml"), re.MULTILINE)
    match = re.search(json.loads(quoted[1]), f"v{version}")
    if VERSION_RE.fullmatch(version):
        assert match and match["version"] == version
    else:
        assert not match


def test_python_spelling():
    assert pep440_version("1.6.0-rc.1") == "1.6.0rc1"
    assert pep440_version("1.6.0") == "1.6.0"


def test_both_cmake_files_use_one_pattern():
    """python/CMakeLists.txt cannot include GetGitVersion.cmake from an sdist."""
    pattern = re.compile(r'string\(REGEX MATCH ("\^\(\[0-9\].*?\$")')
    root = pattern.findall(read("cmake/GetGitVersion.cmake"))
    assert len(root) == 1
    assert pattern.findall(read("python/CMakeLists.txt")) == root


@pytest.mark.parametrize("version", VALID + INVALID)
def test_cmake(version, tmp_path):
    cmake = os.environ.get("BCSV_CMAKE") or shutil.which("cmake")
    if not cmake:
        pytest.skip("cmake not found (install CMake or set BCSV_CMAKE)")
    shutil.copytree(REPO / "cmake", tmp_path / "cmake")
    (tmp_path / "VERSION.txt").write_text(version + "\n")
    (tmp_path / "parse.cmake").write_text(
        "include(cmake/GetGitVersion.cmake)\n"
        'message("parsed ${VERSION_MAJOR} ${VERSION_MINOR} ${VERSION_PATCH} ${VERSION_STRING}")\n')
    # keep git from finding a repository above the temporary directory
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tmp_path.parent))
    result = subprocess.run([cmake, "-P", "parse.cmake"], cwd=tmp_path, env=env,
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if VERSION_RE.fullmatch(version):
        assert result.returncode == 0, result.stderr
        numbers = " ".join(version.split("-")[0].split("."))
        assert f"parsed {numbers} {version}" in result.stderr
    else:
        assert result.returncode != 0
        assert "not a valid X.Y.Z or X.Y.Z-rc.N" in " ".join(result.stderr.split())


@pytest.fixture
def stamped_tree(tmp_path):
    for rel in NEEDED:
        (tmp_path / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / rel, tmp_path / rel)
    return tmp_path


def update_version(tree, version):
    return subprocess.run(["bash", "scripts/update_version.sh", version], cwd=tree,
                          capture_output=True, text=True, encoding="utf-8")


needs_unix_shell = pytest.mark.skipif(
    sys.platform == "win32" or not shutil.which("bash"),
    reason="needs a Unix shell (scripts/update_version.sh)")


@needs_unix_shell
def test_update_version_there_and_back(stamped_tree):
    before = {rel: (stamped_tree / rel).read_bytes() for rel in STAMPED}
    original = before["VERSION.txt"].decode().strip()

    result = update_version(stamped_tree, "9.8.7-rc.6")
    assert result.returncode == 0, result.stdout + result.stderr
    assert "badge/version-9.8.7--rc.6-" in (stamped_tree / "README.md").read_text(encoding="utf-8")
    assert "<Version>9.8.7-rc.6</Version>" in (stamped_tree / STAMPED[3]).read_text(encoding="utf-8")

    result = update_version(stamped_tree, original)
    assert result.returncode == 0, result.stdout + result.stderr
    assert {rel: (stamped_tree / rel).read_bytes() for rel in STAMPED} == before


@needs_unix_shell
@pytest.mark.parametrize("version", INVALID)
def test_update_version_rejects(version, stamped_tree):
    before = (stamped_tree / "VERSION.txt").read_bytes()
    assert update_version(stamped_tree, version).returncode != 0
    assert (stamped_tree / "VERSION.txt").read_bytes() == before
