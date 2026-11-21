"""tests/compiler_command.py's fixture_compiler: the C compiler a game-free check builds its fixture with. --cc first,
then $CC, each a program (spaces in its path included) or a command with its arguments, split by Windows rules on
Windows (a backslash stays) and as a shell would elsewhere; then on Windows the configured llvm-mingw's clang
(LONGSHOT_MINGW); then clang, gcc or cc on PATH; none: the check stops, naming itself.

python -I -B tests/test_compiler_command.py
"""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
import compiler_command  # noqa: E402


def env(**values):
    """os.environ without CC and LONGSHOT_MINGW, then `values`"""
    base = {k: v for k, v in os.environ.items() if k not in ("CC", "LONGSHOT_MINGW")}
    base.update(values)
    return mock.patch.dict(os.environ, base, clear=True)


def on(platform, which=None):
    """sys.platform as `platform`, and PATH holding only the programs of `which` (name -> path)"""
    table = which or {}
    return (mock.patch.object(compiler_command.sys, "platform", platform),
            mock.patch.object(compiler_command.shutil, "which", lambda name, *a, **k: table.get(name)))


class FixtureCompiler(unittest.TestCase):
    def pick(self, given, platform, which=None, **values):
        p, w = on(platform, which)
        with env(**values), p, w:
            return compiler_command.fixture_compiler(given, "test_x")

    def test_windows_cc_with_flags(self):
        self.assertEqual(self.pick(None, "win32", CC=r"C:\llvm-mingw\bin\clang.exe --target=x86_64-w64-mingw32"),
                         [r"C:\llvm-mingw\bin\clang.exe", "--target=x86_64-w64-mingw32"])
        self.assertEqual(self.pick(None, "win32", CC=r'"C:\Program Files\LLVM\bin\clang.exe" -O1'),
                         [r"C:\Program Files\LLVM\bin\clang.exe", "-O1"])

    def test_posix_cc_command(self):
        self.assertEqual(self.pick(None, "linux", CC="ccache gcc -m64"), ["ccache", "gcc", "-m64"])

    def test_cc_option_first(self):
        self.assertEqual(self.pick(r"C:\tools\clang.exe --target=x86_64-w64-mingw32", "win32", CC="gcc"),
                         [r"C:\tools\clang.exe", "--target=x86_64-w64-mingw32"])

    def test_existing_file_is_one_program(self):
        with tempfile.TemporaryDirectory() as tmp:
            cc = os.path.join(tmp, "my clang.exe")
            Path(cc).write_bytes(b"")
            self.assertEqual(self.pick(None, "win32", CC=cc), [cc])
            self.assertEqual(self.pick(None, "linux", CC=cc), [cc])

    def test_longshot_mingw_on_windows(self):
        with tempfile.TemporaryDirectory() as tmp:
            clang = os.path.join(tmp, "bin", "clang.exe")
            os.makedirs(os.path.dirname(clang))
            Path(clang).write_bytes(b"")
            self.assertEqual(self.pick(None, "win32", {"gcc": "/usr/bin/gcc"}, LONGSHOT_MINGW=tmp), [clang])
            self.assertEqual(self.pick(None, "win32", {"gcc": "/usr/bin/gcc"}, LONGSHOT_MINGW=tmp, CC=" "), [clang])
            # (elsewhere the folder's clang makes Windows programs: the native compiler on PATH is used)
            self.assertEqual(self.pick(None, "linux", {"gcc": "/usr/bin/gcc"}, LONGSHOT_MINGW=tmp), ["/usr/bin/gcc"])
            # (a folder without its clang is passed over)
            empty = os.path.join(tmp, "bin")
            self.assertEqual(self.pick(None, "win32", {"cc": "/usr/bin/cc"}, LONGSHOT_MINGW=empty), ["/usr/bin/cc"])

    def test_path_order(self):
        both = {"gcc": "/usr/bin/gcc", "clang": "/usr/bin/clang", "cc": "/usr/bin/cc"}
        self.assertEqual(self.pick(None, "linux", both), ["/usr/bin/clang"])
        self.assertEqual(self.pick(None, "linux", {"gcc": "/usr/bin/gcc", "cc": "/usr/bin/cc"}), ["/usr/bin/gcc"])

    def test_none(self):
        with self.assertRaises(SystemExit) as stop:
            self.pick(None, "linux")
        self.assertIn("test_x", str(stop.exception))


if __name__ == "__main__":
    unittest.main()
