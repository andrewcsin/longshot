"""The Debug tab's Actors in this area page (gpu/vk/vk_menu.cpp, page 7): the people, animals and other placed actors of the
area Link is in, by family, each switched off or on until the area loads again.

A tool row of the Debug tab (Row::cheat 13, shown with the tools on, after Teleport in the tab's order) opens it, as Teleport
and Inventory open theirs; back comes to the tab with the row still selected. The page reads the host's list while it is open
(MkwVkHost actors_list, API version 39), keeps the chosen family by its name across a refresh, and turns a family off or on
through actors_set (Left Off, Right On, confirm flips; a family whose every actor is tied to an event, a door or a group ignores it).
Reload area (the tab keys, or its button) asks the host to load the area again: the menu closes only when it was sent. Every
call of the three callbacks is behind the version and pointer check, so an older host shows the page with "Not available in
this build". menu_actors_active tells the host the Debug tools are on (HOS_OPT_CHEAT_ACTORS). The settings page
(docs/user/graphics-and-controls.md) names the row and says what the page does. The menu is read as text: nothing is compiled or run.

    python -I -B tests/test_actors_page.py
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MENU = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
HEADER = (ROOT / "gpu" / "vk" / "vk_menu.h").read_text(encoding="utf-8")
PAGE = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")
GUARD = "host && host->version >= 39 && host->%s"
CALLBACKS = ("actors_list", "actors_set", "actors_reload")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def literals(text):
    """The string literals and nullptrs of an initializer, in order"""
    return re.findall(r'"(?:[^"\\]|\\.)*"|nullptr', text)


def check_row():
    table = block(MENU, "Row rows[] = {")
    debug = re.findall(r'\{TAB_DEBUG,[^{}]*\}', table)
    cheats = sorted(int(m.group(1)) for m in (re.search(r', (\d+)\}$', e) for e in debug) if m)
    check(cheats == list(range(14)), "the Debug tab's tools are not the cheat indices 0 to 13, each once: %s" % cheats)
    entry = next((e for e in debug if '"Actors in this area"' in e), None)
    check(entry is not None, "the Debug tab has no Actors in this area row")
    check(entry.endswith(", 13}"), "Actors in this area is not the tool with cheat index 13")
    strings = [t for t in literals(re.sub(r'"\s*\n\s*"', "", entry)) if t != "nullptr"]   # (adjacent literals joined, as the compiler does)
    help_text = strings[1]   # (the name, then the help)
    for words in ("applies when the area loads again", "Reload area", "tied to an event, a door or a group", "never offered"):
        check(words.lower() in help_text.lower(), "the row's help does not say: " + words)
    check("constexpr int kCheatRows = 14;" in MENU, "kCheatRows is not 14: the tool tables stop short of the new row")
    for table_name, last in (("says", '"Open list"'), ("buttons", '"Choose actors"')):
        body = between(MENU, "static const char* const %s[kCheatRows] = {" % table_name, "};")
        got = literals(body[body.index("{") + 1:])
        check(len(got) == 14 and got[13] == last, "%s has no entry %s for the new row's index 13" % (table_name, last))
    order = [int(n) for n in re.findall(r"-?\d+", between(MENU, "constexpr int debug_tools_order[] = {", "};"))]
    check(13 in order and order.index(13) == order.index(8) + 1, "Actors in this area does not follow Teleport in the Debug tools' order")
    groups = [(int(a), int(b)) for a, b in re.findall(r'\{"[^"]+", (\d+), (\d+)\}', between(MENU, "constexpr DebugGroup debug_groups[] = {", "};"))]
    check(groups and groups[0][0] == 0 and groups[-1][1] == len(order) and all(a[1] == b[0] for a, b in zip(groups, groups[1:])),
          "the Debug tab's groups do not cover the tools' order: %s of %d" % (groups, len(order)))


def check_active():
    check(re.search(r"int menu_actors_active\(\) \{ return cheats_on\(\) \? 1 : 0; \}", MENU) is not None,
          "menu_actors_active is not 1 while the Debug tools are on")
    check(re.search(r"int menu_actors_active\(\);", HEADER) is not None, "vk_menu.h does not declare menu_actors_active")
    after = MENU.index("int menu_actors_active()")
    check(MENU.index("int menu_free_camera()") < after < MENU.index("int menu_shadow_res()"),
          "menu_actors_active is not beside menu_free_camera and menu_link_speed")


def check_guards():
    check(re.search(r"bool actors_available\(\) \{ return " + re.escape(GUARD % "actors_list") + r"; \}", MENU) is not None,
          "actors_available is not the version and pointer check of actors_list")
    for name in CALLBACKS:
        calls = [m.start() for m in re.finditer(r"host->%s\(" % name, MENU)]
        check(calls, "the menu never calls host->%s" % name)
        for at in calls:
            check(GUARD % name in MENU[max(0, at - 160):at],
                  "a call of host->%s is not behind `%s` (line %d)" % (name, GUARD % name, MENU.count("\n", 0, at) + 1))
    for m in re.finditer(r"host->(actors_\w+)", MENU):   # (a callback named and not called is a guard, and only the check itself)
        if MENU[m.end()] != "(":
            check(MENU[:m.end()].endswith(GUARD % m.group(1)), "host->%s is read without the version check (line %d)" % (m.group(1), MENU.count("\n", 0, m.start()) + 1))


def check_state():
    poll = block(MENU, "void actors_poll(")
    check("prof_now()" in poll and "250000000" in poll, "the list is not read at most four times a second")
    check("host->actors_list(actor_rows, kActorRows, actor_area, sizeof actor_area, &actor_never)" in poll,
          "actors_poll does not fill actor_rows, the area and the never count from the host")
    check("MkwVkActorRow actor_rows[kActorRows];" in MENU and "constexpr int kActorRows = 48;" in MENU, "the page holds 48 families")
    check("strcmp(actor_rows[i].name, actor_choice_name)" in poll and "actors_choose(at >= 0 ? at : actor_choice)" in poll,
          "the chosen family is not kept by its name across a refresh, clamped when it is gone")
    choose = block(MENU, "void actors_choose(")
    check("std::clamp(i, 0," in choose and "actor_choice_name" in choose, "the choice is not clamped, or its name not kept")
    switch = block(MENU, "bool actors_switch(")
    check("r.tied >= r.total" in switch, "a family tied to an event or a door can be switched")
    check("host->actors_set(r.name, off)" in switch, "a switch does not reach the host's actors_set with the family's name")
    check(switch.index("host->actors_set(") < switch.index("actors_poll(true)"), "the list is not read again at once after a switch")
    reload = block(MENU, "bool actors_reload_area(")
    check("host->actors_reload() != 0" in reload, "actors_reload_area does not say whether the game took it")


def check_page():
    cheat = between(MENU, "void cheat_press(int i,", "void game_lang_tick(")
    check(re.search(r"press\[7\] && i == 13\) page = 7, actors_open\(\)", cheat) is not None, "confirm on the row does not open page 7")
    check("else if (page == 7) draw_actors(k);" in block(MENU, "void draw_menu(ui::Ctx& c) {"), "draw_menu does not draw page 7")
    check("7 the actors of" in between(MENU, "int page = 0;", "int csel = 0"), "the page's numbers do not name page 7")
    tick = block(MENU, "void menu_tick() {")
    branch = between(tick, "} else if (open_now.load() && page == 7) {", "} else if (open_now.load()) {")
    check(tick.index("page == 3") < tick.index("page == 7"), "page 7's keys are not read with the other pages'")
    check("if (mouse) actors_mouse(ptr, mx, my, press, changed, reload);" in branch, "the mouse does not reach the page")
    check("actors_poll(false);" in branch, "the page does not read the list while it is open")
    check("if (press[5]) page = 0, changed = true;" in branch, "back does not return to the Debug tab")
    check("else if (tab_left || tab_right || reload) {" in branch, "Reload area is not on the tab keys and its button")
    check(re.search(r"if \(actors_reload_area\(\)\) open_now = false, page = 0;\s*else actor_refused = true;", branch) is not None,
          "the menu closes when the reload was refused, or stays open when it was sent")
    check("if (actor_area[0]) {" in branch, "Reload area acts with no area to load")
    for key, what in (("press[1]", "Up"), ("press[2]", "Down"), ("press[13]", "Page Up"), ("press[14]", "Page Down"),
                      ("press[15]", "Home"), ("press[16]", "End"), ("press[3]", "Left"), ("press[4]", "Right"), ("press[7]", "confirm")):
        check(key in branch, "page 7 does not read %s (%s)" % (what, key))
    check("actors_switch(" in branch, "Left, Right and confirm do not switch the family")
    check("press[7] ? (actor_rows[actor_choice].state ? 0 : 1) : press[3] ? 1 : 0" in branch, "Left is not Off, Right On and confirm a flip")
    mouse = block(MENU, "void actors_mouse(")
    for want, what in (("menu_hit::kListLine", "a click on a row selects it"), ("press[hit.side < 0 ? 3 : 4] = true", "a click on its state switches it"),
                       ("menu_hit::kButton", "its button reloads"), ("ptr.pressed & HOS_MOUSE_RIGHT) press[5] = true", "a right click goes back"),
                       ("actor_wheel += ptr.wheel", "the wheel scrolls")):
        check(want in mouse, "the page's mouse: " + what)
    check(not re.search(r"actor_choice\s*=[^;]*ptr\.wheel", mouse), "the wheel moves the choice")


def check_draw():
    draw = block(MENU, "void draw_actors(ui::Ctx& c) {")
    for text in ("Actors in this area", "Changes apply when this area loads again.", "Load a save and go into an area.",
                 "Nothing counted in this area yet: it is counted as the area loads.", "Not available in this build.",
                 "Never offered: %d placed (doors, chests, areas, anchors, geometry...)", "Reload area",
                 "%d placed", "tied to an event, a door or a group (stay)", "left out at the last load", "nothing can be turned off"):
        check(text in draw or text in block(MENU, "std::string actor_counts("), "the page does not say: " + text)
    check(re.search(r'\{ui::kUpDown, "Move"\}.*\{ui::kLeftRight, "Switch"\}.*\{ui::kTabs, "Reload area"\}.*\{ui::kBack, "Back"\}', draw, re.S),
          "the prompts are not Move, Switch, Reload area, Back")
    for want, what in (("menu_hit::kListLine", "rows"), ("menu_hit::kButton", "Reload area"), ("actors_available()", "the host's version"),
                       ("halves_cell(", "the On / Off state"), ("actor_page_rows", "the page size for Page Up and Down"),
                       ("help_box(", "the help box")):
        check(want in draw, "draw_actors has no hit-test, cell or box for " + what)


def check_settings_page():
    table = next(line for line in PAGE.splitlines() if line.startswith("| Debug | Debug tools |"))
    check("Movement speed, Actors in this area)" in table, "the settings page's Debug tab row does not list Actors in this area")
    para = PAGE[PAGE.index("**Actors in this area**"):]
    para = " ".join(para[:para.index("\n\n")].split())   # (the page wraps its lines)
    check("**Actors in this area**" in para, "the settings page does not describe the page")
    for words in ("families", "tied to an event, a door or a group", "applies when the area loads again", "**Reload area**",
                  "never offered", "until the game closes", "does not touch actors the game makes while you play"):
        check(words.lower() in para.lower(), "the settings page's Actors in this area paragraph does not say: " + words)
    for words in ("Animal_Example_*",):
        check(para.count(words) <= 1, "the settings page names an actor more than once")


def main():
    check_row()
    check_active()
    check_guards()
    check_state()
    check_page()
    check_draw()
    check_settings_page()
    print("PASS: the Actors in this area page: its row, page 7's keys and mouse, the guarded host calls, menu_actors_active and the settings page")


if __name__ == "__main__":
    main()
