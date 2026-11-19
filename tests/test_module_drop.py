# SPDX-License-Identifier: GPL-3.0-or-later
"""The shader modules let go after the start-up precompile, on Windows as on Linux (gpu/vk/module_drop.h, commit_room.h,
vk_draw.cpp pipeline_cache_play, vk_texture.cpp, vk_progcache.cpp). Issue 1474.

Linux let the VkShaderModules of ready programs go once the precompile ended (issue 223: ~37,000 of them, 1.5-1.8 GB in the
driver's heap) on a PC with 20 GB of RAM or less or one already short of memory, RX_VK_DROP_MODULES=1 forcing it and
RX_VK_KEEP_MODULES=1 keeping them. On Windows the same switches did nothing: the call sat inside #ifdef __linux__, driven by
/proc/meminfo, and program_cache_note_built, which says which programs' pipelines the precompile built, was Linux's too. Checked
here without a GPU, a game or Windows:
- the rule is one pure function the platform's reader feeds with two numbers, the RAM and how far its free memory is under its
  reserves: compiled and run on the RAM's edge, the shortfall (Windows': how far the commit headroom is under the commit rule's
  reserve), both switches' off words and empty values, and the shader preparation's guards;
- pipeline_cache_play asks that function on both OSes with each OS's reader (the commit headroom and the reserve are the
  textures' own, vk_texture.cpp commit_now), logs its reason, lets the modules go and says what it gave back;
- precompile_run notes the built programs on Windows too, and the drop keeps a compute module that the first dispatch's
  optimized build is still owed (Intel's quick compute builds, Windows: compute_optimize makes it from that module);
- device_policy.h's field for the same rule follows it, and the switch table and the docs say Windows.

python -I -B tests/test_module_drop.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: " + where + " no longer has: " + needle)


def forbid(where, text, needles):
    for needle in needles:
        if needle in text:
            raise SystemExit("FAIL: " + where + " has again: " + needle)


def check_source():
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    cache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    policy = (VK / "device_policy.h").read_text(encoding="utf-8")
    pressure = (VK / "linux_pressure.h").read_text(encoding="utf-8")
    draw_h = (VK / "vk_draw.h").read_text(encoding="utf-8")

    # (the rule's two homes are gone: one function decides, for both OSes)
    forbid("linux_pressure.h", pressure, ["should_drop_modules", "kModuleDropMaxRam"])
    need("device_policy.h", policy, ['#include "module_drop.h"', "p.drop_modules_small_ram = module_drop::by_default(f.windows, f.ram);"])
    forbid("device_policy.h", policy, ["!f.windows && f.ram > 0 && f.ram <= 20 * kGB"])

    # (the site: both OSes, the decision before anything is dropped, the reason logged, the old line kept)
    play = block(draw, "void pipeline_cache_play()")
    need("vk_draw.cpp: pipeline_cache_play()", play,
         ['in.keep_env = getenv("RX_VK_KEEP_MODULES"), in.drop_env = getenv("RX_VK_DROP_MODULES");',
          'in.preparing = env_on("LONGSHOT_PREPARE_ONLY"), in.workers_left = prepare_left_workers();',
          "#if defined(_WIN32)",
          "const CommitNow now = commit_now();",
          "in.ram_bytes = now.ram_bytes, in.shortfall_bytes = now.commit_short;",
          "#elif defined(__linux__)",
          "linux_pressure::read_meminfo(&avail_bytes, &swap_free_bytes, nullptr, &in.ram_bytes, &has_swap)",
          'linux_pressure::avail_reserve(getenv("RX_VK_AVAIL_RESERVE_MB"))',
          'linux_pressure::commit_reserve(getenv("RX_VK_COMMIT_RESERVE_MB"))',
          "const module_drop::Decision decision = module_drop::decide(in);",
          "module_drop::say(",
          'logf("vk: programs: shader modules %s after the precompile: %s",',
          '!decision.drop ? "kept" : dropped_modules ? "let go" : "kept (none to let go)", why);',
          "if (decision.drop) {",
          "dropped_modules = program_cache_drop_modules();",
          'logf("vk: programs: %zu shader modules let go after the precompile (RX_VK_KEEP_MODULES=1 keeps them)",',
          "private_bytes_now()",
          "#if defined(__GLIBC__)",
          "malloc_trim(0);"])
    forbid("vk_draw.cpp: pipeline_cache_play()", play,
           ["#ifdef __linux__", "should_drop_modules", "prepare_left_workers()) {", 'decision.drop ? "let go" : "kept", why'])
    if play.index("module_drop::decide(in)") > play.index("program_cache_drop_modules()"):
        raise SystemExit("FAIL: vk_draw.cpp: pipeline_cache_play() drops before it has decided")
    # (the decision line says what was done: it comes after the drop, so "let go" is not logged where nothing was built to let go)
    if play.index('"vk: programs: shader modules %s after the precompile: %s"') < play.index("program_cache_drop_modules()"):
        raise SystemExit("FAIL: vk_draw.cpp: pipeline_cache_play() logs the decision before it knows what was let go")
    # (glibc's malloc_trim stays glibc's: nothing like it is called on Windows)
    trim = play[play.index("malloc_trim(0);") - 80:play.index("malloc_trim(0);")]
    if "#if defined(__GLIBC__)" not in trim:
        raise SystemExit("FAIL: vk_draw.cpp: pipeline_cache_play() calls malloc_trim outside #if defined(__GLIBC__)")
    forbid("vk_draw.cpp: pipeline_cache_play()", play, ["HeapCompact", "EmptyWorkingSet", "SetProcessWorkingSetSize"])
    need("vk_draw.cpp", draw, ['#include "module_drop.h"'])
    # (Windows' release is opt-in, issue 1474 review 1736: the site tells the rule it is Windows, and nothing else lets them go there)
    need("vk_draw.cpp: pipeline_cache_play()", play, ["in.windows = true;"])
    need("device_policy.h", policy, ["module_drop::by_default(f.windows, f.ram)"])
    need("vk_draw.h", draw_h, ["struct CommitNow {", "CommitNow commit_now();", "uint64_t private_bytes_now();"])

    # (the precompile notes the programs whose pipelines it built on Windows too: without it nothing graphics is ever dropped)
    pre = block(draw, "void precompile_run(")
    need("vk_draw.cpp: precompile_run()", pre,
         ["if (!p.compute && wanted_variants.count(mix(p.key, p.variant))) program_cache_note_built(p);"])
    forbid("vk_draw.cpp: precompile_run()", pre, ["#ifdef __linux__"])

    # (Windows' numbers are the textures' own: the same headroom reader and reserve, and the RAM it already read)
    now = block(tex, "CommitNow commit_now() {")
    need("vk_texture.cpp: commit_now()", now,
         ["#if defined(_WIN32)",
          "now.ram_bytes = system_ram_bytes();",
          "if (commit_headroom(&free_bytes)) now.commit_short = commit_room::short_by(free_bytes, commit_reserve());"])
    need("vk_texture.cpp: private_bytes_now()", block(tex, "uint64_t private_bytes_now() {"),
         ["K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm)", "pm.PrivateUsage"])

    # (a compute program whose optimized build is still owed keeps its module: compute_optimize reads it)
    dropping = block(cache, "size_t program_cache_drop_modules() {")
    need("vk_progcache.cpp: program_cache_drop_modules()", dropping,
         ["if (p->optimize_owed.load(std::memory_order_acquire)) continue;"])
    if dropping.index("optimize_owed") > dropping.index("vkDestroyShaderModule(dev.device, p->stages[0].module, nullptr);"):
        raise SystemExit("FAIL: vk_progcache.cpp: program_cache_drop_modules() asks optimize_owed after it destroyed the module")
    forbid("vk_progcache.cpp", cache, ["until then, and on Windows, nothing here is looked up"])

    # (the switch table and the docs: the three switches are not Linux's any more)
    table = (VK / "switches.def").read_text(encoding="utf-8")
    for name in ("RX_VK_DROP_MODULES", "RX_VK_KEEP_MODULES"):
        row = re.search(r'^SW\(%s, (\w+), (\w+), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\)$' % name, table, re.M)
        unset = row.group(3)
        if unset.startswith("Linux") or "Windows" not in unset:
            raise SystemExit("FAIL: switches.def: the default of %s still reads as Linux's only: %s" % (name, unset))
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    rows = [line for line in docs.splitlines() if line.startswith("| `RX_VK_DROP_MODULES")]
    if len(rows) != 1:
        raise SystemExit("FAIL: docs/development.md: RX_VK_DROP_MODULES has %d rows, one wanted" % len(rows))
    row = rows[0]
    if "RX_VK_AVAIL_RESERVE_MB" in row.split("|")[1] or "Linux only" in row:
        raise SystemExit("FAIL: docs/development.md: the module release's row is still the Linux-only pressure row")
    need("docs/development.md: RX_VK_DROP_MODULES row", row,
         ["`RX_VK_KEEP_MODULES=1`", "Windows", "GlobalMemoryStatusEx", "RX_VK_COMMIT_RESERVE_MB", "20 GB", "malloc_trim",
          "optimized", "module_drop.h"])
    if "RX_VK_AVAIL_RESERVE_MB" not in docs or "Linux only" not in docs.split("`RX_VK_AVAIL_RESERVE_MB=<MB>`")[1].split("|")[1]:
        raise SystemExit("FAIL: docs/development.md: RX_VK_AVAIL_RESERVE_MB's row is gone or is not said to be Linux only")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="module-drop-") as tmp:
        exe = Path(tmp) / "module-drop-test.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        str(ROOT / "tests/module_drop_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
