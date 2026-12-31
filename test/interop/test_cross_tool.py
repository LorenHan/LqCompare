import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
EXE = Path(os.environ.get("LQCOMPARE_EXE", ROOT / "dist/windows/LqCompare.exe")).resolve()
TGIT = Path(os.environ.get("TORTOISEGIT_MERGE", r"C:\Program Files\TortoiseGit\bin\TortoiseGitMerge.exe"))
GIT = shutil.which("git")


def examples():
    yield "plain", "file.txt", b"a\nb\nend\n", b"a\nc\nend\n"
    yield "spaces", "with space.txt", b"a\nb\nc\n", b"a\nadd\nb\nc\n"
    yield "utf8-name", "\u6570\u636e \u2206.txt", b"a\nb\n", b"a\nnew\n"
    yield "crlf", "crlf.txt", b"a\r\nold\r\n", b"a\r\nnew\r\n"
    yield "mixed", "mixed.txt", b"a\r\nb\nc\r\n", b"a\r\nb\r\nc\n"
    yield "no-final", "tail.txt", b"a\nold", b"a\nnew"
    yield "final-added", "tail.txt", b"plain", b"plain\n"
    yield "final-removed", "tail.txt", b"plain\n", b"plain"
    yield "empty-before", "empty.txt", b"", b"hello\n"
    yield "empty-after", "empty.txt", b"bye\n", b""
    yield "utf8-bom", "utf8.txt", b"\xef\xbb\xbfold\n", b"\xef\xbb\xbfnew\n"
    yield "utf8", "utf8.txt", "e\u0301 \u4e2d\n".encode(), "\u00e9 \U0001f60a\n".encode()
    yield "literal-headers", "literal.txt", b"@@ literal\n-- old\nend\n", b"@@ literal\n++ new\nend\n"
    yield "move", "moved.txt", b"A\nB\n1\n2\n3\n4\n", b"1\n2\n3\n4\nA\nB\n"
    yield "bulk", "bulk.txt", b"old\nend\n", b"extra\n" * 1200 + b"new\nend\n"
    yield "long", "long.txt", b"x" * 66000 + b"1\n", b"x" * 66000 + b"2\n"


@unittest.skipUnless(GIT, "Git is required for patch verification")
class PatchInterop(unittest.TestCase):
    def check_example(self, directory, name, original, modified, producer):
        left = Path("before") / name
        right = Path("after") / name
        patch = Path("changes.diff")
        for path, data in ((left, original), (right, modified)):
            (directory / path).parent.mkdir()
            (directory / path).write_bytes(data)

        def execute(args):
            result = subprocess.run(args, cwd=directory, capture_output=True, timeout=25,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            self.assertEqual(result.returncode, 0, (args, result.stderr[:500], result.stdout[:500]))
            return result.stdout

        if producer == "TortoiseGitMerge":
            # 在临时仓库内明确保留行尾，避免本机的 Git 自动转换抹掉仅换行的变化。
            execute([GIT, "init", "--quiet"])
            execute([GIT, "config", "--local", "core.autocrlf", "false"])
            (directory / ".gitattributes").write_bytes(b"* -text\n")
            # 该工具的选项解析要求双引号紧跟冒号，路径来自上面的固定测试数据。
            execute(f'"{TGIT}" /createunifieddiff /origfile:"{left.as_posix()}" '
                    f'/modifiedfile:"{right.as_posix()}" /outfile:"{patch}"')
            strip = 2
        else:
            execute([EXE, "--json", "--create-patch", patch, f"--patch-path={name}", left, right])
            strip = 1
        self.assertTrue((directory / patch).is_file())
        for reverse, path, data in ((False, left, original), (True, right, modified)):
            args = [EXE, "--json", "--check-patch", patch, f"--strip={strip}", "--root", path.parent]
            if reverse:
                args.append("--reverse-patch")
            summary = json.loads(execute(args))
            self.assertEqual(summary["status"], "applicable")
            self.assertEqual(summary["files"][0]["path"], name)
            self.assertEqual((directory / path).read_bytes(), data)

        # 仅在临时副本上实做补丁，正反两次校验全部原始字节。
        target = directory / "scratch"
        target.mkdir()
        execute([GIT, "init", "--quiet", "scratch"])
        (target / name).write_bytes(original)
        for args, expected in (([], modified), (["--reverse"], original)):
            execute([GIT, "-C", "scratch", "-c", "core.autocrlf=false", "apply",
                     f"-p{strip}", *args, "../changes.diff"])
            self.assertEqual((target / name).read_bytes(), expected)

    def compare_producer(self, producer):
        for label, file, original, modified in examples():
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                self.check_example(Path(tmp), file, original, modified, producer)

    @unittest.skipUnless(TGIT.is_file(), "TortoiseGitMerge is unavailable")
    def test_tortoisegitmerge(self):
        self.compare_producer("TortoiseGitMerge")

    def test_lqcompare(self):
        self.compare_producer("LqCompare")


if __name__ == "__main__":
    unittest.main()
