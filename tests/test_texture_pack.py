"""Texture packs replaced at upload, the renderer's side (gpu/vk/texture_pack.h; docs/dev/reference/architecture.md#texture-packs-replace-at-upload).

Compiles and runs tests/test_texture_pack.cpp: the two-stage lookup (a signature for each replaced size near the storage's,
the full XXH64 only on a candidate, an ASTC upload's own hash used as it is, S5's slack), the override's lifetime (it goes
when the GPU writes the texture or its storage is uploaded again; only a sampled view of the whole texture takes it) and the
cache of the pack's images. Then the same numbers three ways: the C++ header's, nx2/texture_index.py's (the index the build
writes) and host/texture_packs.c's (what the host gives the renderer) must agree on the same bytes, across a 64 MB piece.
Then vk_texture.cpp's call sites, by their text. No game data: every byte here is made up.

    python -I tests/test_texture_pack.py [--cxx g++] [--cc gcc]
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import texture_index  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++", "--cc", "gcc"]

HOST_HASHES = r"""
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "texture_packs.h"
void hos_log(const char *f, ...) { (void)f; }
void hos_log_at(int l, const char *f, ...) { (void)l, (void)f; }
uint8_t *hos_zs_read(const char *p, size_t *n, size_t l) { (void)p, (void)n, (void)l; return NULL; }
int hos_mods_romfs(const char *r, char *o, size_t c) { (void)r, (void)o, (void)c; return 0; }
int modrt_content_root(const char *i, const char *p, char *o, size_t c) { (void)i, (void)p, (void)o, (void)c; return 0; }
const char *hos_romfs_dir;
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) return 2;
    printf("%016llx %016llx\n", (unsigned long long)texture_pack_full_hash(b, (uint64_t)n),
           (unsigned long long)texture_pack_signature(b, (uint64_t)n));
    return 0;
}
"""


def check_source():
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    for needle in ('#include "texture_pack.h"',
                   "if (tex.pack && !texture_pack::keeps(tex.gpu_written, dirty || tex.uploaded)) pack_detach(tex,",
                   "pack_first_upload(tex, total);   // (texture packs: the hash just made is the full one",
                   "texture_pack::lookup(pack_table, total, tex.astc ? tex.blocks_hash : 0, read, bytes, &c)",
                   "pack_frame();"):
        if needle not in src:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)
    upload = block(src, "bool upload_inner(Texture& tex, const Ranges* dirty) {")
    if upload.index("pack_detach(tex,") > upload.index("reuse_upload(tex, total)"):
        raise SystemExit("upload_inner must take the override away before the upload's other paths return")
    if "} else if (!dirty && !tex.uploaded) {\n        pack_first_upload(tex, total);" not in upload:
        raise SystemExit("upload_inner no longer looks up a non-ASTC texture's first whole upload")
    reuse = block(src, "bool reuse_upload(Texture& tex, uint64_t total) {")
    if reuse.index("pack_first_upload(tex, total);") < reuse.index("tex.blocks_hash = h.h | 1;") or \
            reuse.index("pack_first_upload(tex, total);") > reuse.index("if (tex.sparse"):
        raise SystemExit("reuse_upload must look a texture up right after its blocks are hashed, before it can return")
    written = block(src, "void texture_written(Texture* tex, const char* why) {")
    if "pack_detach(*tex" not in written or written.index("pack_detach(*tex") > written.index("tex->gpu_written = true;"):
        raise SystemExit("texture_written must take the override away when the GPU writes the texture")
    if "pack_detach(*tex, nullptr);" not in block(src, "void forget_gpu(Texture* tex) {"):
        raise SystemExit("forget_gpu must give the pack's image back when a texture goes")
    view = block(src, "VkImageView texture_view(Texture* tex, const nvn_tex* t, const nvn_view* v, VkImageViewType type, ViewUse use,")
    sample = block(view, "    if (use == ViewUse::Sample) {")
    if "pack_view(tex, type, f, cm, level0, nlevels, layer0, nlayers, format_out)" not in sample:
        raise SystemExit("texture_view must use the override in sampled views only")
    if view.count("pack_view(") != 1:
        raise SystemExit("texture_view uses the override outside its sampled views")
    on = block(src, "bool pack_on() {")
    if "host->version < 40" not in on or "!host->texture_replacement(0, &r)" not in on:
        raise SystemExit("pack_on must answer false, asking nothing more, when the host has no pack")
    frame = block(src, "void pack_frame() {")
    if frame.index("pack_on()") > frame.index("pack_images.trim"):
        raise SystemExit("pack_frame must do nothing with no pack")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    if "#define MKWVK_API_VERSION 38" not in api and "texture_replacement" in api:
        raise SystemExit("vk_api.h: MkwVkHost grew without an MKWVK_API_VERSION bump")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="texture-pack-") as tmp:
        tmp = Path(tmp)
        exe = tmp / "texture-pack"
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_texture_pack.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        host = tmp / "host-hashes"
        (tmp / "host.c").write_text(HOST_HASHES, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host"),
                        str(tmp / "host.c"), str(ROOT / "host" / "texture_packs.c"), str(ROOT / "host" / "png_decode.c"),
                        str(ROOT / "host" / "posix" / "win32_posix.c"), str(ROOT / "third_party" / "miniz" / "miniz.c"),
                        "-I", str(ROOT / "third_party" / "miniz"), "-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS",
                        "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO", "-DMINIZ_NO_TIME", "-o", str(host), "-lpthread", "-ldl"], check=True)
        rng = random.Random(5)
        sizes = [0, 1, 31, 32, 33, 63, 64, 65, 100, 4096, 177152, (64 << 20) + 33]
        for n in sizes:
            data = bytes(rng.getrandbits(8) for _ in range(min(n, 1 << 16))) * (n // (1 << 16) + 1)
            data = data[:n]
            f = tmp / ("d%d.bin" % n)
            f.write_bytes(data)
            full, sig, ahead, blocks = (int(x, 16) for x in subprocess.run([str(exe), "hashes", str(f)], check=True,
                                                                           capture_output=True, text=True).stdout.split())
            hfull, hsig = (int(x, 16) for x in subprocess.run([str(host), str(f)], check=True, capture_output=True,
                                                               text=True).stdout.split())
            pfull, psig = texture_index.full_hash(data), texture_index.signature(n, data)
            if not (full == blocks == hfull == pfull):
                raise SystemExit("FAIL: %d bytes: the full hash differs: header %x, reuse_upload %x, host %x, index %x" % (
                    n, full, blocks, hfull, pfull))
            if not (sig == ahead == hsig == psig):
                raise SystemExit("FAIL: %d bytes: the signature differs: header %x, texture_ahead %x, host %x, index %x" % (
                    n, sig, ahead, hsig, psig))
            f.unlink()
    print("texture pack: ok")


if __name__ == "__main__":
    main()
