"""RX_VK_OCC_LIST (gpu/vk/vk_replay.cpp): a stopped queue's samples-passed reports made visible from a list made at the submit,
not by a walk of every op of the work it holds back. No GPU, no game data.

occ_visible_ahead makes "visible" (occ_slot_visible) every samples-passed report of the work a queue stopped at an event wait
holds back: handles[cb] from op p (null: its start) and the command buffers after it. It walked every op of that work, about
one whole submission a frame. With the render thread, the game's thread walks each submission's ops at its submit anyway
(bh_note_waits); it lists the reports there, and occ_visible_ahead goes through the list from (cb, p) instead.

The real code is cut out of vk_replay.cpp (op_next to occ_visible_ahead, bh_note_waits with its wait table, payload,
event_wait_met) and compiled with stand-ins for occ_slot_visible (which records its calls), the log and the stats. Made-up
submissions in the replay's command format (gpu/render/rx_nvn.h: draws, binds, uniform updates of many sizes, resets,
reports of every kind, a samples-passed one with the host's NVN_COUNTER_WRITTEN flag, waits, signals, jumps) over up to six
command buffers, some of them null handles or empty, are stopped at every wait, at random ops (a report itself, the BEGIN, the
END), at each command buffer's start and past the last one:

- the list makes the same occ_slot_visible calls, with the same slots, in the same order, as the walk, and both the calls a
  model of the stream expects; an empty list returns at once; bh_note_waits notes the same waits with the list as without;
- RX_VK_OCC_LIST=check makes the walk's calls whatever the list says, and logs a list that differs once (a report missing,
  a slot wrong, the same reports in another order; a check comparing them as a set must fail), the line saying where
  it first differs (a line saying report 0 always must fail); =0 walks whatever
  the list says; the switch reads unset, empty and 1 as on, the off words as off, check as check, and is logged once;
- the lists' storage is given back and taken again (no allocation once warm), 32 kept at most;
- broken variants, compiled and run here, must fail: the report at the stop op dropped, the list started one past the stop
  point, the list built with each report in the wrong command buffer, a slot listed or read in 32 bits (half the
  slots are past 4 GiB);
- a timing loop over a submission of 20,000 ops (printed; the list must beat the walk).

Then the wiring, in the source: the game's thread lists the reports in bh_note_waits, in storage taken back, only for
submits handed to the render thread; the render thread hands the list to submit_job and gives the storage back after it;
submit_job passes it to occ_visible_ahead (its queue stopped already) and run_submit (which passes it at its stop); a
resumed queue walks nothing again (ahead_upto, never lowered: a queue's state is never made anew, erased, assigned
whole or aliased), so resume_queue passes none.

    python -I -B tests/test_occ_report_list.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
REPLAY = ROOT / "gpu" / "vk" / "vk_replay.cpp"

FIXTURE = r'''
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>
#define _Static_assert static_assert   // (rx_nvn.h is C)
#include "gpu/render/rx_nvn.h"
#include "gpu/vk/compat/longshot_env.h"

#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "FAIL: line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)

// ---- stand-ins for what the cut code reads ----
std::vector<std::string> logged;
void logf(const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    logged.push_back(line);
}
int pool_object;
void* occ_pool = &pool_object;   // (the occlusion queries on)
struct {
    uint64_t walks = 0, walk_ns = 0;
} occ_st;
std::vector<uint64_t> calls;   // (occ_slot_visible's slots, in the order it was called)
void occ_slot_visible(uint64_t addr) { calls.push_back(addr); }
struct {
    int64_t walk_ns = 0;
} bh_st;
int64_t bh_now() { return 0; }

// ---- cut from gpu/vk/vk_replay.cpp ----
%PAYLOAD%
%EVENT%
%AHEAD%
%BH%

// ---- made-up submissions in the replay's command format (rx_nvn.h) ----
struct Report {   // (a samples-passed report: what occ_visible_ahead makes visible)
    int cb;
    size_t off;
    uint64_t addr;
};
struct Submission {
    std::vector<std::vector<uint64_t>> store;      // (each command buffer's ops, in 8-byte words)
    std::vector<uint64_t> handles;                 // (0: a null handle)
    std::vector<std::vector<size_t>> ops, waits;   // (each command buffer's ops' offsets, and its waits')
    std::vector<Report> reports;                   // (in stream order)
    size_t n_ops = 0;
};
struct Writer {
    std::vector<uint8_t> b;
    std::vector<size_t> ops, waits;
    void put(uint32_t op, const void* data, uint32_t bytes) {
        const uint32_t size = 8 + ((bytes + 7) & ~7u);
        const nvn_op_hdr h{op, size};
        const size_t at = b.size();
        ops.push_back(at);
        if (op == NOP_WAIT_EVENT) waits.push_back(at);
        b.resize(at + size, 0);
        std::memcpy(&b[at], &h, sizeof h);
        if (bytes) std::memcpy(&b[at + 8], data, bytes);
    }
};
/// n_cb command buffers of about ops ops each (exact: that many, none null or empty); report_pct of them samples-passed reports
Submission make_submission(std::mt19937_64& rng, int n_cb, int ops, int report_pct, bool exact) {
    Submission s;
    std::uniform_int_distribution<int> pct(0, 99);
    for (int cb = 0; cb < n_cb; cb++) {
        s.handles.push_back(0);
        if (!exact && n_cb > 1 && pct(rng) < 15) {   // (a null handle: skipped)
            s.store.emplace_back();
            s.ops.emplace_back();
            s.waits.emplace_back();
            continue;
        }
        Writer w;
        w.put(NOP_BEGIN, nullptr, 0);
        const int k = exact ? ops : pct(rng) < 10 ? 0 : (int)(rng() % (uint64_t)(2 * ops + 1));
        for (int i = 0; i < k; i++) {
            const int r = pct(rng);
            // (slots repeat: the game reports into one again; half past 4 GiB, so a slot cut to 32 bits is another)
            const uint64_t slot = (rng() & 1 ? 0x80000000ull : 0x1080000000ull) + (rng() % 512) * 16;
            if (r < report_pct) {
                const nvn_p_counter c{NVN_COUNTER_TYPE_SAMPLES_PASSED, slot};
                s.reports.push_back({cb, w.b.size(), slot});
                w.put(NOP_REPORT_COUNTER, &c, sizeof c);
            } else if (r < report_pct + 2) {   // (a clear flag the host wrote at the record: not made visible)
                const nvn_p_counter c{NVN_COUNTER_TYPE_SAMPLES_PASSED | NVN_COUNTER_WRITTEN, slot};
                w.put(NOP_REPORT_COUNTER, &c, sizeof c);
            } else if (r < report_pct + 5) {   // (other counters: a timestamp, a pipeline statistic)
                const nvn_p_counter c{r & 1 ? (uint64_t)NVN_COUNTER_TYPE_TIMESTAMP : (uint64_t)NVN_COUNTER_TYPE_FRAGMENT_SHADER_INVOCATIONS, slot};
                w.put(NOP_REPORT_COUNTER, &c, sizeof c);
            } else if (r < report_pct + 8) {
                const nvn_p_counter c{NVN_COUNTER_TYPE_SAMPLES_PASSED, slot};
                w.put(NOP_RESET_COUNTER, &c, sizeof c);
            } else if (r < report_pct + 10) {
                const nvn_p_wait_event e{0x90000000ull + (rng() % 4) * 4, (uint32_t)(rng() % 2), (uint32_t)(rng() % 8)};
                w.put(NOP_WAIT_EVENT, &e, sizeof e);
            } else if (r < report_pct + 12) {
                const nvn_p_signal e{0x90000000ull + (rng() % 4) * 4, 0, (uint32_t)(rng() % 8)};
                w.put(NOP_SIGNAL_EVENT, &e, sizeof e);
            } else if (r < report_pct + 16) {   // (data of its own after the payload: ops of many sizes)
                uint8_t data[sizeof(nvn_p_update_ub) + 72] = {};
                const uint32_t bytes = 4 * (uint32_t)(rng() % 18);
                const nvn_p_update_ub u{0xa0000000ull, bytes};
                std::memcpy(data, &u, sizeof u);
                w.put(NOP_UPDATE_UB, data, (uint32_t)sizeof u + bytes);
            } else if (r < report_pct + 18) {
                w.put(r & 1 ? NOP_JUMP : NOP_CALL, nullptr, 0);
            } else if (r < report_pct + 45) {
                const nvn_p_bind_buf u{0, (int32_t)(rng() % 14), 0xb0000000ull, 256};
                w.put(NOP_BIND_UBO, &u, sizeof u);
            } else {
                const nvn_p_draw d{4, 0, (int32_t)(rng() % 3000), 0, 1};
                w.put(NOP_DRAW, &d, sizeof d);
            }
        }
        w.put(NOP_END, nullptr, 0);
        s.n_ops += w.ops.size();
        std::vector<uint64_t> words(w.b.size() / 8);
        std::memcpy(words.data(), w.b.data(), w.b.size());
        s.store.push_back(std::move(words));
        s.ops.push_back(w.ops);
        s.waits.push_back(w.waits);
    }
    for (int cb = 0; cb < n_cb; cb++)
        if (!s.store[cb].empty()) s.handles[cb] = (uint64_t)(uintptr_t)s.store[cb].data();
    return s;
}
struct Stop {
    int cb;
    const uint8_t* p;   // (null: the command buffer's start)
    size_t off;
};
std::vector<Stop> stops_of(const Submission& s, std::mt19937_64& rng) {
    std::vector<Stop> v;
    const int n = (int)s.handles.size();
    v.push_back({0, nullptr, 0});   // (submit_job: its queue stopped already, the whole submission)
    for (int cb = 0; cb < n; cb++) {
        v.push_back({cb, nullptr, 0});
        const uint8_t* base = reinterpret_cast<const uint8_t*>(s.handles[cb]);
        if (!base) continue;
        for (size_t w : s.waits[cb]) v.push_back({cb, base + w, w});   // (run_submit's stops: at a wait)
        for (int i = 0; i < 4; i++) {   // (and anywhere: the BEGIN, the END, a report)
            const size_t o = s.ops[cb][rng() % s.ops[cb].size()];
            v.push_back({cb, base + o, o});
        }
    }
    for (const Report& r : s.reports)   // (at a report itself)
        if (rng() % 3 == 0) v.push_back({r.cb, reinterpret_cast<const uint8_t*>(s.handles[r.cb]) + r.off, r.off});
    v.push_back({n, nullptr, 0});   // (past the last: nothing)
    return v;
}
std::vector<uint64_t> expected(const Submission& s, const Stop& st) {
    std::vector<uint64_t> e;
    for (const Report& r : s.reports)
        if (r.cb > st.cb || (r.cb == st.cb && r.off >= st.off)) e.push_back(r.addr);
    return e;
}
struct Noted {
    std::vector<uint64_t> gpu, mode, value, open;
    size_t n = 0;
    bool operator==(const Noted&) const = default;
};
Noted note(const Submission& s, std::vector<uint64_t>* list) {
    bh_waits_n = 0;
    for (BhWait& w : bh_waits) w = BhWait{};
    bh_note_waits(s.handles.data(), (int)s.handles.size(), list);
    Noted r;
    r.n = bh_waits_n;
    for (const BhWait& w : bh_waits) r.gpu.push_back(w.gpu), r.mode.push_back(w.mode), r.value.push_back(w.value), r.open.push_back(w.open);
    return r;
}
size_t mismatch_logs() {
    size_t k = 0;
    for (const std::string& l : logged) k += l.find("RX_VK_OCC_LIST=check: the list differs") != std::string::npos;
    return k;
}

/// The list against the walk on many made-up submissions, at every kind of stop; with RX_VK_OCC_LIST as the run has it
void equivalence() {
    const int mode = occ_list_mode();
    std::mt19937_64 rng(20261205);
    bh_cpu_value[0x90000000ull] = 3;   // (an event the CPU has signalled: a wait on it may be met already)
    size_t stops = 0, nonempty = 0, visited = 0, empty_lists = 0;
    for (int t = 0; t < 400; t++) {
        const Submission s = make_submission(rng, 1 + (int)(rng() % 6), 40, t % 7 == 0 ? 0 : 8, false);
        const int n = (int)s.handles.size();
        std::vector<uint64_t> list;
        const Noted without = note(s, nullptr);
        const Noted with = note(s, &list);
        CHECK(with == without);   // (the waits noted as before)
        CHECK(list.size() == 3 * s.reports.size());
        empty_lists += list.empty();
        for (const Stop& st : stops_of(s, rng)) {
            const std::vector<uint64_t> want = expected(s, st);
            calls.clear();
            occ_visible_ahead(s.handles.data(), n, st.cb, st.p);   // (no list: the walk)
            CHECK(calls == want);
            const std::vector<uint64_t> walked = calls;
            calls.clear();
            const uint64_t walks = occ_st.walks;
            occ_visible_ahead(s.handles.data(), n, st.cb, st.p, &list);
            CHECK(calls == walked);   // (the same calls, the same slots, in the same order)
            if (mode == 1 && list.empty()) CHECK(occ_st.walks == walks);   // (returned at once)
            if (mode != 1) CHECK(occ_st.walks == walks + 1);
            // (the queries off: nothing either way)
            occ_pool = nullptr;
            calls.clear();
            occ_visible_ahead(s.handles.data(), n, st.cb, st.p, &list);
            occ_visible_ahead(s.handles.data(), n, st.cb, st.p);
            CHECK(calls.empty());
            occ_pool = &pool_object;
            stops++, nonempty += !want.empty(), visited += want.size();
        }
    }
    CHECK(mismatch_logs() == 0);
    CHECK(stops > 5000 && nonempty > stops / 4 && empty_lists > 20);
    std::printf("equivalence (RX_VK_OCC_LIST mode %d): %zu stops in 400 submissions, %zu of them with reports after them, %zu "
                "calls of occ_slot_visible, the same as the walk's; %zu empty lists\n", mode, stops, nonempty, visited, empty_lists);
}

/// Offsets past 4 GiB in a command buffer (the recorder has no cap): a report there is still after a stop early in the next
/// command buffer, and one far into the stop's own buffer still after it. Only the list is read: the handles are not walked
void far_offsets() {
    const uint64_t handles[2] = {0x10000, 0x20000};
    const uint64_t far = 1ull << 32;
    const std::vector<uint64_t> list = {0, far + 8, 0xa0, 1, 0x80, 0xb0, 1, far + 16, 0xc0};
    std::vector<uint64_t> got;
    const auto add = [&](uint64_t a) { got.push_back(a); };
    // (made from the integers: the handles are no array, so no pointer arithmetic on them)
    const auto at = [&](int cb, uint64_t off) { return reinterpret_cast<const uint8_t*>(handles[cb] + off); };
    occ_ahead_listed(list, handles, 1, at(1, 0x100), add);
    CHECK((got == std::vector<uint64_t>{0xc0}));
    got.clear(), occ_ahead_listed(list, handles, 0, at(0, 0x100), add);
    CHECK((got == std::vector<uint64_t>{0xa0, 0xb0, 0xc0}));
    got.clear(), occ_ahead_listed(list, handles, 1, nullptr, add);
    CHECK((got == std::vector<uint64_t>{0xb0, 0xc0}));
    got.clear(), occ_ahead_listed(list, handles, 1, at(1, far + 16), add);
    CHECK((got == std::vector<uint64_t>{0xc0}));
    got.clear(), occ_ahead_listed(list, handles, 1, at(1, far + 17), add);
    CHECK(got.empty());
    std::puts("far offsets: a report past 4 GiB in its command buffer kept in order, before and after the next one's");
}

/// check and 0: a list that differs from the stream changes nothing; check logs it, once. first: the first list's
/// difference (0 a report missing, 1 a slot wrong, 2 two reports' slots swapped: the same reports in another order)
void wrong_lists(int first) {
    const int mode = occ_list_mode();
    CHECK(mode != 1);
    std::mt19937_64 rng(77);
    size_t wrong = 0;
    for (int t = 0; t < 50; t++) {
        const Submission s = make_submission(rng, 3, 60, 10, true);
        const int n = (int)s.handles.size();
        std::vector<uint64_t> list;
        bh_note_waits(s.handles.data(), n, &list);
        CHECK(!list.empty());
        const int kind = (first + t) % 3;
        if (kind == 0) list.resize(list.size() - 3);   // (a report missing)
        else if (kind == 1) list[2] ^= 0x40;           // (a slot wrong)
        else {                                          // (two reports' slots swapped)
            size_t i = 2;
            while (i + 3 < list.size() && list[i] == list[i + 3]) i += 3;
            if (i + 3 >= list.size()) { t--; continue; }   // (no two reports of different slots: another submission)
            std::swap(list[i], list[i + 3]);
        }
        calls.clear();
        occ_visible_ahead(s.handles.data(), n, 0, nullptr);
        const std::vector<uint64_t> walked = calls;
        calls.clear();
        occ_visible_ahead(s.handles.data(), n, 0, nullptr, &list);
        CHECK(calls == walked);
        if (t == 0) CHECK(mismatch_logs() == (mode == 2 ? 1u : 0u));   // (the first, either kind: logged by itself)
        if (t == 0 && mode == 2) {   // (and where: the walk's count, the list's, the first report that differs)
            std::vector<uint64_t> listed;
            occ_ahead_listed(list, s.handles.data(), 0, nullptr, [&](uint64_t a) { listed.push_back(a); });
            size_t i = 0;
            while (i < walked.size() && i < listed.size() && walked[i] == listed[i]) i++;
            char want[200];
            std::snprintf(want, sizeof want, "(command buffer 0 of %d): %zu reports walked, %zu listed, the first difference at "
                          "report %zu", n, walked.size(), listed.size(), i);
            size_t said = 0;
            for (const std::string& l : logged) said += l.find(want) != std::string::npos;
            CHECK(said == 1);
        }
        wrong++;
    }
    CHECK(mismatch_logs() == (mode == 2 ? 1u : 0u));
    std::printf("wrong lists (RX_VK_OCC_LIST mode %d): %zu, the walk's calls made each time; %zu logged\n", mode, wrong, mismatch_logs());
}

/// The lists' storage, given back and taken again
void storage() {
    std::vector<uint64_t> a;
    a.reserve(100);
    a.push_back(1);
    const uint64_t* given = a.data();
    occ_list_give(a);
    std::vector<uint64_t> b;
    occ_list_take(b);
    CHECK(b.empty() && b.capacity() >= 100 && b.data() == given);   // (the same storage, emptied: no allocation)
    std::vector<uint64_t> none;
    occ_list_give(none);   // (none to give)
    std::vector<uint64_t> c;
    occ_list_take(c);
    CHECK(c.capacity() == 0);
    for (int i = 0; i < 40; i++) {
        std::vector<uint64_t> v(8);
        occ_list_give(v);
    }
    CHECK(occ_lists.size() == 32);
    std::printf("storage: given back and taken again, 32 kept at most\n");
}

/// A submission of 20,000 ops: the walk and the list timed, and the submit's walk with and without the list
void timing() {
    CHECK(occ_list_mode() == 1);
    std::mt19937_64 rng(5);
    const Submission s = make_submission(rng, 8, 2500, 3, true);
    const int n = (int)s.handles.size();
    std::vector<uint64_t> list;
    bh_note_waits(s.handles.data(), n, &list);
    const auto best_us = [](auto&& f) {
        double best = 1e30;
        for (int r = 0; r < 30; r++) {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 20; i++) f();
            best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 20);
        }
        return best;
    };
    calls.reserve(4096);
    const int mid = n / 2;
    const uint8_t* stop = reinterpret_cast<const uint8_t*>(s.handles[mid]) + s.ops[mid][s.ops[mid].size() / 2];
    const double walk = best_us([&] { calls.clear(); occ_visible_ahead(s.handles.data(), n, 0, nullptr); });
    const double listed = best_us([&] { calls.clear(); occ_visible_ahead(s.handles.data(), n, 0, nullptr, &list); });
    const double walk_mid = best_us([&] { calls.clear(); occ_visible_ahead(s.handles.data(), n, mid, stop); });
    const double listed_mid = best_us([&] { calls.clear(); occ_visible_ahead(s.handles.data(), n, mid, stop, &list); });
    const double note0 = best_us([&] { bh_waits_n = 0; bh_note_waits(s.handles.data(), n); });
    const double note1 = best_us([&] { bh_waits_n = 0; bh_note_waits(s.handles.data(), n, &list); });
    std::printf("timing: %zu ops in %d command buffers, %zu samples-passed reports; occ_visible_ahead from the start: the walk "
                "%.2f us, the list %.2f us (%.0fx); from a stop halfway: %.2f us, %.2f us; the submit's walk (bh_note_waits): "
                "%.2f us, %.2f us listing them\n", s.n_ops, n, s.reports.size(), walk, listed, walk / listed, walk_mid, listed_mid,
                note0, note1);
    CHECK(listed < walk && listed_mid < walk_mid);
}

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "equivalence") equivalence();
    else if (what == "wrong") wrong_lists(1);
    else if (what == "wrong_missing") wrong_lists(0);
    else if (what == "wrong_swapped") wrong_lists(2);
    else if (what == "storage") storage();
    else if (what == "far") far_offsets();
    else if (what == "timing") timing();
    else if (what == "mode") {
        const int a = occ_list_mode();
#ifdef _WIN32
        _putenv_s("RX_VK_OCC_LIST", a ? "0" : "1");   // (another value: read once, the second call answers as the first)
#else
        setenv("RX_VK_OCC_LIST", a ? "0" : "1", 1);
#endif
        const int b = occ_list_mode();
        size_t said = 0;
        for (const std::string& l : logged) said += l.find("(RX_VK_OCC_LIST=0") != std::string::npos;
        std::printf("%d %d %zu\n", a, b, said);
    } else return 2;
    return 0;
}
'''

# (broken variants that must fail the equivalence: the part of the cut, the text and what replaces it)
BROKEN = {
    "the report at the stop op dropped": ("AHEAD", "list[3 * mid + 1] < off)) lo = mid + 1;", "list[3 * mid + 1] <= off)) lo = mid + 1;"),
    "the list started one past the stop point": ("AHEAD", "for (size_t i = 3 * lo; i < list.size(); i += 3)",
                                                 "for (size_t i = 3 * lo + 3; i < list.size(); i += 3)"),
    "the list built with the wrong command buffer": ("BH", "occ_list->push_back((uint64_t)cb),", "occ_list->push_back((uint64_t)cb + 1),"),
    "the slot listed in 32 bits": ("BH", "occ_list->push_back(addr);", "occ_list->push_back((uint32_t)addr);"),
    "the listed slot read in 32 bits": ("AHEAD", "f(list[i + 2]);", "f((uint32_t)list[i + 2]);"),
    "the command buffer and the offset in one word": ("AHEAD",
        "if (list[3 * mid] < at || (list[3 * mid] == at && list[3 * mid + 1] < off)) lo = mid + 1;",
        "if ((list[3 * mid] << 32 | list[3 * mid + 1]) < (at << 32 | off)) lo = mid + 1;"),
}
# (check mode's comparison, broken: run with a list whose first difference is two reports' slots swapped)
CHECK_BROKEN = {
    "check comparing the reports as a set, not in order": ("AHEAD", "if (walked != listed && !told) {",
        "if (!std::is_permutation(walked.begin(), walked.end(), listed.begin(), listed.end()) && !told) {"),
    "check logging its first difference at report 0": ("AHEAD", "walked.size(), listed.size(), i);",
                                                        "walked.size(), listed.size(), (size_t)0);"),
}

# (RX_VK_OCC_LIST's values and what occ_list_mode reads: 0 off, 1 on, 2 check)
MODES = [(None, 1), ("", 1), ("1", 1), ("yes", 1), ("2", 1), ("0", 0), ("off", 0), (" False ", 0), ("no", 0), ("check", 2)]


# (occ_queries_asked: what the switches ask for, as occ_queries_on reads them; env -> 1/0)
ASKED_CASES = [({}, 1), ({"RX_VK_OCC_QUERIES": "1"}, 1), ({"RX_VK_OCC_QUERIES": "2"}, 1), ({"RX_VK_OCC_QUERIES": "0"}, 0),
               ({"RX_VK_OCC_QUERIES": "off"}, 0), ({"RX_VK_OCC_FIXED": "1"}, 0),
               ({"RX_VK_OCC_QUERIES": "1", "RX_VK_OCC_FIXED": "4096"}, 0), ({"RX_VK_OCC_QUERIES": "0", "RX_VK_OCC_FIXED": "1"}, 0)]
ASKED_MAIN = """#include <cstdio>
#include <cstdlib>
%s
int main() { std::printf("%%d\\n", occ_queries_asked() ? 1 : 0); }
"""


def asked_wrong(cxx, tmp, env, text, name):
    """the environments occ_queries_asked (its text) answers wrongly"""
    exe = compile_fixture(cxx, tmp, name, ASKED_MAIN % text)
    base = {k: v for k, v in env.items() if k not in ("RX_VK_OCC_QUERIES", "RX_VK_OCC_FIXED")}
    wrong = []
    for add, want in ASKED_CASES:
        r = subprocess.run([str(exe)], capture_output=True, text=True, env=dict(base, **add), timeout=60)
        if r.returncode or r.stdout.strip() != str(want):
            wrong.append(add)
    return wrong


def cuts(replay):
    return {
        "PAYLOAD": between(replay, "[[gnu::noinline, gnu::cold]] void payload_short(", "\nint64_t st_barriers,"),
        "EVENT": block(replay, "bool event_wait_met(uint32_t have, uint32_t mode, uint32_t want) {"),
        "AHEAD": between(replay, "const uint8_t* op_next(const uint8_t* p) {", "nvn_p_wait_event wait_at(const uint8_t* p) {"),
        "BH": between(replay, "struct BhWait {", "bool bh_signal_meets("),
    }


def fixture(parts):
    code = FIXTURE
    for name, text in parts.items():
        code = code.replace("%" + name + "%", text)
    return code


def compile_fixture(cxx, tmp, name, code):
    src = Path(tmp) / (name + ".cpp")
    exe = Path(tmp) / (name + ".exe")
    src.write_text(code, encoding="utf-8")
    r = subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Werror",
                        "-I", str(ROOT), str(src), "-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        sys.exit("FAIL: the %s fixture did not compile:\n%s%s" % (name, r.stdout, r.stderr))
    return exe


def run(exe, what, env, value=None):
    e = dict(env)
    if value is not None:
        e["RX_VK_OCC_LIST"] = value
    return subprocess.run([str(exe), what], capture_output=True, text=True, env=e, timeout=300)


def must_pass(exe, what, env, value=None):
    r = run(exe, what, env, value)
    if r.returncode:
        sys.exit("FAIL: %s (RX_VK_OCC_LIST=%s): %s%s" % (what, value, r.stdout, r.stderr))
    print("PASS: " + r.stdout.strip().replace("\n", "\nPASS: "))


def strip_comments(text):
    """the code with each comment a space (return/**/x stays two words), its string and character literals kept whole,
    prefixed (L'"') or escaped (a // or /* in one is not a comment; the sources hold no raw string literals)"""
    return re.sub(r'"(?:\\.|[^"\\\n])*"|(?<!\w)(?:u8|[uUL])?\'(?:\\.|[^\'\\\n])+\'|/\*.*?\*/|//[^\n]*',
                  lambda m: " " if m.group(0)[0] == "/" else m.group(0), text, flags=re.S)   # (a comment: a space)


KEYWORDS = {"if", "else", "do", "while", "for", "switch", "return", "co_return", "case", "throw"}


def unparen(code):
    """the code with each ( path ) that is no call's argument list read as the path alone: (q.value) = 1 is q.value = 1,
    and after a keyword's parentheses too (if (c)(j.kind) = ...)"""
    def one(m):
        if m.group(1) is None and m.start() and m.string[m.start() - 1] == ">":
            return m.group(0)   # (a template's call: f<T>(x))
        if m.group(1) is not None and m.group(1) not in KEYWORDS:
            return m.group(0)   # (a call)
        return (m.group(1) or "") + " " + m.group(2) + " "
    while True:
        bare = re.sub(r"(?:\b(\w+)\s*)?\(\s*(\w+(?:\s*(?:\.|->)\s*\w+)*)\s*\)", one, code)
        if bare == code:
            return code
        code = bare


def sq(text):
    """the code without comments or white space: a statement's shape, not its spelling"""
    return re.sub(r"\s+", "", strip_comments(text))


def top_level_at(body, stmt):
    """where stmt (squashed) is a whole statement at the top level of body (a squashed block: its header, then { ... }),
    else -1: not under an if or else without braces (the character before it ends a statement or opens or closes a
    block), not inside braces of its own"""
    at = body.find(stmt)
    if at < 0 or body.find(stmt, at + 1) >= 0:
        return -1
    head = body[:at]
    return at if head.count("{") - head.count("}") == 1 and head[-1:] in (";", "{", "}") else -1


# (submit_q's threaded half exactly: the handles bh_note_waits lists by index are the ones the job keeps, unchanged)
THREADED = """
    std::lock_guard lk(submit_order_mu);
    Job j{JOB_SUBMIT};
    j.turf_actor = capture_turf_actor();
    memory_capture_submit();
    j.occ_listed = occ_list_mode() != 0 && occ_queries_asked();
    if (j.occ_listed) occ_list_take(j.occ_list);
    bh_note_waits(handles, n, j.occ_listed ? &j.occ_list : nullptr);
    j.cap_seq = memory_check_capture_seq();
    j.handles.assign(handles, handles + std::max(n, 0));
    j.queue = queue;
    enqueue(std::move(j));
}
"""
# (submit_job's handles: its parameter, the stopped queue's frame_submits copy, walk and move, run_submit's call; nothing
# compacts them between the list's making and its readers)
JOB_HANDLES = ("frame_submits.push_back({handles, value, turf_actor});",
               "occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);",
               "it->second.later.push_back({std::move(handles), value, turf_actor});",
               "run_submit(handles.data(), (int)handles.size(), value, queue, true, turf_actor, 0, nullptr, may_stop, occ_list);")


# (run_submit's replay of the handles as given: the stop's command buffer index is the list's)
REPLAY_LOOP = """for (; cb < n; cb++, p = nullptr) {
        if (!handles[cb]) continue;
        stop = replay_handle(cmd, p ? p : reinterpret_cast<const uint8_t*>(handles[cb]), turf_actor, may_stop);
        if (stop) break;
    }"""


# (run_submit from its replay on, exactly: the handles replayed as given, the stop's command buffer and offset the list's,
# its walk at the first stop in no condition)
RUN_TAIL = """
    VkCommandBuffer cmd = rec_cur->cmd;
    const uint8_t* stop = nullptr;
    for (; cb < n; cb++, p = nullptr) {
        if (!handles[cb]) continue;
        stop = replay_handle(cmd, p ? p : reinterpret_cast<const uint8_t*>(handles[cb]), turf_actor, may_stop);
        if (stop) break;
    }
    if (stop) {
        QueueRun& q = qruns[queue];
        q.waiting = true;
        q.handles.assign(handles, handles + n);
        q.cb = cb, q.p = stop, q.value = value;
        q.turf_actor = turf_actor;
        if (value > q.ahead_upto) {
            occ_visible_ahead(handles, n, cb, stop, occ_list);
            q.ahead_upto = value;
        }
        if (st_stops++ < 12) {
            const nvn_p_wait_event w = wait_at(stop);
            logf("vk: submission %llu (queue %#llx) stopped at command buffer %d's wait for event %#llx %s %u (has %u)",
                 (unsigned long long)value, (unsigned long long)queue, cb, (unsigned long long)w.gpu,
                 w.mode == 0 ? "==" : ">=", w.value, event_value_in(ev_values, w.gpu));
        }
        if (st_stops % 6000 == 0) log_order_stats();
    } else {
        done_max = std::max(done_max, value);
        rec_open_values.push_back(value);
    }
    if (!burst_open) rb_span_close(), finish_recording(value);
    if (stop) return false;
    if (pushed.load() < value) pushed = value;
    st_submits++;
    if (!burst_open && dump_pending()) wait_value(value), dump_write();
    return true;
}
"""
RUN_TAIL_AT = "VkCommandBuffer cmd = rec_cur->cmd;"
# (resume_queue whole, exactly: each submission resumed with its own value, which its first stop compares with ahead_upto)
RESUME = """void resume_queue(uint64_t queue, bool forced) {
    QueueRun& q = qruns[queue];
    for (;;) {
        if (q.waiting) {
            // (longshot) a wait for an event the CPU signals, met: the game wrote what this work reads after it submitted it,
            // up to the signal (the game's presentation queue waits for its frame's data this way, 1 frame in 12 here). The
            // console's GPU reads memory after its wait; the capture taken at the submit had the frame before's: the fog and
            // exposure of the frame before, for a frame. A capture now, for what follows the wait.
            bool cpu_event = false;
            if (!forced && !async_on()) {   // (the render thread: taken at the signal, event_signal_queued)
                std::lock_guard ek(ev_cpu_mu);
                cpu_event = cpu_events.count(wait_at(q.p).gpu) != 0;
            }
            if (cpu_event) {
                std::lock_guard lk(replay_mu);
                if (rec_cur) rb_span_close(), finish_recording(burst_open ? burst_value : q.value);   // (its mirrors synced again after)
                memory_capture_now(q.value, completed());
                st_resume_captures++;
            }
            q.waiting = false;
            std::vector<uint64_t> handles = std::move(q.handles);
            q.handles.clear();
            const uint8_t* from = forced ? op_next(q.p) : q.p;
            (forced ? st_forced_waits : st_resumed)++;
            met_resumed_at = forced ? nullptr : from;   // (its wait: met, and its capture taken or not wanted)
            const bool went = run_submit(handles.data(), (int)handles.size(), q.value, queue, false, q.turf_actor, q.cb, from, true);
            met_resumed_at = nullptr;
            if (!went) return;
            continue;
        }
        if (q.later.empty()) return;
        CapturedSubmit s = std::move(q.later.front());
        q.later.pop_front();
        if (!run_submit(s.handles.data(), (int)s.handles.size(), s.value, queue, false, s.turf_actor, 0, nullptr, true)) return;
    }
}"""
# (run_submit before its replay, exactly: its handles, count, place in them and list as given)
RUN_HEAD = """bool run_submit(const uint64_t* handles, int n, uint64_t value, uint64_t queue, bool memory_work, TurfActorSnapshot turf_actor, int cb = 0,
                const uint8_t* p = nullptr, bool may_stop = false, const std::vector<uint64_t>* occ_list = nullptr) {
    std::lock_guard lk(replay_mu);
    ReplayPin pin;
    SlowWatch slow("submit");
    PROF(PROF_SUBMIT);
    if (readback_early_on()) (void)memory_split_wanted(), early_split_pending = early_end_asked = false;
    if (memory_work) {
        if (frame_submits.empty()) frame_first_value = value;
        frame_submits.push_back({{handles, handles + std::max(n, 0)}, value, turf_actor});
        submit_memory_work(value);
    }
    if (burst_open && rec_cur) {
        end_pass(rec_cur->cmd);
        full_barrier(rec_cur->cmd, "barrier (a burst's next submit start)");
        use_queue_state(queue);
    } else {
        const uint64_t tag = burst_open ? std::max(burst_value, value) : value;
        use_queue_state(queue);
        ub_prune(completed());
        rec_value_now = tag;
        ub_first_of_recording = ub_updates.size();
        Recording& first = begin_recording(tag);
        memory_begin_submission();
        memory_gpu_writes_begin();
        full_barrier(first.cmd, "barrier (recording start)");
        rec_cur = &first, rec_cur_value = tag, rec_parts = 0, part_work = 0, part_end_wanted = false;
        rec_open(tag);
        if (rb_writers_on()) rb_span_begin(tag, first.part);
        texture_ahead_run();
        temporal_prewarm(first.cmd);
    }
"""
# (submit_job's stopped queue exactly: the list walked from its start, in no condition, the submission marked after)
BLOCKED_AT = "if (it != qruns.end() && it->second.blocked()) {"
BLOCKED = """if (it != qruns.end() && it->second.blocked()) {
        std::lock_guard lk(replay_mu);
        if (frame_submits.empty()) frame_first_value = value;
        frame_submits.push_back({handles, value, turf_actor});
        submit_memory_work(value);
        occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);
        it->second.ahead_upto = std::max(it->second.ahead_upto, value);
        it->second.later.push_back({std::move(handles), value, turf_actor});
        return;
    }"""


# (bh_note_waits whole: each report listed as its command buffer, its offset (64 bits) and its slot, nothing changed after)
BH_NOTE = """void bh_note_waits(const uint64_t* handles, int n, std::vector<uint64_t>* occ_list = nullptr) {
    const int64_t t0 = bh_now();
    if (occ_list) occ_list->clear();
    for (int cb = 0; cb < n; cb++) {
        if (!handles[cb]) continue;
        const uint8_t* const base = reinterpret_cast<const uint8_t*>(handles[cb]);
        for (const uint8_t* o = base;; o = op_next(o)) {
            nvn_op_hdr h;
            std::memcpy(&h, o, sizeof h);
            if (h.op == NOP_END) break;
            uint64_t addr;
            if (occ_list && occ_ahead_report(o, h, &addr))
                occ_list->push_back((uint64_t)cb), occ_list->push_back((uint64_t)(o - base)), occ_list->push_back(addr);
            if (h.op != NOP_WAIT_EVENT) continue;
            const auto w = payload<nvn_p_wait_event>(o + 8, h.size - 8);
            const auto it = bh_cpu_value.find(w.gpu);
            if (it != bh_cpu_value.end() && event_wait_met(it->second, w.mode, w.value)) continue;
            bh_waits[bh_waits_n++ % 256] = {w.gpu, w.mode, w.value, true};
        }
    }
    bh_st.walk_ns += bh_now() - t0;
}
"""

def loose(marker):
    """marker as a regex: its tokens with any white space between them (some between two words)"""
    toks = re.findall(r"\w+|[^\w\s]", marker)
    out = re.escape(toks[0])
    for x, y in zip(toks, toks[1:]):
        out += (r"\s+" if re.match(r"\w", x) and re.match(r"\w", y) else r"\s*") + re.escape(y)
    return out


def wblock(text, marker):
    """srccut's block, its marker found whatever the white space, once"""
    found = list(re.finditer(loose(marker), text))
    assert len(found) == 1, "%r not found once (%d)" % (marker, len(found))
    at = found[0]
    return block(text[at.start():], at.group(0), unique=False)


# (submit_job whole: the list handed to run_submit as given, its stopped-queue branch BLOCKED)
SUBMIT_JOB_HEAD = """void submit_job(std::vector<uint64_t>& handles, uint64_t value, uint64_t queue, const TurfActorSnapshot& turf_actor,
                const std::vector<uint64_t>* occ_list = nullptr) {
#ifdef TRACY_ENABLE
    HT_SCOPE("submit_job");
#endif
    const bool may_stop = !dump_on();
    if (!may_stop) drain(2);
    auto it = qruns.find(queue);
    """
SUBMIT_JOB_TAIL = """
    if (may_stop) burst_begin(value);
    run_submit(handles.data(), (int)handles.size(), value, queue, true, turf_actor, 0, nullptr, may_stop, occ_list);
    schedule();
    burst_end();
}"""
# (the render thread's submit job: its list to submit_job and its storage given back, whatever the job)
JOB_CASE = """case JOB_SUBMIT:
            memory_check_expect_capture(j.cap_seq);
            submit_job(j.handles, j.value, j.queue, j.turf_actor, j.occ_listed ? &j.occ_list : nullptr);
            occ_list_give(j.occ_list);
            break;"""
# (a queue's stopped state whole: each field starts as made, ahead_upto at 0, so a queue's first stop walks)
QUEUE_RUN = """struct QueueRun {
    bool waiting = false;
    std::vector<uint64_t> handles;
    int cb = 0;
    const uint8_t* p = nullptr;
    uint64_t value = 0;
    TurfActorSnapshot turf_actor;
    std::deque<CapturedSubmit> later;
    uint64_t ahead_upto = 0;
    bool blocked() const { return waiting || !later.empty(); }
    uint64_t oldest() const { return waiting ? value : later.front().value; }
}"""


# (every way the queues' table is named, in this order: declared, run_submit's and resume_queue's references, schedule's
# walk by reference, submit_job's and wait_inner's lookups; then any number of walks to read and end tests, and drain's
# one index, to read whether its queue waits)
QRUNS_USES = [r"\bstd\s*::\s*unordered_map\s*<\s*uint64_t\s*,\s*QueueRun\s*>\s*qruns\s*;",
              r"\bQueueRun\s*&\s*q\s*=\s*qruns\s*\[\s*queue\s*\]\s*;",
              r"\bfor\s*\(\s*auto\s*&\s*\[\s*queue\s*,\s*q\s*\]\s*:\s*qruns\s*\)",
              r"\bauto\s+it\s*=\s*qruns\s*\.\s*find\s*\(\s*queue\s*\)\s*;",
              r"\bauto\s+q\s*=\s*qruns\s*\.\s*find\s*\(\s*it\s*->\s*second\s*\)\s*;",
              r"\bfor\s*\(\s*const\s+auto\s*&\s*\[\s*\w+\s*,\s*\w+\s*\]\s*:\s*qruns\s*\)",
              r"[!=]=\s*qruns\s*\.\s*end\s*\(\s*\)",
              r"\bresume_queue\s*\(\s*bq\s*,\s*qruns\s*\[\s*bq\s*\]\s*\.\s*waiting\s*\)"]
# (a queue's state's names set aside in the functions that hold one: its declaration and its lookup's end test)
Q_DECLS = r"\bQueueRun\s*&\s*q\s*=|\bfor\s*\(\s*auto\s*&\s*\[\s*queue\s*,\s*q\s*\]|\bauto\s+q\s*=\s*qruns\b|\bq\s*==\s*qruns\b"
# (every way a job is named whole: made, a parameter, waited for, taken out of the queue, moved into it or held; and the
# one loop counter named j)
J_USES = (r"\bJob\s+j\s*(?=[;{])|\bJob\s*&&?\s*j\b|\bjob_wait\s*\(\s*lk\s*,\s*j\s*,|"
          r"\bj\s*=\s*std\s*::\s*move\s*\(\s*q_jobs\s*\.\s*front\s*\(\s*\)\s*\)|"
          r"\b(?:enqueue|q_jobs\s*\.\s*push_back)\s*\(\s*std\s*::\s*move\s*\(\s*j\s*\)\s*\)|"
          r"\bheld_present\s*=\s*std\s*::\s*move\s*\(\s*j\s*\)|"
          r"\bfor\s*\(\s*int\s+j\s*=[^;]*;\s*j\s*<[^;]*;\s*j\s*\+\+\s*\)")

# (a name not followed by a plain member: %s, the name and its access, made whole here; a qualified member or an operator
# called is not plain)
MEMBER_ONLY = r"(?<![\w.>])%s\s*(?!operator\b)\w+\b(?!\s*::))"
# (a reference to %s, a member's path: T& v = q.value, T& v{q.value}, T& v(q.value), auto&& v = q.value)
REF = r"(?:(?<!&)&(?!&)|\bauto\s*&&)\s*\w+\s*(?:=|\{|\()\s*%s"


def address_taken(code, name, spared=""):
    """whether a member of name (a regex: [qs], j) has its address taken: a unary & before it (= &q.value, {&q.value},
    c ? &q.value : p, (T*)&q.value, return &q.value) or std::addressof (a binary & follows a name or a ]); spared, a
    lookahead right after the . or -> (its own \\s* first), the members whose address may be passed on"""
    for m in re.finditer(r"(?<!&)&(?!&)\s*%s\s*(?:\.|->)%s" % (name, spared), code):
        word = re.search(r"(?:\w+|\])\s*$", code[max(0, m.start() - 64):m.start()])
        if not word or word.group(0).strip() in KEYWORDS:
            return True
    return re.search(r"\baddressof\s*\(\s*%s\s*(?:\.|->)%s" % (name, spared), code) is not None


def check_wiring(replay):
    """Where the lists are made, handed on and given back (the code compared without comments or white space)"""
    submit = strip_comments(wblock(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {"))
    split_at = list(re.finditer(loose("std::lock_guard lk(submit_order_mu);"), submit))
    assert len(split_at) == 1, "submit_q: its threaded half's lock once"
    split = split_at[0].start()
    threaded = sq(submit[split:])
    order = ["j.occ_listed = occ_list_mode() != 0 && occ_queries_asked();", "if (j.occ_listed) occ_list_take(j.occ_list);",
             "bh_note_waits(handles, n, j.occ_listed ? &j.occ_list : nullptr);", "enqueue(std::move(j));"]
    at = [threaded.find(sq(s)) for s in order]
    assert -1 not in at and at == sorted(at), "submit_q: the list made in bh_note_waits, in storage taken back, before the job goes"
    assert threaded == sq(THREADED), "submit_q: its threaded half exactly as pinned (THREADED): the handles listed kept as walked"
    assert "occ_list" not in sq(submit[:split]), \
        "submit_q: the replay on the submitting thread has no walk at the submit (it walks at the stop)"
    main = sq(wblock(replay, "void replay_thread_main() {"))
    assert main.count(sq("case JOB_SUBMIT:")) == 1 and sq(JOB_CASE) in main, \
        "the render thread: its submit job exactly as pinned (JOB_CASE): the list to submit_job, its storage given back after"
    assert len(re.findall(r"\bheld_present\s*=\s*std\s*::\s*move\s*\(\s*j\s*\)", strip_comments(replay))) == 1 and \
        main.count(sq("case JOB_PRESENT: if (present_held) held_present_run(true); if (cpu_wait_unmet()) { "
                      "held_present = std::move(j), present_held = deferred = true,")) == 1, \
        "the render thread: a job held whole only as its present job's present held, once (none moved out before)"
    loop_text = wblock(replay, "for (;;) { Job j;")
    words = strip_comments(loop_text)
    assert top_level_at(sq(loop_text), sq("switch (j.kind) {")) >= 0 and \
        [len(re.findall(r"\b%s\b" % w, words)) for w in ("continue", "goto", "return")] == [1, 0, 1] and \
        len(re.findall(r"\bbreak\b", words)) == len(re.findall(r"\bbreak\b", strip_comments(wblock(loop_text, "switch (j.kind) {")))) and \
        top_level_at(sq(loop_text), sq("if (!have) {")) >= 0 and \
        len(re.findall(r"\bcontinue\b", strip_comments(wblock(loop_text, "if (!have) {")))) == 1, \
        ("the render thread: its job's switch at its loop's top level (in no condition), the loop restarted only with no "
         "job (one continue, in the if (!have) block, its test as pinned) and never left (no goto, its return the timeline "
         "lambda's, its breaks the switch's)")
    job_text = wblock(replay, "void submit_job(")
    job = sq(job_text)
    assert job == sq(SUBMIT_JOB_HEAD + BLOCKED + SUBMIT_JOB_TAIL), \
        "submit_job: exactly as pinned (SUBMIT_JOB_HEAD, BLOCKED, SUBMIT_JOB_TAIL): the list to run_submit as given"
    assert all(job.count(sq(u)) == 1 for u in JOB_HANDLES) and \
        len(re.findall(r"\bhandles\b", strip_comments(job_text))) == 7, \
        "submit_job: its handles (the list's indices refer to them) named only by its parameter and the four uses pinned"
    assert len(re.findall(r"\bj\s*\.\s*handles\b", strip_comments(replay))) == 4, \
        "a job's handles named only by submit_q's copy, the render thread's submit_job call and its two timing lines"
    assert job.count(sq(BLOCKED_AT)) == 1, "submit_job: its stopped-queue branch's header exactly as pinned (BLOCKED_AT)"
    stopped = sq(BLOCKED)   # (as pinned above)
    assert stopped == sq(BLOCKED) and top_level_at(job, stopped) >= 0, \
        "submit_job: its stopped-queue branch exactly as pinned (BLOCKED), at its top level (in no condition)"
    call = top_level_at(stopped, sq("occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);"))
    assert call >= 0, "submit_job: a queue stopped already: the list to occ_visible_ahead, whatever the list (no if)"
    assert call < top_level_at(stopped, sq("it->second.ahead_upto = std::max(it->second.ahead_upto, value);")), \
        "submit_job: a queue stopped already: the submission marked (ahead_upto) after its list's call"
    assert sq("if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();") in sq(wblock(replay, "bool job_wait(")), \
        "job_wait: the whole job moved out of the queue (its list and flag with it)"
    assert sq("q_jobs.push_back(std::move(j));") in sq(wblock(replay, "void enqueue(Job&& j) {")) and \
        len(re.findall(r"\bq_jobs\s*\.\s*(?:push|emplace|insert)", strip_comments(replay))) == 1, \
        "enqueue: the whole job moved into the queue (its list and flag with it), the queue's only way in"
    code = strip_comments(replay)
    moves = [len(re.findall(r, code)) for r in (r"=\s*std\s*::\s*move\s*\(\s*q_jobs\s*\.\s*front\s*\(\s*\)\s*\)",
                                                r"\bq_jobs\s*\.\s*pop_front\s*\(\s*\)",
                                                r"\bq_jobs\s*\.\s*push_back\s*\(\s*std\s*::\s*move\s*\(\s*j\s*\)\s*\)")]
    reads = sum(len(re.findall(r, code)) for r in (r"\bstd\s*::\s*deque\s*<\s*Job\s*>\s*q_jobs\s*;",
                                                   r"\bq_jobs\s*\.\s*(?:empty|size)\s*\(\s*\)",
                                                   r"\bq_jobs\s*\.\s*front\s*\(\s*\)\s*\.\s*queued\b"))
    assert moves == [1, 1, 1] and len(re.findall(r"\bq_jobs\b", code)) == reads + 3, \
        "the queue's jobs touched only by reads (empty, size, a front's queued time), job_wait's move and pop, enqueue's push"
    plain = strip_comments(replay)
    assert len(re.findall(r"\bQueueRun\b", plain)) == 4 and \
        len(re.findall(r"\bQueueRun\s*&\s*q\s*=\s*qruns\s*\[\s*queue\s*\]\s*;", plain)) == 2, \
        "QueueRun named only by its struct, the table and run_submit's and resume_queue's references (no queue's state made anew)"
    assert sq(wblock(replay, "struct QueueRun {")) == sq(QUEUE_RUN), \
        "QueueRun: exactly as pinned (QUEUE_RUN): each field starts as made, ahead_upto at 0 (a queue's first stop walks)"
    rest, seen = plain, []
    for pat in QRUNS_USES:   # (each way the table is named, taken out: none other may be left)
        rest, n = re.subn(pat, " ", rest)
        seen.append(n)
    assert not re.search(r"\bqruns\b", rest) and seen[:5] == [1, 2, 1, 1, 1], \
        ("the queues' table named only as QRUNS_USES lists (no queue's state erased, assigned, or taken by reference "
         "but by run_submit, resume_queue and schedule): %r" % seen)
    assert re.search(QRUNS_USES[2], strip_comments(wblock(replay, "void schedule() {"))), \
        "schedule: the table's one walk by reference"
    for name in ("void resume_queue(", "void schedule() {", "int wait_inner(uint64_t f, uint64_t timeout_ns) {",
                 "bool run_submit("):
        body = unparen(re.sub(Q_DECLS, " ", strip_comments(wblock(replay, name))))   # (its declaration and lookup's end test aside)
        assert not re.search(MEMBER_ONLY % r"q(?!\w)(?!\s*(?:\.|->\s*second\s*\.)", body), \
            "%s: a queue's state named only for a plain member (none aliased, assigned or moved whole)" % name
        assert not re.search(REF % r"[qs]\s*(?:\.|->)", body) and not address_taken(body, "[qs]"), \
            "%s: no reference or pointer to a queue's state's member (none set through one)" % name
    assert not re.search(MEMBER_ONLY % r"j(?!\w)(?!\s*(?:\.|->)", re.sub(J_USES, " ", plain)), \
        "a job named whole only as J_USES lists: made, waited for, moved into the queue or out of it (no alias of it)"
    assert sq(wblock(replay, "void bh_note_waits(")) == sq(BH_NOTE), \
        "bh_note_waits: exactly as pinned (BH_NOTE): a report's command buffer, offset (64 bits, as appended) and slot"
    assert sq("run_submit(handles.data(), (int)handles.size(), value, queue, true, turf_actor, 0, nullptr, may_stop, "
              "occ_list);") in job, "submit_job: the list to run_submit"
    run_submit = wblock(replay, "bool run_submit(")
    rs = sq(run_submit)
    plain = strip_comments(run_submit)
    tail_at = list(re.finditer(loose(RUN_TAIL_AT), plain))
    assert len(tail_at) == 1, "run_submit: its replay's start (RUN_TAIL_AT) once"
    head, tail = plain[:tail_at[0].start()], plain[tail_at[0].end():]
    assert sq(RUN_TAIL_AT + tail) == sq(RUN_TAIL), \
        "run_submit: from its replay on exactly as pinned (RUN_TAIL): no handle dropped, no reset of the stop's place"
    assert sq(head) == sq(RUN_HEAD), \
        "run_submit: before its replay exactly as pinned (RUN_HEAD): its handles, count, place and list as given"
    assert not re.search(r"(?<![\w.>])(?:handles|n)\s*(?:(?:[-+*/%|&^]|<<|>>)?=(?!=)|\+\+|--)|(?:\+\+|--)\s*(?:handles|n)\b",
                         strip_comments(run_submit)), \
        "run_submit: its handles and count as given (the list's command buffer indices refer to them: none dropped)"
    assert top_level_at(rs, sq(REPLAY_LOOP)) >= 0 and top_level_at(rs, sq("if (stop) { QueueRun& q = qruns[queue];")) >= 0, \
        "run_submit: the replay loop exactly as pinned, then the stop's block, both at its top level (in no condition)"
    stop_block = sq(wblock(run_submit, "if (stop) {"))
    assert top_level_at(stop_block, sq("if (value > q.ahead_upto) {")) >= 0, \
        "run_submit: the first stop's walk block at the stop block's top level (in no condition: whatever the list)"
    ahead = sq(wblock(run_submit, "if (value > q.ahead_upto) {"))
    call = top_level_at(ahead, sq("occ_visible_ahead(handles, n, cb, stop, occ_list);"))
    done = top_level_at(ahead, sq("q.ahead_upto = value;"))
    assert 0 <= call < done, ("run_submit: the list (or none: the walk) at its first stop, whatever the list (no if), then "
                              "the submission marked (ahead_upto): its later stops make nothing visible again")
    # (a resumed queue's submissions were made visible at their submit or their first stop, ahead_upto: nothing to list)
    assert "occ_list" not in sq(wblock(replay, "void resume_queue(uint64_t queue, bool forced) {"))
    code = re.sub(r"\s+", " ", strip_comments(replay))   # (lines joined: a call wrapped reads the same)
    assert sq(wblock(replay, "void resume_queue(uint64_t queue, bool forced) {")) == sq(RESUME) and \
        len(re.findall(r"\brun_submit\s*\(", code)) == 5, \
        ("resume_queue: exactly as pinned (RESUME): each submission resumed with its own value (the stopped one's, a later "
         "one's), which its first stop compares with ahead_upto; run_submit called only there, by submit_q's replay and by "
         "submit_job")
    writes = r"\s*(?:(?:[-+*/%|&^]|<<|>>)?=(?!=)|\+\+|--)"   # (any assignment, a shift's too)
    bare = unparen(code)   # (a member written through parentheses is written: (q.value) = ...)
    assert len(re.findall(r"\b[qs]\s*\.\s*value" + writes, bare)) == 1 and \
        not re.search(r"(?:\+\+|--)\s*[qs]\s*\.\s*value\b", bare) and \
        not re.search(r"(?:\bqruns\s*\[[^\]]*\]|->\s*second|\blater\s*\.\s*(?:front|back)\s*\(\s*\))\s*\.\s*value" + writes, bare), \
        "a queue's stopped value set only at run_submit's stop (q.value = value), a later submission's never"
    assert not re.search(r"\bj\s*\.\s*kind" + writes + r"|(?:\+\+|--)\s*j\s*\.\s*kind\b", bare) and \
        not re.search(REF % r"j\s*(?:\.|->)", bare) and not address_taken(bare, "j", r"(?!\s*(?:tex|prog|view|occ_list)\b)"), \
        ("a job's kind never written (the job its case reads is the one made), and no reference or pointer to a job's "
         "member but its texture's, view's, program's and list's, passed on")
    assert len(re.findall(r"\bocc_visible_ahead\s*\(", code)) == 3, "occ_visible_ahead: its definition and the two calls above"
    assert len(re.findall(r"\bbh_note_waits\s*\(", code)) == 2, "bh_note_waits: its definition and submit_q's call"
    # (a job's list and its flag touched only where it is made, handed to submit_job and given back: none cleared, swapped
    # or moved out between the submit and the render thread's submit_job; white space allowed around the . or ->)
    uses = [re.sub(r"\s+", "", u) for u in re.findall(r"[\w\]\)]+\s*(?:\.|->)\s*occ_list(?:ed)?\b[^;\n]*", code)]
    want = [re.sub(r"\s+", "", w) for w in
            ["j.occ_listed = occ_list_mode() != 0 && occ_queries_asked()", "j.occ_listed) occ_list_take(j.occ_list)",
             "j.occ_listed ? &j.occ_list : nullptr)", "j.occ_listed ? &j.occ_list : nullptr)", "j.occ_list)"]]
    assert sorted(uses) == sorted(want), "a job's list or flag used elsewhere: %r" % sorted(set(uses) - set(want))
    assert len(re.findall(r"(?:\.|->|::)\s*occ_list(?:ed)?\b", code)) == len(re.findall(r"\.occ_list", "".join(want))), \
        "a job's list or flag named as a member only where pinned (a qualified or indexed use: elsewhere)"
    # (the submit asks the switches only: occ_queries_on makes the pool on its first call, which the render thread reads)
    asked = re.sub(r"\s+", " ", strip_comments(wblock(replay, "bool occ_queries_asked() {")))
    assert not re.search(r"occ_pool|vkCreate|occ_queries_on|occ_host", asked) and \
        "RX_VK_OCC_QUERIES" in asked and "RX_VK_OCC_FIXED" in asked, "occ_queries_asked: the switches only, makes nothing"
    assert not re.search(r"\bocc_queries_on\s*\(", re.sub(r"\s+", " ", strip_comments(wblock(replay, "void submit_q(")))), \
        "submit_q: occ_queries_on not asked on the submitting thread (it makes the query pool)"
    # (a queue's ahead_upto only goes up, at run_submit's first stop and submit_job's stopped queue: a resumed queue's
    # submissions are never made visible again)
    assert len(re.findall(r"[.>]\s*ahead_upto" + writes, code)) == 2, \
        "ahead_upto: set only where it is marked above"
    assert len(re.findall(r"\bahead_upto\b", code)) == 5, \
        "ahead_upto: named only by its declaration, run_submit's test and mark, and submit_job's mark (no reference to it)"

HAND = r"([ \t]*)\bsubmit_job\s*\(\s*j\s*\.\s*handles\s*,"   # (the render thread's submit_job call, however spaced)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    replay = REPLAY.read_text(encoding="utf-8")
    parts = cuts(replay)
    env = {k: v for k, v in os.environ.items() if k != "RX_VK_OCC_LIST"}
    env["PATH"] = str(Path(args.cxx).resolve().parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's C++ library)
    with tempfile.TemporaryDirectory(prefix="occ-report-list-") as tmp:
        exe = compile_fixture(args.cxx, tmp, "list", fixture(parts))
        must_pass(exe, "equivalence", env)
        must_pass(exe, "equivalence", env, "check")
        must_pass(exe, "equivalence", env, "0")
        must_pass(exe, "wrong", env, "check")
        must_pass(exe, "wrong", env, "0")
        must_pass(exe, "wrong_missing", env, "check")   # (a missing report the first difference: logged too)
        must_pass(exe, "wrong_missing", env, "0")
        must_pass(exe, "wrong_swapped", env, "check")   # (the same reports in another order the first difference: logged)
        must_pass(exe, "wrong_swapped", env, "0")
        for name, (part, text, broken) in CHECK_BROKEN.items():
            if parts[part].count(text) != 1:
                sys.exit("FAIL: the broken check %r: %r is not in the cut once (the source changed: update the check)" % (name, text))
            exe_b = compile_fixture(args.cxx, tmp, "broken", fixture(dict(parts, **{part: parts[part].replace(text, broken)})))
            if all(run(exe_b, w, env, "check").returncode == 0 for w in ("wrong", "wrong_missing", "wrong_swapped")):
                sys.exit("FAIL: the broken check %r passed" % name)
            print("PASS: broken, as it must be: %s" % name)
        must_pass(exe, "storage", env)
        take = [k for k, v in parts.items() if "v.swap(occ_lists.back());" in v]
        assert len(take) == 1, "occ_list_take's swap not in the cut once"
        fresh = parts[take[0]].replace("v.swap(occ_lists.back());", "v.reserve(occ_lists.back().capacity());", 1)
        if run(compile_fixture(args.cxx, tmp, "broken", fixture(dict(parts, **{take[0]: fresh}))), "storage", env).returncode == 0:
            sys.exit("FAIL: the broken storage (allocated afresh at each take, its capacity reserved) passed")
        print("PASS: broken, as it must be: the storage allocated afresh at each take")
        must_pass(exe, "far", env)
        for value, want in MODES:
            r = run(exe, "mode", env, value)
            got = r.stdout.split()
            if r.returncode or got != [str(want), str(want), "1"]:
                sys.exit("FAIL: RX_VK_OCC_LIST=%r: %r (want %d, read once and logged once)%s" % (value, got, want, r.stderr))
        print("PASS: RX_VK_OCC_LIST: unset, empty and on words on, the off words off, check; read once (another value "
              "set before the second call not seen), logged once")
        read = '    static const int v = [] {\n        const char* e = getenv("RX_VK_OCC_LIST");'
        said = '        logf("vk: a stopped queue\'s occlusion reports made visible'
        assert parts["AHEAD"].count(read) == 1 and parts["AHEAD"].count(said) == 1, "occ_list_mode not cut as read"
        each = parts["AHEAD"].replace(read, read.replace("static const int v", "const int v").replace(
            "        const char*", "        static bool logged_once = false;\n        const char*")).replace(
            said, "        if (!logged_once && (logged_once = true)) " + said.lstrip())
        exe_m = compile_fixture(args.cxx, tmp, "broken", fixture(dict(parts, AHEAD=each)))
        if run(exe_m, "mode", env, "1").stdout.split() == ["1", "1", "1"]:
            sys.exit("FAIL: the broken occ_list_mode (read at every call, logged once) passed")
        print("PASS: broken, as it must be: occ_list_mode read at every call, logged once")
        for name, (part, text, broken) in BROKEN.items():
            if parts[part].count(text) != 1:
                sys.exit("FAIL: the broken variant %r: %r is not in the cut once (the source changed: update the check)" % (name, text))
            exe_b = compile_fixture(args.cxx, tmp, "broken", fixture(dict(parts, **{part: parts[part].replace(text, broken)})))
            r = run(exe_b, "equivalence", env)
            if r.returncode == 0:
                r = run(exe_b, "far", env)
            if r.returncode == 0:
                sys.exit("FAIL: the broken variant %r passed: %s" % (name, r.stdout))
            print("PASS: broken, as it must be: %s (%s)" % (name, (r.stderr.strip() or r.stdout.strip()).splitlines()[0]))
        must_pass(exe, "timing", env)
        asked = block(replay, "bool occ_queries_asked() {")
        wrong = asked_wrong(args.cxx, tmp, env, asked, "asked")
        if wrong:
            sys.exit("FAIL: occ_queries_asked wrong for %r" % wrong)
        either = asked.replace(") && !getenv(\"RX_VK_OCC_FIXED\")", ") || !getenv(\"RX_VK_OCC_FIXED\")", 1)
        if either == asked or not asked_wrong(args.cxx, tmp, env, either, "asked_broken"):
            sys.exit("FAIL: the broken occ_queries_asked (|| for &&) passed")
        print("PASS: occ_queries_asked: the switches as occ_queries_on reads them, in %d environments (|| for && caught)"
              % len(ASKED_CASES))
    check_wiring(replay)
    hand = re.search(HAND, replay)   # (the render thread's call, however wrapped or spaced)
    assert hand and len(re.findall(HAND, replay)) == 1
    for clear in ("j.occ_list.clear();", "j . occ_list.clear();", "j\n                .occ_list.clear();"):
        try:   # (a control: the list dropped on the render thread before submit_job, written any way)
            check_wiring(replay[:hand.start()] + "\n" + hand.group(1) + clear + replay[hand.start():])
            sys.exit("FAIL: the wiring check passed a list cleared before submit_job (%r)" % clear)
        except AssertionError:
            pass
    tidy, n = re.subn(loose("&j.occ_list") + r"\b", "& j . occ_list /* the job's */", replay)
    assert n >= 1   # (its places found, however the source already spells them)
    check_wiring(tidy)   # (the same code spelled otherwise: still passes)
    unmarked = re.sub(r"\b" + loose("q.ahead_upto = value;"), "", replay, count=1)
    assert unmarked != replay
    try:   # (a control: the submission not marked at its first stop, so a later stop makes its reports visible again)
        check_wiring(unmarked)
        sys.exit("FAIL: the wiring check passed run_submit without its ahead_upto update")
    except AssertionError:
        pass
    wrapped = re.sub(loose("j.occ_listed ? &j.occ_list : nullptr); occ_list_give"),
                     "j.occ_listed ?\n                       &j.occ_list : nullptr);\n            occ_list_give", replay, count=1)
    assert re.search(loose("j.occ_listed ? &j.occ_list : nullptr); occ_list_give"), replay)
    check_wiring(wrapped)   # (the render thread's submit_job call wrapped: still passes)
    at = re.search(r"\bsubmit_job\s*\(\s*j\s*\.\s*handles\s*,", replay)
    line = replay.rfind("\n", 0, at.start()) + 1
    for src in (replay, replay[:line] + "\n" + replay[line:]):   # (as it is, and with a blank line before the call)
        check_wiring(src)
        joined, n = re.subn(r";[^\n]*\n\s*(submit_job\s*\(\s*j\s*\.\s*handles\s*,)", r"; \1", src, count=1)
        assert n == 1 or re.search(r";[^\n]*\bsubmit_job\s*\(\s*j\s*\.\s*handles\s*,", src)   # (joined already: as it is)
        check_wiring(joined)   # (joined to the statement before it: passes, and the control below finds it)
        hand_j = re.search(HAND, joined)
        assert hand_j and len(re.findall(HAND, joined)) == 1
        try:
            check_wiring(joined[:hand_j.start()] + "j.occ_list.clear(); " + joined[hand_j.start():])
            sys.exit("FAIL: the wiring check passed a list cleared before a submit_job call joined to the statement before it")
        except AssertionError:
            pass
    for spelled in ("submit_job(\n                j.handles,", "submit_job (j.handles,", "submit_job\n                (j.handles ,",
                    "submit_job(j . handles,", "submit_job(j\n                .handles,"):
        wrapped2 = replay[:at.start()] + spelled + replay[at.end():]
        check_wiring(wrapped2)   # (wrapped or spaced otherwise: passes too, and the control below finds it)
        hand2 = re.search(HAND, wrapped2)
        assert hand2 and len(re.findall(HAND, wrapped2)) == 1, spelled
        try:
            check_wiring(wrapped2[:hand2.start()] + "\n" + hand2.group(1) + "j.occ_list.clear();" + wrapped2[hand2.start():])
            sys.exit("FAIL: the wiring check passed a list cleared before submit_job spelled %r" % spelled)
        except AssertionError:
            pass
    respaced = replay
    for old, new in (("    if (stop) {\n        QueueRun& q", "    if(stop){\n        QueueRun& q"),
                     ("if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();", "if(have) j=std::move(q_jobs.front()),q_jobs.pop_front();"),
                     ("    if (may_stop) burst_begin(value);", "    if(may_stop) burst_begin(value);"),
                     ("auto it = qruns.find(queue);", "auto/**/it = qruns.find(queue);")):   # (a comment: a space)
        found = list(re.finditer(loose(old), respaced))
        assert len(found) == 1, old
        respaced = respaced[:found[0].start()] + new + respaced[found[0].end():]
    check_wiring(respaced)   # (the same code spaced otherwise: passes, and each control below finds its place in it)
    for what, old, new in (
            ("the job rebuilt into the queue but its list", "    q_jobs.push_back(std::move(j));",
             "    { Job k; k.kind = j.kind, k.handles = std::move(j.handles), k.value = j.value; q_jobs.push_back(std::move(k)); }"),
            ("a list made with the queries off", "j.occ_listed = occ_list_mode() != 0 && occ_queries_asked();",
             "j.occ_listed = occ_list_mode() != 0;"),
            ("the query pool made at the submit", "j.occ_listed = occ_list_mode() != 0 && occ_queries_asked();",
             "j.occ_listed = occ_list_mode() != 0 && occ_queries_on();"),
            ("occ_queries_asked making the pool", "        return !(e && atoi(e) == 0) && !getenv(\"RX_VK_OCC_FIXED\");\n    }();\n    return asked;",
             "        return !(e && atoi(e) == 0) && !getenv(\"RX_VK_OCC_FIXED\");\n    }();\n    return asked && occ_queries_on();"),
            ("a resumed queue's ahead_upto lowered", "    if (may_stop) burst_begin(value);",
             "    if (it != qruns.end()) it->second.ahead_upto = 0;\n    if (may_stop) burst_begin(value);"),
            ("ahead_upto lowered through a reference", "    if (may_stop) burst_begin(value);",
             "    if (it != qruns.end()) { auto& ahead = it->second.ahead_upto; ahead = 0; }\n    if (may_stop) burst_begin(value);"),
            ("the job's fields copied out of the queue but its list", "if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();",
             "if (have) j.handles = std::move(q_jobs.front().handles), j.value = q_jobs.front().value, q_jobs.pop_front();"),
            ("submit_job's stopped queue not marked", "        it->second.ahead_upto = std::max(it->second.ahead_upto, value);\n", ""),
            ("a queue's state made anew after a deferred submission", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n        q = QueueRun{.later = std::move(q.later)};\n"),
            ("a queue's state assigned whole after a deferred submission", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n        { auto later = std::move(q.later); q = {}; q.later = std::move(later); }\n"),
            ("a queue's state assigned whole in schedule", "            if (q.waiting && wait_met_at(q.p)) {",
             "            if (q.waiting && wait_met_at(q.p) && ((q = {}), true)) {"),
            ("a queue's state erased", "    for (bool moved = true; moved;) {",
             "    qruns.erase(0);\n    for (bool moved = true; moved;) {"),
            ("a queue's state assigned through the table", "    for (bool moved = true; moved;) {",
             "    qruns[0] = {};\n    for (bool moved = true; moved;) {"),
            ("a queue's state assigned through a lookup", "                auto q = qruns.find(it->second);",
             "                auto q = qruns.find(it->second);\n                if (q != qruns.end()) q->second = {};"),
            ("a lookup's state reset through an alias", "                auto q = qruns.find(it->second);",
             "                auto q = qruns.find(it->second);\n"
             "                if (q == qruns.end()) {} else { auto& r = q->second; r = {}; }"),
            ("a queue's state reset through an alias after a deferred submission", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n"
             "        { auto later = std::move(q.later); auto& state = q; state = {}; state.later = std::move(later); }\n"),
            ("a queue's state reset through a reference from the table", "    for (bool moved = true; moved;) {",
             "    { auto& r = qruns[0]; r = {}; }\n    for (bool moved = true; moved;) {"),
            ("a queue's state reset in a walk by reference", "    for (bool moved = true; moved;) {",
             "    for (auto& [k, r] : qruns) r = {};\n    for (bool moved = true; moved;) {"),
            ("a job's handles compacted through an alias before enqueue's push", "    q_jobs.push_back(std::move(j));",
             "    { auto& job = j; std::erase(job.handles, 0); }\n    q_jobs.push_back(std::move(j));"),
            ("a job's handles compacted through a pointer on the render thread",
             "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        { Job* p = &j; std::erase(p->handles, 0); }\n        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a job's handles compacted through a qualified name", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        std::erase(j.Job::handles, 0);\n        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a job assigned through its operator", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        if (j.kind == JOB_SUBMIT) { Job k = {}; j.operator=(std::move(k)); }\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a queue's state assigned through its operator after a deferred submission", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n"
             "        { auto later = std::move(q.later); q.operator=({}); q.later = std::move(later); }\n"),
            ("a queue's state assigned through an index's operator after a deferred submission",
             "        q.later.pop_front();\n",
             "        q.later.pop_front();\n        qruns[queue].operator=({.later = std::move(q.later)});\n"),
            ("a queue's state's member set through an index by a qualified name", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n        qruns[queue].QueueRun::ahead_upto = 0;\n"),
            ("a job held whole as a present before the render thread's switch", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        if (j.kind == JOB_SUBMIT) held_present = std::move(j);\n        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a later submission resumed with the burst's value", "s.value, queue, false, s.turf_actor, 0, nullptr, true)",
             "std::max(s.value, burst_value), queue, false, s.turf_actor, 0, nullptr, true)"),
            ("the stopped submission resumed with the burst's value", "q.value, queue, false, q.turf_actor, q.cb, from, true)",
             "std::max(q.value, burst_value), queue, false, q.turf_actor, q.cb, from, true)"),
            ("a stopped submission's value raised to the burst's before its resume", "            q.waiting = false;\n",
             "            q.waiting = false;\n            q.value = std::max(q.value, burst_value);\n"),
            ("a later submission's value raised to the burst's before its resume", "        q.later.pop_front();\n",
             "        q.later.pop_front();\n        s.value = std::max(s.value, burst_value);\n"),
            ("a queue's stopped value raised through the table", "    for (bool moved = true; moved;) {",
             "    qruns[0].value = burst_value;\n    for (bool moved = true; moved;) {"),
            ("a queue's stopped value raised through a reference from the table", "    for (bool moved = true; moved;) {",
             "    { auto& v = qruns[0].value; v = burst_value; }\n    for (bool moved = true; moved;) {"),
            ("a queue's stopped value raised through a reference in schedule's walk", "                resume_queue(queue, false);\n",
             "                { auto& v = q.value; v = std::max(v, burst_value); }\n                resume_queue(queue, false);\n"),
            ("a queue's stopped value raised through a pointer in schedule's walk", "                resume_queue(queue, false);\n",
             "                { uint64_t* v = &q.value; *v = std::max(*v, burst_value); }\n                resume_queue(queue, false);\n"),
            ("a submit job sent down the present's path", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        if (present_held && j.kind == JOB_SUBMIT) j.kind = JOB_PRESENT;\n        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a submit job sent down the present's path through a reference", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        { auto& k = j.kind; if (present_held && k == JOB_SUBMIT) k = JOB_PRESENT; }\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("an alias of the table after a // in a string literal", "    for (bool moved = true; moved;) {",
             "    logf(\"vk: see https://example\"); { auto& r = qruns[0]; r = {}; }\n    for (bool moved = true; moved;) {"),
            ("a queue's stopped value raised through parentheses in schedule's walk", "                resume_queue(queue, false);\n",
             "                (q.value) = std::max(q.value, burst_value);\n                resume_queue(queue, false);\n"),
            ("a queue's stopped value raised through a pointer taken in parentheses", "                resume_queue(queue, false);\n",
             "                { uint64_t* v = &(q.value); *v = std::max(*v, burst_value); }\n                resume_queue(queue, false);\n"),
            ("a submit job sent down the present's path through parentheses", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        if (present_held && j.kind == JOB_SUBMIT) (j.kind) = JOB_PRESENT;\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("an alias of the table after a wide character literal holding a quote and a // in a string literal",
             "    for (bool moved = true; moved;) {",
             "    if (L'\"' != 0) logf(\"vk: see https://example\"); { auto& r = qruns[0]; r = {}; }\n"
             "    for (bool moved = true; moved;) {"),
            ("a submit job sent down the present's path through parentheses right after an if's",
             "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        if (present_held && j.kind == JOB_SUBMIT)(j.kind) = JOB_PRESENT;\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a queue's stopped value raised through a reference made with parentheses in schedule's walk",
             "                resume_queue(queue, false);\n",
             "                { uint64_t& v(q.value); v = burst_value; }\n                resume_queue(queue, false);\n"),
            ("a submit job's kind set through a reference made with parentheses", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        { auto& k(j.kind); if (present_held && k == JOB_SUBMIT) k = JOB_PRESENT; }\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a queue's walk mark made past every value", "uint64_t ahead_upto = 0;", "uint64_t ahead_upto = UINT64_MAX;"),
            ("a submit job dropped by the idle branch's continue while a present is held",
             "        if (!have) {\n            if (present_held) {",
             "        if (!have || (present_held && j.kind == JOB_SUBMIT)) {\n            if (present_held) {"),
            ("a queue's stopped value shifted in schedule's walk", "                resume_queue(queue, false);\n",
             "                q.value <<= 1;\n                resume_queue(queue, false);\n"),
            ("the render thread's switch under an if: no submit job while a present is held",
             "        switch (j.kind) {\n        case JOB_SUBMIT:",
             "        if (!present_held || j.kind != JOB_SUBMIT) switch (j.kind) {\n        case JOB_SUBMIT:"),
            ("a submit job skipped by a continue while a present is held", "        switch (j.kind) {\n        case JOB_SUBMIT:",
             "        if (present_held && j.kind == JOB_SUBMIT) continue;\n        switch (j.kind) {\n        case JOB_SUBMIT:"),
            ("the render thread left by a return at a submit job while a present is held",
             "        switch (j.kind) {\n        case JOB_SUBMIT:",
             "        if (present_held && j.kind == JOB_SUBMIT) return;\n        switch (j.kind) {\n        case JOB_SUBMIT:"),
            ("the render thread's loop left by a break at a submit job while a present is held",
             "        switch (j.kind) {\n        case JOB_SUBMIT:",
             "        if (present_held && j.kind == JOB_SUBMIT) break;\n        switch (j.kind) {\n        case JOB_SUBMIT:"),
            ("a goto past the render thread's switch", "        switch (j.kind) {\n        case JOB_SUBMIT:",
             "        if (present_held && j.kind == JOB_SUBMIT) goto job_done;\n        switch (j.kind) {\n        case JOB_SUBMIT:"),
            ("a queue's stopped value raised through a pointer made with braces in schedule's walk",
             "                resume_queue(queue, false);\n",
             "                { uint64_t* v{&q.value}; *v = burst_value; }\n                resume_queue(queue, false);\n"),
            ("a queue's stopped value raised through a pointer cast in schedule's walk", "                resume_queue(queue, false);\n",
             "                { auto* v = (uint64_t*)&q.value; *v = burst_value; }\n                resume_queue(queue, false);\n"),
            ("a queue's stopped value raised through std::addressof in schedule's walk", "                resume_queue(queue, false);\n",
             "                { uint64_t* v = std::addressof(q.value); *v = burst_value; }\n                resume_queue(queue, false);\n"),
            ("a queue's stopped value raised through a forwarding reference in schedule's walk",
             "                resume_queue(queue, false);\n",
             "                { auto&& v = q.value; v = burst_value; }\n                resume_queue(queue, false);\n"),
            ("a submit job's kind set through a pointer taken after a ?", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        { auto* k = present_held ? &j.kind : nullptr; if (k && *k == JOB_SUBMIT) *k = JOB_PRESENT; }\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a job moved out and back with its handles compacted", "        if (j.kind == JOB_SUBMIT) fa_window = {};",
             "        { Job k = std::move(j); std::erase(k.handles, 0); j = std::move(k); }\n"
             "        if (j.kind == JOB_SUBMIT) fa_window = {};"),
            ("a job's handles compacted in the queue before job_wait's move",
             "if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();",
             "if (have) std::erase(q_jobs.front().handles, 0);\n    if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();"),
            ("the queue's front taken by reference in job_wait",
             "if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();",
             "if (have) { Job& f = q_jobs.front(); f.occ_listed = false; }\n    if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();"),
            ("a job's list cleared in the queue before job_wait's move (a qualified name)",
             "if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();",
             "if (have) q_jobs.front().Job::occ_list.clear();\n    if (have) j = std::move(q_jobs.front()), q_jobs.pop_front();"),
            ("the offset masked to 32 bits after the list's push", "occ_list->push_back(addr);\n",
             "occ_list->push_back(addr);\n            if (occ_list) (*occ_list)[occ_list->size() - 2] &= 0xffffffffu;\n"),
            ("the offset cut to 32 bits", "occ_list->push_back((uint64_t)(o - base))", "occ_list->push_back((uint32_t)(o - base))"),
            ("submit_job's list dropped before run_submit",
             "    run_submit(handles.data(), (int)handles.size(), value, queue, true, turf_actor, 0, nullptr, may_stop, occ_list);",
             "    occ_list = nullptr;\n"
             "    run_submit(handles.data(), (int)handles.size(), value, queue, true, turf_actor, 0, nullptr, may_stop, occ_list);"),
            ("the render thread's submit_job and give-back only for a queue",
             "            submit_job(j.handles, j.value, j.queue, j.turf_actor, j.occ_listed ? &j.occ_list : nullptr);\n"
             "            occ_list_give(j.occ_list);\n",
             "            if (j.queue) {\n"
             "            submit_job(j.handles, j.value, j.queue, j.turf_actor, j.occ_listed ? &j.occ_list : nullptr);\n"
             "            occ_list_give(j.occ_list);\n            }\n"),
            ("run_submit's command buffer reset before the first stop's walk", "        if (value > q.ahead_upto) {   // (longshot",
             "        cb = 0;\n        if (value > q.ahead_upto) {   // (longshot"),
            ("run_submit's list replaced at its start", "    ReplayPin pin;\n    SlowWatch slow(\"submit\");",
             "    static const std::vector<uint64_t> none;\n    occ_list = &none;\n    ReplayPin pin;\n    SlowWatch slow(\"submit\");"),
            ("run_submit's offset reset after the replay", "    if (stop) {\n        QueueRun& q = qruns[queue];",
             "    p = nullptr;\n    if (stop) {\n        QueueRun& q = qruns[queue];"),
            ("run_submit's command buffer reset before the replay", "    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;",
             "    cb = 0;\n    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;"),
            ("run_submit's command buffer taken by reference before the replay",
             "    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;",
             "    int& at = cb;\n    (void)at;\n    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;"),
            ("submit_job's stopped queue only with a list", "    if (it != qruns.end() && it->second.blocked()) {",
             "    if (occ_list) if (it != qruns.end() && it->second.blocked()) {"),
            ("submit_job's stopped queue in an else", "    if (it != qruns.end() && it->second.blocked()) {",
             "    if (!occ_list) {} else if (it != qruns.end() && it->second.blocked()) {"),
            ("submit_job's stopped queue's test joined with the list", "    if (it != qruns.end() && it->second.blocked()) {",
             "    if (it != qruns.end() && it->second.blocked() && occ_list) {"),
            ("submit_job's stopped queue only with a list, braced", wblock(replay, "if (it != qruns.end() && it->second.blocked()) {"),
             "if (occ_list) {\n    " + wblock(replay, "if (it != qruns.end() && it->second.blocked()) {") + "\n    }"),
            ("run_submit's first stop's walk only with a list", "        if (value > q.ahead_upto) {",
             "        if (occ_list && value > q.ahead_upto) {"),
            ("run_submit's first stop's block under an if", "        if (value > q.ahead_upto) {   // (longshot",
             "        if (occ_list) if (value > q.ahead_upto) {   // (longshot"),
            ("run_submit's stop block under an if", "    if (stop) {\n        QueueRun& q = qruns[queue];",
             "    if (stop && occ_list) {\n        QueueRun& q = qruns[queue];"),
            ("run_submit's null handles dropped before the replay", "    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;",
             "    std::vector<uint64_t> kept;\n    for (int i = 0; i < n; i++) if (handles[i]) kept.push_back(handles[i]);\n"
             "    handles = kept.data(), n = (int)kept.size();\n"
             "    VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop = nullptr;"),
            ("the job's null handles dropped after the list", "    j.handles.assign(handles, handles + std::max(n, 0));\n",
             "    j.handles.assign(handles, handles + std::max(n, 0));\n    std::erase(j.handles, 0);\n"),
            ("the job's handles copied without the nulls", "    j.handles.assign(handles, handles + std::max(n, 0));\n",
             "    for (int i = 0; i < n; i++) if (handles[i]) j.handles.push_back(handles[i]);\n"),
            ("submit_job's null handles dropped", "    if (may_stop) burst_begin(value);",
             "    std::erase(handles, 0);\n    if (may_stop) burst_begin(value);"),
            ("the render thread's null handles dropped", "            submit_job(j.handles, j.value,",
             "            std::erase(j.handles, 0);\n            submit_job(j.handles, j.value,"),
            ("submit_job's walk only with a list", "        occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);",
             "        if (occ_list) occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);"),
            ("submit_job's walk only with a list, braced", "        occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list);",
             "        if (occ_list) { occ_visible_ahead(handles.data(), (int)handles.size(), 0, nullptr, occ_list); }"),
            ("run_submit's walk only with a list", "            occ_visible_ahead(handles, n, cb, stop, occ_list);",
             "            if (occ_list) occ_visible_ahead(handles, n, cb, stop, occ_list);"),
            ("run_submit's walk only with a list, braced", "            occ_visible_ahead(handles, n, cb, stop, occ_list);",
             "            if (occ_list) {\n                occ_visible_ahead(handles, n, cb, stop, occ_list);\n            }"),
            ("run_submit's walk in an else", "            occ_visible_ahead(handles, n, cb, stop, occ_list);",
             "            if (!occ_list) {} else occ_visible_ahead(handles, n, cb, stop, occ_list);")):
        for src in (replay, respaced):   # (its place found however the source spaces it: the source as it is, and spaced otherwise)
            found = list(re.finditer(loose(old), src))
            assert found, what
            broken = src[:found[0].start()] + new + src[found[0].end():]
            try:
                check_wiring(broken)
                sys.exit("FAIL: the wiring check passed with %s" % what)
            except AssertionError:
                pass
    # (the present held moved before the render thread's switch, still behind cpu_wait_unmet: caught)
    moved, n1 = re.subn(loose("held_present = std::move(j), present_held = deferred = true,"), "present_held = deferred = true,",
                        replay, count=1)
    moved, n2 = re.subn(loose("switch (j.kind) { case JOB_SUBMIT:"), lambda m: "if (cpu_wait_unmet()) { held_present = "
                        "std::move(j), present_held = deferred = true, present_held_at = bh_now(); }\n        " + m.group(0),
                        moved, count=1)
    assert n1 == n2 == 1
    try:
        check_wiring(moved)
        sys.exit("FAIL: the wiring check passed a present held before the render thread's switch")
    except AssertionError:
        pass
    for old, new in (("if (it != qruns.end() && it->second.blocked()) {", "if (it!=qruns.end()&&it->second.blocked()){"),
                     ("    if (stop) {\n        QueueRun& q", "    if(stop){\n        QueueRun& q"),
                     ("bool run_submit(const uint64_t* handles,", "bool run_submit (const uint64_t *handles,"),
                     ("VkCommandBuffer cmd = rec_cur->cmd;\n    const uint8_t* stop", "VkCommandBuffer cmd=rec_cur->cmd;\n    const uint8_t* stop"),
                     ("void submit_q(const uint64_t* handles, int n, uint64_t queue) {",
                      "void submit_q(const uint64_t *handles, int n, uint64_t queue){"),
                     ("    std::lock_guard lk(submit_order_mu);\n    Job j{JOB_SUBMIT};", "    std::lock_guard lk (submit_order_mu);\n    Job j{JOB_SUBMIT};"),
                     ("    std::lock_guard lk(submit_order_mu);\n    Job j{JOB_SUBMIT};", "    std::lock_guard/**/lk(submit_order_mu);\n    Job j{JOB_SUBMIT};"),
                     ("        case JOB_SUBMIT:\n", "        case JOB_SUBMIT :\n")):
        found = list(re.finditer(loose(old), replay))   # (the control's own place found however the source spaces it)
        assert len(found) == 1, old
        check_wiring(replay[:found[0].start()] + new + replay[found[0].end():])   # (the same code spaced otherwise: passes)
    print("PASS: the wiring: submit_job exactly (its list dropped before run_submit: caught), the render thread's submit "
          "job exactly (submit_job and the give-back under an if: caught), the cuts found however spaced (seven controls); "
          "run_submit whole exactly (its list replaced at its start, the stop's command buffer or offset reset, "
          "its place reset or taken by reference before its replay: caught); submit_job's stopped queue "
          "exactly, in no condition (an if, braced or not, an else, its test joined with the list: caught); "
          "run_submit replays its handles as given, its stop and first-stop walk in no condition "
          "(an if around either, the handles compacted: caught); the submit_job call joined to the line before still found "
          "(a blank line between or not); "
          "submit_q's threaded half exactly, the job's handles never compacted (dropped after the list, "
          "copied without the nulls, in submit_job, on the render thread: caught); bh_note_waits exactly (a 32-bit mask "
          "after the push caught); a job's list named as a member only where pinned (a qualified clear in the queue "
          "caught); the queue's jobs touched only by reads, job_wait's move and pop and enqueue's push (a job's handles "
          "compacted in the queue, its front taken by reference: caught); each control's place found however spaced, "
          "and the controls run again over the source spaced otherwise; a queue's state never made anew, erased or "
          "assigned whole, nor aliased (after a deferred submission, in schedule, through the table, a reference from it, "
          "a walk by reference or a lookup, an index's operator or qualified member: caught); "
          "a job named whole only where made, waited for or moved (an alias, a "
          "pointer, a move out and back, its handles by a qualified name, an operator called on it or on a queue's state, "
          "held as a present before the switch, the present job's guarded hold moved before it, a submit job's kind made a "
          "present's, directly or through a reference: caught); resume_queue exactly, a queue's stopped value set only at "
          "run_submit's stop (the burst's for either, through the table, a reference or a pointer: caught); the table "
          "indexed only by drain's read; comments stripped with string and character literals kept whole (an alias after a // in a "
          "string or after a wide character literal: caught); a write read through parentheses, after an if's too, and a "
          "reference made with them an alias (caught); "
          "an address taken after a brace, through a cast or by std::addressof, a job's after a ?, and a forwarding "
          "reference, aliases (caught); QueueRun exactly (ahead_upto made past every value: caught); the render thread's "
          "switch at its loop's top level, the loop restarted only with no job, never left (the switch under an if, a "
          "submit job skipped by a continue, a return, a break, a goto: caught); a comment between two words a space; the test's own places found however spaced; listed at the render thread's submit, handed to submit_job, run_submit's stop (ahead_upto "
          "marked after it), given back; nothing else touches a job's list; job_wait moves the whole job, submit_job's stopped "
          "queue marked after its list, the offset 64 bits, enqueue moves the whole job, no list with the queries switched off, asked without making the pool, ahead_upto never lowered (a list cleared before submit_job, a missing ahead_upto in either "
          "place, either walk under an if (with or without braces) or an else, a job's fields copied but its list, a 32-bit offset caught; the same code spelled or wrapped otherwise passes)")


if __name__ == "__main__":
    main()
