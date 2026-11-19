"""The map editor's host side (HOS_MAP_EDITOR=1), without the game: host/map_editor_store.h (the snapshot and its store) and
host/map_editor_mode.h (the gate) compiled and run over an invented table, the editor-mode gate of the Linux window cut from
host/posix/display_sdl.c and run with fakes, and the places of the hooks read from the sources.

- snapshot: made once from the reader's table, every string copied in (the table is overwritten afterwards and the snapshot does
  not change), the list, the model and the missing values as the interface says.
- store: LOADING has no table; a replaced snapshot a reader holds is not freed until it is released, then is, exactly once; a map
  whose table was made after the game left it is dropped; the newest ask wins; a failure keeps its reason; generations rise.
- gate (host/map_editor_mode.h): with HOS_MAP_EDITOR unset (or 0) the renderer is never asked; set, the answer is the renderer's
  option HOS_OPT_MAP_EDITOR.
- the Linux window (host/posix/display_sdl.c menu_set, menu_mouse, editor_sync, cut out and compiled): the editor frees the mouse as
  an open menu does and gives the capture back when it ends, the Insert menu and the editor hold it between them, and with the
  switch off the editor is never looked at.
- the places: the interface members and their guard (MKWVK_API_VERSION 46, appended after the Mods tab's functions), option 100 free of the ids
  taken, nn_hid.c clears the buttons in the editor mode, display.c and display_sdl.c fold the editor into the open-menu state,
  vk_replay.cpp answers the option and the free camera, ticks the editor before the menu and tells it the picture's place.

python -I -B tests/test_map_editor_host.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

STORE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "map_editor_store.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* (the reader's table, invented: three entries of two actors) */
static char scene_name[80] = "TestScene_Adult";
static char names[3][32] = {"Obj_Lamp", "Obj_Lamp", "Obj_Rock"};
static char project[] = "Obj_Lamp_proj", model[] = "Obj_Lamp_model";
static BancActor actors[2];
static BancEntry entries[3];
static size_t entry_n = 3;
const char *banc_scene(void) { return scene_name; }
int model_object_class(const char *name, int has_model) { (void)name; return has_model ? 3 : 10; }   /* (host/oot_model_class.c, tested on its own) */
size_t banc_count(void) { return entry_n; }
const BancEntry *banc_entry(size_t i) { return i < entry_n ? &entries[i] : NULL; }

static void table(void) {
    strcpy(names[0], "Obj_Lamp"), strcpy(names[1], "Obj_Lamp"), strcpy(names[2], "Obj_Rock");
    strcpy(project, "Obj_Lamp_proj"), strcpy(model, "Obj_Lamp_model");
    memset(actors, 0, sizeof actors), memset(entries, 0, sizeof entries);
    actors[0].name = names[0], actors[0].project = project, actors[0].model = model, actors[0].model_file = 1;
    actors[1].name = names[2];   /* (no model at all) */
    entries[0] = (BancEntry){&actors[0], NULL, 0xAABBCCDD00112233ull, {1, 2, 3}, {0.1f, 0.2f, 0.3f}, {1, 1, 1}, BANC_HAS_TRANSLATE | BANC_HAS_ROTATE, BANC_STATIC};
    entries[1] = (BancEntry){&actors[0], NULL, 0x2ull, {4, 5, 6}, {0, 0, 0}, {2, 2, 2}, BANC_HAS_TRANSLATE | BANC_HAS_SCALE, BANC_DYNAMIC};
    entries[2] = (BancEntry){&actors[1], NULL, 0x3ull, {7, 8, 9}, {0, 0, 0}, {1, 1, 1}, BANC_HAS_TRANSLATE, BANC_STATIC};
    entries[2].actor = &actors[1];
}

static int freed;
static void drop(MapSnap *s) { if (s) { freed++; mapsnap_free(s); } }

static void snapshot(void) {
    table();
    MapSnap *s = mapsnap_build();
    CHECK(s && s->pub.count == 3 && !strcmp(s->pub.scene, "TestScene_Adult") && s->holds == 0 && !s->replaced);
    const MkwVkMapObject *o = s->pub.objects;
    CHECK(o[0].hash == 0xAABBCCDD00112233ull && o[0].position[0] == 1 && o[0].position[2] == 3 && o[0].rotation[1] == 0.2f);
    CHECK(o[0].list == HOS_MAP_STATIC && o[1].list == HOS_MAP_DYNAMIC && o[1].scale[0] == 2);
    CHECK(!strcmp(o[0].actor, "Obj_Lamp") && !strcmp(o[0].model_project, "Obj_Lamp_proj") && !strcmp(o[0].model_name, "Obj_Lamp_model") && o[0].has_model);
    CHECK(!strcmp(o[2].actor, "Obj_Rock") && !o[2].model_project && !o[2].model_name && !o[2].has_model);
    /* the reader's table goes (banc_free, the next load): the snapshot has its own copy of everything */
    memset(names, 'X', sizeof names), memset(project, 'X', sizeof project - 1), memset(scene_name, 'X', 79);
    memset(model, 'X', sizeof model - 1);
    CHECK(!strcmp(o[0].actor, "Obj_Lamp") && !strcmp(o[0].model_project, "Obj_Lamp_proj") && !strcmp(s->pub.scene, "TestScene_Adult"));
    CHECK(!strcmp(o[2].actor, "Obj_Rock") && !strcmp(o[1].model_name, "Obj_Lamp_model"));
    /* an entry with no actor (unreadable pack) still has a name to show */
    table(), entries[0].actor = NULL;
    snprintf(scene_name, sizeof scene_name, "S");
    MapSnap *t = mapsnap_build();
    CHECK(t && !strcmp(t->pub.objects[0].actor, "") && !t->pub.objects[0].has_model);
    mapsnap_free(t), mapsnap_free(s);
    entry_n = 0;
    MapSnap *e = mapsnap_build();   /* (an empty table is a snapshot too) */
    CHECK(e && e->pub.count == 0);
    mapsnap_free(e);
    entry_n = 3;
}

static MapSnap *fresh(void) { table(); snprintf(scene_name, sizeof scene_name, "TestScene_Adult"); return mapsnap_build(); }

static void store(void) {
    MapStore st;
    memset(&st, 0, sizeof st);
    MapWant w;
    memset(&w, 0, sizeof w);
    const MkwVkMapSnapshot *got = (const MkwVkMapSnapshot *)1;
    char why[40] = "x";
    freed = 0;
    /* nothing asked for yet: LOADING, no table */
    CHECK(mapstore_acquire(&st, &got, why, sizeof why) == HOS_MAP_LOADING && !got && !why[0]);
    /* the game says the map; the worker takes it up */
    char scene[80];
    CHECK(!mapstore_next(&w, scene));
    drop(mapstore_want(&st, &w, "A"));
    CHECK(!mapstore_want(&st, &w, "A"));   /* (the same name: nothing) */
    CHECK(mapstore_acquire(&st, &got, why, sizeof why) == HOS_MAP_LOADING && !got);
    CHECK(mapstore_next(&w, scene) && !strcmp(scene, "A") && !mapstore_next(&w, scene));
    /* the worker is done: published, generation 1 */
    MapSnap *a = fresh();
    CHECK(!mapstore_done(&st, &w, "A", a, ""));
    CHECK(mapstore_acquire(&st, &got, why, sizeof why) == HOS_MAP_LOADED && got == &a->pub && a->holds == 1 && got->generation == 1);
    const MkwVkMapSnapshot *again;
    CHECK(mapstore_acquire(&st, &again, why, sizeof why) == HOS_MAP_LOADED && again == got && a->holds == 2);   /* (the same one while it is current) */
    CHECK(!mapstore_release(&st, again) && a->holds == 1);
    /* the game goes to map B: no table at once; the reader still holds A, which is not freed under it */
    CHECK(mapstore_want(&st, &w, "B") == NULL && !st.current && st.state == HOS_MAP_LOADING && a->replaced);
    const MkwVkMapSnapshot *none = (const MkwVkMapSnapshot *)1;
    CHECK(mapstore_acquire(&st, &none, why, sizeof why) == HOS_MAP_LOADING && !none);
    CHECK(((const MkwVkMapObject *)got->objects)[0].actor[0] == 'O');   /* (still readable) */
    /* B's table is made: published while A is held; A is freed with its last release, once */
    CHECK(mapstore_next(&w, scene) && !strcmp(scene, "B"));
    MapSnap *b = fresh();
    CHECK(!mapstore_done(&st, &w, "B", b, "") && b->pub.generation == 2 && freed == 0);
    MapSnap *last = mapstore_release(&st, got);
    CHECK(last == a);
    drop(last);
    CHECK(freed == 1 && !mapstore_release(&st, NULL));
    /* a table with no reader when replaced is handed back at once */
    CHECK(mapstore_want(&st, &w, "C") == b);
    drop(b);
    /* the game left C for D before C's table was made: C is dropped, D is waited for */
    CHECK(mapstore_next(&w, scene) && !strcmp(scene, "C"));
    CHECK(mapstore_want(&st, &w, "D") == NULL);
    MapSnap *c = fresh();
    CHECK(mapstore_done(&st, &w, "C", c, "") == c && st.state == HOS_MAP_LOADING && !st.current);
    drop(c);
    /* and two names before the worker looked: only the newest is read */
    CHECK(mapstore_want(&st, &w, "E") == NULL && mapstore_want(&st, &w, "F") == NULL);
    CHECK(mapstore_next(&w, scene) && !strcmp(scene, "F") && !mapstore_next(&w, scene));
    /* a failure: the reason, no table; a later map loads */
    CHECK(mapstore_done(&st, &w, "F", NULL, "neither placement list of F is there or readable") == NULL);
    CHECK(mapstore_acquire(&st, &got, why, sizeof why) == HOS_MAP_FAILED && !got && !strncmp(why, "neither placement", 17));
    char small[8];
    CHECK(mapstore_acquire(&st, &got, small, sizeof small) == HOS_MAP_FAILED && !strcmp(small, "neither"));   /* (cut to the room, ended) */
    CHECK(mapstore_acquire(&st, &got, NULL, 0) == HOS_MAP_FAILED);
    CHECK(mapstore_want(&st, &w, "G") == NULL && st.state == HOS_MAP_LOADING && !st.reason[0]);
    MapSnap *g = fresh();
    CHECK(mapstore_next(&w, scene) && !mapstore_done(&st, &w, "G", g, "") && g->pub.generation == 3);
    CHECK(mapstore_acquire(&st, &got, why, sizeof why) == HOS_MAP_LOADED && got->generation == 3);
    /* a map's failure replaces the table that was current */
    CHECK(mapstore_want(&st, &w, "H") == NULL && mapstore_next(&w, scene));
    CHECK(mapstore_done(&st, &w, "H", NULL, "out of memory") == NULL && st.state == HOS_MAP_FAILED);
    CHECK(mapstore_release(&st, got) == g);   /* (the reader held G through all of it) */
    mapsnap_free(g);
}

int main(void) { snapshot(), store(); puts("ok"); return 0; }
'''

MODE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "map_editor_mode.h"
static int calls, last_id, answer;
int rx_option(int id, int otherwise) { calls++, last_id = id; (void)otherwise; return answer; }
int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const int want_active = atoi(argv[1]), want_calls = atoi(argv[2]);
    answer = atoi(argv[3]);
    const int a = hos_map_editor_active();
    const int b = hos_map_editor_active();
    if (a != want_active || b != want_active || calls != want_calls * 2 || (want_calls && last_id != HOS_OPT_MAP_EDITOR)) {
        fprintf(stderr, "FAIL active %d %d calls %d id %d\n", a, b, calls, last_id);
        return 1;
    }
    puts("ok");
    return 0;
}
'''

GATE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "free_camera_gate.h"
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const int want_headless_front = atoi(argv[1]);
    /* the game's window is not in front (another process is) */
    const int behind = hos_free_camera_has_front(20, 10);
    /* and when it is */
    const int front = hos_free_camera_has_front(10, 10);
    if (front != 1 || behind != want_headless_front) { fprintf(stderr, "FAIL behind %d front %d", behind, front); return 1; }
    puts("ok");
    return 0;
}
'''

# (host/posix/display_sdl.c's three functions, run over fakes: the Insert menu's asks, the editor's option, the capture)
SDL = r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "map_editor_mode.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static int option_answer, asked, mouse_captured, esc_had_capture, captured_before_menu, menu_open, editor_open, insert_asked;
static char hos_posix_window[4] = "w";
static int capture_calls, resets, updates;   /* (counted; the cut calls them) */
int rx_option(int id, int otherwise) { (void)id, (void)otherwise; asked++; return option_answer; }
static void mouse_capture(int on) { mouse_captured = on, capture_calls++; }
static void hos_input_clear_toggles(void) {}
typedef struct { int x; } HosPointer;
static HosPointer pointer;
static void hos_pointer_reset(HosPointer *p) { (void)p; resets++; }
static void pointer_update(uint32_t pressed, int wheel) { (void)pressed, (void)wheel; updates++; }
@CUT@
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const int switch_on = atoi(argv[1]);
    mouse_captured = 1;   /* (playing, the mouse the camera's) */
    CHECK(resets == 0 && updates == 0);
    if (!switch_on) {
        option_answer = 1;
        editor_sync(), editor_sync();
        CHECK(asked == 0 && !menu_open && mouse_captured && !editor_open);   /* (the switch off: never asked, nothing freed) */
        menu_mouse(1);
        CHECK(menu_open && !mouse_captured);   /* (the Insert menu still works as it did) */
        menu_mouse(0);
        CHECK(!menu_open && mouse_captured);
        puts("ok");
        return 0;
    }
    option_answer = 0;
    editor_sync();
    CHECK(!menu_open && mouse_captured && asked == 1);
    option_answer = 1;   /* the editor is on: the mouse is free as in a menu */
    editor_sync();
    CHECK(menu_open && editor_open && !mouse_captured && captured_before_menu);
    const int calls = capture_calls;
    editor_sync(), editor_sync();
    CHECK(capture_calls == calls);   /* (an unchanged mode does nothing) */
    menu_mouse(1);   /* the Insert menu opens over it, and closes: the mouse stays free */
    CHECK(menu_open && !mouse_captured);
    menu_mouse(0);
    CHECK(menu_open && !mouse_captured && editor_open);
    menu_mouse(1);   /* the editor ends while the Insert menu is open: it stays open */
    option_answer = 0;
    editor_sync();
    CHECK(menu_open && !mouse_captured && !editor_open);
    menu_mouse(0);   /* and its close gives the capture back */
    CHECK(!menu_open && mouse_captured);
    option_answer = 1;   /* the editor alone, then off: the capture comes back */
    editor_sync();
    CHECK(menu_open && !mouse_captured);
    option_answer = 0;
    editor_sync();
    CHECK(!menu_open && mouse_captured && !editor_open);
    /* the Insert menu opened by Esc with the mouse captured before: unchanged */
    esc_had_capture = 1, mouse_captured = 0;
    menu_mouse(2);
    CHECK(menu_open && captured_before_menu);
    CHECK(resets > 0 && updates > 0);   /* (each change reset the pointer and published it again) */
    puts("ok");
    return 0;
}
'''


def run(cmd, env=None, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, env=env, **kw)


def compile_c(cc, src, exe, extra=()):
    r = run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(HOST), str(src), "-o", str(exe), *extra])
    if r.returncode:
        print(r.stdout + r.stderr)
        raise SystemExit("did not compile: %s" % src.name)


def run_exe(exe, args=(), **env):
    full = {k: v for k, v in os.environ.items() if k != "HOS_MAP_EDITOR"}
    full.update(env)
    r = run([str(exe), *map(str, args)], env=full)
    if r.returncode or "ok" not in r.stdout:
        print(r.stdout + r.stderr)
        raise SystemExit("%s failed (%s)" % (exe.name, " ".join(map(str, args))))


def sources():
    hid = (HOST / "nn_hid.c").read_text(encoding="utf-8")
    disp = (HOST / "display.c").read_text(encoding="utf-8")
    sdl = (HOST / "posix" / "display_sdl.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    backend = (HOST / "rx_backend.c").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    return hid, disp, sdl, api, backend, replay, menu, draw


def fail(msg):
    raise SystemExit(msg)


def check_places():
    hid, disp, sdl, api, backend, replay, menu, draw = sources()
    # the interface: version 36, two members appended after ab_frame, and the option id
    if int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) < 38:
        fail("gpu/vk/vk_api.h: MKWVK_API_VERSION is below 38 (the map editor's members, and the snapshot's lighting and models)")
    tail = api[api.index("int (*ab_frame)(int64_t from_ns, int64_t to_ns);"):]
    members = re.findall(r"\(\*(\w+)\)\(", tail[:tail.index("} MkwVkHost;")])
    if members != ["ab_frame", "mod_info", "mod_edit", "mods_changed", "cheat_info", "cheat_set", "map_acquire", "map_release", "maps_dir", "live_info", "live_queue", "live_spare_take", "live_spare_release", "live_read", "live_reload_map", "editor_look", "editor_camera", "editor_link", "editor_surface", "editor_surface_release", "editor_time", "editor_ray", "editor_teleport"]:
        fail("gpu/vk/vk_api.h: MkwVkHost does not end with ab_frame, the Mods tab's five, map_acquire, map_release, maps_dir, the live lights' six and editor_look (appended, in this order): %s" % members)
    if int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) < 46:
        fail("gpu/vk/vk_api.h: MKWVK_API_VERSION is below 46 (the live lights' members, the editor's look)")
    if "int (*map_acquire)(const MkwVkMapSnapshot **snapshot, char *reason, int cap);" not in api or \
            "void (*map_release)(const MkwVkMapSnapshot *snapshot);" not in api:
        fail("gpu/vk/vk_api.h: map_acquire or map_release is not declared as the host implements it")
    if not re.search(r"enum \{ HOS_OPT_MAP_EDITOR = 100 \};", api):
        fail("gpu/vk/vk_api.h: HOS_OPT_MAP_EDITOR is not 100")
    taken = set(range(62, 71)) | {80, 88, 90}   # (taken by open pull requests, as vk_api.h says)
    ids = [int(n) for n in re.findall(r"HOS_OPT_\w+ = (\d+)", api)]
    if ids.count(100) != 1 or 100 in taken:
        fail("gpu/vk/vk_api.h: option 100 is not free")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if v.strip()]
    if names[-24:-1] != ["hos_ab_frame", "hos_mod_info", "hos_mod_edit", "hos_mods_changed", "hos_cheat_info", "hos_cheat_set", "hos_map_acquire", "hos_map_release", "hos_maps_dir", "live_info", "live_queue", "ml_live_spare_take", "ml_live_spare_release", "live_read", "hos_live_reload_map", "hos_editor_look", "hos_editor_camera", "hos_editor_link", "hos_editor_surface", "hos_editor_surface_release", "hos_editor_time", "hos_editor_ray", "hos_editor_teleport"]:
        fail("host/rx_backend.c: vk_host does not end with hos_ab_frame, hos_map_acquire, hos_map_release, hos_maps_dir and the live lights' six")
    # the renderer asks only a host that has them
    editor = (ROOT / "gpu" / "vk" / "vk_editor.cpp").read_text(encoding="utf-8")
    if "host->version < 36 || !host->map_acquire" not in editor:
        fail("gpu/vk/vk_editor.cpp: the host's map data is asked for without the version 36 guard")
    # nn_hid: no button reaches the game in the editor mode, after the free camera took the height and the sticks
    connected = block(hid, "if (connected) {\n        read_input(&buttons, &taps, stick);")
    clear = "if (hos_map_editor_active()) buttons = 0;"
    if connected.count(clear) != 1 or not connected.index("height = (int)(buttons >> B_R & 1)") < connected.index(clear) < \
            connected.index("__atomic_store_n(&flight_input"):
        fail("host/nn_hid.c: the editor mode does not clear the buttons after the free camera has read them")
    # display.c and display_sdl.c: the editor frees the mouse as a menu does
    if "insert_open = insert_open || editor_open;" not in block(disp, "static void menus_mouse(HWND w, int insert_open, int game_open) {"):
        fail("host/display.c: menus_mouse does not count the editor as an open menu")
    if "insert_asked = open;" not in block(disp, "static void menu_mouse(HWND w, int open, int opened_by_escape) {"):
        fail("host/display.c: menu_mouse does not keep what the Insert menu asked, before it leaves early")
    if "editor_sync(w);" not in block(disp, "static void pointer_update(HWND w, uint32_t pressed, int wheel) {"):
        fail("host/display.c: the pointer's update does not look at the editor mode")
    if "if (!hos_map_editor_switch() || hos_map_editor_active() == editor_open) return;" not in block(disp, "static void editor_sync(HWND w) {"):
        fail("host/display.c: editor_sync does not leave early with the switch off")
    if "editor_sync();" not in sdl[sdl.index("const int menu = __atomic_exchange_n(&menu_asked"):]:
        fail("host/posix/display_sdl.c: the window's loop does not look at the editor mode")
    main = (HOST / "hos_main.c").read_text(encoding="utf-8")
    if "hos_free_camera_has_front(foreground, GetCurrentProcessId()) && !rx_option(1, 0);" not in main:
        fail("host/hos_main.c: the free camera's control does not go through hos_free_camera_has_front")
    # the renderer: the option, the free camera, the tick before the menu's, the picture's place, the frame
    option = replay[replay.index("t.option = "):]
    option = option[:option.index("};") + 2]
    if "if (id == HOS_OPT_MAP_EDITOR) return editor::active();" not in option or \
            "if (id == HOS_OPT_CHEAT_CAMERA) return editor::active() ? 1 : menu_free_camera();" not in option:
        fail("gpu/vk/vk_replay.cpp: the option callback does not answer the editor mode and the free camera it brings")
    if not 0 <= replay.index("editor::tick();") < replay.index("    menu_tick();\n    // (the slots in turn"):
        fail("gpu/vk/vk_replay.cpp: editor::tick is not called right before menu_tick")
    if not replay.index("editor::note_picture(") < replay.index("menu_record(f.cmd, index, dev.swap_extent.width"):
        fail("gpu/vk/vk_replay.cpp: the picture's place is not given to the editor before menu_record")
    record = block(menu, "void menu_record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h) {")
    if "editor::wants_frame()" not in record or "if (editing) editor::draw(w, h);" not in record or record.index("draw_fps(c, open);") > \
            record.index("editor::draw("):
        fail("gpu/vk/vk_menu.cpp: menu_record does not draw the editor in its one ImGui frame, after the counter")
    if "editor::note_scene_draw(" not in draw:
        fail("gpu/vk/vk_draw.cpp: the scene's camera is not given to the editor")
    if "flip_y = true;" not in block((ROOT / "gpu" / "vk" / "vk_editor_logic.h").read_text(encoding="utf-8"), "inline Calibration default_calibration() {"):
        fail("gpu/vk/vk_editor_logic.h: the calibration does not start with the vertical flip on")
    if "p.cal = el::default_calibration();" not in editor or "vk: map editor: markers: within range" not in editor or             "std::chrono::seconds(1)" not in editor:
        fail("gpu/vk/vk_editor.cpp: Reset, or the once-a-second summary line, is missing")
    if "host && host->version >= 37 && host->maps_dir" not in editor or "hos_atomic_write(path.c_str()" not in editor:
        fail("gpu/vk/vk_editor.cpp: the maps folder is not asked of a version 37 host, or the tag file is not written through hos_atomic_write")
    # a depth read-back recorded outside the recorder's macros faulted the device: it is rebuilt the tree's way. The editor's own files make no `vk` call; the copy is in
    # vk_editor_depth.cpp, which includes vk_work.h last (so vkCmdCopyImageToBuffer is the recorder's macro), calls nothing else, is asked for only
    # while a request waits, and is on by default (RX_VK_EDITOR_DEPTH=0 turns it off)
    header = (ROOT / "gpu" / "vk" / "vk_editor.h").read_text(encoding="utf-8")
    for text, name in ((editor, "vk_editor.cpp"), (header, "vk_editor.h")):
        for m in re.finditer(r"\bvk[A-Z]\w*\s*\(|\bvma[A-Z]\w*\s*\(|\bcreate_buffer\b|\bfull_barrier\b|\bVkCommandBuffer\b", text):
            fail("gpu/vk/%s: %s: the editor's file makes no Vulkan call" % (name, m.group(0)))
    depth = (ROOT / "gpu" / "vk" / "vk_editor_depth.cpp").read_text(encoding="utf-8")
    includes = [m.group(1) for m in re.finditer(r'^#include "([^"]+)"', depth, re.M)]
    if not includes or includes[-1] != "vk_work.h":
        fail("gpu/vk/vk_editor_depth.cpp: vk_work.h is not included last (the raw copy is what lost the device)")
    calls = set(re.findall(r"\b(vk[A-Z]\w*)\s*\(", depth))
    if calls != {"vkCmdCopyImageToBuffer"}:
        fail("gpu/vk/vk_editor_depth.cpp: it must call only vkCmdCopyImageToBuffer, through vk_work.h's macro: %s" % sorted(calls))
    if 'static const bool on = enabled_by(std::getenv("RX_VK_EDITOR_DEPTH"));' not in depth or "if (!wants()" not in depth:
        fail("gpu/vk/vk_editor_depth.cpp: the switch is not read once through enabled_by (on by default, RX_VK_EDITOR_DEPTH=0 off), or the hook does not leave at once without a waiting request")
    if "g_requests" not in depth or "g_recorded" not in depth or "g_read" not in depth or "log_counters" not in depth:
        fail("gpu/vk/vk_editor_depth.cpp: the counters of requests, copies and results are missing")
    if "editor_depth::wants() && ps.depth_tex) editor_depth::note_pass_end(cmd, ps.depth_tex" not in draw:
        fail("gpu/vk/vk_draw.cpp: the editor's depth hook at a pass's end is missing or not guarded by editor_depth::wants()")
    defs = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    if not re.search(r'SW\(RX_VK_EDITOR_DEPTH, diag, bool, "on"', defs):
        fail("gpu/vk/switches.def: RX_VK_EDITOR_DEPTH has no row, or is not on by default")
    if "samples != VK_SAMPLE_COUNT_1_BIT" not in depth or "VK_IMAGE_ASPECT_DEPTH_BIT" not in depth or "kind_of_format" not in depth:
        fail("gpu/vk/vk_editor_depth.cpp: it does not refuse multisampled depth or a format it does not handle, or copy the depth aspect alone")
    # (the order in a present: a script's click works on markers made in the same tick, before the action runs)
    tick = block(editor, "void tick() {")
    if not 0 <= tick.index("update_work_frame(make_frame(pw, ph), pw, ph);") < tick.index("run_script();"):
        fail("gpu/vk/vk_editor.cpp: tick does not make the markers before it runs the script's actions")
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    users = re.search(r"imgui_users = \(([^)]*)\)", build).group(1)
    if '"vk_editor.cpp"' not in users or '"vk_editor_lights.cpp"' not in users:
        fail("nx2/build.py: vk_editor.cpp or vk_editor_lights.cpp is not an ImGui user (they need ImGui's include path)")
    check_live_places()
    check_look_places()
    check_lights_places(api, editor)


# (version 38: the snapshot grew; the lights of the editor are drawn through Dear ImGui alone, in files of their own, with single hooks in vk_editor.cpp)
LIGHT_FILES = ("vk_editor_lights.cpp", "vk_editor_lights.h", "vk_editor_light_logic.h", "vk_editor_light_edit.h", "vk_editor_geom.h", "vk_editor_snapshot.h",
               "vk_editor_verbs.h", "vk_editor_gizmo.h", "vk_editor_commands.h", "vk_editor_depth_logic.h", "map_editor_file.h", "vk_editor_live_logic.h", "vk_editor_rt_geom.h")


def check_look_places():
    """The editor's look: the host captures the mouse only on the editor's ask and only while the right button is held, the keys do not move the camera while a text field
    has the keyboard, E is up beside R, the posix display has the functions as a no-op, and the editor asks through the host's member"""
    display = (HOST / "display.c").read_text(encoding="utf-8")
    for needle in ("int hos_editor_look(int begin)", "WM_APP + 13", "GetAsyncKeyState(VK_RBUTTON)", "SetCursorPos(look_saved.x, look_saved.y)", "if (msg == WM_RBUTTONUP) look_end(w);"):
        if needle not in display:
            fail("host/display.c: the editor's look is missing %r" % needle)
    # the cursor can never stay captured or hidden: the look ends at the button's release, when the editor is left, when the window loses the focus, on the close and, as a net, at the timer
    for needle in ("if (!editor_open) look_end(w);", "look_end(w);   /* (a look under way", "look_end(w);   /* (the game ends", "if (look_on && !(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) look_end(w);"):
        if needle not in display:
            fail("host/display.c: the look's release is missing %r" % needle)
    hid = (HOST / "nn_hid.c").read_text(encoding="utf-8")
    for needle in ("const int looking = hos_editor_looking();", "as_stick = mode == 0 || looking", "const int typing = hos_map_editor_active() && hos_text_focus();", "if (key('E')) height = 1;"):
        if needle not in hid:
            fail("host/nn_hid.c: the editor's look or its keys are missing %r" % needle)
    sdl = (HOST / "posix" / "display_sdl.c").read_text(encoding="utf-8")
    if "int hos_editor_look(int begin)" not in sdl or "int hos_editor_looking(void)" not in sdl:
        fail("host/posix/display_sdl.c: no hos_editor_look / hos_editor_looking (a no-op there)")
    editor = (ROOT / "gpu" / "vk" / "vk_editor.cpp").read_text(encoding="utf-8")
    if "host->editor_look(1)" not in editor or "editor_look::picking_allowed(g_look)" not in editor or "hold the right mouse button to look" not in editor:
        fail("gpu/vk/vk_editor.cpp: the look is not asked through the host's member, does not block picking, or the Map tab does not say it")


def check_live_places():
    """The live lights: the module runs only with the map editor on, proves the build before any write, never writes the range or a rig light's object,
    and is ticked from the player's update where the host already calls the game"""
    main = (HOST / "hos_main.c").read_text(encoding="utf-8")
    if 'if (env_on("HOS_MAP_EDITOR")) hos_live_lights_init();' not in main:
        fail("host/hos_main.c: the live lights are not initialised only with HOS_MAP_EDITOR")
    if 'ml_live_init(&mem, !strncmp(hos_main_build_id, "e0f3ccfa", 8), live_log)' not in main or "live_lights_tick(c);" not in main:
        fail("host/hos_main.c: the live module is not given the build check, or is not ticked from the player's update")
    # the quiet around a map change: ours first (quiet, then ask the game) and the game's own early sign, read fresh
    ask = main[main.index("int hos_oot_teleport_ask(int index) {"):][:700]
    if ask.index("ml_live_quiet(") > ask.index("AcquireSRWLockExclusive"):
        fail("host/hos_main.c: hos_oot_teleport_ask asks the game before the live module is quiet")
    reload_fn = main[main.index("int hos_live_reload_map(void) {"):][:1400]
    if "ml_live_quiet(" not in reload_fn:
        fail("host/hos_main.c: the editor's map reload does not make the live module quiet first")
    tick_fn = main[main.index("static void live_lights_tick(Ctx *c) {"):][:2600]
    if "0xee27bf71u" not in tick_fn or "oot_event_playing(c)" not in tick_fn or "ml_live_tick(current[0] ? current : map, loading || loading_now, leaving);" not in tick_fn:
        fail("host/hos_main.c: the live tick does not read the reserved next map, the loading flag and the event fresh and pass them as the early sign")
    live = (HOST / "map_lights_live.c").read_text(encoding="utf-8")
    for off in ("336", "332", "344", "356", "360", "364"):
        if off not in live:
            fail("host/map_lights_live.c: the proven offset %s is not in the table" % off)
    if re.search(r"put\(o, \(unsigned\)L->range", live):
        fail("host/map_lights_live.c: the range is written (the game derives it)")
    if "if (!G.build_ok)" not in live or "never while" in live and "loading" not in live:
        fail("host/map_lights_live.c: the build check or the loading guard is missing")


def check_lights_places(api, editor):
    snap = block(api, "typedef struct MkwVkMapSnapshot {")
    if not re.search(r"MkwVkMapObject \*objects;\s*/\* ---- version 38.*?const MkwVkMapLighting \*lighting;.*?const MkwVkMapModels \*models;", snap, re.S):
        fail("gpu/vk/vk_api.h: MkwVkMapSnapshot does not end with objects, then lighting and models (version 38: appended, in this order)")
    for want in ("host && host->version >= 38 ? s : nullptr", "lights::on_snapshot(", "lights::frame(wk.lview);", "lights::draw_markers(g_work.lview",
                 "lights::draw_lights_tab(u)", "lights::gizmo_press(", "lights::gizmo_update(", "lights::toggle_windows()", "lights::end_frame();", "lights::click(x, y, w.lview)", "lights::script_verb(v, a.args",
                 "lights::report(w.has_sel", "lights::covered(at.x, at.y)", "lights::draw_calibration();", "lights::windows_visible()"):
        if want not in editor:
            fail("gpu/vk/vk_editor.cpp: the hook is missing (map editor, lights): " + want)
    # the worker loads the lighting after the placed objects, the models first
    data = (HOST / "map_editor_data.c").read_text(encoding="utf-8")
    if not 0 <= data.index("mapsnap_build()") < data.index("mapsnap_add_models(fresh)") < data.index("sl_load(scene") < data.index("mapsnap_add_lighting(fresh"):
        fail("host/map_editor_data.c: the worker does not build the objects, then the models, then read and add the lighting")
    # nothing of the new files records a Vulkan command (only Dear ImGui's draw lists and widgets)
    for name in LIGHT_FILES:
        text = (ROOT / "gpu" / "vk" / name).read_text(encoding="utf-8")
        for m in re.finditer(r"\bvk[A-Z]\w*\s*\(|\bvma[A-Z]\w*\s*\(|\bcreate_buffer\b|\bfull_barrier\b|\bVkCommandBuffer\b", text):
            fail("gpu/vk/%s: %s: the editor makes no Vulkan call" % (name, m.group(0)))
    lights = (ROOT / "gpu" / "vk" / "vk_editor_lights.cpp").read_text(encoding="utf-8")
    if "GetBackgroundDrawList" not in lights or "AddLine" not in lights:
        fail("gpu/vk/vk_editor_lights.cpp: the markers are not drawn through Dear ImGui's draw lists")
    # a MkwVkSurface local is zeroed where it is declared: surface_release reads its pointers, and a local nobody filled held garbage (the game aborted, 0xC0000409, a second after a click)
    for m in re.finditer(r"^\s+MkwVkSurface\s+(\w+)\s*;", lights, re.M):
        if m.group(1) in ("hover_surf", "sel_surf"):   # (State's members: S itself is zero-initialised)
            continue
        if not re.search(r"fetch_surface\([^;]*&" + m.group(1) + r"\)", lights[m.end():m.end() + 300]):
            fail("gpu/vk/vk_editor_lights.cpp:%d: MkwVkSurface %s is not zeroed where it is declared" % (lights.count(chr(10), 0, m.start()) + 1, m.group(1)))
    # the filters (editor only): a hidden surface is out of the boxes every pick and draw uses, out of the mesh lookup, the list and the dots
    if "shape_visible(o, k)) continue;   // (a filtered surface is not there" not in lights:
        fail("gpu/vk/vk_editor_lights.cpp: world_boxes_of does not leave out the surfaces the filters hide")
    if "!shape_visible(o, k)) continue;" not in lights[lights.index("bool mesh_owner_of_point("):][:5000]:
        fail("gpu/vk/vk_editor_lights.cpp: mesh_owner_of_point does not skip the surfaces the filters hide")
    if editor.count("object_index_shown") < 2:
        fail("gpu/vk/vk_editor.cpp: the object list and the dots do not leave out the objects the filters hide")
    if 'ell::set_emissive(S.edits, hash, "", S.surf.material, true, S.draft_strength, colour, "", "", shape_name(S.surf.shape))' not in lights:
        fail("gpu/vk/vk_editor_lights.cpp: the shape scope does not write the entry with its shape")
    # the time of day: the host holds it through the game's own setter, once a second, on the game's thread, only with the editor on; the editor asks through the member
    main_c = (HOST / "hos_main.c").read_text(encoding="utf-8")
    for needle in ("static int oot_set_time_seconds(Ctx *c, unsigned seconds)", "int hos_editor_time(int freeze, int seconds, int apply_now)", "now - editor_time.last_ns >= 1000000000LL",
                   "editor_time_tick(c);", "if (!hos_map_editor_active() ||"):
        if needle not in main_c:
            fail("host/hos_main.c: the editor's time of day is missing %r" % needle)
    if "host->editor_time(c.freeze, c.seconds, c.apply_now)" not in editor or "time_sync(g_on.load" not in editor or "draw_time_row();" not in editor:
        fail("gpu/vk/vk_editor.cpp: the time row, its sync with the mode or the call to the host is missing")
    # a light of yours: seen at once, on a usable scale, one log line to a drag, and it says why it cannot be seen
    for needle in ("els::default_intensity(", "els::drawn_reach(", "ImGuiSliderFlags_Logarithmic", "ImGuiSliderFlags_AlwaysClamp", "els::why_not_visible(w)", "flush_edit_log();", "ImGui::ColorEdit3(\"##colpick\""):
        if needle not in lights + (ROOT / "gpu" / "vk" / "vk_editor_light_edit.h").read_text(encoding="utf-8"):
            fail("gpu/vk: the light scale's hook is missing: " + needle)
    # the marks as emitters: one per piece (ee::expand), outlined in the picture, a state line and buttons on the card, a dot in the tree, a list in the Lights tab
    for needle in ("ee::expand(E.marks, surfaces)", "draw_cast_marks(dl, v);", "elay::layout_for(in)", "L.exclude", "cast_dot(shape_casts(hash, slot));",
                   "Cast light (%zu)###castlist", "draw_mark_rows();", "draw_emissive_more(e, material_of(e.material))", "Cast-light outlines"):
        if needle not in lights:
            fail("gpu/vk/vk_editor_lights.cpp: the marks' visibility is missing: " + needle)
    # the card holds only what serves the click (the rest is in Advanced, "Object details"); the scopes say what they cover; the tag has a plate and stays in the free part of the picture
    if 'CollapsingHeader("Details")' in editor or "Object details" not in editor:
        fail("gpu/vk/vk_editor.cpp: the Edit card still folds the object's details, or Advanced has no Object details")
    for needle in ("scope_labels_for(o, hash)", "elay::scope_list(ec, in.piece_picked)", "draw_tag(dl, v, tag, cx, cy);", "ect::place_tag(free,", "L.tree_header", "selected_mark(here, fresh);"):
        if needle not in lights:
            fail("gpu/vk/vk_editor_lights.cpp: the card's words or the tag are missing: " + needle)
    # the see-through surfaces: the ray is tested against the water, translucent and decal shapes the filters leave on; a click steps through them to the solid surface
    for needle in ("see_through_hits(S.hover_wx, S.hover_wy,", "pick_see_through(S.last_click_x, S.last_click_y, p,", "ist::advance(&S.st_cycle", "host->editor_ray(", "ist::candidate(S.filters"):
        if needle not in lights:
            fail("gpu/vk/vk_editor_lights.cpp: the see-through pick is missing: " + needle)
    if "lights::object_at_cursor(" not in editor:
        fail("gpu/vk/vk_editor.cpp: a click on the sky does not look for a see-through surface")
    surface_c = (HOST / "map_editor_surface.c").read_text(encoding="utf-8")
    if "model_piece_placed_area(" not in surface_c or "model_placed_normal(" not in surface_c:
        fail("host/map_editor_surface.c: a piece's area and normal are not the placed ones (scale of the placement)")
    lights_cpp = (ROOT / "gpu/vk/vk_editor_lights.cpp").read_text(encoding="utf-8")
    start = lights_cpp.index("bool mesh_owner_of_point(")
    pick = lights_cpp[start:start + 2400]
    if "ist::usable_half(b.half.x, b.half.y, b.half.z)" not in pick:
        fail("vk_editor_lights.cpp: the solid pick skips flat boxes (a water plane's is flat)")
    if "int hos_editor_ray(" not in surface_c or "model_mesh_ray(&entry->mesh, pieces, xf, origin, dir, &hit)" not in surface_c:
        fail("host/map_editor_surface.c: hos_editor_ray does not test the ray against the mesh reader's triangles")
    # no shape is skipped for its size, no distance cut, no cap on candidates or pieces for picking: the ray against the triangles with a tolerance that grows with the distance, a time budget, the true reason
    owner_text = lights[lights.index("bool mesh_owner_of_point("):][:6000]
    for gone in ("longest_side(b) > 40.0f", "> 150.0f", "n < 8 &&", "p < 48 &&", "< 48;"):
        if gone in owner_text or gone in lights[lights.index("void emit_refresh()"):][:4000]:
            fail("gpu/vk/vk_editor_lights.cpp: a limit that refused big shapes is back: " + gone)
    for needle in ("0.15f + 0.04f * dist", "host->editor_ray(", "over the time budget this frame", "S.hover_why"):
        if needle not in lights:
            fail("gpu/vk/vk_editor_lights.cpp: the mesh pick's ray, tolerance or true reason is missing: " + needle)
    # the drawn reach is the card's; the see-through test takes flat boxes (water planes) and says what it found for every click
    see_text = lights[lights.index("std::vector<SeeHit> see_through_hits("):][:5000]
    if "ist::usable_half(" not in see_text or "half.y > 1e-4f" in see_text:
        fail("gpu/vk/vk_editor_lights.cpp: the see-through test refuses flat boxes again (a water plane's box has no height)")
    for needle in ("see-through test at (", "els::drawn_reach(", "light_reach(cur, true)", "light_reach(l, full)"):
        if needle not in lights:
            fail("gpu/vk/vk_editor_lights.cpp: the see-through log or the drawn reach is missing: " + needle)
    mesh_owner = lights[lights.index("bool mesh_owner_of_point("):]
    if "*out = MkwVkSurface{};" not in mesh_owner[:700]:
        fail("gpu/vk/vk_editor_lights.cpp: mesh_owner_of_point does not zero *out first: its callers give it back whether or not a surface was found")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_places()
    with tempfile.TemporaryDirectory(prefix="map-editor-host-") as tmp:
        base = Path(tmp)
        exe_suffix = ".exe" if os.name == "nt" else ""
        src = base / "store.c"
        src.write_text(STORE, encoding="utf-8")
        exe = base / ("store" + exe_suffix)
        compile_c(a.cc, src, exe)
        run_exe(exe)
        src = base / "mode.c"
        src.write_text(MODE, encoding="utf-8")
        exe = base / ("mode" + exe_suffix)
        compile_c(a.cc, src, exe)
        # (the switch unset, 0, off: the renderer is never asked; 1: asked each time, and its answer is the mode's)
        run_exe(exe, (0, 0, 1))
        run_exe(exe, (0, 0, 1), HOS_MAP_EDITOR="0")
        run_exe(exe, (0, 0, 1), HOS_MAP_EDITOR="off")
        run_exe(exe, (0, 1, 0), HOS_MAP_EDITOR="1")
        run_exe(exe, (1, 1, 1), HOS_MAP_EDITOR="1")
        run_exe(exe, (1, 1, 1), HOS_MAP_EDITOR="2")   # (2: on, and the renderer enters the mode by itself)
        src = base / "gate.c"
        src.write_text(GATE, encoding="utf-8")
        exe = base / ("gate" + exe_suffix)
        compile_c(a.cc, src, exe)
        run_exe(exe, (0,))                          # (a windowed run: behind another window the camera takes nothing)
        run_exe(exe, (0,), HOS_HEADLESS="0")
        run_exe(exe, (1,), HOS_HEADLESS="1")        # (a headless run has no window: in front)
        sdl = (HOST / "posix" / "display_sdl.c").read_text(encoding="utf-8")
        cut = "\n".join(block(sdl, m) for m in ("static void menu_set(int request, int open) {", "static void menu_mouse(int request) {",
                                                 "static void editor_sync(void) {"))
        src = base / "sdl.c"
        src.write_text(SDL.replace("@CUT@", cut), encoding="utf-8")
        exe = base / ("sdl" + exe_suffix)
        compile_c(a.cc, src, exe)
        run_exe(exe, (0,))
        run_exe(exe, (1,), HOS_MAP_EDITOR="1")
    print("PASS: the map editor's host side")


if __name__ == "__main__":
    main()
