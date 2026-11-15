"""Execute vk_replay.cpp's parallel-batch admission paths (replay()'s NOP_UPDATE_UB case, op_admit, replay_admit, the batch's
handoff in replay_handle, admission_handoff) with recorded calls.

A parallel replay's batch its dry pass could not know is recorded on the replay thread in order (Mode::Worker with
admit_fallback): each operation is admitted as the serial replay admits it, the uniform updates the dry pass listed included, before
the update counts as passed (a handoff there writes only the updates before it). A batch admitted at once that needs a handoff hands
off before its segments are recorded: the updates its own dry pass listed (from ub0 on) are not written into the recording before it.
A worker recording a segment admits nothing. No Vulkan library, device or game: the calls are a recorder.
"""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
CASES = ["update-in-order", "batch-handoff"]

FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <string>
#include <vector>
#include "perf_lines.h"   // (PerfInstr: the handoff says why its pass ends, perf_lines::why; a no-op with RX_VK_PERF_LINES off)
namespace mkwvk {
static std::vector<std::string> calls;
static void check(bool ok, const char* what) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); } }
enum class DemandClass : uint8_t { Gather, Uniform, Texel, Storage };
struct BufferDemand { uint64_t gpu = 0, size = 0; DemandClass cls = DemandClass::Gather; bool written = false; };
enum class Admit : uint8_t { Ready, Handoff, Split };
struct AdmissionStats { int64_t ops = 0, planned = 0, handoffs = 0, reused = 0, guarded = 0, debts_settled = 0, wait_ns = 0; };
struct Recording { VkCommandBuffer cmd{}; uint64_t part = 0; };
static Recording slots[2] = {{(VkCommandBuffer)1, 1}, {(VkCommandBuffer)2, 2}};
static Recording* rec_cur = &slots[0];
static uint64_t rec_cur_value = 9, rec_value_now = 9;
static int64_t part_work = 5, st_ub_updates = 0;
static int rec_parts = 0;
static size_t ub_first_of_recording = 0;
static thread_local size_t ub_limit = SIZE_MAX;
static thread_local uint64_t ub_gen = 0;
static std::atomic<uint64_t> ub_list_epoch{1};
/* UBUPDATE */
static std::deque<UbUpdate> ub_updates;
enum class Mode { Serial, Dry, Worker };
static thread_local Mode rmode = Mode::Serial;
static thread_local bool admit_fallback = false;
static thread_local VkCommandBuffer handoff_cmd = VK_NULL_HANDLE;
static thread_local std::vector<BufferDemand>* dry_demands = nullptr;
std::atomic<bool> par_active{false};
static bool admission = true;
static Admit next = Admit::Ready;
static std::vector<BufferDemand> admitted;
enum : uint32_t { NOP_UPDATE_UB = 1 };
struct nvn_p_update_ub { uint64_t dst, size; };   // (gpu/render/rx_nvn.h: the data follows)
template <class T> static T payload(const uint8_t* a, uint32_t) { T t; std::memcpy(&t, a, sizeof t); return t; }
static bool dump_on() { return false; }
static int dump_seq() { return 0; }
static std::string name(VkCommandBuffer c) { return std::to_string((uintptr_t)c); }
static void end_pass(VkCommandBuffer c) { calls.push_back("end_pass " + name(c)); }
static void flush_ub_updates(VkCommandBuffer c, size_t end = SIZE_MAX) {
    calls.push_back("flush_ub " + name(c) + " " + std::to_string(std::min(end, ub_updates.size())));
}
static void memory_end_submission(VkCommandBuffer c, uint64_t) { calls.push_back("memory_end " + name(c)); }
static void full_barrier(VkCommandBuffer c, const char* = nullptr) { calls.push_back("full_barrier " + name(c)); }
static void vkCmdPipelineBarrier2(VkCommandBuffer c, const VkDependencyInfo*) { calls.push_back("host_barrier " + name(c)); }
static void submit_recording(Recording& r, bool = true, uint64_t = 0) { calls.push_back("submit " + name(r.cmd)); }
static void recording_wait(Recording& r) { calls.push_back("wait " + name(r.cmd)); }
static Recording& begin_recording(uint64_t) { calls.push_back("begin"); return slots[1]; }
static void memory_begin_submission() { calls.push_back("memory_begin"); }
static void memory_admit_after_handoff() { calls.push_back("imports"); }
static bool memory_admission_on() { return admission; }
static Admit memory_admit(const BufferDemand* d, size_t n) {
    calls.push_back("admit " + std::to_string(n));
    admitted.insert(admitted.end(), d, d + n);
    return next;
}
static void memory_admission_stats(AdmissionStats* a) { *a = {}; }
static void logf(const char*, ...) {}
/* ACTUAL */
// replay()'s switch for the one operation under test, as replay() enters it
static void replay_one(VkCommandBuffer& cmd, uint32_t op, const uint8_t* a, uint32_t avail) {
    const Mode mode = rmode;
    const bool dry = mode == Mode::Dry, worker = mode == Mode::Worker;
    (void)dry, (void)worker;
    switch (op) {
    /* CASE */
    default: break;
    }
    if (handoff_cmd) cmd = handoff_cmd, handoff_cmd = VK_NULL_HANDLE;
}
// replay_handle's batch admission, its handoff statement as the source has it (ub0: the uniform updates before the batch's dry pass)
static void batch_handoff(VkCommandBuffer& cmd, Admit admitted, size_t ub0) {
    (void)ub0;
    /* BATCH */
}
} // namespace mkwvk
using namespace mkwvk;
static void reset() {
    calls.clear(), admitted.clear(), ub_updates.clear();
    rec_cur = &slots[0], part_work = 5, rec_parts = 0, ub_first_of_recording = 0, ub_limit = SIZE_MAX, ub_gen = 0;
    rmode = Mode::Serial, admit_fallback = false, handoff_cmd = VK_NULL_HANDLE, par_active = false, admission = true, next = Admit::Ready;
    for (int i = 0; i < 4; i++) ub_updates.push_back({9, 0x1000000000ull + 0x100 * (uint64_t)i, std::vector<uint8_t>(16)});
}
int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : nullptr;
    const auto want = [only](const char* n) { return !only || !std::strcmp(only, n); };
    // an UPDATE_UB of 64 bytes to 0x1000002000
    uint8_t op[sizeof(nvn_p_update_ub) + 64] = {};
    const nvn_p_update_ub u{0x1000002000ull, 64};
    std::memcpy(op, &u, sizeof u);
    const uint32_t avail = sizeof op;
    if (want("update-in-order")) {
        // (a batch recorded here in order: Mode::Worker with admit_fallback; the dry pass listed 4 updates, 2 before this one)
        reset(); rmode = Mode::Worker; admit_fallback = true; ub_limit = 2;
        VkCommandBuffer cmd = slots[0].cmd;
        replay_one(cmd, NOP_UPDATE_UB, op, avail);
        check(admitted.size() == 1 && admitted[0].gpu == u.dst && admitted[0].size == u.size && admitted[0].cls == DemandClass::Gather &&
              admitted[0].written, "a parallel replay's batch recorded in order did not admit its uniform update as the serial replay does");
        check(ub_limit == 3 && ub_updates.size() == 4, "the update was not counted as passed once, or was listed again");
        // (its admission hands off: only the updates before it go into the recording that ends)
        reset(); rmode = Mode::Worker; admit_fallback = true; ub_limit = 2; next = Admit::Handoff;
        cmd = slots[0].cmd;
        replay_one(cmd, NOP_UPDATE_UB, op, avail);
        bool flushed = false;
        for (const std::string& c : calls) flushed |= c == "flush_ub 1 2";
        check(flushed && cmd == slots[1].cmd && ub_limit == 3 && ub_first_of_recording == 2,
              "the update's handoff wrote the update itself, or what came after it, into the recording before it");
        // (a worker recording a segment admits nothing: its batch was admitted before it began)
        reset(); rmode = Mode::Worker; admit_fallback = false; ub_limit = 2;
        cmd = slots[0].cmd;
        replay_one(cmd, NOP_UPDATE_UB, op, avail);
        check(admitted.empty() && ub_limit == 3, "a worker's segment admitted, or did not count the update");
        // (the serial replay: admitted, then listed)
        reset();
        cmd = slots[0].cmd;
        replay_one(cmd, NOP_UPDATE_UB, op, avail);
        check(admitted.size() == 1 && ub_updates.size() == 5 && ub_updates.back().dst == u.dst, "the serial replay's update not admitted and listed");
        // (off alias isolation: listed, nothing admitted)
        reset(); admission = false; rmode = Mode::Worker; admit_fallback = false; ub_limit = 2;
        cmd = slots[0].cmd;
        replay_one(cmd, NOP_UPDATE_UB, op, avail);
        check(admitted.empty() && calls.empty() && ub_limit == 3, "off alias isolation a worker's update did anything but count");
        std::puts("PASS update-in-order");
    }
    if (want("batch-handoff")) {
        // (a batch admitted at once whose admission hands off, on the replay thread (Mode::Serial): 3 updates before its dry pass,
        // which listed 1 more of the batch's own)
        reset(); ub_updates.pop_back();
        const size_t ub0 = 3;
        ub_updates.push_back({9, 0x1000003000ull, std::vector<uint8_t>(16)});
        VkCommandBuffer cmd = slots[0].cmd;
        batch_handoff(cmd, Admit::Handoff, ub0);
        bool before = false, past = false;
        for (const std::string& c : calls) before |= c == "flush_ub 1 3", past |= c == "flush_ub 1 4";
        check(!past && before && ub_first_of_recording == 3,
              "the batch's handoff wrote the batch's own uniform updates (listed by its dry pass) into the recording before it");
        check(cmd == slots[1].cmd, "the batch does not go on in the new recording");
        reset();
        cmd = slots[0].cmd;
        batch_handoff(cmd, Admit::Ready, 3);
        check(calls.empty() && cmd == slots[0].cmd, "a ready batch handed off");
        std::puts("PASS batch-handoff");
    }
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    p.add_argument("--case", action="append", choices=CASES, help="run only these cases (default: all)")
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    spec = importlib.util.spec_from_file_location("darwin_admission_helpers", ROOT / "tests/test_vk_darwin_admission.py")
    if spec is None or spec.loader is None:
        raise ImportError("the source excerpt helpers are unavailable")
    helpers = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helpers)
    block = helpers.block
    replay = (a.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    counters = replay[replay.index("std::atomic<int64_t> st_handoff_ns{0};"):replay.index("\n", replay.index("int64_t st_handoffs = 0"))]
    actual = "\n".join([counters] + [block(replay, m) for m in (
        "void host_handoff_barrier(", "VkCommandBuffer admission_handoff(", "VkCommandBuffer replay_admit(",
        "void op_admit(VkCommandBuffer& cmd, bool dry, const BufferDemand* d, size_t n) {")])
    actual += "\n" + replay[replay.index("void op_admit(VkCommandBuffer& cmd, bool dry, std::initializer_list<BufferDemand> d)"):].split("\n", 1)[0]
    case = block(replay, "case NOP_UPDATE_UB: {")
    handle = block(replay, "const uint8_t* replay_handle(")
    line = handle[handle.index("if (admitted == Admit::Handoff)"):]
    batch = line[:line.index("\n")]
    fixture = (FIXTURE.replace("/* UBUPDATE */", block(replay, "struct UbUpdate {") + ";").replace("/* ACTUAL */", actual)
               .replace("/* CASE */", case).replace("/* BATCH */", batch))
    failed = []
    with tempfile.TemporaryDirectory(prefix="batch-admission-") as temp:
        cpp = Path(temp) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for arch in a.arch or [None]:
            exe = Path(temp) / ("fixture-" + (arch or "native"))
            command = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-parameter",
                       "-Wno-missing-field-initializers", "-I" + str(a.headers), "-I" + str(a.source / "gpu/vk"), str(cpp), "-o", str(exe)]
            if sys.platform == "darwin":
                command += ["-mmacosx-version-min=14.4"] + (["-arch", arch] if arch else [])
            print("COMPILE:", " ".join(command), flush=True)
            subprocess.run(command, check=True)
            for c in a.case or CASES:
                run = (["arch", "-" + arch] if arch else []) + [str(exe), c]
                print("RUN:", " ".join(run), flush=True)
                if subprocess.run(run, timeout=30).returncode:
                    failed.append((arch or "native") + " " + c)
    if failed:
        print("FAILED:", ", ".join(failed), flush=True)
        sys.exit(1)
    print("PASS: a parallel batch's uniform updates admitted in order, and its handoff writes none of its own, on",
          ", ".join(a.arch or ["native"]), flush=True)


if __name__ == "__main__":
    main()
