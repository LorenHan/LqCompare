import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


EXE = Path(os.environ.get("LQCOMPARE_EXE", Path(__file__).resolve().parents[2] / "dist/windows/LqCompare.exe"))


class ComparisonTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.left = self.root / "left"
        self.right = self.root / "right"

    def run_cli(self, *args, code=0):
        result = subprocess.run([EXE, *args], cwd=self.root, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, code, (args, result.stdout, result.stderr))
        return result.stdout

    def compare(self, *args, code=0):
        return json.loads(self.run_cli("--json", *args, "left", "right", code=code))

    def test_whitespace_and_normalization(self):
        for flag, left, right in [
            ("--ignore-space-change", "a  b", " a\tb "),
            ("--ignore-leading-numbers", "23) item", "1. item"),
            ("--ignore-dates", "2026-01-01T10:21:00Z", "2000/1/1"),
            ("--ignore-guids", "{12345678-abcd-1234-0000-abcdef012345}", "f2345678-abcd-1234-0000-abcdef012345"),
            ("--ignore-addresses", "0xabc", "0x123"),
        ]:
            with self.subTest(flag=flag):
                self.left.write_text(left)
                self.right.write_text(right)
                self.compare(code=1)
                self.assertEqual(self.compare(flag)["ignored"], 1)
                self.right.write_text(right + "extra")
                self.compare(flag, code=1)
        self.left.write_text("a b")
        self.right.write_text("ab")
        self.compare("--ignore-space-change", code=1)
        self.compare("--ignore-whitespace")

    def test_literal_placeholders(self):
        for flag, left, literal in [
            ("--ignore-leading-numbers", "3. item", "<NUM>item"),
            ("--ignore-dates", "2026-01-01", "<DATE>"),
            ("--ignore-addresses", "0xabc", "<HEX>"),
            ("--ignore-guids", "12345678-abcd-1234-abcd-abcdef123456", "<GUID>"),
        ]:
            with self.subTest(flag=flag):
                self.left.write_text(left)
                self.right.write_text(literal)
                self.compare(flag, code=1)
                self.right.write_text(literal.lower())
                self.compare(flag, "--ignore-case", "--ignore-whitespace", code=1)

    def test_encoding_and_bom(self):
        text = "caf\u00e9"
        self.left.write_bytes(text.encode("latin1"))
        self.right.write_bytes(text.encode())
        self.compare("--left-encoding=ISO-8859-1")
        self.compare("--encoding=ISO-8859-1", "--right-encoding=UTF-8")
        self.left.write_bytes(text.encode("utf-8-sig"))
        self.assertTrue(self.compare()["bomIgnored"])
        self.assertTrue(self.compare("--bom=difference", code=1)["bomDifference"])
        self.left.write_bytes(text.encode("utf-16"))
        self.assertTrue(self.compare(code=1)["bomDifference"])
        self.compare("--bom=ignore", "--report=html", "--report-file=bom.html")
        self.assertIn("byte order mark presence was ignored", (self.root / "bom.html").read_text(encoding="utf-8"))

    def test_details_and_html(self):
        self.left.write_bytes(b"start\nend\r\n")
        self.right.write_bytes(b"start\nmiddle\nend\n")
        result = self.compare("--alignment=patience", "--details", "--report=html", "--report-file=diff.html", code=1)
        self.assertEqual(result["alignment"], "patience")
        self.assertEqual(result["changes"], [dict(change="insert", leftStart=2, leftCount=0, rightStart=2, rightCount=1)])
        self.assertTrue(result["leftMixedEol"])
        self.assertFalse(result["rightMixedEol"])
        self.assertIn("<td>insert</td>", (self.root / "diff.html").read_text(encoding="utf-8"))

    def test_folders(self):
        for root in self.left, self.right:
            root.mkdir()
            (root / "same.txt").write_bytes(b"same")
            (root / "sub").mkdir()
        (self.left / "sub" / "nested").write_bytes(b"nested")
        (self.left / "ignore.bin").write_bytes(b"other")
        (self.left / "A&B.txt").write_bytes(b"1234")
        (self.right / "a&b.txt").write_bytes(b"1235")
        os.utime(self.left / "A&B.txt", (1715000000, 1715000000))
        os.utime(self.right / "a&b.txt", (1715000010, 1715000010))
        options = ["--mask=*.txt", "--ignore-name-case", "--details", "--differences-only"]
        result = self.compare(*options, "--time-tolerance=10", "--report=html", "--report-file=result.html", code=1)
        self.assertEqual(result["differences"], 1)
        self.assertEqual(len(result["entries"]), 1)
        row = result["entries"][0]
        self.assertEqual(row["time"], "right-newer")
        self.assertEqual(row["firstDifference"], 3)
        self.assertEqual(row["evidence"], "byte-different")
        self.assertTrue(row["nameCaseDifference"])
        self.assertIn("&amp;", (self.root / "result.html").read_text(encoding="utf-8"))
        self.assertIn("<td>*.txt</td>", (self.root / "result.html").read_text(encoding="utf-8"))
        self.assertIn("<th>excluded</th>", (self.root / "result.html").read_text(encoding="utf-8"))
        self.assertEqual(self.compare(*options, "--time-tolerance=15000", code=1)["entries"][0]["time"], "same")
        self.assertEqual(self.compare(*options, "--mask=-a&b.txt")["entries"], [])
        self.assertEqual(self.compare("--no-recursive", "--ignore-name-case", code=1)["differences"], 2)

    def test_script_rules(self):
        self.left.write_bytes(b"1. ab  cd")
        self.right.write_bytes(b"3. ab cd")
        (self.root / "job.lqs").write_text(
            "load left right --ignore-leading-numbers\n"
            "compare --ignore-space-change --alignment=patience --similar-lines --similarity-threshold=75 --details\n"
            "report json result.json\n"
        )
        self.run_cli("@job.lqs")
        result = json.loads((self.root / "result.json").read_bytes())
        self.assertEqual(result["alignment"], "patience")
        self.assertEqual(result["changes"], [])

    def test_invalid_options(self):
        self.left.write_bytes(b"abc")
        self.right.write_bytes(b"abc")
        for args in [
            ["--ignore-space-change", "--ignore-whitespace"], ["--bom=maybe"], ["--mask=*.txt"],
            ["--time-tolerance=-1"], ["--alignment=invalid"], ["--left-encoding=invalid"],
        ]:
            self.run_cli("--silent", *args, "left", "right", code=2)
        self.compare("--details", "--report=html", "--report-file=left", code=3)
        self.assertEqual(self.left.read_bytes(), b"abc")


if __name__ == "__main__":
    unittest.main()
