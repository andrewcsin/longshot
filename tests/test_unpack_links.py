"""Game-free: the release's Python unpackers write nothing through a link they wrote. Each link alone stays inside the
folder (`a/b -> ..`, `a/b/c -> ..`), but a member written through an earlier link (`a/b/c` lands at `a/..`, the folder's
parent) escapes it: scripts/tools.py unpack (a tool's .tar.zst) and scripts/longshot_builder.py unpack_member (a pack's
member) refuse it, and a file over a link they made. builder/crates/build-driver/src/sources.rs has the same test.

    python -I -B tests/test_unpack_links.py
"""
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


tools = load("tools_under_test", ROOT / "scripts" / "tools.py")
lb = load("longshot_build_under_test", ROOT / "scripts" / "longshot_builder.py")
HAVE_ZSTD = bool(shutil.which("zstd"))
HOSTILE = [("a/b", 2, b".."), ("a/b/c", 2, b".."), ("a/b/c/escaped", 0, b"x")]
OVER = [("a/l", 2, b"x"), ("a/l", 0, b"y")]
FINE = [("usr/lib/a.so", 0, b"a"), ("lib", 2, b"usr/lib")]


def member(entries):
    """A pack member's bytes before compression (sources.rs's format)"""
    out = io.BytesIO()
    out.write(lb.MAGIC)
    for rel, mode, data in entries:
        name = rel.encode()
        out.write(struct.pack("<H", len(name)) + name + bytes([mode]) + struct.pack("<Q", len(data)))
        out.write(hashlib.sha256(data).digest() + data)
    out.write(struct.pack("<HQ", 0, len(entries)))
    return out.getvalue()


def archive(entries, path):
    """A tool's .tar.zst of entries (mode 2: a link to the bytes)"""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w") as t:
        for rel, mode, data in entries:
            info = tarfile.TarInfo(rel)
            if mode == 2:
                info.type, info.linkname = tarfile.SYMTYPE, data.decode()
            else:
                info.size = len(data)
            t.addfile(info, None if mode == 2 else io.BytesIO(data))
    r = subprocess.run(["zstd", "-q", "-c"], input=raw.getvalue(), capture_output=True, check=True)
    path.write_bytes(r.stdout)
    return str(path)


@unittest.skipUnless(os.name == "posix", "symbolic links")
class Links(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="unpack-links-"))
        self.addCleanup(shutil.rmtree, self.dir, True)

    def escaped(self):
        return any(p.name == "escaped" for p in self.dir.parent.iterdir()) or (self.dir / "escaped").exists()

    def test_a_pack_member(self):
        for entries in (HOSTILE, OVER):
            out = self.dir / ("m%d" % len(entries))
            with self.subTest(entries), self.assertRaises(SystemExit):
                lb.unpack_member(member(entries), str(out))
        self.assertFalse(self.escaped(), "a file landed outside the folder")
        self.assertEqual(lb.unpack_member(member(FINE), str(self.dir / "fine")), 2)

    @unittest.skipUnless(HAVE_ZSTD, "the zstd program")
    def test_a_tool_archive(self):
        for n, entries in enumerate((HOSTILE, OVER)):
            path = archive(entries, self.dir / ("t%d.tar.zst" % n))
            with self.subTest(entries), self.assertRaises(SystemExit):
                tools.unpack(path, "-", str(self.dir / ("tool%d" % n)))
            self.assertFalse((self.dir / ("tool%d.part" % n)).exists(), "nothing half unpacked is left")
        self.assertFalse(self.escaped(), "a file landed outside the folder")
        self.assertEqual(tools.unpack(archive(FINE, self.dir / "f.tar.zst"), "-", str(self.dir / "fine")), 2)


if __name__ == "__main__":
    unittest.main()
