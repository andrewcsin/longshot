"""The swaying cloth's capture (vk_rt_scene.cpp xfb_cloth_note, vk_rt_cloth.cpp; RX_VK_RT_CLOTH, the live word cloth=0|1, default on): the draws whose vertex stage moves the position by a sine of a uniform-fed value
are taken by transform feedback each frame, as the falling leaves are, with the vertex stage's own camera block, and their kept copies (the static shadow map's, the remembered ones) are not placed. ON by default
(the owner ran it for three sessions without a fault; cloth=0 is the kill switch), and with it off nothing of it runs. Text checks of the hooks: the old path stands where the capture does not take a draw (the vertex stage not made, the cap, the distance). No game, GPU or Vulkan.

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
    note = note[:note.index("/// (longshot) Which of the scene's own buffers")]
    need("const float* proj = c + 0x70 / 4;" in note and "s.ubo[0][0]" in note, "the view-projection is the vertex stage's own camera block's, as the mesh draws'")
    need("if (!scene_xfb_module(p)) return cloth::fix_not_ready(), false;" in note, "a draw whose capturing vertex stage is not made is left to the static note")
    need("cloth::admit(frame," in note and "!= 0) return false;" in note, "a draw over the cap or too far is left to the static note")
    need("RX_VK_RT_CLOTH_PRE" in note and "x.cloth = true, x.cloth_cascade = cascade" in note, "the pre-pass's copy has its own switch, and the pass is told")
    need("mix(cloth_cell(p.key, n.g, m), cascade ? 0xfeedbacc1ull : 0xfeedbacc2ull)" in note and "x.prog = p.key" in note and "xfb_pending.cloth ? xfb_pending.prog == p.key" in scene, "the entry's key holds the draw's place and pass (the same banner, the same entry), and scene_xfb_wanted asks by program")
    need("cloth_captured.count(cloth_cell(r.n.program, r.n.g, r.n.m))" in scene and "S.st_cloth_rest_kept++" in scene, "a swaying draw with no capture at its place keeps its rest shape; one with a capture loses the copy")
    # the captured draw keeps everything its rest shape's note had: the note is made whole (cut-out, fade, hit record's coordinates) BEFORE the capture is asked for, is stored with the capture, and is placed by the same
    # place() as every other note, with the bits made for the rest shape's triangles (the captured corners are in the draw's index order)
    first = scene.index("if (cloth_class == 1) {")
    hook = scene[first:scene.index("if (cutout && (!n.skinned || skinned_bits())) cut_note(s, p, n.c);", first)]
    need("if (static_map) return leave(R_TAKEN);" not in hook and "xfb_cloth_note(" not in hook and "S.cloth_keys.insert(p.key);" in hook, "the first hook only marks the program, and the static shadow map's copy is kept as the rest shape (a tent out of every view)")
    need("at < own + carried || cloth_captured.count(cloth_cell(n.program, n.g, n.m))" in scene, "a static copy of the swaying cloth is placed unless a capture stands at its place")
    call = scene.index("xfb_cloth_note(S, s, p, d, frame, cascade, n)")
    need(scene.rindex("cut_note(s, p, n.c);", 0, call) < call and scene.rindex("n.fade = fadeout::note(", 0, call) < call and scene.rindex("n.tex_uv = hrec::uv_of(s);", 0, call) < call,
         "the capture is asked for after the note has its cut-out, its fade terms and its hit record's coordinates")
    need(call < scene.index("if (static_map) keep_static(n);"), "before a note is made of the draw")
    need("x.cloth = true, x.cloth_cascade = cascade, x.note = n;" in note and "e.has_note = true, e.cloth_cascade = x.cloth_cascade, e.note = x.note, M.cloth_mesh_keys.insert(" in scene, "the whole note goes with the capture")
    mesh = scene[scene.index("if (e.has_note) {"):]
    mesh = mesh[:mesh.index("VkAccelerationStructureInstanceKHR in{};")]
    need("cut_bits(e.note, frame, &why)" in mesh and "place(e.note, world, b.address, false, e.cloth_cascade, 0, bits, why);" in mesh and "continue;" in mesh, "the captured bottom level is placed by place() with its note's bits: the class, mask, material, two-sided flag, fade and hit record come from it")
    need("n.mask == kCutout" in note and "scene_alpha() && n.c.format && n.c.format != kHoles && n.c.threshold < rt_fade::kHidden && !n.fade.hidden" in note and "cloth::fix_cut_refused(), false" in note,
         "a cut-out whose cut does not go with the capture is left to its rest shape, and counted")
    need(note.index("n.mask == kCutout") < note.index("scene_xfb_module(p)"), "refused before the capturing vertex stage is even asked for")
    need("S.cloth_keys.count(n.program)" in scene and "S.cloth_keys.count(r.n.program)" in scene, "kept copies of a taken program are not placed")
    need("particles || (cloth::fix_on() && cloth::flagged(p.key, p.variant) == 1)" in scene, "the capturing vertex stage of a translated program is kept for the cloth too")
    need("cloth::fix_report(S.presents);" in scene, "the line every 600 presents")
    need("return !e || !*e || atoi(e) != 0;" in cloth, "RX_VK_RT_CLOTH is on unless it is 0")
    fix_on = cloth[cloth.index("bool fix_on() {"):cloth.index("int flagged(")]
    need("word >= 0 ? word != 0 : env;" in fix_on, "the live word over the environment")
    # with it off nothing of the capture runs: every entry is behind fix_on() and the scan and the capture are behind it
    need("cloth::fix_on() && !p.fallback && !p.mesh) cost::timed(cost::kClothFlag, [&] { cloth_class = cloth::flagged(p.key, p.variant); });" in scene, "the note hook asks fix_on() first, so flagged() (and the cache scan it starts) and xfb_cloth_note are not reached")
    need("(cloth::fix_on() && cloth::flagged(p.key, p.variant) == 1)" in scene, "the capturing vertex stage is kept for the cloth only with it on")
    need("if (!S.cloth_keys.empty() && !cloth::fix_on()) S.cloth_keys.clear();" in scene, "turned off, the kept copies are placed again")
    need('getenv("RX_VK_RT_CLOTH")' in cloth and 'getenv("RX_VK_RT_CLOTH_TRIS")' in cloth and 'getenv("RX_VK_RT_CLOTH_RANGE")' in cloth, "the switch, the cap and the range")
    need("1.0f - 0.9f * share" in cloth, "nearest first: the radius shrinks as the budget fills")
    need("void retry_unread(State& S) {" in cloth and "retry_unread(S);" in cloth and "programs read %llu of the %llu drawn" in cloth, "a program not read at the start is read on a retry, never taken as not swaying for want of being read, and the line says read against drawn")
    need("casters::mark_captured(row_now, e.note.mask != kCutout ? 0 : bits ? 1 : 2);" in scene, "the probe says an instance is a captured swaying-cloth draw")
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    run = draw[draw.index("void precompile_run("):]
    need("rt::cloth::prepare_run(note_programs)" in run and "precompile_cloth_capture(*p, n);" in run, "the preparation makes the capture's stages and a pipeline for each note of a program that sways")
    need("rt::scene_xfb_prepared(p)" in draw and "rt_xfb_pipeline(p, n.s, note_targets(n)" in draw, "the preparation's pipeline is the capture's own (rt_xfb_pipeline), none made for a program without a stage")
    need("scene_xfb_prepare(mine)" in cloth and "the capture's stages ready at the start" in cloth and "stages ready at the start %llu of the %llu programs flagged" in cloth, "the start and the cloth line say how many stages are ready of the programs flagged")
    publish = run[run.index("{   // (the lock for the publication only"):run.index("precompile_cloth_capture(*p, n);")]
    need("{   // (the lock for the publication only" in publish and "std::lock_guard lk(note_mu);" in publish and publish.rstrip().endswith("}"), "the hooks run after note_mu is let go: precompile_water_variant takes it too, and a std::mutex taken twice by one thread stopped the preparation (2026-11-17)")
    xp = draw[draw.index("static VkPipeline rt_xfb_pipeline("):draw.index("static void rt_xfb_capture(")]
    need("build_graphics(p, s, at, topo);" in xp and xp.index("build_graphics") > xp.index("return it->second;") and "thread_local VkShaderModule rt_xfb_vertex" in draw and "~RtXfbSet() { rt_xfb_vertex = VK_NULL_HANDLE; }" in draw, "no lock is held across the capture pipeline's build, and the override is thread-local, set and cleared by a guard")
    need('getenv("RX_VK_RT_CLOTH_PREPARE")' in cloth and "RX_VK_RT_CLOTH_PREPARE_MAX" in draw and "was not made: left to play" in draw, "a switch for the preparation's part, a cap, and a pipeline not made is counted with its key")
    need("frame_word" in (ROOT / "gpu" / "vk" / "rt_cloth_scan.h").read_text(encoding="utf-8") and "kFrameWordFrom = 140" in (ROOT / "gpu" / "vk" / "rt_cloth_scan.h").read_text(encoding="utf-8"), "the scan says which programs a frame word feeds")
    need("scan_tight() && !it->second.frame_word" in cloth and "clothscan_word()" in cloth and 'RX_VK_RT_CLOTH_SCAN' in cloth, "clothscan=1 takes the frame class alone, default the loose scan")
    need("S.cache_done.load() ? make_stages(S, \"preparation\", &wanted) : 0" in cloth, "the preparation waits for the translate hook's scan and makes the stages from it (0 stages made once)")
    need("RX_VK_RT_CLOTH_PREPARE_OBJECTS" in draw and "prepare_class(p.key, p.variant)" in draw, "the preparation caps the object-fed class")
    need("rt_xfb_build_and_let_go(" in draw and "RX_VK_RT_CLOTH_PREPARE_KEEP_OBJECTS" in draw, "the object-fed class's capture pipelines are built into the cache and let go at once")
    tex = (ROOT / "gpu" / "vk" / "vk_texture.cpp").read_text(encoding="utf-8")
    need("rt_vram_line_pct(line_pct, used, allowed)" in tex and "vramline" in (ROOT / "gpu" / "vk" / "rt_kept_policy.h").read_text(encoding="utf-8"), "the textures' squeeze line follows the path mode's (one marked hook line, the word vramline)")
    need("glass::is_window(p.key)" in scene and "n.pane = true;" in scene and "!n.pane ? static_cast<uint8_t>(kLate)" in scene and "S.st_pane_had++" in scene and 'RX_VK_RT_GLASS_INTAKE' in scene, "a window program's lit draw is an ordinary camera instance when the pre-pass has none of that geometry, keeps the camera's class when carried, and is counted")
    need("t.mask = kCutout, cut_note(s, p, t.c)" in scene and 'RX_VK_RT_PRE_UPGRADE' in scene and "S.st_upgrade_misses : S.st_upgrade_already" in scene, "a lit cut-out draw gives its cut to the notes of its geometry the pre-pass made solid, counted")
    need("hull_rule()" in scene and "S.cut_objects.count(n.object)" in scene and "cascut_blocks(e)" in scene and "RX_VK_RT_HULLS" in scene and "RX_VK_RT_CASCADE_CUT" in scene, "a pre-pass hull of a cut-out object is left out of the rays, and a cascade mesh draw whose cut was not baked is a blocker, each behind a word and counted")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("The swaying cloth" in docs and "RX_VK_RT_CLOTH_TRIS" in docs and "cloth=0|1" in docs and "default **on**" in docs, "docs/ray-tracing.md says the capture, the cap, the word and that it is off")
    print("ok: test_rt_cloth_fix")


if __name__ == "__main__":
    main()
