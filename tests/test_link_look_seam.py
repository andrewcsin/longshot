"""Compile and run Link's colours at upload (gpu/vk/link_look.cpp: the choice, the recipe table, the recoloured copy a texture's upload takes; no game, no GPU),
and check that vk_texture.cpp still lays that copy over the guest's bytes only while an upload runs, never writes the game's memory, takes the CPU route for such a
texture, never lists it for reuse, and makes it again when the choice moves."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    for needle in ('#include "link_look_upload.h"',
                   "const uint8_t* guest_bytes_read(uint64_t gpu, uint64_t n, std::vector<uint8_t>& scratch) {",
                   "const uint8_t* guest_bytes(uint64_t gpu, uint64_t n, std::vector<uint8_t>& scratch) {",
                   "if (!link_look::overlaps(gpu, n)) return p;",
                   "if (p != scratch.data()) scratch.assign(p, p + n);",
                   "link_look::overlay(gpu, scratch.data(), n);",
                   "struct LookScope { ~LookScope() { link_look::end(); } } look_scope;",
                   "link_look::Hit look_begin(const Texture& tex, uint64_t total, bool partial, std::vector<uint8_t>& scratch) {",
                   "if (!link_look::wanted(total, tex.d.width, tex.d.height)) return {};",
                   "return link_look::begin(up, guest_bytes_read(tex.gpu, total, scratch));",
                   "const link_look::Hit look = look_begin(tex, total, dirty != nullptr, look_scratch);",
                   "tex.look_gen = look.hit ? look.generation : 0;",
                   "if (!look.hit && !dirty && !tex.uploaded && reuse_upload(tex, total)) return up_route = UP_ASTC, true;",
                   "if (!look.overlay && !(tex.gpu < (1ull << 40) && memory_has_shadow(tex.gpu, total)) && upload_unswizzle_gpu(tex, total, dirty))",
                   "if (!look.overlay && upload_all_zero(tex, total, dirty, widen_from != 0)) return true;",
                   "&& !look.overlay;",
                   "link_look::overlay(tex.gpu + from, scratch.data(), total - from);",
                   "const bool look_remake = tex->uploaded && link_look::stale(tex->look_gen) && !tex->gpu_written && !tex->released;",
                   "const bool partial = !gpu_dirty && !look_remake && tex->uploaded && !tex->gpu_written && !tex->released;",
                   "if (tex->uploaded && !gpu_dirty && !look_remake && !texture_dirty(*tex, since, dirty)) return tex;"):
        if needle not in tex:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)
    # (the overlay is a copy: guest_bytes_read is the one that returns the guest's memory in place, and nothing writes through it)
    if tex.count("link_look::overlay(") != 2:
        raise SystemExit("vk_texture.cpp lays the overlay in a different number of places than the two the check knows (guest_bytes, the scratch read of a texture's rows)")
    header = (ROOT / "gpu/vk/vk_texture.h").read_text(encoding="utf-8")
    if "uint32_t look_gen = 0;" not in header:
        raise SystemExit("vk_texture.h: a Texture no longer keeps the choice it was made under (look_gen)")
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    for needle in ('#include "link_look_upload.h"', 'link_look::set_recipes_path(game_folder_path() + "look/recipes.txt");'):
        if needle not in main:
            raise SystemExit("vk_main.cpp no longer has: " + needle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="link-look-seam-") as tmp:
        exe = Path(tmp) / "link-look-seam"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-pthread", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_link_look_seam.cpp"),
                        str(ROOT / "gpu/vk/link_look.cpp"), str(ROOT / "gpu/vk/coop_look_paint.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
