"""Mesa's spirv_to_dxil.dll in the Windows build tools' third-party archive (scripts/tools.py, tools.lock):

  1. scripts/tools.py assemble third-party --mesa: a DLL with the bytes third_party/mesa-spirv-to-dxil/PROVENANCE.md pins
     goes into the archive at MESA_PREBUILT, beside the archive's other prebuilt files; one with other bytes is refused and
     no archive is written; the real note pins one.
  2. The archive tools.lock names for windows-x64 is the one with Mesa (its version says so), and the DLL's licenses are
     beside it in the repository (third_party/mesa-spirv-to-dxil/LICENSE: MIT, the BSD notices of SoftFloat and xxHash,
     BSL-1.0), each license the note names there.

    python -I -B tests/test_tools_mesa.py
"""
import contextlib
import hashlib
import importlib.util
import io
import os
import tempfile
import unittest
import zipfile
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("tools_lock", os.path.join(ROOT, "scripts", "tools.py"))
tools = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tools)
MESA = os.path.join(ROOT, "third_party", "mesa-spirv-to-dxil")


class AssembleMesa(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="tools-mesa-")
        d = self.tmp.name
        self.dll, self.prov, self.src = (os.path.join(d, n) for n in ("spirv_to_dxil.dll", "PROVENANCE.md", "tp.zip"))
        self.data = b"MZ" + bytes(range(256)) * 3
        with open(self.dll, "wb") as f:
            f.write(self.data)
        with open(self.prov, "w", encoding="utf-8") as f:
            f.write("placed beside the game: `x64/spirv_to_dxil.dll`\n(%s bytes, SHA-256 `%s`) of <https://x/y.7z>\n"
                    % (format(len(self.data), ","), hashlib.sha256(self.data).hexdigest()))
        with zipfile.ZipFile(self.src, "w") as z:
            z.writestr("third_party/sdl2/SDL3.dll", b"MZ sdl3")

    def tearDown(self):
        self.tmp.cleanup()

    def test_pinned_bytes_go_in(self):
        out = os.path.join(self.tmp.name, "out.zip")
        with mock.patch.object(tools, "MESA_PROVENANCE", self.prov), contextlib.redirect_stdout(io.StringIO()):
            tools.assemble_third_party(self.src, "third_party", out, set(), self.dll)
        with zipfile.ZipFile(out) as z:
            self.assertEqual(z.read(tools.MESA_PREBUILT), self.data)
            self.assertEqual(z.read("third_party/sdl2/SDL3.dll"), b"MZ sdl3")

    def test_without_mesa_none_added(self):
        out = os.path.join(self.tmp.name, "out.zip")
        with contextlib.redirect_stdout(io.StringIO()):
            tools.assemble_third_party(self.src, "third_party", out, set())
        with zipfile.ZipFile(out) as z:
            self.assertEqual(z.namelist(), ["third_party/sdl2/SDL3.dll"])

    def test_other_bytes_refused(self):
        with open(self.dll, "ab") as f:
            f.write(b"!")
        out = os.path.join(self.tmp.name, "out.zip")
        with mock.patch.object(tools, "MESA_PROVENANCE", self.prov), contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            tools.assemble_third_party(self.src, "third_party", out, set(), self.dll)
        self.assertFalse(os.path.exists(out))

    def test_the_real_note_pins_one(self):
        with open(tools.MESA_PROVENANCE, encoding="utf-8") as f:
            size, digest = tools.mesa_pinned(f.read())
        self.assertEqual(size, 10407936)
        self.assertEqual(len(digest), 64)

    def test_the_dll_place_is_in_the_part(self):
        self.assertEqual(tools.MESA_PREBUILT, "third_party/mesa-spirv-to-dxil/bin/spirv_to_dxil.dll")


class LockAndLicense(unittest.TestCase):
    def test_the_lock_takes_the_archive_with_mesa(self):
        with open(os.path.join(ROOT, "tools.lock"), encoding="utf-8") as f:
            lines = [l.split() for l in f if l.startswith("tool third-party ")]
        windows = [l for l in lines if l[3] == "windows-x64"]
        self.assertEqual(len(windows), 1)
        self.assertIn("-mesa-", windows[0][2])

    def test_the_licenses_are_beside_it(self):
        with open(os.path.join(MESA, "LICENSE"), encoding="utf-8") as f:
            text = f.read()
        for words in ("Permission is hereby granted, free of charge", "Berkeley SoftFloat Release 3e",
                      "BSD 2-Clause License", "Boost Software License - Version 1.0", "public domain"):
            self.assertIn(words, text)
        with open(tools.MESA_PROVENANCE, encoding="utf-8") as f:
            note = f.read()
        for name in ("MIT", "BSD-3-Clause", "BSD-2-Clause", "BSL-1.0", "`LICENSE`"):
            self.assertIn(name, note)


if __name__ == "__main__":
    unittest.main()
