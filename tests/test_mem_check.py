"""RX_VK_MEM_CHECK's rules, driven with made-up events (gpu/vk/mem_check.h; no game, no GPU), and its hooks in the renderer.

mem_check.h counts breaks of the rules the memory sync rests on. The fixture compiles the header alone and plays one
sequence of events per rule, each shown to raise its own counter and no other, after a sequence with no break that
raises none:

- a capture taken, or the written pages collected, while a recording is open;
- a take that gets another capture than the one its submit made: a wrong number, an empty queue, and a capture made
  with no take, after which every later take is off by one;
- a mirror sync that copies a capture's page over a GPU write the capture could not hold and did not mark late (and the
  three ways that is in order: the page late, the GPU done before the capture, the copy from live memory);
- a mirror sync over a page the GPU wrote through a pointer;
- the live reads, counted by cause;
- the generation counter going backwards.

Then the log: the first few cases of a kind are logged and the rest only counted, and every 600th submit logs the
summary line. And the source: each hook in vk_memory.cpp and vk_replay.cpp is there, behind the switch.

python -I -B tests/test_mem_check.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include "mem_check.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <vector>
using namespace mem_check;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
static std::vector<std::string> lines;
static void log_line(const char* line) { lines.push_back(line); }
// (only this kind was counted, n times)
static void only(Check& c, Kind k, uint64_t n) {
    for (int i = 0; i < kKinds; i++) CHECK(c.count((Kind)i) == (i == k ? n : 0));
    CHECK(c.violations() == n);
}
static uint64_t lives(Check& c) {
    uint64_t n = 0;
    for (int i = 0; i < kLives; i++) n += c.live((Live)i);
    return n;
}
// (one page taken by a capture: copied or not, late or not, made with the GPU at `done`)
static void take_page(Check& c, uint32_t page, bool copied, bool late, uint64_t done) {
    const uint32_t zero = 0;
    c.take_pages(&page, 1, &page, copied ? 1 : 0, &zero, late ? 1 : 0, done);
}

int main() {
    {   // nothing broken: submits whose takes match, between recordings, syncs from captures that hold the GPU's words
        Check c(log_line);
        int64_t now = 0;
        for (uint64_t v = 1; v <= 50; v++) {
            const uint64_t seq = c.capture_made();
            CHECK(seq == v);
            c.take(seq, true, seq, false, v);
            take_page(c, 100, true, false, v - 1);       // (made with every earlier submission done on the GPU)
            c.collect(false, v);
            c.gpu_wrote(100, 101, v);                    // (the recording: the GPU writes the page ...)
            c.sync_page(100, true, 0x64000);             // (... which the next sync finds in a capture made after it was done)
            c.sync_page(200, true, 0x64000);             // (a page nothing was ever noted for)
            c.submit((uint32_t)(v * 3), now += 1000000);
        }
        c.take(0, true, 0, false, 51);                   // (a submit with captures off: none made, none taken)
        only(c, kKinds, 0);
        CHECK(lives(c) == 0 && c.unpaired_takes() == 0);
        CHECK(lines.empty());
    }
    {   // a capture taken while a recording is open
        Check c;
        c.take(c.capture_made(), true, 1, true, 7);
        only(c, kTakeOpen, 1);
    }
    {   // the written pages collected while a recording is open
        Check c;
        c.collect(false, 7);
        only(c, kKinds, 0);
        c.collect(true, 8);
        only(c, kCollectOpen, 1);
    }
    {   // the take's capture is not its submit's
        Check c;
        const uint64_t a = c.capture_made(), b = c.capture_made();
        c.take(b, true, a, false, 1);                    // (another submit's)
        only(c, kSeqMismatch, 1);
        c.take(0, true, b, false, 2);                    // (the queue was empty)
        only(c, kSeqMismatch, 2);
        c.take(a, true, 0, false, 3);                    // (its submit made none, and it took one)
        only(c, kSeqMismatch, 3);
        c.take(b, false, 0, false, 4);                   // (a take nobody said what to expect of: counted apart)
        only(c, kSeqMismatch, 3);
        CHECK(c.unpaired_takes() == 1);
    }
    {   // a capture made with no take: every later take is one behind, which only the numbers show
        Check c;
        std::deque<uint64_t> queue;
        queue.push_back(c.capture_made());               // (a capture whose submission never takes it)
        for (uint64_t v = 1; v <= 5; v++) {
            const uint64_t mine = c.capture_made();
            queue.push_back(mine);
            const uint64_t got = queue.front();
            queue.pop_front();
            c.take(got, true, mine, false, v);
        }
        only(c, kSeqMismatch, 5);
    }
    {   // a sync copies a capture's page over a GPU write newer than the capture
        Check c;
        c.gpu_wrote(7, 7, 10);                           // (submission 10 is recorded: the GPU writes page 7)
        take_page(c, 7, true, false, 8);                 // (the next capture was made with the GPU at 8, the page not late)
        c.sync_page(7, true, 0x7000);
        only(c, kSyncOverGpu, 1);
        c.sync_page(7, false, 0x7000);                   // (from live memory: not this rule)
        only(c, kSyncOverGpu, 1);
        take_page(c, 7, true, true, 8);                  // (taken again, late this time: the copy waits or is fixed)
        c.sync_page(7, true, 0x7000);
        only(c, kSyncOverGpu, 1);
        take_page(c, 7, true, false, 10);                // (made with submission 10 done: the capture has its words)
        c.sync_page(7, true, 0x7000);
        only(c, kSyncOverGpu, 1);
        c.gpu_wrote(7, 7, 12);                           // (and written again after that capture)
        c.sync_page(7, true, 0x7000);
        only(c, kSyncOverGpu, 2);
    }
    {   // a sync over a page the GPU wrote through a pointer
        Check c;
        c.gpu_only(3, 4);
        c.sync_page(5, false, 0x3000);
        only(c, kKinds, 0);
        c.sync_page(3, false, 0x3000);
        only(c, kSyncOverGpuOnly, 1);
        take_page(c, 4, true, false, 99);
        c.sync_page(4, true, 0x3000);
        only(c, kSyncOverGpuOnly, 2);
    }
    {   // the live reads, by cause; none of them is a break of the other rules
        Check c;
        c.live_read(1, 5, 0, false);
        CHECK(c.live(kLiveNeverCaptured) == 1 && lives(c) == 1);
        c.live_read(1, 9, 5, true);
        CHECK(c.live(kLiveWrittenSince) == 1 && lives(c) == 2);
        c.live_read(1, 5, 5, false);
        CHECK(c.live(kLiveRetired) == 1 && lives(c) == 3);
        take_page(c, 2, false, false, 0);                // (stamped by its capture, not copied)
        c.live_read(2, 9, 0, false);
        CHECK(c.live(kLiveNotCopied) == 1 && lives(c) == 4);
        take_page(c, 2, true, false, 0);                 // (copied by a later one, then written again)
        c.live_read(2, 12, 11, true);
        CHECK(c.live(kLiveWrittenSince) == 2 && lives(c) == 5);
        only(c, kKinds, 0);
    }
    {   // the generation counter going backwards
        Check c;
        c.submit(4000000000u, 1);
        c.submit(4000000100u, 2);
        only(c, kKinds, 0);
        c.submit(17, 3);
        only(c, kGenBack, 1);
    }
    {   // ranges too large to note page by page are left out, and say so in the summary
        Check c;
        c.gpu_wrote(0, Check::kMaxRangePages, 3);
        c.gpu_only(0, Check::kMaxRangePages);
        CHECK(c.tracked() == 0);
        c.gpu_wrote(0, Check::kMaxRangePages - 1, 3);
        CHECK(c.tracked() == Check::kMaxRangePages);
        CHECK(c.summary(1, 1).find("2 ranges too large to note") != std::string::npos);
    }
    {   // the log: the first cases of a kind, then the count alone; the summary line every 600 submits
        lines.clear();
        Check c(log_line);
        for (int i = 0; i < 20; i++) c.collect(true, 100 + i);
        only(c, kCollectOpen, 20);
        CHECK(lines.size() == Check::kLogFirst);
        CHECK(lines[0].rfind("vk: mem check: collect_open #1: ", 0) == 0);
        CHECK(lines[0].find("submission 100") != std::string::npos);
        c.gpu_only(3, 3);
        c.sync_page(3, false, 0x2000);
        CHECK(lines.size() == Check::kLogFirst + 1);
        CHECK(lines.back().find("sync_over_gpu_only #1") != std::string::npos);
        CHECK(lines.back().find("page 0x3000") != std::string::npos && lines.back().find("pool 0x2000") != std::string::npos);
        lines.clear();
        for (uint32_t i = 1; i < Check::kSummaryEvery; i++) c.submit(i * 10, (int64_t)i * 1000000000);
        CHECK(lines.empty());
        c.submit(6000, 600000000000ll);
        CHECK(lines.size() == 1);
        CHECK(lines[0].rfind("vk: mem check: 600 submits: ", 0) == 0);
        CHECK(lines[0].find("collect_open 20,") != std::string::npos);
        CHECK(lines[0].find("sync_over_gpu_only 1 ") != std::string::npos);
        CHECK(lines[0].find("gen 6000 (+5990, 10 a second, wraps in ") != std::string::npos);
    }
    std::printf("PASS: mem_check.h counts each rule's break, and nothing in a run that breaks none\n");
    return 0;
}
'''


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def check_source():
    """The hooks are where the rules could break, each behind the switch"""
    memory = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need("vk_memory.cpp", memory, ['static const bool on = env_on("RX_VK_MEM_CHECK");'])
    need("vk_memory.cpp: memory_capture_submit()", block(memory, "void memory_capture_submit() {"),
         ["if (mem_check_on()) mem_check_made_seq = c ? (c->check_seq = mem_checker().capture_made()) : 0;"])
    take = block(memory, "bool memory_take_capture(uint64_t value, uint64_t completed) {")
    need("vk_memory.cpp: memory_take_capture()", take, ["if (mem_check_on()) mem_check_take(c.get(), value);"])
    if not take.index("mem_check_take(") < take.index("take_capture(std::move(c)"):
        raise SystemExit("FAIL: vk_memory.cpp: memory_take_capture() tells the check of the take only after it")
    need("vk_memory.cpp: mem_check_take()", block(memory, "void mem_check_take(const Capture* c, uint64_t value) {"),
         ["mem_check_recording_open()", "mem_checker().take_pages("])
    need("vk_memory.cpp: memory_capture_now()", block(memory, "bool memory_capture_now(uint64_t value, uint64_t completed) {"),
         ["if (c && mem_check_on()) {", "mem_check_take(c.get(), value);"])
    need("vk_memory.cpp: memory_check_submit()", block(memory, "void memory_check_submit(uint64_t value) {"),
         ["if (!mem_check_on()) return;", "mem_checker().collect(mem_check_recording_open(), value);", "mem_checker().submit(gen_now,"])
    need("vk_memory.cpp: memory_stamp_gpu()", block(memory, "void memory_stamp_gpu(uint64_t guest, uint64_t size) {"),
         ["if (mem_check_on()) mem_check_gpu_wrote(guest, size);"])
    need("vk_memory.cpp: memory_note_gpu_write()", block(memory, "void memory_note_gpu_write(uint64_t gpu, uint64_t size) {"),
         ["if (mem_check_on()) mem_check_gpu_only(guest, size);"])
    need("vk_memory.cpp: mirror_sync()", block(memory, "void mirror_sync(Pool& p) {"),
         ["if (mem_check_on()) mem_checker().sync_page(page, true, p.lo);", "mem_checker().sync_page(page, false, p.lo);",
          "mem_checker().live_read(page, pg, e.gen, e.gen && cap_bufs.count(e.gen));"])
    work = block(replay, "void submit_memory_work(uint64_t value) {")
    need("vk_replay.cpp: submit_memory_work()", work, ["memory_check_submit(value);"])
    if not work.index("memory_collect_written();") < work.index("memory_check_submit(value);"):
        raise SystemExit("FAIL: vk_replay.cpp: submit_memory_work() tells the check before the collection it checks")
    need("vk_replay.cpp: submit_q()", block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {"),
         ["memory_check_expect_capture(memory_check_capture_seq());", "j.cap_seq = memory_check_capture_seq();"])
    need("vk_replay.cpp: event_signal_queued()", block(replay, "void event_signal_queued(uint64_t gpu, uint32_t value) {"),
         ["j.cap_seq = memory_check_capture_seq();"])
    if replay.count("memory_check_expect_capture(j.cap_seq);") != 2:
        raise SystemExit("FAIL: vk_replay.cpp: a submit's job and a CPU signal's job each say which capture their take expects")
    # (off, a hook is one test: no call into the check but behind the switch, in a function that is itself behind it)
    guarded = ("mem_check_on()", "void mem_check_", "mem_check::Check& mem_checker() {")
    inside = [block(memory, marker) for marker in ("void mem_check_gpu_wrote(uint64_t guest, uint64_t size) {",
                                                    "void mem_check_gpu_only(uint64_t guest, uint64_t size) {",
                                                    "void mem_check_take(const Capture* c, uint64_t value) {",
                                                    "void memory_check_submit(uint64_t value) {",
                                                    "bool memory_capture_now(uint64_t value, uint64_t completed) {")]
    lines = memory.split("\n")
    for number, line in enumerate(lines, 1):
        if "mem_checker()." not in line or any(g in line for g in guarded) or any(line in part for part in inside):
            continue
        before = "\n".join(lines[max(0, number - 4):number - 1])
        if "if (mem_check_on()) {" not in before:
            raise SystemExit("FAIL: gpu/vk/vk_memory.cpp:%d calls the memory check outside the switch: %s" % (number, line.strip()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="mem-check-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture" + (".exe" if os.name == "nt" else ""))
        cmd = [args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"), str(tmp / "fixture.cpp"),
               "-o", str(exe)]
        if os.name != "nt":
            cmd.append("-pthread")
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
