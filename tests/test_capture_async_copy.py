"""The capture's copy must not block the submitting thread (the jump stutters): the pages a capture copies are queued to
the copy helpers at the submit and the take of the capture waits for them, so the game's thread is not in the copy's
memcpy while it submits. The fixture cuts capture_make and the copy machinery out of the real source, fills a window of
guest memory, and checks what the submit leaves behind: when the config defers (RX_VK_CAPTURE_ASYNC on, the render thread
on, helpers and 128+ pages) the copied/slots lists are empty right after the submit and the take's wait builds them;
otherwise the copy is done on the submitting thread, as before. While the copy is held, the fixture rewrites a scatter
of the pages (the game keeps writing during an async copy: the gap the deferral opens), and every run checks the copied
pages' bytes: the rewritten ones, each byte the submit's or the write's value (the mix of both frames in one page is
the documented late pages' class: checked per byte, not prevented); the others, the guest's exactly. On main (the
synchronous capture_make) the default run fails: the submit ran the copy to completion. The broken variant (the defer
forced off in the generated fixture) must fail on the fix too. From the source: the take waits for the copy before the
late pass runs (it notes the pages it finds late only at the take in the copy's sidx, which the in-flight copy is
reading).

python -I -B tests/test_capture_async_copy.py [--cxx g++]

Still to test: the gap write's mixed pages, when the helper's copy of a page meets the write's (the check above lets
the submit's or the write's value per byte, never a third one; the mix itself is not reproduced on demand);
guarded_copy's failure path (Windows' fault in the copy) is not modeled; the capture buffer is ordinary RAM, not a GPU
buffer.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
    fixed = "std::unique_ptr<Capture> capture_make(bool defer) {" in source

    def fixcut(marker):
        # (the fix's functions, empty on main)
        return block(source, marker) + "\n" if fixed else ""

    kpage = between(source, "constexpr uint64_t kPageShift", ",") + ";\n"   # (the line's other constants are for the uncut code)
    nt = between(source, "#if defined(__x86_64__) || defined(_M_X64)", "\n#ifdef _WIN32") + "\n"   # (capture_async_on with it, on the fix)
    gcopy = between(source, "#ifdef _WIN32\n__declspec(noinline) bool guarded_copy", "\n// ---- a capture") + "\n"
    copypair = between(source, "struct CopyPair {", "\n") + "\n"
    copypart = block(source, "struct CopyPart {") + ";\n"
    capture = block(source, "struct Capture {") + ";\n"
    cpart = block(source, "void copy_part(const CopyPart& w) {") + "\n"
    chelp = block(source, "struct CopyHelpers {") + " copy_helpers;\n"
    chmain = block(source, "void copy_helper_main() {") + "\n"
    nhelp = block(source, "int capture_copy_helpers() {") + "\n"
    csplit = block(source, "void copy_split(CopyPart whole, int64_t n) {") + "\n"
    casync = fixcut("bool copy_split_async(CopyPart whole, int64_t n) {")
    cpages = block(source, "void copy_pages(const uint32_t* pages") + "\n"
    cfinish = fixcut("void capture_copy_finish(Capture& c) {")
    cwait = fixcut("void capture_copy_wait(Capture& c) {")
    cscan = block(source, "int64_t capture_scan(const std::vector<std::pair<uint64_t, uint64_t>>& ranges, uint32_t** pages) {") + "\n"
    cmake = (block(source, "std::unique_ptr<Capture> capture_make(bool defer) {") if fixed
             else block(source, "std::unique_ptr<Capture> capture_make() {")) + "\n"
    if fixed:   # (the late pass notes the pages it finds late only at the take in the copy's sidx, which the in-flight
                # copy is reading: the take waits for the copy before the late pass runs)
        take = block(source, "bool memory_take_capture(uint64_t value, uint64_t completed) {")
        if "capture_copy_wait(*c)" not in take or "capture_late_at_replay(*c)" not in take or \
                take.index("capture_copy_wait(*c)") > take.index("capture_late_at_replay(*c)"):
            raise SystemExit("memory_take_capture: the late pass must run after the take's wait for the async copy "
                             "(it notes the pages it finds in the copy's sidx, which the in-flight copy is reading)")
    fixture = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif
#define CHECKF(c, ...) \
    do { if (!(c)) { char msg[256]; std::snprintf(msg, sizeof msg, __VA_ARGS__); \
        std::fprintf(stderr, "FAIL:%d %s: %s\n", __LINE__, #c, msg); \
        std::fflush(stderr); std::_Exit(1); } } while (0)
typedef size_t SIZE_T;
using VmaAllocation = void*;
struct VkBuffer { uint64_t v = 0; };
const VkBuffer VK_NULL_HANDLE{};
static int GetCurrentThread() { return 0; }
static void SetThreadDescription(int, const wchar_t*) {}
// (a window of guest memory the fixture fills; the write watch reports its pages as written)
static uint8_t* g_guest = nullptr;
static int64_t g_n = 0;
static std::vector<uint32_t> g_pages;
static uint8_t* fix_guest_base() { return g_guest; }
static uint64_t fix_guest_size() { return (uint64_t)g_n * 4096; }
static void fix_free_pages(uint32_t* p) { std::free(p); }
static int64_t fix_collect_written_in(const uint64_t (*ranges)[2], int count, uint32_t** pages) {
    (void)ranges;
    (void)count;
    uint32_t* p = (uint32_t*)std::malloc((size_t)g_n * sizeof(uint32_t));
    if (!p) return 0;
    std::memcpy(p, g_pages.data(), (size_t)g_n * sizeof(uint32_t));
    *pages = p;
    return g_n;
}
struct MkwVkHost {
    uint8_t* (*guest_base)(void);
    uint64_t (*guest_size)(void);
    void (*free_pages)(uint32_t*);
    int64_t (*collect_written_in)(const uint64_t (*ranges)[2], int, uint32_t**);
};
static const MkwVkHost host_obj{fix_guest_base, fix_guest_size, fix_free_pages, fix_collect_written_in};
static const MkwVkHost* host = &host_obj;
static std::atomic<uint64_t> captures_begun{0};
static std::atomic<bool> captures_seen{false};
[[maybe_unused]] static std::atomic<bool> cap_shutting_down{false};   // (set at the process's exit: used only on the fix, where copy_helper_main reads it)
static std::mutex collect_mu, cap_mu, cap_ranges_mu, wb_pages_mu;
static uint64_t captures_made = 0;
static uint64_t cap_ranges_ver = 1;
static std::vector<std::pair<uint64_t, uint64_t>> cap_ranges, tex_cap_ranges, pool_cap_ranges;
@KPAGE@
@NT@
@GCOPY@
@COPYPAIR@
@COPYPART@
@CAPTURE@
static std::vector<std::unique_ptr<Capture>> spare;
struct WbPages {
    bool empty() const { return true; }   // (no write-backs in the fixture: the capture's copy waits for none)
    uint64_t get(uint64_t) const { return 0; }
} wb_pages;
struct RangeWalk {
    explicit RangeWalk(const std::vector<std::pair<uint64_t, uint64_t>>&) {}
    bool in(uint64_t) const { return false; }   // (no texture ranges: no staged pages)
};
bool capture_on() { return true; }
// (the fixture's own reading of the switch, to predict the code's path: a property of the config, not of the code)
bool fixture_async_on() {
    static const int v = getenv("RX_VK_CAPTURE_ASYNC") ? atoi(getenv("RX_VK_CAPTURE_ASYNC")) : 1;
    return v != 0;
}
bool replay_render_thread_on() {
    static const int v = getenv("FIX_RENDER_THREAD") ? atoi(getenv("FIX_RENDER_THREAD")) : 1;
    return v != 0;
}
void refresh_pool_ranges_locked() {}
void early_check_cpu_pages(const uint32_t*, int64_t, bool, uint32_t) {}
void shadow_written(const uint32_t*, int64_t) {}
void vk_timeline_wait(uint64_t) {}
uint64_t vk_timeline_completed() { return 0; }
bool host_cached(VmaAllocation) { return false; }
void flush_mapped(VmaAllocation, uint64_t) {}
bool cap_buf_get(uint64_t need, VkBuffer& buffer, VmaAllocation& alloc, void*& map, uint64_t& size) {
    void* p = std::malloc(need);
    if (!p) return false;
    std::memset(p, 0xEE, need);   // (a page the copy left out stays 0xEE: the contents' check fails)
    buffer = VkBuffer{1};
    alloc = p;
    map = p;
    size = need;
    return true;
}
void cap_buf_free(VkBuffer, VmaAllocation, void* map, uint64_t, bool = false) { std::free(map); }
bool stage_get(Capture&, size_t) { return true; }
void stage_put(Capture&) {}
void logf(const char*, ...) {}
bool cap_exit_hook_register() { return true; }   // (the process's exit's hook: the fixture does not run the process's exit)
@CPART@
@CHELP@
@CHMAIN@
@NHELP@
@CSPLIT@
@CASYNC@
@CPAGES@
@CFINISH@
@CWAIT@
@CSCAN@
@CMAKE@
int main() {
    const char* np = getenv("FIX_PAGES");
    const int64_t n = np ? (int64_t)atoll(np) : 1024;
    CHECKF(n >= 1, "FIX_PAGES is %lld", (long long)n);
    g_n = n;
    g_guest = (uint8_t*)std::malloc((size_t)n * 4096);
    CHECKF(g_guest, "the guest window of %lld pages could not be made", (long long)n);
    for (int64_t i = 0; i < n; i++)
        for (int j = 0; j < 4096; j++) g_guest[i * 4096 + j] = (uint8_t)(i * 7 + j * 13);
    g_pages.resize((size_t)n);
    for (int64_t i = 0; i < n; i++) g_pages[(size_t)i] = (uint32_t)i;
    cap_ranges.push_back({0, (uint64_t)n * 4096});
    const bool deferred = fixture_async_on() && replay_render_thread_on() && capture_copy_helpers() > 0 && n >= 128;
    std::vector<uint32_t> rewritten;   // (the pages the fixture rewrites while the copy is held: the gap write, below)
    @MAKE_CALL@
    CHECKF((bool)c, "capture_make returned nothing");
    if (deferred) {
        CHECKF(c->copied.empty() && c->nbytes == 0,
               "the submit ran the capture's copy to completion on the submitting thread (the jump stutters)");
        @DEFERRED_EXTRA@
        @GAP_WRITE@
        @TAKE@
    } else {
        CHECKF(c->copied.size() == (size_t)n && c->nbytes == (size_t)n * 4096,
               "the synchronous copy did not finish on the submitting thread");
        @SYNC_EXTRA@
    }
    CHECKF(c->copied.size() == (size_t)n, "the copy left %zu of the %lld pages out",
           (size_t)n - c->copied.size(), (long long)n);
    uint8_t* m = (uint8_t*)c->map;
    CHECKF(m, "the capture has no buffer");
    size_t bad = 0;
    for (size_t i = 0; i < c->copied.size(); i++) {
        const uint32_t pg = c->copied[i];
        if (c->slots[i] >= (uint32_t)n) { bad++; continue; }
        const uint8_t* p = m + (size_t)c->slots[i] * 4096;
        const uint8_t* g = g_guest + (size_t)pg * 4096;
        if (std::find(rewritten.begin(), rewritten.end(), pg) != rewritten.end()) {
            // (rewritten while the copy was held: each byte is the submit's or the write's value, never a third one -
            // the mix of both frames in one page is the documented late pages' class, checked per byte, not prevented)
            for (int j = 0; j < 4096; j++)
                if (p[j] != g[j] && p[j] != (uint8_t)(g[j] + 255)) bad++;
        } else if (std::memcmp(p, g, 4096) != 0) bad++;
    }
    CHECKF(bad == 0, "%zu of the captured bytes hold neither the submit's nor the write's value", bad);
    std::free(g_guest);
    std::printf("PASS: %s\n", deferred
                ? "the submit left the capture's copy to the helpers and the take waited for it"
                : "the capture's copy ran synchronously on the submitting thread");
    std::fflush(stdout);
    // (the process's exit hook (cap_exit_note) stops and joins the helpers, which the fixture does not run: _Exit skips
    // copy_helpers' destruction, which would wait for them)
    std::_Exit(0);
}
'''
    fill = {
        "@KPAGE@": kpage, "@NT@": nt, "@GCOPY@": gcopy, "@COPYPAIR@": copypair, "@COPYPART@": copypart,
        "@CAPTURE@": capture, "@CPART@": cpart, "@CHELP@": chelp, "@CHMAIN@": chmain, "@NHELP@": nhelp,
        "@CSPLIT@": csplit, "@CASYNC@": casync, "@CPAGES@": cpages, "@CFINISH@": cfinish, "@CWAIT@": cwait,
        "@CSCAN@": cscan, "@CMAKE@": cmake,
        "@MAKE_CALL@": "auto c = capture_make(true);" if fixed else "auto c = capture_make();",
        "@DEFERRED_EXTRA@": 'CHECKF(c->copy_pending, "the submit left the copy neither pending nor done");' if fixed else "",
        "@SYNC_EXTRA@": 'CHECKF(!c->copy_pending, "the synchronous copy is still pending");' if fixed else "",
        "@TAKE@": "capture_copy_wait(*c);" if fixed else "",
        # (the game keeps writing while the copy is held: the gap the deferral opens - a page the game rewrites in it
        # holds the newer - or the mixed - bytes in the capture; the check above lets the submit's or the write's value
        # per byte, never a third one. The window is the helper pool's: the take waits for the copy)
        "@GAP_WRITE@": '''
        const int nrew = 16;
        for (int64_t r = 0; r < nrew; r++) {
            const uint32_t pg = (uint32_t)(r * (n / nrew));
            rewritten.push_back(pg);
            for (int64_t j = 0; j < 4096; j++) g_guest[(size_t)pg * 4096 + j] = (uint8_t)(pg * 7 + j * 13 + 1);
        }''' if fixed else "",
    }
    for key, value in fill.items():
        fixture = fixture.replace(key, value)
    if leftover := re.findall(r"@\w+@", fixture):
        raise SystemExit("the fixture still has unfilled slots: " + ", ".join(sorted(set(leftover))))
    # (a hermetic env: no HOS_/RX_VK_/FIX_ name from the test's own environment - a FIX_RENDER_THREAD=0 or a FIX_PAGES in
    # it would steer a run's config, its explicit values set per run only - the helpers' number said per run)
    base_env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "RX_VK_", "FIX_"))}
    runs = [
        ("the submit, the default config", {}),
        ("RX_VK_CAPTURE_ASYNC=0", {"RX_VK_CAPTURE_ASYNC": "0"}),
        ("the render thread off", {"FIX_RENDER_THREAD": "0"}),
        ("under 128 pages", {"FIX_PAGES": "100"}),
        ("no helpers", {"RX_VK_CAPTURE_THREADS": "0"}),
    ]
    failures = []
    with tempfile.TemporaryDirectory(prefix="capture-async-copy-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"   # (the source's name ends in .cpp on every platform: a .exe would be a linker
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")   # input to the compiler, the .exe the executable's name only)
        cpp.write_text(fixture, encoding="utf-8")
        # (_CRT_SECURE_NO_WARNINGS: the MSVC CRT's getenv deprecation, as the game's own Windows build passes)
        subprocess.run([a.cxx, "-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), str(cpp), "-o", str(exe)], check=True)
        for name, extra in runs:
            env = {**base_env, "RX_VK_CAPTURE_THREADS": "2", **extra}
            try:
                r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120, env=env)
            except subprocess.TimeoutExpired:
                failures.append("run %s: no result in 120 s (a wait that never ends?)" % name)
                continue
            if r.returncode != 0 or "PASS:" not in r.stdout:
                failures.append("run %s (exit %d):\n%s%s" % (name, r.returncode, r.stdout, r.stderr))
            else:
                print("run %s: ok" % name)
        if fixed:   # (the fix undone: the submit must be caught running the copy to completion)
            needle = "if (defer && capture_async_on() && replay_render_thread_on())"
            if fixture.count(needle) != 1:
                raise SystemExit("the broken variant: the defer condition is not unique in the fixture")
            bcpp = Path(tmp) / "fixture_broken.cpp"
            bexe = Path(tmp) / ("fixture_broken.exe" if os.name == "nt" else "fixture_broken")
            bcpp.write_text(fixture.replace(needle, "if (defer && false && capture_async_on() && replay_render_thread_on())"),
                            encoding="utf-8")
            subprocess.run([a.cxx, "-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                            "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), str(bcpp), "-o", str(bexe)], check=True)
            r = subprocess.run([str(bexe)], capture_output=True, text=True, timeout=120, env={**base_env, "RX_VK_CAPTURE_THREADS": "2"})
            if r.returncode == 0 and "PASS:" in r.stdout:
                failures.append("the broken variant (the defer forced off) passed: the check does not catch the regression")
            else:
                print("run the broken variant (the defer forced off): fails, as it must: ok")
    if failures:
        raise SystemExit("\n".join(failures))
    print("PASS: the capture's copy is deferred to the copy helpers at the submit and the take of the capture waits "
          "for it; the synchronous paths and the broken variant check as they must")


if __name__ == "__main__":
    main()
