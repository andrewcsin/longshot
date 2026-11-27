"""A WriteTexels that waits for no GPU work keeps the game's memory right through the write-back diff (PR 2650's review).

With the render thread a WriteTexels writes the texels into guest memory at once, on the game's thread, and tells the
write-back diff's shadows of it (guest_cpu_wrote, in texture_texels_written) only later, in a render-thread job in order with
the submits. The review asked whether a write-back of a submit made before the WriteTexels, recorded or run on the GPU after
the texels went in, could then write over them. This runs that order through the functions of vk_memory.cpp that tell the
shadows of a write (taken from the source as they are), with the write-back modelled as tests/test_wb_diff_stale_shadow.py
models memory_end_submission (the pages its shadow does not know read from guest memory, then the words that differ from the
shadow written):

- a submit made before the WriteTexels, whose GPU work left the texels' words as they were: its write-back, before the job,
  leaves the CPU's texels (the shadow still knows the old words, and the mirror holds them)
- the same submit's GPU work changed one of those words itself: the GPU's value is written, as on the console, where GPU work
  the game submitted before its CPU write and did not wait for may land after it; a game that waits for that submit's fence
  first sees its write-back done before it writes (here: the write-back, then the texels: the texels stay)
- a submit made after the WriteTexels: its capture takes the texels' pages, which the host's write marked (nvn_gpu_write's
  HOS_WRITTEN, the soft write watch's mark of every CPU write), and tells the shadows (capture_make's shadow_written); its mirror
  holds the texels, and its write-back keeps them, before and after the job
- the same, with the capture off (RX_VK_CAPTURE=0): the collection takes and tells them (shadow_written_collected)
- a page written back before (memory_writeback_ever, a CPU read's rule): a submit between two WriteTexels has the first
  texels in its mirror as its capture took them, and its write-back would put them over the second. Such a texture waits
  as before (write_texels: all GPU work first), and the second texels stay. Without that wait they would not: the case
  runs both orders

And from the sources: the host's write marks what it writes, and the capture tells the shadows of the pages it takes.

python -I -B tests/test_write_texels_coherency.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
static int failures;
static void expect(bool good, const char* what) {
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", what);
    failures += !good;
}
constexpr uint64_t kPageShift = 12;
// (the test's pool: 8 pages of guest memory at kLo, a mirror and a shadow of it, in words)
constexpr uint64_t kLo = 0x10000000, kPages = 8, kWords = kPages * 1024;
struct Pool {
    uint64_t lo = kLo, hi = kLo + kPages * 4096;
    bool shadow = true;
    std::vector<uint64_t> shadow_known = std::vector<uint64_t>(1, 0);
};
std::map<uint64_t, Pool> imported;
uint64_t shadow_bytes = kPages * 4096;
std::vector<uint32_t> guest(kWords), mirror(kWords), shadow(kWords);
std::vector<uint32_t> marked;   // (the soft write watch: the pages the host's writes marked, until a capture takes them)
std::vector<bool> ever(kPages);   // (memory_writeback_ever: the pages a write-back covered)
struct Host {
    static uint64_t gpu_guest(uint64_t gpu) { return gpu >= kLo && gpu < kLo + kPages * 4096 ? gpu : 0; }
    static int gpu_write(uint64_t gpu, const void* src, uint64_t n) {   // (nvn_gpu_write: the copy, then HOS_WRITTEN's mark)
        if (!gpu_guest(gpu) || !gpu_guest(gpu + n - 1)) return 0;
        std::memcpy((uint8_t*)guest.data() + (gpu - kLo), src, n);
        for (uint64_t pg = gpu >> kPageShift; pg <= (gpu + n - 1) >> kPageShift; pg++) marked.push_back((uint32_t)pg);
        return 1;
    }
};
Host the_host;
Host* host = &the_host;
bool wb_diff_on() { return true; }
bool mirror_on() { return true; }
std::mutex shadow_written_mu;
std::vector<uint32_t> shadow_written_pages, shadow_written_collected_list, shadow_written_by_replay;
bool shadow_written_all = false;
std::vector<uint32_t> shadow_forgotten_last;
bool shadow_forgotten_all = false;
int64_t st_wbd_known_game = 0, st_wbd_known_collected = 0, st_wbd_known_replay = 0;
void shadow_written_to(std::vector<uint32_t>& list, const uint32_t* pages, int64_t n);
void guest_cpu_wrote(uint64_t gpu, uint64_t n);
/* HELPERS */
// The write-back of the pool's written run, as memory_end_submission records it (tests/test_wb_diff_stale_shadow.py's model)
void write_back(uint64_t at = 0, uint64_t len = kPages * 4096) {
    Pool& p = imported.begin()->second;
    shadows_forget_written();
    for (uint64_t pg = at >> kPageShift; pg <= (at + len - 1) >> kPageShift; pg++) ever[pg] = true;
    for (uint64_t pg = at >> kPageShift; pg <= (at + len - 1) >> kPageShift; pg++) {
        uint64_t& bits = p.shadow_known[pg >> 6];
        if (bits & (1ull << (pg & 63))) continue;
        bits |= 1ull << (pg & 63);
        std::copy(guest.begin() + pg * 1024, guest.begin() + (pg + 1) * 1024, shadow.begin() + pg * 1024);
    }
    for (uint64_t w = at / 4; w < (at + len) / 4; w++)
        if (mirror[w] != shadow[w]) guest[w] = mirror[w], shadow[w] = mirror[w];
}
// A submit's capture (capture_make, on the game's thread): the marked pages copied and told to the shadows; `collect`: the
// capture off, the collection takes them (memory_collect_written)
std::vector<uint32_t> capture(bool collect = false) {
    std::vector<uint32_t> pages;
    std::swap(pages, marked);
    std::vector<uint32_t> copy;
    for (uint32_t pg : pages) copy.insert(copy.end(), guest.begin() + (pg - (kLo >> 12)) * 1024, guest.begin() + (pg - (kLo >> 12) + 1) * 1024);
    if (!pages.empty()) collect ? shadow_written_collected(pages.data(), (int64_t)pages.size()) : shadow_written(pages.data(), (int64_t)pages.size());
    return copy.empty() ? copy : (copy.insert(copy.begin(), pages.begin(), pages.end()), copy.insert(copy.begin(), (uint32_t)pages.size()), copy);
}
// The submit's mirror sync at its replay: its capture's pages into the mirror
void sync(const std::vector<uint32_t>& c) {
    if (c.empty()) return;
    const uint32_t n = c[0];
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t pg = c[1 + i] - (kLo >> 12);
        std::copy(c.begin() + 1 + n + i * 1024, c.begin() + 1 + n + (i + 1) * 1024, mirror.begin() + pg * 1024);
    }
}
void reset() {
    imported.clear();
    imported.emplace(kLo, Pool{});
    std::fill(guest.begin(), guest.end(), 0u), std::fill(mirror.begin(), mirror.end(), 0u), std::fill(shadow.begin(), shadow.end(), 0u);
    shadow_written_pages.clear(), shadow_written_collected_list.clear(), shadow_written_by_replay.clear(), marked.clear();
    shadow_written_all = false;
    imported.begin()->second.shadow_known[0] = (1ull << kPages) - 1;   // (every page known: the shadow, the mirror and guest memory at 0)
    std::fill(ever.begin(), ever.end(), false);   // (and none written back yet)
}
// The texels: 16 bytes at page 3 word 10, by the host's write, as texture_read_texels writes them on the game's thread
constexpr uint64_t kW = 3 * 1024 + 10;
void texels() {
    const uint32_t v[4] = {11, 12, 13, 14};
    host->gpu_write(kLo + kW * 4, v, sizeof v);
}
bool texels_in(const std::vector<uint32_t>& m) { return m[kW] == 11 && m[kW + 1] == 12 && m[kW + 2] == 13 && m[kW + 3] == 14; }
void job() { guest_cpu_wrote(kLo + 3 * 4096, 4096); }   // (texture_texels_written's report, the render thread's job)
int main() {
    // 1. a submit made before the WriteTexels; its GPU work leaves the words; its write-back runs after the texels, before the job
    reset();
    std::vector<uint32_t> c1 = capture();      // (its capture: before the texels)
    texels();
    sync(c1);
    mirror[kW + 100] = 5;                      // (its GPU work writes elsewhere in the run)
    write_back();
    expect(texels_in(guest) && guest[kW + 100] == 5,
           "a submit before the WriteTexels, its write-back after the texels: the texels stay, its own results go in");
    job();
    std::vector<uint32_t> c2 = capture();      // (the next submit's capture takes the marked page)
    sync(c2);
    write_back();
    expect(texels_in(guest) && texels_in(mirror), "the next submit: its mirror holds the texels, its write-back keeps them");
    // 2. the same submit's GPU work changed one of the texels' words itself
    reset();
    c1 = capture();
    texels();
    sync(c1);
    mirror[kW + 1] = 99;                       // (the earlier GPU work wrote that word)
    write_back();
    expect(guest[kW] == 11 && guest[kW + 1] == 99 && guest[kW + 2] == 13,
           "the earlier submit wrote one word itself, not waited for: that word is the GPU's, the rest the texels (the console's race)");
    //    ... and the game waited for that submit's fence first: its write-back is done before the texels
    reset();
    c1 = capture();
    sync(c1);
    mirror[kW + 1] = 99;
    write_back();
    texels();
    job();
    c2 = capture();
    sync(c2);
    write_back();
    expect(texels_in(guest), "the game waited for the earlier submit first: the texels, whole");
    // 3. a submit made after the WriteTexels, its write-back before the job (the job's report comes after it)
    reset();
    texels();
    c2 = capture();
    sync(c2);
    mirror[kW + 200] = 7;
    write_back();
    expect(texels_in(guest) && guest[kW + 200] == 7, "a submit after the WriteTexels, its write-back before the job: the texels stay");
    job();
    write_back();
    expect(texels_in(guest), "... and after the job");
    // 4. the capture off: the collection takes the pages and tells the shadows
    reset();
    texels();
    c2 = capture(true);
    sync(c2);
    write_back();
    expect(texels_in(guest), "RX_VK_CAPTURE=0: the collection's report, the texels stay");
    // 5. two WriteTexels in turn to the same words, a submit between them that writes the page back: the later texels stay
    const uint32_t later[4] = {21, 22, 23, 24};
    for (int waits = 0; waits < 2; waits++) {
        reset();
        write_back();                          // (the page was written back before: memory_writeback_ever)
        texels();
        job();
        c2 = capture();                        // (the submit between: its capture holds the first texels)
        sync(c2);
        if (waits) write_back();               // (write_texels: a page written back before waits for all GPU work first)
        host->gpu_write(kLo + kW * 4, later, sizeof later);
        if (!waits) write_back();              // (no wait: that submit's write-back after the second texels)
        job();
        std::vector<uint32_t> c3 = capture();
        sync(c3);
        write_back();
        const bool stay = guest[kW] == 21 && guest[kW + 3] == 24;
        expect(waits ? stay : !stay, waits ? "two WriteTexels, the page written back before: with the wait the later texels stay"
                                           : "... without it the submit between puts the first texels over them (why it waits)");
    }
    if (failures) return 1;
    std::puts("PASS: a WriteTexels' texels stay in guest memory through the write-backs before and after its job");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = p.parse_args()
    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from srccut import block
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    native = (a.source / "host/nvn_native.c").read_text(encoding="utf-8")
    # from the sources: the host's write marks what it copies (the soft write watch, which the captures and the collection
    # read), and a capture tells the shadows of the pages it takes
    write = block(native, "int nvn_gpu_write(uint64_t gpu, const void *src, uint64_t n) {")
    if not re.search(r"memcpy\(d, s, k\);\s*HOS_WRITTEN\(d, \(size_t\)k\);", write):
        raise SystemExit("nvn_gpu_write no longer marks what it copies (HOS_WRITTEN): a WriteTexels' pages would reach no "
                         "capture, and its texels no mirror")
    if "shadow_written(pages, n)" not in block(memory, "std::unique_ptr<Capture> capture_make() {"):
        raise SystemExit("capture_make no longer tells the shadows of the pages it takes (shadow_written)")
    helpers = "\n".join(block(memory, m) for m in (
        "void shadow_forget(Pool& p, uint64_t at, uint64_t len) {",
        "void shadows_forget_written() {",
        "void shadow_written_to(std::vector<uint32_t>& list, const uint32_t* pages, int64_t n) {",
        "void shadow_written(const uint32_t* pages, int64_t n) {",
        "void shadow_written_collected(const uint32_t* pages, int64_t n) {",
        "void guest_cpu_wrote(uint64_t gpu, uint64_t n) {"))
    fixture = FIXTURE.replace("/* HELPERS */", helpers)
    with tempfile.TemporaryDirectory(prefix="texels-coherency-") as temp:
        src = Path(temp) / "texels_coherency.cpp"
        exe = Path(temp) / "texels_coherency.exe"   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
        print(r.stdout, end="")
        raise SystemExit(r.returncode)


if __name__ == "__main__":
    main()
