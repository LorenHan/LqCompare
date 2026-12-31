import json
import os
from collections import defaultdict
from fnmatch import fnmatchcase
from pathlib import Path
from random import Random
import subprocess
import tempfile
import unittest


EXE = Path(os.environ.get("LQCOMPARE_EXE", Path(__file__).resolve().parents[2] / "dist/windows/LqCompare.exe")).resolve()
STAMP = 1715000000


def put(root, name, data):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    os.utime(path, (STAMP, STAMP))
    return path


def snapshot(folder):
    return {p.name: snapshot(p) if p.is_dir() else p.read_bytes() for p in folder.iterdir()}


def expected(left, right, fold, mask):
    rows = {}
    unmatched = [{}, {}]
    excluded = 0

    def matches(name):
        if not mask:
            return True
        hit = fnmatchcase(fold(name), fold(mask.lstrip("-")))
        return not hit if mask.startswith("-") else hit

    def visit(a, b, prefix):
        nonlocal excluded
        names_a = {fold(n): n for n in a}
        names_b = {fold(n): n for n in b}
        different = False
        for key in sorted(names_a.keys() | names_b.keys()):
            na, nb = names_a.get(key), names_b.get(key)
            x, y = a.get(na), b.get(nb)
            name = na or nb
            path = prefix + name
            xd, yd = isinstance(x, dict), isinstance(y, dict)
            conflict = x is not None and y is not None and xd != yd
            before = len(rows)
            nested = False
            # 掩码未命中目录本身时，仍需保留命中子项的祖先路径。
            if (xd or yd) and not (conflict and matches(name)):
                nested = visit(x if xd else {}, y if yd else {}, path + "/")
            if not matches(name) and before == len(rows):
                excluded += 1
                continue
            first, evidence = -1, "not-compared"
            if x is None or y is None:
                status = "right-only" if x is None else "left-only"
                if not xd and not yd:
                    unmatched[int(x is None)][fold(path)] = y if x is None else x
            elif conflict:
                status = "type-conflict"
            elif xd:
                status = "different" if nested else "equal"
            else:
                status = "equal" if x == y else "different"
                if len(x) == len(y):
                    evidence = "byte-identical" if x == y else "byte-different"
                    first = next((i for i, (u, v) in enumerate(zip(x, y)) if u != v), -1)
            different |= status != "equal"
            rows[path] = (status, xd or yd, len(x) if isinstance(x, bytes) else None,
                          len(y) if isinstance(y, bytes) else None, first, evidence, bool(na and nb and na != nb))
        return different

    visit(left, right, "")
    return rows, unmatched, excluded


class FolderOracle(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="folder-oracle-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.left = self.root / "left"
        self.right = self.root / "right"
        self.left.mkdir()
        self.right.mkdir()

    def invoke(self, a, b, *options):
        proc = subprocess.run([EXE, "--json", "--find-moves", *options, a, b],
                              cwd=self.root, capture_output=True, timeout=45)
        self.assertIn(proc.returncode, (0, 1), (proc.stdout[:500], proc.stderr[:200]))
        result = json.loads(proc.stdout)
        self.assertEqual(result["exitCode"], proc.returncode)
        return result

    def verify(self, *, ignore_case=False, mask="", changes=False):
        fold = str.casefold if ignore_case else str
        args = []
        if ignore_case:
            args.append("--ignore-name-case")
        if mask:
            args.append("--mask=" + mask)
        if changes:
            args.append("--differences-only")
        original = snapshot(self.left), snapshot(self.right)
        pairs = []
        for i, (a, b) in enumerate([(self.left, self.right), (self.right, self.left)]):
            with self.subTest(reverse=bool(i), mask=mask, ignore_case=ignore_case, changes=changes):
                rows, unmatched, excluded = expected(original[i], original[1-i], fold, mask)
                report = self.invoke(a, b, *args)
                count = sum(row[0] != "equal" for row in rows.values())
                self.assertEqual(report["differences"], count)
                self.assertEqual(report["exitCode"], int(bool(count)))
                self.assertEqual(report["status"], "different" if count else "equal")
                self.assertEqual(report.get("excluded", 0), excluded)
                shown = {k: v for k, v in rows.items() if not changes or v[0] != "equal"}
                self.assertCountEqual([r["path"] for r in report["entries"]], shown)
                for r in report["entries"]:
                    values = tuple(r[k] for k in ("status", "directory", "leftBytes", "rightBytes",
                                                   "firstDifference", "evidence"))
                    self.assertEqual(values + (r.get("nameCaseDifference", False),), shown[r["path"]], r["path"])
                    if r["leftBytes"] is not None and r["rightBytes"] is not None:
                        self.assertEqual(r["time"], "same", r["path"])
                # 直接按文件原始字节分组，重复内容不能随意配对。
                blobs = [defaultdict(list), defaultdict(list)]
                for j in (0, 1):
                    for name, data in unmatched[j].items():
                        blobs[j][data].append(name)
                exact = {(names[0], blobs[1][data][0]) for data, names in blobs[0].items()
                         if len(names) == 1 and len(blobs[1][data]) == 1}
                found = report["relocations"]
                self.assertEqual({(fold(p["leftPath"]), fold(p["rightPath"])) for p in found
                                  if p["evidence"] == "same-content"}, exact)
                self.assertEqual(report["sameContentPairs"], len(exact))
                for j, side in enumerate(("Left", "Right")):
                    paths = [fold(p[side.lower() + "Path"]) for p in found]
                    self.assertEqual(len(set(paths)), len(paths))
                    self.assertEqual(report["unpaired" + side], len(unmatched[j]) - len(found))
                    for path, pair in zip(paths, found):
                        self.assertEqual(int(pair[side.lower() + "Bytes"]), len(unmatched[j][path]))
                pairs.append({(p["leftPath"], p["rightPath"], p["evidence"], p["similarity"]) for p in found})
        if len(pairs) == 2:
            self.assertEqual(pairs[0], {(b, a, reason, score) for a, b, reason, score in pairs[1]})
        self.assertEqual((snapshot(self.left), snapshot(self.right)), original)

    def test_random_operations(self):
        for seed in (1089, 6727, 8807):
            with self.subTest(seed=seed):
                rng = Random(seed)
                for i in range(48):
                    name = f"set-{seed}/d{rng.randrange(5)}/sub {rng.randrange(3)}/unit-{i}.{rng.choice(('txt', 'bin'))}"
                    data = b"\0" + rng.randbytes(rng.randrange(5, 160))
                    put(self.left, name, data)
                    action = rng.choice(("delete", "move", "move", "append", "edit", "keep"))
                    if action == "delete":
                        continue
                    if action == "move":
                        name = f"set-{seed}/incoming/d{rng.randrange(4)}/renamed-{i}{Path(name).suffix}"
                    if action == "append":
                        data += b"\0" * rng.randrange(1, 200)
                    if action == "edit":
                        offset = rng.randrange(1, len(data))
                        data = data[:offset] + bytes([data[offset] ^ 1]) + data[offset+1:]
                    put(self.right, name, data)
                for i in range(20):
                    put(self.right, f"set-{seed}/added/file-{i}.txt", rng.randbytes(35))
                self.verify(changes=seed == 6727)
                self.verify(mask="*.txt" if seed != 8807 else "-*.bin", ignore_case=True)

    def test_conflicts_case_and_nested_masks(self):
        put(self.left, "Library/Config.TXT", b"old")
        put(self.right, "library/config.txt", b"new")
        put(self.left, "Library/Sub/part.txt", b"unchanged")
        put(self.right, "library/Sub/part.txt", b"unchanged")
        put(self.left, "Library/old.dat", b"moved")
        put(self.right, "library/new.dat", b"moved")
        put(self.left, "conflict", b"file")
        put(self.right, "conflict/nested/item.txt", b"descendant")
        put(self.left, "conflict.txt/child", b"descendant")
        put(self.right, "conflict.txt", b"file")
        for root in (self.left, self.right):
            (root / "empty").mkdir()
            put(root, "empty.txt", b"")
        self.verify()
        self.verify(ignore_case=True)
        self.verify(ignore_case=True, mask="*.txt", changes=True)
        self.verify(mask="*.never")

    def test_same_size_and_time_across_block_boundaries(self):
        for offset in (0, 65535, 65536, 262143, 262144):
            data = b"a" * offset
            put(self.left, f"archive/item-{offset}.bin", data + b"\xff")
            put(self.right, f"archive/item-{offset}.bin", data + b"\0")
        self.verify(changes=True)

    def test_repeated_real_moves(self):
        files = []
        for i in range(24):
            data = f"Data {i}".encode()
            put(self.left, f"source/part-{i}.txt", data)
            files.append(put(self.right, f"source/part-{i}.txt", data))
        self.verify()
        rng = Random(3406)
        for step in range(3):
            destination = self.right / f"revision-{step}"
            destination.mkdir()
            for i in rng.sample(range(len(files)), 16):
                files[i] = files[i].rename(destination / f"moved-{i}.txt")
            self.verify(changes=True)

    def test_unbalanced_shared_lines(self):
        header = b"export function main() {\n  renderView();\n"
        put(self.left, "original.js", header + b"  logOld();\n")
        put(self.right, "renamed.js", header + b"  logNew();\n")
        for i in range(32):
            padding = "".join(f"padding-{i}:{j}\n" for j in range(8)).encode()
            put(self.left, f"other-{i}.js", header + padding)
        for a, b in ((self.left, self.right), (self.right, self.left)):
            with self.subTest(left=a.name):
                report = self.invoke(a, b)
                self.assertFalse(report["relocationsLimited"])
                self.assertEqual(report["similarPairs"], 1)
                pair, = report["relocations"]
                self.assertEqual(pair["similarity"], 66)
                self.assertEqual({pair["leftPath"], pair["rightPath"]}, {"original.js", "renamed.js"})

    def test_candidate_limit_preserves_verified_pairs(self):
        put(self.left, "before.bin", b"\0identical")
        put(self.right, "after.bin", b"\0identical")
        put(self.left, "old/options.ini", b"before")
        put(self.right, "new/options.ini", b"after")
        put(self.left, "first.txt", b"shared line 1\nshared line 2\nbefore\n")
        put(self.right, "second.txt", b"shared line 1\nshared line 2\nafter\n")
        # 两侧各 512 个文件，每组 32 个。每对文件仅共享一条索引行，共 262144 对。
        for i in range(512):
            group = i // 32
            left = "".join(f"line-{group}-{j}\n" for j in range(16))
            right = "".join(f"line-{j}-{group}\n" for j in range(16))
            put(self.left, f"pool/left-{i}.txt", f"{left}label-left-{i}".encode())
            put(self.right, f"pool/right-{i}.txt", f"{right}label-right-{i}".encode())
        for a, b in ((self.left, self.right), (self.right, self.left)):
            with self.subTest(left=a.name):
                report = self.invoke(a, b)
                self.assertTrue(report["relocationsLimited"])
                self.assertEqual(report["sameContentPairs"], 1)
                self.assertEqual(report["sameNamePairs"], 1)
                self.assertEqual(report["similarPairs"], 0)
                self.assertCountEqual([p["evidence"] for p in report["relocations"]], ["same-content", "same-name"])


if __name__ == "__main__":
    unittest.main()
