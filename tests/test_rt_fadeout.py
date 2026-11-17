"""The per-program fade reader (gpu/vk/rt_fade_spirv.h, rt_fade_rule.h, vk_rt_fadeout.cpp; the hooks in vk_rt_scene.cpp, the live word fadeout=; docs/ray-tracing.md "Cut-outs that fade out"): fragment stages of
our own, shaped like the game's cut-out programs, are compiled with glslang and read by the decoder, which says which words and inputs the discard reads and how much of a model it discards at a place; the rule
for the rays and its hysteresis run as C++ (tests/test_rt_fadeout.cpp). No game file, GPU or Vulkan: the fixtures are text here.

python -I -B tests/test_rt_fadeout.py [--cxx g++] [--glslang glslangValidator]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--glslang", "{glslang}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

HEAD = """#version 450
layout(binding = 0) uniform sampler2D tex;
layout(binding = 1) uniform sampler2D noise;
layout(std140, binding = 5) uniform C5 { float w[16384]; } c5;
layout(std140, binding = 4) uniform C4 { float w[256]; } c4;
layout(location = 2) in vec4 in_attr2;
layout(location = 5) in vec2 in_attr5;
layout(location = 7) in vec4 in_attr7;
layout(location = 0) out vec4 color;
void main() {
"""
TAIL = "    color = vec4(texture(tex, in_attr5).rgb, 1.0);\n}\n"
ALPHA = "texture(tex, in_attr5).a < c5.w[108]"

# (the shape of the game's families: `alpha < c5[108]`, a word of the block, the distance of the camera-relative place, a Bayer step of the pixel, a noise texture, an integer hash)
FIXTURES = {
    "plain": "    if (%s) discard;\n" % ALPHA,
    "distance": "    if (%s || length(in_attr2.xyz) > c5.w[41] + c4.w[16]) discard;\n" % ALPHA,
    "constword": "    if (%s || c5.w[40] >= 1.0) discard;\n" % ALPHA,
    "bayer": "    if (%s || (floor(mod(gl_FragCoord.x, 4.0)) + 4.0 * floor(mod(gl_FragCoord.y, 4.0))) / 16.0 < c5.w[42]) discard;\n" % ALPHA,
    "noise": "    if (%s || texture(noise, in_attr5 * 4.0).r < c5.w[43]) discard;\n" % ALPHA,
    "hash": "    if (%s || float((uint(gl_FragCoord.x) * 40763u ^ uint(gl_FragCoord.y) * 1117u) & 255u) / 255.0 < c5.w[44]) discard;\n" % ALPHA,
    "loop": "    float a = 0.0;\n    for (int i = 0; i < 4; i++) a += c5.w[50 + i];\n    if (%s || a > 1.0) discard;\n" % ALPHA,
    "wordonly": "    if (c5.w[40] > 0.5) discard;\n",
    "constalpha": "    if (texture(tex, in_attr5).a < 0.5) discard;\n",
    "vertexalpha": "    if (in_attr7.a * texture(tex, in_attr5).a < c5.w[108]) discard;\n",
    "nodiscard": "    color = vec4(c5.w[40]);\n",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--glslang", default="glslangValidator")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, body in FIXTURES.items():
            (tmp / (name + ".frag")).write_text(HEAD + body + TAIL, encoding="utf-8")
            r = subprocess.run([args.glslang, "-V", "--target-env", "vulkan1.2", str(tmp / (name + ".frag")), "-o", str(tmp / (name + ".spv"))], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if r.returncode:
                raise SystemExit("glslang did not build the fixture %s:\n%s" % (name, r.stdout))
        exe = tmp / "test_rt_fadeout.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_fadeout.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("test_rt_fadeout.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe), str(tmp)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("test_rt_fadeout.cpp failed:\n" + r.stderr + r.stdout)

    def need(ok, text):
        if not ok:
            raise SystemExit(text)

    def read(path):
        return path.read_text(encoding="utf-8")

    scene = read(VK / "vk_rt_scene.cpp")
    need("fadeout::Facts fade;" in scene, "a note does not carry the fade facts")
    need("n.fade = fadeout::note(s, p, GeoHash{}(n.g)" in scene and "cutout && !n.skinned && !cascade && !static_map && !late" in scene, "the draw's fade is not read for a camera-pass cut-out")
    need("n.mask == kCutout && n.fade.hidden) in.mask = 0;" in scene and scene.index("n.fade.hidden) in.mask = 0;") < scene.index("glass::passes(n.program)) in.mask = 0;"), "a faded cut-out is not taken by no ray")
    need("fadeout::tick();" in scene and "fadeout::program_translated(p, spirv);" in scene, "the status line or the translated program's hook is missing")
    need("bp.fade_share = n.fade.share" in scene and "bp.fade_words = n.fade.words" in scene, "the probes' line does not get the fade")
    need("fade share %.2f (nearest %.2f, farthest %.2f)" in read(VK / "rt_scene_big_policy.h"), "the probes' line does not say the share")
    fo = read(VK / "vk_rt_fadeout.cpp")
    need("const bool apply = alphax::fadeout_rule();" in fo and "if (!apply && !big::wanted()) return f;" in fo, "with fadeout=0 and no probe a draw evaluates something")
    need("if (apply) was = f.hidden = rt_fade::hidden(was, f.share);" in fo, "a share hides only with fadeout=1")
    need('else if ((v = value("fadeout"))) t.fadeout = std::atoi(v) != 0;' in read(VK / "rt_alpha_exact_math.h"), "the live word fadeout=")
    need('env_int("RX_VK_RT_ALPHA_FADEOUT", 0, 0, 1)' in read(VK / "vk_rt_alphax.cpp"), "fadeout is not off by default")
    docs = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("RX_VK_RT_ALPHA_FADEOUT", "`fadeout=0|1`", "vk: rt fade-out:", "fade share"):
        need(word in docs, "docs/ray-tracing.md does not say " + word)
    print("PASS rt fadeout: the decoder on fixtures shaped like the game's programs (plain, distance, word, Bayer, noise, hash; loop and the rest left), the rule and its hysteresis, the hooks, the live word, the docs")


if __name__ == "__main__":
    main()
