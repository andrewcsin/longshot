"""Pause in background (the Audio tab's row, host/background_pause.c): the game held while its window is behind another one
or minimised, and only then.

host/background_pause.c's decisions are compiled from the source and run: the row off never holds; a start never holds
before the game's window has been in front once (the launcher's window is hidden until the first frame); a minimised window
holds, also with Controller in background on; a window behind another holds only without it (HOS_INPUT_BACKGROUND over the
row, as host/nn_hid.c reads it); an overlay over the game (a toast, Steam's) is the game's only while the game was the last
normal window in front; and a hold starts only once the window has been out of front for 200 ms (Windows' foreground is
nobody's for a moment while it hands it over).

The wiring is read from the sources: the game's main thread holds first thing at its frame's acquire (host/nn_vi.c, before
the frame's phase and its pacing) and waits there on an event, with a timeout, never spinning; no run without a window to
come back to holds; the renderer is told before the game goes on, and drops the frame across the hold from its frame times
and performance summary (gpu/vk/vk_menu.cpp, vk_fps.cpp); the audio mixer fades out and then mixes and signals nothing
while held (host/nn_audio.c); the window's focus changes wake a held game (host/display.c, host/posix/display_sdl.c); and
the row is a game row on the Audio tab right after Mute in background, a Toggle, off out of the box, with an option id
no other option has.

    python -I -B tests/test_pause_background.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def read(*parts):
    return ROOT.joinpath(*parts).read_text(encoding="utf-8")


def block(text, at):
    """text from at to the end of the first {...} after it"""
    start = text.index("{", at)
    depth = 0
    for i in range(start, len(text)):
        depth += text[i] == "{"
        depth -= text[i] == "}"
        if depth == 0:
            return text[at:i + 1]
    raise SystemExit("no end for the block at %d" % at)


FIXTURE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %%d %%s\n", __LINE__, #x); exit(1); } } while (0)
static int env_value_off(const char *v) { return !*v || !strcmp(v, "0") || !strcmp(v, "off"); }
%s
int main(void) {
    /* the row off: never, whatever the window */
    CHECK(!pause_wanted(0, 1, 0, 1, 0));
    CHECK(!pause_wanted(0, 1, 0, 0, 0));
    /* a start: not before the window was in front once */
    CHECK(!pause_wanted(1, 0, 0, 0, 0));
    CHECK(!pause_wanted(1, 0, 0, 1, 0));
    /* in front: no */
    CHECK(!pause_wanted(1, 1, 1, 0, 0));
    /* behind another window: yes, but not while the controllers play the game from behind */
    CHECK(pause_wanted(1, 1, 0, 0, 0));
    CHECK(!pause_wanted(1, 1, 0, 0, 1));
    /* minimised: yes, the controllers playing from behind or not */
    CHECK(pause_wanted(1, 1, 0, 1, 0));
    CHECK(pause_wanted(1, 1, 0, 1, 1));

    /* Controller in background: the row, HOS_INPUT_BACKGROUND over it */
    CHECK(!pause_pads_behind(NULL, 0));
    CHECK(pause_pads_behind(NULL, 1));
    CHECK(pause_pads_behind("1", 0));
    CHECK(!pause_pads_behind("0", 1));

    /* the overlay rule */
    int last = 1;
    CHECK(pause_front_decide(1, 0, &last) == 1);
    CHECK(pause_front_decide(0, 1, &last) == 1);   /* a toast over the game: still the game's */
    CHECK(pause_front_decide(0, 0, &last) == 0);   /* another normal window */
    CHECK(pause_front_decide(0, 1, &last) == 0);   /* a toast over that one: not the game's */
    CHECK(pause_front_decide(1, 0, &last) == 1);
    CHECK(last == 1);

    /* a hold only once wanted for 200 ms on end; a moment in front starts the count again */
    int64_t since = 0;
    const int64_t ms = 1000000;
    CHECK(!pause_due(1, 1000 * ms, &since));
    CHECK(!pause_due(1, 1199 * ms, &since));
    CHECK(pause_due(1, 1200 * ms, &since));
    CHECK(!pause_due(0, 1201 * ms, &since) && since == 0);
    CHECK(!pause_due(1, 1300 * ms, &since));
    CHECK(!pause_due(0, 1400 * ms, &since));
    CHECK(!pause_due(1, 1450 * ms, &since));
    CHECK(!pause_due(1, 1600 * ms, &since));
    CHECK(pause_due(1, 1650 * ms, &since));
    return 0;
}
"""


def option_values():
    """every HOS_OPT_* enum value, by name, from gpu/vk/vk_api.h and game/options.h"""
    api = read("gpu", "vk", "vk_api.h") + read("game", "options.h")
    value = {}
    for first, start, rest in re.findall(r"enum \{ (HOS_OPT_\w+) = (\d+)([^}]*)\}", api):
        at = int(start) - 1
        for n in [first + " = " + start] + [n.strip() for n in rest.split(",") if n.strip()]:
            name, _, given = n.partition("=")
            at = int(given) if given.strip() else at + 1
            value[name.strip()] = at
    return value


def source_checks():
    pause = read("host", "background_pause.c")
    vi = read("host", "nn_vi.c")
    acquire = block(vi, vi.index("void hos_vi_native_acquire(int active)"))
    body = acquire[acquire.index("{") + 1:].lstrip()
    if not body.startswith("hos_background_pause_point();"):
        raise SystemExit("nn_vi.c: hos_vi_native_acquire does not hold the game first, before the frame's phase and pacing")

    point = block(pause, pause.index("void hos_background_pause_point(void) {"))
    for env in ("HOS_HEADLESS", "HOS_WINDOW_NOACTIVATE", "HOS_INPUT_PLAY"):
        if env not in point:
            raise SystemExit("background_pause.c: a run with %s could be held with no window to come back to" % env)
    loop = re.search(r"while \(pause_now_wanted\(&minimized\)\) (.*?);", point)
    if not loop or not loop.group(1).startswith("WaitForSingleObject(pause_wake, PAUSE_LOOK_MS)"):
        raise SystemExit("background_pause.c: the held game does not wait on the focus event with a timeout")
    if re.search(r"\bSleep\(|hos_sleep_ns\(", point):
        raise SystemExit("background_pause.c: the held game sleeps in a loop rather than waiting for the window")
    told, held_off, woken = (point.find(s) for s in ("rx_option_set(HOS_OPT_BACKGROUND_PAUSED, 1)",
                                                     "__atomic_store_n(&pause_held, 0", "SetEvent(pause_resumed)"))
    if not (0 <= told < held_off < woken):
        raise SystemExit("background_pause.c: the renderer is not told of the hold before the game and its sound go on")
    if "!rx_option(HOS_OPT_PAUSE_BACKGROUND, 0)" not in point:
        raise SystemExit("background_pause.c: the row off does not leave the frame alone")

    menu = read("gpu", "vk", "vk_menu.cpp")
    option_set = block(menu, menu.index("void menu_option_set(int id, int value) {"))
    if not re.search(r"if \(id == HOS_OPT_BACKGROUND_PAUSED\) \{\s*(?://[^\n]*)?\s*fps_hold_gap\(\);\s*return;", option_set):
        raise SystemExit("vk_menu.cpp: the host's HOS_OPT_BACKGROUND_PAUSED does not reach fps_hold_gap")
    fps = read("gpu", "vk", "vk_fps.cpp")
    presented = block(fps, fps.index("void fps_presented() {"))
    gap, frame = presented.find("if (hold_gap.exchange(false"), presented.find("if (last_at) {")
    if gap < 0 or frame < 0 or gap > frame or "last_at = 0" not in presented[gap:gap + 120]:
        raise SystemExit("vk_fps.cpp: the frame across a hold is measured (a minutes-long hitch in the performance summary)")

    audio = read("host", "nn_audio.c")
    mixer = audio[audio.index("static DWORD WINAPI renderer_main"):audio.index("/* ---- renderer lifecycle")]
    held_at, wait_at = mixer.find("hos_background_paused()"), mixer.find("hos_background_pause_wait(")
    render_at, signal_at = mixer.find("render_frame(pcm"), mixer.find("hos_system_event_signal(renderer_event)")
    if not (0 <= held_at < wait_at < render_at < signal_at):
        raise SystemExit("nn_audio.c: the mixer mixes or signals the game's sound thread while the game is held")
    if "if (held) gain_want = 0.0f" not in mixer or "if (held && gain == 0.0f)" not in mixer:
        raise SystemExit("nn_audio.c: the sound is cut off at the hold, not faded out over the last frame")

    win, sdl = read("host", "display.c"), read("host", "posix", "display_sdl.c")
    if not re.search(r"case WM_ACTIVATEAPP:[^\n]*\n\s*hos_background_focus_changed\(\);", win):
        raise SystemExit("display.c: the game's activation does not wake a held game")
    if "IsIconic(w)" not in block(win, win.index("int hos_window_minimized(void) {")):
        raise SystemExit("display.c: a minimised window is not told to Pause in background")
    for event in ("HOS_SDL_EV_FOCUS_GAINED", "HOS_SDL_EV_FOCUS_LOST"):
        case = sdl[sdl.index("case %s:" % event):]
        if "hos_background_focus_changed();" not in case[:case.index("break;")]:
            raise SystemExit("display_sdl.c: %s does not wake a held game" % event)

    rows = read("game", "menu", "rows.c")
    row = re.search(r'\{\.key = "pause_in_background",(.*?)\},', rows, re.S)
    if not row:
        raise SystemExit("game/menu/rows.c: no Pause in background row")
    row = row.group(1)
    for want in ('.label = "Pause in background"', '.tab = "audio"', ".kind = GAME_MENU_TOGGLE",
                 ".option = HOS_OPT_PAUSE_BACKGROUND", ".default_value = 0", '.after = "mute_in_background"'):
        if want not in row:
            raise SystemExit("game/menu/rows.c: the Pause in background row lacks %s" % want)
    value = option_values()
    ids = {}
    for name, v in value.items():
        ids.setdefault(v, []).append(name)
    for name in ("HOS_OPT_PAUSE_BACKGROUND", "HOS_OPT_BACKGROUND_PAUSED"):
        if name not in value or len(ids[value[name]]) != 1:
            raise SystemExit("%s: no option id of its own (%s)" % (name, ids.get(value.get(name))))
    if value["HOS_OPT_PAUSE_BACKGROUND"] >= 256:
        raise SystemExit("HOS_OPT_PAUSE_BACKGROUND: a game row's option id is under 256 (gpu/vk/menu/game_rows.cpp)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    args = parser.parse_args()
    source_checks()
    pause = read("host", "background_pause.c")
    fn = "static const int64_t PAUSE_SETTLE_NS = 200000000LL;\n" + "\n".join(block(pause, pause.index(head)) for head in (
        "static int pause_front_decide(", "static int pause_pads_behind(", "static int pause_wanted(",
        "static int pause_due("))
    with tempfile.TemporaryDirectory(prefix="pause-background-") as tmp:
        src, exe = Path(tmp) / "pause_background.c", Path(tmp) / "pause_background.exe"
        src.write_text(FIXTURE % fn, encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(src), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: Pause in background holds the game behind another window or minimised, only with its row on and after the "
          "window was in front once, not behind another window while the controllers play from there, an overlay over the "
          "game not counted; the game holds first at its acquire on an event, its sound fades and stops, the renderer drops "
          "the frame across the hold, and the row is the Audio tab's, off by default")


if __name__ == "__main__":
    main()
