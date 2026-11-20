"""Frame overlap: what a frame's recordings do to the game's memory, and where the GPU's time goes between them
(gpu/vk/frame_overlap.h, gpu/vk/vk_replay.cpp; docs/dev/reference/architecture.md, The frame pipeline), and (longshot)
HOS_NVN_FRAME_OVERLAP, the next frame recorded while the GPU finishes the last one and held until the CPU's signal (the hold).

The counters. OoT's main thread waits once a frame, with no timeout, for the fence of the frame before's present, and makes
the CPU signal its next frame's work waits for only after it: the render thread gets a frame once the GPU has finished the
one before. The renderer counts, per recording, whether it reads the game's memory at the GPU's time and whether its part's
end writes any back, and the GPU's time between recordings, idle and in upload command buffers, by where in the frame. An
early answer to the game's wait (RX_VK_FRAME_WAIT_EARLY), short first parts and a look of the render thread before it
sleeps were each built, measured to gain nothing, and removed (the page has the numbers). Read from the source:
- the game's waits are wait(), parts end by maybe_split alone, and the render thread sleeps on its queue: none of the
  three removed things is back;
- every recording is counted at its end, before its submit; a frame ends at its present's own recording;
- a draw or dispatch is only counted where it pushes its constants: nothing there ends a part;
- the presenter thread (on every PC) has the swapchain to itself: present_image waits for it before it acquires.

The hold. OoT's frame limiter waits once a frame for the frame before's fence (nvnSyncWait returning to 0x8042cde0), then
runs the RenderDisplay's calcGPU stage (the views' uniform buffers; readbacks of the GPU's results), reads the GPU's
timestamps and signals the event the frame's command buffers wait for at their start. With the switch the render thread
records the frame from that wait on and holds it until the CPU's signal that meets the frame's wait (the event and a value
that meets it, by the wait's mode): at that signal and nowhere else the window's captures are taken, one recording syncs the
mirrors ahead of the held work, and the held work goes out in its order. At the bound the hold records nothing more until
then; a present waits behind it or is made with its recording held.

Compiled and run (tests/frame_overlap_test.cpp): the counters' rules, then the hold's over a made-up guest window, frame
after frame with two syncs and two events in turn: off and on, long frames, a CPU signal of the frame's event with another
value before the one that meets the wait, each present handed over in the next frame's hold, and frames past the bound.
Every read of every part must be the console's (memory as at the signal, the frame's own GPU writes in their order), in
every run; no recording goes to the GPU in a hold; a readback in the window never waits for held work; the replay's reads in
the hold see memory as at the wait; the event ledger balances; the guard finds exactly the reads planted in the hold. Then
the switch's transitions (0 -> 1 -> 0 -> 2 -> 0: what the host tells the renderer, rx_frame_overlap_tell, and what the
renderer keeps on, late_capture, only where a hold can begin). Then broken variants of the headers, built with FO_MODEL_ONLY
(their compile-time checks off: the model alone must catch them), must fail: among them the hold released by a signal of its
event whatever the value, no bound, the switch's off not told, the late pages left whatever the setup.

Read from the source for the hold: the host's call at the limiter's wait (its lr, the A/B, the values, off told once), the
renderer's table and version, the guard's wrappers put in the host's table at the renderer's start (the host pointer never
replaced), and each hook in the renderer: no release but at the signal's number, nothing begun at the bound.

python -I -B tests/test_frame_overlap.py [--cxx clang++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def fail(why):
    raise SystemExit("FAIL: " + why)


def need(cond, why):
    if not cond:
        fail(why)


def in_order(text, parts, why):
    at = -1
    for part in parts:
        k = text.find(part, at + 1)
        if k <= at:
            fail("%s (%r)" % (why, part))
        at = k


def check_source():
    vk = ROOT / "gpu" / "vk"
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    table = (vk / "switches.def").read_text(encoding="utf-8")
    page = (ROOT / "docs" / "dev" / "reference" / "architecture.md").read_text(encoding="utf-8")
    need('#include "frame_overlap.h"' in replay, "vk_replay.cpp no longer includes frame_overlap.h")

    # (the early wait is gone: measured, nothing to gain)
    need("t.nvn_wait = wait;" in replay and '"RX_VK_FRAME_WAIT_EARLY"' not in replay and "RX_VK_FRAME_WAIT_EARLY" not in table,
         "the game's waits are not wait(), or the removed early wait is back")
    need("\n## The frame pipeline\n" in page and "vk: frame overlap (600 presents)" in page and "Answering the frame wait early" in page,
         "docs/dev/reference/architecture.md lost the frame pipeline's section, its log line or the record of the early wait")

    # (every recording counted at its end; a frame ends at its present's own recording)
    end = block(replay, "void fo_recording_end(const Recording& r) {")
    need("const uint64_t seq = rec_seq + 1;" in end, "a recording is not counted with the number its submit gives it")
    need("frame_overlap::RecordingFacts f{fo.follows - fo.follows0, wb - fo.wb0, memory_in_place_part(), r.part};" in end,
         "a recording's facts are not the readers, the bytes written back and the in-place part since the recording before")
    need("fo_slots[r.slot] = {seq, frame_overlap::gap_column(fo.frame_working)};" in end, "a recording's place in its frame is not kept")
    noted = end[end.index("if (!present || r.value != present) return;"):]
    need("fo.frame_working = 0;" in noted, "a frame's counts do not begin again at its present's own recording")
    need(block(replay, "void gpu_time_end(Recording& r) {").lstrip().split("\n")[1].strip().startswith("fo_recording_end(r);"),
         "a recording is not counted at its end, before its submit")
    need(replay.count("fo_present.store(") == 3,
         "the render thread does not name each present before it is made (the job's and the held one's), and only those")
    for site in ("present_value = j.value;", "present_value = held_present.value;"):
        at = replay[replay.index(site):]
        need(at.index("fo_present.store(") < at.index("do_present("),
             "a present's value is not set for the frame's end before the present is made: " + site)
    collect = block(replay, "void fo_collect(const Recording& r, const uint64_t* t) {")
    need("frame_overlap::gap(fo.last_end, up, t[0], period);" in collect and "fo.last_end = 0;" in collect and
         "fo_st.idle_ns[s.column] += g.idle_ns, fo_st.uploads_ns[s.column] += g.uploads_ns;" in collect,
         "the GPU's time between recordings is not split into idle and uploads by place, or counts across a recording with no timestamps")
    begin = block(replay, "void fo_recording_begin(const Recording& r) {")
    need("vkCmdWriteTimestamp2(r.upload, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, fo_up_pool, (uint32_t)r.slot);" in begin and
         "r.cmd" not in begin, "the uploads' timestamp is not written at the start of the recording's upload command buffer")
    need("fo_log(frames);" in block(replay, "void bh_log() {") and
         '"vk: frame overlap (600 presents): ' in block(replay, "void fo_log(double frames) {") and
         '"vk: frame overlap, by place: ' in block(replay, "void fo_log(double frames) {"),
         "the frame overlap's line is not logged with the render thread's, or changed its name")

    # (each draw and dispatch only counted where it pushes its constants; the removed things stay removed)
    push = block(draw, "void push_constants(VkCommandBuffer cmd, const Program& p, const Targets* at, uint32_t fallback_first = 0) {")
    need(push.index("frame_overlap_op(follows);") < push.index("if (!p.uses_push) return;") and "bool follows = !at;" in push and
         "follows |= st.info.uses_global_memory;" in push, "a draw or dispatch is not counted, or not as reading the game's memory when it does")
    op = block(replay, "void frame_overlap_op(bool follows) {")
    need("fo.follows += follows;" in op and "part_end_wanted" not in op and "split_part(" not in op,
         "counting a draw ends a part: the short first parts are back")
    need("kRenderSpinUs" not in replay and "std::this_thread::yield();" not in block(replay, "void replay_thread_main() {"),
         "the render thread looks for a job before it sleeps again")

    # (frame ahead: counters only. A part of the signal's job is tallied with what the mirror syncs took since the part before)
    memory = (vk / "vk_memory.cpp").read_text(encoding="utf-8")
    need("fa.tally.part({cap - fa.cap0, live - fa.live0});" in end and "if (fa_in_signal.load(" in end and "fa.tally.frame_end();" in noted,
         "a part of the signal's job is not tallied with what it took, or the tally's frame does not end at the present")
    sig = block(replay, "void fa_signal_begin() {")
    need(sig.index("memory_capture_peek(&pages, &pools);") < sig.index("memory_sync_sources(&fa.cap0, &fa.live0);") <
         sig.index("fa_in_signal.store(true"), "the signal's capture is not looked at, or the parts' counts do not start, before the job records")
    job = replay[replay.index("case JOB_EVENT_SIGNAL:"):]
    need(job.index("if (j.id) fa_signal_begin();") < job.index("memory_take_capture(j.queue, completed());") <
         job.index("burst_end();") < job.index("fa_in_signal.store(false"),
         "the signal's capture is looked at after it is taken, or the count runs on past the signal's job")
    peek = block(memory, "void memory_capture_peek(int64_t* pages, int64_t* pools) {")
    need("captures.front()->pages" in peek and "pop_front" not in peek and "std::move" not in peek,
         "looking at the next capture takes it, or changes it")
    need("*capture = st_sync_cap_pages, *live = st_sync_live_pages;" in block(memory, "void memory_sync_sources(int64_t* capture, int64_t* live) {"),
         "the parts' counts are not mirror_sync's own (this submit's capture, guest memory as it is)")
    need('"vk: frame ahead (600 presents): ' in block(replay, "void fo_log(double frames) {") and "vk: frame ahead (600 presents)" in page,
         "the frame ahead line is gone from the log or from the page")
    for word in ("part_end_wanted", "submit_recording(", "vkQueueSubmit", "split_part("):
        need(word not in sig, "the frame ahead counters change what is recorded or submitted: " + word)

    # (the presenter thread: the swapchain is one thread's at a time)
    image = block(replay, "void present_image(")
    need(image.rindex("present_thread_drain();", 0, image.index("vkAcquireNextImageKHR(")) > image.index("frame_index = (slot + 1) % slots;"),
         "present_image acquires the next image while the presenter thread may still present the last")
    copy = block(replay, "bool presenter_wait_copy(VkFence done) {")
    need("step < 40;" in copy and "presenter_wait_idle(lk, 5000)" in block(replay, "void present_thread_drain() {"),
         "the presenter's own wait for the copy is not shorter than a drain's wait for the presenter")


def source_checks():
    native = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    rx = (ROOT / "gpu/render/rx_nvn.h").read_text(encoding="utf-8")
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    main_cpp = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")

    # (the host: OoT's limiter only; told before its blocking wait, its virtual core still held, and at a wait that does not
    # block too, so that the switch turned off is told; the switch with the A/B; what is told, rx_frame_overlap_tell)
    wait = block(native, "NV(nvnSyncWait) {")
    in_order(wait, ["if (rx_nvn_wait(s->fence, 0)) {", "frame_overlap_at_wait(c->x[30], 0);", "RET(NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);",
                    "frame_overlap_at_wait(c->x[30], 1);", "const int away = hos_vcore_away();"],
             "nvnSyncWait: the overlap's call at a wait that does not block (0) and before a blocking wait gives up its core (1)")
    at_wait = block(native, "static void frame_overlap_at_wait(uint64_t lr, int blocks) {")
    need("lr != 0x8042cde0 || hos_game_is_mkw()" in at_wait, "the call is OoT's frame limiter's alone (lr 0x8042cde0)")
    need('hos_ab_value("HOS_NVN_FRAME_OVERLAP", frame_overlap_mode())' in at_wait, "the switch is read with the A/B at each wait")
    in_order(at_wait, ["const int tell = rx_frame_overlap_tell(m, blocks, told);", "if (tell < 0) return;",
                       "rx_nvn_frame_overlap(tell);", "told = tell;"],
             "frame_overlap_at_wait: the renderer told by rx_frame_overlap_tell (the value on a blocking wait; 0 once when off)")
    need("static inline int rx_frame_overlap_tell(int mode, int blocks, int told) {" in rx,
         "gpu/render/rx_nvn.h: rx_frame_overlap_tell (the host's rule, which the model checks) is gone")
    mode = block(native, "static int frame_overlap_mode(void) {")
    for word in ('!strcmp(e, "on") ? 1', '!strcmp(e, "guard") ? 2', "env_value_off(e) ? 0", "if (v < 0 || v > 2) v = 0;"):
        need(word in mode, "frame_overlap_mode: %s" % word)
    need("vk->version >= 36 && vk->nvn_frame_overlap" in block(backend, "void rx_nvn_frame_overlap(int mode) {"),
         "rx_nvn_frame_overlap asks a version 36 renderer only")
    need(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 36 and
         "void (*nvn_frame_overlap)(int mode);\n} MkwVkRenderer;" in api, "MkwVkRenderer ends with nvn_frame_overlap (version 36)")
    need("t.nvn_frame_overlap = frame_overlap_queued;" in replay, "the renderer's table does not give frame_overlap_queued")
    need(re.search(r"^SW\(HOS_NVN_FRAME_OVERLAP, attempt, enum, ", table, re.M), "gpu/vk/switches.def has no row for the switch")
    need('"HOS_NVN_FRAME_OVERLAP": "host/nvn_native.c"' in (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8"),
         "tests/test_hos_ab.py's WIRED does not name the switch")

    # (the renderer told: what it keeps on follows the value, the eligibility first; off disarms; a hold under way untouched)
    queued = block(replay, "void frame_overlap_queued(int mode) {")
    in_order(queued, ["setup.render_thread = async_on(), setup.batch = batch_on(), setup.mirrors = pools_mirrored();",
                      "memory_overlap_late_on(ovl::late_capture(mode, setup));", "if (mode == ovl::kOff) {",
                      "ov_armed.store(0, std::memory_order_relaxed);", "return;", "std::lock_guard lk(submit_order_mu);",
                      "if (ovl::arm_instead(f)) {", "ov_armed.store(mode,", "return;", "ov_armed.store(0,", "ovl::begin_refused(f)",
                      "ov_begin_locked(mode, w);"],
             "frame_overlap_queued: the late pages by late_capture (setup first), off disarms, then armed, refused or begun")
    need("ov_release(" not in queued and "ov.holding" not in queued, "frame_overlap_queued touches a hold under way")

    # (the guard's watch: in the host's table itself, at the renderer's start, before any of its threads; the pointer never moved)
    need(not re.search(r"\bhost\s*=\s*&", replay), "vk_replay.cpp points the host pointer at another table")
    entry = main_cpp[main_cpp.index("host = &host_storage;"):]
    need(entry.index("frame_overlap_watch_install(host_storage);") < entry.index("if (!load_global()) {"),
         "vk_main.cpp: the guard's wrappers are not put in right after the host's table is copied, before the renderer starts")
    install = block(replay, "void frame_overlap_watch_install(MkwVkHost& table) {")
    in_order(install, ["ov_real_read = table.gpu_read, ov_real_write = table.gpu_write;",
                       "table.gpu_read = ov_read, table.gpu_write = ov_write;", "memory_overlap_reads_watched();",
                       "ov_watched.store(true"],
             "frame_overlap_watch_install: the table's own entries wrapped, the reads as submitted seen through them")
    need(replay.count("frame_overlap_watch_install(") == 1 and main_cpp.count("frame_overlap_watch_install(") == 1,
         "the guard's wrappers are put in from the renderer's entry alone")

    # (the memory side: each rule of the header where the hold changes something, and nothing without it)
    take = block(mem, "bool memory_take_capture(uint64_t value, uint64_t completed) {")
    in_order(take, ["if (ov_pretaken > 0) {", "ov_pretaken--;", "if (!captures.empty()) {",
                    "if (!frame_overlap::take_now(ov_take_upto, cap_popped + 1)) {", "ov_skipped++;", "captures.pop_front();",
                    "cap_popped++;"],
             "memory_take_capture: one taken ahead by the release skipped; a capture made in the window left (counted)")
    late = block(mem, "int64_t memory_overlap_take_late(")
    in_order(late, ["n = ov_skipped + extra;", "ov_skipped = 0;", "captures.pop_front();", "cap_popped++;",
                    "late.insert(late.end(), c->pages.begin(), c->pages.end());", "capture_late_at_replay(*c);",
                    "take_capture(std::move(c), value, completed);"],
             "memory_overlap_take_late: the takes left and the signal's, in their order, their pages the window")
    through = block(mem, "int64_t memory_overlap_take_through(uint64_t upto, uint64_t value, uint64_t completed, std::vector<uint32_t>& late) {")
    in_order(through, ["asked = ov_skipped;", "if (captures.empty() || cap_popped >= upto) break;",
                       "ov_pretaken += std::max<int64_t>(0, taken - asked);"],
             "memory_overlap_take_through: every capture through the signal's, the ones not asked for yet left to their takers")
    need("cap_popped++" in late and "cap_popped++" in through and mem.count("captures.pop_front();") == 3,
         "the capture queue is popped by memory_take_capture, memory_overlap_take_late and memory_overlap_take_through alone")
    note = block(mem, "void wb_pages_note(uint64_t guest_lo, uint64_t guest_hi, uint64_t value, uint64_t part) {")
    in_order(note, ["std::lock_guard lk(wb_pages_mu);", "if (ov_holding_mem.load(std::memory_order_relaxed)) {",
                    "ov_notes.push_back({guest_lo, guest_hi, value, part});", "return;", "wb_ever.mark("],
             "wb_pages_note: a held recording's write-back is kept, under the page table's lock, before anything is noted")
    header = (ROOT / "gpu/vk/frame_overlap.h").read_text(encoding="utf-8")
    need("constexpr bool note_now(bool holding) { return !holding; }" in header,
         "frame_overlap.h: note_now is no longer !holding, which wb_pages_note writes out")
    need("for (const OvNote& n : notes) wb_pages_note(n.lo, n.hi, n.value, n.part);" in block(mem, "void memory_overlap_notes() {"),
         "memory_overlap_notes notes the kept ones through wb_pages_note")
    sync = block(mem, "void mirror_sync(Pool& p) {")
    in_order(sync, ["if (frame_overlap::sync_deferred(", "ov_deferred.push_back(&p);", "return;", "late_again_locked(p.lo, p.hi);"],
             "mirror_sync: a sync in the hold deferred to the window's sync, its pool noted; outside it the late pages first")
    in_order(sync, ["frame_overlap::held_gpu_write_kept(std::binary_search(ov_gpu_gens.begin(), ov_gpu_gens.end(), pg))",
                    "st_ov_own_kept++;", "continue;", "if (dirty && frame_overlap::sync_from_capture("],
             "mirror_sync: a page whose newest stamp is the held work's own GPU write is not copied over by the CPU's")
    hold = block(mem, "void memory_overlap_hold(uint64_t take_upto) {")
    need("ov_take_upto = take_upto;" in hold and "ov_holding_mem.store(take_upto != 0" in hold and
         "ov_gpu_noting.store(take_upto != 0" in hold, "memory_overlap_hold sets the takes' limit, the hold and the GPU writes' notes")
    in_order(block(mem, "void memory_stamp_gpu(uint64_t guest, uint64_t size) {"),
             ["memory_stamp(guest, size);", "if (ov_gpu_noting.load(std::memory_order_relaxed)) ov_gpu_gens.push_back(gen_now);"],
             "memory_stamp_gpu: a GPU write recorded in the hold noted by the stamp it was given")
    need("ov_gpu_gens.clear();" in block(mem, "void memory_overlap_synced() {"), "memory_overlap_synced lets the list go")
    wsync = block(mem, "void memory_sync_window_mirrors() {")
    in_order(wsync, ["bound.swap(ov_deferred);", "for (Pool* p : bound) {", "if (!frame_overlap::window_syncs(true)", "mirror_sync(*p);",
                     "if (frame_overlap::window_syncs(false))", "msync_pass_flush();"],
             "memory_sync_window_mirrors: the pools the held work bound, by frame_overlap::window_syncs, in one pass")
    in_order(block(mem, "bool mirror_make(Pool& pool) {"),
             ["if (!ov_holding_mem.load(std::memory_order_relaxed)) late_again_locked(p->lo, p->hi);", "mirror_synced.push_back(p);",
              "if (ov_holding_mem.load(std::memory_order_relaxed)) ov_deferred.push_back(p);"],
             "mirror_make: outside the hold the late pages first; a mirror made in the hold is covered by the window's sync")
    in_order(block(mem, "bool take_capture(std::unique_ptr<Capture> c, uint64_t value, uint64_t completed) {"),
             ["frame_overlap::late_left_to_use(ov_late_on.load(std::memory_order_relaxed));",
              "else if (ov_left && c->late_pv.size() == c->late.size()) wait = late_defer_split(*c, deferred, deferred_pv);"],
             "take_capture: the late pages left only while late_capture says (memory_overlap_late_on)")
    need("ov_watch" not in mem and "kProbe" not in header, "the probe (=3) is back")

    # (the renderer: held at a recording's end, sent at the release with the ends made then)
    submit = block(replay, "void submit_recording(Recording& r, bool signal_value = true, uint64_t signal_at = 0) {")
    in_order(submit, ["const bool resend = r.held;", "r.held = false;", "if (!resend) {", "vkEndCommandBuffer(r.upload);",
                      "vkEndCommandBuffer(r.cmd);", "rec_end_pos[r.slot] = rec::produced();",
                      "if (ov_hold(r, uploads, signal_value, signal_at)) return;", "VkSemaphoreSubmitInfo signal{"],
             "submit_recording: a held recording's ends are made once, before it is held, and its submit follows at the release")
    # (point 1: no way out of the hold but the signal: no bound, present, time or slot sends held work)
    need(replay.count("ov_release(") == 3, "ov_release is called from somewhere other than the signal's job and a recording's end")
    ovh = block(replay, "bool ov_hold(Recording& r, bool uploads, bool signal_value, uint64_t signal_at) {")
    in_order(ovh, ["if (!ov.holding) return false;", "if (ov_sig_id.load(std::memory_order_acquire) == ov.id) {",
                   "ov_release(0, true, ov_sig_capture.load(std::memory_order_relaxed));", "return false;", "r.held = true",
                   "ov.held.push_back(&r);", "if (!ov.full && ovl::hold_full(ov.held.size())) ov.full = true"],
             "ov_hold: released between recordings only by this hold's signal; at the bound held all the same, the hold full")
    need("if (r.held) ov_held_slot_fatal();" in block(replay, "void recording_wait(Recording& r) {") and
         "replay_fatal(" in block(replay, "void ov_held_slot_fatal() {") and
         "ov_release" not in block(replay, "void recording_wait(Recording& r) {"),
         "recording_wait: a held slot coming round sends the held work instead of being impossible")
    need("static_assert(ovl::kMaxHeld + ovl::kAfterFull < (size_t)kRecordings" in replay,
         "the bound and what follows it are not checked against the recording ring")
    for marker, what in (("void split_part(VkCommandBuffer& cmd) {", "split_part"), ("void schedule() {", "schedule"),
                         ("void drain(int why) {", "drain")):
        need("ov_full()" in block(replay, marker), "%s goes on at the hold's bound" % what)
    sj = block(replay, "void submit_job(std::vector<uint64_t>& handles, uint64_t value, uint64_t queue) {")
    in_order(sj, ["if (ov_full()) it = qruns.try_emplace(queue).first", "it->second.blocked() || ov_full()", "submit_memory_work(value);",
                  "it->second.later.push_back({std::move(handles), value});", "return;", "run_submit("],
             "submit_job: at the hold's bound a submit waits in its queue's list (its memory work done), not replayed")
    loop = block(replay, "void replay_thread_main() {")
    need("ov.since" not in replay and "gate_ms()" not in between(loop, "for (;;) {", "if (!have) {").replace(
        "q_jobs.front().queued + gate_ms()", ""), "the hold has a time limit again")
    need("&& !ov.full" in between(loop, "if (!have) {", "update_blocked();"), "a present held at the hold's bound is made before the release")
    need("if (ov_holding_now()) return true;" in block(replay, "bool cpu_wait_unmet() {"),
         "cpu_wait_unmet: a present does not wait behind the hold as behind a CPU wait not met")
    in_order(between(loop, "case JOB_PRESENT:", "case JOB_TEXTURE_RELEASED:"),
             ["if (present_held) held_present_run(true);", "if (cpu_wait_unmet()) {", "drain(0);", "ov_present();", "do_present("],
             "a present waits behind the hold, and releases nothing")
    rel = block(replay, "void ov_release(int64_t extra, bool locked, uint64_t through) {")
    in_order(rel, ["if (!ov.holding) return;", "ov.holding = false;", "memory_overlap_hold(0);", "ovl::release(ops, late);"],
             "ov_release: the hold off (captures in their turn, syncs from them) before frame_overlap::release")
    need("ov_resume_left();" in loop and "resume_queue(bq, false);" in block(replay, "void ov_resume_left() {"),
         "what the bound left is not let on after the release, unforced")
    ops = block(replay, "struct OvOps {")
    in_order(block(ops, "void sync_all() {"),
             ["Recording& r = begin_recording(value());", "memory_begin_submission();", "memory_sync_window_mirrors();",
              "memory_end_submission(r.cmd, r.part);", "r.part = 0;", "submit_recording(r, false, 0);", "memory_overlap_synced();"],
             "the window's sync: one recording of its own, the mirrors the held work bound synced, their pools synced as of it")
    need("return std::max({ov.newest, ov.from, q_values.load()});" in block(ops, "uint64_t value() const {"),
         "the window's captures and sync are not kept for the work handed over by the release")
    need("void late_again() { memory_overlap_late_resolve(); }" in ops, "OvOps::late_again: the release takes the late pages again first")
    need("memory_overlap_take_late(extra, value(), completed(), late);" in block(ops, "void take_late(std::vector<uint32_t>& late) {"),
         "the release takes the window's captures")
    need("for (Recording* h : ov.held) submit_recording(*h, h->held_signal, h->held_at);" in block(ops, "void send_held() {"),
         "the held recordings are sent in their order with the signals they were to send")

    # (point 2: the signal that meets the held wait, by its value, carries the hold's number; nothing else releases)
    in_order(block(replay, "bool ov_begin_locked(int mode, const ovl::Wait& wait) {"),
             ["memory_capture_submit();", "if (early == before) {", "ov_window.store(true", "ov_pending.id = ++ov_next_id, ov_pending.wait = wait;",
              "j.ov_id = ov_pending.id;", "j.ev_gpu = wait.gpu, j.ov_mode = wait.mode, j.ev_value = wait.want;", "j.from = ovl::hold_from(",
              "enqueue(std::move(j));"],
             "ov_begin_locked: the early capture, the hold's number and its whole wait, then its job, in the submits' order")
    owaits = block(replay, "int ov_open_cpu_waits(ovl::Wait* out) {")
    need("x.gpu != out->gpu || x.mode != out->mode || x.want != out->want" in owaits,
         "ov_open_cpu_waits: two waits of one event with another mode or value taken as one")
    sig_q = block(replay, "void event_signal_queued(uint64_t gpu, uint32_t value) {")
    in_order(sig_q, ["std::lock_guard lk(submit_order_mu);", "ov_armed.exchange(0,", "bh_signal_meets(gpu, value)", "memory_capture_submit();",
                     "if (ov_pending.id && ov_pending.wait.released_by(gpu, value)) {", "j.ov_id = ov_pending.id;",
                     "ov_sig_capture.store(memory_capture_newest()", "ov_sig_id.store(ov_pending.id,", "ov_pending.id = 0;",
                     "enqueue(std::move(j));"],
             "event_signal_queued: only a value that meets the held wait carries the hold's number, its capture made first")
    need("ov_sig_id.store(" not in replay.replace("ov_sig_id.store(ov_pending.id,", ""),
         "the hold's signal number is set anywhere but by the signal that meets its wait")
    sig = between(loop, "case JOB_EVENT_SIGNAL:", "ev_values[j.ev_gpu] = j.ev_value;")
    in_order(sig, ["ov.ledger.cpu_signal(j.ev_gpu, j.ev_value);", "if (ov.holding && j.ov_id && j.ov_id == ov.id) {",
                   "ov_release(j.id ? 1 : 0, false, 0);", "} else if (j.id) {", "memory_take_capture(j.queue, completed());"],
             "the CPU's signal releases the hold only by its number (its value met the wait); otherwise its capture as before")
    need("return frame_overlap::wait_met(have, mode, want);" in block(replay, "bool event_wait_met(uint32_t have, uint32_t mode, uint32_t want) {"),
         "event_wait_met and the hold's release judge a wait by different rules")
    early = block(replay, "void frame_overlap_early(Job& j) {")
    in_order(early, ["memory_take_capture(j.queue, completed());", "const ovl::Wait wait{j.ev_gpu, j.ov_mode, j.ev_value};",
                     "if (const char* why = ovl::early_refused(e)) {", "ov.id = j.ov_id, ov.wait = wait",
                     "memory_overlap_hold(j.value);", "ov.ledger.early(wait);", "ev_values[j.ev_gpu] = j.ev_value;", "schedule();"],
             "JOB_EARLY: its capture first; the hold begun only with one queue stopped at that wait, its number and wait kept")
    sq = block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {")
    in_order(sq[sq.rindex("std::lock_guard lk(submit_order_mu);"):],
             ["memory_capture_submit();", "bh_note_waits(handles, n);", "enqueue(std::move(j));", "ov_submit_armed();"],
             "submit_q: an armed begin after the submit's own job (the replay stops at its wait before the JOB_EARLY)")
    for kind in ("case JOB_TEXTURE_RELEASED:", "case JOB_PROGRAM_RELEASED:"):
        need(between(loop, kind, "if (blocked_n.load()) {").count("if (ov.holding) {") == 1,
             "%s: kept while held work may use it" % kind)
    enq = block(replay, "void enqueue(Job&& j) {")
    need("(j.kind == JOB_EARLY || (j.kind == JOB_SUBMIT && ov_window.load(" in enq and "gate_upto = q_handed;" in enq,
         "enqueue: the frame let on lets its jobs go without its present")
    need("if (j.kind == JOB_EVENT_SIGNAL && j.ov_id) ov_window.store(false" in enq, "the hold's own signal ends the gate's leave")
    # (the guard: reads as submitted by their bytes, other reads by page and bytes, the replay's own writes kept apart)
    ovr = block(replay, "int ov_read(uint64_t gpu, void* dst, uint64_t n) {")
    need("!memory_overlap_in_submitted_read()" in ovr, "ov_read: the guard's page-level look takes the reads as submitted too")
    in_order(ovr, ["const int r = ov_real_read(gpu, dst, n);", "memory_overlap_direct_read(gpu, dst, n, __builtin_return_address(0));"],
             "ov_read: the guard's other reads looked at by their bytes too")
    need("memory_overlap_own_write(gpu, src, n, __builtin_return_address(0), ov_real_read, ov_write_tag);" in
         block(replay, "int ov_write(uint64_t gpu, const void* src, uint64_t n) {"),
         "ov_write: the render thread's own writes of guest memory are not given to the guard's byte look")
    in_order(rel, ["memory_overlap_reads_record(false);", "ovl::release(ops, late);", "const ovl::Guard::Found f = ov.guard.check(late);",
                   "memory_overlap_reads_check(late, &ov.reads_in_window,"],
             "ov_release: the reads as submitted in the hold looked at byte for byte once the window's captures are taken")
    # (the upscalers' camera: read on the CPU at the scene's draws, which the hold records before calcGPU writes it: noted at the
    # release instead, from the window's captures)
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    in_order(draw, ["!frame_overlap_scene_later(at.color[0], at.width, at.height, at.depth, s.ubo[0][0].addr, s.ubo[0][0].size)) {",
                    "temporal_note_scene_draw(at.color[0],", "fsr3_inputs::note_scene_draw(at.color[0],"],
             "vk_draw.cpp: the scene's camera notes are left for the release in the hold")
    need("if (!ov_render || !ov.holding) return false;" in block(replay, "bool frame_overlap_scene_later("),
         "frame_overlap_scene_later: only the render thread's draws in the hold")
    in_order(rel, ["ovl::release(ops, late);", "for (const auto& n : ov.scene_notes) {",
                   "temporal_note_scene_draw(n.color0,", "fsr3_inputs::note_scene_draw(n.color0,"],
             "ov_release: the camera notes made after the window's captures are taken")


def build(cxx, headers, out, model_only):
    """headers: {path under the repository: its text}, for the ones a variant changes; the rest are the repository's"""
    with tempfile.TemporaryDirectory(prefix="frame-overlap-src-") as tmp:
        for rel in ("gpu/vk/frame_overlap.h", "gpu/render/rx_nvn.h", "gpu/render/nvn_api.h", "tests/frame_overlap_test.cpp"):
            (Path(tmp) / rel).parent.mkdir(parents=True, exist_ok=True)
            text = headers.get(rel)
            (Path(tmp) / rel).write_text(text if text is not None else (ROOT / rel).read_text(encoding="utf-8"), encoding="utf-8")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", tmp, str(Path(tmp) / "tests/frame_overlap_test.cpp"),
               "-o", str(out)]
        if model_only:
            cmd.insert(2, "-DFO_MODEL_ONLY")
        subprocess.run(cmd, check=True)


HDR = "gpu/vk/frame_overlap.h"
RX = "gpu/render/rx_nvn.h"
# (each broken variant: what it gets wrong, the file, the text, its replacement, and what the model must say)
BROKEN = [
    ("a capture made in the window taken in the hold", HDR, "{ return !take_upto || ordinal <= take_upto; }",
     "{ return (void)take_upto, (void)ordinal, true; }", "did not see the game's memory as it was at the wait"),
    ("the hold's syncs made in the hold, from the captures", HDR, "{ return in_capture && !holding; }",
     "{ return (void)holding, in_capture; }\nconstexpr bool sync_deferred_off = true;", "the console's"),
    ("write-backs noted in the hold", HDR, "constexpr bool note_now(bool holding) { return !holding; }",
     "constexpr bool note_now(bool holding) { return (void)holding, true; }", "waits for held work"),
    ("the held work sent before the window's sync", HDR, "    ops.sync_all();\n    ops.send_held();",
     "    ops.send_held();\n    ops.sync_all();", "the console's"),
    ("the window's captures taken after its sync", HDR, "    ops.take_late(late);\n    ops.notes();\n    ops.sync_all();",
     "    ops.notes();\n    ops.sync_all();\n    ops.take_late(late);", "the console's"),
    ("the held work's own GPU writes copied from guest memory by the window's sync", HDR,
     "constexpr bool held_gpu_write_kept(bool newest_is_held_gpu_write) { return newest_is_held_gpu_write; }",
     "constexpr bool held_gpu_write_kept(bool newest_is_held_gpu_write) { return (void)newest_is_held_gpu_write, false; }",
     "the console's"),
    ("the window's sync of every mirror, bound in the hold or not", HDR,
     "constexpr bool window_syncs(bool bound_in_hold) { return bound_in_hold; }",
     "constexpr bool window_syncs(bool bound_in_hold) { return (void)bound_in_hold, true; }", "no held recording bound"),
    ("the takes' late pages waited for with the switch on", HDR, "{ return overlap_on; }", "{ return (void)overlap_on, false; }",
     "the hold recorded nothing ahead"),
    ("an early value never closed by its signal", HDR, "            matched++;\n            open.erase(open.begin() + (ptrdiff_t)i);",
     "            matched++;", "never signalled"),
    ("hold_from past the held work", HDR, "{ return last_present_value + 1; }", "{ return last_present_value + 2; }",
     "hold_from is past held work"),
    ("armed whatever else refuses (a hold before, no mirrors)", HDR, "    return f.open_events == 0 && begin_refused(g) == nullptr;",
     "    return (void)g, f.open_events == 0;", "arm_instead"),
    ("begun with another queue stopped for the CPU", HDR, "           : e.at_cpu_events != 1 ? \"another queue stopped for the CPU\"\n",
     "", "early_refused"),
    ("the guard counting the replay's own report", HDR, "            if (std::binary_search(wrote.begin(), wrote.end(), p)) continue;\n",
     "", "the replay's own report"),
    # (20 Nov, the review of #1811: the release judged by the event's address alone; no bound; the switch's off not told; the
    # late pages left whatever the setup; the ledger closed by a value that does not meet the wait)
    ("the hold released by any signal of its event, whatever the value", HDR,
     "{ return gpu && g == gpu && wait_met(v, mode, want); }", "{ return (void)v, gpu && g == gpu; }",
     "(on, the event signalled with another value first)"),
    ("no bound: the hold never full", HDR, "constexpr bool hold_full(size_t held) { return held >= kMaxHeld; }",
     "constexpr bool hold_full(size_t held) { return (void)held, false; }", "more than kMaxHeld"),
    ("the switch turned off never told to the renderer", RX, "    return told ? 0 : -1;", "    return (void)told, -1;",
     "the switch's transitions"),
    ("the late pages left whatever the setup (capture changed before eligibility)", HDR,
     "constexpr bool late_capture(int mode, const Setup& s) { return (mode == kOn || mode == kGuard) && setup_refused(s) == nullptr; }",
     "constexpr bool late_capture(int mode, const Setup& s) { return (void)s, mode == kOn || mode == kGuard; }",
     "the switch's transitions"),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    check_source()
    source_checks()
    texts = {HDR: (ROOT / HDR).read_text(encoding="utf-8"), RX: (ROOT / RX).read_text(encoding="utf-8")}
    with tempfile.TemporaryDirectory(prefix="frame-overlap-") as tmp:
        exe = Path(tmp) / "frame-overlap.exe"
        build(args.cxx, {}, exe, False)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        sys.stdout.write(r.stdout)
        if r.returncode:
            fail("the model: " + (r.stderr.strip() or "exit %d" % r.returncode))
        for i, (what, rel, old, new, said) in enumerate(BROKEN):
            if texts[rel].count(old) != 1:
                fail("broken variant %r: its text is not in %s once (update the check with the header)" % (what, rel))
            text = texts[rel].replace(old, new)
            if "sync_deferred_off" in new:   # (the hold's syncs made in the hold again: sync_deferred off too)
                text = text.replace("constexpr bool sync_deferred(bool holding) { return holding; }",
                                    "constexpr bool sync_deferred(bool holding) { return (void)holding, false; }")
            bad = Path(tmp) / ("broken-%d.exe" % i)
            build(args.cxx, {rel: text}, bad, True)
            r = subprocess.run([str(bad)], capture_output=True, text=True, timeout=120)
            if r.returncode == 0 or said not in r.stderr:
                fail("broken variant %r passed the model (or failed for another reason: %s)" % (what, r.stderr.strip()[:300]))
            print("broken (%s): caught: %s" % (what, r.stderr.strip().splitlines()[0][:160]))
    print("PASS: frame overlap counts what recordings do and where the GPU's time goes; HOS_NVN_FRAME_OVERLAP's rules hold over "
          "the made-up window, the hold goes to the GPU at its signal alone, and each broken one is caught")


if __name__ == "__main__":
    main()
