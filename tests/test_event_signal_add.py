"""An event signal's GPU write is the value the event has at that place in the stream, also for NVN's ADD mode.

The replay keeps each event's value in stream order (ev_values) for its own waits, but the GPU write of an add took guest
memory's value plus the add. Guest memory does not have the writes of the signals before it while their recording has not
run on the GPU, so two adds in one recording wrote the same value, and an add after a set added to the value before the set:
the game's nvnEventGetValue (which reads guest memory) then saw fewer signals than the stream made.

The real NOP_SIGNAL_EVENT case of vk_replay.cpp is compiled in a stub replay loop and run over two adds, a set and an add in
one recording, with guest memory holding the value from before it. No GPU or game.

python -I -B tests/test_event_signal_add.py [--cxx clang++] [--source /path/to/source/tree]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>
constexpr uint32_t NVN_EVENT_SIGNAL_MODE_SET = 0, NVN_EVENT_SIGNAL_MODE_ADD = 1;
enum { NOP_SIGNAL_EVENT = 1 };
typedef struct { uint64_t gpu; uint32_t mode, value; } nvn_p_signal;
typedef void* VkCommandBuffer;
std::unordered_map<uint64_t, uint32_t> guest;   // (guest memory: the GPU's writes reach it only when the "GPU" runs)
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
std::vector<uint32_t> written;   // (the GPU writes recorded, in order)
void end_pass(VkCommandBuffer) {}
void full_barrier(VkCommandBuffer) {}
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
void gpu_write(VkCommandBuffer, uint64_t, const void* v, uint64_t) {
    uint32_t x;
    std::memcpy(&x, v, 4);
    written.push_back(x);
}
template <class T> T payload(const uint8_t* a, uint32_t) {
    T t;
    std::memcpy(&t, a, sizeof t);
    return t;
}
struct Op { uint32_t op; nvn_p_signal s; };
void replay(VkCommandBuffer cmd, const std::vector<Op>& ops) {
    for (const Op& o : ops) {
        const uint8_t* a = (const uint8_t*)&o.s;
        const uint32_t avail = sizeof o.s;
        switch (o.op) {
#include "signal_case.inc"
        default: break;
        }
    }
}
int main() {
    const uint64_t ev = 0x1000;
    const std::vector<Op> ops = {{NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 1}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 1}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_SET, 10}},
                                 {NOP_SIGNAL_EVENT, {ev, NVN_EVENT_SIGNAL_MODE_ADD, 5}}};
    guest[ev] = 5;   // (from before the recording: none of its writes have reached guest memory)
    replay(nullptr, ops);
    const std::vector<uint32_t> want = {6, 7, 10, 15};
    int failed = written != want;
    std::printf("%s the GPU writes:", failed ? "FAIL" : "ok  ");
    for (uint32_t v : written) std::printf(" %u", v);
    std::printf(" (want 6 7 10 15)\n");
    if (ev_values[ev] != 15) std::printf("FAIL the replay's own value %u (want 15)\n", ev_values[ev]), failed++;
    return failed;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    replay = (args.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    case = block(replay, "        case NOP_SIGNAL_EVENT: {")
    with tempfile.TemporaryDirectory(prefix="event-signal-add-") as tmp:
        folder = Path(tmp)
        (folder / "signal_case.inc").write_text(case, encoding="utf-8")
        (folder / "fixture.cpp").write_text(FIXTURE, encoding="utf-8")
        exe = folder / "fixture.exe"
        cmd = [args.cxx, "-std=c++20", "-O1", "-w", "-I" + str(folder), str(folder / "fixture.cpp"), "-o", str(exe)]
        if os.name == "nt":
            cmd.append("-static")   # (the fixture runs without the toolchain's runtime DLLs on PATH)
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("the fixture did not build")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: an event signal's GPU write is not the value the event has in stream order")
    print("PASS: event signals write the value the event has in stream order, adds included")


if __name__ == "__main__":
    main()
