"""The world light grid (gpu/vk/rt_light_grid.h, shaders/rt_lights.glsl rt_grid_*, vk_rt_emitters.cpp grid_frame, vk_rt_lights.cpp): the pure part built as C++ and run on invented lights
(tests/test_rt_light_grid.cpp: a light found from every cell its sphere touches and none other, the choice of an overflowing cell the same whatever the order, collisions, the fades and
when the grid is rebuilt, the cost of a thousand lights), and, read from the sources, that the shader's hash, key words and look-up are the C++'s, that the lamps shader walks the grid cell
of the pixel's world position and not a camera's list, that the buffer's upload is the layout's, and that the switches and the status line are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_light_grid.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_light_grid.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_light_grid.cpp"), "-o", str(exe)], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_light_grid.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_light_grid.cpp failed:\n" + r.stderr + r.stdout)
    cost = [l for l in r.stdout.splitlines() if l.startswith("build ")]

    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    glsl = (VK / "shaders" / "rt_lights.glsl").read_text(encoding="utf-8")
    lamps = (VK / "shaders" / "rt_show_lamps.comp").read_text(encoding="utf-8")
    emitters = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    show = (VK / "vk_rt_show.cpp").read_text(encoding="utf-8")

    # 1. the shader's arithmetic is the C++'s: the hash's constants and steps, the key words, the probe loop, the cell
    for text in ("73856093u", "19349663u", "83492791u", "0x7feb352du"):
        need(text in grid and text in glsl, "the hash constant " + text + " is not the same in the C++ and the shader")
    need("h ^= h >> 16;" in grid and "h ^= h >> 16;" in glsl and "h ^= h >> 15;" in grid and "h ^= h >> 15;" in glsl and "h *= 0x7feb352du;" in grid and "h *= 0x7feb352du;" in glsl,
         "the hash's steps differ")
    need("(static_cast<uint32_t>(x) & 0xffffu) | (static_cast<uint32_t>(y) & 0xffffu) << 16" in grid and "(uint(c.x) & 0xffffu) | (uint(c.y) & 0xffffu) << 16" in glsl and
         "(static_cast<uint32_t>(z) & 0xffffu) | 0x10000u" in grid and "(uint(c.z) & 0xffffu) | 0x10000u" in glsl, "the key's words differ")
    need("hash_cell(x, y, z) & (size - 1)" in grid and "rt_grid_hash(c) & (size - 1u)" in glsl and "at = (at + 1) & (size - 1)" in grid and "at = (at + 1u) & (size - 1u)" in glsl and
         "probe < g.head[6]" in grid and "probe < rt_grid[6]" in glsl, "the probing differs")
    need("static_cast<int32_t>(std::floor(v * inv_cell))" in grid and "ivec3(floor(p * inv_cell))" in glsl, "the cell of a point differs")
    need("const uint w = 8u + i * 20u;" in glsl and "kHeadWords = 8, kLightWords = 20, kBucketWords = 4" in grid and "rt_grid[4] + at * 4u" in glsl and "rt_grid[5] + rt_grid[b + 2u]" in glsl,
         "the buffer's layout differs between the C++ and the shader")
    need(len(re.findall(r"uintBitsToFloat\(rt_grid\[w", glsl)) == 18, "the shader's light record is not read word by word")
    need("#ifdef RT_GRID_BINDING" in glsl and "#define RT_GRID_BINDING 4" in lamps, "the grid is not declared where the pass binds it")

    # 2. the lamps shader finds the lights from the pixel's world position, not from a camera's list; the marks go over every light
    need("const uvec2 cell = rt_grid_cell(P);" in lamps and "for (uint j = 0u; j < cell.y; j++) total += lamp_light(rt_grid_light(rt_grid[cell.x + j]), P, N);" in lamps and
         "rt_grid_count()" in lamps, "the lamps shader does not walk the pixel's cell and the marks do not go over every light")
    body = lamps[lamps.index("const uvec2 cell = rt_grid_cell(P);") - 400:lamps.index("const uvec2 cell = rt_grid_cell(P);") + 200]
    need("pc.eye" not in body.split("rt_grid_cell")[1], "the grid walk reads the camera")
    need("layout(binding = 5, std430) readonly buffer AlphaTable" in lamps and "layout(binding = 6, std430) readonly buffer AlphaBits" in lamps, "the ALPHA build's buffers are after the grid's")

    # 3. the host: the grid is a buffer of its own, uploaded when the grid or the lights changed, the game's lamps a short list; no ranking by the camera
    need("emitters::grid_frame(S.lamps, io);" in lights and "update_words(cmd, S.grid_buffer, io.head[4], io.table.data(), io.table.size());" in lights and
         "update_words(cmd, S.grid_buffer, io.head[5], io.indices.data(), io.indices.size());" in lights and "update_words(cmd, S.grid_buffer, 8, io.lights.data()" in lights and
         "out.grid = S.grid_buffer" in lights, "lights(): the grid's upload is not the layout's")
    need("rt_emitters::plan(" not in lights and "emitters::pick(" not in lights and "view()" not in lights, "lights(): the lights we make are still chosen for the camera")
    need("view()" not in emitters[emitters.index("void grid_frame("):emitters.index("uint64_t grid_bytes()")], "grid_frame reads the camera")
    need("S.book.update(eligible, look::emitter_values(opts.rt_look), dt, tuning(), rt_emitters::relative_cutoff(S.live.relcut, S.scene_light));" in emitters and "S.list.eligible(lamps, eligible, &S.last_rank);" in emitters, "grid_frame: the book is not fed the eligible lights with the live gain")
    need("S.grid_frame != frame" in emitters, "grid_frame: not once a frame")
    need("w.storage_buffer(list.grid);" in show and "kBuffer, kBuffer};" in show, "show: the grid's buffer is not bound after the game's lamps")

    # 4. the window: a light's contribution goes to 0 smoothly at its range (no step)
    glsl_att = glsl[glsl.index("float rt_light_attenuation"):]
    need("float x = d * l.inv_range;" in glsl_att and "float win = clamp(1.0 - x * x * x * x, 0.0, 1.0);" in glsl_att and "win *= win;" in glsl_att,
         "the window (1 - (d / range)^4)^2 is not the lamps' own: its value and its slope are 0 at the range")

    # 5. written down
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("## Light grid" in docs, "docs/ray-tracing.md has no section on the light grid")
    for name in ("RX_VK_RT_GRID_CELL", "RX_VK_RT_GRID_PER_CELL", "RX_VK_RT_GRID_LIGHTS", "RX_VK_RT_LIGHT_FADE", "vk: rt emitters: the light grid:"):
        need(name in docs, "docs/ray-tracing.md does not list " + name)
    need('"vk: rt emitters: the light grid:' in emitters and "S.book.take_stats()" in emitters, "the status line's grid line is gone")
    print("PASS rt light grid: found from every cell touched and none other, the cell's choice independent of the order, collisions, fades and rebuilds, the shader's arithmetic the C++'s, the "
          "pixel's cell and not the camera's, the upload, documented; " + ("; ".join(cost) if cost else "no cost line"))


if __name__ == "__main__":
    main()
