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


CROWD = {name: U64((1 << 63) + 0x2000000000000000 + 6151 * i) for i, name in enumerate(
    ["vendor", "buyer1", "buyer2", "stall", "sensor", "guard", "mate", "lone", "prop", "talker1", "talker2", "ghost", "hen", "farmer", "event", "sentry", "gofer", "alarm"])}


def ref(name):
    return {"Reference": CROWD[name] if name in CROWD else U64(777)}


def crowd_layout(groups=None):
    """A Static layout with behaviour groups (AiGroups: a logic module and its References, by hash), as the Castle Town's has them. The first
    reference of a group that has other people or animals among its references is its leader (OAF_TIE_LEADER); the people and animals of a
    group that also names an event actor are asked for by it (OAF_TIE_ASKED): the event asks for them when Link steps on its area"""
    actors = [
        {"Gyaml": "Npc_Market_Vendor_Child", "Hash": CROWD["vendor"]},
        {"Gyaml": "Npc_Market_Buyer_001_Child", "Hash": CROWD["buyer1"]},
        {"Gyaml": "Npc_Market_Buyer_002_Child", "Hash": CROWD["buyer2"]},
        {"Gyaml": "Obj_Stall_A_01", "Hash": CROWD["stall"]},
        {"Gyaml": "Area", "Hash": CROWD["sensor"]},
        {"Gyaml": "Npc_Soldier_A_Child", "Hash": CROWD["guard"]},
        {"Gyaml": "Npc_Soldier_B_Child", "Hash": CROWD["mate"]},
        {"Gyaml": "Npc_Soldier_C_Child", "Hash": CROWD["lone"]},
        {"Gyaml": "Land_Stool_A_01", "Hash": CROWD["prop"]},
        {"Gyaml": "Npc_Market_Talker_001_Child", "Hash": CROWD["talker1"]},
        {"Gyaml": "Npc_Market_Talker_002_Child", "Hash": CROWD["talker2"]},
        {"Gyaml": "Animal_Hen_Meadow", "Hash": CROWD["hen"]},
        {"Gyaml": "Npc_Farmer_Child", "Hash": CROWD["farmer"]},
        {"Gyaml": "EventRequestActor", "Hash": CROWD["event"], "Links": [{"Src": CROWD["event"], "Dst": CROWD["vendor"], "Gyaml": "Reference", "Name": "x"}]},
        {"Gyaml": "Npc_Soldier_D_Child", "Hash": CROWD["sentry"]},
        {"Gyaml": "Npc_Market_Gofer_Child", "Hash": CROWD["gofer"]},
        {"Gyaml": "EventRequestActor", "Hash": CROWD["alarm"]},
    ]
    if groups is None:
        groups = [
            {"Logic": "Logic/Module/Market_Prefab_a.logic.module.ain", "References": [ref("vendor"), ref("buyer1"), ref("buyer2"), ref("sensor")]},   # a vendor and its customers
            {"Logic": "Logic/Module/Market_Prefab_b.logic.module.ain", "References": [ref("guard"), ref("event"), ref("sensor")]},   # a guard, an event, an area: no other person
            {"Logic": "Logic/Module/Market_Prefab_c.logic.module.ain", "References": [ref("lone")]},                                    # one of its own
            {"Logic": "Logic/Module/Market_Prefab_d.logic.module.ain", "References": [ref("prop"), ref("talker1"), ref("talker2")]},    # a prop first: nothing to keep
            {"Logic": "Logic/Module/Market_Prefab_e.logic.module.ain", "References": [ref("ghost"), ref("farmer"), ref("hen")]},        # the first one is not in the layout
            {"Logic": "Logic/Module/Market_Prefab_f.logic.module.ain", "References": [ref("hen"), ref("farmer"), ref("hen")]},          # an animal and a person; the animal again is not a peer
            {"Logic": "Logic/Module/Market_Prefab_h.logic.module.ain", "References": [ref("sensor"), ref("sentry"), ref("alarm"), ref("gofer")]},   # an area, a person, an event, a person: both people are asked for by the event
            {"Logic": "Logic/Module/Market_Prefab_g.logic.module.ain"},                                                                    # no References at all
        ]
    return {"FilePath": "Work/Banc/Scene/Market/Market_Child.bcett.json", "AiGroups": groups, "Actors": actors}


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
    assert(argc == 8);
    size_t n_static, n_dynamic, n_crowd, n_badgroups;
    uint8_t *st = slurp(argv[1], &n_static), *dy = slurp(argv[2], &n_dynamic), *crowd = slurp(argv[4], &n_crowd), *bad = slurp(argv[6], &n_badgroups);
    const uint64_t base = strtoull(argv[3], NULL, 10), step = 7919, cbase = strtoull(argv[5], NULL, 10), cstep = 6151;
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

    /* a behaviour group's first reference is its leader when other people or animals are among its references: it stays, forced or not;
       the people and animals of a group that names an event actor are asked for by it, stay forced or not (Castle Town's guards: leaving one out froze the game
       a minute into play, when Link stepped on the group's area and its event asked for the guard) */
    {
        uint64_t c[18];
        for (int i = 0; i < 18; i++) c[i] = cbase + cstep * (uint64_t)i;
        assert(oal_scan(crowd, n_crowd, &s) == 1 && s.ok && s.is_static && s.n == 17 && s.links == 1);
        assert(entry(&s, c[0], "Npc_Market_Vendor_Child")->ties == (OAF_TIE_EVENT | OAF_TIE_LEADER));   /* an event asks for it, and it leads its customers */
        assert(entry(&s, c[1], "Npc_Market_Buyer_001_Child")->ties == 0);                                  /* a customer is not */
        assert(entry(&s, c[2], "Npc_Market_Buyer_002_Child")->ties == 0);
        assert(entry(&s, c[3], "Obj_Stall_A_01")->ties == 0);
        assert(entry(&s, c[4], "Area")->ties == 0);
        assert(entry(&s, c[5], "Npc_Soldier_A_Child")->ties == OAF_TIE_ASKED);   /* first, and the group names an event: asked for (no other person: no leader) */
        assert(entry(&s, c[6], "Npc_Soldier_B_Child")->ties == 0);
        assert(entry(&s, c[7], "Npc_Soldier_C_Child")->ties == 0);       /* first and alone */
        assert(entry(&s, c[8], "Land_Stool_A_01")->ties == 0);           /* a prop first: never offered anyway */
        assert(entry(&s, c[9], "Npc_Market_Talker_001_Child")->ties == 0);
        assert(entry(&s, c[10], "Npc_Market_Talker_002_Child")->ties == 0);
        assert(!oal_find(&s, c[11]));                                    /* the first reference of the fifth group is not in the layout: nothing to keep */
        assert(entry(&s, c[12], "Animal_Hen_Meadow")->ties == OAF_TIE_LEADER);   /* an animal first, a person among the others (its own second mention is not a peer) */
        assert(entry(&s, c[13], "Npc_Farmer_Child")->ties == 0);
        assert(entry(&s, c[14], "EventRequestActor")->ties == 0);
        assert(entry(&s, c[15], "Npc_Soldier_D_Child")->ties == OAF_TIE_ASKED);    /* after an area, before an event: the group names one */
        assert(entry(&s, c[16], "Npc_Market_Gofer_Child")->ties == OAF_TIE_ASKED);  /* and every person of the group, not only the first */
        assert(entry(&s, c[17], "EventRequestActor")->ties == 0);
        oal_free(&s);
    }
    /* groups that cannot be read (AiGroups not an array, a group that is not a dictionary): the layout is refused whole */
    assert(!oal_scan(bad, n_badgroups, &s) && !s.ok && s.why);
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
    /* the same for the file with groups */
    for (size_t cut = 0; cut < n_crowd; cut++) {
        uint8_t *copy = malloc(cut ? cut : 1);
        memcpy(copy, crowd, cut);
        int ok = oal_scan(copy, cut, &s);
        if (ok) oal_free(&s);
        free(copy);
        assert(!ok);
    }
    for (size_t at = 0; at < n_crowd; at++) {
        uint8_t *copy = malloc(n_crowd);
        memcpy(copy, crowd, n_crowd);
        copy[at] ^= 0xff;
        if (oal_scan(copy, n_crowd, &s)) oal_free(&s);
        copy[at] = 0x7f;
        if (oal_scan(copy, n_crowd, &s)) oal_free(&s);
        copy[at] = 0;
        if (oal_scan(copy, n_crowd, &s)) oal_free(&s);
        free(copy);
    }
    printf("ties: 9 actors, 6 links, the behaviour groups' leaders and event groups, every cut and every changed byte of the files handled\n");
    free(st);
    free(dy);
    free(crowd);
    free(bad);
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
        (tmp / "crowd.byml").write_bytes(build(crowd_layout()))
        bad = crowd_layout()
        bad["AiGroups"] = 5   # (not an array)
        (tmp / "badgroups.byml").write_bytes(build(bad))
        source, exe = tmp / "ties.c", tmp / "ties.exe"
        source.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(tmp / "static.byml"), str(tmp / "dynamic.byml"), str(int(HASHES["a"])), str(tmp / "crowd.byml"),
                        str(int(CROWD["vendor"])), str(tmp / "badgroups.byml"), "x"], check=True)


if __name__ == "__main__":
    main()
