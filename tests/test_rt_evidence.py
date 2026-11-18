"""The opening evidence's table (gpu/vk/rt_emit_evidence.h) fed the hall's stream of draws (tests/test_rt_evidence.cpp): one lookup a draw once seen, at most 48 new geometries a frame, every window-sized
geometry measured though the windows come last, 32 lanes at most, a refused geometry asked again after 900 frames; and that pane_draw asks the table (the hooks are where the design says).

python -I -B tests/test_rt_evidence.py [--cxx g++]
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_evidence.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_evidence.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_evidence.cpp failed:\n%s%s" % (r.stderr, r.stdout))
        print(r.stdout.strip().splitlines()[0])
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    need('#include "rt_emit_evidence.h"' in em and "rt_evidence::Table evidence;" in em and "O.evidence.ask(gh, static_cast<uint32_t>(d.count), now)" in em, "pane_draw asks the table with one lookup before anything is read of the draw")
    need("S.evidence.no_window(ghash)" in em and "S.evidence.lane(ghash, frame)" in em and "S.evidence.not_sky(ghash, frame)" in em and "S.islands.clear(), S.evidence.clear();" in em, "the table learns the island search, the lanes, the sky's verdict, and is cleared with the islands")
    need("S.glass_epoch != glass::epoch()" in em, "the island cache follows what is glass")
    need("rt_evidence::decide({pd.surface.area, pd.surface.tris, pd.pane_flat}, !by_evidence, measured_behind, sky_behind)" in em and "rt_evidence::sky_like(behind_now.rgb, S.picture_level)" in em and "rt_evidence::opening_island(" in em and "kGlassPaneAreaMax" not in em.split("void pane_draw(")[1].split("}  // namespace")[0], "pane_draw decides an island by the picture (rt_evidence::decide), not by the pane size caps")
    host = (VK / "vk_rt_path.cpp").read_text(encoding="utf-8")
    need("guides_emission_program(p.key)" in em and "G.guided_t.ask(guided_geom," in em and "t_measure.guide = !card, t_measure.after = card;" in em and "S.guided_slot[guided_lane] = guided_geom;" in em and "e.slot = guided_lane, e.slot_has_record = true, e.slot_estimate = false" in em and "e.withheld = !guided &&" in em,
         "the emission guide's route: the table asks, the lane, the measurement on the guide image, the light's slot is the lane's, a guided program is never withheld")
    need("S.guided_t.skip_for(gs->second, texture_frame_no(), kGuidedZeroSkip)" in em and "guided emission (the program's own term, evaluated by the program, measured on the guide image)" in em and "the emission guide does not evaluate it:" in em, "the guide's zero skip and its census lines (taken, zero, and the reason a program is not guided)")
    need("if (emitters::measure_is_guide())" in host and "src = gi.valid && gi.emission ? gi.emission : VK_NULL_HANDLE;" in host, "the path's measurement hook reads the guide image for a guide draw")
    need("rt_evidence::card_refusal(facts)" in em and "C.lit_blocks_prev.count(s.ubo[0][1].addr)" in em and "L.lit_blocks_now.insert(s.ubo[0][1].addr)" in em and "emit::sprite_of(s, p, u, true)" in em, "the unlit card route: the refusals are the table's, the lit blocks are noted, the program is read once")
    need("after = mine && emitters::measure_is_after();" in host and "b.after == after" in host and "ja[i * 4 + 3] = b.behind ? 3u : b.after ? 5u : 1u;" in host and "(pc.ngroups & 256) != 0" in (VK / "shaders" / "rt_flame_measure.comp").read_text(encoding="utf-8"), "the measurement has a kind of the colour a draw wrote: the batch, the jobs' flag, the shader's sums")
    sc = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    pd = em[em.index("void pane_draw("):]
    need(pd.index("bool card = false;") < pd.index("if (answer == emit::LitAnswer::kNo && glass_mode != 0 && !card)") and "rt_evidence::card_unlit(kind, kind == rt_evidence::SpriteKind::kNoTexture && emit::unlit_of(s, p, u))" in em and "C.card.pending++;" in em and "if (known == 1) return;" in em,
         "the card gate comes before the glass block, a program with no texture is read by unlit_of, a pending read is counted, and an unlit pre-pass draw is not a glass candidate")
    need("emitters::note_not_scene(p," in sc and sc.count("emitters::note_not_scene(") == 2 and "void note_not_scene(const Program& p, const char* why)" in em, "the intake says why a draw never came to the emitters' look (two hook lines)")
    need("kOffscreenBudgetNs = 3000000, kRuleBudgetNs = 8000000" in em and "if (t_off_ns >= kOffscreenBudgetNs) return void(g_off_skipped" in em and "t_rule_off = true, g_rule_hits" in em and "else if (!g_emit_auto.load()) glass_pane = true;" in em, "the rule's budgets: the offscreen look 3 ms, the emitters' look 8 ms a frame, counted")
    need("++S.behind_tiny[bs->second] >= kBehindTinyRun" in em and "S.evidence.skip_for(bs->second, texture_frame_no(), kBehindTinyRetry)" in em, "a candidate whose measurements find no pixel six times in a row is let go and asked again later")
    print("ok")


if __name__ == "__main__":
    main()
