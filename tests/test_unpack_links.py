"""Game-free: the release's Python unpackers write nothing through a link they wrote. Each link alone stays inside the
folder (`a/b -> ..`, `a/b/c -> ..`), but a member written through an earlier link (`a/b/c` lands at `a/..`, the folder's
parent) escapes it: scripts/longshot_builder.py unpack_member (a pack's member) refuses it, and a file over a link it
made. builder/crates/build-driver/src/sources.rs has the same test; a tool's .tar.zst, unpacked by longshot-builder,
build-driver's tools/archive.rs (an_archive_s_links_never_lead_a_file_out).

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


if __name__ == "__main__":
    unittest.main()
