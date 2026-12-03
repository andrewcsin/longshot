"""Game-free checks for the cached item prompt's owner, retirement and repeated invalidation."""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import parse_compiler  # noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t x[32]; } Ctx;
typedef int SRWLOCK;
static SRWLOCK slot_lock;
static void AcquireSRWLockExclusive(SRWLOCK *lock) { assert(!*lock); *lock = 2; }
static void ReleaseSRWLockExclusive(SRWLOCK *lock) { assert(*lock == 2); *lock = 0; }
static void AcquireSRWLockShared(SRWLOCK *lock) { assert(!*lock); *lock = 1; }
static void ReleaseSRWLockShared(SRWLOCK *lock) { assert(*lock == 1); *lock = 0; }

enum { PANE_FLAGS = 0xa8, PANE_TYPE_TEXT = 2, PANE_LAYOUT = 0x18, PANE_SIZE = 0xb0,
       LAYOUT_COUNT = 0x13c, LAYOUT_RES = 0xf8, LAYOUT_PANES = 0x100, RES_NAME = 0x18,
       RES_PANE_NAMES = 0x20 };
enum { PANE = 0x100, LAYOUT = 0x200, RESOURCE = 0x400, NAMES = 0x500,
       LINK = 0x600, BOX = 0x700, OTHER_BOX = 0xa00, TEXT = 0xd00, TEXT2 = 0xe00,
       LAYOUT_NAME = 0x1000, PANE_NAME = 0x1100, DIRTY = 0x120000 };
static _Alignas(uint64_t) uint8_t mem[0x1200];
static uint64_t retired;
static void *hos_guest_range(uint64_t at, uint64_t bytes) {
    assert(!retired || !(at >= retired && at < retired + 0x130));
    return at && at <= sizeof mem && bytes <= sizeof mem - at ? mem + at : NULL;
}
static uint64_t recomp_load64(Ctx *c, uint64_t at) {
    uint64_t v; (void)c; memcpy(&v, hos_guest_range(at, sizeof v), sizeof v); return v;
}
static uint32_t recomp_load32(Ctx *c, uint64_t at) {
    uint32_t v; (void)c; memcpy(&v, hos_guest_range(at, sizeof v), sizeof v); return v;
}
static uint8_t recomp_load8(Ctx *c, uint64_t at) {
    (void)c; return *(uint8_t *)hos_guest_range(at, 1);
}
static void store64(uint64_t at, uint64_t v) { memcpy(mem + at, &v, 8); }
static void store32(uint64_t at, uint32_t v) { memcpy(mem + at, &v, 4); }
static void recomp_store32(Ctx *c, uint64_t at, uint32_t v) { (void)c; store32(at, v); }

static volatile uint32_t hos_wide_ui_force;

static int text_face, text_bind[1];
static volatile int text_font_ready;
static int text_code(unsigned code, int face, const int *bind, int apply) {
    assert(slot_lock == (apply ? 2 : 1));
    return code >= 0xf000 && code < 0xf100 ? 0xf000 + 16 * face + bind[0] : -1;
}
'''

CASES = r'''
static void glyph(uint64_t at, unsigned code) {
    mem[at] = 0xe0 | code >> 12;
    mem[at + 1] = 0x80 | (code >> 6 & 63);
    mem[at + 2] = 0x80 | (code & 63);
}

static void expect_refresh(Ctx *c, uint64_t box, uint64_t at, unsigned expected) {
    uint8_t before[3];
    memcpy(before, mem + at, 3);
    c->x[8] = 0;
    hos_wide_ui_force = 1;
    hos_site_ui_calc_dirty(c);
    assert(c->x[8] == (DIRTY | 0x40) && recomp_load32(c, PANE) == (DIRTY | 0x40));
    assert(!memcmp(mem + at, before, 3));
    hos_prompts_text_layout(box);
    assert(mem[at + 2] == (0x80 | (expected & 63)));
    store32(PANE, 0);
    c->x[8] = 0;
    hos_wide_ui_force = 0;
    assert(!hos_hud_prompt_dirty(c));
}

int main(void) {
    Ctx c = {0};
    c.x[0] = PANE;
    store32(PANE + 4, DIRTY);
    store32(PANE + PANE_FLAGS, PANE_TYPE_TEXT << 22);
    store64(PANE + 8, LINK);
    store64(PANE + PANE_LAYOUT, LAYOUT);
    store32(LAYOUT + LAYOUT_COUNT, 1);
    store64(LAYOUT + LAYOUT_PANES, PANE);
    store64(LAYOUT + LAYOUT_RES, RESOURCE);
    store64(RESOURCE + RES_NAME, LAYOUT_NAME);
    store64(RESOURCE + RES_PANE_NAMES, NAMES);
    store64(NAMES, PANE_NAME);
    strcpy((char *)mem + LAYOUT_NAME, "PaItemBtn_00");
    strcpy((char *)mem + PANE_NAME, "T_Assign_00");
    store64(LINK + 8, BOX);
    store64(BOX + 8, PANE);
    store64(BOX + 0xf0, TEXT);
    store32(BOX + 0x124, 3);
    glyph(TEXT, 0xf000);

    player_status_scope = 1;
    text_face = 1;
    assert(!hos_hud_prompt_dirty(&c));  /* font installation has not succeeded */
    text_font_ready = 1;
    expect_refresh(&c, BOX, TEXT, 0xf010);
    text_face = 3;
    expect_refresh(&c, BOX, TEXT, 0xf030);
    text_bind[0] = 2;
    expect_refresh(&c, BOX, TEXT, 0xf032);
    text_face = 1;
    expect_refresh(&c, BOX, TEXT, 0xf012);

    text_bind[0] = 3;
    player_status_scope = 0;
    retired = BOX;
    assert(!hos_hud_prompt_dirty(&c));  /* another traversal cannot touch this box */
    player_status_scope = 1;
    store64(LINK + 8, 0);
    assert(!hos_hud_prompt_dirty(&c));  /* detached */
    store64(LINK + 8, OTHER_BOX);
    store64(OTHER_BOX + 8, LAYOUT);
    assert(!hos_hud_prompt_dirty(&c));  /* recycled slot attached to another pane */
    retired = 0;
    store64(LINK + 8, BOX);
    store64(BOX + 8, PANE);
    store64(BOX + 0xf0, TEXT2);
    glyph(TEXT2, 0xf000);
    strcpy((char *)mem + PANE_NAME, "T_Other");
    assert(!hos_hud_prompt_dirty(&c));  /* same box address, unrelated pane */
    strcpy((char *)mem + PANE_NAME, "T_Assign_00");
    expect_refresh(&c, BOX, TEXT2, 0xf013);
    assert(mem[TEXT + 2] == 0x92);  /* previous buffer received no write */

    strcpy((char *)mem + LAYOUT_NAME, "PlayerStatus_00");
    assert(!hos_hud_prompt_dirty(&c));  /* this resource has a different label pane */
    strcpy((char *)mem + PANE_NAME, "T_ShortCut_00");
    text_face = 3;
    expect_refresh(&c, BOX, TEXT2, 0xf033);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    host = (ROOT / "host/prompts.c").read_text(encoding="utf-8")
    game = (ROOT / "game/hos_wide_ui.c").read_text(encoding="utf-8")
    sites = (ROOT / "game/oot_wide_sites.c").read_text(encoding="utf-8")
    callback = block(sites, "int hos_site_ui_calc_dirty(")
    baseline = "hos_hud_prompt_dirty(c)" not in callback
    callback = "#define A64_NOESC\n" + callback
    scope = "static _Thread_local int player_status_scope;"
    if baseline:
        # Compile the original dirty check. The stand-ins describe a pending item prompt change.
        functions = [callback, """
int main(void) {
    Ctx c = {0};
    c.x[0] = PANE;
    text_font_ready = player_status_scope = 1;
    text_face = 3;
    AcquireSRWLockShared(&slot_lock);
    assert(text_code(0xf000, text_face, text_bind, 0) != 0xf000);
    ReleaseSRWLockShared(&slot_lock);
    hos_site_ui_calc_dirty(&c);
    if (c.x[8] != DIRTY || recomp_load32(&c, PANE) != DIRTY) {
        fputs("FAIL: the native dirty check left the cached item pane clean\\n", stderr);
        return 1;
    }
    return 0;
}
"""]
    else:
        assert scope in game, "the current screen scope must be thread-local"
        functions = [block(host, "static int text_codes(")] if "static int text_codes(" in host else []
        functions += [block(host, "static int text_update("), block(host, "int hos_prompts_text_needs_refresh("),
                      block(host, "static void mark_box("), block(host, "void hos_prompts_text_layout("),
                      block(game, "static int guest_is("), block(game, "uint32_t hos_hud_prompt_dirty("), callback, CASES]
    with tempfile.TemporaryDirectory() as work:
        src = Path(work, "hud_prompt.c")
        exe = Path(work, "hud_prompt.exe")
        src.write_text("\n".join([HARNESS, scope, *functions]), encoding="utf-8")
        subprocess.run([*parse_compiler(args.cc), "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        str(src),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("ok: repeated face and binding changes, read-only native check, detach and address reuse")


if __name__ == "__main__":
    main()
