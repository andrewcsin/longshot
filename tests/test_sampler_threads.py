"""gpu/vk/vk_draw.cpp's sampler book, shared by the threads that draw: one sampler for each parameter set, and none destroyed
while a context's op may still use it.

sampler_mu guards the book (SamplerBook's made, keys, retired and tick), sampler_room, sampler_retire and sampler_make's failure
set; sampler_for's table and sampler_make's seen and mine stay each thread's own, dropped when a registration or a retirement
moves their generation. A retired sampler is destroyed once the GPU is past it and no Direct context is still in an op begun
before its retirement (ctx_all_past). tests/sampler_threads_test.cpp, with the real code cut from vk_draw.cpp and
vk_direct_ctx.cpp compiled in, one case a process:
- one_sampler_per_key: 6 threads x 10,000 sampler_make over 300 parameter sets: 300 made, the same VkSampler per key on every
  thread;
- retire_while_making: 5 threads make samplers inside ops of their Direct contexts on a device with room for 192, while a sixth
  forces retirements and reaps with the GPU always past them: no sampler is used after its destroy, and once no op is left
  every retired one is destroyed.

python -I -B tests/test_sampler_threads.py --headers <Vulkan headers> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
RUN_ALL_ALONE = True   # (it races threads)

ROOT = Path(__file__).resolve().parents[1]
CASES = ("one_sampler_per_key", "retire_while_making")


def vulkan_headers():
    """The folder holding vulkan/vulkan.h under LONGSHOT_VULKAN_HEADERS or LONGSHOT_HEADERS (the tools' headers), or None"""
    for var in ("LONGSHOT_VULKAN_HEADERS", "LONGSHOT_HEADERS"):
        base = os.environ.get(var)
        if base and Path(base).is_dir():
            for h in sorted(Path(base).rglob("vulkan.h")):
                if h.parent.name == "vulkan":
                    return h.parent.parent
    return None


def fixture():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    nvn = (ROOT / "gpu/render/rx_nvn.h").read_text(encoding="utf-8")
    # (the samplers' section up to its first function: the book, sampler_mu, samplers_reap, sampler_retire, sampler_room)
    actual = between(draw, "// ---- samplers (by NVN sampler parameters) ----", "VkSamplerAddressMode wrap(")
    actual += "\n".join(block(draw, marker) for marker in (
        "VkSamplerAddressMode wrap(", "uint32_t aniso_override() {", "VkSampler sampler_make(int id, bool compare, bool one_level) {",
        "VkSampler sampler_for(int id, bool compare, bool one_level) {"))
    start = nvn.rfind("typedef struct {", 0, nvn.index("} nvn_samp_par;"))
    params = nvn[start:nvn.index("} nvn_samp_par;", start) + len("} nvn_samp_par;")]
    symbols = sorted(set(re.findall(r"\bNVN_[A-Z0-9_]+", actual + "NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR NVN_MAG_FILTER_LINEAR")))
    enums = "enum { " + ", ".join(name + "=" + str(i + 1) for i, name in enumerate(symbols)) + " };"
    text = (ROOT / "tests/sampler_threads_test.cpp").read_text(encoding="utf-8")
    text = text.replace("/* DRAW_KEY */", '#include "draw_key.h"')
    return text.replace("/* PARAMS */", params).replace("/* ENUMS */", enums).replace("/* ACTUAL */", actual)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--headers", type=Path, help="the folder holding vulkan/vulkan.h (else found under LONGSHOT_HEADERS)")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    headers = args.headers or vulkan_headers()
    if not headers:
        sys.exit("the Vulkan headers were not found: --headers <folder holding vulkan/vulkan.h>, or LONGSHOT_HEADERS")
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW if windows else 0   # (normal priority: below it, a loaded runner starved the threads)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-sampler-threads-") as folder:
        cpp = Path(folder) / "sampler_threads_test.cpp"
        cpp.write_text(fixture(), encoding="utf-8")
        exe = Path(folder) / ("sampler_threads.exe" if windows else "sampler_threads")
        made = subprocess.run([cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                               "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-I" + str(headers),
                               "-I" + str(ROOT / "gpu" / "vk"), str(cpp), str(ROOT / "gpu" / "vk" / "vk_direct_ctx.cpp"),
                               "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=1200, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: sampler_threads_test.cpp does not compile with vk_draw.cpp's sampler book")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=300, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
