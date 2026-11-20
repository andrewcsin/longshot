"""A draw keeps the last program and pipeline when the material has not changed.

The pipeline's side is gpu/vk/draw_key.h's PipeSame, compared whole through gpu/vk/asm/draw.S (assembled here).

python -I -B tests/test_same_draw.py [--cxx g++] [--headers <Vulkan headers>]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--headers", "{vulkan_headers}"]   # (draw_key.h includes Vulkan's, for its types)

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--headers", type=Path, help="the Vulkan headers, where the compiler does not find them itself")
    a = p.parse_args()
    shader = (ROOT / "gpu" / "vk" / "vk_shader.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    prog = block(shader, "bool prog_same(")
    # (the functions run below are draw_key.h's, which vk_draw.cpp includes: they were cut out of vk_draw.cpp by their text)
    key = (ROOT / "gpu" / "vk" / "draw_key.h").read_text(encoding="utf-8")
    if '#include "draw_key.h"' not in draw:
        raise SystemExit("vk_draw.cpp does not include draw_key.h: what runs below is not what a draw runs")
    for fn in ("bool pipe_same(", "struct PipeSame {"):
        if fn in draw or fn not in key:
            raise SystemExit("draw_key.h is not the one place that defines " + fn)
    choose = block(shader, "const Program* program_for(")
    if choose.index("prog_same(") > choose.index("picks[") :
        raise SystemExit("program_for hashes the inputs before checking the last answer")
    pipes = block(draw, "PipeEntry* graphics_pipeline(")
    if pipes.index("pipe_same(") > pipes.index("mine.find("):
        raise SystemExit("graphics_pipeline hashes the key before checking the last pipeline")
    fixture = f'''#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do {{ if (!(x)) {{ std::fprintf(stderr, "FAIL:%d %s\\n", __LINE__, #x); std::exit(1); }} }} while (0)
#include "draw_key.h"
using namespace mkwvk;
{prog}
int main() {{
    uint32_t va[16]{{}}, vb[16]{{}};
    uint8_t ct[8]{{}}, cu[8]{{}};
    va[3] = 7; vb[3] = 7; ct[1] = 2; cu[1] = 2;
    CHECK(prog_same(1, 5, 9, 3, 4, 8, 2, va, ct, 1, 5, 9, 3, 4, 8, 2, vb, cu));
    CHECK(!prog_same(1, 5, 9, 3, 4, 8, 2, va, ct, 1, 5, 9, 99, 4, 8, 2, vb, cu));
    CHECK(!prog_same(1, 5, 9, 3, 4, 8, 2, va, ct, 1, 5, 9, 3, 4, 1, 2, vb, cu));
    cu[1] = 3;
    CHECK(!prog_same(1, 5, 9, 3, 4, 8, 2, va, ct, 1, 5, 9, 3, 4, 8, 2, vb, cu));
    PipeSame pa{{}};   // (what a pipeline was built from: compared whole)
    pa.prog = 1, pa.variant = 2, pa.topo = 3, pa.samples = 4, pa.n = 1, pa.depth = 5, pa.nvattr = 6, pa.blend_en = 7, pa.chmask = 8;
    pa.poly = 9, pa.clamp = 0, pa.a2c = 1, pa.formats[0] = 9, pa.vattr[3] = 7, pa.div[1] = 4, pa.blend[0] = 11;
    PipeSame pb = pa;
    CHECK(pipe_same(pa, pb));
    pb.variant = 99;
    CHECK(!pipe_same(pa, pb));
    pb.variant = 2, pb.formats[0] = 10;
    CHECK(!pipe_same(pa, pb));
    pb.formats[0] = 9, pb.a2c = 0;
    CHECK(!pipe_same(pa, pb));
    pb.a2c = 1, pb.blend[7] = 1;   // (the key's last word)
    CHECK(!pipe_same(pa, pb));
    pb.blend[7] = 0;
    CHECK(pipe_same(pa, pb));
    std::printf("PASS: the same material keeps its program and pipeline\\n");
}}
'''
    with tempfile.TemporaryDirectory(prefix="same-draw-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        kernel = Path(tmp) / "draw.o"   # (pipe_same compares through gpu/vk/asm/draw.S: tests/test_asm_draw.py)
        subprocess.run([a.cxx, "-c", str(ROOT / "gpu" / "vk" / "asm" / "draw.S"), "-o", str(kernel)], check=True)
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"),
                        *(["-I", str(a.headers)] if a.headers else []), str(cpp), str(kernel), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
