"""Game-free: the builder holds the RomFS's files to its resource size tables and names each file bigger than its entry
(nx2/nup.py size_table_check, nx2/make_game.py check_size_tables; #1499, #1761).

The game drops a file bigger than its entry in the resource size table, and aborts when an actor needs it; nothing said
which file. Made-up files in a temporary folder (no game data), with the zstandard package:

- a .zs file whose frame states more than its entry is named, with its size and entry; one that fits, one no table lists, a
  .mc file, a file that does not start as zstd (left to damaged_game_files) and a file whose frame states no size are not;
- a file that is not .zs: its own size, against a named entry;
- a whole .zs file shorter than 18 bytes (a frame header's most) is read by its header's own fields; a header cut off
  before its size states none;
- a table made with one of Pack/ZsDic.pack.zs's dictionaries is read with it;
- two tables (a base dump with an update over it): a warning, and each file held to each;
- check_size_tables: the files named in the build's log; changed files and tables checked again; unreadable tables
  reported; a romfs without a table: nothing checked, nothing written.

python -I -B tests/test_builder_size_table.py
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

import zstandard

RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "third_party/a64-kit/tools"))
import nup  # noqa: E402

spec = importlib.util.spec_from_file_location("make_game_size_table", ROOT / "nx2/make_game.py")
make_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_game)

TABLE = "ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs"
BASE = "ResourceSizeTable.Product.100.Nin_Ounce_NVN2.rsizetable.zs"


def restbl(hashed, named=None):
    """a size table as the game's: {key: entry} hashed by CRC-32 (sorted) and {key: entry} named"""
    named = named or {}
    rows = sorted((zlib.crc32(k.encode()), s) for k, s in hashed.items())
    out = struct.pack("<6sIIII", b"RESTBL", 1, 160, len(rows), len(named))
    out += b"".join(struct.pack("<II", c, s) for c, s in rows)
    return out + b"".join(k.encode().ljust(160, b"\0") + struct.pack("<I", s) for k, s in named.items())


def zs(data, **kw):
    return zstandard.ZstdCompressor(**kw).compress(data)


def write(romfs, rel, data):
    path = os.path.join(romfs, *rel.split("/"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def sarc(members):
    """Pack/ZsDic.pack.zs's content: a SARC of members (bytes each), as host/zs.c read_dicts reads it"""
    head, data = 0x14, b""
    nodes = b""
    for m in members:
        nodes += struct.pack("<IIII", 0, 0, len(data), len(data) + len(m))
        data += m
    sfat = b"SFAT" + struct.pack("<HHI", 12, len(members), 0x65) + nodes
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0)
    start = head + len(sfat) + len(sfnt)
    return b"SARC" + struct.pack("<HHII", head, 0xFEFF, start + len(data), start) + struct.pack("<HH", 0x100, 0) + sfat + sfnt + data


def romfs_files(romfs, table=None):
    files = {
        "Model/Big.bfres.zs": zs(bytes(150)),             # (listed 100: bigger)
        "Model/Fits.bfres.zs": zs(bytes(150)),            # (listed 200)
        "Model/Free.bfres.zs": zs(bytes(9999)),           # (not listed)
        "Model/Mesh.bfres.mc": bytes(500),                # (listed 1: .mc)
        "Model/Damaged.bfres.zs": bytes(64),              # (listed 1: zeros where its frame starts)
        "Model/Sizeless.bfres.zs": zs(bytes(500), write_content_size=False),   # (listed 1)
        "System/Text.txt": bytes(20),                     # (named entry 10)
    }
    for rel, data in files.items():
        write(romfs, rel, data)
    entries = {"Model/Big.bfres": 100, "Model/Fits.bfres": 200, "Model/Mesh.bfres": 1, "Model/Damaged.bfres": 1,
               "Model/Sizeless.bfres": 1}
    write(romfs, "System/Resource/" + TABLE, zs(table or restbl(entries, {"System/Text.txt": 10})))
    return entries


class SizeTableCheck(unittest.TestCase):
    def test_bigger_files_named(self):
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs:
            romfs_files(romfs)
            calls = []
            tables, bigger = nup.size_table_check(romfs, lambda done, total: calls.append((done, total)))
            self.assertEqual(tables, [TABLE])
            self.assertEqual(bigger, [(TABLE, "Model/Big.bfres.zs", 150, 100), (TABLE, "System/Text.txt", 20, 10)])
            self.assertEqual(calls[-1][0], calls[-1][1])   # (each file reported, the last at the end)

    def test_a_table_made_with_a_dictionary(self):
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs:
            entries = {"Model/Big.bfres": 100, "Model/Fits.bfres": 200}
            # (made-up tables to train on: 300 of 41 entries each, about 150 KB, enough for zstd's trainer)
            sample = [restbl({"Model/Obj_%d_%d.bfres" % (i, j): (i * 7919 + j * 104729) % 65536 for j in range(40)},
                             {"System/Name_%d.txt" % i: i}) for i in range(300)]
            d = zstandard.train_dictionary(4096, sample, dict_id=0x1234)
            plain = restbl(entries, {"System/Text.txt": 10})
            write(romfs, "Pack/ZsDic.pack.zs", zs(sarc([d.as_bytes()])))
            romfs_files(romfs)
            write(romfs, "System/Resource/" + TABLE, zstandard.ZstdCompressor(dict_data=d).compress(plain))
            self.assertEqual(zstandard.get_frame_parameters(
                (Path(romfs) / "System/Resource" / TABLE).read_bytes()).dict_id, 0x1234)
            self.assertEqual(nup.size_table_check(romfs)[1],
                             [(TABLE, "Model/Big.bfres.zs", 150, 100), (TABLE, "System/Text.txt", 20, 10)])
            os.remove(os.path.join(romfs, "Pack", "ZsDic.pack.zs"))
            failed = []
            nup.size_table_check(romfs, failed=failed)
            self.assertEqual(failed, [TABLE])

    def test_two_tables(self):
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs:
            romfs_files(romfs)
            write(romfs, "System/Resource/" + BASE, zs(restbl({"Model/Fits.bfres": 120})))
            tables, bigger = nup.size_table_check(romfs)
            self.assertEqual(tables, [BASE, TABLE])
            self.assertEqual(bigger, [(TABLE, "Model/Big.bfres.zs", 150, 100), (BASE, "Model/Fits.bfres.zs", 150, 120),
                                      (TABLE, "System/Text.txt", 20, 10)])
            with tempfile.TemporaryDirectory(prefix="longshot-sizes-out-") as out:
                said = io.StringIO()
                with contextlib.redirect_stdout(said):
                    make_game.check_size_tables(out, romfs)
                self.assertIn("Your game files have 2 resource size tables (%s, %s)" % (BASE, TABLE), said.getvalue())
                self.assertIn("inconclusive unless the game uses that table", said.getvalue())
                self.assertIn("  Model/Fits.bfres.zs: 150 bytes, its entry 120 (in %s)" % BASE, said.getvalue())

    def test_the_build_says_them_once_checked(self):
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs, \
                tempfile.TemporaryDirectory(prefix="longshot-sizes-out-") as out:
            romfs_files(romfs)
            marker = os.path.join(out, make_game.SIZES_CHECKED)
            Path(marker).write_text("old clean marker", encoding="utf-8")

            def build():
                said = io.StringIO()
                with contextlib.redirect_stdout(said):
                    make_game.check_size_tables(out, romfs)
                return [line for line in said.getvalue().splitlines() if not line.startswith("@@")
                        and not line.startswith("checked ")]

            lines = build()
            self.assertTrue(lines[0].startswith("2 file comparisons exceed a resource size table entry"),
                            lines)
            self.assertEqual(lines[1:], ["  Model/Big.bfres.zs: 150 bytes, its entry 100", "  System/Text.txt: 20 bytes, its entry 10"])
            self.assertFalse(os.path.exists(marker))   # (said again at the next build, until the files are fixed)
            self.assertEqual(build(), lines)
            write(romfs, "Model/Big.bfres.zs", zs(bytes(90)))
            write(romfs, "System/Text.txt", bytes(10))
            self.assertEqual(build(), [])
            self.assertFalse(os.path.exists(marker))
            write(romfs, "Model/Big.bfres.zs", zs(bytes(150)))
            self.assertIn("  Model/Big.bfres.zs: 150 bytes, its entry 100", build())
            write(romfs, "Model/Big.bfres.zs", zs(bytes(90)))
            entries = {"Model/Big.bfres": 50}   # (a table changed: checked again)
            write(romfs, "System/Resource/" + TABLE, zs(restbl(entries)))
            self.assertEqual(build()[1:], ["  Model/Big.bfres.zs: 90 bytes, its entry 50"])

    def test_bad_dictionary_and_table_are_reported(self):
        with tempfile.TemporaryDirectory() as romfs, tempfile.TemporaryDirectory() as out:
            bad = b"SARC" + struct.pack("<HHIIHH", 20, 0xFEFF, 32, 32, 0x100, 0)
            bad += b"SFAT" + struct.pack("<HHI", 12, 1, 0x65)
            write(romfs, "Pack/ZsDic.pack.zs", zs(bad))
            write(romfs, "System/Resource/" + TABLE, zs(b"invalid"))
            self.assertEqual(nup.zs_dictionaries(romfs), {})
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                make_game.check_size_tables(out, romfs)
            self.assertIn("Cannot read resource size table " + TABLE, said.getvalue())
            self.assertFalse(os.path.exists(os.path.join(out, make_game.SIZES_CHECKED)))

    def test_a_file_shorter_than_a_header_read(self):
        small = zs(bytes(90))   # (a 6-byte header, the size in one byte: the whole file under 18 bytes)
        self.assertLess(len(small), 18)
        self.assertEqual(nup.frame_content_size(small), 90)
        self.assertIsNone(nup.frame_content_size(small[:5]))   # (cut off before its size)
        big = zs(bytes(1000))   # (its size in two bytes, 256 under the size)
        self.assertEqual(nup.frame_content_size(big[:18]), 1000)
        self.assertIsNone(nup.frame_content_size(big[:6]))
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs:
            romfs_files(romfs)
            write(romfs, "Model/Big.bfres.zs", small)
            self.assertEqual(nup.size_table_check(romfs)[1], [(TABLE, "System/Text.txt", 20, 10)])
            write(romfs, "System/Resource/" + TABLE, zs(restbl({"Model/Big.bfres": 50})))
            self.assertEqual(nup.size_table_check(romfs)[1], [(TABLE, "Model/Big.bfres.zs", 90, 50)])

    def test_no_table(self):
        with tempfile.TemporaryDirectory(prefix="longshot-sizes-") as romfs, \
                tempfile.TemporaryDirectory(prefix="longshot-sizes-out-") as out:
            write(romfs, "Model/Big.bfres.zs", zs(bytes(150)))
            self.assertEqual(nup.size_table_check(romfs), ([], []))
            make_game.check_size_tables(out, romfs)
            self.assertEqual(os.listdir(out), [])


if __name__ == "__main__":
    unittest.main()
