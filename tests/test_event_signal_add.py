"""An event signal's GPU write is the value the event has at that place in the stream, also for NVN's ADD mode.

The replay keeps each event's value in stream order (ev_values) for the GPU's waits, but the GPU write of an add took guest
memory's value plus the add. Guest memory does not have the writes of the signals before it while their recording has not
run on the GPU, so two adds in one recording wrote the same value, and the game's nvnEventGetValue (which reads guest memory)
saw one add where the stream made two. The parallel replay's workers, which do not keep ev_values, take each signal's value
from the dry pass in stream order (par_signals), as they take the render conditions' results (par_conds).

The real NOP_SIGNAL_EVENT case of vk_replay.cpp is compiled in a stub replay loop and run serially, and as a dry pass
followed by a worker. No GPU or game.

python -I -B tests/test_event_signal_add.py [--cxx clang++] [--source /path/to/source/tree]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def case_block(text, start, end):
    if text.count(start) != 1:
        raise SystemExit("vk_replay.cpp: marker not found once: " + start.strip())
    a = text.index(start)
    return text[a:text.index(end, a)]


FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>
constexpr uint32_t NVN_EVENT_SIGNAL_MODE_SET = 0, NVN_EVENT_SIGNAL_MODE_ADD = 1;
enum { NOP_SIGNAL_EVENT = 1, NOP_WAIT_EVENT = 2 };
typedef struct { uint64_t gpu; uint32_t mode, value; } nvn_p_signal;
typedef void* VkCommandBuffer;
std::unordered_map<uint64_t, uint32_t> guest;   // (guest memory: the GPU's writes land in it only when the "GPU" runs)
struct Host {
    bool (*gpu_read)(uint64_t gpu, void* dst, uint64_t n);
};
bool host_read(uint64_t gpu, void* dst, uint64_t) {
    const uint32_t v = guest.count(gpu) ? guest[gpu] : 0;
    std::memcpy(dst, &v, 4);
    return true;
}
Host host_obj{host_read};
Host* host = &host_obj;
std::unordered_map<uint64_t, uint32_t> ev_values;
void ev_cpu_apply() {}
std::vector<uint32_t> par_signals;
thread_local size_t sig_at = 0;
std::vector<std::pair<uint64_t, uint32_t>> written;   // (the GPU writes recorded, in order)
void end_pass(VkCommandBuffer) {}
void full_barrier(VkCommandBuffer) {}
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
void gpu_write(VkCommandBuffer, uint64_t gpu, const void* v, uint64_t) {
    uint32_t x;
    std::memcpy(&x, v, 4);
    written.push_back({gpu, x});
}
template <class T> T payload(const uint8_t* a, uint32_t) {
    T t;
    std::memcpy(&t, a, sizeof t);
    return t;
}
struct Op { uint32_t op; nvn_p_signal s; };
void replay(VkCommandBuffer cmd, const std::vector<Op>& ops, bool dry, bool worker) {
    for (const Op& o : ops) {
        const uint8_t* a = (const uint8_t*)&o.s;
        const uint32_t avail = sizeof o.s;
        switch (o.op) {
#include "signal_case.inc"
        default: break;
        }
    }
}
int failed = 0;
void expect(const char* what, const std::vector<uint32_t>& want) {
    bool ok = written.size() == want.size();
    for (size_t i = 0; ok && i < want.size(); i++) ok = written[i].second == want[i];
    std::printf("%s %s:", ok ? "ok  " : "FAIL", what);
    for (auto& w : written) std::printf(" %u", w.second);
    std::printf(" (want");
    for (uint32_t v : want) std::printf(" %u", v);
    std::printf(")\n");
    failed += !ok;
}
int main() {
    const uint64_t ev = 0x1000;
    const std::vector<Op> ops = {{NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 1}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 1}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_SET, 10}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 5}}};
    // serial: guest memory holds 5 and none of the recording's writes have reached it
    guest[ev] = 5;
    replay(nullptr, ops, false, false);
    expect("serial: two adds, a set and an add from 5", {6, 7, 10, 15});
    if (ev_values[ev] != 15) std::printf("FAIL serial: ev_values %u (want 15)\n", ev_values[ev]), failed++;
    // parallel: the dry pass keeps the values in stream order and writes nothing; the worker writes them
    written.clear(), ev_values.clear(), par_signals.clear();
    replay(nullptr, ops, true, false);
    expect("dry pass writes nothing", {});
    sig_at = 0;
    replay(nullptr, ops, false, true);
    expect("worker: the dry pass's values", {6, 7, 10, 15});
    // a worker that starts at the third signal (a later segment) takes the values from there
    written.clear();
    sig_at = 2;
    replay(nullptr, std::vector<Op>(ops.begin() + 2, ops.end()), false, true);
    expect("worker from a later segment", {10, 15});
    return failed ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    replay = (args.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    case = case_block(replay, "        case NOP_SIGNAL_EVENT: {", "        case NOP_WAIT_EVENT: {")
    for needle in ("par_signals.push_back(v);", "v = par_signals[sig_at++];", "cond_at = g.cond, sig_at = g.sig;",
                   "par_conds.size(), par_signals.size(), dry_work}", "par_conds.clear(), par_signals.clear()"):
        if needle not in replay:
            raise SystemExit("vk_replay.cpp no longer has: " + needle +
                             " (the workers' signal values from the dry pass, carried by the segments)")
    with tempfile.TemporaryDirectory(prefix="event-signal-add-") as tmp:
        folder = Path(tmp)
        (folder / "signal_case.inc").write_text(case, encoding="utf-8")
        (folder / "fixture.cpp").write_text(FIXTURE, encoding="utf-8")
        exe = folder / "fixture.exe"
        cmd = [args.cxx, "-std=c++20", "-O1", "-w", "-I" + str(folder), str(folder / "fixture.cpp"), "-o", str(exe)]
        if os.name == "nt": cmd.append("-static")   # (the fixture runs without the toolchain's runtime DLLs on PATH)
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("the fixture did not build")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: an event signal's GPU write is not the value the event has in stream order")
    print("PASS: event signals write the stream's value (adds included), serially and from the dry pass in a worker")


if __name__ == "__main__":
    main()
