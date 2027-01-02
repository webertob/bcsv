"""bcsvCompare --diff, bcsvPatch and bcsvMerge, by hand and as drivers of git. Random files: tests/v16/diff_patch_merge_test.cpp."""
import json
import os
import shutil
import subprocess

import pytest

from helpers import run_bytes

BASE = [(t, t / 2, "OK") for t in range(30)]


def make(tools, path, rows, *options, header="t,v,s", types="t=int32,v=double,s=string"):
    text = header + "\n" + "".join(",".join(map(str, row)) + "\n" for row in rows)
    path.write_bytes(run_bytes(tools["csv2bcsv"], "--types", types, "--creation-time", 0, *options, "-", stdin=text.encode()))
    return path


@pytest.fixture
def files(tools, tmp_path):
    ours, theirs, clash = list(BASE), list(BASE), list(BASE)
    ours[10] = (10, 99.5, "FAULT")
    ours.insert(20, (1000, 1.5, "new"))
    theirs[25] = (25, 77.5, "OK")
    del theirs[5]
    clash[10] = (10, 55.5, "FAULT")
    make(tools, tmp_path / "base.bcsv", BASE, "--metadata", "operator=me")
    make(tools, tmp_path / "ours.bcsv", ours, "--metadata", "operator=me", "--metadata", "run=7")
    make(tools, tmp_path / "theirs.bcsv", theirs, "--metadata", "operator=you")
    make(tools, tmp_path / "clash.bcsv", clash, "--metadata", "operator=me")
    merged = list(ours)
    merged[merged.index((25, 12.5, "OK"))] = (25, 77.5, "OK")
    del merged[5]
    make(tools, tmp_path / "merged.bcsv", merged, "--metadata", "operator=you", "--metadata", "run=7")
    return tmp_path


def diff(tools, *args, code=1):
    return run_bytes(tools["bcsvCompare"], "--diff", *args, code=code).decode()


class TestDiff:
    def test_text(self, tools, files):
        assert diff(tools, files / "base.bcsv", files / "ours.bcsv", "-U", 1).splitlines() == [
            f"--- {files / 'base.bcsv'}", f"+++ {files / 'ours.bcsv'}",
            " header metadata:", '+  run (string) = "7"',
            "@@ -9,3 +9,3 @@", ' [9] t=9 v=4.5 s="OK"', '-[10] t=10 v=5 s="OK"', '+[10] t=10 v=99.5 s="FAULT"', ' [11] t=11 v=5.5 s="OK"',
            "@@ -19,2 +19,3 @@", ' [19] t=19 v=9.5 s="OK"', '+[20] t=1000 v=1.5 s="new"', ' [20] t=20 v=10 s="OK"']
        assert diff(tools, files / "base.bcsv", files / "base.bcsv", code=0) == ""
        assert '-[25] t=25 v=12.5\n+[24] t=25 v=77.5\n' in diff(tools, files / "base.bcsv", files / "theirs.bcsv", "-U", 0)   # s is equal
        assert "\x1b[31m-" in diff(tools, files / "base.bcsv", files / "ours.bcsv", "--color", "always")
        doubled = make(tools, files / "doubled.bcsv", [(t, v * 2, s) for t, v, s in BASE[:3]] + BASE[3:], "--metadata", "operator=me")
        assert [line[:4] for line in diff(tools, files / "base.bcsv", doubled, "-U", 0).splitlines()[3:]] == ["-[1]", "+[1]", "-[2]", "+[2]"]   # row by row

    def test_json(self, tools, files):
        report = json.loads(diff(tools, "--format", "json", files / "base.bcsv", files / "theirs.bcsv"))
        assert report["metadata"]["header"]["changed"] == {"operator": {"from": {"type": "string", "value": "me"}, "to": {"type": "string", "value": "you"}}}
        assert (report["rows_base"], report["rows_new"], report["equal"], report["truncated"]) == (30, 29, False, False)
        assert [(h["base_start"], h["base_len"], h["new_start"], h["new_len"]) for h in report["hunks"]] == [(2, 7, 2, 6), (22, 7, 21, 7)]
        assert report["hunks"][1]["new_rows"] == [{"t": 25, "v": 77.5, "s": "OK"}]
        assert json.loads(diff(tools, "--format", "json", files / "base.bcsv", files / "base.bcsv", code=0))["equal"] is True
        assert json.loads(diff(tools, "--format", "json", "--max-hunks", 1, files / "base.bcsv", files / "ours.bcsv"))["truncated"] is True

    def test_columns(self, tools, files):
        wider = make(tools, files / "wider.bcsv", [(w, t, v, s) for w, (t, v, s) in enumerate(BASE)], "--metadata", "operator=me",
                     header="w,t,v,s", types="w=int8,t=int32,v=float,s=string")
        out = diff(tools, files / "base.bcsv", wider)
        assert out.splitlines()[2:] == [" columns:", "-  1 v (double)", "+  0 w (int8)", "+  2 v (float)"]   # no rows: t and s are equal
        assert [line for line in diff(tools, files / "base.bcsv", files / "ours.bcsv", "--cols", "t,s", "-U", 0).splitlines() if "[" in line] == [
            '-[10] t=10 s="OK"', '+[10] t=10 s="FAULT"', '+[20] t=1000 s="new"']
        run_bytes(tools["bcsvCompare"], "--diff", "--format", "patch", "-o", files / "p", files / "base.bcsv", wider, code=2)

    def test_the_comparison_without_diff_is_as_before(self, tools, files):
        assert run_bytes(tools["bcsvCompare"], files / "base.bcsv", files / "clash.bcsv", code=1) == b""
        run_bytes(tools["bcsvCompare"], "--diff", "--tolerance", 1, files / "base.bcsv", files / "clash.bcsv", code=2)   # not together

    def test_the_output_is_no_input(self, tools, files):
        a, b = files / "base.bcsv", files / "ours.bcsv"
        before = a.read_bytes()
        patch = files / "p"
        diff(tools, "--format", "patch", "-o", patch, a, b)
        for args in (["bcsvCompare", "--diff", "--overwrite", "-o", a, a, b], ["bcsvCompare", "--diff", "--overwrite", "-o", a, b, a],
                     ["bcsvPatch", a, patch, "--overwrite", "-o", a], ["bcsvMerge", a, b, files / "theirs.bcsv", "--overwrite", "-o", a]):
            run_bytes(tools[args[0]], *args[1:], code=2)
        assert a.read_bytes() == before and sorted(p.name for p in files.glob("*.tmp")) == []


class TestPatch:
    def test_there_and_back(self, tools, files):
        patch = files / "p.bcsvpatch"
        diff(tools, "--format", "patch", "-o", patch, files / "base.bcsv", files / "ours.bcsv")
        assert run_bytes(tools["bcsvPatch"], files / "base.bcsv", patch) == (files / "ours.bcsv").read_bytes()
        run_bytes(tools["bcsvPatch"], "-R", "-i", files / "ours.bcsv", patch)
        assert (files / "ours.bcsv").read_bytes() == (files / "base.bcsv").read_bytes()
        assert run_bytes(tools["bcsvCompare"], "--diff", "--format", "patch", files / "base.bcsv", files / "ours.bcsv", code=0)   # to stdout, too

    def test_describe(self, tools, files):
        patch = files / "p.bcsvpatch"
        diff(tools, "--format", "patch", "-o", patch, files / "base.bcsv", files / "ours.bcsv")
        shown = diff(tools, files / "base.bcsv", files / "ours.bcsv", "-U", 1).splitlines()[2:]
        assert run_bytes(tools["bcsvPatch"], "--describe", patch).decode().splitlines()[2:] == shown
        assert len(json.loads(run_bytes(tools["bcsvPatch"], "--describe", "--json", patch))["hunks"]) == 2
        assert run_bytes(tools["bcsv2csv"], "-", stdin=patch.read_bytes()).splitlines()[:3] == [b'"patch.op","patch.row","t","v","s"', b'" ",9,9,4.5,"OK"', b'"-",10,10,5,"OK"']

    def test_refused(self, tools, files):
        patch = files / "p.bcsvpatch"
        diff(tools, "--format", "patch", "-o", patch, files / "base.bcsv", files / "ours.bcsv")
        before = (files / "clash.bcsv").read_bytes()
        for options in (["-i"], ["-n"]):
            run_bytes(tools["bcsvPatch"], files / "clash.bcsv", patch, *options, code=1)
        assert (files / "clash.bcsv").read_bytes() == before
        shorter = make(tools, files / "shorter.bcsv", BASE[:10], "--metadata", "operator=me", "--file-codec", "stream")
        assert b"ends at row 10" in subprocess.run([tools["bcsvPatch"], shorter, patch, "-n"], capture_output=True).stderr
        run_bytes(tools["bcsvPatch"], shorter, patch, "-n", code=1)
        cut, damaged = files / "cut", files / "damaged"
        cut.write_bytes(patch.read_bytes()[:-30])
        damaged.write_bytes(patch.read_bytes()[:-100] + b"xxxx" + patch.read_bytes()[-96:])
        for bad in (cut, damaged, files / "base.bcsv"):
            run_bytes(tools["bcsvPatch"], files / "base.bcsv", bad, "-o", files / "out", code=2)
        assert not (files / "out").exists()
        run_bytes(tools["bcsvCompare"], "--diff", "--format", "patch", "-U", 0, files / "base.bcsv", files / "ours.bcsv", code=2)   # not without context

    def test_no_patch_if_a_file_is_damaged(self, tools, files):
        rows = [(t, t / 7, f"text {t * 7919}") for t in range(5000)]
        options = ["--file-codec", "packet", "--block-size", 64]
        base = make(tools, files / "long.bcsv", rows, *options)
        changed = make(tools, files / "changed.bcsv", [(t, v + (t % 1000 == 1), s) for t, v, s in rows], *options)
        content = bytearray(changed.read_bytes())
        content[len(content) * 2 // 3] ^= 0x55
        changed.write_bytes(content)
        run_bytes(tools["bcsvCompare"], "--diff", "--format", "patch", "-o", files / "p", base, changed, code=2)
        assert not (files / "p").exists() and not list(files.glob("*.tmp"))
        (files / "p").write_bytes(run_bytes(tools["bcsvCompare"], "--diff", "--format", "patch", base, changed, code=2))   # to a pipe: cut off
        run_bytes(tools["bcsvPatch"], base, files / "p", "-o", files / "out", code=2)


class TestMerge:
    def test_clean(self, tools, files):
        args = [files / "base.bcsv", files / "ours.bcsv", files / "theirs.bcsv"]
        assert run_bytes(tools["bcsvMerge"], *args, "-o", "-") == (files / "merged.bcsv").read_bytes()
        report = json.loads(run_bytes(tools["bcsvMerge"], *args, "-i", "--json"))
        assert report["clean"] and report["rows"] == 30 and report["changes_from_ours"] == 2 and report["changes_from_theirs"] == 2
        assert (files / "ours.bcsv").read_bytes() == (files / "merged.bcsv").read_bytes()

    def test_conflict(self, tools, files):
        args = [files / "base.bcsv", files / "ours.bcsv", files / "clash.bcsv"]
        report = json.loads(run_bytes(tools["bcsvMerge"], *args, "-o", files / "out", "--json", code=1))
        assert not (files / "out").exists() and not report["clean"]
        conflict, = report["conflicts"]
        assert (conflict["kind"], conflict["base_start"], conflict["ours"], conflict["theirs"]) == ("rows", 10, [{"t": 10, "v": 99.5, "s": "FAULT"}], [{"t": 10, "v": 55.5, "s": "FAULT"}])
        assert json.loads(run_bytes(tools["bcsvMerge"], "-n", *args, "--json", code=1))["written"] is False
        assert b"out: 31 rows, 2 changes from ours, 0 from theirs" in run_bytes(tools["bcsvMerge"], *args, "-o", files / "out", "--prefer", "ours")
        (files / "out").unlink()
        run_bytes(tools["bcsvMerge"], *args, "-o", files / "out", "--prefer", "theirs")
        assert b"10,55.5," in run_bytes(tools["bcsv2csv"], "-", stdin=(files / "out").read_bytes())

    @pytest.mark.parametrize("codec", ["packet_lz4", "stream"])
    def test_an_interrupted_side_is_an_error(self, tools, files, codec):
        """Its missing rows would count as deleted."""
        cut = files / "cut.bcsv"
        content = run_bytes(tools["bcsvConvert"], "--file-codec", codec, files / "theirs.bcsv", "-")
        cut.write_bytes(content)
        run_bytes(tools["bcsvMerge"], files / "base.bcsv", files / "ours.bcsv", cut, "-n")
        cut.write_bytes(content[:-5])
        for sides in ((files / "ours.bcsv", cut), (cut, files / "ours.bcsv")):
            run_bytes(tools["bcsvMerge"], files / "base.bcsv", *sides, "-o", files / "out", "--prefer", "ours", code=2)
        assert not (files / "out").exists()
        run_bytes(tools["bcsvMerge"], cut, files / "ours.bcsv", files / "theirs.bcsv", "-o", files / "out", "--prefer", "ours")   # the base may be

    def test_columns_of_one_side(self, tools, files):
        wider = make(tools, files / "wider.bcsv", [(w, t, v, s) for w, (t, v, s) in enumerate(BASE)], "--metadata", "operator=me", "--metadata", "bcsv.col.0.unit=m",
                     header="w,t,v,s", types="w=int8,t=int32,v=double,s=string")
        tagged = files / "tagged.bcsv"
        tagged.write_bytes(run_bytes(tools["bcsvSed"], "--metadata", "bcsv.col.1.unit=V", "--metadata", "operator=you", files / "base.bcsv"))
        for a, b in ((wider, tagged), (tagged, wider)):
            header = run_bytes(tools["bcsvHeader"], "-m", "-", stdin=run_bytes(tools["bcsvMerge"], files / "base.bcsv", a, b, "-o", "-")).decode()
            assert "Columns: 4" in header and 'bcsv.col.2.unit (string) = "V"' in header and 'bcsv.col.0.unit (string) = "m"' in header and '"you"' in header
        run_bytes(tools["bcsvMerge"], files / "base.bcsv", wider, files / "clash.bcsv", "-o", files / "out", code=1)


@pytest.mark.skipif(not shutil.which("git"), reason="no git")
class TestGit:
    @pytest.fixture
    def repo(self, tools, files):
        path = files / "repo"
        path.mkdir()
        env = {**os.environ, "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_SYSTEM": os.devnull, "GIT_PAGER": "cat", "NO_COLOR": "1"}

        def git(*args, code=0):
            result = subprocess.run(["git", *args], cwd=path, env=env, capture_output=True, encoding="utf-8")
            assert result.returncode == code, result
            return result.stdout + result.stderr

        def commit(name, source):
            shutil.copy(files / f"{source}.bcsv", path / "my data.bcsv")
            git("add", "-A")
            git("commit", "-q", "-m", name)

        tool = lambda name: '"' + str(tools[name]).replace("\\", "/") + '"'
        git("init", "-q", "-b", "main", ".")
        git("config", "user.name", "t")
        git("config", "user.email", "t@example.com")
        git("config", "diff.bcsv.command", tool("bcsvCompare") + " --git")
        git("config", "diff.bcsvtext.textconv", tool("bcsv2csv") + " -o -")
        git("config", "merge.bcsv.driver", tool("bcsvMerge") + " --git %O %A %B %P")
        (path / ".gitattributes").write_text("*.bcsv diff=bcsv merge=bcsv\n")
        commit("base", "base")
        return path, git, commit

    def test_diff(self, tools, files, repo):
        path, git, commit = repo
        shutil.copy(files / "ours.bcsv", path / "my data.bcsv")
        out = git("diff")
        assert out.startswith("diff --git a/my data.bcsv b/my data.bcsv\n--- a/my data.bcsv\n+++ b/my data.bcsv\n") and '+[10] t=10 v=99.5 s="FAULT"' in out
        commit("ours", "ours")
        assert '-[10] t=10 v=5 s="OK"' in git("log", "-p", "--ext-diff", "-1")
        recoded = run_bytes(tools["bcsvConvert"], "--row-codec", "flat", "-", "-", stdin=(path / "my data.bcsv").read_bytes())
        (path / "my data.bcsv").write_bytes(recoded)
        assert "only the encoding differs" in git("diff")
        git("rm", "-q", "--cached", "my data.bcsv")
        assert "deleted file: 3 columns, 31 rows" in git("diff", "--cached")

    def test_diff_goes_on_after_a_file_that_is_no_bcsv_file(self, files, repo):
        path, git, commit = repo
        (path / "a.bcsv").write_text("junk")
        (path / "b.bcsv").write_text("")
        git("add", "-A")
        out = git("diff", "--cached")
        assert out.count("diff --git") == 2 and out.count("cannot be compared") == 2
        git("commit", "-q", "-m", "junk")
        shutil.copy(files / "ours.bcsv", path / "a.bcsv")
        shutil.copy(files / "ours.bcsv", path / "my data.bcsv")
        out = git("diff")
        assert "cannot be compared: a.bcsv" in out.replace("a/a.bcsv", "a.bcsv") and '+[10] t=10 v=99.5 s="FAULT"' in out

    def test_textconv(self, files, repo):
        path, git, commit = repo
        (path / ".gitattributes").write_text("*.bcsv diff=bcsvtext\n")
        commit("ours", "ours")
        assert '-10,5,"OK"\n+10,99.5,"FAULT"\n' in git("show", "--format=", "HEAD", "--", "my data.bcsv")
        assert 'my data.bcsv:10,99.5,"FAULT"' in git("grep", "--textconv", "FAULT")

    def test_merge(self, tools, files, repo):
        path, git, commit = repo
        git("checkout", "-q", "-b", "side")
        commit("theirs", "theirs")
        git("checkout", "-q", "-b", "clash", "main")
        commit("clash", "clash")
        git("checkout", "-q", "main")
        commit("ours", "ours")
        git("merge", "-q", "--no-edit", "side")
        assert (path / "my data.bcsv").read_bytes() == (files / "merged.bcsv").read_bytes()
        # A conflict: ours is kept there, and everything else is merged.
        out = git("merge", "--no-edit", "clash", code=1)
        assert "CONFLICT (kept ours) my data.bcsv: row 10" in out
        assert git("status", "--short") == 'UU "my data.bcsv"\n'
        assert (path / "my data.bcsv").read_bytes() == (files / "merged.bcsv").read_bytes()
        assert "Unmerged path my data.bcsv" in git("diff", "--cached")
        for number, name in ((1, "base"), (2, "ours"), (3, "theirs")):   # the recipe in CLI_TOOLS.md
            content = subprocess.run(["git", "show", f":{number}:my data.bcsv"], cwd=path, capture_output=True, check=True).stdout
            (files / f"version.{name}").write_bytes(content)
        run_bytes(tools["bcsvMerge"], *(files / f"version.{name}" for name in ("base", "ours", "theirs")), "--prefer", "theirs", "--overwrite", "-o", path / "my data.bcsv")
        assert b"10,55.5," in run_bytes(tools["bcsv2csv"], path / "my data.bcsv", "-")
        git("merge", "--abort")

    def test_rebase_and_cherry_pick(self, tools, files, repo):
        path, git, commit = repo
        git("checkout", "-q", "-b", "side")
        commit("theirs", "theirs")
        git("checkout", "-q", "-b", "picked", "main")
        git("checkout", "-q", "main")
        commit("ours", "ours")
        git("rebase", "-q", "main", "side")
        assert (path / "my data.bcsv").read_bytes() == (files / "merged.bcsv").read_bytes()
        git("checkout", "-q", "picked")
        git("cherry-pick", "main")
        assert (path / "my data.bcsv").read_bytes() == (files / "ours.bcsv").read_bytes()
