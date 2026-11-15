"""The mesh fallback's records area grows on demand (gpu/vk/mesh_area.h; reports/2026-11-14-mesh-gap.md section 1.3: "corners past the
64 MB area are not drawn"). No game or GPU required.

Runs tests/mesh_area_test.cpp (the growth rule and the allowance), then checks the source:
  - emit_spirv.h: the header's MESH_FALLBACK_AREA_WORD (10) holds the area's words;
  - MeshFallbackEpilogue: a workgroup's fit is that word over its record's words, read from the header, not a constant; a workgroup
    that does not fit adds the words its draw needed (saturated) to the census's MESH_CENSUS_RECORDS_NEED;
  - vk_draw.cpp: both header updates write the set's area words (MeshProvoking: or what a rotated draw's list covers, where fewer);
    fallback_buffers_of sizes the area by
    mesh_area::words_for(mesh_area_need()), grows it only when mesh_area::affordable says the renderer's allowance (vram_usage, the
    unified budget on Apple) holds it, keeps the largest it has otherwise (logged; the cut counted), and the old fixed 128 MB refusal
    is gone; mesh_area_need reads the census's need, invalidated, at most once a frame.

    python -I -B tests/test_mesh_area.py [--cxx c++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def require(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="c++")
    args = ap.parse_args()
    spirv = VK / "eden" / "shader_recompiler" / "backend" / "spirv"
    header = (spirv / "emit_spirv.h").read_text(encoding="utf-8")
    require("constexpr u32 MESH_FALLBACK_AREA_WORD = 10;" in header, "emit_spirv.h: no area word in the header")
    mesh = (spirv / "emit_spirv_mesh.cpp").read_text(encoding="utf-8")
    epilogue = block(mesh, "void MeshFallbackEpilogue(EmitContext& ctx) {")
    require("MESH_FALLBACK_RECORD_WORDS" not in epilogue, "MeshFallbackEpilogue: the fit is still the fixed area's")
    require("ctx.Const(MESH_FALLBACK_AREA_WORD))),\n                                    ctx.Const(words))};" in epilogue and
            "ctx.OpUDiv(ctx.U32[1]," in epilogue, "MeshFallbackEpilogue: the fit is not the header's area words over the record's")
    require("add(MESH_CENSUS_RECORDS_NEED, need, true);" in epilogue and "ctx.Const(0xFFFFFFFFU / words)" in epilogue,
            "MeshFallbackEpilogue: the census's need is not the words needed, saturated")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    require('#include "mesh_area.h"' in draw, "vk_draw.cpp: mesh_area.h not included")
    require(draw.count("(uint32_t)census, (uint32_t)(census >> 32), (uint32_t)rot.area,") == 2 and
            "explicit FallbackRotation(uint64_t area_words) : area(area_words), records(area_words) {}" in draw and
            "r.area = provoking::fallback_area(f.area_words, l.n, words);" in draw,
            "vk_draw.cpp: a header update without the area's words (the set's, or what ProvokingFirst's list covers)")
    buffers = block(draw, "bool fallback_buffers_of(const Program& p, FallbackBuffers*& out) {")
    for part in ("mesh_area::words_for(mesh_area_need())", "vram_usage(&used, &allowed)",
                 "mesh_area::affordable(records + payload, used, allowed)", "records = largest;", "f.area_words = records / 4 - header;"):
        require(part in buffers, "fallback_buffers_of: %s is gone" % part)
    require("128ull << 20" not in buffers, "fallback_buffers_of: the fixed 128 MB refusal is still there")
    need = block(draw, "uint64_t mesh_area_need() {")
    require("invalidate_mapped(c.alloc," in need and "MESH_CENSUS_RECORDS_NEED" in need and "texture_frame_no()" in need,
            "mesh_area_need: not the census's need, invalidated, once a frame")
    with tempfile.TemporaryDirectory(prefix="mesh-area-") as tmp:
        exe = Path(tmp) / "mesh-area"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "mesh_area_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("the mesh fallback's records area grows on demand, within the allowance: ok")


if __name__ == "__main__":
    main()
