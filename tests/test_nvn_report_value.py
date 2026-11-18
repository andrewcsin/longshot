"""nvnCommandBufferReportValue is recorded and written in stream order, as a counter's report is (no game or GPU required, #1513).
The host had no handler: the proc table gave the game the "not implemented" stub, which answered 0 and recorded nothing, so the
report word the console writes (the value in the low four bytes of the counter word, a timestamp in the second word) kept its old
contents. SetRenderEnableConditional compares two such counter words, so a dropped write could switch a clear or a draw on or off
the wrong way.

Three parts, each cut from the real source by its text (tests/srccut.py), and a source check:

- the host (host/nvn_native.c): the proc table has the entry, and the real handler, with the real record helpers, compiled with a
  stub command buffer, records one op with the value and the address it was given (the value's upper register bits dropped), and
  logs the first call only;
- the replay (gpu/vk/vk_replay.cpp): the real NOP_REPORT_VALUE case and report_timestamp run on a fake guest memory: bytes 0-7 hold
  the value (zero above its low four bytes), bytes 8-15 a non-zero scaled timestamp, the bytes around the report are untouched,
  the write is marked CPU-owned, and it is made once, on the recording thread's pass (there is no other pass since the renderer's
  threads were rewritten: the dry pass and the parts' workers are gone);
- the same fake memory read by the real NOP_RENDER_COND case: equal-mode conditions on two such words come out on when the counter
  words match (their timestamps differ) and off when they differ, and a word the CPU set to 1 is reset by a value report of 0, so
  the condition after it changes (the gating the game does with a counter word);
- NOP_REPORT_COUNTER takes its timestamp from the same report_timestamp (one scale, one RX_VK_TS_GLOBAL base for both reports).

python -I -B tests/test_nvn_report_value.py [--cc clang] [--cxx g++] [--host host/nvn_native.c] [--replay gpu/vk/vk_replay.cpp]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between, CutError   # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


HOST_FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rx_nvn.h"
#ifdef _WIN32
#include <windows.h>
#else
typedef volatile long LONG;
static LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
#endif

typedef struct { uint64_t x[32]; } Ctx;
#define GP(a) ((void *)(uintptr_t)(a))
#define P(i) ((void *)(c->x[i] ? GP(c->x[i]) : NULL))
#define U32(i) ((uint32_t)c->x[i])
#define U64(i) (c->x[i])
#define NV(name) __attribute__((noinline, unused)) static void n_##name(Ctx *c, void *u_)
#define CB(p) ((nvn_cmd *)(p))

static char log_lines[8][200];
static int nlogs;
static void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    if (nlogs < 8) vsnprintf(log_lines[nlogs], sizeof log_lines[0], fmt, a);
    nlogs++;
    va_end(a);
}
/* the recording buffer: ops are appended as the real rec() asks for room */
static uint8_t stream[512];
static uint32_t used;
static const nvn_cmd *last_cb;
static uint8_t *cmd_alloc(nvn_cmd *o, uint32_t size) {
    last_cb = o;
    uint8_t *p = stream + used;
    used += size;
    return p;
}
/* PUT_HDR */
/* REC */
/* REC_MACRO */
/* HANDLER */

static int fails;
static void check(int ok, const char *what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}
static nvn_op_hdr hdr_at(uint32_t at) { nvn_op_hdr h; memcpy(&h, stream + at, sizeof h); return h; }
static nvn_p_report_value payload_at(uint32_t at) { nvn_p_report_value v; memcpy(&v, stream + at + 8, sizeof v); return v; }
static void report(nvn_cmd *cb, uint64_t x1, uint64_t addr, uint64_t lr) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)cb, c.x[1] = x1, c.x[2] = addr, c.x[30] = lr;
    n_nvnCommandBufferReportValue(&c, NULL);
}
int main(void) {
    static nvn_cmd cb;
    memset(stream, 0xCC, sizeof stream);

    report(&cb, 0xdeadbeef00000007ull, 0x123450, 0xabc);   /* (a 64-bit register whose low word is the value) */
    check(used == 24 && last_cb == &cb, "one call records one op of 24 bytes (8 header + 16 payload), in the command buffer it was given");
    check(hdr_at(0).op == NOP_REPORT_VALUE && hdr_at(0).size == 24, "the op is NOP_REPORT_VALUE, its size 24 (8-aligned)");
    check(payload_at(0).value == 7, "the value is the register's low 32 bits (7), not its upper bits");
    check(payload_at(0).addr == 0x123450 && payload_at(0).pad == 0, "the address is as given; the padding is zero");
    check(NOP_REPORT_VALUE < NOP_COUNT_, "the op number is below NOP_COUNT_, so a submit's check of the stream accepts it");
    check(nlogs == 1 && strstr(log_lines[0], "reports a value") != NULL && strstr(log_lines[0], "0xabc") != NULL,
          "the first call logs one line with the caller's address");

    report(&cb, 0, 0x2000, 0xdef);
    report(&cb, 0xffffffffull, 0x3000, 0xdef);
    check(used == 72, "three calls: three ops, one after the other");
    check(hdr_at(24).op == NOP_REPORT_VALUE && payload_at(24).value == 0 && payload_at(24).addr == 0x2000, "the second op: value 0 at 0x2000");
    check(hdr_at(48).op == NOP_REPORT_VALUE && payload_at(48).value == 0xffffffffu && payload_at(48).addr == 0x3000, "the third op: value 0xffffffff at 0x3000");
    check(nlogs == 1, "later calls log nothing");
    check(hdr_at(72).op == 0xCCCCCCCCu, "nothing is recorded past the three ops");
    return fails ? 1 : 0;
}
'''

REPLAY_FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#define _Static_assert static_assert   // (the header is C and clang++'s C++: g++ has the C++ spelling only)
#include "gpu/render/rx_nvn.h"
typedef int VkCommandBuffer;
struct NvnState { bool render_enabled = true; };
template <class T> T payload(const uint8_t* a, uint32_t) { T v{}; std::memcpy(&v, a, sizeof v); return v; }

// the fake guest memory: GPU address = guest address = index. The host's clock moves 1000 ticks (32 us) at every read.
static std::vector<uint8_t> guest(512);
struct FakeHost {
    uint64_t tick = 100000;
    uint64_t ticks() { return tick += 1000; }
    int gpu_read(uint64_t a, void* d, uint64_t n) { std::memcpy(d, &guest[a], n); return 1; }
    uint64_t gpu_guest(uint64_t a) { return a; }
};
static FakeHost fake;
static FakeHost* host = &fake;
static uint64_t ts_anchor_ns = 1000000;   // (the last present's time: the scale applies from it)
static bool env_on(const char*) { return false; }
static int writes = 0;
static int guest_cpu_write(uint64_t gpu, const void* src, uint64_t n) { std::memcpy(&guest[gpu], src, n); writes++; return 1; }
static std::vector<std::pair<uint64_t, uint64_t>> owned;
static void memory_cpu_owned(uint64_t g, uint64_t n) { owned.emplace_back(g, n); }
static bool dump_on() { return false; }
static int dump_seq() { return 0; }
static void logf(const char*, ...) {}
// (the conditional render case's state: the ring the frame log's dark frames dump)
struct CondRec { uint64_t present, addr, x, y; int mode; bool enabled; };
static CondRec cond_ring[1 << 15];
static uint32_t cond_ring_at = 0;
static uint64_t presents_now = 0;

/* REPORT_TIMESTAMP */

// one op of the replay loop
static void run_op(NvnState& s, uint32_t op, const void* payload_bytes, size_t n) {
    alignas(8) uint8_t rec[64];
    std::memset(rec, 0, sizeof rec);
    nvn_op_hdr hdr{op, (uint32_t)(8 + n)};
    std::memcpy(rec, &hdr, sizeof hdr);
    std::memcpy(rec + 8, payload_bytes, n);
    const nvn_op_hdr h = hdr;
    const uint8_t* a = rec + 8;
    const uint32_t avail = h.size - 8;
    switch (h.op) {
/* CASES */
    default: break;
    }
}
static int fails = 0;
static void check(bool ok, const std::string& what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    fails += !ok;
}
static uint64_t word(uint64_t at) { uint64_t v; std::memcpy(&v, &guest[at], 8); return v; }
static void put_word(uint64_t at, uint64_t v) { std::memcpy(&guest[at], &v, 8); }
static void report_value(NvnState& s, uint64_t addr, uint32_t value) {
    nvn_p_report_value p{addr, value, 0};
    run_op(s, NOP_REPORT_VALUE, &p, sizeof p);
}
// the condition at addr (mode 0: render when the counters at addr and addr + 16 are equal; 1: when they differ), read at replay
static bool condition(NvnState& s, uint64_t addr, int mode) {
    nvn_p_render_cond p{mode, 0, addr, 0, 0};
    run_op(s, NOP_RENDER_COND, &p, sizeof p);
    return s.render_enabled;
}
int main() {
    NvnState s;
    std::fill(guest.begin(), guest.end(), 0xAA);

    // ---- the report: the value, a timestamp, nothing else ----
    report_value(s, 0x40, 7);
    check(word(0x40) == 7, "bytes 0-7 of the report hold the value 7 (upper four bytes zero)");
    const uint64_t ts = word(0x48);
    // (what the clock read: 101000 ticks of 32 ns, scaled from the anchor at 10% = 1,223,200 ns, in 19.2 MHz ticks)
    check(ts != 0 && ts != 0xAAAAAAAAAAAAAAAAull, "bytes 8-15 hold a non-zero timestamp");
    const uint64_t unscaled = (101000ull * 32) * 12 / 625;
    check(ts < unscaled, "the timestamp is the scaled one (RX_VK_TS_SCALE's 0.1 from the last present), not the raw clock");
    bool around = true;
    for (size_t i = 0; i < guest.size(); i++)
        if ((i < 0x40 || i >= 0x50) && guest[i] != 0xAA) around = false;
    check(around, "no byte outside the 16-byte report changed (the bytes before and after, and the next report's 16, are untouched)");
    check(owned.size() == 1 && owned[0].first == 0x40 && owned[0].second == 16, "the 16 bytes are marked CPU-owned (kept out of the mirrors' write-backs), once");
    check(writes == 1, "written with one guest_cpu_write");

    report_value(s, 0x60, 0xffffffffu);
    check(word(0x60) == 0xffffffffull, "a value with all 32 bits set fills the low four bytes and leaves the upper four zero");
    put_word(0x70, 0x1122334455667788ull);
    report_value(s, 0x70, 0);
    check(word(0x70) == 0, "a report of 0 over a word holding an old value (a flag the CPU set) clears the whole counter word");
    check(word(0x78) > ts, "and its timestamp moves on with the clock");

    // ---- the pass: the recording thread writes the report, once ----
    {
        std::fill(guest.begin(), guest.end(), 0xAA);
        writes = 0;
        report_value(s, 0x100, 5);
        check(writes == 1 && word(0x100) == 5, "the replay writes the report (in stream order, once)");
    }

    // ---- what a condition reads: the counter words, not the timestamps ----
    {
        std::fill(guest.begin(), guest.end(), 0);
        NvnState cs;
        report_value(cs, 0x80, 7);
        report_value(cs, 0x90, 7);
        check(word(0x88) != word(0x98), "two reports of one value, written at two clock readings: their timestamps differ");
        check(condition(cs, 0x80, 0), "equal-mode condition on two reports of the same value: on (the counter words match)");
        check(!condition(cs, 0x80, 1), "different-mode condition on them: off");
        report_value(cs, 0x90, 9);
        check(!condition(cs, 0x80, 0), "equal-mode condition once the second report says 9: off");
        check(condition(cs, 0x80, 1), "different-mode condition: on");
    }
    {   // (the gating a game does: the CPU writes 1 to ask for a clear, a report after the clear resets it)
        std::fill(guest.begin(), guest.end(), 0);
        NvnState cs;
        put_word(0xa0, 1);   // the CPU's ask (the counter word), the compared word at +16 stays 0
        check(condition(cs, 0xa0, 1), "the CPU's ask (1 against 0): a render-when-different condition is on, the clear runs");
        report_value(cs, 0xa0, 0);
        check(!condition(cs, 0xa0, 1), "after a value report of 0 resets the word: the same condition is off, the clear does not run again");
    }
    return fails ? 1 : 0;
}
'''


def cut(missing, what, fn):
    """fn()'s text, or None with `what` noted as missing (a source without the change: its check fails, the others still run)"""
    try:
        return fn()
    except CutError as e:
        missing.append("%s: %s" % (what, str(e).splitlines()[0] if str(e) else "not found"))
        return None


def compile_and_run(cc, args, code, suffix, name):
    with tempfile.TemporaryDirectory(prefix="nvn-report-value-") as tmp:
        tmp = Path(tmp)
        src, exe = tmp / (name + suffix), tmp / (name + ".exe")
        src.write_text(code, encoding="utf-8")
        subprocess.run([cc] + args + [str(src), "-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_")}   # (the scale and base switches unset: the fixture's clock is the test's)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env=env)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    return r.returncode == 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang", help="C compiler (clang or gcc)")
    p.add_argument("--cxx", default="g++", help="C++ compiler")
    p.add_argument("--host", default=str(ROOT / "host" / "nvn_native.c"), type=Path, help="nvn_native.c to test")
    p.add_argument("--replay", default=str(ROOT / "gpu" / "vk" / "vk_replay.cpp"), type=Path, help="vk_replay.cpp to test")
    a = p.parse_args()
    host = a.host.resolve().read_text(encoding="utf-8")
    replay = a.replay.resolve().read_text(encoding="utf-8")
    header = (ROOT / "gpu" / "render" / "rx_nvn.h").read_text(encoding="utf-8")
    ok = True
    missing = []

    def report(good, what):
        nonlocal ok
        print("%s  %s" % ("ok  " if good else "FAIL", what))
        ok &= bool(good)

    # ---- the source: the op, the proc table entry, the shared timestamp ----
    report("NOP_REPORT_VALUE" in header and "nvn_p_report_value" in header, "gpu/render/rx_nvn.h has the op NOP_REPORT_VALUE and its payload")
    table = cut(missing, "the proc table", lambda: block(host, "static const nvn_impl impls[] = {"))
    entry = '{"nvnCommandBufferReportValue", n_nvnCommandBufferReportValue},'
    report(table is not None and table.count(entry) == 1, "the proc table has nvnCommandBufferReportValue once, so the game is not handed the \"not implemented\" stub")
    counter_case = cut(missing, "the NOP_REPORT_COUNTER case", lambda: block(replay, "case NOP_REPORT_COUNTER: {"))
    report(counter_case is not None and "report_timestamp()" in counter_case,
           "a counter's report takes its timestamp from report_timestamp, as a value's does (one scale, one RX_VK_TS_GLOBAL base)")

    # ---- the host handler, compiled ----
    handler = cut(missing, "the host handler", lambda: block(host, "NV(nvnCommandBufferReportValue)"))
    if handler is None or "NOP_REPORT_VALUE" not in header:
        report(False, "the host handler records the op (no handler, or no op, to compile)")
    else:
        code = (HOST_FIXTURE.replace("/* PUT_HDR */", between(host, "static void put_hdr(", "\n"))
                .replace("/* REC */", block(host, "static void *rec(nvn_cmd *o, uint32_t op, size_t payload) {"))
                .replace("/* REC_MACRO */", between(host, "#define REC(o, OP, T)", "\n"))
                .replace("/* HANDLER */", handler))
        cc = shutil.which(a.cc)
        if not cc:
            raise SystemExit("test_nvn_report_value: no C compiler %r (pass --cc)" % a.cc)
        report(compile_and_run(cc, ["-std=gnu11", "-O2", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror",
                                    "-I", str(ROOT / "gpu" / "render")], code, ".c", "host"), "the host handler records one op per call, with the value and address")

    # ---- the replay cases, compiled ----
    timestamp = cut(missing, "report_timestamp", lambda: block(replay, "uint64_t report_timestamp() {"))
    value_case = cut(missing, "the NOP_REPORT_VALUE case", lambda: block(replay, "case NOP_REPORT_VALUE: {"))
    cond_case = cut(missing, "the NOP_RENDER_COND case", lambda: block(replay, "case NOP_RENDER_COND: {"))
    if timestamp is None or value_case is None or cond_case is None or "NOP_REPORT_VALUE" not in header:
        report(False, "the replay writes a value report (no NOP_REPORT_VALUE case or no report_timestamp to compile)")
    else:
        code = REPLAY_FIXTURE.replace("/* REPORT_TIMESTAMP */", timestamp).replace("/* CASES */", value_case + "\n" + cond_case)
        cxx = shutil.which(a.cxx)
        if not cxx:
            raise SystemExit("test_nvn_report_value: no C++ compiler %r (pass --cxx)" % a.cxx)
        report(compile_and_run(cxx, ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                                     "-I", str(ROOT)], code, ".cpp", "replay"), "the replay writes the value report and a condition reads it")

    for m in missing:
        print("MISSING  %s" % m)
    if not ok:
        raise SystemExit("FAIL: nvnCommandBufferReportValue is not recorded and written as a counter's report is (see the FAIL lines)")
    print("PASS: nvnCommandBufferReportValue is in the proc table, recorded with its value and address, and written in stream order")


if __name__ == "__main__":
    main()
