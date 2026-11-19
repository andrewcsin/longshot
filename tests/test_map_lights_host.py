"""The map-lights feed in the host (host/map_lights.c, hooked into host/mods.c and host/hos_main.c): the maps folder read at the start, a file that
cannot be read skipped with one line, the substitutes made in memory and written, at their first open, to the game folder's cache/map-lights (never to
the maps folder), the resource size table served with its entries raised and added, and, with the switch off, no call into the feed.

No game file: a RomFS folder is made here with invented files (the planner's test's game, a palette pack made with a dictionary of a Pack/ZsDic.pack.zs
of this test's making, and a size table), the maps folder holds invented scene files (one good, one that is not JSON, one with nothing to feed), and a
harness that is the host's file layer in miniature starts the feed and asks for paths as the game's file layer does. The source checks: the hook lines
of mods.c and hos_main.c test the switch before they call, the switch has its row in gpu/vk/switches.def and its text in docs/development.md, and
nx2/build.py compiles the C++ file and the feed's C files with libzstd's include path.

    python -I -B tests/test_map_lights_host.py [--cxx g++] [--cxx g++]
"""
import argparse
import importlib.util
import os
import re
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

import zstandard

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_MODULES = ["zstandard"]


def c_compiler(cxx):
    """The C compiler beside the C++ one the runner found (tests/run_all.py's {cxx}): clang++ -> clang, g++ -> gcc, c++ -> cc"""
    name = os.path.basename(cxx)
    for a, b in (("clang++", "clang"), ("g++", "gcc"), ("c++", "cc")):
        if name.lower().startswith(a):
            return os.path.join(os.path.dirname(cxx), b + name[len(a):])
    return cxx

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]

spec = importlib.util.spec_from_file_location("map_lights_build_test", ROOT / "tests" / "test_map_lights_build.py")
bt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bt)

HARNESS = r'''
#include "map_lights.h"
#include "oot_banc.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
const char *hos_romfs_dir;
static const char *maps;
const char *hos_maps_dir(void) { return maps; }
int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
int hos_mods_file(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("LOG "); vprintf(fmt, ap); printf("\n"); va_end(ap); }

/* the placement lists, from <romfs>/objects/<scene>.txt */
static BancActor actors[16];
static BancEntry entries[16];
static size_t nentries;
int banc_load(const char *scene, BancCounts *counts, char *why, size_t cap) {
    char p[1024]; snprintf(p, sizeof p, "%s/objects/%s.txt", hos_romfs_dir, scene);
    FILE *f = fopen(p, "r");
    nentries = 0;
    if (!f) { snprintf(why, cap, "no such scene"); return 0; }
    char line[300];
    while (fgets(line, sizeof line, f) && nentries < 16) {
        unsigned long long h; char name[64];
        if (sscanf(line, "%llx %63s", &h, name) != 2) continue;
        snprintf((char *)(actors[nentries].name = malloc(64)), 64, "%s", name);
        memset(&entries[nentries], 0, sizeof entries[0]);
        entries[nentries].hash = h, entries[nentries].actor = &actors[nentries];
        entries[nentries].list = strstr(line, " dyn") ? BANC_DYNAMIC : BANC_STATIC;
        entries[nentries].scale[0] = entries[nentries].scale[1] = entries[nentries].scale[2] = 1;
        nentries++;
    }
    fclose(f);
    memset(counts, 0, sizeof *counts);
    return 1;
}
void banc_free(void) {}
size_t banc_count(void) { return nentries; }
const BancEntry *banc_entry(size_t i) { return i < nentries ? &entries[i] : NULL; }

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_romfs_dir = argv[1], maps = argv[2];
    if (argc > 3 && !strcmp(argv[3], "init")) hos_map_lights_init();
    printf("ON %d\n", hos_map_lights_on);
    for (int i = 4; i < argc; i++) {
        char out[1024];
        if (!strncmp(argv[i], "rewrite:", 8)) {   /* rewrite:<file>:<source>: the scene file changes while the game runs */
            char *sep = strchr(argv[i] + 8, '|');
            *sep = 0;
            FILE *in = fopen(sep + 1, "rb"), *to = fopen(argv[i] + 8, "wb");
            int c;
            while (in && to && (c = fgetc(in)) != EOF) fputc(c, to);
            if (in) fclose(in);
            if (to) fclose(to);
            printf("REWRITTEN\n");
            continue;
        }
        const int ok = hos_map_lights_on && hos_map_lights_romfs(argv[i], out, sizeof out);
        printf("PATH %s -> %s\n", argv[i], ok ? out : "NONE");
        if (ok && hos_map_lights_romfs(argv[i], out, sizeof out)) printf("AGAIN ok\n");
    }
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    mods = (HOST / "mods.c").read_text(encoding="utf-8")
    m = re.search(r"^(.*hos_map_lights_romfs\(.*)$", mods, re.M)
    check(m and "hos_map_lights_on &&" in m.group(1) and "map lights" in m.group(1), "host/mods.c asks the feed only when the feed is on, in a line marked map lights")
    start = mods.index("int hos_mods_romfs(")
    check(mods.count("hos_map_lights_romfs(") == 1 and start < mods.index("hos_map_lights_romfs(") < mods.index("lower_slash(key)", start), "a single hook, first in hos_mods_romfs")
    main_c = (HOST / "hos_main.c").read_text(encoding="utf-8")
    m = re.search(r"^(.*hos_map_lights_init\(\).*)$", main_c, re.M)
    check(m and m.group(1).lstrip().startswith('if (env_on("HOS_MAP_LIGHTS"))'), "host/hos_main.c starts the feed only with HOS_MAP_LIGHTS set")
    check(len(re.findall(r"hos_map_lights_\w+\(", main_c)) == 1, "no other call into the feed in host/hos_main.c")
    check(sum(1 for line in (HOST / "mods.c").read_text(encoding="utf-8").splitlines() if "map_lights" in line) == 2, "host/mods.c has two lines of the feed: the include and the call")
    sw = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    check(re.search(r"^SW\(HOS_MAP_LIGHTS, attempt, bool, ", sw, re.M), "gpu/vk/switches.def has the row")
    dev = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    check("HOS_MAP_LIGHTS" in dev and "cache/map-lights" in dev, "docs/development.md describes the switch")
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    check('"map_lights.c"' in build.split("ZSTD_HOST")[1].split("\n")[0], "nx2/build.py gives map_lights.c libzstd's include path")
    check('HOST_CXX = ("map_lights_json.cpp",)' in build and "for s in HOST_CXX if host_srcs else ()" in build and "if TRACY or HOST_CXX else cc" in build,
          "nx2/build.py compiles the C++ file and links as C++")
    # (nothing of the feed writes into the maps folder: the cache is the game folder's)
    glue = (HOST / "map_lights.c").read_text(encoding="utf-8")
    check("cache/map-lights" in glue and "hos_maps_dir()" in glue and "fopen(path, \"wb\")" not in glue and glue.count("hos_atomic_write") == 1, "the feed writes only to the cache, once, through the atomic writer")
    for path in ("map_lights.c", "map_lights_build.c", "map_lights_ambient.c", "map_lights_files.c", "map_lights_json.cpp", "map_lights_units.h", "map_lights_names.h"):
        text = (HOST / path).read_text(encoding="utf-8")
        check("bfres" not in text.lower() and "ns_emission" not in text and "Model/%s" not in text, "host/%s never touches a model file or a material's emission (the game's renderer is not given more glow)" % path)
    for path in ("map_lights_build.c", "map_lights_ambient.c", "map_lights_files.c", "map_lights_json.cpp"):
        text = (HOST / path).read_text(encoding="utf-8")
        check("hos_maps_dir" not in text and "fopen" not in text, "host/%s opens no file of its own" % path)


def build_exe(cc, cxx, tmp):
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    objs = []
    for z in ZSTD_FILES:
        o = tmp / (Path(z).stem + ".o")
        r = subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), str(ZSTD / z), "-o", str(o)], **extra)
        if r.returncode:
            raise SystemExit("zstd did not compile")
        objs.append(str(o))
    jo = tmp / "json.o"
    r = subprocess.run([cxx, "-c", "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(HOST), str(HOST / "map_lights_json.cpp"), "-o", str(jo)], capture_output=True, text=True, **extra)
    if r.returncode:
        raise SystemExit("map_lights_json.cpp does not compile:\n" + r.stderr)
    (tmp / "h.c").write_text(HARNESS, encoding="utf-8")
    exe_dir = tmp / "gamehost"
    exe_dir.mkdir()
    exe = exe_dir / ("h.exe" if os.name == "nt" else "h")
    srcs = [HOST / n for n in ("map_lights.c", "map_lights_build.c", "map_lights_ambient.c", "map_lights_files.c", "oot_byml_write.c", "oot_byml.c", "oot_romfs.c", "oot_heart_containers.c", "oot_model.c")]
    cmd = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD), str(tmp / "h.c")] + [str(s) for s in srcs] + objs + [str(jo), "-lm", "-lc++", "-lunwind", "-o", str(exe)]
    if os.name != "nt":
        cmd[-5:-3] = ["-lstdc++"]
    r = subprocess.run(cmd, capture_output=True, text=True, **extra)
    if r.returncode:
        raise SystemExit("the harness does not compile:\n" + r.stderr)
    return exe, extra


def table_bytes(paths):
    """A size table with an entry for each path (and a few others)"""
    hashed = {zlib.crc32(p.encode()): 100 + i for i, p in enumerate(paths)}
    hashed[0x10] = 1
    out = b"RESTBL" + struct.pack("<IIII", 1, 160, len(hashed), 0)
    for crc in sorted(hashed):
        out += struct.pack("<II", crc, hashed[crc])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=None)
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    a.cc = a.cc or c_compiler(a.cxx)
    source_checks()
    with tempfile.TemporaryDirectory(prefix="map-lights-host-") as d:
        tmp = Path(d).resolve()
        exe, extra = build_exe(a.cc, a.cxx, tmp)
        romfs = tmp / "romfs"
        romfs.mkdir()
        pack = bt.make_game(romfs)
        dict_bytes = bytes((i * 31 + 7) & 255 for i in range(3000))
        dic = zstandard.ZstdCompressionDict(dict_bytes, dict_type=zstandard.DICT_TYPE_RAWCONTENT)
        (romfs / "Pack").mkdir(exist_ok=True)
        (romfs / "Pack" / "ZsDic.pack.zs").write_bytes(zstandard.ZstdCompressor(write_checksum=True).compress(bt.sarc({"pack.zsdic": dict_bytes})))
        (romfs / "Pack" / "EnvPalette.pack.zs").write_bytes(zstandard.ZstdCompressor(dict_data=dic, write_checksum=True).compress(bt.sarc(pack)))
        (romfs / "Pack" / "EnvPalette.pack.zs.dec").unlink()
        table_rel = "System/Resource/ResourceSizeTable.Product.999.Nin_Ounce_NVN2.rsizetable.zs"
        group_a = bt.GFX + "LocationalLightRigGroupSetting/GroupA.game__gfx__LocationalLightRigGroupSetting.bgyml"
        (romfs / "System" / "Resource").mkdir(parents=True)
        (romfs / table_rel).write_bytes(zstandard.ZstdCompressor().compress(table_bytes([group_a, "Pack/EnvPalette.pack", "Banc/GameBancParam/SceneA.game__banc__GameBancParam.bgyml"])))
        maps = tmp / "maps"
        maps.mkdir()
        def scene_doc(intensity):
            return {"format": 2, "scene": "SceneA", "made_against": {}, "tags": [],
                    "lights": [{"id": "u1", "kind": "spot", "label": "", "enabled": True, "fixed": {"to": "object", "hash": "0000000000001111", "bone": "Root"}, "position": [0, 1, 0],
                                "direction": [0, -1, 0], "color": [1, 0.5, 0.25], "intensity": 2, "range": 6, "radius": 0.2, "inner": 15, "outer": 35},
                               {"id": "u2", "kind": "point", "label": "", "enabled": True, "fixed": {"to": "object", "hash": "00000000000099ff"}, "position": [0, 0, 0], "range": 3},
                               {"id": "u3", "kind": "spot", "label": "", "enabled": True, "fixed": {"to": "world"}, "position": [10, 20, 30], "direction": [0, -1, 0], "color": [1, 1, 1],
                                "intensity": intensity, "range": 4, "radius": 0.1, "inner": 10, "outer": 20},
                               {"id": "u4", "kind": "point", "label": "", "enabled": True, "fixed": {"to": "object", "hash": "0000000000003333"}, "position": [0, 0, 0], "intensity": 5}],
                    "overrides": [], "emissive": [{"object": "0000000000003333", "material": "Bulb", "enabled": True, "strength": 3, "texture": ""}],
                    "ambient": {"mode": "fixed", "color": [0.25, 0.5, 0.75], "intensity": 1.5}}

        (maps / "SceneA.json").write_text(__import__("json").dumps(scene_doc(3)))
        (maps / "Broken.json").write_text('{"format": 2, "scene": "Broken", "lights": [ {"id": "u1" "kind": "spot"} ]}')
        (maps / "Empty.json").write_text(__import__("json").dumps({"format": 2, "scene": "Empty", "made_against": {}, "tags": []}))
        (maps / "not a scene.json").write_text("{}")
        (maps / "notes.txt").write_text("not a scene file")
        before = sorted(p.name for p in maps.iterdir())
        place_a = bt.GFX + "LocationalLightScenePlacement/SceneA_ML.game__gfx__LocationalLightScenePlacement.bgyml"
        slot0 = bt.GFX + "LocationalLightSpotSetting/ML_SceneA_00.game__gfx__LocationalLightSpotSetting.bgyml"
        ours = [group_a, "Banc/GameBancParam/SceneA.game__banc__GameBancParam.bgyml", "Pack/EnvPalette.pack.zs", "WorldMgr/WorldParam/SceneA_ML.game__wm__WorldParam.bgyml", table_rel,
                bt.GFX + "LocationalLightRigGroupSetting/GroupB.game__gfx__LocationalLightRigGroupSetting.bgyml", "Banc/GameBancParam/SceneB.game__banc__GameBancParam.bgyml",
                place_a, slot0, place_a, "Model/Proj.WallModel.bfres.zs"]
        r = subprocess.run([str(exe), str(romfs), str(maps), "init"] + ours + [group_a.lower()], capture_output=True, text=True, **extra)
        check(r.returncode == 0, "the harness ran: " + r.stdout + r.stderr)
        lines = r.stdout.splitlines()
        check("ON 1" in lines, "the feed is on with a scene to feed: " + "\n".join(lines))
        log = [l[4:] for l in lines if l.startswith("LOG ")]
        check(any("Broken.json" in l and "skipped" in l for l in log), "the file that is not JSON is skipped with a line naming it: %r" % log)
        check(not any("Empty.json" in l or "notes.txt" in l or "not a scene" in l for l in log), "a scene file with nothing to feed and files that are no scene's are not mentioned")
        check(any("scenes of the game" in l and "fed as placed lights 1 spots 1 points" in l and "on moving objects (rig, not live) 1 spots 0 points" in l and "1 left out" in l and "ambient in 1 scenes" in l for l in log),
              "the boot summary: %r" % [l for l in log if "scenes" in l])
        check(any("1 emissive entries read" in l and "not used by the game's renderer" in l for l in log), "the emissive entries are counted and said to be unused")
        check(any("light u2" in l and "not in the scene" in l for l in log), "an object the scene does not have is named")
        paths = {l.split(" -> ")[0][5:]: l.split(" -> ")[1] for l in lines if l.startswith("PATH ")}
        cache = exe.parent / "cache" / "map-lights"
        for rel in (group_a, "Banc/GameBancParam/SceneA.game__banc__GameBancParam.bgyml", "WorldMgr/WorldParam/SceneA_ML.game__wm__WorldParam.bgyml"):
            check(paths[rel] != "NONE" and Path(paths[rel]).is_file() and Path(paths[rel]).resolve().is_relative_to(cache.resolve()), "%s is served from the cache: %s" % (rel, paths.get(rel)))
        check(paths[group_a.lower()] == paths[group_a], "the case of the path does not matter")
        check(paths[bt.GFX + "LocationalLightRigGroupSetting/GroupB.game__gfx__LocationalLightRigGroupSetting.bgyml"] == "NONE",
              "a file the feed did not change is not served (the game's own is opened)")
        pinned = bt.parse(Path(paths["Banc/GameBancParam/SceneB.game__banc__GameBancParam.bgyml"]).read_bytes())
        check(pinned["WorldMgrName"].endswith("WA.game__wm__WorldParam.gyml"), "SceneB takes the world from SceneA: served with the old one named")
        served = bt.parse(Path(paths[group_a]).read_bytes())
        check(len(served["LightRigSettingList"]) == 3 and served["LightRigSettingList"][2]["InstanceID"] == 0x1111, "the served group file has our entry")
        pack_frame = Path(paths["Pack/EnvPalette.pack.zs"]).read_bytes()
        check(pack_frame[:4] == bytes.fromhex("28b52ffd"), "the pack is a zstd frame")
        names = bt.sarc_read(zstandard.ZstdDecompressor().decompress(pack_frame))
        check(any("PalNoon_ML" in n for n in names) and all(names[k] == v for k, v in pack.items()), "the served pack has the new palettes and the old files as they were")
        table = zstandard.ZstdDecompressor().decompress(Path(paths[table_rel]).read_bytes())
        hashed = {struct.unpack_from("<I", table, 22 + 8 * i)[0]: struct.unpack_from("<I", table, 26 + 8 * i)[0] for i in range(struct.unpack_from("<I", table, 14)[0])}
        group_entry = hashed[zlib.crc32(group_a.encode())]
        want = (len(Path(paths[group_a]).read_bytes()) + 31) // 32 * 32 + 5096 + 160 * 3
        check(group_entry == want and group_entry > 100, "the size table's entry for the grown group file is raised by its rule: %d, %d" % (group_entry, want))
        refs = [e.get("SpotLightRigSetting") or e.get("PointLightRigSetting") for e in served["LightRigSettingList"][2:]]
        rels = [r[len("Work/"):-len(".gyml")] + ".bgyml" for r in refs]
        check(rels and all(hashed.get(zlib.crc32(r.encode())) for r in rels), "every new setting file has a size table entry (never asked for by the game yet: the table is whole at the start)")
        check(hashed[zlib.crc32(b"Pack/EnvPalette.pack")] > 101 and hashed[0x10] == 1, "the pack's entry raised, an unrelated one untouched")
        check(sum(1 for l in lines if l.startswith("AGAIN ok")) >= 4, "a file asked for again is served again")
        # ---- the files made at every open: the placement file, a slot setting; never a model
        pdyn = [l for l in lines if l.startswith("PATH %s -> " % place_a)]
        check(len(pdyn) == 2 and pdyn[0] == pdyn[1] and "/dyn/SceneA-1/" in pdyn[0].replace("\\", "/"), "the placement file is made at its open, in the cache's dyn folder, and asked twice it is the same file: %r" % pdyn)
        placed = bt.parse(Path(pdyn[0].split(" -> ")[1]).read_bytes())["GroupSetting"]["LongshotMapLights"]["PlacementSetting"]
        check({"ML_SceneA_u3", "ML_SceneA_u4"} <= set(placed) and "ML_SceneA_u1" not in placed and sum(1 for k in placed if "Spare" in k) == 32, "it holds the world light, the light on the static object and the 32 spares, not the rig light: %r" % sorted(placed)[:5])
        check(paths[slot0] != "NONE" and bt.parse(Path(paths[slot0]).read_bytes())["Intensity"] == 3, "the first slot's setting holds the light's intensity")
        check(paths["Model/Proj.WallModel.bfres.zs"] == "NONE", "no model file is ever served")
        tab_wants = {zlib.crc32(("System/GameGraphics/LocationalLightScenePlacement/%s_ML.game__gfx__LocationalLightScenePlacement.bgyml" % sc).encode()) for sc in ("SceneA", "SceneB", "SceneC", "SceneD", "SceneE")}
        check(all(hashed.get(c, 0) > 1000 for c in tab_wants), "the size table reserves every scene's placement file")
        check(all(hashed.get(zlib.crc32(("System/GameGraphics/LocationalLightPointSetting/ML_SceneB_%02d.game__gfx__LocationalLightPointSetting.bgyml" % k).encode())) for k in (0, 63)), "and the slots of every scene")
        served_log = [l for l in log if "->" in l and "bytes" in l]
        check(any(group_a in l and "entries added" in l for l in served_log) and any("size table" in l.lower() or "rsizetable" in l for l in log), "a line for each file served, and for the size table: %r" % log)
        check(sorted(p.name for p in maps.iterdir()) == before, "the maps folder holds what it held: the feed wrote nothing there")
        # ---- a changed scene file, in one run: the next open of the placement file makes it again from the file as it is, at a new path
        v2 = tmp / "scene_v2.json"
        v2.write_text(__import__("json").dumps(scene_doc(9)) + " ")
        r = subprocess.run([str(exe), str(romfs), str(maps), "init", place_a, "rewrite:%s|%s" % (maps / "SceneA.json", v2), place_a, slot0, "rewrite:%s|%s" % (maps / "SceneA.json", v2), place_a],
                           capture_output=True, text=True, **extra)
        ps = [l.split(" -> ")[1] for l in r.stdout.splitlines() if l.startswith("PATH ")]
        check(len(ps) == 4 and "/dyn/SceneA-1/" in ps[0].replace("\\", "/") and "/dyn/SceneA-2/" in ps[1].replace("\\", "/") and ps[3] == ps[1],
              "the scene file changed while the game ran: the next open is a new generation, an unchanged file the same: %r" % ps)
        check(bt.parse(Path(ps[1]).read_bytes())["GroupSetting"]["LongshotMapLights"]["PlacementSetting"]["ML_SceneA_u3"], "the new placement file")
        check("/dyn/SceneA-2/" in ps[2].replace("\\", "/") and bt.parse(Path(ps[2]).read_bytes())["Intensity"] == 9, "a slot setting asked for after the change holds the new intensity")
        check(any("the scene file changed" in l for l in r.stdout.splitlines()), "the change is logged")
        (maps / "SceneA.json").write_text(__import__("json").dumps(scene_doc(3)))
        # (a start with the switch off after one with it on: the files of the last start are still in the cache and nothing asks for them)
        r = subprocess.run([str(exe), str(romfs), str(maps), "noinit", group_a, table_rel], capture_output=True, text=True, **extra)
        check(Path(paths[group_a]).is_file() and r.stdout.count("NONE") == 2 and "ON 0" in r.stdout, "with the switch off after a start with it on nothing of ours is served: " + r.stdout)
        # ---- off: the switch not set: nothing is served and nothing is read. A maps folder with no scene file: the spares are still fed
        empty = tmp / "emptymaps"
        empty.mkdir()
        r = subprocess.run([str(exe), str(romfs), str(empty), "init", place_a, group_a], capture_output=True, text=True, **extra)
        check("ON 1" in r.stdout and "PATH %s -> NONE" % group_a in r.stdout and "PATH %s -> NONE" % place_a not in r.stdout, "no scene file: the spares are still fed, the rest is the game's: " + r.stdout)
        r = subprocess.run([str(exe), str(romfs), str(maps), "noinit", group_a], capture_output=True, text=True, **extra)
        check("ON 0" in r.stdout and "NONE" in r.stdout and "LOG" not in r.stdout, "without the start the feed is off, logs nothing and serves nothing: " + r.stdout)
    print("PASS: the feed reads the maps folder, skips what is not a scene file, serves its files from the game's cache with the size table raised, writes nothing "
          "to the maps folder, and is off without the switch")


if __name__ == "__main__":
    main()
