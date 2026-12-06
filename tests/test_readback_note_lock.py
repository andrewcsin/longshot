"""RX_VK_READBACK_OWN_LOCK (gpu/vk/vk_memory.cpp): a CPU read's pages noted under rb_pages' own lock; no GPU or game data.

memory_note_readback runs on the game's threads (the main thread and the job workers) at each read of GPU results
(invalidate). It took pools_mu, the renderer's memory lock, which the render thread holds through its memory work, so they
slept there. It takes rb_mu, the pages' own lock, now.

Compiles the real memory_note_readback, cut out of vk_memory.cpp, against a stub of what it reads, and checks in two runs
(the switch unset, and =0):
- unset, or 1 by the A/B, it notes while another thread holds pools_mu; =0, or 0 by the A/B, it waits for pools_mu;
- it waits for rb_mu in every mode; at =0 it holds pools_mu while it waits for rb_mu (the refresh's order, pools_mu then
  rb_mu: the other order is a deadlock);
- it asks the A/B at each note, so HOS_AB flips it within a run;
- the pages it notes (a range across a page boundary, sizes 0 and over 16 KiB left out) and the epoch it notes them at.

Then the source: every function that reads or writes rb_pages takes rb_mu first and holds it over every use (the guard's
scope), the note takes pools_mu before rb_mu and reads the epoch under rb_mu, the refresh takes rb_mu after pools_mu and
lets go of it after its last use of rb_pages and before it records its copies, and mirror_epoch's one write is atomic (the
note reads it without pools_mu). The harness reads the real gpu/vk/compat/longshot_env.h.
Each of the broken versions below must fail.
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
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
COMPAT = ROOT / "gpu/vk/compat"   # (longshot_env.h, which the harness includes)
NOTE = "void memory_note_readback(uint64_t guest, uint64_t size) {"
REFRESH = "bool memory_rb_refresh(VkCommandBuffer up) {"
DESCRIBE = "std::string mem_check_describe(const Pool& p, uint64_t page) {"
BEGIN = "void memory_begin_submission() {"
SWITCH_ASK = 'if (!(host && host->ab_value ? host->ab_value("RX_VK_READBACK_OWN_LOCK", env) : env)) pools.lock();'
# (the note's locks in their order, and with rb_mu moved ahead of pools_mu: the order that deadlocks with the refresh)
NOTE_LOCKS = ("    std::unique_lock<SrwMutex> pools(pools_mu, std::defer_lock);\n    " + SWITCH_ASK +
              "\n    std::lock_guard lk(rb_mu);\n")
NOTE_LOCKS_SWAPPED = ("    std::lock_guard lk(rb_mu);\n    std::unique_lock<SrwMutex> pools(pools_mu, std::defer_lock);\n    " +
                      SWITCH_ASK + "\n")

# (each must make the compiled check fail: (what, the text in the note, its replacement))
BROKEN_NOTE = [
    ("the note under pools_mu always", SWITCH_ASK, "(void)env; pools.lock();"),
    ("the note never under pools_mu, =0 too", SWITCH_ASK, "(void)env;"),
    ("the note without rb_mu", "    std::lock_guard lk(rb_mu);\n", ""),
    ("the switch asked once, not at each note",
     'host->ab_value("RX_VK_READBACK_OWN_LOCK", env)',
     '[&] { static const int once = host->ab_value("RX_VK_READBACK_OWN_LOCK", env); return once; }()'),
    ("the epoch not noted", "rb_pages[(uint32_t)pg] = epoch;", "rb_pages[(uint32_t)pg] = epoch - epoch;"),
    ("a page short", "pg <= (guest + size - 1) >> kPageShift;", "pg < (guest + size - 1) >> kPageShift;"),
    ("rb_mu before pools_mu in the note (a deadlock with the refresh at =0)", NOTE_LOCKS, NOTE_LOCKS_SWAPPED),
]
# (each must make the source checks fail: (what, the text in vk_memory.cpp, its replacement))
BROKEN_SOURCE = [
    ("the refresh without rb_mu",
     "    std::unique_lock rb(rb_mu);   // (after pools_mu; a note may come in without pools_mu: memory_note_readback)\n",
     "    std::unique_lock<std::mutex> rb;\n"),
    ("the description without rb_mu", "        std::lock_guard lk(rb_mu);\n        read_back", "        read_back"),
    ("rb_mu before pools_mu in the refresh",
     "    std::lock_guard lk(pools_mu);\n    static const bool follow_stores",
     "    std::unique_lock rb0(rb_mu);\n    std::lock_guard lk(pools_mu);\n    static const bool follow_stores"),
    ("the copies recorded under rb_mu",
     "    rb.unlock();   // (the copies are recorded from by_pool: the pages may take new notes meanwhile)\n", ""),
    ("mirror_epoch written plainly",
     "    std::atomic_ref<uint64_t>(mirror_epoch).store(mirror_epoch + 1, std::memory_order_relaxed);\n",
     "    mirror_epoch++;\n"),
    ("the note reads mirror_epoch plainly",
     "const uint64_t epoch = std::atomic_ref<uint64_t>(mirror_epoch).load(std::memory_order_relaxed);",
     "const uint64_t epoch = mirror_epoch;"),
    ("a reader of rb_pages without rb_mu", "void memory_rb_recording_begun() {",
     "size_t rb_pages_now() { return rb_pages.size(); }\nvoid memory_rb_recording_begun() {"),
    ("the note's rb_mu let go before its pages are written",
     "    std::lock_guard lk(rb_mu);\n    const uint64_t epoch",
     "    { std::lock_guard lk(rb_mu); }\n    const uint64_t epoch"),
    ("the refresh lets rb_mu go before its scan",
     "    if (rb_pages.empty()) return false;\n",
     "    if (rb_pages.empty()) return false;\n    rb.unlock();\n"),
    ("the note reads the epoch before rb_mu",
     "    std::lock_guard lk(rb_mu);\n    const uint64_t epoch = std::atomic_ref<uint64_t>(mirror_epoch).load(std::memory_order_relaxed);\n",
     "    const uint64_t epoch = std::atomic_ref<uint64_t>(mirror_epoch).load(std::memory_order_relaxed);\n    std::lock_guard lk(rb_mu);\n"),
    ("rb_mu before pools_mu in the note", NOTE_LOCKS, NOTE_LOCKS_SWAPPED),
]

HARNESS = r"""
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

using SrwMutex = std::mutex;
SrwMutex pools_mu, rb_mu;
uint64_t mirror_epoch = 0;
std::unordered_map<uint32_t, uint64_t> rb_pages;
constexpr uint64_t kPageShift = 12;
static std::atomic<int> g_side{-1};   // (-1: no A/B runs; else the value it gives the switch)
static std::atomic<int> g_asked{0};
static int ab_value_stub(const char* name, int normal) {
    if (std::strcmp(name, "RX_VK_READBACK_OWN_LOCK") != 0) {
        std::printf("FAIL: the A/B asked about %s\n", name);
        std::exit(3);
    }
    g_asked++;
    const int s = g_side.load();
    return s < 0 ? normal : s;
}
struct Host { int (*ab_value)(const char*, int); };
static const Host host_table{ab_value_stub};
const Host* host = &host_table;   // (not static: a broken version that never asks it still compiles)
#include "longshot_env.h"   // (the real one, gpu/vk/compat: env_on_or as the renderer reads it)

#include "note.inc"

static int failures = 0;
#define CHECK(c, what) do { if (!(c)) { std::printf("FAIL: %s\n", what); failures++; } } while (0)

// (true when a note made on another thread finishes within ms while this thread holds m; it is let finish either way)
static bool notes_while_held(SrwMutex& m, int ms, uint64_t guest = 0x40000, uint64_t size = 8) {
    std::atomic<bool> done{false};
    m.lock();
    std::thread t([&] { memory_note_readback(guest, size); done = true; });
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const bool finished = done;
    m.unlock();
    t.join();
    return finished;
}
// (a note at 0 by the A/B, made on another thread while this one holds rb_mu: true once it holds pools_mu as it waits
// (try_lock refused), false when it waits for rb_mu without it for 2 s: the order that deadlocks with the refresh)
static bool holds_pools_waiting_for_rb() {
    g_side = 0;
    rb_mu.lock();
    std::thread t([] { memory_note_readback(0x60000, 8); });
    bool held = false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (!held && std::chrono::steady_clock::now() < until) {
        if (pools_mu.try_lock()) {
            pools_mu.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } else {
            held = true;
        }
    }
    rb_mu.unlock();
    t.join();
    return held;
}

int main(int argc, char** argv) {
    const bool own_by_default = argc > 1 && std::strcmp(argv[1], "own") == 0;
    // (the switch as the environment sets it, no A/B)
    g_side = -1;
    if (own_by_default) CHECK(notes_while_held(pools_mu, 5000), "unset: the note waited for pools_mu");
    else CHECK(!notes_while_held(pools_mu, 300), "=0: the note did not wait for pools_mu");
    // (the A/B's sides, whatever the environment says)
    g_side = 1;
    CHECK(notes_while_held(pools_mu, 5000), "1 by the A/B: the note waited for pools_mu");
    g_side = 0;
    CHECK(!notes_while_held(pools_mu, 300), "0 by the A/B: the note did not wait for pools_mu");
    // (rb_mu in every mode)
    for (int side : {-1, 0, 1}) {
        g_side = side;
        CHECK(!notes_while_held(rb_mu, 300), "the note did not wait for rb_mu");
    }
    // (at 0, pools_mu then rb_mu, as the refresh takes them)
    CHECK(holds_pools_waiting_for_rb(), "0 by the A/B: the note waited for rb_mu without holding pools_mu (rb_mu first)");
    // (asked at each note: HOS_AB's flips land within a run)
    g_side = -1;
    const int asked = g_asked;
    memory_note_readback(0x50000, 4);
    memory_note_readback(0x51000, 4);
    memory_note_readback(0x52000, 4);
    CHECK(g_asked - asked == 3, "the A/B was not asked at each note");
    g_side = 1;
    CHECK(notes_while_held(pools_mu, 5000), "a flip to 1 by the A/B did not land at the next note");
    g_side = 0;
    CHECK(!notes_while_held(pools_mu, 300), "a flip to 0 by the A/B did not land at the next note");
    // (the pages and their epoch)
    g_side = 1;
    rb_pages.clear();
    mirror_epoch = 41;
    memory_note_readback(0x1ff8, 0x10);   // (across pages 1 and 2)
    CHECK(rb_pages.size() == 2 && rb_pages.count(1) && rb_pages.count(2), "a range across a page boundary: not its two pages");
    CHECK(rb_pages.count(1) && rb_pages[1] == 41 && rb_pages.count(2) && rb_pages[2] == 41, "not noted at the epoch now");
    memory_note_readback(0x5000, 0);
    memory_note_readback(0x6000, 0x4001);
    CHECK(rb_pages.size() == 2, "a read of 0 bytes, or over 16 KiB, was noted");
    mirror_epoch = 42;
    memory_note_readback(0x7000, 0x4000);   // (16 KiB: pages 7 to 10)
    bool four = rb_pages.size() == 6;
    for (uint32_t pg = 7; pg <= 10; pg++) four = four && rb_pages.count(pg) && rb_pages[pg] == 42;
    CHECK(four && !rb_pages.count(11), "16 KiB from 0x7000: not pages 7 to 10 at the epoch now");
    memory_note_readback(0x1000, 4);
    CHECK(rb_pages[1] == 42 && rb_pages[2] == 41, "a page read again does not take the epoch now, or another one did");
    if (failures) return 1;
    std::printf("ok: %s\n", own_by_default ? "unset (own lock)" : "=0 (pools_mu)");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def code(text):
    """text without its // comments (the names counted below are in no string)"""
    return re.sub(r"//[^\n]*", "", text)


def source_problems(mem_text, switches, hos_ab):
    """What is wrong with vk_memory.cpp's use of rb_pages, rb_mu and mirror_epoch (empty: nothing)"""
    out = []
    mem = code(mem_text)
    blocks = {name: code(block(mem_text, marker)) for name, marker in
              (("memory_note_readback", NOTE), ("memory_rb_refresh", REFRESH), ("mem_check_describe", DESCRIBE))}
    decl_pages = mem.count("extern std::unordered_map<uint32_t, uint64_t> rb_pages;") + \
        mem.count("\nstd::unordered_map<uint32_t, uint64_t> rb_pages;")
    decl_mu = mem.count("extern SrwMutex rb_mu;") + mem.count("\nSrwMutex rb_mu;")
    if decl_pages != 2 or decl_mu != 2:
        out.append("rb_pages and rb_mu are not each declared once and defined once")
    # (every reader and writer of the pages is one of the three, each taking rb_mu first)
    in_blocks = sum(len(re.findall(r"\brb_pages\b", b)) for b in blocks.values())
    if len(re.findall(r"\brb_pages\b", mem)) != in_blocks + decl_pages:
        out.append("rb_pages is used outside memory_note_readback, memory_rb_refresh and mem_check_describe: "
                   "take rb_mu there and add it to this check")
    if len(re.findall(r"\brb_mu\b", mem)) != sum(len(re.findall(r"\brb_mu\b", b)) for b in blocks.values()) + decl_mu:
        out.append("rb_mu is taken outside the three functions this check knows (the lock order is checked in them)")
    for name, b in blocks.items():
        lock = re.search(r"\w+\s*(<[^>]*>)?\s*\w+\(rb_mu\)", b)
        first = re.search(r"\brb_pages\b", b)
        if not lock or not first or lock.start() > first.start():
            out.append("%s does not take rb_mu before it reads or writes rb_pages" % name)
            continue
        # (the guard's scope: no block it stands in closes before the function's last use of rb_pages)
        depth = 0
        for ch in b[lock.start():b.rfind("rb_pages")]:
            depth += 1 if ch == "{" else -1 if ch == "}" else 0
            if depth < 0:
                out.append("%s lets rb_mu's guard go out of scope before its last use of rb_pages" % name)
                break
    refresh = blocks["memory_rb_refresh"]
    pools_at = refresh.find("std::lock_guard lk(pools_mu);")
    rb_at = refresh.find("(rb_mu)")
    if pools_at < 0 or rb_at < 0 or pools_at > rb_at:
        out.append("memory_rb_refresh does not take pools_mu before rb_mu (the lock order)")
    unlock_at = refresh.find("rb.unlock();")
    if unlock_at < 0 or unlock_at > refresh.find("upload_command_buffer()"):
        out.append("memory_rb_refresh records its copies holding rb_mu")
    if unlock_at < refresh.rfind("rb_pages"):
        out.append("memory_rb_refresh lets rb_mu go before its last use of rb_pages")
    note = blocks["memory_note_readback"]
    note_rb = note.find("(rb_mu)")
    if note.find("pools.lock()") < 0 or note_rb < note.find("pools.lock()"):
        out.append("memory_note_readback does not take pools_mu (at =0) before rb_mu, the refresh's order")
    if note.find("atomic_ref<uint64_t>(mirror_epoch).load") < note_rb:
        out.append("memory_note_readback reads the epoch before it holds rb_mu")
    if "std::lock_guard lk(pools_mu)" in note or SWITCH_ASK not in note:
        out.append("memory_note_readback does not take pools_mu only when RX_VK_READBACK_OWN_LOCK is 0")
    if "std::atomic_ref<uint64_t>(mirror_epoch).load(std::memory_order_relaxed)" not in note or \
            len(re.findall(r"\bmirror_epoch\b", note)) != 1:
        out.append("memory_note_readback reads mirror_epoch other than through std::atomic_ref")
    # (mirror_epoch's one write: atomic, as the note reads it without pools_mu)
    writes = re.findall(r"(?:\+\+|--)\s*mirror_epoch\b|\bmirror_epoch\s*(?:\+\+|--|[-+*/%|&^]?=(?!=))", mem)
    if writes != ["mirror_epoch ="] or "uint64_t mirror_bytes = 0, mirror_epoch = 0;" not in mem:
        out.append("mirror_epoch is written other than at its definition and memory_begin_submission's atomic store: %r" % writes)
    if "std::atomic_ref<uint64_t>(mirror_epoch).store(mirror_epoch + 1, std::memory_order_relaxed);" not in block(mem_text, BEGIN):
        out.append("memory_begin_submission does not move mirror_epoch on through std::atomic_ref")
    if "SW(RX_VK_READBACK_OWN_LOCK, kill, bool," not in switches:
        out.append("gpu/vk/switches.def has no RX_VK_READBACK_OWN_LOCK row")
    if '"RX_VK_READBACK_OWN_LOCK": "gpu/vk/vk_memory.cpp"' not in hos_ab:
        out.append("tests/test_hos_ab.py WIRED does not list RX_VK_READBACK_OWN_LOCK")
    return out


def build(cxx, note, folder):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "note.inc").write_text(note + "\n", encoding="utf-8", newline="\n")
    cpp = folder / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8", newline="\n")
    exe = folder / ("note_lock_test.exe" if os.name == "nt" else "note_lock_test")
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + str(folder), "-I" + str(COMPAT), str(cpp), "-o",
           str(exe)]
    if os.name != "nt":
        cmd.append("-pthread")
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("the check did not compile (%s)" % folder.name)
    return exe


def run(exe, own):
    env = dict(os.environ)
    env.pop("RX_VK_READBACK_OWN_LOCK", None)
    if not own:
        env["RX_VK_READBACK_OWN_LOCK"] = "0"
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run([str(exe), "own" if own else "pools"], capture_output=True, text=True, timeout=120, env=env,
                       creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    src = args.source
    global COMPAT
    COMPAT = src / "gpu/vk/compat"
    mem = (src / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    switches = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    hos_ab = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    problems = source_problems(mem, switches, hos_ab)
    if problems:
        fail("; ".join(problems))
    for what, old, new in BROKEN_SOURCE:
        if mem.count(old) != 1:
            fail("broken version '%s': its text is not in vk_memory.cpp once" % what)
        if not source_problems(mem.replace(old, new), switches, hos_ab):
            fail("broken version '%s' passed the source checks" % what)
    note = block(mem, NOTE)
    with tempfile.TemporaryDirectory(prefix="longshot-readback-note-lock-") as folder:
        tmp = Path(folder)
        exe = build(cxx, note, tmp / "good")
        for own in (True, False):
            rc, out = run(exe, own)
            print(out)
            if rc:
                fail("memory_note_readback (%s)" % ("unset" if own else "=0"))
        for i, (what, old, new) in enumerate(BROKEN_NOTE):
            if note.count(old) != 1:
                fail("broken version '%s': its text is not in memory_note_readback once" % what)
            exe = build(cxx, note.replace(old, new), tmp / ("broken%d" % i))
            if all(run(exe, own)[0] == 0 for own in (True, False)):
                fail("broken version '%s' passed" % what)
    print("PASS: memory_note_readback takes rb_mu, and pools_mu only at RX_VK_READBACK_OWN_LOCK=0 and before rb_mu (asked "
          "at each note); every use of rb_pages under rb_mu's guard, after pools_mu; the epoch read under rb_mu, written "
          "atomically; %d broken versions caught"
          % (len(BROKEN_NOTE) + len(BROKEN_SOURCE)))


if __name__ == "__main__":
    main()
