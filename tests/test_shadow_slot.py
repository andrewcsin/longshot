"""A character's shadow map reserves the storage of the next step of sides up, so the targets made after it keep their place.

The game sizes each near character's square depth map anew every frame (384 from far, up to 1920 near, a few pixels different each
frame) and makes a frame's render targets one after another in a first-fit heap, asking the host the storage size and
alignment of each: a map a few pixels larger moved every target made after it to a new address (host/shadow_slot.h). The host
now answers such a map with the storage of the next multiple of 384 up. This compiles shadow_slot.h with a small C fixture and
checks which textures get a slot and which side, then reads host/nvn_native.c: both the size and the alignment answer use the
slot's layout where it is larger, HOS_SHADOW_BUCKET sets the step, 0 turns it off, and the texture's own description is not
changed.

The side itself: the shadow.characterSide site (game/sites/sites.toml, f_8049dd00, before the game stores the side its render
target, viewport and matrices are made from) rounds it to a multiple of 64 (HOS_SHADOW_SIDE: up by default, nearest or down), so the map keeps one size
while the side drifts and the render target pool keeps its image. The fixture checks shadow_slot.h hos_shadow_side_step (the sides
one map took in Castle Town's market, a frame apart, become one size; up never less than the game's side, nearest at most 32 either way, down never more; 0 off), and the wiring:
the site's row, its install as the core's C callback, and the callback rounding x8 with it.

python -I -B tests/test_shadow_slot.py [--cc clang]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include "shadow_slot.h"
static int fails;
#define CHECK(name, cond) do { if (!(cond)) { printf("FAIL: %s (line %d)\n", name, __LINE__); fails++; } } while (0)
#define SIDE(w) hos_shadow_slot_side(1, 0x34, 1, 1, (w), (w), HOS_SHADOW_SLOT_STEP)
int main(void) {
    CHECK("the step is 384, the format NVN 0x34, the cap 1920", HOS_SHADOW_SLOT_STEP == 384 && HOS_SHADOW_SLOT_FORMAT == 0x34 &&
                                                                HOS_SHADOW_SLOT_MAX == 1920);
    /* (the sides the game was seen to ask for in Castle Town's market, a frame apart) */
    CHECK("397..698 all reserve 768", SIDE(397) == 768 && SIDE(439) == 768 && SIDE(479) == 768 && SIDE(698) == 768 && SIDE(768) == 768);
    CHECK("769..1152 reserve 1152", SIDE(769) == 1152 && SIDE(1118) == 1152 && SIDE(1152) == 1152);
    CHECK("1153..1536 reserve 1536", SIDE(1156) == 1536 && SIDE(1277) == 1536 && SIDE(1536) == 1536);
    CHECK("1537..1920 reserve 1920", SIDE(1537) == 1920 && SIDE(1920) == 1920);
    /* (not a ramped map: its own storage) */
    CHECK("the common 384 x 384 map keeps its own", SIDE(384) == 0 && SIDE(256) == 0 && SIDE(1) == 0);
    CHECK("past the game's cap: its own (the 2400 and 4096 static maps)", SIDE(1921) == 0 && SIDE(2400) == 0 && SIDE(4096) == 0);
    CHECK("not square: its own (the frame's 1280 x 720 depth)", hos_shadow_slot_side(1, 0x34, 1, 1, 1280, 720, 384) == 0);
    CHECK("another format: its own", hos_shadow_slot_side(1, 0x32, 1, 1, 500, 500, 384) == 0 &&
                                     hos_shadow_slot_side(1, 0x25, 1, 1, 500, 500, 384) == 0);
    CHECK("more than one level: its own", hos_shadow_slot_side(1, 0x34, 2, 1, 500, 500, 384) == 0);
    CHECK("three-dimensional or not 2D: its own", hos_shadow_slot_side(1, 0x34, 1, 4, 500, 500, 384) == 0 &&
                                                  hos_shadow_slot_side(0, 0x34, 1, 1, 500, 500, 384) == 0);
    /* (the switch) */
    CHECK("step 0: off", hos_shadow_slot_side(1, 0x34, 1, 1, 500, 500, 0) == 0);
    CHECK("another step: its multiples, never past the cap", hos_shadow_slot_side(1, 0x34, 1, 1, 500, 500, 128) == 512 &&
                                                              hos_shadow_slot_side(1, 0x34, 1, 1, 500, 500, 1024) == 1024 &&
                                                              hos_shadow_slot_side(1, 0x34, 1, 1, 1500, 1500, 1024) == 1920);
    /* (the side's rounding: shadow.characterSide, HOS_SHADOW_SIDE) */
#define UP(w) hos_shadow_side_round((w), HOS_SHADOW_SIDE_UP)
#define NEAR(w) hos_shadow_side_round((w), HOS_SHADOW_SIDE_NEAREST)
#define DOWN(w) hos_shadow_side_round((w), HOS_SHADOW_SIDE_DOWN)
    CHECK("the step is 64", HOS_SHADOW_SIDE_STEP == 64);
    CHECK("the switch: up unset, the three names, 0 or off the game's own",
          hos_shadow_side_mode(NULL) == HOS_SHADOW_SIDE_UP && hos_shadow_side_mode("") == HOS_SHADOW_SIDE_UP &&
          hos_shadow_side_mode("up") == HOS_SHADOW_SIDE_UP && hos_shadow_side_mode("nearest") == HOS_SHADOW_SIDE_NEAREST &&
          hos_shadow_side_mode("down") == HOS_SHADOW_SIDE_DOWN && hos_shadow_side_mode("0") == HOS_SHADOW_SIDE_OFF &&
          hos_shadow_side_mode("off") == HOS_SHADOW_SIDE_OFF);
    {   /* (the 26 sides one character's map took in 120 frames of Castle Town's market, from the write-watch) */
        static const unsigned seen[] = {817, 816, 811, 804, 802, 801, 800, 799, 798, 797, 796, 795, 794, 793, 792, 791, 790, 789,
                                        788, 787, 786, 785, 784, 783, 782, 781};
        unsigned up = 0, last = 0;
        for (unsigned i = 0; i < sizeof seen / sizeof seen[0]; i++) {
            const unsigned r = UP(seen[i]);
            if (r != last) up++, last = r;
        }
        CHECK("up: the 26 sides one map took in 120 frames become one size, 832", up == 1 && last == 832);
    }
    CHECK("up", UP(384) == 384 && UP(385) == 448 && UP(395) == 448 && UP(449) == 512 && UP(1857) == 1920);
    CHECK("nearest", NEAR(395) == 384 && NEAR(415) == 384 && NEAR(416) == 448 && NEAR(799) == 768 && NEAR(800) == 832 && NEAR(817) == 832);
    CHECK("down", DOWN(395) == 384 && DOWN(447) == 384 && DOWN(448) == 448 && DOWN(817) == 768);
    CHECK("down and nearest never below one step", DOWN(40) == 64 && NEAR(20) == 64);
    CHECK("off: the game's own side", hos_shadow_side_round(395, HOS_SHADOW_SIDE_OFF) == 395);
    CHECK("a side outside 2..8191, or one that would round past it: the game's own",
          UP(0) == 0 && UP(1) == 1 && UP(9000) == 9000 && UP(8190) == 8190 && NEAR(8190) == 8190);
    {
        long up_sum = 0, near_sum = 0, down_sum = 0;
        for (unsigned w = 64; w <= 8127; w++) {
            const unsigned u = UP(w), n = NEAR(w), d = DOWN(w);
            CHECK("up: never less, less than a step more", u >= w && u - w < 64);
            CHECK("nearest: at most half a step either way", (n >= w ? n - w : w - n) <= 32);
            CHECK("down: never more, less than a step less", d <= w && w - d < 64);
            CHECK("all three a multiple of 64", u % 64 == 0 && n % 64 == 0 && d % 64 == 0);
            up_sum += (long)u - w, near_sum += (long)n - w, down_sum += (long)d - w;
        }
        const long count = 8127 - 64 + 1;
        CHECK("on average: up +31.5, nearest about 0, down -31.5", up_sum * 2 == count * 63 && near_sum * 64 <= count * 64 &&
                                                                    near_sum >= 0 && down_sum * 2 == -count * 63);
    }
    for (unsigned w = 385; w <= 1856; w++)   /* (a rounded side still reserves a slot that holds it) */
        CHECK("the rounded side's slot holds it", SIDE(UP(w)) >= UP(w));
    /* (a side never reserves less than its own) */
    for (unsigned w = 385; w <= 1920; w++) CHECK("the slot is at least the map", SIDE(w) >= w && SIDE(w) - w < 384);
    if (!fails) puts("PASS: a ramped shadow map reserves the next multiple of 384; every other texture its own storage; its side "
                     "rounds to a multiple of 64, up, nearest or down");
    return fails ? 1 : 0;
}
'''


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def wiring():
    src = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    fails = []

    def need(cond, what):
        if not cond:
            fails.append(what)

    need('#include "shadow_slot.h"' in src, "nvn_native.c includes shadow_slot.h")
    slot = block(src, "static int shadow_slot_layout(const nvn_texdesc *d, nvn_texlayout *out)")
    need("HOS_SETTING_START(shadow_bucket, 0)" in slot and "set > 0 ? set - 1 : HOS_SHADOW_SLOT_STEP" in slot,
         "system/host-settings:shadow_bucket (HOS_SHADOW_BUCKET's, n + 1) sets the step, 384 without it")
    need("hos_shadow_slot_side(d->target == NVN_TEXTURE_TARGET_2D, d->format, d->levels, d->depth, d->width," in slot,
         "the slot's side comes from shadow_slot.h")
    need("nvn_texdesc slot = *d;" in slot and "slot.width = slot.height = side;" in slot and "nvn_tex_layout(&slot, out);" in slot,
         "the slot's layout is a copy's: the texture's own description is not changed")
    size = block(src, "NV(nvnTextureBuilderGetStorageSize)")
    need("shadow_slot_layout(&made, &slot) && slot.size > L.size) L.size = slot.size;" in size and
         "const nvn_texdesc made = made_desc(TB(P(0)));" in size,
         "the storage size answers the slot's where it is larger")
    align = block(src, "NV(nvnTextureBuilderGetStorageAlignment)")
    need("shadow_slot_layout(&made, &slot) && slot.align > L.align) L.align = slot.align;" in align and
         "const nvn_texdesc made = made_desc(TB(P(0)));" in align,
         "the alignment answers the slot's where it is larger")
    own = block(src, "NV(nvnTextureGetStorageSize)")
    need("shadow_slot" not in own, "a made texture's own storage size is its own")
    # (shadow.characterSide: the row, its install, its callback)
    cb = block(src, "int hos_site_shadow_character_side(Ctx *c)")
    need('hos_shadow_side_mode(getenv("HOS_SHADOW_SIDE"))' in cb, "the callback reads HOS_SHADOW_SIDE once")
    need("c->x[8] = hos_shadow_side_round((uint32_t)c->x[8], mode);" in cb,
         "the callback rounds x8 (the side before its store) with shadow_slot.h")
    sites = (ROOT / "game" / "sites" / "sites.toml").read_text(encoding="utf-8")
    row = sites[sites.index('name = "shadow.characterSide"'):]
    row = row[:row.index("\n\n")]
    need('engine = "hos_site_shadow_character_side"' in row and 'at = "before"' in row and '"w8:u32:side"' in row and
         'builds.e0f3ccfa = { fn = "f_8049dd00", offset = 0x14f0 }' in row and "b905eb68" in row,
         "the site's row: before f_8049dd00's str w8, [x27, #0x5e8] (b905eb68), w8 the side, the C callback")
    engine = (ROOT / "game" / "crates" / "game-core" / "src" / "engine.rs").read_text(encoding="utf-8")
    need('EngineCallback { site: "shadow.characterSide", handler: Handler::C(host_sys::sites::shadow_character_side()) }' in engine,
         "the core installs the callback")
    owners = (ROOT / "builder" / "crates" / "sites" / "tests" / "site_owners.txt").read_text(encoding="utf-8")
    need("shadow.characterSide\tcore" in owners, "site_owners.txt names the site the core's")
    return fails


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang", help="C compiler (clang or gcc)")
    a = p.parse_args()
    fails = wiring()
    for f in fails:
        print("FAIL: " + f)
    if fails:
        raise SystemExit("test_shadow_slot: failed")
    print("PASS: the storage size and alignment answers use the shadow map's slot; shadow.characterSide rounds the side")
    cc = shutil.which(a.cc)
    if not cc:
        raise SystemExit("test_shadow_slot: no C compiler %r (pass --cc)" % a.cc)
    with tempfile.TemporaryDirectory(prefix="shadow-slot-") as temp:
        d = Path(temp)
        src, exe = d / "fixture.c", d / "fixture.exe"
        src.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        print(result.stdout, end="")
        if result.returncode:
            raise SystemExit("test_shadow_slot: failed")


if __name__ == "__main__":
    main()
