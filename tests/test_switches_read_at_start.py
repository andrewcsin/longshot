"""Four switches on per-call paths are read once, never on those paths (#1952).

HOS_NO_MOVIES (nn::fs::OpenFile, host/nn_fs.c), HOS_VIDEO_RGBA (queue_frame, every decoded movie picture, host/nn_video.c)
and HOS_RES_SCALE (realtime_step, every present, host/nn_vi.c) are read by hos_fs_env, hos_video_env and hos_vi_env, which
game_main calls after the environment is set (longshot_env.txt: on Windows in game_main, on Linux in main before it) and
before the game's main thread is made: the guest threads that open files, decode movies and present read the values
without a lock, written before those threads exist. This reads host/hos_main.c and the three files and checks:
 - game_main calls the three after hos_options_choose and before hos_boot_main_thread;
 - each switch is read in its start function, and not in OpenFile, queue_frame or realtime_step;
 - RX_VK_LOG_PARTIAL (texture_touch, gpu/vk/vk_texture.cpp; the renderer has no such start) is looked up only by a partial
   upload, so a whole upload neither reads it nor passes its static's guard.
 - realtime_step's Resolution block, compiled with hos_vi_env (fresh processes: HOS_RES_SCALE unset, 0.5 and empty, which
   counts as set, as the old presence test did), the switch flipped after the start's read: the override, read at the
   start, holds at each present; without it two live changes of the Insert menu's Resolution both take effect.
How OpenFile follows HOS_NO_MOVIES as read at the start is run by tests/test_vcore_fs_open.py.
python -I -B tests/test_switches_read_at_start.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

RESOLUTION = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
volatile uint32_t hos_fixed_scale_bits = 0x3f800000;   /* (1.0, as host/nn_vi.c starts it) */
static int menu;   /* (the Insert menu's Resolution, option 3, in 1/10000; 0: not set) */
static int rx_option(int id, int otherwise) { return id == 3 ? menu : otherwise; }
@START@
static void resolution(void) @BLOCK@
static float scale(void) { float f; memcpy(&f, (const void *)&hos_fixed_scale_bits, 4); return f; }
static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s (scale %g)\n", what, scale()); bad = 1; } }
int main(void) {
    const char *e = getenv("HOS_RES_SCALE");
    const int set = e != NULL;
    const float want = e ? (float)atof(e) : 0.0f;
    printf("HOS_RES_SCALE %s at the start\n", !e ? "unset" : *e ? e : "empty");
    hos_vi_env();   /* (game_main's read) */
    set_env("HOS_RES_SCALE", set ? NULL : "0.25");   /* (flipped after it: a present must not see this) */
    check((getenv("HOS_RES_SCALE") == NULL) == set, "HOS_RES_SCALE is flipped in this process");
    menu = 5000, resolution();
    check(scale() == (set ? want : 0.5f), "the first present: the override, else the menu's 50 %");
    menu = 7500, resolution();
    check(scale() == (set ? want : 0.75f), "a live change of the menu to 75 %: taken without the override");
    menu = 6000, resolution();
    check(scale() == (set ? want : 0.6f), "a second live change, to 60 %: taken without the override");
    menu = 0, resolution();
    check(scale() == (set ? want : 0.6f), "the menu's row not set: the scale left as it was");
    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()

    def read(path):
        return (ROOT / path).read_text(encoding="utf-8")

    problems = []
    game = block(read("host/hos_main.c"), "static int game_main(int argc, char **argv) {")
    after, before = "hos_options_choose(argc, argv);", "hos_boot_main_thread("
    rows = (
        ("host/nn_fs.c", "void hos_fs_env(void) {", "HLE(_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci) {", '"HOS_NO_MOVIES"'),
        ("host/nn_video.c", "void hos_video_env(void) {", "static void queue_frame(Dec *d, const AVFrame *f) {",
         '"HOS_VIDEO_RGBA"'),
        ("host/nn_vi.c", "void hos_vi_env(void) {", "static void realtime_step(int64_t now) {", '"HOS_RES_SCALE"'),
    )
    for path, start, per_call, name in rows:
        src = read(path)
        call = start[len("void "):start.index("(")] + "();"
        if call not in game:
            problems.append("game_main does not call %s (%s)" % (call, path))
        elif not game.index(after) < game.index(call) < game.index(before):
            problems.append("game_main calls %s before the environment is set or after the game's main thread is made" % call)
        if start not in src:
            problems.append("%s: no %s, the start's read of %s" % (path, start, name))
        elif name not in block(src, start):
            problems.append("%s: %s does not read %s" % (path, start, name))
        if name in block(src, per_call):
            problems.append("%s: %s still reads %s, at every call" % (path, per_call, name))
    touch = block(read("gpu/vk/vk_texture.cpp"), "Texture* texture_touch(Texture* tex, bool for_sampling) {")
    read_at = touch.find('"RX_VK_LOG_PARTIAL"')
    branch = touch.rfind("if (partial) {", 0, read_at)   # (the partial upload's branch the read is in, if any)
    if read_at < 0:
        problems.append("texture_touch does not read RX_VK_LOG_PARTIAL")
    elif branch < 0 or read_at >= branch + len(block(touch[branch:], "if (partial) {", unique=False)):
        problems.append("texture_touch looks RX_VK_LOG_PARTIAL up outside its partial upload's branch: whole uploads pass it")
    vi = read("host/nn_vi.c")
    if "void hos_vi_env(void) {" in vi:
        problems += resolution_runs(args.cxx, vi)
    for p in problems:
        print("FAIL: " + p)
    if problems:
        raise SystemExit(1)
    print("ok: HOS_NO_MOVIES, HOS_VIDEO_RGBA and HOS_RES_SCALE read at the start, RX_VK_LOG_PARTIAL by partial uploads only; "
          "the Resolution block follows HOS_RES_SCALE as read at the start, and the menu's live changes without it")


def resolution_runs(cxx, vi):
    """realtime_step's Resolution block and hos_vi_env (with the statics before it), in a fresh process for each start"""
    compiler = shutil.which(cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + cxx)
    start = vi[vi.index("static int res_scale_env;"):]
    start = start[:start.index(block(start, "void hos_vi_env(void) {")) + len(block(start, "void hos_vi_env(void) {"))]
    body = block(block(vi, "static void realtime_step(int64_t now) {"), "{   /* (the Insert menu's Resolution")
    problems = []
    with tempfile.TemporaryDirectory(prefix="res-scale-start-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(RESOLUTION.replace("@START@", start).replace("@BLOCK@", body), encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([compiler, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        str(folder / "fixture.cpp"), "-o", str(exe)], check=True, timeout=120)
        env = {k: v for k, v in os.environ.items() if k != "HOS_RES_SCALE"}
        for value in (None, "0.5", ""):
            result = subprocess.run([str(exe)], env=env if value is None else dict(env, HOS_RES_SCALE=value),
                                    capture_output=True, text=True, timeout=30)
            print("HOS_RES_SCALE=%r: %s" % (value, result.stdout.replace("\n", "; ")))
            asked = "unset" if value is None else value or "empty"
            seen = "HOS_RES_SCALE %s at the start" % asked in result.stdout
            # (an empty value: Linux keeps it, and it counts as set; Windows' C runtime may drop it from the process's
            # environment, which then starts as unset)
            if not seen and not (value == "" and os.name == "nt" and "HOS_RES_SCALE unset at the start" in result.stdout):
                problems.append("HOS_RES_SCALE=%r did not reach the fixture as asked" % value)
            if result.returncode or "ok" not in result.stdout:
                problems.append("the Resolution block with HOS_RES_SCALE=%r at the start" % value)
    return problems


if __name__ == "__main__":
    main()
