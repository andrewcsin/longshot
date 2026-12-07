"""The textures keep up with a map load (the map-change proposal 03's steps 4 to 6; gpu/vk/vk_texture.cpp texture_frame).

The eviction pass ran at every 10th present only: an arrival at 1-2 fps had its passes 5-10 s apart while the new area's
textures came in over the old one's, and under 8 GB allowed the squeeze took a quarter of the excess a pass. Now, while
the game loads, the pass runs at every present (the loading screen's frames are light) and in the 10 s after at every
third (load_memory.h load_pass_due, which tests/load_memory_test.cpp drives), and in that window the 90% rule and the
compaction hold's lines take the whole excess (vram_compact.h held_budget's `damped`, tests/test_vram_compact.cpp). What
counts its looks stays on the 10th presents: the arbiter's look (its calm is 60 looks of 10 presents), SIEVE's
second-chance decay (run at every present it would clear the visited bits of the whole working set within a load) and the
age clock's marks (one a present clamps each slow present apart).
RX_VK_LOAD_EVICT=0 turns it off.

Where the arrival would press (an integrated GPU, the RAM hold, VRAM near the driver's line, or the run's last arrival
evicted for the budget), the pass also lets go, in the loading screen, of the textures the load left behind (unused since
it began and made before it; none the GPU drew) down to a target that leaves the arrival room, at most half the reaper's
cap a present (step 5: load_memory.h Release, which tests/load_memory_test.cpp drives, with a reload of the same map
left alone). Also RX_VK_LOAD_EVICT.

And (step 6) through a load and its arrival no VRAM compaction run begins, unless RAM is short or the count is past the
driver's line, so the room the old area's textures leave in the blocks is what the new area's take; and the idle staging
arenas stay, as tests/test_staging_burst.py runs them. RX_VK_LOAD_KEEP=0 turns that off. This checks the wiring in the
source; no GPU or game.

python -I -B tests/test_load_evict.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def main():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    frame = block(tex, "void texture_frame(uint64_t completed) {")
    # (the load's phase as load_frame saw it this present, on this thread)
    need("vk_texture.cpp", tex, ["load_memory::Phase load_seen;"])
    load = block(tex, "void load_frame(int64_t now_ms) {")
    # (a load past load_memory::kActMaxMs, a loading flag stuck on, has no hand in the memory: load_memory_test.cpp drives acting)
    need("vk_texture.cpp: load_frame()", load, ["    load_active.store(phase.active(), std::memory_order_relaxed);\n"
                                                "    load_seen = load_memory::acting(phase, now_ms);"])
    if frame.index("load_frame(") > frame.index("const bool load_pass ="):
        raise SystemExit("FAIL: texture_frame() decides a load's pass before load_frame() has looked at the flag this present")
    # (the cadence: a pass at the 10th presents, or for a load; the sweep between passes otherwise)
    need("vk_texture.cpp: texture_frame()", frame, [
        'static const bool load_evict = env_on_or("RX_VK_LOAD_EVICT", 1);',
        "const bool load_pass = load_evict && !dead_targets::pass_due(frame_no) && load_memory::load_pass_due(load_seen, frame_no);",
        "const bool load_window = load_evict && load_seen.active();",
        "if (!dead_targets::pass_due(frame_no) && !load_pass) {",
        # (the arbiter looks and the pools are asked at the 10th presents only; a load's pass keeps the last look's level)
        "const mem_account::Ask asked = load_pass ? mem_account::Ask{} : arbiter.look(pressure, used, known ? allowed : 0);",
        "if (!load_pass) pool_pressure = (uint8_t)asked.level;",
        # (undamped in the window: the 90% rule and the hold's two lines)
        "const uint64_t damped_over = policy_rule::squeeze_damped(allowed) && !load_window ? (left / 4) : left;",
        "vram_compact::held_budget(budget, total_bytes, used, reclaim, allowed, pct, active_floor, !load_window);",
        "active_floor, !load_window);",
        # (SIEVE's decay at the 10th presents only, and the age clock's marks)
        "if (!sweep && !evict.empty() && !load_pass) {",
        "if (!by_presents && !load_pass)\n        ages.mark(frame_no,",
        # (a load's pass between the 10th presents keeps the last full pass's budget and its hold's lines, and leaves a pipeline
        # refused to that pass: cut again from the driver's lagging count at every present, the cache slid; without the hold's
        # lines the pass cut to 7/8 of the hold's line)
        "if (!load_pass) full_budget = budget, full_rule_budget = rule_budget, full_evict_to = evict_to, full_hold_to = hold_to;",
        "else budget = std::min(size_budget, full_budget), rule_budget = std::min(size_budget, full_rule_budget), evict_to = full_evict_to,\n"
        "        hold_to = full_hold_to;",
        "if (refusals != refusals_seen && known && !kept_only && !load_pass) {",
        "if (!load_pass) refusals_seen = refusals;",
    ])
    kept_at = frame.index("if (!load_pass) full_budget = budget, full_rule_budget = rule_budget,")
    if frame.index("if (budget < evict_to) evict_to = hold_to = 0;") < kept_at:
        raise SystemExit("FAIL: texture_frame(): a load's pass takes the hold's lines after the check that drops them under the budget")
    saw_at = frame.index("release.saw(load_seen, budget);")
    cuts = [i for i in range(saw_at) if frame.startswith(("budget = std::min(budget,", "rule_budget = std::min(rule_budget,",
                                                          "budget = evict_to = "), i)]
    if not kept_at < saw_at or not cuts or max(cuts) > kept_at:
        raise SystemExit("FAIL: texture_frame(): a rule cuts the budget after a load's pass took the last full pass's")
    if frame.count("!load_window") != 3:
        raise SystemExit("FAIL: texture_frame(): the 90% rule and the hold's two lines are not all undamped in a load's window")
    if frame.count("arbiter.look(") != 1:
        raise SystemExit("FAIL: texture_frame() looks at the arbiter's lines somewhere a load's pass does not skip")
    compact = (ROOT / "gpu/vk/vram_compact.h").read_text(encoding="utf-8")
    held = block(compact, "inline uint64_t held_budget(")
    need("vram_compact.h: held_budget()", held, ["bool damped = true", "damped && allowed < GLOBAL_MIN_GRAPHICS_REQ ? (over / 4) : over;"])
    # (step 6: no compaction run begins in a load's window unless memory is short; one open finishes; the next looks 120 presents on, as a look does)
    step = block(tex, "void compact_step(uint64_t completed) {")
    need("vk_texture.cpp: compact_step()", step, [
        'static const bool load_keep = env_on_or("RX_VK_LOAD_KEEP", 1);',
        "if (load_keep && load_seen.active() && !ram_pressed && pool_pressure < 2) {\n"
        "            compact.next_check = frame_no + 120;\n            return;\n        }"])
    if step.index("load_seen.active()") < step.index("if (!image_compact_active()) {"):
        raise SystemExit("FAIL: compact_step() holds back a compaction run already open in a load, not only a new one")
    if step.index("load_seen.active()") > step.index("image_compact_begin("):
        raise SystemExit("FAIL: compact_step() begins a compaction run before it asks whether a load is under way")
    if tex.index("load_memory::Phase load_seen;") > tex.index("void compact_step(uint64_t completed) {"):
        raise SystemExit("FAIL: vk_texture.cpp declares load_seen after compact_step(), which reads it")
    # (the arenas: by their own memory's pressure, and kept through a load: tests/test_staging_burst.py runs the loop)
    arenas = block(frame, "for (auto it = arenas.begin(); it != arenas.end();) {")
    need("vk_texture.cpp: texture_frame()'s arenas", arenas, [
        'static const bool load_keep = env_on_or("RX_VK_LOAD_KEEP", 1);',
        "const bool loading = load_keep && load_seen.active() && !short_here;",
        "const uint64_t largest = loading ? kArena * 4 : kArena;"])
    need("vk_texture.cpp: staging()", block(tex, "Staging staging("), [
        "a.vram = allocation_in_vram(a.allocation);",
        "a.ram = !a.vram || vram_is_ram;"])
    if frame.index("load_frame(") > frame.index(arenas) or frame.index(arenas) > frame.index("compact_step(completed);"):
        raise SystemExit("FAIL: texture_frame() gives arenas back or steps the compaction before load_frame() has looked at the flag")
    # (step 5: the textures a load left behind go down to its target while it runs. load_memory.h's Release and its rules are
    # driven in tests/load_memory_test.cpp; here, that the pass asks it every present and takes only such textures for it)
    need("vk_texture.cpp: texture_frame()", frame, [
        "static load_memory::Release release;",
        "release.present(load_seen, frame_no, made, dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, ram_pressed,",
        "release.saw(load_seen, budget);\n    const uint64_t load_to = load_evict ? release.target(load_seen, budget) : 0;",
        # (a sweep present runs on for the load's target rather than return at the dead targets' cadence)
        "if (no_evict || (sweep && !load_to && frame_no % dead_every)) return;",
        "const uint64_t load_cap = load_to ? load_memory::per_present(reaper_cap(), reaper_held()) : 0;",
        "const bool load_met = load_memory::release_met(load_to, total_bytes, pending_bytes, load_chosen, load_cap);",
        "if (!sweep && !by_hold && normal_met && load_met) break;",
        "const bool for_load = !load_met && load_memory::left_behind(last, tex->first_seen, release.start_present) &&\n"
        "                              !tex->gpu_written && !tex->released;",
        # (a texture counts as let go for the load only where the pass's own rule would have kept it: the budget's 7/8, the
        # hold's line, the sweep's dead targets; one the rule takes anyway counts for the budget)
        "if (!sweep && !by_hold && normal_met) {\n            if (!for_load) continue;\n            by_load = true;\n        }",
        "if (to == UINT64_MAX || vram_compact::hold_met(total_bytes, hold_live, hold_dead, to)) {\n"
        "                if (!for_load) continue;\n                by_load = true;\n            }",
        "if (sweep && !overwritten && !obsolete) {\n            if (!for_load) continue;\n            by_load = true;\n        }",
        "if (by_load) load_chosen += tex->bytes + tex->pad, load_n++;",
        # (what counts as the arrival's eviction for the budget, and what not: tests/test_target_retention.cpp runs it)
        "release.evicted(load_seen, live_for_budget);",
        # (what an arrival made: its textures, not the render targets every resolution change makes again; the line's room is
        # the one the target used)
        "const uint64_t made = st_made_kind_bytes[2] + st_made_kind_bytes[3];",
        "if (load_to) release_to_seen = load_to, release_room_seen = release.room(budget);",
    ])
    if not frame.index("const bool load_pass =") < frame.index("release.present(") < frame.index(
            "if (!dead_targets::pass_due(frame_no) && !load_pass) {"):
        raise SystemExit("FAIL: texture_frame() steps the load's release somewhere a present can skip, or before the load's pass is known")
    if frame.index("release.saw(") > frame.index("for (auto& [last, tex] : order) {"):
        raise SystemExit("FAIL: texture_frame() chooses textures before it knows the load's target")
    # (the textures a GPU drew and kept stay what they are: the step 5 skips keep_rendered's and the write-back's rules for none)
    if frame.count("for_load") != 4 or frame.count("by_load = true;") != 3:
        raise SystemExit("FAIL: texture_frame(): the load's own choice is used somewhere new (%d uses, %d places it takes a "
                         "texture); check it skips no rule that keeps a texture the GPU drew"
                         % (frame.count("for_load"), frame.count("by_load = true;")))
    need("vk_vma.cpp", (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8"), ["uint64_t reaper_cap() { return reap_cap(); }",
                                                                                 "uint64_t reaper_held() { std::lock_guard lk(reap_mu); return reap_held(); }"])
    switches = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need("switches.def", switches, ["SW(RX_VK_LOAD_EVICT, kill, bool,", "SW(RX_VK_LOAD_KEEP, kill, bool,"])
    print("the eviction's passes in a map load (every present while loading, every third after, undamped), the old area let go "
          "in the loading screen, the arenas and the blocks kept through it: ok")


if __name__ == "__main__":
    main()
