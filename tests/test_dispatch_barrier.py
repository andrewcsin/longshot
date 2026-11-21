"""How a dispatch after only the game's dispatches waits for them (gpu/vk/vk_draw.cpp dispatch, RX_VK_DISPATCH_BARRIER), and
the full barrier owed after them (gpu/vk/vk_work.h dispatch_order_owed, gpu/vk/vk_texture.cpp). No game, no GPU.

A dispatch that follows other work since the last full barrier on its command buffer gets a full barrier, as before. One that
follows only the game's dispatches since then waits for them in the compute stage (=1), or, by default (=2), not at all when
its bindings and theirs share no memory that one of them writes and neither reaches memory its bindings do not show. The
first command after such dispatches that is not one of them (a pass, a copy, the renderer's own dispatch, an upscaler
library's work) gets the full barrier first, so everything recorded after them waits for them and for what came before them,
as it did when each dispatch had a full barrier before it.

Checked:
 - the sources: every vkCmd* vk_work.h counts pays what is owed first, but the barrier; the dispatches are counted as such;
   every upscaler library that records into the command buffer itself (NGX, ffxDispatch, xessVKExecute) has what is owed
   paid before it; the game's own dispatch in dispatch() does not pay it (it is one of them), both the direct and the
   indirect one; texture_begin_recording forgets what was owed;
 - compiled, the decision as dispatch() has it, the footprint's comparison, full_barrier and the payment as vk_texture.cpp has
   them and vk_work.h's counts and macros, over a driver that records each barrier's kind: =0 a full barrier between two
   dispatches; =1 a compute-stage one, with the owed full barrier before a copy, a pass and another's dispatch; =2 none
   between dispatches with nothing written in common, a compute-stage one where one writes what another binds (buffer
   ranges, the same image, an image's storage against a buffer), where either is unknown, and for an indirect grid; read
   against read is no conflict; the set starts again after a compute-stage barrier; after a full barrier nothing is owed;
   another command buffer, other work or another's dispatch between: a full barrier, as before; the compute-stage barrier
   holds back the compute and indirect stages after every compute stage's writes;
 - and the checks have teeth: broken copies (a macro that pays nothing, a comparison that ignores what is written, the set
   never let go, the owed barrier never set, another's dispatch not noticed) must each fail.

python -I -B tests/test_dispatch_barrier.py --headers <Vulkan-Headers/include> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
CHECK = "::mkwvk::dispatch_order_check(MKWVK_CMD0(__VA_ARGS__)), "
LIB_CALL = re.compile(r"\b(?:NGX_VULKAN_\w+_EXT|NGX_VK_\w+_DLSSG)\s*\(|\bl\s*\.\s*(?:dispatch|execute)\s*\(")
LIB_FILES = ("vk_dlss.cpp", "vk_fsr4.cpp", "vk_xess.cpp")
C_COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)


def code(text):
    """the text with its comments and string literals blanked, newlines kept"""
    return C_COMMENT_OR_STRING.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def macros_of(work):
    return dict(re.findall(r"^#define (vkCmd\w+)\(\.\.\.\) (.*)$", work, re.M))


def source_problems(work, libs, draw, texture):
    bad = []
    macros = macros_of(work)
    counted = {f: m for f, m in macros.items() if "::mkwvk::note_" in m}
    if len(counted) < 20:
        bad.append("vk_work.h: only %d counted vkCmd* macros found" % len(counted))
    for f, m in counted.items():
        if f == "vkCmdPipelineBarrier2":
            if "dispatch_order_check" in m or not m.startswith("(::mkwvk::note_barrier(), "):
                bad.append("vk_work.h: the barrier pays what is owed or is not counted as a barrier: " + m)
        elif not m.startswith("(" + CHECK):
            bad.append("vk_work.h: %s does not pay what is owed after dispatches first: %s" % (f, m))
        elif f.startswith("vkCmdDispatch") != ("::mkwvk::note_dispatch()" in m):
            bad.append("vk_work.h: %s is counted as a dispatch or not, wrongly: %s" % (f, m))
    for name, text in libs.items():
        c = code(text)
        sites = list(LIB_CALL.finditer(c))
        if not sites:
            bad.append("%s: no library recording found: update this check's pattern" % name)
        for m in sites:
            lines = [ln.strip() for ln in c[:m.start()].splitlines()[:-1] if ln.strip()]
            if lines[-2:] != ["::mkwvk::dispatch_order_check(cmd);", "::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);"]:
                bad.append("%s:%d: a library's recording without what is owed paid right before it (dispatch_order_check(cmd); "
                           "then the recorder's boundary)" % (name, c.count("\n", 0, m.start()) + 1))
    disp = block(draw, "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z")
    for call in ("vkCmdDispatchIndirect(cmd, args.buffer, args.offset);", "vkCmdDispatch(cmd, x, y, z);"):
        wrapped = re.compile(r"const VkCommandBuffer owed = dispatch_order_owed;[^\n]*\n\s*if \(ordered_here\) dispatch_order_owed = "
                             r"VK_NULL_HANDLE;\n\s*" + re.escape(call) + r"\n\s*if \(ordered_here\) dispatch_order_owed = owed;")
        if not wrapped.search(disp):
            bad.append("vk_draw.cpp dispatch(): the game's own %s pays what is owed (not held back around it)" % call)
    if "dispatch_order_owed = VK_NULL_HANDLE;" not in block(texture, "void texture_begin_recording(VkCommandBuffer upload, uint64_t value) {"):
        bad.append("vk_texture.cpp: texture_begin_recording does not forget what was owed")
    return bad


FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
namespace mkwvk {
bool env_on(const char*) { return false; }
void logf(const char*, ...) {}
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
struct Texture { uint64_t gpu = 0, guest_size = 0; };
std::string recorded;   // (the barriers in order: F full, C compute stage)
int shape_errors;
}
namespace mkwvk::rec {   // (the recorder's packers: the driver, here a record of the barriers' kinds)
using namespace mkwvk;
void rx_vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* d) {
    if (d->memoryBarrierCount != 1 || d->bufferMemoryBarrierCount || d->imageMemoryBarrierCount) { shape_errors++; return; }
    const VkMemoryBarrier2& b = d->pMemoryBarriers[0];
    const VkAccessFlags2 rw = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    if (!(b.srcAccessMask & VK_ACCESS_2_MEMORY_WRITE_BIT) || (b.dstAccessMask & rw) != rw) {
        std::printf("FAIL: a barrier does not wait for the writes before it, or for reads and writes after it\n"), shape_errors++;
    }
    if (b.srcStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT && b.dstStageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) {
        recorded += 'F';
    } else if (b.srcStageMask == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT &&
               b.dstStageMask == (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT)) {
        recorded += 'C';
    } else {
        std::printf("FAIL: a barrier of an unknown shape: %#llx -> %#llx\n", (unsigned long long)b.srcStageMask,
                    (unsigned long long)b.dstStageMask);
        shape_errors++;
    }
}
void rx_vkCmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*) {}
void rx_vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) {}
void rx_vkCmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) {}
}
namespace mkwvk {
@@WORK@@
}
@@CMD0@@
#define MKWVK_GLUE(name, ...) 0
@@MACROS@@
namespace mkwvk {
thread_local VkCommandBuffer last_barrier_cmd = VK_NULL_HANDLE;
@@TEXTURE_STATE@@
@@FULL_BARRIER@@
@@PAY@@
@@QUERIES@@
thread_local bool work_since_barrier = false;
@@FOOTPRINT@@
@@STATE@@
/// a game's dispatch as dispatch() records it: its footprint, the decision, then the dispatch the owed barrier is held back for
void dispatch_sim(VkCommandBuffer cmd, const DispatchFootprint& fp, bool indirect = false) {
    dispatch_fp = fp;
@@DECISION@@
    const VkCommandBuffer owed = dispatch_order_owed;
    if (ordered_here) dispatch_order_owed = VK_NULL_HANDLE;
    vkCmdDispatch(cmd, 1, 1, 1);
    if (ordered_here) dispatch_order_owed = owed;
    dispatches_fp_own++;
}
VkCommandBuffer handle(uintptr_t n) { return reinterpret_cast<VkCommandBuffer>(n); }
const VkCommandBuffer A = handle(0x10), B = handle(0x20);
Texture t1{0x9000, 0x1000}, t2{0xA000, 0x1000};
DispatchFootprint fp_rw(uint64_t lo, uint64_t hi, bool written) { DispatchFootprint f; f.ranges.push_back({lo, hi, written}); return f; }
DispatchFootprint fp_img(const Texture* t, bool written) { DispatchFootprint f; f.images.push_back({t, t->gpu, t->gpu + t->guest_size, written}); return f; }
DispatchFootprint fp_unknown() { DispatchFootprint f; f.unknown = true; return f; }
int fails;
/// a new stretch on cmd: a full barrier as a recording's start has, then the scenario; what was recorded since against want
void start(VkCommandBuffer cmd, int mode) {
    dispatch_barrier_mode = mode, work_since_barrier = true;
    vkCmdCopyBuffer(cmd, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr);   // (some work, so the start's barrier is recorded)
    full_barrier(cmd, "start");
    recorded.clear();
}
/// a barrier of other code's own (a compute-stage one): no work, but the count moves
void raw_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1, d.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}
void expect(const char* want, const char* what) {
    if (recorded != want) std::printf("FAIL: %s: barriers %s, expected %s\n", what, recorded.c_str(), want), fails++;
}
}
using namespace mkwvk;
int main() {
    const DispatchFootprint w1 = fp_rw(0x1000, 0x2000, true), w2 = fp_rw(0x3000, 0x4000, true);
    const DispatchFootprint r1 = fp_rw(0x1800, 0x1900, false), r1b = fp_rw(0x1000, 0x1100, false);
    start(A, 0), dispatch_sim(A, w1), dispatch_sim(A, w2), expect("F", "=0: a full barrier between two dispatches, as before");
    start(A, 1), dispatch_sim(A, w1), dispatch_sim(A, w2), dispatch_sim(A, w1);
    expect("CC", "=1: the compute stage between dispatches");
    vkCmdCopyBuffer(A, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr), expect("CCF", "=1: the owed full barrier before a copy after them");
    vkCmdCopyBuffer(A, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr), expect("CCF", "=1: owed once");
    start(A, 1), dispatch_sim(A, w1), dispatch_sim(A, w2), vkCmdBeginRendering(A, nullptr);
    expect("CF", "=1: the owed full barrier before a pass after them");
    start(A, 1), dispatch_sim(A, w1), dispatch_sim(A, w2), vkCmdDispatch(A, 1, 1, 1);
    expect("CF", "=1: the owed full barrier before another's dispatch");
    dispatch_sim(A, w1), expect("CFF", "=1: after another's dispatch, the game's next one a full barrier");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(A, w2), expect("", "=2: none between dispatches with nothing in common");
    dispatch_sim(A, r1), expect("C", "=2: the compute stage where one reads what another wrote");
    dispatch_sim(A, r1b), expect("C", "=2: read against read, after the compute-stage barrier: none");
    vkCmdCopyBuffer(A, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr), expect("CF", "=2: the owed full barrier before a copy");
    start(A, 2), dispatch_sim(A, r1), dispatch_sim(A, w1), expect("C", "=2: a write over what another reads");
    start(A, 2), dispatch_sim(A, r1), dispatch_sim(A, r1), expect("", "=2: two reads of one range");
    start(A, 2), dispatch_sim(A, fp_img(&t1, true)), dispatch_sim(A, fp_img(&t1, false)), expect("C", "=2: one image written then sampled");
    start(A, 2), dispatch_sim(A, fp_img(&t1, false)), dispatch_sim(A, fp_img(&t1, true)), expect("C", "=2: one image sampled then written");
    start(A, 2), dispatch_sim(A, fp_img(&t1, false)), dispatch_sim(A, fp_img(&t1, false)), expect("", "=2: one image sampled twice");
    start(A, 2), dispatch_sim(A, fp_img(&t1, true)), dispatch_sim(A, fp_img(&t2, true)), expect("", "=2: two images written");
    start(A, 2), dispatch_sim(A, fp_img(&t1, true)), dispatch_sim(A, fp_rw(0x9800, 0x9900, false));
    expect("C", "=2: an image's storage read through a buffer after it is written");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(A, fp_unknown()), expect("C", "=2: an unknown footprint");
    dispatch_sim(A, w2), expect("CC", "=2: after an unknown one, the next one too");
    dispatch_sim(A, fp_rw(0x5000, 0x6000, true)), expect("CC", "=2: then none again (the set starts after the compute-stage barrier)");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(A, w2, true), expect("C", "=2: an indirect grid always waits");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(A, w2), full_barrier(A, "the game's"), raw_barrier(A);
    vkCmdCopyBuffer(A, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr), expect("FC", "=2: after a full barrier nothing is owed");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(B, w2), expect("F", "=2: on another command buffer, a full barrier");
    start(A, 2), vkCmdCopyBuffer(A, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, nullptr), dispatch_sim(A, w1);
    expect("F", "=2: after other work, a full barrier");
    start(A, 2), dispatch_sim(A, w1), expect("", "=2: right after a full barrier, nothing (left out as before)");
    start(A, 2), dispatch_sim(A, w1), dispatch_sim(A, w2), dispatch_sim(A, w1), vkCmdBeginRendering(A, nullptr);
    expect("CF", "=2: a write after a write of the same range, then the owed barrier before a pass");
    if (shape_errors) std::printf("FAIL: %d barriers of the wrong shape\n", shape_errors), fails++;
    if (!fails) std::printf("ok\n");
    return fails ? 1 : 0;
}
'''


def build_fixture(work, texture, draw):
    w = between(work, "extern thread_local uint64_t work_epoch;", "/// (vk_gprof.cpp, RX_VK_PASS_TIMING=3")
    cmd0 = "\n".join(line for line in work.splitlines() if line.startswith("#define MKWVK_CMD0"))
    macros = macros_of(work)
    used = ("vkCmdPipelineBarrier2", "vkCmdBeginRendering", "vkCmdDispatch", "vkCmdCopyBuffer")
    mac = "\n".join("#define %s(...) %s" % (f, macros[f]) for f in used)
    state = "\n".join(line for line in texture.splitlines()
                      if re.match(r"thread_local (uint64_t work_epoch|bool other_work_since_barrier|bool besides_dispatches|"
                                  r"uint64_t dispatches_recorded|VkCommandBuffer dispatch_order_owed|uint64_t last_barrier_epoch|"
                                  r"uint64_t full_barriers_recorded|uint64_t dispatches_at_full_barrier)\b", line))
    state += "\nstd::atomic<int64_t> st_barriers_made{0}, st_barriers_left_out{0}, st_order_paid{0};"
    full = block(texture, "void full_barrier(VkCommandBuffer cmd, const char* why) {")
    pay = block(texture, "void dispatch_order_pay(VkCommandBuffer cmd) {")
    queries = "\n".join(line for line in texture.splitlines()
                        if re.match(r"(uint64_t full_barrier_serial|bool full_barrier_last_on|bool full_barrier_just_before|"
                                    r"uint64_t dispatches_since_full_barrier)\(", line))
    foot = between(draw, "thread_local int dispatch_barrier_mode = 2;", "thread_local DispatchFootprint dispatch_fp, dispatches_fp;")
    st = between(draw, "thread_local DispatchFootprint dispatch_fp, dispatches_fp;", "} // namespace\nvoid dispatch_barrier_stats")
    decision = between(draw, "    bool ordered_here = false;\n", "    if (!p.stages.empty() && p.stages[0].info.uses_cooperative_matrix) {")
    return (FIXTURE.replace("@@WORK@@", w).replace("@@CMD0@@", cmd0).replace("@@MACROS@@", mac)
            .replace("@@TEXTURE_STATE@@", state).replace("@@FULL_BARRIER@@", full).replace("@@PAY@@", pay)
            .replace("@@QUERIES@@", queries).replace("@@FOOTPRINT@@", foot).replace("@@STATE@@", st)
            .replace("@@DECISION@@", decision))


def compile_run(src, cxx, headers, tmp, name):
    c = os.path.join(tmp, name + ".cpp")
    exe = os.path.join(tmp, name + ".exe")
    open(c, "w", encoding="utf-8").write(src)
    r = subprocess.run([cxx, "-std=c++20", "-O1", "-I", headers, c, "-o", exe], capture_output=True, text=True)
    if r.returncode:
        return None, r.stderr[-3000:]
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--headers", required=True)
    a = ap.parse_args()
    work = (VK / "vk_work.h").read_text(encoding="utf-8")
    texture = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    libs = {n: (VK / n).read_text(encoding="utf-8") for n in LIB_FILES}
    bad = source_problems(work, libs, draw, texture)
    # (the source checks' teeth)
    first = next(f for f in macros_of(work) if f == "vkCmdCopyBuffer")
    unpaid = work.replace("#define %s(...) (%s" % (first, CHECK), "#define %s(...) (" % first, 1)
    if not source_problems(unpaid, libs, draw, texture):
        bad.append("the source check missed a macro that pays nothing")
    nolib = dict(libs)
    nolib["vk_xess.cpp"] = nolib["vk_xess.cpp"].replace("::mkwvk::dispatch_order_check(cmd);", "", 1)
    if not source_problems(work, nolib, draw, texture):
        bad.append("the source check missed a library with nothing paid before it")
    paying = draw.replace("            if (ordered_here) dispatch_order_owed = VK_NULL_HANDLE;\n            vkCmdDispatch(cmd, x, y, z);",
                          "            vkCmdDispatch(cmd, x, y, z);", 1)
    if not source_problems(work, libs, paying, texture):
        bad.append("the source check missed the game's own dispatch paying what is owed")
    with tempfile.TemporaryDirectory() as tmp:
        code, out = compile_run(build_fixture(work, texture, draw), a.cxx, a.headers, tmp, "fixture")
        if code is None:
            print("FAIL: the fixture does not compile:\n" + out)
            return 1
        print(out.rstrip())
        if code:
            bad.append("the fixture")
        # (broken copies: each must fail)
        broken = {
            "a copy that pays nothing": (work.replace("#define vkCmdCopyBuffer(...) (" + CHECK, "#define vkCmdCopyBuffer(...) (", 1),
                                         texture, draw),
            "a comparison that ignores what is written": (work, texture,
                                                          draw.replace("if ((x.written || y.written) && overlap(x.lo, x.hi, y.lo, y.hi)) return 2;",
                                                                       "if (false && overlap(x.lo, x.hi, y.lo, y.hi)) return 2;", 1)),
            "the set never let go": (work, texture, draw.replace(
                "                dispatches_fp.clear();   // (every dispatch before this barrier", "                // (", 1)),
            "nothing owed after them": (work, texture, draw.replace("            dispatch_order_owed = cmd, ordered_here = true;",
                                                                    "            ordered_here = true;", 1)),
            "another's dispatch not noticed": (work, texture, draw.replace(
                " ||\n            dispatches_since_full_barrier() != dispatches_fp_own)", ")", 1)),
            "the full barrier not letting what is owed go": (work, texture.replace(
                "    if (cmd == dispatch_order_owed) dispatch_order_owed = VK_NULL_HANDLE;   // (this barrier is the one owed", "    // (", 1), draw),
        }
        for what, (w, t, d) in broken.items():
            if (w, t, d) == (work, texture, draw):
                bad.append("the broken copy '%s' changed nothing: update this check" % what)
                continue
            code, out = compile_run(build_fixture(w, t, d), a.cxx, a.headers, tmp, "broken")
            if code == 0:
                bad.append("a broken copy passed: " + what)
            elif code is None:
                bad.append("the broken copy '%s' does not compile:\n%s" % (what, out))
    if bad:
        for b in bad:
            print("FAIL: " + b)
        print("FAIL: %d problem(s)" % len(bad))
        return 1
    print("test_dispatch_barrier: ok (sources, the fixture, 3 source and 6 fixture breakages caught)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
