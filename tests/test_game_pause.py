"""The game held still and its HUD hidden for mods (host/game/pause.c: game.pause and longshot/ui's hideGameHud), without
a game.

tests/game_pause_test.c builds a pause manager of its own (three pause types sorted by hash, each with its rows' mask, and
the rows' table with a collision walked past) and the layers' names and render layers in bounded windows of guest memory,
and runs pause.c as it is (with flags.c's bounded reads), compiled with a hos.h of this check's, against a game_call that
plays the pause manager's request and release and OneShotSetLayerVisible: DebugPause asked for with its camera row
cleared before the request and put back after the release (the release seeing the rows the request saw, no other row or
type touched), once however often it is held; a DebugPause without that row left alone; the game refusing, no DebugPause,
no manager, not a guest thread and a build without the functions changing nothing; a table past any size read as none;
Layer2D found, hidden through the game's action (its parameters through pointers below the caller's stack), kept
hidden when the game shows it, and put back as the game last had it; and every bound read as no layer.

Then, in the source: the pause and the layers' addresses are in host/game/pause.h only; the feature and the HUD's
native function are given only where the build has them; a mod's pauses and hides are given back when it stops, and
the HUD's frame does nothing while nothing hides it (parity gate 5); no hook site is added for either (no worker site's
outcome changes: docs/dev/reference/hooks.md).

python -I -B tests/test_game_pause.py [--cc gcc]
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
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
typedef struct GuestContext { uint64_t x[32]; } Ctx;
#define A64_NOESC
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x400000], heap[0x100000];
extern int self_is_guest;
extern Ctx self_ctx;
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n))
#define GP(a) hos_guest_range((a), 1)
#define A64_PTR(a) hos_guest_range((a), 1)
static inline void hos_guest_copy(uint64_t a, const void *src, uint64_t n) { memcpy(hos_guest_range(a, n), src, (size_t)n); }
static inline void hos_guest_fill(uint64_t a, int v, uint64_t n) { memset(hos_guest_range(a, n), v, (size_t)n); }
static inline int hos_game_is_mkw(void) { return 0; }
static inline int hos_self(void) { return self_is_guest; }
static inline Ctx *hos_ctx(void) { return &self_ctx; }
void hos_log(const char *fmt, ...);
static inline void recomp_store64_sp(Ctx *c, uint64_t a, uint64_t v) { void *p = hos_guest_range(a, 8); (void)c; if (p) memcpy(p, &v, 8); }
static inline void recomp_store32_sp(Ctx *c, uint64_t a, uint32_t v) { void *p = hos_guest_range(a, 4); (void)c; if (p) memcpy(p, &v, 4); }
'''

ADDRESSES = ("0x80b1b980", "0x80b1ba70", "0x84eb7e38", "0x82959180", "0x84eb50a8", "0x84ea1cf0")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    host = ROOT / "host"
    header = (host / "game" / "pause.h").read_text(encoding="utf-8")
    for address in ADDRESSES:
        check(address in header.lower(), "host/game/pause.h does not name %s" % address)
    for path in sorted(host.rglob("*.c")) + sorted(host.rglob("*.h")):
        if path.relative_to(host).as_posix() == "game/pause.h":
            continue
        text = path.read_text(encoding="utf-8", errors="replace").lower()
        for address in ADDRESSES:
            check(address not in text, "host/%s keeps the pause service's address %s: use host/game/pause.h"
                  % (path.relative_to(host).as_posix(), address))
    # the names' hashes are the game's MurmurHash3 of them (host/game/flags.c game_flag_hash's)
    for name, macro in (("DebugPause", "GAME_PAUSE_DEBUG"), ("Camera", "GAME_PAUSE_ROW_CAMERA"), ("Layer2D", "GAME_LAYER_2D")):
        m = re.search(r"#define %s 0x([0-9a-f]+)U" % macro, header)
        check(m and int(m.group(1), 16) == murmur3(name.encode()), "%s is not MurmurHash3 of %s" % (macro, name))
    pause = (host / "game" / "pause.c").read_text(encoding="utf-8")
    check("hos_site_set" not in pause and "pause" not in (host / "game" / "sites.def").read_text(encoding="utf-8").lower(),
          "the pause service adds a hook site: it asks the game at the acquire phase only")
    # the feature and the HUD's native are given where the build has them, not on every build
    services = (host / "modapi" / "services_input.c").read_text(encoding="utf-8")
    check("game_pause_features() & GAME_PAUSE_HOLD" in block(services, "bool modrt_input_game_has(lsapi_feature f) {"),
          "has(\"game.pause\") does not ask the pause service")
    check("game_pause_features() & GAME_PAUSE_HUD" in block(services, "int modrt_game_hud_hidable(void) {"),
          "the HUD's native is not given by the pause service's answer")
    ui = (host / "modapi" / "ui_module.c").read_text(encoding="utf-8")
    check("if (!modrt_game_hud_hidable()) return 1;" in block(ui, "static int define_hud(ModRt *m, JSValueConst native) {"),
          "longshot/ui's native.hideGameHud is given on every build")
    check("LSAPI_PERM_CAMERA_WRITE" in block(ui, "static JSValue hud_hide("), "hideGameHud does not need camera.write")
    # a mod's stop gives its pauses and hides back; nothing runs a frame while nothing hides (gate 5)
    camera = (host / "modapi" / "camera.c").read_text(encoding="utf-8")
    gone = block(camera, "void modrt_camera_gone(ModRt *m) {")
    check("pause_given()" in gone and "hud_given()" in gone, "a mod's stop does not give its pauses and hides back")
    check("if (hides.n) modrt_game_hud_frame();" in block(camera, "void modrt_hud_frame(void) {"),
          "the HUD's frame runs with nothing hidden")
    check("modrt_hud_frame();" in block((host / "modapi" / "input.c").read_text(encoding="utf-8"),
                                        "void modrt_input_frame(void) {"), "the HUD is not kept hidden each frame")
    # while a mod holds the game, play reads paused (game time stands still: host/modapi/timers.c reads the mode)
    game = (host / "modapi" / "services_game.c").read_text(encoding="utf-8")
    check("modrt_pause_held() ? LSAPI_GAME_MODE_PAUSED" in block(game, "int modrt_game_mode(void) {") and
          "modrt_pause_held() ? LSAPI_GAME_MODE_PAUSED" in block(game, "lsapi_status lsapi_impl_game_state("),
          "a mod's pause does not read as paused")


def murmur3(data):
    h, n = 0, len(data)
    for i in range(0, n // 4 * 4, 4):
        k = int.from_bytes(data[i:i + 4], "little")
        k = (k * 0xcc9e2d51) & 0xffffffff
        k = ((k << 15) | (k >> 17)) & 0xffffffff
        h ^= (k * 0x1b873593) & 0xffffffff
        h = ((((h << 13) | (h >> 19)) & 0xffffffff) * 5 + 0xe6546b64) & 0xffffffff
    tail = data[n // 4 * 4:]
    if tail:
        k = int.from_bytes(tail, "little")
        k = (k * 0xcc9e2d51) & 0xffffffff
        k = ((k << 15) | (k >> 17)) & 0xffffffff
        h ^= (k * 0x1b873593) & 0xffffffff
    h ^= n
    h ^= h >> 16
    h = (h * 0x85ebca6b) & 0xffffffff
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & 0xffffffff
    return h ^ (h >> 16)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check(murmur3(b"hello") == 0x248bfa47, "the check's MurmurHash3 is not the reference")
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-pause-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "pause.c", "pause.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_pause_test.exe" if os.name == "nt" else "game_pause_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_pause_test.c"), str(tmp / "game" / "flags.c"), str(tmp / "game" / "pause.c"),
                        "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_pause_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the game's pause and HUD for mods")


if __name__ == "__main__":
    sys.exit(main())
