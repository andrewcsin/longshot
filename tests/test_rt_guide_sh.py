"""The guide patch for the harmonics' ground programs (gpu/vk/rt_guide_sh.h, rt_guide_spirv.h, the census line of the programs with no guide stores, docs/ray-tracing.md): a stand-in compiled with glslang
(tests/rt_guide_sh_stand_in.frag) is taken by the patch and its structure checked in C++ (no spirv-val on the machine that wrote it), and the source says what it should. No game or GPU. Not through spirv-val.

python -I -B tests/test_rt_guide_sh.py [--cxx g++] [--glslang glslangValidator]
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
        r = subprocess.run([args.glslang, "-V", "--target-env", "vulkan1.3", "-Os", "-o", str(spv), str(ROOT / "tests" / "rt_guide_sh_stand_in.frag")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "the stand-in did not compile:\n" + r.stdout)
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_guide_sh.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_guide_sh.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe), str(spv), str(Path(tmp) / "patched.spv")], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "the patch on the stand-in:\n%s%s" % (r.stdout, r.stderr))
        validate(spv, "stand-in")
        validate(Path(tmp) / "patched.spv", "patched stand-in")
    sh = (VK / "rt_guide_sh.h").read_text(encoding="utf-8")
    sp = (VK / "rt_guide_spirv.h").read_text(encoding="utf-8")
    need("w1 >= 1024" in sh and "d0.result > f.normal[0]" in sh and "common.empty()" in sh, "the finder: the albedo as the one factor both terms of a channel share, the normal as the last group of dots with a bank's rows")
    need("kShL0 = 0x3e906ec1u" in sp and "RX_VK_RT_GUIDE_SH" in sp and "sh_mode" in sp and "s.sh ? c_one" in sp, "the patch takes a module with no cube by the harmonics' constant, switchable, the roughness 1")
    print("ok")


if __name__ == "__main__":
    main()
