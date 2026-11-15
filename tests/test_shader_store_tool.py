"""scripts/shader_store.py, the shader cache store's clean-up for development stores (no game needed): prune lets go of the stamps
nothing uses and keeps the newest --keep of them, never one a running game holds (its .lock, held as gpu/vk/shader_store.h holds
it, by a child process here) or one a --game folder's record names, and never the shared folder; ls lists them; its default store
is scripts/dev_packs.py's.

python -I -B tests/test_shader_store_tool.py
"""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]


def load(name, rel):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


tool = load("shader_store_tool", "scripts/shader_store.py")

# (a child that holds a folder's .lock as the game does: CreateFile with no sharing on Windows, flock elsewhere, until stdin closes)
HOLDER = r'''
import os, sys
lock = os.path.join(sys.argv[1], ".lock")
if os.name == "nt":
    import ctypes
    from ctypes import wintypes
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateFileW.restype = wintypes.HANDLE
    h = k.CreateFileW(lock, 0xC0000000, 0, None, 4, 0x80, None)
    assert h != wintypes.HANDLE(-1).value, ctypes.get_last_error()
else:
    import fcntl
    fd = os.open(lock, os.O_CREAT | os.O_RDWR, 0o644)
    fcntl.flock(fd, fcntl.LOCK_EX)
print("held", flush=True)
sys.stdin.read()
'''


class ShaderStoreToolTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="shader store tool ")
        self.addCleanup(self.tmp.cleanup)
        self.store = Path(self.tmp.name) / "store"
        now = time.time()
        self.stamps = {}
        for i, s in enumerate(("aaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbb", "cccccccccccccccc", "dddddddddddddddd")):
            d = self.store / s
            d.mkdir(parents=True)
            (d / "longshot_programs.bin").write_bytes(b"x" * 1024)
            (d / tool.LAST_USED).write_bytes(b"")
            os.utime(d / tool.LAST_USED, (now - (10 - i) * 86400, now - (10 - i) * 86400))   # (d newest)
            self.stamps[s] = d
        (self.store / "shared").mkdir()
        (self.store / "shared" / "longshot_computes.bin").write_bytes(b"HKCOMP1\0")
        self.game = Path(self.tmp.name) / "game"
        (self.game / "cache").mkdir(parents=True)
        (self.game / "cache" / tool.RECORD).write_text("store=%s/\nstamp=aaaaaaaaaaaaaaaa\n" % self.store, encoding="utf-8")

    def hold(self, stamp):
        p = subprocess.Popen([sys.executable, "-I", "-c", HOLDER, str(self.stamps[stamp])], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, text=True)
        self.assertEqual(p.stdout.readline().strip(), "held")
        self.addCleanup(lambda: (p.stdin.close(), p.wait(10)))
        return p

    def left(self):
        return sorted(n for n in os.listdir(self.store) if tool.is_stamp(n))

    def test_prune_keeps_what_is_used_and_the_newest_asked_for(self):
        self.hold("bbbbbbbbbbbbbbbb")
        self.assertTrue(tool.in_use(str(self.stamps["bbbbbbbbbbbbbbbb"])))
        self.assertFalse(tool.in_use(str(self.stamps["cccccccccccccccc"])))
        tool.main(["prune", "--store", str(self.store), "--keep", "1", "--game", str(self.game)])
        # (a: the game folder's; b: held; d: the newest of the rest, kept; c: let go)
        self.assertEqual(self.left(), ["aaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbb", "dddddddddddddddd"])
        self.assertTrue((self.store / "shared" / "longshot_computes.bin").exists())
        self.assertFalse(any(n.startswith(".") and "going" in n for n in os.listdir(self.store)))

    def test_prune_with_nothing_kept_and_a_dry_run(self):
        tool.main(["prune", "--store", str(self.store), "--dry-run"])
        self.assertEqual(len(self.left()), 4)
        tool.main(["prune", "--store", str(self.store)])
        self.assertEqual(self.left(), [])
        self.assertTrue((self.store / "shared").exists())

    def test_ls_and_the_record(self):
        self.assertEqual(tool.recorded(str(self.game)), "aaaaaaaaaaaaaaaa")
        self.assertIsNone(tool.recorded(str(self.store)))
        rows = dict(tool.plan(str(self.store), 0, [str(self.game)]))
        self.assertEqual(rows["aaaaaaaaaaaaaaaa"], "a game folder's")
        self.assertIsNone(rows["cccccccccccccccc"])

    def test_a_game_folders_marker_keeps_its_stamp(self):
        """(the stamp's users/, as the game writes it: a folder still there whose record names the stamp)"""
        live = Path(self.tmp.name) / "live"
        (live / "cache").mkdir(parents=True)
        (live / "cache" / tool.RECORD).write_text("stamp=cccccccccccccccc\n", encoding="utf-8")
        moved = Path(self.tmp.name) / "moved"   # (on another stamp now: its marker in b no longer counts)
        (moved / "cache").mkdir(parents=True)
        (moved / "cache" / tool.RECORD).write_text("stamp=dddddddddddddddd\n", encoding="utf-8")
        for stamp, game in (("cccccccccccccccc", live), ("bbbbbbbbbbbbbbbb", moved), ("dddddddddddddddd", moved),
                            ("aaaaaaaaaaaaaaaa", Path(self.tmp.name) / "gone")):
            (self.stamps[stamp] / tool.USERS).mkdir()
            (self.stamps[stamp] / tool.USERS / "0123456789abcdef").write_text(str(game) + os.sep, encoding="utf-8")
        self.assertEqual(tool.used_by_folders(str(self.store), "cccccccccccccccc"), [str(live) + os.sep])
        self.assertEqual(tool.used_by_folders(str(self.store), "bbbbbbbbbbbbbbbb"), [])
        tool.main(["prune", "--store", str(self.store)])   # (no --game: the markers say who uses what)
        self.assertEqual(self.left(), ["cccccccccccccccc", "dddddddddddddddd"])

    def test_the_default_store_is_dev_packs(self):
        packs = load("dev_packs_store", "scripts/dev_packs.py")
        self.assertEqual(tool.default_store(), packs.shader_store())


if __name__ == "__main__":
    raise SystemExit(unittest.main(verbosity=1))
