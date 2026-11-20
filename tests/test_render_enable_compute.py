"""Render enable gates 3D work only: a compute dispatch runs whatever it says (no game or GPU required, #1514). NVN's render enable
(nvnCommandBufferSetRenderEnable, a conditional render that comes out false) is read by draws and clears. The replay also
skipped NOP_DISPATCH and NOP_DISPATCH_INDIRECT while it was off, so what a dispatch writes was never written, and a later draw
that read it could read stale data. A counter says how many dispatches were recorded with render enable off, which the old rule
would have skipped: log_frame_stats prints it (the "vk: render enable off:" line).

The replay loop's steps run on single ops with render enable on and off: the clear and draw cases (NOP_CLEAR_COLOR through
NOP_DRAW), the two dispatch cases and the work ops' step after the switch are cut from gpu/vk/vk_replay.cpp with tests/srccut.py
and compiled with stubs that count each call (clear_color_target, clear_depth_stencil, draw, dispatch and maybe_split); the op
records and their payloads are the real ones of gpu/render/rx_nvn.h.

python -I -B tests/test_render_enable_compute.py [--cxx g++] [--source gpu/vk/vk_replay.cpp]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


FIXTURE = r"""#define _CRT_SECURE_NO_WARNINGS
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#define _Static_assert static_assert   // (the header is C and clang++'s C++: g++ has the C++ spelling only)
#include "gpu/render/rx_nvn.h"
typedef int VkCommandBuffer;   // (no Vulkan here)
struct NvnState { bool render_enabled = true, raster_discard = false; int64_t samples_passed = 0; };
struct DrawArgs { int32_t prim = 0, first = 0, count = 0, base_instance = 0, instances = 0; };
template <class T> T payload(const uint8_t* a, uint32_t) { T v{}; std::memcpy(&v, a, sizeof v); return v; }

// (what the cut code calls: each call counted, with what it was given)
static int n_clear_color, n_clear_ds, n_draw, n_dispatch, n_dispatch_indirect;
static int32_t last_clear_index = -1, last_dispatch_x = -1, last_dispatch_y = -1, last_dispatch_z = -1;
static uint64_t last_indirect = 0;
[[maybe_unused]] static std::atomic<int64_t> st_dispatch_render_off{0};   // (the source's own, once it has one: gpu/vk/vk_replay.cpp declares it before replay())
static void occ_take(NvnState&, DrawArgs&) {}
static void draw(VkCommandBuffer&, NvnState&, DrawArgs&) { n_draw++; }
static void clear_color_target(VkCommandBuffer&, NvnState&, int32_t index, const float*, uint32_t) { n_clear_color++, last_clear_index = index; }
static void clear_depth_stencil(VkCommandBuffer&, NvnState&, float, bool, uint32_t, uint32_t) { n_clear_ds++; }
static void dispatch(VkCommandBuffer&, NvnState&, uint32_t x, uint32_t y, uint32_t z, uint64_t addr) {
    if (addr) n_dispatch_indirect++, last_indirect = addr;
    else n_dispatch++, last_dispatch_x = (int32_t)x, last_dispatch_y = (int32_t)y, last_dispatch_z = (int32_t)z;
}
static const bool rb_writers = false;
static int n_split;
static void memory_count_work() {}
static void maybe_split(VkCommandBuffer&) { n_split++; }

/* OP_IS_WORK */

// one op of the replay loop: the cut cases, then the step after the switch
static void run_op(VkCommandBuffer& cmd, NvnState& s, uint32_t op) {
    alignas(8) uint8_t rec[64];
    std::memset(rec, 0, sizeof rec);
    nvn_op_hdr hdr{op, 8 + 24};
    std::memcpy(rec, &hdr, sizeof hdr);
    if (op == NOP_DISPATCH) { nvn_p_dispatch d{3, 4, 5, 0}; std::memcpy(rec + 8, &d, sizeof d); }
    if (op == NOP_DISPATCH_INDIRECT) { nvn_p_dispatch_indirect d{0x1234}; std::memcpy(rec + 8, &d, sizeof d); }
    if (op == NOP_CLEAR_COLOR) { nvn_p_clear_color c{2, 15, {0, 0, 0, 1}}; std::memcpy(rec + 8, &c, sizeof c); }
    if (op == NOP_DRAW) { nvn_p_draw d{4, 0, 36, 0, 1}; std::memcpy(rec + 8, &d, sizeof d); }
    const nvn_op_hdr h = hdr;
    const uint8_t* p = rec;
    const uint8_t* a = p + 8;
    const uint32_t avail = h.size - 8;
    switch (h.op) {
/* CASES */
    default: break;
    }
/* WORK */
}

static int fails = 0;
static void check(bool ok, const std::string& what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    fails += !ok;
}
static void reset() {
    n_clear_color = n_clear_ds = n_draw = n_dispatch = n_dispatch_indirect = n_split = 0;
    last_clear_index = last_dispatch_x = last_dispatch_y = last_dispatch_z = -1, last_indirect = 0;
    st_dispatch_render_off = 0;
}
static NvnState state(bool render_enabled, bool raster_discard = false) {
    NvnState s;
    s.render_enabled = render_enabled, s.raster_discard = raster_discard;
    return s;
}
int main() {
    VkCommandBuffer cmd = 0;
    {
        reset();
        NvnState on = state(true);
        run_op(cmd, on, NOP_DISPATCH);
        run_op(cmd, on, NOP_DISPATCH_INDIRECT);
        check(n_dispatch == 1 && last_dispatch_x == 3 && last_dispatch_y == 4 && last_dispatch_z == 5, "render enable on: a direct dispatch is recorded with its group counts");
        check(n_dispatch_indirect == 1 && last_indirect == 0x1234, "render enable on: an indirect dispatch is recorded with its address");
        check(st_dispatch_render_off == 0, "render enable on: nothing is counted as recorded with render enable off");
    }
    {
        reset();
        NvnState off = state(false);
        run_op(cmd, off, NOP_DISPATCH);
        check(n_dispatch == 1 && last_dispatch_x == 3 && last_dispatch_y == 4 && last_dispatch_z == 5, "render enable off: a direct dispatch is still recorded (1 call, the group counts as given)");
        check(st_dispatch_render_off == 1, "render enable off: the direct dispatch is counted as one the old rule left out");
        run_op(cmd, off, NOP_DISPATCH_INDIRECT);
        check(n_dispatch_indirect == 1 && last_indirect == 0x1234, "render enable off: an indirect dispatch is still recorded (1 call, the address as given)");
        check(st_dispatch_render_off == 2, "render enable off: the indirect dispatch is counted too");
        check(n_split == 2, "and each ends its place in the part's work count (maybe_split), as a dispatch with render enable on does");
    }
    {
        reset();
        NvnState off = state(false, true);   // (render enable off and rasterizer discard on: compute is gated by neither)
        run_op(cmd, off, NOP_DISPATCH);
        run_op(cmd, off, NOP_DISPATCH_INDIRECT);
        check(n_dispatch == 1 && n_dispatch_indirect == 1, "render enable off with rasterizer discard on: both dispatches are still recorded");
    }
    {
        reset();
        NvnState off = state(false);
        run_op(cmd, off, NOP_DRAW);
        run_op(cmd, off, NOP_CLEAR_COLOR);
        run_op(cmd, off, NOP_CLEAR_DS);
        check(n_draw == 0, "render enable off: a draw is left out (as the console does)");
        check(n_clear_color == 0 && n_clear_ds == 0, "render enable off: a colour clear and a depth clear are left out (as the console does)");
        check(off.samples_passed == 16, "render enable off: a draw still adds its samples to the report counter (as before)");
        check(st_dispatch_render_off == 0, "and none of them is counted as a dispatch");
    }
    {
        reset();
        NvnState on = state(true);
        run_op(cmd, on, NOP_DRAW);
        run_op(cmd, on, NOP_CLEAR_COLOR);
        run_op(cmd, on, NOP_CLEAR_DS);
        check(n_draw == 1 && n_clear_color == 1 && last_clear_index == 2 && n_clear_ds == 1, "render enable on: a draw, a colour clear (its index as given) and a depth clear are recorded");
        NvnState discard = state(true, true);
        run_op(cmd, discard, NOP_DRAW);
        check(n_draw == 1, "render enable on, rasterizer discard on: a draw is left out (as before)");
    }
    return fails ? 1 : 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--source", default=str(ROOT / "gpu" / "vk" / "vk_replay.cpp"), type=Path,
                   help="vk_replay.cpp to test (main's file shows the failing cases)")
    a = p.parse_args()
    replay = a.source.resolve().read_text(encoding="utf-8")
    cases = (between(replay, "case NOP_CLEAR_COLOR:", "case NOP_DRAW_IDX: {") +
             between(replay, "case NOP_DISPATCH: {", "default: break;"))
    src = (FIXTURE.replace("/* OP_IS_WORK */", block(replay, "bool op_is_work(uint32_t op)"))
           .replace("/* CASES */", cases)
           .replace("/* WORK */", block(replay, "if (op_is_work(h.op)) {")))
    # (the counter is read by the frame statistics: a count nobody prints answers nobody)
    stats = block(replay, "void log_frame_stats() {")
    stats_ok = "st_dispatch_render_off" in stats and "render enable off" in stats
    with tempfile.TemporaryDirectory(prefix="render-enable-compute-") as tmp:
        tmp = Path(tmp)
        c, exe = tmp / "render_enable.cpp", tmp / ("render_enable.exe" if os.name == "nt" else "render_enable")
        c.write_text(src, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                        "-I", str(ROOT), str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    print("%s  log_frame_stats prints how many dispatches were recorded with render enable off" % ("ok  " if stats_ok else "FAIL"))
    if r.returncode != 0 or not stats_ok:
        raise SystemExit("FAIL: render enable gates a dispatch, or the counter is not printed (see the FAIL lines)")
    print("PASS: render enable gates draws and clears only; a dispatch runs whatever it says, and is counted")


if __name__ == "__main__":
    main()
