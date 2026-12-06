"""The renderer logs memory at each map load: at its start, every 5 s while it runs, at its end, and at its arrival's close.

A report of a PC killed going from Hyrule Field into the Market had no memory figures from the change itself: the renderer's
memory lines come every 600 presents, and a process killed seconds after a change left none. The game's loading flag now
reaches the renderer (MkwVkHost's game_load_state, version 101) and vk_texture.cpp's load_frame logs at a load's edges
(gpu/vk/load_memory.h). load_frame is cut from vk_texture.cpp and run with a fake game's flag and maps, a fake clock and
set figures (tests/load_memory_test.cpp): the lines' text, when they come, the arrival's worst figures, a load cut short by
the next, at most 12 lines while one runs, and nothing in play. The source is checked for the wiring: the flag asked once
a present from texture_frame, the host's table and the game side's export. No GPU or game.

python -I -B tests/test_load_memory.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    need("vk_texture.cpp", tex, ['#include "load_memory.h"'])
    # (once a present, from texture_frame, on the replay thread, with the steady clock's milliseconds)
    frame = block(tex, "void texture_frame(uint64_t completed) {")
    need("vk_texture.cpp: texture_frame()", frame, [
        "load_frame(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());"])
    # (a host without the member: never loading, nothing asked)
    load = block(tex, "void load_frame(int64_t now_ms) {")
    need("vk_texture.cpp: load_frame()", load, ["host ? host->game_load_state : nullptr", "if (!get) return;"])
    # (the looks: the OS's figures and the driver's, the system heap asked again at the edges only)
    figures = block(tex, "load_memory::Figures load_figures(bool edge) {")
    need("vk_texture.cpp: load_figures()", figures, ["GlobalMemoryStatusEx(&m)", "linux_pressure::read_meminfo(", "K32GetProcessMemoryInfo(",
                                                     "vram_usage(&f.vram_used, &f.vram_allowed)",
                                                     "if (edge) f.sys_known = system_heap_usage(&f.sys_used, &f.sys_budget);"])
    need("vk_texture.cpp: load_budget_line()", block(tex, "void load_budget_line(const load_memory::Figures& f) {"),
         ["account_sample(block_free);", "mem_account::format(line, sizeof line, mem_account::collect(mem_account::registry())"])
    # (the interface: the member last on MkwVkHost, the host's table pointing at the game's export)
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    need("vk_api.h", api, ["#define MKWVK_API_VERSION 101", "int (*game_load_state)(char *from, char *to, size_t cap);\n} MkwVkHost;"])
    need("host/rx_backend.c", (ROOT / "host/rx_backend.c").read_text(encoding="utf-8"), [".game_load_state = game_load_state,"])
    need("game/game.h", (ROOT / "game/game.h").read_text(encoding="utf-8"), ["int game_load_state(char *from, char *to, size_t cap);"])
    rust = (ROOT / "game/crates/longshot-game/src/input.rs").read_text(encoding="utf-8")
    need("longshot-game/src/input.rs", rust, [
        'pub unsafe extern "C" fn game_load_state(from: *mut c_char, to: *mut c_char, cap: usize) -> c_int {',
        "let loading = game_loading();", "game_core::state::map", "game_core::state::reserved_map"])
    return load


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    load = check_source()
    with tempfile.TemporaryDirectory(prefix="load-memory-") as tmp:
        (Path(tmp) / "load_frame.inc").write_text(load + "\n", encoding="utf-8")
        exe = Path(tmp) / "load-memory"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", tmp, str(ROOT / "tests/load_memory_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
