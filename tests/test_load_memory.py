"""The renderer logs memory at each map load: at its start, every 5 s while it runs, at its end, and at its arrival's close.

A report of a PC killed going from Hyrule Field into the Market had no memory figures from the change itself: the renderer's
memory lines come every 600 presents, and a process killed seconds after a change left none. The game's loading flag now
reaches the renderer (MkwVkHost's game_load_state, version 101) and vk_texture.cpp's load_frame logs at a load's edges
(gpu/vk/load_memory.h). load_frame is cut from vk_texture.cpp and run with a fake game's flag and maps, a fake clock and
set figures (tests/load_memory_test.cpp): the lines' text, when they come, the arrival's worst figures, a load cut short by
the next, at most 12 lines while one runs, the host's mem: line after each (MkwVkHost mem_report), and nothing in play. With set import counts, the imports' lines at a load's end
and its arrival's (the map-change proposal 04's B0): what each imported, by thread, and the lookups' waits on a background
import. The source is checked for the wiring: the flag asked once a present from texture_frame, the host's table and the
game side's export; every driver import counted by the thread that asked it (vk_memory.cpp import_pool), the background
importer and the renderer's threads saying which they are, the lookups' waits timed, the import line saying where it ran.
No GPU or game.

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
    need("vk_texture.cpp: load_frame()", load, ["host ? host->game_load_state : nullptr", "if (!get) return;",
                                                 "host ? host->mem_report : nullptr", "if (!report) return;",
                                                 "load_active.store(phase.active(), std::memory_order_relaxed);",
                                                 "memory_import_counts(&imports_now);"])
    need("vk_texture.cpp", tex, ["std::atomic<bool> load_active{false};",
                                 "bool load_memory_active() { return load_active.load(std::memory_order_relaxed); }"])
    # (the imports: each driver import counted, past the hold's check, by the thread that asked; the threads named; the waits)
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    need("vk_memory.cpp: import_pool()", block(mem, "bool import_pool(uint64_t lo, uint64_t hi, Pool& p) {"), [
        "if (import_on_hold(lo, hi)) return false;   // (tried recently and failed: not again until the hold ends)\n"
        "    const ImportTimed timed;"])
    need("vk_memory.cpp: ImportTimed", block(mem, "struct ImportTimed {"), [
        "st_import_n[import_who].fetch_add(1, std::memory_order_relaxed);", "st_import_us[import_who].fetch_add(us, std::memory_order_relaxed);"])
    need("vk_memory.cpp", mem, ["thread_local int import_who = load_memory::Imports::game;"])
    need("vk_memory.cpp: bg_main()", block(mem, "void bg_main() {"), ["import_who = load_memory::Imports::background;"])
    lookup = block(mem, "Pool* pool_lookup(uint64_t guest, uint64_t size) {")
    need("vk_memory.cpp: pool_lookup()", lookup, ["st_bg_wait_n.fetch_add(1, std::memory_order_relaxed);", "st_bg_wait_us.fetch_add(",
                                                  "(%d imports, %.0f ms in all%s%s)", "n, total_ms, also, import_where());"])
    need("vk_memory.cpp: memory_import_counts()", block(mem, "void memory_import_counts(load_memory::Imports* out) {"), [
        "st_import_n[i].load(", "st_import_us[i].load(", "st_bg_wait_n.load(", "st_bg_wait_us.load("])
    need("vk_memory.cpp: memory_thread_renderer()", mem, ["void memory_thread_renderer() { import_who = load_memory::Imports::renderer; }"])
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need("vk_replay.cpp: replay_thread_main()", block(replay, "void replay_thread_main() {"), ["memory_thread_renderer();"])
    need("vk_replay.cpp: the recorder thread's start", block(replay, "const bool rec_thread_hook = (::mkwvk::rec::g_thread_start_hook = [] {"),
         ["memory_thread_renderer();"])
    # (the looks: the OS's figures and the driver's, the system heap asked again at the edges only)
    figures = block(tex, "load_memory::Figures load_figures(bool edge) {")
    need("vk_texture.cpp: load_figures()", figures, ["GlobalMemoryStatusEx(&m)", "linux_pressure::read_meminfo(", "K32GetProcessMemoryInfo(",
                                                     "vram_usage(&f.vram_used, &f.vram_allowed)",
                                                     "if (edge) f.sys_known = system_heap_usage(&f.sys_used, &f.sys_budget);"])
    need("vk_texture.cpp: load_budget_line()", block(tex, "void load_budget_line(const load_memory::Figures& f) {"),
         ["account_sample(block_free);", "mem_account::format(line, sizeof line, mem_account::collect(mem_account::registry())"])
    # (the interface: the member last on MkwVkHost, the host's table pointing at the game's export)
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    need("vk_api.h", api, ["#define MKWVK_API_VERSION 101", "int (*game_load_state)(char *from, char *to, size_t cap);\n",
                           "void (*mem_report)(const char *why);\n} MkwVkHost;"])
    need("host/rx_backend.c", (ROOT / "host/rx_backend.c").read_text(encoding="utf-8"), [".game_load_state = game_load_state,",
                                                                                     ".mem_report = hos_mem_report,"])
    # (the host's line: no lock, the map walk on a thread of its own, said on the way out of memory too)
    glue = (ROOT / "host/mkw_glue.c").read_text(encoding="utf-8")
    need("host/mkw_glue.c: hos_mem_report()", block(glue, "void hos_mem_report(const char *why) {"), [
        "hos_mem_mapped_bytes(&mapped, &peak);", "hos_process_memory(&priv, &ws);", "hos_memory_map_log_async();",
        "InterlockedAdd64(&touch_commits, 0)", "hos_region_bytes()", 'sscanf(line, "MemAvailable: %llu", &kb)', "left = avail + swap;"])
    # (the process's figures from the call itself: host/posix/psapi.h answers it on Linux, a lookup by name found nothing there)
    need("host/mkw_glue.c: hos_process_memory()", block(glue, "void hos_process_memory(uint64_t *private_bytes, uint64_t *working_set) {"), [
        "K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m)", "*private_bytes = m.PrivateUsage;"])
    # (the first-touch commits counted where the handler commits, at once or after the wait at the limit: proposal 02, step 1)
    if block(glue, "static LONG CALLBACK commit_on_touch(EXCEPTION_POINTERS *info) {").count("InterlockedIncrement64(&touch_commits);") != 2:
        raise SystemExit("host/mkw_glue.c: commit_on_touch() no longer counts both of its commits")
    need("host/mkw_glue.c: hos_memory_map_log_async()", block(glue, "void hos_memory_map_log_async(void) {"), [
        'env_on("HOS_MEM_MAP")', "InterlockedCompareExchange(&map_walking, 1, 0) != 0", "CreateThread(NULL, 0, map_walk, NULL, 0, NULL)"])
    need("host/mkw_glue.c: hos_out_of_memory()", block(glue, "void hos_out_of_memory(int wait) {"), ['hos_mem_report("running out of memory");'])
    # (the figures at the first refusal for want of memory of each kind, 03 step 1e: the renderer's on the presenting thread,
    # the host's anywhere)
    need("vk_texture.cpp: memory_figures_line()", block(tex, "void memory_figures_line(const char* why) {"), [
        "load_figures(true)", "load_memory::format_figures(line, sizeof line, f);", "load_budget_line(f);",
        "host->mem_report(why);"])
    need("vk_texture.cpp: texture_frame()", frame, ['if (told == 1) memory_figures_line("a submit refused for want of memory");'])
    need("vk_texture.cpp", tex, ['if (told == 1) memory_figures_line("a pipeline refused for want of memory");'])
    need("vk_memory.cpp: import_refused_figures()", block(mem, "void import_refused_figures() {"), [
        "import_result != VK_ERROR_OUT_OF_HOST_MEMORY && import_result != VK_ERROR_OUT_OF_DEVICE_MEMORY",
        'host->mem_report("an import refused for want of memory");'])
    need("vk_memory.cpp: pool_lookup()", lookup, ["const int64_t refused = ++st_imports_refused;\n                import_refused_figures();"])
    need("vk_memory.cpp: bg_main()", block(mem, "void bg_main() {"), ["if (!ok) import_refused_figures();"])
    need("vk_memory.cpp", mem, ["if (!import_pool(r.lo, r.hi, np)) {\n            import_refused_figures();"])
    need("vk_replay.cpp: wait_timed_out()", block((ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"),
                                                  "void wait_timed_out(uint64_t v, WaitWho who, bool queue) {"),
         ["if (logged[queue]++ >= 8) return;"])
    need("vk_main.cpp: new_refused()", block((ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8"), "void new_refused() {"), [
        'if (!n && host && host->mem_report) host->mem_report("a C++ allocation refused");'])
    # (HOS_MEM_MAP's walk: the heap, with its resident part on Windows, the address regions and the rest)
    need("host/mkw_glue.c: memory_map_log()", block(glue, "static void memory_map_log(void) {"), [
        "int nr = hos_regions(listed, cap);", "if (r == UINT64_MAX) resident_lost = 1;", "in_regions += rh - rl;"])
    need("host/mkw_glue.c: guest_resident()", block(glue, "static uint64_t guest_resident(uint64_t lo, uint64_t hi) {"), [
        '"K32QueryWorkingSetEx"', "resident += (ws[i].attributes & 1) ? 0x1000 : 0;"])
    need("host/hos_mem.c: hos_mem_mapped_bytes()", block((ROOT / "host/hos_mem.c").read_text(encoding="utf-8"),
                                                   "void hos_mem_mapped_bytes(uint64_t *now, uint64_t *peak) {"),
         ["__atomic_load_n(&mapped_bytes, __ATOMIC_RELAXED)", "__atomic_load_n(&mapped_peak, __ATOMIC_RELAXED)"])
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
