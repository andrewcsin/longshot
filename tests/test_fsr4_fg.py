"""AMD FSR 4 Frame Generation (gpu/vk/vk_fsr4_fg.cpp, gpu/vk/fsr3_math.h, gpu/vk/framegen_rows.h), game-free.

Checks:
- fsr3_math::camera_basis_from_matrices recovers exact world-space camera position, right, up and forward vectors from
  perspective projection + view-projection matrices (OpenGL/Vulkan right-handed camera looking down -Z), and rejects
  singular or degenerate matrices;
- framegen_rows::step_by steps across the offered Frame generation by choices for every combination of DLSS FG and FSR 4 FG
  availability, skipping duplicate FSR 3.1 FG (2) when DLSS FG is not offered;
- vk_fsr4_fg.cpp follows AMD FidelityFX SDK v2.4.0's mandatory standalone 4.0.2 MLFI sequence:
  ffxCreateContextDescFrameGenerationVersion (FFX_FRAMEGENERATION_VERSION), explicit 4.x version selection (never
  falling back silently to 3.1.x), raw vkGetDeviceProcAddr, FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY,
  ffxConfigure -> ffxDispatchDescFrameGenerationPrepareV2 (with camera basis) -> ffxDispatchDescFrameGeneration
  (numGeneratedFrames = 1), B_DIRECT recorder boundaries and note_other_work() around every l.dispatch();
- third_party/fidelityfx/framegeneration/include/ffx_framegeneration.h compiles cleanly under C++20.

    python -I -B tests/test_fsr4_fg.py [--cxx g++]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
FFX = ROOT / "third_party" / "fidelityfx"

FIXTURE = r"""
#include <cmath>
#include <cstdio>
#include <cstring>

#include "fsr3_math.h"
#include "framegen_rows.h"
#include "framegeneration/include/ffx_framegeneration.h"

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { ++fails; std::fprintf(stderr, "FAIL %d: %s (%s)\n", __LINE__, msg, #c); } } while (0)

static bool near3(const float a[3], const float b[3], float eps = 1e-4f) {
    return std::fabs(a[0] - b[0]) <= eps && std::fabs(a[1] - b[1]) <= eps && std::fabs(a[2] - b[2]) <= eps;
}

static void mul4(const float a[16], const float b[16], float out[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = s;
        }
}

int main() {
    // 1. Camera basis recovery from projection + view-projection (row-major, clip = M * pos, camera looking down -Z)
    {
        // Camera at (10, 5, -3), rotated 90 deg yaw around +Y: right=(0,0,-1), up=(0,1,0), forward=(1,0,0), back=(-1,0,0)
        const float pos[3] = {10.0f, 5.0f, -3.0f};
        const float right[3] = {0.0f, 0.0f, -1.0f};
        const float up[3] = {0.0f, 1.0f, 0.0f};
        const float fwd[3] = {1.0f, 0.0f, 0.0f};
        const float back[3] = {-fwd[0], -fwd[1], -fwd[2]};
        // view = [right^T, -dot(right, pos); up^T, -dot(up, pos); back^T, -dot(back, pos); 0,0,0,1]
        auto dot3 = [](const float x[3], const float y[3]) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
        const float view[16] = {
            right[0], right[1], right[2], -dot3(right, pos),
            up[0],    up[1],    up[2],    -dot3(up, pos),
            back[0],  back[1],  back[2],  -dot3(back, pos),
            0.0f,     0.0f,     0.0f,     1.0f,
        };
        const float n = 0.1f, f = 1000.0f;
        const float p[16] = {
            1.2f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.8f, 0.0f, 0.0f,
            0.0f, 0.0f, -(f + n) / (f - n), -2.0f * f * n / (f - n),
            0.0f, 0.0f, -1.0f, 0.0f,
        };
        float vp[16];
        mul4(p, view, vp);
        mkwvk::fsr3_math::CameraBasis b;
        CHECK(mkwvk::fsr3_math::camera_basis_from_matrices(p, vp, b), "valid matrices recover camera basis");
        CHECK(near3(b.position, pos), "recovered camera position");
        CHECK(near3(b.right, right), "recovered camera right");
        CHECK(near3(b.up, up), "recovered camera up");
        CHECK(near3(b.forward, fwd), "recovered camera forward");

        // Singular projection must be rejected cleanly
        const float zero[16]{};
        CHECK(!mkwvk::fsr3_math::camera_basis_from_matrices(zero, vp, b), "singular projection rejected");
    }

    // 2. framegen_rows::step_by for all four (dlss_offered, fsr4_offered) combinations
    {
        using mkwvk::framegen_rows::step_by;
        // Neither DLSS nor FSR 4: 0 <-> 1
        CHECK(step_by(0, +1, false, false) == 1 && step_by(1, +1, false, false) == 0, "no DLSS/FSR4 forward");
        CHECK(step_by(0, -1, false, false) == 1 && step_by(2, +1, false, false) == 1, "no DLSS/FSR4 backward/norm");
        // DLSS only: 0 -> 1 -> 2 -> 0
        CHECK(step_by(0, +1, true, false) == 1 && step_by(1, +1, true, false) == 2 && step_by(2, +1, true, false) == 0,
              "DLSS only forward");
        CHECK(step_by(0, -1, true, false) == 2, "DLSS only backward wrap");
        // FSR 4 only (no DLSS): 0 (FSR 4 FG) -> 1 (Built-in) -> 2 (FSR 3.1) -> 0 (mirrors DLSS-only on NVIDIA)
        CHECK(step_by(0, +1, false, true) == 1 && step_by(1, +1, false, true) == 2 && step_by(2, +1, false, true) == 0,
              "FSR 4 only forward");
        CHECK(step_by(0, -1, false, true) == 2 && step_by(3, +1, false, true) == 1, "FSR 4 only backward/norm");
        // Both DLSS and FSR 4: 0 -> 1 -> 2 -> 3 -> 0
        CHECK(step_by(0, +1, true, true) == 1 && step_by(1, +1, true, true) == 2 &&
              step_by(2, +1, true, true) == 3 && step_by(3, +1, true, true) == 0, "both forward");
        CHECK(step_by(0, -1, true, true) == 3, "both backward wrap");
    }

    // 3. FFX SDK 2.4.0 frame generation header constants
    CHECK(FFX_FRAMEGENERATION_VERSION_MAJOR == 4 && FFX_FRAMEGENERATION_VERSION_MINOR == 0 &&
          FFX_FRAMEGENERATION_VERSION_PATCH == 2, "FFX SDK 2.4.0 FG version 4.0.2");

    if (fails) return 1;
    std::puts("PASS: FSR 4 Frame Generation math, menu stepping and FFX API headers");
    return 0;
}
"""


def check_sources():
    src = (VK / "vk_fsr4_fg.cpp").read_text(encoding="utf-8")
    required = [
        "FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION",
        "FFX_FRAMEGENERATION_VERSION",
        "FFX_API_DESC_TYPE_OVERRIDE_VERSION",
        "FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY",
        "FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION",
        "FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2",
        "FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION",
        "FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED",
        "v[0] == 4",
        "vkGetDeviceProcAddr",
        "::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);",
        "note_other_work();",
        '"RX_VK_FSR4_FG"',
    ]
    for token in required:
        if token not in src:
            raise SystemExit("FAIL: vk_fsr4_fg.cpp missing required token: " + token)
    if "tune::device_proc" in src:
        raise SystemExit("FAIL: vk_fsr4_fg.cpp must not pass upscaler tune::device_proc to FG context")
    # Ensure vk_work.h is the last include
    if src.rfind('#include "vk_work.h"') != src.rfind("#include"):
        raise SystemExit("FAIL: vk_fsr4_fg.cpp: vk_work.h must be the last #include")
    # Ensure mandatory order: configure -> prepare_v2 -> dispatch_fg inside fsr4_fg_frames
    fn = src[src.index("int fsr4_fg_frames("):]
    i_cfg = fn.index("FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION")
    i_prep = fn.index("FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2")
    i_disp = fn.index("FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;")
    if not (i_cfg < i_prep < i_disp):
        raise SystemExit("FAIL: vk_fsr4_fg.cpp: wrong call order (must be Configure -> PrepareV2 -> FrameGeneration)")
    # Verify Auto mode FSR 4 FG label is present in graphics mod.toml and menu does not auto-select FSR 4 FG or Anti-Lag 2
    menu_fg = (VK / "settings" / "framegen.cpp").read_text(encoding="utf-8")
    mod_toml = (ROOT / "game" / "mods" / "graphics" / "mod.toml").read_text(encoding="utf-8")
    if '"Auto (FSR 4 FG)"' not in mod_toml:
        raise SystemExit('FAIL: game/mods/graphics/mod.toml missing "Auto (FSR 4 FG)"')
    for forbidden in ("opts.framegen_by = 3", "opts.antilag = 1"):
        if forbidden in menu_fg:
            raise SystemExit("FAIL: gpu/vk/menu/framegen.cpp must not auto-select FSR 4 FG or Anti-Lag 2: " + forbidden)
    # Verify 10-bit PQ Native HDR format propagation in vk_fsr4_fg.cpp and vk_framegen.cpp
    if "ffxApiGetSurfaceFormatVK(color_format)" not in src or "s.context->format != color_format" not in src:
        raise SystemExit("FAIL: vk_fsr4_fg.cpp must pass dynamic color_format (10-bit PQ / 8-bit SDR) to FFX context")
    fg_src = (VK / "vk_framegen.cpp").read_text(encoding="utf-8")
    for token in ("FG_COPY_PQ_COMP_SPV", "FG_SYNTH_PQ_COMP_SPV", "FG_HUD_FSR4_PQ_COMP_SPV",
                  "VK_FORMAT_A2B10G10R10_UNORM_PACK32"):
        if token not in fg_src:
            raise SystemExit("FAIL: vk_framegen.cpp missing 10-bit PQ FSR 4 FG token: " + token)
    # Verify vk_replay.cpp idles FSR 4 FG only at Off (framegen_now() < 1), not Auto (swapchain_framegen() is 0 for Auto too)
    replay_src = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if "if (framegen_now() < 1) fsr4_fg_idle();" not in replay_src or "swapchain_framegen() < 1" in replay_src:
        raise SystemExit("FAIL: vk_replay.cpp must use framegen_now() < 1 (not swapchain_framegen() < 1) for fsr4_fg_idle()")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_sources()
    with tempfile.TemporaryDirectory(prefix="fsr4-fg-") as tmp:
        cpp = Path(tmp) / "test.cpp"
        exe = Path(tmp) / ("test.exe" if os.name == "nt" else "test")
        cpp.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(VK), "-isystem", str(FFX), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
