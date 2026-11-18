"""The falling leaves cast the sun's shadow: their draws are captured and placed for the sun's rays alone.

The game draws Kokiri's falling leaves (program 5bea5f63bbd3d665: an instanced quad its vertex stage places from the game's
particle buffers) over the lit scene, depth tested and not written, and in none of its sun cascades, so its own light gives
them no shadow. gpu/vk/vk_rt_scene.cpp's leaf_program names the programs (RX_VK_RT_LEAF_PROGS, 5bea5f63bbd3d665 by default;
=none: none); leaf_note captures their draws by transform feedback into the leaves' own arena, kept for the next frame's top
level (they are drawn after this frame's); each leaf quad gets one opacity micromap from its coordinates and its texture's
alpha, every captured triangle pointing at its quad's (a 16-bit index stream 0, 1, 0, 1 ...); the instances are kBlocker,
the bit only the sun's shadow rays take (vk_rt_mask.cpp's shadow_mask, and GI's own ray toward the sun), not the AO's,
GI's bounces' or reflections'. This checks, from the source:

  - leaf_programs reads RX_VK_RT_LEAF_PROGS over a default that names 5bea5f63bbd3d665, and the device asks for transform
    feedback when leaves are wanted, not only with RX_VK_RT_XFB;
  - scene_note_draw hands a leaf program's scene draws to leaf_note;
  - a leaf's capture goes into the leaves' arena and to leaf_late, which begin_frame carries to the next frame (leaf_now)
    and scene_tlas places with the frame's mesh draws;
  - the leaf's bottom level takes its quad's micromap through the 16-bit index stream (0x00010000 filled);
  - both placements give a leaf kBlocker;
  - kBlocker is in the sun's mask and in none of the AO's, reflections' or GI bounces' masks.

Each check is run on broken copies too and must catch every one.

    python -I -B tests/test_rt_leaf_casters.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
SCENE = ROOT / "gpu" / "vk" / "vk_rt_scene.cpp"
MASK = ROOT / "gpu" / "vk" / "vk_rt_mask.cpp"
REFL = ROOT / "gpu" / "vk" / "vk_rt_refl.cpp"
GI = ROOT / "gpu" / "vk" / "shaders" / "rt_gi_trace.comp"

NEEDED = [
    ("the default does not name the falling leaves' program", 'constexpr const char* LEAF_DEFAULT = "5bea5f63bbd3d665";'),
    ("RX_VK_RT_LEAF_PROGS is not read over the default", 'const char* e = getenv("RX_VK_RT_LEAF_PROGS");\n        if (!e) e = LEAF_DEFAULT;'),
    ("the device does not ask for transform feedback for the leaves", "if (xfb_mode() != 0 || leaves_wanted())"),
    ("a leaf program's scene draw is not handed to leaf_note",
     "if (scene && !cascade && area == S.area && S.area && leaf_program(p.key)) return void(leaf_note(S, s, p, d, frame));"),
    ("a leaf's capture does not go into the leaves' arena",
     "mp.result = x.leaf ? M.leaf_arena_address + M.leaf_arena_used : M.mesh_arena_address + M.mesh_arena_used;"),
    ("a leaf's capture is not kept for the next frame", "M.leaf_late.push_back(md);"),
    ("begin_frame does not carry the leaves", "if (frame == S.frame + 1) S.leaf_now = std::move(S.leaf_late);"),
    ("scene_tlas does not place the carried leaves", "S.mesh_draws.insert(S.mesh_draws.end(), S.leaf_now.begin(), S.leaf_now.end());"),
    ("the micromaps' index stream is not 0, 1, 0, 1", "vkCmdFillBuffer(cmd, S.leaf_index, 0, kLeafIndexBytes, 0x00010000u);"),
    ("the leaf's bottom level does not take its quad's micromap by the index stream",
     "k.omm.indexType = VK_INDEX_TYPE_UINT16, k.omm.indexBuffer.deviceAddress = S.leaf_index_address, k.omm.indexStride = 2;"),
    ("a kept leaf is not kBlocker | kCascade (the sun's near mask keeps kCascade: the leaves cast at every distance)",
     "in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (e.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : e.cards ? kFoliage : kOpaque;"),
    ("a built leaf is not kBlocker | kCascade",
     "in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (md.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : md.cards ? kFoliage : kOpaque;"),
]


def problems(scene, mask, refl, gi):
    bad = [why for why, text in NEEDED if text not in scene]
    sm = re.search(r"shadow_mask = ([^;]*);", mask)
    am = re.search(r"float ao_mask = ([^,]*),", mask)
    if not sm or "kBlocker" not in sm.group(1):
        bad.append("the sun's mask does not take kBlocker")
    if not am or "kBlocker" in am.group(1):
        bad.append("the AO's mask takes kBlocker")
    rm = re.search(r'env_int\("RX_VK_RT_REFL_MASK", \(int\)\(([^)]*)\)', refl)
    if not rm or "kBlocker" in rm.group(1):
        bad.append("the reflections' mask takes kBlocker")
    # (GI's bounce rays must not meet a leaf; its own ray toward the sun from a hit is a sun ray, and may)
    for mk, rest in re.findall(r"rayQueryInitializeEXT\([^,]*, [^,]*, (?:[^,]*, )?(0x[0-9a-fA-F]+), ([^;]*);", gi):
        if int(mk, 16) & 0x40 and "fb.sun.xyz" not in rest:
            bad.append("a GI bounce ray takes kBlocker (%s)" % mk)
    return bad


def main():
    scene, mask = SCENE.read_text(encoding="utf-8"), MASK.read_text(encoding="utf-8")
    refl, gi = REFL.read_text(encoding="utf-8"), GI.read_text(encoding="utf-8")
    failed = problems(scene, mask, refl, gi)
    for why, text in NEEDED:
        if not problems(scene.replace(text, "/* broken */", 1), mask, refl, gi):
            failed.append("the broken variant '%s' was not caught" % why)
    if not problems(scene, mask.replace("float ao_mask = kOpaque", "float ao_mask = kBlocker | kOpaque", 1), refl, gi):
        failed.append("the broken variant 'AO takes kBlocker' was not caught")
    if failed:
        print("FAIL: test_rt_leaf_casters\n  " + "\n  ".join(failed))
        return 1
    print("PASS: falling leaves captured, carried a frame, cut by their quad's micromap, for the sun's rays alone (kBlocker); "
          "broken variants caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
