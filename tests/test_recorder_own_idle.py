"""RX_VK_RECORDER=thread's two opt-in switches, RX_VK_RECORDER_OWN and RX_VK_RECORDER_IDLE=wait. No game, no GPU, no Vulkan library.

python -I -B tests/test_recorder_own_idle.py --headers <Vulkan-Headers/include> [--cxx clang++]

1. The sources: rec::OwnSlot marks the slot's own calls in vk_replay.cpp's begin_recording and vk_draw.cpp's draw_begin_recording
   and nowhere else (the frame's command buffer, the painter, NGX and FSR keep their waits); begin_recording calls slot_begin() before
   them and slot_done() after draw_begin_recording; the slot's command pool resets and command buffer begins are a SlotBegin of the
   slot's own objects, posted to the recorder (rec::post_slot_begin) before the recording's first command, or else made alone
   within the OwnSlot (sb() once in begin_recording); submit_recording keeps the slot's end position after its two ends;
   recording_wait waits for the slot's last part before any return, and its GPU waits are unbounded (the slot's GPU work done
   before its pools reset); the slot's own begins, ends and resets (begin_recording, submit_recording, SlotBegin,
   recording_wait, replay_flush_upload, ensure_upload_begun) go through vk_work.h's boundary wrappers, none past them (vkx::,
   a name in parentheses). Controls: an OwnSlot in another function, slot_begin() after the OwnSlot, another slot's pool in
   the SlotBegin, the post after the first command, another call in the fallback, the SlotBegin made again after the post,
   an end in the SlotBegin, a return before the wait for the last part, either GPU wait a poll, and an upload chunk's end
   or a lazy upload begin past the wrapper are found.
2. tests/recorder_own_idle_test.cpp, built with the real vk_work.h and vk_recorder.h and a fake Vulkan, the recorder thread held in
   a gated packet (no timing: a 3 s watchdog turns a wrong wait into a failure):
   - the switches read as the renderer reads them, and named in the recorder's log line;
   - RX_VK_RECORDER_OWN=1: the slot's descriptor pool reset within OwnSlot reaches the driver while a packet is in flight; a call
     that is not the slot's own (vkEndCommandBuffer) within it, the reset outside it, the switch off (unset or 0), and a slot whose
     last end the recorder has not run (the guard, logged once) all wait for the packet;
   - RX_VK_RECORDER_IDLE: unset, WaitOnAddress is never called; =wait without the functions, turned off and logged at the start;
     the recorder waiting on W is woken by a publish; a publish between sleeping set and the wait (the wake made to do nothing)
     makes the wait return at once on the changed W;
   - own_slots: two slots with their own command pools, command buffers, descriptor pools, extra pools and sets; slot 1's binds held
     in the recorder while slot 0 comes round, its GPU work completing late: slot 0's own calls reach the driver while slot 1's
     packets are held, and the fakes, which know which object each held packet names, find no reset, begin or destruction of an
     object in use and no slot reused before its GPU work completed. _wrong (slot 1's pool reset) and _early (slot 0 reused before
     its GPU work completed) show the fakes catch each;
   - real_ (Windows; skipped elsewhere): vk_replay.cpp's own WaitOnAddress adapter (rec_wait_hooks, cut from the source): a publish
     wakes the recorder asleep on W; with no wake the 2 ms timeout brings it back; a publish just before the wait with the wake off;
     stop while asleep; both switches together. Each ends with vkDestroyDevice's teardown (the recorder stopped and joined) and a
     normal return.
3. The test has teeth: vk_recorder.h with vkEndCommandBuffer among the slot's own calls, the guard removed, the switch ignored,
   OwnSlot ignoring slot_begin(), the wait's compare taken from W instead of the r it last saw, the wake removed, or (Windows) the
   wait's timeout taken out, must fail it; so must (Windows) vk_replay.cpp's adapter with a wake that does nothing or a wait that
   compares against W as it is now (the real_parked and real_race waits get a 10 s timeout, so within the 3 s a case allows
   only the wake or the compare ends them), and the source check with recording_wait commented out or another slot's
   descriptor pools.
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_recorder_sync as recsync  # noqa: E402  (its test_loader() and the paths)

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = recsync.ROOT
VK = recsync.VK


def body(text, head, what):
    """the function that starts with `head`, braces matched"""
    if text.count(head) != 1:
        raise SystemExit("%s: the anchor %r must appear once" % (what, head))
    at = text.index(head) + len(head)
    depth = 1
    start = at
    while depth:
        depth += {"{": 1, "}": -1}.get(text[at], 0)
        at += 1
    return text[start:at]


BEGIN = "Recording& begin_recording(uint64_t value) {"
SUBMIT = "void submit_recording(Recording& r, bool signal_value = true, uint64_t signal_at = 0) {"
SLOT_BEGIN = "struct SlotBegin {"
SLOT_BEGIN_POST = "if (!rec::post_slot_begin(sb)) { rec::OwnSlot own; sb(); }"   # (posted, or else made here: never both)
SLOT_BEGIN_MADE = ("const SlotBegin sb{dev.device, r.pool, up_plan.reset_pool ? r.upload_pool : VK_NULL_HANDLE, r.cmd, "
                   "up_plan.begin_cb ? r.upload : VK_NULL_HANDLE};")
DRAW_BEGIN = "void draw_begin_recording(int slot, VkCommandBuffer cmd, uint64_t value) {"
RECORDING_WAIT = "void recording_wait(Recording& r) {"
FLUSH_UPLOAD = "bool replay_flush_upload(VkCommandBuffer& cur) {"
ENSURE_UPLOAD = "void ensure_upload_begun(Recording& r) {"
# (the slot's own begins, ends, resets and waits: each through vk_work.h's boundary wrapper, which runs the held packets first)
SLOT_CALLS = (BEGIN, SUBMIT, SLOT_BEGIN, RECORDING_WAIT, FLUSH_UPLOAD, ENSURE_UPLOAD)
PAST_WRAPPER = re.compile(r"vkx::|\(\s*(?:::)?vk[A-Z]\w*\s*\)\s*\(|\bvk[A-Z]\w*\b(?!\s*\()")   # (::vkx::f(...), (f)(...),
# or f's address taken, as a pointer: no macro)
# (what records into the slot's buffers right after their begins, by file: through the wrappers too, the begins being posted
# to the recorder; the files' own #undef checked with the slot's)
RECORD_FUNCS = (("vk_replay.cpp", "void gpu_time_begin(Recording& r) {"),
                ("vk_gprof.cpp", "void gprof_begin_recording(int slot, VkCommandBuffer cmd, VkCommandBuffer upload) {"),
                ("vk_texture.cpp", "void texture_begin_recording(VkCommandBuffer upload, uint64_t value) {"),
                ("vk_draw.cpp", DRAW_BEGIN))
KEYWORDS = {"if", "else", "do", "while", "for", "switch", "return", "co_return", "case", "throw"}


def no_strings(text):
    """the code with its string literals emptied (a log's words name no call)"""
    return re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)


def code(text):
    """the text with each comment (// and /* */) a space: a call commented out is not a call, and the words around a
    comment stay apart"""
    return re.sub(r"//[^\n]*", " ", re.sub(r"/\*.*?\*/", " ", text, flags=re.S))


def unparen(text):
    """the text with each ( path ) that is no call's argument list read as the path alone ((r.batch) = 0 is r.batch = 0;
    after a keyword, as if (x)(r.batch) = 0, too)"""
    def one(m):
        if m.group(1) is None and m.start() and m.string[m.start() - 1] == ">":
            return m.group(0)   # (a template's call: f<T>(x))
        if m.group(1) is not None and m.group(1) not in KEYWORDS:
            return m.group(0)   # (a call)
        return (m.group(1) or "") + " " + m.group(2) + " "
    while True:
        bare = re.sub(r"(?:\b(\w+)\s*)?\(\s*(\w+(?:\s*(?:\.|->)\s*\w+)*)\s*\)", one, text)
        if bare == text:
            return text
        text = bare


def undefines_vk(text):
    """whether a #undef names a vk* function (continued lines joined first, as the preprocessor joins them, nothing
    between: #un\\<newline>def is #undef; then comments taken out)"""
    return re.search(r"(?m)^[ \t]*#[ \t]*undef[ \t]+vk", code(text.replace("\\\n", ""))) is not None


def squash(text):
    """the text with no white space: a check of a statement's shape, not its line breaks"""
    return re.sub(r"\s+", "", text)


def top_level_statement(text, at):
    """whether the statement at `at` in a function's body (body()'s text, comments taken out) is at its top level and starts
    a statement there (not in a block, nor an if's or a loop's body without braces); preprocessor lines aside"""
    before = re.sub(r"(?m)^[ \t]*#.*$", "", text[:at]).rstrip()
    return before.count("{") == before.count("}") and (not before or before[-1] in ";{}")


def source_problems(replay, draw, others):
    """what is wrong with OwnSlot's placement; others: {name: text} of the renderer's other files"""
    p = []
    begin, submit, draw_begin = (code(body(replay, BEGIN, "vk_replay.cpp")), code(body(replay, SUBMIT, "vk_replay.cpp")),
                                 code(body(draw, DRAW_BEGIN, "vk_draw.cpp")))
    if replay.count("rec::OwnSlot") != 1 or begin.count("rec::OwnSlot") != 1:
        p.append("vk_replay.cpp: rec::OwnSlot must appear once, in begin_recording")
    if draw.count("rec::OwnSlot") != 1 or draw_begin.count("rec::OwnSlot") != 1:
        p.append("vk_draw.cpp: rec::OwnSlot must appear once, in draw_begin_recording")
    for name, text in others.items():
        if "OwnSlot" in text:
            p.append("%s: OwnSlot outside the slot's own calls" % name)
    if not (0 <= begin.find("rec::slot_begin(") < begin.find("rec::OwnSlot")):
        p.append("begin_recording: rec::slot_begin() must come before the OwnSlot")
    if not (0 <= begin.find("draw_begin_recording(") < begin.find("rec::slot_done();")):
        p.append("begin_recording: rec::slot_done() must come after draw_begin_recording")
    own, at = "", begin.rfind("{", 0, begin.find("rec::OwnSlot"))   # (the block the OwnSlot is in, braces matched)
    if at >= 0:
        depth, i = 0, at
        while i < len(begin):
            depth += {"{": 1, "}": -1}.get(begin[i], 0)
            i += 1
            if not depth:
                break
        own = begin[at:i]
    if squash(own) != "{rec::OwnSlotown;sb();}":
        p.append("begin_recording: the OwnSlot block must hold the slot's own resets and begins (sb()) only")
    if squash(SLOT_BEGIN_POST) not in squash(begin):
        p.append("begin_recording: the slot's resets and begins posted, or else made within the OwnSlot (%s)" % SLOT_BEGIN_POST)
    if squash(SLOT_BEGIN_MADE) not in squash(begin):
        p.append("begin_recording: the SlotBegin must be made of the slot's own pools and buffers (%s)" % SLOT_BEGIN_MADE)
    sb = code(body(replay, SLOT_BEGIN, "vk_replay.cpp"))
    for call in ("vkResetCommandPool(device, pool, 0);", "if (upload_pool) vkResetCommandPool(device, upload_pool, 0);",
                 "vkBeginCommandBuffer(cmd, &bi);", "if (upload) vkBeginCommandBuffer(upload, &bi);"):
        if call not in sb:
            p.append("SlotBegin: %s not in its operator()" % call)
    if re.findall(r"\b(vk\w+)\(", sb) != ["vkResetCommandPool", "vkResetCommandPool", "vkBeginCommandBuffer", "vkBeginCommandBuffer"]:
        p.append("SlotBegin: only the two pools' resets and the two buffers' begins, in that order")
    post = begin.find("rec::post_slot_begin(sb)")
    if not (0 <= begin.find("rec::slot_begin(") < post < begin.find("rec::OwnSlot")):
        p.append("begin_recording: rec::post_slot_begin(sb) must come after slot_begin(), before the OwnSlot fallback")
    for call in RECORDS:   # (what records into r.cmd or r.upload: after their begins, never before the post)
        if begin.count(call) != 1 or not 0 <= post < begin.find(call):
            p.append("begin_recording: %s once, after rec::post_slot_begin(sb) (the slot's buffers begun first)" % call)
    pre = begin[:post] if post >= 0 else ""
    if re.search(r"\bvkCmd\w*\s*\(", pre) or len(re.findall(r"\br\.cmd\b", pre)) != 1 or len(re.findall(r"\br\.upload\b", pre)) != 2:
        p.append("begin_recording: nothing recorded into the slot's buffers before rec::post_slot_begin(sb) (r.cmd and r.upload "
                 "named there only by the SlotBegin and the upload's pick)")
    if squash(code(body(replay, RECORDING_WAIT, "vk_replay.cpp"))) != squash(WAIT_CODE) + "}":
        p.append("recording_wait: exactly as pinned (WAIT_CODE): the slot's last part waited for, back early only for a slot "
                 "never submitted, then its GPU wait, nothing added")
    if squash(code(begin)) != squash(BEGIN_HEAD + BEGIN_TAIL):
        p.append("begin_recording: exactly as pinned (BEGIN_HEAD, BEGIN_TAIL): the reuse wait, then the SlotBegin posted or "
                 "made, nothing between them naming the slot's pools or buffers, and r.value set at every begin")
    if squash(code(body(replay, PART_SUBMIT, "vk_replay.cpp"))) != squash(PART_SUBMIT_CODE):
        p.append("part_submit: exactly as pinned (PART_SUBMIT_CODE): the slot marked submitted right after its part is held or "
                 "made, in no condition")
    if squash(code(body(replay, ENSURE_UPLOAD, "vk_replay.cpp"))) != squash(ENSURE_CODE):
        p.append("ensure_upload_begun: exactly as pinned (ENSURE_CODE): the lazy begin through its wrapper")
    sr = code(body(replay, SUBMIT, "vk_replay.cpp"))
    held, made = sr.find("if (batch_on()) {"), sr.find("r.submitted = res == VK_SUCCESS;")
    held_block = body(sr, "if (batch_on()) {", "submit_recording") if sr.count("if (batch_on()) {") == 1 else ""
    if held < 0 or made < 0 or not top_level_statement(sr, held) or not top_level_statement(sr, made) or \
            not top_level_statement(held_block, held_block.find("r.submitted = true;")) or \
            squash(SUBMITTED_HELD) not in squash(held_block):
        p.append("submit_recording: the slot marked submitted right after its recording is held (in the batch block, at its "
                 "top level) or made (at the function's top level): in no condition")
    if squash(code(body(replay, POST_PART, "vk_replay.cpp"))) != squash(PPS_CODE) + "}" or \
            len(re.findall(r"\bpost_part\s*\(", code(replay))) != 1 or \
            any(re.search(r"\bpost_part\s*\(", code(t)) for t in list(others.values()) + [draw]):
        p.append("post_part_submit: exactly as pinned (PPS_CODE), the renderer's only rec::post_part: every part handed to "
                 "the recorder keeps its number for the slot's reuse wait")
    whole = code(replay)
    bare = unparen(whole)   # (a member written through parentheses is written: (r.submitted) = false)
    writes = re.findall(r"(?:\.|->)\s*submitted\s*(?:[-+*/|&^]?=(?!=)|\+\+|--)|(?:\+\+|--)\s*\w+\s*(?:\.|->)\s*submitted\b", bare)
    if len(writes) != 6 or squash(whole).count(squash(SUBMITTED_HELD)) != 2 or \
            squash(whole).count(squash(SUBMITTED_MADE)) != 2:
        p.append("a slot's submitted flag: set right after each submit, held (%s) or made (%s), in submit_recording and "
                 "part_submit, and cleared only by recording_wait's waits: a slot reused waits for the GPU whenever a part "
                 "was submitted" % (SUBMITTED_HELD, SUBMITTED_MADE))
    batch_writes = re.findall(r"(?:\.|->)\s*batch\s*(?:[-+*/|&^]?=(?!=)|\+\+|--)|(?:\+\+|--)\s*\w+\s*(?:\.|->)\s*batch\b", bare)
    if len(batch_writes) != 3 or len(re.findall(r"(?<!&)&(?!&)\s*\w+\s*(?:\.|->)\s*batch\b", bare)) != 1:
        p.append("a slot's batch value: set only where the slot is marked submitted as held (%s, in submit_recording and "
                 "part_submit) and cleared by recording_wait once waited for; its address taken only for that wait"
                 % SUBMITTED_HELD)
    if [len(re.findall(r"(?:\.|->)\s*%s\b" % m, whole)) for m in ("batch", "submitted")] != [6, 9]:
        p.append("vk_replay.cpp: a slot's batch value and submitted flag named only where pinned (6 and 9 times: the "
                 "writes above, recording_wait's tests and wait, the uploads' test of a slot not submitted; none changed "
                 "otherwise, by std::exchange say)")
    if len(re.findall(r"\br\s*(?:\.|->)\s*value\s*(?:(?:[-+*/%|&^]|<<|>>)?=(?!=)|\+\+|--)|(?:\+\+|--)\s*r\s*(?:\.|->)\s*value\b",
                      bare)) != 2:
        p.append("vk_replay.cpp: r.value written only where pinned (twice: begin_recording's, which marks the slot used, "
                 "and a part record's): a slot is never marked unused, so its reuse waits for it")
    files = {"vk_replay.cpp": replay, "vk_draw.cpp": draw, "vk_gprof.cpp": others["vk_gprof.cpp"],
             "vk_texture.cpp": others["vk_texture.cpp"]}
    if any(undefines_vk(t) for t in files.values()):
        p.append("vk_replay.cpp, vk_draw.cpp, vk_gprof.cpp, vk_texture.cpp: no vk* name undefined (vk_work.h's boundary "
                 "wrappers in force for every call)")
    if [len(re.findall(r"vkx::|\(\s*(?:::)?vk[A-Z]\w*\s*\)\s*\(", code(t))) for t in files.values()] != [11, 0, 0, 0]:
        p.append("a call past vk_work.h's wrappers ((f)(...), vkx::) only where pinned: 11 in vk_replay.cpp, none in "
                 "vk_draw.cpp, vk_gprof.cpp or vk_texture.cpp (a helper's call reaches the driver in the ring's order)")
    for name, head in RECORD_FUNCS:
        if PAST_WRAPPER.search(no_strings(code(body(files[name], head, name)))):
            p.append("%s: a call past vk_work.h's boundary wrappers in what records into the slot's buffers right after "
                     "their posted begins" % head)
    if squash(code(body(replay, SLOT_BEGIN, "vk_replay.cpp"))) != squash(SB_CODE) + "}":
        p.append("SlotBegin: exactly as pinned (SB_CODE): both pools reset and both buffers begun as asked, nothing else")
    if len(re.findall(r"\brec_ticket\b", code(replay))) != TICKET_USES or \
            any(re.search(r"\brec_ticket\b", code(t)) for t in list(others.values()) + [draw]):
        p.append("rec_ticket: named only by its declaration, recording_wait's wait and post_part_submit's set and test "
                 "(nothing else writes or reads a slot's part number)")
    pps = squash(code(body(replay, POST_PART, "vk_replay.cpp")))
    if squash(TICKET) not in pps or len(re.findall(r"\brec_ticket\s*\[[^\]]*\]\s*=(?!=)", code(replay))) != 1:
        p.append("post_part_submit: the part's number kept for the slot's reuse wait (%s), and set nowhere else" % TICKET)
    made = code(begin).find("const SlotBegin sb")
    block_at = code(begin)[:made].rstrip()
    if made < 0 or not block_at.endswith("{") or not top_level_statement(code(begin), len(block_at) - 1):
        p.append("begin_recording: the SlotBegin's block a statement at the function's top level (made and posted at every "
                 "slot's begin, in no condition)")
    if squash(SLOT_BEGIN_MADE + SLOT_BEGIN_POST) not in squash(code(begin)):
        p.append("begin_recording: the post right after the SlotBegin is made (nothing between them names its buffers)")
    reuse = re.search(r"\bif\s*\(\s*r\.value\s*\)\s*\{\s*PROF\(PROF_SLOTWAIT\)", code(begin))
    if not reuse or not top_level_statement(code(begin), reuse.start()):
        p.append("begin_recording: the reuse wait's if (r.value) a statement at the function's top level (in no other condition)")
    if squash(REUSE) not in squash(begin):
        p.append("begin_recording: a slot used before waited for whatever its last part's state (%s)" % REUSE)
    if not (0 <= begin.find("recording_wait(r);") < begin.find("rec::slot_begin(")):
        p.append("begin_recording: recording_wait(r) (the slot's GPU work done) must come before rec::slot_begin()")
    for call in ("rec::slot_begin(rec_end_pos[r.slot]);", "draw_begin_recording(r.slot, r.cmd, value);"):
        if begin.count(call) != 1:
            p.append("begin_recording: %s must appear once (the slot's own end position and descriptor pools)" % call)
    if not (0 <= draw_begin.find("RecordingRes& r = res[slot];") < draw_begin.find("rec::OwnSlot")):
        p.append("draw_begin_recording: the OwnSlot's calls must be on res[slot], the slot's own")
    dblock = draw_begin[draw_begin.find("rec::OwnSlot"):]
    dblock = dblock[:dblock.find("}")]
    for call in ("vkResetDescriptorPool(dev.device, r.pool, 0);", "for (VkDescriptorPool p : r.extra) vkDestroyDescriptorPool(dev.device, p,"):
        if call not in dblock:
            p.append("draw_begin_recording: %s not within the OwnSlot" % call)
    ends = [m.start() for m in re.finditer(r"vkEndCommandBuffer\(r\.(cmd|upload)\);", submit)]
    keep = submit.find("rec_end_pos[r.slot] = rec::produced();")
    if len(ends) != 2 or keep < max(ends):
        p.append("submit_recording: rec_end_pos[r.slot] = rec::produced() must come after both ends")
    wait = squash(code(body(replay, RECORDING_WAIT, "vk_replay.cpp")))
    first = wait.find("if(!rec::wait_part(rec_ticket[r.slot]))")
    plain = code(body(replay, RECORDING_WAIT, "vk_replay.cpp"))
    part = re.search(r"\bif\s*\(\s*!\s*rec::wait_part\s*\(", plain)
    if wait.count("rec::wait_part(") != 1 or first < 0 or "return" in wait[:first] or not part or \
            not top_level_statement(plain, part.start()):
        p.append("recording_wait: rec::wait_part(rec_ticket[r.slot]) once, before any return, a statement at its top level "
                 "(the recorder done with the slot's last part, which it may still be submitting, whatever the slot's state)")
    if len(re.findall(r"\bsb\s*\(\s*\)", begin)) != 1:
        p.append("begin_recording: sb() once, in the fallback only (posted, the recorder makes them: never also here)")
    if squash("rec::Settled settled; if (!r.submitted) return;") not in wait:
        p.append("recording_wait: back early only when the slot's last part was not submitted (if (!r.submitted) return;), "
                 "else the GPU waits below")
    for call in ("vkWaitSemaphores(dev.device, &wi, UINT64_MAX);", "vkWaitForFences(dev.device, 1, &r.fence, VK_TRUE, UINT64_MAX);"):
        if wait.count(squash(call)) != 1:
            p.append("recording_wait: %s once, unbounded (the slot's GPU work done before the recorder resets its pools)" % call)
    for head in SLOT_CALLS:
        if PAST_WRAPPER.search(no_strings(code(body(replay, head, "vk_replay.cpp")))):
            p.append("%s: a call past vk_work.h's boundary wrappers (the recorder's held packets not run first)" % head)
    if squash("const VkResult end_res = vkEndCommandBuffer(cur);") not in squash(code(body(replay, FLUSH_UPLOAD, "vk_replay.cpp"))):
        p.append("replay_flush_upload: the upload chunk ended through the wrapper (const VkResult end_res = vkEndCommandBuffer(cur);)")
    return p


# (recording_wait exactly: the slot's last part waited for, back early only for a slot never submitted, then its GPU wait.
# Main's function, pinned whole: a return, a ticket test or a wait added anywhere in it changes what a reuse waits for)
WAIT_CODE = """
#ifdef TRACY_ENABLE
    HT_WAIT(ht_w, "recording_wait");
#endif
    if (!rec::wait_part(rec_ticket[r.slot]))
        rec::recorder_fatal("a recording slot reused before its part was submitted");
    rec::Settled settled;
    if (!r.submitted) return;
    FpsRtWait rt_wait(fps_stats::kRtGpu);
    if (r.batch) {
        {
            std::lock_guard lk(dev.present_mu);
            if (batch_flushed < r.batch) flush_reason = FR_SLOT, queue_flush_locked();
        }
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &batch_tl;
        wi.pValues = &r.batch;
        vkWaitSemaphores(dev.device, &wi, UINT64_MAX);
        r.batch = 0;
        r.submitted = false;
        return;
    }
    vkWaitForFences(dev.device, 1, &r.fence, VK_TRUE, UINT64_MAX);
    vkResetFences(dev.device, 1, &r.fence);
    r.submitted = false;
"""
# (begin_recording exactly, from its start to the recording's first command: the reuse wait, then the SlotBegin posted or
# made, with nothing in between that names the slot's pools or buffers; a call added anywhere before it fails the pin)
BEGIN_HEAD = """
    occ_collect();
    Recording& r = recordings[recording_index];
    recording_index = (recording_index + 1) % kRecordings;
    if (r.value) {
        PROF(PROF_SLOTWAIT);
        const auto t0 = std::chrono::steady_clock::now();
        recording_wait(r);
        st_wait_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        gpu_time_collect(r);
        gprof_collect(r.slot);
    }
    const int adaptive_mode = part_adaptive_mode();
    const bool lazy_upload = part_adaptive_fast::lazy_upload_allowed(
        adaptive_mode, gprof_on(), fo_tracking(),
        rec::mode() == rec::THREAD || rec::mode() == rec::DEFER);
    r.adaptive_mode = adaptive_mode;
    r.upload_eager = !lazy_upload;
    if (adaptive_mode == 2) part_adaptive_check.active.store(true, std::memory_order_relaxed);
    const auto up_plan = part_adaptive_fast::plan_begin_recording(r.upload_state, lazy_upload);
    rec::slot_begin(rec_end_pos[r.slot]);
    r.upload_idx = 0;
    if (!r.upload_bufs.empty()) r.upload = r.upload_bufs[0];
    {
        const SlotBegin sb{dev.device, r.pool, up_plan.reset_pool ? r.upload_pool : VK_NULL_HANDLE, r.cmd,
                           up_plan.begin_cb ? r.upload : VK_NULL_HANDLE};
        if (!rec::post_slot_begin(sb)) {
            rec::OwnSlot own;
            sb();
        }
    }
    up_rec = &r;
    gpu_time_begin(r);
"""
BEGIN_TAIL = """
    gprof_begin_recording(r.slot, r.cmd, r.upload);
    r.value = value;
    r.part = ++rec_part_next;
    memory_recording_part(r.part);
    const uint64_t done = completed();
    memory_recording_value(value, done);
    if ((r.part & 31) == 0) texture_complete_writes(done);
    texture_begin_recording(r.upload, value);
    draw_begin_recording(r.slot, r.cmd, value);
    rec::slot_done();
    {
        static const int env = env_on_or("RX_VK_RECORDER_FAST", 1) ? 1 : 0;
        const int v = host && host->ab_value ? host->ab_value("RX_VK_RECORDER_FAST", env) : env;
        rec::g_fast.store(v != 0, std::memory_order_relaxed);
    }
    return r;
}
"""
# (part_submit whole: the part's end, its submit held or made, the slot marked submitted right after either; and the lazy
# upload's begin through its wrapper)
PART_SUBMIT_CODE = """
    Recording& r = *s.r;
    if (s.upload_begun && vkEndCommandBuffer(r.upload) == VK_ERROR_DEVICE_LOST) device_lost();
    if (vkEndCommandBuffer(r.cmd) == VK_ERROR_DEVICE_LOST) device_lost();
    if (gtl_on()) gtl_submit_ns[r.slot] = gtl_now();
    VkSemaphoreSubmitInfo signals[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
    uint32_t nsig = 0;
    if (s.signal_value) {
        signals[nsig].semaphore = timeline, signals[nsig].value = s.value, signals[nsig].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        nsig++;
    }
    if (s.seq) {
        signals[nsig].semaphore = rec_timeline, signals[nsig].value = s.seq, signals[nsig].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        nsig++;
    }
    VkCommandBufferSubmitInfo cb[2]{{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}};
    uint32_t n = 0;
    if (s.uploads) cb[n++].commandBuffer = r.upload;
    cb[n++].commandBuffer = r.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = n;
    si.pCommandBufferInfos = cb;
    si.signalSemaphoreInfoCount = nsig;
    si.pSignalSemaphoreInfos = nsig ? signals : nullptr;
    {
        std::lock_guard lk(dev.present_mu);
        if (batch_on()) {
            if (pend.cbs.empty()) batch_next++, pend_since = std::chrono::steady_clock::now(), pend.reflex = s.reflex;
            for (uint32_t i = 0; i < n; i++) pend.cbs.push_back(cb[i]);
            pend_held.store(true, std::memory_order_release);
            if (s.signal_value) pend.signal = std::max(pend.signal, s.value), pend.any_signal = true;
            if (s.seq) pend.rec = std::max(pend.rec, s.seq);
            r.batch = batch_next;
            r.submitted = true;
            static const size_t cap = settings_start().batch_max > 0 ? (size_t)settings_start().batch_max : 32;
            if (pend.cbs.size() >= cap) flush_reason = FR_CAP, queue_flush_locked();
            if (!pend.cbs.empty() && batch_gpu_idle()) flush_reason = FR_OTHER, queue_flush_locked();
            if (!pend.cbs.empty() && rec::take_flush_owed()) flush_reason = FR_WAIT, queue_flush_locked();
        } else {
            si.pNext = reflex_submit_id(nullptr, s.reflex);
            VkSemaphoreSubmitInfo sparse_wait;
            if (memory_sparse_wait(&sparse_wait)) si.waitSemaphoreInfoCount = 1, si.pWaitSemaphoreInfos = &sparse_wait;
            const VkResult res = submit_or_retry(si, r.fence);
            r.submitted = res == VK_SUCCESS;
            static std::atomic<int> failures{0};
            if (res != VK_SUCCESS && failures++ < 8) logf("vk: submit %llu failed (%d)", (unsigned long long)r.value, (int)res);
            if (res == VK_ERROR_DEVICE_LOST) device_lost();
            if (res != VK_SUCCESS && r.upload_idx > 0) vkQueueWaitIdle(dev.queue);
            if (res == VK_SUCCESS && s.signal_value) note_timeline_sent(s.value);
        }
    }
    if (s.seq) note_seq_sent(s.seq);
}
"""
ENSURE_CODE = """
    if (!part_adaptive_fast::ensure_upload_begun(r.upload_state)) return;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const VkResult res = vkBeginCommandBuffer(r.upload, &bi);
    if (res != VK_SUCCESS) {
        logf("vk: lazy upload vkBeginCommandBuffer failed (%d)", (int)res);
        if (res == VK_ERROR_DEVICE_LOST) device_lost();
        replay_fatal("lazy upload vkBeginCommandBuffer failed");
    }
}
"""
# (every use of a slot's part number: its declaration, recording_wait's wait, post_part_submit's set and test; none elsewhere)
TICKET_USES = 4
# (post_part_submit exactly: every part handed to the recorder keeps its number for the slot's reuse wait; the renderer's only
# rec::post_part. And the SlotBegin's calls exactly: both pools reset and both buffers begun as asked, nothing else)
PPS_CODE = """
    if (rec::t_queue_held) replay_fatal("a part's submit asked for under the queue's lock (RX_VK_RECORDER_PARTS)");
    Recording& r = *s.r;
    rec_ticket[r.slot] = rec::post_part([s] { part_submit(s); });
    if (!rec_ticket[r.slot]) part_submit(s), rec::part_made_here();
    rec_end_pos[r.slot] = rec::produced();
"""
# (a slot's part submitted, held for the batch or made: the flag recording_wait reads, set right after, in both functions)
SUBMITTED_HELD = "r.batch = batch_next; r.submitted = true;"
SUBMITTED_MADE = "const VkResult res = submit_or_retry(si, r.fence); r.submitted = res == VK_SUCCESS;"
PART_SUBMIT = "void part_submit(const PartSubmit& s) {"
SB_CODE = """
    VkDevice device;
    VkCommandPool pool, upload_pool;
    VkCommandBuffer cmd, upload;
    void operator()() const {
        vkResetCommandPool(device, pool, 0);
        if (upload_pool) vkResetCommandPool(device, upload_pool, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        if (upload) vkBeginCommandBuffer(upload, &bi);
    }
"""

RECORDS = ("gpu_time_begin(r);", "gprof_begin_recording(r.slot, r.cmd, r.upload);", "texture_begin_recording(r.upload, value);",
           "draw_begin_recording(r.slot, r.cmd, value);")
POST_PART = "void post_part_submit(const PartSubmit& s) {"
TICKET = "rec_ticket[r.slot] = rec::post_part([s] { part_submit(s); }); if (!rec_ticket[r.slot]) part_submit(s), rec::part_made_here();"
REUSE = "if (r.value) { PROF(PROF_SLOTWAIT); const auto t0 = std::chrono::steady_clock::now(); recording_wait(r);"


def test_sources():
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    others = {f.name: f.read_text(encoding="utf-8", errors="replace") for f in sorted(VK.glob("*.cpp")) + sorted(VK.glob("*.h"))
              if f.name not in ("vk_replay.cpp", "vk_draw.cpp", "vk_recorder.h")}
    problems = source_problems(replay, draw, others)
    if problems:
        raise SystemExit("sources:\n  " + "\n  ".join(problems))
    # (controls: the check finds an OwnSlot elsewhere, and slot_begin() after it)
    stray = dict(others, **{"vk_menu.cpp": others.get("vk_menu.cpp", "") + "\nvoid f() { rec::OwnSlot own; }\n"})
    if not source_problems(replay, draw, stray):
        raise SystemExit("sources: the control with an OwnSlot in vk_menu.cpp passed")
    begin = body(replay, BEGIN, "vk_replay.cpp")
    late = begin.replace("    rec::slot_begin(rec_end_pos[r.slot]);", "", 1).replace("gpu_time_begin(r);", "gpu_time_begin(r);\n    rec::slot_begin(rec_end_pos[r.slot]);", 1)
    if late == begin or not source_problems(replay.replace(begin, late, 1), draw, others):
        raise SystemExit("sources: the control with slot_begin() after the OwnSlot passed")
    for what, old, new in (("recording_wait commented out", "recording_wait(r);", "// recording_wait(r);"),
                           ("recording_wait in a block comment", "recording_wait(r);", "/* recording_wait(r); */"),
                           ("another slot's descriptor pools", "draw_begin_recording(r.slot, r.cmd, value);",
                            "draw_begin_recording((r.slot + 1) % kRecordings, r.cmd, value);"),
                           ("another slot's command pool in the SlotBegin", "SlotBegin sb{dev.device, r.pool,",
                            "SlotBegin sb{dev.device, recs[(r.slot + 1) % kRecordings].pool,"),
                           ("the post after the recording's first command", "if (!rec::post_slot_begin(sb)) {",
                            "gpu_time_begin(r);\n        if (!rec::post_slot_begin(sb)) {"),
                           ("another call in the OwnSlot fallback", "            sb();", "            sb();\n            gpu_time_begin(r);"),
                           ("the fallback's condition reversed", "if (!rec::post_slot_begin(sb)) {", "if (rec::post_slot_begin(sb)) {")):
        if begin.count(old) != 1 or not source_problems(replay.replace(begin, begin.replace(old, new, 1), 1), draw, others):
            raise SystemExit("sources: the control with %s passed" % what)
    gprof = "    gprof_begin_recording(r.slot, r.cmd, r.upload);\n"
    first = "    if (!r.upload_bufs.empty()) r.upload = r.upload_bufs[0];\n"
    early = begin.replace(gprof, "", 1).replace(first, first + gprof, 1)   # (its query pool reset before the begins)
    if begin.count(gprof) != 1 or begin.count(first) != 1 or not source_problems(replay.replace(begin, early, 1), draw, others):
        raise SystemExit("sources: the control with gprof's pass timing before the post passed")
    sb = body(replay, SLOT_BEGIN, "vk_replay.cpp")
    extra = sb.replace("vkBeginCommandBuffer(cmd, &bi);", "vkBeginCommandBuffer(cmd, &bi);\n        vkEndCommandBuffer(cmd);", 1)
    if extra == sb or not source_problems(replay.replace(sb, extra, 1), draw, others):
        raise SystemExit("sources: the control with an end in the SlotBegin passed")
    for what, head, old, new in (("the fence wait a poll", RECORDING_WAIT, "VK_TRUE, UINT64_MAX);", "VK_TRUE, 0);"),
                                 ("a return before the wait for the slot's last part", RECORDING_WAIT,
                                  "    if (!rec::wait_part(rec_ticket[r.slot]))",
                                  "    if (!r.submitted) return;\n    if (!rec::wait_part(rec_ticket[r.slot]))"),
                                 ("the reuse wait only once the slot's last part was submitted", BEGIN,
                                  "    if (r.value) {\n        PROF(PROF_SLOTWAIT);", "    if (r.submitted) {\n        PROF(PROF_SLOTWAIT);"),
                                 ("the wait for the slot's last part only once submitted", RECORDING_WAIT,
                                  "    if (!rec::wait_part(rec_ticket[r.slot]))",
                                  "    if (r.submitted) if (!rec::wait_part(rec_ticket[r.slot]))"),
                                 ("the GPU waits skipped once submitted", RECORDING_WAIT, "    if (!r.submitted) return;",
                                  "    if (r.submitted) return;"),
                                 ("the SlotBegin's block under a condition", BEGIN,
                                  "    {\n        const SlotBegin sb{", "    if (rec::parts_wanted()) {\n        const SlotBegin sb{"),
                                 ("the SlotBegin's block under a condition, braces kept", BEGIN,
                                  "    {\n        const SlotBegin sb{", "    if (rec::parts_wanted())\n    {\n        const SlotBegin sb{"),
                                 ("the reuse wait in another condition", BEGIN, "    if (r.value) {\n        PROF(PROF_SLOTWAIT);",
                                  "    if (r.submitted) if (r.value) {\n        PROF(PROF_SLOTWAIT);"),
                                 ("a barrier on the SlotBegin's buffer before the post", BEGIN,
                                  "        if (!rec::post_slot_begin(sb)) {",
                                  "        full_barrier(sb.cmd, \"barrier (recording start)\");\n        if (!rec::post_slot_begin(sb)) {"),
                                 ("a command recorded before the post", BEGIN, "        if (!rec::post_slot_begin(sb)) {",
                                  "        vkCmdSetLineWidth(r.cmd, 1.0f);\n        if (!rec::post_slot_begin(sb)) {"),
                                 ("the part's number not kept", POST_PART, "    rec_ticket[r.slot] = rec::post_part(",
                                  "    (void)rec::post_part("),
                                 ("the SlotBegin made again after the post", BEGIN,
                                  "            sb();\n        }\n",
                                  "            sb();\n        } else {\n            sb();\n        }\n"),
                                 ("the batch wait a poll", RECORDING_WAIT, "&wi, UINT64_MAX);", "&wi, 0);"),
                                 ("a held part marked submitted only with uploads", PART_SUBMIT,
                                  "            r.batch = batch_next;\n            r.submitted = true;\n",
                                  "            if (s.uploads) {\n            r.batch = batch_next;\n            r.submitted = true;\n"
                                  "            }\n"),
                                 ("a held recording marked submitted only with uploads", SUBMIT,
                                  "        r.batch = batch_next;\n        r.submitted = true;\n",
                                  "        if (r.upload_idx) {\n        r.batch = batch_next;\n        r.submitted = true;\n        }\n"),
                                 ("r.value set only with eager uploads", BEGIN, "    r.value = value;",
                                  "    if (r.upload_eager) r.value = value;"),
                                 ("the lazy begin through a function pointer", ENSURE_UPLOAD,
                                  "    const VkResult res = vkBeginCommandBuffer(r.upload, &bi);",
                                  "    auto* begin = &vkBeginCommandBuffer;\n    const VkResult res = begin(r.upload, &bi);"),
                                 ("a part made but never marked submitted", PART_SUBMIT,
                                  "            r.submitted = res == VK_SUCCESS;", "            r.submitted = false;"),
                                 ("a part held but never marked submitted", PART_SUBMIT,
                                  "            r.submitted = true;", "            r.submitted = s.uploads;"),
                                 ("a part's submitted flag cleared after", PART_SUBMIT,
                                  "    if (s.seq) note_seq_sent(s.seq);", "    if (s.seq) note_seq_sent(s.seq);\n    r.submitted = false;"),
                                 ("an early post of a part without uploads, its number not kept", POST_PART,
                                  "    Recording& r = *s.r;\n",
                                  "    Recording& r = *s.r;\n    if (!s.uploads) { (void)rec::post_part([s] { part_submit(s); }); "
                                  "return; }\n"),
                                 ("the graphics pool reset only with an upload buffer", SLOT_BEGIN,
                                  "        vkResetCommandPool(device, pool, 0);",
                                  "        if (upload) vkResetCommandPool(device, pool, 0);"),
                                 ("a return for a slot with a part number", RECORDING_WAIT, "    if (!r.submitted) return;\n",
                                  "    if (!r.submitted) return;\n    if (rec_ticket[r.slot]) return;\n"),
                                 ("the part's number cleared after the post", POST_PART,
                                  "    if (!rec_ticket[r.slot]) part_submit(s), rec::part_made_here();",
                                  "    if (!rec_ticket[r.slot]) part_submit(s), rec::part_made_here();\n    rec_ticket[r.slot] &= 0;"),
                                 ("a barrier on the upload buffer before the SlotBegin's block", BEGIN,
                                  "    if (!r.upload_bufs.empty()) r.upload = r.upload_bufs[0];\n",
                                  "    if (!r.upload_bufs.empty()) r.upload = r.upload_bufs[0];\n    full_barrier(r.upload_bufs[0]);\n"),
                                 ("a barrier on the upload buffer at the start", BEGIN, "    occ_collect();\n",
                                  "    occ_collect();\n    full_barrier(recordings[recording_index].upload_bufs[0]);\n"),
                                 ("the upload chunk's end past the wrapper", FLUSH_UPLOAD, "vkEndCommandBuffer(cur);",
                                  "(::vkx::vkEndCommandBuffer)(cur);"),
                                 ("the upload chunk's end in parentheses", FLUSH_UPLOAD, "vkEndCommandBuffer(cur);",
                                  "(vkEndCommandBuffer)(cur);"),
                                 ("the lazy upload begin past the wrapper", ENSURE_UPLOAD, "vkBeginCommandBuffer(r.upload, &bi);",
                                  "::vkx::vkBeginCommandBuffer(r.upload, &bi);")):
        b = body(replay, head, "vk_replay.cpp")
        if b.count(old) != 1 or not source_problems(replay.replace(b, b.replace(old, new, 1), 1), draw, others):
            raise SystemExit("sources: the control with %s passed" % what)
    rw = body(replay, RECORDING_WAIT, "vk_replay.cpp")   # (a control: the wait for the slot's last part in an if's braces)
    guarded = rw.replace("    if (!rec::wait_part(rec_ticket[r.slot]))", "    if (r.submitted) {\n    if (!rec::wait_part(rec_ticket[r.slot]))", 1) \
        .replace("    rec::Settled settled;", "    }\n    rec::Settled settled;", 1)
    if guarded.count("if (r.submitted) {") != 1 or guarded.count("    }\n    rec::Settled settled;") != 1 or \
            not source_problems(replay.replace(rw, guarded, 1), draw, others):
        raise SystemExit("sources: the control with the wait for the slot's last part in an if's braces passed")
    if not source_problems(replay.replace(FLUSH_UPLOAD, "#undef vkEndCommandBuffer\n" + FLUSH_UPLOAD, 1), draw, others):
        raise SystemExit("sources: the control with vkEndCommandBuffer's wrapper undefined before replay_flush_upload passed")
    if not source_problems(replay.replace(FLUSH_UPLOAD, "#undef /* direct call */ vkEndCommandBuffer\n" + FLUSH_UPLOAD, 1),
                           draw, others):
        raise SystemExit("sources: the control with vkEndCommandBuffer's wrapper undefined behind a comment passed")
    if not source_problems(replay.replace(FLUSH_UPLOAD, "#un\\\ndef vkEndCommandBuffer\n" + FLUSH_UPLOAD, 1), draw, others):
        raise SystemExit("sources: the control with vkEndCommandBuffer's wrapper undefined on a spliced line passed")
    if not source_problems(replay, draw, dict(others, **{"vk_gprof.cpp": "#undef vkCmdWriteTimestamp2\n" + others["vk_gprof.cpp"]})):
        raise SystemExit("sources: the control with a wrapper undefined in vk_gprof.cpp passed")
    if not source_problems(replay, draw, dict(others, **{"vk_gprof.cpp": others["vk_gprof.cpp"] + "\nstatic void reset_direct("
                                                         "VkCommandBuffer c, VkQueryPool q) { (vkCmdResetQueryPool)(c, q, 0, 1); }\n"})):
        raise SystemExit("sources: the control with a query reset past the wrapper in a vk_gprof.cpp helper passed")
    for what, (name, head), old, new in (
            ("gpu_time_begin's query reset past the wrapper", RECORD_FUNCS[0], "vkCmdResetQueryPool(r.cmd,",
             "(::vkx::vkCmdResetQueryPool)(r.cmd,"),
            ("a barrier past the wrapper in texture_begin_recording", RECORD_FUNCS[2], "\n",
             "\n    (vkCmdPipelineBarrier2)(upload, nullptr);\n")):
        texts = dict(others, **{"vk_replay.cpp": replay, "vk_draw.cpp": draw})
        b = body(texts[name], head, name)
        if old not in b:
            raise SystemExit("sources: the control with %s: its anchor %r not in %s" % (what, old, head))
        texts[name] = texts[name].replace(b, b.replace(old, new, 1), 1)
        if not source_problems(texts.pop("vk_replay.cpp"), texts.pop("vk_draw.cpp"), texts):
            raise SystemExit("sources: the control with %s passed" % what)
    for what, old, new in (
            ("a slot's batch value cleared after it is marked submitted as held",
             "            r.batch = batch_next;\n            r.submitted = true;\n",
             "            r.batch = batch_next;\n            r.submitted = true;\n            r.batch = 0;\n"),
            ("a slot's batch value cleared through parentheses after an if",
             "            r.batch = batch_next;\n            r.submitted = true;\n",
             "            r.batch = batch_next;\n            r.submitted = true;\n            if (s.uploads)(r.batch) = 0;\n"),
            ("a slot's submitted flag cleared through parentheses after a submit",
             "        r.batch = batch_next;\n        r.submitted = true;\n",
             "        r.batch = batch_next;\n        r.submitted = true;\n        (r.submitted) = false;\n"),
            ("a slot's batch value cleared by std::exchange after it is marked submitted as held",
             "            r.batch = batch_next;\n            r.submitted = true;\n",
             "            r.batch = batch_next;\n            r.submitted = true;\n            (void)std::exchange(r.batch, 0);\n"),
            ("a slot's submitted flag cleared by std::exchange after a submit",
             "        r.batch = batch_next;\n        r.submitted = true;\n",
             "        r.batch = batch_next;\n        r.submitted = true;\n        (void)std::exchange(r.submitted, false);\n"),
            ("a slot marked unused before its part goes", "    rec_ticket[r.slot] = rec::post_part(",
             "    r.value = 0;\n    rec_ticket[r.slot] = rec::post_part(")):
        if replay.count(old) != 1 or not source_problems(replay.replace(old, new, 1), draw, others):
            raise SystemExit("sources: the control with %s passed" % what)
    plain = replay.replace("    rec_ticket[r.slot] = rec::post_part(", "    rec_ticket[r.slot]\n        = rec::post_part(", 1)
    if plain == replay or source_problems(plain, draw, others):   # (the same code wrapped: passes)
        raise SystemExit("sources: post_part_submit's set wrapped failed")
    if not source_problems(replay, draw, dict(others, **{"vk_menu.cpp": "void f() { memset(rec_ticket, 0, 64); }"})):
        raise SystemExit("sources: the control with the part numbers cleared in vk_menu.cpp passed")
    print("PASS sources: a slot's submitted flag set right after each submit and cleared only by recording_wait (a part "
          "never marked, marked only with uploads, cleared after, cleared through parentheses: caught); a slot's batch value "
          "set only where it is marked submitted as held and cleared by recording_wait (a clear after the mark, through "
          "parentheses: caught); both named only where pinned (either cleared by std::exchange: caught); r.value written only "
          "where pinned (a slot marked unused before its part goes: caught); a call past the wrappers only where pinned, "
          "none in vk_draw.cpp, vk_gprof.cpp, vk_texture.cpp (a helper's in vk_gprof.cpp: caught); no #undef of a "
          "wrapper, comments read through, spliced lines joined, in vk_gprof.cpp and vk_texture.cpp too "
          "(caught); what records into the slot's buffers right after their begins through the wrappers (a reset or a barrier "
          "past them: caught); "
          "post_part_submit and the SlotBegin exactly as pinned (an early post keeping no number, a pool "
          "reset under a condition caught); recording_wait and begin_recording up to its first command exactly as pinned (a return, a ticket test "
          "or a barrier added caught); rec_ticket named only where it is kept and waited for (a clear after the post, a "
          "memset elsewhere caught); the slot's own resets and begins posted to the recorder (SlotBegin) or made within the OwnSlot, after "
          "slot_begin(); the end position kept after both ends; recording_wait's waits unbounded; the slot's own calls through "
          "the boundary wrappers; the slot's last part waited for before any return in recording_wait; sb() once; a used slot "
          "waited for (r.value); what records into the slot's buffers after the post, nothing before it, the post right after the "
          "SlotBegin, its block at the top level; the part's number kept for the reuse wait; both reuse waits at their "
          "function's top level; recording_wait back early only for a slot not submitted")


HOOKS = "const bool rec_wait_hooks = [] {\n"


def wait_hooks():
    """the body of vk_replay.cpp's WaitOnAddress installation (rec_wait_hooks), for the real_ cases"""
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if replay.count(HOOKS) != 1:
        raise SystemExit("vk_replay.cpp: the anchor %r must appear once" % HOOKS.strip())
    at = replay.index(HOOKS) + len(HOOKS)
    end = replay.index("\n}();", at)
    return replay[at:end] + "\n"


def build(cxx, headers, out, recorder_text, name, hooks_text=None):
    d = out / name
    d.mkdir()
    (d / "vk_loader.h").write_text(recsync.test_loader(), encoding="utf-8")
    (d / "vk_work.h").write_text((VK / "vk_work.h").read_text(encoding="utf-8"), encoding="utf-8")
    (d / "vk_recorder.h").write_text(recorder_text, encoding="utf-8")
    # (whatever else the two headers include from gpu/vk: a header added there later comes along, as #60's gpu_wait_stats.h)
    work = (VK / "vk_work.h").read_text(encoding="utf-8")
    for h in sorted(set(re.findall(r'#include "([^"/]+)"', work + recorder_text))):
        if h not in ("vk_loader.h", "vk_work.h", "vk_recorder.h") and (VK / h).exists():
            shutil.copyfile(VK / h, d / h)
    (d / "rec_wait_hooks.inc").write_text(hooks_text or wait_hooks(), encoding="utf-8")
    exe = d / "recorder_own_idle_test.exe"
    cmd = [cxx, "-std=c++20", "-include", recsync.ENV_ON_H, "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
           "-Wno-missing-field-initializers", "-DVK_NO_PROTOTYPES", "-D_CRT_SECURE_NO_WARNINGS", "-DRX_REC_TEST_HOOKS",
           "-I" + str(d), "-I" + str(headers), str(ROOT / "tests" / "recorder_own_idle_test.cpp"), "-o", str(exe)]
    if os.name != "nt":
        cmd.append("-pthread")
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        raise SystemExit("%s: the build failed:\n%s" % (name, r.stdout))
    return exe


SWITCHES = ("RX_VK_RECORDER", "RX_VK_PARALLEL", "RX_VK_RECORDER_OWN", "RX_VK_RECORDER_IDLE", "RX_VK_RECORDER_SPIN_US",
            "RX_VK_RECORDER_STATS", "RX_VK_RECORDER_RING_MB", "RX_VK_RECORDER_POISON", "RX_VK_RECORDER_PARTS")


def run(exe, case, env_add):
    env = {k: v for k, v in os.environ.items() if k not in SWITCHES}
    env["RX_VK_RECORDER"] = "thread"
    env["RX_VK_RECORDER_STATS"] = "0"
    env.update(env_add)
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    try:
        r = subprocess.run([str(exe), case], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=60,
                           creationflags=flags)
        return r.returncode, r.stdout
    except subprocess.TimeoutExpired as e:
        return None, (e.stdout or "") if isinstance(e.stdout, str) else "TIMEOUT"


OWN, IDLE, PARTS = "RX_VK_RECORDER_OWN", "RX_VK_RECORDER_IDLE", "RX_VK_RECORDER_PARTS"


def names_switches(env, out):
    """the recorder's log line names RX_VK_RECORDER_OWN=1 and the idle wait: by part (the default) the recorder always waits
    on the ring, which the line says, and RX_VK_RECORDER_IDLE changes nothing; with RX_VK_RECORDER_PARTS=0 it names both"""
    if env.get(PARTS) == "0":
        return "(RX_VK_RECORDER_OWN=1)" in out and "(RX_VK_RECORDER_IDLE=wait)" in out
    return "; RX_VK_RECORDER_OWN=1" in out and "the recorder waits on the ring after" in out
# (case, its switches, what the env case's line must say)
CASES = (
    ("env", {}, "mode 3 own 0 idle_wait 0"),
    ("env", {OWN: "1", IDLE: "wait"}, "mode 3 own 1 idle_wait 1"),
    ("env", {OWN: "0", IDLE: "spin"}, "mode 3 own 0 idle_wait 0"),
    ("env", {OWN: "off"}, "mode 3 own 0 idle_wait 0"),
    ("env", {OWN: "1", IDLE: "wait", PARTS: "0"}, "mode 3 own 1 idle_wait 1"),
    ("own_skip", {OWN: "1"}, None),
    ("own_off", {}, None),
    ("own_off", {OWN: "0"}, None),
    ("own_other", {OWN: "1"}, None),
    ("own_outside", {OWN: "1"}, None),
    ("own_guard", {OWN: "1"}, None),
    ("idle_default", {}, None),
    ("idle_no_hooks", {IDLE: "wait"}, None),
    ("idle_parked", {IDLE: "wait"}, None),
    ("idle_race", {IDLE: "wait"}, None),
    ("own_slots", {OWN: "1"}, None),
    ("own_slots_wrong", {OWN: "1"}, "caught: a descriptor pool reset while a held packet binds a set from it (slot 1)"),
    ("own_slots_early", {OWN: "1"}, "caught: slot reused before its GPU work completed (slot 0)"),
    ("real_parked", {IDLE: "wait"}, None),
    ("real_timeout", {IDLE: "wait"}, None),
    ("real_race", {IDLE: "wait"}, None),
    ("real_stop", {IDLE: "wait"}, None),
    ("real_both", {OWN: "1", IDLE: "wait"}, None),
)


def check(exe, cases=CASES):
    """the failures, as text"""
    bad = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(lambda c: (c, run(exe, c[0], c[1])), cases))
    for (case, env, line), (code, out) in results:
        label = "%s %s" % (case, " ".join("%s=%s" % kv for kv in env.items()) or "(defaults)")
        if code != 0:
            bad.append("%s: exit %s\n%s" % (label, code, out.strip()[-600:]))
        elif line and line not in out:
            bad.append("%s: expected %r\n%s" % (label, line, out.strip()[-600:]))
        elif case == "env" and env.get(OWN) == "1" and not names_switches(env, out):
            bad.append("%s: the recorder's log line does not name the switches\n%s" % (label, out.strip()[-600:]))
    return bad


# (each broken vk_recorder.h, and the case that must catch it)
BROKEN = (
    ("vkEndCommandBuffer among the slot's own calls", "return k == B_vkResetCommandPool ||",
     "return k == B_vkEndCommandBuffer || k == B_vkResetCommandPool ||", "own_other", {OWN: "1"}),
    ("the guard removed", "    if (g->idle_at(end_pos)) {", "    if (end_pos || true) {", "own_guard", {OWN: "1"}),
    ("the switch ignored", 'g_own = env_on("RX_VK_RECORDER_OWN");', "g_own = true;", "own_off", {}),
    ("OwnSlot ignoring slot_begin()", "OwnSlot() { t_own_slot = t_slot_ready; }", "OwnSlot() { t_own_slot = true; }", "own_guard", {OWN: "1"}),
    ("the compare taken from W", "uint64_t compare = r;", "uint64_t compare = W.load(std::memory_order_acquire);", "idle_race", {IDLE: "wait"}),
    ("the wake removed", "            g_wake_by_address(&W);\n", "", "idle_parked", {IDLE: "wait"}),
    ("the wait's timeout taken out", "g_wait_on_address(&W, &compare, sizeof compare, 2);",
     "g_wait_on_address(&W, &compare, sizeof compare, 0xFFFFFFFFu);", "real_timeout", {IDLE: "wait"}),
)


# (vk_replay.cpp's WaitOnAddress adapter broken, and the real_ case that must catch it)
HOOKS_BROKEN = (
    ("a wake that does nothing", "[](void* a) { wake(a); }", "[](void*) {}", "real_parked"),
    ("a wait comparing against W as it is now", "{ return wait(a, c, n, ms) != 0; }",
     "{ (void)c; uint64_t now = *(volatile uint64_t*)a; return wait(a, &now, n, ms) != 0; }", "real_race"),
)


def caught(exe, case, env):
    """whether a broken build fails `case`. A real_ case runs the operating system's wait, which may return early (WaitOnAddress
    allows it) or start late under load, and so can now and then let a broken adapter through; a real break fails nearly every
    run. So a real_ case counts as caught when any of up to three runs fails: a fluke cannot make the suite intermittent"""
    for _ in range(3 if case.startswith("real_") else 1):
        if check(exe, ((case, env, None),)):
            return True
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--headers", required=True, help="Vulkan-Headers' include folder")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    test_sources()
    recorder = (VK / "vk_recorder.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="longshot-recorder-own-") as folder:
        out = Path(folder)
        bad = check(build(cxx, args.headers, out, recorder, "real"))
        if bad:
            raise SystemExit("FAIL:\n" + "\n".join(bad))
        print("PASS the switches: %d cases" % len(CASES))
        for i, (what, old, new, case, env) in enumerate(BROKEN):
            if case.startswith("real_") and os.name != "nt":
                print("SKIP broken: %s (the real adapter is Windows')" % what)
                continue
            if recorder.count(old) != 1:
                raise SystemExit("broken %r: the anchor %r must appear once in vk_recorder.h" % (what, old))
            exe = build(cxx, args.headers, out, recorder.replace(old, new), "broken%d" % i)
            if not caught(exe, case, env):
                raise SystemExit("FAIL: vk_recorder.h with %s passed %s" % (what, case))
            print("PASS broken: %s fails %s" % (what, case))
        if os.name == "nt":   # (vk_replay.cpp's adapter broken: the real_ cases, which run without the timeout, must catch it)
            hooks = wait_hooks()
            for i, (what, old, new, case) in enumerate(HOOKS_BROKEN):
                if hooks.count(old) != 1:
                    raise SystemExit("broken adapter %r: the anchor %r must appear once in rec_wait_hooks" % (what, old))
                exe = build(cxx, args.headers, out, recorder, "hooks%d" % i, hooks.replace(old, new))
                if not caught(exe, case, {IDLE: "wait"}):
                    raise SystemExit("FAIL: the adapter with %s passed %s" % (what, case))
                print("PASS broken adapter: %s fails %s" % (what, case))
    print("recorder own/idle: all passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
