"""The mods' own hook sites, the unsafe tier (nx2/mod_sites.py, host/game/modsites.c; assets/modding/docs/unsafe.md), game-free:

  - a mod's sites.toml: a table that follows the format and the mods' rules reads; each of the mods' rules broken stops with
    the site and the rule (no function, value, kind or module; builds by build id; replace and jump refused; a worker site
    an event or a data rule, never a filter, a branch, an allow or a can_return; arguments named, at most 8; data rules
    mul_f32 and scale_f32 only);
  - the resolver on made-up code, as two game versions: one signature finds its function in both builds at different
    addresses (the M11 "done when", without the game); `builds` checks the function where the build is listed and picks
    among several places; a site not found, or found twice and not settled, leaves the mod out whole;
  - the emit: a mod's site is its slot of the host's arrays and the one call (hos_modsite_on[k], hos_modsite_call(c, k)),
    a mod's data rule reads its slot's value; the engine's sites are written as before;
  - apply() against a made-up lift: a mod whose one site does not fit is left out whole, the lift's tables as they were
    without it, and the mods after it take the slots; mod_sites.txt says which, and the game's reader agrees on its format;
  - collect(): which mods the build takes (accepted, hooks.unsafe, readable), in mods.json's order; the code hash is
    host/mods.c's; the lift's key follows the taken mods' ids, hashes and tables, and is absent with none;
  - the host's side (host/game/modsites.c, compiled here with a made-up context): arguments read from their registers by
    type, a filter's changes written back with the upper bits a w or s write clears, the answer passed on;
  - the sizes the lifted code and the host share (MOD_SLOTS, MOD_ARGS) and the variables in the lift's key.

python -I -B tests/test_mod_sites.py [--cc gcc]
"""
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import mods_build  # noqa: E402  (write_lists: mods.json and its trust file, where acceptance is read)
import kit  # noqa: E402,F401  (a64-kit on the path)
import hooks  # noqa: E402
import mod_sites  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
CC = "gcc"
BUILD_A = "aa" * 20
BUILD_B = "bb" * 20

SITE = '''
[[site]]
name = "%(name)s"
doc = "A test site"
at = "%(at)s"
signature = "%(sig)s"
shape = "%(shape)s"
thread = "%(thread)s"
args = %(args)s
%(extra)s
'''


def table(*sites):
    return "format = 1\n" + "".join(sites)


def site(name="step", at="entry", sig="d2800ce0 d65f03c0", shape="event", thread="worker", args='["x0:ptr:anim"]', extra=""):
    return SITE % dict(name=name, at=at, sig=sig, shape=shape, thread=thread, args=args, extra=extra)


class Table(unittest.TestCase):
    def test_a_table_that_follows_the_rules_reads(self):
        sites = mod_sites.parse_mod_table(table(
            site(), site(name="gate", thread="serial", shape="filter", extra="can_return = true"),
            site(name="scale", at="after", shape="data", args='["s0:f32:out"]', extra='offset = 4\nrule = "scale_f32"'),
            site(name="pick", at="branch", thread="serial", shape="filter", extra="offset = 8",
                 args='["w8:u32:n"]'),
            site(name="other", extra='builds = { %s = "f_80001000" }' % BUILD_A)))
        self.assertEqual([s.name for s, _ in sites], ["step", "gate", "scale", "pick", "other"])
        self.assertEqual(sites[4][1], {BUILD_A: "f_80001000"})
        self.assertIsNone(sites[0][0].function)
        self.assertIsNone(sites[2][0].value)

    def test_each_rule_broken_stops_naming_the_site(self):
        for text, why in (
                (site(extra='function = "f_80001000"'), "per build, in builds"),
                (site(extra='value = "textSpeed"'), "its own slot's value"),
                (site(extra='kind = "vslot"'), "vslot sites are the engine's"),
                (site(extra='module = "main"'), "the game's main"),
                (site(extra='builds = { x = "f_80001000" }'), "builds: a table of build ids"),
                (site(at="replace", extra="offset = 4"), "is the engine's"),
                (site(at="jump", extra="offset = 4\nto = 8", thread="serial"), "is the engine's"),
                (site(at="branch", extra="offset = 4"), "cannot answer"),
                (site(extra="can_return = true"), "cannot answer"),
                (site(shape="filter"), "serial thread"),
                (site(args='["x0:ptr"]'), "is named"),
                (site(args=str(["x%d:u64:a%d" % (i, i) for i in range(9)]).replace("'", '"')), "at most 8"),
                (site(shape="data", extra='rule = "note_u64"', args='["x0:u64:what"]'), "mul_f32, scale_f32"),
                (site(shape="data"), "mul_f32, scale_f32"),
                (site() + site(), "its name is taken")):
            with self.subTest(why=why):
                with self.assertRaises(mod_sites.ModTableError) as e:
                    mod_sites.parse_mod_table(table(text))
                self.assertIn(why, str(e.exception))
                self.assertIn("site step", str(e.exception))

    def test_the_table_itself(self):
        for text, why in (("format = 2\n" + site(), "format = 1"), ("format = 1\n", "no [[site]]"),
                          ("format = 1\nbuild = \"%s\"\n" % BUILD_A + site(), "unknown key build"),
                          (table(*[site(name="s%d" % i) for i in range(33)]), "at most 32"), ("x = [", "not TOML")):
            with self.subTest(why=why):
                with self.assertRaises(mod_sites.ModTableError) as e:
                    mod_sites.parse_mod_table(text)
                self.assertIn(why, str(e.exception))


def words(*ws):
    return b"".join(struct.pack("<I", w) for w in ws)


# Two game versions of one made-up function, "mov x0, #0x67; ret", at different places among other code
CODE_A = words(*([0xd503201f] * 4)) + words(0xd2800ce0, 0xd65f03c0) + words(*([0xd503201f] * 2))
CODE_B = words(*([0xd503201f] * 10)) + words(0xd2800ce0, 0xd65f03c0)
BASE = 0x80001000


class Resolve(unittest.TestCase):
    def test_one_signature_finds_its_function_in_two_game_versions(self):
        sites = mod_sites.parse_mod_table(table(site()))
        found, why = mod_sites.resolve_mod(sites, CODE_A, BASE, BUILD_A)
        self.assertEqual((found, sites[0][0].function), ({"step": BASE + 16}, "f_80001010"))
        found, why = mod_sites.resolve_mod(sites, CODE_B, BASE, BUILD_B)
        self.assertEqual((found, sites[0][0].function), ({"step": BASE + 40}, "f_80001028"))

    def test_builds_checks_and_settles(self):
        sites = mod_sites.parse_mod_table(table(site(extra='builds = { %s = "f_80001010" }' % BUILD_A)))
        self.assertEqual(mod_sites.resolve_mod(sites, CODE_A, BASE, BUILD_A)[0], {"step": BASE + 16})
        found, why = mod_sites.resolve_mod(sites, CODE_A, BASE + 4, BUILD_A)   # (the code moved: the build names another)
        self.assertIsNone(found)
        self.assertIn("its builds name f_80001010", why)
        twice = CODE_A + words(0xd2800ce0, 0xd65f03c0)
        self.assertEqual(mod_sites.resolve_mod(sites, twice, BASE, BUILD_A)[0], {"step": BASE + 16}, "builds picks one")
        found, why = mod_sites.resolve_mod(sites, twice, BASE, BUILD_B)
        self.assertIsNone(found)
        self.assertIn("found 2 times, and its builds do not name this build's", why)
        found, why = mod_sites.resolve_mod(sites, words(0xd503201f) * 8, BASE, BUILD_B)
        self.assertIn("not found in this game's code", why)


class Emit(unittest.TestCase):
    def test_a_mods_site_is_its_slot(self):
        sites = mod_sites.parse_mod_table(table(
            site(), site(name="gate", at="branch", thread="serial", shape="filter", extra="offset = 4"),
            site(name="scale", at="after", shape="data", args='["s0:f32:out"]', extra='offset = 4\nrule = "scale_f32"'),
            site(name="back", thread="serial", shape="filter", extra="can_return = true")))
        for k, (s, _) in enumerate(sites):
            s.mod_slot = 10 + k
        event, gate, scale, back = (hooks.line(s) for s, _ in sites)
        self.assertIn("extern volatile uint8_t hos_modsite_on[256]; extern int hos_modsite_call(Ctx *A64_NOESC, uint32_t);",
                      event)
        self.assertIn("if (hos_modsite_on[10]) hos_modsite_call(c, 10u); }", event)
        self.assertIn("if (hos_modsite_on[11] && hos_modsite_call(c, 11u)) { %s }" % hooks.GOTO, gate)
        self.assertIn("extern volatile uint32_t hos_modsite_value[256]; const uint32_t _k = hos_modsite_value[12];", scale)
        self.assertNotIn("hos_value_", scale)
        self.assertIn("if (hos_modsite_on[13] && hos_modsite_call(c, 13u)) return; }", back)

    def test_the_engines_sites_are_written_as_before(self):
        (s,) = hooks.parse_table('format = 1\nbuild = "%s"\n[[site]]\nname = "text.step"\ndoc = "d"\nfunction = '
                                 '"f_80001000"\nsignature = "d2800ce0"\nshape = "event"\nthread = "worker"\n' % BUILD_A,
                                 "t", BUILD_A)
        self.assertEqual(hooks.line(s), "    { extern volatile uint8_t hos_site_on_text_step; extern int (*volatile "
                         "hos_site_fn_text_step)(Ctx *A64_NOESC); if (hos_site_on_text_step) hos_site_fn_text_step(c); }   "
                         "/* (nx2/hooks.py: site text.step) */")


class FakeLifter:
    def __init__(self, funcs):
        self.funcs = {e: (body, set()) for e, body in funcs.items()}
        self.after, self.jt, self.no_local, self.entries = {}, {}, set(), set(funcs)

    def callee(self, t):
        return t


class Apply(unittest.TestCase):
    def test_a_mod_is_taken_whole_or_not_at_all(self):
        f = BASE + 16
        body = {f: (("op",), 0), f + 4: (("ret", 30), 0)}
        L = FakeLifter({f: body})
        good = table(site(), site(name="later", at="after", extra="offset = 0"))
        bad = table(site(name="ok"), site(name="gone", sig="12345678"))
        misfit = table(site(name="branchy", at="branch", thread="serial", shape="filter", extra="offset = 0"))
        with tempfile.TemporaryDirectory() as t:
            j, out = os.path.join(t, "m.json"), os.path.join(t, mod_sites.LIST_NAME)
            with open(j, "w", encoding="utf-8") as o:
                json.dump([{"id": "a/bad", "hash": "fnv1a64:1", "text": bad}, {"id": "a/misfit", "hash": "fnv1a64:2",
                           "text": misfit}, {"id": "a/good", "hash": "fnv1a64:3", "text": good}], o)
            with mock.patch.object(hooks, "code_of", lambda img, module="main": (CODE_A, BASE)):
                n = mod_sites.apply(L, None, BUILD_A, out, log=lambda *_: None, path=j)
            self.assertEqual(n, 2)
            self.assertEqual(set(L.site_entry), {f})
            self.assertIn("hos_modsite_call(c, 0u)", L.site_entry[f])
            self.assertIn("hos_modsite_call(c, 1u)", L.after[f])
            self.assertEqual(getattr(L, "site_branch", {}), {}, "the misfit's branch was taken back")
            lines = Path(out).read_text(encoding="utf-8").splitlines()
            self.assertTrue(lines[0].startswith(mod_sites.LIST_HEADER + "1:"))
            rows = [l.split("\t") for l in lines[1:]]
            self.assertTrue(all(len(r) == 11 for r in rows))
            self.assertEqual([(r[0], r[2], r[3]) for r in rows], [
                ("a/bad", "ok", "-"), ("a/bad", "gone", "-"), ("a/misfit", "branchy", "-"), ("a/good", "step", "0"),
                ("a/good", "later", "1")])
            self.assertIn("gone: not found in this game's code", rows[0][10])
            self.assertIn("a conditional branch", rows[2][10])
            self.assertEqual(rows[3][4:10], ["worker", "event", "entry", "0", "-", "x0:ptr:anim"])
            mod_sites.add_left(out, [{"id": "a/left", "hash": "fnv1a64:4", "take": False, "why": "not accepted yet"}])
            last = Path(out).read_text(encoding="utf-8").splitlines()[-1].split("\t")
            self.assertEqual((last[0], last[2], last[10]), ("a/left", "*", "not accepted yet"))

    def test_no_mods_sites_no_list_and_nothing_placed(self):
        L = FakeLifter({})
        with tempfile.TemporaryDirectory() as t:
            out = os.path.join(t, mod_sites.LIST_NAME)
            open(out, "w").close()
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop(mod_sites.ENV, None)
                self.assertEqual(mod_sites.apply(L, None, BUILD_A, out, log=lambda *_: None), 0)
            self.assertFalse(os.path.exists(out), "an old list is not left behind")
        self.assertEqual((L.after, L.no_local), ({}, set()))


class Collect(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.game = Path(self.tmp.name)
        self.mods = self.game / "mods"

    def tearDown(self):
        self.tmp.cleanup()

    def mod(self, rel, ident, perms, sites=table(site())):
        d = self.mods / rel
        d.mkdir(parents=True)
        (d / "mod.json").write_text(json.dumps({"id": ident, "permissions": perms}), encoding="utf-8")
        if sites is not None:
            (d / "sites.toml").write_text(sites, encoding="utf-8")
        return d

    def test_what_the_build_takes(self):
        a = self.mod("a/one", "a/one", ["hooks.unsafe"])
        self.mod("a/two", "a/two", ["hooks.unsafe"])
        self.mod("a/three", "a/three", ["state.read"])
        self.mod("a/none", "a/none", ["hooks.unsafe"], sites=None)
        self.mod("x/y", "a/misplaced", ["hooks.unsafe"])
        h = mod_sites.code_hash(a)
        listed = [{"id": "a/two", "enabled": True, "accepted": "fnv1a64:0000000000000000"}, {"id": "a/one", "enabled": False,
                                                                                         "accepted": h}]
        mods_build.write_lists(self.game / "mods.json", listed)
        with mock.patch.dict(os.environ, {}, clear=False):
            for k in ("HOS_OPTIONS_FILE", "HOS_MODS", "HOS_MODS_LIST"):
                os.environ.pop(k, None)
            got = mod_sites.collect(str(self.game), log=lambda *_: None)
        self.assertEqual([(m["id"], m["take"], m["on"]) for m in got],
                         [("a/two", False, True), ("a/one", True, False), ("a/three", False, True)])
        self.assertIn("changed since it was accepted", got[0]["why"])
        self.assertIn("hooks.unsafe", got[2]["why"])
        env = mod_sites.lift_env(got, str(self.game / "m.json"))
        self.assertEqual(set(env), {mod_sites.ENV, mod_sites.ENV + "_SHA1"})
        key = env[mod_sites.ENV + "_SHA1"]
        got[1]["text"] += "# a comment\n"
        self.assertNotEqual(mod_sites.lift_key(got), key, "the table's text is in the key")
        self.assertEqual(mod_sites.lift_env([m for m in got if not m["take"]], str(self.game / "m.json")), {})
        self.assertFalse((self.game / "m.json").exists())

    def test_the_hash_is_host_mods_c_s(self):
        d = self.mod("a/h", "a/h", ["hooks.unsafe"], sites="format = 1\n")
        raw = b"format = 1\n"
        self.assertEqual(mod_sites.code_hash(d), "sha256:" + hashlib.sha256(b"sites.toml\0" + struct.pack("<Q", len(raw)) + raw).hexdigest())
        mods_c = (ROOT / "host" / "mods.c").read_text(encoding="utf-8")
        # (host/mods.c hashes a manifest mod's code files, sites.toml and native/, in manifest_code_hash: compiled and run
        #  against code_hash in tests/test_native_mods.py, test_code_hash_is_the_games, a mod with sites.toml alone included)
        self.assertIn("static void manifest_code_hash(Mod *m) {", mods_c, "host/mods.c hashes a manifest mod's code")
        self.assertIn('_strdup("sites.toml")', mods_c, "host/mods.c hashes sites.toml by its name")


class Shared(unittest.TestCase):
    def test_the_sizes_the_lifted_code_and_the_host_share(self):
        h = (ROOT / "host" / "game" / "modsites.h").read_text(encoding="utf-8")
        self.assertIn("#define HOS_MODSITES %d " % hooks.MOD_SLOTS, h)
        self.assertIn("#define HOS_MODSITE_ARGS %d " % mod_sites.MOD_ARGS, h)

    def test_the_lift_key_holds_the_mods_sites(self):
        import make_game
        self.assertIn("OOT_MOD_SITES_SHA1", make_game.LIFT_ENV_NAMES)
        self.assertIn("OOT_MOD_SITES", make_game.LIFT_PATH_ENV)
        self.assertTrue(make_game.lift_reads_env("OOT_MOD_SITES_SHA1"))
        self.assertFalse(make_game.lift_reads_env("OOT_MOD_SITES"))


HOST_TEST = r"""
#include <stdio.h>
#include <string.h>
#include "a64.h"
#include "modsites.h"
static int seen[8];
static int handler(HosModsiteVisit *v, int *wb) {
    for (int i = 0; i < v->nargs; i++) seen[i] = (int)v->v[i];
    v->v[0] = 0x1ffffffffULL;   /* (a u32: written back as its low 32 bits, the upper half cleared) */
    v->v[1] = (uint64_t)-2;     /* (an i8: -2's byte) */
    uint32_t b; float f = 2.5f; memcpy(&b, &f, 4); v->v[2] = b;
    *wb = 1;
    return 7;
}
int main(void) {
    static Ctx c;
    c.x[3] = 0xdeadbeef00000005ULL, c.x[4] = 0xff, c.vreg[1][0] = 0x123456783f800000ULL, c.vreg[1][1] = 9;
    HosModsiteArg a[3] = {{'w', 3, HOS_MODARG_U32}, {'w', 4, HOS_MODARG_I8}, {'s', 1, HOS_MODARG_F32}};
    if (!hos_modsite_define(2, 3, a)) return 1;
    HosModsiteArg bad = {'x', 31, HOS_MODARG_PTR};
    if (hos_modsite_define(3, 1, &bad)) return 2;   /* (x31 is SP) */
    if (hos_modsite_call(&c, 2) != 0) return 3;    /* (no handler: 0) */
    hos_modsite_handler(handler);
    const int r = hos_modsite_call(&c, 2);
    printf("%d %d %d %u %llx %llx %llx %llx\n", r, seen[0], seen[1], (unsigned)(seen[2] == 0x3f800000),
           (unsigned long long)c.x[3], (unsigned long long)c.x[4], (unsigned long long)c.vreg[1][0],
           (unsigned long long)c.vreg[1][1]);
    hos_modsite_value_set(5, 0.5f);
    hos_modsite_enable(6, 1);
    printf("%x %d\n", hos_modsite_value[5], hos_modsite_on[6]);
    return 0;
}
"""


class Host(unittest.TestCase):
    def test_arguments_by_register_and_type_and_the_write_back(self):
        if not shutil.which(CC):
            self.skipTest("no %s" % CC)
        with tempfile.TemporaryDirectory() as t:
            src, exe = os.path.join(t, "t.c"), os.path.join(t, "t")
            Path(src).write_text(HOST_TEST, encoding="utf-8")
            for gen in ("a64_suyu.h", "a64_fpx.h"):   # (the lift writes these beside the C: nothing of them is used here)
                Path(t, gen).write_text("", encoding="utf-8")
            subprocess.run([CC, "-std=gnu11", "-O1", "-Wall", "-Werror", "-I", t, "-I", str(ROOT / "third_party/a64-kit/rt"),
                            "-I", str(ROOT / "host/game"), src, str(ROOT / "host/game/modsites.c"), "-o", exe], check=True)
            out = subprocess.run([exe], capture_output=True, text=True, check=True).stdout.splitlines()
        self.assertEqual(out, ["7 5 -1 1 ffffffff fe 40200000 0", "3f000000 1"])


if __name__ == "__main__":
    if "--cc" in sys.argv:
        i = sys.argv.index("--cc")
        CC = sys.argv[i + 1]
        del sys.argv[i:i + 2]
    unittest.main()
