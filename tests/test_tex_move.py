"""Compile and run the rules of a texture the game's heap compaction moved (gpu/vk/tex_move.h: what makes a move, the bytes'
samples, the moves noted, confirmed and judged; no game/GPU), and check that the renderer still notes moves on the game's thread,
confirms them at the registration in the replay's order and lets the first draw take the image under the new storage."""
import argparse
import subprocess
import tempfile
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def need(src, what, needles):
    for needle in needles:
        if needle not in src:
            raise SystemExit("%s no longer has: %s" % (what, needle))


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    need(tex, "vk_texture.cpp", ['#include "tex_move.h"',
                                 'getenv("RX_VK_TEX_MOVE")',
                                 "if (it == textures.end() && !(tex = move_take(k, t))) {",
                                 "if (frame_no % 600 == 0) move_log();"])
    take = block(tex, "Texture* move_take(const Key& k, const nvn_tex* t) {")
    need(take, "move_take", ["tex_move::judge(&h, s,",
                             "texture_dirty(*src, src->upload_gen, written)",
                             "wrote_regions::any(src->gpu, src->gpu + src->guest_size)",
                             "wrote_regions::any(t->gpu, t->gpu + src->guest_size)",
                             "auto node = textures.extract(it);",
                             "node.key() = k;",
                             "by_gpu.erase(a);",
                             "by_gpu.emplace(src->gpu, src);",
                             "gpu_wrote.forget(src->id, was, was + src->guest_size);",
                             "gpu_wrote.watch(src->id, src->gpu, src->gpu + src->guest_size);",
                             "reuse_drop(*src);",
                             "src->guest = host->gpu_guest(t->gpu);",
                             "src->upload_gen = memory_generation();",
                             "memory_note_texture_upload(src->gpu, src->guest_size);",
                             "move_hints.erase(t->serial);"])
    if "destroy_gen++" in take:
        raise SystemExit("move_take bumps destroy_gen: every binding would be looked up again at each move")
    init = block(tex, "void texture_move_initialized(const nvn_tex* t) {")
    need(init, "texture_move_initialized", ["fin != t", "tex_move::same_texture(mv_fin, *t)", "tex_move::samples_match(p, q, n)",
                                            "std::memcmp(p, q, (size_t)n) == 0", "move_hints.add(t->serial, mv_fin.gpu, mv_fin.serial);"])
    reg = block(tex, "void texture_move_registered(uint64_t prev_serial, const nvn_tex* now) {")
    need(reg, "texture_move_registered", ["old.gpu = from_gpu;", "textures.find(key_for(&old, fi, bpb))",
                                          "tex_move::confirm(move_hints, now->serial, prev_serial, img)"])
    get = block(tex, "Texture* texture_get(const nvn_tex* t, bool for_sampling) {")
    need(get, "texture_get", ["const Key k = key_for(t, fi, bpb);"])

    rep = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need(block(rep, "void texture_released_of(const nvn_tex* t) {"), "texture_released_of", ["texture_move_finalized(t);"])
    need(block(rep, "void texture_created_of(const nvn_tex* t) {"), "texture_created_of", ["texture_move_initialized(t);"])
    need(rep, "vk_replay.cpp", ["const bool moved = texture_move_wanted(j.tex.serial);",
                                "const bool had = moved && texture_of(j.id, &prev, &prev_view, &prev_has_view);",
                                "texture_move_registered(had ? prev.serial : 0, &j.tex);"])
    # (the registration's confirmation reads the slot before it is registered again, and confirms after, under the replay's lock)
    i_prev = rep.index("const bool had = moved && texture_of(j.id")
    i_reg = rep.index("register_texture_copy(j.id, j.tex, j.has_view ? &j.view : nullptr);", i_prev)
    i_conf = rep.index("texture_move_registered(had ? prev.serial : 0, &j.tex);", i_reg)
    if not (i_prev < i_reg < i_conf) or "std::lock_guard lk(replay_mu);" not in rep[i_reg:i_conf]:
        raise SystemExit("the move's confirmation is no longer: the slot read, registered, confirmed under replay_mu")

    # (the host: a moved texture's packaged data is its own storage, not copied onto itself, with the switch only)
    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    init_host = block(nvn, "NV(nvnTextureInitialize) {")
    need(init_host, "nvnTextureInitialize", ['getenv("RX_VK_TEX_MOVE")',
                                             "b->pkg_data && same_skip && o->gpu && o->gpu < VBASE && b->pkg_data == o->gpu",
                                             "} else if (b->pkg_data) {",
                                             "nvn_gpu_write(o->gpu, gw(b->pkg_data, o->L.size), o->L.size)"])

    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need(sw, "switches.def", ["SW(RX_VK_TEX_MOVE,"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="tex-move-") as tmp:
        exe = Path(tmp) / "tex-move.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_tex_move.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
