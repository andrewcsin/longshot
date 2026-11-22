"""Game-free: new flags in the game's flag list (Modding API spec 6.1.1, "Flag list"): the typed patch kind "flags"
(host/mod_patch.c), the content stage's content.flag (host/mod_content.c) and the fake game's twin (assets/modding/packages/
mod-tools/lib/fake-content.js, lib/fake-game.js). On a GameDataList-shaped file made up here (no game data: made-up names,
counts and sizes), checks:

- the hash: a flag is named by the MurmurHash3 x86 32 (seed 0) of its name, worked out here; the C patch's entries carry it
  and the fake game's flagHash gives it ("PlayerStatus.Life" is 0x31ab5580, as host/game/flags.h says);
- a flags patch: an entry of each kind (bool, int, float, uint, enum, string) put at the end of its list (Bool, Int,
  Float, UInt, Enum, String64), the game's entries before it untouched and in their order (the game's tables index an
  entry by its place in the list); its Hash a uint, ResetTypeValue and SaveFileIndex ints, SaveFileIndex -1, the default
  of its kind; an enum's RawValues, Values (each name's hash, uint64) and DefaultValue (the default's hash); a list the
  file lacks made; a big-endian file stays big-endian;
- the layout: the save files' SaveDataOffsetPos and SaveDataSize are not changed (nothing is saved), and AllDataSaveOffset
  stays 0x20 + 8 x (the entries other than Bool64bitKey, Struct and BoolExp, + 34), the rule the game's own file follows,
  with AllDataSaveSize grown by as much (a string's 64 bytes beside it);
- refusals: a name whose hash a list has (its own kind's or another's) does not apply, nor does an op on a file that is
  not a flag list; set, remove and a "save" key are refused when the patch is read; two mods adding one name differently
  conflict, alike they do not;
- the content stage: content.flag's names are <word>.<id>, its patches/flags.json, applied to the made-up file, adds them
  with the hashes of those names (the vectors, tests/mod_vectors/content.json, hold the C and fake stages to one output);
- the fake game: a mod's content module declares flags, and its entry reads a bool, an int, a uint and an enum flag (its
  value's hash) with game.flags.get, writes the switch with set and hears it in flagChanged; a float and a string flag
  are not game.flags' (as the game's reader reads neither);
- the sources: the schema's content.flag, the host's lsapi_impl_content_flag, the fake service, the content stage's flag
  list found in GameData/.

python -I -B tests/test_mod_gameflags.py [--cc gcc]
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_patch as mp  # noqa: E402  (its made-up BYML, its reader, and its harness of host/mod_patch.c)
import test_mod_content as mc  # noqa: E402  (its harness of host/mod_content.c)

TARGET = "GameData/GameDataList.Product.1.byml.zs"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_gameflags: FAIL: " + what)


def murmur(name):
    """MurmurHash3 x86 32, seed 0, of the name's UTF-8, worked out on its own"""
    b, h, M = name.encode(), 0, 0xFFFFFFFF
    rot = lambda x, r: ((x << r) | (x >> (32 - r))) & M  # noqa: E731
    for i in range(0, len(b) // 4 * 4, 4):
        k = rot(int.from_bytes(b[i:i + 4], "little") * 0xCC9E2D51 & M, 15) * 0x1B873593 & M
        h = (rot(h ^ k, 13) * 5 + 0xE6546B64) & M
    tail = b[len(b) // 4 * 4:]
    if tail:
        h ^= rot(int.from_bytes(tail, "little") * 0xCC9E2D51 & M, 15) * 0x1B873593 & M
    h ^= len(b)
    h = (h ^ (h >> 16)) * 0x85EBCA6B & M
    h = (h ^ (h >> 13)) * 0xC2B2AE35 & M
    return h ^ (h >> 16)


# ---- the made-up flag list: the game's shape (Data's lists of entries, MetaData's layout), none of its names or numbers
PAIRED = ("Bool", "BoolArray", "Int", "Float", "UInt", "Enum", "String64")   # (kinds with an 8-byte pair each)


def entry(name, default, save=0, reset=8):
    return {"Hash": mp.U(murmur(name)), "DefaultValue": default, "ResetTypeValue": mp.I(reset), "SaveFileIndex": mp.I(save)}


def all_offset(data):
    n = sum(len(v) for k, v in data.items() if k not in ("Bool64bitKey", "Struct", "BoolExp"))
    return 0x20 + 8 * (n + 34)


def saved_offset(data, sfi):
    n = sum(1 for k, v in data.items() if k not in ("Bool64bitKey", "Struct", "BoolExp")
            for e in v if e["SaveFileIndex"] == mp.I(sfi))
    return 0x20 + 8 * (n + 34)


def game_list():
    data = {
        "Bool": [entry("Test.Door", False), entry("Test.Lamp", True, save=-1), entry("Test.Gate", False, save=1)],
        "BoolArray": [{**entry("Test.Row", None), "DefaultValue": [False, False]}],
        "Int": [entry("Test.Count", mp.I(3))],
        "Float": [entry("Test.Speed", mp.F(0.5), save=-1)],
        "Enum": [{**entry("Test.Mode", mp.U(murmur("On"))), "RawValues": ["On", "Off"], "Values": [mp.U64(murmur("On")), mp.U64(murmur("Off"))]}],
        "String64": [entry("Test.Name", "")],
        "Bool64bitKey": [{"Hash": mp.U64(0x0000123400005678), "ResetTypeValue": mp.I(24), "SaveFileIndex": mp.I(0)}],
        "Struct": [{"Hash": mp.U(murmur("Test.Group")), "DefaultValue": [], "ResetTypeValue": mp.I(0), "SaveFileIndex": mp.I(-1)}],
    }
    meta = {"FormatVersion": mp.I(1), "SaveDirectory": ["slot_%02d/progress.sav", "option.sav"],
            "SaveDataOffsetPos": [mp.I(saved_offset(data, 0)), mp.I(saved_offset(data, 1))],
            "SaveDataSize": [mp.I(saved_offset(data, 0) + 64 + 1000), mp.I(saved_offset(data, 1))],
            "SaveTypeHash": [mp.U(1), mp.U(2)],
            "AllDataSaveOffset": mp.I(all_offset(data)), "AllDataSaveSize": mp.I(all_offset(data) + 64 + 2000)}
    return {"Data": data, "MetaData": meta}


def flags_patch(*ops):
    return {"target": TARGET, "flags": list(ops)}


def add(name, kind, **more):
    return {"op": "add", "name": name, "kind": kind, **more}


def patch_checks(ph):
    src = game_list()
    doc = mp.byml(src, be=True)
    r = ph.run(doc, (0, flags_patch(
        add("Mod.Switch", "bool"), add("Mod.On", "bool", default=True, reset=9),
        add("Mod.Count", "int", default=-7), add("Mod.Speed", "float", default=2.5),
        add("Mod.Big", "uint", default=4000000000), add("Mod.Mood", "enum", values=["Calm", "Angry"], default="Angry"),
        add("Mod.Note", "string", default="hello"), add("Mod.First", "enum", values=["Only"]),
        add("Test.Door", "bool"), add("Test.Row", "int"))))
    check("refused" not in r, "the patch is refused: %r" % r)
    check(r["raw"][:2] == b"BY", "a big-endian flag list is written little-endian")
    got, data = r["doc"], r["doc"]["Data"]
    for k, v in src["Data"].items():   # (the game's entries untouched, in their order: added after them)
        check(data[k][:len(v)] == v, "%s: the game's entries changed or moved: %r" % (k, data[k][:len(v)]))
    def new(k, i=-1):
        return data[k][i]
    want = lambda name, default, reset=0: {"Hash": mp.U(murmur(name)), "DefaultValue": default,  # noqa: E731
                                           "ResetTypeValue": mp.I(reset), "SaveFileIndex": mp.I(-1)}
    check(data["Bool"][3:] == [want("Mod.Switch", False), want("Mod.On", True, 9)], "bool entries: %r" % data["Bool"][3:])
    check(new("Int") == want("Mod.Count", mp.I(-7)), "an int entry: %r" % new("Int"))
    check(new("Float") == want("Mod.Speed", mp.F(2.5)), "a float entry: %r" % new("Float"))
    check(new("UInt") == want("Mod.Big", mp.U(4000000000)) and len(data["UInt"]) == 1, "a uint entry, its list made: %r" % data.get("UInt"))
    check(new("String64") == want("Mod.Note", "hello"), "a string entry: %r" % new("String64"))
    mood = {**want("Mod.Mood", mp.U(murmur("Angry"))), "RawValues": ["Calm", "Angry"],
            "Values": [mp.U64(murmur("Calm")), mp.U64(murmur("Angry"))]}
    check(new("Enum", 1) == mood, "an enum entry: %r" % new("Enum", 1))
    check(new("Enum")["DefaultValue"] == mp.U(murmur("Only")), "an enum's default is its first value: %r" % new("Enum"))
    check(r["applied"] == 8 and [(f[1], "has a flag" in f[2], "another kind" in f[2]) for f in r["failed"]] == [(8, True, False), (9, True, True)],
          "a name a list has, of its kind and of another, does not apply: %r" % r["failed"])
    # the layout: nothing saved moves; the all-data layout grows by the new entries' pairs (a string's text beside it)
    meta, was = got["MetaData"], src["MetaData"]
    check(meta["SaveDataOffsetPos"] == was["SaveDataOffsetPos"] and meta["SaveDataSize"] == was["SaveDataSize"],
          "the save files' layout changed: %r" % meta)
    check(meta["SaveDataOffsetPos"] == [mp.I(saved_offset(data, 0)), mp.I(saved_offset(data, 1))],
          "the saves' offsets are no longer the rule's of the patched list")
    check(meta["AllDataSaveOffset"] == mp.I(all_offset(data)) == mp.I(was["AllDataSaveOffset"].value + 8 * 8),
          "AllDataSaveOffset is not the rule's: %r" % meta["AllDataSaveOffset"])
    check(meta["AllDataSaveSize"] == mp.I(was["AllDataSaveSize"].value + 8 * 8 + 64), "AllDataSaveSize: %r" % meta["AllDataSaveSize"])
    check(meta["SaveTypeHash"] == was["SaveTypeHash"] and meta["SaveDirectory"] == was["SaveDirectory"], "MetaData's other keys changed")
    # not a flag list: the op does not apply; refusals when read
    r = ph.run(mp.byml({"Actors": []}), (0, flags_patch(add("Mod.X", "bool"))))
    check(r["applied"] == 0 and "not a flag list" in r["failed"][0][2], "a flags op on another file: %r" % r)
    for bad, why in [({"op": "set", "name": "Mod.X", "kind": "bool"}, "only added"),
                     ({"op": "remove", "name": "Mod.X"}, "only added"),
                     (add("Mod.X", "bool", save=0), "not one of op, name, kind"),
                     (add("Mod.X", "vector3"), "without \"kind\""),
                     (add("", "bool"), "without \"name\""),
                     (add("Mod.X", "int", default=True), "whole number of 32 bits"),
                     (add("Mod.X", "string", default="x" * 64), "at most 63 bytes"),
                     (add("Mod.X", "enum", values=[]), "a list of 1 to 512"),
                     (add("Mod.X", "enum", values=["A"], default="B"), "one of its")]:
        got = ph.parse(json.dumps(flags_patch(bad)))
        check(got.startswith("refused") and why in got, "%r: %s" % (bad, got))
    check(ph.parse(json.dumps({"target": TARGET, "flags": [add("Mod.X", "bool")], "rows": []})).startswith("refused"),
          "flags and another kind of ops in one file")
    # conflicts: by name
    r = ph.run(doc, (0, flags_patch(add("Mod.Both", "bool"))), (1, flags_patch(add("Mod.Both", "int"))))
    check(r["conflicts"] == [("Mod.Both", 0, 1)] and r["applied"] == 1, "two mods adding one name differently: %r" % r["conflicts"])
    r = ph.run(doc, (0, flags_patch(add("Mod.Both", "bool"))), (1, flags_patch(add("Mod.Both", "bool"))))
    check(r["conflicts"] == [] and r["applied"] == 1 and len(r["failed"]) == 1, "two mods adding one name alike: %r" % r)
    print("ok: flags: each kind added at its list's end, the game's entries kept in place, the layout's sizes the rule's, "
          "hashes there already refused, conflicts by name")


def stage_checks(h, ph):
    mod = "local/flag-test"
    case = {"name": "flags", "mod": mod, "game": {"mals": [], "tables": {}, "flags": TARGET},
            "decls": [{"kind": "flag", "def": {"id": "Opened", "kind": "bool"}},
                      {"kind": "flag", "def": {"id": "Tries", "kind": "int", "default": 2}},
                      {"kind": "item", "def": {"id": "Opened", "from": "Obj_Rupee_Blue"}}]}
    results, outputs = mc.c_case(h, case)
    word = "M%08x" % mc.fnv32(mod)
    check([r.get("result") for r in results] == [word + ".Opened", word + ".Tries", "Obj_%s_Opened" % word],
          "content.flag's names (a flag's id is its own beside an item's): %r" % results)
    patch = outputs["patches/flags.json"]
    check(patch["target"] == TARGET and [o["name"] for o in patch["flags"]] == [word + ".Opened", word + ".Tries"], "patches/flags.json: %r" % patch)
    r = ph.run(mp.byml(game_list()), (0, patch))
    names = [word + ".Opened", word + ".Tries"]
    check(r["doc"]["Data"]["Bool"][-1]["Hash"] == mp.U(murmur(names[0])) and r["doc"]["Data"]["Int"][-1]["Hash"] == mp.U(murmur(names[1]))
          and r["doc"]["Data"]["Int"][-1]["DefaultValue"] == mp.I(2), "the stage's patch applied: %r" % r["doc"]["Data"])
    print("ok: content.flag: <word>.<id> names, its patches/flags.json adds them with their names' hashes")


MAIN_JS = r'''import { flags, flagChanged, update } from "longshot/game";
import log from "longshot/log";
const W = "%s";
let frame = 0;
flagChanged.on((e) => log.info(`changed ${e.flag} ${e.previous} -> ${e.value}`), { flag: W + ".Opened" });
update.on(() => {
  frame++;
  if (frame === 1)
    for (const id of ["Opened", "Tries", "Big", "Mood", "Speed", "Note"])
      log.info(`has ${id} ${flags.has(W + "." + id)}${flags.has(W + "." + id) ? " " + flags.get(W + "." + id) : ""}`);
  // (set at frame 2, not 1: flagChanged's first read of a watched flag, at the end of frame 1, is its baseline and tells
  // nothing, for a game flag as for a mod's; a write of frame 1 is made before that read)
  if (frame === 2)
    log.info(`set ${flags.set(W + ".Opened", 1)}`);
  if (frame === 3)
    log.info(`now ${flags.get(W + ".Opened")}`);
});
'''
CONTENT_JS = r'''import { flag } from "longshot/content";
import log from "longshot/log";
log.info("declared " + [
  flag({ id: "Opened", kind: "bool" }), flag({ id: "Tries", kind: "int", default: -2 }),
  flag({ id: "Big", kind: "uint", default: 7 }), flag({ id: "Mood", kind: "enum", values: ["Calm", "Angry"], default: "Angry" }),
  flag({ id: "Speed", kind: "float", default: 1.5 }), flag({ id: "Note", kind: "string", default: "hi" })].join(" "));
'''


def fake_checks(tmp):
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the fake game's flags were not checked")
        return
    mod = "local/flag-test"
    word = "M%08x" % mc.fnv32(mod)
    d = tmp / "mod"
    d.mkdir()
    (d / "mod.json").write_text(json.dumps({
        "id": mod, "name": "Flag Test", "version": "0.1.0", "license": "MIT", "api": "0.1", "runtime": "js",
        "content": "content.js", "entry": "main.js", "game": {"builds": ["*"]}, "multiplayer": "all",
        "permissions": ["content.add", "state.read", "state.write"]}), encoding="utf-8")
    (d / "content.js").write_text(CONTENT_JS, encoding="utf-8")
    (d / "main.js").write_text(MAIN_JS % word, encoding="utf-8")
    names = ["PlayerStatus.Life", "", "a", "ab", "abc", "abcd", "abcde", "Flag.ü", word + ".Opened"]
    # (the fake game's SourceTextModule needs --experimental-vm-modules, as bin/longshot-mod.js passes it)
    r = subprocess.run([node, "--experimental-vm-modules", "--disable-warning=ExperimentalWarning",
                        str(ROOT / "tests/mod_gameflags_fake.mjs"), str(ROOT), str(d), *names], capture_output=True,
                       text=True, encoding="utf-8", timeout=120)
    check(r.returncode == 0, "the fake game's run failed:\n%s%s" % (r.stdout, r.stderr))
    lines = r.stdout.splitlines()
    hashes = dict(json.loads(ln[5:]) for ln in lines if ln.startswith("hash "))
    check(murmur("PlayerStatus.Life") == 0x31AB5580, "the worked-out hash of PlayerStatus.Life is not host/game/flags.h's")
    for n in names:
        check(hashes.get(n) == murmur(n), "the fake game's flagHash(%r) is %r, not %d" % (n, hashes.get(n), murmur(n)))
    logs = [ln[4:] for ln in lines if ln.startswith("log ")]
    flags = {ln.split(" ")[1]: ln.split(" ")[2:] for ln in lines if ln.startswith("flag ")}
    W = word
    check(flags == {W + ".Opened": ["bool", "1"], W + ".Tries": ["int", "-2"], W + ".Big": ["uint", "7"],
                    W + ".Mood": ["enum", str(murmur("Angry"))], W + ".Speed": ["none", "none"], W + ".Note": ["none", "none"]},
          "the fake game's flags: %r\n%s" % (flags, r.stdout))
    # (a float and a string flag are in the game's list for its own code and data, but not game.flags': the host's reader,
    # host/modapi/services_game.c flag_value, reads Bool, Int, Enum and UInt only, so has() is false for them, by design)
    for want in ["has Opened true 0", "has Tries true -2", "has Big true 7", "has Mood true %d" % murmur("Angry"),
                 "has Speed false", "has Note false", "set true", "now 1", "changed %s.Opened 0 -> 1" % W]:
        check(any(want in ln for ln in logs), "the mod's log has no %r:\n%s" % (want, "\n".join(logs)))
    print("ok: the fake game: flagHash is MurmurHash3; a mod's flags are the game's from the start, read, written and heard "
          "through game.flags as the game's own (bool, int, uint, enum), float and string not")


def source_checks():
    toml = (ROOT / "modapi/schema/content.toml").read_text(encoding="utf-8")
    check('name = "flag"' in toml and "ContentFlag" in toml and "not saved" in toml.replace("**", ""),
          "content.toml: no content.flag, its type or its \"not saved\"")
    check("lsapi_impl_content_flag" in (ROOT / "host/modapi/content.c").read_text(encoding="utf-8"), "content.c: no content.flag")
    check('"content.flag"' in (ROOT / "assets/modding/packages/mod-tools/lib/services.js").read_text(encoding="utf-8"), "services.js: no content.flag")
    # (the content stage is the host's own: every content.* feature is there on every build, has() true for it. content.flag
    #  was missing from services.c's list, so a game said "no content.flag" and every content module using it failed)
    svc = (ROOT / "host/modapi/services.c").read_text(encoding="utf-8")
    api = (ROOT / "host/modapi/longshot_api.h").read_text(encoding="utf-8")
    import re as _re
    for f in sorted(set(_re.findall(r"\b(LSAPI_FEATURE_CONTENT(?:_[A-Z_]+)?),", api))):
        check("case %s:" % f in svc, "services.c: %s is not among the host's own features (has() false in the game)" % f)
    c = (ROOT / "host/modapi/content.c").read_text(encoding="utf-8")
    check('"GameDataList.Product."' in c and "/GameData/*" in c, "content.c: the flag list is not found in the game's GameData/")
    p = (ROOT / "host/mod_patch.c").read_text(encoding="utf-8")
    check("scalar(BYML_INT, (uint32_t)-1)" in p, "mod_patch.c: a flag is not added with SaveFileIndex -1 (saved flags are not built)")
    print("ok: the sources: content.flag in the schema, the host and the fake game; the flag list found; never saved")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="gcc")
    a = ap.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        ph = mp.Harness(a.cc, tmp)
        patch_checks(ph)
        stage_checks(mc.Harness(a.cc, tmp), ph)
        fake_checks(tmp)
    print("PASS: test_mod_gameflags")


if __name__ == "__main__":
    main()
