"""The counts and sizes a recording hands the replay, bounded (the renderer process plan's section 9, rows 6 and 7):
gpu/vk/record_bounds.h built with tests/record_bounds_test.cpp (with the renderer's copy of host/nvn_layout.c), once more
under ASan and UBSan where clang has them, and run:
- a draw's negative count, first vertex or base instance, an index type past NVN's three, an indirect draw's negative
  count or stride, a stride not a multiple of 4 or past 64 KB: refused;
- a texture's sides, levels and samples within NVN's limits and its storage under 4 GB, else no layout; for a sane one the
  layout is the host's, to the byte;
- a compute program's workgroup sides, invocations and shared memory capped at the device's limits (compute_caps), as
  vk_shader.cpp's parse_code reads them from the game's control section.
Then reads that the renderer uses them where the stream reaches it: vk_draw.cpp's draw() checks the arguments before
anything else is done with them; vk_texture.cpp's create(), texture_read_texels and texture_released and vk_replay.cpp's
tex_pages_add build the layout from the description and read no nvn_tex.L.

    python -I -B tests/test_record_bounds.py [--cxx g++]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def fail(why):
    raise SystemExit("FAIL: " + why)


def sources():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    body = block(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    head = body.split("mesh_indirect_convert(cmd, d);", 1)[0]
    if "draw_args_check(d)" not in head:
        fail("vk_draw.cpp draw() no longer checks the draw's arguments before it uses them (draw_args_check)")
    for name, text, start in (("create", tex, "Texture* create(const Key& key, const nvn_tex* t,"),
                              ("texture_read_texels", tex, "void texture_read_texels(const nvn_tex* t,"),
                              ("texture_released", tex, "void texture_released(const nvn_tex* t) {"),
                              ("tex_pages_add", replay, "void tex_pages_add(const nvn_tex* t, int d) {")):
        code = block(text, start)
        if "tex_layout_of(" not in code:
            fail(name + " no longer builds the texture's layout from its description (tex_layout_of)")
        if "t->L" in code.replace("t->L;", "").replace("host's t->L", ""):
            fail(name + " reads the host's layout (t->L), which a hijacked game writes when the renderer is split")


def shader_caps():
    """vk_shader.cpp's parse_code caps a compute program's workgroup and shared memory (compute_caps) as it reads them"""
    code = block((ROOT / "gpu/vk/vk_shader.cpp").read_text(encoding="utf-8"), "Code parse_code(const uint8_t* ctl, const std::vector<uint8_t>& area, uint64_t key) {")
    at = code.find("std::memcpy(&c.shared_memory, ctl + 0x64, 4);")
    if at < 0 or "compute_caps(c.local, c.shared_memory," not in code[at:at + 800]:
        fail("parse_code no longer caps the control section's workgroup and shared memory at the device's limits (compute_caps)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    sources()
    shader_caps()
    compiler = shutil.which(args.cxx)
    if not compiler:
        fail("C++ compiler not found: " + args.cxx)
    builds = [[compiler]]
    clang = shutil.which("clang++")
    if clang:
        builds.append([clang, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
    with tempfile.TemporaryDirectory(prefix="record-bounds-") as temporary:
        for i, cc in enumerate(builds):
            exe = Path(temporary) / ("t%d" % i)
            r = subprocess.run(cc + ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT),
                                     str(ROOT / "tests/record_bounds_test.cpp"), "-o", str(exe)],
                               capture_output=True, text=True, timeout=300)
            if r.returncode:
                if i:   # (a clang without its sanitizers' runtimes: the plain build stands)
                    print("(sanitizers skipped: %s)" % r.stderr.strip().splitlines()[-1:])
                    continue
                fail("the compile:\n" + r.stdout + r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                fail("the check exited %d" % r.returncode)
    print("PASS: draws' counts and textures' descriptions bounded; the layout built from the description, never the host's")


if __name__ == "__main__":
    main()
