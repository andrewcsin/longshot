"""Changes to the lifted C for Ocarina of Time, applied by lift.py after it writes the code (and by hand: python -I nx2/oot_patches.py).

Each is a runtime switch where it can be, so the game's own path stays reachable.

(Features moved from text patches here to hook sites, game/<build id>/sites.toml and nx2/hooks.py: Text speed and Text
size (text.letterStep, host/oot_text_step.c), Skip opening (opening.*), the save requests' trace (save.request), Camera
speed (camera.*Speed), native mouse look (camera.update), the menus' mouse (menu.focus, menu.update), the button prompts changed while the game runs (text.boxDraw,
text.boxLayout, font.glyphRender), the zstd decodes on the host's libzstd (zstd.stream, zstd.frames), the cloth's solves at most 60 a second (cloth.solve), a movie's frame count by the frames' time (movie.frameCount), the scene buffer's format for native HDR (render.sceneFormat), the Debug tab's Damage taken and heart protection (player.lifeHit,
player.lifeWrite), Link's update and the Debug tab's flight (player.update, player.pose, player.flightRotation), the Debug tab's free camera (camera.view), the Debug tab's Movement speed (player.speed*), a horse's jump blend above 60 fps (horse.jumpStep), the texture heap's compaction once in a while (texture.compactAsk), the physics solver's steps above 60 fps (physics.solverSteps*), the sound job at 60 Hz and the music manager's time and flags above 60 fps (sound.*,
music.*), Link's driven body's target above 60 fps (physics.driveTarget*), the cloth's time below 60 fps (cloth.time), the counters cut to whole frames (frame.whole*), the Controls row Disable camera centering (camera.followYaw, a jump site), a moving floor's carry above 60 fps
(physics.floorCarry*, allow sites), the Voice Language option kept after a restart (options.voiceWritten, a
replaced call), the OptimizeChangeBank thread's allocations tried again when their heap is full (heap.*, replaced
calls), a song's notes once a note above 60 fps (song.noteCue*), the ocarina's note wait told to the host (ocarina.wait*), a loop of one frame kept on one pose above 60 fps (anim.loop*, replace
sites), the saved steering rate above 60 fps (steer.rate*), the job barriers waiting for their work (barrier.*) and dynamic resolution (dynres.*, with the fixed path's scale reaching the 3D:
render.fixedScale*), with host/oot_sites.c's callbacks; the frame's real time at the
step divides (frame.*StepDivide, frame.stepProbe), inline data rules over host/nn_vi.c's values. The rest move the same way, one at
a time: docs/dev/reference/hooks.md.)

- The neighbouring map the OptimizeChangeBank thread preloads, kept while the game's choice only flickers
  (host/oot_ocb_hold.h): the preload manager's update (f_832b9880) picks one of the map's neighbours each frame and a
  change cancels the one loading or loaded; a choice flickering between two (or in and out of a radius) reloaded them over
  and over with Link on one spot. Its choice goes through hos_oot_ocb_pick, which takes another neighbour only once it
  stays the choice HOS_OCB_HOLD_MS (0: the game's own at every frame).
"""
import collections
import glob
import os
import re
import sys
import whole_write   # (rewrites written beside and moved over)

LIFE_BUILD_ID = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"

MENU_TICK_HEAD = "void f_802f1380(Ctx *__restrict A64_NOESC c) {\n"   # (a menu screen's update; its mouse is the menu.update site)


def patch_gameplay_hud_screen(source):
    """Wrap f_802f1380's body so the shared map's projection is scoped to its update, including all exits."""
    start = source.find(MENU_TICK_HEAD)
    if start < 0:
        return None
    if "hos_gameplay_hud_screen(c," in source:
        return source
    end = source.find("\n}", start)
    if end < 0:
        return None
    end += 2
    # Keep the game's body beside its original entry for the generated-code splitter and guest local checks.
    body = source[start:end].replace(MENU_TICK_HEAD, "void gameplay_hud_update_game(Ctx *__restrict A64_NOESC c) {\n", 1)
    wrapper = (MENU_TICK_HEAD +
               "    void gameplay_hud_update_game(Ctx *__restrict A64_NOESC c);\n"
               "    hos_gameplay_hud_screen(c, gameplay_hud_update_game);\n}\n\n")
    return (source[:start] + wrapper + body + source[end:]).replace(
        '#include "a64.h"\n', '#include "a64.h"\nextern void hos_gameplay_hud_screen(Ctx *c, A64Fn update);\n', 1)


def _function(s, head_text):
    """(start, end) of the function whose head is head_text, or None"""
    head = s.find(head_text)
    if head < 0:
        return None
    end = s.find("\nvoid f_", head + len(head_text))
    return head, end if end >= 0 else len(s)


# The neighbouring map the OptimizeChangeBank thread preloads, kept while the game's choice only flickers (host/oot_ocb_hold.h
# has why). f_832b9880 is the preload manager's update: at 0x832b9dc8 the unit it chose is in w21 (bit 31: none) and the
# manager in x19; from there it asks for that unit and lets the others go. The choice goes through the host first.
OCBH_HEAD = "void f_832b9880(Ctx *__restrict A64_NOESC c) {\n"
OCBH_LABEL = "L_832b9dc8:;\n"
OCBH_RE = re.compile(r"L_832b9dc8:;\nif \(\(\((x21_|c->x\[21\]) >> 31\) & 1\)\) \{ goto L_832b9e0c; \}\n")
OCBH_MARK = "/* (nx2/oot_patches.py: HOS_OCB_HOLD_MS, the preloaded neighbour kept while the choice flickers) */"
OCBH_DECL = "extern uint64_t hos_oot_ocb_pick(Ctx *c, uint64_t mgr, uint64_t chosen);\n"


def patch_ocb_hold(s):
    """The preload manager's choice of a neighbouring map through the host: (s, 1) when its update is in s with it (made now
    or before), (s, 0) when it is not here or its code differs (another game version: left as it is)"""
    at = _function(s, OCBH_HEAD)
    if at is None:
        return s, 0
    head, end = at
    body = s[head:end]
    if body.count(OCBH_MARK) == 1:
        return s, 1
    found = OCBH_RE.findall(body)
    if len(found) != 1 or OCBH_MARK in body:
        return s, 0
    w21 = found[0]
    x19 = "c->x[19]"
    if w21 == "x21_":
        # (the registers as locals: the manager is x19's local, which the function keeps up to date and c->x[19] need not be.
        # A function without that local on its first line is not the code this patch knows: left as it is, and the report's
        # warning says so)
        if not re.search(r"\bx19_ = c->x\[19\]", body[:body.find("\n", len(OCBH_HEAD)) + 1]):
            return s, 0
        x19 = "x19_"
    call = "    %s = hos_oot_ocb_pick(c, %s, %s);   %s\n" % (w21, x19, w21, OCBH_MARK)
    body = OCBH_RE.sub(lambda m: OCBH_LABEL + call + m.group(0)[len(OCBH_LABEL):], body, count=1)
    s = s[:head] + body + s[end:]
    if OCBH_DECL not in s:
        s = s.replace('#include "a64.h"\n', '#include "a64.h"\n' + OCBH_DECL, 1)
    return s, 1


def patch_file(s, name, protect_hearts=False):
    """One lifted file's patches (apply(), and nx2/chunks.py edit_c, a process per file): (its text, the places counted in it, the
    lines to print). The counts add up over the files; report() decides from the sums. The other per-file patches are hook
    sites now (docs/dev/reference/hooks.md), and the output size's edits are their own pass (apply_output_size)"""
    counts = collections.Counter()
    lines = []
    out = s
    hud = patch_gameplay_hud_screen(out) if protect_hearts else None
    if hud is not None:
        out = hud
        counts["gameplay HUD map hook"] += 1
        lines.append("oot_patches: the shared map's scoped gameplay HUD placement in " + name)
    ocbh, found = patch_ocb_hold(out)
    counts["preload choice"] += found
    if ocbh != out:
        lines.append("oot_patches: the preload manager's choice of a neighbouring map through the host in " + name)
    out = ocbh
    return out, counts, lines


def report(paths, counts, protect_hearts=False):
    """The warnings from the files' counts (each file's patch_file counts, in the order of paths)"""
        done["gameplay HUD map hook"] = 0
    total = collections.Counter()
    for c in counts:
        total.update(c)
    if total["preload choice"] != 1:   # (without it HOS_OCB_HOLD_MS does nothing: a flickering choice reloads the neighbours)
        print("oot_patches: WARNING: the preload manager's choice was found %d times, not once" % total["preload choice"])


def apply(gen, *, protect_hearts=False, required=False):
    """required: the lift of the supported build (LIFE_BUILD_ID), whole: a missing output-size edit stops it (apply_output_size).
    The other patches only warn when their place is not found once. (nx2/chunks.py edit_c makes the same edits, a process per
    file)"""
    paths = sorted(glob.glob(os.path.join(glob.escape(gen), "code_*.c")))
    counts = []
    for path in paths:
        with open(path, encoding="utf-8", newline="") as f:
            s = f.read()
        out, c, lines = patch_file(s, os.path.basename(path), protect_hearts)
        counts.append(c)
        if lines:
            print("\n".join(lines))
        if out != s:
            whole_write.write_whole(path, out, newline="")
    report(paths, counts, protect_hearts)
    apply_output_size(gen, required=required)


# Output size (host/nn_applet.c hos_output_size: the Insert menu's Output resolution, 2560 x 1440 as shipped):
# - nnMain (f_81222ce0) puts the display size in the framework's create arg (+20/+24, the framework's +156/+160); the window
#   textures are made at it.
# - f_810a7b70 sets up the display-size object (B = [[0x84ca29c0]+216]) from a config (x1): its docked size list (+8, first
#   2560 x 1440) is the frame's base (B+244; the frame is the base times the graphics scale's factor, f_806702e0, capped by the
#   scale's display class: docked 3840 x 2160 at scale 0). Its first entry asks the host when it differs.
OUT_DECL = "uint32_t hos_output_size(int height);\nuint64_t hos_rt_pool_size(uint64_t game);\n"
OUT_EDITS = [
    # (the picture's 2560 x 1440 at 0x81202ee4, not f_831f3200's copy at +0xb68; nx2/oot_wide.py's widescreen size, after it,
    # stays over it: host/hos_main.c makes that one at this height)
    ("    c->x[8] = 0xa00ULL;\n    c->x[8] = (c->x[8] & ~(0xFFFFULL<<32)) | (0x5a0ULL<<32);\n"
     "{ extern volatile uint64_t hos_wide_out; const uint64_t _s = hos_wide_out; if (_s) c->x[8] = _s; }   /* (nx2/oot_wide.py: hos_wide_out) */\n"
     "    { uint64_t _b=c->x[21]; int64_t _o=20; recomp_store64(c,(_b+_o),c->x[8]); }",
     "    c->x[8] = hos_output_size(0) | ((uint64_t)hos_output_size(1) << 32);\n"
     "{ extern volatile uint64_t hos_wide_out; const uint64_t _s = hos_wide_out; if (_s) c->x[8] = _s; }   /* (nx2/oot_wide.py: hos_wide_out) */\n"
     "    { uint64_t _b=c->x[21]; int64_t _o=20; recomp_store64(c,(_b+_o),c->x[8]); }"),
    ("    { uint64_t _a=c->x[0], _b=724ULL; uint64_t _r=_a+_b; c->x[21]=_r; }\n"
     "    { uint64_t _r = ((uint64_t)0 | ((c->x[1]) << 0)); c->x[20] = _r; }\n",
     "    { uint64_t _a=c->x[0], _b=724ULL; uint64_t _r=_a+_b; c->x[21]=_r; }\n"
     "    { uint64_t _r = ((uint64_t)0 | ((c->x[1]) << 0)); c->x[20] = _r; }\n"
     "    if ((hos_output_size(0) != 2560 || hos_output_size(1) != 1440) && recomp_load32(c, c->x[20] + 8) == 2560) { recomp_store32(c, c->x[20] + 8, hos_output_size(0)); recomp_store32(c, c->x[20] + 12, hos_output_size(1)); }\n"),
    # - f_80ea2f30: the 3D's largest size, ResolutionParam's BaseResolution (or 1920 x 1080 as constants), 3/4 of 2560 x 1440;
    #   above it the game takes a smaller upscale network (1/3: 1280 x 720 at 4K). Scaled with the output.
    ("c->x[30] = 0x80ea2ffcULL; f_831cca50(c);\n"
     "    { uint64_t _b=c->x[0]; int64_t _o=0; { uint64_t _p0,_p1; recomp_ldp32(c,(_b+_o),&_p0,&_p1); c->x[24]=_p0; c->x[25]=_p1; } }\n",
     "c->x[30] = 0x80ea2ffcULL; f_831cca50(c);\n"
     "    { uint64_t _b=c->x[0]; int64_t _o=0; { uint64_t _p0,_p1; recomp_ldp32(c,(_b+_o),&_p0,&_p1); c->x[24]=_p0; c->x[25]=_p1; } }\n"
     "    if (hos_output_size(0) != 2560 || hos_output_size(1) != 1440) { c->x[24] = (uint32_t)c->x[24] * hos_output_size(0) / 2560; c->x[25] = (uint32_t)c->x[25] * hos_output_size(1) / 1440; }\n"),
    ("    c->x[8] = 0x44f00000ULL;\n    c->x[8] &= 0xFFFFFFFFULL;\n    recomp_store32(c,c->x[19] + 3668,c->x[8]);\n"
     "    c->x[8] = 0x44870000ULL;\n    c->x[8] &= 0xFFFFFFFFULL;\n",
     "    c->x[8] = hos_output_size(0) * 3 / 4;\n    { float _f = (float)c->x[8]; uint32_t _u; memcpy(&_u, &_f, 4); c->x[8] = _u; }\n"
     "    recomp_store32(c,c->x[19] + 3668,c->x[8]);\n"
     "    c->x[8] = hos_output_size(1) * 3 / 4;\n    { float _f = (float)c->x[8]; uint32_t _u; memcpy(&_u, &_f, 4); c->x[8] = _u; }\n"),
    # - The render targets' GPU pool: 0x13100000 bytes (the graphics config's +1464, read in f_836ce9d0, which takes its storage from
    #   the "Graphics" heap and makes a physical pool and a virtual one over it: f_80c4a1c0 -> f_80c49070 -> f_80c49380 -> f_811c9ba0).
    #   Sized for 2560 x 1440: a 3840x2160 3D at the 4K output ran out of it and the next target came back null (crash in f_8005ed00,
    #   the pool's allocator, its +0x28 0x13100000). Scaled with the output's pixels (host/nn_applet.c
    #   hos_rt_pool_size: 687 MB at 3840 x 2160), at the config, so the storage and the pool agree.
    ("L_836cea54:;\n",
     "L_836cea54:;\n"
     "    if (recomp_load64(c, c->x[19] + 1464) == 0x13100000ULL) recomp_store64(c, c->x[19] + 1464, hos_rt_pool_size(0x13100000ULL));\n"),
    # - The "Graphics" heap holds it, made by f_83b7b340 with the other module heaps (twice: 0x34900000 bytes in f_83b7a2c0's first
    #   pass, then the heap kept, 0x348ffe20; it had under 16 MB to spare): grown by as much as the pool.
    ("c->x[30] = 0x83b7b440ULL; f_809df710(c);\n",
     "if (c->x[0] == 0x34900000ULL || c->x[0] == 0x348ffe20ULL) c->x[0] += hos_rt_pool_size(0x13100000ULL) - 0x13100000ULL;\n"
     "c->x[30] = 0x83b7b440ULL; f_809df710(c);\n"),
    # - f_83b7b340 then takes each module heap's use (its vtable +120) off the module's budget (the configured size, a table of slots)
    #   and aborts below zero (f_8351c280): the Graphics heap's use counts as the shipped one.
    ("{ uint64_t _t = c->x[8]; c->x[30] = 0x83b7b4e0ULL; A64_ICALL(c, _t); }\n",
     "{ uint64_t _t = c->x[8]; c->x[30] = 0x83b7b4e0ULL; A64_ICALL(c, _t); }\n"
     "{ const uint64_t _b = recomp_load64(c, c->x[21] + (c->x[22] << 3)), _g = hos_rt_pool_size(0x13100000ULL) - 0x13100000ULL; "
     "if ((_b == 0x34900000ULL || _b == 0x348ffe20ULL) && c->x[0] > _g) c->x[0] -= _g; }\n"),
    # - f_80b72340 (from the graphics init f_836cf4b0) makes a heap of what the Graphics heap can still give, which took the growth as
    #   well (0x1b6cb48 bytes as shipped, 0x1996cb48 grown) and left too little for the pool: it keeps its shipped size.
    ("c->x[30] = 0x80b723acULL; f_809df700(c);\n",
     "if (c->x[0] > hos_rt_pool_size(0x13100000ULL) - 0x13100000ULL) c->x[0] -= hos_rt_pool_size(0x13100000ULL) - 0x13100000ULL;\n"
     "c->x[30] = 0x80b723acULL; f_809df700(c);\n"),
]


def output_size_file(s, name):
    """One lifted file's output-size edits: (its text, each place's count in it, the lines to print). apply_output_size(), and
    nx2/chunks.py edit_c, a process per file"""
    found = [0] * len(OUT_EDITS)
    hit = False
    for i, (old, new) in enumerate(OUT_EDITS):
        # (every place: each made one, and each old text outside a made one; a new text can hold its old one. A file with
        # both is counted for both, and its old ones are left: a second made place or a stray raw one is not once)
        made = s.count(new)
        raw = (s.replace(new, "\0") if made else s).count(old)
        found[i] += made + raw
        if raw and not made:
            s = s.replace(old, new)
            hit = True
    if hit:
        if OUT_DECL not in s:
            s = s.replace('#include "a64.h"\n', '#include "a64.h"\n' + OUT_DECL, 1)
        return s, found, ["oot_patches: output size in " + name]
    return s, found, []


def touches(text):
    """(nx2/guest_locals.py) Whether the edits here would change this text: one lifted function, written with its registers and
    flags in the context, which is the text the patches find their places in and the context the host code they call
    reads. Such a function is left that way by the lift; the rest get locals. Asked of every function as it is
    written (about 40 microseconds each: a second of a lift), so no list of patched functions is kept by hand"""
    text = '#include "a64.h"' + "\n" + text   # (as a file of its own: some edits want the line their declaration goes under)
    return patch_file(text, "", True)[0] != text or output_size_file(text, "")[0] != text


# (a function by its own head, a label, a hex address; not a function merely called: "f_<address>(c)" names the callee,
# and the call's place is its return address, which is named too)
_ADDRESS = re.compile(r"(?:void f_|L_|0x)(8[0-9a-fA-F]{7})(?![0-9a-fA-F])")


def mentioned_addresses():
    """(nx2/guest_locals.py) Every guest code address this file names: a function's head (void f_8...), a label (L_8...), a hex
    address (a call's return address 0x8...ULL, the tables of sites, an entry given as a number). An edit here pins its place by such an address, so a function that
    holds one is a function an edit may change, whatever else that edit wants to see before it acts (the line its
    declaration goes under, its other functions): the lift leaves each such function as the edits expect it. An address
    named for another reason costs one function its locals"""
    with open(os.path.abspath(__file__[:-1] if __file__.endswith(".pyc") else __file__), encoding="utf-8") as f:
        return {int(a, 16) for a in _ADDRESS.findall(f.read())}


def check_output_size(found, required=False):
    """found: each place's count over all the files"""
    if found != [1] * len(OUT_EDITS):
        if required:
            raise SystemExit("oot_patches: the output size places were found %s times, not once each (OUT_EDITS %s): the "
                             "lifted C no longer has the text they match" % (found, [i for i, n in enumerate(found) if n != 1]))
        print("oot_patches: WARNING: the output size places were found %s times" % found)


def apply_output_size(gen, required=False):
    """required (the supported build's whole lift): each edit must be made, or found made, exactly once, else SystemExit: without
    one the Insert menu's Output resolution is ignored, or a 4K output runs out of the render targets' pool. Elsewhere (another
    build, part of a lift, by hand) a warning"""
    found = [0] * len(OUT_EDITS)
    for path in sorted(glob.glob(os.path.join(glob.escape(gen), "code_*.c"))):
        with open(path, encoding="utf-8", newline="") as f:
            s = f.read()
        out, here, lines = output_size_file(s, os.path.basename(path))
        found = [a + b for a, b in zip(found, here)]
        if out != s:
            whole_write.write_whole(path, out, newline="")
            print("\n".join(lines))
    check_output_size(found, required)


if __name__ == "__main__":
    apply(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "work", "sa", "gen"))
