"""The ray tracing emission census (gpu/vk/vk_rt_emit.cpp, gpu/vk/rt_emit_policy.h): the pure part built as C++ and run on invented data
(tests/test_rt_emit.cpp: the switch, a line's key=value words, an emitter told once, the limit on lines, the summary), and that the rest keeps the
promises of its documentation: it changes nothing (no Vulkan call, no recording), nothing of it runs without RX_VK_RT_EMIT_CENSUS (the hooks in
vk_rt_scene.cpp are two lines, each behind emit::on(), one load), a frame that is not sampled returns before anything is read, and the switch
is written down with the other ray tracing switches. No game, GPU or Vulkan.

python -I -B tests/test_rt_emit.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_emit.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_emit.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("test_rt_emit.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("test_rt_emit.cpp failed:\n" + r.stderr + r.stdout)

    # 2. the pure part has no Vulkan in it, and neither has the analysis
    for name in ("rt_emit_policy.h", "rt_emit_types.h", "rt_emit_class.h", "rt_emit_spirv.h", "rt_emit_eval.h"):
        for inc in re.findall(r'#include [<"]([^>"]+)[>"]', (VK / name).read_text(encoding="utf-8")):
            if inc.startswith("vk") or "vulkan" in inc:
                raise SystemExit("%s includes %s: the pure part must not see Vulkan" % (name, inc))

    # 3. the hooks in the scene: two lines, each behind emit::on(), and the include
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    hooks = [line.strip() for line in scene.splitlines() if re.search(r"\bemit::(draw|program)\(", line)]
    if len(hooks) != 2 or not all(re.match(r"if \((scene && )?emit::on\(\)\) (cost::timed\(cost::kEmit, \[&\] \{ )?emit::(draw|program)\(", h) for h in hooks):
        raise SystemExit("vk_rt_scene.cpp: the emission census's hooks are not two lines behind emit::on(): %r" % hooks)
    if scene.count('#include "vk_rt_emit.h"') != 1:
        raise SystemExit("vk_rt_scene.cpp: vk_rt_emit.h is not included once")
    draw_hook = [h for h in hooks if "emit::draw(" in h][0]
    if "scene" not in draw_hook.split("emit::on()")[0]:
        raise SystemExit("vk_rt_scene.cpp: the draw hook is not for the scene's colour draws alone")
    at = scene.index(draw_hook)
    if "const bool lit = scene;" not in scene[at - 120:at]:
        raise SystemExit("vk_rt_scene.cpp: the draw hook is not where the scene's draw is told apart (after `const bool lit = scene;`)")

    # 4. nothing without the switch, and the census reads and tells only
    header = (VK / "vk_rt_emit.h").read_text(encoding="utf-8")
    if 'static const uint32_t n = rt_emit::every_from(getenv("RX_VK_RT_EMIT_CENSUS"));' not in header or "inline bool on() { return every() != 0; }" not in header:
        raise SystemExit("vk_rt_emit.h: the switch is not read once into on()")
    part = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    draw = part[part.index("void draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at) {"):]
    if draw.index("const bool sampled = frame % every() == 0;") > draw.index("std::lock_guard"):
        raise SystemExit("vk_rt_emit.cpp: draw() takes its lock before it asks whether the frame is sampled")
    if "if (!sampled && !S.open_frame.load()) return;" not in draw:
        raise SystemExit("vk_rt_emit.cpp: draw() reads on in a frame that is not sampled")
    code = re.sub(r"//[^\n]*", "", part)
    if re.findall(r"\bvk[A-Z]\w*\(", code):
        raise SystemExit("vk_rt_emit.cpp calls Vulkan: the emission census only reads")
    if "texture_get(" in code:
        raise SystemExit("vk_rt_emit.cpp: a texture is made for the census")
    near = part[part.index("void near_note("):part.index("void roll(")]
    for need_text in ("S.nearby.begin(frame);", "rt_emit::is_near(l.pos, v.valid ? v.eye : nullptr, metres)", "S.nearby.take(p.key, key, b.ok)", "rt_emit::format_near(l)", "re::rr::reason_text(pg.e.why)"):
        if need_text not in near:
            raise SystemExit("vk_rt_emit.cpp: near_note lost " + need_text)
    if "return near_note(S, s, p, d, *fs, pg, verdict, particle, frame);" not in draw or "records_note(S, s, p, d, frame);" not in draw:
        raise SystemExit("vk_rt_emit.cpp: draw() does not tell the near draws it cannot use or the instance records")
    if "\"vk: rt emit: near" not in (VK / "rt_emit_near.h").read_text(encoding="utf-8") or "kNearMetres = 15.0f" not in (VK / "rt_emit_near.h").read_text(encoding="utf-8"):
        raise SystemExit("rt_emit_near.h: the near line or its 15 m")

    # 5. the switch is written down where the other ray tracing switches are
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    probe = part[part.index("void probe_note("):part.index("void near_note(") if part.index("void near_note(") > part.index("void probe_note(") else len(part)]
    for need_text in ("rt_emit::probes_from(getenv(\"RX_VK_RT_EMIT_PROBE\"))", "rt_emit::probe_hits(", "rt_emitters::split_islands(world, island_of)", "vk: rt emit: probe frame="):
        if need_text not in probe:
            raise SystemExit("vk_rt_emit.cpp: probe_note lost " + need_text)
    if "probe_note(S, s, p, d, pg, verdict, frame);" not in draw:
        raise SystemExit("vk_rt_emit.cpp: draw() does not probe the picture points")
    spirv = (VK / "rt_emit_spirv.h").read_text(encoding="utf-8")
    for need_text in ("find_scale_products()", "scale_products.count(id) ? 0 :", "dark.exempt = exempt;", "if (first != Verdict::kNone) return first;", "!= Verdict::kEmits) return first;", "kEmissionScaleWord"):
        if need_text not in spirv:
            raise SystemExit("rt_emit_spirv.h: the emission scale's retry lost " + need_text)
    for word in ("vk: rt emit: near", "vk: rt emit: record", "vk: rt emit: probe", "RX_VK_RT_EMIT_PROBE"):
        if word not in docs:
            raise SystemExit("docs/ray-tracing.md does not describe " + word)
    if "`RX_VK_RT_EMIT_CENSUS=<n>`" not in docs or "## Emission census" not in docs:
        raise SystemExit("docs/ray-tracing.md does not list RX_VK_RT_EMIT_CENSUS and its section")
    print("PASS rt emit census: the pure part (the switch, key=value lines, an emitter told once, bounded, the summary), two hooks behind emit::on(), a read-only part, "
          "the switch documented")


if __name__ == "__main__":
    main()
