"""The script mods' storage (host/modapi/storage.c, the module "longshot/storage": three scopes, each a Store; Modding API
spec 9.5, 9.6) in the real runtime
with the stub host of tests/modrt_test.c, game-free: the adapter's structured values (bindings.c to_json and the generated
lsapi_json_scan), the quotas, the files under the user folder and their format, storage.save through the game's save
moments (a request, a slot written, read, made, deleted, a staged save's close and Commit with a read between; the title
screen) and the storage.save.loaded event they fire, a
newer version's data refused (NewerDataError, with its fields), the quotas (QuotaError), a broken file
kept aside, a native mod's storage_get and storage_set (LSN 1.1: modstore_mod_get, modstore_mod_put) on the same store as its
script's, with its quotas and its refusals, the profile's folder from HOS_MODS_LIST, and the example mod assets/modding/examples/save-tally through the loader with
the scenarios of its fake-game tests. Its limits are checked against the fake game's (assets/modding/packages/mod-tools/lib/storage.js).

    python -I tests/test_modstore.py [--cc gcc]
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
USER_ID = "5a3c9e1f0b7d24680000000000000001"   # (tests/modrt_test.c's hos_fs_save_root)
EXAMPLE = ROOT / "assets/modding/examples/save-tally"

_spec = importlib.util.spec_from_file_location("test_modrt", ROOT / "tests" / "test_modrt.py")
modrt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(modrt)


def drive(exe, commands, env=None, timeout=120):
    e = dict(os.environ)
    e.pop("HOS_MODS_LIST", None)
    e.update(env or {})
    out = subprocess.run([str(exe)], input="\n".join(commands) + "\n", capture_output=True, text=True, encoding="utf-8",
                         timeout=timeout, env=e)
    if out.returncode:
        raise AssertionError("modrt_test exited %d: %s" % (out.returncode, out.stderr[-2000:]))
    return out.stdout.splitlines()


def mod_file(user, scope, mod="local~t.json", slot=None, profile="default"):
    base = Path(user) / "modstore"
    if scope == "global":
        return base / "global" / mod
    if scope == "profile":
        return base / "profile" / profile / mod
    return base / "save" / USER_ID / ("slot_%02d" % slot) / mod


def fnv1a64(text):
    h = 0xcbf29ce484222325
    for b in text.encode("utf-8"):
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


# ---- the limits: storage.c's and the fake game's are the same ----

def check_limits(c):
    src = (ROOT / "host/modapi/storage.c").read_text(encoding="utf-8")
    js = (ROOT / "assets/modding/packages/mod-tools/lib/storage.js").read_text(encoding="utf-8")

    def c_define(name):
        m = re.search(r"#define %s \(*(?:size_t\))?(\d+)(?: << (\d+))?" % name, src)
        if not m:
            return None
        return int(m.group(1)) << int(m.group(2) or 0)

    def js_value(name):
        m = re.search(r"\b%s: ([0-9 *]+)," % name, js)
        return eval(m.group(1), {}) if m else None   # (digits and * only)

    for c_name, js_name in (("MODSTORE_KEY_BYTES", "keyBytes"), ("MODSTORE_KEYS", "keys"),
                            ("MODSTORE_GLOBAL_QUOTA", "global"), ("MODSTORE_PROFILE_QUOTA", "profile"),
                            ("MODSTORE_SAVE_QUOTA", "save")):
        c.eq("limits: %s = %s" % (c_name, js_name), c_define(c_name), js_value(js_name))
    schema = json.loads((ROOT / "assets/modding/packages/mod-tools/lib/schema.json").read_text(encoding="utf-8"))
    header = (ROOT / "host/modapi/longshot_api.h").read_text(encoding="utf-8")
    c.true("limits: the header's value limits are the schema's",
           "#define LSAPI_VALUE_DEPTH %d " % schema["value"]["depth"] in header and
           "#define LSAPI_VALUE_BYTES %d " % schema["value"]["bytes"] in header)
    for scope, quota in (("global", 16777216), ("profile", 4194304), ("save", 4194304)):
        doc = (ROOT / ("modapi/schema/storage.%s.toml" % scope)).read_text(encoding="utf-8")
        doc = re.sub(r"\\\n\s*", "", doc)   # (a TOML line-ending backslash joins the lines)
        c.true("limits: storage.%s's doc says its quota" % scope, "(%d bytes)" % quota in doc)


# (what a storage test script imports beside tests/test_modrt.py's API_IMPORTS)
STORAGE = 'import storage, { global as sglobal } from "longshot/storage";\nimport { QuotaError, NewerDataError } from "longshot";\n'

# ---- values: what crosses, and what is refused with where ----

VALUES = STORAGE + r"""
const s = sglobal;
const t = (name, f) => { try { log.info(name + " = " + JSON.stringify(f())); } catch (e) { log.info(name + " ! " + e.name + ": " + e.message); } };
t("set", () => s.set("a", { x: [1, 2.5, "é\u{1F600}", null, true, "q\"\\\n"], "y z": {} }));
t("get", () => s.get("a"));
t("fresh", () => { const v = s.get("a"); v.x.push(9); return s.get("a").x.length; });
t("missing", () => s.get("nope"));
t("undefined", () => s.set("b", { u: undefined }));
t("fn", () => s.set("b", [() => 1]));
t("nan", () => s.set("b", { n: NaN }));
t("inf", () => s.set("b", -Infinity));
t("map", () => s.set("b", new Map()));
t("class", () => s.set("b", new (class K {})()));
t("date", () => s.set("b", new Date(0)));
t("hole", () => s.set("b", [1, , 3]));
t("lone", () => s.set("b", "\ud800"));
t("lonekey", () => s.set("b", { ["\udc00"]: 1 }));
t("handle", () => s.set("b", __handle(1, 2)));
t("proxy", () => s.set("b", new Proxy({}, {})));
t("bigint", () => s.set("b", 1n));
t("symbol", () => s.set("b", Symbol("x")));
let deep = 0; for (let i = 0; i < 65; i++) deep = [deep];
t("deep", () => s.set("b", deep));
let ok = 0; for (let i = 0; i < 64; i++) ok = [ok];
t("deep64", () => s.set("b", ok));
t("big", () => s.set("b", "x".repeat(262143)));
t("big ok", () => s.set("b", "x".repeat(262142)));
t("big key", () => s.set("b", { ["k".repeat(300000)]: 1 }));
t("long key", () => s.set("k".repeat(257), 1));
t("empty key", () => s.set("", 1));
t("null removes", () => (s.set("c", 1), s.set("c", null), s.get("c")));
t("remove", () => (s.set("d", 1), s.remove("d"), s.remove("d"), s.get("d")));
t("neg zero", () => (s.set("z", -0), Object.is(s.get("z"), 0)));
t("order", () => (s.set("o", { b: 1, a: 2, 1: 3 }), Object.keys(s.get("o")).join()));
t("null proto", () => (s.set("n", Object.create(null)), s.get("n")));
t("has", () => [s.has("a"), s.has("nope")]);
t("keys", () => s.keys());
t("dataVersion", () => (s.setDataVersion(7), s.dataVersion()));
t("bad dataVersion", () => s.setDataVersion(-1));
t("used", () => s.usedBytes());
t("unbound", () => { const { get } = storage.profile; return get("nope"); });
t("one interface", () => Object.keys(storage.global).join() === Object.keys(storage.profile).join());
"""


def check_values(exe, tmp, c):
    user = tmp / "user"
    root = modrt.write_mod(tmp / "values", VALUES, {"permissions": ["storage"]})
    lines = drive(exe, ["user %s" % user, "grant storage", "run local/t %s main.js" % root])
    got = dict(l.split(" = ", 1) if " = " in l else l.split(" ! ", 1) for l in modrt.mod_lines(lines, "local/t"))
    c.eq("values: a value set", got.get("set"), "null")
    c.eq("values: comes back the same", json.loads(got.get("get", "null")),
         {"x": [1, 2.5, "é\U0001F600", None, True, "q\"\\\n"], "y z": {}})
    c.eq("values: a fresh copy each time", got.get("fresh"), "6")
    c.eq("values: a key with none is null", got.get("missing"), "null")
    for name, want in (("undefined", "the value.u is undefined"), ("fn", "the value[0] is a function"),
                       ("nan", "the value.n is NaN"), ("inf", "the value is -Infinity"), ("map", "is not a plain object"),
                       ("class", "is not a plain object"), ("date", "is not a plain object"),
                       ("hole", "the value[1] is a hole"), ("lone", "lone surrogate"), ("lonekey", "lone surrogate"),
                       ("handle", "is a handle"), ("proxy", "is a Proxy"), ("bigint", "is a bigint"),
                       ("symbol", "is a symbol"), ("deep", "nested deeper than 64"), ("big", "more than 262144 bytes"),
                       ("big key", "more than 262144 bytes"),
                       ("long key", "a key is 1 to 256 bytes"), ("empty key", "a key is 1 to 256 bytes"),
                       ("bad dataVersion", "the version is from 0")):
        v = got.get(name, "")
        c.true("values: %s refused with ArgumentError" % name, v.startswith("ArgumentError: ") and want in v, v)
    c.eq("values: 64 lists deep is allowed", got.get("deep64"), "null")
    c.eq("values: 262144 bytes of JSON is allowed", got.get("big ok"), "null")
    c.eq("values: null removes a key", got.get("null removes"), "null")
    c.eq("values: remove, twice", got.get("remove"), "null")
    c.eq("values: -0 comes back as 0", got.get("neg zero"), "true")
    c.eq("values: an object's keys in JavaScript's order", got.get("order"), '"1,b,a"')
    c.eq("values: an object with no prototype is plain", got.get("null proto"), "{}")
    c.eq("values: keys in byte order", json.loads(got.get("keys", "[]")), ["a", "b", "n", "o", "z"])
    c.eq("values: has", got.get("has"), "[true,false]")
    c.eq("values: the data version", got.get("dataVersion"), "7")
    c.eq("values: a Store's functions need no this (taken off it, as Lua calls them)", got.get("unbound"), "null")
    c.eq("values: every scope has the same members (one Store)", got.get("one interface"), "true")
    # used: each key's bytes and its value's JSON text
    want_used = sum(len(k.encode()) + len(v.encode()) for k, v in (
        ("a", json.dumps({"x": [1, 2.5, "é\U0001F600", None, True, "q\"\\\n"], "y z": {}}, separators=(",", ":"),
                         ensure_ascii=False)),
        ("b", json.dumps("x" * 262142)), ("n", "{}"), ("o", '{"1":3,"b":1,"a":2}'), ("z", "0")))
    c.eq("values: used counts keys and JSON text", got.get("used"), str(want_used))


# ---- quotas: refused before anything changes ----

QUOTA = STORAGE + r"""
const s = storage.save, big = "x".repeat(262142);
let n = 0;
for (; n < 20; n++) { try { s.set("k" + String(n).padStart(2, "0"), big); } catch (e) { log.info("refused at " + n + ": " + e.name + ": " + e.message); log.info("a QuotaError of scope " + e.scope + ": " + (e instanceof QuotaError && e instanceof LongshotError)); break; } }
log.info("used " + s.usedBytes() + " keys " + s.keys().length);
s.remove("k00");
try { s.set("k15", big); log.info("after a remove: set"); } catch (e) { log.info("after a remove: " + e.name); }
const g = storage.profile;
let k = 0;
try { for (; k < 9000; k++) g.set("" + k, 0); } catch (e) { log.info("keys refused at " + k + ": " + e.name); }
try { g.set("0", 1); log.info("an existing key can change"); } catch (e) { log.info("existing: " + e.name); }
"""


def check_quota(exe, tmp, c):
    root = modrt.write_mod(tmp / "quota", QUOTA, {"permissions": ["storage"]})
    lines = drive(exe, ["user %s" % (tmp / "user"), "grant storage", "run local/t %s main.js" % root])
    got = modrt.mod_lines(lines, "local/t")
    c.true("quota: storage.save's 4 MB refuses the 16th 256 KB value", any(
        l.startswith("refused at 15: QuotaError: ") and "quota of 4194304" in l for l in got), "\n".join(got))
    c.true("quota: a QuotaError, naming its scope", "a QuotaError of scope save: true" in got, "\n".join(got))
    c.true("quota: nothing changed", "used %d keys 15" % (15 * (3 + 262144)) in got, "\n".join(got))
    c.true("quota: room again after a remove", "after a remove: set" in got, "\n".join(got))
    c.true("quota: 8192 keys a scope", "keys refused at 8192: QuotaError" in got, "\n".join(got))
    c.true("quota: a key there can change at the cap", "an existing key can change" in got, "\n".join(got))


# ---- the files: global, profile, the format, a restart, atomic writes ----

WRITE = STORAGE + r"""
storage.global.set("a", { list: [1, "two"] });
storage.global.setDataVersion(3);
storage.profile.set("p", "per list");
"""
READ = STORAGE + r"""
log.info("global " + JSON.stringify(storage.global.get("a")) + " dataVersion " + storage.global.dataVersion());
log.info("profile " + JSON.stringify(storage.profile.get("p")));
"""


def check_files(exe, tmp, c):
    user = tmp / "user"
    w = modrt.write_mod(tmp / "w", WRITE, {"permissions": ["storage"]})
    r = modrt.write_mod(tmp / "r", READ, {"permissions": ["storage"]})
    drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.2.3", "run local/t %s main.js" % w, "flush"])
    g = mod_file(user, "global")
    c.true("files: global written", g.exists(), str(g))
    if g.exists():
        doc = json.loads(g.read_text(encoding="utf-8"))
        c.eq("files: global's format", {k: doc.get(k) for k in ("format", "mod", "modVersion", "scope", "dataVersion")},
             {"format": 1, "mod": "local/t", "modVersion": "1.2.3", "scope": "global", "dataVersion": 3})
        c.eq("files: global's data", doc.get("data"), {"a": {"list": [1, "two"]}})
    p = mod_file(user, "profile")
    c.true("files: a profile's without HOS_MODS_LIST is default's", p.exists(), str(p))
    if p.exists():
        c.eq("files: the profile's label", json.loads(p.read_text(encoding="utf-8")).get("profile"), "default")
    c.eq("files: no .hosnew left", [str(x) for x in (user / "modstore").rglob("*.hosnew")], [])
    # an id whose file would be a Windows device (nul.dev~m.json is NUL there): '_' first, which no id begins with
    drive(exe, ["user %s" % user, "grant storage", "attach nul.dev/m 1.0.0", "run nul.dev/m %s main.js" % w, "flush"])
    c.true("files: a device's name is never a file's", mod_file(user, "global", mod="_nul.dev~m.json").exists() and
           not mod_file(user, "global", mod="nul.dev~m.json").exists())
    # a restart reads them
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.2.3", "run local/t %s main.js" % r])
    c.eq("files: read back after a restart", modrt.mod_lines(lines, "local/t"),
         ['global {"list":[1,"two"]} dataVersion 3', 'profile "per list"'])
    # another list: its own profile folder
    lst = str(tmp / "instance" / "mods.json")
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.2.3", "run local/t %s main.js" % r],
                  env={"HOS_MODS_LIST": lst})
    c.eq("files: another list has its own profile", modrt.mod_lines(lines, "local/t"),
         ['global {"list":[1,"two"]} dataVersion 3', "profile null"])
    drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.2.3", "run local/t %s main.js" % w, "flush"],
          env={"HOS_MODS_LIST": lst})
    label = lst.replace("\\", "/")
    p2 = mod_file(user, "profile", profile="list-%016x" % fnv1a64(label))
    c.true("files: the list's folder is its path's FNV-1a", p2.exists(), str(p2))
    if p2.exists():
        c.eq("files: and names the list", json.loads(p2.read_text(encoding="utf-8")).get("profile"), label)


def check_refused(exe, tmp, c):
    user = tmp / "user"
    g = mod_file(user, "global")
    g.parent.mkdir(parents=True)
    newer = '{"format":1,"mod":"local/t","modVersion":"9.0.0","scope":"global","dataVersion":0,"data":{"a":1}}\n'
    g.write_text(newer, encoding="utf-8")
    root = modrt.write_mod(tmp / "m", STORAGE + r"""
for (const f of [() => storage.global.get("a"), () => storage.global.set("a", 2), () => storage.global.keys()])
  try { f(); log.info("read"); } catch (e) { log.info(e.name + ": " + e.message + (e instanceof NewerDataError ? " [" + e.scope + " " + e.version + "]" : "")); }
""", {"permissions": ["storage"]})
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.0.0", "run local/t %s main.js" % root, "flush"])
    got = modrt.mod_lines(lines, "local/t")
    c.true("refused: a newer version's data is NewerDataError, with its scope and version", len(got) == 3 and all(
        l.startswith("NewerDataError: ") and "version 9.0.0" in l and "1.0.0 running" in l and l.endswith(" [global 9.0.0]")
        for l in got), "\n".join(lines))
    c.eq("refused: and never written over", g.read_text(encoding="utf-8"), newer)
    g.write_text(newer.replace('"format":1', '"format":2').replace("9.0.0", "1.0.0"), encoding="utf-8")
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.0.0", "run local/t %s main.js" % root])
    c.true("refused: a newer format too", any("newer Longshot (storage format 2)" in l for l in modrt.mod_lines(lines, "local/t")),
           "\n".join(lines))
    # a newer format's file whose shape this one does not know (its data a list): refused as newer, never put aside
    shaped = '{"format":3,"mod":"local/t","modVersion":"1.0.0","scope":"global","data":[1,2]}\n'
    g.write_text(shaped, encoding="utf-8")
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.0.0", "run local/t %s main.js" % root, "flush"])
    c.true("refused: a newer format is said before its shape is judged",
           any("newer Longshot (storage format 3)" in l for l in modrt.mod_lines(lines, "local/t")), "\n".join(lines))
    c.eq("refused: and its file is kept where it is", g.read_text(encoding="utf-8"), shaped)
    c.true("refused: not put aside as .bad", not Path(str(g) + ".bad").exists())
    g.write_text("{ not json", encoding="utf-8")
    lines = drive(exe, ["user %s" % user, "grant storage", "attach local/t 1.0.0", "run local/t %s main.js" % root, "flush"])
    c.true("broken: kept aside as .bad, with a warning", any("is not a storage file" in l and "kept aside as .bad" in l
                                                             for l in lines), "\n".join(lines))
    c.eq("broken: the .bad file is the old one", Path(str(g) + ".bad").read_text(encoding="utf-8"), "{ not json")
    c.eq("broken: and the scope starts empty", modrt.mod_lines(lines, "local/t")[:1], ["read"])


# ---- storage.save and the game's save moments ----

COUNTER = STORAGE + r"""
storage.save.loaded.on((e) => log.info("loaded " + e.slot));
game.update.on(() => {
  try {
    const n = storage.save.get("n") ?? 0;
    storage.save.set("n", n + 1);
    log.info("slot " + storage.save.slot() + " n " + (n + 1));
  } catch (e) { log.info(e.name); }
});
"""


def slot_n(user, slot):
    f = mod_file(user, "save", slot=slot)
    return json.loads(f.read_text(encoding="utf-8"))["data"].get("n") if f.exists() else None


def check_save(exe, tmp, c):
    user = tmp / "user"
    root = modrt.write_mod(tmp / "counter", COUNTER, {"permissions": ["state.read", "storage"]})
    start = ["user %s" % user, "state play field child 12", "grant state.read storage", "attach local/t 1.0.0",
             "run local/t %s main.js" % root]
    lines = drive(exe, start + [
        "frames 2",                          # n 1, 2: no slot yet (a new game)
        "note request -1", "frames 2",       # the request takes n = 2; n 3, 4
        "note written 0", "frames 1",        # n = 2 committed to slot 0; the play goes on: n 5
        "flush",
        "note read 0", "frames 1",           # back to the save: n 3
        "note read 1", "frames 1",           # another slot, empty: n 1
        "note written 1", "frames 1",        # saved with no request seen: the data now (n 1); n 2
        "note read 0", "frames 1",           # slot 0, from the disk: n 3
        "state title", "frames 1",           # the title screen: no playthrough: n 1
        "note created 2", "frames 1",        # a new game's first save made its slot: the data stays: n 2
        "note deleted 1", "flush"])
    c.eq("save: through the game's save moments (loaded before update when a slot's data became current)",
         modrt.mod_lines(lines, "local/t"), [
             "slot null n 1", "slot null n 2", "slot null n 3", "slot null n 4", "slot 0 n 5", "loaded 0", "slot 0 n 3",
             "loaded 1", "slot 1 n 1", "slot 1 n 2", "loaded 0", "slot 0 n 3", "loaded null", "slot null n 1",
             "slot null n 2"])
    c.eq("save: slot 0 holds what was there at the request", slot_n(user, 0), 2)
    c.true("save: a deleted slot's data goes", not mod_file(user, "save", slot=1).parent.exists())
    c.true("save: the game's own save folder is not touched", not (user / "save").exists())
    # a later run reads slot 0 from the disk; a slot made while another is loaded starts empty
    lines = drive(exe, start + ["frames 1", "note read 0", "frames 1", "note created 3", "frames 1"])
    c.eq("save: a restart, then the slot loaded; a new game in another slot", modrt.mod_lines(lines, "local/t"),
         ["slot null n 1", "loaded 0", "slot 0 n 3", "loaded null", "slot null n 1"])
    # the writer's queue: a write of a slot after a delete of its folder is not folded into a write before the delete (the
    # file is there after both); a read of a slot whose delete still waits sees it gone (peek_queue)
    lines = drive(exe, start + ["frames 2", "note written 5", "note deleted 5", "note written 5", "frames 1", "flush"])
    c.eq("save: a write after a delete of its folder stays after it", slot_n(user, 5), 2)
    lines = drive(exe, start + ["frames 2", "note written 6", "note deleted 6", "note read 6", "frames 1"])
    c.eq("save: a slot read while its delete waits is empty", [l for l in modrt.mod_lines(lines, "local/t") if l.startswith("slot 6")],
         ["slot 6 n 1"])
    # a staged save (#607): the slot's progress.sav closed whole, then the Commit that publishes it. The data of the request
    # is kept for that slot at the close: a slot read before the Commit (the game loading another, or this one) does not
    # lose it, and the Commit commits it, not the data then
    lines = drive(exe, start + ["frames 2", "note request -1", "frames 2", "note staged 8", "note read 9", "frames 1",
                                "note read 8", "frames 1", "note written 8", "frames 1", "flush"])
    c.eq("save: a staged save's slot read before its Commit: the Commit commits the request's data", slot_n(user, 8), 2)
    c.true("save: and the slot read in between keeps no file", not mod_file(user, "save", slot=9).exists(), "\n".join(lines))
    # a staged save that is no save any more (a later write of it failed, the work copy thrown away): what was kept goes, and
    # a later save of the slot commits its own data
    lines = drive(exe, start + ["frames 2", "note request -1", "frames 1", "note staged 10", "note unstaged 10", "frames 1",
                                "note written 10", "frames 1", "flush"])
    c.eq("save: a staged save undone is not committed later", slot_n(user, 10), 4)
    # a newer version's slot: refused, and never written over
    newer = '{"format":1,"mod":"local/t","modVersion":"2.0.0","scope":"save","slot":4,"dataVersion":0,"data":{"n":40}}\n'
    f4 = mod_file(user, "save", slot=4)
    f4.parent.mkdir(parents=True)
    f4.write_text(newer, encoding="utf-8")
    lines = drive(exe, start + ["frames 1", "note read 4", "frames 1", "note request -1", "note written 4", "frames 1",
                                "flush"])
    c.eq("save: a newer version's slot is NewerDataError", modrt.mod_lines(lines, "local/t"),
         ["slot null n 1", "loaded 4", "NewerDataError", "NewerDataError"])
    c.eq("save: and is not written over at a save", f4.read_text(encoding="utf-8"), newer)
    # saved to another slot, the newer data stays in slot 4, and slot 7 keeps no other playthrough's file
    f7 = mod_file(user, "save", slot=7)
    f7.parent.mkdir(parents=True)
    f7.write_text(newer.replace('"slot":4', '"slot":7').replace("2.0.0", "1.0.0"), encoding="utf-8")
    lines = drive(exe, start + ["frames 1", "note read 4", "frames 1", "note written 7", "frames 1", "flush"])
    c.eq("save: a newer version's data saved to another slot stays where it was", f4.read_text(encoding="utf-8"), newer)
    c.true("save: and the other slot's old file goes", not f7.exists(), "\n".join(lines))
    # a mod that keeps nothing in storage.save: a new game saved over a slot leaves no other playthrough's file there
    quiet = modrt.write_mod(tmp / "quiet", STORAGE + 'log.info("quiet");\n', {"permissions": ["state.read", "storage"]})
    f6 = mod_file(user, "save", slot=6)
    f6.parent.mkdir(parents=True)
    f6.write_text(newer.replace('"slot":4', '"slot":6').replace("2.0.0", "1.0.0"), encoding="utf-8")
    lines = drive(exe, ["user %s" % user, "state title", "grant state.read storage", "attach local/t 1.0.0",
                        "run local/t %s main.js" % quiet, "frames 1", "state play field child 12", "frames 1",
                        "note written 6", "frames 1", "flush"])
    c.true("save: an untouched storage.save saved over a slot removes that slot's old file", not f6.exists(),
           "\n".join(lines))


# ---- storage.save.flags: mod.json's saveFlags, kept in the save scope's entry of the empty key ----

FLAGS = STORAGE + r"""
const f = storage.save.flags, s = storage.save;
const t = (name, fn) => { try { log.info(name + " = " + JSON.stringify(fn())); } catch (e) { log.info(name + " ! " + e.name + ": " + e.message); } };
storage.save.loaded.on((e) => t("loaded " + e.slot, () => [f.get("metSaria"), f.get("kills"), f.get("lives")]));
let step = 0;
game.update.on(() => {
  step++;
  if (step === 1) {
    t("names", () => f.names());
    t("has", () => [f.has("kills"), f.has("nope"), f.has("")]);
    t("defaults", () => [f.get("metSaria"), f.get("kills"), f.get("lives")]);
    t("set", () => (f.set("metSaria", 1), f.set("kills", 12), [f.get("metSaria"), f.get("kills")]));
    t("switch 2", () => f.set("metSaria", 2));
    t("over max", () => f.set("kills", 1000));
    t("under min", () => f.set("lives", 0));
    t("unknown get", () => f.get("nope"));
    t("unknown set", () => f.set("nope", 1));
    t("keys", () => (s.set("a", 1), s.keys()));
    t("empty key", () => s.get(""));
    t("unbound", () => { const { get } = f; return get("kills"); });
  }
  if (step === 2) t("kept", () => [f.get("metSaria"), f.get("kills"), s.usedBytes()]);
  if (step === 3) t("after", () => (f.set("kills", 99), f.get("kills")));
});
"""


def check_flags(exe, tmp, c):
    user = tmp / "user"
    mods = tmp / "mods"
    root = modrt.write_mod(mods / "local" / "t", FLAGS, {"permissions": ["state.read", "storage"], "saveFlags": [
        {"id": "metSaria", "kind": "switch"}, {"id": "kills", "kind": "counter", "max": 999},
        {"id": "lives", "kind": "counter", "min": 1, "max": 9, "default": 3}]})
    base = ["user %s" % user, "state play field child 12", "found %s local/t 0" % root,
            "listed local/t 1 - [\"state.read\",\"storage\"]", "resolve %s" % (tmp / "modcache"), "start"]
    lines = drive(exe, base + ["frames 2", "note request -1", "note written 0", "frames 1", "flush"])
    game_lines = modrt.mod_lines(lines, "local/t")
    got = dict(l.split(" = ", 1) if " = " in l else l.split(" ! ", 1) for l in game_lines)
    c.eq("flags: names in mod.json's order", got.get("names"), '["metSaria","kills","lives"]')
    c.eq("flags: has", got.get("has"), "[true,false,false]")
    c.eq("flags: a flag never set reads its default", got.get("defaults"), "[0,0,3]")
    c.eq("flags: set, then get in the same frame", got.get("set"), "[1,12]")
    for name in ("switch 2", "over max", "under min"):
        v = got.get(name, "")
        c.true("flags: %s refused with ArgumentError" % name, v.startswith("ArgumentError: ") and "refused" in v, v)
    for name in ("unknown get", "unknown set"):
        v = got.get(name, "")
        c.true("flags: %s is UnknownNameError" % name, v.startswith("UnknownNameError: ") and "saveFlags" in v, v)
    c.eq("flags: keys() never lists the flags' entry", got.get("keys"), '["a"]')
    v = got.get("empty key", "")
    c.true("flags: get(\"\") is still refused for a mod", v.startswith("ArgumentError: "), v)
    c.eq("flags: a function taken off the namespace", got.get("unbound"), "12")
    c.eq("flags: counted in usedBytes", got.get("kept"), "[1,12,%d]" % (len('{"kills":12,"metSaria":1}') + 1 + 1))
    f0 = mod_file(user, "save", slot=0)
    doc = json.loads(f0.read_text(encoding="utf-8")) if f0.exists() else {}
    c.eq("flags: the slot's file holds them under the empty key, ids in byte order", doc.get("data"),
         {"": {"kills": 12, "metSaria": 1}, "a": 1})
    c.true("flags: in byte order in the file", '"":{"kills":12,"metSaria":1}' in f0.read_text(encoding="utf-8")
           if f0.exists() else False)
    # a restart: slot 0 read from the disk gives them back; the title screen has none (defaults again)
    lines = drive(exe, base + ["frames 1", "note read 0", "frames 1", "state title", "frames 1"])
    got = [l for l in modrt.mod_lines(lines, "local/t") if l.startswith("loaded")]
    game_lines += got
    c.eq("flags: back with the slot's data, and none on the title screen", got,
         ["loaded 0 = [1,12,3]", "loaded null = [0,0,3]"])
    # a newer version's slot refuses them as it refuses the scope
    f4 = mod_file(user, "save", slot=4)
    f4.parent.mkdir(parents=True, exist_ok=True)
    f4.write_text('{"format":1,"mod":"local/t","modVersion":"2.0.0","scope":"save","slot":4,"dataVersion":0,'
                  '"data":{"":{"kills":5}}}\n', encoding="utf-8")
    lines = drive(exe, base + ["frames 1", "note read 4", "frames 1"])
    got = [l for l in modrt.mod_lines(lines, "local/t") if l.startswith("loaded")]
    c.true("flags: a newer version's slot is NewerDataError", got and got[0].startswith("loaded 4 ! NewerDataError"),
           "\n".join(got))
    # the fake game's twin (lib/storage.js) through the same steps: the same values, the same errors by name
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the fake game's save flags are not compared")
        return
    r = subprocess.run([node, "--experimental-vm-modules", "--disable-warning=ExperimentalWarning",
                        str(ROOT / "tests/modstore_flags_fake.mjs"), str(ROOT), str(root)], capture_output=True, text=True,
                       encoding="utf-8", timeout=300)
    out = r.stdout.splitlines()
    for line in out:
        if line.startswith("FAIL "):
            c.failures.append("flags (fake game): " + line[5:])
    if r.returncode and not any(l.startswith("FAIL ") for l in out):
        c.failures.append("flags (fake game): exited %d: %s" % (r.returncode, r.stderr[-2000:]))
        return

    def shape(lines):   # (a value as it is; an error by its name alone: the two say it in their own words)
        d = {}
        for l in lines:
            k, sep, v = l.partition(" = ")
            if not sep:
                k, _, v = l.partition(" ! ")
                v = "! " + v.split(":", 1)[0]
            d[k] = v
        return d
    fake = shape([l[4:] for l in out if l.startswith("log ")])
    host = shape(game_lines)
    for k in ("names", "has", "defaults", "set", "switch 2", "over max", "under min", "unknown get", "unknown set", "keys",
              "empty key", "unbound", "kept", "after", "loaded 0", "loaded null"):
        c.eq("flags: the fake game's %s is the game's" % k, fake.get(k), host.get(k))
    stored = next((l[7:] for l in out if l.startswith("stored ")), None)
    c.eq("flags: the fake game's slot 0 holds the same", json.loads(stored) if stored else None, {"kills": 12, "metSaria": 1})


# ---- the example, through the loader, as its fake-game tests run it ----

def check_example(exe, tmp, c):
    user = tmp / "user"
    mods = tmp / "mods"
    if not modrt.TS_LIB.is_file():   # (save-tally is TypeScript, src/ as it ships: the game compiles it)
        print("note: save-tally not run: it is TypeScript, and no %s (python -I scripts/longshot_ts.py build)"
              % modrt.TS_LIB.relative_to(ROOT))
        return
    shutil.copytree(EXAMPLE, mods / "local" / "save-tally", ignore=shutil.ignore_patterns("node_modules", "test"))
    mid = "local/save-tally"
    first, second = "example.first-goal", "example.second-goal"
    base = ["user %s" % user, "state play test-room child 12", "flag %s 1" % first,
            "found %s local/save-tally 0" % (mods / "local" / "save-tally"),
            "listed %s 1 - [\"state.read\",\"storage\"]" % mid, "resolve %s" % (tmp / "modcache"), "start"]
    lines = drive(exe, base + ["frames 2", "note request -1", "note written 0", "frames 1", "flush"])
    c.eq("save-tally: a goal done, logged once", modrt.mod_lines(lines, mid),
         ["save-tally: %s done at frame 1 (first done 1 time(s) on this PC)" % first])
    f0 = mod_file(user, "save", mod="local~save-tally.json", slot=0)
    doc = json.loads(f0.read_text(encoding="utf-8")) if f0.exists() else {}
    c.eq("save-tally: the save holds firstDone, data version 2, mod version 0.2.0",
         (doc.get("data"), doc.get("dataVersion"), doc.get("modVersion")), ({"firstDone": {first: 1}}, 2, "0.2.0"))
    g = mod_file(user, "global", mod="local~save-tally.json")
    c.eq("save-tally: the global count", json.loads(g.read_text(encoding="utf-8"))["data"] if g.exists() else None,
         {"times": {first: 1}})
    # a restart: the global count survives; slot 0 already has the goal; slot 1 does not
    lines = drive(exe, base + ["flag %s 0" % second, "frames 1", "note read 0", "frames 1", "note read 1", "frames 1"])
    c.eq("save-tally: after a restart", modrt.mod_lines(lines, mid), [
        "save-tally: %s done at frame 1 (first done 2 time(s) on this PC)" % first,
        "save-tally: %s done at frame 3 (first done 3 time(s) on this PC)" % first])
    # a 0.1.0 save is migrated; the profile's announce: false keeps it quiet
    f5 = mod_file(user, "save", mod="local~save-tally.json", slot=5)
    f5.parent.mkdir(parents=True)
    f5.write_text('{"format":1,"mod":"local/save-tally","modVersion":"0.1.0","scope":"save","slot":5,"dataVersion":1,'
                  '"data":{"done":["%s"]}}\n' % second, encoding="utf-8")
    p = mod_file(user, "profile", mod="local~save-tally.json")
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text('{"format":1,"mod":"local/save-tally","modVersion":"0.2.0","scope":"profile","profile":"default",'
                 '"dataVersion":0,"data":{"announce":false}}\n', encoding="utf-8")
    lines = drive(exe, base + ["flag %s 1" % second, "frames 1", "note read 5", "frames 1", "note request -1",
                               "note written 5", "frames 1", "flush"])
    c.eq("save-tally: quiet with announce false", modrt.mod_lines(lines, mid), [])
    doc = json.loads(f5.read_text(encoding="utf-8"))
    c.eq("save-tally: the 0.1.0 save migrated", (doc["data"], doc["dataVersion"]), ({"firstDone": {second: 0, first: 2}}, 2))
    lines = drive(exe, ["user %s" % user, "found %s local/save-tally 0" % (mods / "local" / "save-tally"),
                        "listed %s 1 - [\"state.read\"]" % mid, "resolve %s" % (tmp / "modcache"), "start"])
    c.true("save-tally: waits for the storage grant", any("waits for the player to grant: storage" in l for l in lines),
           "\n".join(lines))


# ---- a native mod's storage (LSN 1.1, host/modapi/native.c over modstore_mod_get and modstore_mod_put) ----

NATIVE_READ = STORAGE + r"""
log.info("script sees " + JSON.stringify(storage.global.get("a")) + " and " + JSON.stringify(storage.profile.get("p")));
storage.global.set("fromScript", [true]);
"""


def check_native(exe, tmp, c):
    # (modrt_test's commands are split at spaces: no value here holds one)
    user = tmp / "user"
    root = modrt.write_mod(tmp / "n", NATIVE_READ, {"permissions": ["storage"]})
    lines = drive(exe, ["user %s" % user, "attach local/t 1.4.0", 'nset local/t 0 a {"x":[1,"two"],"y":null}',
                        'nset local/t 1 p "per-profile"', "nget local/t 0 a", "nget local/t 0 none", "nget local/t 2 s",
                        "grant storage", "run local/t %s main.js" % root, "nget local/t 0 fromScript",
                        "nset local/t 0 gone 1", "nset local/t 0 gone -", "nget local/t 0 gone", "nset local/t 3 a 1",
                        "nset local/t 0 %s 1" % ("k" * 257), "nget local/t 0 %s" % ("k" * 256), "flush"])
    c.eq("native storage: set answers 1", [l for l in lines if l.startswith("nset")][:2], ["nset 1", "nset 1"])
    c.true("native storage: get gives the JSON text back", 'nget 1 {"x":[1,"two"],"y":null}' in lines, "\n".join(lines))
    c.true("native storage: a key with no value", lines.count("nget 0 -") >= 2, "\n".join(lines))
    c.true("native storage: the script reads what native code wrote (one store)",
           'script sees {"x":[1,"two"],"y":null} and "per-profile"' in modrt.mod_lines(lines, "local/t"), "\n".join(lines))
    c.true("native storage: native code reads what the script wrote", "nget 1 [true]" in lines, "\n".join(lines))
    c.eq("native storage: null takes the key out; a scope out of range and a key of 257 bytes are refused",
         [l for l in lines if l.startswith("nset")][2:], ["nset 1", "nset 1", "nset 0", "nset 0"])
    g = mod_file(user, "global")
    doc = json.loads(g.read_text(encoding="utf-8")) if g.exists() else {}
    c.eq("native storage: written with the mod's version, in the script's file",
         (doc.get("modVersion"), doc.get("data")), ("1.4.0", {"a": {"x": [1, "two"], "y": None}, "fromScript": [True]}))
    p = mod_file(user, "profile")
    c.eq("native storage: the profile scope", json.loads(p.read_text(encoding="utf-8")).get("data") if p.exists() else None,
         {"p": "per-profile"})
    # the quota: storage.save's 4 MB, in values of 3,000 bytes (one command line each), refused with nothing changed
    big = '"%s"' % ("v" * 2998)
    cmds = ["user %s" % (tmp / "user2"), "attach local/q 1.0.0"] + ["nset local/q 2 k%d %s" % (i, big) for i in range(1400)]
    got = [l for l in drive(exe, cmds) if l.startswith("nset")]
    refused = got.index("nset 0") if "nset 0" in got else -1
    c.true("native storage: the save scope's quota refuses a value past 4 MB", 1300 < refused < 1400 and
           all(l == "nset 0" for l in got[refused:]), "first refused at %d" % refused)
    # a newer version's data: refused both ways (-1), and never written over
    g2 = mod_file(tmp / "user3", "global", mod="local~old.json")
    g2.parent.mkdir(parents=True)
    newer = '{"format":1,"mod":"local/old","modVersion":"9.0.0","scope":"global","dataVersion":0,"data":{"a":1}}\n'
    g2.write_text(newer, encoding="utf-8")
    got = drive(exe, ["user %s" % (tmp / "user3"), "attach local/old 1.0.0", "nget local/old 0 a", "nset local/old 0 a 2",
                      "flush"])
    c.eq("native storage: a newer version's scope is refused", [l for l in got if l.startswith("n")], ["nget -1 -", "nset -1"])
    c.eq("native storage: and kept as it was", g2.read_text(encoding="utf-8"), newer)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    c = modrt.Checks()
    check_limits(c)
    if os.name == "nt" or not shutil.which(a.cc):
        print("no %s (or Windows): only the limits were checked; the runtime's storage checks were not run" % a.cc)
    else:
        with tempfile.TemporaryDirectory(prefix="longshot-modstore-") as t:
            tmp = Path(t)
            exe = modrt.build(a.cc, tmp)
            for check in (check_values, check_quota, check_files, check_refused, check_save, check_flags, check_example,
                          check_native):
                sub = tmp / check.__name__
                sub.mkdir()
                try:
                    check(exe, sub, c)
                except Exception as e:   # (one check's crash is its failure, not the end of the others)
                    c.failures.append("%s: %r" % (check.__name__, e))
    for f in c.failures:
        print("FAIL:", f)
    if c.failures:
        return 1
    print("storage: values, quotas, files, refusals, the save moments, the example and native code's storage pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
