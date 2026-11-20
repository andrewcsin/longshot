"""Where the render thread may run on Windows (gpu/vk/rt_pin.h, gpu/vk/vk_replay.cpp rt_place, rt_home_frame): RX_VK_RT_HOME.

Since #838 the render thread on Windows prefers the core the host keeps free of the game's threads (its ideal processor) and
may run on every core of the fastest kind. RX_VK_RT_HOME=1 keeps it to that core with a guard: when, between two presents at
least 20 ms apart, it lost RX_VK_RT_HOME_MS off the CPU outside its own waits AND other threads used its core's logical
processors at least as long (their idle counts), it was held off, and it may move as before for 2 s, doubled for each hold
within a minute at home, 30 s at most. Blocked in the driver or on a lock its core is idle: no hold. strict keeps it there
with no guard. Unset or 0 must give exactly what the base gave, on every CPU, and elsewhere than on Windows nothing changes
whatever the switch says.

The placement: the real rt_pin.h and the real rt_place cut from vk_replay.cpp, with the Windows calls it makes stubbed,
built three ways (as on Windows, as on Windows on a CPU without the guard's clock, and as elsewhere), over made-up CPUs: one
kind with SMT (8 cores, 16 logical processors), SMT off, a hybrid one (6 performance cores with SMT, 8 efficiency cores),
6 and 4 cores, a single core; each with the process on every processor, kept off the first core, and kept off the reserved
core (a launcher's affinity mask: #1776's case). Unset: the base's mask, ideal processor and log lines, exactly, also when
Windows refuses the mask.

The guard: rt_pin::Guard with a fake clock (lost 35 ms with the core busy by others 35 ms: a hold; lost 180 ms with the core
idle, a load's blocking: none; lost 3 ms: none; the core busy while nothing was lost: none; a window over 250 ms: not judged;
small losses in two windows are not summed; stays 2, 4, 8, 16, 30, 30 s for holds 20 s apart at home, back to 2 s after a
minute at home), and through the real bh_shown, rt_home_frame and rt_place with a fake clock, cycle count, waits and the
processors' idle counts: widening and going home are one affinity call each, never one a present; a count that cannot be
read or goes backwards leaves the thread free to move, as unset.

Broken variants that must fail: fact 2 left out (11-20's rule); the stay latched after three holds; the stay not doubled;
no 30 s cap; no reset after a quiet minute; a window over 250 ms judged; unset made 1; the placement pinning outside the
process's affinity; rt_home_frame setting the affinity at every present; others taken from the time alone (no idle counts);
the waits not taken out; bh_shown no longer calling the guard.

python -I -B tests/test_rt_pin.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include "longshot_env.h"
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "rt_pin.h"

using DWORD = unsigned long;
using DWORD_PTR = uintptr_t;
using HANDLE = void*;
using BOOL = int;
using WORD = unsigned short;
using USHORT = unsigned short;
using ULONG = unsigned long;
using ULONG64 = unsigned long long;
struct GROUP_AFFINITY {
    uintptr_t Mask;
    WORD Group;
    WORD Reserved[3];
};

namespace fx {
int aff_calls, ideal_calls, proc_calls, fastest_calls, cycle_calls, idle_calls, wait_sum_calls;
uint64_t aff_mask, g_proc, g_fastest;
long ideal = -1;
bool aff_ok = true, idle_ok = true;
// (the fake clock, the thread's CPU time, its waits, each logical processor's idle time: ns)
int64_t now_ns = 7'000'000'000, cpu_ns = 0, waited_ns = 0, idle_ns[16];
std::string log;
int failures;
void reset() {
    aff_calls = ideal_calls = proc_calls = fastest_calls = cycle_calls = idle_calls = wait_sum_calls = 0;
    aff_mask = 0, ideal = -1, log.clear(), aff_ok = true, idle_ok = true;
}
}   // namespace fx

#define CHECK(ok, ...) do { if (!(ok)) { std::fprintf(stderr, "FAIL line %d: ", __LINE__); std::fprintf(stderr, __VA_ARGS__); \
    std::fprintf(stderr, "\n"); fx::failures++; } } while (0)

static HANDLE GetCurrentThread() { return (HANDLE)1; }
static HANDLE GetCurrentProcess() { return (HANDLE)2; }
static DWORD_PTR SetThreadAffinityMask(HANDLE, DWORD_PTR m) { fx::aff_calls++, fx::aff_mask = m; return fx::aff_ok ? 1 : 0; }
static DWORD SetThreadIdealProcessor(HANDLE, DWORD i) { fx::ideal_calls++, fx::ideal = (long)i; return 0; }
static BOOL GetProcessAffinityMask(HANDLE, DWORD_PTR* p, DWORD_PTR* s) { fx::proc_calls++, *p = *s = fx::g_proc; return 1; }
static BOOL GetThreadGroupAffinity(HANDLE, GROUP_AFFINITY* g) { g->Mask = (uintptr_t)fx::aff_mask, g->Group = 0; return 1; }
static DWORD GetLastError() { return 87; }
// (a 3 GHz TSC: the thread's cycle count, the idle counts and the TSC in its units, as they count on x86)
static BOOL QueryThreadCycleTime(HANDLE, ULONG64* c) { fx::cycle_calls++, *c = (ULONG64)fx::cpu_ns * 3; return 1; }
static BOOL QueryIdleProcessorCycleTimeEx(USHORT group, ULONG* len, ULONG64* out) {
    fx::idle_calls++;
    if (!fx::idle_ok || group != 0 || *len < 16 * sizeof(ULONG64)) return 0;
    for (int i = 0; i < 16; i++) out[i] = (ULONG64)fx::idle_ns[i] * 3;
    *len = 16 * sizeof(ULONG64);
    return 1;
}
static unsigned long long fx_rdtsc() { return (unsigned long long)fx::now_ns * 3; }

static void set_env(const char* k, const char* v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");   // ("" takes it away)
#else
    if (v) setenv(k, v, 1); else unsetenv(k);
#endif
}

namespace mkwvk {
static void logf(const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    fx::log += b, fx::log += "\n";
}
static uint64_t fastest_kind_cpus() { fx::fastest_calls++; return fx::g_fastest; }
static int64_t fps_clock() { return fx::now_ns; }
static void fps_rt_wait_sum() { fx::wait_sum_calls++; }
static int64_t fps_rt_waited() { return fx::waited_ns; }
struct {
    std::atomic<int64_t> lag_ns{0}, lag_max{0};
} bh_st;
@BH@
@CUT@
}   // namespace mkwvk

using namespace mkwvk::rt_pin;
using Act = Guard::Act;

// (the base 87c0d7b4's replay_thread_main: the mask, the ideal processor and the lines it gave)
static Placement base_place(uint64_t m, bool windows, uint64_t fastest, uint64_t proc) {
    uint64_t use = m;
    if (windows) use |= fastest & proc;
    return {use, windows && use != m ? (int)(63 - __builtin_clzll(m)) : -1, use, false};
}
static std::string base_log(uint64_t m, uint64_t use, bool set = true) {
    char b[1024];
    if (!set) {
        std::snprintf(b, sizeof b, "vk: the replay thread was NOT kept to logical processors %#llx (error %lu): it runs where the "
                      "process may, beside the game's threads\n", (unsigned long long)use, 87ul);
        return b;
    }
    int n = std::snprintf(b, sizeof b, "vk: the replay thread runs on logical processors %#llx, kept from the game's threads%s\n",
                          (unsigned long long)m, use != m ? " (its ideal processor there; free to go to the other fastest cores when "
                          "another program takes it)" : "");
    if (use != m) std::snprintf(b + n, sizeof b - n, "vk: the replay thread may run on logical processors %#llx\n", (unsigned long long)use);
    return b;
}

struct Cpu {
    const char* name;
    std::vector<uint64_t> cores;   // (each core's logical processors)
    std::vector<int> cls;          // (each core's EfficiencyClass)
};
static Cpu uniform(const char* name, int cores, int smt) {
    Cpu c{name, {}, {}};
    for (int i = 0; i < cores; i++) c.cores.push_back(((1ull << smt) - 1) << (i * smt)), c.cls.push_back(0);
    return c;
}
// (hos_reserved_cpus' core: the last of the fastest kind; fastest_kind_cpus: that kind's logical processors)
static uint64_t reserved_of(const Cpu& c) {
    int best = -1;
    uint64_t last = 0;
    for (size_t i = 0; i < c.cores.size(); i++)
        if (c.cls[i] > best) best = c.cls[i], last = c.cores[i];
        else if (c.cls[i] == best && c.cores[i] > last) last = c.cores[i];
    return last;
}
static uint64_t fastest_of(const Cpu& c) {
    int best = -1;
    uint64_t m = 0;
    for (size_t i = 0; i < c.cores.size(); i++)
        if (c.cls[i] > best) best = c.cls[i], m = c.cores[i];
        else if (c.cls[i] == best) m |= c.cores[i];
    return m;
}
static uint64_t slower_of(const Cpu& c) {
    uint64_t all = 0;
    for (uint64_t m : c.cores) all |= m;
    return all & ~fastest_of(c);
}

static void guard_rule() {
    // (rt_pin::Guard alone, a fake clock in ns)
    const int64_t ms = 1000000, s = 1000 * ms;
    {
        Guard g;
        int64_t t = 100 * s;
        auto S = [&](double gone, double lost, double others) {
            t += (int64_t)(gone * ms);
            return g.sample(t, (int64_t)(gone * ms), (int64_t)(lost * ms), (int64_t)(others * ms));
        };
        CHECK(S(23, 0.6, 3) == Act::None, "a normal window is not held");
        CHECK(S(200, 180, 5) == Act::None && g.blocked == 1, "lost 180 ms with its core nearly idle (a load's blocking): no hold");
        CHECK(S(23, 3, 20) == Act::None, "lost 3 ms: no hold");
        CHECK(S(23, 0, 40) == Act::None, "its core busy by others while it lost nothing: no hold");
        CHECK(S(400, 350, 400) == Act::None, "a window over 250 ms (no present: a load) is not judged");
        CHECK(S(24, 2.5, 5) == Act::None && S(24, 2.5, 5) == Act::None, "small losses in two windows are not summed");
        CHECK(g.holds == 0 && !g.wide, "nothing counted yet");
        CHECK(S(40, 35, 35) == Act::Widen, "lost 35 ms with others on its core 35 ms: a hold");
        CHECK(g.holds == 1 && g.hold_lost == 35 * ms && g.hold_others == 35 * ms && g.hold_stay == 2 * s, "the hold counted, 2 s");
        const int64_t held = t;
        CHECK(S(40, 35, 70) == Act::None && g.holds == 1, "held again while wide: nothing, not counted");
        CHECK(g.tick(held + 2 * s - 1) == Act::None, "still wide just before 2 s");
        CHECK(g.tick(held + 2 * s) == Act::Home, "home at 2 s");
        t = held + 2 * s;
        CHECK(g.tick(t + 13 * ms) == Act::None, "home: tick does nothing");
        // (holds 20 s apart at home: the stay doubles, 30 s at most)
        const int64_t want[] = {4, 8, 16, 30, 30};
        for (int64_t w : want) {
            t += 20 * s;
            CHECK(S(40, 35, 35) == Act::Widen && g.hold_stay == w * s, "a hold 20 s after going home: %lld s, expected %lld s",
                  (long long)(g.hold_stay / s), (long long)w);
            CHECK(g.tick(g.until - 1) == Act::None, "wide before the stay ends");
            t = g.until;
            CHECK(g.tick(t) == Act::Home, "home after the stay");
        }
        t += 59 * s;
        CHECK(S(40, 35, 35) == Act::Widen && g.hold_stay == 30 * s, "59 s at home: still 30 s");
        t = g.until;
        CHECK(g.tick(t) == Act::Home, "home");
        for (int i = 0; i < 3000; i++) CHECK(S(23, 0.5, 3) == Act::None, "normal windows");
        CHECK(S(40, 35, 35) == Act::Widen && g.hold_stay == 2 * s, "a minute at home with no hold: 2 s again (%lld s)",
              (long long)(g.hold_stay / s));
        CHECK(g.home_ns > 0 && g.wide_ns >= 2 * s + 4 * s + 8 * s + 16 * s + 30 * s + 30 * s + 30 * s, "the time home and wide");
    }
    {
        Guard g;
        g.held_ns = 10 * ms;   // (RX_VK_RT_HOME_MS=10)
        CHECK(g.sample(100 * s, 23 * ms, 9 * ms, 20 * ms) == Act::None, "9 ms lost with 10 ms: not held");
        CHECK(g.sample(101 * s, 23 * ms, 11 * ms, 20 * ms) == Act::Widen, "11 ms lost with 10 ms: held");
    }
    bool known = true;
    CHECK(mode(nullptr) == Mode::Free && mode("") == Mode::Free && mode(" ") == Mode::Free, "unset and empty: free");
    CHECK(mode("0") == Mode::Free && mode("off") == Mode::Free && mode("No") == Mode::Free, "0, off, no: free");
    CHECK(mode("1") == Mode::Home && mode("on") == Mode::Home && mode(" TRUE\t") == Mode::Home, "1, on, true: home");
    CHECK(mode("strict") == Mode::Strict && mode(" Strict ") == Mode::Strict, "strict");
    CHECK(mode("2", &known) == Mode::Free && !known, "2: not understood, free");
    CHECK(mode("auto", &known) == Mode::Free && !known, "auto (the 11-19 branch's): not understood, free");
    CHECK(mode("1", &known) == Mode::Home && known, "known");
    CHECK(held_ms(nullptr) == 4 && held_ms("") == 4 && held_ms("10") == 10 && held_ms(" 7 ") == 7, "RX_VK_RT_HOME_MS");
    CHECK(held_ms("0", &known) == 4 && !known && held_ms("1001", &known) == 4 && !known && held_ms("x", &known) == 4 && !known &&
          held_ms("5ms", &known) == 4 && !known && held_ms("99999999999", &known) == 4 && !known, "RX_VK_RT_HOME_MS out of range");
}

static void placement() {
    std::vector<Cpu> cpus = {uniform("8 cores, SMT", 8, 2), uniform("8 cores, SMT off", 8, 1), uniform("6 cores, SMT", 6, 2),
                             uniform("4 cores, SMT", 4, 2), uniform("a single core, SMT", 1, 2), uniform("a single core", 1, 1)};
    Cpu hybrid{"hybrid: 6 P-cores with SMT, 8 E-cores", {}, {}};
    for (int i = 0; i < 6; i++) hybrid.cores.push_back(3ull << (2 * i)), hybrid.cls.push_back(1);
    for (int i = 0; i < 8; i++) hybrid.cores.push_back(1ull << (12 + i)), hybrid.cls.push_back(0);
    cpus.push_back(hybrid);
    CHECK(reserved_of(cpus[0]) == 0xc000 && reserved_of(hybrid) == 0xc00 && slower_of(hybrid) == 0xff000, "the made-up CPUs");
    const char* envs[] = {nullptr, "0", "1", "strict", "bogus", "on", " STRICT "};
    int runs = 0;
    for (const Cpu& c : cpus) {
        const uint64_t m = reserved_of(c), fastest = fastest_of(c);
        uint64_t all = 0;
        for (uint64_t k : c.cores) all |= k;
        const uint64_t procs[] = {all, all & ~c.cores[0], all & ~m};   // (all; kept off the first core; off the reserved one: #1776)
        for (const uint64_t proc : procs)
            for (const char* e : envs) {
                set_env("RX_VK_RT_HOME", e);
                set_env("RX_VK_RT_HOME_MS", nullptr);
                fx::g_proc = proc, fx::g_fastest = fastest;
                fx::reset();
                mkwvk::rt_home_on = false;
                mkwvk::rt_place(m);
                runs++;
                const Mode md = mode(e);
#ifdef RT_FIXTURE_WIN32
                const bool windows = true;
#else
                const bool windows = false;
#endif
                const Placement was = base_place(m, windows, fastest, proc);
                const bool inside = proc && !(m & ~proc);
#ifdef RT_FIXTURE_NO_CLOCK
                const bool home_ok = md == Mode::Strict;   // (no guard's clock: 1 does as unset)
#else
                const bool home_ok = md != Mode::Free;
#endif
                const bool kept = windows && home_ok && inside;
                const Placement want = kept ? Placement{m, 63 - __builtin_clzll(m), was.wide, false} : was;
                const char* en = e ? e : "(unset)";
                CHECK(fx::aff_calls == 1 && fx::aff_mask == want.mask, "%s, process %#llx, RX_VK_RT_HOME=%s: the mask %#llx, expected %#llx",
                      c.name, (unsigned long long)proc, en, (unsigned long long)fx::aff_mask, (unsigned long long)want.mask);
                CHECK(fx::ideal_calls == (want.ideal >= 0) && (want.ideal < 0 || fx::ideal == want.ideal),
                      "%s, process %#llx, RX_VK_RT_HOME=%s: the ideal processor %ld (%d calls), expected %d", c.name,
                      (unsigned long long)proc, en, fx::ideal, fx::ideal_calls, want.ideal);
                CHECK(!(fx::aff_mask & slower_of(c)), "%s, RX_VK_RT_HOME=%s: a slower core in the mask", c.name, en);
                CHECK(!(fx::aff_mask & ~(m | proc)), "%s, RX_VK_RT_HOME=%s: a processor outside the process and the core", c.name, en);
                CHECK(fx::proc_calls == (windows ? 1 : 0) && fx::fastest_calls == (windows ? 1 : 0),
                      "%s: the process's affinity and the fastest cores read as the base read them", c.name);
                const bool guard = kept && md == Mode::Home && was.wide != m;
#ifdef RT_FIXTURE_NO_CLOCK
                CHECK(!mkwvk::rt_home_on, "no clock: no guard");
#else
                CHECK(mkwvk::rt_home_on == guard && fx::wait_sum_calls == (guard ? 1 : 0),
                      "%s, process %#llx, RX_VK_RT_HOME=%s: the guard %s", c.name, (unsigned long long)proc, en,
                      mkwvk::rt_home_on ? "on" : "off");
                if (guard) CHECK(mkwvk::rt_home.home == m && mkwvk::rt_home.wide == was.wide, "%s: the guard's masks", c.name);
#endif
                const std::string lines = base_log(m, want.mask);
                if (!e) CHECK(fx::log == base_log(m, was.mask), "%s, unset: the base's lines exactly, got:\n%s", c.name, fx::log.c_str());
                else {
                    CHECK(fx::log.compare(0, lines.size(), lines) == 0, "%s, RX_VK_RT_HOME=%s: the two lines first", c.name, en);
                    if (windows) CHECK(fx::log.find("vk: RX_VK_RT_HOME=") != std::string::npos, "%s, %s: the switch logged", c.name, en);
                    else CHECK(fx::log.find("does nothing elsewhere") != std::string::npos, "%s, %s: elsewhere logged", c.name, en);
                    if (windows && home_ok && !inside)
                        CHECK(fx::log.find("not all inside the process's affinity") != std::string::npos, "%s: #1776's case said", c.name);
                    if (windows && !strcmp(e, "bogus")) CHECK(fx::log.find("not understood") != std::string::npos, "bogus said");
                }
                // (Windows refuses the mask: unset says what the base said, and 1 arms nothing)
                fx::reset(), fx::aff_ok = false;
                mkwvk::rt_home_on = false;
                mkwvk::rt_place(m);
                if (!e) CHECK(fx::log == base_log(m, was.mask, false), "%s, unset, refused: the base's line exactly, got:\n%s", c.name,
                              fx::log.c_str());
                CHECK(!mkwvk::rt_home_on && fx::ideal_calls == 0, "%s, %s, refused: no guard, no ideal processor", c.name, en);
            }
    }
    set_env("RX_VK_RT_HOME", nullptr);
#if defined(RT_FIXTURE_WIN32) && !defined(RT_FIXTURE_NO_CLOCK)
    set_env("RX_VK_RT_HOME", "1");
    set_env("RX_VK_RT_HOME_MS", "12");
    fx::g_proc = 0xffff, fx::g_fastest = 0xffff;
    fx::reset(), mkwvk::rt_place(0xc000);
    CHECK(mkwvk::rt_home_on && mkwvk::rt_home.guard.held_ns == 12000000, "RX_VK_RT_HOME_MS=12 reaches the guard");
    set_env("RX_VK_RT_HOME_MS", nullptr), set_env("RX_VK_RT_HOME", nullptr);
#endif
    std::printf("placement: %zu CPUs, 3 process masks, %zu values, %d runs\n", cpus.size(), sizeof envs / sizeof envs[0], runs);
}

#if defined(RT_FIXTURE_WIN32) && !defined(RT_FIXTURE_NO_CLOCK)
// (time goes by gone_ms: the render thread on the CPU cpu_ms (on logical processor 15) and in its own waits wait_ms, other
// threads on its core others_ms (on 14 first, then 15); then a present, through the real bh_shown)
static void frame(double gone_ms, double cpu_ms, double wait_ms, double others_ms) {
    const int64_t gone = (int64_t)(gone_ms * 1e6), cpu = (int64_t)(cpu_ms * 1e6), oth = (int64_t)(others_ms * 1e6);
    const int64_t o14 = oth < gone ? oth : gone, o15 = oth - o14;
    fx::now_ns += gone, fx::cpu_ns += cpu, fx::waited_ns += (int64_t)(wait_ms * 1e6);
    for (int i = 0; i < 14; i++) fx::idle_ns[i] += gone / 2;
    fx::idle_ns[14] += gone - o14;
    fx::idle_ns[15] += gone - cpu - o15 > 0 ? gone - cpu - o15 : 0;
    mkwvk::bh_shown(std::chrono::steady_clock::now());
}
static void frames_for(double seconds) {   // (normal frames: 11.5 ms, 9 on the CPU, 2.2 in its waits, others 1.5 on its core)
    const int64_t until = fx::now_ns + (int64_t)(seconds * 1e9);
    while (fx::now_ns < until) frame(11.5, 9.0, 2.2, 1.5);
}
static void arm() {
    set_env("RX_VK_RT_HOME", "1");
    fx::g_proc = 0xffff, fx::g_fastest = 0xffff;
    fx::reset();
    mkwvk::rt_home = mkwvk::RtHome{};
    mkwvk::rt_home_on = false;
    mkwvk::rt_place(0xc000);
    set_env("RX_VK_RT_HOME", nullptr);
}
static void guard_wired() {
    // (the 8-core CPU with SMT, RX_VK_RT_HOME=1: through rt_place, bh_shown and rt_home_frame)
    arm();
    CHECK(mkwvk::rt_home_on && fx::aff_mask == 0xc000 && fx::ideal == 15, "kept home, ideal 15");
    frame(45, 8, 2, 70);   // (held in the first second: the TSC's rate is not known yet, nothing judged)
    CHECK(fx::aff_calls == 1 && fx::idle_calls == 0, "nothing judged or read before the TSC's rate");
    frames_for(1.2);
    CHECK(mkwvk::rt_home.ns_per_tsc > 0.333 && mkwvk::rt_home.ns_per_tsc < 0.334, "the TSC's rate: %f", mkwvk::rt_home.ns_per_tsc);
    fx::reset();
    frames_for(30);
    const int reads = fx::idle_calls;
    CHECK(reads > 1000 && reads < 1400, "the idle counts read about every 20 ms, not every present: %d in 30 s", reads);
    frame(200, 20, 0, 5);      // (a load's blocking: lost 180 ms, its core nearly idle)
    frames_for(0.1);
    frame(400, 50, 0, 400);    // (no present for 400 ms: not judged)
    frames_for(0.1);
    frame(40, 8, 30, 40);      // (30 ms in its own wait, others on its core meanwhile)
    frames_for(0.1);
    frame(23, 18, 2, 23);      // (others on its core, nothing lost)
    frames_for(0.1);
    CHECK(fx::aff_calls == 0, "%d affinity calls over 30 s of normal frames, a load's block, a gap, a wait, a busy core", fx::aff_calls);
    frame(45, 8, 2, 70);       // (held 35 ms: both its core's processors busy with others)
    CHECK(fx::aff_calls == 1 && fx::aff_mask == 0xffff, "held 35 ms: one call, to the wide mask (%d calls)", fx::aff_calls);
    CHECK(fx::log.find("held off its core (hold 1)") != std::string::npos, "the hold logged: %s", fx::log.c_str());
    frames_for(1.9);
    CHECK(fx::aff_calls == 1, "wide for 2 s: no call");
    frames_for(0.2);
    CHECK(fx::aff_calls == 2 && fx::aff_mask == 0xc000, "home after 2 s: one call");
    frames_for(20);
    CHECK(fx::aff_calls == 2, "home: no call");
    frame(45, 8, 2, 40);       // (held 35 ms, one processor taken: a parked sibling)
    CHECK(fx::aff_calls == 3 && fx::log.find("free to move to 0xffff for 4 s") != std::string::npos, "the 2nd hold: 4 s");
    frames_for(3.9);
    CHECK(fx::aff_calls == 3, "wide for 4 s");
    frames_for(0.2);
    CHECK(fx::aff_calls == 4 && fx::aff_mask == 0xc000, "home after 4 s");
    CHECK(fx::log.find("vk: RX_VK_RT_HOME (600 presents): home ") != std::string::npos, "the 600 presents' line");
    // (a count that goes backwards: free to move for the run, said)
    frames_for(1);
    fx::reset();
    fx::idle_ns[15] -= 1000000000;
    frames_for(0.1);
    CHECK(!mkwvk::rt_home_on && fx::aff_calls == 1 && fx::aff_mask == 0xffff && fx::log.find("went backwards") != std::string::npos,
          "a count went backwards: free to move, as unset");
    fx::reset();
    for (int i = 0; i < 10; i++) frame(45, 8, 2, 70);
    CHECK(fx::cycle_calls == 0 && fx::idle_calls == 0 && fx::aff_calls == 0, "off: nothing read, nothing set");
    // (idle counts that cannot be read)
    arm();
    frames_for(1.2);
    fx::reset(), fx::idle_ok = false;
    frames_for(0.1);
    CHECK(!mkwvk::rt_home_on && fx::aff_mask == 0xffff && fx::log.find("could not be read") != std::string::npos,
          "the idle counts not read: free to move, as unset");
    std::printf("guard wired: ok\n");
}
#endif

int main() {
    guard_rule();
    placement();
#if defined(RT_FIXTURE_WIN32) && !defined(RT_FIXTURE_NO_CLOCK)
    guard_wired();
#endif
    if (fx::failures) return 1;
    std::printf("rt_pin: ok\n");
    return 0;
}
'''

ANCHOR_FACT2 = "if (others < lost) {"
ANCHOR_HOME = "if (!wide || now - until < 0) return Act::None;"
ANCHOR_STAY = "stay = stay * 2 < kStayMaxNs ? stay * 2 : kStayMaxNs;"
ANCHOR_QUIET = "if (now - home_since >= kQuietNs) stay = kStayNs;"
ANCHOR_GAP = "if (gone > kWindowNs) return Act::None;"
ANCHOR_UNSET = "if (!v) return Mode::Free;"
ANCHOR_INSIDE = "if (!proc || (reserved & ~proc)) return {wide, wide_ideal, wide, true};"
ANCHOR_ACT = "if (act != rt_pin::Guard::Act::None) {"
ANCHOR_OTHERS = "const int64_t others = (int64_t)((busy - (double)(c - h.c0)) * h.ns_per_tsc);"
ANCHOR_SAMPLE = "act = g.sample(now, gone, gone - cpu - waited, others);"
ANCHOR_BH = "    rt_home_frame();\n}"
BH_START = "void rt_home_frame();   // (longshot, RX_VK_RT_HOME=1's guard"


def need(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def replaced(text, anchor, new, where):
    need(text.count(anchor) == 1, "%s: the anchor %r is not there once" % (where, anchor))
    return text.replace(anchor, new)


def run_fixture(cxx, folder, cut, bh, kind, header=None):
    """Compile and run the fixture in folder, kind: win, win-noclock or other (rt_pin.h: the real one, or header written
    beside the fixture). (ok, output)"""
    folder.mkdir(parents=True, exist_ok=True)
    if header is not None:
        (folder / "rt_pin.h").write_text(header, encoding="utf-8")
    src = folder / "fixture.cpp"
    src.write_text(FIXTURE.replace("@CUT@", cut).replace("@BH@", bh), encoding="utf-8")
    exe = folder / ("fixture_%s.exe" % kind)
    cmd = [cxx, "-std=c++17", "-O1", "-I", str(folder), "-I", str(ROOT / "gpu/vk/compat"), "-I", str(ROOT / "gpu/vk"), str(src),
           "-o", str(exe)]
    if kind.startswith("win"):
        cmd[1:1] = ["-DRT_FIXTURE_WIN32"]
    if kind == "win":
        cmd[1:1] = ["-DRT_HOME_CLOCK"]
    if kind == "win-noclock":
        cmd[1:1] = ["-DRT_FIXTURE_NO_CLOCK"]
    built = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    if built.returncode:
        raise SystemExit("FAIL: the fixture does not build:\n" + built.stdout + built.stderr)
    ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return ran.returncode == 0, ran.stdout + ran.stderr


def check_source():
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need('#include "rt_pin.h"' in replay, "vk_replay.cpp no longer includes rt_pin.h")
    main = block(replay, "void replay_thread_main() {")
    head = main[:main.index("for (;;)")]
    need("rt_place(m)" in head and "host->reserved_cpus()" in head, "replay_thread_main must give the reserved core's mask to rt_place")
    need("SetThreadAffinityMask" not in main and "SetThreadIdealProcessor" not in main,
         "replay_thread_main sets the render thread's processors itself again: rt_place and rt_home_frame are what this check covers")
    # (the render thread's affinity is changed by the render thread alone: rt_place from replay_thread_main, rt_home_frame from
    # bh_shown, which only replay_thread_main's two presents call)
    need(replay.count("rt_place(") == 2 and main.count("rt_place(") == 1, "rt_place is called somewhere else than the render thread's start")
    calls = re.findall(r"(?<!void )\brt_home_frame\(\);", replay)
    bh = block(replay, "void bh_shown(")
    need(len(calls) == 1 and "rt_home_frame();" in bh, "rt_home_frame is called somewhere else than bh_shown")
    need(replay.count("bh_shown(") == 3 and main.count("bh_shown(") == 2,
         "bh_shown (which runs the guard) is called somewhere else than the render thread's two presents")
    need(replay.count("rt_home_off(") == 3, "rt_home_off is called somewhere else than rt_home_frame")
    cut = between(replay, "/// (longshot) RX_VK_RT_HOME=1's guard (rt_pin::Guard)", "void replay_thread_main() {")
    place = block(cut, "void rt_place(uint64_t m) {")
    need(place.count("SetThreadAffinityMask(GetCurrentThread()") == 1 and place.count("SetThreadIdealProcessor(") == 1,
         "rt_place sets the affinity and the ideal processor once each")
    frame = block(cut, "void rt_home_frame() {\n")
    need(frame.count("SetThreadAffinityMask(GetCurrentThread()") == 1 and ANCHOR_ACT in frame
         and frame.index(ANCHOR_ACT) < frame.index("SetThreadAffinityMask"), "rt_home_frame sets the affinity once, after the guard's act")
    fps = (ROOT / "gpu/vk/vk_fps.cpp").read_text(encoding="utf-8")
    need("rt_waited += ns" in block(fps, "FpsRtWait::~FpsRtWait() {"), "FpsRtWait no longer sums the render thread's waits for the guard")
    docs = (ROOT / "docs/dev/reference/threads.md").read_text(encoding="utf-8")
    need("`RX_VK_RT_HOME=1`" in docs, "docs/dev/reference/threads.md does not say RX_VK_RT_HOME=1")
    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need("SW(RX_VK_RT_HOME, attempt," in sw and "SW(RX_VK_RT_HOME_MS, tune," in sw, "switches.def's RX_VK_RT_HOME rows")
    bh_cut = replay[replay.index(BH_START):]
    bh_cut = bh_cut[:bh_cut.index(bh) + len(bh)]
    fix = lambda t: t.replace("_WIN32", "RT_FIXTURE_WIN32").replace("__rdtsc()", "fx_rdtsc()")
    return fix(cut), fix(bh_cut)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    cut, bh = check_source()
    header = (ROOT / "gpu/vk/rt_pin.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for kind in ("win", "win-noclock", "other"):
            ok, out = run_fixture(args.cxx, tmp / ("real_" + kind), cut, bh, kind, header=header)
            need(ok, "the fixture (%s) fails:\n%s" % (kind, out))
            print(out.strip(), "(%s)" % kind)
        # (what, the header's anchor and its replacement, the cut's, bh_shown's)
        broken = [
            ("fact 2 left out (11-20's rule)", (ANCHOR_FACT2, "if (false) {"), None, None),
            ("the stay latched after three holds", (ANCHOR_HOME, "if (!wide || now - until < 0 || holds >= 3) return Act::None;"), None, None),
            ("the stay not doubled", (ANCHOR_STAY, "stay = kStayNs;"), None, None),
            ("no 30 s cap", (ANCHOR_STAY, "stay = stay * 2;"), None, None),
            ("no reset after a quiet minute", (ANCHOR_QUIET, ""), None, None),
            ("a window over 250 ms judged", (ANCHOR_GAP, ""), None, None),
            ("unset made 1", (ANCHOR_UNSET, "if (!v) return Mode::Home;"), None, None),
            ("the placement pinning outside the process's affinity", (ANCHOR_INSIDE, ""), None, None),
            ("rt_home_frame setting the affinity at every present", None, (ANCHOR_ACT, "{"), None),
            ("others from the time alone (no idle counts)", None, (ANCHOR_OTHERS, "const int64_t others = gone;"), None),
            ("the waits not taken out", None, (ANCHOR_SAMPLE, "act = g.sample(now, gone, gone - cpu, others);"), None),
            ("bh_shown no longer calling the guard", None, None, (ANCHOR_BH, "}")),
        ]
        for n, (what, h_edit, c_edit, b_edit) in enumerate(broken):
            h = replaced(header, h_edit[0], h_edit[1], "rt_pin.h") if h_edit else header
            c = replaced(cut, c_edit[0], c_edit[1], "vk_replay.cpp") if c_edit else cut
            b = replaced(bh, b_edit[0], b_edit[1], "vk_replay.cpp bh_shown") if b_edit else bh
            ok, out = run_fixture(args.cxx, tmp / ("broken%d" % n), c, b, "win", header=h)
            need(not ok, "the broken variant (%s) passes: the check would not see it" % what)
            fails = [line for line in out.splitlines() if line.startswith("FAIL")]
            print("broken variant fails as it must: %s (%s)" % (what, fails[0] if fails else out.strip() or "no output"))
    print("test_rt_pin: ok")


if __name__ == "__main__":
    main()
