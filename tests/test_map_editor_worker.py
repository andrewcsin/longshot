"""The map editor's loading thread (host/map_editor_data.c, HOS_MAP_EDITOR=1), the real file compiled over a stand-in reader whose
load waits for the check's word: the table is loaded off the game's thread, there is no table while it loads, the renderer's
snapshot is not freed under it when the game goes on to another map, a map left before it was read is dropped and the newest wins,
a failed load is told with its reason, and with the switch off no thread, no load and no allocation happens.

Windows only: the host's thread and lock calls are Windows' here (on Linux they come from host/posix, linked into the game and not
into the checks); tests/test_map_editor_host.py runs the store and the gate on both.

python -I -B tests/test_map_editor_worker.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"linux": "the host's thread and lock calls are Windows' here (host/posix is linked into the game only)"}

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

HARNESS = r'''
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "map_editor_light_snap.h"
#include "map_editor_mode.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* the stand-in reader: banc_load waits at a gate the check opens, then reads one invented entry named for the scene */
static atomic_int gate, loads, frees, fail_next, in_load, load_threads_differ;
static char loading[80], held_scene[80], order[64];
static DWORD game_thread;
static BancActor actor;
static BancEntry entry;
int rx_option(int id, int otherwise) { (void)id; (void)otherwise; return 0; }
void hos_log(const char *fmt, ...) { (void)fmt; }
int banc_load(const char *scene, BancCounts *counts, char *why, size_t cap) {
    snprintf(loading, sizeof loading, "%s", scene);
    if (GetCurrentThreadId() != game_thread) atomic_store(&load_threads_differ, 1);
    atomic_store(&in_load, 1);
    while (!atomic_load(&gate)) Sleep(1);
    atomic_store(&in_load, 0);
    atomic_fetch_add(&loads, 1);
    strncat(order, scene, sizeof order - strlen(order) - 1);
    if (atomic_exchange(&fail_next, 0)) return snprintf(why, cap, "neither placement list of %s is there or readable", scene), 0;
    memset(counts, 0, sizeof *counts);
    snprintf(held_scene, sizeof held_scene, "%s", scene);
    memset(&actor, 0, sizeof actor), actor.name = "Obj_Lamp";
    memset(&entry, 0, sizeof entry), entry.actor = &actor, entry.hash = 0x42, entry.translate[0] = 1.0f, entry.scale[0] = entry.scale[1] = entry.scale[2] = 1.0f;
    return 1;
}
void banc_free(void) { atomic_fetch_add(&frees, 1), held_scene[0] = 0; }
const char *banc_scene(void) { return held_scene; }
size_t banc_count(void) { return held_scene[0] ? 1 : 0; }
const BancEntry *banc_entry(size_t i) { return i == 0 && held_scene[0] ? &entry : NULL; }
size_t banc_actor_count(void) { return 0; }
const BancActor *banc_actor(size_t i) { (void)i; return NULL; }
/* the lighting and model readers: the lighting does not load (the worker still publishes the objects, with the reason), no model is read */
int sl_load(const char *scene, SlCounts *counts, char *why, size_t cap) { (void)scene, (void)counts; snprintf(why, cap, "no lighting in this check"); return 0; }
void sl_free(void) {}
void model_cache_free(void) {}
ModelFile *model_load(const char *p, const char *m, char *why, size_t cap) { (void)p, (void)m, (void)why, (void)cap; return NULL; }
void model_free(ModelFile *m) { (void)m; }
int model_shape_count(const ModelFile *m) { (void)m; return 0; }
const ModelShape *model_shape(const ModelFile *m, int i) { (void)m, (void)i; return NULL; }
int model_material_count(const ModelFile *m) { (void)m; return 0; }
/* (version 43: the classes and the node split, host/oot_model_class.c and host/oot_model_mesh.c, stubbed: their own tests check the rules) */
int model_material_class(const ModelMaterial *m) { return m && m->blend == MODEL_CUTOUT ? 6 : 7; }
int model_material_is_emissive(const ModelMaterial *m) { return m && (m->emission_samplers > 0 || m->emission_option > 0); }
int model_object_class(const char *name, int has_model) { return has_model ? (name && !strncmp(name, "Land_", 5) ? 0 : 3) : 10; }
int model_shape_node(const char *shape_name, const char *material_name, char *node, size_t cap) { (void)shape_name, (void)material_name; snprintf(node, cap, "Stub"); return 1; }
int model_node_is_generic(const char *node) { return node && node[0] == 'p'; }
const ModelMaterial *model_material(const ModelFile *m, int i) { (void)m, (void)i; return NULL; }
int model_bone_count(const ModelFile *m) { (void)m; return 0; }
const ModelBone *model_bone(const ModelFile *m, int i) { (void)m, (void)i; return NULL; }
ModelBounds model_bounds(const ModelFile *m) { (void)m; ModelBounds b; memset(&b, 0, sizeof b); return b; }
void sl_direction(float la, float lo, float out[3]) { (void)la, (void)lo, out[0] = out[1] = out[2] = 0; }
size_t sl_placed_count(void) { return 0; }
const SlPlacedLight *sl_placed(size_t i) { (void)i; return NULL; }
size_t sl_rig_count(void) { return 0; }
const SlRig *sl_rig(size_t i) { (void)i; return NULL; }
size_t sl_rig_for_object(uint64_t h, size_t *out, size_t cap) { (void)h, (void)out, (void)cap; return 0; }
const SlEnv *sl_env(void) { return NULL; }
size_t sl_fog_count(void) { return 0; }
const SlFogVolume *sl_fog(size_t i) { (void)i; return NULL; }
size_t sl_baked_count(int k) { (void)k; return 0; }
const SlBaked *sl_baked(int k, size_t i) { (void)k, (void)i; return NULL; }
void sl_baked_reading(const SlBaked *b, SlBakedReading *o) { (void)b, (void)o; }
const SlValue *sl_param(const SlParams *p, const char *k) { (void)p, (void)k; return NULL; }
void sl_palette_summary(const SlParams *p, SlPaletteSummary *o) { (void)p; memset(o, 0, sizeof *o); }
size_t sl_light_time_table_count(void) { return 0; }
const SlLightTimeTable *sl_light_time_table(size_t i) { (void)i; return NULL; }
const char *sl_object_time_key(uint64_t h) { (void)h; return ""; }

#include "map_editor_data.c"

static void wait_loading(const char *scene) {
    for (int i = 0; i < 5000; i++) {
        if (atomic_load(&in_load) && !strcmp(loading, scene)) return;
        Sleep(1);
    }
    CHECK(!"the worker did not start reading the map");
}
static int wait_state(int state) {
    const MkwVkMapSnapshot *s;
    char why[160];
    for (int i = 0; i < 5000; i++) {
        const int got = hos_map_acquire(&s, why, sizeof why);
        if (s) hos_map_release(s);
        if (got == state) return 1;
        Sleep(1);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    game_thread = GetCurrentThreadId();
    const MkwVkMapSnapshot *snap = (const MkwVkMapSnapshot *)1;
    char why[160];
    if (!strcmp(argv[1], "maps")) {   /* the maps folder: LONGSHOT_MAPS_DIR over the default beside the NFC folder's */
        const char *d = hos_maps_dir();
        const char *want = getenv("WANT_MAPS");
        CHECK(d && want && (want[0] == '*' ? strstr(d, want + 1) != NULL : !strcmp(d, want)));
        CHECK(hos_maps_dir() == d);
        puts("ok");
        return 0;
    }
    if (!strcmp(argv[1], "off")) {
        /* the switch unset: asked, nothing starts, nothing is read, the state is OFF */
        atomic_store(&gate, 1);
        hos_oot_banc_refresh("A");
        Sleep(50);
        CHECK(atomic_load(&loads) == 0 && !worker_made && hos_map_acquire(&snap, why, sizeof why) == HOS_MAP_OFF && !snap);
        puts("ok");
        return 0;
    }
    /* before any map: loading, no table */
    CHECK(hos_map_acquire(&snap, why, sizeof why) == HOS_MAP_LOADING && !snap);
    /* map A: the game's thread returns at once while the worker waits at the gate */
    hos_oot_banc_refresh("A");
    wait_loading("A");
    CHECK(atomic_load(&load_threads_differ));   /* (not the game's thread) */
    CHECK(hos_map_acquire(&snap, why, sizeof why) == HOS_MAP_LOADING && !snap);
    atomic_store(&gate, 1);
    CHECK(wait_state(HOS_MAP_LOADED));
    const MkwVkMapSnapshot *a = NULL;   /* (held through everything below) */
    CHECK(hos_map_acquire(&a, why, sizeof why) == HOS_MAP_LOADED && a && !strcmp(a->scene, "A") && a->count == 1 && a->generation == 1);
    CHECK(!strcmp(a->objects[0].actor, "Obj_Lamp") && a->objects[0].hash == 0x42);
    CHECK(atomic_load(&frees) == 1);   /* (the reader's own table let go once it was copied) */
    hos_oot_banc_refresh("A");   /* (the same name again: nothing) */
    Sleep(30);
    CHECK(atomic_load(&loads) == 1);
    /* map B: the table is gone at once for new askers, the held one still reads */
    atomic_store(&gate, 0);
    hos_oot_banc_refresh("B");
    CHECK(hos_map_acquire(&snap, why, sizeof why) == HOS_MAP_LOADING && !snap);
    wait_loading("B");
    /* the game goes on to C while B is read: B's table is dropped, C's published */
    hos_oot_banc_refresh("C");
    atomic_store(&gate, 1);
    CHECK(wait_state(HOS_MAP_LOADED));
    const MkwVkMapSnapshot *c = NULL;
    for (int i = 0; i < 5000; i++) {
        hos_map_acquire(&c, why, sizeof why);
        if (c && !strcmp(c->scene, "C")) break;
        if (c) hos_map_release(c);
        c = NULL, Sleep(1);
    }
    CHECK(c && c->generation == 2 && !strcmp(order, "ABC"));   /* (B was read and dropped: only A and C were ever published) */
    hos_map_release(c);
    /* a failed load says why, with no table */
    atomic_store(&fail_next, 1);
    hos_oot_banc_refresh("D");
    CHECK(wait_state(HOS_MAP_FAILED));
    CHECK(hos_map_acquire(&snap, why, sizeof why) == HOS_MAP_FAILED && !snap && !strncmp(why, "neither placement list of D", 27));
    /* the reader went on to other maps: A's snapshot, held all along, is whole, and let go it is freed by its release (once) */
    CHECK(!strcmp(a->scene, "A") && !strcmp(a->objects[0].actor, "Obj_Lamp") && a->objects[0].hash == 0x42 && a->generation == 1);
    hos_map_release(a);
    puts("ok");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if os.name != "nt":
        print("SKIP: Windows only")
        return
    with tempfile.TemporaryDirectory(prefix="map-editor-worker-") as tmp:
        base = Path(tmp)
        src, exe = base / "worker.c", base / "worker.exe"
        src.write_text(HARNESS, encoding="utf-8")
        r = subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(HOST), str(src),
                            "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("the worker's harness did not compile")
        for case, want, over in (("maps", "D:\somewhere\maps", "D:\somewhere\maps"), ("maps", "*\Longshot\maps", None)):
            env = {k: v for k, v in os.environ.items() if k not in ("HOS_MAP_EDITOR", "LONGSHOT_MAPS_DIR")}
            env["WANT_MAPS"] = want
            if over:
                env["LONGSHOT_MAPS_DIR"] = over
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=60)
            if r.returncode or "ok" not in r.stdout:
                print(r.stdout + r.stderr)
                raise SystemExit("the maps folder check failed (%s)" % want)
        for case in ("off", "on"):
            env = {k: v for k, v in os.environ.items() if k != "HOS_MAP_EDITOR"}
            if case == "on":
                env["HOS_MAP_EDITOR"] = "1"
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=60)
            if r.returncode or "ok" not in r.stdout:
                print(r.stdout + r.stderr)
                raise SystemExit("the loading thread's check failed (%s)" % case)
    print("PASS: the map editor's loading thread")


if __name__ == "__main__":
    main()
