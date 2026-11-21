"""LONGSHOT_STAND_INS=pairs (nup.repair_texture_pairs, nx2/texture_repair.py), game-free over authored files
(nx2/nup_repair_fixture.py: zstd frames, single-texture BNTX files, a dictionary SARC and a RESTBL, none of the game's):
the two known texture pairs repaired with their sizes, layout and both name records checked; all or nothing (an
unresolved file leaves every target as it was, a replacement that stops part-way is completed next time); no similar
file for anything else, with the reason said; every malformed input left unwritten; the unpack's damage verdict and
record kept across modes; and make_game.py's check in that mode (the earlier check's similar files looked at again,
healthy originals kept, an unresolved file stopping the build). Unset, make_game.py keeps nup.stand_in_damaged, as
before (nx2/test_nup_stand_in.py).

    python -I -B nx2/test_nup_texture_pairs.py
"""
import contextlib
import errno
import importlib.util
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

import zstandard

RUN_ALL_MODULES = ["zstandard"]

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import nup  # noqa: E402
import nup_repair_fixture as fixture  # noqa: E402
import texture_repair  # noqa: E402

spec = importlib.util.spec_from_file_location("tested_make_game", HERE / "make_game.py")
make_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_game)

PAIRS_ON = {"LONGSHOT_STAND_INS": "pairs"}
REAL_REPLACE = os.replace


def default_mode():
    return mock.patch.dict(os.environ, {k: v for k, v in os.environ.items() if k != "LONGSHOT_STAND_INS"}, clear=True)


def texture_replaces(replaced):
    """The os.replace calls that put a texture in place (make_game.py's record is written with one too)"""
    return [c for c in replaced.call_args_list if str(c.args[1]).endswith(".bntx.zs")]


def snapshot(root):
    return {path: path.read_bytes() for path in Path(root).rglob("*") if path.is_file()}


def install(root, members):
    for rel, data in members.items():
        path = Path(root, rel)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def consumer_name(data):
    """The BRTI name a consumer looks up, read independently of the repair's own search"""
    info = struct.unpack_from("<Q", data, 0x28)[0]
    texture = struct.unpack_from("<Q", data, info)[0]
    name = struct.unpack_from("<Q", data, texture + 0x60)[0]
    length = struct.unpack_from("<H", data, name)[0]
    return data[name + 2:name + 2 + length].decode()


class Repairs(unittest.TestCase):
    def test_the_pairs_are_the_two_known(self):
        self.assertEqual(texture_repair.PAIRS, dict(fixture.PAIRS))

    def test_exact_pairs_are_sized_named_and_atomic(self):
        with tempfile.TemporaryDirectory() as romfs:
            members = fixture.files()
            install(romfs, members)
            progress = []
            done = nup.repair_texture_pairs(romfs, lambda n, total: progress.append((n, total)))
            self.assertEqual(progress[-1][0], progress[-1][1])
            # (the expected donors and bytes as the fixture authors them: each pair's texture is the damaged one's own,
            # both its name records changed and nothing else)
            self.assertEqual(sorted(done), sorted((str(Path(romfs, "Tex", bad + ".bntx.zs")),
                                                   str(Path(romfs, "Tex", good + ".bntx.zs")))
                                                  for bad, good in fixture.PAIRS))
            for bad, good in fixture.PAIRS:
                data = zstandard.ZstdDecompressor().decompress(Path(romfs, "Tex", bad + ".bntx.zs").read_bytes())
                self.assertEqual(consumer_name(data), bad)
                self.assertEqual(data, fixture.bntx(bad))
                self.assertNotIn(good.encode(), data)
                self.assertEqual(Path(romfs, "Tex", good + ".bntx.zs").read_bytes(), members["Tex/" + good + ".bntx.zs"])
            self.assertFalse(list(Path(romfs).rglob("*.part")))
            with mock.patch.object(nup.os, "replace", side_effect=AssertionError("rewrote an intact repair")):
                self.assertEqual(nup.repair_texture_pairs(romfs), [])

    def test_an_unresolved_candidate_leaves_both_targets_unchanged(self):
        with tempfile.TemporaryDirectory() as romfs:
            install(romfs, fixture.files())
            third = Path(romfs, "Tex", "Authored_Third_Nrm.bntx.zs")
            third.write_bytes(bytes(64))
            before = snapshot(romfs)
            damaged = [str(Path(romfs, "Tex", bad + ".bntx.zs")) for bad, _ in fixture.PAIRS] + [str(third)]
            why = {}
            with mock.patch.object(nup.os, "replace", wraps=os.replace) as replaced:
                done = dict(nup.repair_texture_pairs(romfs, damaged=damaged, why=why))
            self.assertEqual(replaced.call_count, 0)
            self.assertEqual(snapshot(romfs), before)
            self.assertIsNone(done[str(third)])
            self.assertIn("no known pair", why[str(third)])
            for bad, good in fixture.PAIRS:   # (their pairs fit: named, but not written)
                self.assertEqual(done[str(Path(romfs, "Tex", bad + ".bntx.zs"))], str(Path(romfs, "Tex", good + ".bntx.zs")))

    def test_a_recorded_texture_is_repaired_whatever_its_bytes_say(self):
        """The unpack's verdict stands: a member whose package digest failed can still decode under its own name"""
        with tempfile.TemporaryDirectory() as romfs:
            install(romfs, fixture.files())
            bad = Path(romfs, fixture.BAD_REL)
            bad.write_bytes(fixture.frame(fixture.bntx(fixture.BAD, pixels=bytes(16))))
            other_bad = Path(romfs, "Tex", fixture.PAIRS[0][0] + ".bntx.zs")
            done = nup.repair_texture_pairs(romfs, damaged=[str(bad), str(other_bad)])
            self.assertEqual(dict(done)[str(bad)], str(Path(romfs, fixture.GOOD_REL)))
            self.assertEqual(zstandard.ZstdDecompressor().decompress(bad.read_bytes()), fixture.bntx(fixture.BAD))

    def test_a_healthy_texture_made_with_the_game_dictionary_is_kept(self):
        with tempfile.TemporaryDirectory() as romfs:
            install(romfs, fixture.files())
            for bad, _ in fixture.PAIRS:
                original = fixture.frame(fixture.bntx(bad), fixture.dictionary())
                with self.assertRaises(zstandard.ZstdError):   # (it needs the dictionary: a read without it fails)
                    zstandard.ZstdDecompressor().decompress(original)
                Path(romfs, "Tex", bad + ".bntx.zs").write_bytes(original)
            before = snapshot(romfs)
            self.assertEqual(nup.repair_texture_pairs(romfs, damaged=[]), [])
            self.assertEqual(snapshot(romfs), before)

    def test_unknown_textures_and_other_files_get_no_similar_file(self):
        with tempfile.TemporaryDirectory() as romfs:
            members = fixture.resources()
            members.update({"Tex/Unknown_Nrm.bntx.zs": bytes(64),
                            "Tex/Unknown_Other_Nrm.bntx.zs": fixture.frame(fixture.bntx("Unknown_Other_Nrm")),
                            "Model/Model_A.bfres.zs": bytes(64),
                            "Model/Model_B.bfres.zs": fixture.frame(b"authored BFRES")})
            install(romfs, members)
            done = nup.repair_texture_pairs(romfs)
            self.assertEqual(len(done), 2)
            self.assertTrue(all(other is None for _, other in done))
            self.assertTrue(all(Path(path).read_bytes() == bytes(64) for path, _ in done))

    def test_bad_inputs_fail_closed_without_writes(self):
        sizes = {name: len(fixture.bntx(name)) + 280 for pair in fixture.PAIRS for name in pair}
        different = dict(sizes, **{fixture.BAD: sizes[fixture.BAD] + 1})
        wrong_payload = dict(sizes, **{fixture.BAD: sizes[fixture.BAD] + 8, fixture.GOOD: sizes[fixture.GOOD] + 8})
        brti = fixture.BRTI
        for problem in ("missing-table", "missing-dictionary", "missing-donor", "bad-table", "short-table",
                        "duplicate-hash", "different-size", "wrong-payload-size", "wrong-dictionary-name",
                        "bad-archive-bounds", "wrong-name", "bad-bntx", "bad-name-pointer", "bad-name-length",
                        "unterminated-name", "unbounded-name", "extra-name-record", "bad-mip-pointer", "bad-image-size",
                        "no-file-name", "file-name-out-of-range", "unrelated-file-name", "large-dimensions",
                        "mip-in-metadata", "second-mip-outside", "unsupported-format",
                        "trailing-frame", "truncated-frame", "checksum"):
            with self.subTest(problem=problem), tempfile.TemporaryDirectory() as romfs:
                members = fixture.files()
                for other_bad, _ in fixture.PAIRS:
                    if other_bad != fixture.BAD:
                        members.pop("Tex/" + other_bad + ".bntx.zs")
                if problem.startswith("missing-"):
                    members.pop({"missing-table": fixture.TABLE_REL, "missing-dictionary": "Pack/ZsDic.pack.zs",
                                 "missing-donor": fixture.GOOD_REL}[problem])
                elif problem in ("bad-table", "short-table", "duplicate-hash", "different-size", "wrong-payload-size"):
                    table = fixture.restbl(different if problem == "different-size" else
                                           wrong_payload if problem == "wrong-payload-size" else sizes)
                    if problem == "bad-table":
                        table = b"BROKEN" + table[6:]
                    elif problem == "short-table":
                        table = table[:-1]
                    elif problem == "duplicate-hash":
                        table = table[:30] + table[22:30] + table[38:]
                    members.update(fixture.resources(table))
                elif problem in ("wrong-dictionary-name", "bad-archive-bounds"):
                    # (bad bounds under the right name: the name can't be what refuses it)
                    pack = bytearray(fixture.dictionary_pack(fixture.raw_dictionary(),
                                                             b"no.zsdic" if problem == "wrong-dictionary-name" else b"zs.zsdic"))
                    if problem == "bad-archive-bounds":
                        struct.pack_into("<I", pack, 0x2c, 0xffffffff)
                    members.update(fixture.resources(pack=bytes(pack)))
                else:
                    payload = bytearray(fixture.bntx(fixture.GOOD))
                    if problem == "wrong-name":
                        payload = bytearray(fixture.bntx(fixture.BAD))
                    elif problem == "bad-bntx":
                        payload[:4] = b"NOPE"
                    elif problem == "bad-name-pointer":
                        struct.pack_into("<Q", payload, brti + 0x60, 0xffffffffffffffff)
                    elif problem == "bad-name-length":
                        struct.pack_into("<H", payload, fixture.NAME, 0xffff)
                    elif problem == "unterminated-name":
                        payload[fixture.NAME + 2 + len(fixture.GOOD)] = 1
                    elif problem == "unbounded-name":
                        payload[0x300:0x300 + len(fixture.GOOD)] = fixture.GOOD.encode()
                    elif problem == "extra-name-record":
                        struct.pack_into("<H", payload, 0x2fe, len(fixture.GOOD))
                        payload[0x300:0x300 + len(fixture.GOOD)] = fixture.GOOD.encode()
                    elif problem == "bad-mip-pointer":
                        struct.pack_into("<Q", payload, fixture.MIP_TABLE, len(payload))
                    elif problem == "bad-image-size":
                        struct.pack_into("<I", payload, brti + 0x50, len(payload))
                    elif problem == "no-file-name":
                        struct.pack_into("<I", payload, 0x10, 0)
                    elif problem == "file-name-out-of-range":
                        struct.pack_into("<I", payload, 0x10, 0xffffffff)
                    elif problem == "unrelated-file-name":   # (a bounded record, but not the texture's name)
                        struct.pack_into("<H", payload, 0x300, 7)
                        payload[0x302:0x30a] = b"Another\0"
                        struct.pack_into("<I", payload, 0x10, 0x302)
                    elif problem == "large-dimensions":   # (4096x4096 in one block of image data)
                        struct.pack_into("<II", payload, brti + 0x24, 4096, 4096)
                    elif problem == "mip-in-metadata":   # (the image data pointed at the BRTI)
                        struct.pack_into("<Q", payload, fixture.MIP_TABLE, brti)
                    elif problem == "second-mip-outside":   # (two levels, the second past the image data)
                        struct.pack_into("<H", payload, brti + 0x16, 2)
                        struct.pack_into("<QQ", payload, fixture.MIP_TABLE, fixture.IMAGE, fixture.IMAGE + 16)
                    elif problem == "unsupported-format":
                        struct.pack_into("<I", payload, brti + 0x1c, 0xff01)
                    compressed = fixture.frame(bytes(payload))
                    if problem == "trailing-frame":
                        compressed += b"trailing"
                    elif problem == "truncated-frame":
                        compressed = compressed[:-1]
                    elif problem == "checksum":
                        compressed = compressed[:-1] + bytes([compressed[-1] ^ 1])
                    members[fixture.GOOD_REL] = compressed
                install(romfs, members)
                bad = str(Path(romfs, fixture.BAD_REL))
                before = Path(bad).read_bytes()
                with mock.patch.object(nup.os, "replace", side_effect=AssertionError("wrote an unsafe repair")):
                    self.assertEqual(nup.repair_texture_pairs(romfs, damaged=[bad]), [(bad, None)])
                self.assertEqual(Path(bad).read_bytes(), before)
                self.assertFalse(list(Path(romfs).rglob("*.part")))

    def test_each_unresolved_file_says_why(self):
        sizes = {name: len(fixture.bntx(name)) + 280 for pair in fixture.PAIRS for name in pair}
        for problem, said in (("missing-donor", "could not be read"), ("different-size", "does not fit"),
                              ("damaged-donor", "its pair is damaged too")):
            with self.subTest(problem=problem), tempfile.TemporaryDirectory() as romfs:
                members = fixture.files()
                if problem == "missing-donor":
                    members.pop(fixture.GOOD_REL)
                elif problem == "different-size":
                    members.update(fixture.resources(fixture.restbl(dict(sizes, **{fixture.BAD: sizes[fixture.BAD] + 1}))))
                install(romfs, members)
                bad, good = (str(Path(romfs, rel)) for rel in (fixture.BAD_REL, fixture.GOOD_REL))
                why = {}
                damaged = [bad, good] if problem == "damaged-donor" else [bad]
                self.assertIsNone(dict(nup.repair_texture_pairs(romfs, damaged=damaged, why=why))[bad])
                self.assertIn(said, why[bad])

    def test_a_damaged_donor_is_never_used(self):
        with tempfile.TemporaryDirectory() as romfs:
            install(romfs, fixture.files())
            bad, good = (str(Path(romfs, rel)) for rel in (fixture.BAD_REL, fixture.GOOD_REL))
            done = dict(nup.repair_texture_pairs(romfs, damaged=[bad, good]))
            self.assertIsNone(done[bad])
            self.assertEqual(Path(bad).read_bytes(), bytes(128))


class BuilderRepairs(unittest.TestCase):
    def prepare(self, out, members=None):
        romfs = Path(out, "romfs")
        install(romfs, fixture.files() if members is None else members)
        stamp = "unpacked by this builder: authored.nup 123\n"
        Path(out, ".longshot_romfs").write_text(stamp)
        return romfs, stamp

    def record(self, out, stamp, rels):
        Path(out, make_game.HEADS).write_text(stamp + "".join(rel + "\n" for rel in rels))

    def test_the_mode_is_off_unless_set(self):
        with tempfile.TemporaryDirectory() as out:
            romfs, stamp = self.prepare(out)
            with default_mode(), \
                    mock.patch.object(nup, "repair_texture_pairs", side_effect=AssertionError("pairs without the switch")):
                make_game.stand_in_damaged_files(out, str(romfs))
            self.assertEqual(Path(out, ".longshot_romfs_checked").read_text(), "resolved-v2\n" + stamp)

    def test_a_folder_the_builder_did_not_unpack_is_never_touched(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
            romfs = Path(out, "players-own-dump")
            install(romfs, fixture.files())
            before = {path: path.read_bytes() for path in romfs.rglob("*") if path.is_file()}
            make_game.stand_in_damaged_files(out, str(romfs))
            self.assertEqual({path: path.read_bytes() for path in before}, before)

    def test_an_unpack_stamp_does_not_allow_writing_another_folder(self):
        with tempfile.TemporaryDirectory() as root, mock.patch.dict(os.environ, PAIRS_ON):
            out = Path(root, "output")
            out.mkdir()
            romfs = Path(root, "players-own-dump")
            install(romfs, fixture.files())
            Path(out, ".longshot_romfs").write_text("unpacked by this builder: authored.nup 123\n")
            before = {path: path.read_bytes() for path in romfs.rglob("*") if path.is_file()}
            with self.assertRaises(SystemExit):
                make_game.stand_in_damaged_files(str(out), str(romfs))
            self.assertEqual({path: path.read_bytes() for path in before}, before)

    def test_an_earlier_similar_file_is_repaired_and_healthy_originals_kept(self):
        for note in (False, True):
            with self.subTest(note=note), tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
                romfs, stamp = self.prepare(out)
                first_bad = fixture.PAIRS[0][0]
                healthy = Path(romfs, "Tex", first_bad + ".bntx.zs")
                original = fixture.frame(fixture.bntx(first_bad))
                healthy.write_bytes(original)
                bad = Path(romfs, fixture.BAD_REL)
                bad.write_bytes(Path(romfs, fixture.GOOD_REL).read_bytes())   # (a similar file: whole zstd, the donor's name)
                Path(out, ".longshot_romfs_checked").write_text("resolved-v2\n" + stamp)
                if note:
                    Path(out, make_game.DAMAGED_NOTE).write_text(
                        "Your game dump is incomplete\n  " + fixture.BAD_REL + ": in its place " + fixture.GOOD + ".bntx.zs\n")
                with mock.patch.object(nup.os, "replace", wraps=os.replace) as replaced:
                    make_game.stand_in_damaged_files(out, str(romfs))
                self.assertEqual(len(texture_replaces(replaced)), 1)
                self.assertEqual(consumer_name(zstandard.ZstdDecompressor().decompress(bad.read_bytes())), fixture.BAD)
                self.assertEqual(healthy.read_bytes(), original)
                self.assertEqual(Path(out, ".longshot_romfs_checked").read_text(), "resolved-pairs-v1\n" + stamp)
                with mock.patch.object(nup, "repair_texture_pairs", side_effect=AssertionError("checked again")):
                    make_game.stand_in_damaged_files(out, str(romfs))
                # (the record holds it, the probe's find too, before anything was replaced: unsetting the switch then puts
                # the default mode's similar file back, and the record stays)
                self.assertEqual(Path(out, make_game.HEADS).read_text(), stamp + fixture.BAD_REL + "\n")
                with default_mode():
                    make_game.stand_in_damaged_files(out, str(romfs))
                self.assertEqual(bad.read_bytes(), Path(romfs, fixture.GOOD_REL).read_bytes())
                self.assertEqual(Path(out, make_game.HEADS).read_text(), stamp + fixture.BAD_REL + "\n")
                self.assertIn(os.path.join("Tex", fixture.BAD + ".bntx.zs") + ": in its place " + fixture.GOOD + ".bntx.zs",
                              Path(out, make_game.DAMAGED_NOTE).read_text())
                self.assertEqual(Path(out, ".longshot_romfs_checked").read_text(), "resolved-v2\n" + stamp)

    def test_an_earlier_similar_file_of_another_texture_stops_the_build(self):
        for ending in (b"\n", b"\r\n"):
            with self.subTest(version_line_ending=ending), tempfile.TemporaryDirectory() as out, \
                    mock.patch.dict(os.environ, PAIRS_ON):
                romfs, stamp = self.prepare(out)
                install(romfs, {"Tex/Unknown.bntx.zs": fixture.frame(fixture.bntx("NotTheOriginal"))})
                Path(out, ".longshot_romfs_checked").write_bytes(
                    b"resolved-v2" + ending + Path(out, ".longshot_romfs").read_bytes())
                Path(out, make_game.DAMAGED_NOTE).write_text(
                    "Your game dump is incomplete\n  Tex/Unknown.bntx.zs: in its place NotTheOriginal.bntx.zs\n")
                before = snapshot(romfs)
                with self.assertRaises(SystemExit):
                    make_game.stand_in_damaged_files(out, str(romfs))
                self.assertFalse(Path(out, ".longshot_romfs_checked").exists())
                self.assertIn("Unknown.bntx.zs: no replacement found", Path(out, make_game.DAMAGED_NOTE).read_text())
                self.assertEqual(snapshot(romfs), before)

    def test_an_unresolved_retry_keeps_the_heads_and_writes_nothing(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
            romfs, stamp = self.prepare(out)
            install(romfs, {"Model/Unknown.bfres.zs": bytes(32)})
            heads = Path(out, make_game.HEADS)
            self.record(out, stamp, [fixture.BAD_REL, "Model/Unknown.bfres.zs"])
            original_heads = heads.read_bytes()
            before = snapshot(romfs)
            for attempt in range(2):
                with mock.patch.object(nup, "damaged_game_files", side_effect=AssertionError("ignored heads")), \
                        mock.patch.object(nup.os, "replace", wraps=os.replace) as replaced, self.assertRaises(SystemExit):
                    make_game.stand_in_damaged_files(out, str(romfs))
                self.assertEqual(texture_replaces(replaced), [])
                self.assertEqual(snapshot(romfs), before)   # (both would-be targets too, byte for byte)
                self.assertEqual(heads.read_bytes(), original_heads)
                self.assertFalse(Path(out, ".longshot_romfs_checked").exists())

    def test_a_third_damaged_texture_stops_the_build_and_says_what_to_do(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
            romfs, stamp = self.prepare(out)
            install(romfs, {"Tex/Authored_Third_Nrm.bntx.zs": bytes(64)})
            self.record(out, stamp, ["Tex/" + bad + ".bntx.zs" for bad, _ in fixture.PAIRS] + ["Tex/Authored_Third_Nrm.bntx.zs"])
            before = snapshot(romfs)
            said = io.StringIO()
            with contextlib.redirect_stdout(said), self.assertRaises(SystemExit) as stopped:
                make_game.stand_in_damaged_files(out, str(romfs))
            self.assertEqual(stopped.exception.code, 1)
            self.assertEqual(snapshot(romfs), before)
            said = said.getvalue()
            self.assertIn(os.path.join("Tex", "Authored_Third_Nrm.bntx.zs") + ": no replacement found (no known pair", said)
            self.assertIn("@@error The game dump has 1 damaged file LONGSHOT_STAND_INS=pairs cannot repair", said)
            self.assertIn("no file was replaced. This mode covers exactly the two known damaged textures. Build without "
                          "LONGSHOT_STAND_INS=pairs to put similar files in their place", said)
            for bad, good in fixture.PAIRS:
                self.assertIn("%s: its pair %s.bntx.zs fits, but nothing was replaced" %
                              (os.path.join("Tex", bad + ".bntx.zs"), good), said)

    def test_a_replacement_that_stops_part_way_is_completed_next_time(self):
        with tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
            romfs, stamp = self.prepare(out)
            self.record(out, stamp, ["Tex/" + bad + ".bntx.zs" for bad, _ in fixture.PAIRS])
            calls = []

            def held(src, dst):
                if str(dst).endswith(".bntx.zs"):
                    calls.append(dst)
                    if len(calls) == 2:
                        raise OSError(errno.EACCES, "authored: held by another program")
                return REAL_REPLACE(src, dst)
            with mock.patch.object(nup.os, "replace", side_effect=held), contextlib.redirect_stdout(io.StringIO()), \
                    self.assertRaises(SystemExit):
                make_game.stand_in_damaged_files(out, str(romfs))
            self.assertFalse([p for p in Path(romfs).rglob("*") if p.name.endswith(".part")])
            self.assertFalse(Path(out, ".longshot_romfs_checked").exists())
            make_game.stand_in_damaged_files(out, str(romfs))
            for bad, _ in fixture.PAIRS:
                self.assertEqual(zstandard.ZstdDecompressor().decompress(Path(romfs, "Tex", bad + ".bntx.zs").read_bytes()),
                                 fixture.bntx(bad))
            self.assertEqual(Path(out, ".longshot_romfs_checked").read_text(), "resolved-pairs-v1\n" + stamp)

    def test_a_note_from_another_unpack_is_not_taken(self):
        """A new unpack clears the check's mark: a note left from the old one must not name files to replace"""
        with tempfile.TemporaryDirectory() as out, mock.patch.dict(os.environ, PAIRS_ON):
            romfs, stamp = self.prepare(out)
            self.record(out, stamp, ["Tex/" + bad + ".bntx.zs" for bad, _ in fixture.PAIRS])
            Path(out, make_game.DAMAGED_NOTE).write_text(
                "Your game dump is incomplete\n  Tex/Gone_Nrm.bntx.zs: in its place Other_Nrm.bntx.zs\n")
            make_game.stand_in_damaged_files(out, str(romfs))
            self.assertEqual(Path(out, ".longshot_romfs_checked").read_text(), "resolved-pairs-v1\n" + stamp)

    def test_changes_of_mode_keep_the_damage_record(self):
        """default, pairs, default, pairs: the similar file the default mode puts in stays a damaged file to the pairs
        mode, and the last check opens no file to find it"""
        members = fixture.resources()
        members.update({"Tex/Authored_Unknown_Nrm.bntx.zs": bytes(64),
                        "Tex/Authored_Unknown_Other_Nrm.bntx.zs": fixture.frame(fixture.bntx("Authored_Unknown_Other_Nrm"))})
        with tempfile.TemporaryDirectory() as out, contextlib.redirect_stdout(io.StringIO()):
            romfs, stamp = self.prepare(out, members)
            unknown = Path(romfs, "Tex", "Authored_Unknown_Nrm.bntx.zs")
            for step, pairs in enumerate((False, True, False, True)):
                with (mock.patch.dict(os.environ, PAIRS_ON) if pairs else default_mode()):
                    if not pairs:
                        make_game.stand_in_damaged_files(out, str(romfs))
                        self.assertTrue(unknown.read_bytes().startswith(nup.ZSTD))   # (a similar file in its place)
                        continue
                    with self.assertRaises(SystemExit), (
                            mock.patch.object(nup, "damaged_game_files", side_effect=AssertionError("every file opened"))
                            if step == 3 else contextlib.nullcontext()):
                        make_game.stand_in_damaged_files(out, str(romfs))
                    self.assertIn("Authored_Unknown_Nrm.bntx.zs: no replacement found",
                                  Path(out, make_game.DAMAGED_NOTE).read_text())


if __name__ == "__main__":
    raise SystemExit(unittest.main(verbosity=2))
