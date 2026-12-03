"""The Sharpness row (gpu/vk/shaders/sharpen.comp, gpu/vk/vk_sharpen.cpp): AMD's RCAS over the 3D scene, before the HUD.
The shader's own rcas() and depth_share(), compiled as C++: the picture unchanged at 0, never outside 0..1 (so never past the
display's peak, in HDR too), and unlike the window pass it replaces, it changes a thin line and a texture's detail (that one
held every pixel to its neighbours' lightest and darkest, so those came out as they went in). The sky gets none, what is far
and an outline against something far less. And the wiring: the dispatch path sharpens the upscaled picture before the mods'
effects and frame generation's HUD-less copy, and the window pass, which has the HUD in it, no longer does.

python -I -B tests/test_sharpen.py [--cxx g++] [--glslang glslangValidator]
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from test_fg_scale_sharpen import SHIM   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

MORE = r'''
static float dot(vec3 a, vec3 b) { return a.r * b.r + a.g * b.g + a.b * b.b; }
using std::abs;
static float mix(float a, float b, float t) { return a + (b - a) * t; }
static float smoothstep(float a, float b, float v) { const float t = clamp((v - a) / (b - a), 0.0f, 1.0f); return t * t * (3 - 2 * t); }
'''

FIXTURE = r'''
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
static unsigned seed = 12345;
static float rnd() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.0f; }
static vec3 rnd3() { return {rnd(), rnd(), rnd()}; }
static float ch(vec3 v, int i) { return i == 0 ? v.r : i == 1 ? v.g : v.b; }
int main() {
    for (int i = 0; i < 200000; i++) {
        const vec3 c = rnd3(), n = rnd3(), s = rnd3(), w = rnd3(), e = rnd3();
        for (float a : {0.0f, 0.1f, 0.5f, 1.0f}) {
            const vec3 o = rcas(c, n, s, w, e, a);
            for (int k = 0; k < 3; k++) {
                CHECK(std::isfinite(ch(o, k)) && ch(o, k) >= 0.0f && ch(o, k) <= 1.0f + 1e-4f);   // (never past the peak)
                if (a == 0.0f) CHECK(ch(o, k) == ch(c, k));
            }
        }
    }
    for (float v : {0.0f, 0.25f, 0.5f, 1.0f}) {   // flat light stays
        const vec3 f(v), o = rcas(f, f, f, f, f, 1.0f);
        CHECK(std::fabs(o.r - v) < 1e-4f);
    }
    // a thin line lighter and one darker than its sides: more so, and more with the setting
    float light = 0.65f, dark = 0.40f;
    for (float a : {0.25f, 0.5f, 1.0f}) {
        const float l = rcas(vec3(0.65f), vec3(0.65f), vec3(0.65f), vec3(0.40f), vec3(0.40f), a).r;
        const float d = rcas(vec3(0.40f), vec3(0.40f), vec3(0.40f), vec3(0.65f), vec3(0.65f), a).r;
        CHECK(l > light && d < dark);
        light = l, dark = d;
    }
    CHECK(light > 0.70f && dark < 0.35f);
    // one lone pixel is taken for noise: less than AMD's lobe without the limiter gives it
    CHECK(rcas(vec3(0.60f), vec3(0.5f), vec3(0.5f), vec3(0.5f), vec3(0.5f), 1.0f).r < 0.75f);
    // by depth: the sky none, close by all of it, far less, an outline against the sky or far ground less, and never below 0
    CHECK(depth_share(1e30f, 1e30f, 1e30f) == 0.0f);
    CHECK(depth_share(5.0f, 4.9f, 5.1f) == 1.0f);
    CHECK(std::fabs(depth_share(500.0f, 495.0f, 505.0f) - kFarShare) < 1e-5f);
    CHECK(depth_share(5.0f, 5.0f, 1e30f) == kOutlineShare && depth_share(5.0f, 5.0f, 60.0f) == kOutlineShare);
    float last = 2.0f;
    for (float v = 1.0f; v < 400.0f; v += 1.0f) {   // (no step: it fades)
        const float d = depth_share(v, v, v);
        CHECK(d <= last + 1e-6f && d >= kFarShare - 1e-6f && (last > 1.5f || last - d < 0.02f));
        last = d;
    }
    std::printf("PASS: rcas() stays inside 0..1, sharpens thin lines, and takes less by the depth\n");
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--glslang", default="glslangValidator")
    a = p.parse_args()
    comp = VK / "shaders" / "sharpen.comp"
    text = comp.read_text(encoding="utf-8")
    consts = "".join("static " + m + "\n" for m in re.findall(r"^const float [^;]*;", text, re.M))
    fns = "".join("static " + block(text, f) + "\n" for f in ("vec3 rcas(", "float depth_share("))
    with tempfile.TemporaryDirectory(prefix="sharpen-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        # (GLSL's names near and far are macros in some Windows headers; none is included here)
        cpp.write_text(SHIM + MORE + consts + fns + FIXTURE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-function",
                        "-Wno-unused-const-variable", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        glslang = shutil.which(a.glslang)
        for d in ([], ["-DSHARPEN_RGBA16F"]) if glslang else ():
            r = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", *d, "-o", str(Path(tmp) / "s.spv"), str(comp)],
                               capture_output=True, text=True)
            if r.returncode:
                raise SystemExit("sharpen.comp does not compile: " + r.stdout + r.stderr)

    fin = block((VK / "vk_draw.cpp").read_text(encoding="utf-8"), "static void finish_upscale_picture(")
    at = [fin.find(x) for x in ("world_layer_run(", "sharpen_run(", "fx_run(", "reshade::record(", "framegen_hud_before(")]
    if -1 in at or at != sorted(at):
        raise SystemExit("finish_upscale_picture does not sharpen after the world layer and before the effects, ReShade and the HUD copy")
    if "!sharpen_on()" not in block((VK / "vk_draw.cpp").read_text(encoding="utf-8"), "static Texture* upscale_picture("):
        raise SystemExit("upscale_picture finds no picture for the Sharpness row alone")
    if "sharpness" in block((VK / "vk_framegen.cpp").read_text(encoding="utf-8"), "VkImage framegen_scale("):
        raise SystemExit("the window pass reads the Sharpness row: the HUD would be sharpened, and the scene twice")
    print("PASS: the 3D scene is sharpened before the HUD, and only there")


if __name__ == "__main__":
    main()
