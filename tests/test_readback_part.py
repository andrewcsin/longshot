"""A CPU read of GPU results waits for the part of the submission that writes its pages back, and looks at the stopped
queues first only when the CPU has signalled an event since they were last looked at (gpu/vk/vk_replay.cpp's invalidate).

A submission is recorded in parts (maybe_split, ~120 draws each); each part's end copies back, from the mirrors, what the
GPU wrote in it (memory_end_submission). Since a submission's value maps to its last part's recording (issue 997,
tests/test_value_rec_last_part.py) a readback waited for the GPU's whole submission, whichever part held its pages, and
before that it took sync_order_mu whenever any queue was stopped, behind the presenting thread's replay and present. In
Hyrule Field one job thread a frame was blocked 5.5 ms that way (0.1 ms before), the game's other job threads polling
meanwhile. The statements are cut from the source and run against stand-ins for the timeline wait and the queues:

  - the page table keeps each page's part with its value: a mirror write-back's part, 0 for a page written in place;
  - submit_recording maps a part to its recording, on the recordings' timeline;
  - the readback waits for the newest part of its pages; for the submission's last part (as before) when a page was
    written in place and that submission is not done, or when the map has no such part; a part noted and not yet
    submitted (the replay's thread is between its write-back and its submit) is waited for, 250 ms at most;
  - a readback takes the look at the stopped queues after a CPU signal nobody has looked at since, also one made while a
    look was under way; every time while a queue is stopped at an event nobody has set (its value is guest memory's,
    where a store meets the wait with no signal); and not otherwise;
  - the part wait gives way to the last part when a part after the range's own reads guest memory in place (a pool
    with no mirror, a mirror's pages no capture holds): vk_memory.cpp notes each such read;
  - when the late pages' GPU fix cannot apply, a capture falls back to the same guarded part wait
    (RX_VK_CAPTURE_WAIT_PART): capture_make keeps the newest mirror part and the newest direct-write value, including an
    older direct write replaced in wb_parts; else, off the submitting thread's ordered replay and with the switch off, it
    waits for the value. A part wait that times out says the part's own count (its recording, the recordings' timeline)
    and the submissions' timeline apart, and is said as a lost device by the wait instead when the device is lost;
  - a range RX_VK_READBACK_LATE names (readback_late.h: its writer is the newest submission, or its size) is read without
    its wait, and every other range waits as before.

python -I -B tests/test_readback_part.py [--cxx g++]
"""
import argparse
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (tests/srccut.py: python -I leaves this folder off the path)
import srccut   # noqa: E402


def block(text, marker):
    """the text from marker to the brace that closes its first '{'"""
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def between(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start) + len(last)]


FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "readback_late.h"
#include "page_marks.h"   // (wb_ever, which wb_pages_note marks: invalidate_quick)
using mkwvk::PageMarks;
constexpr uint64_t kPageShift = 12, kChunkPages = 16, kPages = 64;
[[maybe_unused]] static bool env_on(const char*) { return false; }   // (nothing the check cuts reads a switch now)
namespace {
/* PAGES */
static int failures;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

// ---- the recordings' timeline, as submit_recording keeps it ----
struct Recording { uint64_t value = 0, part = 0; };
struct Dev { int device = 0; } dev;
using VkSemaphore = int;
VkSemaphore rec_timeline = 1;
std::mutex rec_map_mu;
std::map<uint64_t, uint64_t> value_rec, part_rec;
std::condition_variable rec_map_cv;
std::vector<uint64_t> rec_open_values;
static void note(Recording& r, uint64_t seq) {
    /* BOOKKEEPING */
}
static bool per_queue_off;
static bool per_queue_fences_off() { return per_queue_off; }
static uint64_t waited_seq;   // (the recording the last wait was for; 0: none)
// (the wait's result on the recordings' timeline, as vk_replay.cpp keeps it: VK_SUCCESS unless a check sets another)
using VkResult = int;
constexpr VkResult VK_SUCCESS = 0, VK_TIMEOUT = 2, VK_ERROR_DEVICE_LOST = -4;
thread_local VkResult wait_rec_result = VK_SUCCESS;
static VkResult wait_status = VK_SUCCESS;
static void wait_rec_seq(uint64_t seq, uint64_t, int* ok) { waited_seq = seq, wait_rec_result = wait_status, *ok = wait_status == VK_SUCCESS; }
static uint64_t recording_done;   // (the recordings' timeline's counter)
static int vkGetSemaphoreCounterValue(int, VkSemaphore, uint64_t* value) { *value = recording_done; return VK_SUCCESS; }
/* WAITS */

// ---- invalidate's choice of a wait ----
static uint64_t done_value;   // (the GPU's progress, as completed())
static uint64_t completed() { return done_value; }
static int waited_whole_value;   // (readback_wait_value: the main timeline, every queue's work)
static bool replay_behind() { return false; }
static void wait_queue_empty() {}
static bool readback_wait_value(uint64_t) { waited_whole_value++; return true; }
static const bool unforced = true;
static const bool behind = false;          // (RX_VK_ASYNC=1, the render thread: not here)
static void readback_fell_back(int = 0) {}
static uint64_t in_place_part;   // (the newest part that reads guest memory in place, as vk_memory.cpp keeps it)
static uint64_t memory_in_place_part() { return in_place_part; }
static int held_back;
static int in_place;   // (the waits for a whole submission whose pages were written in place, part 0)
static uint64_t fence_handed;             // (the newest value handed out, as fence() when the readback begins)
static readback_late::Rules late_rules;   // (RX_VK_READBACK_LATE: none set, until the checks of it)
static bool readback_late_wanted(uint64_t size, bool newest) { return readback_late::wanted(late_rules, size, newest); }
// (RX_VK_READBACK_EARLY, off here: tests/test_readback_early.py checks its wait)
static bool readback_early_on() { return false; }
static bool early_check_on() { return false; }
static void early_check_read(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, bool) {}
static void memory_rb_waited(uint64_t, uint64_t) {}
static uint64_t memory_in_place_writer_part(uint64_t, uint64_t, uint64_t) { return 0; }
static bool early_recorded_wait(uint64_t, double* ms) { *ms = 0; return true; }
static std::atomic<int64_t> st_early_waits{0}, st_early_ns{0}, st_early_whole{0}, st_early_rec{0}, st_early_rec_ns{0}, st_early_rec_late{0};
struct Host { uint64_t gpu_guest(uint64_t g) const { return g; } };
static Host host_v;
static Host* host = &host_v;
// (RX_VK_LOG_RB_WRITERS: its wait for the last writer's part, counted)
struct RbDiag {};
static bool diag_on;
static int diag_waits;
static bool rb_writers_on() { return diag_on; }
static bool rb_probe_only() { return false; }   // (RX_VK_LOG_RB_WRITERS=2: the release probe alone, no wait)
static void rb_diag_wait(uint64_t, uint64_t, RbDiag&, uint64_t, uint64_t, bool) { diag_waits++; }
/// what a readback of [guest, guest + size) waits for: the recording (0: none)
static uint64_t readback(uint64_t guest, uint64_t size) {
    bool w = false;
    waited_seq = 0;
    uint64_t part = 0, whole = 0;
    const uint64_t v = memory_writeback_value(guest, size, nullptr, &part, &whole);
    const uint64_t f0 = fence_handed, gpu = guest;
    RbDiag rbd;
    /* CHOICE */
    (void)w;
    return waited_seq;
}

// ---- a capture's late-page fallback: capture_make's bookkeeping and vk_replay.cpp's guarded wait ----
static bool async_replay, sync_waits = true;
static bool async_on() { return async_replay; }
static bool sync_waits_on() { return sync_waits; }
static VkSemaphore timeline = 1;
static char last_log[512];   // (the last line said: the capture's timed-out part wait)
static void logf(const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::vsnprintf(last_log, sizeof last_log, f, a);
    va_end(a);
}
struct LateCapture {
    std::vector<uint32_t> late;
    std::vector<uint64_t> late_pv;   // (each late page's write-back: RX_VK_LATE_DEFER)
    uint64_t late_value = 0, late_part = 0, late_whole = 0;
};
struct Late { uint64_t value, part, whole; size_t pages; };
/// what a capture of these pages keeps of the ones a submission not done yet writes back
static Late late_of(std::vector<uint32_t> pages) {
    LateCapture capture, *c = &capture;
    const int cap_wait = 2;
    const uint64_t done = completed();
    uint64_t v = 0, v_part = 0, v_whole = 0;
    for (int64_t i = 0; i < (int64_t)pages.size(); i++) {
        const uint64_t pv = wb_pages.get(pages[i]);
        /* LATE */
    }
    return {v, v_part, v_whole, capture.late.size()};
}
/* CAPTURE_WAIT */
static bool capture_parts = true;
static bool capture_wait_part_on() { return capture_parts; }
static uint64_t capture_waited_value;
static void vk_timeline_wait(uint64_t value) { capture_waited_value = value; }
static void capture_take_wait(const Late& late) {
    LateCapture capture;
    capture.late_value = late.value, capture.late_part = late.part, capture.late_whole = late.whole;
    LateCapture* c = &capture;
    waited_seq = 0, capture_waited_value = 0;
    const uint64_t wait = c->late_value;   // (take_capture's: nothing left to its reads, RX_VK_LATE_DEFER)
    /* CAPTURE_CHOICE */
}

// ---- the look at the stopped queues ----
struct QueueRun { bool waiting = false; const uint8_t* p = nullptr; };
std::map<uint64_t, QueueRun> qruns;
std::atomic<int> blocked_n{0};
/* COUNTERS */
#include <unordered_map>
std::unordered_map<uint64_t, uint32_t> ev_values;   // (the events the stream or nvnEventSignal has set)
struct WaitEvent { uint64_t gpu; };
static WaitEvent wait_at(const uint8_t* p) { return {*reinterpret_cast<const uint64_t*>(p)}; }
/* MEMORY_EVENT */
// (a burst: one recording for a submission's piece and what it lets on, finished at the burst's end)
std::mutex replay_mu;
bool burst_open = false;
uint64_t burst_value = 0;
int* rec_cur = nullptr;
static int unsettled_while_finishing;
static void finish_recording(uint64_t) {   // (ends the recording: its pages are noted and it is submitted in here)
    rec_cur = nullptr;
    unsettled_while_finishing += ev_cpu_settled.load() != ev_cpu_signals.load();
}
static void rb_span_close() {}   // (RX_VK_LOG_RB_WRITERS's span: tests/test_readback_early.py)
static int looks, signal_during_look;
static void cpu_signal() { ev_cpu_signals.fetch_add(1, std::memory_order_release); }
static bool wait_met_at(const uint8_t*) {
    if (signal_during_look) signal_during_look = 0, cpu_signal();   // (the game's thread signals while the queues are looked at)
    return false;
}
static void resume_queue(uint64_t, bool) {}
/* SCHEDULE */
/* BURST_END */
static void sync_settle() { looks++; schedule(); }
/* SETTLE */

int main() {
    const uint64_t P = 4096;
    // submission 10 in three parts (parts 1-3, recordings 1-3): page 1 written back in part 1, page 2 in part 3
    Recording a{10, 1}, b{10, 2}, c{10, 3};
    wb_pages_note(1 * P, 2 * P, 10, 1);
    note(a, 1);
    note(b, 2);
    wb_pages_note(2 * P, 3 * P, 10, 3);
    rec_open_values.push_back(10);
    note(c, 3);
    check(value_rec[10] == 3 && part_rec[1] == 1 && part_rec[3] == 3, "a value maps to its last part, a part to its own recording");
    done_value = 9;
    check(readback(1 * P, 64) == 1, "a range written back in the first part waits for that part, not the last");
    check(readback(2 * P, 64) == 3, "a range written back in the last part waits for the last");
    check(readback(1 * P + 4000, 200) == 3, "a range over both pages waits for the newer part");
    check(waited_whole_value == 0, "none of them waits for every queue's work");
    done_value = 10;
    check(readback(1 * P, 64) == 0, "nothing is waited for once the submission is done");
    // submission 11: page 3 written in place (no mirror): the whole submission, its last part
    Recording d{11, 4}, e{11, 5};
    wb_pages_note(3 * P, 4 * P, 11, 0);
    wb_pages_note(4 * P, 5 * P, 11, 4);
    note(d, 4);
    rec_open_values.push_back(11);
    note(e, 5);
    in_place = 0;
    check(readback(3 * P, 64) == 5, "a range written in place waits for its submission's last part");
    check(readback(3 * P, 2 * P) == 5, "and so does a range with a page written in place and one written back from a mirror");
    check(in_place == 1, "the readback line counts the range written in place (no mirror: part 0) as a wait for its whole "
          "submission, and not the range with a mirror's page (its part known)");
    check(readback(4 * P, 64) == 4, "the mirror's page alone waits for its part");
    // a page written back from a mirror, then written in place by a later submission: the part is gone with the value
    wb_pages_note(1 * P, 2 * P, 12, 0);
    uint64_t part = 9, whole = 0;
    check(memory_writeback_value(1 * P, 64, nullptr, &part, &whole) == 12 && part == 0 && whole == 12,
          "a write in place replaces the page's part with its value");
    // a page written in place by a submission that is done, then written back from a mirror: the part
    done_value = 11;
    wb_pages_note(3 * P, 4 * P, 13, 6);
    Recording f{13, 6};
    rec_open_values.push_back(13);
    {   // (its pages are noted at its end, on the replay's thread, just before its submit: a read in between waits for that)
        std::thread replay([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            note(f, 6);
        });
        check(readback(3 * P, 64) == 6 && waited_whole_value == 0, "a part noted and not submitted yet: the read waits for its submit, then for it");
        replay.join();
    }
    check(readback(3 * P, 64) == 6, "and for its recording once it is submitted");
    wb_pages_note(5 * P, 6 * P, 13, 5);   // (part 5 is in the map; were it not, with part 6 in, it would never come)
    part_rec.erase(5);
    check(readback(5 * P, 64) == 6 && waited_whole_value == 0, "a part the map no longer has: its submission's last part, as before, at once");
    wb_pages_note(6 * P, 7 * P, 14, 7);   // (a part that is never submitted: given up after 250 ms)
    const auto t0 = std::chrono::steady_clock::now();
    check(readback(6 * P, 64) == 0 && waited_whole_value == 1, "a part that never comes: every queue's work, as before");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    check(ms >= 200 && ms < 2000, "after 250 ms");
    check(readback(3 * P, 2 * P) == 6, "an older in-place write that is done does not bring the whole wait back");
    check(!wait_recorded_part(0, 0, nullptr) && !wait_recorded_part(99, 0, nullptr), "no part, or one not known: no wait made");
    // a part after the range's own reads guest memory in place (a pool with no mirror, a mirror's pages from no capture):
    // the game, let go after the range's part, would write what that part still reads. The last part, as before
    done_value = 10;
    held_back = 0, in_place = 0;
    in_place_part = 4;
    check(readback(4 * P, 64) == 4 && held_back == 0, "guest memory read in place in the range's own part: that part is enough");
    in_place_part = 5;
    check(readback(4 * P, 64) == 5 && held_back == 1, "guest memory read in place in a later part: the submission's last part");
    check(in_place == 0, "a range in a part of its own (not written in place) counted as a whole-submission wait");
    in_place_part = 0;
    // RX_VK_READBACK_LATE: a range the rule names is read without its wait, the others wait as before (page 4: value 11)
    late_rules = readback_late::parse("newest");
    fence_handed = 11;
    check(readback(4 * P, 64) == 0, "newest: a range the newest submission writes is read without its wait");
    fence_handed = 12;
    check(readback(4 * P, 64) == 4, "newest: a range an older submission writes still waits for its part");
    late_rules = readback_late::parse("40");
    check(readback(4 * P, 0x40) == 0 && readback(4 * P, 0x20) == 4, "a size: the ranges of that size are read without their wait, no other");
    diag_on = true;   // (RX_VK_LOG_RB_WRITERS: its wait comes after the late rule, and never for a late read)
    late_rules = readback_late::parse("newest");
    fence_handed = 11;
    check(readback(4 * P, 64) == 0 && diag_waits == 0, "the diagnostics add no wait to a range read late");
    late_rules = readback_late::parse(nullptr);
    fence_handed = 11;
    check(readback(4 * P, 64) == 4 && diag_waits == 1, "no rule: the wait, as before, the diagnostics' first");
    diag_on = false;

    // a capture's late-page fallback: the newest mirror part, unless a direct-write submission is still pending, even
    // when its page has since been written back from a mirror (wb_direct keeps what wb_parts no longer has)
    {
        Late l = late_of({4});
        check(l.value == 11 && l.part == 4 && l.whole == 0 && l.pages == 1, "a late page written back from a mirror: its value and its part");
        l = late_of({2, 4});
        check(l.value == 11 && l.part == 4 && l.pages == 1, "a page whose submission is done is not late, and its part is not waited for");
        l = late_of({4, 3});
        check(l.value == 13 && l.part == 6 && l.whole == 11 && l.pages == 2,
              "of several late pages, the newest part and an older direct-write value replaced in wb_parts");
        l = late_of({1, 4});
        check(l.value == 12 && l.part == 4 && l.whole == 12, "a late page written in place has no part: its value is kept apart");
        waited_seq = 0;
        check(vk_timeline_wait_part(4, 0) && waited_seq == 4, "a capture waits for the recording of its late pages' part");
        waited_seq = 0;
        check(!vk_timeline_wait_part(0, 12) && waited_seq == 0, "late pages written in place only: no part to wait for (the value, as before)");
        check(!vk_timeline_wait_part(4, 12) && waited_seq == 0, "a late page written in place by a submission not done: the value, as before");
        done_value = 12;
        check(vk_timeline_wait_part(4, 12) && waited_seq == 4, "that submission done: the part");
        done_value = 10;
        waited_seq = 0, in_place_part = 5;
        check(!vk_timeline_wait_part(4, 0) && waited_seq == 0, "a part after it reads or writes guest memory in place: the value, as before");
        in_place_part = 4;
        check(vk_timeline_wait_part(4, 0) && waited_seq == 4, "its own part doing so does not");
        in_place_part = 0, waited_seq = 0;
        check(!vk_timeline_wait_part(5, 0) && waited_seq == 0, "a part the map no longer has: the value, as before, at once");
        capture_take_wait(late_of({4}));
        check(waited_seq == 4 && capture_waited_value == 0, "taking a capture waits for its late page's own part");
        capture_parts = false;
        capture_take_wait(late_of({4}));
        check(waited_seq == 0 && capture_waited_value == 11, "capture part waits off (RX_VK_CAPTURE_WAIT_PART=0): its late page's submission is waited for");
        capture_parts = true;
        capture_take_wait(late_of({1, 4}));
        check(waited_seq == 0 && capture_waited_value == 12, "taking a capture with an unfinished in-place write waits for its value");
        capture_take_wait({11, 5, 0, 1});
        check(waited_seq == 0 && capture_waited_value == 11, "taking a capture whose part is no longer known waits for its value");
        async_replay = true;
        capture_take_wait(late_of({4}));
        check(waited_seq == 0 && capture_waited_value == 11, "the render thread's capture keeps its whole-value wait");
        async_replay = false, sync_waits = false;
        capture_take_wait(late_of({4}));
        check(waited_seq == 0 && capture_waited_value == 11, "unordered replay keeps the capture's whole-value wait");
        sync_waits = true, per_queue_off = true;
        capture_take_wait(late_of({4}));
        check(waited_seq == 0 && capture_waited_value == 11, "without per-queue fences the capture keeps its whole-value wait");
        per_queue_off = false, timeline = 0;
        capture_take_wait(late_of({4}));
        check(waited_seq == 0 && capture_waited_value == 11, "without a timeline the capture falls back to its value");
        timeline = 1;
        late_rules = readback_late::parse("newest,40");
        fence_handed = 11;
        check(readback(4 * P, 64) == 0, "the opted-in readback can skip the late page's wait");
        capture_take_wait(late_of({4}));
        check(waited_seq == 4 && capture_waited_value == 0, "the readback opt-in never skips a capture's snapshot wait");
        late_rules = readback_late::parse(nullptr);
        // a part the GPU has not reached in 250 ms: the line says the part's own count, the recording it maps to and the
        // recordings' timeline, apart from the submissions' timeline (parts are numbered by the recordings begun, values by
        // the submissions: two counts that never match)
        Recording g{15, 20};
        note(g, 7);
        wait_status = VK_TIMEOUT, recording_done = 6, last_log[0] = 0, waited_seq = 0;
        check(vk_timeline_wait_part(20, 0) && waited_seq == 7, "a part's wait that times out was still the part's recording's");
        check(std::strstr(last_log, "part 20 ") && std::strstr(last_log, "its recording 7,") &&
              std::strstr(last_log, "recordings' timeline at 6 (7 submitted)") && std::strstr(last_log, "submissions' timeline at 10"),
              "the timed-out part wait is said in the part's own count: its recording and how far that timeline is");
        wait_status = VK_ERROR_DEVICE_LOST, last_log[0] = 0;
        check(vk_timeline_wait_part(20, 0) && !last_log[0], "a lost device is said by the wait, not as a part wait that timed out");
        wait_status = VK_SUCCESS, recording_done = 0;
        part_rec.erase(20), value_rec.erase(15);
    }

    // the look at the stopped queues: only after a CPU signal nobody has looked at
    const uint64_t event = 0x1000;
    ev_values[event] = 1;   // (an event the stream has set: its value is the replay's, not memory's)
    qruns[1].waiting = true;
    qruns[1].p = reinterpret_cast<const uint8_t*>(&event);
    check(!waits_on_memory_event(), "a queue stopped at an event the stream has set does not wait on guest memory");
    check(!sync_settle_met() && looks == 0, "nothing stopped: no look");
    blocked_n = 1;
    check(!sync_settle_met() && looks == 0, "a queue stopped, no CPU signal since the last look: no look (its wait is not met)");
    cpu_signal();
    check(sync_settle_met() && looks == 1, "a CPU signal since: the readback looks");
    check(!sync_settle_met() && looks == 1, "and not again");
    cpu_signal();
    signal_during_look = 1;
    check(sync_settle_met() && looks == 2, "a signal, and another made while the queues are looked at");
    check(sync_settle_met() && looks == 3, "the one made during the look is still to be looked at");
    check(!sync_settle_met() && looks == 3, "then none");
    // a look taken in a burst counts only once the burst's recording is finished: until then its write-backs are not in
    // the page table, and a readback that found the counts equal would read the table without them (mooki000's finding)
    {
        int recording = 0;
        cpu_signal();
        burst_open = true, rec_cur = &recording;
        schedule();
        check(ev_cpu_settled.load() != ev_cpu_signals.load(), "a look in a burst is not counted while the burst's recording is open");
        burst_end();
        check(unsettled_while_finishing == 1, "nor while that recording is being finished");
        check(ev_cpu_settled.load() == ev_cpu_signals.load() && !burst_open, "it is counted at the burst's end");
        check(!sync_settle_met() && looks == 3, "and the readback then takes no look");
    }
    // an event neither the stream nor nvnEventSignal ever set: its value is guest memory's, a store there meets the wait
    // with no signal counted. While a queue is stopped at one the readback looks every time, as before
    ev_values.clear();
    check(waits_on_memory_event(), "a queue stopped at an event nobody has set waits on guest memory");
    ev_wait_in_memory = waits_on_memory_event();   // (as update_blocked stores it)
    check(sync_settle_met() && sync_settle_met() && looks == 5, "then the readback looks every time, with no signal");
    qruns[1].waiting = false;
    ev_wait_in_memory = waits_on_memory_event();
    check(!waits_on_memory_event() && !sync_settle_met() && looks == 5, "and no longer once that queue has gone on");
    if (failures) return 1;
    std::printf("PASS: a readback waits for the part that writes its pages back, and looks at the stopped queues only after a CPU signal\n");
    return 0;
}
"""


def default_cxx():
    """The C++ compiler with no --cxx: CXX, then the configured llvm-mingw (LONGSHOT_MINGW), then clang++, g++ or c++"""
    if os.environ.get("CXX"):
        return os.environ["CXX"]
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return os.path.join(mingw, "bin", name)
    return next(filter(None, map(shutil.which, ("clang++", "g++", "c++"))), "c++")


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@STUBS@
@FN@
int main(int, char** argv) {
    const long long first = (long long)(@CALL@);
#ifdef _WIN32
    _putenv_s(argv[1], argv[2]);
#else
    setenv(argv[1], argv[2], 1);
#endif
    const long long again = (long long)(@CALL@);   // (read once: the variable changed after the first read changes nothing)
    std::printf("%lld %lld\n", first, again);
    return 0;
}
"""
KILL_ON = ((None, 1), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: on; 0 or off: off; any other value: on)
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))   # (unset: off)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else v for v, _ in cases)))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    a.cxx = a.cxx or default_cxx()
    check_switch_read(a.cxx, "gpu/vk/vk_memory.cpp", "bool capture_wait_part_on() {", "capture_wait_part_on()", "RX_VK_CAPTURE_WAIT_PART", KILL_ON)
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    replay = (a.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    pages = memory[memory.index("std::mutex wb_pages_mu;"):memory.index("uint64_t memory_writeback_value(")]
    pages += block(memory, "uint64_t memory_writeback_value(")
    submit = replay[replay.index("void submit_recording("):]
    bookkeeping = between(submit, "std::lock_guard mk(rec_map_mu);", "while (part_rec.size() > 8192) part_rec.erase(part_rec.begin());")
    assert len(bookkeeping) < 3000, "the bookkeeping must be in submit_recording's rec_timeline block"
    # Match the definition, not the forward declaration used by vk_timeline_wait.
    waits = block(replay, "bool wait_recorded(uint64_t f, uint64_t timeout_ns, int* ok) {") + "\n" + block(replay, "bool wait_recorded_part(")
    inv = replay[replay.index("void invalidate(uint64_t gpu, uint64_t size) {"):]
    lookup = "const uint64_t v = memory_writeback_value(host->gpu_guest(gpu), size, nullptr, &part, &whole);"
    after = inv[inv.index(lookup):]
    marker = "if (pending && !late) {\n                int ok = 0;"
    choice = after[after.index("const bool pending = v > completed()"):after.index(marker)] + block(after, marker)
    assert "readback_late_wanted(size, newest)" in choice, "the readback's late rule is no longer asked before its wait"
    assert "rb_diag_wait(" not in inv[:inv.index("const bool pending = v > completed()")], \
        "RX_VK_LOG_RB_WRITERS's wait comes before the late rule: a read late would wait"
    assert "wait_recorded_part(part" in choice, "the readback no longer waits for its pages' part: update this test"
    # (the settle before the lookup goes through sync_settle_met with per-queue fences)
    before = inv[:inv.index(lookup)]
    assert "else if (sync_settle_met())" in before, "the readback's look at the stopped queues is no longer sync_settle_met's"
    counters = (between(replay, "std::atomic<uint64_t> ev_cpu_signals{0}", ";") + "\n" + between(replay, "std::atomic<bool> ev_wait_in_memory{", ";") +
                "\n" + between(replay, "uint64_t ev_looked = 0;", "bool ev_looked_any = false;"))
    blocked = block(replay, "void update_blocked() {")
    assert "ev_wait_in_memory.store(n && waits_on_memory_event()" in blocked, \
        "update_blocked no longer says whether a stopped queue waits on an event in guest memory"
    assert "const bool in_place_after = memory_in_place_part() > part;" in choice and "!in_place_after &&" in choice, \
        "the readback's part wait no longer gives way to guest memory read in place after its part"
    assert "if (!parted && !part) in_place++;" in choice and "(long long)held_back.exchange(0), (long long)in_place.exchange(0));" \
        in replay, "the readback line no longer counts the waits for a whole submission whose pages were written in place"
    memory_src = memory
    # every place the guest pool's own buffer is handed to the GPU to read: bound, copied from, or given out whole
    # (gpu_buffer: a texture unswizzled on the GPU, a texel buffer's view). The write-back's own copies into it, the
    # shadow's fill and the readback pages' refresh are the ones left out (the last with its reason, at note_in_place_read)
    noted = 0
    for site in ("return remember({p->buffer, off, size, 0});", "vkCmdCopyBuffer(upload_command_buffer(), p.buffer, p.mirror,",
                 "vkCmdCopyBuffer(upload_command_buffer(), p->buffer, p->mirror, 1, &all);",
                 "vkCmdCopyBuffer(upload_command_buffer(), p->buffer, p->mirror, (uint32_t)parts.size(), parts.data());",
                 "vkCmdCopyBuffer(up, p.buffer, p.mirror, (uint32_t)fill.size(), fill.data());",
                 "return {p->buffer, guest - p->lo, size, p->address + (guest - p->lo)};"):
        at = 0
        while (at := memory_src.find(site, at)) >= 0:
            assert "note_in_place_read(" in memory_src[max(0, at - 200):at], \
                "a read of guest memory in place is not noted for the readback's part wait: " + site
            at += 1
            noted += 1
    # (9: a sparse mirror's binding of a block with no memory, its first fill of the blocks with memory, and sparse_grow's fill)
    assert noted == 9, "the reads of guest memory in place have changed (%d found): look at each again" % noted
    import re
    sources = re.findall(r"vkCmdCopyBuffer\([^,]+, (?:p|pp)(?:->|\.)buffer, [^,]+", memory_src)
    assert len(sources) == 6, "a new copy out of a guest pool (%d found): is it noted for the readback's part wait?" % len(sources)
    assert memory_src.count("note_in_place_read(!mirror_upload);") == 2, \
        "a binding outside a recording's uploads must count for the next part (no part begun yet is the one that reads it)"
    refresh = block(memory_src, "bool memory_rb_refresh(VkCommandBuffer up) {")
    assert "not noted for the readback's part wait: see note_in_place_read" in refresh, \
        "memory_rb_refresh's copies out of guest memory: noted now, or their reason gone?"
    signal = block(replay, "void event_signal_queued(")
    assert signal.index("ev_cpu_pending.emplace_back") < signal.index("ev_cpu_signals.fetch_add"), \
        "a CPU signal must be counted after it is in the pending list (schedule's count comes before its tests)"
    # (the late pages' fallback: capture_make keeps the newest mirror part and pending direct-write value; the take's choice
    # goes through vk_replay.cpp's guarded wait, else waits for the value)
    make = memory[memory.index("std::unique_ptr<Capture> capture_make() {"):]
    late = block(make, "if (pv > done) {")
    assert "const uint64_t pp = wb_parts.get(pages[i]);" in late and "else v_whole = std::max(v_whole, pv);" in late, \
        "capture_make no longer keeps its late pages' part and in-place value"
    assert "c->late_value = v, c->late_part = v_part, c->late_whole = v_whole;" in make[:make.index("shadow_written(pages, n)")], \
        "capture_make no longer hands its late pages' part to the capture"
    assert "c->late_part = c->late_whole = 0;" in make[:make.index("captures_made++")], "a capture taken again keeps an old part"
    take = block(memory, "bool take_capture(")
    capture_choice = between(take, "const bool by_part = wait == c->late_value && capture_wait_part_on()",
                             "if (!by_part) vk_timeline_wait(wait);")
    assert 'env_on_or("RX_VK_CAPTURE_WAIT_PART", 1)' in block(memory, "bool capture_wait_part_on() {"), "the part wait's switch is gone"
    capture_wait = block(replay, "bool vk_timeline_wait_part(uint64_t part, uint64_t whole) {")
    fixture = (FIXTURE.replace("/* PAGES */", pages).replace("/* BOOKKEEPING */", bookkeeping).replace("/* WAITS */", waits)
               .replace("/* CHOICE */", choice).replace("/* COUNTERS */", counters)
               .replace("/* LATE */", late).replace("/* CAPTURE_WAIT */", capture_wait).replace("/* CAPTURE_CHOICE */", capture_choice)
               .replace("/* SCHEDULE */", block(replay, "void schedule() {"))
               .replace("/* SETTLE */", block(replay, "bool sync_settle_met() {"))
               .replace("/* MEMORY_EVENT */", block(replay, "bool waits_on_memory_event() {"))
               .replace("/* BURST_END */", block(replay, "void burst_end() {")))
    with tempfile.TemporaryDirectory(prefix="readback-part-") as temp:
        src = Path(temp) / "readback_part.cpp"
        exe = Path(temp) / "readback_part.exe"   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(a.source / "gpu/vk"), str(src),
                        "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=20)
        print(r.stdout, end="")
        raise SystemExit(r.returncode)


if __name__ == "__main__":
    main()
