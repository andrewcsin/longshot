"""The ray tracing's look settings (gpu/vk/rt_look.h, the sub menu of the Graphics tab, the F4, F5 and F6 keys): their rules built as C++ and run (tests/test_rt_look.cpp), and that
the parts ask them as the head of rt_look.h says: the emitter lights get the values when they are given to the passes and not in a stored light, #727's mask part and global illumination
take a row under their own switches and files and only when it is not at its default, the rows come from the list and are saved under its keys, the sub menu is a group the menu's own
row_shown hides, the keys are read as the menu's keys are, never bindable and tell the player on the screen and in the log, and everything is documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_look.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_look.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_look.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_look.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_look.cpp failed:\n" + r.stderr + r.stdout)

    look = (VK / "rt_look.h").read_text(encoding="utf-8")
    policy = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    emitters = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    mask = (VK / "vk_rt_mask.cpp").read_text(encoding="utf-8")
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_menu.h").read_text(encoding="utf-8")

    # 2. the list: names, defaults, and the literal list vk_menu.h starts opts.rt_look with
    settings = re.findall(r'\n    \{"([^"]+)", "([^"]+)", (?:"([^"]+)"|nullptr), (\d+), (\d+), (\d+), k\w+,', look)
    need(len(settings) == 9, "rt_look.h: nine settings in kSettings")
    defaults = ", ".join(s[5] for s in settings)
    need("int rt_look[9] = {%s};" % defaults in header, "vk_menu.h: opts.rt_look starts at the list's defaults (%s)" % defaults)
    names = [s[0] for s in settings]
    need(names == ["Lantern light", "Window light", "Light reach", "Light warmth", "Sun shadow softness", "Sun shadow smoothing", "Ambient occlusion strength",
                   "Bounce light strength", "Highlights"], "rt_look.h: the settings and their order")
    need(re.search(r"enum Id : int \{ kLantern, kWindow, kReach, kWarmth, kSunSoft, kSunSmooth, kAo, kBounce, kHighlights, kCount \};", look), "rt_look.h: the ids follow the list")

    # 3. the rows: one entry row and a row per setting, in the Ray tracing section after Ray tracing: view, from the list's steps, applied at once, preset-exempt, saved
    table = menu[menu.index("Row rows[] = {"):]
    table = table[:table.index("\n};")]
    need(table.index('"Ray tracing: view"') < table.index('"Ray tracing: look settings"') < table.index('"GPU and memory"'), "the entry row follows the Ray tracing: view row")
    entry = re.search(r'\{TAB_GRAPHICS, "Ray tracing: look settings", nullptr, 0, 0, 0, nullptr,.*?, nullptr, (\w+), (\w+)\}', table, re.S)
    need(entry and entry.group(1) == "false" and entry.group(2) == "true", "the entry row opens a group and is preset-exempt")
    ids = ["kLantern", "kWindow", "kReach", "kWarmth", "kSunSoft", "kSunSmooth", "kAo", "kBounce", "kHighlights"]
    last = table.index('"Ray tracing: look settings"')
    for (name, key, env, lo, hi, default), ident in zip(settings, ids):
        row = re.search(r'\{TAB_GRAPHICS, "%s", &opts\.rt_look\[rt::look::%s\], %s, %s, 1, rt::look::row_text<rt::look::%s>,.*?, nullptr, (\w+), (\w+)\}' % (re.escape(name), ident, lo, hi, ident),
                        table, re.S)
        need(row and row.group(1) == "false" and row.group(2) == "true", "the row %r is from the list's steps, applied at once, preset-exempt" % name)
        need(last < table.index('"%s"' % name), "the rows follow the entry row in the list's order")
        last = table.index('"%s"' % name)
        need(re.sub(" ", "_", name.lower()) == key, "the key of %r is what ini_key makes of its name" % name)
        if env:
            need(env in table, "the row %r names its switch %s in its help" % (name, env))
    need("r.value != &opts.rt_look" not in function(menu, "void save() {") and "rt_look" not in function(menu, "void save() {"), "the look rows are saved with the others (not excluded), under ini_key's keys")
    need(not re.search(r"ini_key[^}]*rt_look", function(menu, "const char* ini_key(")), "ini_key has no special case: the key is the name's, wherever the row sits")
    need("(row_shown(i) || is_look_value(rows[i].value))" in menu, "the control bridge lists and sets the look rows whether or not their group is open")
    need("env_override(&opts.rt_look[i], step)" in function(menu, "void menu_init() {") and "step_from_env(i, getenv(rt::look::kSettings[i].env" in menu,
         "menu_init: a look row's switch is over the file for the run, as env_override keeps the player's value")
    need(re.search(r"EnvOverride env_overrides\[(\d+)\]", menu) and int(re.search(r"EnvOverride env_overrides\[(\d+)\]", menu).group(1)) >= 24, "room for the look rows' switches in the overrides")

    # 4. the sub menu: a group row_shown hides, closed at start, opened by the entry row (Enter, a click) and left by Esc, the selected setting's row highlighted
    need("bool look_open = false;" in menu and "(!is_look_value(v) || look_open)" in function(menu, "bool row_shown(int i) {"), "row_shown hides the look rows until the entry row opens them")
    need("is_look_entry(r)) look_toggle()" in menu, "Enter or a click on the entry row toggles the group")
    need("is_look_value(rows[tab_row_to_global(cur_tab, tab_selected[cur_tab])].value)) look_toggle()" in menu, "Esc from a look row closes the group")
    toggle = function(menu, "void look_toggle() {")
    need("rows[i].value == &opts.rt_look[look_selected]" in toggle and "tab_selected[TAB_GRAPHICS] = local" in toggle, "opening highlights the row the keys last chose")

    # 5. the keys: F4, F5, F6 read with the menu's keys, with a part on, never bindable, free of the game's own use
    tick = function(menu, "void menu_tick() {")
    need(re.search(r"VK_F7,\s*//[^\n]*\n\s*VK_F5,\s*//[^\n]*\n\s*VK_F6,\s*//[^\n]*\n\s*VK_F4\};", tick) and "K_N = 22" in tick, "F5, F6 and F4 are read with the menu's keys, after F7")
    need("(press[19] || press[20] || press[21]) && (rt::mode() || rt::lights_on())" in tick, "the keys act with a ray tracing part on, the menu open or not")
    need("look_selected = rt::look::next_setting(look_selected)" in tick and "opts.rt_look[look_selected] = rt::look::stepped(look_selected, opts.rt_look[look_selected], press[19] ? -1 : 1)" in tick,
         "F4 selects and F5 and F6 step the selected setting")
    need("GetAsyncKeyState(VK_MENU)" in tick and "!alt" in tick, "Alt+F4 stays the window's")
    need('logf("vk: rt look: %s now %s"' in tick and "rt::look::changed(i, opts.rt_look[i])" in tick, "each change is logged, by key or by row")
    need("int look_selected = rt::look::kLantern;" in menu, "the lantern light is selected at the start (F5 and F6 are what they were)")
    need("c != VK_F6 && c != VK_F5 && c != VK_F4" in function(menu, "const std::vector<int>& bindable_keys()"), "F4 to F6 cannot be bound to a game button")
    for path in (VK / "vk_replay.cpp", ROOT / "host" / "display.c", ROOT / "host" / "hos_main.c"):
        text = path.read_text(encoding="utf-8", errors="replace")
        need("VK_F4" not in text and "VK_F5" not in text and "VK_F6" not in text, "F4, F5 or F6 is used by " + path.name)
    # the line on the screen: drawn with the FPS counter's, in both recording paths, and it makes the frame draw even with nothing else to show
    need("void draw_look_notice(ui::Ctx& c)" in menu and "c.d->AddText(c.f.strong" in function(menu, "void draw_look_notice(ui::Ctx& c)"), "the on-screen line is drawn as the FPS counter's text")
    record = function(menu, "void menu_record(VkCommandBuffer cmd")
    need("look_notice_on()" in record and "if (note) draw_look_notice(c);" in record and "!fps && !open && !note" in record, "menu_record draws it, and a frame with only it is drawn")
    image = function(menu, "void menu_record_image(")
    need("if (note) draw_look_notice(c);" in image and "!open && !fps && !note" in image, "menu_record_image draws it too")
    need("look_notice_until.store(prof_now() + rt::look::kNoticeNs)" in tick, "a key starts the 2.5 seconds")

    # 6. the parts: the emitter lights get the values when they are given (in the grid's book), #727's parts take a row only under their own switches and files
    frame = function(emitters, "void grid_frame(")
    need("S.book.update(eligible, look::emitter_values(opts.rt_look), dt, tuning(), rt_emitters::relative_cutoff(S.live.relcut, S.scene_light));" in frame, "grid_frame feeds the light grid the look values")
    need("rt_emitters::apply_range(now.back(), look, tuning, relative_cutoff)" in grid and "rt_emitters::apply_colour(e, look, entries_[i].fade)" in grid and "!rt_look::same_ranges(look, look_)" in grid,
         "the grid's book shapes the ranges, rebuilds when they move, and puts the colours in the lights' words")
    need("* t.gain" not in policy and "kMinColour *" not in policy, "no light is made with a gain or a look setting: the lights are made as the game has them")
    need("rt::look::tint(e.colour, v.warmth)" in policy and "e.kind == kWindow ? v.lantern * v.window : v.lantern" in policy, "apply_colour: the window's strength is the lantern's times its own, then the warmth")
    need("if (e.kind == kWindow && v.window != 1.0f && e.flat)" in policy and "if (v.reach != 1.0f) e.range = std::max(e.range * v.reach, e.radius);" in policy,
         "apply_range: the window's range follows its strength, the reach scales every range")
    hl = (VK / "vk_rt_look.h").read_text(encoding="utf-8")
    di = (VK / "vk_rt_di.cpp").read_text(encoding="utf-8")
    need("inline float highlights() { return value(kHighlights, opts.rt_look[kHighlights]); }" in hl, "the Highlights value has its accessor")
    need("float spec_of(const State& k) { return rt_di::spec_now(k.live, look::highlights()); }" in di and "k.live.spec," not in di and "static_cast<double>(k.live.spec)" not in di and "specular_from(getenv" not in di,
         "the deferred pass takes the strength from the row, the control file's dispec= over it")
    run_pass = function(mask, "void run_pass(")
    need("look::mask_values(opts.rt_look)" in run_pass and run_pass.index("base = Tune{}") < run_pass.index("tune_env(base)") and "if (tune_path && *tune_path && now - k.tune_frame >= 20) k.tune = base, tune_file(k.tune, tune_path)" in run_pass,
         "the mask part: the rows are under the switches and the tune file")
    need("if (lv.ao_strength >= 0.0f) base.ao_strength = lv.ao_strength;" in run_pass and "if (lv.sun_soft >= 0.0f) base.sun_soft = lv.sun_soft;" in run_pass and
         "if (lv.filter >= 0.0f) base.filter = lv.filter, base.history = lv.history;" in run_pass, "the mask part: a row at its default sets nothing")
    need("look::gi_strength(opts.rt_look, t.strength, t.strength_named)" in gi and "t.strength_named = true" in gi and
         'strength_text = getenv("RX_VK_RT_GI_STRENGTH")' in gi and "strength_named = strength_text && *strength_text" in gi,
         "global illumination: the switch's and the control file's strength win over the row")

    # 7. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    section = doc[doc.index("## Look settings"):doc.index("## Census")]
    for name, key, env, lo, hi, default in settings:
        need("| %s |" % name in section, "docs/ray-tracing.md: %s is in the settings' table" % name)
        if env:
            need("`%s`" % env in section, "docs/ray-tracing.md: %s's switch %s" % (name, env))
        need("| | %s |" % name in readme, "README.md: the option table's line for %s" % name)
    need("| | Ray tracing: look settings |" in readme and "F4" in readme, "README.md: the entry row's line and the keys")
    need("vk: rt look: <name> now <value>" in section and "look::highlights()" in section and "mired" in section and "flat_range" in section, "docs/ray-tracing.md: the log line, the Highlights' accessor, the warmth curve and the window's range rule")
    print("ok: test_rt_look")


if __name__ == "__main__":
    main()
