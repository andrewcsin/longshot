"""The renderer process split's window input (gpu/proc/rp_input.h, the render-process plan's phase 4), game-free:
tests/rp_input_test.c built with -Wall -Wextra -Werror by every C compiler here (gcc and clang, --cc's first) and run,
then under ASan and UBSan when clang has them. A fake window in one process publishes the window's state and events in
the control arena's input pages; a fake game in another runs the game's real side (host/posix/display_split.h) and the
window's real text queue (host/text_queue.c) runs by the fake window, its keyboard policy the game's word. Checked: the
state reaches the game's arrays; events keep the window's order (presses for the game's latch, focus lost and back,
toggles, a dropped key's note, Restart now, the close that ends the game); the menu's presses stay in the state page
with their kind; every unit of the captured mouse is taken once; text typed is kept while the game's policy counts the
keyboard and dropped once it does not, a paste kept; the game's requests reach the window in order; hostile ring
entries, counts, sizes and strings are bounded.

Then the wiring in the sources: the window's module built into longshot_render (build-compile's sources), the game's
display opening no window when the split is on, the renderer's copy of win32_posix.c reaching the window through
MkwVkWindowLink and never by a symbol's name, and the window's input answered in the renderer's process.

    python -I -B tests/test_rp_input.py [--cc CC]
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the split is Linux's for now (phase 6 is Windows'); the two processes are Linux processes"}

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [str(ROOT / "tests/rp_input_test.c"), str(ROOT / "host/text_queue.c")]
FLAGS = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-I", str(ROOT / "host/posix"),
         "-I", str(ROOT / "gpu/proc"), "-pthread"]


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def run(exe, what):
    r = subprocess.run([str(exe), "all"], capture_output=True, text=True, errors="replace", timeout=300)
    lines = r.stdout.splitlines()
    bad = [line for line in lines if line.startswith("FAIL")]
    if r.returncode or bad or "checks passed" not in lines:
        print(r.stdout[-4000:])
        print(r.stderr[-3000:], file=sys.stderr)
        raise SystemExit("FAIL %s: %s" % (what, "; ".join(bad[:5]) or "ended with %d" % r.returncode))
    return len([line for line in lines if line.startswith("ok ")])


def compilers(first):
    seen, out = set(), []
    for cc in [first] + [[name] for name in ("gcc", "clang")]:
        if cc and shutil.which(cc[0]) and cc[0] not in seen:
            seen.add(cc[0])
            out.append(cc)
    return out


def wiring():
    lib = (ROOT / "builder/crates/build-compile/src/lib.rs").read_text(encoding="utf-8")
    sources = lib[lib.index("pub const RENDER_PROCESS_SOURCES"):lib.index("pub const RENDER_PROCESS_FLAGS")]
    for src in ("gpu/proc/rp_window.c", "host/hos_sdl.c", "host/fullscreen_monitor.c", "host/text_queue.c",
                "host/posix/win32_posix.c"):
        check('"%s"' % src in sources, "longshot_render builds %s (the window's module)" % src)
    check('"-DLONGSHOT_RENDER_PROCESS"' in lib and '"-DHOS_POSIX_RENDERER"' in lib,
          "longshot_render's window module is built as the renderer's process's")
    window = (ROOT / "gpu/proc/rp_window.c").read_text(encoding="utf-8")
    check('#include "../../host/posix/display_sdl.c"' in window, "rp_window.c is display_sdl.c built a second time")
    for member in ("take_text", "text_compose", "text_area", "clipboard_put", "pointer", "screen_size",
                   "monitor_count", "monitor_info", "monitor_select", "cursor", "keyboard_counts"):
        check(re.search(r"h->%s = \w+;" % member, window), "the renderer's %s is the window's own (rp_window_host)" % member)
    custom = (ROOT / "gpu/proc/rp_custom.c").read_text(encoding="utf-8")
    check("if (RP_WINDOW_HAS(rp_window_host)) rp_window_host(&r_host);" in custom and "hwnd = rp_window_hwnd();" in custom,
          "the stub hands the renderer its window and the window's answers")
    stub = (ROOT / "gpu/proc/rp_stub.c").read_text(encoding="utf-8")
    check('dlsym(m, "mkwvk_window_link")' in stub and "rp_window_loop();" in stub,
          "longshot_vk is linked to the window; the window's loop on the main thread")
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    for name in ("hos_posix_keys", "hos_posix_window", "hos_posix_bridge_held", "hos_posix_post_message",
                 "hos_posix_guest_discard"):
        at = posix.index('dlsym(RTLD_DEFAULT, "%s")' % name)
        before = posix[:at]
        check(before.rfind("#ifdef HOS_POSIX_RENDERER") > before.rfind("#endif") or
              before.rfind("#else") > before.rfind("#ifdef HOS_POSIX_RENDERER"),
              "the renderer's copy of win32_posix.c never looks %s up by name" % name)
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    check('GetProcAddress(m, "mkwvk_window_link")' in backend, "in one process the executable links the renderer to its window")
    display = (ROOT / "host/posix/display_sdl.c").read_text(encoding="utf-8")
    init = display[display.index("int hos_display_init(void) {"):]
    check(init.index("if (split_open()) return split_display_init();") < init.index("hos_sdl_load()"),
          "the game's display opens nothing when the split is on")
    game = (ROOT / "host/rp_game.c").read_text(encoding="utf-8")
    check('env_on("HOS_HEADLESS")' not in game, "a windowed run splits (no HOS_HEADLESS-only refusal)")
    shared = (ROOT / "gpu/proc/rp_shared.h").read_text(encoding="utf-8")
    check("RP_INPUT_OFF, RP_INPUT_PAGES," in shared, "the input pages are in the layout's hash")
    rp = (ROOT / "builder/crates/build-core/src/render_proc.rs").read_text(encoding="utf-8")
    check("INPUT_OFF,\n            INPUT_PAGES,\n" in rp, "and in the builder's copy of it")
    # (Windows' split: the game's menus' mouse and the window in front go to and come from the renderer's window)
    win = (ROOT / "host/display.c").read_text(encoding="utf-8")
    for fn, kind in (("void hos_mouse_game_menu(void)", "RP_RQ_GAME_MENU"),
                     ("void hos_mouse_game_menu_gone(void)", "RP_RQ_GAME_MENU_GONE"),
                     ("int hos_mouse_wheel_take(void)", "RP_RQ_WHEEL_TAKE"),
                     ("int hos_mouse_game_pointer(", "RP_RQ_GM_POINTER")):
        body = win[win.index(fn):]
        body = body[:body.index("\n}\n")]
        check("if (split_in)" in body and "split_request(%s," % kind in body,
              "the split game's %s asks the renderer's window (%s)" % (fn.split("(")[0].split()[-1], kind))
    rwin = (ROOT / "gpu/proc/rp_window_win.c").read_text(encoding="utf-8")
    for kind in ("RP_RQ_FIRST_FRAME", "RP_RQ_GAME_MENU", "RP_RQ_GAME_MENU_GONE", "RP_RQ_WHEEL_TAKE", "RP_RQ_GM_POINTER"):
        check("case %s:" % kind in rwin, "the renderer's window answers %s" % kind)
    check("rp_in_publish_front(" in rwin and "rp_in_front(split_in, overlay)" in
          (ROOT / "host/display_split_win.h").read_text(encoding="utf-8"),
          "the window in front and an overlay over it are the renderer's to say, the game's to read")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    args = parser.parse_args()
    wiring()
    if not sys.platform.startswith("linux"):
        print("PASS (sources only): the processes are Linux's")
        return 0
    first = parse_compiler(args.cc) if args.cc else compiler_command("CC", "clang", "gcc", "cc")
    checks = 0
    with tempfile.TemporaryDirectory(prefix="rp-input-") as tmp:
        tmp = Path(tmp)
        for cc in compilers(first):
            exe = tmp / ("rpi-" + Path(cc[0]).name)
            subprocess.run(cc + FLAGS + [*SOURCES, "-o", str(exe)], check=True, timeout=300)
            checks += run(exe, " ".join(cc))
        clang = shutil.which("clang")
        if clang:
            exe = tmp / "rpi-asan"
            san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"]
            built = subprocess.run([clang] + FLAGS + san + [*SOURCES, "-o", str(exe)], capture_output=True, text=True,
                                   timeout=300)
            if built.returncode == 0:
                checks += run(exe, "ASan")
    print("PASS: the window's input across the split: state, ordered events, presses, the mouse, text and its policy, "
          "requests, the close, hostile entries; the wiring (%d checks)" % checks)
    return 0


if __name__ == "__main__":
    sys.exit(main())
