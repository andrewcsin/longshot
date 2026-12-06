# SPDX-License-Identifier: GPL-3.0-or-later
"""Linux dynamic memory pressure (gpu/vk/linux_pressure.h, vk_texture.cpp, vk_memory.cpp, vk_draw.cpp, vk_progcache.cpp).

On a 16 GB Steam Deck OLED, guest shmem (5.6-6.0 GB), renderer anon (~3.9-7.5 GB) and kernel-pinned VMA blocks share one
memory pool while RADV's device-heap budget (~7.5 GB) stays under 50% used, so MemAvailable dipped to 180-440 MB with swap
nearly full and earlyoom killed the process. Checked here without a GPU or game:
- linux_pressure.h parses /proc/meminfo's MemAvailable, SwapFree, SwapTotal and MemTotal and computes the shortfall below
  RX_VK_AVAIL_RESERVE_MB (1536 MB) and RX_VK_COMMIT_RESERVE_MB (2560 MB);
- ram_frame() (vk_texture.cpp, the RAM hold of either OS since the map-change proposal 03's step 2) samples /proc/meminfo
  every 30 presents or half a second, before the eviction's pass and the staging arenas' look; the pass cuts the texture
  budget on integrated GPUs by the hold (ram_pressure.h, whose PressureHold linux_pressure_test.cpp pins), drains
  the target pool (pool_pressure 2), wakes VRAM compaction at its pressed thresholds (compact.pressed), frees idle staging arenas
  on entry and after 5 s idle, reclaims empty capture arena blocks on each pressure sample, and checks malloc_trim every 600 frames;
- imports_give_back() acts once per sample, trims spare capture buffers to 32 MB and unpins idle unmirrored guest-pool imports
  for the shortfall less dead_import_bytes and evicted_import_bytes;
- pipeline_cache_play() on Linux (<= 20 GB RAM or under pressure) drops ready programs' VkShaderModules whose pipelines were
  built in the precompile, or made from the caches by the pass before the title of a start that loads at the game's create
  calls (precompile_at_create), remade from longshot_programs.bin by program_cache_complete_graphics when play builds a new
  pipeline variant, then runs malloc_trim(0).

python -I -B tests/test_linux_pressure.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")

    need("vk_texture.cpp", tex, ['#include "linux_pressure.h"', 'linux_pressure::avail_reserve(setting_number(settings_start().avail_reserve_mb, 1).c_str())'])
    # (the hold's look, ram_frame: every present, a sample when ram_pressure::due says; Linux's from /proc/meminfo, Windows'
    # from GlobalMemoryStatusEx: test_ram_pressure.py checks the hold itself)
    sample = block(tex, "bool ram_sample(ram_pressure::Sample* s)")
    need("vk_texture.cpp: ram_sample()", sample,
         ["if (!linux_pressure::read_meminfo(&avail, &swap, nullptr, &total, &has_swap)) return false;",
          "*s = ram_pressure::from_meminfo(avail, swap, total, has_swap);",
          "s->avail = m.ullAvailPhys, s->total = m.ullTotalPhys;",
          "s->commit_free = commit_room_of(m.ullAvailPageFile, commit_res ? commit_res + ram_pressure::kClearMargin : 0);",
          "s->has_commit = true;"])
    look = block(tex, "void ram_frame(int64_t now_ms)")
    need("vk_texture.cpp: ram_frame()", look,
         ["if (!ram_pressure::due(sampled, frame_no, last_present, now_ms, last_ms)) return;",
          "const uint64_t v = ram_pressure::test_cap_bytes(e);",   # (RX_VK_TEST_RAM_AVAIL_MB, whole MB)
          "if (!kWindows) s.commit_free -= std::min(s.commit_free, s.avail - test_cap);",   # (Linux's swap line as it is)
          "sampled = true, last_present = frame_no, last_ms = now_ms;",   # (a sample due again 30 presents or 500 ms on)
          "const uint64_t held_over = ram_pressed ? over : 0;",
          "ram_shortfall_bytes.store(held_over, std::memory_order_relaxed);",
          "ram_shortfall_seq.fetch_add(1, std::memory_order_release);",
          "if (held_over) memory_capture_arena_pressure();",
          "ram_held = ram_hold.step(total_bytes, s, avail_res, commit_res, ram_pressure::enter_samples(kWindows));",
          "ram_pressed = ram_hold.active;",
          "arenas_flush |= kFlushRam;",
          # (VRAM's arenas once commit is short in the hold, at its entry or later: ram_frame_test.cpp's commit and later cases)
          "const bool commit_short = ram_pressed && kWindows && s.has_commit && commit_res && s.commit_free < commit_res;",
          "if (commit_short && !ram_commit_short) arenas_flush |= kFlushCommit;",
          "if (ram_hold.failed()) {",
          # (the hold's own asks: a pool lets go only what is in system RAM, tests/staging_burst_test.cpp hold_ask)
          "account_ask({mem_account::RAM, over, 1, true, true}, used, allowed)",
          "account_ask({mem_account::VRAM, over, 1, true, true}, used, allowed)"])
    # (the order: the hold's state before the step, the step before the valves hear of a shortfall (on Windows a dip of one
    # look gives nothing back), and the entry's work only as the hold begins)
    order = ["const bool was = ram_hold.active;", "ram_held = ram_hold.step(", "ram_pressed = ram_hold.active;",
             "const uint64_t held_over = ram_pressed ? over : 0;", "ram_shortfall_bytes.store(held_over",
             "if (!ram_pressed || was) return;", "arenas_flush |= kFlushRam;", "account_ask("]
    if all(o in look for o in order) and [look.index(o) for o in order] != sorted(look.index(o) for o in order):
        raise SystemExit("vk_texture.cpp: ram_frame() no longer steps the hold before the valves hear of it, or its entry's "
                         "work runs outside the hold's start: " + " < ".join(order))
    need("vk_texture.cpp: ram_hold_line()", block(tex, "void ram_hold_line(bool cut, uint64_t budget)"),
         ['"Linux: %llu MB available, %llu MB swap free"',
          "textures' budget is not cut on a discrete GPU",
          "vk: memory pressure on %s (reserves %llu / %llu MB)"])
    frame = block(tex, "void texture_frame(uint64_t completed)")
    need("vk_texture.cpp: texture_frame()", frame,
         ["ram_frame(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());",
          "const bool cut = ram_hold_caps();",
          "budget = std::min(budget, ram_held);",
          "rule_budget = std::min(rule_budget, ram_held);",
          "pool_pressure = 2;",
          "compact.pressed = true;",
          "ram_hold_line(cut, budget);",
          # (idle 5 s at Auto while pressed, for the arenas in the memory it is short of: staging_burst_test.cpp's pressure case)
          "const bool held_here = ram_pressed && (it->ram || ram_commit_short);",
          "const int64_t wait_s = held_here && !idle_set && idle_s > 5 ? 5 : idle_s;",
          # (as the hold begins: its memory's, two idle ones kept warm: staging_burst_test.cpp's busy case)
          "(held_short && warm + it->size > kArena * 2))) {",
          "const bool log_malloc = frame_no % 1800 == 0;",
          "const bool check_malloc = log_malloc || (ram_pressed && frame_no % 600 == 0);"])
    if frame.index("ram_frame(") > frame.index("const bool held_here = ram_pressed"):
        raise SystemExit("vk_texture.cpp: the RAM hold's look comes after the staging arenas read it")
    if frame.index("ram_frame(") > frame.index("if (!dead_targets::pass_due(frame_no) && !load_pass) {"):
        raise SystemExit("vk_texture.cpp: the RAM hold looks only in the eviction's pass (every 10th present)")
    if frame.index("budget = std::min(budget, ram_held);") > frame.index("vram_compact::rule_target(total_bytes, size_budget, rule_budget)"):
        raise SystemExit("vk_texture.cpp: the RAM hold's cut comes after rule_target reads rule_budget")

    need("vk_memory.cpp", mem, ['#include "linux_pressure.h"', "void cap_free_trim(uint64_t keep_bytes)", "uint64_t evicted_import_bytes = 0;"])
    need("vk_memory.cpp: memory_capture_arena_pressure()", block(mem, "void memory_capture_arena_pressure()"),
         ["cap_note_arena_given_back(cap_arena_give_back());"])
    imp = block(mem, "void imports_give_back()")
    need("vk_memory.cpp: imports_give_back()", imp,
         ["if (const uint64_t over = ram_pressure_shortfall(&over_seq)) {",
          "if (over_seq != last_over_seq) {",
          "if (ram_pressure_shortfall(&seq) && seq != trimmed_seq) trimmed_seq = seq, cap_free_trim(32ull << 20);",
          "episode_deepest = std::max(episode_deepest, over);",
          "hold_want = linux_pressure::episode_want(linux_pressure::import_want(over, dead_import_bytes + evicted_import_bytes),",
          "episode_deepest = episode_given = 0;",
          "const uint64_t want_bytes = std::max(want, hold_want);",
          "if (for_hold) episode_given += freed - std::min(freed, want);",
          "vk: memory pressure on %s: %d idle imports given back",
          "evicted_import_bytes -= std::min(evicted_import_bytes, p.hi - p.lo);",
          "import_evict(it, grace);",
          "if (freed >= want_bytes) break;"])
    # (the valve's way out, shared with the imports outside every game pool: tests/test_import_dead.py)
    need("vk_memory.cpp: import_evict()", block(mem, "void import_evict(std::map<uint64_t, Pool>::iterator it, bool wait) {"),
         ["evicted_import_bytes += p.hi - p.lo;", "evicted_pools.push_back(imported_take(it));"])
    if imp.index("cap_free_trim(32ull << 20);") > imp.index("if (high <= 0 || ++calls % 16) return;"):
        raise SystemExit("vk_memory.cpp: imports_give_back() trims the capture spares for the RAM hold only where its valve is on")
    if "read_meminfo" in imp:
        raise SystemExit("vk_memory.cpp: imports_give_back() still reads /proc/meminfo under pools_mu")

    play = block(draw, "void pipeline_cache_play()")
    need("vk_draw.cpp: pipeline_cache_play()", play,
         ["#ifdef __linux__",
          "linux_pressure::should_drop_modules(total_bytes, over, setting_choice(s.keep_shader_modules).c_str(),\n"
          "                                                setting_choice(s.drop_shader_modules).c_str())",
          "program_cache_drop_modules()",
          "if (dropped_modules) malloc_trim(0);"])
    if "vkDestroyPipelineCache" in play:
        raise SystemExit("vk_draw.cpp: pipeline_cache_play() destroys pcache, losing start-cache hits for in-play builds")
    pre = block(draw, "void precompile_run(")
    need("vk_draw.cpp: precompile_run()", pre,
         ["wanted_variants.insert(mix(n->prog, n->variant))",
          "if (!p.compute && wanted_variants.count(mix(p.key, p.variant))) program_cache_note_built(p);"])
    # (and the start that loads at the game's create calls: the programs its pass before the title keeps ready, the mesh
    # fallback's, kept their vertex and fragment modules for the session, 269 MB of SPIR-V over 2,291 programs on a Steam
    # Machine. Noted as built where every noted pipeline of the variant came from the caches, none unread and none cold)
    create = block(draw, "void precompile_at_create(")
    need("vk_draw.cpp: precompile_at_create()", create,
         ["if (const VkPipeline pl = pipeline_from_caches(p, *note, &cold)) pass->kept_pipes += pipeline_keep_ready(r.key, pl), built++;",
          "else pass->kept_cold++, left++;",
          "if (!pipe_note_at(in, r.at, note.get())) {\n                        left++;",
          "if (built && !left) program_cache_note_built(p);"])
    if not create.index("pass->kept_cold++, left++;") < create.index("if (built && !left) program_cache_note_built(p);"):
        raise SystemExit("vk_draw.cpp: precompile_at_create() notes a program as built before its noted pipelines are asked for")
    pipe = block(draw, "PipeEntry* graphics_pipeline(")
    need("vk_draw.cpp: graphics_pipeline()", pipe,
         ["if (program_cache_complete_graphics(p)) e->pipeline = build_graphics(p, s, at, topo);",
          "if (!program_cache_complete_graphics(p)) {\n            e->ready.store(true, std::memory_order_release);\n            return remember(e);\n        }",
          "if (!program_cache_complete_graphics(*job->p)) {\n            job->e->ready.store(true, std::memory_order_release);\n            return;\n        }"])
    bg = block(draw, "VkPipeline build_graphics(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo, int part, bool* cold) {")
    need("vk_draw.cpp: build_graphics()", bg, ["program_modules_dropped(p)"])
    qp = block(draw, "bool quick_pipeline(PipeEntry& e,")
    need("vk_draw.cpp: quick_pipeline()", qp, ["program_modules_dropped(p)"])
    need("gpu/vk/switches.def (each switch's row names its setting, whose help is its documentation)", table,
         ['SETTING(RX_VK_AVAIL_RESERVE_MB, "system/memory-settings:avail_reserve_mb")',
          'SETTING(RX_VK_DROP_MODULES, "system/memory-settings:drop_shader_modules")',
          'SETTING(RX_VK_KEEP_MODULES, "system/memory-settings:keep_shader_modules")'])
    progcache = (ROOT / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
    comp_gfx = block(progcache, "bool program_cache_complete_graphics(const Program& prog)")
    tail = comp_gfx[comp_gfx.index("std::lock_guard lk(light_mu);"):]
    if tail.index("it->second.program != &prog") > tail.index("it->second.failed = true;"):
        raise SystemExit("vk_progcache.cpp: program_cache_complete_graphics() marks a failed remake before checking, under light_mu, "
                         "that the modules are still let go")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()

    shader = (ROOT / "gpu/vk/vk_shader.cpp").read_text(encoding="utf-8")
    cache = (ROOT / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
    cache_h = (ROOT / "gpu/vk/vk_progcache.h").read_text(encoding="utf-8")
    header = (ROOT / "gpu/vk/vk_shader.h").read_text(encoding="utf-8")

    structs = "\n".join(block(header, m) + ";" for m in ("struct Stage {", "struct Program {"))

    # (Program holds a mod's curve hook by pointer: vk_shader.h's program_hooks::Curve, declared only)

    structs = "namespace program_hooks { struct Curve; }\n" + structs
    structs += "\n" + block(cache_h, "struct DiskRecord {") + ";"
    functions = "\n".join(block(shader, m) for m in ("uint64_t answers_hash(", "bool answers_fit("))
    functions += "\n" + block(cache, "void idx_put(")
    functions += "\n" + block(cache_h, "struct Reader {") + ";\n"
    functions += cache[cache.index("void put_bytes("):cache.index("void program_cache_save(")]
    functions += block(cache, "void program_cache_save(") + "\n" + block(cache, "bool program_cache_payload(") + "\n"
    functions += block(cache, "void program_cache_read(") + "\n"
    functions += "namespace {\nstd::mutex light_mu;\n}\n"
    functions += block(cache, "namespace module_remake {") + "\n"
    functions += block(cache, "void program_cache_note_built(") + "\n"
    functions += block(cache, "bool program_modules_dropped(") + "\n"
    functions += block(cache, "bool program_cache_complete_graphics(") + "\n"
    functions += block(cache, "size_t program_cache_drop_modules(") + "\n"

    with tempfile.TemporaryDirectory(prefix="linux-pressure-") as tmp:
        folder = Path(tmp).resolve()
        (folder / "cache_types.inc").write_text(structs, encoding="utf-8")
        (folder / "cache_functions.inc").write_text(functions, encoding="utf-8")
        exe = folder / "linux-pressure-test.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        "-I" + str(folder), str(ROOT / "tests/linux_pressure_test.cpp"), "-o", str(exe)],
                       check=True, cwd=folder)
        subprocess.run([str(exe), str(folder)], check=True, timeout=30)


if __name__ == "__main__":
    main()
