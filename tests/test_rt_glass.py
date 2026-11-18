"""Window glass that lets rays through (gpu/vk/rt_glass_policy.h, vk_rt_glass.cpp; the hooks in vk_rt_scene.cpp and vk_rt_emitters.cpp; the glow that goes off in emission_note): the pure rules built
as C++ and run (tests/test_rt_glass.cpp), that an instance of a window program has mask 0 and no other, that the store writes its rows again when the rule changes, that the emitters name the
window programs, that a glow that goes off zeroes its record (a job of the same texture with scale 0, no shader of #727's changed), and that the words are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_glass.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_glass.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_glass.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_glass.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_glass.cpp failed:\n" + r.stderr + r.stdout)

    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    glass = (VK / "vk_rt_glass.cpp").read_text(encoding="utf-8")
    emitters = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    inst = (VK / "rt_inst_policy.h").read_text(encoding="utf-8")
    # 1. the instance's mask: 0 for a window program's instance under `all`, set after every other rule, no mask bit taken
    need("if (glass::passes(n.program)) in.mask = 0;" in scene, "the scene gives the glass of a window program mask 0")
    mask = scene.index("if (glass::passes(n.program)) in.mask = 0;")
    need(scene.index("if (terrain_mask && n.terrain)") < mask < scene.index("in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR"), "after the other rules, before the flags")
    need(scene.count("glass::") == 11 and scene.count("vk_rt_glass.h") == 1, "hook lines in vk_rt_scene.cpp: poll, passes, report, the probe's probing and note_instance, describe_scene_instance's instance, note_mask, the census and trial (collecting, note_placed), the swap of a window slot (rules_changed), the pane intake (is_window), and the include")
    need("if (glass::poll() && persist) T.make_all_urgent();" in scene and scene.index("if (glass::poll() && persist)") < scene.index("if (inst::was_reset()) {"), "the store writes its rows again when the rule changes, before they are looked at")
    need("void make_all_urgent() {" in inst and "m.urgent = true;" in function(inst, "void make_all_urgent() {"), "the store's call")
    # 2. the emitters name the programs
    need("glass::note_program(p.key);" in function(emitters, "void pane_draw(") and "if (!glass_pane && e.kind == rt_emitters::kWindow && (verdict == rt_emitters::kTaken || verdict == rt_emitters::kDim)) {" in function(emitters, "void pane_draw("), "a window program is told, glowing or dim")
    # 3. the module
    need("rt_glass::passes_under(S.live.mode)" in function(glass, "bool passes(") and "S.windows.count(program)" in function(glass, "bool passes(") and "S.live.extra" in function(glass, "bool passes("), "passes() is the mode and the program lists")
    need('getenv("RX_VK_RT_LAMPS_CTL")' in function(glass, "bool poll()") and 'getenv("RX_VK_RT_GLASSPASS")' in glass, "the word is the lamp shadows' file's, and the environment's at the start")
    need('"vk: rt glass: glasspass %s; %zu window programs found by the emitters, %zu named; %llu instances had mask 0 on the last frame (%llu in all)"' in glass, "the status line")
    # 4. emission_note: a glow that goes off is written as zero with the job's own texture; no shader changed
    note = function(scene, "void emission_note(")
    need("return glow_off();" in note and note.count("return glow_off();") == 5, "all five ways a glow is off write zero")
    off = note[note.index("const auto glow_off = [&] {"):note.index("if (!(kf >= 0")]
    need("owner->second != gh" in off and "S.emission_jobs.push_back(zero);" in off and "zero.scale[0] = zero.scale[1] = zero.scale[2] = zero.scale[3] = 0.0f;" in off and "already zero" in off,
         "only the slot's own geometry, only a record that is not zero already, the job's own texture")
    need("S.emission_job_last[slot] = job;" in note, "the job is kept for the zero")
    need("void emission_note(State& S, const NvnState& s, const Stage& fs, Material& material, uint64_t gh, const Geo& g, uint64_t program) {" in scene, "emission_note is told the program")
    need(not (VK / "shaders" / "rt_scene_emission.comp").read_text(encoding="utf-8").count("glow off"), "#727's emission shader is as it was")
    # 4b. the probe says what the eye meets; glasspick adds that program
    need("describe_scene_instance(" in scene and "glass::note_instance(row, n.program, GeoHash{}(n.g), in.mask" in scene and "bool probing()" in glass and "void pick_resolve(uint32_t index)" in glass and "S.picked.insert(i.program)" in glass and "S.picked.count(program)" in function(glass, "bool passes("),
         "the scene keeps what an instance is made from while probing, the glass takes picked programs, the pick logs the key")
    need("glass::pick_resolve(" in (VK / "vk_rt_path.cpp").read_text(encoding="utf-8") and "glass::pick_pending(&pick_fx, &pick_fy)" in (VK / "vk_rt_path.cpp").read_text(encoding="utf-8"), "the path mode's probe looks at the picked pixel")
    # 5. the windows' emission records: alpha 3 for a window program's own slot while its glow is on, 0 when not; withheld programs and the glow family's slots are left alone
    wnd = function(scene, "void window_emission(")
    need("emitters::window_state(p.key)" in wnd and "!w.on || w.withheld" in wnd and "S.emission_owner.find(material.slot)" in wnd and "owner->second == gh" in wnd, "window_emission asks the emitters, leaves the withheld and the family's slots")
    need("S.materials_next++" in wnd and "material.slot = own;" in wnd and "S.mean_jobs.push_back(t);" in wnd, "a window geometry has a slot of its own, with its albedo's mean")
    need("material.slot = own;" in wnd and wnd.index("material.slot = own;") < wnd.index("glass::rules_changed();"), "the swap of a window geometry's slot rewrites the stored rows")
    need("on ? 3.0f : 0.0f" in wnd, "the record's alpha is 3 while on and 0 when off")
    need("if (m.slot && fs) window_emission(S, p, m, gh);" in scene and scene.index("if (m.slot && fs) emission_note(S, s, *fs, m, gh, g, p.key);") < scene.index("if (m.slot && fs) window_emission(S, p, m, gh);"), "after emission_note, in the same place")
    need("vkCmdUpdateBuffer(cmd, S.materials, static_cast<uint64_t>(kMaterials + r.first) * 16, 16, r.second.data());" in scene, "the records are written whole into the emission block")
    need("window_report(S)" in scene, "the status line")
    pd = function(emitters, "void pane_draw(")
    need("t_window.flat = std::max(t_window.flat, pd.pane_flat)" in pd and "t_window.glass++" in pd and "if (!make_lights) continue;" in pd, "the emitters keep this draw's window state (the most planar pane, a lantern's glass), with or without the lights")
    ws = function(emitters, "WindowState window_state(")
    need("w.program != program || w.windows + w.glass + w.panes == 0 || w.family" in ws and "window_emission_ok(w.flat, w.peak)" in ws and "S.windows" not in emitters, "window_state is the draw just made: a surface light in it, no glow family's, judged by its most planar pane and its folded colour, not by the program's worst shape")
    need("t_window = {};" in function(emitters, "void draw("), "the draw's state starts again at every draw")
    need("family.push_back(prog->second)" in function(scene, "void window_report(") and "withheld_summary()" in function(scene, "void window_report("), "the status lines: the family's nonzero records by program, the windows' flagged by program, the withheld with their numbers")
    # 5b. the family's records are what #727 wrote while the glow is on: a draw that says off does not zero within 120 frames of a draw that said on
    need("S.emission_on[slot] = frame, S.emission_program[slot] = program;" in note and "texture_frame_no() - on->second < 120" in off, "an off draw is not believed within 120 frames of an on draw of the slot's owner")
    need("was->second = {{0.0f, 0.0f, 0.0f}, 0};" in off, "a zeroed record is not held back by the 8 frames")
    # 6. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for word in ("Emission and openings", "alpha 3", "withheld", "glasspass=", "glassprog=", "RX_VK_RT_GLASSPASS", "mask 0", "enclosed side", "undecided", "vk: rt glass:", "glasspick=", "probe pixel sees"):
        need(word in doc, "docs/ray-tracing.md: " + word)

    glass_cpp = (VK / "vk_rt_glass.cpp").read_text(encoding="utf-8")
    need("if (glass::collecting()) glass::note_placed({n.program, GeoHash{}(n.g)" in scene and "uint64_t scene_geometry_hash(const NvnState& s, const DrawArgs& d) {" in scene, "the scene tells the glass module what it places while the census or the trial is on, and gives the emitters its geometry hash")
    need("glass::is_window_geometry(gh)" in emitters and "const uint64_t gh = scene_geometry_hash(s, d);" in emitters, "the pick is matched with the scene's geometry key")
    need("S.casters.count(g.geometry)" in glass_cpp and "S.live.panes == 2 && S.trial_set.count(geometry)" in glass_cpp, "camera-only is no caster copy over the window; the trial's set is its geometries")
    need("SceneDrawFacts scene_last_draw(uint64_t program) {" in scene and "uint8_t scene_instance_class(uint64_t geometry) {" in scene and "S.late_geos.insert(gh);" in scene and "t_facts.solid = solid, t_facts.late = late;" in scene, "the scene keeps what its intake did with the last draw and tells a geometry's instance class")
    need("scene_instance_class(gh) != 1" in emitters and "glass_mode >= 3" in emitters, "glasspanes=3: a lit draw whose geometry has no ordinary instance")
    path_cpp = (VK / "vk_rt_path.cpp").read_text(encoding="utf-8")
    need("glass::pick_draw(pick_geo, pick_prog)" in path_cpp and "scene intake: geometry" in path_cpp and "e.facts = scene_last_draw(key)" in path_cpp, "the pixel history says what the intake did with each draw, and glassdraw= picks the glass")
    need("glasscensus=" in doc and "glasspanes=2" in doc and "scene_geometry_hash" in doc, "docs/ray-tracing.md: the census, the trial and the hash")

if __name__ == "__main__":
    main()
