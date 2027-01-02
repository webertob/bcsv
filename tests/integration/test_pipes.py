"""Standard input and output of the tools: pipes between them, and with other programs."""
import os
import shutil
import signal
import subprocess
import sys
import threading
import time

import pytest

from helpers import run_bytes

CSV = b"time,voltage,status\n" + b"".join(b"%d,%d.5,%s\n" % (i, i % 20, b"FAULT" if i % 7 == 3 else b"OK") for i in range(100))
posix_only = pytest.mark.skipif(os.name == "nt", reason="POSIX")


@pytest.fixture(scope="module")
def data(tools, tmp_path_factory):
    """A file, and its content as bytes and as CSV."""
    path = tmp_path_factory.mktemp("pipes") / "data.bcsv"
    content = run_bytes(tools["csv2bcsv"], "--creation-time", 0, "--metadata", "operator=me", "-", stdin=CSV)
    path.write_bytes(content)
    run_bytes(tools["bcsvSed"], "--footer-metadata", "checked=yes", "-i", path)
    return path, path.read_bytes(), run_bytes(tools["bcsv2csv"], "-o", "-", path)


@pytest.mark.parametrize("args", [
    ["bcsv2csv"], ["bcsv2csv", "--rows", "-5:"], ["bcsv2csv", "--slice", "-10:-2"], ["bcsv2csv", "--cols", "time"],
    ["bcsvHead"], ["bcsvHead", "-n", "500"], ["bcsvTail"], ["bcsvTail", "-n", "3", "--no-header"],
    ["bcsvValidate", "--json"], ["bcsvCast", "--scan"], ["bcsvGrep", "FAULT"], ["bcsvGrep", "--meta", "--key", "*"],
])
def test_a_pipe_gives_what_the_file_gives(tools, data, args):
    path, content, _ = data
    tool, options = tools[args[0]], args[1:]
    to_stdout = ["-o", "-"] if args[0] == "bcsv2csv" else []
    from_file = run_bytes(tool, *options, path, *to_stdout)
    from_pipe = run_bytes(tool, *options, "-", stdin=content)
    hide = lambda out: b"\n".join(line.replace(str(path).encode(), b"-") for line in out.split(b"\n")
                                  if b'"file"' not in line and not line.startswith(b"File:"))
    if args[0] == "bcsvCast":   # names the temporary copy
        assert from_file.split(b"\n")[2:] == from_pipe.split(b"\n")[2:]
    else:
        assert hide(from_file) == hide(from_pipe)


@pytest.mark.parametrize("args, same_bytes", [
    (["bcsvSampler", "-c", "true", "--creation-time", "0", "-"], True), (["bcsvConvert", "-", "-"], True),
    (["bcsvSed", "-e", "voltage = voltage"], True), (["bcsvSed", "--metadata", "operator=me", "-"], True),
    (["bcsvCast", "--static", "time=int32", "-", "-"], False),
])
def test_filters_write_bcsv(tools, data, args, same_bytes):
    _, content, csv = data
    out = run_bytes(tools[args[0]], *args[1:], stdin=content)
    assert run_bytes(tools["bcsv2csv"], "-", stdin=out) == csv
    header = run_bytes(tools["bcsvHeader"], "-m", "-", stdin=out)
    assert b'operator (string) = "me"' in header
    assert args[0] == "bcsvCast" or b'checked (string) = "yes"' in header   # the footer, which comes after the rows
    if same_bytes:
        assert out == content


def test_csv_goes_through_unchanged(tools, data):
    assert run_bytes(tools["bcsv2csv"], "-", stdin=run_bytes(tools["csv2bcsv"], "-", stdin=data[2])) == data[2]


def test_generator_and_comparison(tools, tmp_path):
    made = run_bytes(tools["bcsvGenerator"], "-n", 50, "--creation-time", 0, "-o", "-")
    (tmp_path / "made.bcsv").write_bytes(made)
    run_bytes(tools["bcsvCompare"], "--diff", "-", tmp_path / "made.bcsv", stdin=made)
    run_bytes(tools["bcsvCompare"], tmp_path / "made.bcsv", "-", stdin=made)


def test_an_interrupted_stream_is_read_to_its_end(tools, data):
    _, content, _ = data
    flat = run_bytes(tools["bcsvSampler"], "-c", "true", "--file-codec", "packet", "--row-codec", "flat", "-", stdin=content)
    result = subprocess.run([tools["bcsv2csv"], "-"], input=flat[:-400], capture_output=True)
    assert result.returncode == 0 and 50 < result.stdout.count(b"\n") < 101
    assert b"interrupted" in result.stderr
    damaged = bytearray(flat)
    damaged[len(flat) // 2] ^= 1
    assert subprocess.run([tools["bcsv2csv"], "-"], input=bytes(damaged), capture_output=True).returncode == 1


def test_junk_and_nothing_are_errors(tools):
    for tool in ("bcsv2csv", "bcsvHead", "bcsvHeader", "bcsvTail"):
        for junk in (b"", b"time,voltage\n1,2\n"):
            run_bytes(tools[tool], "-", stdin=junk, code=1)


@pytest.mark.parametrize("command, lines", [
    (["bcsvHead", "-n", "5", "-"], 6), (["bcsv2csv", "-"], 50), (["bcsvGrep", "--conditional", "time < 50", "-"], 50),
])
@pytest.mark.parametrize("codec", ["stream", "packet", "packet_lz4_batch"])
def test_rows_arrive_while_the_writer_still_runs(tools, tmp_path, command, lines, codec):
    """As with `tail -f recording.bcsv | bcsvGrep ...`: the pipe stays open, and what was written comes out."""
    many = b"time,text\n" + b"".join(b"%d,%s\n" % (i, b"%d" % i * 400) for i in range(1000))   # packets of 64 KB: about 50 rows
    content = run_bytes(tools["csv2bcsv"], "--file-codec", codec, "--row-codec", "flat", "--block-size", 64, "-", stdin=many)
    tool = subprocess.Popen([str(tools[command[0]]), *command[1:]], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def write():
        try:
            tool.stdin.write(content[:len(content) // 2])
            tool.stdin.flush()       # and not closed
        except OSError:
            pass                     # bcsvHead had enough

    writer = threading.Thread(target=write)
    watchdog = threading.Timer(20, tool.kill)
    writer.start()
    watchdog.start()
    try:
        assert all([tool.stdout.readline() for _ in range(lines)])
        if command[0] == "bcsvHead":
            assert tool.wait() == 0  # without the rest
    finally:
        watchdog.cancel()
        tool.kill()
        writer.join()
        tool.communicate()


@posix_only
@pytest.mark.parametrize("command", [["bcsvHead", "-63"], ["bcsvGrep", "-q", "--conditional", "time == 62"], ["bcsvGrep", "-m", "1", "--conditional", "time == 62"],
                                     ["bcsv2csv", "--rows", "0:62"], ["bcsvGrep", "--rows", "0:9,62", "--conditional", "time < 5"]])
def test_a_tool_that_has_enough_does_not_wait(tools, command):
    """The batch codec reads ahead: a packet that may come much later."""
    many = b"time,text\n" + b"".join(b"%d,%s\n" % (i, b"%d" % i * 400) for i in range(1000))
    content = run_bytes(tools["csv2bcsv"], "--row-codec", "flat", "--block-size", 64, "-", stdin=many)
    tool = subprocess.Popen([str(tools[command[0]]), *command[1:], "-"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
    try:
        tool.stdin.write(content[:content.index(b"PKCT", content.index(b"PKCT", content.index(b"PKCT") + 4) + 4)])   # two packets
        tool.stdin.flush()
        assert tool.wait(timeout=20) == 0
    finally:
        tool.kill()
        tool.communicate()


@posix_only
def test_lost_output_is_an_error(tools, data):
    """Also if it is the thread that sends the buffer on regularly that cannot write."""
    if not os.path.exists("/dev/full"):
        pytest.skip("no /dev/full")
    for name, args, code in (("bcsvHead", "-", 1), ("bcsv2csv", "-", 1), ("bcsvGrep", "--conditional true -", 2)):
        command = f"(cat '{data[0]}'; sleep 0.5) | '{tools[name]}' {args} > /dev/full"
        assert subprocess.run(command, shell=True, capture_output=True).returncode == code, name


def test_after_an_error_the_output_does_not_look_complete(tools):
    content = bytearray(run_bytes(tools["bcsvGenerator"], "-n", 20000, "--block-size", 64, "--file-codec", "packet", "-o", "-"))
    content[len(content) // 2] ^= 1
    for args in (["bcsvSampler", "-c", "true", "--block-size", 64, "-", "-"], ["bcsvSed", "-d", "false", "-"]):
        out = run_bytes(tools[args[0]], *args[1:], stdin=bytes(content), code=1)
        assert out.startswith(b"BCS1") and b"EIDX" not in out
        assert run_bytes(tools["bcsv2csv"], "--no-header", "-", stdin=out).count(b"\n") > 1000   # the rows before the damage


@posix_only
def test_a_reader_that_stops_ends_the_writer(tools):
    started = time.monotonic()
    out = subprocess.run(f"'{tools['bcsvGenerator']}' -n 100000000 -o - | '{tools['bcsvHead']}' -n 2 - | wc -l",
                         shell=True, capture_output=True, timeout=60)
    assert out.stdout.strip() == b"3" and out.stderr == b""
    assert time.monotonic() - started < 30


@posix_only
def test_pipes_with_a_name(tools, data, tmp_path):
    path, content, csv = data
    os.mkfifo(tmp_path / "fifo")
    writer = subprocess.Popen(["cp", str(path), str(tmp_path / "fifo")])
    assert run_bytes(tools["bcsv2csv"], tmp_path / "fifo") == csv      # no output file named "fifo.csv"
    writer.wait()
    assert run_bytes(tools["bcsv2csv"], "/dev/stdin", stdin=content) == csv
    if shutil.which("bash"):
        command = f"'{tools['bcsvCompare']}' --diff <(cat '{path}') <('{tools['bcsvSed']}' -d 'time < 2' '{path}')"
        result = subprocess.run(["bash", "-c", command], capture_output=True)
        assert result.returncode == 1 and b"-[1] time=1" in result.stdout, result


@posix_only
def test_no_bcsv_data_on_a_terminal(tools, data):
    import pty
    parent, child = pty.openpty()
    for args in (["bcsvSampler", "-c", "true", data[0], "-"], ["bcsvSed", "-e", "time = 0", data[0]]):
        result = subprocess.run([str(tools[args[0]]), *map(str, args[1:])], stdout=child, stderr=subprocess.PIPE)
        assert result.returncode == 1 and b"terminal" in result.stderr
    os.close(child)
    os.close(parent)


def test_temporary_copies_are_removed(tools, data, tmp_path):
    env = {**os.environ, "TMPDIR": str(tmp_path), "TEMP": str(tmp_path), "TMP": str(tmp_path)}
    for args in (["bcsvTail", "-"], ["bcsvValidate", "-"], ["bcsvConvert", "-", "-"], ["bcsvHeader", "-v", "-"]):
        subprocess.run([tools[args[0]], *args[1:]], input=data[1], capture_output=True, env=env, check=True)
        subprocess.run([tools[args[0]], *args[1:]], input=b"junk", capture_output=True, env=env)
    assert list(tmp_path.iterdir()) == []


@posix_only
def test_temporary_copies_are_removed_if_a_signal_ends_the_tool(tools, tmp_path):
    env = {**os.environ, "TMPDIR": str(tmp_path)}
    big = run_bytes(tools["bcsvGenerator"], "-n", 20000, "-o", "-")
    tool = subprocess.Popen([tools["bcsv2csv"], "--rows", "-20000:", "-"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
    tool.stdin.write(big)
    tool.stdin.close()
    tool.stdout.readline()
    copy, = tmp_path.iterdir()
    assert copy.stat().st_mode & 0o777 == 0o600       # others may use the directory, too
    tool.stdout.close()                               # as `| head -1` does
    assert tool.wait(timeout=20) == -signal.SIGPIPE
    assert list(tmp_path.iterdir()) == []


@posix_only
@pytest.mark.parametrize("command", [["bcsvSed", "--metadata", "a=b", "-i"], ["bcsvSed", "-d", "false", "-i"], ["bcsvConvert", "--in-place", "--file-codec", "packet"]])
def test_ctrl_c_leaves_the_file_as_it_was(tools, tmp_path, command):
    path = tmp_path / "big.bcsv"
    run_bytes(tools["bcsvGenerator"], "-n", 100000, "--file-codec", "stream", "-o", path)
    before = path.read_bytes()
    tool = subprocess.Popen([str(tools[command[0]]), *command[1:], str(path)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    while tool.poll() is None and len(list(tmp_path.iterdir())) == 1:   # until the new file is there
        time.sleep(0.001)
    tool.send_signal(signal.SIGINT)
    assert tool.wait(timeout=20) == 0 or path.read_bytes() == before    # 0: it was faster
    assert list(tmp_path.iterdir()) == [path]


@posix_only
def test_a_copy_that_does_not_fit_is_an_error(tools, tmp_path):
    import resource

    def limit():   # stands for a full disk
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (100000, 100000))
    many = b"a\n" + b"1\n" * 100000
    result = subprocess.run([tools["csv2bcsv"], "-", tmp_path / "out.bcsv"], input=many, capture_output=True, preexec_fn=limit)
    assert result.returncode == 1 and b"disk full" in result.stderr and not (tmp_path / "out.bcsv").exists()


def test_the_output_is_also_an_option(tools, data, tmp_path):
    for i, (tool, *args) in enumerate([("bcsvSampler", "-c", "true", data[0]), ("bcsvConvert", data[0]), ("bcsv2csv", data[0]), ("bcsvCast", data[0])]):
        run_bytes(tools[tool], *args, "-o", tmp_path / str(i))
        assert (tmp_path / str(i)).stat().st_size > 0
    (tmp_path / "in.csv").write_bytes(CSV)
    run_bytes(tools["csv2bcsv"], tmp_path / "in.csv", "-o", tmp_path / "csv")
    assert (tmp_path / "csv").read_bytes()[:4] == b"BCS1"


def test_numbers_of_rows_as_for_head_and_tail(tools, data):
    for tool in ("bcsvHead", "bcsvTail"):
        assert run_bytes(tools[tool], "-3", data[0]) == run_bytes(tools[tool], "-n", 3, data[0])
    assert b"bcsv2csv --rows" in subprocess.run([tools["bcsvTail"], "-n", "+3", data[0]], capture_output=True).stderr


if __name__ == "__main__":
    sys.exit(pytest.main([__file__, "-v"]))
