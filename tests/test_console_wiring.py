"""The Debug tools console's wiring, read from the source (no game, no GPU, no window): what the pure tests cannot see because it lives in
vk_menu.cpp, vk_console.cpp, vk_api.h and the host's table.

  - the key list menu_tick polls is the console's (vk_console.h Key, in order, the toggle and L last), and the console is ticked after the
    mouse is read and before the menu's own Esc and Home logic, with the menu's Insert, Esc, F1, Enter, Home and F10 presses of a tick it
    owned dropped and a 50 ms guard on Esc and Enter;
  - the console acts only while Debug tools is on (menu_tick passes cheats_on(), the console closes without it and never opens over the
    Insert menu), and the toggle key's own ` and ~ are not accepted into the line;
  - menu_is_open() (the host's "drop the game's input" signal) and the window's mouse release include the console, and the text queue is
    on while it is open;
  - the console is drawn last in menu_record and menu_record_image (over the FPS counter), costs nothing while closed (the early-out),
    and its clock is moved on once a tick, by menu_tick, and only read by the drawing;
  - the Debug tab has the Console, Console height and Notify time rows after Save my pipeline list, shown only with Debug tools on, saved as
    con_height and con_notifytime, and left alone by the Quality preset;
  - the history file is longshot_console_history.txt beside the options file, read once, the first time the console opens;
  - MkwVkHost's console_* members are at the end, the host's table binds them by position, MKWVK_API_VERSION is at least 34, and the
    host's calls run the console door of the registry;
  - Libertinus Mono is a font of the build (ui_fonts.py, the loader, ui::Fonts::mono) and the drawing uses it; vk_console.cpp is an ImGui
    user of the build.

python -I -B tests/test_console_wiring.py [--root OTHER_CHECKOUT]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def code(text):
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


KEY_NAMES = {"kInsert": "VK_INSERT", "kUp": "VK_UP", "kDown": "VK_DOWN", "kLeft": "VK_LEFT", "kRight": "VK_RIGHT", "kEsc": "VK_ESCAPE", "kF1": "VK_F1",
             "kEnter": "VK_RETURN", "kDelete": "VK_DELETE", "kBack": "VK_BACK", "kQ": "'Q'", "kE": "'E'", "kTab": "VK_TAB", "kPageUp": "VK_PRIOR",
             "kPageDown": "VK_NEXT", "kHome": "VK_HOME", "kEnd": "VK_END", "kF10": "VK_F10", "kBacktick": "VK_OEM_3", "kL": "'L'"}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", default=str(ROOT))
    root = Path(p.parse_args().root)

    def read(rel):
        return (root / rel).read_text(encoding="utf-8")

    menu, con, conh, api, backend = read("gpu/vk/vk_menu.cpp"), read("gpu/vk/vk_console.cpp"), read("gpu/vk/vk_console.h"), read("gpu/vk/vk_api.h"), read("host/rx_backend.c")
    tick = body(menu, "void menu_tick() {")

    # ---- the keys ----
    enum = re.search(r"enum Key \{(.*?)\};", code(conh), re.S).group(1)
    names = [n.strip() for n in enum.split(",") if n.strip()]
    need(names[-1] == "kKeys" and names[:-1] == list(KEY_NAMES), "vk_console.h: Key is not menu_tick's key list in order, the toggle and L last")
    poll = re.search(r"static const int keys\[K_N\] = \{(.*?)\};", code(tick), re.S).group(1)
    listed = [k.strip() for k in poll.split(",") if k.strip()]
    need(listed == list(KEY_NAMES.values()), "menu_tick: the keys it polls are not the console's Key list, in order: %r" % listed)
    need("K_N = %d" % len(KEY_NAMES) in tick and "static_assert(K_N == console::kKeys" in tick, "menu_tick: K_N is not the console's key count, checked at compile time")

    # ---- where it is ticked, and what it takes from the menu ----
    at_tick = tick.index("console::tick(in)")
    need(tick.index("host->pointer(&ptr)") < at_tick < tick.index("const bool esc_opens"), "menu_tick: the console is not ticked after the mouse and before the Esc and Home logic")
    need(tick.index("take_text(") < at_tick, "menu_tick: the console is ticked before the text is read")
    eat = body(tick[at_tick:], "if (cr.eat) {")
    for k in (0, 5, 6, 7, 15, 17):
        need("press[%d]" % k in eat, "menu_tick: the console's tick does not drop the menu's press %d (Insert, Esc, F1, Enter, Home, F10)" % k)
    need("edit_keys_until = prof_now() + 50000000LL" in eat, "menu_tick: no 50 ms guard on the Esc or Enter the console took")
    need("in.debug_tools = cheats_on();" in tick and "in.menu_open = open_now.load();" in tick, "menu_tick: the console is not told Debug tools and the Insert menu's state")
    need("console_now_ms(true)" in tick and tick.count("console_now_ms(") == 1, "menu_tick: the console's clock is not moved on exactly once a tick")
    need("host->take_text(console_text ? HOS_TEXT_ON :" in tick and "console_text = console::captures_input()" in tick, "menu_tick: the text queue is not on while the console is open")
    need("(open_now.load() || console::captures_input()) && host && host->pointer" in tick, "menu_tick: the pointer is not read for the console")
    for name in ("CONSOLE", "TAB", "SHTAB", "PGUP", "PGDN", "CTRLL"):
        need('{"%s",' % name in tick, "menu_tick: RX_VK_MENU_SCRIPT has no %s" % name)
    need("if ((editing || console::captures_input()) && !strcmp(key, k.name))" in tick, "menu_tick: the script's editing keys do not reach the console")

    # ---- Debug tools, the Insert menu, and the key's own character ----
    ct = body(con, "Result tick(const Input& in) {")
    gate = ct[ct.index("if (!in.debug_tools || in.menu_open)"):ct.index("con.pad_mode = in.pad_last;")]
    need("con.set_open(false, now)" in gate and "return res;" in gate and "pump->resync()" in gate, "vk_console.cpp: the console does not close and forget without Debug tools or over the Insert menu")
    need(ct.index("in.press[kBacktick]") > ct.index("return res;"), "vk_console.cpp: the toggle is read before the Debug tools gate")
    ui = read("gpu/vk/console_ui.h")
    need(re.search(r"line_char_ok\(unsigned c\) \{ return c >= 0x20 && c <= 0x7e && c != '`' && c != '~'; \}", ui), "console_ui.h: ` and ~ are accepted into the line")
    need("(in.press[kInsert] && !in.shift) || in.press[kF1] || in.press[kF10]" in ct, "vk_console.cpp: Insert, F1 and F10 do not close the console (Shift+Insert pastes)")
    need("case kVkHome: con.key(cu::Key::kHome" in ct, "vk_console.cpp: Home is not the caret's")

    # ---- the host's signals ----
    need(re.search(r"bool menu_is_open\(\) \{ return open_now\.load\(std::memory_order_relaxed\) \|\| console::captures_input\(\); \}", menu), "menu_is_open() does not include the console")
    need("const bool free_mouse = now_open || console::captures_input();" in tick and "WPARAM)free_mouse" in tick, "menu_tick: the window does not let the mouse go for the console")

    # ---- drawing ----
    rec = body(menu, "void menu_record(")
    img = body(menu, "void menu_record_image(")
    for fn, name in ((rec, "menu_record"), (img, "menu_record_image")):
        need("console_now_ms(false)" in fn and "console::wants_frame(" in fn, "%s: no early-out term for the console" % name)
        need(fn.index("draw_fps(c, open)") < fn.index("console::draw(c, console_frame(c), now_ms)"), "%s: the console is not drawn over the FPS counter" % name)
    need("!start && !fps && !open && !con" in rec and "!open && !fps && !con" in img, "the early-outs do not have the console's term")
    need("c.f.mono" in con and "ImFont* font = c.f.mono;" in con, "vk_console.cpp does not draw with the monospace face")

    # ---- the rows: the Console module's (gpu/vk/menu/console.cpp, #1633), in the Developer section after Save my pipeline list ----
    mod = read("gpu/vk/menu/console.cpp")
    pieces = mod.split(".row({")[1:]
    need(len(pieces) == 3, "menu/console.cpp: not the Console, Console height and Notify time rows")
    console_row, height_row, notify_row = pieces
    need('.key = "console"' in console_row and '.label = "Console"' in console_row and ".kind = menu::Kind::Action" in console_row and ".on_activate = MENU_HOOK(menu_open_console)" in console_row,
         "menu/console.cpp: the Console row does not open the console")
    need('.key = "con_height"' in height_row and '.label = "Console height"' in height_row and ".value = &opts.con_height" in height_row and ".lo = 0, .hi = 2" in height_row,
         "menu/console.cpp: Console height is not saved as con_height")
    need('.key = "con_notifytime"' in notify_row and '.label = "Notify time"' in notify_row and ".value = &opts.con_notifytime" in notify_row and ".lo = 0, .hi = 3" in notify_row,
         "menu/console.cpp: Notify time is not saved as con_notifytime")
    orders = [int(re.search(r'menu::after\("save_pipeline_list"\)\.order\((\d+)\)', piece).group(1)) for piece in pieces]
    pace = int(re.search(r'\.hint = hn_pace\}, menu::after\("save_pipeline_list"\)\.order\((\d+)\)', read("gpu/vk/menu/framegen.cpp")).group(1))
    need(orders == sorted(orders) and len(set(orders)) == 3 and orders[-1] < pace,
         "menu/console.cpp: the Console, Console height and Notify time rows are not, in that order, after Save my pipeline list and before Frame pacing")
    need(height_row.count(".preset_exempt = true") == 1 and notify_row.count(".preset_exempt = true") == 1 and ".preset_exempt" not in console_row,
         "menu/console.cpp: the console's two settings are not exempt from the Quality preset")
    for piece in pieces:
        need(".shown = MENU_HOOK(menu_cheats_on)" in piece, "menu/console.cpp: a console row is shown without Debug tools")
    need(re.search(r"bool menu_cheats_on\(\) \{ return cheats_on\(\); \}", menu) and "bool menu_cheats_on();" in read("gpu/vk/menu_module.h"),
         "vk_menu.cpp: menu_cheats_on is not the debug tools' own test")
    opens = body(menu, "void menu_open_console() {")
    need("open_now = false" in opens and "console::request_open();" in opens, "vk_menu.cpp: the Console row does not close the menu and open the console")
    hdr = read("gpu/vk/vk_menu.h")
    need("int con_height = 1;" in hdr and "int con_notifytime = 2;" in hdr, "vk_menu.h: the console's defaults are not Half and 5 s")

    # ---- the history file ----
    need('"longshot_console_history.txt"' in menu and "ini.find_last_of" in menu, "vk_menu.cpp: the history file is not beside the options file")
    need("history_loaded = true;" in con and con.count("history_loaded") == 3 and "read_file(in.history_path)" in con, "vk_console.cpp: the history is not read once, the first time the console opens")

    # ---- the host's calls ----
    ver = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    need(ver >= 41, "vk_api.h: MKWVK_API_VERSION is below 41, the console's calls")
    decl = code(body(api, "typedef struct MkwVkHost {"))
    fields = [re.search(r"\(\*(\w+)\)", d).group(1) for d in decl.split(";") if "(*" in d]
    need(fields[-5:] == ["console_run", "console_result", "console_name", "console_feed", "console_room"] and fields[-6] == "cheat_set", "vk_api.h: the console's calls are not the last five members of MkwVkHost, after the Mods tab's cheat_set")
    table = code(backend[backend.index("static const MkwVkHost vk_host = {"):])
    table = [v.strip() for v in table[:table.index("};")].split("{", 1)[1].split(",") if v.strip()]
    need(table[-5:] == ["host_console_run", "host_console_result", "host_console_name", "host_console_feed", "host_console_room"] and len(table) == len(fields) + 1, "host/rx_backend.c: the console's calls are not bound, by position, at the end of the table")
    need("hos_console_run(CON_DOOR_UI, 0, debug_tools, line, &reply, ticket)" in backend, "host/rx_backend.c: the console's line does not run as the console door")
    need("h->version >= 41" in con, "vk_console.cpp: the host's console calls are used without checking the API version")

    # ---- the font and the build ----
    need('("longshot_font_mono", MONO, "LibertinusMono-Regular.ttf")' in read("nx2/ui_fonts.py") and 'MONO = os.path.join(ROOT, "third_party", "libertinus-mono")' in read("nx2/ui_fonts.py"),
         "nx2/ui_fonts.py: Libertinus Mono is not compiled in from third_party/libertinus-mono")
    imgui = read("gpu/vk/vk_imgui.cpp")
    need("longshot_font_mono[]" in imgui and "bundled_font(longshot_font_mono, longshot_font_mono_size, \"Libertinus Mono\")" in imgui and "fonts_ = {body, strong, heading, mono}" in imgui, "vk_imgui.cpp: the monospace face is not loaded")
    need("ImFont* mono" in read("gpu/vk/vk_ui_fonts.h"), "vk_ui_fonts.h: ui::Fonts has no mono")
    need('"vk_console.cpp"' in read("nx2/build.py"), "nx2/build.py: vk_console.cpp does not get Dear ImGui's flags")
    print("PASS: the console's keys, Debug tools gate, host signals, drawing order, rows, history file, host calls and font are wired")


if __name__ == "__main__":
    main()
