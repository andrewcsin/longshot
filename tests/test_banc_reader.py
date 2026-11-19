"""A map's placed objects for the map editor (host/oot_banc.c, host/oot_byml.c, host/oot_romfs.c): the scene's settings, the two
placement lists and each distinct actor's model, read through the host's file layer, mods first.

No game file: a RomFS folder is made here with invented names, in both byte orders: the scene's settings (a BYML with a
$parent), the two lists (BYML in zstd frames made with a dictionary of a Pack/ZsDic.pack.zs of this test's making: a frame
that needs its dictionary does not decode without it, so a list read with the wrong one is refused), and actor packs (SARC
of parameter files with $parent chains, a model info reached through the actor's ModelInfoRef). The host's file layer is
stubbed (the RomFS folder, and one actor pack that only a "mod" has). The reader finds every entry (Gyaml, the 64-bit or
32-bit Hash, Translate, Rotate, Scale, Name, the list), takes a parent's value where the child has none, counts the entries
and packs it could not read, and gives each actor its model project, its model and whether the model's file is there. Then
each input is cut at every length (the file itself, and its content in a frame that is whole) and the scene loaded again:
a clean refusal or a table whose entries all hold together, with the sanitizer where the compiler has it.
host/hos_main.c, nx2/build.py, gpu/vk/switches.def and docs/development.md are checked in their source for the switch.

    python -I -B tests/test_banc_reader.py [--cc gcc]
"""
import argparse
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

import zstandard

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]


class U32(int):
    pass


class U64(int):
    pass


def u24(v, be):
    return v.to_bytes(3, "big" if be else "little")


def pad4(b):
    return b + b"\0" * (-len(b) % 4)


def byml(root, be):
    """A BYML (version 7) of a dictionary: str, bool, int (s32), U32, U64, float (f32), list and dict values"""
    e = ">" if be else "<"
    keys, strs = set(), set()

    def walk(v):
        if isinstance(v, dict):
            keys.update(v)
            for x in v.values():
                walk(x)
        elif isinstance(v, list):
            for x in v:
                walk(x)
        elif isinstance(v, str):
            strs.add(v)
    walk(root)
    keys, strs = sorted(keys), sorted(strs)

    def table(items):
        head = 4 + 4 * (len(items) + 1)
        offs, at = [], head
        for s in items:
            offs.append(at)
            at += len(s.encode()) + 1
        offs.append(at)
        body = b"".join(s.encode() + b"\0" for s in items)
        return pad4(bytes([0xc2]) + u24(len(items), be) + b"".join(struct.pack(e + "I", o) for o in offs) + body)

    out = bytearray(16)
    key_at = len(out)
    out += table(keys)
    str_at = len(out)
    out += table(strs)

    def enc(v):
        if isinstance(v, bool):
            return 0xd0, int(v)
        if isinstance(v, str):
            return 0xa0, strs.index(v)
        if isinstance(v, U32):
            return 0xd3, int(v)
        if isinstance(v, U64):
            at = len(out)
            out.extend(struct.pack(e + "Q", int(v)))
            return 0xd5, at
        if isinstance(v, int):
            return 0xd1, v & 0xffffffff
        if isinstance(v, float):
            return 0xd2, struct.unpack(e + "I", struct.pack(e + "f", v))[0]
        if isinstance(v, list):
            kids = [enc(x) for x in v]
            out.extend(b"\0" * (-len(out) % 4))
            at = len(out)
            out.extend(pad4(bytes([0xc0]) + u24(len(kids), be) + bytes(t for t, _ in kids)))
            out.extend(b"".join(struct.pack(e + "I", w) for _, w in kids))
            return 0xc0, at
        kids = sorted((keys.index(k), enc(x)) for k, x in v.items())
        out.extend(b"\0" * (-len(out) % 4))
        at = len(out)
        out.extend(bytes([0xc1]) + u24(len(kids), be))
        for k, (t, w) in kids:
            out.extend(u24(k, be) + bytes([t]) + struct.pack(e + "I", w))
        return 0xc1, at
    _, root_at = enc(root)
    out[0:16] = (b"BY" if be else b"YB") + struct.pack(e + "HIII", 7, key_at, str_at, root_at)
    return bytes(out)


def sarc(files, be):
    """A SARC of {name: bytes}"""
    e = ">" if be else "<"
    names = b""
    name_off = {}
    for n in files:
        name_off[n] = len(names)
        names += pad4(n.encode() + b"\0")
    sfat = b"SFAT" + struct.pack(e + "HHI", 12, len(files), 0x65)
    data, nodes = b"", b""
    for n, body in files.items():
        start = len(data)
        data += pad4(body)
        nodes += struct.pack(e + "IIII", 0, 0x01000000 | (name_off[n] // 4), start, start + len(body))
    sfnt = b"SFNT" + struct.pack(e + "HH", 8, 0) + names
    data_at = 0x14 + len(sfat) + len(nodes) + len(sfnt)
    data_at += -data_at % 8
    head = b"SARC" + struct.pack(e + "H", 0x14) + (b"\xfe\xff" if be else b"\xff\xfe")
    head += struct.pack(e + "IIHH", data_at + len(data), data_at, 0x100, 0)
    out = head + sfat + nodes + sfnt
    return out + b"\0" * (data_at - len(out)) + data


def frame(data, dictionary=None):
    """One zstd frame with its content size and checksum, made with a raw-content dictionary (or none)"""
    d = zstandard.ZstdCompressionDict(dictionary, dict_type=zstandard.DICT_TYPE_RAWCONTENT) if dictionary else None
    return zstandard.ZstdCompressor(level=3, dict_data=d, write_checksum=True).compress(data)


# ---- the invented scene

SCENE = "TestScene_Adult"
STATIC = [
    {"Gyaml": "Actor_Tree", "Hash": U64(0x8000000000000001), "Translate": [1.0, 2.0, 3.0], "Rotate": [0.5, 0.25, 0.0],
     "Scale": [2.0, 2.0, 2.0], "Name": "treeA", "SRTHash": U32(77)},
    {"Gyaml": "Actor_Tree", "Hash": U64(0x10), "Translate": [-4.0, 5.5, 6.0]},
    {"Gyaml": "Actor_Area", "Hash": U32(0x20)},
    {"Gyaml": "Mod_Actor", "Hash": 5, "Scale": [1, 2, 3]},   # (an s32 hash; whole numbers as the scale)
    {"Gyaml": "Actor_Tree"},    # (no Hash: not an entry)
    7,                          # (not a dictionary: not an entry)
]
DYNAMIC = [
    {"Gyaml": "Actor_Tree", "Hash": U64(0x30), "Translate": [7.0, 8.0, 9.0], "Name": "dynTree"},
    {"Gyaml": "Actor_Child", "Hash": U64(0x8000000000000001), "Translate": [0.0, 0.0, 0.0], "Scale": [1.0, 3.0, 1.0]},
    {"Gyaml": "Actor_Gone", "Hash": U64(0x50)},      # (its pack is not there)
    {"Gyaml": "Actor_Orphan", "Hash": U64(0x60)},    # (its model info is not in its pack)
    {"Gyaml": "Actor_NoFile", "Hash": U64(0x70)},    # (a model whose file is not there)
]
ACTOR = "Actor/%s.engine__actor__ActorParam.bgyml"
INFO = "Component/ModelInfo/%s.engine__component__ModelInfo.bgyml"


def actor_files(ref, extra=None):
    files = {ACTOR % "X": {"Components": {"ModelInfoRef": "?" + INFO % ref}} if ref else {"Components": {"PhysicsRef": "?p"}}}
    files.update(extra or {})
    return files


def packs(be):
    """{actor name: {file name: BYML bytes}}"""
    def pack(name, files):
        out = {}
        for n, v in files.items():
            out[ACTOR % name if n == ACTOR % "X" else n] = byml(v, be)
        return out
    return {
        "Actor_Tree": pack("Actor_Tree", {
            ACTOR % "Actor_Tree": {"$parent": "Work/Actor/Base_Prop.engine__actor__ActorParam.gyml", "Components": {"LODRef": "?l"}},
            ACTOR % "Base_Prop": {"Components": {"ModelInfoRef": "?" + INFO % "tree", "PhysicsRef": "?p"}},
            INFO % "tree": {"$parent": "Work/Component/ModelInfo/base.engine__component__ModelInfo.gyml", "FmdbName": "ModelA"},
            INFO % "base": {"ModelProjectName": "ProjA", "FmdbName": "Wrong"}}),
        "Actor_Area": pack("Actor_Area", actor_files(None)),
        "Mod_Actor": pack("Mod_Actor", actor_files("m", {INFO % "m": {"ModelProjectName": "ProjM", "FmdbName": "ModelM"}})),
        "Actor_Child": pack("Actor_Child", actor_files("c", {INFO % "c": {"ModelProjectName": "ProjA", "FmdbName": "ModelC"}})),
        "Actor_Orphan": pack("Actor_Orphan", actor_files("missing")),
        "Actor_NoFile": pack("Actor_NoFile", actor_files("z", {INFO % "z": {"ModelProjectName": "ProjZ", "FmdbName": "ModelZ"}})),
    }


def settings(be):
    child = {"$parent": "Work/Banc/GameBancParam/TestScene.game__banc__GameBancParam.gyml",
             "Banc": {"Main": "Work/Banc/Scene/TestLoc/TestScene_Adult.bcett.json"}, "EnvSetName": "EnvTest",
             "WorldAabbMax": {"X": 10.5, "Y": 20.5, "Z": 30.5}}
    parent = {"Banc": {"Main": "Work/Banc/Scene/WrongLoc/TestScene.bcett.json"}, "WorldMgrName": "Work/WorldMgr/Test.gyml",
              "EnvSetName": "EnvParent", "LocationalLightScenePlacement": "Work/Light/T.gyml", "TerrainSceneName": "Terr_01",
              "WorldAabbMin": {"X": -1000, "Y": -1000, "Z": -1000}, "WorldAabbMax": {"X": 1, "Y": 1, "Z": 1}}
    return byml(child, be), byml(parent, be)


def lists(be):
    static = {"Actors": STATIC, "FilePath": "Work/Banc/Scene/TestLoc/TestScene_Adult.bcett.json", "AiGroups": [[U64(1)]],
              "PhiveHeader": {"PlacementGroups": []}}
    return byml(static, be), byml({"Actors": DYNAMIC, "FilePath": "x"}, be)


class Rom:
    """One RomFS folder (and a mod's file) made for a byte order, with the dictionaries' contents and the inputs to cut"""

    def __init__(self, base, be):
        self.dir = base / ("rom_be" if be else "rom_le")
        self.mod = base / ("mod_be" if be else "mod_le") / "Mod_Actor.pack.zs"
        self.be = be
        static, dynamic = lists(be)
        child, parent = settings(be)
        pk = {n: sarc(f, be) for n, f in packs(be).items()}
        self.dict_list = static + dynamic + b"Actors Gyaml Hash Translate Rotate Scale Name FilePath" * 4
        self.dict_pack = b"".join(pk.values()) + b"Components ModelInfoRef ModelProjectName FmdbName $parent" * 4
        self.dict_zs = b"the-zs-dictionary-of-the-test" * 8
        self.static, self.dynamic, self.child, self.parent, self.packs = static, dynamic, child, parent, pk
        zsdic = sarc({"zs.zsdic": self.dict_zs, "bkprb.zsdic": b"the-bkprb-one" * 4, "bcett.byml.zsdic": self.dict_list,
                      "pack.zsdic": self.dict_pack}, False)
        self.files = {
            "Pack/ZsDic.pack.zs": frame(zsdic),
            "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % SCENE: child,
            "Banc/GameBancParam/TestScene.game__banc__GameBancParam.bgyml": parent,
            "Banc/TestLoc/%s_Static.bcett.byml.zs" % SCENE: frame(static, self.dict_list),
            "Banc/TestLoc/%s_Dynamic.bcett.byml.zs" % SCENE: frame(dynamic, self.dict_list),
            "Pack/Actor/Mod_Actor.pack.zs": b"not a frame: the mod's file is the one read",
            "Model/ProjA.ModelA.bfres.zs": b"m", "Model/ProjA.ModelC.bfres.zs": b"m", "Model/ProjM.ModelM.bfres.zs": b"m",
        }
        for n, data in pk.items():
            if n != "Mod_Actor":
                self.files["Pack/Actor/%s.pack.zs" % n] = frame(data, self.dict_pack)
        for rel, data in self.files.items():
            path = self.dir / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.mod.parent.mkdir(parents=True, exist_ok=True)
        self.mod.write_bytes(frame(pk["Mod_Actor"], self.dict_pack))

    def inputs(self):
        """(file in the RomFS, its content or None when it is not a frame, the dictionary): what is cut at every length"""
        s, d = "Banc/TestLoc/%s_Static.bcett.byml.zs", "Banc/TestLoc/%s_Dynamic.bcett.byml.zs"
        return [("Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % SCENE, None, None),
                ("Banc/GameBancParam/TestScene.game__banc__GameBancParam.bgyml", None, None),
                (s % SCENE, self.static, self.dict_list), (d % SCENE, self.dynamic, self.dict_list),
                ("Pack/Actor/Actor_Tree.pack.zs", self.packs["Actor_Tree"], self.dict_pack),
                ("Pack/Actor/Actor_Child.pack.zs", self.packs["Actor_Child"], self.dict_pack),
                ("Pack/ZsDic.pack.zs", None, None)]

    def cuts(self, rel, content, dictionary, out):
        """every cut of the file (and of its content, in a whole frame): files 0..n-1 in out"""
        whole = self.files[rel]
        # (a plain file, which is a BYML, is cut at every length, in each byte order. A frame is the vendored decoder's to refuse:
        # cut at every length in the first byte order for its first 128 bytes, and at every fifth after that)
        plain = rel.endswith(".bgyml")
        pieces = [whole[:k] for k in range(len(whole)) if plain or (not self.be and (k < 128 or k % 5 == 0))]
        if content:
            pieces += [frame(content[:k], dictionary) for k in range(1, len(content))]
        out.mkdir(parents=True)
        for i, p in enumerate(pieces):
            (out / str(i)).write_bytes(p)
        return len(pieces)


def c_str(p):
    return '"%s"' % str(p).replace("\\", "/")


HARNESS = r"""
#include "oot_banc.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
const char *hos_romfs_dir;
static const char *mod_file;
/* (the host's file layer: the mods' index has one file, the actor pack Mod_Actor) */
int hos_mods_romfs(const char *rel, char *out, size_t cap) {
    if (strcmp(rel, "Pack/Actor/Mod_Actor.pack.zs")) return 0;
    snprintf(out, cap, "%s", mod_file);
    return 1;
}
void hos_log(const char *fmt, ...) { (void)fmt; }

static int failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

static int same3(const float *a, float x, float y, float z) { return a[0] == x && a[1] == y && a[2] == z; }
static int str_is(const char *a, const char *b) { return a && !strcmp(a, b); }

static void full(void) {
    BancCounts c;
    char why[160] = "";
    CHECK(banc_load("TestScene_Adult", &c, why, sizeof why));
    CHECK(c.entries[BANC_STATIC] == 4 && c.entries[BANC_DYNAMIC] == 5);
    CHECK(c.actors == 7 && c.models == 4 && c.model_files == 3);
    CHECK(c.failures == 3);   /* (two static entries that are none, and the pack that is not there) */
    CHECK(str_is(banc_scene(), "TestScene_Adult") && banc_count() == 9 && !banc_entry(9) && banc_actor_count() == 7);
    const BancSettings *s = banc_settings();
    CHECK(str_is(s->location, "TestLoc"));   /* (the child's Banc.Main, not the parent's) */
    CHECK(str_is(s->env_set, "EnvTest") && str_is(s->world_mgr, "Work/WorldMgr/Test.gyml"));
    CHECK(str_is(s->light_placement, "Work/Light/T.gyml") && str_is(s->terrain_scene, "Terr_01") && str_is(s->foliage_scene, ""));
    CHECK(s->has_aabb && same3(s->aabb_min, -1000, -1000, -1000) && same3(s->aabb_max, 10.5f, 20.5f, 30.5f));

    const BancEntry *e = banc_entry(0);
    CHECK(e && str_is(e->actor->name, "Actor_Tree") && e->hash == 0x8000000000000001ull && e->list == BANC_STATIC);
    CHECK(e->has == (BANC_HAS_TRANSLATE | BANC_HAS_ROTATE | BANC_HAS_SCALE) && str_is(e->name, "treeA"));
    CHECK(same3(e->translate, 1, 2, 3) && same3(e->rotate, 0.5f, 0.25f, 0) && same3(e->scale, 2, 2, 2));
    e = banc_entry(1);
    CHECK(e->hash == 0x10 && e->has == BANC_HAS_TRANSLATE && !e->name && same3(e->translate, -4, 5.5f, 6));
    CHECK(same3(e->rotate, 0, 0, 0) && same3(e->scale, 1, 1, 1));   /* (what an entry without them has) */
    e = banc_entry(2);
    CHECK(str_is(e->actor->name, "Actor_Area") && e->hash == 0x20 && e->has == 0 && !e->actor->project && !e->actor->model);
    e = banc_entry(3);
    CHECK(str_is(e->actor->name, "Mod_Actor") && e->hash == 5 && e->has == BANC_HAS_SCALE && same3(e->scale, 1, 2, 3));
    CHECK(str_is(e->actor->project, "ProjM") && str_is(e->actor->model, "ModelM") && e->actor->model_file);   /* (from the mod) */
    e = banc_entry(4);
    CHECK(str_is(e->actor->name, "Actor_Tree") && e->hash == 0x30 && e->list == BANC_DYNAMIC && str_is(e->name, "dynTree"));
    CHECK(e->actor == banc_entry(0)->actor);   /* (one actor for each name) */
    CHECK(str_is(e->actor->project, "ProjA") && str_is(e->actor->model, "ModelA") && e->actor->model_file);   /* ($parent chains) */
    e = banc_entry(5);
    CHECK(str_is(e->actor->project, "ProjA") && str_is(e->actor->model, "ModelC") && e->actor->model_file);
    CHECK(e->list == BANC_DYNAMIC && same3(e->scale, 1, 3, 1));
    e = banc_entry(6);
    CHECK(str_is(e->actor->name, "Actor_Gone") && !e->actor->project);
    e = banc_entry(7);
    CHECK(str_is(e->actor->name, "Actor_Orphan") && !e->actor->project);
    e = banc_entry(8);
    CHECK(str_is(e->actor->project, "ProjZ") && str_is(e->actor->model, "ModelZ") && !e->actor->model_file);

    CHECK(banc_find(0x30) == banc_entry(4) && banc_find(0x70) == banc_entry(8) && banc_find(5) == banc_entry(3));
    CHECK(banc_find(0x8000000000000001ull) == banc_entry(0));   /* (in both lists: the static one's) */
    CHECK(!banc_find(0x99) && !banc_find(0));
    static const char *const sorted[7] = {"Actor_Area", "Actor_Child", "Actor_Gone", "Actor_NoFile", "Actor_Orphan", "Actor_Tree", "Mod_Actor"};
    for (size_t i = 0; i < 7; i++) CHECK(banc_actor(i) && str_is(banc_actor(i)->name, sorted[i]));
    CHECK(!banc_actor(7));

    /* (a new scene replaces the table; one that is not there leaves none) */
    CHECK(!banc_load("NoSuchScene", &c, why, sizeof why) && why[0] && banc_count() == 0 && str_is(banc_scene(), "") && !banc_find(0x30));
    CHECK(banc_load("TestScene_Adult", &c, why, sizeof why) && banc_count() == 9);
    CHECK(!banc_load("../TestScene_Adult", &c, why, sizeof why) && !banc_load("", &c, why, sizeof why) && banc_count() == 0);
    banc_free();
    CHECK(banc_count() == 0 && !banc_entry(0) && banc_actor_count() == 0);
    banc_free();
}

/* each file in cutdir (0 ... count - 1) in place of the RomFS file rel, and the scene loaded: refused, or a table that holds together */
static void cut(const char *dir, const char *rel, const char *cutdir, int count) {
    char path[1024], src[1024];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    FILE *f = fopen(path, "rb");
    if (!f) { CHECK(0); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *orig = malloc((size_t)n), *buf = malloc(1 << 20);
    CHECK(fread(orig, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    int loaded = 0, refused = 0, flagged = 0;
    for (int k = 0; k < count; k++) {
        snprintf(src, sizeof src, "%s/%d", cutdir, k);
        f = fopen(src, "rb");
        const size_t m = f ? fread(buf, 1, 1 << 20, f) : 0;
        if (f) fclose(f);
        f = fopen(path, "wb");
        fwrite(buf, 1, m, f);
        fclose(f);
        BancCounts c;
        char why[160];
        if (banc_load("TestScene_Adult", &c, why, sizeof why)) {
            loaded++;
            flagged += c.failures > 0;
            CHECK(banc_count() == (size_t)(c.entries[0] + c.entries[1]) && c.failures >= 0 && (int)banc_actor_count() == c.actors);
            for (size_t i = 0; i < banc_count(); i++) {
                const BancEntry *e = banc_entry(i);
                CHECK(e && e->actor && e->actor->name && e->actor->name[0] && banc_find(e->hash));
                CHECK(!e->actor->project == !e->actor->model && (!e->name || strlen(e->name) < 64));
            }
        } else {
            refused++;
            CHECK(why[0] && banc_count() == 0 && !banc_scene()[0]);
        }
    }
    f = fopen(path, "wb");
    fwrite(orig, 1, (size_t)n, f);
    fclose(f);
    free(orig), free(buf);
    banc_free();
    printf("cut %s: %d loaded, %d refused, %d with failures\n", rel, loaded, refused, flagged);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_romfs_dir = argv[1], mod_file = argv[2];
    if (argc == 3) full();
    else cut(argv[1], argv[3], argv[4], atoi(argv[5]));
    if (!failed) puts("ok");
    return failed;
}
"""


def check_source():
    main = (HOST / "hos_main.c").read_text(encoding="utf-8")
    if 'if (env_on("HOS_MAP_EDITOR")) hos_oot_banc_refresh(map);' not in main:
        raise SystemExit("host/hos_main.c: oot_map_refresh does not load the map's placements when HOS_MAP_EDITOR is on")
    if '"oot_banc.c"' not in (ROOT / "nx2" / "build.py").read_text(encoding="utf-8"):
        raise SystemExit("nx2/build.py: host/oot_banc.c is not in ZSTD_HOST (it needs zstd.h)")
    row = [l for l in (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8").splitlines() if l.startswith("SW(HOS_MAP_EDITOR,")]
    if len(row) != 1 or "off" not in row[0]:
        raise SystemExit("gpu/vk/switches.def: HOS_MAP_EDITOR has no row (off by default)")
    if "HOS_MAP_EDITOR" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md: HOS_MAP_EDITOR is not described")
    for f in ("oot_banc.h", "oot_banc.c", "oot_byml.c", "oot_romfs.c"):
        if not (HOST / f).is_file():
            raise SystemExit("host/%s is gone" % f)


def compile_harness(cc, tmp, src, exe):
    sources = [str(HOST / "oot_banc.c"), str(HOST / "oot_byml.c"), str(HOST / "oot_romfs.c"), str(HOST / "oot_heart_containers.c")]
    zstd = [str(ZSTD / f) for f in ZSTD_FILES]
    base = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD), str(src)] + sources
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}
    # (zstd compiled apart, as nx2/build.py does, without the warnings of the vendored code)
    objs = []
    for z in zstd:
        o = tmp / (Path(z).stem + ".o")
        r = subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), z,
                            "-o", str(o)], **extra)
        if r.returncode:
            raise SystemExit("zstd did not compile")
        objs.append(str(o))
    build = subprocess.run(base[:1] + ["-fsanitize=address", "-g"] + base[1:] + objs + ["-o", str(exe)], capture_output=True, **extra)
    if build.returncode:   # (no sanitizer on this compiler: the plain build)
        build = subprocess.run(base + objs + ["-o", str(exe)], capture_output=True, text=True, **extra)
        if build.returncode:
            print(build.stderr)
            raise SystemExit("the host did not compile: see the compiler's output above")
    return extra


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    check_source()
    # (the frames really need their dictionaries: without this the dictionary's use would prove nothing)
    static, dynamic = lists(False)
    dic = static + dynamic
    for data in (static, dynamic):
        try:
            zstandard.ZstdDecompressor().decompress(frame(data, dic))
            raise SystemExit("a frame made with a dictionary decoded without it")
        except zstandard.ZstdError:
            pass
    with tempfile.TemporaryDirectory(prefix="banc-reader-") as tmp:
        base = Path(tmp).resolve()
        src, exe = base / "banc_test.c", base / ("banc_test.exe" if os.name == "nt" else "banc_test")
        src.write_text(HARNESS, encoding="utf-8")
        extra = compile_harness(a.cc, base, src, exe)

        def run(*args):
            r = subprocess.run([str(exe)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            print(r.stderr, end="")
            if r.returncode or not r.stdout.strip().endswith("ok"):
                raise SystemExit("the banc reader check failed (%s)" % " ".join(str(x) for x in args[2:]))
            return r.stdout
        cut_runs = 0
        for be in (False, True):
            rom = Rom(base, be)
            run(rom.dir, rom.mod)
            for i, (rel, content, dictionary) in enumerate(rom.inputs()):
                if be and rel == "Pack/ZsDic.pack.zs":   # (the same file in either byte order)
                    continue
                out = base / ("cuts_%d_%d" % (be, i))
                count = rom.cuts(rel, content, dictionary, out)
                text = run(rom.dir, rom.mod, rel, out, count)
                refused = int(text.split("loaded, ")[1].split(" refused")[0])
                flagged = int(text.split("refused, ")[1].split(" with")[0])
                if refused + flagged == 0:   # (a cut that changes nothing the reader says would prove nothing)
                    raise SystemExit("%s cut at every length was neither refused nor counted as a failure" % rel)
                cut_runs += count
                shutil.rmtree(out)
    print("PASS: a scene's settings, both placement lists and each actor's model are read from either byte order (mods first, "
          "$parent chains, the right dictionary), and %d cut inputs are refused cleanly, counted as failures, or leave a table that holds together" % cut_runs)


if __name__ == "__main__":
    main()
