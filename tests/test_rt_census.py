"""The ray tracing census (gpu/vk/vk_rt_census.cpp, gpu/vk/rt_census_policy.h): the pure part built as C++ and run on invented data
(tests/test_rt_census.cpp: the vertex formats, the texture coordinate under each rule, a program told once, the limit on lines, the totals), and
that the rest keeps the promises of its documentation: it changes nothing (no Vulkan call but reads, no recording), nothing of it runs without
RX_VK_RT_CENSUS (the hooks in vk_rt_scene.cpp are three lines, each behind census::on(), one load), a frame that is not sampled returns before
anything is read, and the switch is written down with the other ray tracing switches. No game, GPU or Vulkan.

python -I -B tests/test_rt_census.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the policy, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_census.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_census.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("test_rt_census.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("test_rt_census.cpp failed:\n" + r.stderr + r.stdout)

    # 2. the pure part has no Vulkan in it
    policy = (VK / "rt_census_policy.h").read_text(encoding="utf-8")
    for line in re.findall(r'#include [<"]([^>"]+)[>"]', policy):
        if line.startswith("vk") or "vulkan" in line:
            raise SystemExit("rt_census_policy.h includes %s: the pure part must not see Vulkan" % line)

    # 3. the hooks in the scene: three lines, each behind census::on(), and the include
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    hooks = [l.strip() for l in scene.splitlines() if "census::note(" in l]
    if len(hooks) != 3 or not all(h.startswith("if (census::on())") for h in hooks):
        raise SystemExit("vk_rt_scene.cpp: the census's hooks are not three lines behind census::on(): %r" % hooks)
    if scene.count('#include "vk_rt_census.h"') != 1:
        raise SystemExit("vk_rt_scene.cpp: vk_rt_census.h is not included once")

    # 4. nothing without the switch, and the census reads and tells only
    header = (VK / "vk_rt_census.h").read_text(encoding="utf-8")
    if 'static const uint32_t n = rt_census::every_from(getenv("RX_VK_RT_CENSUS"));' not in header or "inline bool on() { return every() != 0; }" not in header:
        raise SystemExit("vk_rt_census.h: the switch is not read once into on()")
    part = (VK / "vk_rt_census.cpp").read_text(encoding="utf-8")
    note = part[part.index("void note(const NvnState& s, const Program& p, const Draw& d) {"):]
    if note.index("if (frame % every()) return;") > note.index("std::lock_guard"):
        raise SystemExit("vk_rt_census.cpp: note() takes its lock before it asks whether the frame is sampled")
    code = re.sub(r"//[^\n]*", "", part)
    for call in re.findall(r"\bvk[A-Z]\w*\(", code):
        if call not in ("vkGetPhysicalDeviceProperties2(",):
            raise SystemExit("vk_rt_census.cpp calls %s: the census only reads" % call)
    if "texture_get(&r.nt, true)" in code or "texture_get(&nt, true)" in code:
        raise SystemExit("vk_rt_census.cpp: a texture is made and uploaded for the census (texture_get(..., true))")

    # 5. the switch is written down where the other ray tracing switches are
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    if "`RX_VK_RT_CENSUS=<n>`" not in docs:
        raise SystemExit("docs/ray-tracing.md does not list RX_VK_RT_CENSUS")
    print("PASS rt census: the pure part (formats, coordinate rules, one line a program, bounded), three hooks behind census::on(), a read-only part, "
          "the switch documented")


if __name__ == "__main__":
    main()
