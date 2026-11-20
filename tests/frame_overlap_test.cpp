// (tests/test_frame_overlap.py) gpu/vk/frame_overlap.h, compiled and run alone, in two parts:
//  - the counters (counters::run): what a recording did, the frames recorded whole, the GPU's time between two
//    recordings, and frame ahead's tally;
//  - HOS_NVN_FRAME_OVERLAP's rules over a made-up guest window (main, below).
//
// A model of OoT's frame as the host and the render thread see it, built from the header's own rules (take_now,
// sync_from_capture, note_now, hold_from, release, Ledger, Guard) and the renderer's mechanics as vk_memory.cpp has them:
// captures that copy the pages the CPU marked since the last one, takes that stamp them with a new generation, one mirrored
// pool whose syncs copy the dirty pages (a generation past the pool's) from the capture that took them or, failing that, from
// guest memory as the GPU finds them, write-backs noted by value in a page table the game's readbacks read.
//
// Each frame k (b = k & 1, two of everything in turn, as the game's two syncs and two events):
//  A  the CPU resets event b to 0 (the frame's command buffer starts with a GPU wait for it to be 1);
//  B  the main thread writes the frame's double-buffered pages (four, and the light grid's draw-phase value);
//  C  its submit S1 (three parts: the first waits for event b): a capture;
//  D  it writes its pages after the submit (double-buffered);
//  E  the frame limiter begins its wait for the frame before's fence; with the switch, the early capture and JOB_EARLY;
//  F  the presenting thread writes its page and submits S2 (three parts; a capture); FenceSync of sync b;
//  G  the wait: the GPU runs what was sent until the frame before's fence;
//  H  calcGPU: the exposure meter read back (the frame before's sum), then the views' uniform pages, the light grid's
//     final value and the meter's reset to 0 written;
//  I  the signal of event b (its capture), then the present.
// The GPU runs a frame's parts only at the next frame's wait (G): as late as the game allows, after the next frame's writes of
// the other buffers, so a copy taken from guest memory then must still find this frame's pages. The parts read the frame's
// pages, the views, the light grid, a page part 1 writes on the GPU, and the last adds 7 into the meter and writes it back.
// The page part 1 writes is a storage buffer it binds every frame and writes on even frames only, never written back (a large
// binding left out, or one whose shader skips the frame's elements): its recording stamps it whatever the shader does, as the
// renderer's binding does (memory_stamp_gpu), and on an odd frame the later parts read the even frame's value from the mirror.
// On the console every part reads memory as it is at the signal, with the frame's own GPU writes in their order; the
// meter's readback in H finds the frame before's sum. Each run checks every part's every read against that, and:
//  - a readback in the window (H) never waits for held work (it would wait for its own signal: a deadlock);
//  - the limiter's fence is never held work, and hold_from lies past every value sent before the hold and at or under every
//    value held;
//  - the replay's reads on the CPU in the hold see the game's memory as it was at the wait (the early capture's view);
//  - the event ledger: every early value matched by the CPU's signal, none never signalled, none mismatched;
//  - the guard finds exactly the reads planted in the hold of pages the window rewrote (the upscalers' camera in the views,
//    a pointer table in the presenting thread's page), never the replay's own report page.
// Off (today) and on; a CPU signal of the frame's event with another value before the one that meets the wait (it releases
// nothing); each present handed over in the next frame's hold (its recording held with the rest, never a release); and frames
// of more than kMaxHeld recordings (the hold full: nothing more recorded until the signal, nothing sent before it). Every run
// checks every read against the console's and that no recording went to the GPU in a hold. Then the switch's transitions.
#include "../gpu/vk/frame_overlap.h"
// (the host's rule for what the limiter's wait tells the renderer; rx_nvn.h is C: g++ takes its asserts by this name)
#define _Static_assert static_assert
#include "gpu/render/rx_nvn.h"

#include <algorithm>

#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <string>
#include <vector>

// ---- the counters ----
namespace counters {

using namespace mkwvk::frame_overlap;

static int fails;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

// (the rules hold at compile time too)
static_assert(!reads_game(RecordingFacts{}));
static_assert(reads_game(RecordingFacts{1, 0, 0, 7}));
static_assert(!reads_game(RecordingFacts{0, 4096, 6, 7}) && touches_game(RecordingFacts{0, 4096, 6, 7}));

int run() {
    // ---- what a recording did ----
    {
        RecordingFacts f;   // (draws that read mirrors and captures only, nothing written back)
        f.part = 12, f.in_place_part = 11;   // (an older part read guest memory in place: not this one)
        CHECK(!reads_game(f) && !touches_game(f));
        f.in_place_part = 12;   // (this part did)
        CHECK(reads_game(f) && touches_game(f));
        f.in_place_part = 13;   // (a binding outside a recording's uploads counts for the next part: this one too, never fewer)
        CHECK(reads_game(f));
        f.in_place_part = 11, f.follows = 1;   // (a dispatch, or a draw that follows pointers)
        CHECK(reads_game(f) && touches_game(f));
        f.follows = 0, f.written_back = 64;   // (a uniform update or an event's word copied back: written, not read)
        CHECK(!reads_game(f) && touches_game(f));
        f.written_back = 0, f.part = 0, f.in_place_part = 0;   // (no part number: nothing known to be in place)
        CHECK(!reads_game(f));
    }
    // ---- the frames recorded whole: what comes after a frame's last recording of a kind ----
    {
        Frames frames;
        CHECK(!frames.after_release(41));
        frames.note(7005, 40, 44);   // (present 7005: its recording is 44, its last reading recording 40)
        CHECK(!frames.after_release(40) && frames.after_release(41) && frames.after_release(44) && !frames.after_release(45));
        frames.note(7019, 80, 72);   // (never after the present's own recording)
        CHECK(!frames.after_release(73) && !frames.after_release(72));
        for (uint64_t i = 0; i < Frames::kKept; i++) frames.note(8000 + i, 100 + i, 100 + i);
        CHECK(!frames.after_release(41));   // (the oldest go)
    }
    // ---- the GPU's time between two recordings ----
    {
        Gap g = gap(1000, 0, 3500, 1.0);   // (no upload command buffer)
        CHECK(g.idle_ns == 2500 && g.uploads_ns == 0);
        g = gap(1000, 2000, 3500, 1.0);    // (idle to 2000, then its uploads to 3500)
        CHECK(g.idle_ns == 1000 && g.uploads_ns == 1500);
        g = gap(1000, 400, 3500, 1.0);     // (the slot's query holds an older use's time: no uploads this time)
        CHECK(g.idle_ns == 2500 && g.uploads_ns == 0);
        g = gap(1000, 3600, 3500, 1.0);
        CHECK(g.idle_ns == 2500 && g.uploads_ns == 0);
        g = gap(1000, 1000, 3500, 2.0);    // (uploads from the moment the one before ended; 2 ns a tick)
        CHECK(g.idle_ns == 0 && g.uploads_ns == 5000);
        g = gap(0, 2000, 3500, 1.0);       // (the recording before has no timestamp)
        CHECK(g.idle_ns == 0 && g.uploads_ns == 0);
        g = gap(5000, 0, 3500, 1.0);       // (the clock went back)
        CHECK(g.idle_ns == 0 && g.uploads_ns == 0);
        g = gap(1000, 0, 1000 + 200000000, 1.0);   // (0.2 s: a load or the menu, not a frame's gap)
        CHECK(g.idle_ns == 0 && g.uploads_ns == 0);
        // (a column a recording with a draw for the frame's first twelve, the lead first; the rest together)
        CHECK(gap_column(0) == 0 && gap_column(1) == 1 && gap_column(11) == 11 && gap_column(12) == kGapColumns - 1 &&
              gap_column(40) == kGapColumns - 1 && gap_column(-1) == 0 && kGapColumns == 13);
    }
    // ---- frame ahead: which parts of the signal's job took something that came with the signal ----
    {
        CHECK(part_final(PartInputs{}) && !part_final(PartInputs{3, 0}) && !part_final(PartInputs{0, 1}));
        AheadTally t;
        CHECK(final_share(t) == 100.0);
        t.frame_end();   // (a frame with no part in the signal's job: not a frame of the tally)
        CHECK(t.frames == 0 && t.first_three_final == 0);
        // (frame 1: eleven parts, the first takes 40 pages of the signal's capture, the fifth 2 live ones)
        for (int i = 0; i < 11; i++) t.part(i == 0 ? PartInputs{40, 0} : i == 4 ? PartInputs{0, 2} : PartInputs{});
        t.frame_end();
        CHECK(t.frames == 1 && t.parts == 11 && t.final_parts == 9 && t.by_signal == 1 && t.by_live == 1);
        CHECK(t.signal_pages == 40 && t.live_pages == 2 && t.first_final == 0 && t.first_three_final == 0);
        // (frame 2: all final)
        for (int i = 0; i < 11; i++) t.part(PartInputs{});
        t.frame_end();
        CHECK(t.frames == 2 && t.final_parts == 20 && t.first_final == 1 && t.first_three_final == 1);
        // (frame 3: the third part takes both kinds: the first is final, the first three are not; counted once as a part)
        for (int i = 0; i < 4; i++) t.part(i == 2 ? PartInputs{5, 1} : PartInputs{});
        t.frame_end();
        CHECK(t.frames == 3 && t.parts == 26 && t.final_parts == 23 && t.by_signal == 2 && t.by_live == 2);
        CHECK(t.first_final == 2 && t.first_three_final == 1);
        // (frame 4: two parts only, both final: its first three are all it has; the fourth part of a frame does not count there)
        t.part(PartInputs{}), t.part(PartInputs{});
        t.frame_end();
        for (int i = 0; i < 5; i++) t.part(i == 3 ? PartInputs{1, 0} : PartInputs{});
        t.frame_end();
        CHECK(t.frames == 5 && t.first_final == 4 && t.first_three_final == 3);
        CHECK(final_share(t) > 87.8 && final_share(t) < 87.9);   // (29 of 33)
    }
    if (!fails) std::printf("ok: the counters' rules\n");
    return fails != 0;
}

}   // namespace counters

namespace fo = mkwvk::frame_overlap;

#ifndef FO_MODEL_ONLY   // (the broken variants are built with it: the model alone must catch them)
// (the bound and the ring of 48 recording slots: what is recorded past the bound and the window's sync never meet a held one)
static_assert(fo::kMaxHeld + fo::kAfterFull < 48, "the held recordings, what follows the bound and the window's sync must fit the ring");
static_assert(fo::take_now(0, 99) && fo::take_now(5, 5) && !fo::take_now(5, 6), "take_now: in the hold, by the early capture");
static_assert(fo::sync_from_capture(false, true) && !fo::sync_from_capture(true, true) && !fo::sync_from_capture(false, false),
              "a sync copies from its capture outside the hold only");
static_assert(fo::sync_deferred(true) && !fo::sync_deferred(false), "a sync in the hold is left for the window's sync");
static_assert(fo::window_syncs(true) && !fo::window_syncs(false), "the window's sync covers the pools the held work bound");
static_assert(fo::late_left_to_use(true) && !fo::late_left_to_use(false),
              "with the switch on, the takes' late pages left to their first use; off, waited for at the take");
static_assert(fo::held_gpu_write_kept(true) && !fo::held_gpu_write_kept(false),
              "the held work's own GPU writes are left to the mirror by the window's sync");
static_assert(fo::note_now(false) && !fo::note_now(true), "write-backs noted at once outside the hold only");
static_assert(fo::hold_from(41) == 42, "the held work starts past the present before");
static_assert(fo::hold_full(fo::kMaxHeld) && !fo::hold_full(fo::kMaxHeld - 1), "the bound");
// (the release: the wait's event and a value that meets it by its mode, nothing else)
static_assert(fo::Wait{0x1000, 0, 1}.released_by(0x1000, 1) && !fo::Wait{0x1000, 0, 1}.released_by(0x1000, 2) &&
              !fo::Wait{0x1000, 0, 1}.released_by(0x1000, 0) && !fo::Wait{0x1000, 0, 1}.released_by(0x1004, 1),
              "EQUAL: the value itself, on that event");
static_assert(fo::Wait{0x1000, 1, 5}.released_by(0x1000, 5) && fo::Wait{0x1000, 1, 5}.released_by(0x1000, 9) &&
              !fo::Wait{0x1000, 1, 5}.released_by(0x1000, 4) && fo::Wait{0x1000, 1, 0xfffffffe}.released_by(0x1000, 1),
              "GEQUAL: that value or past it, with wrap-around");
static_assert(!fo::Wait{}.released_by(0, 0), "no wait held: nothing releases");
#endif

enum : uint32_t {
    kFrame0 = 0,     // (4 a buffer: 0-3, 4-7)
    kPre0 = 8,       // (8, 9)
    kPres0 = 10,     // (10, 11)
    kView = 12,      // (12, 13: one set, written in the window only)
    kLight0 = 14,    // (14, 15)
    kMeter = 16,     // (one: reset in the window, added to by the frame's last part, written back)
    kGpu = 17,       // (bound written by part 1 every frame, written on the GPU on even frames, read by the later parts)
    kReport = 18,    // (the replay's own report, written and read back while it records)
    kOther = 19,     // (another pool's page, which no part binds: written in the window, as the game streams its world)
    kLate = 20,      // (low half the CPU's, written before the wait; high half the GPU's, written back by the frame's last part)
    kPages = 21
};
static uint32_t v_frame(int k, int i) { return 1000u * (uint32_t)k + (uint32_t)i + 1; }
static uint32_t v_pre(int k) { return 1000u * (uint32_t)k + 100; }
static uint32_t v_pres(int k) { return 1000u * (uint32_t)k + 200; }
static uint32_t v_view(int k, int i) { return 1000u * (uint32_t)k + 300 + (uint32_t)i; }
static uint32_t v_light_draw(int k) { return 1000u * (uint32_t)k + 400; }
static uint32_t v_light(int k) { return 1000u * (uint32_t)k + 401; }
static uint32_t v_gpu(int k) { return 1000u * (uint32_t)k + 500; }
constexpr uint32_t kAdd = 7;

struct Capture {
    uint64_t ordinal = 0;
    std::map<uint32_t, uint32_t> pages;
    std::map<uint32_t, uint64_t> late;   // (pages a submission not done yet writes back: that write-back's value)
};
struct Entry {
    uint32_t gen = 0, value = 0;
};
struct Copy {
    uint32_t page;
    bool live;
    uint32_t value;
};
struct Part {
    uint64_t value = 0;   // (its submission's)
    int frame = -1, index = -1;   // (-1: the window's sync recording)
    std::vector<Copy> upload;
    std::vector<std::pair<uint32_t, uint32_t>> seen;
    bool held = false;
};
struct Job {
    enum Kind { Submit, Early, Signal, Present } kind;
    int frame = 0;
    uint64_t value = 0;      // (a submit's, a present's; Early: the early capture's number)
    uint64_t from = 0;       // (Early: hold_from)
    uint64_t event = 0;
    uint32_t event_value = 0;
    bool cap = false;        // (Signal: the CPU's signal met a wait, and made a capture)
};

struct Model {
    bool overlap = false, guard_on = true;
    bool wrong_value = false;    // (the CPU signals the frame's event with another value in the window, before calcGPU writes)
    bool late_present = false;   // (each present handed over after the next frame's hold began: the presenting thread a frame behind)
    int parts_per_submit = 3;
    std::string fail;
    // guest memory, the CPU's write marks
    uint32_t g[kPages] = {};
    bool marked[kPages] = {};
    // captures (vk_memory.cpp: made at a submit or a signal, taken by the replay in their order)
    std::deque<Capture> caps;
    uint64_t made = 0, popped = 0, take_upto = 0;
    int64_t skipped = 0;
    uint32_t gen_now = 1, page_gen[kPages] = {};
    Entry entry[kPages];
    // the pool's mirror
    uint32_t mirror[kPages] = {}, synced_gen = 0;
    std::vector<uint32_t> held_gpu_gens;   // (the GPU writes' stamps recorded in the hold, in order: vk_memory.cpp's ov_gpu_gens)
    bool part_synced = false;              // (the part being recorded synced the pool: its end marks it synced, memory_end_submission)
    // the timeline
    uint64_t q_values = 0, completed = 0, last_present = 0;
    std::vector<Part> parts;
    std::deque<size_t> sent;   // (parts sent and not run yet, in their order)
    std::map<uint32_t, uint64_t> wb;
    std::vector<std::pair<uint32_t, uint64_t>> held_notes;
    // the render thread
    std::deque<Job> jobs;
    bool stopped = false;   // (S1 at its wait)
    std::vector<int> later;   // (submits behind it: their part index offsets)
    uint64_t s1_value = 0, s2_value = 0;
    std::map<uint64_t, uint32_t> ev;   // (the replay's event values)
    bool holding = false, full = false;
    fo::Wait wait;   // (the held wait: the signal that meets it releases the hold, and nothing else)
    uint64_t from = 0;
    std::vector<size_t> held;
    size_t max_held = 0;
    int64_t full_n = 0, released = 0, sent_in_hold = 0;
    std::vector<std::pair<int, std::pair<int, uint64_t>>> left;   // (what the bound left: its parts, recorded at the release)
    fo::Ledger ledger;
    fo::Guard guard;
    int64_t guard_found = 0, guard_expected = 0;
    uint64_t sync_s[2] = {0, 0};
    int frame_now = 0;
    bool present_due = false;

    void bad(const std::string& why) {
        if (fail.empty()) fail = why;
    }
    void wrong(const std::string& why) { bad(why); }   // (a value the console would not see)
    void cpu_write(uint32_t p, uint32_t v) { g[p] = v, marked[p] = true; }
    void make_capture() {
        Capture c;
        c.ordinal = ++made;
        for (uint32_t p = 0; p < kPages; p++)
            if (marked[p]) {
                c.pages[p] = g[p], marked[p] = false;
                if (wb.count(p) && wb[p] > completed) c.late[p] = wb[p];   // (capture_make's late pages)
            }
        caps.push_back(c);
    }
    // (the late pages the takes left, by page: the capture's generation and the write-back they missed; RX_VK_LATE_DEFER's
    // late_defer. The early take under way; takes that waited for the GPU in it, which the rule spares)
    std::map<uint32_t, std::pair<uint32_t, uint64_t>> late_left;
    bool early_take = false;
    int64_t early_waits = 0;
    void take_one(Capture c) {
        std::vector<std::pair<uint32_t, uint64_t>> left;
        for (const auto& [p, pv] : c.late) {
            if (fo::late_left_to_use(overlap)) {
                left.push_back({p, pv});
                continue;
            }
            if (early_take && pv > completed) early_waits++;
            if (pv > completed) run_until(pv, "a capture's late page");
            c.pages[p] = g[p];   // (copied again after the write-back, as take_capture's wait)
        }
        gen_now++;
        for (const auto& [p, v] : c.pages) page_gen[p] = gen_now, entry[p] = {gen_now, v}, late_left.erase(p);
        for (const auto& [p, pv] : left) late_left[p] = {gen_now, pv};
    }
    void late_again() {   // (late_again_locked: the work done, each still-current copy taken again)
        for (const auto& [p, d] : late_left) {
            if (d.second > completed) run_until(d.second, "the release's late pages");
            if (entry[p].gen == d.first) entry[p].value = g[p];
        }
        late_left.clear();
    }
    void take() {   // (memory_take_capture)
        if (caps.empty()) return;
        if (!fo::take_now(take_upto, popped + 1)) {
            skipped++;
            return;
        }
        Capture c = caps.front();
        caps.pop_front(), popped++;
        take_one(c);
    }
    uint32_t read_as_submitted(uint32_t p) {
        const auto it = late_left.find(p);   // (late_defer_cpu_read: such a read waits for the write-back)
        if (it != late_left.end()) {
            if (it->second.second > completed) run_until(it->second.second, "a read of a late page");
            if (entry[p].gen == it->second.first) entry[p].value = g[p];
            late_left.erase(it);
        }
        return entry[p].gen && entry[p].gen == page_gen[p] ? entry[p].value : g[p];
    }
    void note(uint32_t p, uint64_t v) {
        if (fo::note_now(holding)) wb[p] = v;
        else held_notes.push_back({p, v});
    }
    uint32_t other_synced_gen = 0;   // (kOther's pool: synced only where something binds it)
    int64_t other_synced = 0;
    void sync_into(Part& part) {   // (mirror_sync at the part's first binding; its pool synced as of the part's end)
        if (fo::sync_deferred(holding)) return;   // (in the hold: nothing copied, the pages left for the window's sync)
        late_again();   // (the late pages left, taken again before the copies from their captures)
        for (uint32_t p = 0; p < kPages; p++) {
            if (p == kOther || page_gen[p] <= synced_gen) continue;
            const bool own = std::binary_search(held_gpu_gens.begin(), held_gpu_gens.end(), page_gen[p]);
            if (fo::held_gpu_write_kept(own)) {   // (the held work's own GPU write: a capture's newer CPU write, or nothing)
                if (entry[p].gen > synced_gen) part.upload.push_back({p, false, entry[p].value});
                continue;
            }
            const bool in_capture = entry[p].gen && entry[p].gen == page_gen[p];
            if (fo::sync_from_capture(holding, in_capture)) part.upload.push_back({p, false, entry[p].value});
            else part.upload.push_back({p, true, 0});
        }
        part_synced = true;
    }
    void end_sync() {   // (the part's end: its pool synced past every stamp made while it was recorded)
        if (part_synced) synced_gen = gen_now;
        part_synced = false;
    }
    void gpu_stamp(uint32_t p) {   // (a written binding recorded: memory_stamp_gpu)
        page_gen[p] = ++gen_now;
        if (holding) held_gpu_gens.push_back(gen_now);
    }
    void send(size_t i) {
        if (holding) sent_in_hold++;   // (never: the held work goes at the release alone)
        sent.push_back(i);
    }
    void end_part(size_t i) {
        if (holding) {   // (held, whatever the count: at the bound the hold records nothing more, record_or_leave)
            if (parts[i].value < from) bad("a held recording's value is under hold_from: hold_from is past held work");
            parts[i].held = true;
            held.push_back(i);
            max_held = std::max(max_held, held.size());
            if (!full && fo::hold_full(held.size())) full = true, full_n++;
            return;
        }
        send(i);
    }
    // (a part to record: at the hold's bound left for the release instead. The renderer goes on in the recording open then and
    // begins none; the model stops at the part. Neither sends anything before the signal)
    void record_or_leave(int k, int index, uint64_t value) {
        if (holding && full) {
            left.push_back({k, {index, value}});
            return;
        }
        record_part(k, index, value);
    }
    void record_part(int k, int index, uint64_t value) {
        const int b = k & 1;
        Part part;
        part.value = value, part.frame = k, part.index = index;
        sync_into(part);
        parts.push_back(part);
        const size_t i = parts.size() - 1;
        // (the replay's reads on the CPU as it records: the upscalers' camera in the views, a pointer table in the presenting
        // thread's page, its own report read back by a condition)
        auto cpu_read = [&](uint32_t p, uint32_t want_hold, bool counts) {
            const uint32_t got = read_as_submitted(p);
            if (holding) {
                if (guard_on) guard.read.push_back(p);
                if (got != want_hold) wrong("a read on the CPU in the hold did not see the game's memory as it was at the wait");
                if (counts) guard_expected++;
            }
        };
        if (index == 0) cpu_read(kView, k ? v_view(k - 1, 0) : 0, true);
        // (a page no capture has taken yet reads from guest memory, as memory_read_as_submitted does: the first two frames')
        if (index == parts_per_submit) cpu_read(kPres0 + b, k >= 2 ? v_pres(k - 2) : v_pres(k), true);
        if (index == 2) {   // (the report: the replay's write of guest memory on the CPU, then its read)
            cpu_write(kReport, 9000u + (uint32_t)k);
            if (holding && guard_on) guard.wrote.push_back(kReport);
            (void)read_as_submitted(kReport);
            if (holding && guard_on) guard.read.push_back(kReport);
        }
        if (index == 2 * parts_per_submit - 1) note(kMeter, value), note(kLate, value);   // (its write-backs, noted at its end)
        if (index == 1) gpu_stamp(kGpu);   // (its storage buffer bound written: stamped at the binding, after the pool's sync)
        end_sync();
        end_part(i);
    }
    void run_part(size_t i) {
        Part& part = parts[i];
        for (const Copy& c : part.upload) mirror[c.page] = c.live ? g[c.page] : c.value;
        if (part.frame >= 0) {
            const int k = part.frame, b = k & 1, n = parts_per_submit;
            auto see = [&](uint32_t p) { part.seen.push_back({p, mirror[p]}); };
            if (part.index < n) {
                see(kFrame0 + 4 * b + (uint32_t)(part.index % 4)), see(kView + (uint32_t)(part.index % 2)), see(kLight0 + b),
                    see(kPre0 + b), see(kLate);
                if (part.index == 1 && !(k & 1)) mirror[kGpu] = v_gpu(k);   // (even frames only: no write-back)
            } else {
                see(kPres0 + b), see(kGpu), see(kView + 1);
                if (part.index == 2 * n - 1) {
                    see(kMeter);
                    mirror[kMeter] += kAdd;
                    g[kMeter] = mirror[kMeter];   // (the write-back, the GPU's: no mark)
                    // (its high half: the GPU's, written back beside the CPU's low half)
                    mirror[kLate] = (mirror[kLate] & 0xFFFFu) | ((uint32_t)(k + 1) << 16);
                    g[kLate] = (g[kLate] & 0xFFFFu) | ((uint32_t)(k + 1) << 16);
                }
            }
        }
        completed = std::max(completed, part.value);
    }
    bool run_until(uint64_t v, const char* who) {   // (a value is reached when the last part carrying it is done)
        while (!sent.empty() && parts[sent.front()].value <= v) {
            const size_t i = sent.front();
            sent.pop_front();
            run_part(i);
        }
        if (completed >= v) return true;
        for (size_t h : held)
            if (parts[h].value >= v) {
                bad(std::string(who) + " waits for held work: its signal comes after it (a deadlock)");
                return false;
            }
        bad(std::string(who) + " waits for work never sent");
        return false;
    }
    // (frame_overlap::release's steps, the model's)
    struct Ops {
        Model& m;
        int64_t extra;
        void take_late(std::vector<uint32_t>& late) {
            const int64_t n = m.skipped + extra;
            m.skipped = 0;
            for (int64_t t = 0; t < n && !m.caps.empty(); t++) {
                Capture c = m.caps.front();
                m.caps.pop_front(), m.popped++;
                for (const auto& kv : c.pages) late.push_back(kv.first);
                m.take_one(c);
            }
        }
        void late_again() { m.late_again(); }
        void notes() {
            for (const auto& [p, v] : m.held_notes) m.wb[p] = v;
            m.held_notes.clear();
        }
        void sync_all() {
            Part part;
            part.value = 0;
            m.sync_into(part);
            // (kOther's pool, which no held part bound: left to its next binding; synced here only by every mirror's sync, copying
            // guest memory as it is after the signal where no capture holds a page, as the path without the hold never does)
            if (fo::window_syncs(false) && m.page_gen[kOther] > m.other_synced_gen) {
                part.upload.push_back({kOther, true, 0});
                m.other_synced_gen = m.gen_now, m.other_synced++;
            }
            m.end_sync();
            m.held_gpu_gens.clear();   // (every pool synced past them: memory_overlap_synced)
            m.parts.push_back(part);
            m.sent.push_back(m.parts.size() - 1);
        }
        void send_held() {
            for (size_t h : m.held) m.parts[h].held = false, m.sent.push_back(h);
            m.held.clear();
        }
        void releases() {}
        void resume() {   // (what the bound left, recorded now: after the held work, the hold over)
            m.full = false;
            auto left = std::move(m.left);
            m.left.clear();
            for (const auto& [k, iv] : left) m.record_part(k, iv.first, iv.second);
        }
    };
    void release(int64_t extra) {
        holding = false;
        take_upto = 0;
        released++;
        Ops ops{*this, extra};
        std::vector<uint32_t> late;
        fo::release(ops, late);
        if (guard_on) {
            const fo::Guard::Found f = guard.check(late);
            guard_found += f.cpu_read;
            for (uint32_t p : f.first)
                if (p == kReport) bad("the guard counted the replay's own report");
        }
        guard.clear();
    }
    void resume_records(int k) {   // (the stopped S1 on, then the submits behind it)
        stopped = false;
        for (int i = 0; i < parts_per_submit; i++) record_or_leave(k, i, s1_value);
        for (int off : later)
            for (int i = 0; i < parts_per_submit; i++) record_or_leave(k, off + i, s2_value);
        later.clear();
    }
    void process() {   // (the render thread: its jobs in their order)
        while (!jobs.empty()) {
            Job j = jobs.front();
            jobs.pop_front();
            const int k = j.frame;
            switch (j.kind) {
            case Job::Submit:
                take();
                if (j.value == s1_value) {
                    stopped = ev[j.event] != 1;   // (its first command: the wait for event b)
                    if (!stopped) resume_records(k);
                } else if (stopped) {
                    later.push_back(parts_per_submit);
                } else {
                    for (int i = 0; i < parts_per_submit; i++) record_or_leave(k, parts_per_submit + i, j.value);
                }
                break;
            case Job::Early: {
                early_take = true;
                take();   // (the early capture, in its turn: its late pages left to the release)
                early_take = false;
                if (!stopped) {
                    bad("JOB_EARLY found no stopped queue");
                    break;
                }
                holding = true, full = false, take_upto = j.value, from = j.from;
                wait = {j.event, 0, j.event_value};   // (EQUAL, the frame's event to be 1)
                ledger.early(wait);
                ev[j.event] = j.event_value;
                resume_records(k);
                break;
            }
            case Job::Signal:
                ledger.cpu_signal(j.event, j.event_value);
                if (holding && wait.released_by(j.event, j.event_value)) {   // (that wait's signal alone releases)
                    release(j.cap ? 1 : 0);
                    ev[j.event] = j.event_value;
                    break;
                }
                if (j.cap) take();
                ev[j.event] = j.event_value;
                if (stopped && j.event_value == 1) resume_records(k);
                break;
            case Job::Present: {   // (its own recording: in a hold, held with the rest, as any; never a release)
                Part part;
                part.value = j.value;
                parts.push_back(part);
                end_part(parts.size() - 1);
                break;
            }
            }
        }
    }
    uint64_t event_of(int b) const { return 0x1000u + 4u * (uint64_t)b; }
    void frame(int k) {
        frame_now = k;
        const int b = k & 1;
        // A: the frame's event reset (a CPU signal of 0: no wait met, no capture)
        jobs.push_back({Job::Signal, k, 0, 0, event_of(b), 0, false});
        // B, C
        for (int i = 0; i < 4; i++) cpu_write(kFrame0 + 4 * (uint32_t)b + (uint32_t)i, v_frame(k, i));
        cpu_write(kLight0 + b, v_light_draw(k));
        make_capture();
        s1_value = ++q_values;
        jobs.push_back({Job::Submit, k, s1_value, 0, event_of(b), 0, false});
        // D
        cpu_write(kPre0 + b, v_pre(k));
        // (the low half of a page the frame before's last part writes back the high half of: late in the early capture)
        g[kLate] = (g[kLate] & 0xFFFF0000u) | (uint32_t)(k + 1), marked[kLate] = true;
        // E: the limiter's wait begins (for the frame before's fence; run_until below fails if it were held work)
        const uint64_t fence = sync_s[b ^ 1];
        if (overlap) {
            make_capture();
            jobs.push_back({Job::Early, k, made, fo::hold_from(last_present), event_of(b), 1, false});
        }
        if (overlap) process();   // (the render thread, with the frame let on: S1, the early job)
        if (present_due) {   // (the frame before's present, a frame behind: handed over in this frame's hold)
            present_due = false;
            last_present = ++q_values;
            jobs.push_back({Job::Present, k - 1, last_present, 0, 0, 0, false});
            process();
        }
        // F
        cpu_write(kPres0 + b, v_pres(k));
        make_capture();
        s2_value = ++q_values;
        jobs.push_back({Job::Submit, k, s2_value, 0, event_of(b), 0, false});
        sync_s[b] = s2_value;
        if (overlap) process();   // (S2 recorded in the hold: its capture's take left for the release)
        // G: the wait
        if (fence) run_until(fence, "the limiter's wait");
        if (wrong_value) {   // (another value for the frame's event, before calcGPU's writes: it must release nothing)
            jobs.push_back({Job::Signal, k, 0, 0, event_of(b), 2, false});
            process();
        }
        // H: calcGPU
        const uint64_t wv = wb.count(kMeter) ? wb[kMeter] : 0;
        if (wv > completed) run_until(wv, "the meter's readback in the window");
        if (g[kMeter] != (k ? kAdd : 0u)) wrong("the meter's readback did not find the frame before's sum");
        for (int i = 0; i < 2; i++) cpu_write(kView + (uint32_t)i, v_view(k, i));
        cpu_write(kLight0 + b, v_light(k));
        cpu_write(kMeter, 0);
        cpu_write(kOther, 7000u + (uint32_t)k);   // (another pool's page: no part of the frame binds it)
        // I: the signal (its capture), the present
        make_capture();
        jobs.push_back({Job::Signal, k, 0, 0, event_of(b), 1, true});
        if (late_present) present_due = true;
        else last_present = ++q_values, jobs.push_back({Job::Present, k, last_present, 0, 0, 0, false});
        process();
    }
    void check_reads(int frames) {
        const int n = parts_per_submit;
        for (const Part& p : parts) {
            if (p.frame < 0 || p.frame >= frames - 1) continue;   // (the last frame's never ran)
            const int k = p.frame, b = k & 1;
            for (const auto& [page, v] : p.seen) {
                uint32_t want = 0;
                if (page >= kFrame0 && page < kFrame0 + 8) want = v_frame(k, (int)(page - kFrame0 - 4 * (uint32_t)b));
                else if (page == kPre0 + (uint32_t)b) want = v_pre(k);
                else if (page == kPres0 + (uint32_t)b) want = v_pres(k);
                else if (page == kView || page == kView + 1) want = v_view(k, (int)(page - kView));
                else if (page == kLight0 + (uint32_t)b) want = v_light(k);
                else if (page == kGpu) want = v_gpu(k & ~1);
                else if (page == kMeter) want = 0;
                else if (page == kLate) want = ((uint32_t)k << 16) | (uint32_t)(k + 1);
                else continue;
                if (v != want) {
                    char line[200];
                    std::snprintf(line, sizeof line, "frame %d part %d read page %u as %u, the console's %u", k, p.index, page, v, want);
                    bad(line);
                    return;
                }
            }
            if ((int)p.seen.size() != (p.index < n ? 5 : p.index == 2 * n - 1 ? 4 : 3)) bad("a part ran short");
        }
    }
};

struct Variant {
    bool wrong_value = false, late_present = false, past_bound = false;
};
static bool run(const char* name, bool overlap, int frames, int parts_per_submit, Variant v = {}) {
    Model m;
    m.overlap = overlap, m.parts_per_submit = parts_per_submit, m.wrong_value = v.wrong_value, m.late_present = v.late_present;
    for (int k = 0; k < frames && m.fail.empty(); k++) m.frame(k);
    m.check_reads(frames);   // (every run, past the bound too: nothing goes early, so nothing reads short of the window)
    if (overlap) {
        const int64_t unmet = v.wrong_value ? frames : 0;
        if (m.ledger.early_n != frames || m.ledger.matched != frames || m.ledger.unmet != unmet || m.ledger.never_signalled)
            m.bad("the events' ledger: " + std::to_string(m.ledger.early_n) + " early, " + std::to_string(m.ledger.matched) +
                  " met, " + std::to_string(m.ledger.unmet) + " unmet, " + std::to_string(m.ledger.never_signalled) +
                  " never signalled");
        if (m.released != frames) m.bad("released " + std::to_string(m.released) + " times in " + std::to_string(frames) + " frames");
        if (m.guard_found != m.guard_expected)
            m.bad("the guard found " + std::to_string(m.guard_found) + " reads of the window's pages in the hold, " +
                  std::to_string(m.guard_expected) + " planted");
        if (m.early_waits)
            m.bad("the early capture's take waited " + std::to_string(m.early_waits) +
                  " times for the frame before's GPU work (its late pages): the hold recorded nothing ahead");
        if (m.other_synced)
            m.bad("the window's sync copied a pool no held recording bound, " + std::to_string(m.other_synced) +
                  " times (the path without the hold leaves it to its next binding)");
    }
    if (m.sent_in_hold) m.bad("a recording went to the GPU in the hold, " + std::to_string(m.sent_in_hold) + " times");
    if (m.max_held > fo::kMaxHeld) m.bad("more than kMaxHeld recordings held");
    if (v.past_bound && !m.full_n) m.bad("frames of more than kMaxHeld recordings never reached the bound");
    if (!v.past_bound && m.full_n) m.bad("the bound reached where it should not be");
    if (!overlap && (m.guard_found || m.ledger.early_n)) m.bad("the hold's bookkeeping ran with the switch off");
    if (!m.fail.empty()) {
        std::fprintf(stderr, "FAIL (%s): %s\n", name, m.fail.c_str());
        return false;
    }
    std::printf("ok (%s): %d frames, %zu recordings, guard %lld of %lld, at most %zu held, the bound %lld times\n", name, frames,
                m.parts.size(), (long long)m.guard_found, (long long)m.guard_expected, m.max_held, (long long)m.full_n);
    return true;
}

// (the switch turned on and off while the game runs: what the host tells the renderer at each limiter's wait, and what the
// renderer keeps on for it. The host's rule is rx_nvn.h's rx_frame_overlap_tell, used by host/nvn_native.c as it is here)
static bool switch_transitions() {
    fo::Setup s;
    s.render_thread = true, s.mirrors = true;
    int told = 0;
    bool late = false;
    // (one limiter's wait: the value now, whether it blocks; the renderer told, as nvn_native.c's frame_overlap_at_wait)
    auto wait_at = [&](int mode, bool blocks) {
        const int tell = rx_frame_overlap_tell(mode, blocks ? 1 : 0, told);
        if (tell < 0) return -1;
        told = tell;
        late = fo::late_capture(tell, s);   // (frame_overlap_queued: memory_overlap_late_on)
        return tell;
    };
    bool ok = wait_at(0, true) == -1 && !late;                  // (off from the start: nothing told, nothing kept on)
    ok = ok && wait_at(1, false) == -1 && !late;                 // (on, a wait that does not block: no hold to begin)
    ok = ok && wait_at(1, true) == 1 && late;                    // (0 -> 1: told at the first blocking wait, the late pages left)
    ok = ok && wait_at(1, true) == 1 && late;
    ok = ok && wait_at(0, false) == 0 && !late && told == 0;     // (1 -> 0: told once, at any limiter's wait, its state cleared)
    ok = ok && wait_at(0, true) == -1 && !late;                  // (then nothing more)
    ok = ok && wait_at(2, true) == 2 && late;                    // (0 -> 2, the guard)
    ok = ok && wait_at(0, true) == 0 && !late;                   // (2 -> 0)
    // (on with a setup that refuses every hold: the takes left as without the switch)
    fo::Setup b = s;
    b.batch = true;
    ok = ok && !fo::late_capture(1, b) && fo::setup_refused(b);
    b = s, b.snapshots = true, ok = ok && !fo::late_capture(1, b);
    b = s, b.mirrors = false, ok = ok && !fo::late_capture(2, b);
    b = s, b.render_thread = false, ok = ok && !fo::late_capture(1, b);
    ok = ok && !fo::late_capture(3, s) && !fo::late_capture(0, s) && fo::late_capture(1, s) && fo::late_capture(2, s);
    if (!ok) std::fprintf(stderr, "FAIL: the switch's transitions (rx_frame_overlap_tell, late_capture)\n");
    return ok;
}

int main() {
    if (counters::run()) {
        std::fprintf(stderr, "FAIL: the counters' rules\n");
        return 1;
    }
    // (the begin rule: OoT's frame, and what refuses it)
    fo::BeginFacts f;
    f.setup.render_thread = true, f.setup.mirrors = true, f.open_events = 1;
    bool ok = fo::begin_refused(f) == nullptr;
    fo::BeginFacts g = f;
    g.open_events = 2, ok = ok && fo::begin_refused(g);
    g = f, g.open_events = 0, ok = ok && fo::begin_refused(g);
    g = f, g.setup.batch = true, ok = ok && fo::begin_refused(g);
    g = f, g.setup.mirrors = false, ok = ok && fo::begin_refused(g);
    g = f, g.setup.render_thread = false, ok = ok && fo::begin_refused(g);
    g = f, g.holding = true, ok = ok && fo::begin_refused(g);
    g = f, g.setup.snapshots = true, ok = ok && fo::begin_refused(g);
    if (!ok) {
        std::fprintf(stderr, "FAIL: begin_refused\n");
        return 1;
    }
    // (armed instead of refused: only when the one reason is that no frame waits for the signal yet)
    g = f, g.open_events = 0, ok = fo::arm_instead(g);
    ok = ok && !fo::arm_instead(f);   // (a frame waits already: begun, not armed)
    g = f, g.open_events = 2, ok = ok && !fo::arm_instead(g);
    g = f, g.open_events = 0, g.holding = true, ok = ok && !fo::arm_instead(g);
    g = f, g.open_events = 0, g.setup.batch = true, ok = ok && !fo::arm_instead(g);
    g = f, g.open_events = 0, g.setup.mirrors = false, ok = ok && !fo::arm_instead(g);
    g = f, g.open_events = 0, g.setup.render_thread = false, ok = ok && !fo::arm_instead(g);
    g = f, g.open_events = 0, g.setup.snapshots = true, ok = ok && !fo::arm_instead(g);
    if (!ok) {
        std::fprintf(stderr, "FAIL: arm_instead\n");
        return 1;
    }
    // (the begin at the JOB_EARLY: the frame's queue alone at a CPU event; others only at waits for the GPU)
    fo::EarlyFacts e;
    e.at_event = 1, e.at_cpu_events = 1;
    ok = fo::early_refused(e) == nullptr;
    fo::EarlyFacts x = e;
    x.at_gpu_events = 3, ok = ok && fo::early_refused(x) == nullptr;   // (the market's three worker queues, 18 Nov)
    x = e, x.at_cpu_events = 2, ok = ok && fo::early_refused(x);     // (another queue waits for the CPU)
    x = e, x.at_event = 0, ok = ok && fo::early_refused(x);
    x = e, x.other = 1, ok = ok && fo::early_refused(x);
    x = e, x.holding = true, ok = ok && fo::early_refused(x);
    if (!ok) {
        std::fprintf(stderr, "FAIL: early_refused\n");
        return 1;
    }
    if (!switch_transitions()) return 1;
    ok = run("off", false, 400, 3);
    ok = run("on", true, 400, 3) && ok;
    ok = run("on, long frames", true, 60, 12) && ok;
    Variant v;
    v.wrong_value = true;
    ok = run("on, the event signalled with another value first", true, 200, 3, v) && ok;
    v = {}, v.late_present = true;
    ok = run("on, each present handed over in the next frame's hold", true, 200, 3, v) && ok;
    v = {}, v.past_bound = true;
    ok = run("on, past the bound", true, 20, (int)fo::kMaxHeld / 2 + 1, v) && ok;
    if (!ok) return 1;
    // (the ledger: a signal of the held event with another value leaves it held and open; the one that meets it closes it)
    {
        fo::Ledger l;
        l.early({0x1000, 0, 1});
        ok = !l.cpu_signal(0x1000, 2) && !l.cpu_signal(0x1000, 0) && !l.cpu_signal(0x1004, 1) && l.cpu_signal(0x1000, 1) &&
             l.matched == 1 && l.unmet == 2 && l.open.empty() && !l.cpu_signal(0x1000, 1);
        if (!ok) {
            std::fprintf(stderr, "FAIL: the ledger: an early value closed by a signal that does not meet its wait, or left open\n");
            return 1;
        }
    }
    std::puts("PASS: the frame recorded from the limiter's wait reads what the console's GPU reads after the signal, and goes to "
              "the GPU at that signal alone");
    return 0;
}
