"""The Insert menu's view distances (OoT 1.1.1): host/oot_gfx.c called from the game's code.

- hos_oot_gfx once a frame, at the head of the render setup f_831f3200 (main+0x31d3200, where hotoni's Graphics-Menu mod
  hooks it): foliage distance, shadow distance and contact shadows.
- hos_oot_gfx_lod at the eight places the game works out a model's level of detail, right after it loads the model's
  LOD scale (ldr s<s>, [x<model>, #0x44]), which it multiplies by LodStartDistCoefForConsole next: Object detail.
- hos_oot_gfx_dist at the same eight calculations, right after the load of MaxLevelDistScale (ldr s<s>, [render, #0xd90],
  the frame's copy): the same factor, but not for models that fade between their levels.

A site whose word is not the expected one is left out; the frame hook's word decides whether any are installed.
"""

MAIN = 0x80020000
BUILD_ID = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
SITE = MAIN + 0x31d3200
WORD = 0x39788008   # ldrb w8, [x0, #0xe20]
HOOK = "{ extern void hos_oot_gfx(Ctx *c); hos_oot_gfx(c); }   /* (nx2/oot_gfx.py: the view distances) */"
# (offset, word, s, model register)
LOD_SITES = (
    (0x7f0b8, 0xbd404723, 3, 25),
    (0x84dd0, 0xbd404703, 3, 24),
    (0x875dc, 0xbd404723, 3, 25),
    (0x1215480, 0xbd4046c1, 1, 22),
    (0x31d4b54, 0xbd404503, 3, 8),
    (0x31d50ec, 0xbd404683, 3, 20),
    (0x3628b8c, 0xbd404683, 3, 20),
    (0x369881c, 0xbd4046e1, 1, 23),
)
DIST_SITES = (
    (0x7f020, 0xbd4d9284, 4, 25),
    (0x84d3c, 0xbd4d9284, 4, 24),
    (0x87544, 0xbd4d9284, 4, 25),
    (0x12153ec, 0xbd4d938a, 10, 22),
    (0x31d4a94, 0xbd4d92a5, 5, 8),
    (0x31d5024, 0xbd4d9265, 5, 20),
    (0x3628af8, 0xbd4d9364, 4, 20),
    (0x3698760, 0xbd4d9105, 5, 23),
)


def lod_hook(s, model, fn="hos_oot_gfx_lod"):
    return ("{ extern void %s(Ctx *c, int s, uint64_t model); %s(c, %d, c->x[%d]); }"
            "   /* (nx2/oot_gfx.py: Object detail) */" % (fn, fn, s, model))


def add(lifter, pc, text):
    lifter.after[pc] = (lifter.after[pc] + "\n" if pc in lifter.after else "") + text


def install(lifter, img, build_id):
    if build_id != BUILD_ID or img.word(SITE) != WORD:
        print("view distances: unsupported render setup code, left out")
        return 0
    add(lifter, SITE, HOOK)
    lod = 0
    for sites, fn in ((LOD_SITES, "hos_oot_gfx_lod"), (DIST_SITES, "hos_oot_gfx_dist")):
        for off, word, s, model in sites:
            if img.word(MAIN + off) == word:
                add(lifter, MAIN + off, lod_hook(s, model, fn))
                lod += 1
    print("view distances: render setup hooked, object detail at %d of %d LOD sites" % (lod, len(LOD_SITES) + len(DIST_SITES)))
    return 1
