import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

EXE = Path(os.environ.get("LQCOMPARE_EXE", Path(__file__).resolve().parents[2] / "dist/windows/LqCompare.exe")).resolve()


class FolderMoves(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.a, self.b = self.root / "source", self.root / "destination"
        self.a.mkdir()
        self.b.mkdir()

    def put(self, base, path, data):
        file = base / path
        file.parent.mkdir(exist_ok=True, parents=True)
        file.write_bytes(data)

    def invoke(self, *args, code=1):
        result = subprocess.run([EXE, "--json", *args], cwd=self.root, capture_output=True, timeout=45)
        self.assertEqual(result.returncode, code, (result.stdout[:600], result.stderr[:200]))
        return json.loads(result.stdout)

    def review(self, *args):
        return self.invoke("--find-moves", *args, self.a, self.b)

    def test_directory_move_with_renames_and_edits(self):
        self.put(self.a, "app/classic/old.cpp", b"int answer() { return 42; }\n")
        self.put(self.b, "src/modern/new.cpp", b"int answer() { return 42; }\n")
        self.put(self.a, "app/classic/config.ini", b"enabled = 1\n")
        self.put(self.b, "src/modern/config.ini", b"enabled = 0\n")
        self.put(self.a, "app/classic/theme.txt", b"client = blue\ndensity = compact\nborder = 1\n")
        self.put(self.b, "src/modern/colors.txt", b"client = blue\ndensity = compact\nborder = 2\n")
        self.put(self.a, "readme.txt", b"before")
        self.put(self.b, "readme.txt", b"after")
        plain = self.invoke("--details", self.a, self.b)
        self.assertNotIn("relocations", plain)
        result = self.review("--report=html", "--report-file=review.html")
        self.assertEqual(result["entries"], plain["entries"])
        self.assertEqual(result["differences"], plain["differences"])
        self.assertEqual((result["sameContentPairs"], result["sameNamePairs"], result["similarPairs"]), (1, 1, 1))
        matches = {p["leftPath"]: p for p in result["relocations"]}
        self.assertEqual(matches["app/classic/old.cpp"]["rightPath"], "src/modern/new.cpp")
        self.assertEqual(matches["app/classic/config.ini"]["evidence"], "same-name")
        self.assertIsNone(matches["app/classic/config.ini"]["similarity"])
        self.assertEqual(matches["app/classic/theme.txt"]["similarity"], 66)
        self.assertEqual(result["unpairedLeft"], 0)
        self.assertIn("Cross-folder matches", (self.root / "review.html").read_text(encoding="utf-8"))
        reverse = self.invoke("--find-moves", self.b, self.a)
        self.assertEqual({(p["leftPath"], p["rightPath"]) for p in result["relocations"]},
                         {(p["rightPath"], p["leftPath"]) for p in reverse["relocations"]})

    def test_duplicate_contents_never_choose_an_arbitrary_copy(self):
        self.put(self.a, "v1/start.js", b"duplicate")
        self.put(self.a, "v2/start.js", b"duplicate")
        self.put(self.b, "src/main.js", b"duplicate")
        self.put(self.a, "folder/one", b"")
        self.put(self.a, "folder/two", b"")
        self.put(self.b, "new/empty", b"")
        result = self.review()
        self.assertEqual(result["ambiguousFiles"], 6)
        self.assertEqual(result["relocations"], [])
        self.assertEqual(result["unpairedLeft"], 4)
        self.assertEqual(result["unpairedRight"], 2)

    def test_duplicate_names_and_unrelated_binary_content(self):
        self.put(self.a, "one/config", b"alpha")
        self.put(self.a, "two/config", b"beta")
        self.put(self.b, "three/config", b"gamma")
        self.put(self.a, "old.dat", b"\0one\ntwo lines\nthree lines\n")
        self.put(self.b, "new.dat", b"\0two\ntwo lines\nthree lines\n")
        self.assertEqual(self.review()["relocations"], [])

    def test_binary_hash_and_mask(self):
        data = b"\0" * 300000 + b"X"
        self.put(self.a, "lib/old.bin", data)
        self.put(self.b, "assets/new.bin", data)
        self.put(self.a, "text.txt", b"hello")
        self.put(self.b, "new.txt", b"hello")
        result = self.review("--mask=*.bin")
        self.assertEqual(result["sameContentPairs"], 1)
        self.assertEqual(result["relocations"][0]["leftPath"], "lib/old.bin")
        self.assertEqual(result["relocations"][0]["rightBytes"], str(len(data)))
        self.put(self.b, "assets/new.bin", data[:-1] + b"Y")
        self.assertEqual(self.review("--mask=*.bin")["relocations"], [])

    def test_uncertain_similar_pairs_require_unique_best_in_both_directions(self):
        base = b"title : page\nheight : 10\nwidth : 12\n"
        self.put(self.a, "old.txt", base + b"abcde")
        self.put(self.b, "copy-1.txt", base + b"first")
        self.put(self.b, "copy-2.txt", base + b"other")
        self.assertEqual(self.review()["relocations"], [])

    def test_only_changed_files_and_wrong_modes(self):
        self.put(self.a, "item.txt", b"abc")
        self.put(self.b, "item.txt", b"xyz")
        result = self.review()
        self.assertEqual(result["relocations"], [])
        self.assertEqual(result["differences"], 1)
        self.invoke("--find-moves", self.a / "item.txt", self.b / "item.txt", code=2)
        self.invoke("--find-moves", code=2)

    def test_same_basename_case_and_unambiguous_empty_file(self):
        self.put(self.a, "one/CONFIG.txt", b"1")
        self.put(self.b, "two/config.txt", b"2")
        self.assertEqual(self.review()["sameNamePairs"], 0)
        self.assertEqual(self.review("--ignore-name-case")["sameNamePairs"], 1)
        self.put(self.a, "before.empty", b"")
        self.put(self.b, "after.empty", b"")
        self.assertEqual(self.review()["sameContentPairs"], 1)


if __name__ == "__main__":
    unittest.main()
