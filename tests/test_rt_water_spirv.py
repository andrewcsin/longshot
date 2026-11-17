"""The water patch (gpu/vk/rt_water_spirv.h, vk_progcache.cpp, vk_draw.cpp, vk_rt_path.cpp, docs/ray-tracing.md, Water): a stand-in water module is compiled with glslang (tests/rt_water_stand_in.frag), the patch is run on it and
the structure of what it makes is checked in C++ (there is no spirv-val on the machine that wrote it: ids defined before use, the types, the bound, the instructions unchanged but the replaced loads, the module still parses), and the
hooks outside our files are few and marked. No game or GPU. The patch has NOT been through spirv-val.

python -I -B tests/test_rt_water_spirv.py [--cxx g++] [--glslang glslangValidator]
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--glslang", "{glslang}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def read(path):
    return path.read_text(encoding="utf-8")


def validate(path, what):
    """The patched module through spirv-val when it is on PATH (or in the tools folder of the Longshot dev tree); else says so and goes on"""
    exe = shutil.which("spirv-val")
    if not exe:
        for guess in (r"D:\Games\Longshot-dev	ools\spirv-toolsin\spirv-val.exe",):
            if Path(guess).exists():
                exe = guess
    if not exe:
        print("note: spirv-val is not on PATH: the %s was not validated" % what)
        return
    r = subprocess.run([exe, "--target-env", "vulkan1.3", "--relax-block-layout", "--uniform-buffer-standard-layout", "--scalar-block-layout", str(path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    need(not r.returncode, "spirv-val on the %s:\n%s" % (what, r.stdout))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--glslang", default=shutil.which("glslangValidator"))
    args = parser.parse_args()
    need(args.glslang, "glslangValidator is needed to compile the stand-in")
    with tempfile.TemporaryDirectory() as tmp:
        spv = Path(tmp) / "stand_in.spv"
        r = subprocess.run([args.glslang, "-V", "--target-env", "vulkan1.3", "-o", str(spv), str(ROOT / "tests" / "rt_water_stand_in.frag")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "the stand-in did not compile:\n" + r.stdout)
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_water_spirv.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_water_spirv.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe), str(spv), str(Path(tmp) / "patched.spv")], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "the patch's structure:\n%s%s" % (r.stdout, r.stderr))
        validate(spv, "stand-in")
        validate(Path(tmp) / "patched.spv", "patched stand-in")

    draw = read(VK / "vk_draw.cpp")
    prog = read(VK / "vk_progcache.cpp")
    host = read(VK / "vk_rt_path.cpp")
    need("rt::water_marked(s) ? kWaterSalt : 0" in draw and draw.count("kWaterSalt") >= 5 and "if (st.vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT && rt::water_marked(s)) if (const VkShaderModule water = rt::water_variant(p)) si.module = water;" in draw and
         "if (rt::water_choice(p)) rt_water_copy = std::make_unique<NvnState>(s), rt::water_mark(*rt_water_copy), rt_pipe_state = rt_water_copy.get();" in draw and "!quick_pipeline(*pe, p, *rt_pipe_state, at, topo, !may_skip)" in draw and
         draw.count("rt::water_failed(p, static_cast<int>(r));") == 2, "the water variant: its mark in the pipeline's key, the fast cache's and the libraries', its fragment module in the build, chosen at the draw, the quick pipeline with it, the refusal noted twice")
    need("rt::water_module(const_cast<Program&>(p), st, patched);" in prog and "rt::water_module(*p, st, spirv);" in prog, "a water program's variant is made where the modules are (the save and the read of the program cache)")
    need("bool water_choice(const Program& p) {" in host and "var.failed" in host and "water_vars" in host and "s.cs_push_n = kWaterMark" in host and "bool water_mode_now() { return wanted() && !hidden(mode(), opts.rt_shown) && st().live.water_light && opts.rt_pt_water == 0; }" in host and
         "rt::water_report()" in host and "the patch has not been through spirv-val" in host, "the choice: the mode shown, the word, the row, the refusal; the status by program; and it says it has not been through spirv-val")
    need('"Path tracing: water", &opts.rt_pt_water, 0, 1, 1, tx_pt_water' in read(VK / "vk_menu.cpp") and "int rt_pt_water = 0;" in read(VK / "vk_menu.h") and "l.water_light = std::atoi(v) != 0;" in read(VK / "rt_pt_policy.h"), "the row and the word")
    need("precompile_water_variant(*p, n);" in draw and "void precompile_water_variant(const Program& p, const PipeNote& n) {" in draw and "rt::precompile_report(graphics_n, patched);" in draw and "rt::precompile_variants_report(" in draw and "bool program_patched(const Program& p)" in host,
         "the preparation: the water variants built under their own keys, and the line that says how many notes are of patched programs")
    need("                    }" + chr(10) + "                    precompile_cloth_capture(*p, n);" in draw and 'const InFlightScope inside(*p, "note");' in draw and "pipelines in flight (program/variant, what, seconds)" in read(VK / "vk_main.cpp"),
         "the precompile's hooks run outside the publication's lock, and the stall line names the programs in flight")
    doc = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("waterlight", "Path tracing: water", "spirv-val", "water_vars"):
        need(word in doc, "docs/ray-tracing.md: " + word)
    print("ok")


if __name__ == "__main__":
    main()
