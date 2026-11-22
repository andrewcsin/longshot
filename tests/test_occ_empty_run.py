"""(longshot) A samples-passed run with no draw in it reads 0 (RX_VK_OCC_EMPTY, gpu/vk/vk_replay.cpp NOP_REPORT_COUNTER), game-free.

With real occlusion queries on (RX_VK_OCC_QUERIES), the game resets its samples-passed counter, draws an object's bounding box
and reports the count; vk_replay.cpp writes 4096 ("visible") at the report and the GPU's count over it once its queries are done.
A run with no draw that took a query (no draw at all between the reset and the report, or only draws that do not render:
render disabled by a condition, rasterizer discard) never got a count: its slot stayed 4096 for good, where the console's
counter reads 0, nothing passed. OoT closes such runs tens of times a frame (the log's "closed a counted run with no draw").

The real NOP_REPORT_COUNTER case and occ_close are cut out of vk_replay.cpp and compiled with stand-ins for the guest memory
(the words written into the report's slot), the host's clock and the queries' bookkeeping (occ_reported). Checked:
- a counted run with no draw writes 0 into the count word, and its timestamp;
- a run with a query taken (its count comes from the GPU later), one whose count is unknown (a colour draw or too many
  draws: overflow), a report with no run open (queries off, or no reset), and a timestamp report keep what they wrote before:
  4096 for a samples-passed report, 0 for another counter;
- a report whose counter word the CPU wrote already (a clear flag) writes its timestamp word only;
- RX_VK_OCC_EMPTY=0 (in its own process): 4096 for the empty run, as before.
On main (no RX_VK_OCC_EMPTY) the first check fails: the empty run reads 4096.

python -I -B tests/test_occ_empty_run.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define _Static_assert static_assert   // (rx_nvn.h is C)
#include "gpu/render/rx_nvn.h"
#include "gpu/vk/compat/longshot_env.h"

namespace {
// (the state the case reads: vk_state.h NvnState's occlusion words)
struct NvnState {
    bool occ_on = false, occ_overflow = false, occ_color = false;
    uint64_t occ_first = 0, occ_next = 0, occ_limit = 0, samples_passed = 0;
};
struct Host {
    uint64_t ticks() const { return 1000; }
    const void* gpu_guest(uint64_t) const { return nullptr; }
};
const Host the_host;
const Host* host = &the_host;
uint64_t ts_anchor_ns = 0, rec_cur_value = 1;
uint64_t slot[2];   // (the report's two words in guest memory)
int writes = 0;
bool guest_cpu_write(uint64_t addr, const void* src, uint64_t n) {
    std::memcpy((uint8_t*)slot + (addr - 0x1000), src, n);
    writes++;
    return true;
}
void memory_cpu_owned(const void*, uint64_t) {}
bool dump_on() { return false; }
int dump_seq() { return 0; }
void logf(const char*, ...) {}
template <class T>
T payload(const uint8_t* a, uint32_t bytes) {
    T v{};
    std::memcpy(&v, a, bytes < sizeof v ? bytes : sizeof v);
    return v;
}
@@OCCRUN@@
void occ_reported(const OccRun&, uint64_t, uint64_t, bool, uint64_t) {}

void report(NvnState& s, uint64_t type) {
    uint8_t rec[8 + sizeof(nvn_p_counter)]{};
    nvn_p_counter c{};
    c.type = type, c.addr = 0x1000;
    std::memcpy(rec + 8, &c, sizeof c);
    const uint32_t h[2] = {NOP_REPORT_COUNTER, (uint32_t)sizeof rec};
    std::memcpy(rec, h, 8);
    const uint8_t* a = rec + 8;
    const uint32_t avail = (uint32_t)sizeof rec - 8;
    switch (h[0]) {
@@CASE@@
    default: break;
    }
}
int failures = 0;
void expect(const char* what, uint64_t want_count, bool count_written = true) {
    if (count_written && slot[0] != want_count) {
        std::printf("FAIL: %s: the count word reads %llu, expected %llu\n", what, (unsigned long long)slot[0],
                    (unsigned long long)want_count);
        failures++;
    }
    if (!count_written && slot[0] != 77) {
        std::printf("FAIL: %s: the count word the CPU wrote was overwritten (%llu)\n", what, (unsigned long long)slot[0]);
        failures++;
    }
    if (!slot[1]) {
        std::printf("FAIL: %s: no timestamp written\n", what);
        failures++;
    }
}
NvnState run(bool on, uint64_t queries, bool overflow) {
    NvnState s;
    s.occ_on = on, s.occ_first = 10, s.occ_next = 10 + queries, s.occ_limit = 100, s.occ_overflow = overflow;
    slot[0] = 99, slot[1] = 0;
    return s;
}
}

int main(int argc, char** argv) {
    const bool empty_zero = argc > 1 && !std::strcmp(argv[1], "on");   // (the mode the process runs in)
    NvnState s = run(true, 0, false);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    expect("a counted run with no draw", empty_zero ? 0 : 4096);
    s = run(true, 3, false);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    expect("a run with queries taken (the GPU's count comes later)", 4096);
    s = run(true, 0, true);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    expect("a run whose count is unknown (overflow: a colour draw)", 4096);
    s = run(false, 0, false);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    expect("a report with no run open", 4096);
    s = run(true, 0, false);
    report(s, NVN_COUNTER_TYPE_TIMESTAMP);
    expect("a timestamp report", 0);
    s = run(true, 0, false);
    slot[0] = 77;
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED | NVN_COUNTER_WRITTEN);
    expect("a report whose counter word the CPU wrote already", 0, false);
    s = run(true, 0, false);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    report(s, NVN_COUNTER_TYPE_SAMPLES_PASSED);   // (a second report of the same run: no run open any more)
    expect("a second report after the run closed", 4096);
    if (failures) return 1;
    std::printf("PASS (%s): empty runs, runs with queries, unknown counts, no run, other counters, CPU-written words\n",
                empty_zero ? "an empty counted run reads 0" : "RX_VK_OCC_EMPTY=0: 4096 as before");
    return 0;
}
'''

BROKEN = [
    ("the empty run's 0 not written", "occ_empty_zero && empty_run", "false"),
    ("every run with no query taken reads 0, overflow or not", "occ_run.counted && !occ_run.n", "!occ_run.n"),
]


def source():
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    occrun = between(replay, "struct OccRun {", "/// A slot's report sequence moved on")
    case = block(replay, "        case NOP_REPORT_COUNTER: {")
    return FIXTURE.replace("@@OCCRUN@@", occrun).replace("@@CASE@@", case)


def build(cxx, tmp, name, text):
    cpp, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
    cpp.write_text(text, encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-I" + str(ROOT),
           "-I" + str(ROOT / "gpu/render"), str(cpp), "-o", str(exe)]
    if os.name == "nt":
        cmd.append("-static")
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if r.returncode:
        raise SystemExit("FAIL: %s does not compile:\n%s" % (name, r.stderr[-3000:]))
    return exe


def run(exe, env_extra, mode):
    env = {k: v for k, v in os.environ.items() if k not in ("RX_VK_OCC_EMPTY", "RX_VK_OCC_FIXED", "RX_VK_TS_SCALE")}
    env.update(env_extra)
    return subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=30, env=env)


MODES = [({}, "on"), ({"RX_VK_OCC_EMPTY": "0"}, "off"), ({"RX_VK_OCC_EMPTY": "1"}, "on")]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="clang++")
    a = ap.parse_args()
    text = source()
    with tempfile.TemporaryDirectory(prefix="occ-empty-") as tmp:
        exe = build(a.cxx, tmp, "current", text)
        for env, mode in MODES:
            r = run(exe, env, mode)
            if r.returncode:
                raise SystemExit("FAIL with %s:\n%s%s" % (env or "no switch set", r.stdout, r.stderr))
            print("%s: %s" % (" ".join("%s=%s" % kv for kv in env.items()) or "no switch set", r.stdout.strip()))
        for i, (name, old, new) in enumerate(BROKEN):
            if text.count(old) != 1:
                raise SystemExit("FAIL: broken variant %r: its text is not in the cut source once (update the test)" % name)
            vexe = build(a.cxx, tmp, "broken%d" % i, text.replace(old, new))
            if all(run(vexe, env, mode).returncode == 0 for env, mode in MODES):
                raise SystemExit("FAIL: the broken variant %r passes" % name)
            print("broken variant fails as it should: %s" % name)
    print("PASS: a samples-passed run with no draw reads 0")


if __name__ == "__main__":
    main()
