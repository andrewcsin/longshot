"""Script mods' UI, the host's side (host/modapi/ui.c) and how it is wired, without a game.

tests/modui_test.c is built with host/modapi/ui.c and host/mod_json.c alone (MODUI_NO_JS: the script's commit() and
onEvents() need a QuickJS context) and runs: nothing made before the first commit (gate 5); a batch applied and its
snapshot; a published snapshot never changed by a later commit, and handed over again until a newer one exists; every
refusal (unknown element or prop, a prop of another element, a bad value, CSS, World, an id used again before the ack, a
cycle, a leaf parent, a Tab outside Tabs, each cap: text, props, depth, nodes, ops, windows, HUD roots, the settings page)
a fault that changes nothing, ops applied before it in the batch included; set merging and null; slots filled by other mods
in load order; the HUD's regions; events to the owning mod's sink, a closed window hidden at once; a gone mod's roots out
of other mods' slots.

Then, in the source (tests/srccut.py): the runtime gives a mod's UI back before its context (modrt_destroy), the loader
delivers the events at the frame event, calls the mods' requestFlush functions after the update event's listeners and
builds the snapshot after the reap, the host table gives the renderer
modui_host_snapshot and modui_host_post in MkwVkHost's last two places at version 38, the snapshot's one relaxed load with
nothing new, and the renderer's hooks: its tick before the menu reads keys, nothing drawn and no ImGui frame for it while
no mod shows anything, a World root's drawing drawing its children (its label), the game's input held back while a mod window has the focus, the menu's text input left to a mod's
field while it has the keyboard; and the window model: a window takes the focus only when its mod asks (the host's default
and the renderer's opening), the mouse let go for the menu and the mod windows from one place (menu_tick, never
modui_tick), a click tested against every window drawn (its close box closing it with or without the focus, one outside
every window giving the input back), and the windows' places told to the window's thread for its clicks.

python -I -B tests/test_modui.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def source_checks():
    runtime = read("host/modapi/runtime.c")
    destroy = block(runtime, "void modrt_destroy(ModRt *m) {")
    check(0 <= destroy.index("modui_mod_gone(m);") < destroy.index("JS_FreeContext(m->cx);"),
          "host/modapi/runtime.c: modrt_destroy does not give the mod's UI back before its context")

    loader = read("host/modapi/loader.c")
    frame = block(loader, "static void on_frame(void *user, uint64_t frame) {")
    check(frame.index("modrt_frame_begin(") < frame.index("modui_frame_begin();")
          < frame.index("lsapi_fire_game_frame(&frame_payload);"),
          "host/modapi/loader.c: the UI's events are not delivered before the frame event (in the frame's budget)")
    check(frame.index("if (!modrt_nrunning) return;") < frame.index("modui_frame_begin();"),
          "host/modapi/loader.c: the UI's events are looked at with no mod running")
    update = block(loader, "static void on_update(void *user, uint64_t frame) {")
    check(0 <= update.index("modrt_reap(on_gone);") < update.rindex("modui_frame_end();"),
          "host/modapi/loader.c: the snapshot is not built after the reap")
    check(update.index("modui_frame_end();") < update.index("lsapi_fire_game_update(&frame_payload);"),
          "host/modapi/loader.c: with no mod running, the snapshots given back are not freed")
    check(update.index("lsapi_fire_game_update(&frame_payload);") < update.index("modui_update_end();")
          < update.index("modrt_writes_apply();"),
          "host/modapi/loader.c: the mods' requestFlush functions are not called after the update event's listeners")

    ui = read("host/modapi/ui.c")
    take = block(ui, "const MkwVkUiSnapshot *modui_host_snapshot(void) {")
    body = take[take.index("{") + 1:].lstrip()
    check(body.startswith("if (__atomic_load_n(&latest, __ATOMIC_RELAXED)) {"),
          "host/modapi/ui.c: modui_host_snapshot is not one relaxed load while nothing is new")
    check("doc: docs/dev/reference/architecture.md#mod-ui-in-the-renderer" in ui[:ui.index("const MkwVkUiSnapshot *modui_host_snapshot")][-200:],
          "host/modapi/ui.c: modui_host_snapshot lost its doc: anchor")
    end = block(ui, "void modui_frame_end(void) {")
    check(end.index("free_retired();") < end.index("if (!dirty && !moved) return;"),
          "host/modapi/ui.c: the snapshots the renderer let go are not freed at every frame's end")

    api = read("gpu/vk/vk_api.h")
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 38, "gpu/vk/vk_api.h: no version 38")
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    check(re.search(r"void \(\*cheat_set\)\(int i, int on\);\s*/\*.*?\*/\s*const struct MkwVkUiSnapshot \*\(\*ui_snapshot\)\(void\);"
                    r"\s*void \(\*ui_post\)\(const struct MkwVkUiEvent \*event\);\s*/\*.*?\*/\s*int \(\*mod_page\)", host, re.S),
          "gpu/vk/vk_api.h: MkwVkHost does not have ui_snapshot and ui_post after the Mods tab's functions, then version 39's")
    # (version 39: a script mod's page, the permission prompt and the dev overlay, after them: gpu/vk/modpage.h)
    v39 = ["mod_page", "mod_setting", "mod_setting_set", "mod_permission", "mod_permission_set", "mod_prompt",
           "mod_prompt_answer", "mod_dev", "mod_reload"]
    # (then version 40's, the texture packs': tests/test_texture_pack.py checks them)
    v40 = ["texture_replacement", "texture_replacement_image", "texture_replacement_free"]
    # (then version 41's, script mods switched while the game runs: tests/test_mods_menu.py checks them)
    v41 = ["mod_live", "mod_dependents", "mod_restart"]
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 41 and
          re.findall(r"\(\*(\w+)\)", host[host.index("(*ui_post)"):])[1:] == v39 + v40 + v41,
          "gpu/vk/vk_api.h: MkwVkHost does not have version 39's functions after ui_post, in their order, then 40's and 41's")
    backend = read("host/rx_backend.c")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    # (version 40's three, then version 41's three, last)
    check(names[-17:-15] == ["modui_host_snapshot", "modui_host_post"] and
          names[-15:-6] == ["hos_mod_page", "hos_mod_setting", "hos_mod_setting_set", "hos_mod_permission",
                            "hos_mod_permission_set", "modrt_prompt", "modrt_prompt_answer", "modrt_dev", "modrt_reload"] and
          names[-3:] == ["hos_mod_live", "hos_mod_dependents", "hos_mod_restart"],
          "host/rx_backend.c: vk_host does not have modui_host_snapshot and modui_host_post, then version 39's, before "
          "version 40's three and 41's three (%r)" % names[-18:])

    menu = read("gpu/vk/vk_menu.cpp")
    tick = block(menu, "void menu_tick() {")
    check(tick.index("modui_tick();") < tick.index("std::lock_guard lk(menu_mu);") < tick.index("host->take_key_press"),
          "gpu/vk/vk_menu.cpp: menu_tick does not let the mods' UI take its keys first")
    check("if (host && host->take_text && (editing || !modui_owns_text()))" in tick,
          "gpu/vk/vk_menu.cpp: the menu takes the text a mod's field is being typed into")
    record = block(menu, "void menu_record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h) {")
    check("if (!start && !fps && !open && !mods) {" in record and
          record.index("modui_draw(c, open);") < record.index("if (open) draw_menu(c);"),
          "gpu/vk/vk_menu.cpp: menu_record draws for the mods' UI with nothing to show, or over the menu")
    modui = read("gpu/vk/vk_modui.cpp")
    tick = block(modui, "void modui_tick() {")
    body = tick[tick.index("{") + 1:].lstrip()
    check(body.startswith("if (!host || host->version < 38 || !host->ui_snapshot) return;"),
          "gpu/vk/vk_modui.cpp: modui_tick does more than ask the host first")
    gone = tick[tick.index("if (!snap) {"):tick.index("if (snap->layout != snap_serial)")]
    check("by_key.clear()" in gone and "snap_serial = 0;" in gone and "drawn.clear();" in gone and "post_rects(false);" in gone,
          "gpu/vk/vk_modui.cpp: a snapshot gone after one leaves its nodes' state, or its windows' places with the window")
    # the window model: no focus unless asked; one place tells the window to let the mouse go; clicks on every window drawn
    check("want.node = i, want.surface = (uint8_t)surface, want.focus = 0;" in ui,
          "host/modapi/ui.c: a window takes the focus when its mod did not ask")
    check("WM_APP + 8" not in tick and "PostMessageA(app_window(), WM_APP + 8" not in modui,
          "gpu/vk/vk_modui.cpp: the mod windows tell the window to let the mouse go themselves (vk_menu.cpp does, for both)")
    menu_post = block(menu, "void menu_tick() {")
    check("const bool free_mouse = now_open || modui_window_focused();" in menu_post and
          "PostMessageA(app_window(), WM_APP + 8, (WPARAM)free_mouse," in menu_post,
          "gpu/vk/vk_menu.cpp: the mouse is not let go for a focused mod window from the menu's one place")
    clicks = tick[tick.index("MkwVkPointer ptr{};"):tick.index("const bool want = !focus_win.empty();")]
    check("modui::window_at(frames," in clicks and "part == modui::kClose" in clicks and "close_window(wk);" in clicks
          and 'focus_window("");' in clicks and "focus_window(wk);" in clicks,
          "gpu/vk/vk_modui.cpp: a click is not tested against every window drawn before the focus is looked at (a close box "
          "of a window without the focus, a click outside giving the input back)")
    check(tick.index("post_rects(menu_open);") < tick.index("MkwVkPointer ptr{};"),
          "gpu/vk/vk_modui.cpp: the windows' places are not told to the window's thread")
    for name in ("host/display.c", "host/posix/display_sdl.c"):
        check("hos_ui_rects_set(&ui_rects," in read(name) and "hos_ui_rects_hit(&ui_rects," in read(name),
              name + ": a click on a mod's window with no menu open is not the renderer's")
    check("if (inside(f.hit)) {" in modui and "inside(f.r)" not in modui,
          "gpu/vk/vk_modui.cpp: the mouse finds a control where a Scroll hides it (not its clipped rectangle)")
    check(modui.count("0.0f, it->most)") == 1 and "0.0f, most);" in modui,
          "gpu/vk/vk_modui.cpp: a scroll offset is stored past its end")
    check("front && (GetAsyncKeyState(vk) & 0x8000)" in modui and modui.count("GetAsyncKeyState(") == 1,
          "gpu/vk/vk_modui.cpp: keys held in another program read as the game's")
    shown = block(modui, "bool modui_shown() {")
    check(shown[shown.index("{") + 1:].lstrip().startswith("if (!snap) return false;"),
          "gpu/vk/vk_modui.cpp: modui_shown does more than a pointer check with no snapshot")
    # a World root is a container (modui_layout.cpp leaf() leaves it out): drawing it draws its children, the label over
    # its point. Grouped with the leaves that draw nothing, it showed no label over any enemy (enemy-names' first run)
    draw = block(modui, "void draw_node(Draw& d, int node, ImU32 ink, bool bare) {")
    check("case MKWVK_UI_WORLD:" in draw, "gpu/vk/vk_modui.cpp: draw_node names no branch for a World root")
    world = draw[draw.index("case MKWVK_UI_WORLD:"):]
    world = world[:world.index("break;")]
    check("draw_children(d, node," in world,
          "gpu/vk/vk_modui.cpp: draw_node draws nothing of a World root: its label (its children) is never shown")
    replay = read("gpu/vk/vk_replay.cpp")
    check("id == 1 ? menu_is_open() || modui_captures_input() :" in replay,
          "gpu/vk/vk_replay.cpp: option 1 does not hold the game's input back while a mod window has the focus")
    build = read("nx2/build.py")
    check(re.search(r'imgui_users = \([^)]*"vk_modui.cpp"', build), "nx2/build.py: vk_modui.cpp is not built with Dear ImGui")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "modui_test" + (".exe" if os.name == "nt" else ""))
        build = [a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Werror=implicit-function-declaration", "-DMODUI_NO_JS",
                 "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng"),
                 str(ROOT / "tests/modui_test.c"), str(ROOT / "host/modapi/ui.c"), str(ROOT / "host/mod_json.c"), "-lm", "-o", exe]
        # with AddressSanitizer where the compiler has it (a snapshot freed while the renderer holds it, a rollback that
        # writes past a node, are crashes then, not luck); without it elsewhere (llvm-mingw has none), said so
        sanitized = subprocess.run(build[:1] + ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] + build[1:],
                                   capture_output=True, text=True).returncode == 0
        if not sanitized:
            print("note: this compiler builds no AddressSanitizer: modui_test runs without it")
            subprocess.run(build, check=True)
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=0", UBSAN_OPTIONS="halt_on_error=1")
        out = subprocess.run([exe], capture_output=True, text=True, timeout=120, env=env)
        sys.stdout.write(out.stdout)
        if out.returncode:
            raise SystemExit("FAIL: modui_test exited %d: %s" % (out.returncode, out.stderr[-2000:]))
    print("PASS: the mods' UI's wiring: the runtime, the loader, the host table at version 38, the renderer's hooks")


if __name__ == "__main__":
    main()
