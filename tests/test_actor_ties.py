"""The layout reader the actor filter's tie rule uses (host/oot_byml.h, host/oot_actor_ties.h), game-free: a BYML file as the game
holds it in memory (little endian, the layout's dictionaries, arrays, strings and 64-bit hashes) is read with bounds checks, the
area's name and which layout it is (Static or Dynamic) are found, and every entry that an event links to, or that is linked to or
from a door, is marked: the entries the filter keeps whatever a rule says. A file that is cut short, or damaged, is refused whole,
and never read past its end.

The BYML here is built by the test from invented actors (a kind, a hash, links); no game file is read. The real files' format is
what tests/oot_byml_real.py (local only, it needs the player's own files) checks the reader against.

    python -I -B tests/test_actor_ties.py [--cc gcc]
"""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

STR, ARRAY, DICT, STRTAB, BOOL, INT, FLOAT, UINT, INT64, UINT64 = 0xA0, 0xC0, 0xC1, 0xC2, 0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5


class U64(int):
    """a 64-bit hash (stored out of line, as the game's layouts hold Hash and Dst)"""


def build(root, version=7):
    """A little-endian BYML file of the Python value root (dicts, lists, str, U64, int)."""
    keys, strs = set(), set()

    def walk(v):
        if isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                walk(x)
        elif isinstance(v, list):
            for x in v:
                walk(x)
        elif isinstance(v, str):
            strs.add(v)
    walk(root)
    keys, strs = sorted(keys), sorted(strs)

    def table(items):
        n = len(items)
        head = 4 + 4 * (n + 1)
        offs, body = [], b""
        for s in items:
            offs.append(head + len(body))
            body += s.encode() + b"\0"
        offs.append(head + len(body))
        out = struct.pack("<I", STRTAB | n << 8) + struct.pack("<%dI" % (n + 1), *offs) + body
        return out + b"\0" * (-len(out) % 4)
    ktab, stab = table(keys), table(strs)
    base = 16 + len(ktab) + len(stab)
    blob = bytearray()

    def at():
        return base + len(blob)

    def align():
        blob.extend(b"\0" * (-len(blob) % 4))

    def val(v):
        """(type, u32 field) of a value, its out-of-line data written first"""
        if isinstance(v, bool):
            return BOOL, int(v)
        if isinstance(v, U64):
            align()
            off = at()
            blob.extend(struct.pack("<Q", v))
            return UINT64, off
        if isinstance(v, int):
            return UINT, v
        if isinstance(v, str):
            return STR, strs.index(v)
        return (DICT if isinstance(v, dict) else ARRAY), node(v)

    def node(v):
        if isinstance(v, dict):
            ents = [(keys.index(k), *val(x)) for k, x in sorted(v.items())]
            align()
            off = at()
            blob.extend(struct.pack("<I", DICT | len(ents) << 8))
            for k, t, f in ents:
                blob.extend(struct.pack("<II", k | t << 24, f))
            return off
        ents = [val(x) for x in v]
        align()
        off = at()
        blob.extend(struct.pack("<I", ARRAY | len(ents) << 8))
        blob.extend(bytes(t for t, _ in ents))
        blob.extend(b"\0" * (-len(ents) % 4))
        for _, f in ents:
            blob.extend(struct.pack("<I", f))
        return off
    root_off = node(root)
    return b"YB" + struct.pack("<HIII", version, 16, 16 + len(ktab), root_off) + ktab + stab + bytes(blob)


HASHES = {name: U64((1 << 63) + 0x1000000000000000 + 7919 * i) for i, name in enumerate("abcdefghi")}   # (all above 2**63)


def link(src, dst, kind="Reference"):
    return {"Src": HASHES[src], "Dst": HASHES[dst], "Gyaml": kind, "Name": "x"}


def static_layout():
    return {
        "FilePath": "Work/Banc/Scene/Market/Market_Child.bcett.json",
        "AiGroups": [],
        "Actors": [
            {"Gyaml": "Animal_Hen_Meadow", "Hash": HASHES["a"], "Translate": [0, 1, 2]},       # a person links to it: nothing ties it
            {"Gyaml": "Animal_Hen_Pen_01", "Hash": HASHES["b"]},                                 # an event links to it
            {"Gyaml": "EventRequestActor", "Hash": HASHES["c"], "Links": [link("c", "b")]},
            {"Gyaml": "Npc_Village_002_Child", "Hash": HASHES["d"], "Links": [link("d", "e"), link("d", "a")]},   # it links to a door
            {"Gyaml": "Obj_Door_A_09", "Hash": HASHES["e"]},
            {"Gyaml": "Npc_Village_003_Child", "Hash": HASHES["f"], "Links": [link("f", "g", "EventProxyRequestLink")]},   # a link named for an event
            {"Gyaml": "Obj_Plant_Grass_A_01", "Hash": HASHES["g"]},
            {"Gyaml": "Obj_Door_A_10", "Hash": HASHES["h"], "Links": [link("h", "i"), {"Src": HASHES["h"], "Dst": U64(12345), "Gyaml": "Reference"}]},
            {"Gyaml": "Animal_Hen_Coop_01", "Hash": HASHES["i"]},                                 # a door links to it
        ],
    }


def dynamic_layout():
    return {"FilePath": "Work/Banc/Scene/Market/Market_Child.bcett.json",
            "Actors": [{"Gyaml": "EftLoc_Insects_Fly_00", "Hash": U64(HASHES["a"] + 1)}, {"Gyaml": "Animal_Hen_Meadow", "Hash": U64(HASHES["b"] + 1)}]}


FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#include "host/oot_actor_ties.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n + 16);
    assert(d && fread(d, 1, *n, f) == *n);
    fclose(f);
    return d;
}

static const OalEntry *entry(const OalScan *s, uint64_t hash, const char *kind) {
    const OalEntry *e = oal_find(s, hash);
    assert(e && !strcmp(e->kind, kind));
    return e;
}

int main(int argc, char **argv) {
    assert(argc == 4);
    size_t n_static, n_dynamic;
    uint8_t *st = slurp(argv[1], &n_static), *dy = slurp(argv[2], &n_dynamic);
    const uint64_t base = strtoull(argv[3], NULL, 10), step = 7919;
    uint64_t h[9];
    for (int i = 0; i < 9; i++) h[i] = base + step * (uint64_t)i;
    OalScan s;
    assert(oal_scan(st, n_static, &s) == 1 && s.ok);
    assert(s.is_static && !strcmp(s.map, "Market_Child") && s.n == 9 && s.links == 6);
    assert(entry(&s, h[0], "Animal_Hen_Meadow")->ties == 0);
    assert(entry(&s, h[1], "Animal_Hen_Pen_01")->ties == OAF_TIE_EVENT);                    /* an event kind links to it */
    assert(entry(&s, h[2], "EventRequestActor")->ties == 0);
    assert(entry(&s, h[3], "Npc_Village_002_Child")->ties == OAF_TIE_DOOR);                  /* it links to a door */
    assert(entry(&s, h[4], "Obj_Door_A_09")->ties == 0);
    assert(entry(&s, h[5], "Npc_Village_003_Child")->ties == 0);                              /* its link names an event: the target is tied, it is not */
    assert(entry(&s, h[6], "Obj_Plant_Grass_A_01")->ties == OAF_TIE_EVENT);
    assert(entry(&s, h[7], "Obj_Door_A_10")->ties == 0);
    assert(entry(&s, h[8], "Animal_Hen_Coop_01")->ties == OAF_TIE_DOOR);                      /* a door kind links to it */
    assert(!oal_find(&s, 12345) && !oal_find(&s, 0));                                         /* a link to a hash the layout does not have: nothing */
    oal_free(&s);
    assert(oal_scan(dy, n_dynamic, &s) == 1 && !s.is_static && !strcmp(s.map, "Market_Child") && s.n == 2 && s.links == 0);
    assert(entry(&s, h[0] + 1, "EftLoc_Insects_Fly_00")->ties == 0);
    oal_free(&s);

    /* damaged files are refused, and nothing is read past the end the caller gave: every cut of the file, and every byte
       changed in turn (a heap block of exactly the size makes a read past it a fault under a checker) */
    for (size_t cut = 0; cut < n_static; cut++) {
        uint8_t *copy = malloc(cut ? cut : 1);
        memcpy(copy, st, cut);
        int ok = oal_scan(copy, cut, &s);
        if (ok) oal_free(&s);
        free(copy);
        assert(!ok);
    }
    for (size_t at = 0; at < n_static; at++) {
        uint8_t *copy = malloc(n_static);
        memcpy(copy, st, n_static);
        copy[at] ^= 0xff;
        if (oal_scan(copy, n_static, &s)) oal_free(&s);
        copy[at] = 0x7f;
        if (oal_scan(copy, n_static, &s)) oal_free(&s);
        copy[at] = 0;
        if (oal_scan(copy, n_static, &s)) oal_free(&s);
        free(copy);
    }
    assert(!oal_scan(NULL, 0, &s) && !s.ok && s.why);
    assert(!oal_scan(st, 15, &s));
    uint8_t *swapped = malloc(n_static);
    memcpy(swapped, st, n_static);
    swapped[0] = 'B', swapped[1] = 'Y';   /* the other byte order: not read (the game's files are little endian) */
    assert(!oal_scan(swapped, n_static, &s) && s.why);
    free(swapped);
    printf("ties: 9 actors, 6 links, every cut and every changed byte of the file handled\n");
    free(st);
    free(dy);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    assert HASHES["a"] > 1 << 63   # (a hash with the top bit set must come through as unsigned)
    with tempfile.TemporaryDirectory(prefix="actor-ties-") as tmp:
        tmp = Path(tmp)
        (tmp / "static.byml").write_bytes(build(static_layout()))
        (tmp / "dynamic.byml").write_bytes(build(dynamic_layout()))
        source, exe = tmp / "ties.c", tmp / "ties.exe"
        source.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(tmp / "static.byml"), str(tmp / "dynamic.byml"), str(int(HASHES["a"]))], check=True)


if __name__ == "__main__":
    main()
