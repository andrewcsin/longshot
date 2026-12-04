"""The window pass (gpu/vk/shaders/fg_scale.comp); the Sharpness row it once had is tests/test_sharpen.py's.
With glslangValidator the shader compiles, as it is and with FG_SCALE_PQ (its destination RGB10A2, for the game's own HDR10
picture: Native HDR), whose destination and dither this checks too (gen-shaders makes both headers at every
build: nothing compiled is checked in). And the scaling filters, the shader's own kernel() compiled as C++
over its tap range: shrinking (the picture larger than the window), each stretched by the shrink, so detail finer than the
window can show stays out (it aliased, worse than the plain linear copy, at the picture's own spacing); at stretch 1 the
4 x 4 Catmull-Rom and Lanczos taps as before. At the window's own size (stretch 1, one picture pixel a window pixel) both
give back every 8-bit pixel of any picture as it was, the plain copy, also with uv 3 of its steps off (a GPU's division)
and the store rounding to the nearest code. vk_framegen.cpp framegen_scale reads the picture's own pixel there instead
(fg_scale.comp's mode 3: one texelFetch), the value the filter comes to: the same stored code for 8-bit pictures, and
where the filter's own error crossed a rounding point (an sRGB view's decoded values, 10 bits), the pixel's own code.

python -I -B tests/test_fg_scale_sharpen.py [--cxx g++] [--glslang glslangValidator]
"""
import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "gpu" / "vk" / "shaders"


# (the headers made from fg_scale.comp: file, variable, glslang's defines)
HEADERS = (("fg_scale_comp_spv.h", "FG_SCALE_COMP_SPV", []),
           ("fg_scale_pq_comp_spv.h", "FG_SCALE_PQ_COMP_SPV", ["-DFG_SCALE_PQ"]))


def compile_header(glslang, comp, out, var="FG_SCALE_COMP_SPV", defines=()):
    r = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", *defines, "--vn", var, "-o", str(out), str(comp)],
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("fg_scale.comp does not compile (%s):\n" % (" ".join(defines) or "as it is") + r.stdout + r.stderr)
    return out.read_bytes()


# (just enough of GLSL's vec3 for the shaders' functions; test_sharpen.py takes it too)
SHIM = r'''
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
struct vec3 {
    float r, g, b;
    vec3() : r(0), g(0), b(0) {}
    explicit vec3(float v) : r(v), g(v), b(v) {}
    vec3(float x, float y, float z) : r(x), g(y), b(z) {}
};
static vec3 map2(vec3 a, vec3 b, float (*f)(float, float)) { return {f(a.r, b.r), f(a.g, b.g), f(a.b, b.b)}; }
static float fadd(float a, float b) { return a + b; }
static float fsub(float a, float b) { return a - b; }
static float fmul(float a, float b) { return a * b; }
static float fdiv(float a, float b) { return a / b; }
static float fmin_(float a, float b) { return std::min(a, b); }
static float fmax_(float a, float b) { return std::max(a, b); }
static vec3 operator+(vec3 a, vec3 b) { return map2(a, b, fadd); }
static vec3 operator-(vec3 a, vec3 b) { return map2(a, b, fsub); }
static vec3 operator*(vec3 a, vec3 b) { return map2(a, b, fmul); }
static vec3 operator/(vec3 a, vec3 b) { return map2(a, b, fdiv); }
static vec3 operator+(float a, vec3 b) { return vec3(a) + b; }
static vec3 operator-(float a, vec3 b) { return vec3(a) - b; }
static vec3 operator*(float a, vec3 b) { return vec3(a) * b; }
static vec3 operator/(vec3 a, float b) { return a / vec3(b); }
static vec3 min(vec3 a, vec3 b) { return map2(a, b, fmin_); }
static vec3 max(vec3 a, vec3 b) { return map2(a, b, fmax_); }
static float min(float a, float b) { return std::min(a, b); }
static float max(float a, float b) { return std::max(a, b); }
static float clamp(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
static vec3 clamp(vec3 v, vec3 lo, vec3 hi) { return min(max(v, lo), hi); }
'''

# (the scaling filters: the shader's kernel() and reach() over its tap range, one axis; a sine finer than the window can show
# should come out nearly flat, its swing what aliases into the window)
FILTER = r'''
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
static float shrink_alias(int S, int D) {
    const float r = (float)S / (float)D, s = std::clamp(r, 1.0f, kMaxStretch), nyq = 0.5f / r;
    std::vector<float> sig(S);
    float total = 0.0f;
    for (int k = 0; k < 24; k++) {
        const float f = nyq * 1.3f + (0.5f - nyq * 1.3f) * (float)k / 23.0f;
        for (int i = 0; i < S; i++) sig[i] = std::sin(6.2831853f * f * (float)i + 0.3f);
        float lo = 1e9f, hi = -1e9f;
        for (int g = D / 8; g < D - D / 8; g++) {   // (away from the clamped edges)
            const float p = ((float)g + 0.5f) * r - 0.5f;
            const int a = (int)std::floor(p - reach() * s) + 1, b = (int)std::floor(p + reach() * s);
            float sum = 0.0f, w = 0.0f;
            for (int x = a; x <= b; x++) {
                const float kw = kernel(((float)x - p) / s);
                sum += kw * sig[std::clamp(x, 0, S - 1)];
                w += kw;
            }
            lo = std::min(lo, sum / w), hi = std::max(hi, sum / w);
        }
        total += (hi - lo) / 2.0f;
    }
    return total / 24.0f;
}
// (the window at the picture's own size: one axis of filtered() as the shader computes it, uv from the pixel's middle,
// p = uv * size - 0.5, the taps of floor(p -+ reach) at stretch 1, uv moved up to `ulps` of its own steps either way (a
// GPU's division: Vulkan allows 2.5). Over every pixel of the axis: the most of sum |w| / sum w, and the least of the
// tap nearest p's |w| / sum w. The filter's two axes multiply, so a pixel of any picture moves by at most
// a_x a_y - k_x k_y of the full scale (its neighbours all the way off it, either way))
struct Spread { float a = 0.0f, k = 1e9f; };
static Spread spread(int D, int ulps) {
    Spread out;
    for (int g = 0; g < D; g++)
        for (int u = -ulps; u <= ulps; u++) {
            float uv = ((float)g + 0.5f) / (float)D;
            for (int i = 0; i < (u < 0 ? -u : u); i++) uv = std::nextafter(uv, u < 0 ? 0.0f : 2.0f);
            const float p = uv * (float)D - 0.5f, s = 1.0f;
            const int a = (int)std::floor(p - reach() * s) + 1, b = (int)std::floor(p + reach() * s);
            float sum = 0.0f, mag = 0.0f, mid = 0.0f;
            for (int x = a; x <= b; x++) {
                const float kw = kernel(((float)x - p) / s);
                sum += kw, mag += std::abs(kw);
                if (std::abs((float)x - p) < 0.5f) mid = std::abs(kw);
            }
            out.a = std::max(out.a, mag / sum), out.k = std::min(out.k, mid / sum);
        }
    return out;
}
int main() {
    // (the window at the picture's own size: Catmull-Rom and Lanczos weigh 1 at the pixel itself and 0 at every other
    // pixel, so the pass's 16 taps gave each pixel back as it was, within their arithmetic. With uv up to 3 steps off, over
    // both axes, the worst picture moves a pixel by less than half an 8-bit step up to 4K: where the store rounds to the
    // nearest code (AMD's, NVIDIA's and Intel's GPUs), every 8-bit pixel comes out as it went in. Past 4K, up to the
    // largest output sizes the host accepts (hos_output_size_valid: 7680 x 2160's pixels, 5:4 to 48:9), by less than one
    // step. (Vulkan lets a store take either of the two nearest codes: there the filter itself could leave a pixel one
    // step off; values off the 8-bit codes (an sRGB view's, decoded; 10 bits) can cross a rounding point under the
    // filter's error; and past 4K so can 8-bit ones. The exact read, mode 3, by none: the pixel's own code)
    const int sizes1[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
    const int largest[][2] = {{5120, 2880}, {7680, 2160}, {9400, 1763}, {4553, 3642}};
    float past4k = 0.0f;
    for (int mode : {1, 2}) {
        pc.mode = mode;
        for (const auto& z : sizes1) {
            const Spread x = spread(z[0], 3), y = spread(z[1], 3), x0 = spread(z[0], 0), y0 = spread(z[1], 0);
            const float moved = x.a * y.a - x.k * y.k, exact = x0.a * y0.a - x0.k * y0.k;
            if (!(moved * 255.0f < 0.5f) || !(exact * 1023.0f < 0.5f))
                std::fprintf(stderr, "mode %d at %dx%d: %.3f 8-bit steps (uv 3 steps off), %.3f 10-bit steps (exact uv)\n", mode, z[0],
                             z[1], moved * 255.0f, exact * 1023.0f);
            CHECK(moved * 255.0f < 0.5f && exact * 1023.0f < 0.5f);
        }
        for (const auto& z : largest) {
            const Spread x = spread(z[0], 3), y = spread(z[1], 3);
            const float moved = x.a * y.a - x.k * y.k;
            past4k = std::max(past4k, moved * 255.0f);
            CHECK(moved * 255.0f < 1.0f);
        }
    }
    std::printf("PASS: at the window's own size Catmull-Rom and Lanczos give every 8-bit pixel back as it was to 4K, and come "
                "within %.3f of a step of it past 4K\n", past4k);
    // (4K, 5K and 1440p pictures in 1440p and 1080p windows: 1.33 to 2.67 picture pixels a window pixel. At the picture's own
    // spacing these were 0.27 to 0.89 of the sine's swing; stretched, 0.02 to 0.27)
    const int sizes[][2] = {{3840, 2560}, {5120, 2560}, {2560, 1920}, {3840, 1920}, {5120, 1920}};
    for (int mode : {0, 1, 2}) {
        pc.mode = mode;
        for (const auto& z : sizes) {
            const float a = shrink_alias(z[0], z[1]);
            if (!(a < 0.3f)) std::fprintf(stderr, "mode %d, %d to %d: %.3f of the swing aliases\n", mode, z[0], z[1], a);
            CHECK(a < 0.3f);
        }
    }
    std::printf("PASS: shrinking, each filter is stretched and keeps detail finer than the window from aliasing\n");
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--glslang", default="glslangValidator")
    a = p.parse_args()
    comp = SHADERS / "fg_scale.comp"
    text = comp.read_text(encoding="utf-8")
    # (FG_SCALE_PQ: the destination RGB10A2, the dither less than one of its steps; else RGBA8 and 8 bits)
    pq = re.search(r"#ifdef FG_SCALE_PQ\n(.*?)#else\n(.*?)#endif", text, re.S)
    if not pq or "layout(binding = 1, rgb10_a2) uniform writeonly image2D dst;" not in pq.group(1) or \
            "const float kSteps = 1023.0;" not in pq.group(1) or \
            "layout(binding = 1, rgba8) uniform writeonly image2D dst;" not in pq.group(2) or \
            "const float kSteps = 255.0;" not in pq.group(2) or "/ kSteps; }" not in text:
        raise SystemExit("fg_scale.comp: FG_SCALE_PQ does not make the destination RGB10A2 (and its dither 10-bit steps)")
    with tempfile.TemporaryDirectory(prefix="fg-sharpen-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        # (the source checks read the code without its comments, as the compiler does: a line commented out is not there.
        # A directive may follow a comment on its line)
        code = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
        code = re.sub(r"//[^\n]*", "", code)
        filtered = block(code, "vec3 filtered(")
        if "\n    const vec2 size = vec2(pc.crop_w, pc.crop_h);\n    const vec2 s = clamp(size / vec2(imageSize(dst)), vec2(1.0), vec2(kMaxStretch));\n" not in filtered:
            raise SystemExit("filtered() does not stretch its filter by the picture's pixels per window pixel")
        # (and what vk_framegen.cpp takes instead at the window's own size: mode 3, the window pixel's own picture pixel,
        # read exactly with an integer address, not sampled; in place of the filter only, the sides after it as before)
        main_ = block(code, "void main(")
        # (every window pixel, each once: mode 3's g and the filter's uv, as spread() takes them)
        if not main_.startswith("void main() {\n    const ivec2 g = ivec2(gl_GlobalInvocationID.xy);\n    const ivec2 d = imageSize(dst);\n"
                                "    if (any(greaterThanEqual(g, d))) return;\n    const vec2 uv = (vec2(g) + 0.5) / vec2(d);\n"):
            raise SystemExit("fg_scale.comp main(): not every window pixel once, at its middle: update this test")
        # (and each of them stored: main()'s only ways out are the window's edge, side 3's 1/8 picture and the menu's sides)
        if main_.count("return") != 3 or "discard" in main_:
            raise SystemExit("fg_scale.comp main(): a way out other than the window's edge, side 3's and the menu's sides: "
                             "check that mode 3 still stores every window pixel")
        # (main()'s last lines, the code alone, blank lines left out: nothing between mode 3's read and its store)
        tail = [line.rstrip() for line in main_.splitlines() if line.strip()][-5:]
        if tail != ["    const ivec2 own = ivec2(pc.crop_x, pc.crop_y);",
                    "    vec3 c = pc.mode == 3 ? texelFetch(src, clamp(own + g, own, own + ivec2(pc.crop_w, pc.crop_h) - 1), 0).rgb : filtered(uv);",
                    "    if (outside > 0.0) c = mix(c, pc.side == 2 ? vec3(0.0) : side_fill(uv) + dither(g), outside);",
                    "    imageStore(dst, g, vec4(c, 1.0));", "}"]:
            raise SystemExit("fg_scale.comp: mode 3 is not the window pixel's own picture pixel, read exactly, kept in the crop "
                             "and stored")
        # (one main() for both builds, the SDR one and FG_SCALE_PQ's: the shader's only conditional is dst's format, above it)
        directives = [m.group(0).strip() for m in re.finditer(r"#[^\n]*", code)]
        if directives != ["#version 450", "#ifdef FG_SCALE_PQ", "#else", "#endif"] or \
                code.index("#endif") > code.index("void main(") or code.index("#endif") > code.index("vec3 filtered("):
            raise SystemExit("fg_scale.comp: a conditional other than dst's format (%s): check that FG_SCALE_PQ's build "
                             "reads and stores mode 3's pixel as the SDR one does" % directives)
        # (what spread() computes as the shader does: the pixel's uv, its position in the picture, the taps' range)
        for line in ("const vec2 uv = (vec2(g) + 0.5) / vec2(d);",):
            if line not in block(text, "void main("):
                raise SystemExit("fg_scale.comp main(): no `%s`: update spread() in this test" % line)
        for line in ("const vec2 p = uv * size - 0.5;", "const ivec2 lo = ivec2(floor(p - reach() * s)) + 1, hi = ivec2(floor(p + reach() * s));",
                     "return sum / weight;"):
            if line not in filtered:
                raise SystemExit("fg_scale.comp filtered(): no `%s`: update spread() in this test" % line)
        filt = "\n".join(re.search(r"const float %s = [^;]*;" % n, text).group(0).replace("const", "static const")
                         for n in ("PI", "kMaxStretch"))
        filt += "".join("\nstatic " + block(text, f) for f in ("float lanczos2(", "float catmull(", "float tent(",
                                                             "float kernel(", "float reach("))
        cpp.write_text(SHIM + "using std::abs;\nusing std::sin;\nstatic struct { int mode; } pc;\n" + filt + FILTER,
                       encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        glslang = shutil.which(a.glslang)
        if not glslang:
            print("PASS (no %s: the shader's compile not checked)" % a.glslang)
            return
        for name, var, defines in HEADERS:
            compile_header(glslang, comp, Path(tmp) / name, var, defines)
        print("PASS: fg_scale.comp compiles, as it is and with FG_SCALE_PQ")


if __name__ == "__main__":
    main()
