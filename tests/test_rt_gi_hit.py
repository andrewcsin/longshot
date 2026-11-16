"""Global illumination's hit (RX_VK_RT_GI_HIT; gpu/vk/vk_rt_gi_hit.{h,cpp}, shaders/rt_gi_hit.glsl, rt_gi_trace.comp -DGIHIT, rt_gi_hit_build.sh, docs/ray-tracing.md): the shader is built
as the script says in every variant and the committed headers are what it makes (words compared, not the tool's version line); #727's own variants of rt_gi_trace.comp still make the headers he
committed (our blocks are under GIHIT: nothing else changed); rt_refl_buf_hit.glsl is the reflection buffer's file, kept as it is; the host has the switch, off by default, the hooks in vk_rt_gi.cpp
and a descriptor array that holds every write. Reads the source; the shader part runs where glslangValidator is (dev-env.ps1), else it is skipped and said.

python -I -B tests/test_rt_gi_hit.py
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = []

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SH = VK / "shaders"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def words_of(text):
    body = text[text.index("{"):text.index("}")]
    return [int(w, 16) for w in re.findall(r"0x[0-9a-fA-F]+", body)]


# (header, variable, defines): rt_gi_hit_build.sh's builds, then #727's and the ALPHA ones that the file's edits must leave as they were
OURS = [("rt_gi_trace_hit_rq_comp", []), ("rt_gi_trace_hit_full_comp", ["-DFULL"]), ("rt_gi_trace_hit_alpha_comp", ["-DALPHA"]),
        ("rt_gi_trace_hit_alpha_fetch_comp", ["-DALPHA", "-DFETCH"]), ("rt_gi_trace_hit_alpha_exact_comp", ["-DALPHA", "-DEXACT"]),
        ("rt_gi_trace_hit_alpha_exact_fetch_comp", ["-DALPHA", "-DEXACT", "-DFETCH"]),
        ("rt_gi_trace_hit_alpha_exact_fetch_lite_comp", ["-DALPHA", "-DEXACT", "-DFETCH", "-DGIHIT_LITE"])]
THEIRS = [("rt_gi_trace_rq_comp", []), ("rt_gi_trace_full_comp", ["-DFULL"]), ("rt_gi_trace_alpha_comp", ["-DALPHA"]), ("rt_gi_trace_alpha_fetch_comp", ["-DALPHA", "-DFETCH"]),
          ("rt_gi_trace_alpha_exact_comp", ["-DALPHA", "-DEXACT"]), ("rt_gi_trace_alpha_exact_fetch_comp", ["-DALPHA", "-DEXACT", "-DFETCH"])]


def main():
    script = (SH / "rt_gi_hit_build.sh").read_text(encoding="utf-8")
    for header, defines in OURS:
        need(header + " " in script or header + "\n" in script or ("build " + header) in script, "rt_gi_hit_build.sh builds " + header)
        need((SH / (header + "_spv.h")).exists(), header + "_spv.h is committed")
    need(script.count("\nbuild ") == len(OURS), "rt_gi_hit_build.sh has one build for each variant")
    need(not (SH / "rt_refl_buf_hit.glsl").read_text(encoding="utf-8").startswith("// (changed"), "rt_refl_buf_hit.glsl")
    comp = (SH / "rt_gi_trace.comp").read_text(encoding="utf-8")
    need(comp.count("#ifdef GIHIT") >= 7 and "#include \"rt_refl_buf_hit.glsl\"" in comp and "#include \"rt_gi_hit.glsl\"" in comp, "rt_gi_trace.comp's blocks are under GIHIT")
    need("#ifndef RT_BINDLESS_DECLARED" in (SH / "rt_alpha.glsl").read_text(encoding="utf-8"), "rt_alpha.glsl declares the bindless table once")
    # the host
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    for want in ('#include "vk_rt_gi_hit.h"', "gihit::prepare(cmd, now, hit_frame) && make_hit_pipe(k)", "w.hit(hit_frame)", "gihit::after(now)", "gihit::ctl_word(w)", "constexpr uint32_t kWrites = 24;",
                 "static_assert(9 + 2 + 1 + gihit::Frame::kBindings <= kWrites", "k.hit_exact"):
        need(want in gi, "vk_rt_gi.cpp has " + want)
    need("VkWriteDescriptorSet w[12]" not in gi, "Writes' arrays are not 12")
    host = (VK / "vk_rt_gi_hit.cpp").read_text(encoding="utf-8")
    need('getenv("RX_VK_RT_GI_HIT")' in host and "S.mode != Mode::kOff" in host, "the switch is read, off by default (Mode::kOff first)")
    need("enum class Mode { kOff, kOn, kNoGuess, kLite };" in host, "off is the default mode")
    for word in ("hit=", "hitlights=", "hitrays=", "hitops=", "hitlod="):
        need('"' + word + '"' in host, "the control word " + word)
    need("the zeroed buffer of ours" in host and "S.dummy" in host, "a missing lights' list or grid is a zeroed buffer, never null")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("`RX_VK_RT_GI_HIT=" in docs and "vk: rt gi hit:" in docs, "docs/ray-tracing.md says the switch and the lines")
    # the shaders
    g = shutil.which("glslangValidator")
    if not g:
        print("ok: test_rt_gi_hit (the host and the sources; no glslangValidator here: the headers were not rebuilt)")
        return
    with tempfile.TemporaryDirectory() as tmp:
        for header, defines in OURS + THEIRS:
            ours = (header, defines) in OURS
            out = Path(tmp) / (header + ".h")
            flags = ["-DTLAS"] + (["-DGIHIT"] if ours else []) + defines
            r = subprocess.run([g, "-V", "--quiet", "--target-env", "vulkan1.3", *flags, "--vn", "X", "-o", str(out), str(SH / "rt_gi_trace.comp")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            need(r.returncode == 0, "glslang did not build %s:\n%s" % (header, r.stdout))
            made = words_of(out.read_text(encoding="utf-8"))
            kept = words_of((SH / (header + "_spv.h")).read_text(encoding="utf-8"))
            need(made == kept, "%s_spv.h is not what rt_gi_trace.comp makes (%d words against %d)%s" % (header, len(kept), len(made), "" if ours else ": #727's variant changed: a block of ours is outside GIHIT"))
    print("ok: test_rt_gi_hit")


if __name__ == "__main__":
    main()
