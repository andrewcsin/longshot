"""A vertex stream bound earlier is not looked up again until its buffer can change.

(SegBind) A stream gathered into the recording's arena (draw()'s seg_vb) is this draw's alone: in the streams loop it is bound and
passed over before vertex_bind_reuse and kept_vb see it, the stream set is never kept while one is (complete && !seg_vertex), and a
draw with one never takes the kept set (seg_vertex || !vertex_set_same). Gathered indices never stay the bound index buffer.

python -I -B tests/test_vertex_bind.py [--cxx g++] [--headers <Vulkan headers>] [--source <tree>]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--headers", "{vulkan_headers}"]   # (draw_key.h includes Vulkan's, for its types)

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--headers", type=Path, help="the Vulkan headers, where the compiler does not find them itself")
    p.add_argument("--source", type=Path, default=ROOT)
    a = p.parse_args()
    tree = a.source.resolve()
    draw = (tree / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    mem = (tree / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
    # (the functions run below are draw_key.h's, which vk_draw.cpp includes: they were cut out of vk_draw.cpp by their text)
    key = (tree / "gpu" / "vk" / "draw_key.h").read_text(encoding="utf-8")
    if '#include "draw_key.h"' not in draw:
        raise SystemExit("vk_draw.cpp does not include draw_key.h: what runs below is not what a draw runs")
    for fn in ("bool vertex_bind_reuse(",):
        if fn in draw or fn not in key:
            raise SystemExit("draw_key.h is not the one place that defines " + fn)
    streams = block(draw, "for (uint32_t b = 0; b < 16; b++)")
    ask = streams.index("vertex_bind_reuse(")
    look = streams.index("gpu_buffer_bind(")
    if ask > look:
        raise SystemExit("vertex streams look the pool up before checking the stream already bound")
    # (SegBind) the gathered streams and indices never reach the caches that outlive the draw
    if "if (seg_vb[b]) {" not in streams:
        raise SystemExit("vertex streams: a stream gathered into the arena is not bound as this draw's own (if (seg_vb[b]))")
    gathered = streams.index("if (seg_vb[b]) {")
    if not (gathered < ask and gathered < streams.index("kept_vb[b] =") and "continue;" in block(streams, "if (seg_vb[b]) {")):
        raise SystemExit("vertex streams: a gathered stream reaches vertex_bind_reuse or kept_vb")
    if "if (complete && !seg_vertex && gpu_bind_stamp() == vstamp) {" not in draw:
        raise SystemExit("vertex streams: the stream set is kept while a stream is gathered (complete && !seg_vertex)")
    if "if (seg_vertex || !vertex_set_same(" not in draw:
        raise SystemExit("vertex streams: a draw with a gathered stream may take the kept stream set")
    if draw.count("if (seg_ib) last_ib.on = false;") != 2:
        raise SystemExit("index buffer: gathered indices stay the bound index buffer (both indexed binds drop last_ib)")
    made = block(mem, "bool mirror_make(Pool& pool) {")
    on = made.index("p->mstate = Pool::MIRROR_ON;")
    if "pools_gen.fetch_add" not in made[on:on + 240]:
        raise SystemExit("a new mirror leaves a remembered vertex buffer pointing at guest memory")
    fixture = f'''#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do {{ if (!(x)) {{ std::fprintf(stderr, "FAIL:%d %s\\n", __LINE__, #x); std::exit(1); }} }} while (0)
#include "draw_key.h"
using namespace mkwvk;
int main() {{
    CHECK(vertex_bind_reuse(0x1000, 64, 3, 0x1000, 64, 3, 1));
    CHECK(!vertex_bind_reuse(0x1000, 64, 4, 0x1000, 64, 3, 1));
    CHECK(!vertex_bind_reuse(0x1000, 32, 3, 0x1000, 64, 3, 1));
    CHECK(!vertex_bind_reuse(0x2000, 64, 3, 0x1000, 64, 3, 1));
    CHECK(!vertex_bind_reuse(0x1000, 64, 3, 0x1000, 64, 3, 0));
    CHECK(!vertex_bind_reuse(0, 64, 3, 0, 64, 3, 1));
    std::printf("PASS: a vertex stream stays bound until the pool's buffer changes\\n");
}}
'''
    with tempfile.TemporaryDirectory(prefix="vertex-bind-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"),
                        *(["-I", str(a.headers)] if a.headers else []), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
