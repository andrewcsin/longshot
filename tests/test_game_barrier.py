"""(longshot) The game's nvnCommandBufferBarrier by its NVN bits (RX_VK_GAME_BARRIER), game-free: which barrier the replay records.

Compiles, with a spy as the recorder's packers (the driver's calls with the recorder off) and the Vulkan headers for the types:
- gpu/vk/game_barrier.h, whole: kind() on every combination of the eight NVN bits and on bits past them, against the rule
  written here apart from it (Fragments for a non-empty set of ORDER_FRAGMENTS 0x2, ORDER_FRAGMENTS_TILED 0x4 and
  INVALIDATE_TEXTURE 0x10; Full for no bit, ORDER_PRIMITIVES 0x1, ORDER_INDIRECT_DATA 0x8, INVALIDATE_SHADER 0x20,
  INVALIDATE_TEXTURE_DESCRIPTOR 0x40, INVALIDATE_ZCULL 0x80 or any unknown bit);
- cut from gpu/vk/vk_texture.cpp: full_barrier, pass_start_barrier, game_fragment_barrier and what they share
  (full_barrier_needed, fragment_barrier, the counts);
- cut from gpu/vk/vk_replay.cpp: the NOP_BARRIER case of replay(), mesh_conv_at_barrier (with gpu/vk/mesh_conv.h and
  gpu/render/rx_nvn.h's opcodes) and game_barrier_begin_recording (with a stand-in host whose ab_value is the A/B's);
- vk_work.h's work counts and its wrappers of the commands used.
mesh_conv_batch is a stand-in that records what the real one does when it converts (its pass ended, a full barrier, the copies,
a full barrier); end_pass ends the stand-in pass. A command stream is replayed op by op through the cut case.

Each scenario lists the commands recorded, in order (F a full barrier, f the fragment-stage one with exactly the masks below, B
and E a pass's begin and end, D a draw, C a dispatch, X a copy; a 2 after one: on the second command buffer):
- after draw passes, each fragments-only combination gives f, and the next pass start records nothing more; every other
  combination gives F (the next pass start left out by full_barrier, as before);
- a dispatch or a copy since the last full barrier, or the last full barrier on another command buffer (an upload one): F;
- two fragments-only barriers in a row: one f; a full-kind barrier right after one: F;
- a dispatch's own full barrier after an f is recorded, not taken for a repeat;
- indirect mesh draws after a fragments-only barrier that the scan converts there (RX_VK_MESH_CONV=2): F before their copies
  and F after, as after a full-kind barrier; a direct mesh draw, or batching off: f;
- RX_VK_GAME_BARRIER=0 (the process's environment), and the A/B's value 0 at a recording's start: every barrier F, as before
  (both ways round: the switch set and the A/B turning it back on); RX_VK_PASS_BARRIER=full: F.
The fragment-stage barrier's masks: from ALL_COMMANDS / MEMORY_WRITE to FRAGMENT_SHADER | EARLY_ and LATE_FRAGMENT_TESTS |
COLOR_ATTACHMENT_OUTPUT, MEMORY_READ | MEMORY_WRITE; anything else is reported as "?".
Then broken variants must fail: ORDER_PRIMITIVES taken as fragments-only, no bit taken as fragments-only, other work since
the last full barrier not looked at, the last full barrier's command buffer not looked at, the pass start after the game's
barrier not left out, a second fragment-stage barrier right after one recorded, a fragment-stage barrier missing
COLOR_ATTACHMENT_OUTPUT, the scan's draws to convert not making it full, every barrier of the game's full (main before this
change), and the A/B's value not taken.

python -I -B tests/test_game_barrier.py --headers <Vulkan-Headers include> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

PREFIX = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#define _Static_assert static_assert   // (rx_nvn.h is C)
#include "gpu/render/rx_nvn.h"
#include "gpu/vk/mesh_conv.h"
#include "gpu/vk/game_barrier.h"
#include "gpu/vk/compat/longshot_env.h"

namespace mkwvk {
const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)7, cb2 = (VkCommandBuffer)(uintptr_t)8;
std::string got;   // (the commands recorded, as letters)
void put(const char* what, VkCommandBuffer cmd) { got += what; if (cmd == cb2) got += "2"; got += " "; }
void logf(const char*, ...) {}
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
struct FakeHost { int version; int (*ab_value)(const char* name, int normal); };
int ab_side = -1;   // (-1: no A/B; 0 or 1: the side, whose value for RX_VK_GAME_BARRIER is the normal one or 0)
int fake_ab_value(const char* name, int normal) { return ab_side == 1 && !std::strcmp(name, "RX_VK_GAME_BARRIER") ? 0 : normal; }
const FakeHost the_host{36, fake_ab_value};
const FakeHost* host = &the_host;
'''

SPY = r'''
namespace mkwvk::rec {   // (the recorder's packers, which vk_work.h's wrappers call after their count: the spy)
void rx_vkCmdPipelineBarrier2(VkCommandBuffer cmd, const VkDependencyInfo* d) {
    if (d->memoryBarrierCount != 1 || d->bufferMemoryBarrierCount || d->imageMemoryBarrierCount) { put("?", cmd); return; }
    const VkMemoryBarrier2& b = d->pMemoryBarriers[0];
    const VkPipelineStageFlags2 frag = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                       VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags2 rw = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    const bool src = b.srcStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT && b.srcAccessMask == VK_ACCESS_2_MEMORY_WRITE_BIT;
    if (src && b.dstStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT && b.dstAccessMask == rw) put("F", cmd);
    else if (src && b.dstStageMask == frag && b.dstAccessMask == rw) put("f", cmd);
    else put("?", cmd);
}
void rx_vkCmdBeginRendering(VkCommandBuffer cmd, const VkRenderingInfo*) { put("B", cmd); }
void rx_vkCmdEndRendering(VkCommandBuffer cmd) { put("E", cmd); }
void rx_vkCmdDraw(VkCommandBuffer cmd, uint32_t, uint32_t, uint32_t, uint32_t) { put("D", cmd); }
void rx_vkCmdDispatch(VkCommandBuffer cmd, uint32_t, uint32_t, uint32_t) { put("C", cmd); }
void rx_vkCmdCopyBuffer(VkCommandBuffer cmd, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) { put("X", cmd); }
}
'''

STANDINS = r'''
namespace mkwvk {
// (vk_texture.cpp's, which the cut functions read and set)
thread_local VkCommandBuffer last_barrier_cmd = VK_NULL_HANDLE;
thread_local uint64_t last_barrier_epoch = 0;
std::atomic<int64_t> st_barriers_made{0}, st_barriers_left_out{0};
// (vk_replay.cpp's, which the cut case and scan read and set)
int64_t st_barriers;
std::map<int32_t, int64_t> st_barrier_flags;
std::mutex st_barrier_flags_mu;
std::atomic<int64_t> st_mc_stops[mesh_conv::kStops];
std::atomic<int64_t> st_mc_stop_ops[64];
thread_local const uint8_t* mesh_rescan_at = nullptr;
template <class T>
T payload(const uint8_t* a, uint32_t bytes) {
    T v{};
    std::memcpy(&v, a, bytes < sizeof v ? bytes : sizeof v);
    return v;
}
bool pass_open = false;
void end_pass(VkCommandBuffer cmd) {
    if (pass_open) vkCmdEndRendering(cmd), pass_open = false;
}
// (vk_draw.cpp's: whether the scan converts, and the conversion as the real mesh_conv_batch records it when it does)
bool batching = true;
bool mesh_conv_batching() { return batching; }
void mesh_conv_batch(VkCommandBuffer cmd, const mesh_conv::Item* items, size_t n) {
    (void)items;
    if (!n || !batching) return;
    end_pass(cmd);
    full_barrier(cmd, "barrier (before the indirect mesh draws' arguments)");
    vkCmdCopyBuffer(cmd, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr);
    full_barrier(cmd, "barrier (after the indirect mesh draws' arguments)");
}
'''

SUFFIX = r'''
void replay_op(VkCommandBuffer cmd, const uint8_t* p, const uint8_t* end) {
    nvn_op_hdr h;
    std::memcpy(&h, p, sizeof h);
    const uint8_t* a = p + 8;
    const uint32_t avail = h.size - 8;
    switch (h.op) {
''' + "{CASE}" + r'''
    default: break;
    }
}

// ---- streams and scenarios ----
struct Stream {
    std::vector<uint8_t> b;
    void op(uint32_t code, const void* payload, uint32_t n) {
        const uint32_t size = (8 + n + 7) & ~7u, h[2] = {code, size};
        const size_t at = b.size();
        b.resize(at + size);
        std::memcpy(&b[at], h, 8);
        if (n) std::memcpy(&b[at + 8], payload, n);
    }
};
struct MeshPayload { int32_t x, y, z, max, stride, kind; uint64_t indirect, count_addr; };
// One barrier of the game's with bits, then (mesh: 1 an indirect mesh draw, 2 a direct one) what follows it, replayed
void game_op(VkCommandBuffer cmd, int32_t bits, int mesh = 0) {
    Stream s;
    s.op(NOP_BARRIER, &bits, 4);
    if (mesh) {
        MeshPayload m{1, 1, 1, 4, 8, 0, mesh == 1 ? 0x1000ull : 0ull, 0};
        s.op(NOP_DRAW_MESH, &m, sizeof m);
    }
    s.op(NOP_END, nullptr, 0);
    replay_op(cmd, s.b.data(), s.b.data() + s.b.size());
}
void pass(VkCommandBuffer cmd) {   // (a draw pass: begin_pass's barrier and begin, a draw)
    end_pass(cmd);
    pass_start_barrier(cmd);
    vkCmdBeginRendering(cmd, nullptr);
    pass_open = true;
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
void begin() {   // (a recording's start, as texture_begin_recording and begin_recording do it, then a first pass)
    got.clear();
    pass_open = false;
    last_barrier_cmd = VK_NULL_HANDLE;
    other_work_since_barrier = true;
    batching = true;
    game_barrier_begin_recording();
    pass(cb);
}
int failures = 0;
void expect(const char* what, const std::string& want) {
    if (got != want) {
        std::printf("FAIL: %s: recorded \"%s\", expected \"%s\"\n", what, got.c_str(), want.c_str());
        failures++;
    }
}
}

int main(int argc, char** argv) {
    using namespace mkwvk;
    const bool flags_on = argc > 1 && !std::strcmp(argv[1], "on");   // (the mode the process runs in: what to expect)
    // (the rule, apart from the header: kind() for every combination of the eight bits and a few past them)
    for (int64_t b = 0; b < 0x10000; b++) {
        const uint32_t bits = b < 0x200 ? (uint32_t)b : (uint32_t)b << 16 | (uint32_t)(b & 0xff);
        const bool want = bits != 0 && (bits & ~0x16u) == 0;
        const bool is = game_barrier::kind((int32_t)bits) == game_barrier::Kind::Fragments;
        if (is != want) {
            std::printf("FAIL: game_barrier::kind(%#x) is %s\n", bits, is ? "Fragments" : "Full");
            return 1;
        }
    }
    const char* Fr = flags_on ? "f" : "F";   // (what a fragments-only barrier after draw passes records in this mode)
    char want[256];
    for (int32_t bits : {0x2, 0x4, 0x6, 0x10, 0x12, 0x14, 0x16}) {
        begin();
        game_op(cb, bits);
        pass(cb);
        std::snprintf(want, sizeof want, "F B D E %s B D ", Fr);
        char what[64];
        std::snprintf(what, sizeof what, "fragments-only bits %#x after a pass", bits);
        expect(what, want);
    }
    for (int32_t bits : {0x0, 0x1, 0x8, 0x11, 0x13, 0x20, 0x28, 0x40, 0x52, 0x80, 0x92, 0x100, 0x102, (int32_t)0x80000012}) {
        begin();
        game_op(cb, bits);
        pass(cb);
        char what[64];
        std::snprintf(what, sizeof what, "full-kind bits %#x after a pass", (unsigned)bits);
        expect(what, "F B D E F B D ");
    }
    begin();   // (a dispatch since the last full barrier: what it wrote may be read by any stage)
    end_pass(cb);
    vkCmdDispatch(cb, 1, 1, 1);
    game_op(cb, 0x12);
    pass(cb);
    expect("fragments-only bits after a dispatch", "F B D E C F B D ");
    begin();   // (a copy, the same)
    end_pass(cb);
    vkCmdCopyBuffer(cb, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr);
    game_op(cb, 0x12);
    pass(cb);
    expect("fragments-only bits after a copy", "F B D E X F B D ");
    begin();   // (the last full barrier on another command buffer: an upload command buffer's, on the same thread)
    full_barrier(cb2, "upload");
    game_op(cb, 0x12);
    pass(cb);
    expect("fragments-only bits after another command buffer's full barrier", "F B D F2 E F B D ");
    begin();   // (two in a row: one)
    game_op(cb, 0x12);
    game_op(cb, 0x2);
    pass(cb);
    std::snprintf(want, sizeof want, "F B D E %s B D ", Fr);
    expect("two fragments-only barriers in a row", want);
    begin();   // (a full-kind one right after: full)
    game_op(cb, 0x12);
    game_op(cb, 0x11);
    pass(cb);
    expect("a full-kind barrier after a fragments-only one", flags_on ? "F B D E f F B D " : "F B D E F B D ");
    begin();   // (a dispatch after it: its own full barrier is recorded, vk_draw.cpp dispatch)
    game_op(cb, 0x12);
    full_barrier(cb, "barrier (dispatch)");
    vkCmdDispatch(cb, 1, 1, 1);
    expect("a dispatch after a fragments-only barrier", flags_on ? "F B D E f F C " : "F B D E F C ");
    begin();   // (indirect mesh draws the scan converts there: full before their copies, as after a full-kind barrier)
    game_op(cb, 0x12, 1);
    pass(cb);
    expect("fragments-only bits with indirect mesh draws to convert", "F B D E F X F B D ");
    begin();
    game_op(cb, 0x11, 1);
    pass(cb);
    expect("full-kind bits with indirect mesh draws to convert", "F B D E F X F B D ");
    begin();   // (a direct mesh draw: nothing to convert)
    game_op(cb, 0x12, 2);
    pass(cb);
    std::snprintf(want, sizeof want, "F B D E %s B D ", Fr);
    expect("fragments-only bits with a direct mesh draw", want);
    begin();   // (batching off: RX_VK_MESH_CONV below 2, or no mesh shaders)
    batching = false;
    game_op(cb, 0x12, 1);
    pass(cb);
    std::snprintf(want, sizeof want, "F B D E %s B D ", Fr);
    expect("fragments-only bits with batching off", want);
    // (the A/B: its value 0 for a recording, then back: each recording one way whole)
    ab_side = 1;
    begin();
    game_op(cb, 0x12);
    pass(cb);
    expect("the A/B's side 1 (RX_VK_GAME_BARRIER=0)", "F B D E F B D ");
    ab_side = 0;
    begin();
    game_op(cb, 0x12);
    pass(cb);
    std::snprintf(want, sizeof want, "F B D E %s B D ", Fr);
    expect("the A/B's side 0 after side 1", want);
    ab_side = -1;
    if (failures) return 1;
    std::printf("PASS (%s): the bits' rule; fragments-only barriers after draw passes, after other work and another command "
                "buffer, in a row, before a dispatch and before mesh draws to convert; the A/B both ways\n",
                flags_on ? "RX_VK_GAME_BARRIER on" : "every barrier full");
    return 0;
}
'''


def source():
    vk = ROOT / "gpu/vk"
    texture = (vk / "vk_texture.cpp").read_text(encoding="utf-8")
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    work = (vk / "vk_work.h").read_text(encoding="utf-8")
    if "namespace mkwvk {" not in work or "} // namespace mkwvk" not in work:
        raise SystemExit("FAIL: vk_work.h: its namespace mkwvk block not found")
    note = work[work.index("namespace mkwvk {") + len("namespace mkwvk {"):work.index("} // namespace mkwvk")]
    for want in ("extern thread_local uint64_t work_epoch;", "extern thread_local bool other_work_since_barrier;",
                 "inline void note_work()", "inline void note_other_work()"):
        if want not in note:
            raise SystemExit("FAIL: vk_work.h: not found: " + want)
    note += "thread_local uint64_t work_epoch = 0;\nthread_local bool other_work_since_barrier = true;\n"
    note += ("bool gprof_glue_on() { return false; }\nGprofGlue::GprofGlue(VkCommandBuffer c, const char* l) : cmd(c), label(l) {}\n"
             "GprofGlue::~GprofGlue() {}\n")
    wrappers = []
    for name in ("MKWVK_CMD0_", "MKWVK_CMD0", "MKWVK_GLUE", "vkCmdPipelineBarrier2", "vkCmdBeginRendering", "vkCmdEndRendering",
                 "vkCmdDraw", "vkCmdDispatch", "vkCmdCopyBuffer"):
        lines = [line for line in work.splitlines() if line.startswith("#define " + name + "(")]
        if len(lines) != 1:
            raise SystemExit("FAIL: vk_work.h: wrapper not found once: " + name)
        wrappers.append(lines[0])
    shared = between(texture, "std::atomic<int64_t> st_pass_relaxed{0}", "bool pass_barrier_always_full()")
    cut_texture = "".join(block(texture, m) + "\n" for m in (
        "void full_barrier(VkCommandBuffer cmd, const char* why)", "bool pass_barrier_always_full()",
        "bool full_barrier_needed(VkCommandBuffer cmd)", "void fragment_barrier(VkCommandBuffer cmd)",
        "void pass_start_barrier(VkCommandBuffer cmd)", "bool game_fragment_barrier(VkCommandBuffer cmd)"))
    flag = between(replay, "thread_local bool game_barrier_flags", "void game_barrier_begin_recording() {")
    cut_replay = flag + block(replay, "void game_barrier_begin_recording() {") + "\n" + \
        block(replay, "void mesh_conv_at_barrier(VkCommandBuffer cmd, const uint8_t* next, const uint8_t* end") + "\n"
    case = between(replay, "        case NOP_BARRIER: {", "        // ---- work ----")
    decls = "void full_barrier(VkCommandBuffer cmd, const char* why);\nvoid pass_start_barrier(VkCommandBuffer cmd);\n" \
            "bool game_fragment_barrier(VkCommandBuffer cmd);\n"
    return (PREFIX + note + "\n}\n" + "\n".join(wrappers) + "\n" + SPY + "namespace mkwvk {\n" + decls + "}\n" + STANDINS +
            shared + cut_texture + cut_replay + SUFFIX.replace("{CASE}", case))


# (a broken variant: its name, the text replaced and what replaces it)
BROKEN = [
    ("ORDER_PRIMITIVES taken as fragments-only", "NVN_BARRIER_INVALIDATE_TEXTURE_BIT;\n",
     "NVN_BARRIER_INVALIDATE_TEXTURE_BIT | NVN_BARRIER_ORDER_PRIMITIVES_BIT;\n"),
    ("no bit taken as fragments-only", "return b != 0 && (b & ~kFragmentBits) == 0", "return (b & ~kFragmentBits) == 0"),
    ("other work since the last full barrier not looked at", "pass_barrier_always_full() || other_work_since_barrier ||",
     "pass_barrier_always_full() ||"),
    ("the last full barrier's command buffer not looked at", "|| cmd != last_barrier_cmd ||", "||"),
    ("the pass start after the game's barrier not left out", "if (cmd == last_fragment_cmd && work_epoch == last_fragment_epoch) {",
     "if (false) {"),
    ("a second fragment-stage barrier right after one recorded",
     "if (cmd == last_fragment_cmd && work_epoch == last_fragment_epoch) return true;", ""),
    ("a fragment-stage barrier missing COLOR_ATTACHMENT_OUTPUT",
     "VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;\n    b.dstAccessMask",
     "VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;\n    b.dstAccessMask"),
    ("the scan's draws to convert not making it full", "if (items.empty()) game_fragment_barrier(cmd);",
     "if (true) game_fragment_barrier(cmd);"),
    ("every barrier of the game's full (main before this change)",
     "const bool fragments = game_barrier_flags && game_barrier::kind(bits) == game_barrier::Kind::Fragments;",
     "const bool fragments = false;"),
    ("the A/B's value not taken", "game_barrier_flags = v != 0;", "game_barrier_flags = env != 0;"),
]


def build(cxx, headers, tmp, name, text):
    cpp = Path(tmp) / (name + ".cpp")
    exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
    cpp.write_text(text, encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-missing-field-initializers",
           "-I" + str(headers), "-I" + str(ROOT), "-I" + str(ROOT / "gpu/render"), str(cpp), "-o", str(exe)]
    if os.name == "nt":
        cmd.append("-static")
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    if r.returncode:
        raise SystemExit("FAIL: %s does not compile:\n%s" % (name, r.stderr[-4000:]))
    return exe


def run(exe, env_extra, mode):
    env = {k: v for k, v in os.environ.items() if k not in ("RX_VK_GAME_BARRIER", "RX_VK_PASS_BARRIER")}
    env.update(env_extra)
    return subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=60, env=env)


# (the process's switches, and what its scenarios expect: on, the fragment-stage barriers; off, every barrier full)
MODES = [({}, "on"), ({"RX_VK_GAME_BARRIER": "0"}, "off"), ({"RX_VK_GAME_BARRIER": "off"}, "off"),
         ({"RX_VK_GAME_BARRIER": "1"}, "on"), ({"RX_VK_PASS_BARRIER": "full"}, "off")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--headers", required=True, type=Path)
    args = parser.parse_args()
    text = source()
    with tempfile.TemporaryDirectory(prefix="game-barrier-") as tmp:
        exe = build(args.cxx, args.headers, tmp, "current", text)
        for env, mode in MODES:
            r = run(exe, env, mode)
            if r.returncode:
                raise SystemExit("FAIL with %s:\n%s%s" % (env or "no switch set", r.stdout, r.stderr))
            print("%s: %s" % (" ".join("%s=%s" % kv for kv in env.items()) or "no switch set", r.stdout.strip()))
        header = (ROOT / "gpu/vk/game_barrier.h").read_text(encoding="utf-8")
        for i, (name, old, new) in enumerate(BROKEN):
            if old in header:   # (the header is included, not cut: its broken copy goes in an include folder of its own)
                if header.count(old) != 1:
                    raise SystemExit("FAIL: broken variant %r: its text is not in game_barrier.h once" % name)
                inc = Path(tmp) / ("inc%d" % i)
                inc.mkdir()
                nvn = '#include "../render/nvn_api.h"'
                if header.count(nvn) != 1:
                    raise SystemExit("FAIL: game_barrier.h does not include NVN's header as %s once (update the test)" % nvn)
                (inc / "game_barrier.h").write_text(header.replace(old, new).replace(
                    nvn, '#include "%s"' % (ROOT / "gpu/render/nvn_api.h").as_posix()), encoding="utf-8")
                variant = text.replace('#include "gpu/vk/game_barrier.h"', '#include "%s"' % (inc / "game_barrier.h").as_posix())
            else:
                if text.count(old) != 1:
                    raise SystemExit("FAIL: broken variant %r: its text is not in the cut source once (update the test)" % name)
                variant = text.replace(old, new)
            vexe = build(args.cxx, args.headers, tmp, "broken%d" % i, variant)
            failed = [env for env, mode in MODES if run(vexe, env, mode).returncode != 0]
            if not failed:
                raise SystemExit("FAIL: the broken variant %r passes" % name)
            print("broken variant fails as it should: %s" % name)
    print("PASS: the game's barriers by their NVN bits")


if __name__ == "__main__":
    main()
