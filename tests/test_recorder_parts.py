"""RX_VK_RECORDER_PARTS, the hand-off by part (gpu/vk/vk_recorder.h post_part, boundary_parts, queue_lock_event; vk_internal.h
QueueMutex; docs/dev/reference/threads.md, The hand-off by part), against a fake Vulkan: tests/recorder_parts_test.cpp built with the
real vk_work.h, vk_recorder.h and vk_internal.h's QueueMutex.

  - handoff: two parts posted while the recorder is held in the first's packets; the producer waits neither at a part's end
    nor at replay_mu's release; the driver sees each part's calls, then its end and submit, made on the recorder thread, in
    order; a wait for the second part comes back only once it is submitted
  - settle: a fence wait on a thread without replay_mu reaches the driver only after the part handed over before it is submitted
  - queue: a thread about to take the queue's lock waits for the parts handed over; one holding it while the recorder waits for
    it at a part's submit does not wait for the recorder, and the part goes on once the lock is let go
  - slot: a slot whose part is submitted resets its pool with another packet in flight (OwnSlot, RX_VK_RECORDER_OWN unset)
  - timeout: a wait for a part with a deadline comes back unmet in time, and owes the next part's submit a flush of what is held
    (vk_replay.cpp part_submit: a waiter's flush that came before its part was held, RX_VK_BATCH), once; a poll owes none
  - target: the flush owed is sent by the part the waiter waited for, not by the first part submitted after it gave up
  - retired: a pooled render target's image and view destroyed within rec::Retired (RX_VK_RECORDER_RETIRED, vk_texture.cpp
    pool_take_memory), with the ring's mark taken before the packet, reach the driver with the packet in flight; the same
    destroys outside it (an image's, a view's), and a buffer's within it, wait; retired_off: the switch off, both wait; retired_drain: the same with
    RX_VK_RECORDER_PARTS=0; retired_unrun: the mark taken after the packet (one written before the image was pooled, still in
    the ring), the recorder inside it: the image's and a view's destroys wait;
    retired_unpublished: the same with the packet written and not published yet (the mark is the write position);
    retired_no_recorder: Retired on a thread with no producer reads nothing and skips nothing;
    retired_on: rec::retired_on (do_present's keep) on with the recorder thread and the switch, off with =0 or the recorder
    broken (no ring or no thread: every call made directly);
    env_retired_on/_off: RX_VK_RECORDER_RETIRED as mode_init reads it from the environment
  - the sources: rec::Retired only around pool_take_memory's destroys of the pooled image (exactly), with the ring's mark
    pool_put kept (right after the image's node is made), after the new image is bound to its memory; pool_put the only way into the
    pool. Each retired case makes its call once the recorder is inside the held packet.

Then the controls: each with one piece of the hand-off broken must fail its case (the watchdog or a check), and the source
check must find each misplaced or widened scope, a scope without its mark, and a pool_put without it or with it under a
condition; a recorder that publishes its position past a packet before running it fails retired_unrun.

    python -I -B tests/test_recorder_parts.py --headers <Vulkan-Headers/include> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_recorder_sync as recsync  # noqa: E402  (its test_loader() and the paths)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = recsync.ROOT
VK = recsync.VK
CASES = ("handoff", "settle", "queue", "slot", "timeout", "target", "retired", "retired_off", "retired_drain", "retired_unrun",
         "retired_unpublished", "retired_no_recorder", "retired_on", "env_retired_on", "env_retired_off")
CASE_ENV = {"env_retired_on": {"RX_VK_RECORDER": "thread"},   # (the env cases: the switch as mode_init reads it)
            "env_retired_off": {"RX_VK_RECORDER": "thread", "RX_VK_RECORDER_RETIRED": "0"}}
PUT = "void pool_put(Dead& d) {"
SCOPE = ("{ rec::Retired retired(best->ring); for (auto& kv : best->views) if (kv.second) vkDestroyImageView(dev.device, "
         "kv.second, nullptr); vkDestroyImage(dev.device, best->image, nullptr); }")
MARK = "node->ring = rec::ring_mark();"
MADE = "const auto node = std::prev(pool_by_age.end());"
SIZE_CLASS = "if (!fit.dedicated && fit.bytes == target_pool::class_bytes(fit.bytes, target_block_bytes())) {"
TAKE = "bool pool_take_memory(ImageNeed& need, VkImage& image, VmaAllocation& allocation) {"


def code(text):
    """the text without its comments: a scope commented out is not one"""
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def squash(text):
    """the text with no white space: a statement's shape, not its line breaks"""
    return re.sub(r"\s+", "", text)


def top_level_statement(fn, at):
    """whether the statement at `at` in a function's text (block()'s, from its head; comments taken out) is at the function's
    top level and starts a statement there (not in a block, nor an if's or a loop's body without braces)"""
    open_ = fn.find("{")
    before = fn[open_ + 1:at].rstrip()
    return 0 <= open_ < at and before.count("{") == before.count("}") and (not before or before[-1] in ";{}")


def retired_problems(texture, others):
    """what is wrong with rec::Retired's place: once, in pool_take_memory, around the pooled image's own destroys only (SCOPE,
    exactly), with the ring's mark pool_put kept for it, after the new image is bound to its memory; pool_put the only way into
    the pool, keeping the mark. others: {name: text} of the renderer's other files"""
    p = []
    take = code(block(texture, TAKE, where="vk_texture.cpp"))
    if code(texture).count("rec::Retired") != 1 or take.count("rec::Retired") != 1:
        p.append("vk_texture.cpp: rec::Retired must appear once, in pool_take_memory")
    for name, text in others.items():
        if "rec::Retired" in code(text) or "ring_mark" in code(text):   # (other files have Retired names of their own: SamplerBook)
            p.append("%s: Retired or ring_mark outside vk_texture.cpp's pool" % name)
    at = take.find("rec::Retired")
    scope, i = "", take.rfind("{", 0, at)   # (the block it is in, braces matched)
    if at >= 0 and i >= 0:
        depth = 0
        for j in range(i, len(take)):
            depth += {"{": 1, "}": -1}.get(take[j], 0)
            if not depth:
                scope = take[i:j + 1]
                break
    if squash(scope) != squash(SCOPE):
        p.append("pool_take_memory: the Retired scope must be exactly the pooled image's own destroys with its mark: " + SCOPE)
    if not (0 <= take.find("create_aliasing_image(") < at):
        p.append("pool_take_memory: the new image must be bound to the pooled memory before the Retired destroys")
    put = code(block(texture, PUT, where="vk_texture.cpp"))
    if code(texture).count("ring_mark()") != 1 or squash(MARK) not in squash(put):
        p.append("pool_put must keep the ring's mark (%s), and nothing else take one" % MARK)
    if squash(MADE + MARK) not in squash(put) or not top_level_statement(put, put.find("const auto node")):
        p.append("pool_put: the mark taken right after the image's node is made (%s %s), at its top level: every pooled "
                 "image's, past no return or condition" % (MADE, MARK))
    if code(texture).count("pool_by_age.push_back(") != 1 or "pool_by_age.push_back(" not in put:
        p.append("vk_texture.cpp: only pool_put puts an image into the pool")
    return p


PRESENT = "void do_present(const nvn_tex* t, const int crop[4], uint64_t native_generation = 0) {"
SOURCE = ("const bool retired = rec::retired_on(); const uint64_t swept_upto = retired ? completed() : 0; "
          "if (tex) src = tex->image, sw = tex->width, sh = tex->height; "
          "if (tex && retired) tex->last_value = std::max(tex->last_value, std::max(value, swept_upto + 1));")
SWEEP = "texture_frame(retired ? swept_upto : completed());"
RETIRED_ON = ("inline bool retired_on() { return mode() == THREAD && g_retired.load(std::memory_order_relaxed) && "
              "!g_rec.broken.load(std::memory_order_relaxed); }")
RETIRED_T = "t_retired = g_retired.load(std::memory_order_relaxed) && g && g->idle_at(mark);"   # (Retired's reading)
RETIRED_DECL = "inline std::atomic<bool> g_retired{false};"   # (a thread reading the mode before mode_init's store waits)
# (mode_init publishes the mode after the switches it stores, release; mode() reads it with acquire: do_present's retired_on,
# seeing THREAD, sees RX_VK_RECORDER_RETIRED, not the initial false)
MODE_CAS = "if (!g_mode.compare_exchange_strong(was, m, std::memory_order_release, std::memory_order_acquire)) return was;"
MODE_FN = "inline int mode() { const int m = g_mode.load(std::memory_order_acquire); return m >= 0 ? m : mode_init(); }"
RETIRED_STORE = 'g_retired.store(env_on_or("RX_VK_RECORDER_RETIRED", 1), std::memory_order_relaxed);'
MODE_WRITE = re.compile(r"g_mode\.(?:store|exchange|compare_exchange_\w+|fetch_\w+)\(")


def order_problems(recorder):
    """mode_init stores the switch, then publishes the mode once, with release (acquire when it loses); nothing else in it
    touches the mode; mode() returns what it read with acquire or mode_init's result; the only other write is set_mode's
    (the checks')"""
    text = code(recorder)
    init = squash(block(text, "inline int mode_init() {", where="vk_recorder.h"))
    setter = squash(block(text, "inline void set_mode(int m) {", where="vk_recorder.h"))
    store, cas = init.find(squash(RETIRED_STORE)), init.find(squash(MODE_CAS))
    if (0 <= store < cas and init.count(squash(MODE_CAS)) == 1 and init.count("g_mode.") == 1
            and squash(text).count(squash(MODE_FN)) == 1 and len(MODE_WRITE.findall(text)) == 2
            and len(MODE_WRITE.findall(setter)) == 1):
        return []
    return ["vk_recorder.h: mode_init stores RX_VK_RECORDER_RETIRED, then publishes the mode once with release, and mode() "
            "reads it with acquire (set_mode, the checks', the only other write): %s ... %s ... %s"
            % (RETIRED_STORE, MODE_CAS, MODE_FN)]


def present_problems(replay):
    """do_present names its source's image after texture_frame's sweep (the headless blit, the window's): with Retired on
    the image's end must wait for the present's value and past what that sweep reads as done (a held present runs after
    later values are done), so the sweep does not pool it (its ring mark taken) ahead of those packets; with it off the
    present is main's (no source kept, the sweep reading the GPU at its call)"""
    present = squash(code(block(replay, PRESENT, where="vk_replay.cpp")))
    at, sweep = present.find(squash(SOURCE)), present.find(squash(SWEEP))
    if 0 <= at < sweep and present.count("texture_frame(") == 1:
        return []
    return ["do_present: the source kept to the present's value and past the sweep's reading, Retired on only, before the "
            "sweep, which reads the same then and the GPU otherwise: %s ... %s" % (SOURCE, SWEEP)]


def test_retired_sources():
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if present_problems(replay):
        raise SystemExit("sources:\n  " + "\n  ".join(present_problems(replay)))
    for what, old, new in (("the present's source not kept to its value",
                            "        if (tex && retired) tex->last_value = std::max(tex->last_value, std::max(value, swept_upto + 1));\n",
                            ""),
                           ("the source kept to its value only (a held present's done already)",
                            "std::max(value, swept_upto + 1)", "value"),
                           ("the sweep reading the GPU again", SWEEP, "texture_frame(completed());"),
                           ("the source kept with Retired off too", "if (tex && retired) tex->last_value", "if (tex) tex->last_value"),
                           ("the sweep reading the early snapshot with Retired off too", SWEEP, "texture_frame(swept_upto);")):
        broken = replay.replace(old, new, 1)
        if broken == replay or not present_problems(broken):
            raise SystemExit("sources: the control with %s passed" % what)
    recorder_code = squash(code((VK / "vk_recorder.h").read_text(encoding="utf-8")))
    if recorder_code.count(squash(RETIRED_ON)) != 1 or recorder_code.count("boolretired_on(") != 1:
        raise SystemExit("sources: vk_recorder.h: retired_on as Retired reads it, the recorder thread with the switch on "
                         "and its ring not broken: "
                         + RETIRED_ON)
    if recorder_code.count(squash(RETIRED_DECL)) != 1:
        raise SystemExit("sources: vk_recorder.h: RX_VK_RECORDER_RETIRED off until mode_init reads it: " + RETIRED_DECL)
    recorder = (VK / "vk_recorder.h").read_text(encoding="utf-8")
    if order_problems(recorder):
        raise SystemExit("sources:\n  " + "\n  ".join(order_problems(recorder)))
    cas_line = "std::memory_order_release, std::memory_order_acquire)) return was;\n"
    store_line = "        " + RETIRED_STORE + "\n"
    for what, edits in (("the mode published relaxed", [(cas_line, "std::memory_order_relaxed)) return was;\n")]),
                        ("the mode read relaxed", [("const int m = g_mode.load(std::memory_order_acquire);   // (mode_init's",
                                                    "const int m = g_mode.load(std::memory_order_relaxed);   // (mode_init's")]),
                        ("the losing mode_init not acquiring",
                         [(cas_line, "std::memory_order_release, std::memory_order_relaxed)) return was;\n")]),
                        ("the switch stored after the publish", [(store_line, ""), (cas_line, cas_line + store_line)]),
                        ("a relaxed store over the publish",
                         [(cas_line, cas_line + "    g_mode.store(m, std::memory_order_relaxed);\n")]),
                        ("a second publish", [("    int was = -1;\n",
                                               "    int was = -1;\n    { int x = -1; g_mode.compare_exchange_strong(x, m); }\n")]),
                        ("mode() reading the mode again, relaxed",
                         [("    return m >= 0 ? m : mode_init();\n",
                           "    return m >= 0 ? g_mode.load(std::memory_order_relaxed) : mode_init();\n")]),
                        ("a relaxed store of the mode elsewhere",
                         [("inline bool on() { return mode() != OFF; }",
                           "inline bool on() { g_mode.store(THREAD, std::memory_order_relaxed); return mode() != OFF; }")])):
        broken = recorder
        for old, new in edits:
            if broken.count(old) != 1:
                raise SystemExit("sources: the control with %s: %r is not in vk_recorder.h once" % (what, old[:60]))
            broken = broken.replace(old, new, 1)
        if not order_problems(broken):
            raise SystemExit("sources: the control with %s passed" % what)
    texture = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    others = {f.name: f.read_text(encoding="utf-8", errors="replace") for f in sorted(VK.glob("*.cpp")) + sorted(VK.glob("*.h"))
              if f.name not in ("vk_texture.cpp", "vk_recorder.h")}
    problems = retired_problems(texture, others)
    if problems:
        raise SystemExit("sources:\n  " + "\n  ".join(problems))
    take = block(texture, TAKE, where="vk_texture.cpp")
    put = block(texture, PUT, where="vk_texture.cpp")
    destroys = "        vkDestroyImage(dev.device, best->image, nullptr);\n    }"

    def in_take(old, new):
        return texture.replace(take, take.replace(old, new, 1), 1)

    controls = (
        ("a Retired in vk_menu.cpp", texture, dict(others, **{"vk_menu.cpp": "void f() { rec::Retired r(0); }"})),
        ("a buffer destroyed within the scope", in_take(destroys, destroys[:-1] + "    vkDestroyBuffer(dev.device, b, nullptr);\n    }"), others),
        ("the new image destroyed within the scope", in_take(destroys, destroys[:-1] + "    vkDestroyImage(dev.device, made, nullptr);\n    }"), others),
        ("the scope before the new image is bound", in_take("    VkImage made = VK_NULL_HANDLE;", "    { rec::Retired early(best->ring); }\n    VkImage made = VK_NULL_HANDLE;"), others),
        ("Retired given no mark", in_take("rec::Retired retired(best->ring);", "rec::Retired retired(0);"), others),
        ("pool_put without the mark", texture.replace(put, put.replace(MARK, "", 1), 1), others),
        ("pool_put's mark in the size-class branch only", texture.replace(put, put.replace(MARK, "", 1).replace(
            SIZE_CLASS, SIZE_CLASS + "\n        " + MARK, 1), 1), others),
        ("pool_put's mark under an if", texture.replace(put, put.replace(MARK, "if (!fit.dedicated) " + MARK, 1), 1), others),
        ("pool_put's mark past an early return", texture.replace(put, put.replace(MARK, "", 1).replace(
            SIZE_CLASS, "if (fit.dedicated) return;\n    " + MARK + "\n    " + SIZE_CLASS, 1), 1), others),
        ("another way into the pool", texture + "\nvoid g(Pooled q) { pool_by_age.push_back(q); }\n", others),
    )
    for what, t, o in controls:
        if t == texture and o is others:
            raise SystemExit("sources: the control with %s changed nothing" % what)
        if not retired_problems(t, o):
            raise SystemExit("sources: the control with %s passed" % what)
    print("PASS sources: rec::Retired only around pool_take_memory's destroys of the pooled image, with the ring's mark pool_put "
          "kept, after its memory is rebound; the present's source kept past its value and the sweep's reading; the mode "
          "published with release and read with acquire (controls)")


def queue_mutex(internal):
    """vk_internal.h's queue_lock_hook and QueueMutex"""
    return between(internal, "inline void (*queue_lock_hook)(int phase, bool settles) = nullptr;", "\nstruct Device {") + "\n"


def build(cxx, headers, out, recorder_text, name):
    d = out / name
    d.mkdir()
    (d / "vk_loader.h").write_text(recsync.test_loader(), encoding="utf-8")
    work = (VK / "vk_work.h").read_text(encoding="utf-8")
    (d / "vk_work.h").write_text(work, encoding="utf-8")
    (d / "vk_recorder.h").write_text(recorder_text, encoding="utf-8")
    for h in ("gpu_wait_stats.h", "vk_new.h"):
        shutil.copyfile(VK / h, d / h)
    (d / "queue_mutex.inc").write_text(queue_mutex((VK / "vk_internal.h").read_text(encoding="utf-8")), encoding="utf-8")
    exe = d / "recorder_parts_test.exe"
    cmd = [cxx, "-std=c++20", "-include", recsync.ENV_ON_H, "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
           "-Wno-missing-field-initializers", "-DVK_NO_PROTOTYPES", "-D_CRT_SECURE_NO_WARNINGS", "-DRX_REC_TEST_HOOKS",
           "-I" + str(d), "-I" + str(headers), str(ROOT / "tests" / "recorder_parts_test.cpp"), "-o", str(exe)]
    if os.name != "nt":
        cmd.append("-pthread")
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        raise SystemExit("%s: the build failed:\n%s" % (name, r.stdout))
    return exe


def run(exe, case):
    env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_RECORDER")}
    env.update(CASE_ENV.get(case, {}))
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    try:
        r = subprocess.run([str(exe), case], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=60,
                           creationflags=flags)
        return r.returncode, r.stdout
    except subprocess.TimeoutExpired as e:
        out = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        return None, out + "\nTIMEOUT"


def broken(text, old, new, what):
    if text.count(old) != 1:
        raise SystemExit("vk_recorder.h: the control %r's anchor must appear once: %r" % (what, old))
    return text.replace(old, new)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    recorder = (VK / "vk_recorder.h").read_text(encoding="utf-8")
    # (each control breaks one piece of the hand-off; the case it names must fail)
    controls = (
        ("the producer drains at a part's end (the part's packet run on the producer after a wait)", "handoff",
         broken(recorder, "    if (!parts_wanted() || t_queue_held || t_recorder) return 0;",
                "    if (Recorder* g = t_prod) g->wait_idle(B_vkEndCommandBuffer);\n    if (!parts_wanted() || t_queue_held || t_recorder) return 0;",
                "drain")),
        ("a fence wait made without the parts submitted", "settle",
         broken(recorder, "        if (!t_settled) g_rec.settle_parts(k, kSettleNs);\n", "", "settle")),
        ("the queue's lock taken without the parts submitted", "queue",
         broken(recorder, "    if (settles && !t_recorder && !t_queue_held && !t_settled && parts_wanted()) g_rec.settle_parts(B_QUEUE_LOCK);\n", "",
                "queue settle")),
        ("a wait under the queue's lock not given up (the deadlock)", "queue",
         broken(recorder, "        return t_present_held || chain_waiters.load(std::memory_order_seq_cst) > 0;   // (the recorder waits for this thread)",
                "        return false;", "escape")),
        ("a wait for the parts that ends unmet owes no flush", "timeout",
         broken(recorder, "                while (want > was && !flush_owed_upto.compare_exchange_weak(was, want, std::memory_order_acq_rel)) {}\n",
                "                (void)want, (void)was;\n", "owed")),
        ("a poll owes a flush", "timeout",
         broken(recorder, "            if (timeout_ns) {\n                const uint64_t want", "            {\n                const uint64_t want", "poll")),
        ("the flush owed sent by the first part after it, not the waiter's", "target",
         broken(recorder, "    if (cur < upto) return false;\n", "    (void)cur;\n", "target")),
        ("a slot's reset waits for the recorder (slot_begin without the hand-off by part)", "slot",
         broken(recorder, "if ((!g_own && !g_parts.load(std::memory_order_relaxed)) ||", "if (!g_own ||", "slot")),
        ("every destroy one of Retired's", "retired",
         broken(recorder, "{ return k == B_vkDestroyImageView || k == B_vkDestroyImage; }", "{ return k != B_REPLAY_UNLOCK; }", "every destroy")),
        ("Retired not looked at by part", "retired",
         broken(recorder, "    if (t_retired && retired_call(k)) return;   // (a pooled target's destroys, the recorder past its mark: Retired)\n",
                "", "by part")),
        ("Retired not looked at without the hand-off by part", "retired_drain",
         broken(recorder, "        else if (t_retired && retired_call(k)) return;   // (a pooled target's destroys, the recorder past its mark: Retired)\n",
                "", "drain")),
        ("Retired ignoring RX_VK_RECORDER_RETIRED", "retired_off",
         broken(recorder, RETIRED_T, "t_retired = g && g->idle_at(mark);", "switch")),
        ("Retired ignoring its mark (a packet naming the image still in the ring)", "retired_unrun",
         broken(recorder, RETIRED_T, RETIRED_T.replace("g->idle_at(mark)", "mark"), "mark")),
        ("the mark the published position, not the written one", "retired_unpublished",
         broken(recorder, "return g ? g->w : UINT64_MAX;", "return g ? g->W.load() : UINT64_MAX;", "published")),
        ("retired_on with the recorder broken", "retired_on",
         broken(recorder, "!g_rec.broken.load(std::memory_order_relaxed); }", "true; }", "broken ring")),
        ("retired_on ignoring the switch", "retired_on",
         broken(recorder, "return mode() == THREAD && g_retired.load(std::memory_order_relaxed) &&",
                "return mode() == THREAD &&", "on switch")),
        ("Retired reading a producer that is not there", "retired_no_recorder",
         broken(recorder, RETIRED_T, RETIRED_T.replace("&& g &&", "&&"), "null")),
        ("the recorder's position published past a packet before it runs", "retired_unrun",
         broken(recorder, "        size_t len;\n        if (p->run == &fast_pod_sentinel) [[likely]] {",
                "        R.store(r + (p->run == &fast_pod_sentinel ? (size_t)p->size : (size_t)(reinterpret_cast<const uint8_t*>"
                "(p->next) - reinterpret_cast<const uint8_t*>(p))), std::memory_order_release);\n"
                "        size_t len;\n        if (p->run == &fast_pod_sentinel) [[likely]] {", "early R")),
        ("a view's destroy let through whenever the switch is on", "retired_unrun",
         broken(recorder, "    if (t_retired && retired_call(k)) return;   // (a pooled target's destroys, the recorder past its mark: Retired)\n",
                "    if ((t_retired || (g_retired && k == B_vkDestroyImageView)) && retired_call(k)) return;\n", "views")),
        ("a view's destroy let through without the hand-off by part", "retired_drain",
         broken(recorder, "        else if (t_retired && retired_call(k)) return;   // (a pooled target's destroys, the recorder past its mark: Retired)\n",
                "        else if ((t_retired || k == B_vkDestroyImageView) && retired_call(k)) return;\n", "views drain")),
        ("RX_VK_RECORDER_RETIRED not read from the environment", "env_retired_off",
         broken(recorder, 'g_retired.store(env_on_or("RX_VK_RECORDER_RETIRED", 1), std::memory_order_relaxed);',
                "g_retired.store(true, std::memory_order_relaxed);", "env")),
        ("Retired's scope not ended", "retired",
         broken(recorder, "    ~Retired() { t_retired = was; }", "    ~Retired() {}", "scope")),
    )
    test_retired_sources()
    bad = []
    with tempfile.TemporaryDirectory(prefix="recorder-parts-") as tmp:
        out = Path(tmp)
        exe = build(cxx, args.headers, out, recorder, "real")
        for case in CASES:
            code, text = run(exe, case)
            print("---- %s\n%s" % (case, text.rstrip()))
            if code != 0 or ("PASS " + case) not in text:
                bad.append("%s failed" % case)
        for i, (what, case, text) in enumerate(controls):
            code, out_text = run(build(cxx, args.headers, out, text, "control%d" % i), case)
            if code == 0:
                bad.append("the control with %s passed %s" % (what, case))
            else:
                print("PASS control: %s fails %s" % (what, case))
    if bad:
        raise SystemExit("FAIL:\n  " + "\n  ".join(bad))
    print("PASS: the recorder takes whole parts and submits them; what needs a part submitted waits for that, and the queue's "
          "lock neither runs ahead of the parts nor deadlocks with the recorder")


if __name__ == "__main__":
    main()
