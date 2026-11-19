"""The map editor's per-scene file as the host's C code gets it (host/map_lights_json.cpp over gpu/vk/map_editor_file.h): lights, overrides and the
ambient as plain structs, from the editor's own reader, the same one definition of the format.

No game file: the documents are invented, written here in the editor's own layout (docs/map-data.md, section 8). A C++ program parses each and prints
what the structs hold. Checked: every kind of light and anchor, every kind of override with only the fields that were set, the ambient's modes, a
version 1 file (tags only: nothing to feed), a file with a newer format, a syntax error with its place, an identifier longer than the structs hold,
fields this version does not know, and every cut of a document (never a crash).

    python -I -B tests/test_map_lights_json.py [--cxx g++]
"""
import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

HARNESS = r'''
#include "map_lights_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END); size_t n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    char *t = (char *)malloc(n + 1);
    if (fread(t, 1, n, f) != n) return 2;
    fclose(f);
    MlSceneEdits e;
    char why[300] = "";
    if (!ml_json_parse(t, n, &e, why, sizeof why)) { printf("REFUSED %s\n", why); return 0; }
    printf("OK %zu %zu ambient %d %g %g %g %g\n", e.nlights, e.noverrides, e.ambient.mode, e.ambient.top[0], e.ambient.top[1], e.ambient.top[2], e.ambient.intensity);
    if (memcmp(e.ambient.top, e.ambient.bottom, sizeof e.ambient.top)) printf("TOP AND BOTTOM DIFFER\n");
    for (size_t i = 0; i < e.nlights; i++) {
        const MlLight *l = &e.lights[i];
        printf("L %s %d %d %d %llx [%s] %g %g %g | %g %g %g | %g %g %g | %g %g %g %g %g\n", l->id, l->kind, l->enabled, l->world, (unsigned long long)l->object, l->bone,
               l->position[0], l->position[1], l->position[2], l->direction[0], l->direction[1], l->direction[2], l->color[0], l->color[1], l->color[2],
               l->intensity, l->range, l->radius, l->inner, l->outer);
    }
    for (size_t i = 0; i < e.noverrides; i++) {
        const MlOverride *o = &e.overrides[i];
        printf("O %d [%s] [%s] [%s] %d %d set %u | %g %g %g | %g %g %g | %g %g %g | %g %g %g %g %g\n", o->source, o->group, o->key, o->bone, o->slot, o->disabled, o->set,
               o->position[0], o->position[1], o->position[2], o->direction[0], o->direction[1], o->direction[2], o->color[0], o->color[1], o->color[2],
               o->intensity, o->range, o->radius, o->inner, o->outer);
    }
    ml_json_free(&e);
    return 0;
}
'''

DOC = {
    "format": 2,
    "scene": "InventedScene",
    "made_against": {"hash_sum": "0123456789abcdef", "objects": "12", "static": "5"},
    "tags": [{"hash": "1122334455667788", "actor": "Invented_Lamp", "kind": "light", "label": "x"}],
    "lights": [
        {"id": "u1", "kind": "spot", "label": "warm", "enabled": True, "fixed": {"to": "object", "hash": "1122334455667788", "bone": "Head"},
         "position": [0, 0.25, 0], "direction": [0, -1, 0], "color": [1, 0.8, 0.5], "intensity": 20, "range": 8, "radius": 0.1, "inner": 15, "outer": 35,
         "extent": [1, 1], "roll": 0, "condition": "night", "unknown_field": [1, 2, 3]},
        {"id": "u2", "kind": "point", "label": "", "enabled": False, "fixed": {"to": "world"}, "position": [10, 2, -3], "direction": [0, -1, 0],
         "color": [0.2, 0.4, 0.6], "intensity": 1.5, "range": 4, "radius": 0.05, "inner": 20, "outer": 40, "extent": [1, 1], "roll": 0, "condition": ""},
        {"id": "u3", "kind": "rectangle", "label": "", "enabled": True, "fixed": {"to": "world"}, "position": [0, 0, 0], "direction": [0, 0, 1],
         "color": [1, 1, 1], "intensity": 1, "range": 4, "radius": 0.05, "inner": 20, "outer": 40, "extent": [2, 1], "roll": 30, "condition": ""},
    ],
    "overrides": [
        {"source": "placed", "group": "Grp", "key": "Lamp_01", "disabled": False, "set": {"intensity": 5.5, "color": [1, 0, 0], "position": [1, 2, 3]}},
        {"source": "rig", "key": "actor:Invented_Torch", "bone": "flame", "slot": 1, "disabled": True, "set": {}},
        {"source": "rig", "key": "instance:00000000000011ff", "bone": "", "slot": 0, "disabled": False, "set": {"range": 3, "radius": 0.5, "inner": 5, "outer": 9, "direction": [0, 0, 1]}},
        {"source": "baked", "kind": "rectangle", "index": 4, "checksum": "9abc1234", "disabled": False, "set": {"extent": [1.5, 0.75]}},
    ],
    "emissive": [{"object": "1122334455667788", "material": "Glass", "enabled": True, "strength": 3, "color": [1, 0.9, 0.6], "texture": ""}],
    "ambient": {"mode": "fixed", "color": [0.25, 0.3, 0.4], "intensity": 1.5},
}


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="map-lights-json-") as d:
        tmp = Path(d).resolve()
        (tmp / "h.cpp").write_text(HARNESS, encoding="utf-8")
        exe = tmp / ("h.exe" if os.name == "nt" else "h")
        extra = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
        cmd = [a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(HOST), str(tmp / "h.cpp"), str(HOST / "map_lights_json.cpp"), "-o", str(exe)]
        build = subprocess.run(cmd[:1] + ["-fsanitize=address", "-g"] + cmd[1:], capture_output=True, text=True, **extra)
        if build.returncode:
            build = subprocess.run(cmd, capture_output=True, text=True, **extra)
        if build.returncode:
            raise SystemExit("the harness does not compile:\n" + build.stderr)

        def run(doc):
            p = tmp / "doc.json"
            p.write_text(doc if isinstance(doc, str) else json.dumps(doc), encoding="utf-8")
            r = subprocess.run([str(exe), str(p)], capture_output=True, text=True, **extra)
            if r.returncode:
                raise SystemExit("the harness failed:\n%s%s" % (r.stdout, r.stderr))
            return r.stdout.splitlines()

        out = run(DOC)
        check(out[0] == "OK 3 4 ambient 1 0.25 0.3 0.4 1.5", "counts and ambient: " + out[0])
        check(out[1] == "L u1 1 1 0 1122334455667788 [Head] 0 0.25 0 | 0 -1 0 | 1 0.8 0.5 | 20 8 0.1 15 35", "an object-fixed spot: " + out[1])
        check(out[2].startswith("L u2 0 0 1 0 [] 10 2 -3 |"), "a world point, switched off: " + out[2])
        check(out[3].startswith("L u3 2 1 1 "), "a rectangle: " + out[3])
        check(out[4].startswith("O 0 [Grp] [Lamp_01] [] 0 0 set 13 | 1 2 3 |") and out[4].endswith("| 5.5 0 0 0 0") and "| 1 0 0 |" in out[4], "a placed override has only the fields set: " + out[4])
        check(out[5].startswith("O 1 [] [actor:Invented_Torch] [flame] 1 1 set 0 |"), "a disabled rig override: " + out[5])
        check(out[6].startswith("O 1 [] [instance:00000000000011ff] [] 0 0 set 242 |") and "| 0 0 1 |" in out[6] and out[6].endswith("| 0 3 0.5 5 9"), "a rig override's range, radius, angles and direction: " + out[6])
        check(out[7].startswith("O 2 [] [] []"), "a baked override: " + out[7])
        # an ambient of the default mode (palette) and a document with no lights
        out = run({"format": 2, "scene": "S", "made_against": {}, "tags": [], "lights": [], "overrides": [], "emissive": [], "ambient": {"mode": "palette", "color": [0.2, 0.2, 0.2], "intensity": 1}})
        check(out[0].startswith("OK 0 0 ambient 0 "), "the palette mode is mode 0: " + out[0])
        out = run({"format": 2, "scene": "S", "made_against": {}, "tags": [], "ambient": {"mode": "sky_average"}})
        check(out[0].startswith("OK 0 0 ambient 2 "), "sky_average is mode 2: " + out[0])
        out = run({"format": 1, "scene": "S", "made_against": {}, "tags": [{"hash": "1122334455667788", "actor": "A", "kind": "note", "label": "l"}]})
        check(out[0].startswith("OK 0 0 ambient 0 "), "a version 1 file (tags only) has nothing to feed: " + out[0])
        out = run(dict(DOC, format=99))
        check(out[0].startswith("REFUSED") and "newer" in out[0], "a newer format is refused, saying so: " + out[0])
        out = run('{"format": 2, "scene": "S", "lights": [ {"id": "u1" "kind": "spot"} ]}')
        check(out[0].startswith("REFUSED line 1, column ") or out[0].startswith("REFUSED line"), "a syntax error is refused with its place: " + out[0])
        out = run(dict(DOC, lights=[dict(DOC["lights"][0], id="u" * 60)]))
        check(out[0].startswith("REFUSED") and "light id" in out[0], "an identifier the structs cannot hold is refused: " + out[0])
        out = run(dict(DOC, lights=[dict(DOC["lights"][0], kind="cone")]))
        check(out[0].startswith("REFUSED"), "an unknown kind is refused by the editor's reader: " + out[0])
        check(run("")[0].startswith("REFUSED"), "an empty file is refused")
        # every cut of the document: refused or read, never a crash (the sanitizer, where the compiler has it)
        text = json.dumps(DOC, indent=2)
        for cut in range(0, len(text), 7):
            run(text[:cut])
    print("PASS: the editor's file reaches the host's C code as structs (lights, overrides with only the fields set, the ambient), and what cannot be read is refused with its place")


if __name__ == "__main__":
    main()
