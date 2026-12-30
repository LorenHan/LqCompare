import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


EXE = Path(os.environ.get("LQCOMPARE_EXE", Path(__file__).resolve().parents[2] / "dist/windows/LqCompare.exe"))


class ExternalTools(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.old = self.root / "original file.txt"
        self.new = self.root / "new=file.txt"
        self.patch = self.root / "review.diff"
        self.before = b"one\ntwo\nthree\nfour\nend"
        self.after = b"one\nTWO\nthree\nfour\nlast\n"
        self.old.write_bytes(self.before)
        self.new.write_bytes(self.after)

    def invoke(self, *args, code=0):
        result = subprocess.run([EXE, "--json", *args], cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, code, (args, result.stdout, result.stderr))
        report = json.loads(result.stdout)
        self.assertEqual(report["exitCode"], code)
        return report

    def export(self, *args, code=0):
        return self.invoke("--create-patch", self.patch, *args, self.old, self.new, code=code)

    def check(self, *args, code=0):
        return self.invoke("--check-patch", self.patch, "--root", self.root, *args, code=code)

    def test_context_target_and_reversal(self):
        target = self.root / "src" / "item.txt"
        target.parent.mkdir()
        target.write_bytes(self.before)
        report = self.export("--context=0", "--patch-path=src/item.txt")
        self.assertEqual((report["hunks"], report["added"], report["removed"]), (2, 2, 2))
        headers = self.patch.read_bytes().splitlines()[:2]
        self.assertEqual([line.rstrip(b"\t") for line in headers], [b"--- a/src/item.txt", b"+++ b/src/item.txt"])
        preview = self.check()
        self.assertEqual(preview["files"][0]["operation"], "modify")
        self.assertEqual(len(preview["files"][0]["hunks"]), 2)
        self.assertEqual(target.read_bytes(), self.before)
        target.write_bytes(self.after)
        self.assertEqual(self.check(code=1)["blocked"], 1)
        self.assertEqual(self.check("--reverse-patch")["status"], "applicable")
        self.assertEqual(target.read_bytes(), self.after)

    def test_offset_and_crlf(self):
        self.export()
        self.old.write_bytes(b"prefix\n" + self.before)
        self.assertEqual(self.check("--max-offset=0", code=1)["status"], "blocked")
        self.assertEqual(self.check()["files"][0]["hunks"][0]["offset"], 1)
        self.patch.write_bytes(self.patch.read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(self.check("--strip-transport-cr")["relocated"], 1)
        self.assertEqual(self.old.read_bytes(), b"prefix\n" + self.before)

    def test_strip_and_create(self):
        self.patch.write_bytes(b"--- /dev/null\n+++ plain.txt\n@@ -0,0 +1,1 @@\n+hello\n")
        self.assertEqual(self.check("--strip=0")["files"][0]["operation"], "create")
        self.assertFalse((self.root / "plain.txt").exists())

    def test_reject_existing_inputs_and_binary(self):
        self.export("--patch-path=../outside", code=3)
        self.assertFalse(self.patch.exists())
        self.invoke("--create-patch", self.old, self.old, self.new, code=3)
        self.assertEqual(self.old.read_bytes(), self.before)
        self.patch.write_bytes(b"existing")
        self.export(code=3)
        self.assertEqual(self.patch.read_bytes(), b"existing")
        self.check(code=3)
        self.patch.unlink()
        self.new.write_bytes(b"binary\x00content")
        self.export(code=3)
        self.assertFalse(self.patch.exists())

    def test_json_usage_and_conflicts(self):
        result = subprocess.run([EXE, "--unknown", "--json"], cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(json.loads(result.stdout)["exitCode"], 2)
        for args in (["--line=0"], ["--root=."], ["--strip=-1"], ["--check-patch=review.diff"],
                     ["--create-patch=example", "--ignore-case", "a", "b"],
                     ["--swap", "a"], ["--swap", "a", "b", "c"], ["--unknown"]):
            self.assertEqual(self.invoke(*args, code=2)["status"], "error")

    @unittest.skipUnless(os.name == "nt", "Windows tool syntax")
    def test_log_cannot_modify_merge_target(self):
        destination = self.root / "result.txt"
        destination.write_bytes(b"existing merge")
        result = subprocess.run([EXE, "--new-instance", f"/base:{self.old}", f"/theirs:{self.new}",
                                 f"/mine:{self.old}", f"/merged:{destination}", f"--log={destination}"],
                                cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(destination.read_bytes(), b"existing merge")

    @unittest.skipUnless(os.name == "nt", "Windows tool syntax")
    def test_script_rejects_external_patch_command(self):
        (self.root / "job.lqs").write_text("compare /createunifieddiff /origfile:a /modifiedfile:b /outfile:c\n")
        result = subprocess.run([EXE, "@job.lqs"], cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 2)
        self.assertFalse((self.root / "c").exists())

    @unittest.skipUnless(os.name == "nt", "Windows tool syntax")
    def test_tortoisegit(self):
        self.invoke("/CreateUnifiedDiff", f"/origFile:{self.old}", f"/modifiedFile:{self.new}",
                    f"/outfile:{self.patch}")
        self.assertEqual(self.check()["status"], "applicable")
        self.invoke(f"/BASE:{self.old}", f"/mine:{self.new}", code=1)
        self.invoke("/base:a", "/mine:b", "/Base:c", code=2)
        self.invoke("/base:a", "/mine:b", "--left=x", code=2)
        self.invoke("/base:a", "/mine:b", "/merged:out", code=2)
        self.invoke("/createunifieddiff", "/origfile:one", code=2)
        self.assertEqual(self.old.read_bytes(), self.before)
        self.assertEqual(self.new.read_bytes(), self.after)


if __name__ == "__main__":
    unittest.main()
