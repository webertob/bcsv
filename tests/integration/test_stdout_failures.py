"""Windows has no /dev/full: a reader that closes the pipe early stands for a full disk.

The POSIX counterpart is test_to_stdout in test_cli_tools.py. Registered on Windows only.
"""
import subprocess

import pytest

from helpers import run_tool


@pytest.fixture(scope="module")
def big_inputs(tools, tmp_path_factory):
    """Files with far more output than a pipe buffers, packet and stream mode."""
    folder = tmp_path_factory.mktemp("stdout_fail")
    for mode in ("packet", "stream"):
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", "20000",
                 "--file-codec", mode, "-o", folder / f"{mode}.bcsv", "-f")
    return folder


@pytest.mark.parametrize("tool, mode, extra", [
    ("bcsvHead", "packet", ["-n", "100000", "-v"]),
    ("bcsvTail", "packet", ["-n", "100000", "-v"]),
    ("bcsvTail", "stream", ["-n", "100000", "-v"]),
    ("bcsv2csv", "packet", ["-o", "-", "-v"]),
])
def test_closed_stdout_pipe_is_an_error(tools, big_inputs, tool, mode, extra):
    proc = subprocess.Popen([str(tools[tool]), str(big_inputs / f"{mode}.bcsv"), *extra],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert proc.stdout.read(64).startswith(b'"')
        proc.stdout.close()          # every further write fails
        stderr = proc.stderr.read().decode("utf-8", errors="replace")
        assert proc.wait(timeout=60) == 1, stderr
    finally:
        proc.kill()
    assert "I/O failure" in stderr and "Successfully" not in stderr, stderr
