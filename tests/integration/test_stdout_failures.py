"""Closing the stdout pipe early must make the CSV-writing tools fail.

The POSIX counterpart lives in test_cli_tools.py (bcsv2csv/bcsvHead/bcsvTail
to /dev/full) and in the RLIMIT_FSIZE tests.  Windows has no /dev/full:
instead the reader takes the first bytes and closes the pipe, so the next
write to stdout fails and CsvWriter::close() reports the I/O failure.

On Windows the tool catches the std::runtime_error, prints it to stderr and
exits 1.  On POSIX the process usually terminates on SIGPIPE instead, which is
also a nonzero exit and also prints no success message.  The verbose flag
makes the "no success output" check meaningful: the success line is printed
only after close() succeeded.
"""
import subprocess
import sys

import pytest

from helpers import run_tool

ROWS = 20000   # far more output than any pipe buffers


@pytest.fixture(scope="module")
def big_inputs(tools, tmp_path_factory):
    """Packet and stream mode files large enough to overflow a pipe."""
    d = tmp_path_factory.mktemp("stdout_fail")
    files = {}
    for key, codec in (("packet", "packet"), ("stream", "stream")):
        path = d / f"{key}.bcsv"
        run_tool(tools["bcsvGenerator"], "-p", "mixed_generic", "-n", str(ROWS),
                 "--file-codec", codec, "-o", path, "-f")
        files[key] = path
    return files


@pytest.mark.parametrize("tool, input_key, extra", [
    pytest.param("bcsvHead", "packet", ["-n", "100000", "-v"], id="bcsvHead"),
    pytest.param("bcsvTail", "packet", ["-n", "100000", "-v"], id="bcsvTail-packet"),
    pytest.param("bcsvTail", "stream", ["-n", "100000", "-v"], id="bcsvTail-stream"),
    pytest.param("bcsv2csv", "packet", ["-o", "-", "-v"], id="bcsv2csv-stdout"),
])
def test_closed_stdout_pipe_is_reported_as_failure(tools, big_inputs, tool,
                                                   input_key, extra):
    command = [str(tools[tool]), str(big_inputs[input_key]), *extra]
    proc = subprocess.Popen(command, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    try:
        # Read the header, then close the pipe: every further write fails.
        first = proc.stdout.read(64)
        proc.stdout.close()
        stderr_bytes = proc.stderr.read()
        proc.stderr.close()
        returncode = proc.wait(timeout=60)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()

    stderr = stderr_bytes.decode("utf-8", errors="replace")
    assert first.startswith(b'"'), f"expected CSV header bytes, got {first[:40]!r}"
    assert returncode != 0, (
        f"{tool} exited 0 with a closed stdout pipe (stderr: {stderr!r})")
    assert "Successfully" not in stderr, (
        "a failed run must not print a success message")
    if sys.platform == "win32":
        # CsvWriter::close() threw and the tool reported it.
        assert "I/O failure" in stderr, f"expected the close() error, got {stderr!r}"
    else:
        # POSIX: died on SIGPIPE (negative returncode) or reported close().
        assert returncode < 0 or "I/O failure" in stderr, stderr
