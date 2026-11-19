"""The map-lights feed's planner (host/map_lights_build.c, host/map_lights_ambient.c) on an invented game: which files it makes for the lights,
the changes and the ambient a scene's editor file holds, and what is in them.

No game file: a RomFS folder is made here with invented names (a rig list with two group files, rig and placed settings, scene settings files
with a `$parent`, a placement file with a `$parent`, world parameters, a palette pack of palettes with a `$parent`, a fixed palette and time
tables, and the scenes' placed objects as text), and the planner is asked through a small C program (the harness) that reads the files, a
scene's edits written as lines of text and writes every file the plan makes. The checks:
  * a spot and a point fixed to a placed object: an entry for the placement's hash with the hash of the setting's reference string, the setting
    file made, the group file's size table entry by its rule; a light of an object the scene lacks, a rectangle and a switched-off light left out,
    each said in the log; equal settings one file
  * a light fixed to the world: the scene's own placement file (the game's, with its parent merged, and the new light), the settings file that
    names it, a scene that takes the placement from it keeping the old one, a scene that shares the game's file untouched
  * changes: an entry of an instance re-pointed at a setting that has the shipped one's values and the change, an actor's entry given an entry
    for each placement of the actor, disabled as Intensity 0, a placed light's setting replaced, the position moved in the placement file; a
    baked light's override and an amplifier's left out
  * the ambient: the palettes and time tables the scene reaches as copies with new names in the pack, the palettes the other scenes use as they
    were (the pack's old files byte for byte), a fixed palette that does not overwrite left alone, one that does scaled; the scene's own world
    parameters; the same ambient in two scenes the same copies
  * the limits: the world lights of a scene, the rig pool; a plan made twice is the same bytes
The size table's rules are checked on the entries the plan states.

    python -I -B tests/test_map_lights_build.py [--cxx g++]
"""
import argparse
import importlib.util
import os
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def c_compiler(cxx):
    """The C compiler beside the C++ one the runner found (tests/run_all.py's {cxx}): clang++ -> clang, g++ -> gcc, c++ -> cc"""
    name = os.path.basename(cxx)
    for a, b in (("clang++", "clang"), ("g++", "gcc"), ("c++", "cc")):
        if name.lower().startswith(a):
            return os.path.join(os.path.dirname(cxx), b + name[len(a):])
    return cxx

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

spec = importlib.util.spec_from_file_location("byml_write_test", ROOT / "tests" / "test_byml_write.py")
bw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bw)
T = bw.T

GFX = "System/GameGraphics/"
SPOT, POINT, AMP, ACTOR, INSTANCE = 1420666488, 3165067330, 399553389, 2517686024, 2991838308


def murmur(s):
    data = s.encode()
    c1, c2, h, n = 0xCC9E2D51, 0x1B873593, 0, len(data)
    for i in range(0, n - n % 4, 4):
        k = struct.unpack_from("<I", data, i)[0]
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * c2) & 0xFFFFFFFF
        h ^= k
        h = ((h << 13) | (h >> 19)) & 0xFFFFFFFF
        h = (h * 5 + 0xE6546B64) & 0xFFFFFFFF
    tail, k = data[n - n % 4:], 0
    for i, b in enumerate(tail):
        k |= b << (8 * i)
    if tail:
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * c2) & 0xFFFFFFFF
        h ^= k
    h ^= n
    h ^= h >> 16
    h = (h * 0x85EBCA6B) & 0xFFFFFFFF
    h ^= h >> 13
    h = (h * 0xC2B2AE35) & 0xFFFFFFFF
    return h ^ (h >> 16)


def f(x):
    return T("f32", x)


def ref(folder, name, kind):
    return "Work/%s/%s.%s.gyml" % (folder, name, kind)


# ---- reading the plan's bytes back: a plain BYML reader (the other side of bw.reference_write)
def parse(b):
    assert b[:2] == b"YB" and struct.unpack_from("<H", b, 2)[0] == 7
    u32 = lambda o: struct.unpack_from("<I", b, o)[0]
    u24 = lambda o: int.from_bytes(b[o:o + 3], "little")

    def table(o):
        if not o:
            return []
        return [b[o + u32(o + 4 + 4 * i):b.index(b"\0", o + u32(o + 4 + 4 * i))].decode() for i in range(u24(o + 1))]

    keys, strs = table(u32(4)), table(u32(8))

    def val(t, o):
        raw = u32(o)
        if t == 0xA0:
            return strs[raw]
        if t == 0xD0:
            return bool(raw)
        if t == 0xD1:
            return struct.unpack("<i", struct.pack("<I", raw))[0]
        if t == 0xD2:
            return struct.unpack("<f", struct.pack("<I", raw))[0]
        if t == 0xD3:
            return raw
        if t in (0xD4, 0xD5):
            return struct.unpack_from("<q" if t == 0xD4 else "<Q", b, raw)[0]
        if t == 0xD6:
            return struct.unpack_from("<d", b, raw)[0]
        if t == 0xFF:
            return None
        return node(raw)

    def node(o):
        t, n = b[o], u24(o + 1)
        if t == 0xC0:
            base = o + 4 + ((n + 3) & ~3)
            return [val(b[o + 4 + i], base + 4 * i) for i in range(n)]
        return {keys[u24(o + 4 + 8 * i)]: val(b[o + 7 + 8 * i], o + 8 + 8 * i) for i in range(n)}

    return node(u32(12))


def sarc(files):
    """An archive of {name: bytes}: the names in hash order, each file aligned to 8 (the layout the reader and the writer share)"""
    def h(name):
        x = 0
        for c in name.encode():
            x = (x * 0x65 + c) & 0xFFFFFFFF
        return x

    order = sorted(files, key=lambda n: (h(n), n))
    names = b"".join(n.encode() + b"\0" + b"\0" * (-(len(n) + 1) % 4) for n in order)
    names_at = 0x20 + 16 * len(order)
    data_at = (names_at + 8 + len(names) + 7) & ~7
    nodes, blobs, pos, name_off = b"", b"", 0, 0
    for n in order:
        pad = (-(data_at + pos)) % 8
        blobs += b"\0" * pad
        pos += pad
        nodes += struct.pack("<IIII", h(n), 0x01000000 | name_off // 4, pos, pos + len(files[n]))
        blobs += files[n]
        pos += len(files[n])
        name_off += len(n.encode()) + 1 + (-(len(n) + 1) % 4)
    total = data_at + len(blobs)
    return (b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, total, data_at, 0x100, 0) + b"SFAT" + struct.pack("<HHI", 0xC, len(order), 0x65) + nodes +
            b"SFNT" + struct.pack("<HH", 8, 0) + names).ljust(data_at, b"\0") + blobs


def sarc_read(b):
    data, n = struct.unpack_from("<I", b, 0x0C)[0], struct.unpack_from("<H", b, 0x14 + 6)[0]
    names = 0x20 + 16 * n + 8
    out = {}
    for i in range(n):
        _, attr, s, e = struct.unpack_from("<IIII", b, 0x20 + 16 * i)
        o = names + (attr & 0xFFFFFF) * 4
        out[b[o:b.index(b"\0", o)].decode()] = b[data + s:data + e]
    return out


# ---- the invented game
HEMI_TOP = {"R": f(0.5), "G": f(0.6), "B": f(0.7), "A": f(1.0)}


def make_game(root, world_lights=0):
    def put(rel, doc):
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(bw.reference_write(doc))

    def entry(**kw):
        return kw

    rig_spot = lambda n: ref(GFX + "LocationalLightRigSpotSetting", n, "game__gfx__LocationalLightRigSpotSetting")
    rig_point = lambda n: ref(GFX + "LocationalLightRigPointSetting", n, "game__gfx__LocationalLightRigPointSetting")
    put(GFX + "LocationalLightRigSettingList/Main.game__gfx__LocationalLightRigSettingList.bgyml",
        {"LightRigGroupSettingPathList": [ref(GFX + "LocationalLightRigGroupSetting", g, "game__gfx__LocationalLightRigGroupSetting") for g in ("GroupA", "GroupB")]})
    put(GFX + "LocationalLightMgrInitializeParam/Main.game__gfx__LocationalLightMgrInitializeParam.bgyml", {"Rig_ObjNum": T("u32", 512 if not world_lights else world_lights)})
    put(GFX + "LocationalLightRigGroupSetting/GroupA.game__gfx__LocationalLightRigGroupSetting.bgyml", {"LightRigSettingList": [
        {"Actor": "Work/Actor/TestLamp.engine__actor__ActorParam.gyml", "BonePrefix": "Root", "IsExactMatchBoneName": True, "LightType": T("u32", SPOT),
         "RefineType": T("u32", ACTOR), "SpotLightRigHash": T("u32", murmur(rig_spot("Shipped1"))), "SpotLightRigSetting": rig_spot("Shipped1")},
        {"BonePrefix": "Root", "InstanceID": T("u64", 0x1111), "IsEnableExclusiveBind": True, "IsExactMatchBoneName": True, "LightType": T("u32", SPOT),
         "RefineType": T("u32", INSTANCE), "SpotLightRigHash": T("u32", murmur(rig_spot("Shipped2"))), "SpotLightRigSetting": rig_spot("Shipped2")},
    ]})
    put(GFX + "LocationalLightRigGroupSetting/GroupB.game__gfx__LocationalLightRigGroupSetting.bgyml", {"LightRigSettingList": [
        {"Actor": "Work/Actor/TestTorch.engine__actor__ActorParam.gyml", "BonePrefix": "Flame", "IsExactMatchBoneName": True, "LightType": T("u32", POINT),
         "RefineType": T("u32", ACTOR), "PointLightRigHash": T("u32", murmur(rig_point("ShippedPoint"))), "PointLightRigSetting": rig_point("ShippedPoint")},
    ]})
    put(GFX + "LocationalLightRigSpotSetting/Shipped1.game__gfx__LocationalLightRigSpotSetting.bgyml", {
        "Name": "shipped one", "Color": {"R": f(1), "G": f(0.5), "B": f(0.25), "A": f(1)}, "Intensity": f(100), "InnerAngle": f(10), "OuterAngle": f(30),
        "PositionOffset": {"X": f(0), "Y": f(1), "Z": f(0)}, "IsEnable": True})
    put(GFX + "LocationalLightRigSpotSetting/Shipped2.game__gfx__LocationalLightRigSpotSetting.bgyml", {
        "$parent": rig_spot("Shipped1"), "Intensity": f(5), "Name": "shipped two"})
    put(GFX + "LocationalLightRigPointSetting/ShippedPoint.game__gfx__LocationalLightRigPointSetting.bgyml", {"Name": "p", "Intensity": f(40), "SourceRadius": f(0.5)})
    placed_spot = ref(GFX + "LocationalLightSpotSetting", "PlacedSpot", "game__gfx__LocationalLightSpotSetting")
    placed_point = ref(GFX + "LocationalLightPointSetting", "PlacedPoint", "game__gfx__LocationalLightPointSetting")
    put(GFX + "LocationalLightSpotSetting/PlacedSpot.game__gfx__LocationalLightSpotSetting.bgyml", {"Name": "s", "Intensity": f(150), "OuterAngle": f(30), "ColorTemperature": f(5000), "IsUseColorTemperature": True})
    put(GFX + "LocationalLightPointSetting/PlacedPoint.game__gfx__LocationalLightPointSetting.bgyml", {"Name": "p", "Intensity": f(60), "SourceRadius": f(0.3)})
    put(GFX + "LocationalLightScenePlacement/PlaceA.game__gfx__LocationalLightScenePlacement.bgyml", {
        "$parent": ref(GFX + "LocationalLightScenePlacement", "PlaceBase", "game__gfx__LocationalLightScenePlacement"), "Hash": T("u32", 77),
        "GroupSetting": {"GrpX": {"EnableGroupOffset": False, "Hash": T("u32", 77), "PlacementSetting": {
            "Lamp1": {"Position": {"X": f(1), "Y": f(2), "Z": f(3)}, "RandomHash": T("u32", 5), "SpotLightSetting": placed_spot, "LightType": T("u32", SPOT), "Latitude": f(10), "Longitude": f(0)},
            "Lamp2": {"Position": {"X": f(4), "Y": f(5), "Z": f(6)}, "RandomHash": T("u32", 6), "PointLightSetting": placed_point},
            "Amp1": {"Position": {"X": f(0), "Y": f(0), "Z": f(0)}, "RandomHash": T("u32", 7), "LightType": T("u32", AMP), "AmplifierLightSetting": "Work/Game/LocationalLightAmplifierSetting/A.game__x.gyml"}}}}})
    put(GFX + "LocationalLightScenePlacement/PlaceBase.game__gfx__LocationalLightScenePlacement.bgyml", {
        "Hash": T("u32", 77), "GroupSetting": {"GrpY": {"EnableGroupOffset": False, "Hash": T("u32", 77), "PlacementSetting": {
            "Lamp3": {"Position": {"X": f(7), "Y": f(8), "Z": f(9)}, "RandomHash": T("u32", 8), "PointLightSetting": placed_point}}}}})
    banc = lambda n: "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % n
    bref = lambda n: "Work/Banc/GameBancParam/%s.game__banc__GameBancParam.gyml" % n
    pl = lambda n: "Work/%sLocationalLightScenePlacement/%s.game__gfx__LocationalLightScenePlacement.gyml" % (GFX, n)
    wr = lambda n: "Work/WorldMgr/WorldParam/%s.game__wm__WorldParam.gyml" % n
    put(banc("SceneA"), {"WorldMgrName": wr("WA"), "LocationalLightScenePlacement": pl("PlaceA"), "AreaIndex": T("u32", 1)})
    put(banc("SceneB"), {"$parent": bref("SceneA"), "AreaIndex": T("u32", 2)})            # (takes both from SceneA)
    put(banc("SceneC"), {"WorldMgrName": wr("WC"), "LocationalLightScenePlacement": pl("PlaceA")})   # (shares the placement file, has its own world)
    put(banc("SceneD"), {"WorldMgrName": wr("WD")})                                         # (names no placement file)
    put(banc("SceneE"), {"$parent": bref("SceneB"), "WorldMgrName": wr("WE")})            # (below B: takes the placement through two parents, not the world)
    tt = lambda n: "Work/WorldMgr/ResEnvPaletteTimeTable/%s.game__wm__ResEnvPaletteTimeTable.gyml" % n
    pal = lambda n: "Work/WorldMgr/ResEnvPalette/%s.game__wm__ResEnvPalette.gyml" % n
    fixed = lambda n: "Work/WorldMgr/ResFixedEnvPalette/%s.game__wm__ResFixedEnvPalette.gyml" % n
    world = lambda table, **kw: dict({"Name": "w", "BasePalette_Bluesky": tt(table), "BasePalette_Cloudy": tt(table), "MainLightAzimuth": f(1.5)}, **kw)
    put("WorldMgr/WorldParam/WA.game__wm__WorldParam.bgyml", world("T1", DefaultEnvPalette=pal("PalNoon"), IndoorFixedEnvPalette=fixed("FixedYes"),
        ConditionEnvTimePalette=[{"GameDataCondition": "c", "BasePalette_Bluesky": tt("T2"), "BasePalette_Cloudy": tt("T2")}]))
    put("WorldMgr/WorldParam/WC.game__wm__WorldParam.bgyml", world("T1", IndoorFixedEnvPalette=fixed("FixedNo")))
    put("WorldMgr/WorldParam/WD.game__wm__WorldParam.bgyml", world("T1"))
    put("WorldMgr/WorldParam/WE.game__wm__WorldParam.bgyml", world("T3"))
    pack = {}
    def inpack(name, doc):
        pack[name] = bw.reference_write(doc)
    inpack("WorldMgr/ResEnvPalette/PalNoon.game__wm__ResEnvPalette.bgyml", {"HemiLightColorTop": HEMI_TOP, "HemiLightColorBottom": HEMI_TOP, "HemiLightIntensity": f(2), "AmbientIntensity": f(1)})
    inpack("WorldMgr/ResEnvPalette/PalNight.game__wm__ResEnvPalette.bgyml", {"$parent": pal("PalNoon"), "HemiLightIntensity": f(0.5)})
    inpack("WorldMgr/ResEnvPalette/PalBare.game__wm__ResEnvPalette.bgyml", {"AmbientIntensity": f(4)})
    inpack("WorldMgr/ResFixedEnvPalette/FixedYes.game__wm__ResFixedEnvPalette.bgyml", {"IsOverwriteHemiLightIntensity": True, "HemiLightIntensity": f(3)})
    inpack("WorldMgr/ResFixedEnvPalette/FixedNo.game__wm__ResFixedEnvPalette.bgyml", {"IsOverwriteHemiLightIntensity": False, "HemiLightIntensity": f(3)})
    row = lambda hour, p: {"Hour": T("u32", hour), "EnvPalette": pal(p)}
    inpack("WorldMgr/ResEnvPaletteTimeTable/T1.game__wm__ResEnvPaletteTimeTable.bgyml", {"TimeTableArray": [row(6, "PalNoon"), row(18, "PalNight")]})
    inpack("WorldMgr/ResEnvPaletteTimeTable/T2.game__wm__ResEnvPaletteTimeTable.bgyml", {"$parent": tt("T1"), "MainLight_Azimuth": f(9)})
    inpack("WorldMgr/ResEnvPaletteTimeTable/T3.game__wm__ResEnvPaletteTimeTable.bgyml", {"TimeTableArray": [row(0, "PalBare")]})
    (root / "Pack").mkdir(parents=True, exist_ok=True)
    (root / "Pack" / "EnvPalette.pack.zs.dec").write_bytes(sarc(pack))
    (root / "objects").mkdir(exist_ok=True)
    (root / "objects" / "SceneA.txt").write_text(
        "1111 TestLamp dyn model Proj LampModel\n2222 TestLamp dyn model Proj LampModel\n3333 TestWall model Proj WallModel at 10 0 0 rot 0 0 1.5707963 sc 2 2 2\n"
        "4444 TestTorch dyn\n5555 TestStatue model Proj StatueModel\n")
    (root / "objects" / "SceneC.txt").write_text("1111 TestLamp dyn\n")
    return pack


HARNESS = r'''
#include "map_lights_build.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

static const char *game;
static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n + 1);
    if (fread(d, 1, *n, f) != *n) abort();
    fclose(f);
    return d;
}
static uint8_t *sfile(void *u, const char *rel, size_t *n) { (void)u; char p[1024]; snprintf(p, sizeof p, "%s/%s", game, rel); return slurp(p, n); }
static uint8_t *sunzs(void *u, const char *rel, const char *dict, size_t *n) {
    (void)u;
    if (!dict || strcmp(dict, "pack.zsdic")) return NULL;
    char p[1024]; snprintf(p, sizeof p, "%s/%s.dec", game, rel); return slurp(p, n);
}
static int slist(void *u, const char *folder, char ***names) {
    (void)u;
    char p[1024]; snprintf(p, sizeof p, "%s/%s", game, folder);
    char **l = calloc(256, sizeof *l); int n = 0;
#ifdef _WIN32
    char pat[1100]; snprintf(pat, sizeof pat, "%s/*.bgyml", p);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do l[n++] = strdup(fd.cFileName); while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(p); struct dirent *e;
    if (!d) return 0;
    while ((e = readdir(d))) if (strstr(e->d_name, ".bgyml")) l[n++] = strdup(e->d_name);
    closedir(d);
#endif
    *names = l;
    return n;
}
static int sobjects(void *u, const char *scene, MlObject **out, size_t *n) {
    (void)u;
    char p[1024]; snprintf(p, sizeof p, "%s/objects/%s.txt", game, scene);
    size_t len; uint8_t *t = slurp(p, &len);
    if (!t) return 0;
    t[len] = 0;
    MlObject *l = calloc(64, sizeof *l); size_t k = 0;
    for (char *line = (char *)t, *next; line && *line && k < 64; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        /* hash actor [dyn] [model PROJECT MODEL] [at x y z] [rot x y z] [sc x y z] */
        char *tok[40]; int nt = 0;
        for (char *w = strtok(line, " \r"); w && nt < 40; w = strtok(NULL, " \r")) tok[nt++] = w;
        if (nt < 2) continue;
        MlObject *o = &l[k++];
        o->hash = strtoull(tok[0], NULL, 16);
        snprintf(o->actor, sizeof o->actor, "%s", tok[1]);
        o->scale[0] = o->scale[1] = o->scale[2] = 1;
        for (int i = 2; i < nt; i++) {
            if (!strcmp(tok[i], "dyn")) o->dynamic = 1;
            else if (!strcmp(tok[i], "model")) snprintf(o->project, sizeof o->project, "%s", tok[i + 1]), snprintf(o->model, sizeof o->model, "%s", tok[i + 2]), i += 2;
            else if (!strcmp(tok[i], "at")) { for (int c = 0; c < 3; c++) o->translate[c] = (float)atof(tok[i + 1 + c]); i += 3; }
            else if (!strcmp(tok[i], "rot")) { for (int c = 0; c < 3; c++) o->rotate[c] = (float)atof(tok[i + 1 + c]); i += 3; }
            else if (!strcmp(tok[i], "sc")) { for (int c = 0; c < 3; c++) o->scale[c] = (float)atof(tok[i + 1 + c]); i += 3; }
        }
    }
    free(t);
    *out = l, *n = k;
    return 1;
}
/* a bone "Head" at (0, 2, 0), no turn; no other */
static int sbone(void *u, const char *project, const char *model, const char *bone, float world[12]) {
    (void)u; (void)project; (void)model;
    if (strcmp(bone, "Head")) return 0;
    memset(world, 0, 48);
    world[0] = world[5] = world[10] = 1; world[7] = 2;
    return 1;
}
static void say(void *u, const char *line) { (void)u; printf("LOG %s\n", line); }

/* one scene's spec: lines of words */
static int spec(const char *path, MlSceneEdits *e) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    memset(e, 0, sizeof *e);
    e->lights = calloc(128, sizeof(MlLight)); e->overrides = calloc(128, sizeof(MlOverride));
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *tok[64]; int nt = 0;
        for (char *t = strtok(line, " \r\n"); t && nt < 64; t = strtok(NULL, " \r\n")) tok[nt++] = t;
        if (!nt) continue;
        if (!strcmp(tok[0], "light")) {   /* light id kind world|object HEX bone key v ... */
            MlLight *l = &e->lights[e->nlights++];
            snprintf(l->id, sizeof l->id, "%s", tok[1]);
            l->kind = !strcmp(tok[2], "point") ? ML_KIND_POINT : !strcmp(tok[2], "spot") ? ML_KIND_SPOT : ML_KIND_RECT;
            l->enabled = 1; l->world = !strcmp(tok[3], "world");
            l->direction[1] = -1; l->color[0] = l->color[1] = l->color[2] = 1; l->intensity = 1; l->range = 10; l->radius = 0.1f; l->inner = 20; l->outer = 40;
            int i = 4;
            if (!l->world) { l->object = strtoull(tok[4], NULL, 16); snprintf(l->bone, sizeof l->bone, "%s", strcmp(tok[5], "-") ? tok[5] : ""); i = 6; }
            for (; i < nt; i++) {
                if (!strcmp(tok[i], "pos")) { for (int k = 0; k < 3; k++) l->position[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "dir")) { for (int k = 0; k < 3; k++) l->direction[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "color")) { for (int k = 0; k < 3; k++) l->color[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "intensity")) l->intensity = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "range")) l->range = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "radius")) l->radius = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "inner")) l->inner = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "outer")) l->outer = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "off")) l->enabled = 0;
            }
        } else if (!strcmp(tok[0], "override")) {   /* override placed GROUP KEY ... | rig KEY BONE SLOT ... | baked */
            MlOverride *o = &e->overrides[e->noverrides++];
            int i;
            if (!strcmp(tok[1], "placed")) { o->source = ML_SRC_PLACED; snprintf(o->group, sizeof o->group, "%s", tok[2]); snprintf(o->key, sizeof o->key, "%s", tok[3]); i = 4; }
            else if (!strcmp(tok[1], "rig")) { o->source = ML_SRC_RIG; snprintf(o->key, sizeof o->key, "%s", tok[2]); snprintf(o->bone, sizeof o->bone, "%s", strcmp(tok[3], "-") ? tok[3] : ""); o->slot = atoi(tok[4]); i = 5; }
            else { o->source = ML_SRC_BAKED; i = 2; }
            for (; i < nt; i++) {
                if (!strcmp(tok[i], "pos")) { o->set |= ML_SET_POSITION; for (int k = 0; k < 3; k++) o->position[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "dir")) { o->set |= ML_SET_DIRECTION; for (int k = 0; k < 3; k++) o->direction[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "color")) { o->set |= ML_SET_COLOR; for (int k = 0; k < 3; k++) o->color[k] = (float)atof(tok[i + 1 + k]); i += 3; }
                else if (!strcmp(tok[i], "intensity")) o->set |= ML_SET_INTENSITY, o->intensity = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "range")) o->set |= ML_SET_RANGE, o->range = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "radius")) o->set |= ML_SET_RADIUS, o->radius = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "inner")) o->set |= ML_SET_INNER, o->inner = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "outer")) o->set |= ML_SET_OUTER, o->outer = (float)atof(tok[++i]);
                else if (!strcmp(tok[i], "disabled")) o->disabled = 1;
            }
        } else if (!strcmp(tok[0], "ambient")) {
            e->ambient.mode = !strcmp(tok[1], "fixed") ? ML_AMBIENT_FIXED : ML_AMBIENT_SKY;
            const int two = nt >= 9;   /* (ambient fixed r g b r g b i: the top colour, then the bottom) */
            for (int k = 0; k < 3; k++) e->ambient.top[k] = (float)atof(tok[2 + k]), e->ambient.bottom[k] = (float)atof(tok[two ? 5 + k : 2 + k]);
            e->ambient.intensity = (float)atof(tok[nt - 1]);
        }
    }
    fclose(f);
    return 1;
}

static void mkdirs(const char *path) {
    char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) if (*p == '/') { *p = 0;
#ifdef _WIN32
        _mkdir(tmp);
#else
        mkdir(tmp, 0777);
#endif
        *p = '/'; }
}

static void dump(const char *out, const char *prefix, const MlFile *f, const char *tag, const char *scene) {
    printf("%s ", tag);
    if (scene[0]) printf("%s ", scene);
    printf("%s %zu %zu %u %d | %s\n", f->rel, f->n, f->old_n, f->entry, f->zs, f->what);
    char path[1500]; snprintf(path, sizeof path, "%s/%s%s", out, prefix, f->rel);
    mkdirs(path);
    FILE *o = fopen(path, "wb");
    if (!o) { printf("CANNOT WRITE %s\n", path); exit(1); }
    fwrite(f->data, 1, f->n, o); fclose(o);
}

static void res_line(void *u, const char *rel, uint32_t entry) { (void)u; printf("RES %s %u\n", rel, entry); }

int main(int argc, char **argv) {
    /* game out spec... */
    game = argv[1];
    const char *out = argv[2];
    const MlSource src = {NULL, sfile, sunzs, slist, sobjects, sbone};
    MlPlan *p = ml_plan_new(&src, say, NULL);
    MlSceneEdits edits[8]; char scenes[8][80]; int ns = 0;
    for (int i = 3; i < argc && ns < 8; i++) {
        const char *base = strrchr(argv[i], '/'); base = base ? base + 1 : argv[i];
        snprintf(scenes[ns], sizeof scenes[ns], "%s", base); *strchr(scenes[ns], '.') = 0;
        if (!spec(argv[i], &edits[ns])) { printf("NOSPEC %s\n", argv[i]); continue; }
        ml_plan_scene(p, scenes[ns], &edits[ns]);
        ns++;
    }
    if (!ml_plan_finish(p)) { puts("PLAN FAILED"); return 1; }
    const MlStats *st = ml_plan_stats(p);
    printf("STATS %u %u %u %u %u %u %u %u %u %u %u %u %u\n", st->scenes_read, st->skipped, st->ambient_scenes, st->fed[0][0], st->fed[0][1], st->fed[1][0], st->fed[1][1],
           st->fed[2][0], st->fed[2][1], st->fed[3][0], st->fed[3][1], st->fed[4][0], st->fed[4][1]);
    for (size_t i = 0; i < ml_plan_count(p); i++) dump(out, "", ml_plan_file(p, i), "FILE", "");
    ml_plan_reserved(p, res_line, NULL);
    for (int i = 0; i < ns; i++) {   /* (what the placement file, the slots and the models are at an open: made again from the edits as they are) */
        MlObject *objs = NULL; size_t no = 0; MlFile *files; size_t nf;
        sobjects(NULL, scenes[i], &objs, &no);
        if (!ml_scene_build(p, scenes[i], &edits[i], objs, no, 0, &files, &nf)) { printf("BUILD FAILED %s\n", scenes[i]); continue; }
        char prefix[200]; snprintf(prefix, sizeof prefix, "dyn/%s/", scenes[i]);
        for (size_t k = 0; k < nf; k++) dump(out, prefix, &files[k], "DFILE", scenes[i]);
        ml_files_free(files, nf);
        free(objs);
    }
    ml_plan_free(p);
    return 0;
}
'''


class Plan:
    def __init__(self, out, lines):
        self.out, self.log, self.files, self.stats, self.dyn, self.reserved = out, [], {}, None, {}, {}
        for line in lines:
            if line.startswith("LOG "):
                self.log.append(line[4:])
            elif line.startswith("STATS "):
                self.stats = [int(x) for x in line.split()[1:]]
            elif line.startswith("RES "):
                _, rel, entry = line.split(" ")
                self.reserved[rel] = int(entry)
            elif line.startswith("FILE ") or line.startswith("DFILE "):
                tag, rest = line.split(" ", 1)
                head, what = rest.split(" | ", 1)
                fields = head.split(" ")
                if tag == "DFILE":
                    scene, fields = fields[0], fields[1:]
                rel, n, old, entry, zs = fields
                item = {"n": int(n), "old": int(old), "entry": int(entry), "zs": int(zs), "what": what}
                if tag == "FILE":
                    item["bytes"] = (out / rel).read_bytes()
                    self.files[rel] = item
                else:
                    item["bytes"] = (out / "dyn" / scene / rel).read_bytes()
                    self.dyn.setdefault(scene, {})[rel] = item
            elif line.startswith("BUILD FAILED"):
                self.log.append(line)
            elif line.strip() and not line.startswith("PLAN"):
                raise SystemExit("unexpected harness output: " + line)

    def doc(self, rel, scene=None):
        return parse((self.dyn[scene][rel] if scene else self.files[rel])["bytes"])

    def has_log(self, *words):
        return any(all(w in l for w in words) for l in self.log)

    def names(self, folder, scene=None):
        return sorted(r for r in (self.dyn[scene] if scene else self.files) if r.startswith(folder))


def r32(n):
    return (n + 31) & ~31


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=None)
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    a.cc = a.cc or c_compiler(a.cxx)
    with tempfile.TemporaryDirectory(prefix="map-lights-build-") as d:
        tmp = Path(d).resolve()
        game = tmp / "game"
        game.mkdir()
        pack = make_game(game)
        exe = tmp / ("plan.exe" if os.name == "nt" else "plan")
        (tmp / "plan.c").write_text(HARNESS, encoding="utf-8")
        extra = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
        srcs = [HOST / n for n in ("map_lights_build.c", "map_lights_ambient.c", "map_lights_files.c", "oot_byml_write.c", "oot_byml.c")]
        cmd = [a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-I", str(HOST), str(tmp / "plan.c")] + [str(s) for s in srcs] + ["-lm", "-o", str(exe)]
        build = subprocess.run(cmd[:1] + ["-fsanitize=address", "-g"] + cmd[1:], capture_output=True, text=True, **extra)
        if build.returncode:
            build = subprocess.run(cmd, capture_output=True, text=True, **extra)
        if build.returncode:
            raise SystemExit("the harness does not compile:\n" + build.stderr)

        def run(name, specs, game_dir=game):
            sd = tmp / ("spec-" + name)
            sd.mkdir()
            paths = []
            for scene, text in specs.items():
                (sd / (scene + ".spec")).write_text(text)
                paths.append(str((sd / (scene + ".spec")).as_posix()))
            out = tmp / ("out-" + name)
            out.mkdir()
            r = subprocess.run([str(exe), str(game_dir.as_posix()), str(out.as_posix())] + paths, capture_output=True, text=True, **extra)
            if r.returncode:
                raise SystemExit("the harness failed (%s):\n%s%s" % (name, r.stdout, r.stderr))
            return Plan(out, r.stdout.splitlines())

        group_a = GFX + "LocationalLightRigGroupSetting/GroupA.game__gfx__LocationalLightRigGroupSetting.bgyml"
        group_b = GFX + "LocationalLightRigGroupSetting/GroupB.game__gfx__LocationalLightRigGroupSetting.bgyml"
        spot_dir, point_dir = GFX + "LocationalLightRigSpotSetting/", GFX + "LocationalLightRigPointSetting/"
        pspot_dir, ppoint_dir = GFX + "LocationalLightSpotSetting/", GFX + "LocationalLightPointSetting/"
        place_dir = GFX + "LocationalLightScenePlacement/"
        banc = "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml"
        own_placement = lambda scene: place_dir + "%s_ML.game__gfx__LocationalLightScenePlacement.bgyml" % scene
        slot_rel = lambda scene, spot, nn: (pspot_dir if spot else ppoint_dir) + "ML_%s_%02d.game__gfx__LocationalLight%sSetting.bgyml" % (scene, nn, "Spot" if spot else "Point")
        rel_of = lambda ref: ref.replace("Work/", "", 1)[:-5] + ".bgyml"

        # ---- the scenes of the game: every one has its own placement file named by its settings file, and a reserve in the size table
        p = run("none", {})
        check(set(p.reserved) >= {own_placement(s_) for s_ in ("SceneA", "SceneB", "SceneC", "SceneD", "SceneE")}, "a reserved entry for each scene's placement file")
        check(len(p.reserved) == 5 * (1 + 2 * 64), "and 64 slots of each kind in each scene: %d entries" % len(p.reserved))
        check(p.reserved[slot_rel("SceneA", 1, 0)] == r32(1024) + 5128 and p.reserved[slot_rel("SceneA", 0, 63)] == r32(1024) + 5112, "a slot's entry by the placed settings' rules")
        check(p.reserved[own_placement("SceneA")] > r32(1000) + 5112, "the placement file's reserve is for its largest")
        for s_ in ("SceneA", "SceneB", "SceneC", "SceneD", "SceneE"):
            check(p.doc(banc % s_)["LocationalLightScenePlacement"].endswith("%s_ML.game__gfx__LocationalLightScenePlacement.gyml" % s_), "%s's settings file names its own placement file" % s_)
        check(p.doc(banc % "SceneB")["$parent"].endswith("SceneA.game__banc__GameBancParam.gyml"), "a scene's settings file keeps its parent")
        for kind in (pspot_dir + "ML_SpareSpot.game__gfx__LocationalLightSpotSetting.bgyml", ppoint_dir + "ML_SparePoint.game__gfx__LocationalLightPointSetting.bgyml"):
            check(kind in p.files and p.doc(kind)["Intensity"] == 0, "the spare setting " + kind.split("/")[-1] + " has intensity 0")

        # ---- a. lights fixed to a placed object that moves (the dynamic list): rig lights, at the start
        p = run("rig", {"SceneA": """
light u1 spot object 1111 Root pos 0 1.5 0 dir 0 -1 0 color 1 0.5 0.25 intensity 2 range 6 radius 0.2 inner 15 outer 35
light u2 point object 2222 - pos 1 2 3 color 0.2 0.4 0.6 intensity 1 range 3
light u3 spot object 9999 Root
light u4 rect world
light u5 spot object 3333 Root off
light u7 spot object 1111 Root pos 0 1.5 0 dir 0 -1 0 color 1 0.5 0.25 intensity 2 range 6 radius 0.2 inner 15 outer 35
"""})
        doc = p.doc(group_a)
        entries = doc["LightRigSettingList"]
        check(len(entries) == 2 + 3, "the group file has the 2 shipped entries and our 3: %d %r" % (len(entries), p.log))
        spot = [e for e in entries[2:] if "SpotLightRigSetting" in e]
        point = [e for e in entries[2:] if "PointLightRigSetting" in e]
        check(len(spot) == 2 and len(point) == 1, "two spot entries and a point entry of ours")
        e = [x for x in spot if x["InstanceID"] == 0x1111][0]
        check(e["BonePrefix"] == "Root" and e["IsEnableExclusiveBind"] and e["IsExactMatchBoneName"] and e["LightType"] == SPOT and e["RefineType"] == INSTANCE, "the entry's keys: %r" % e)
        check(e["SpotLightRigHash"] == murmur(e["SpotLightRigSetting"]), "the setting's hash is the hash of its reference string")
        setting_rel = rel_of(e["SpotLightRigSetting"])
        check(setting_rel in p.files, "the setting file is made at " + setting_rel)
        s = p.doc(setting_rel)
        check(s["Intensity"] == 2 and s["InnerAngle"] == 15 and s["OuterAngle"] == 35 and not s["IsUseColorTemperature"] and s["SourceAttenuationDistance"] == 6, "the setting's values are the editor's: %r" % s)
        check("Range" not in s and "range" not in s, "no range is written: the game derives it")
        check(s["Color"]["R"] == 1 and abs(s["Color"]["G"] - 0.5) < 1e-6 and s["PositionOffset"]["Y"] == 1.5 and s["Latitude"] == 0 and abs(s["SourceRadius"] - 0.2) < 1e-6, "colour, offset, angles, radius")
        check(p.files[setting_rel]["entry"] == r32(p.files[setting_rel]["n"]) + 5160, "a rig spot setting's size table entry")
        pe = point[0]
        check(pe["BonePrefix"] == "Root" and pe["LightType"] == POINT and pe["PointLightRigHash"] == murmur(pe["PointLightRigSetting"]), "the point entry (no bone given: Root): %r" % pe)
        prel = rel_of(pe["PointLightRigSetting"])
        check("RigPointSetting" in prel and p.files[prel]["entry"] == r32(p.files[prel]["n"]) + 5128, "a rig point setting's size table entry")
        check(p.files[group_a]["entry"] == r32(p.files[group_a]["n"]) + 5096 + 160 * 5, "the group file's size table entry")
        check(group_b not in p.files, "a group file the plan did not change is not made")
        check(spot[0]["SpotLightRigSetting"] == spot[1]["SpotLightRigSetting"] and len(p.names(spot_dir + "ML_")) == 1, "equal settings are one file")
        check(p.has_log("light u3", "not in the scene"), "the missing object is named in the log")
        check(p.has_log("light u4", "rectangle"), "a rectangle light is left out and said")
        check(p.has_log("light u5", "switched off"), "a switched-off light is said")
        check(p.has_log("light u1", "moving object", "not live"), "a rig light is said to need a restart")
        check(p.stats[3] == 1 and p.stats[4] == 2, "stats: one point and two spots fed on objects: %r" % p.stats)
        again = run("rig2", {"SceneA": (tmp / "spec-rig" / "SceneA.spec").read_text()})
        check(all(again.files[k]["bytes"] == v["bytes"] for k, v in p.files.items()) and set(again.files) == set(p.files), "the same input makes the same bytes")

        # ---- b. changes to the game's lights on objects
        p = run("edit", {"SceneA": """
override rig instance:0000000000001111 Root 1 intensity 7 color 0.1 0.2 0.3
override rig actor:TestLamp Root 1 disabled
override rig actor:TestTorch Flame 0 radius 2
override rig actor:Nobody Root 1 disabled
override rig instance:0000000000001111 Root 2 disabled
override baked
"""})
        doc = p.doc(group_a)
        shipped_inst = doc["LightRigSettingList"][1]
        check(shipped_inst["InstanceID"] == 0x1111 and "ML_" in shipped_inst["SpotLightRigSetting"] and shipped_inst["SpotLightRigHash"] == murmur(shipped_inst["SpotLightRigSetting"]), "the instance's entry names our setting")
        s = p.doc(rel_of(shipped_inst["SpotLightRigSetting"]))
        check("$parent" not in s and abs(s["Intensity"] - 7) < 1e-6 and abs(s["Color"]["B"] - 0.3) < 1e-6 and s["InnerAngle"] == 10 and s["OuterAngle"] == 30, "the changed setting has the shipped values (its parent merged) and the change: %r" % s)
        check(spot_dir + "Shipped2.game__gfx__LocationalLightRigSpotSetting.bgyml" not in p.files, "the shipped setting is not among the files")
        added = [e for e in doc["LightRigSettingList"][2:] if "SpotLightRigSetting" in e]
        check(sorted(e["InstanceID"] for e in added) == [0x1111, 0x2222], "an actor's entry: one entry for each placement of the actor in the scene: %r" % [e["InstanceID"] for e in added])
        check(all(e["IsEnableExclusiveBind"] and e["RefineType"] == INSTANCE and e["BonePrefix"] == "Root" and e["LightType"] == SPOT for e in added), "their keys")
        off = p.doc(rel_of(added[0]["SpotLightRigSetting"]))
        check(off["Intensity"] == 0 and off["OuterAngle"] == 30, "disabled is the game's off form: Intensity 0, the rest as shipped")
        docb = p.doc(group_b)
        torch = [e for e in docb["LightRigSettingList"] if e.get("InstanceID") == 0x4444]
        check(len(torch) == 1 and torch[0]["BonePrefix"] == "Flame" and torch[0]["LightType"] == POINT and "PointLightRigSetting" in torch[0], "a point actor entry's expansion")
        check(p.doc(rel_of(torch[0]["PointLightRigSetting"]))["SourceRadius"] == 2, "its setting")
        check(p.has_log("actor:Nobody", "no such entry"), "an entry that is not there is said")
        check(p.has_log("amplifier"), "an amplifier slot is said")
        check(p.has_log("baked"), "a baked light's override is said")
        check(p.files[group_b]["entry"] == r32(p.files[group_b]["n"]) + 5096 + 160 * 2, "group B's entry")

        # ---- c. placed lights: a light fixed to the world or to an object of the static list, the spares, the changes to the game's placed lights
        p = run("placed", {"SceneA": """
light w1 spot world pos 10 20 30 dir 0 -1 0 color 1 0.5 0.25 intensity 3 range 4 radius 0.3 inner 10 outer 20
light w2 point world pos 1 1 1 color 0.5 0.5 0.5 intensity 2 range 4 radius 0.25
light u8 spot object 3333 - pos 0 1 0 dir 0 -1 0 intensity 5 range 1 inner 5 outer 30
light u9 point object 5555 Head pos 0 0 0 intensity 7
light ubad point object 5555 Nowhere pos 0 0 0
light utoolonguuuuuuuuuuuuuuuuuuuuuuuuuuuu point world
override placed GrpX Lamp1 intensity 9 pos 5 5 5 dir 0 0 1
override placed GrpY Lamp3 color 1 0 0 disabled
override placed GrpX Amp1 intensity 1
override placed GrpX Nope intensity 1
""", "SceneD": "light w9 point world pos 3 3 3\n"})
        check(set(p.dyn) == {"SceneA", "SceneD"}, "files are made for the scenes asked")
        rel = own_placement("SceneA")
        doc = p.doc(rel, "SceneA")
        groups = doc["GroupSetting"]
        check(set(groups) == {"GrpX", "GrpY", "LongshotMapLights"} and doc["Hash"] == 77 and "$parent" not in doc, "the game's groups (its parent's too) and ours: %r" % list(groups))
        mine = groups["LongshotMapLights"]["PlacementSetting"]
        users = {"ML_SceneA_w1", "ML_SceneA_w2", "ML_SceneA_u8", "ML_SceneA_u9"}
        spares = {"ML_SceneA_Spare%s%02d" % (k, i) for k in ("Spot", "Point") for i in range(16)}
        check(set(mine) == users | spares, "our four lights and the 32 spares, by the names of the header: %r" % sorted(set(mine) ^ (users | spares)))
        for name, entry in mine.items():
            check(entry["SearchHash"] == name and entry["RandomHash"] == murmur(name), "%s: its SearchHash is its name, its RandomHash the hash of it" % name)
        w1 = mine["ML_SceneA_w1"]
        check(w1["Position"] == {"X": 10, "Y": 20, "Z": 30} and w1["LightType"] == SPOT and w1["Latitude"] == 0 and w1["Longitude"] == 0, "a world spot's place and axis: %r" % w1)
        check("LightType" not in mine["ML_SceneA_w2"] and "PointLightSetting" in mine["ML_SceneA_w2"] and "SpotLightSetting" not in mine["ML_SceneA_w2"], "a plain point light has no LightType")
        u8 = mine["ML_SceneA_u8"]   # (the wall: at (10, 0, 0), a quarter turn about z, scale 2: the point (0, 1, 0) is 2 up, turned to (-2, 0, 0) before the move)
        check(all(abs(u8["Position"][k] - v) < 1e-4 for k, v in (("X", 8), ("Y", 0), ("Z", 0))), "a light on a static object: the transform applied (R = Rz Ry Rx, scale, then the move): %r" % u8["Position"])
        check(abs(u8["Latitude"] - 90) < 1e-3 and abs(u8["Longitude"] - 90) < 1e-3, "its axis turned with the object: down becomes along +x: %r %r" % (u8["Latitude"], u8["Longitude"]))
        u9 = mine["ML_SceneA_u9"]
        check(all(abs(u9["Position"][k] - v) < 1e-4 for k, v in (("X", 0), ("Y", 2), ("Z", 0))), "a light on a bone: the bone's rest pose first: %r" % u9["Position"])
        sp = mine["ML_SceneA_SpareSpot00"]
        check(sp["Position"]["Y"] == -10000 and sp["SpotLightSetting"].endswith("ML_SpareSpot.game__gfx__LocationalLightSpotSetting.gyml") and mine["ML_SceneA_SparePoint15"]["PointLightSetting"].endswith("ML_SparePoint.game__gfx__LocationalLightPointSetting.gyml"),
              "a spare is far away and names the shared spare setting")
        setting = p.doc(slot_rel("SceneA", 1, 0), "SceneA")
        check(w1["SpotLightSetting"] == "Work/" + slot_rel("SceneA", 1, 0)[:-6] + ".gyml" and setting["Intensity"] == 3 and setting["SourceAttenuationDistance"] == 4 and setting["InnerAngle"] == 10 and setting["OuterAngle"] == 20
              and abs(setting["SourceRadius"] - 0.3) < 1e-6 and setting["Color"]["G"] == 0.5 and not setting["IsUseColorTemperature"], "slot 0: the editor's values as they are: %r" % setting)
        check(p.doc(slot_rel("SceneA", 0, 1), "SceneA")["Intensity"] == 2 and p.doc(slot_rel("SceneA", 1, 2), "SceneA")["Intensity"] == 5 and p.doc(slot_rel("SceneA", 0, 3), "SceneA")["Intensity"] == 7, "the next lights take the next slots, by kind")
        lamp1 = groups["GrpX"]["PlacementSetting"]["Lamp1"]
        check(lamp1["Position"] == {"X": 5, "Y": 5, "Z": 5} and lamp1["Latitude"] == 90 and lamp1["Longitude"] == 0 and lamp1["SpotLightSetting"].endswith("ML_SceneA_48.game__gfx__LocationalLightSpotSetting.gyml"),
              "an override moved and re-pointed the shipped light at a slot of the changes: %r" % lamp1)
        check(p.doc(slot_rel("SceneA", 1, 48), "SceneA")["Intensity"] == 9, "its setting")
        lamp3 = groups["GrpY"]["PlacementSetting"]["Lamp3"]
        check(p.doc(slot_rel("SceneA", 0, 49), "SceneA")["Intensity"] == 0 and lamp3["PointLightSetting"].endswith("ML_SceneA_49.game__gfx__LocationalLightPointSetting.gyml"), "the parent's light, disabled: Intensity 0")
        check(groups["GrpX"]["PlacementSetting"]["Lamp2"]["PointLightSetting"].endswith("PlacedPoint.game__gfx__LocationalLightPointSetting.gyml"), "a light nobody changed keeps its setting")
        check(p.dyn["SceneA"][rel]["entry"] > r32(p.dyn["SceneA"][rel]["n"]) + 5112 and p.dyn["SceneA"][rel]["n"] < p.reserved[rel], "the file fits the reserve (%d of %d)" % (p.dyn["SceneA"][rel]["entry"], p.reserved[rel]))
        check(all(f["n"] <= 1024 for r_, f in p.dyn["SceneA"].items() if "ML_SceneA_" in r_), "every slot setting fits its slot")
        check(p.has_log("Amp1", "amplifier") and p.has_log("Nope", "no such placed light"), "an amplifier and a missing light are said")
        check(p.has_log("light ubad", "bone"), "a bone the model lacks is said")
        check(p.has_log("utoolong", "longer than"), "an id that is too long is said")
        dd = p.dyn["SceneD"][own_placement("SceneD")]
        check(len(parse(dd["bytes"])["GroupSetting"]["LongshotMapLights"]["PlacementSetting"]) == 33, "a scene that names no placement file gets one of its own: the light and the spares")
        check(rel not in p.files, "the placement file is not among the files of the start")

        # ---- c2. no edits at all: the spares alone
        p = run("spares", {"SceneC": "light only world pos 0 0 0 off\n"})
        sc = parse(p.dyn["SceneC"][own_placement("SceneC")]["bytes"])["GroupSetting"]
        check(set(sc["LongshotMapLights"]["PlacementSetting"]) == {"ML_SceneC_Spare%s%02d" % (k, i) for k in ("Spot", "Point") for i in range(16)} and set(sc) == {"GrpX", "GrpY", "LongshotMapLights"},
              "a scene with nothing but the spares: the game's lights and our 32 spares")

        # ---- d. the ambient
        p = run("ambient", {"SceneA": "ambient fixed 0.25 0.5 0.75 1.5\n", "SceneC": "ambient fixed 0.25 0.5 0.75 1.5\n", "SceneD": "ambient fixed 0.1 0.1 0.1 1\n", "SceneE": "ambient sky 0 0 0 1\n"})
        pk = p.files["Pack/EnvPalette.pack.zs"]
        check(pk["zs"] == 1 and pk["old"] == len(sarc(pack)) and pk["entry"] == r32(pk["n"]) + 312, "the pack is served as a frame, its entry by the rule r32 + 312")
        after = sarc_read(pk["bytes"])
        check(all(after[k] == v for k, v in pack.items()), "every file the pack had is in it, byte for byte")
        new = sorted(set(after) - set(pack))
        check(any("PalNoon_ML" in n for n in new) and any("PalNight_ML" in n for n in new) and any("T1_ML" in n for n in new) and any("T2_ML" in n for n in new) and any("FixedYes_ML" in n for n in new), "palettes and tables of ours: " + ", ".join(new))
        check(not any("FixedNo_ML" in n for n in new), "a fixed palette that does not overwrite is not copied")
        noon = [n for n in new if "PalNoon_ML" in n]
        nights = [n for n in new if "PalNight_ML" in n]
        check(len(noon) == 2 and len(nights) == 2, "two tags (SceneA and C share one, D has one; E asked for none): %r" % noon)
        tag = [n for n in noon if parse(after[n])["HemiLightColorTop"]["R"] == 0.25][0]
        tagid = tag.split("_ML")[1][:8]
        d = parse(after[tag])
        check(d["HemiLightColorTop"] == {"R": 0.25, "G": 0.5, "B": 0.75, "A": 1.0} and d["HemiLightColorBottom"] == d["HemiLightColorTop"] and abs(d["HemiLightIntensity"] - 3.0) < 1e-6 and d["AmbientIntensity"] == 1,
              "a palette: both colours, the intensity scaled by the ambient's (2 x 1.5), the rest kept: %r" % d)
        night = parse(after[[n for n in nights if tagid in n][0]])
        check(abs(night["HemiLightIntensity"] - 0.75) < 1e-6 and "$parent" not in night and night["HemiLightColorTop"]["G"] == 0.5, "a palette with a parent is flattened: %r" % night)
        fx = parse(after[[n for n in new if "FixedYes_ML" in n][0]])
        check(abs(fx["HemiLightIntensity"] - 4.5) < 1e-6 and "HemiLightColorTop" not in fx, "a fixed palette that overwrites: its intensity scaled")
        t1 = parse(after[[n for n in new if "T1_ML" in n and tagid in n][0]])
        check(all("PalNoon_ML" in r["EnvPalette"] or "PalNight_ML" in r["EnvPalette"] for r in t1["TimeTableArray"]) and t1["TimeTableArray"][0]["Hour"] == 6, "a time table names our palettes and keeps its hours")
        t2 = parse(after[[n for n in new if "T2_ML" in n and tagid in n][0]])
        check("$parent" not in t2 and len(t2["TimeTableArray"]) == 2 and t2["MainLight_Azimuth"] == 9, "a table with a parent is flattened")
        wa = p.doc("WorldMgr/WorldParam/SceneA_ML.game__wm__WorldParam.bgyml")
        check("T1_ML" in wa["BasePalette_Bluesky"] and wa["BasePalette_Bluesky"] == wa["BasePalette_Cloudy"] and "PalNoon_ML" in wa["DefaultEnvPalette"] and "FixedYes_ML" in wa["IndoorFixedEnvPalette"]
              and "T2_ML" in wa["ConditionEnvTimePalette"][0]["BasePalette_Bluesky"] and wa["MainLightAzimuth"] == 1.5 and wa["Name"] == "w" and "$parent" not in wa, "the scene's own world parameters: %r" % wa)
        wc = p.doc("WorldMgr/WorldParam/SceneC_ML.game__wm__WorldParam.bgyml")
        check(wc["BasePalette_Bluesky"] == wa["BasePalette_Bluesky"] and wc["IndoorFixedEnvPalette"].endswith("FixedNo.game__wm__ResFixedEnvPalette.gyml"), "the same ambient in a second scene: the same copies")
        a_doc = p.doc(banc % "SceneA")
        check(a_doc["WorldMgrName"].endswith("SceneA_ML.game__wm__WorldParam.gyml") and a_doc["LocationalLightScenePlacement"].endswith("SceneA_ML.game__gfx__LocationalLightScenePlacement.gyml"), "A's settings file names its world parameters and its placement file")
        b_doc = p.doc(banc % "SceneB")
        check(b_doc["WorldMgrName"].endswith("WA.game__wm__WorldParam.gyml") and b_doc["LocationalLightScenePlacement"].endswith("SceneB_ML.game__gfx__LocationalLightScenePlacement.gyml"), "B takes the world from A: it keeps the old one: %r" % b_doc)
        check("WorldMgrName" not in p.doc(banc % "SceneE") or p.doc(banc % "SceneE")["WorldMgrName"].endswith("WE.game__wm__WorldParam.gyml"), "E has a world of its own: still its own")
        check("WorldMgr/WorldParam/SceneE_ML.game__wm__WorldParam.bgyml" not in p.files and p.has_log("SceneE", "sky_average"), "sky_average is said and fed nothing")
        check(p.stats[2] == 3, "three scenes' ambient fed: %r" % p.stats)
        check(not [k for k in p.files if "WA.game" in k or "WC.game" in k or "T1.game" in k or "PalNoon.game" in k], "no shipped palette, table or world parameter file is among the files")
        p = run("ambient2", {"SceneD": "ambient fixed 0.9 0.8 0.7 0.1 0.2 0.3 1\n"})
        two = sarc_read(p.files["Pack/EnvPalette.pack.zs"]["bytes"])
        d = parse(two[[n for n in two if "PalNoon_ML" in n][0]])
        check(abs(d["HemiLightColorTop"]["R"] - 0.9) < 1e-6 and abs(d["HemiLightColorBottom"]["B"] - 0.3) < 1e-6 and abs(d["HemiLightColorBottom"]["R"] - 0.1) < 1e-6, "the palette has the top colour and the bottom colour as given: %r" % d)

        # ---- e. limits
        many = "".join("light w%d point world pos %d 0 0\n" % (i, i) for i in range(60))
        p = run("limit", {"SceneA": many})
        mine = p.doc(own_placement("SceneA"), "SceneA")["GroupSetting"]["LongshotMapLights"]["PlacementSetting"]
        check(len(mine) == 48 + 32 and p.has_log("48 lights of ours"), "at most 48 lights of ours in a scene (and the spares), the rest said: %d" % len(mine))
        check(len(p.dyn["SceneA"][own_placement("SceneA")]["bytes"]) <= p.reserved[own_placement("SceneA")], "the largest file fits what is reserved for it")
        game2 = tmp / "game2"
        game2.mkdir()
        make_game(game2, world_lights=3 + 8 + 2)   # (a pool of 13: 3 entries, 8 margin: room for 2)
        rigs = "".join("light r%d point object 1111 Root pos %d 0 0\n" % (i, i) for i in range(5))
        p = run("pool", {"SceneA": rigs}, game2)
        entries = p.doc(group_a)["LightRigSettingList"]
        check(len(entries) == 2 + 2 and sum(1 for l in p.log if "rig pool" in l) == 3, "the rig pool: two entries, three left out and said: %d, %r" % (len(entries), p.log))
        p = run("noobjects", {"SceneZ": "light z1 spot object 1111 Root\n"})
        check(p.has_log("placement lists cannot be read") or p.has_log("SceneZ"), "a scene whose placement lists cannot be read is skipped, said")
    print("PASS: the planner feeds placed lights (the world's and the static objects'), the spares and slots, rig lights, changes to the game's lights and a fixed ambient on an "
          "invented game; its refusals, limits and size table entries hold, and the same input makes the same bytes")


if __name__ == "__main__":
    main()
