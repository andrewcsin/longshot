"""The textures keep up with a map load (the map-change proposal 03's steps 4 and 6; gpu/vk/vk_texture.cpp texture_frame).

The eviction pass ran at every 10th present only: an arrival at 1-2 fps had its passes 5-10 s apart while the new area's
textures came in over the old one's, and under 8 GB allowed the squeeze took a quarter of the excess a pass. Now, while
the game loads, the pass runs at every present (the loading screen's frames are light) and in the 10 s after at every
third (load_memory.h load_pass_due, which tests/load_memory_test.cpp drives), and in that window the 90% rule and the
compaction hold's lines take the whole excess (vram_compact.h held_budget's `damped`, tests/test_vram_compact.cpp). What
counts its looks stays on the 10th presents: the arbiter's look (its calm is 60 looks of 10 presents) and SIEVE's
second-chance decay (run at every present it would clear the visited bits of the whole working set within a load).
RX_VK_LOAD_EVICT=0 turns it off.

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
    need("vk_texture.cpp: load_frame()", load, ["    load_active.store(phase.active(), std::memory_order_relaxed);\n    load_seen = phase;\n"])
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
        # (SIEVE's decay at the 10th presents only)
        "if (!sweep && !evict.empty() && !load_pass) {",
    ])
    if frame.count("!load_window") != 3:
        raise SystemExit("FAIL: texture_frame(): the 90% rule and the hold's two lines are not all undamped in a load's window")
    if frame.count("arbiter.look(") != 1:
        raise SystemExit("FAIL: texture_frame() looks at the arbiter's lines somewhere a load's pass does not skip")
    compact = (ROOT / "gpu/vk/vram_compact.h").read_text(encoding="utf-8")
    held = block(compact, "inline uint64_t held_budget(")
    need("vram_compact.h: held_budget()", held, ["bool damped = true", "damped && allowed < GLOBAL_MIN_GRAPHICS_REQ ? (over / 4) : over;"])
    # (step 6: no compaction run begins in a load's window unless memory is short; one open finishes; the next a rest after)
    step = block(tex, "void compact_step(uint64_t completed) {")
    need("vk_texture.cpp: compact_step()", step, [
        'static const bool load_keep = env_on_or("RX_VK_LOAD_KEEP", 1);',
        "if (load_keep && load_seen.active() && !ram_pressed && pool_pressure < 2) {\n"
        "            compact.next_check = frame_no + vram_compact::rest(compact.pressed);\n            return;\n        }"])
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
    switches = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need("switches.def", switches, ["SW(RX_VK_LOAD_EVICT, kill, bool,", "SW(RX_VK_LOAD_KEEP, kill, bool,"])
    print("the eviction's passes in a map load (every present while loading, every third after, undamped), the arenas and the "
          "blocks kept through it: ok")


if __name__ == "__main__":
    main()
