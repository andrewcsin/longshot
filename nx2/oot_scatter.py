"""Scale the small scattered props' draw distance before the foliage culling pass reads it (OoT 1.1.1).

Each frame the foliage renderer's setup (f_80587c80) fills the scene constants its GPU culling reads, in a block on its
stack from sp+0x168 (the buffer's word 36 onwards). The pebbles and the white flower creepers (the culling compute's
object kind 8, mesh programs 8e2f7af4245747ef, 51183fe750d5d0c8 and the shadow's 28dd2baa17ba10e1) are kept while
they are nearer than a fade that ends at 35 m: the struct {25, 35, on} in the game's data at 0x84d611e8, set at build
and read only here. Two words carry it, both through the lens (35 * tan 25 deg / tan of the half vertical angle):
- word 37 (sp+0x16c), the end of the fade, which the culling compute compares the distance with;
- word 118 (sp+0x2b0), the end squared times word 119 (start^2 / (end^2 - start^2)), which the task and mesh stages
  compare d^2 with (sub_82C24CC0).
The hook runs after word 118's store, where the setup's paths meet again, and scales word 37 by the Insert menu's
Ground detail distance (host/oot_scatter.c, option 76) and word 118 by its square, so the fade keeps its shape (word
119) and moves out. The game's data is never written.
"""

MAIN = 0x80020000
BUILD_ID = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
# str s0, [sp, #0x2b0]: word 118, after the call that computes it (also where the zero-sun path rejoins)
SITE = MAIN + 0x569188
# What says the words are the ones the hook scales: word 37's load of 35 (adrp/ldr of 0x84d611ec) and its store at
# sp+0x16c, word 118's struct (adrp/add of 0x84d611e8) and its store at sp+0x2b0.
WORDS = ((MAIN + 0x568cec, 0xb0023ec8), (MAIN + 0x568cf0, 0xbd41ed04), (MAIN + 0x568d2c, 0xbd016fe4),
         (MAIN + 0x569174, 0x90023ec0), (MAIN + 0x569178, 0x9107a000), (SITE, 0xbd02b3e0))
HOOK = ("{ extern void hos_oot_scatter(Ctx *c); hos_oot_scatter(c); }"
        "   /* (nx2/oot_scatter.py: Ground detail distance, the pebbles' draw distance) */")


def install(lifter, img, build_id):
    if build_id != BUILD_ID or any(img.word(pc) != w for pc, w in WORDS):
        print("scatter distance: unsupported foliage setup code, left out")
        return 0
    lifter.after[SITE] = (lifter.after[SITE] + "\n" if SITE in lifter.after else "") + HOOK
    print("scatter distance: foliage setup hooked")
    return 1
