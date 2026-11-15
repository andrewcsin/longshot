"""The Insert menu's Don't wait for the GPU row (present_nowait=, Off by default), and HOS_PRESENT_NOWAIT over it.

The row says whether the game's present poll (host/nvn_native.c nvnEventGetValue, at OoT's two call sites) sees its
frame's event signalled at once: the game then starts its next frame while the GPU still draws the last one, more frames
where the GPU is the limit, for up to a frame more input delay. It is kept in longshot_options.ini beside frame_rate_cap=
and applies in play: host/nvn_native.c present_nowait asks the renderer (HOS_OPT_PRESENT_NOWAIT) at each poll, the
options file's line until the renderer answers, as host/nn_vi.c fps_refresh reads the Game frame rate cap. Set,
HOS_PRESENT_NOWAIT goes over the row for a run, as HOS_FPS_MAX over the cap, and over the render thread, which answers
the poll at once whatever the row says.

The menu's real ini_key, save() and menu_init's reading of a line into the rows are compiled with stand-ins, and the row
is saved and read back beside the cap's. Then host/nvn_native.c's present_nowait is compiled with stand-ins for the
options file and the renderer, and run without the switch, with it on and off, with the row changed in play and with
the render thread. No game or GPU is needed.

    python -I -B tests/test_present_nowait.py [--cc gcc] [--cxx g++]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
NAME = "Don't wait for the GPU"


def block(text, start):
    """From start (an index, or the text found there) to the brace closing its first one"""
    if isinstance(start, str):
        start = text.index(start)
    opening = text.index("{", start)
    depth = 0
    for at in range(opening, len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated block at %d" % start)


def definition(text, name):
    match = re.search(re.escape(name) + r"\([^;{]*\)\s*\{", text)
    if not match:
        raise SystemExit("missing definition: " + name)
    return block(text, match.start())


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def row_entry(menu, name):
    """A row of the rows table, its whole entry as written"""
    start = menu.index('    {TAB_GRAPHICS, "%s", ' % name)
    return menu[start:menu.index("},\n", start) + 2]


MENU_FIXTURE = r"""
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>
#include <cerrno>   // (main's #550: save() replaces the options file whole: what failed, the file's mode, its move)
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "longshot_env.h"   // (gpu/vk/compat: env_value_off, the switches' rule)
#include "hos_wide_size.h"   // (host/: the output sizes the menu accepts, hos_output_size_valid)
#include "display_modes.h"   // (gpu/vk/: the sizes the Output resolution offers)
using namespace mkwvk;
std::vector<display_modes::Size> screen_modes() { return {}; }
void outputs_sync() {}
bool screen_size(uint32_t*, uint32_t*) { return false; }
bool host_screen_size(uint32_t*, uint32_t*) { return false; }
std::string monitor_shape() { return {}; }
int ultrawide_read = 1, aspect_started = -1;
bool aspect_follows_host(int) { return false; }

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)
/* OPTIONS */
Options opts;
/* TABS */
/* ROW */
/* OUTPUTS */
/* TEXTS */
Row rows[] = {
/* ROWS */
};
std::string ini_file;
std::string ini_path() { return ini_file; }
std::string mic_want;
uint64_t auto_for = 0, auto_tuned = 0;
struct { int steps = 0; bool went_down = false; } auto_tuning;
#include "gpu_choice.h"   // (main's #736: the GPU device row saved as the card itself, which save() writes)
std::vector<gpu_choice::Card> gpu_device_cards;
std::string gpu_saved_card;
bool gpu_card_missing = false;
constexpr int HOS_KEY_N = 1, HOS_SW_N = 1, HOS_BIND_PAD = 0, HOS_BIND_KEY = 1;
constexpr int HOS_KEY_OC_NOTE_L = 1, HOS_KEY_OC_NOTE_X = 1;
const char* const bind_names[1] = {"a"};
struct Host { int (*binding)(int, int, int); } host_value{nullptr}, *host = &host_value;
bool can_bind() { return host->binding != nullptr; }
void logf(const char*, ...) {}   // (main's #550: save()'s line when the file cannot be written)
/* INI_KEY */
/* SAVE */
// (menu_init's reading of longshot_options.ini, a line at a time: its loop over the rows is the menu's own)
void load() {
    FILE* f = std::fopen(ini_file.c_str(), "r");
    if (!f) return;
    char line[80];
    while (std::fgets(line, sizeof line, f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
/* READ */
    }
    std::fclose(f);
}
void put_file(const char* text) {
    FILE* f = std::fopen(ini_file.c_str(), "w");
    std::fputs(text, f);
    std::fclose(f);
}
std::string slurp() {
    std::string text;
    if (FILE* f = std::fopen(ini_file.c_str(), "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) text += line;
        std::fclose(f);
    }
    return text;
}
bool has(const char* line) { return slurp().find(line) != std::string::npos; }
int count(const char* text) {
    const std::string all = slurp();
    int n = 0;
    for (size_t at = all.find(text); at != std::string::npos; at = all.find(text, at + 1)) n++;
    return n;
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    ini_file = argv[1];
    CHECK(Options{}.present_nowait == 0);   // (Off out of the box)
    CHECK(!std::strcmp(ini_key(rows[0]), "frame_rate_cap") && !std::strcmp(ini_key(rows[1]), "present_nowait"));
    CHECK(!std::strcmp(rows[1].text(0), "Off") && !std::strcmp(rows[1].text(1), "On"));
    // A file without the line (one from before the row): Off
    put_file("frame_rate_cap=2\npad_a=1,17\n");
    opts = Options{};
    load();
    CHECK(opts.present_nowait == 0 && opts.fps_cap == 2);
    // On, saved beside the cap and read back; the lines the menu does not write kept
    opts.present_nowait = 1;
    save();
    CHECK(has("present_nowait=1\n") && has("frame_rate_cap=2\n") && has("pad_a=1,17\n"));
    opts = Options{};
    load();
    CHECK(opts.present_nowait == 1 && opts.fps_cap == 2);
    // Off again: the file's line follows
    opts.present_nowait = 0;
    save();
    CHECK(has("present_nowait=0\n") && !has("present_nowait=1\n"));
    opts = Options{};
    opts.present_nowait = 1;
    load();
    CHECK(opts.present_nowait == 0);
    // A hand-edited value past the row's ends: the nearest end, as every row
    put_file("present_nowait=7\n");
    load();
    CHECK(opts.present_nowait == 1);
    put_file("present_nowait=-3\n");
    load();
    CHECK(opts.present_nowait == 0);
    // Two lines: the last one, as the host reads it (host/nn_applet.c ini_text); the next save writes one
    put_file("present_nowait=0\npresent_nowait=1\n");
    load();
    CHECK(opts.present_nowait == 1);
    save();
    CHECK(count("present_nowait=") == 1 && has("present_nowait=1\n"));
    std::puts("PASS: present_nowait= saved beside frame_rate_cap= and read back, Off by default");
}
"""

HOST_FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
@OPTS@
static int ini_reads;
int hos_ini_option(const char *key, int otherwise) {   /* (present_nowait=: the test's T_ROW, none unset) */
    const char *e = getenv("T_ROW");
    CHECK(!strcmp(key, "present_nowait"));
    ini_reads++;
    return e ? atoi(e) : otherwise;
}
static int thread = -1, row = -1;   /* (the renderer's answers: -1 none loaded yet) */
int rx_option(int id, int otherwise) {
    if (id == HOS_OPT_RENDER_THREAD) return thread >= 0 ? thread : otherwise;
    if (id == HOS_OPT_PRESENT_NOWAIT) return row >= 0 ? row : otherwise;
    return otherwise;
}
@HOST@
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "default")) {   /* (no switch, no line: polled, before the renderer answers and after) */
        CHECK(present_nowait() == 0);
        thread = 0, row = 0;
        CHECK(present_nowait() == 0);
    } else if (!strcmp(mode, "file on")) {   /* (present_nowait=1: at once from the first poll, the file's until the renderer answers) */
        CHECK(present_nowait() == 1 && present_nowait() == 1);
        thread = 0, row = 1;
        CHECK(present_nowait() == 1);
        row = 0;   /* (turned Off in play: polled from the next poll) */
        CHECK(present_nowait() == 0);
        row = 1;
        CHECK(present_nowait() == 1);
        CHECK(ini_reads == 1);   /* (the file read once) */
    } else if (!strcmp(mode, "live")) {   /* (no line; the row turned On in play, then Off) */
        thread = 0, row = 0;
        CHECK(present_nowait() == 0);
        row = 1;
        CHECK(present_nowait() == 1);
        row = 0;
        CHECK(present_nowait() == 0);
    } else if (!strcmp(mode, "render thread")) {   /* (the render thread answers at once, whatever the row says) */
        CHECK(present_nowait() == 0);   /* (no renderer yet, no line: polled) */
        thread = 1, row = 0;
        CHECK(present_nowait() == 1);
        thread = 0;   /* (kept once answered: the render thread runs for the whole run) */
        CHECK(present_nowait() == 1);
    } else if (!strcmp(mode, "env on")) {   /* (HOS_PRESENT_NOWAIT=1 over the row Off, without the render thread) */
        CHECK(present_nowait() == 1);
        thread = 0, row = 0;
        CHECK(present_nowait() == 1);
        CHECK(ini_reads == 0);
    } else if (!strcmp(mode, "env off")) {   /* (HOS_PRESENT_NOWAIT=0 over the row On, the file's line and the render thread) */
        CHECK(present_nowait() == 0);
        thread = 1, row = 1;
        CHECK(present_nowait() == 0);
        CHECK(ini_reads == 0);
    } else {
        fprintf(stderr, "FAIL: no such mode: %s\n", mode);
        return 1;
    }
    printf("PASS: %s\n", mode);
    return 0;
}
'''


def menu_fixture():
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    header = (ROOT / "gpu" / "vk" / "vk_menu.h").read_text(encoding="utf-8")
    options = re.search(r"struct Options \{.*?\n\};", header, re.S)
    tabs = re.search(r"enum MenuTab \{.*?\};", menu, re.S)
    row = re.search(r"struct Row \{.*?\n\};", menu, re.S)
    if not options or not tabs or not row:
        raise SystemExit("FAIL: the menu's options, tabs, or row definition is missing")
    onoff = re.search(r"const char\* tx_onoff\(int v\) \{[^\n]*\}", menu)
    cap = re.search(r"const char\* tx_fps_cap\(int v\) \{.*?\n\}", menu, re.S)
    if not onoff or not cap:
        raise SystemExit("FAIL: tx_onoff or tx_fps_cap is missing")
    init = definition(menu, "void menu_init")
    marker = init.index("if (!r.value || r.value == &opts.game_lang || strcmp(line, ini_key(r))) continue;")
    read = block(init, init.rindex("for (Row& r : rows) {", 0, marker))
    replacements = {
        "/* OPTIONS */": options.group(0),
        "/* TABS */": tabs.group(0),
        "/* ROW */": row.group(0),
        "/* OUTPUTS */": menu[menu.index("struct Out {"):menu.index("dm::Size size_of(Out o)")],
        "/* TEXTS */": onoff.group(0) + "\n" + cap.group(0),
        "/* ROWS */": row_entry(menu, "Game frame rate cap") + row_entry(menu, NAME),
        "/* INI_KEY */": definition(menu, "const char* ini_key"),
        "/* SAVE */": menu[menu.index("struct EnvOverride {"):menu.index("std::string ini_path() {")] + definition(menu, "void save"),
        "/* READ */": read,
    }
    result = MENU_FIXTURE
    for marker_text, value in replacements.items():
        result = result.replace(marker_text, value)
    return result


def check_sources():
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    header = (ROOT / "gpu" / "vk" / "vk_menu.h").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    native = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    check("    int present_nowait = 0;" in header, "vk_menu.h: the row is not Off (0) out of the box")
    # (the row: Off and On, after the cap's in Frame generation and latency, applied at once, no preset sets it)
    entry = row_entry(menu, NAME)
    check(entry.startswith('    {TAB_GRAPHICS, "%s", &opts.present_nowait, 0, 1, 1, tx_onoff,' % NAME),
          "the row is not Off and On (tx_onoff) on opts.present_nowait")
    check(entry.endswith("nullptr, false, true},"), "the row takes a restart, or a preset sets it")
    help_text = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', entry)[1:])
    for words in ("input delay", "up to one frame more", "Changes at once."):
        check(words in help_text, "the row's help does not say %r (the trade, in plain words)" % words)
    check(menu.index(row_entry(menu, "Game frame rate cap")) + len(row_entry(menu, "Game frame rate cap")) <= menu.index(entry)
          < menu.index('{TAB_GRAPHICS, "NVIDIA Reflex"'), "the row is not after the Game frame rate cap's")
    # (the renderer answers the host's question with the row)
    check("if (id == HOS_OPT_PRESENT_NOWAIT) return opts.present_nowait != 0;" in block(replay, "t.option = [](int id) -> int {"),
          "vk_replay.cpp: the option callback does not answer HOS_OPT_PRESENT_NOWAIT with the row")
    check(re.search(r"enum \{ HOS_OPT_PRESENT_NOWAIT = (\d+) \};", api), "vk_api.h: no HOS_OPT_PRESENT_NOWAIT")
    ids = [int(v) for v in re.findall(r"HOS_OPT_\w+ = (\d+)", api)]
    check(len(ids) == len(set(ids)), "vk_api.h: two options share an id")
    # (the poll asks present_nowait at its two call sites; only it reads the switch, so the switch never reaches the file)
    check("if ((c->x[30] == 0x805904a0 || c->x[30] == 0x80590530) && present_nowait()) { RET(1); return; }"
          in block(native, "NV(nvnEventGetValue) {"), "nvn_native.c: the present poll does not ask present_nowait()")
    readers = []
    for path in sorted(list((ROOT / "gpu").rglob("*.cpp")) + list((ROOT / "gpu").rglob("*.h")) + list((ROOT / "host").rglob("*.c"))):
        if 'getenv("HOS_PRESENT_NOWAIT")' in path.read_text(encoding="utf-8", errors="replace"):
            readers.append(path.relative_to(ROOT).as_posix())
    check(readers == ["host/nvn_native.c"], "HOS_PRESENT_NOWAIT is read outside host/nvn_native.c: %s" % readers)
    check('getenv("HOS_PRESENT_NOWAIT")' in block(native, "static int present_nowait(void) {"),
          "nvn_native.c: HOS_PRESENT_NOWAIT is read outside present_nowait")
    host = block(native, "static int present_nowait(void) {")
    opts = "\n".join(re.findall(r"enum \{ HOS_OPT_[^}]*\};", api))
    return HOST_FIXTURE.replace("@OPTS@", opts).replace("@HOST@", host)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    host_fixture = check_sources()
    with tempfile.TemporaryDirectory(prefix="present-nowait-") as tmp:
        # (the menu: the row saved and read back)
        src = Path(tmp) / "menu.cpp"
        exe = Path(tmp) / ("menu.exe" if os.name == "nt" else "menu")
        src.write_text(menu_fixture(), encoding="utf-8")
        inc = [ROOT / "host", ROOT / "gpu" / "vk" / "compat", ROOT / "gpu" / "vk"]
        if Path(args.cxx).name.lower() in ("cl", "cl.exe", "clang-cl", "clang-cl.exe"):
            command = [args.cxx, "/nologo", "/std:c++20", "/EHsc", "/D_CRT_SECURE_NO_WARNINGS"] + ["/I" + str(i) for i in inc] + \
                      [str(src), "/Fo" + str(Path(tmp) / "menu.obj"), "/Fe" + str(exe)]
        else:
            command = [args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS"] + \
                      [a for i in inc for a in ("-I", str(i))] + [str(src), "-o", str(exe)]
        subprocess.run(command, cwd=tmp, check=True)
        subprocess.run([str(exe), str(Path(tmp) / "longshot_options.ini")], check=True)

        # (the host: the switch over the row, the row in play, the render thread)
        c = Path(tmp) / "host.c"
        host = Path(tmp) / ("host.exe" if os.name == "nt" else "host")
        c.write_text(host_fixture, encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(host)], check=True)
        for mode, switch, line in (("default", None, None), ("file on", None, "1"), ("live", None, None),
                                   ("render thread", None, None), ("env on", "1", None), ("env off", "0", "1")):
            env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_") and k != "T_ROW"}
            if switch is not None:
                env["HOS_PRESENT_NOWAIT"] = switch
            if line is not None:
                env["T_ROW"] = line   # (present_nowait= in the options file)
            subprocess.run([str(host), mode], env=env, check=True)
    print("PASS: Don't wait for the GPU: present_nowait= saved and read back; HOS_PRESENT_NOWAIT over the row, the row in "
          "play, the render thread at once")


if __name__ == "__main__":
    main()
