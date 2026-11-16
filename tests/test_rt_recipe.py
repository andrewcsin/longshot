"""The recipe of a lit draw (gpu/vk/rt_recipe_fold.h, vk_rt_recipe.cpp, shaders/rt_recipe_eval.glsl, the record's recipe part in rt_hitrec_math.h and
shaders/rt_hit_debug.comp; RX_VK_RT_HIT=1): gpu/vk/tests/rt_recipe_test.cpp built and run (the fold on invented trees and words, the residual run by the very evaluator
the hit shader includes, against the whole tree and a reference; the record and a hit from invented memory), the record's and the residual table's C++ layout against
the GLSL structs' std430 offsets, the one text of the ops (the shader includes it, the C++ includes it through the shim), the shader's bounds, nothing without the
switch, the hooks in the files of the pull request this builds on, the new view and the documentation. No game, GPU or Vulkan.

python -I -B tests/test_rt_recipe.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def std430_offsets(body):
    """The offsets of a GLSL struct's members under std430 (scalars, uvec2, arrays of them): name -> offset, and the struct's size"""
    sizes = {"uint": (4, 4), "float": (4, 4), "uvec2": (8, 8), "vec2": (8, 8)}
    off, offsets, align_max = 0, {}, 4
    for ty, names in re.findall(r"^\s*(uint|float|uvec2|vec2)\s+([^;]+);", body, re.M):
        size, align = sizes[ty]
        align_max = max(align_max, align)
        for name in [n.strip() for n in names.split(",")]:
            count = 1
            m = re.match(r"(\w+)\[(\d+)\]", name)
            if m:
                name, count = m.group(1), int(m.group(2))
            off = (off + align - 1) // align * align
            offsets[name] = off
            off += size * count
    return offsets, (off + align_max - 1) // align_max * align_max


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_recipe.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(VK), str(VK / "tests" / "rt_recipe_test.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "rt_recipe_test.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "rt_recipe_test.cpp failed:\n" + r.stderr + r.stdout[-3000:])
    out = r.stdout
    fuzz = re.search(r"fuzz: (\d+) folded \((\d+) exact, (\d+) approximate\), (\d+) refused; (\d+) exact values compared", out)
    need(fuzz and int(fuzz.group(2)) > 1000 and int(fuzz.group(3)) > 300 and int(fuzz.group(5)) > 10000, "the fuzz is too small: %r" % (fuzz and fuzz.group(0)))

    shader = (VK / "shaders" / "rt_hit_debug.comp").read_text(encoding="utf-8")
    evaluator = (VK / "shaders" / "rt_recipe_eval.glsl").read_text(encoding="utf-8")
    shim = (VK / "rt_recipe_shim.h").read_text(encoding="utf-8")
    fold = (VK / "rt_recipe_fold.h").read_text(encoding="utf-8")

    # 1. the layouts: the record's recipe part and the residual, C++ against the GLSL structs
    rec_body = re.search(r"struct HitRec \{(.*?)\};", shader, re.S).group(1)
    glsl_rec, glsl_rec_size = std430_offsets(rec_body)
    res_body = re.search(r"struct Resid \{(.*?)\};", shader, re.S).group(1)
    glsl_res, glsl_res_size = std430_offsets(res_body)
    sizes = re.search(r"size Rec (\d+) Resid (\d+)", out)
    need(int(sizes.group(1)) == glsl_rec_size == 208 and int(sizes.group(2)) == glsl_res_size == 1200, "the record or the residual is not the same size in C++ and GLSL")
    for name in ("resid", "rflags", "sfmt", "s_addr", "s_stride", "s_count", "rslot", "rslot45", "alpha_slot", "alpha_info", "alpha_ref", "alpha_desc"):
        cpp = int(re.search(r"offset Rec\.%s (\d+)" % name, out).group(1))
        need(cpp == glsl_rec[name], "the record's %s: C++ offset %d, GLSL %d" % (name, cpp, glsl_rec[name]))
    for name in ("op", "meta", "smeta", "m", "layer"):
        cpp = int(re.search(r"offset Resid\.%s (\d+)" % name, out).group(1))
        need(cpp == glsl_res[name], "the residual's %s: C++ offset %d, GLSL %d" % (name, cpp, glsl_res[name]))

    # 2. the ops are one text: the shader includes it, the C++ side (the fold, the test, the census) includes it through the shim, and the shim is nothing else
    need('#include "rt_recipe_eval.glsl"' in shader and "GL_GOOGLE_include_directive" in shader, "the shader does not include the ops' text")
    need('#include "shaders/rt_recipe_eval.glsl"' in shim and 'rt_recipe_shim.h' in fold, "the C++ side does not include the ops' text")
    need("rr_run(ops, meta & 255u, meta >> 8u, smp, vtx)" in shader, "the shader runs the residual by the shared evaluator")
    ops = dict((m.group(1), int(m.group(2))) for m in re.finditer(r"\b(RR_[A-Z0-9_]+) = (\d+)u", evaluator))
    need(ops.get("RR_LIT") == 1 and ops.get("RR_LAST") == max(v for k, v in ops.items() if k not in ("RR_LAST", "RR_MAX_OPS")) and ops.get("RR_MAX_OPS") == 128, "the ops' numbers: %r" % ops)
    numbers = sorted(v for k, v in ops.items() if k not in ("RR_LAST", "RR_MAX_OPS"))
    need(numbers == list(range(1, len(numbers) + 1)), "the ops' numbers are not 1 .. n")
    for name in ops:
        if name not in ("RR_LAST", "RR_MAX_OPS", "RR_LIT", "RR_SAMPLE", "RR_VERT"):
            need(re.search(r"case %s:" % name, evaluator), "the evaluator has no case for %s" % name)
    need("ops RR_LIT %d RR_LAST %d RR_MAX_OPS %d" % (ops["RR_LIT"], ops["RR_LAST"], ops["RR_MAX_OPS"]) in out, "the C++ side reads other op numbers than the text has")
    for name in ("rt_recipe_shim.h", "rt_recipe_fold.h", "rt_hitrec_math.h", "rt_recipe_unlit.h"):
        text = (VK / name).read_text(encoding="utf-8")
        for inc in re.findall(r'#include [<"]([^>"]+)[>"]', text):
            need(not inc.startswith("vk") and "vulkan" not in inc, "%s includes %s" % (name, inc))

    # 3. what the shader reads of the residual is bounded: by the table's length, the record's counts, the slot table
    for text in ("r.resid >= uint(resids.res.length())", "prim >= r.prims", "nstreams > 4u || nsamples > 6u", "v[k] >= uint64_t(r.s_count[s])", "slot >= kSlots", "any(isnan(uv))",
                 "!(any(isnan(colour)) || any(isinf(colour)))", "layout(binding = 7, std430) readonly buffer Resids"):
        need(text in shader, "rt_hit_debug.comp: " + text)
    need("a < k ? r[a] : 0.0" in evaluator and "k < RR_MAX_OPS" in evaluator and "% RR_MAX_OPS" in evaluator, "the evaluator guards its registers")
    need("uvec2 ops[128];" in shader and "k < 128u" in shader and "uint op[256];" in shader and "resids.res[r.resid].layer[s]" in shader, "the shader's ops are the evaluator's 96, and a sample gets its layer")
    need("float r[128];" in evaluator and "uvec2 ops[128]" in evaluator and "o0 < m ? r[o0]" in evaluator, "the evaluator's registers are its 128 ops, each read one that was written")
    need("pc.mode == 17" in shader and "recipe_marker" in shader and "pc.mode == 11 && hit_recipe(" in shader, "the views of the recipe")

    # 4. the C++ side: bindings, the table's size and its updates (a vkCmdUpdateBuffer takes 65536 bytes at most), nothing without the switch
    hrec = (VK / "vk_rt_hitrec.cpp").read_text(encoding="utf-8")
    recipe = (VK / "vk_rt_recipe.cpp").read_text(encoding="utf-8")
    need("{7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}" in hrec and "const uint32_t order[8] = {0, 1, 2, 3, 4, 7, 5, 6};" in hrec, "binding 7 of the push set")
    need("kRecordsPerUpdate = 65536 / sizeof(rt_hitrec::Rec)" in hrec and "kResidsPerUpdate = 65536 / sizeof(rt_hitrec::Resid)" in hrec, "an update of the buffers is 65536 bytes at most")
    need("static_cast<uint64_t>(recipe::kTableEntries) * sizeof(rt_hitrec::Resid)" in hrec, "the residuals' table is sized by its entries")
    need("S.resids" in hrec.split("if (!make_debug(S)")[1].split("return;")[0], "the picture waits for the table")
    need("bool wanted() { return hrec::wanted(); }" in recipe, "the recipe is off with RX_VK_RT_HIT")
    need('#include "rt_recipe_unlit.h"' in recipe and "rt_recipe_unlit::find(" in recipe and "r.unlit = true" in recipe, "an unlit program's recipe is the emission analysis's output colour")
    prog = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    need(sum("rt::recipe::" in line for line in prog.splitlines()) == 1 and "if (rt::recipe::wanted()) rt::recipe::program_translated(p, spirv);" in prog, "vk_progcache.cpp: one hook, behind the switch")
    need(prog.count('#include "vk_rt_recipe.h"') == 1, "vk_progcache.cpp includes the recipe's header once")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("recipe" not in scene.replace("rt_roles_spirv", ""), "the scene's file names the recipe: the hooks are hrec's")
    # every call into the recipe from hrec is behind hrec's own switch: begin, lit_draw, place, flush are called by the scene only when wanted()
    for call in ("recipe::begin(frame);", "recipe::use_of(s, p, S.frame)", "recipe::note_record(", "recipe::take_dirty()", "recipe::log_stats();"):
        need(call in hrec, "vk_rt_hitrec.cpp: " + call)
    need(sum(bool(re.search(r"\brecipe::\w+\(", line)) for line in (prog + scene).splitlines()) == 1, "the recipe is called from outside hrec once")

    # 5. the cost's bounds are the code's: the budget, the cache and the table
    for text in ("kAnalysisBudgetNs", "kTableEntries", "kCacheMax", "kProgramsMax", "kStashMax", "it->second.used + 2 < frame"):
        need(text in recipe, "vk_rt_recipe.cpp: " + text)
    need("S.programs.size() >= kProgramsMax" in recipe and "S.stash.size() > kStashMax" in recipe, "the program table and the stash are bounded")

    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("hita", "The recipe at a hit", "RX_VK_RT_HIT"):
        need(name in docs, "docs/ray-tracing.md does not mention " + name)
    print("PASS rt recipe: the fold against the whole tree and a reference (%s folded, %s exact values compared), the layouts against the GLSL, one text of the ops, "
          "the shader's bounds, nothing without RX_VK_RT_HIT" % (fuzz.group(1), fuzz.group(5)))


if __name__ == "__main__":
    main()
