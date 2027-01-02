"""bcsvGrep and bcsvSed: options, output formats, exit codes, and what is done to the files."""
import json
import os
import shutil
import subprocess
import sys

import pytest

from helpers import run_bytes


def make(tools, path, rows, *options):
    text = "time,voltage,status\n" + "".join(f"{t},{v},{s}\n" for t, v, s in rows)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(run_bytes(tools["csv2bcsv"], "--types", "time=int32,voltage=double,status=string", "--creation-time", 0,
                               *options, "-", stdin=text.encode()))
    return path


posix_only = pytest.mark.skipif(os.name == "nt", reason="POSIX")
ROWS = [(0, 11.5, "OK"), (1, 12.5, "FAULT: volt"), (2, 13.5, "ok"), (3, 14.5, '"say ""hi"""'), (4, 15.5, "OK")]


@pytest.fixture
def corpus(tools, tmp_path):
    make(tools, tmp_path / "b.bcsv", ROWS, "--metadata", "operator=me", "--metadata", "bcsv.col.1.unit=V")
    make(tools, tmp_path / "a.bcsv", ROWS[:2], "--metadata", "operator=you")
    make(tools, tmp_path / "sub" / "grüße c.bcsv", ROWS[2:], "--metadata", "operator=me")
    make(tools, tmp_path / ".hidden" / "d.bcsv", ROWS)
    (tmp_path / "notes.txt").write_text("FAULT")
    return tmp_path


def grep(tools, cwd, *args, code=0):
    result = subprocess.run([str(tools["bcsvGrep"]), *map(str, args)], cwd=cwd, capture_output=True, encoding="utf-8")
    assert result.returncode == code, result
    return result.stdout.splitlines()


class TestGrep:
    def test_text_and_expression(self, tools, corpus):
        assert grep(tools, corpus, "FAULT", "b.bcsv") == ['1: status="FAULT: volt"']
        assert grep(tools, corpus, "FAULT", "a.bcsv", "b.bcsv") == ['a.bcsv:1: status="FAULT: volt"', 'b.bcsv:1: status="FAULT: volt"']
        assert grep(tools, corpus, "-H", "FAULT", "b.bcsv") == ['b.bcsv:1: status="FAULT: volt"']
        assert grep(tools, corpus, "-i", "-e", "ok", "b.bcsv", "--cols", "time") == ["0: time=0", "2: time=2", "4: time=4"]
        assert grep(tools, corpus, "--conditional", "voltage > 14", "b.bcsv") == ["3: voltage=14.5", "4: voltage=15.5"]
        assert grep(tools, corpus, "--conditional", "voltage > $v && time < 4", "--param", "v=12", "-e", "ok", "b.bcsv") == ['2: time=2 voltage=13.5 status="ok"']
        assert grep(tools, corpus, "--conditional", "voltage - X[-1]['voltage'] == 1 && time == 2", "b.bcsv") == ["2: time=2 voltage=13.5"]
        assert grep(tools, corpus, "--conditional", "true", "--rows", "1:2,4", "--cols", "0", "b.bcsv") == [f"{i}: time={i}" for i in (1, 2, 4)]
        assert grep(tools, corpus, "-e", "hi", "-e", "volt", "b.bcsv") == ['1: status="FAULT: volt"', '3: status="say \\"hi\\""']
        assert grep(tools, corpus, "-v", "-i", "ok", "b.bcsv", "--cols", "time") == ["1: time=1", "3: time=3"]
        assert grep(tools, corpus, "-v", "--conditional", "voltage > 12 || time == 7", "b.bcsv", "--cols", "time") == ["0: time=0"]

    def test_brackets_are_no_list(self, tools, corpus):
        make(tools, corpus / "log.bcsv", [(0, 1, "[ERROR] pump"), (1, 2, "ERROR")], "--metadata", "tag=[1]")
        for args in (["[ERROR]"], ["-e", "[ERROR]"], ["--pattern=[ERROR]"]):
            assert grep(tools, corpus, *args, "log.bcsv") == ['0: status="[ERROR] pump"']
        for args in (["-ie", "[error]"], ["-ie[error]"]):
            assert grep(tools, corpus, *args, "log.bcsv") == ['0: status="[ERROR] pump"']
        grep(tools, corpus, "[x,y]", "log.bcsv", code=1)
        assert grep(tools, corpus, "--meta", "--value", "[1]", "-l", "log.bcsv") == ["log.bcsv"]
        sed(tools, "--remove-metadata", "[tag]", "-i", corpus / "log.bcsv")      # there is no such key
        assert ("header", "tag") in metadata(tools, corpus / "log.bcsv")

    def test_directories(self, tools, corpus):
        names = ["./a.bcsv", "./b.bcsv", "./sub/grüße c.bcsv"]   # sorted; not .hidden, and not notes.txt
        assert grep(tools, corpus, "-l", "-r", "--conditional", "true") == names
        assert grep(tools, corpus, "-l", "-r", "--conditional", "true", "--glob", "?.bcsv", ".") == names[:2]
        assert grep(tools, corpus, "-l", "--conditional", "true", ".hidden/d.bcsv") == [".hidden/d.bcsv"]
        assert grep(tools, corpus, "-l", "-r", "--conditional", "true", "--include", "a*", ".") == names[:1]
        grep(tools, corpus, "x", ".", code=2)                    # a directory without -r

    @posix_only
    def test_links_and_closed_directories(self, tools, corpus):
        """As for grep -r: links in directories are not followed, and what cannot be read is an error, but the rest is searched."""
        (corpus / "latest.bcsv").symlink_to("b.bcsv")
        (corpus / "sub2").symlink_to("sub")
        assert len(grep(tools, corpus, "-l", "-r", "--conditional", "true")) == 3
        assert grep(tools, corpus, "-l", "--conditional", "true", "latest.bcsv") == ["latest.bcsv"]
        sed(tools, "-e", "voltage = voltage * 10", "-i", "-r", corpus)
        sed(tools, "-e", "voltage = voltage * 10", "-i", corpus / "b.bcsv", corpus / "latest.bcsv", corpus / "sub" / ".." / "b.bcsv")   # once
        assert csv(tools, corpus / "b.bcsv")[0].split(",")[1] == "1150"
        if os.geteuid() != 0:
            (corpus / "sub").chmod(0)
            try:
                assert len(grep(tools, corpus, "-l", "-r", "--conditional", "true", code=2)) == 2
                assert grep(tools, corpus, "-l", "--conditional", "true", "sub/x.bcsv", "b.bcsv", code=2) == ["b.bcsv"]
                sed(tools, "--metadata", "x=1", "-i", "-r", corpus, code=1)
            finally:
                (corpus / "sub").chmod(0o755)

    def test_flags_of_grep(self, tools, corpus):
        assert grep(tools, corpus, "-c", "FAULT", "a.bcsv", "b.bcsv") == ["a.bcsv:1", "b.bcsv:1"]
        assert grep(tools, corpus, "-L", "hi", "a.bcsv", "b.bcsv") == ["a.bcsv"]
        assert grep(tools, corpus, "-L", "nowhere", "a.bcsv", code=1) == ["a.bcsv"]
        assert grep(tools, corpus, "-rnF", "say", "--include", "b*") == ['./b.bcsv:3: status="say \\"hi\\""']
        assert grep(tools, corpus, "-m", "2", "--conditional", "true", "--cols", "time", "b.bcsv") == ["0: time=0", "1: time=1"]
        assert grep(tools, corpus, "-q", "-c", "FAULT", "b.bcsv") == []
        assert grep(tools, corpus, "nowhere", "b.bcsv", code=1) == []
        assert grep(tools, corpus, "-c", "nowhere", "b.bcsv", code=1) == ["0"]

    def test_metadata(self, tools, corpus):
        assert grep(tools, corpus, "--meta", "--key", "op*", "-r", ".") == [
            './a.bcsv:header: operator (string) = "you"', './b.bcsv:header: operator (string) = "me"', './sub/grüße c.bcsv:header: operator (string) = "me"']
        assert grep(tools, corpus, "--meta", "--value", "V", "b.bcsv") == ['header: bcsv.col.1.unit (string) = "V"']
        assert grep(tools, corpus, "--meta", "--user", "-c", "b.bcsv") == ["1"]
        grep(tools, corpus, "--meta", "--key", "operator", "--section", "footer", "b.bcsv", code=1)
        grep(tools, corpus, "--meta", "--key", "operator", "--type", "int64", "b.bcsv", code=1)
        run_bytes(tools["bcsvSed"], "--footer-metadata-float", "ratio=0.1", "--footer-metadata-int", "run=-5", "-i", corpus / "b.bcsv")
        assert grep(tools, corpus, "--meta", "--value", "0.1", "-l", "b.bcsv") == ["b.bcsv"]      # as a number
        assert grep(tools, corpus, "--meta", "--value", "-5.0", "--section", "footer", "-l", "b.bcsv") == ["b.bcsv"]
        assert grep(tools, corpus, "--meta", "-i", "--key", "OPER*", "--value", "ME", "b.bcsv") == ['header: operator (string) = "me"']
        assert grep(tools, corpus, "-i", "--where-meta", "Operator=Me", "a.bcsv", "b.bcsv") == ["b.bcsv"]
        grep(tools, corpus, "--where-meta", "operator=Me", "a.bcsv", "b.bcsv", code=1)
        run_bytes(tools["bcsvSed"], "--metadata-int", "serial=9007199254740992", "-i", corpus / "b.bcsv")
        grep(tools, corpus, "--where-meta", "serial=9007199254740993", "b.bcsv", code=1)          # equal as double

    def test_files_are_chosen_by_metadata(self, tools, corpus):
        result = subprocess.run([tools["bcsvGrep"], "--conditional", "true", "-c", "--stats", "-r", "--where-meta", "operator=me",
                                 "--where-meta", "header:bcsv.col.1.unit", corpus], capture_output=True, encoding="utf-8")
        assert result.stdout.endswith("/b.bcsv:5\n") and result.stdout.count("\n") == 1
        stats = dict(line.split("=") for line in result.stderr.splitlines())
        assert stats["files"] == "3" and stats["files_skipped_by_metadata"] == "2" and stats["rows_read"] == "5"

    def test_metadata_conditions_alone_list_files(self, tools, corpus):
        assert grep(tools, corpus, "--where-meta", "operator=me", "--where-meta", "bcsv.col.*", "-r", ".") == ["./b.bcsv"]
        assert grep(tools, corpus, "-l", "--where-meta", "operator=me", "a.bcsv", "b.bcsv") == ["b.bcsv"]
        assert grep(tools, corpus, "-L", "--where-meta", "operator=me", "a.bcsv", "b.bcsv") == ["a.bcsv"]
        grep(tools, corpus, "-q", "--where-meta", "operator=nobody", "-r", ".", code=1)
        grep(tools, corpus, "--where-meta", "operator=me", "FAULT", "b.bcsv", code=2)        # and not taken for a file without a match
        assert grep(tools, corpus, "--where-meta", "operator=me", "-e", "FAULT", "a.bcsv", "b.bcsv") == ['b.bcsv:1: status="FAULT: volt"']

    def test_json_lines_and_csv(self, tools, corpus):
        rows = [json.loads(line) for line in grep(tools, corpus, "--jsonl", "--conditional", "time >= 3", "b.bcsv", "--cols", "time,status")]
        assert rows == [{"tool": "bcsvGrep", "schema": 1, "file": "b.bcsv", "row": i, "match": {"time": i, "status": s}} for i, s in ((3, 'say "hi"'), (4, "OK"))]
        assert json.loads(grep(tools, corpus, "--jsonl", "-c", "OK", "b.bcsv")[0])["count"] == 2
        entry, = (json.loads(line) for line in grep(tools, corpus, "--meta", "--key", "operator", "--jsonl", "b.bcsv"))
        assert entry == {"tool": "bcsvGrep", "schema": 1, "file": "b.bcsv", "section": "header", "key": "operator", "type": "string", "value": "me"}
        assert grep(tools, corpus, "--format", "csv", "--conditional", "time == 3", "a.bcsv", "b.bcsv") == ['file,row,"time","voltage","status"', '"b.bcsv",3,3,14.5,"say ""hi"""']
        assert grep(tools, corpus, "--format", "csv", "-c", "OK", "a.bcsv", "b.bcsv") == ["file,count", '"a.bcsv",1', '"b.bcsv",2']
        assert grep(tools, corpus, "--format", "csv", "-l", "OK", "a.bcsv", "b.bcsv") == ["file", '"a.bcsv"', '"b.bcsv"']

    def test_more_jobs_give_the_same_output(self, tools, corpus):
        for i in range(30):
            shutil.copy(corpus / f"{'ab'[i % 2]}.bcsv", corpus / f"copy{i:02}.bcsv")
        for args in (["--conditional", "voltage > 12"], ["-l", "-e", "FAULT"], ["--format", "csv", "-e", "OK"]):
            assert grep(tools, corpus, *args, "-r", ".", "-j", "8") == grep(tools, corpus, *args, "-r", ".")

    def test_errors(self, tools, corpus):
        (corpus / "junk.bcsv").write_text("junk")
        assert grep(tools, corpus, "-l", "FAULT", "junk.bcsv", "b.bcsv", code=2) == ["b.bcsv"]   # goes on with the next file
        grep(tools, corpus, "-q", "FAULT", "junk.bcsv", "b.bcsv")
        grep(tools, corpus, "FAULT", "junk.bcsv", code=2)
        grep(tools, corpus, "FAULT", "missing.bcsv", code=2)
        for args in (["--conditional", "voltage >", "b.bcsv"], ["-c", "X[0][1] > 5", "b.bcsv"], ["--key", "x", "b.bcsv"], ["--rows", "-5:", "-e", "x", "b.bcsv"], [],
                     ["-e", "", "b.bcsv"], ["", "b.bcsv"], ["--conditional", "", "b.bcsv"], ["--conditional", "0 < time < 3", "b.bcsv"]):
            grep(tools, corpus, *args, code=2)

    def test_files_without_the_columns(self, tools, corpus):
        run_bytes(tools["bcsvSampler"], "-s", "time", corpus / "b.bcsv", corpus / "other.bcsv")
        result = subprocess.run([tools["bcsvGrep"], "--conditional", "voltage > 15", "-c", "a.bcsv", "b.bcsv", "other.bcsv"], cwd=corpus, capture_output=True, encoding="utf-8")
        assert result.returncode == 0 and result.stdout == "a.bcsv:0\nb.bcsv:1\nother.bcsv:0\n"
        assert "1 of 3 files have no match" in result.stderr and "other.bcsv" in result.stderr
        grep(tools, corpus, "--conditional", "speed > 1", "a.bcsv", "b.bcsv", code=2)          # in none of them: a mistake
        grep(tools, corpus, "--where-meta", "operator=me", "--conditional", "speed > 1", "a.bcsv", "b.bcsv", code=2)   # nor in those that are searched


class TestLists:
    def test_xargs(self, tools, corpus):
        names = run_bytes(tools["bcsvGrep"], "--meta", "--key", "operator", "--value", "me", "-l", "--null", "-r", corpus)
        assert names.count(b"\0") == 2 and b"\n" not in names
        if shutil.which("xargs") and os.name != "nt":
            subprocess.run(["xargs", "-0", "-r", str(tools["bcsvSed"]), "--metadata", "seen=1", "-i", "-q"], input=names, check=True)
        else:
            run_bytes(tools["bcsvSed"], "--metadata", "seen=1", "-i", "-q", "--files-from", "-", "--null", stdin=names)
        assert len(grep(tools, corpus, "--meta", "--key", "seen", "-r", ".")) == 2

    def test_files_from(self, tools, corpus):
        (corpus / "list.txt").write_bytes("b.bcsv\r\nsub/grüße c.bcsv\n\n".encode())
        assert grep(tools, corpus, "-c", "OK", "--files-from", "list.txt") == ["b.bcsv:2", "sub/grüße c.bcsv:1"]


def sed(tools, *args, code=0):
    result = subprocess.run([str(tools["bcsvSed"]), *map(str, args)], capture_output=True, encoding="utf-8", stdin=subprocess.DEVNULL)
    assert result.returncode == code, result
    return result.stdout


def metadata(tools, path):
    return {(e["section"], e["key"]): (e["type"], e["value"])
            for e in map(json.loads, run_bytes(tools["bcsvGrep"], "--meta", "--jsonl", path, code=0).splitlines())}


def csv(tools, path):
    return run_bytes(tools["bcsv2csv"], "--no-header", "-o", "-", path).decode().splitlines()


class TestSedMetadata:
    def test_types(self, tools, corpus):
        (corpus / "blob").write_bytes(b"\x00\xff")
        sed(tools, "--metadata", "t=x=y", "--metadata-json", 'j={"a":1}', "--metadata-int", "i=-3", "--metadata-uint", "u=18446744073709551615",
            "--metadata-float", "f=2.5", "--metadata-bool", "b=true", "--metadata-null", "n", "--metadata-file", f"raw={corpus / 'blob'}",
            "--remove-metadata", "operator", "-i", corpus / "a.bcsv")
        assert metadata(tools, corpus / "a.bcsv") == {
            ("header", "t"): ("string", "x=y"), ("header", "j"): ("json", '{"a":1}'), ("header", "i"): ("int64", -3), ("header", "u"): ("uint64", 18446744073709551615),
            ("header", "f"): ("double", 2.5), ("header", "b"): ("bool", True), ("header", "n"): ("null", None), ("header", "raw"): ("bytes", "00ff")}
        assert len(csv(tools, corpus / "a.bcsv")) == 2

    def test_the_footer_is_replaced_in_place(self, tools, corpus):
        path = corpus / "b.bcsv"
        before, inode = path.read_bytes(), path.stat().st_ino
        assert "footer replaced" in sed(tools, "--footer-metadata", "checked=yes", "-i", path)
        assert path.stat().st_ino == inode and metadata(tools, path)[("footer", "checked")] == ("string", "yes")
        run_bytes(tools["bcsvValidate"], path)
        assert "file copied" in sed(tools, "--footer-metadata", "checked=no", "--safe", "-i", path)
        assert "footer replaced" in sed(tools, "--remove-metadata", "checked", "-i", path)
        assert path.read_bytes() == before

    def test_a_file_of_1_5_becomes_one_of_1_6(self, tools, corpus):
        """The footer metadata would make it unreadable for 1.5 and 1.6."""
        path = corpus / "old.bcsv"
        run_bytes(tools["bcsvConvert"], "--to", "1.5", "--drop-metadata", corpus / "b.bcsv", path)
        rows = csv(tools, path)
        assert path.read_bytes()[:4] == b"BCSV"
        sed(tools, "--footer-metadata", "checked=yes", "-i", path)
        assert path.read_bytes()[:4] == b"BCS1" and metadata(tools, path) == {("footer", "checked"): ("string", "yes")}
        run_bytes(tools["bcsvValidate"], path)
        assert csv(tools, path) == rows

    def test_an_interrupted_edit_can_be_repaired(self, tools, corpus):
        path, rows = corpus / "b.bcsv", csv(tools, corpus / "b.bcsv")
        content = path.read_bytes()
        path.write_bytes(content[:content.rindex(b"BIDX")])      # stopped between the two steps
        assert csv(tools, path) == rows
        run_bytes(tools["bcsvRepair"], "--in-place", path)
        run_bytes(tools["bcsvValidate"], path)
        assert csv(tools, path) == rows and ("header", "operator") in metadata(tools, path)

    def test_nothing_is_written_without_a_change(self, tools, corpus):
        path = corpus / "b.bcsv"
        os.utime(path, (1, 1))
        for args in (["--metadata", "operator=me"], ["--metadata", "new=1", "--dry-run"], ["--where-meta", "operator=you", "--metadata", "new=1"],
                     ["-e", "voltage = voltage"], ["-d", "false"], ["-e", "voltage = 0", "-n"]):
            sed(tools, *args, "-i", path)
            assert path.stat().st_mtime == 1, args

    def test_many_files(self, tools, corpus):
        (corpus / "junk.bcsv").write_text("junk")
        report = sed(tools, "--metadata", "x=1", "--json", "-i", "-r", corpus, code=1)     # the junk, but the others are done
        assert [json.loads(line)["metadata_changed"] for line in report.splitlines()] == [1, 1, 1]

    def test_errors_change_nothing(self, tools, corpus):
        path = corpus / "b.bcsv"
        before = path.read_bytes()
        for args in (["--metadata", "novalue"], ["--metadata-int", "a=1.5"], ["--metadata", "a=1", "--footer-metadata", "a=2"], ["--metadata", "bcsv.nope=1"],
                     ["--metadata", "a=1", "-e", "time = 1"], ["-c", "true"], [], ["--metadata", "a=1", "-o", path], ["--metadata", "a=1", "-i", "-o", "x"]):
            sed(tools, *args, *([] if "-i" in args or "-o" in args else ["-i"]), path, code=2)
        sed(tools, "--footer-metadata", "operator=me", "-i", path, code=1)                 # the header has this key
        sed(tools, "--metadata", "bcsv.col.9.unit=V", "-i", path, code=1)                  # no such column
        assert path.read_bytes() == before


class TestSedRows:
    def test_edit_and_delete(self, tools, corpus):
        path = corpus / "b.bcsv"
        sed(tools, "-c", "starts_with(status, 'FAULT')", "-e", "voltage = voltage * 2", "-e", "status = 'was ' ", "-d", "time == $t", "--param", "t=4", "-i", path)
        assert csv(tools, path) == ['0,11.5,"OK"', '1,25,"was "', '2,13.5,"ok"', '3,14.5,"say ""hi"""']
        assert metadata(tools, path)[("header", "bcsv.col.1.unit")] == ("string", "V")
        sed(tools, "-e", "voltage = 0", "--rows", "1:2", "-i", path)
        assert [row.split(",")[1] for row in csv(tools, path)] == ["11.5", "0", "0", "14.5"]

    def test_the_encoding_stays(self, tools, corpus):
        path = corpus / "z.bcsv"
        options = ["--row-codec", "zoh", "--file-codec", "packet_lz4", "--compression-level", 3, "--block-size", 128]
        run_bytes(tools["bcsvSampler"], "-c", "true", "--creation-time", 77, *options, corpus / "b.bcsv", path)
        describe = lambda: run_bytes(tools["bcsvHeader"], "-v", path).split(b"Compression level")[1].split(b"Row count")[0] + path.read_bytes()[:24]
        before = describe()
        sed(tools, "-e", "voltage = 1", "-i", path)
        assert describe() == before

    def test_a_value_that_does_not_fit_stops(self, tools, corpus):
        path = corpus / "b.bcsv"
        before = path.read_bytes()
        result = subprocess.run([tools["bcsvSed"], "-e", "time = voltage", "-i", path], capture_output=True, encoding="utf-8")
        assert result.returncode == 1 and "row 0" in result.stderr and '"time"' in result.stderr
        for assignment in ("time = nope", "time = 9223372036854775807 * 2", "time = 2147483647 + 1"):
            sed(tools, "-e", assignment, "-i", path, code=1)
        assert path.read_bytes() == before and sorted(p.name for p in corpus.glob("b.bcsv*")) == ["b.bcsv"]

    def test_mistakes_change_no_file(self, tools, corpus):
        before = {path: path.read_bytes() for path in corpus.rglob("*.bcsv")}
        for args in (["-c", "", "-e", "voltage = 0"], ["--rows", "", "-e", "voltage = 0"], ["-d", ""], ["-e", "voltage = "], ["-e", "voltage = 0", "-c", "time >"]):
            sed(tools, *args, "-i", "-r", corpus, code=2)
        assert {path: path.read_bytes() for path in corpus.rglob("*.bcsv")} == before

    def test_a_file_without_the_column_does_not_stop_the_others(self, tools, corpus):
        run_bytes(tools["bcsvSampler"], "-s", "time", corpus / "b.bcsv", corpus / "aa.bcsv")
        sed(tools, "-e", "voltage = 0", "-i", corpus / "a.bcsv", corpus / "aa.bcsv", corpus / "b.bcsv", code=1)
        assert all(row.split(",")[1] == "0" for name in ("a", "b") for row in csv(tools, corpus / f"{name}.bcsv"))

    def test_dry_run_writes_nothing(self, tools, corpus):
        content = (corpus / "b.bcsv").read_bytes()
        assert run_bytes(tools["bcsvSed"], "-n", "-e", "voltage = 0", "-", stdin=content) == b"-: 5 cells changed, 0 rows deleted (dry run)\n"
        assert run_bytes(tools["bcsvSed"], "-n", "--metadata", "x=1", "-", stdin=content) == b"-: 1 metadata entry changed (dry run)\n"

    @posix_only
    def test_a_link_stays_a_link(self, tools, corpus):
        (corpus / "link.bcsv").symlink_to("b.bcsv")
        sed(tools, "-e", "voltage = 0", "-i", corpus / "link.bcsv")
        sed(tools, "--metadata", "x=1", "-i", corpus / "link.bcsv")
        assert (corpus / "link.bcsv").is_symlink() and csv(tools, corpus / "b.bcsv")[0] == '0,0,"OK"' and ("header", "x") in metadata(tools, corpus / "b.bcsv")

    @posix_only
    def test_permissions_stay(self, tools, corpus):
        path = corpus / "b.bcsv"
        path.chmod(0o440)
        for args in (["-e", "voltage = 0"], ["--metadata", "x=1"]):
            sed(tools, *args, "-i", path)
            assert path.stat().st_mode & 0o777 == 0o440


@posix_only
class TestFilesInUse:
    @pytest.mark.skipif(sys.platform != "linux", reason="only Linux tells who writes to a file")
    def test_a_file_that_is_written_is_left_alone(self, tools, corpus):
        """A recording would go on in a file that has no name any more."""
        path = corpus / "b.bcsv"
        content = path.read_bytes()
        with open(path, "ab"):
            for args in (["-e", "voltage = 0"], ["--metadata", "x=1"], ["--footer-metadata", "x=1"]):
                sed(tools, *args, "-i", path, code=1)
        assert path.read_bytes() == content
        sed(tools, "--footer-metadata", "x=1", "-i", path)

    def test_a_locked_file_is_not_waited_for_without_end(self, tools, corpus):
        """Programs of .NET lock the files that they have open."""
        import fcntl
        with open(corpus / "b.bcsv", "rb") as file:
            fcntl.flock(file, fcntl.LOCK_SH)
            result = subprocess.run([tools["bcsvSed"], "--metadata", "x=1", "-i", corpus / "b.bcsv"], capture_output=True, encoding="utf-8", timeout=60)
        assert result.returncode == 1 and "another program" in result.stderr

    def test_edits_at_the_same_time_come_one_after_the_other(self, tools, corpus):
        path = corpus / "b.bcsv"
        edits = [["--footer-metadata", f"f{i}={'x' * i}"] for i in range(6)] + [["--metadata", f"h{i}=1"] for i in range(3)] + [["-e", "voltage = voltage + 1"]] * 3
        edits = [["bcsvSed", "-q", "-i", path, *args] for args in edits]
        others = [["bcsvConvert", "--in-place", "--metadata", "h3=1", path], ["bcsvCast", "--in-place", "--static", "time=int64", path], ["bcsvRepair", "--in-place", path]]
        running = [subprocess.Popen([tools[name], *args], stderr=subprocess.DEVNULL) for name, *args in [*edits[:6], *others, *edits[6:]]]
        assert [process.wait() for process in running] == [0] * len(running)
        keys = {key for _, key in metadata(tools, path)}
        assert keys >= {f"f{i}" for i in range(6)} | {f"h{i}" for i in range(4)} and csv(tools, path)[0] == '0,14.5,"OK"'
        assert b"int64" in run_bytes(tools["bcsvHeader"], path)

    def test_a_full_disk_leaves_the_old_footer(self, tools, corpus):
        import resource
        import signal
        path = corpus / "b.bcsv"
        sed(tools, "--footer-metadata", "old=1", "-i", path)
        content = path.read_bytes()

        def limit():   # writes that would make a file longer than this fail
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (len(content) + 50, len(content) + 50))
        result = subprocess.run([tools["bcsvSed"], "--footer-metadata", "new=" + os.urandom(1000).hex(), "-i", path], capture_output=True, encoding="utf-8", preexec_fn=limit)
        assert result.returncode == 1 and "as it was" in result.stderr
        assert path.read_bytes() == content
