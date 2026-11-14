"""Hidden HUD: execute the real canvas hook and host option, without a game or GPU."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_wide


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    host = ROOT / "host/oot_hud.c"
    assert host.exists(), "main has no Hidden HUD mode"
    api = (ROOT / "gpu/vk/vk_api.h").read_text()
    assert "HOS_OPT_HUD_MODE = 62" in api
    header = (ROOT / "gpu/vk/vk_menu.h").read_text()
    assert "int hud_mode = 1;" in header
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text()
    assert '"HUD mode", &opts.hud_mode, 0, 1, 1, tx_hud_mode' in menu
    assert '"Hidden", "Normal"' in menu
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text()
    assert "if (id == HOS_OPT_HUD_MODE) return opts.hud_mode;" in replay
    source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "gpu/vk/vk_api.h"
static int mode = 1, reads;
int rx_option(int id, int otherwise) { assert(id == HOS_OPT_HUD_MODE && otherwise == 1); return mode; }
typedef struct { uint64_t x[32]; unsigned char vreg[32][16]; } Ctx;
static uint64_t vtable;
static uint64_t recomp_load64(Ctx *c, uint64_t p) {
    assert(p == c->x[0] - 0x1b8); reads++; return vtable;
}
volatile float hos_wide_squeeze;
volatile uint32_t hos_wide_keep_mask = 0xf;
static void hud(Ctx *c) { HOOK }
static void canvas(Ctx *c) {
    memset(c, 0, sizeof *c); c->x[0] = 0x1000;
    const float x[] = {2.0f / 3840.0f, 0, 0, 0};
    const float y[] = {0, 2.0f / 2160.0f, 0, 0};
    memcpy(c->vreg[1], x, sizeof x); memcpy(c->vreg[4], y, sizeof y);
}
int main(void) {
    /* The plugin's screen identities, not a catch-all for UI or #95's dialogue layouts. */
    const uint64_t gameplay[] = {0x84c0b710ULL, 0x84c05a50ULL, 0x84c02d48ULL,
        0x84c07400ULL, 0x84c0a140ULL, 0x84c05318ULL, 0x84c08300ULL};
    const uint64_t kept[] = {0, 0xdeadbeef, 0x84c0d098ULL, 0x84c04fb0ULL, 0x84c061c8ULL, 0x84c07b30ULL};
    const float shapes[] = {0, 1, 0.75f, (2448.0f / 1848) / (16.0f / 9), 16.0f / 21};
    for (unsigned shape = 0; shape < sizeof shapes / sizeof *shapes; shape++) {
        hos_wide_squeeze = shapes[shape];
        for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; i++) {
            vtable = gameplay[i];
            Ctx normal, hidden, restored;
            canvas(&normal); mode = 1; hud(&normal);
            canvas(&hidden); mode = 0; hud(&hidden);
            float x[4], y[4]; memcpy(x, hidden.vreg[1], 16); memcpy(y, hidden.vreg[4], 16);
            for (int k = 0; k < 4; k++) assert(x[k] == 0 && y[k] == 0);
            /* The uploaded triangles have zero area; depth, registers and guest memory are not changed. */
            memcpy(hidden.vreg[1], normal.vreg[1], 16); memcpy(hidden.vreg[4], normal.vreg[4], 16);
            assert(!memcmp(&hidden, &normal, sizeof normal));
            canvas(&restored); mode = 1; hud(&restored);
            assert(!memcmp(&normal, &restored, sizeof normal));
            for (int invalid = -1; invalid <= 2; invalid += 3) {
                canvas(&restored); mode = invalid; hud(&restored);
                assert(!memcmp(&normal, &restored, sizeof normal));
            }
        }
        for (unsigned i = 0; i < sizeof kept / sizeof *kept; i++) {
            Ctx normal, hidden; vtable = kept[i];
            canvas(&normal); mode = 1; hud(&normal);
            canvas(&hidden); mode = 0; hud(&hidden);
            assert(!memcmp(&normal, &hidden, sizeof normal));
        }
    }
    /* No extra guest read in Normal at 16:9; unrecognized projections are left alone even in Hidden. */
    Ctx before, after; hos_wide_squeeze = 0; mode = 1; reads = 0;
    canvas(&before); after = before; hud(&after); assert(!memcmp(&before, &after, sizeof before) && !reads);
    mode = 0; vtable = gameplay[0]; memset(before.vreg[1], 0, 16); after = before; hud(&after);
    assert(!memcmp(&before, &after, sizeof before));
    puts("PASS: Hidden/Normal, live restore, invalid modes, gameplay allowlist, kept/unknown UI and every shape");
}
'''.replace("HOOK", oot_wide.HUD)
    with tempfile.TemporaryDirectory(prefix="longshot-hud-mode-") as temp:
        c, exe = Path(temp) / "mode.c", Path(temp) / "mode"
        c.write_text(source)
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
                        str(c), str(host), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
