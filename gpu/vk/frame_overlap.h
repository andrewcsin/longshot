// (longshot) Frame overlap: what a frame's recordings do to the game's memory, and where the GPU's time goes between them
// (vk_replay.cpp; docs/dev/reference/architecture.md, The frame pipeline, has the frame's whole sequence and
// what was measured). Kept apart so the rules are checked without the renderer (tests/test_frame_overlap.py).
//
// The game waits once a frame, with no timeout, for the fence of the frame before's present, and only then says that its next
// frame's data is written (the CPU signal the frame's work waits for). So the render thread gets a frame only once the GPU has
// finished the one before, and the GPU has nothing to do until the new frame's first part is recorded: 2.4 ms of a 14.8 ms
// frame on an RTX 3090 in Kokiri Forest.
//
// What each recording did is counted always (the `vk: frame overlap` log line):
//  - it reads the game's memory at the GPU's time: a dispatch or a draw whose program follows pointers (the page table: a pool
//    never bound has no mirror), or a binding or copy served from guest memory in place;
//  - it writes the game's memory at the GPU's time: its part's end copies mirrors back (results, the stream's uniform updates,
//    event words).
// Measured: after a frame's last recording of either kind comes its present's own recording and 0.00 ms of GPU time. An answer
// to the game's wait at that recording (tried as RX_VK_FRAME_WAIT_EARLY, removed) had nothing to gain.
//
// HOS_NVN_FRAME_OVERLAP (the hold, after the counters): the next frame recorded while the GPU finishes the last one. Its rules
// are checked the same way (tests/test_frame_overlap.py runs them over a made-up guest window).
//
// OoT holds itself to one frame of GPU work. Once a frame its main thread waits for the fence of the frame before
// (nvnSyncWait from the frame limiter, the call returning to 0x8042cde0), then runs the RenderDisplay's calcGPU stage (the
// views' uniform buffers: projection, view-projection and more, and readbacks of the GPU's results), reads the GPU's
// timestamps and signals the event the frame's command buffers wait for at their start (nvnEventSignal, returning to
// 0x8348c78c). The render thread replays a frame from that signal on: its ~8 ms of recording and the GPU's last ~4 ms of the
// frame before take turns, and the main thread waits through both.
//
// With the switch on, the render thread records the frame from the limiter's wait on instead, against what the game had
// written when the wait began, and holds what it records: nothing of it goes to the GPU before the CPU's signal that meets the
// frame's wait (the value it waits for, by its mode: a write of another value to the event releases nothing). There is no
// other way out: not a bound, a present or a time. At the bound the hold stops recording (no part ends, no submit or stopped
// queue goes on) until that signal; a present waits behind it, as one does behind any wait the CPU has not met yet. At the
// signal, the captures made meanwhile are taken (the window: what calcGPU and the other threads wrote from the wait to the
// signal), one recording syncs the mirrors the held work bound, and the held recordings follow in their order. On the console
// the GPU starts the frame after the signal, so every write the CPU made before the signal is what all of the frame's work
// sees, and the GPU's own writes in the frame come after them; here likewise:
//  - the held recordings' mirror syncs copy guest memory as the GPU finds it when it gets there (after the release, so
//    with the window's writes), not a capture's copy from before the window;
//  - their write-backs are noted (the page table the game's readbacks and the captures read) only when they are sent: a
//    readback in the window (calcGPU reads the frame before's results there) finds the frame before's, as on the console,
//    and does not wait for work the signal it is in front of holds back;
//  - the sync before them gives the pages no capture of theirs held (the window's) to all of them, and stands for the
//    recordings after the release (their pools synced), so a page the frame's GPU work writes is not put back.
// The upscalers' camera, which the replay reads on the CPU at the scene's draws, is noted at the release instead
// (vk_draw.cpp, frame_overlap_scene_later). What it cannot give: another read the replay makes on the CPU while it records
// (a pointer table, a report) of a page the window then rewrites gets the page as it was; uniform snapshots (RX_VK_UB_SNAPSHOT)
// refuse the hold. The guard (=2) counts those reads (a read as submitted by its bytes: the window may rewrite the rest of its
// page; any other read of the render thread's by its page), the window's pages in a texture's storage (uploads recorded before
// the window's write) and the pages the held syncs copied from guest memory that the game wrote again before the next wait.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mkwvk::frame_overlap {

/// What one recording did, counted from the end of the recording before it to its own
struct RecordingFacts {
    int64_t follows = 0;          // (dispatches, and draws whose program follows pointers into the game's memory)
    int64_t written_back = 0;     // (bytes its part's end copies from mirrors into the game's memory)
    uint64_t in_place_part = 0;   // (the newest part that read or wrote the game's memory where it lies: memory_in_place_part)
    uint64_t part = 0;            // (its own part number; 0: none)
};
/// Whether the recording reads the game's memory at the GPU's time: it could see what the game writes after it is recorded
constexpr bool reads_game(const RecordingFacts& f) { return f.follows > 0 || (f.part && f.in_place_part >= f.part); }
/// Whether it reads or writes it: the game could also see its results
constexpr bool touches_game(const RecordingFacts& f) { return reads_game(f) || f.written_back > 0; }

/// The presents whose frames are recorded whole: each present's value, a recording of its frame (release: the last of a kind,
/// or an older frame's when it has none) and the present's own recording (last). The newest kKept: for the GPU time of what
/// comes after that recording, read when the recordings' slots come round
class Frames {
public:
    static constexpr int kKept = 64;
    void note(uint64_t value, uint64_t release, uint64_t last) {
        Frame& f = frames_[at_++ % kKept];
        f.value = value, f.release = release < last ? release : last, f.last = last;
    }
    /// Whether recording seq comes after its frame's kept recording and up to its present's
    bool after_release(uint64_t seq) const {
        for (const Frame& f : frames_)
            if (f.value && seq > f.release && seq <= f.last) return true;
        return false;
    }

private:
    struct Frame {
        uint64_t value = 0, release = 0, last = 0;
    };
    Frame frames_[kKept];
    unsigned at_ = 0;
};

// ---- The GPU's time between two recordings ----
/// From the end of one recording's command buffer to the start of the next one's (GPU clock ticks), split by the start of
/// the next one's upload command buffer when it had one that ran in between (upload: its first timestamp; 0 or outside the
/// two: none, or an older use's). idle: nothing of ours on the GPU; uploads: its upload command buffer (mirror syncs, texture
/// uploads, the readback pages' refresh, the page table). Both 0 when the end before is not known, the clock went back, or
/// the two are over a_pause_ns apart (a load, the menu: not a frame's gap)
struct Gap {
    int64_t idle_ns = 0, uploads_ns = 0;
};
constexpr Gap gap(uint64_t end_before, uint64_t upload, uint64_t begin, double ns_a_tick, int64_t a_pause_ns = 100000000) {
    if (!end_before || begin < end_before) return {};
    const int64_t all = (int64_t)((double)(begin - end_before) * ns_a_tick);
    if (all > a_pause_ns) return {};
    if (upload < end_before || upload > begin) return {all, 0};
    const int64_t up = (int64_t)((double)(begin - upload) * ns_a_tick);
    return {all - up, up};
}
/// Which of the line's columns a recording's gap goes to, by how many recordings of its frame before it had a draw or a
/// dispatch: 0 up to the frame's first such recording (the lead: over the submits that record none), 1 up to its second, and
/// so on; the last column for every one after the kGapColumns - 1 first
constexpr int kGapColumns = 13;
constexpr int gap_column(int working_before) {
    return working_before < 0 ? 0 : working_before >= kGapColumns ? kGapColumns - 1 : working_before;
}

// ---- Frame ahead: what the signal's job took that came with the signal (counters only; docs/dev/reference/architecture.md, The frame pipeline,) ----
// The frame's submits are in the render thread's hands ~2 ms before the CPU's signal, and its draws are recorded in the
// signal's job. Could a part have been recorded when the last submit came? Not if it took something that came after it.
// Counted per recording with a draw of the signal's job (a part):
//  - signal_pages: pages of the signal's capture (written between the last submit's capture and the signal's) that were
//    copied into a mirror in this part: a pool's dirty pages are copied when a part first binds the pool, so they are counted
//    for the first part that uses the pool, whichever of its pages that part reads, and not again for a later part;
//  - live_pages: dirty pages in no capture, copied from guest memory as it is at the replay.
struct PartInputs {
    int64_t signal_pages = 0, live_pages = 0;
};
/// Whether the part took nothing that came with the signal (of what is counted)
constexpr bool part_final(const PartInputs& p) { return p.signal_pages == 0 && p.live_pages == 0; }
/// The parts of the frames since the last log line
struct AheadTally {
    int64_t frames = 0;              // (frames with at least one part)
    int64_t parts = 0, final_parts = 0;
    int64_t by_signal = 0, by_live = 0;          // (parts not final, by what they took: a part may be in both)
    int64_t signal_pages = 0, live_pages = 0;    // (the pages those parts took)
    int64_t first_final = 0;         // (frames whose first part was final)
    int64_t first_three_final = 0;   // (frames whose first three parts were all final; all of them, where it has fewer)
    int index = 0;                   // (this frame's parts so far)
    bool three = true;               // (and whether its first three were final so far)
    constexpr void part(const PartInputs& p) {
        const bool fin = part_final(p);
        parts++, final_parts += fin;
        by_signal += p.signal_pages > 0, by_live += p.live_pages > 0;
        signal_pages += p.signal_pages, live_pages += p.live_pages;
        if (index == 0) first_final += fin;
        if (index < 3 && !fin) three = false;
        index++;
    }
    constexpr void frame_end() {
        if (index) frames++, first_three_final += three;
        index = 0, three = true;
    }
};
/// The share of the parts that were final, in percent (100 with no part)
constexpr double final_share(const AheadTally& t) { return t.parts ? 100.0 * (double)t.final_parts / (double)t.parts : 100.0; }

// ---- The hold (HOS_NVN_FRAME_OVERLAP): the next frame recorded while the GPU finishes the last one ----

// (the switch's values; host/nvn_native.c reads it, with the A/B, and tells the renderer at the limiter's wait: the frame's
// value when the wait will block, and 0 once when it turns off, rx_frame_overlap_tell in gpu/render/rx_nvn.h)
enum Mode : int { kOff = 0, kOn = 1, kGuard = 2 };

/// The run's setup: whether a hold can begin at all (each frame's own facts come after, BeginFacts)
struct Setup {
    bool render_thread = false;   // (the replay on a thread of its own: on the submitting thread there is nothing to overlap)
    bool batch = false;           // (RX_VK_BATCH: its own hold of the submits)
    bool mirrors = false;         // (pools mirrored in VRAM: without them the GPU reads guest memory in place)
    bool snapshots = false;       // (RX_VK_UB_SNAPSHOT, Intel's default: every uniform buffer read on the CPU as it is recorded)
};
constexpr const char* setup_refused(const Setup& s) {
    return !s.render_thread ? "no render thread"
           : s.batch        ? "batched submits"
           : !s.mirrors     ? "no VRAM mirrors"
           : s.snapshots    ? "uniform buffers copied as they are recorded (RX_VK_UB_SNAPSHOT)"
                            : nullptr;
}

/// (told the switch's value at a limiter's wait, 0 included) The takes' late pages left to their first use
/// (late_left_to_use) while the hold can begin: the switch on and the setup able to hold. Off, or a setup that refuses every
/// hold, and the takes wait for their late pages as without the switch
constexpr bool late_capture(int mode, const Setup& s) { return (mode == kOn || mode == kGuard) && setup_refused(s) == nullptr; }

/// At the limiter's wait: why the frame cannot be let on now (a short reason for the log), or nullptr when it can
struct BeginFacts {
    Setup setup;
    bool holding = false;         // (the frame before's hold not released yet)
    int open_events = 0;          // (events the work handed over waits for that the CPU signals and has not signalled)
};
constexpr const char* begin_refused(const BeginFacts& f) {
    return setup_refused(f.setup) ? setup_refused(f.setup)
           : f.holding            ? "the frame before still held"
           : f.open_events == 0   ? "no frame waiting for the CPU's signal"
           : f.open_events > 1    ? "more than one event waited for"
                                  : nullptr;
}

/// Whether a wait refused only because no frame waits for the CPU's signal yet is armed instead. OoT's Presentation_Thread
/// hands the frame's last submits over while the main thread is in the limiter's wait (18 Nov, the market, 16 cores: 85 of
/// the 105 samples of another thread in a submit fell inside the wait), so the submit that waits for the signal often comes
/// after the wait began: in the market 599 of 600 waits found none at their start. Armed, that submit begins the hold when
/// it is handed over, after its own job (the replay then stops at its wait, as frame_overlap_early wants); the CPU's signal
/// disarms, and so does the switch turned off. Anything else that refuses still refuses
constexpr bool arm_instead(const BeginFacts& f) {
    BeginFacts g = f;
    g.open_events = 1;
    return f.open_events == 0 && begin_refused(g) == nullptr;
}

/// An event wait and the values that meet it, as NVN has them (nvnCommandBufferWaitEvent: EQUAL, or GEQUAL with wrap-around).
/// vk_replay.cpp's event_wait_met is this. The hold is for one wait: the event, its mode and the value it wants
constexpr bool wait_met(uint32_t have, uint32_t mode, uint32_t want) {
    return mode == 0 ? have == want : (int32_t)(have - want) >= 0;
}
struct Wait {
    uint64_t gpu = 0;
    uint32_t mode = 0, want = 0;
    /// Whether the CPU's signal of event gpu with value v releases the hold: that event, a value that meets the wait. A write of
    /// another value to the same event (the frame's reset to 0, or any other) is not the signal the held work waits for: on the
    /// console that work would still be waiting on the GPU
    constexpr bool released_by(uint64_t g, uint32_t v) const { return gpu && g == gpu && wait_met(v, mode, want); }
};

/// At the JOB_EARLY, the render thread's queues as they stand: why the hold cannot begin (for the log), or nullptr. The frame's
/// queue must be stopped at that event's unmet wait, and be the only queue stopped at a wait for an event the CPU signals.
/// Other queues may be stopped at waits for events only the GPU signals: in the market (18 Nov) three worker queues wait at
/// a stage event the frame's own queue signals on the GPU, so the replay meets their waits as it records the frame in the
/// hold, and their recordings are held with it (ov_hold holds every recording made in the hold, in order). A queue blocked
/// without waiting (submits queued behind something else) refuses, as any other wait for the CPU does
struct EarlyFacts {
    bool holding = false;     // (the frame before's hold not released yet)
    int at_event = 0;         // (queues stopped at this event's unmet wait)
    int at_cpu_events = 0;    // (queues stopped at an unmet wait for any event the CPU signals, this one's included)
    int at_gpu_events = 0;    // (queues stopped at a wait for an event only the GPU signals)
    int other = 0;            // (queues blocked, not at a wait)
};
constexpr const char* early_refused(const EarlyFacts& e) {
    return e.holding              ? "the frame before still held"
           : e.at_event != 1      ? "its wait met or gone"
           : e.at_cpu_events != 1 ? "another queue stopped for the CPU"
           : e.other              ? "other work stopped"
                                  : nullptr;
}

/// A floor of the values the held work carries: past the newest present handed out when the hold is handed over (the work
/// before it all sent by then). Not a line between what went before the hold and what is held: a present handed over after
/// the hold began (the presenting thread a frame behind) is held work, and the frame before's submits under it were sent
constexpr uint64_t hold_from(uint64_t last_present_value) { return last_present_value + 1; }

/// In the hold, a capture is taken in its turn only if it was made by the early one (its number among the captures queued,
/// from 1): the ones made later hold the window's writes and are taken at the release, after the held work is recorded
constexpr bool take_now(uint64_t take_upto, uint64_t ordinal) { return !take_upto || ordinal <= take_upto; }

/// A mirror sync's copy of a page the CPU wrote: from the capture that took it, or (none, or in the hold) from guest memory
/// as the GPU finds it when it gets there
constexpr bool sync_from_capture(bool holding, bool in_capture) { return in_capture && !holding; }

/// (18 Nov) A mirror sync in the hold copies nothing and leaves its pool's pages unsynced: the window's sync at the release,
/// ahead of all the work recorded in the hold, copies them as the path without the hold would (from the captures taken
/// through the signal, sync_from_capture outside the hold). A copy recorded in the hold ran after that sync on the GPU and put
/// guest memory as the GPU then found it over it: pages the game wrote again after the signal (the guard, the market)
constexpr bool sync_deferred(bool holding) { return holding; }

/// (19 Nov, combo2 on main) A page whose newest stamp is a GPU write recorded in the hold (a storage buffer a draw or a dispatch
/// writes, a copy or a fill into a pool: memory_stamp_gpu at its recording) is the held work's own. Outside the hold a recording's
/// end marks its pools synced past such stamps (memory_end_submission), so no sync copies them; in the hold the pools' syncs are
/// deferred and their synced generation stays, so the window's sync found every such page newer than its mirror and, no capture
/// holding it, copied guest memory over the mirror: in the market (c20, stand-ovg20) ~750,000 pages every 600 submits from the
/// pools of the large storage buffers the frame's compute writes (none without the hold), the GPU's own results of the frames
/// before put back from guest memory as it was at the GPU's time. Such a page is synced from a capture that took a CPU write
/// newer than the pool's sync (made before the GPU's), else not copied: the mirror has the GPU's bytes. The stamps are let go
/// once the window's sync is recorded (a release without it keeps them for the next)
constexpr bool held_gpu_write_kept(bool newest_is_held_gpu_write) { return newest_is_held_gpu_write; }

/// (19 Nov) The window's sync covers the pools the held work bound (those whose syncs the hold deferred, and the mirrors made in
/// it), as the path without the hold syncs them for the same work; a pool it did not bind is synced by the work that binds it
/// next, from the captures taken by then. The sync of every mirror (as before a parallel replay's segments) copied the dirty
/// pages of 13-40 other pools a frame at the release, from guest memory as it was after the signal where no capture held them:
/// in the market while walking (stand-ovg-ov1, 19 Nov) 4,000-16,000 such pages every 600 presents, every one in a pool no held
/// recording bound, while the frames not held and the work after the release copied none from guest memory; 5-20 % of them
/// the game wrote again before the next wait (the guard's live-sync hazard, stand-ovg20 to stand-ovg27s)
constexpr bool window_syncs(bool bound_in_hold) { return bound_in_hold; }

/// A recording's write-backs noted in the page table now, or kept until it is sent (in the hold)
constexpr bool note_now(bool holding) { return !holding; }

/// (19 Nov) With the switch on, a capture's take does not wait for the write-backs its late pages missed (pages the CPU wrote that
/// a submission still on the GPU writes back): they are taken again from guest memory at their first use, after that work: a
/// read of the replay's on the CPU (as RX_VK_LATE_DEFER), a mirror sync or a mirror made outside the hold, and the release (before
/// the window's sync and the held work, whose copies from the captures run after it). With RX_VK_LATE_FIX=0 (the played
/// configuration) the take of the next frame's first submit waited for the frame before's GPU work every frame (its capture holds
/// the stage-event page 0x100d6c8000, which the CPU resets and the GPU's work writes back: 2.0-2.9 ms a take, stand-ovg-ov4), as
/// the overlap sends that work earlier than the path without it: the hold then began only once the GPU was done, recorded nothing
/// ahead, and the overlap was 1.5 % slower than without it (late_wait_ms 0.00 off, 2.85-2.97 on, ab16-ov2)
constexpr bool late_left_to_use(bool overlap_on) { return overlap_on; }

/// The held recordings: at kMaxHeld the hold is full, and until its release the render thread records nothing that would
/// begin another recording: no part ends (the one open goes on), no submit is replayed (it waits in its queue's list, as
/// behind a wait, with its memory work done), no stopped queue goes on, and a present waits. After the bound at most the
/// recording open then ends (held too) and the release's window sync is made: kRecordings (48) never comes round to a held
/// slot (vk_replay.cpp asserts it). Nothing is sent early: the held work goes only at the signal. In the market a hold
/// holds 1-2 recordings (19 Nov): the bound is a guarantee, not a cost
constexpr size_t kMaxHeld = 40;
constexpr size_t kAfterFull = 2;
constexpr bool hold_full(size_t held) { return held >= kMaxHeld; }

/// The release, at the CPU's signal that meets the held wait (Wait::released_by) and nowhere else, in this order (Ops: the
/// renderer's, or the check's model):
///  late_again: the late pages the takes left (late_left_to_use), taken again from guest memory now that the work they missed
///             is done, before the window's sync and the held work copy from their captures (mirrors made in the hold too)
///  take_late: the captures made since the early one, in their order, taken now (the window's writes; the pages they held
///             appended to late)
///  notes:     the held recordings' write-back notes, in their order
///  sync_all:  one recording that syncs the mirrors the held work bound (window_syncs), sent ahead of the held ones; their
///             pools count as synced for the recordings after
///  send_held: the held recordings, in their order
///  releases:  the textures and programs let go meanwhile (after the work that may use them)
///  resume:    what the bound left (hold_full): the submits put in their queues' lists and the stopped queues, on as their
///             waits allow, in their order, after the held work
template <class Ops>
void release(Ops& ops, std::vector<uint32_t>& late) {
    late.clear();
    ops.late_again();
    ops.take_late(late);
    ops.notes();
    ops.sync_all();
    ops.send_held();
    ops.releases();
    ops.resume();
    std::sort(late.begin(), late.end());
    late.erase(std::unique(late.begin(), late.end()), late.end());
}

/// The events the held work waits for, the replay's early values against the CPU's: a hold gives the event the value the open
/// wait wants, for the replay only (guest memory and the presenting thread's wait keep the CPU's). The CPU's signals of that
/// event until one meets the wait are counted (unmet: another value, the reset to 0 among them) and leave it open; the one
/// that meets it closes it (matched). A hold begun with one still open (never_signalled) cannot happen without an early
/// release, which there is not: counted all the same
struct Ledger {
    std::vector<Wait> open;
    int64_t early_n = 0, matched = 0, unmet = 0, never_signalled = 0;
    void early(const Wait& w) {
        for (Wait& e : open)
            if (e.gpu == w.gpu) {   // (one still open: its signal never came)
                never_signalled++;
                e = w;
                early_n++;
                return;
            }
        open.push_back(w);
        early_n++;
    }
    /// every CPU signal of an event; true when it met an open early value (and closed it)
    bool cpu_signal(uint64_t gpu, uint32_t value) {
        for (size_t i = 0; i < open.size(); i++) {
            if (open[i].gpu != gpu) continue;
            if (!open[i].released_by(gpu, value)) {
                unmet++;
                return false;
            }
            matched++;
            open.erase(open.begin() + (ptrdiff_t)i);
            return true;
        }
        return false;
    }
};

/// The guard's look at one window: the pages the replay read on the CPU in the hold and those it wrote itself (reports,
/// small clears: not the game's), against the window's pages (the late captures')
struct Guard {
    std::vector<uint32_t> read, wrote;
    void clear() { read.clear(), wrote.clear(); }
    struct Found {
        int64_t late = 0;        // (the window's pages)
        int64_t cpu_read = 0;    // (of them, read by the replay on the CPU in the hold: read as they were before the window)
        std::vector<uint32_t> first;   // (the first few of those)
    };
    /// late sorted and unique; read and wrote are sorted here
    Found check(const std::vector<uint32_t>& late) {
        std::sort(read.begin(), read.end());
        read.erase(std::unique(read.begin(), read.end()), read.end());
        std::sort(wrote.begin(), wrote.end());
        Found f;
        f.late = (int64_t)late.size();
        for (uint32_t p : read) {
            if (!std::binary_search(late.begin(), late.end(), p)) continue;
            if (std::binary_search(wrote.begin(), wrote.end(), p)) continue;
            f.cpu_read++;
            if (f.first.size() < 8) f.first.push_back(p);
        }
        return f;
    }
};

}   // namespace mkwvk::frame_overlap
