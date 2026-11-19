"""Game-free Ground detail distance hook: the install's checks, the menu's wiring, words 37 and 118 only, the fade's shape.

Compile the actual host helper (host/oot_scatter.c) with the lifter's injected call against an authored stack block, with
rx_option answering the menu row's value and HOS_OPT_GROUND_DETAIL taken from gpu/vk/vk_api.h. No dump, lifted code or
game assets are needed.

    python -I -B tests/test_oot_scatter.py
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
if not (ROOT / "nx2/oot_scatter.py").is_file():
    raise SystemExit("FAIL: nx2/oot_scatter.py is missing: nothing scales the foliage setup's words 37 and 118, so the "
                     "pebbles and small flowers keep the game's 35 m and pop in as Link walks")
import oot_scatter


def option_id():
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    found = re.findall(r"enum \{ HOS_OPT_GROUND_DETAIL = (\d+) \};", api)
    if len(found) != 1:
        raise SystemExit("FAIL: gpu/vk/vk_api.h: HOS_OPT_GROUND_DETAIL is defined %d times, not once" % len(found))
    return int(found[0])


class InstallTests(unittest.TestCase):
    def install(self, words=None, build_id=oot_scatter.BUILD_ID, existing=None):
        class Lifter:
            after = {} if existing is None else dict(existing)

        table = dict(oot_scatter.WORDS if words is None else words)

        class Image:
            def word(self, pc):
                return table[pc]

        lifter = Lifter()
        result = oot_scatter.install(lifter, Image(), build_id)
        return result, lifter.after

    def test_supported_site_and_existing_hook(self):
        count, after = self.install()
        self.assertEqual((count, after), (1, {oot_scatter.SITE: oot_scatter.HOOK}))
        count, after = self.install(existing={oot_scatter.SITE: "prior();"})
        self.assertEqual(count, 1)
        self.assertEqual(after[oot_scatter.SITE], "prior();\n" + oot_scatter.HOOK)
        self.assertIn("hos_oot_scatter(c);", after[oot_scatter.SITE])

    def test_rejects_wrong_build_and_each_changed_instruction(self):
        self.assertEqual(self.install(build_id="another build"), (0, {}))
        for i in range(len(oot_scatter.WORDS)):
            words = list(oot_scatter.WORDS)
            words[i] = (words[i][0], words[i][1] ^ 1)
            self.assertEqual(self.install(words=words), (0, {}))

    def test_site_is_word_118s_store_and_word_37s_store_is_checked(self):
        words = dict(oot_scatter.WORDS)
        # str s0, [sp, #0x2b0]: STR (immediate, unsigned offset) of a 32-bit FP register, imm12 = 0x2b0 / 4, Rn = sp
        self.assertEqual(words[oot_scatter.SITE], 0xbd000000 | (0x2b0 // 4) << 10 | 31 << 5 | 0)
        # str s4, [sp, #0x16c]: word 37 = 0x168 + 4
        self.assertEqual(words[oot_scatter.MAIN + 0x568d2c], 0xbd000000 | (0x16c // 4) << 10 | 31 << 5 | 4)
        self.assertEqual(0x16c - 0x168, 4 * (37 - 36))
        self.assertEqual(0x2b0 - 0x168, 4 * (118 - 36))

    def test_lift_and_menu_wiring(self):
        lift = (ROOT / "nx2/lift.py").read_text(encoding="utf-8")
        standalone = lift[lift.index("if a.standalone:"):lift.index("discover.discover(L")]
        self.assertIn("oot_scatter.install(", standalone)
        options = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
        menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
        replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
        host = (ROOT / "host/oot_scatter.c").read_text(encoding="utf-8")
        self.assertEqual(option_id(), 76)
        self.assertIn("int ground_detail = 0;", options)
        # 0 Auto, 1 the game's (100%) to 7 (400%); a preset sets it (back to Auto), so not preset_exempt
        self.assertRegex(menu, r'"Ground detail distance", &opts\.ground_detail, 0, 7, 1, tx_ground_detail,[^{}]*'
                               r'hn_ground_detail\}')
        self.assertIn("if (id == HOS_OPT_GROUND_DETAIL) return menu_ground_detail();", replay)
        self.assertIn("rx_option(HOS_OPT_GROUND_DETAIL, 100)", host)

    def test_auto_follows_the_cards_memory(self):
        # Auto, the default, is the distance for the memory tier, as Shadow resolution's: the game's on Minimum and Low
        # (4 and 6 GB), twice as far on Balanced and High (8 and 12 GB), four times on Ultra (16 GB up); a chosen row is
        # 50% a step from 100% (1) to 400% (7); a preset puts the row back on Auto
        menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
        start = menu.index("int menu_ground_detail() {")
        fn = menu[start:menu.index("\n}\n", start)]
        self.assertIn("if (opts.ground_detail > 0) return 50 + 50 * std::min(opts.ground_detail, 7);", fn)
        self.assertIn("const int tier = opts.budget > 0 ? opts.budget : auto_choice.tier;", fn)
        self.assertIn("return tier == 1 || tier == 2 ? 100 : tier >= 5 ? 400 : 200;", fn)
        self.assertLess(menu.index("} // namespace\n"), start,
                        "menu_ground_detail is the header's, outside the file's own namespace")
        self.assertIn('tx_ground_detail(int v) { return v <= 0 ? "Auto" : tx_fov(50 + 50 * std::min(v, 7)); }', menu)
        start = menu.index("void apply_preset(int p) {")
        preset = menu[start:menu.index("\n}\n", start)]
        self.assertIn("if (p > 0) opts.ground_detail = 0;", preset)


HEAD = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; } Ctx;   /* x[31] is SP, as in the lifter's GuestContext */
enum { HOS_OPT_GROUND_DETAIL = OPTION_ID };
static int row = 100, asked;   /* the menu row's value, and how many times the hook read it */
int rx_option(int id, int otherwise);
int rx_option(int id, int otherwise) { CHECK(id == HOS_OPT_GROUND_DETAIL && otherwise == 100); asked++; return row; }
static unsigned char stack[0x1000];
#define BASE 0x20000000ULL
static uint64_t recomp_load32(Ctx *c, uint64_t a) {
    uint32_t v; (void)c; CHECK(a >= BASE && a + 4 <= BASE + sizeof stack);
    memcpy(&v, stack + (a - BASE), 4); return v;
}
static void recomp_store32_sp(Ctx *c, uint64_t a, uint64_t v) {
    uint32_t t = (uint32_t)v; (void)c; CHECK(a >= BASE && a + 4 <= BASE + sizeof stack);
    memcpy(stack + (a - BASE), &t, 4);
}
'''

MAIN = r'''
static void site(Ctx *c) {
SITE_C
}
static float word(int n) { float v; memcpy(&v, stack + 0xd8 + 4 * n, 4); return v; }
static void set_word(int n, float v) { memcpy(stack + 0xd8 + 4 * n, &v, 4); }
/* The block as the setup leaves it: word 37 the fade's end, 118 = end^2 * 119, 119 = start^2 / (end^2 - start^2). */
static void fill(float end37, float w118, float w119) {
    for (int i = 0; i < (int)sizeof stack; i++) stack[i] = (unsigned char)(i * 7 + 3);
    set_word(37, end37); set_word(118, w118); set_word(119, w119);
}
static int close_to(float a, float b) { return fabsf(a - b) <= 1e-5f * fabsf(b); }
int main(int argc, char **argv) {
    CHECK(argc == 3);
    row = atoi(argv[1]);
    const int percent = atoi(argv[2]);
    const float s = percent / 100.0f;
    Ctx c; memset(&c, 0, sizeof c); c.x[31] = BASE;
    unsigned char before[sizeof stack];

    /* The game's fade: end 39.4 m, start 25 * 39.4 / 35. */
    const float end = 39.4f, start = 25.0f * 39.4f / 35.0f;
    const float w119 = start * start / (end * end - start * start), w118 = end * end * w119;
    fill(end, w118, w119); memcpy(before, stack, sizeof stack);
    site(&c);
    CHECK(asked == 1);   /* read at each pass through the setup: a change applies at once */
    for (int i = 0; i < (int)sizeof stack; i++)
        if (i < 0xd8 + 4 * 37 || i >= 0xd8 + 4 * 38) if (i < 0xd8 + 4 * 118 || i >= 0xd8 + 4 * 119) CHECK(stack[i] == before[i]);
    if (percent == 100) CHECK(!memcmp(stack, before, sizeof stack));   /* the game's block, bit for bit */
    CHECK(close_to(word(37), end * s));
    CHECK(close_to(word(118), w118 * s * s));
    CHECK(word(119) == w119);
    /* The task and mesh stages keep d < sqrt(w118 / w119): the same distance as word 37, the compute's. */
    CHECK(close_to(sqrtf(word(118) / word(119)), word(37)));

    /* The fade turned off (0), or a value that isn't a distance, is left as the game wrote it. */
    const float odd[] = {0.0f, -1.0f, INFINITY, NAN};
    for (int i = 0; i < 4; i++) {
        fill(odd[i], odd[i], w119); memcpy(before, stack, sizeof stack); site(&c);
        CHECK(!memcmp(stack, before, sizeof stack));
    }
    printf("PASS: ground detail %d -> %d %%: words 37 and 118 only, the fade's shape kept\n", row, percent);
    return 0;
}
'''

# the menu row's value as rx_option answers it -> the percentage applied: 100 to 400, anything else the game's
SETTINGS = ((100, 100), (150, 150), (250, 250), (400, 400), (0, 100), (99, 100), (401, 100), (-50, 100), (1000, 100))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    result = unittest.TextTestRunner().run(unittest.defaultTestLoader.loadTestsFromTestCase(InstallTests))
    if not result.wasSuccessful():
        raise SystemExit(1)
    host = (ROOT / "host/oot_scatter.c").read_text(encoding="utf-8")
    body = "".join(line for line in host.splitlines(keepends=True) if not line.startswith("#include"))
    with tempfile.TemporaryDirectory(prefix="oot-scatter-") as temporary:
        source = Path(temporary) / "fixture.c"
        executable = Path(temporary) / "fixture.exe"
        source.write_text(HEAD.replace("OPTION_ID", str(option_id())) + body + MAIN.replace("SITE_C", oot_scatter.HOOK),
                          encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(executable),
                        "-lm"], check=True)
        for value, applied in SETTINGS:
            subprocess.run([str(executable), str(value), str(applied)], check=True)


if __name__ == "__main__":
    main()
