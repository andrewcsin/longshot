"""The staging arenas a load used a moment ago are kept, so frames that stage in a row do not make one each time.

A staging arena is free for reuse once the GPU finished the submission that read it, which is after the next frame
staged. So frames that stage in a row need two arenas taking turns. Where what is kept between loads (texture_frame's
keep) is one arena, the idle one of the two went at every second present, and the next frame made an arena again (9 to
41 ms of the replay thread on a Steam Deck, where it is system memory the driver clears). Arenas staged into in the last
2 s now stay, up to 256 MB of them, unless VRAM is near what the driver allows (pool_pressure). RX_VK_STAGING_BURST_S=0:
as before. Arenas are 16 MB (#637); one nothing staged into for 30 s (5 s under Linux memory pressure) goes, but two
stay warm.

What each pressure's start lets go, by the arenas' memory: the RAM hold's two warm are idle arenas in the memory it is
short of, not ones a submission still reads or ones in the other memory; and its own ask of the arbiter never lets go an
APU's arenas in its boot carve-out, which give the system no RAM (BeanBot, #3456 L1).

Cuts staging(), texture_frame's give-back loop and the arbiter's staging pool's ask out of gpu/vk/vk_texture.cpp into
tests/staging_burst_test.cpp and runs frames against them on a clock of the fixture's.

python -I -B tests/test_staging_burst.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from area_settings import SETTINGS_CXX   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    arena = "constexpr uint64_t kArena = 16ull << 20;"
    if tex.count(arena) != 1:
        raise SystemExit("vk_texture.cpp's arenas are no longer 16 MB: update this test")
    frame = block(tex, "void texture_frame(")
    loop = block(frame, "for (auto it = arenas.begin(); it != arenas.end();) {")
    for needle in ("const bool idle = it->value <= completed && it->value != rec_value;", "destroy_buffer(it->buffer, it->allocation);",
                   "kept += it->size;",
                   "const bool short_here = load_keep ? (it->vram && pool_pressure) || held_here : pool_pressure != 0;",
                   "const bool recent = burst_s && !short_here && ", "const bool loading = load_keep && load_seen.active() && !short_here;",
                   "(stale && !loading && kept + it->size > kArena * 2)",
                   "(held_short && warm + it->size > kArena * 2)", "if (idle && held_short) warm += it->size;"):
        if needle not in loop:
            raise SystemExit("texture_frame's give-back loop no longer has: " + needle)
    if "st_arena_makes.load()" not in frame:
        raise SystemExit("texture_frame's memory line no longer says how many staging arenas were made")
    if frame.index("completed_value = completed;") > frame.index(loop):
        raise SystemExit("texture_frame gives arenas back before it notes what the GPU completed: update this test's frame()")
    flags = "enum : uint8_t { kFlushAll = 1, kFlushVram = 2, kFlushRam = 4, kFlushCommit = 8 };"
    if tex.count(flags) != 1:
        raise SystemExit("vk_texture.cpp's arenas_flush no longer has its four kinds: update this test")
    actual = flags + "\nuint8_t arenas_flush = 0;\n"
    actual += block(tex, "struct Arena {") + ";\nstd::vector<Arena> arenas;\n" + arena + "\n"
    actual += block(tex, "struct Staging {") + ";\n" + block(tex, "Staging staging(")
    # (the loop and the clock it reads, once a frame with RX_VK_TEX_BTREE_FAST: the fixture's tex_btree_fast_cur_mode)
    clock = frame[frame.index("const int arena_mode = tex_btree_fast_cur_mode();"):frame.index(loop)]
    # (and the flags a pressure's start set, taken right after the look: else every look after would let go again)
    taken = "arenas_flush = 0;"
    if not frame[frame.index(loop) + len(loop):].lstrip().startswith(taken):
        raise SystemExit("texture_frame no longer takes arenas_flush right after its look at the arenas")
    actual += ("\nuint64_t give_back(uint64_t completed, uint64_t keep) {\n    uint64_t kept = 0;\n    " + clock + loop + "\n    "
               + taken + "\n    return kept;\n}\n")
    # (the arbiter's staging pool: what it offers and the flag it sets when asked, as VRAM's pressure or the RAM hold begins)
    pools = block(tex, "const bool account_registered = [] {")
    ask = block(pools[pools.index('add({"staging",'):], "[](const Ask& a) -> uint64_t {", unique=False)
    actual += "\nconst auto staging_ask = " + ask + ";\n"
    actual = actual.replace("std::chrono::steady_clock", "Clock")
    fixture = (ROOT / "tests/staging_burst_test.cpp").read_text(encoding="utf-8").replace("/* ACTUAL */", actual)
    with tempfile.TemporaryDirectory(prefix="staging-burst-") as temp:
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(SETTINGS_CXX + fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-I" + str(a.headers), "-I" + str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_STAGING_") and k != "RX_VK_LOAD_KEEP"}
        for case in ("consecutive", "settles", "cap", "big", "keep256", "pressure", "short", "entry", "system", "load", "loadbig",
                     "loadshort", "busy", "hold_ask"):
            for fast in ("0", "1"):
                subprocess.run([str(exe), case], check=True, timeout=15, env={**env, "FAST": fast})
        for case in ("consecutive", "cap", "big"):   # (the switch back)
            subprocess.run([str(exe), case], check=True, timeout=15, env={**env, "RX_VK_STAGING_BURST_S": "0"})
        for case in ("load", "loadbig", "system"):   # (and the load's keep: RX_VK_LOAD_KEEP=0, each arena's own memory too)
            subprocess.run([str(exe), case], check=True, timeout=15, env={**env, "RX_VK_LOAD_KEEP": "0"})
    print("staging arenas kept through a load's burst, by their own memory's pressure, and through a map load: ok")


if __name__ == "__main__":
    main()
