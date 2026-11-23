"""The bridge's game edits (OoT): writes that reach the save, bottles, the X slot, Enum flag writes, save here watched,
the edit slot shared, the flag-names file found.

No game. The client's helpers are run as they are. The host's GameData write (oot_gd_commit, the way the game's own setter
f_83765a40 and its write-command apply f_80bc26c0 write) is compiled with a fake GameDataMgr and run: a bool, an int and an
Enum each get the value, the saved copy the save reads, the changed mark and a place in the change ring. The rest of the host is
checked by its source.

    python -I -B tests/test_oot_bridge_fixes.py [--cc CLANG]
"""
import argparse
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CTL = Path(os.environ.get("LONGSHOT_CTL_SOURCE", ROOT / "scripts" / "longshot_ctl.py"))
RUN_ALL_ARGS = []
CC = None


def ctl_module():
    spec = importlib.util.spec_from_file_location("longshot_ctl_fixes", CTL)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def func(text, name):
    start = re.search(r"^[a-z_ 0-9]*[ *]%s\([^;{]*\{" % name, text, re.M).start()
    return text[start:text.index("\n}\n", start) + 3]


def source(name):
    return (ROOT / "host" / name).read_text(encoding="utf-8")


def find_cc():
    for c in (CC, os.environ.get("CC"), str(ROOT / "llvm-mingw" / "bin" / "x86_64-w64-mingw32-clang.exe"), "gcc", "clang", "cc"):
        if c and (os.path.isfile(c) or shutil.which(c)):
            return c
    return None


FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { uint64_t x[32]; } Ctx;
#define HOS_HEAP_BASE 0x10000000ULL
#define OOT_GAMEDATA_SLOT 1
static unsigned char mem[0x20000];
static void *at(uint64_t a, uint64_t n) { assert(a >= HOS_HEAP_BASE && a + n <= HOS_HEAP_BASE + sizeof mem); return mem + (a - HOS_HEAP_BASE); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; uint64_t v; memcpy(&v, at(a, 8), 8); return v; }
static uint32_t recomp_load32(Ctx *c, uint64_t a) { (void)c; uint32_t v; memcpy(&v, at(a, 4), 4); return v; }
static uint8_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return *(uint8_t *)at(a, 1); }
static void recomp_store64(Ctx *c, uint64_t a, uint64_t v) { (void)c; memcpy(at(a, 8), &v, 8); }
static void recomp_store32(Ctx *c, uint64_t a, uint32_t v) { (void)c; memcpy(at(a, 4), &v, 4); }
static void recomp_store8(Ctx *c, uint64_t a, uint8_t v) { (void)c; *(uint8_t *)at(a, 1) = v; }
static const void *hos_guest_range(uint64_t a, uint64_t n) { return a >= HOS_HEAP_BASE && a + n <= HOS_HEAP_BASE + sizeof mem ? at(a, n) : NULL; }
#define MGR (HOS_HEAP_BASE + 0x100)
static uint64_t oot_singleton(Ctx *c, uint64_t slot) { (void)c; (void)slot; return MGR; }
// CODE

/* one container: N entries of STRIDE at ENTRIES, a table of SIZE {hash, index} at TABLE, a ring of 4 at RING */
static void box(Ctx *c, uint64_t at_, uint64_t stride, uint64_t entries, uint64_t table, uint64_t ring, const uint32_t *hashes, int n) {
    const uint64_t b = MGR + at_;
    recomp_store32(c, b + 8, (uint32_t)n);
    recomp_store64(c, b + 16, entries);
    recomp_store64(c, b + 24, table);
    recomp_store32(c, b + 36, 8);
    recomp_store64(c, b + 0x40, ring);
    recomp_store32(c, b + 0x48, 4);
    recomp_store32(c, b + 0x4c, 3);
    recomp_store32(c, b + 0x50, 0);
    for (int i = 0; i < n; i++) {
        uint32_t s = hashes[i] % 8;
        while (recomp_load32(c, table + s * 8)) s = (s + 1) % 8;
        recomp_store32(c, table + s * 8, hashes[i]);
        recomp_store32(c, table + s * 8 + 4, (uint32_t)i);
        (void)stride;
    }
}

int main(void) {
    Ctx c = {{0}};
    const uint32_t bools[2] = {oot_murmur("IsGet.Weapon_Sword_Kokiri"), oot_murmur("Temp.NotSaved")};
    const uint64_t be = HOS_HEAP_BASE + 0x2000, ie = HOS_HEAP_BASE + 0x3000, ee = HOS_HEAP_BASE + 0x4000;
    box(&c, OOT_GD_BOOLS, 24, be, HOS_HEAP_BASE + 0x5000, HOS_HEAP_BASE + 0x6000, bools, 2);
    recomp_store32(&c, be + 24 + 0x10, 0x80000000u);   /* (the second bool is not saved: bit 31 of +0x10) */
    assert(oot_gamedata_set_bool(&c, bools[0], 1));
    assert(recomp_load8(&c, be + 0x16) == 1 && recomp_load8(&c, be + 0x17) == 1 && recomp_load8(&c, be + 0xc) == 1);
    assert(recomp_load32(&c, MGR + OOT_GD_BOOLS + 0x50) == 1);
    assert(recomp_load32(&c, HOS_HEAP_BASE + 0x6000 + 3 * 4) == bools[0]);   /* (start 3 + count 0: slot 3) */
    assert(!oot_gd_unsaved(&c, OOT_GD_BOOLS, 24, bools[0], 1));
    recomp_store8(&c, be + 0x17, 0);
    assert(oot_gd_unsaved(&c, OOT_GD_BOOLS, 24, bools[0], 1));
    assert(oot_gamedata_set_bool(&c, bools[1], 1));
    assert(recomp_load8(&c, be + 24 + 0x16) == 1 && recomp_load8(&c, be + 24 + 0x17) == 0);
    assert(recomp_load32(&c, HOS_HEAP_BASE + 0x6000 + 0 * 4) == bools[1]);   /* (slot 3 + 1 wraps to 0) */
    assert(!oot_gamedata_set_bool(&c, oot_murmur("No.Such.Flag"), 1));
    const uint32_t ints[1] = {oot_murmur("PlayerStatus.CurrentRupee")};
    box(&c, OOT_GD_INTS, 40, ie, HOS_HEAP_BASE + 0x7000, HOS_HEAP_BASE + 0x8000, ints, 1);
    assert(oot_int_set(&c, ints[0], 321));
    int v = 0;
    assert(oot_int_get(&c, ints[0], &v) && v == 321 && recomp_load32(&c, ie + 0x20) == 321 && recomp_load8(&c, ie + 0xc) == 1);
    const uint32_t enums[1] = {oot_murmur("PlayerStatus.AssignableItem.BottleInfo.BottleA.BottleItem")};
    box(&c, OOT_GD_ENUMS, 56, ee, HOS_HEAP_BASE + 0x9000, HOS_HEAP_BASE + 0xa000, enums, 1);
    const uint64_t list = HOS_HEAP_BASE + 0xb000;
    recomp_store32(&c, list, oot_murmur("Empty"));
    recomp_store32(&c, list + 4, oot_murmur("RedPotion"));
    recomp_store32(&c, ee + 0x28, 2);
    recomp_store64(&c, ee + 0x30, list);
    assert(oot_enum_takes(&c, enums[0], oot_murmur("RedPotion")) == 1);
    assert(oot_enum_takes(&c, enums[0], oot_murmur("Redpotion")) == 0);
    assert(oot_enum_set(&c, enums[0], oot_murmur("RedPotion")));
    assert(recomp_load32(&c, ee + 0x1c) == 0xeaba6067u && recomp_load32(&c, ee + 0x20) == 0xeaba6067u);
    assert(oot_gamedata_enum_addr(&c, enums[0]) == ee + 0x1c);
    puts("ok");
    return 0;
}
'''


class ClientHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.m = ctl_module()

    def test_enum_values_by_name(self):
        m = self.m
        name = "PlayerStatus.AssignableItem.BottleInfo.BottleA.BottleItem"
        entries = {m.murmur3_32(name): {"name": name, "values": ["Empty", "RedPotion", "Fairy"]}}
        self.assertEqual(m.enum_value_arg(name, "redpotion", entries), name + "=RedPotion")
        self.assertEqual(m.enum_value_arg(name, "#EABA6067", entries), name + "=#eaba6067")
        self.assertEqual(m.enum_value_arg(name, "Anything", {}), name + "=Anything")
        for bad in ("Blue Potion", "Nope"):
            with self.assertRaises(m.Failed):
                m.enum_value_arg(name, bad, entries)
        self.assertEqual(m.enum_value_name("%s (enum) #be69de49 -> #eaba6067" % name, name, entries),
                         "%s (enum) #be69de49 (Empty) -> #eaba6067 (RedPotion)" % name)

    def test_the_value_hashes_the_tester_saw(self):
        m = self.m
        self.assertEqual(m.murmur3_32("Empty"), 0xBE69DE49)
        self.assertEqual(m.murmur3_32("RedPotion"), 0xEABA6067)
        self.assertEqual(m.murmur3_32("Fairy"), 0x6F49E357)
        self.assertEqual(m.murmur3_32("SlingShot"), 0xE59D9053)
        self.assertEqual(m.murmur3_32("DekuNut"), 0x83D2E406)

    def test_x_slot_names(self):
        m = self.m
        self.assertEqual(len(m.ASSIGNABLE_ITEMS), 55)
        for text, want in (("slingshot", "SlingShot"), ("Weapon_Range_SlingShot", "SlingShot"), ("Item_DekuNut", "DekuNut"), ("bow", "Bow"),
                           ("#E59D9053", "#e59d9053"), ("BottleE", "BottleE")):
            self.assertEqual(m.assignable_name(text), want)
        with self.assertRaises(m.Failed):
            m.assignable_name("Ocarina")
        host = re.search(r"oot_assign_names\[\] = \{(.*?)\};", source("hos_main.c"), re.S).group(1)
        self.assertEqual(re.findall(r'"([A-Za-z]+)"', host), m.ASSIGNABLE_ITEMS)

    def test_save_candidates(self):
        info = ("2 save requests noted since the start, newest first: [#1 reason 2 mode 0 transition 80bc7864] [#2 reason 4 mode 1 other 0] "
                "[#3 reason 2 mode 0 transition 80bc7864] [#4 reason 6 mode 0 transition 80bc7710]")
        self.assertEqual(self.m.save_candidates(info), ["#1", "#4", "#2"])
        self.assertEqual(self.m.save_candidates("none"), [])

    def test_names_file_is_found_or_the_error_says_where(self):
        m = self.m
        with tempfile.TemporaryDirectory() as d:
            good = os.path.join(d, "names.json")
            with open(good, "w", encoding="utf-8") as f:
                f.write('{"flags": [{"hash": "0x00000010", "name": "Some.Flag", "type": "Bool"}]}')
            old_env = os.environ.get("LONGSHOT_FLAG_NAMES")
            try:
                os.environ["LONGSHOT_FLAG_NAMES"] = good
                self.assertEqual(m.flag_names_path(), good)
                self.assertEqual(m.load_flag_names(), {0x10: "Some.Flag"})
                os.environ["LONGSHOT_FLAG_NAMES"] = os.path.join(d, "gone.json")
                if not os.path.isfile(os.path.join(os.path.dirname(str(CTL)), "flag-names.json")):
                    self.assertEqual(m.load_flag_names(), {})
                    with self.assertRaises(m.Failed) as e:
                        m.flag_names_path(required=True)
                    self.assertIn("gone.json", str(e.exception))
                with self.assertRaises(m.Failed):
                    m.load_flag_names(os.path.join(d, "none.json"))
            finally:
                if old_env is None:
                    os.environ.pop("LONGSHOT_FLAG_NAMES", None)
                else:
                    os.environ["LONGSHOT_FLAG_NAMES"] = old_env


class HostSource(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.main = source("hos_main.c")

    def test_every_data_write_goes_the_games_way(self):
        for name in ("oot_gamedata_set_bool", "oot_int_set", "oot_enum_set"):
            self.assertIn("oot_gd_commit(", func(self.main, name))
        commit = func(self.main, "oot_gd_commit")
        for part in ("e + 0x17", "e + 0x20", "e + 0x14", "e + 0xc", "box + 0x40", "box + 0x50", "0x80000000u"):
            self.assertIn(part, commit)
        for name in ("oot_flag_run",):
            body = func(self.main, name)
            self.assertNotIn("recomp_store32(c, en", body)
            self.assertIn("oot_enum_set(c, h, want)", body)
        run64 = func(self.main, "oot_flag64_run")
        self.assertIn("rec + 14", run64)

    def test_bottle_fill_reads_the_bottle_slots(self):
        extra = func(self.main, "oot_extra_run")
        fill = extra[extra.index('"bottlefill"'):extra.index('"equipset"')]
        self.assertNotIn('oot_pouch_count(c, "Item_Bottle")', fill)
        self.assertIn("oot_bottle_scan", fill)
        self.assertIn("oot_enum_set", fill)
        scan = func(self.main, "oot_bottle_scan")
        self.assertIn("BottleInfo.Bottle%c.IsValid", scan)
        self.assertIn("BottleInfo.Bottle%c.BottleItem", scan)
        content = func(self.main, "oot_bottle_content")
        self.assertIn('"MaxMilk"', content)

    def test_the_edit_slot_is_waited_for(self):
        x = func(self.main, "hos_oot_extra")
        self.assertIn("OOT_EXTRA_QUEUE_MS", x)
        self.assertIn("hos_now_ns() - t0", x)

    def test_save_here_takes_a_pick(self):
        run = func(self.main, "oot_save_run")
        self.assertIn('"transition"', run)
        self.assertIn("arg[0] == '#'", run)


class HostCompiled(unittest.TestCase):
    def test_gamedata_writes(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler (--cc)")
        main = source("hos_main.c")
        parts = [re.search(r"^#define OOT_GD_BOOLS.*?^#define OOT_GD_ENUMS \w+$", main, re.M | re.S).group()]
        for name in ("oot_murmur", "oot_gd_entry", "oot_gd_commit", "oot_gd_unsaved", "oot_gamedata_kind_addr"):
            parts.append(func(main, name))
        for name in ("oot_gamedata_int_addr", "oot_gamedata_enum_addr", "oot_enum_set", "oot_int_set"):
            parts.append(re.search(r"^static [^\n]*\b%s\(.*$" % name, main, re.M).group())
        for name in ("oot_enum_takes", "oot_int_get"):
            parts.append(func(main, name))
        parts.append(func(main, "oot_gamedata_set_bool"))
        code = FIXTURE.replace("// CODE", "\n".join(parts))
        with tempfile.TemporaryDirectory(prefix="oot-gd-") as tmp:
            src, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
            src.write_text(code, encoding="utf-8")
            subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
        self.assertIn("ok", out)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc")
    args, rest = ap.parse_known_args()
    CC = args.cc
    unittest.main(argv=[sys.argv[0]] + rest)
