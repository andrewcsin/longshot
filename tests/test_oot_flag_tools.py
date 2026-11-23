"""The bridge's flag tools (OoT): flag64 get/set, flags dump/diff/set, save here/info, and the guard against a burst of flag writes.

No game: the client's own helpers (the name hash, a 64-bit key from text, the flags reply as named values, the diff, the retry
when the host rate-limits a write) are run as they are, and the host's source is checked for what the client relies on: the
new edit verbs are in the bridge's list, a flag write already holding its value is not written, every write goes through the
gate, the flags list carries the 64-bit keys, and the save request is made again only from one the game made.

    python -I -B tests/test_oot_flag_tools.py
"""
import importlib.util
import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CTL = Path(os.environ.get("LONGSHOT_CTL_SOURCE", ROOT / "scripts" / "longshot_ctl.py"))
RUN_ALL_ARGS = []


def ctl_module():
    spec = importlib.util.spec_from_file_location("longshot_ctl_flags", CTL)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def func(text, name):
    start = re.search(r"^[a-z_ 0-9]*[ *]%s\([^;{]*\{" % name, text, re.M).start()
    return text[start:text.index("\n}\n", start) + 3]


def source(name):
    return (ROOT / "host" / name).read_text(encoding="utf-8")


class ClientHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.m = ctl_module()

    def test_murmur_matches_the_games_flags(self):
        self.assertEqual(self.m.murmur3_32("Sequence_IsChildhood"), 0xCEA220D3)
        self.assertEqual(self.m.murmur3_32("Sequence_CurrentBanc"), 0x1D6189DA)

    def test_key64(self):
        self.assertEqual(self.m.parse_key64("123", {}), 123)
        self.assertEqual(self.m.parse_key64("0x000072d7f3000d11", {}), 0x72D7F3000D11)
        names = {0x72D7F3000D11: "Enemy_Dekubaba@InsideTheDekuTree_Dynamic", 0x4D77F1CB: "A.Small"}
        self.assertEqual(self.m.parse_key64("Enemy_Dekubaba@InsideTheDekuTree_Dynamic", names), 0x72D7F3000D11)
        for bad in ("A.Small", "nonsense", "0x", "0", "-5", "0x1" + "0" * 16):
            with self.assertRaises(self.m.Failed):
                self.m.parse_key64(bad, names)

    def test_names_file(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "names.json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"flags": [{"hash": "0x00000010", "name": "Some.Flag", "type": "Bool"}, {"hash": "0x0000000000000099", "type": "Bool64bitKey"}]}, f)
            self.assertEqual(self.m.load_flag_names(path), {0x10: "Some.Flag"})
            with self.assertRaises(self.m.Failed):   # (a --names that is not there is said, not taken as no names)
                self.m.load_flag_names(os.path.join(d, "none.json"))

    def reply(self):
        return {"ok": True,
                "bools": {"hashes": "00000010" "00000020" "00000030", "values": "101", "count": 3},
                "ints": {"hashes": "00000040" "00000050", "values": [0, 7], "count": 2},
                "bool64": {"keys": "0000000000000099" "00000000000000aa", "values": "01", "count": 2}}

    def test_listing_names_and_set_only(self):
        names = {0x10: "Some.Flag", 0x50: "Some.Int"}
        full = self.m.flags_listing(self.reply(), names)
        self.assertEqual(full["bool"], {"Some.Flag": 1, "0x00000020": 0, "0x00000030": 1})
        self.assertEqual(full["int"], {"0x00000040": 0, "Some.Int": 7})
        self.assertEqual(full["bool64"], {"0x0000000000000099": 0, "0x00000000000000aa": 1})
        only = self.m.flags_listing(self.reply(), names, set_only=True)
        self.assertEqual(only["bool"], {"Some.Flag": 1, "0x00000030": 1})
        self.assertEqual(only["int"], {"Some.Int": 7})
        self.assertEqual(only["bool64"], {"0x00000000000000aa": 1})

    def test_a_name_two_flags_share_is_not_used(self):
        r = {"ok": True, "bool64": {"keys": "0000000000000099" "00000000000000aa", "values": "01", "count": 2}}
        names = {0x99: "Same@Map", 0xAA: "Same@Map"}
        self.assertEqual(self.m.flags_listing(r, names)["bool64"], {"0x0000000000000099": 0, "0x00000000000000aa": 1})

    def test_listing_of_one_kind_only(self):
        r = {"ok": True, "bool64": self.reply()["bool64"]}
        self.assertEqual(list(self.m.flags_listing(r, {})), ["bool64"])

    def test_diff(self):
        a = {"bool64": {"0x1": 0, "0x2": 1}, "bool": {"X": 1}}
        b = {"bool64": {"0x1": 1, "0x3": 1}, "bool": {"X": 1}}
        d = self.m.flags_diff(a, b)
        self.assertEqual(d["bool64"], {"added": {"0x3": 1}, "removed": {"0x2": 1}, "changed": {"0x1": [0, 1]}})
        self.assertEqual(d["bool"], {"added": {}, "removed": {}, "changed": {}})

    def test_paced_edit_retries_only_a_rate_limit(self):
        m = self.m
        calls = []

        def fake_edit(answers):
            def f(b, verb, arg, n):
                calls.append((verb, arg, n))
                a = answers.pop(0)
                if isinstance(a, Exception):
                    raise a
                return a
            return f

        real_edit, real_sleep = m.edit, m.time.sleep
        m.time.sleep = lambda s: None
        try:
            m.edit = fake_edit([m.Failed("refused: flag X: rate-limited (a write was made less than 4 ms ago): try again"), "X (bool) 0 -> 1"])
            self.assertEqual(m.edit_paced(None, "flagset", "X", 1), "X (bool) 0 -> 1")
            self.assertEqual(len(calls), 2)
            del calls[:]
            m.edit = fake_edit([m.Failed("refused: flag X: not found")])
            with self.assertRaises(m.Failed):
                m.edit_paced(None, "flagset", "X", 1)
            self.assertEqual(len(calls), 1)
            del calls[:]
            m.edit = fake_edit([m.Failed("refused: rate-limited")] * 3)
            with self.assertRaises(m.Failed):
                m.edit_paced(None, "flagset", "X", 1, tries=3)
            self.assertEqual(len(calls), 3)
        finally:
            m.edit, m.time.sleep = real_edit, real_sleep

    def test_parser_has_the_commands(self):
        text = CTL.read_text(encoding="utf-8")
        for word in ('add_parser("flag64"', 'add_parser("flags"', 'add_parser("save"', '"flag64get"', '"flag64set"', '"savehere"', '"saveinfo"'):
            self.assertIn(word, text)


class HostSource(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.main = source("hos_main.c")
        cls.control = source("control.c")

    def test_verbs_are_known_to_the_bridge(self):
        verbs = re.search(r"static const char \*const verbs\[\] = \{([^}]*)\}", self.control).group(1)
        for v in ("flag64get", "flag64set", "savehere", "saveinfo"):
            self.assertIn('"%s"' % v, verbs)
            self.assertIn('"%s"' % v, self.main)
        self.assertIn('strcmp(kind, "bool64")', self.control)

    def test_a_value_already_held_is_not_written(self):
        run = func(self.main, "oot_flag_run")
        self.assertLess(run.index("already that: not written"), run.index("oot_gamedata_set_bool(c, h, n != 0)"))
        run64 = func(self.main, "oot_flag64_run")
        self.assertLess(run64.index("already that: not written"), run64.index("recomp_store8"))

    def test_every_write_goes_through_the_gate(self):
        for name in ("oot_flag_run", "oot_flag64_run"):
            self.assertIn("oot_flag_write_gate()", func(self.main, name))
        gate = func(self.main, "oot_flag_write_gate")
        self.assertIn("OOT_FLAG_GAP_MS", gate)
        self.assertIn("hos_now_ns", gate)

    def test_a_key_not_in_the_table_is_never_added(self):
        run64 = func(self.main, "oot_flag64_run")
        self.assertIn("not found", run64)
        self.assertNotIn("recomp_store64", run64)
        self.assertNotRegex(run64, r"recomp_store32\(c, rec")

    def test_the_list_carries_the_keys_and_stays_in_bounds(self):
        keys = func(self.main, "oot_fl_keys")
        self.assertIn("hos_guest_range(entries, (uint64_t)count * 16)", keys)
        self.assertIn("used + 40 < cap", keys)
        self.assertIn("oot_fl_keys(c, mgr, used)", self.main)

    def test_save_here_copies_only_what_the_game_asked(self):
        hook = func(self.main, "hos_oot_trace_save")
        self.assertIn("oot_save_ring", hook)
        self.assertIn("!oot_save_replaying", hook)
        run = func(self.main, "oot_save_run")
        self.assertIn("if (!total) return", run)
        self.assertIn("a64_lookup(0x80bc72d0ULL)", run)
        self.assertIn("oot_save_replaying = 1", run)
        self.assertIn("*c = saved", run)


if __name__ == "__main__":
    unittest.main()
