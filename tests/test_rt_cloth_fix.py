"""The swaying cloth's capture (vk_rt_scene.cpp xfb_cloth_note, vk_rt_cloth.cpp; RX_VK_RT_CLOTH, the live word cloth=0|1, default on): the draws whose vertex stage moves the position by a sine of a uniform-fed value
are taken by transform feedback each frame, as the falling leaves are, with the vertex stage's own camera block, and their kept copies (the static shadow map's, the remembered ones) are not placed. OFF by default
(it has never run; the transform-feedback capture is what lost the device on 2026-11-16), and with it off nothing of it runs. Text checks of the hooks: the old path stands where the capture does not take a draw (the vertex stage not made, the cap, the distance). No game, GPU or Vulkan.

python -I -B tests/test_rt_cloth_fix.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    cloth = (VK / "vk_rt_cloth.cpp").read_text(encoding="utf-8")
    need("bool xfb_cloth_note(State& S" in scene, "the capture's note exists")
    note = scene[scene.index("bool xfb_cloth_note(State& S"):]
    note = note[:note.index("constexpr uint64_t kLeafCorners")]
    need("const float* proj = c + 0x70 / 4;" in note and "s.ubo[0][0]" in note, "the view-projection is the vertex stage's own camera block's, as the mesh draws'")
    need("if (!scene_xfb_module(p)) return cloth::fix_not_ready(), false;" in note, "a draw whose capturing vertex stage is not made is left to the static note")
    need("cloth::admit(frame," in note and "!= 0) return false;" in note, "a draw over the cap or too far is left to the static note")
    need("RX_VK_RT_CLOTH_PRE" in note and "x.cloth = true, x.cloth_cascade = cascade" in note, "the pre-pass's copy has its own switch, and the pass is told")
    need("mix(p.key, 0xfeedbacc0ull)" in note, "the key scene_xfb_wanted asks for")
    hook = scene[scene.index("cloth::flagged(p.key, p.variant) == 1) {"):]
    hook = hook[:hook.index("if (cutout && (!n.skinned || skinned_bits()))")]
    need("if (static_map) return leave(R_TAKEN);" in hook and "xfb_cloth_note(S, s, p, d, frame, cascade, n.m," in hook, "taken in the note path; the static shadow map's copy is not kept")
    need(scene.index("cloth::flagged(p.key, p.variant) == 1) {") < scene.index("if (static_map) keep_static(n);"), "before a note is made of the draw")
    need("e.cascade = x.cloth ? x.cloth_cascade : !x.leaf" in scene and "if (x.cloth) e.material = x.material;" in scene, "the captured entry is a cascade's or the pre-pass's, with its material")
    need("S.cloth_keys.count(n.program)" in scene and "S.cloth_keys.count(r.n.program)" in scene, "kept copies of a taken program are not placed")
    need("particles || (cloth::fix_on() && cloth::flagged(p.key, p.variant) == 1)" in scene, "the capturing vertex stage of a translated program is kept for the cloth too")
    need("cloth::fix_report(S.presents);" in scene, "the line every 600 presents")
    need("return e && *e && atoi(e) != 0;" in cloth, "RX_VK_RT_CLOTH is off unless it is set to something other than 0")
    fix_on = cloth[cloth.index("bool fix_on() {"):cloth.index("int flagged(")]
    need("word >= 0 ? word != 0 : env;" in fix_on, "the live word over the environment")
    # with it off nothing of the capture runs: every entry is behind fix_on() and the scan and the capture are behind it
    need("cloth::fix_on() && !p.fallback && !p.mesh && cloth::flagged(p.key, p.variant) == 1" in scene, "the note hook asks fix_on() first, so flagged() (and the cache scan it starts) and xfb_cloth_note are not reached")
    need("(cloth::fix_on() && cloth::flagged(p.key, p.variant) == 1)" in scene, "the capturing vertex stage is kept for the cloth only with it on")
    need("if (!S.cloth_keys.empty() && !cloth::fix_on()) S.cloth_keys.clear();" in scene, "turned off, the kept copies are placed again")
    need('getenv("RX_VK_RT_CLOTH")' in cloth and 'getenv("RX_VK_RT_CLOTH_TRIS")' in cloth and 'getenv("RX_VK_RT_CLOTH_RANGE")' in cloth, "the switch, the cap and the range")
    need("1.0f - 0.9f * share" in cloth, "nearest first: the radius shrinks as the budget fills")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("The swaying cloth" in docs and "RX_VK_RT_CLOTH_TRIS" in docs and "cloth=0|1" in docs and "default **off**" in docs, "docs/ray-tracing.md says the capture, the cap, the word and that it is off")
    print("ok: test_rt_cloth_fix")


if __name__ == "__main__":
    main()
