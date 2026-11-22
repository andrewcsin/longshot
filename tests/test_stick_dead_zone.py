"""The sticks' dead zone is the player's: the Insert menu's "Stick dead zone" row (stick_dead_zone_percent in
longshot_options.ini), issue 752; any percent of a full tilt from 0 to 50 since #710, an options file's stick_dead_zone= (the
row's six choices before) read once as its percent.

SDL and XInput share a circular dead zone so diagonal stick inputs retain their direction (#1480).
The filter and the menu's row, labels and ini parsing are compiled alone (gcc, g++).

python -I -B tests/test_stick_dead_zone.py [--cc gcc] [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from menu_model_fixture import menu_model_prelude  , menu_text# noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
THRESHOLDS = [7849, 1638, 3277, 4915, 6553, 9830]   # (Default, then 5% ... 30% of 32767: the row's choices before #710)
CHOICES = [24, 5, 10, 15, 20, 30]                    # (those choices' percents, which keep their thresholds)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def run(compiler, src, name, tmp, flags):
    path = Path(tmp) / name
    path.write_text(src, encoding="utf-8")
    exe = Path(tmp) / (name + ".exe")
    subprocess.run([compiler, *flags, "-Wall", "-Werror", "-o", str(exe), str(path)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    check(r.returncode == 0, name + ": " + r.stderr.strip())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    sdl = (ROOT / "host" / "pad_sdl.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    menu = menu_text()   # (vk_menu.cpp and its modules' rows, #1633)
    header = (ROOT / "gpu" / "vk" / "vk_menu.h").read_text(encoding="utf-8")
    settings = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")

    check(not re.search(r"HOS_OPT_\w+ = 11\b", api), "a HOS_OPT_ enum also takes option 11")
    pads = block(hid, "static void xinput_poll(")   # (XInput's pads, read off the game's thread)
    check("rx_option(11, 24)" in pads and "hos_filter_stick(thumb[0], thumb[1], zone, v)" in pads and
          "hos_filter_stick(thumb[2], thumb[3], zone, v + 2)" in pads,
          "XInput must filter both sticks with the menu's dead zone")
    poll = block(sdl, "static void pads_poll")
    check("rx_option(11, 24)" in poll and
          "hos_filter_stick(hos_sdl_pad_axis(gc, AX_LX), hos_sdl_pad_axis(gc, AX_LY), z, v)" in poll and
          "hos_filter_stick(hos_sdl_pad_axis(gc, AX_RX), hos_sdl_pad_axis(gc, AX_RY), z, v + 2)" in poll,
          "SDL must filter both sticks with the menu's dead zone")
    option = replay[replay.index("t.option = "):]
    option = option[:option.index("};") + 2]
    check("if (id == 11) return opts.stick_dead_zone;" in option, "the host cannot see the menu's row (option 11)")
    check("int stick_dead_zone = 24;" in header, "the option's default is not 24% (XInput's own)")
    check(sdl.count("rx_option(11, 24)") == 2, "an SDL read without a menu does not take the default 24%")
    row = re.search(r'\{TAB_CONTROLS, "Stick dead zone", &opts\.stick_dead_zone, 0, 50, 1, tx_stick_dead_zone,\s*"[^}]*\},',
                    menu)
    check(row is not None, "the Insert menu has no Stick dead zone row (0 to 50%, steps of 1)")
    module = (ROOT / "gpu" / "vk" / "menu" / "controller.cpp").read_text(encoding="utf-8")
    check('.key = "stick_dead_zone_percent"' in module and "menu::Kind::Slider" in module[module.index('"stick_dead_zone_percent"'):],
          "the Stick dead zone row is not a slider saved as stick_dead_zone_percent")
    check('mine |= key == "stick_dead_zone";' in menu, "the old choice's line is kept in the options file after it is read")
    check(row.group(0).rstrip().endswith("nullptr, false, true},"),
          "the row is not preset_exempt: changing the dead zone would set the quality preset to Custom")
    check("| | Stick dead zone | 0% to 50%, in steps of 1 | Default (24%) |" in settings,
          "docs/user/graphics-and-controls.md's settings table has no Stick dead zone row")

    c = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
''' + block(hid, "void hos_filter_stick(") + r'''
static void expect(int16_t x, int16_t y, int zone, int32_t want_x, int32_t want_y) {
    int32_t stick[2];
    hos_filter_stick(x, y, zone, stick);
    if (stick[0] != want_x || stick[1] != want_y) {
        fprintf(stderr, "zone %d: (%d, %d) became (%ld, %ld), wanted (%ld, %ld)\n",
                zone, x, y, (long)stick[0], (long)stick[1], (long)want_x, (long)want_y);
        exit(1);
    }
}

static void zone_case(int pct, int32_t t);
int main(void) {
    static const int32_t t[6] = {''' + ", ".join(map(str, THRESHOLDS)) + r'''};
    static const int pct[6] = {''' + ", ".join(map(str, CHOICES)) + r'''};
    /* (the row's choices before #710 keep their thresholds; every other percent is its share of 32767, rounded) */
    for (int z = 0; z < 6; z++) zone_case(pct[z], t[z]);
    for (int p = 0; p <= 50; p++) if (p != 24) zone_case(p, (p * 32767 + 50) / 100);
    expect(12000, 4000, 24, 12000, 4000);   /* (the smaller component used to be zeroed) */
    expect(2949, 3932, 15, 0, 0);           /* (3-4-5 triangle exactly on the radius 4915) */
    expect(2949, 3933, 15, 2949, 3933);
    expect(16384, 0, 50, 0, 0);             /* (50%: half a tilt, 16384 of 32767, is still inside) */
    expect(16385, 0, 50, 16385, 0);
    expect(1, 0, 0, 1, 0);                  /* (0%: anything off center counts) */
    const int bad[] = {-1, 51, 99, -2147483647 - 1};
    for (int k = 0; k < 4; k++) {
        expect(7849, 0, bad[k], 0, 0);
        expect(7849, 1, bad[k], 7849, 1);
    }
    puts("stick: circular cutoff preserves direction; percents 0 to 50, the old six thresholds kept");
    return 0;
}
static void zone_case(int z, int32_t tz) {
    const int32_t t[1] = {tz};
    {
        /* On an axis, every input has the same threshold and output as before. */
        for (int32_t i = -32768; i <= 32767; i++) {
            const int32_t a = i < -32767 ? -32767 : i;
            const int32_t want = (a > t[0] || a < -t[0]) ? a : 0;
            expect((int16_t)i, 0, z, want, 0);
            expect(0, (int16_t)i, z, 0, want);
        }
        const int16_t inside = t[0] / 2, diagonal = 3 * t[0] / 4;
        expect(inside, -inside, z, 0, 0);
        expect(diagonal, diagonal, z, diagonal, diagonal);
        expect(-diagonal, diagonal, z, -diagonal, diagonal);
        expect(diagonal, -diagonal, z, diagonal, -diagonal);
        expect(-diagonal, -diagonal, z, -diagonal, -diagonal);
        expect(-32768, -32768, z, -32767, -32767);
        expect(23170, -23170, z, 23170, -23170);   /* (full tilt on a diagonal keeps its whole magnitude) */
        expect(-32767, 32767, z, -32767, 32767);
    }
}
'''

    init = block(menu, "void menu_init(")
    loop = block(init, "for (Row& r : rows) {")
    check("ini_key(r)" in loop, "menu_init's options loop no longer reads rows by ini_key")
    old_read = ('if (!strcmp(line, "stick_dead_zone")) old_dead_zone = atoi(eq + 1);\n'
                '            has_dead_zone |= !strcmp(line, "stick_dead_zone_percent");')
    old_apply = "if (!has_dead_zone && old_dead_zone >= 0) opts.stick_dead_zone = stick_dead_zone_from_choice(old_dead_zone);"
    check(old_read in init and old_apply in init, "menu_init does not read an old Stick dead zone choice as its percent")
    cxx = menu_model_prelude() + r'''#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
enum MenuTab { TAB_CONTROLS };
struct Options { int output_res = 0, vsync = 0, resolution = 0, fps_cap = 0, upscale = 0, dlss = 0, dlss_pre_bloom = 0, handheld = 0, ultrawide = 0, stick_dead_zone = 24, game_lang = 0, audio_output = 0, vibration = 0, rumble = 0; } opts;   // (renamed rows and the Vibration rows retain their keys by value)
int monitor_pick; // Only needed by the extracted ini_key(); this fixture exercises stick thresholds.
static int parse_output(const char* text) { return atoi(text); }   // (the Output row's own parse: not what this checks)
namespace menu_text { const char* percent_c(int v) { static char b[8]; snprintf(b, sizeof b, "%d%%", v); return b; } }
''' + block(menu, "struct Row {") + ";\n" + block(menu, "int stick_dead_zone_from_choice(") + "\n" + \
        block(menu, "const char* tx_stick_dead_zone(") + "\n" + \
        "Row rows[] = {" + row.group(0) + "};\n" + block(menu, "const char* ini_key(") + r'''
static int parse(const char* text) {
    opts.stick_dead_zone = 24;
    char line[80];
    snprintf(line, sizeof line, "%s", text);
    char* eq = strchr(line, '=');
    *eq = 0;
    ''' + loop + r'''
    return opts.stick_dead_zone;
}
/* (the file's lines in order, as menu_init reads them, with its old-choice rule after the loop) */
static int parse_file(const char* const* lines, int n) {
    opts.stick_dead_zone = 24;
    int old_dead_zone = -1;
    bool has_dead_zone = false;
    for (int i = 0; i < n; i++) {
        char line[80];
        snprintf(line, sizeof line, "%s", lines[i]);
        char* eq = strchr(line, '=');
        *eq = 0;
        ''' + loop + r'''
        ''' + old_read + r'''
    }
    ''' + old_apply + r'''
    return opts.stick_dead_zone;
}
int main() {
    static menu::Setting described;   // (the module's row: ini_key takes its key, as in the menu)
    described.key = "stick_dead_zone_percent";
    rows[0].setting = &described;
    CHECK(!strcmp(ini_key(rows[0]), "stick_dead_zone_percent"));
    Row renamed = rows[0];
    renamed.setting = nullptr;
    renamed.name = "A future speaker-label rename", renamed.value = &opts.audio_output;
    CHECK(!strcmp(ini_key(renamed), "audio_output"));
    CHECK(rows[0].preset_exempt && !rows[0].restart);
    CHECK(parse("stick_dead_zone_percent=0\n") == 0 && parse("stick_dead_zone_percent=12\n") == 12);
    CHECK(parse("stick_dead_zone_percent=50\n") == 50 && parse("stick_dead_zone_percent=80\n") == 50);
    CHECK(parse("stick_dead_zone_percent=-4\n") == 0 && parse("stick_dead_zone_percent=x\n") == 0);
    CHECK(parse("stick_deadzone=3\n") == 24);
    /* an options file from before #710: its choice, read once as its percent; the percent line wins where both are */
    static const int pct[6] = {24, 5, 10, 15, 20, 30};
    for (int c = 0; c < 6; c++) {
        char l[40];
        snprintf(l, sizeof l, "stick_dead_zone=%d\n", c);
        const char* lines[1] = {l};
        CHECK(parse_file(lines, 1) == pct[c]);
    }
    const char* odd[1] = {"stick_dead_zone=9\n"};
    CHECK(parse_file(odd, 1) == 24);
    const char* both[2] = {"stick_dead_zone=5\n", "stick_dead_zone_percent=12\n"};
    const char* both2[2] = {"stick_dead_zone_percent=12\n", "stick_dead_zone=5\n"};
    CHECK(parse_file(both, 2) == 12 && parse_file(both2, 2) == 12);
    CHECK(!strcmp(rows[0].text(24), "Default (24%)") && !strcmp(rows[0].text(12), "12%") && !strcmp(rows[0].text(50), "50%"));
    (void)parse_output("0");
    printf("menu: stick_dead_zone_percent parses and clamps to 0..50, an old choice read as its percent\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="stick-dead-zone-") as tmp:
        run(a.cc, c, "stick.c", tmp, ["-std=c11", "-include", ENV_ON_H, "-O1"])
        run(a.cxx, cxx, "menu.cpp", tmp, ["-std=c++17", "-include", ENV_ON_H])
    print("ok")


if __name__ == "__main__":
    main()
