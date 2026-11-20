"""Compile and run the rules of the first uploads prepared on worker threads (gpu/vk/tex_prep.h: which textures, the storage's
hash, an ASTC buffer's layout, the ready ones' room, the first upload's verdict; no game/GPU), and check that the renderer still
announces textures to the workers on the game's thread, takes a prepared one only at a first whole upload and only where the
bytes it reads hash the same, and reads the worker's buffer in the ASTC and CPU routes."""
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
    need(tex, "vk_texture.cpp", ['#include "tex_prep.h"',
                                 'getenv("RX_VK_TEX_PREP")',
                                 "const int v = tex_prep::mode(set ? atoi(e) : -1, usable_cpus());",
                                 "prep_frame(completed);",
                                 "x.serial = t->serial;"])
    # (the upload's hash for ASTC reuse and the workers' are the same function of the storage: the same pieces)
    reuse = block(tex, "bool reuse_upload(Texture& tex, uint64_t total) {")
    need(reuse, "reuse_upload", ["for (uint64_t at = 0; at < total; at += 64ull << 20) {",
                                 "h.add(guest_bytes(tex.gpu + at, n, scratch), n);",
                                 "tex.blocks_hash = h.h | 1;"])
    inner = block(tex, "bool upload_inner(Texture& tex, const Ranges* dirty) {")
    need(inner, "upload_inner", ["if (prep_mode() && !dirty && tex.serial) prep.p = prep_take(tex);",
                                 "const uint64_t h = tex.blocks_hash ? tex.blocks_hash : prep_read_hash(tex, total);",
                                 "if (h == prep.p->hash) prep_astc_in = prep.p.get();",
                                 "const bool astc_ok = tex.astc && (up_route = UP_ASTC, upload_astc_gpu(tex, total, dirty));",
                                 "prep.used = prep.used || prep_astc_used;",
                                 "prep_cpu_upload(*prep.p, tex, total)"])
    # (the CPU route's prepared copies come before anything of the old route is staged)
    if inner.index("prep_cpu_upload(*prep.p, tex, total)") > inner.index("const Staging st = staging("):
        raise SystemExit("upload_inner stages before it looks at the prepared texture")
    astc = block(tex, "bool upload_astc_gpu(Texture& tex, uint64_t total, const Ranges* dirty) {")
    need(astc, "upload_astc_gpu", ["const Prep* const prep = prep_astc_in;","if (prep && !dirty && layers.size() == tex.layers && prep->layers == tex.layers && prep->stride == layer_size &&",
                                   "s = {prep->buffer, 0, prep->map, prep->alloc};",
                                   "const uint64_t from = k0 * stride + lead + off;",
                                   "(lead + off) % dev.props.limits.minStorageBufferOffsetAlignment"])
    cpu = block(tex, "bool prep_cpu_upload(Prep& p, Texture& tex, uint64_t total) {")
    need(cpu, "prep_cpu_upload", ["tex_prep::judge(p.hash, prep_read_hash(tex, total), live_kept)",
                                  "tex_prep::runs_past(*sub, total) && memory_has_shadow(tex.gpu + src_off, total - src_off)",
                                  "if (!host->gpu_ptr(tex.gpu, &avail) || avail < total) {",
                                  "vkCmdCopyBufferToImage(upload_cmd(), p.buffer, tex.image, VK_IMAGE_LAYOUT_GENERAL"])
    if cpu.index("tex_prep::judge(") > cpu.index("vkCmdCopyBufferToImage("):
        raise SystemExit("prep_cpu_upload records its copies before it has judged the bytes")
    make = block(tex, "PrepPtr prep_make(const nvn_tex& t, tex_prep::Kind kind) {")
    need(make, "prep_make", ["std::memcpy(copy.data(), live, total);",
                             "p->hash = tex_prep::hash_storage(total,",
                             "unswizzle_upload(std::span<uint8_t>(p->map + sub.out, sub.out_bytes), std::span<const uint8_t>(copy.data() + sub.src_off, sub.span),",
                             "flush_mapped_range(p->alloc, 0, p->bytes);"])
    # (a call that moves a prepared texture away and reads it in its other arguments: they are evaluated in no set order, and
    # clang made the moved parameter first: a null read at start-up on the first texture prepared)
    for i, line in enumerate(tex.splitlines(), 1):
        if "std::move(p)" in line and "p->" in line:
            raise SystemExit("vk_texture.cpp:%d moves p and reads p-> in the same call: %s" % (i, line.strip()))
    worker = block(tex, "void prep_worker() {")
    need(worker, "prep_worker", ["const int64_t made_ms = p->made_ms;",
                                 "prep_ready.add(t.serial, bytes, made_ms, std::move(p), out);"])
    rel = block(tex, "void prep_release(PrepPtr p, bool used) {")
    need(rel, "prep_release", ["p->value = rec_value;", "prep_retired.push_back(std::move(p));"])
    frame = block(tex, "void prep_frame(uint64_t completed) {")
    need(frame, "prep_frame", ["if (prep_retired[i]->value <= completed) {",
                               "if (!prep_go) prep_go = true, prep_cv.notify_all();"])
    # (the workers make buffers only once the renderer has presented: the game makes textures before the device exists)
    need(block(tex, "void prep_worker() {"), "prep_worker", ["prep_cv.wait(lk, [] { return prep_go && !prep_jobs.empty(); });"])
    made = block(tex, "void texture_prep_made(const nvn_tex* t) {")
    need(made, "texture_prep_made", ["if (kind == tex_prep::Kind::none) return;", "prep_jobs.push_back(*t);",
                                     "prep_pending.insert(t->serial);"])
    gone = block(tex, "void texture_prep_gone(const nvn_tex* t) {")
    # (a finalized texture's job cancelled, or its prepared buffer freed after the lock)
    need(gone, "texture_prep_gone", ["prep_cancelled.insert(t->serial)",
                                     "if (prep_ready.take(t->serial, &p)) prep_n.gone++, out.push_back(std::move(p));"])

    get = block(tex, "Texture* texture_get(const nvn_tex* t, bool for_sampling) {")
    need(get, "texture_get", ["tex->serial = t->serial;"])
    if get.index("tex->serial = t->serial;") > get.index("return texture_touch(tex, for_sampling);"):
        raise SystemExit("texture_get notes the serial after the texture is touched (uploaded)")

    rep = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    created = block(rep, "void texture_created_of(const nvn_tex* t) {")
    need(created, "texture_created_of", ["texture_prep_made(t);"])
    need(block(rep, "void texture_released_of(const nvn_tex* t) {"), "texture_released_of", ["texture_prep_gone(t);"])

    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need(sw, "switches.def", ["SW(RX_VK_TEX_PREP,", "SW(RX_VK_TEX_PREP_MB,", "SW(RX_VK_TEX_PREP_THREADS,"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="tex-prep-") as tmp:
        exe = Path(tmp) / "tex-prep.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_tex_prep.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
