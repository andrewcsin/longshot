"""Script mods' UI, the host's side (host/modapi/ui.c) and how it is wired, without a game.

tests/modui_test.c is built with host/modapi/ui.c and host/mod_json.c alone (MODUI_NO_JS: the script's commit() and
onEvents() need a QuickJS context) and runs: nothing made before the first commit (gate 5); a batch applied and its
snapshot; a published snapshot never changed by a later commit, and handed over again until a newer one exists; every
refusal (unknown element or prop, a prop of another element, a bad value, CSS, World, an id used again before the ack, a
cycle, a leaf parent, a Tab outside Tabs, each cap: text, props, depth, nodes, ops, windows, HUD roots, the settings page)
a fault that changes nothing, ops applied before it in the batch included; set merging and null; slots filled by other mods
in load order; the HUD's regions; events to the owning mod's sink, a closed window hidden at once; a gone mod's roots out
of other mods' slots; a debug page (ui.settings's, one a mod) listed closed with no tree, opened and closed by the
player's events, drawn open as a fullscreen window with the focus.

Then the images, icons and canvases, with host/modapi/ui_images.c, host/png_decode.c and the decoding thread (host/posix's
windows.h on Linux), on PNGs made here: an Image's file decoded once for every node naming it, loading then ready; the caps
(a side, 4 MiB an image, 16 MiB a mod, 64 files) and a missing file failing, a src outside the folder refused; icons by
name; a Canvas's draw list and each refusal of one, its caps (10,000 commands a canvas, 20,000 a mod's), and lists and
pixels a snapshot holds outliving a newer list and the mod.

Then, in the source (tests/srccut.py): the runtime gives a mod's UI back before its context (modrt_destroy), the loader
delivers the events at the frame event, calls the mods' requestFlush functions after the update event's listeners and
builds the snapshot after the reap, the host table gives the renderer
modui_host_snapshot and modui_host_post in MkwVkHost's last two places at version 45, the snapshot's one relaxed load with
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
import struct
import subprocess
import sys
import tempfile
import zlib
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
    check(frame.index("if (!modrt_nrunning) {") < frame.index("modui_frame_begin();"),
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
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 45, "gpu/vk/vk_api.h: no version 45")
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    check(re.search(r"void \(\*cheat_set\)\(int i, int on\);\s*/\*.*?\*/\s*const struct MkwVkUiSnapshot \*\(\*ui_snapshot\)\(void\);"
                    r"\s*void \(\*ui_post\)\(const struct MkwVkUiEvent \*event\);\s*/\*.*?\*/\s*int \(\*mod_page\)", host, re.S),
          "gpu/vk/vk_api.h: MkwVkHost does not have ui_snapshot and ui_post after the Mods tab's functions, then version 45's")
    # (version 45: a script mod's page and the permission prompt, after them: gpu/vk/modpage.h; mod_dev and mod_reload,
    #  the dev overlay's, stay in their place unused)
    v39 = ["mod_page", "mod_setting", "mod_setting_set", "mod_permission", "mod_permission_set", "mod_prompt",
           "mod_prompt_answer", "mod_dev", "mod_reload"]
    # (then version 45's, the texture packs': tests/test_texture_pack.py checks them)
    v40 = ["texture_replacement", "texture_replacement_image", "texture_replacement_free"]
    # (then version 45's, script mods switched while the game runs: tests/test_mods_menu.py checks them; the later
    #  functions of version 45 come after them)
    v41 = ["mod_live", "mod_dependents", "mod_restart"]
    check(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 45 and
          re.findall(r"\(\*(\w+)\)", host[host.index("(*ui_post)"):])[1:1 + len(v39 + v40 + v41)] == v39 + v40 + v41,
          "gpu/vk/vk_api.h: MkwVkHost does not have version 45's functions after ui_post, in their order, then the texture packs' and the live switch's")
    backend = read("host/rx_backend.c")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    # (the texture packs' three, then the live switch's three; the later functions come after them)
    at = names.index("modui_host_snapshot") if "modui_host_snapshot" in names else 0
    check(names[at:at + 2] == ["modui_host_snapshot", "modui_host_post"] and
          names[at + 2:at + 11] == ["hos_mod_page", "hos_mod_setting", "hos_mod_setting_set", "hos_mod_permission",
                                    "hos_mod_permission_set", "modrt_prompt", "modrt_prompt_answer", "NULL", "NULL"] and
          names[at + 14:at + 17] == ["hos_mod_live", "hos_mod_dependents", "hos_mod_restart"],
          "host/rx_backend.c: vk_host does not have modui_host_snapshot and modui_host_post, then version 45's, before "
          "the texture packs' three and the live switch's three (%r)" % names[-18:])

    menu = read("gpu/vk/vk_menu.cpp")
    tick = block(menu, "void menu_tick() {")
    check(tick.index("modui_tick();") < tick.index("std::lock_guard lk(menu_mu);") < tick.index("host->take_key_press"),
          "gpu/vk/vk_menu.cpp: menu_tick does not let the mods' UI take its keys first")
    check("if (host && host->take_text && (editing || !modui_owns_text()))" in tick,
          "gpu/vk/vk_menu.cpp: the menu takes the text a mod's field is being typed into")
    record = block(menu, "void menu_record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h, int colour_vision) {")
    check("if (!start && !fps && !open && !mods) {" in record and
          record.index("modui_draw(c, open);") < record.index("if (open) draw_menu(c);"),
          "gpu/vk/vk_menu.cpp: menu_record draws for the mods' UI with nothing to show, or over the menu")
    modui = read("gpu/vk/vk_modui.cpp")
    tick = block(modui, "void modui_tick() {")
    body = tick[tick.index("{") + 1:].lstrip()
    check(body.startswith("if (!host || host->version < 45 || !host->ui_snapshot) return;"),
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
    # (6) a Canvas's pointer: only the focused window's canvases, its moves capped, never while the menu is open; a window
    # the player drags or resizes is told to its mod when the drag ends, if it listens
    check("if (d.collect && (n.events & MKWVK_UI_WANT_POINTER)) canvases.push_back(" in modui and
          "constexpr int64_t kPointerEvery = 33000000;" in modui and "if (want && pointer && !click_taken)" in tick,
          "gpu/vk/vk_modui.cpp: a Canvas hears the pointer outside the focused window, or its moves are not capped")
    menu_branch = tick[tick.index("if (menu_open) {"):tick.index("MkwVkPointer ptr{};")]
    check("canvas_pointer(0, 0, 0, 0, 0);" in menu_branch and "drag_end();" in menu_branch,
          "gpu/vk/vk_modui.cpp: the menu opening leaves a Canvas hovered or a window being dragged")
    end_drag = block(modui, "void drag_end() {")
    check("wants(rk, MKWVK_UI_WANT_MOVE)" in end_drag and "wants(rk, MKWVK_UI_WANT_RESIZE)" in end_drag,
          "gpu/vk/vk_modui.cpp: a window's move or resize is posted to a mod that does not listen")
    replay = read("gpu/vk/vk_replay.cpp")
    check("id == 1 ? menu_is_open() || modui_captures_input() :" in replay,
          "gpu/vk/vk_replay.cpp: option 1 does not hold the game's input back while a mod window has the focus")
    # a debug page (snapshot version 10): drawn as a window while open, opened by OPEN on its node, its close (from the Mods
    # tab) giving the menu back; the fake game's element list the host's
    check("s.kind == MKWVK_UI_SURFACE_WINDOW || (s.kind == MKWVK_UI_SURFACE_DEBUG && s.root >= 0)" in block(
          modui, "bool is_window(const MkwVkUiSurface& s) {") and "if (!is_window(s)) continue;" in block(modui, "void adopt() {")
          and "is_window(snap->surfaces[i]) && window_key(snap->surfaces[i]) == wk" in modui,
          "gpu/vk/vk_modui.cpp: an open debug page is not drawn, focused and closed as a window")
    opener = block(modui, "bool modui_open_debug(const char* mod_id, bool from_menu) {")
    check("MKWVK_UI_EVENT_OPEN" in opener and "s->node" in opener and "debug_back = from_menu" in opener,
          "gpu/vk/vk_modui.cpp: modui_open_debug does not post OPEN on the page's node, or forgets where it came from")
    closer = block(modui, "void close_window(const std::string& wk) {")
    check("if (wk == debug_back)" in closer and "menu_mods_debug_closed(" in closer,
          "gpu/vk/vk_modui.cpp: a debug page opened from the Mods tab does not give the menu back on its close")
    # one place closes a window with the input (modui::window_step, tests/test_modui_layout.py): Back and its mod's own keys
    # (menu_mod_keys, read as the window takes the input, the press that opened it dropped), taken before the menu sees them
    keys = tick[tick.index("auto key = [](int vk)"):]
    check("menu_mod_keys(" in keys and "modui::window_step(editing, listening, cancel, own)" in keys
          and "if (step == modui::kStepClose) {" in keys and keys.index("menu_mod_keys(") < keys.index("bool own = false;"),
          "gpu/vk/vk_modui.cpp: a window's mod's own key does not close it, or not through modui::window_step")
    fake_types = re.search(r"const TYPES = \[(.*?)\];", read("assets/modding/packages/mod-tools/lib/fake-ui.js"), re.S).group(1)
    host_types = re.search(r"type_names\[MKWVK_UI_TYPE_COUNT\] = \{(.*?)\};", read("host/modapi/ui.c"), re.S).group(1)
    check(re.findall(r'"(\w+)"', fake_types) == re.findall(r'"(\w+)"', host_types)[0:] and '"DebugPage"' in fake_types,
          "assets/modding/packages/mod-tools/lib/fake-ui.js: TYPES is not host/modapi/ui.c's type_names (DebugPage)")
    # the images, icons and canvases: the fake game keeps the host's names and caps; the renderer gives back what it made
    snap_h = read("gpu/vk/modui_snapshot.h")
    icons_c = re.findall(r'"([a-z-]+)"', re.search(r"#define MKWVK_UI_ICON_NAMES(.*?)\n\s*enum", snap_h, re.S).group(1))
    fake = read("assets/modding/packages/mod-tools/lib/fake-ui.js")
    icons_js = re.findall(r'"([a-z-]+)"', re.search(r"export const ICONS = Object.freeze\(\[(.*?)\]\)", fake, re.S).group(1))
    check(icons_c == icons_js and len(icons_c) == 30,
          "assets/modding/packages/mod-tools/lib/fake-ui.js: ICONS is not gpu/vk/modui_snapshot.h's MKWVK_UI_ICON_NAMES")
    caps = {}
    for f in ("host/modapi/ui.h", "host/modapi/ui_images.h"):
        for name, value, shift in re.findall(r"#define (MODUI_\w+) \(?(\d+)u?(?: << (\d+)\))?", read(f)):
            caps[name] = int(value) << int(shift or 0)
    js_caps = {k: int(eval(v, {})) for k, v in re.findall(r"(\w+): (\d+(?: << \d+)?)", fake[fake.index("export const CAPS"):
                                                                                       fake.index("const OPTIONS_MAX")])}
    for c_name, js_name in (("MODUI_CANVAS_CMDS", "canvasCommands"), ("MODUI_DRAW_CMDS", "drawCommands"),
                            ("MODUI_PATH_POINTS", "pathPoints"), ("MODUI_CANVAS_POINTS", "canvasPoints"),
                            ("MODUI_DRAW_TEXT", "drawText"), ("MODUI_CANVAS_TEXT", "canvasText"),
                            ("MODUI_CLIP_DEPTH", "clipDepth"), ("MODUI_IMAGES", "images"),
                            ("MODUI_IMAGE_FILE_BYTES", "imageFileBytes"), ("MODUI_IMAGE_SIDE", "imageSide"),
                            ("MODUI_IMAGE_BYTES", "imageBytes"), ("MODUI_IMAGES_BYTES", "imagesBytes"),
                            ("MODUI_IMAGE_PATH", "imagePath")):
        check(caps.get(c_name) is not None and caps.get(c_name) == js_caps.get(js_name),
              "fake-ui.js CAPS.%s (%r) is not the host's %s (%r)" % (js_name, js_caps.get(js_name), c_name, caps.get(c_name)))
    runtime_js = read("modapi/ui/runtime.js")
    check("const CANVAS_CMDS = %d, PATH_POINTS = %d, DRAW_TEXT = %d, CLIP_DEPTH = %d, COORD = 16384;" % (
          caps["MODUI_CANVAS_CMDS"], caps["MODUI_PATH_POINTS"], caps["MODUI_DRAW_TEXT"], caps["MODUI_CLIP_DEPTH"]) in runtime_js,
          "modapi/ui/runtime.js: the Canvas's caps are not the host's")
    gone_branch = block(modui, "void modui_tick() {")
    gone_branch = gone_branch[gone_branch.index("if (!snap) {"):gone_branch.index("if (snap->layout != snap_serial)")]
    check("textures_keep(nullptr)" in gone_branch,
          "gpu/vk/vk_modui.cpp: the mods' images' textures are kept when the mods' UI is gone")
    check("textures_keep(snap);" in block(modui, "void adopt() {"),
          "gpu/vk/vk_modui.cpp: a texture of an image no snapshot names is not given back")
    canvas = block(modui, "void draw_canvas(")
    check("while (clips--) dl->PopClipRect();" in canvas and canvas.count("PushClipRect") == 2,
          "gpu/vk/vk_modui.cpp: draw_canvas does not pop each clip it pushed")
    imgui = read("gpu/vk/vk_imgui.cpp")
    check("ii.DescriptorPoolSize = 16 + kUserTextures;" in imgui and "users.size() + releasing.size() >= (size_t)kUserTextures"
          in imgui, "gpu/vk/vk_imgui.cpp: the backend's pool has no room for the mods' images' textures, or they are not capped")
    check("WantDestroyNextFrame = true" in block(imgui, "void user_texture_release(ImTextureData* tex) {"),
          "gpu/vk/vk_imgui.cpp: a mod's texture is not destroyed through ImGui's own path")
    images_c = read("host/modapi/ui_images.c")
    check(images_c.index("int modui_images_frame(void) {") < images_c.index("if (!live) return 0;", images_c.index("int modui_images_frame(void) {")),
          "host/modapi/ui_images.c: modui_images_frame does work with no image (gate 5)")
    # (the World roots' move decided between them: world_resolve, a snapshot when either changed)
    check(re.search(r"if \(modui_images_frame\(\)\) dirty = 1;.*?\n\s*if \(!dirty(?: && !moved)?\) return;", end, re.S),
          "host/modapi/ui.c: modui_frame_end does not take the decoded images before it decides on a snapshot")

    # (a fullscreen window: its body ends above its status bar, the prompt strip's height at the menu's size, and its focused
    # control's help is drawn there, never in a box over its body; the shoulders switch its tabs before they move between
    # windows; a Text that does not wrap is cut with an ellipsis, its lines placed by its textAlign)
    whole = block(modui, "void modui_draw(ui::Ctx& c, bool menu_open) {")
    check("ui::prompt_bar_top(c)" in whole and "modui::window_frame_full(scr.v, status_h)" in whole
          and "scr.v.h - modui::kTitleBar - status_h" in whole,
          "gpu/vk/vk_modui.cpp: a fullscreen window's body does not end above the status bar (the prompt strip)")
    check(whole.index("if (full) {") < whole.index("status_help = node") < whole.index("} else if (node >= 0 && snap->nodes[node].help")
          and "ellipsized(c.f.body, px, status_help" in whole,
          "gpu/vk/vk_modui.cpp: a fullscreen window's help is drawn over its body, not in its status bar")
    tick = block(modui, "void modui_tick() {")
    check(tick.index("tabs_by_shoulders() && shoulder_tabs(") < tick.index("focus_window(can["),
          "gpu/vk/vk_modui.cpp: the shoulders do not switch a fullscreen window's tabs")
    node_draw = block(modui, "void draw_node(Draw& d, int node, ImU32 ink, bool bare) {")
    text = node_draw[node_draw.index("case MKWVK_UI_TEXT: {"):node_draw.index("case MKWVK_UI_SECTION:")]
    check("modui::text_wraps(*snap, node)" in text and "n.text_align" in text,
          "gpu/vk/vk_modui.cpp: a Text's wrap is not modui::text_wraps's (a Button's label one line) or its textAlign is not read")
    check("ellipsized(f, p, b0, e0, w)" in block(modui, "void text_lines("),
          "gpu/vk/vk_modui.cpp: a Text that does not wrap is not cut with an ellipsis")
    layout = read("gpu/vk/modui_layout.cpp")
    check("text_wraps(s_, node)" in block(layout, "void Layout::text_size("),
          "gpu/vk/modui_layout.cpp: a Text is measured with another wrap than it is drawn with")
    fake = read("assets/modding/packages/mod-tools/lib/fake-ui.js")
    status = re.search(r"constexpr float kStatusBar = (\d+);", read("gpu/vk/modui_layout.h"))
    check(status and "FULLSCREEN_BODY = Object.freeze({ width: 1920, height: 1080 - 54 - %s })" % status.group(1) in fake,
          "fake-ui.js FULLSCREEN_BODY is not the renderer's fullscreen body (1080 less kTitleBar and kStatusBar)")

    build = read("nx2/build.py")
    check(re.search(r'imgui_users = \([^)]*"vk_modui.cpp"', build), "nx2/build.py: vk_modui.cpp is not built with Dear ImGui")


def png(w, h, pixel):
    """A PNG of w x h RGBA8 pixels, pixel(x, y) -> (r, g, b, a): made here, no game art"""
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw += bytes(pixel(x, y))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 1)) + chunk(b"IEND", b""))


def write_pngs(folder):
    """modui_test.c's images: ok.png (3 x 2: red first, blue last), wide.png (a side past 2048), big.png (past 4 MiB
    decoded), m0..m4.png (4 MiB each decoded: three fit beside ok.png in a mod's 16 MiB)"""
    img = Path(folder) / "img"
    img.mkdir()
    colours = [(255, 0, 0, 255), (0, 255, 0, 255), (255, 255, 255, 255), (0, 0, 0, 255), (9, 9, 9, 255), (0, 0, 255, 255)]
    (img / "ok.png").write_bytes(png(3, 2, lambda x, y: colours[y * 3 + x]))
    (img / "wide.png").write_bytes(png(2049, 1, lambda x, y: (1, 2, 3, 255)))
    (img / "big.png").write_bytes(png(1100, 1000, lambda x, y: (0, 0, 0, 0)))
    for k in range(5):
        (img / ("m%d.png" % k)).write_bytes(png(1024, 1024, lambda x, y: (0, 0, 0, 0)))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "modui_test" + (".exe" if os.name == "nt" else ""))
        # (the images' thread takes host/posix's windows.h on Linux, as worker.c's; png_decode.c inflates with miniz)
        miniz = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
                 "-DMINIZ_NO_TIME"]
        posix = ([] if os.name == "nt" else ["-I", str(ROOT / "host/posix"), "-D_GNU_SOURCE"])
        build = [a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Werror=implicit-function-declaration", "-DMODUI_NO_JS",
                 "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng"),
                 "-I", str(ROOT / "third_party/miniz")] + posix + miniz + [
                 str(ROOT / "tests/modui_test.c"), str(ROOT / "host/modapi/ui.c"), str(ROOT / "host/modapi/ui_images.c"),
                 str(ROOT / "host/png_decode.c"), str(ROOT / "third_party/miniz/miniz.c"), str(ROOT / "host/mod_json.c")] + (
                 [] if os.name == "nt" else [str(ROOT / "host/posix/win32_posix.c"), "-lpthread", "-ldl"]) + ["-lm", "-o", exe]
        # with AddressSanitizer where the compiler has it (a snapshot freed while the renderer holds it, a rollback that
        # writes past a node, are crashes then, not luck); without it elsewhere (llvm-mingw has none), said so
        sanitized = subprocess.run(build[:1] + ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] + build[1:],
                                   capture_output=True, text=True).returncode == 0
        if not sanitized:
            print("note: this compiler builds no AddressSanitizer: modui_test runs without it")
            subprocess.run(build, check=True)
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=0", UBSAN_OPTIONS="halt_on_error=1")
        write_pngs(tmp)
        out = subprocess.run([exe, tmp], capture_output=True, text=True, timeout=300, env=env)
        sys.stdout.write(out.stdout)
        if out.returncode:
            raise SystemExit("FAIL: modui_test exited %d: %s" % (out.returncode, out.stderr[-2000:]))
    print("PASS: the mods' UI's wiring: the runtime, the loader, the host table at version 45, the renderer's hooks")


if __name__ == "__main__":
    main()
