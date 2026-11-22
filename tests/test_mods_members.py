"""Game-free: pack members by their path (host/romfs_merge.c, host/restbl.c restbl_sarc_put; Modding API spec 6.1's
"archives: an override of a member path, applied to every pack that carries the member"). A mod's
romfs/<archive>.zs/<member path> is that member's new bytes, put into that archive and into every pack of the game's that
carries a member of that path. On made-up archives (no game data), checks:

- restbl_sarc_put alone: a member replaced keeps its place's alignment and hash, a new one is added with its name's hash
  and its extension's alignment, one the same as the archive's changes nothing, a name the archive holds twice and a new
  name that is not plain ASCII are left out, "replace only" adds nothing, and an archive that cannot be read is refused;
- host/mods.c as it is, over a game folder with three packs, two carrying one member path: two mods each put that member
  in through another pack's folder: the mod lower in the list wins it in every pack that carries it, the other is said to
  be taken (log, Mods tab); a member new to one pack goes into that pack alone; a pack that does not carry it is not
  touched; the made packs are served from modcache/files and the size table has their grown members' entries;
- a mod lower in the list serving the whole pack with its own change of the member wins over the member file above it;
- a second start with the same files makes nothing and reads no pack (the record of carriers and of the made files);
- a member file whose archive is nowhere goes nowhere, and says so;
- another switch makes the packs again, and the files made for the start before stay (the cache is under its cap); a start
  with no member file looks into no pack and writes nothing of this.

python -I -B tests/test_mods_members.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mods_archives as arch  # noqa: E402  (its made-up archives and its build of host/mods.c over folders)

WINDOWS = os.name == "nt"
D = "Component/Test/"
A, B, C, W = "Pack/Actor/Made_Up_A.pack.zs", "Pack/Actor/Made_Up_B.pack.zs", "Pack/Actor/Made_Up_C.pack.zs", "Pack/Actor/Made_Up_W.pack.zs"
SHARED = D + "Shared.game__component__Test.bgyml"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_members: FAIL: " + what)


# ---- restbl_sarc_put alone
ALONE_MAIN = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "restbl.h"
static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
int main(int argc, char **argv) {   /* base out [r|o]name=file ...: the result, each put's status */
    if (argc < 3) return 2;
    size_t bn = 0;
    uint8_t *base = load(argv[1], &bn);
    RestblPut puts[16];
    int n = 0;
    for (int i = 3; i < argc && n < 16; i++, n++) {
        char *eq = strchr(argv[i], '=');
        *eq = 0;
        size_t len = 0;
        uint8_t *d = load(eq + 1, &len);
        puts[n] = (RestblPut){argv[i] + 1, d, len, argv[i][0] == 'o', 0};
    }
    uint8_t *out = NULL;
    size_t out_n = 0;
    const int r = restbl_sarc_put(base, bn, puts, n, 1u << 20, &out, &out_n);
    printf("result %d\n", r);
    for (int i = 0; i < n; i++) printf("status %s %d\n", puts[i].name, puts[i].status);
    if (out) {
        FILE *f = fopen(argv[2], "wb");
        fwrite(out, 1, out_n, f);
        fclose(f);
    }
    return 0;
}
'''


def alone_checks(cc, tmp):
    (tmp / "alone.c").write_text(ALONE_MAIN, encoding="utf-8")
    exe = tmp / ("alone.exe" if WINDOWS else "alone")
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "alone.c"),
                    str(ROOT / "host/restbl.c"), "-o", str(exe)], check=True)

    def run(base, *puts):
        (tmp / "base").write_bytes(base)
        args = []
        for i, (kind, name, data) in enumerate(puts):
            (tmp / ("p%d" % i)).write_bytes(data)
            args.append("%s%s=%s" % (kind, name, tmp / ("p%d" % i)))
        out = tmp / "out"
        if out.exists():
            out.unlink()
        r = subprocess.run([str(exe), str(tmp / "base"), str(out), *args], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the restbl_sarc_put harness failed (exit %d)\n%s" % (r.returncode, r.stderr))
        res = {"status": {}}
        for line in r.stdout.splitlines():
            w = line.split(" ")
            if w[0] == "result":
                res["result"] = int(w[1])
            elif w[0] == "status":
                res["status"][w[1]] = int(w[2])
        res["out"] = out.read_bytes() if out.exists() else None
        return res

    base = {D + "A.bgyml": b"a" * 40, D + "B.bin": b"b" * 50, "Other/C.txt": b"c" * 7}
    arc = arch.sarc(base, aligns={D + "A.bgyml": 0x80})
    r = run(arc, ("r", D + "A.bgyml", b"A" * 300), ("r", "New/D.bgyml", b"d" * 9), ("r", "Other/C.txt", b"c" * 7))
    check(r["result"] == 1 and r["status"] == {D + "A.bgyml": 1, "New/D.bgyml": 2, "Other/C.txt": 3}, "replace, add, same: %s" % r)
    nodes = arch.read_sarc(r["out"], "the archive with members put in")
    got = {name: data for name, data, _, _ in nodes}
    check(got == dict(base, **{D + "A.bgyml": b"A" * 300, "New/D.bgyml": b"d" * 9}), "the members: %s" % sorted(got))
    at = {name: lo for name, _, _, lo in nodes}
    check(at[D + "A.bgyml"] % 0x80 == 0 and at["New/D.bgyml"] % 0x80 == 0,
          "the replaced member keeps its alignment, the new .bgyml takes the .bgyml's: %s" % at)
    r = run(arc, ("r", "Other/C.txt", b"c" * 7))
    check(r["result"] == 0 and r["out"] is None, "nothing changed: %s" % r)
    twice = arch.sarc([(D + "Two.bin", b"1"), (D + "Two.bin", b"2"), (D + "A.bgyml", b"a")])
    r = run(twice, ("r", D + "Two.bin", b"3"), ("r", "Bad/a~b\x7f.bin", b"x"), ("r", "../up.bin", b"x"), ("o", "Only/New.bin", b"x"),
            ("r", D + "A.bgyml", b"A"))
    check(r["result"] == 1 and r["status"] == {D + "Two.bin": 0, "Bad/a~b\x7f.bin": 0, "../up.bin": 0, "Only/New.bin": 0, D + "A.bgyml": 1},
          "a name twice, a name not printable ASCII, a '..' part, replace only: %s" % r)
    got = [(name, data) for name, data, _, _ in arch.read_sarc(r["out"], "the archive with a name twice")]
    check(sorted(got) == sorted([(D + "Two.bin", b"1"), (D + "Two.bin", b"2"), (D + "A.bgyml", b"A")]), "the name twice: %s" % got)
    # (two names of one hash by the archive's key: the new one is left out, the game finds a member by its hash first)
    r = run(arch.sarc({"C/mbrjvfm.bin": b"m"}), ("r", "C/oxlncph.bin", b"x"))
    check(r["result"] == 0 and r["status"] == {"C/oxlncph.bin": 0}, "a new name with another's hash: %s" % r)
    for what, bad in (("not an archive", b"SARX" + bytes(60)), ("cut short", arc[:-30])):
        r = run(bad, ("r", D + "A.bgyml", b"A"))
        check(r["result"] == -1 and r["out"] is None, "%s: %s" % (what, r))
    print("ok: restbl_sarc_put: replaced, added, the same, a name twice, bad names, a hash taken, replace only, unreadable archives")


# ---- host/mods.c over folders
def start(exe, game, *opens):
    served, notes, out, _ = arch.start_in(exe, game, *opens)
    return served, notes, out


def mods_checks(built, tmp):
    g = tmp / "game"
    romfs = g / "romfs"
    text = lambda n, c=b"t": (c * n)[:n]   # noqa: E731
    game_a = {SHARED: text(100), D + "OnlyA.bgyml": text(80, b"a")}
    game_b = {SHARED: text(100), D + "OnlyB.bgyml": text(60, b"b")}
    game_c = {D + "Other.bgyml": text(70, b"c")}
    arch.put(romfs / A, arch.raw_frame(arch.sarc(game_a)))
    arch.put(romfs / B, arch.raw_frame(arch.sarc(game_b)))
    arch.put(romfs / C, arch.raw_frame(arch.sarc(game_c)))
    arch.put(romfs / W, arch.raw_frame(arch.sarc(game_a)))
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({SHARED: 5000, D + "OnlyA.bgyml": 5100, D + "OnlyB.bgyml": 5200,
                                                              D + "Other.bgyml": 5300, A[:-3]: 9000, B[:-3]: 9000, C[:-3]: 9000,
                                                              W[:-3]: 9000})))
    m = g / "mods"
    # 01-up puts Shared (300 bytes) through A's folder, and a member new to A; 02-low (lower) puts Shared (500 bytes)
    # through B's folder: 02-low's goes into A, B and W (they carry it), 01-up's is taken; New goes into A alone
    arch.put(m / "01-up/romfs" / A / SHARED, text(300, b"1"))
    arch.put(m / "01-up/romfs" / A / "New/Added.bgyml", text(120, b"n"))
    arch.put(m / "02-low/romfs" / B / SHARED, text(500, b"2"))
    # 03-whole serves W whole with its own change of Shared, and is lowest: its copy wins over 02-low's member file there
    arch.put(m / "03-whole/romfs" / W, arch.raw_frame(arch.sarc(dict(game_a, **{SHARED: text(90, b"w")}))))
    # 00-nowhere has a member for an archive no one has
    arch.put(m / "00-nowhere/romfs/Pack/Actor/Not_There.pack.zs/X.bgyml", b"x")
    shutil.copy2(built, g / built.name)
    exe = g / built.name
    opens = (A, B, C, W, arch.TABLE)
    served, notes, out = start(exe, g, *opens)

    def members_of(rel, what):
        where = served[rel].replace("\\", "/")
        check("/modcache/files/" in where and where.endswith("-" + rel.rsplit("/", 1)[1]), "%s: %s is served %s" % (what, rel, where))
        return {name: data for name, data, _, _ in arch.read_sarc(arch.unframe(Path(served[rel]).read_bytes(), what), what)}

    check(members_of(A, "pack A") == {SHARED: text(500, b"2"), D + "OnlyA.bgyml": text(80, b"a"), "New/Added.bgyml": text(120, b"n")},
          "pack A: the lower mod's Shared and the new member")
    check(members_of(B, "pack B") == {SHARED: text(500, b"2"), D + "OnlyB.bgyml": text(60, b"b")}, "pack B: the lower mod's Shared")
    check(served[C] == "(the game's)", "pack C carries no such member: %s" % served[C])
    check(arch.same_path(served[W], m / "03-whole/romfs" / W), "pack W: 03-whole's whole copy, its own Shared: %s" % served[W])
    check("log: mods: %s in %s: put in by both 01-up and 02-low: 02-low's is used (lower in the list)" % (SHARED, A) in out,
          "the clash is not in the log:\n" + out)
    check("log: mods: %s in %s: 03-whole changes it in its whole copy of the archive, lower in the list: 02-low's member file is not "
          "used" % (SHARED, W) in out, "the whole copy's precedence is not in the log:\n" + out)
    check("1 of its pack members is taken by a mod lower in the list" in notes["01-up"], "01-up's note: " + notes["01-up"])
    check("1 of its pack members is not used" in notes["00-nowhere"] and "Not_There.pack.zs" in notes["00-nowhere"],
          "00-nowhere's note: " + notes["00-nowhere"])
    check("the game's 4 packs looked into for 3 member paths" in out, "the carriers are not looked for once:\n" + out)
    t = arch.table_entries(arch.unframe(Path(served[arch.TABLE]).read_bytes(), "the table"))
    e = lambda k: t.get(zlib.crc32(k.encode()), 0)   # noqa: E731
    check(e(SHARED) == arch.grow(5000, 100, 500), "Shared's entry, grown in the made packs: %d" % e(SHARED))
    check(e("New/Added.bgyml") == arch.estimate_bgyml(120), "the new member's entry: %d" % e("New/Added.bgyml"))
    print("ok: host/mods.c: a member put into every pack that carries it, the lower mod's winning, a whole copy lower still "
          "winning, a new member in its own pack alone, a member for no archive said; the size table sizes them")

    # a second start with the same files: nothing made, no pack looked into, the same served
    stamps = {p.name: p.stat().st_mtime_ns for p in (g / "modcache").rglob("*") if p.is_file()}
    served2, notes2, out2 = start(exe, g, *opens)
    check(served2 == served and notes2 == notes, "a second start serves something else:\n" + out2)
    check("looked into" not in out2 and "(0 made now, 2 as made before)" in out2, "a second start looks again:\n" + out2)
    check([p for p in (g / "modcache/files").iterdir() if p.name.endswith("Made_Up_W.pack.zs.none")],
          "W, where nothing was put in, has no record that nothing needs making (it is read again at every start)")
    check({p.name: p.stat().st_mtime_ns for p in (g / "modcache").rglob("*") if p.is_file()} == stamps,
          "a second start wrote modcache again")
    # 02-low switched off: 01-up's Shared goes in; the files made for 02-low stay (under the cap) and are not used
    arch.write_list(g, [("00-nowhere", True), ("01-up", True), ("02-low", False), ("03-whole", True)])
    served3, notes3, out3 = start(exe, g, *opens)
    got = {n: d for n, d, _, _ in arch.read_sarc(arch.unframe(Path(served3[A]).read_bytes(), "pack A"), "pack A")}
    check(got[SHARED] == text(300, b"1") and "(2 made now, 0 as made before)" in out3, "02-low off: 01-up's Shared in A and B:\n" + out3)
    # (in W, 03-whole's whole copy still wins it: said on 01-up's line)
    check("taken by 03-whole's whole copy of the archive" in notes3["01-up"], "02-low off: 01-up's note: " + notes3["01-up"])
    check(Path(served[A]).exists(), "a made file of the start before went while under the cap")
    print("ok: host/mods.c: a second start makes nothing and looks into no pack; another switch makes them again")


def merged_check(built, tmp):
    """a member file against the archive made of several mods' copies: the copy that changed the member decides, not the lowest
    copy; and a whole copy that leaves the member as the game has it does not win over a member file above it. A patch of the
    member applies on top of the member file"""
    import test_mod_patch as tp
    g = tmp / "merged"
    X, Y = "Pack/Actor/Made_Up_X.pack.zs", "Pack/Actor/Made_Up_Y.pack.zs"
    M, N = "Component/Test/M.game__component__Test.bgyml", "Other/N.bin"
    game_m = tp.byml({"Power": tp.I(1), "Name": "game"})
    arch.put(g / "romfs" / X, arch.raw_frame(arch.sarc({M: game_m, N: b"n" * 30})))
    arch.put(g / "romfs" / Y, arch.raw_frame(arch.sarc({M: game_m, N: b"n" * 30})))
    m = g / "mods"
    arch.put(m / "00-a/romfs" / X, arch.raw_frame(arch.sarc({M: tp.byml({"Power": tp.I(2), "Name": "a"}), N: b"n" * 30})))
    arch.put(m / "01-b/romfs" / X / M, tp.byml({"Power": tp.I(3), "Name": "b"}))
    arch.put(m / "01-b/romfs" / Y / M, tp.byml({"Power": tp.I(3), "Name": "b"}))
    arch.put(m / "02-c/romfs" / X, arch.raw_frame(arch.sarc({M: game_m, N: b"c" * 30})))
    arch.put(m / "02-c/romfs" / Y, arch.raw_frame(arch.sarc({M: game_m, N: b"c" * 30})))
    arch.put(m / "03-d/patches/m.json", json.dumps({"target": M, "ops": [{"op": "set", "path": "Name", "value": "d"}]}).encode())
    (m / "03-d/romfs").mkdir(parents=True)
    shutil.copy2(built, g / built.name)
    served, notes, out = start(g / built.name, g, X, Y)
    for rel in (X, Y):
        where = served[rel].replace("\\", "/")
        check("/modcache/files/" in where, "%s: not made with the member put in: %s\n%s" % (rel, where, out))
        got = {n: d for n, d, _, _ in arch.read_sarc(arch.unframe(Path(served[rel]).read_bytes(), rel), rel)}
        check(tp.read_byml(got[M]) == {"Power": tp.I(3), "Name": "d"} and got[N] == b"c" * 30,
              "%s: 01-b's member with 03-d's patch, 02-c's other member: %r" % (rel, tp.read_byml(got[M])))
    check("whole copy" not in out and "taken" not in notes["01-b"],
          "a copy that left the member as the game has it, or a copy above the member file, took it:\n" + out)
    print("ok: host/mods.c: the copy that changed a member decides against a member file, not the lowest copy; a patch of the "
          "member applies on the member file")


def no_members_check(built, tmp):
    """mods with files and no member file: no carriers looked for, nothing in modcache/files"""
    g = tmp / "plain"
    arch.put(g / "romfs" / A, arch.raw_frame(arch.sarc({SHARED: b"x" * 10})))
    arch.put(g / "mods/01-one/romfs/Other/File.txt", b"hello")
    shutil.copy2(built, g / built.name)
    served, notes, out = start(g / built.name, g, A)
    check(served[A] == "(the game's)" and "pack members" not in out and not (g / "modcache/files").exists() and
          not (g / "modcache/members.txt").exists(), "no member file: something of the members' step ran:\n" + out)
    print("ok: host/mods.c: no member file, nothing of the members' step")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mods-members-") as tmp:
        tmp = Path(tmp)
        alone_checks(a.cc, tmp)
        if sys.platform == "darwin":
            print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
            return
        (tmp / "fixture").mkdir()
        built = tmp / "fixture" / ("longshot.exe" if WINDOWS else "longshot")
        arch.build_mods(a.cc, tmp / "fixture", built)
        mods_checks(built, tmp)
        merged_check(built, tmp)
        no_members_check(built, tmp)
    print("PASS: pack members by their path")


if __name__ == "__main__":
    main()
