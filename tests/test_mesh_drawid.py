"""The draw index in the mesh fallback's task and mesh stages (reports/2026-11-14-mesh-gap.md 3.2), through the real back end, without
game files or a GPU.

A fallback task or mesh stage is a GLCompute entry point, where Vulkan has no BuiltIn DrawIndex (it was declared there anyway, which
the specification allows only in vertex, task and mesh stages); a mesh count draw's record i runs it with draw index i
(vk_draw.cpp fallback_record_count). tests/mesh_drawid_ir.cpp emits stages that load DrawID and the same stages without, in a
fallback task stage, a fallback mesh stage after a task, a fallback mesh-only stage, and a vertex stage. Here:
  - every module passes spirv-val (Vulkan 1.3);
  - the fallback stages that load DrawID read a push member at MESH_DRAW_ID_PUSH_OFFSET (76, in the 4 bytes after a fallback task's
    first) and declare neither BuiltIn DrawIndex nor the DrawParameters capability; the vertex stage keeps the builtin;
  - the stages that do not load it have no such member;
  - the sources: the offset constant, the push block member only for stages that load DrawID, vk_draw.cpp pushing 0 for a single
    draw and i for record i, and PRESENCE_PUSH_OFFSET still 88.
--base <tree> builds the fixture against that tree too: every module of a stage that does not load DrawID must be byte for byte the
base's (no other program's SPIR-V changes), and the base's fallback stages that load it declare BuiltIn DrawIndex (fails before).

    python -I -B tests/test_mesh_drawid.py --headers <SPIRV-Headers/include> [--spirv-val spirv-val] [--cxx clang++] [--jobs N]
        [--base <tree>]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import concurrent.futures
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}", "--spirv-val", "{spirv_val}"]
RUN_ALL_SKIP = {"windows": "builds the SPIR-V back end with test_seg_shader.py's POSIX compiler flags and needs spirv-val: checked on "
                           "Linux and macOS"}

ROOT = Path(__file__).resolve().parents[1]
SHAPES = ("task_cs", "mesh_cs", "mesh_only_cs", "vertex")


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_sources(tree):
    fails = []
    spirv = tree / "gpu/vk/eden/shader_recompiler/backend/spirv"
    header = (spirv / "emit_spirv.h").read_text(encoding="utf-8")
    if "constexpr u32 MESH_DRAW_ID_PUSH_OFFSET = MESH_FIRST_PUSH_OFFSET + 4;" not in header:
        fails.append("emit_spirv.h: MESH_DRAW_ID_PUSH_OFFSET is not the 4 bytes after the fallback's first")
    if 'static_assert(PRESENCE_PUSH_OFFSET == 88,' not in header:
        fails.append("emit_spirv.h: the presence words moved")
    context = (spirv / "spirv_emit_context.cpp").read_text(encoding="utf-8")
    if "wants_mesh_draw_id = program.info.loads[IR::Attribute::DrawID];" not in context:
        fails.append("spirv_emit_context.cpp: a fallback stage's draw index member is not asked of its DrawID loads")
    if "if (loads[IR::Attribute::DrawID] && !(runtime_info.mesh_fallback && (stage == Stage::Task || stage == Stage::Mesh))) {" \
            not in context:
        fails.append("spirv_emit_context.cpp: a fallback stage still declares BuiltIn DrawIndex")
    get_set = (spirv / "emit_spirv_context_get_set.cpp").read_text(encoding="utf-8")
    if get_set.count("DrawIndexU32(ctx)") != 2 or "ctx.draw_index)" in get_set.replace("return ctx.OpLoad(ctx.U32[1], ctx.draw_index);\n}", ""):
        fails.append("emit_spirv_context_get_set.cpp: a DrawID load does not go through DrawIndexU32")
    emit = (spirv / "emit_spirv.cpp").read_text(encoding="utf-8")
    if "(info.loads[IR::Attribute::DrawID] && !ctx.mesh_fallback)" not in emit:
        fails.append("emit_spirv.cpp: a fallback stage that loads DrawID still asks for DrawParameters")
    draw = (tree / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    push = block(draw, "void push_constants(VkCommandBuffer cmd, const Program& p, const Targets* at, uint32_t fallback_first = 0) {")
    if "std::memcpy(data + Shader::Backend::SPIRV::MESH_DRAW_ID_PUSH_OFFSET, &fallback_draw_id, 4);" not in push:
        fails.append("push_constants: the fallback's draw index is not pushed")
    counted = block(draw, "bool fallback_record_count(VkCommandBuffer cmd, Program& p, const DrawArgs& d, FallbackBuffers& f) {")
    if "vkCmdPushConstants(cmd, p.layout, p.push_stages, MESH_DRAW_ID_PUSH_OFFSET, 4, &i);" not in counted:
        fails.append("fallback_record_count: record i's draw index is not pushed")
    record = block(draw, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {")
    if "fallback_draw_id = 0," not in record:
        fails.append("fallback_record: a single draw's draw index is not 0")
    return fails


def build(args, tree, folder):
    """tests/mesh_drawid_ir.cpp with that tree's back end (as test_local_zero.py builds its fixture)"""
    vk = tree / "gpu/vk"
    sources = sorted({p for directory in ("eden/shader_recompiler/backend/spirv", "eden/shader_recompiler/frontend/ir",
                      "eden/shader_recompiler/ir_opt", "sirit/src") for p in (vk / directory).rglob("*.cpp")})
    flags = ["-std=c++20", "-include", str(vk / "compat" / "longshot_env.h"), "-O1", "-w", "-D_CRT_SECURE_NO_WARNINGS",
             "-DVK_NO_PROTOTYPES", "-DMKWVK_INCLUDES=2"]
    for header in ("algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"):
        flags += ["-include", header]
    flags += ["-I" + str(p) for p in (vk, vk / "compat", tree / "gpu/compat", vk / "eden", tree / "gpu/third_party/suyu",
                                      vk / "sirit/include", vk / "sirit/src", args.headers)]
    # (the fixture and seg_shader_ir.cpp, which it includes, from this checkout; the back end from the tree built)
    all_sources = [ROOT / "tests" / "mesh_drawid_ir.cpp", *sources]
    objs = [folder / ("%03d-%s.o" % (i, s.stem)) for i, s in enumerate(all_sources)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        jobs = [pool.submit(subprocess.run, [args.cxx, *flags, "-I" + str(ROOT / "tests"), "-c", str(s), "-o", str(o)],
                            capture_output=True, text=True) for s, o in zip(all_sources, objs)]
        results = [job.result() for job in jobs]
    for source, result in zip(all_sources, results):
        if result.returncode:
            print(result.stdout, result.stderr, end="", flush=True)
            raise SystemExit("%s does not compile against %s" % (source.name, tree))
    exe = folder / "mesh_drawid_ir.exe"
    subprocess.run([args.cxx, *flags, *map(str, objs), "-o", str(exe)], check=True)
    return exe


def run(exe, modules):
    out = subprocess.run([str(exe), str(modules)], capture_output=True, text=True, check=True).stdout
    rows = {}
    for line in out.splitlines():
        if line.startswith("MODULE "):
            row = dict(kv.split("=", 1) for kv in line.split()[1:])
            rows[row["name"]] = row
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--headers", type=Path, required=True)
    ap.add_argument("--spirv-val", default="spirv-val")
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--base", type=Path)
    args = ap.parse_args()
    fails = check_sources(ROOT)
    val = shutil.which(args.spirv_val) or args.spirv_val
    with tempfile.TemporaryDirectory(prefix="mesh-drawid-") as tmp:
        tmp = Path(tmp)
        (tmp / "head").mkdir()
        rows = run(build(args, ROOT, tmp / "head"), tmp / "head-modules")
        want = {("drawid-" if d else "plain-") + s for s in SHAPES for d in (False, True)}
        if set(rows) != want:
            fails.append("modules %s, not %s" % (sorted(rows), sorted(want)))
        for name in sorted(rows):
            spv = tmp / "head-modules" / (name + ".spv")
            r = subprocess.run([val, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True)
            print("%s words %s spirv-val %d %s" % (name, rows[name]["words"], r.returncode, (r.stdout + r.stderr).strip()[:300]))
            if r.returncode:
                fails.append("%s: spirv-val failed" % name)
        for s in SHAPES:
            d, p = rows.get("drawid-" + s, {}), rows.get("plain-" + s, {})
            if s == "vertex":
                if d.get("drawindex_builtin") != "1" or d.get("drawparameters") != "1" or d.get("draw_id_member") != "0":
                    fails.append("drawid-vertex: a vertex stage's DrawID is no longer BuiltIn DrawIndex with DrawParameters")
            elif d.get("drawindex_builtin") != "0" or d.get("drawparameters") != "0" or d.get("draw_id_member") != "1":
                fails.append("drawid-%s: not the pushed draw index (BuiltIn DrawIndex %s, DrawParameters %s, member at 76 %s)" %
                             (s, d.get("drawindex_builtin"), d.get("drawparameters"), d.get("draw_id_member")))
            if p.get("draw_id_member") != "0" or p.get("drawindex_builtin") != "0":
                fails.append("plain-%s: a stage that does not load DrawID has its member or builtin" % s)
        if args.base:
            (tmp / "base").mkdir()
            base_rows = run(build(args, args.base.resolve(), tmp / "base"), tmp / "base-modules")
            for s in SHAPES:
                name = "plain-" + s
                same = (tmp / "head-modules" / (name + ".spv")).read_bytes() == (tmp / "base-modules" / (name + ".spv")).read_bytes()
                print("BASE %s byte for byte %s" % (name, "same" if same else "DIFFERENT"))
                if not same:
                    fails.append("%s: not the base's module byte for byte" % name)
            for s in ("task_cs", "mesh_cs", "mesh_only_cs"):
                print("BASE drawid-%s: BuiltIn DrawIndex %s, DrawParameters %s (the base: declared in a GLCompute stage)" %
                      (s, base_rows["drawid-" + s]["drawindex_builtin"], base_rows["drawid-" + s]["drawparameters"]))
    if fails:
        print("\n".join("FAIL: " + f for f in fails))
        sys.exit(1)
    print("PASS: the mesh fallback's stages read a pushed draw index; others unchanged")


if __name__ == "__main__":
    main()
