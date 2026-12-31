import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


EXE = Path(os.environ.get("LQCOMPARE_EXE", Path(__file__).resolve().parents[2] / "dist/windows/LqCompare.exe"))


class BulkComparisonTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        # 三行修改前后各有重复的新增行，末尾再放一个独立新增和一行修改。
        padding = ("padding" * 30 + "\n") * 500
        before = "header\n"
        after = "header\n" + padding
        for i in range(3):
            suffix = "data_" * 40 + "\n"
            before += f"item_{i} = old # " + suffix
            after += f"item_{i} = new # " + suffix + padding
        self.before = (before + "section\nclosing\nlimit: 40\nend").encode()
        self.after = (after + "section\nitem\nclosing\nlimit: 44\nend").encode()
        (self.root / "left").write_bytes(self.before)
        (self.root / "right").write_bytes(self.after)

    def invoke(self, *args, code=0):
        result = subprocess.run([EXE, "--json", *args], cwd=self.root, timeout=15, capture_output=True)
        self.assertEqual(result.returncode, code, (args, result.stdout, result.stderr))
        return json.loads(result.stdout)

    def test_original_ranges_in_both_directions(self):
        forward = self.invoke("--details", "left", "right", code=1)
        self.assertTrue(forward["similarityPairingLimited"])
        self.assertEqual(forward["changes"], [
            dict(change="replace", leftStart=2, leftCount=3, rightStart=2, rightCount=2003),
            dict(change="insert", leftStart=6, leftCount=0, rightStart=2006, rightCount=1),
            dict(change="replace", leftStart=7, leftCount=1, rightStart=2008, rightCount=1),
        ])
        reverse = self.invoke("--details", "right", "left", code=1)
        self.assertEqual(reverse["changes"], [
            dict(change="replace", leftStart=2, leftCount=2003, rightStart=2, rightCount=3),
            dict(change="delete", leftStart=2006, leftCount=1, rightStart=6, rightCount=0),
            dict(change="replace", leftStart=2008, leftCount=1, rightStart=7, rightCount=1),
        ])
        self.assertEqual(forward["lineChanges"], [
            dict(change="insert", leftStart=2, leftCount=0, rightStart=2, rightCount=500),
            dict(change="replace", leftStart=2, leftCount=1, rightStart=502, rightCount=1),
            dict(change="insert", leftStart=3, leftCount=0, rightStart=503, rightCount=500),
            dict(change="replace", leftStart=3, leftCount=1, rightStart=1003, rightCount=1),
            dict(change="insert", leftStart=4, leftCount=0, rightStart=1004, rightCount=500),
            dict(change="replace", leftStart=4, leftCount=1, rightStart=1504, rightCount=1),
            dict(change="insert", leftStart=5, leftCount=0, rightStart=1505, rightCount=500),
            *forward["changes"][1:],
        ])
        self.assertEqual(reverse["lineChanges"], [
            dict(change="delete" if row["change"] == "insert" else "replace",
                 leftStart=row["rightStart"], leftCount=row["rightCount"],
                 rightStart=row["leftStart"], rightCount=row["leftCount"])
            for row in forward["lineChanges"]
        ])
        for result, added, removed in [(forward, 2001, 0), (reverse, 0, 2001)]:
            self.assertFalse(result["lineChangesTruncated"])
            self.assertEqual(result["insertedLines"], added)
            self.assertEqual(result["deletedLines"], removed)
            self.assertEqual(result["modifiedLines"], 4)

    def test_moved_function_does_not_mask_adjacent_modifications(self):
        moved = b"int run() {\n    return 12;\n}\n"
        shared = b"".join(f"record {i}\n".encode() for i in range(1000))
        (self.root / "left").write_bytes(moved + shared + b"retry = 3\n")
        (self.root / "right").write_bytes(shared + moved + b"retry = 7\n")
        for a, b, start, end in [("left", "right", 1, 1001), ("right", "left", 1001, 1)]:
            report = f"{a}.html"
            result = self.invoke("--details", "--report=html", f"--report-file={report}", a, b, code=1)
            self.assertEqual(result["moves"], [dict(count=3, leftStart=start, rightStart=end)])
            self.assertEqual(result["movedLines"], 3)
            self.assertFalse(result["movesTruncated"])
            self.assertEqual(result["modifiedLines"], 1)
            self.assertEqual(result["deletedLines"], 3)
            self.assertEqual(result["insertedLines"], 3)
            html = (self.root / report).read_text(encoding="utf-8")
            self.assertIn("<h2>Moved lines</h2>", html)
            self.assertIn("<h2>Line changes</h2>", html)
        self.assertNotIn("moves", self.invoke("left", "right", code=1))

    def test_repeated_edits_between_equal_sized_insertions(self):
        (self.root / "left").write_bytes(b"value = 1\n" * 600)
        padding = b"extra\n" * 350
        (self.root / "right").write_bytes(padding + b"value = 2\n" * 600 + padding)
        forward = self.invoke("--details", "left", "right", code=1)
        reverse = self.invoke("--details", "right", "left", code=1)
        for summary, inserted, deleted in [(forward, 700, 0), (reverse, 0, 700)]:
            self.assertEqual(summary["modifiedLines"], 600)
            self.assertEqual(summary["insertedLines"], inserted)
            self.assertEqual(summary["deletedLines"], deleted)
            self.assertEqual(len(summary["lineChanges"]), 3)
            self.assertEqual(summary["lineChanges"][1], dict(
                change="replace", leftStart=1 + deleted // 2, leftCount=600,
                rightStart=1 + inserted // 2, rightCount=600))

    def test_truncated_ranges_keep_full_counts(self):
        # 每行修改前各新增一行，整处改动只有一处，行范围却有 4098 段。
        (self.root / "left").write_bytes("".join(f"item_{i} = 1\n" for i in range(2049)).encode())
        (self.root / "right").write_bytes("".join(f"extra\nitem_{i} = 2\n" for i in range(2049)).encode())
        result = self.invoke("--details", "left", "right", code=1)
        self.assertEqual(len(result["changes"]), 1)
        self.assertFalse(result["truncated"])
        self.assertEqual(len(result["lineChanges"]), 4096)
        self.assertTrue(result["lineChangesTruncated"])
        self.assertEqual(result["insertedLines"], 2049)
        self.assertEqual(result["modifiedLines"], 2049)

    def test_ignored_rows_and_opt_in(self):
        (self.root / "left").write_bytes(b"key=old\nname=A\n")
        (self.root / "right").write_bytes(b"KEY=old\nname=B\n")
        self.assertNotIn("lineChanges", self.invoke("left", "right", code=1))
        result = self.invoke("--details", "--ignore-case", "left", "right", code=1)
        self.assertEqual(result["modifiedLines"], 1)
        self.assertEqual(result["lineChanges"], [
            dict(change="replace", leftStart=2, leftCount=1, rightStart=2, rightCount=1),
        ])

    def test_patch_preview_in_both_directions(self):
        result = self.invoke("--create-patch=bulk.diff", "--patch-path=target", "left", "right")
        self.assertEqual((result["added"], result["removed"]), (2005, 4))
        target = self.root / "target"
        for data, args in [(self.before, []), (self.after, ["--reverse-patch"])]:
            target.write_bytes(data)
            preview = self.invoke("--check-patch=bulk.diff", "--root=.", *args)
            self.assertEqual(preview["status"], "applicable")
            self.assertEqual(target.read_bytes(), data)

    @unittest.skipUnless(shutil.which("git"), "Git is required for patch interoperability")
    def test_git_round_trip(self):
        self.invoke("--create-patch=bulk.diff", "--patch-path=target", "left", "right")
        target = self.root / "target"
        target.write_bytes(self.before)
        for args, expected in [([], self.after), (["--reverse"], self.before)]:
            subprocess.run(["git", "-c", "core.autocrlf=false", "apply", *args, "bulk.diff"],
                           cwd=self.root, check=True, timeout=15)
            self.assertEqual(target.read_bytes(), expected)


if __name__ == "__main__":
    unittest.main()
