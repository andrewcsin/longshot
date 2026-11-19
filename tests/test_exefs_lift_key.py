"""The lift's key follows the bytes the mods' ExeFS patches apply, not the list's names (nx2/exefs_patches.py applied,
bytes_key, lift_env; nx2/make_game.py).

The key held the SHA-1 of the whole exefs_patches.json, which names the mods and files and carries notes and the files
that are off or for another version: a renamed mod folder, or a mod switched off that changes nothing, cost a whole
translation again (about ten minutes). The lift's output depends only on the bytes apply() writes, so the key is now
theirs. Checked, without the game:
  - the same bytes, the same key: a mod or file renamed, other notes and hashes, a file that is off or another
    version's added, two files that do not overlap in the other order;
  - other bytes, another key: a byte changed, a file added that changes a byte, two overlapping files in the other
    order (the other wins), and the key is never the old JSON-hash form's;
  - lift_env: nothing applied gives no environment (the lift and its key as without mods) and removes a stale JSON;
    otherwise the JSON apply() reads (it applies exactly applied()) and the key;
  - make_game.lift_key and lift_share_key: a renamed mod keeps both keys, a changed byte changes them, and a build with
    patches never has the key of one without;
  - make_game.py takes its environment from lift_env (and no longer hashes the JSON).

python -I -B tests/test_exefs_lift_key.py
"""
import copy
import hashlib
import json
import os
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import exefs_patches as ep  # noqa: E402
import make_game  # noqa: E402
from test_exefs_patches import FakeNso  # noqa: E402


def f(mod, writes, kind="code", name="p.ips", note="", on=True):
    return {"mod": mod, "file": name, "hash": "%08x" % len(mod), "kind": kind, "note": note, "on": on,
            "writes": [[o, b] for o, b in sorted(writes.items())]}


A = f("Characters", {0x100: 1, 0x101: 2, 0x1900: 3})
B = f("HUD", {0x1900: 9, 0x2f00: 4})
C = f("Other", {0x2f10: 5})


class BytesKey(unittest.TestCase):
    def test_the_same_bytes(self):
        key = ep.bytes_key([A, B])
        renamed = copy.deepcopy([A, B])
        renamed[0]["mod"], renamed[1]["file"], renamed[1]["note"], renamed[0]["hash"] = "Chars v2", "q.pchtxt", "x", "ffff"
        self.assertEqual(ep.bytes_key(renamed), key)
        self.assertEqual(ep.bytes_key([A, B, f("Off", {0x100: 7}, kind="off", on=False),
                                       f("Old", {0x100: 7}, kind="other"), f("Same", {}, kind="empty")]), key)
        self.assertEqual(ep.bytes_key([A, C]), ep.bytes_key([C, A]))

    def test_other_bytes(self):
        key = ep.bytes_key([A, B])
        changed = copy.deepcopy([A, B])
        changed[1]["writes"][1][1] = 5
        self.assertNotEqual(ep.bytes_key(changed), key)
        self.assertNotEqual(ep.bytes_key([A, B, C]), key)
        self.assertNotEqual(ep.bytes_key([B, A]), key)                      # (0x1900: the other wins)
        self.assertEqual(ep.applied([B, A])[0x1900], 3)
        self.assertNotEqual(key, hashlib.sha1(json.dumps([A, B]).encode()).hexdigest())

    def test_lift_env(self):
        with tempfile.TemporaryDirectory(prefix="exefs-key-") as tmp:
            path = os.path.join(tmp, "exefs_patches.json")
            open(path, "w").write("stale")
            self.assertEqual(ep.lift_env([f("Off", {0x100: 7}, kind="off", on=False), f("Old", {1: 1}, kind="other")], path), {})
            self.assertFalse(os.path.exists(path))
            env = ep.lift_env([A, B], path)
            self.assertEqual(env, {ep.ENV: path, ep.ENV + "_SHA1": ep.bytes_key([A, B])})
            n, before = FakeNso(), bytes(FakeNso().image)
            ep.apply([n], path, log=lambda *_: None)
            done = {o: b for o, b in enumerate(n.image) if b != before[o]}
            self.assertEqual(done, {o: b for o, b in ep.applied([A, B]).items() if before[o] != b})


class LiftKey(unittest.TestCase):
    def test_make_game_keys(self):
        with tempfile.TemporaryDirectory(prefix="exefs-key-") as tmp:
            exefs, work, out = (os.path.join(tmp, d) for d in ("exefs", "work", "out"))
            for d in (exefs, work, out):
                os.makedirs(d)
            open(os.path.join(exefs, "main"), "wb").write(b"made up")
            base = {"OOT_WORK": work, "OOT_EXEFS": exefs}
            path = os.path.join(work, "exefs_patches.json")

            def keys(files):
                env = dict(base, **ep.lift_env(files, path))
                return make_game.lift_key(exefs, work, env), make_game.lift_share_key(exefs, work, out, env)
            plain = keys([])
            patched = keys([A, B])
            renamed = copy.deepcopy([A, B])
            renamed[0]["mod"] = "Characters (renamed)"
            changed = copy.deepcopy([A, B])
            changed[0]["writes"][0][1] = 0x55
            self.assertEqual(keys(renamed), patched)
            self.assertEqual(keys([A, B, f("Off", {0x100: 7}, kind="off", on=False)]), patched)
            self.assertNotEqual(keys(changed)[0], patched[0])
            self.assertNotEqual(keys(changed)[1], patched[1])
            self.assertNotEqual(patched[0], plain[0])
            self.assertNotEqual(patched[1], plain[1])

    def test_switch_plan_in_the_key(self):
        # (nx2/exefs_switch.py: the lifted C follows the plan, which mods are switches and whether a mod that is off is in it;
        # LONGSHOT_PATCH_SWITCH decides that plan before the lift and is in the key only through it, OOT_EXEFS_PATCHES_SHA1)
        import exefs_switch
        with tempfile.TemporaryDirectory(prefix="exefs-key-") as tmp:
            exefs, work = os.path.join(tmp, "exefs"), os.path.join(tmp, "work")
            for d in (exefs, work):
                os.makedirs(d)
            open(os.path.join(exefs, "main"), "wb").write(b"made up")
            base = {"OOT_WORK": work, "OOT_EXEFS": exefs}
            path = os.path.join(work, "exefs_patches.json")

            def key(files, switch=None):
                files = copy.deepcopy(files)
                with unittest.mock.patch.dict(os.environ, {} if switch is None else {exefs_switch.ENV: switch}):
                    if switch is None:
                        os.environ.pop(exefs_switch.ENV, None)
                    exefs_switch.plan(None, files, [], log=lambda *_: None)
                    env = dict(base, **ep.lift_env(files, path))
                return make_game.lift_key(exefs, work, env)
            off = f("Off", {0x2f20: 6}, on=False)
            unset = key([A, B])
            self.assertNotEqual(key([A, B], "0"), unset)                      # (no switch: the C as before)
            self.assertEqual(key([A, B], "0"), key([A, B], "off"))
            renamed = copy.deepcopy([A, B])
            renamed[0]["mod"], renamed[1]["file"] = "Characters (renamed)", "q.pchtxt"
            self.assertEqual(key(renamed), unset)
            changed = copy.deepcopy([A, B])
            changed[0]["writes"][0][1] = 0x55
            self.assertNotEqual(key(changed), unset)
            self.assertNotEqual(key([A, B, off]), unset)                     # (a mod that is off joins the plan)
            self.assertNotEqual(key([A, B, off], "on"), key([A, B, off]))    # (=on: it stays out of it)
            self.assertEqual(key([A, B, off], "on"), unset)
            self.assertEqual(key([A, B, off], "0"), key([A, B], "0"))
            # (Modding API spec 5.4, the review's suggestion: profiles with the same accepted code mods share one build. Whether a
            # switched mod is on, and the list's order of mods that do not write one byte, are not in the key; the order of two
            # that do is, the lower one's bytes being the ones built in)
            self.assertEqual(key([A, B, dict(off, on=True)]), key([A, B, off]))
            self.assertEqual(key([dict(A, on=False), B]), unset)
            self.assertEqual(key([C, A, B]), key([A, B, C]))
            self.assertEqual(key([A, C, B]), key([A, B, C]))
            self.assertNotEqual(key([B, A]), unset)                          # (A and B both write 0x1900)
            # (the variable alone, the files' list the same: no change; make_game.LIFT_ENV_NOT_OUTPUT says why)
            files = copy.deepcopy([A, B])
            exefs_switch.plan(None, files, [], log=lambda *_: None)
            env = dict(base, **ep.lift_env(files, path))
            with unittest.mock.patch.dict(os.environ, {exefs_switch.ENV: "0"}):
                self.assertEqual(make_game.lift_key(exefs, work, env), unset)
            self.assertIn(exefs_switch.ENV, make_game.LIFT_ENV_NOT_OUTPUT)
            self.assertTrue(make_game.lift_reads_env("A64_MARK_EACH"))       # (nx2/chunks.py, exefs_switch.py: hashed by its prefix)
            self.assertTrue(make_game.lift_reads_env(ep.ENV + "_SHA1"))

    def test_rebuilt_for(self):
        # (the one case a switched mod's state needs another translation: a switch the kept translation built in for good, as on
        # or as left out, whose mod is in the other state now. nx2/make_game.py then lifts again)
        import exefs_switch
        with tempfile.TemporaryDirectory(prefix="exefs-key-") as tmp:
            self.assertEqual(exefs_switch.rebuilt_for(tmp, []), [])        # (no a64_switch.c: nothing kept)
            with open(os.path.join(tmp, exefs_switch.FILE), "w") as o:
                o.write("const uint32_t hos_patch_plan_count = 3;\nconst uint8_t hos_patch_plan[] = {0, %d, %d};\n"
                        % (exefs_switch.BUILT_IN, exefs_switch.LEFT_OUT))
            self.assertEqual(exefs_switch.baked(tmp), {1: True, 2: False})
            files = [dict(A, switch=0), dict(B, switch=1, on=True), dict(C, switch=2, on=False)]
            self.assertEqual(exefs_switch.rebuilt_for(tmp, files), [])
            files[0]["on"] = False   # (a live switch: no translation)
            self.assertEqual(exefs_switch.rebuilt_for(tmp, files), [])
            files[1]["on"], files[2]["on"] = False, True
            self.assertEqual(exefs_switch.rebuilt_for(tmp, files), [("HUD", True), ("Other", False)])
        text = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        self.assertIn("rebuilt = exefs_switch.rebuilt_for(gen_dir, patch_files)", text)
        self.assertLess(text.index("rebuilt = exefs_switch.rebuilt_for("), text.index("def translate():"))

    def test_make_game_uses_it(self):
        text = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        self.assertIn("env.update(exefs_patches.lift_env(patch_files, os.path.join(work, \"exefs_patches.json\")))", text)
        self.assertNotIn("env[exefs_patches.ENV + \"_SHA1\"] = hashlib.sha1(", text)
        self.assertIn("env[exefs_modules.ENV + \"_SHA1\"] = exefs_modules.modules_key(module_files)", text)
        self.assertNotIn("env[exefs_modules.ENV + \"_SHA1\"] = hashlib.sha1(", text)

    def test_modules_key(self):
        """the code modules' key: their bytes and order and the name the lift gives each, not the mods' names or notes"""
        import exefs_modules

        def m(mod, sha1, copy, kind="module", name="subsdk7", note=""):
            return {"mod": mod, "file": name, "hash": "%08x" % len(mod), "kind": kind, "note": note, "on": True, "sha1": sha1,
                    "copy": copy}
        key = exefs_modules.modules_key
        base = [m("A", "aa", "1.subsdk7"), m("B", "bb", "2.subsdk8"), m("C", "", "", kind="unaccepted")]
        same = [m("Renamed", "aa", "1.subsdk7", name="SubSdk7", note="x"), m("B v2", "bb", "2.subsdk8"),
                m("C", "", "", kind="unsupported", note="other")]
        self.assertEqual(key(base), key(same))
        self.assertEqual(key(base), key(base[:2]))
        self.assertNotEqual(key(base), key([m("A", "ab", "1.subsdk7"), base[1]]))          # (other bytes)
        self.assertNotEqual(key(base), key([m("B", "bb", "1.subsdk8"), m("A", "aa", "2.subsdk7")]))   # (another order)
        self.assertNotEqual(key(base), key([]))


if __name__ == "__main__":
    unittest.main()
