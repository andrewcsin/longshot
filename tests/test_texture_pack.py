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
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import texture_index  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++", "--cc", "gcc"]

HOST_HASHES = r"""
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "texture_packs.h"
#include "../gpu/vk/vk_api.h"
void hos_log(const char *f, ...) { (void)f; }
void hos_log_at(int l, const char *f, ...) { (void)l, (void)f; }
uint8_t *hos_zs_read(const char *p, size_t *n, size_t l) { (void)p, (void)n, (void)l; return NULL; }
uint8_t *hos_zs_read_prefix(const char *p, size_t w, size_t *n, uint64_t *t) { (void)p, (void)w, (void)n, (void)t; return NULL; }
int hos_romfs_resolve(const char *r, char *o, size_t c) { (void)r, (void)o, (void)c; return 0; }
int modrt_content_root(const char *i, const char *p, char *o, size_t c) { (void)i, (void)p, (void)o, (void)c; return 0; }
struct ModRtUpscale;   /* (host/modapi/recipes.c's upscale recipes: none here) */
int modrt_upscale_recipe(const char *i, struct ModRtUpscale *o) { (void)i, (void)o; return 0; }
int modrt_upscale_match(const struct ModRtUpscale *u, const char *f, const char *n) { (void)u, (void)f, (void)n; return 0; }
mkwvk_texture_decode_fn rx_texture_decoder(int *later) { *later = 0; return NULL; }   /* (rx_backend.c's: no recipe here) */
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

LIFETIME = r"""
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "texture_pack.h"
using namespace mkwvk;
// (the Vulkan and NVN names the cut code uses, with Vulkan's values: the ASTC formats' sRGB ones are the odd ones after 4x4)
enum VkFormat {
    VK_FORMAT_UNDEFINED = 0, VK_FORMAT_R4G4B4A4_UNORM_PACK16 = 2, VK_FORMAT_R5G6B5_UNORM_PACK16 = 4,
    VK_FORMAT_B5G6R5_UNORM_PACK16 = 5, VK_FORMAT_A1R5G5B5_UNORM_PACK16 = 8, VK_FORMAT_R8_UNORM = 9, VK_FORMAT_R8G8_UNORM = 16,
    VK_FORMAT_R8G8B8A8_UNORM = 37, VK_FORMAT_R8G8B8A8_SRGB = 43, VK_FORMAT_B8G8R8A8_UNORM = 44, VK_FORMAT_B8G8R8A8_SRGB = 50,
    VK_FORMAT_A8B8G8R8_UNORM_PACK32 = 51, VK_FORMAT_A8B8G8R8_SRGB_PACK32 = 57, VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64,
    VK_FORMAT_R8_UINT = 13, VK_FORMAT_R16G16B16A16_SFLOAT = 97, VK_FORMAT_D32_SFLOAT = 126,
    VK_FORMAT_BC1_RGB_UNORM_BLOCK = 131, VK_FORMAT_BC1_RGB_SRGB_BLOCK = 132, VK_FORMAT_BC1_RGBA_UNORM_BLOCK = 133,
    VK_FORMAT_BC1_RGBA_SRGB_BLOCK = 134, VK_FORMAT_BC2_UNORM_BLOCK = 135, VK_FORMAT_BC2_SRGB_BLOCK = 136,
    VK_FORMAT_BC3_UNORM_BLOCK = 137, VK_FORMAT_BC3_SRGB_BLOCK = 138, VK_FORMAT_BC4_UNORM_BLOCK = 139,
    VK_FORMAT_BC4_SNORM_BLOCK = 140, VK_FORMAT_BC5_UNORM_BLOCK = 141, VK_FORMAT_BC6H_UFLOAT_BLOCK = 143,
    VK_FORMAT_BC7_UNORM_BLOCK = 145, VK_FORMAT_BC7_SRGB_BLOCK = 146, VK_FORMAT_ASTC_4x4_UNORM_BLOCK = 157,
    VK_FORMAT_ASTC_4x4_SRGB_BLOCK = 158, VK_FORMAT_ASTC_8x6_UNORM_BLOCK = 169, VK_FORMAT_ASTC_8x6_SRGB_BLOCK = 170,
    VK_FORMAT_ASTC_12x12_SRGB_BLOCK = 184, VK_FORMAT_A4B4G4R4_UNORM_PACK16 = 1000340001
};
enum VkComponentSwizzle { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE,
                          VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A };
struct VkComponentMapping { VkComponentSwizzle r, g, b, a; };
enum { NVN_TEXTURE_SWIZZLE_ZERO, NVN_TEXTURE_SWIZZLE_ONE, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_B,
       NVN_TEXTURE_SWIZZLE_A };
struct PackImage {
    uint64_t hash = 0;
    int index = -1;
    std::atomic<int> state{0};
    int users = 0;
    uint64_t bytes = 0, last_frame = 0, last_value = 0;
    bool busy() const { return state == 0 || state == 1; }
};
struct Texture { PackImage* pack = nullptr; uint64_t last_value = 0, gpu = 0x1000; uint32_t id = 1; };
std::mutex pack_mu;
texture_pack::Images<PackImage> pack_images;
std::deque<PackImage*> pack_queue;
std::condition_variable pack_cv;
std::atomic<uint64_t> pack_generation{1};
uint64_t rec_value = 0, frame_no = 0;
int64_t pack_dropped = 0, pack_attached = 0;
int logged = 0;
void logf(const char*, ...) { logged++; }
@@CUT@@
static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), failures++;
}
static bool same(VkComponentMapping m, VkComponentSwizzle r, VkComponentSwizzle g, VkComponentSwizzle b, VkComponentSwizzle a) {
    return m.r == r && m.g == g && m.b == b && m.a == a;
}
int main() {
    // ---- attaching: one image per hash, decoded once, none for an image that could not be read ----
    Texture a, b, c;
    {
        std::lock_guard lk(pack_mu);
        expect(pack_attach(a, {7, 1, 100, 0}) && a.pack && a.pack->users == 1, "the first texture with those bytes gets an image");
        expect(pack_queue.size() == 1, "...queued for decoding");
        expect(pack_attach(b, {7, 1, 100, 0}) && b.pack == a.pack && a.pack->users == 2, "a second one shares it");
        expect(pack_queue.size() == 1, "...decoded once");
        a.pack->state = PACK_FAILED;
        expect(!pack_attach(c, {7, 1, 100, 0}) && !c.pack && a.pack->users == 2, "an image that could not be read: no override");
        a.pack->state = PACK_READY;
    }
    // ---- detaching: the image may still be read by what recorded it, and the resolved views go stale ----
    PackImage* img = a.pack;
    img->last_value = 5, a.last_value = 30, rec_value = 20, frame_no = 77;
    const uint64_t gen = pack_generation;
    pack_detach(a, "test");
    expect(!a.pack && img->users == 1, "detach: the texture lets go of it");
    expect(img->last_value == 30, "detach: the image lives as long as the texture's last use");
    expect(pack_generation != gen, "detach: the draws' resolved views go stale (else a freed image stays bound)");
    expect(img->last_frame == 77, "detach: stamped with the frame, for the oldest-first trim");
    b.last_value = 3;
    pack_detach(b, nullptr);
    expect(img->last_value == 30 && img->users == 0, "detach: never earlier than the recording now (rec_value) nor than before");
    rec_value = 40;
    PackImage* again = nullptr;
    {
        std::lock_guard lk(pack_mu);
        if (pack_attach(c, {7, 1, 100, 0})) again = c.pack;
    }
    pack_detach(c, nullptr);
    expect(again == img && img->last_value == 40, "detach: the recording that used it last");
    pack_detach(c, "twice");
    expect(img->users == 0, "detach without an override does nothing");

    // ---- the formats an override stands for, and how many channels each has ----
    struct { VkFormat f; int kind, channels; const char* what; } formats[] = {
        {VK_FORMAT_R8G8B8A8_UNORM, 1, 4, "RGBA8"}, {VK_FORMAT_R8G8B8A8_SRGB, 2, 4, "RGBA8 sRGB"},
        {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 1, 4, "the 5-5-5-1 image"}, {VK_FORMAT_R5G6B5_UNORM_PACK16, 1, 3, "R5G6B5"},
        {VK_FORMAT_R8_UNORM, 1, 1, "R8"}, {VK_FORMAT_R8G8_UNORM, 1, 2, "RG8"}, {VK_FORMAT_BC4_UNORM_BLOCK, 1, 1, "BC4"},
        {VK_FORMAT_BC5_UNORM_BLOCK, 1, 2, "BC5"}, {VK_FORMAT_BC1_RGB_UNORM_BLOCK, 1, 3, "BC1 RGB"},
        {VK_FORMAT_BC1_RGB_SRGB_BLOCK, 2, 3, "BC1 RGB sRGB"}, {VK_FORMAT_BC3_SRGB_BLOCK, 2, 4, "BC3 sRGB"},
        {VK_FORMAT_BC7_UNORM_BLOCK, 1, 4, "BC7"}, {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 1, 4, "ASTC sampled natively"},
        {VK_FORMAT_ASTC_8x6_SRGB_BLOCK, 2, 4, "ASTC 8x6 sRGB"}, {VK_FORMAT_ASTC_12x12_SRGB_BLOCK, 2, 4, "ASTC 12x12 sRGB"},
        {VK_FORMAT_ASTC_8x6_UNORM_BLOCK, 1, 4, "ASTC 8x6"}, {VK_FORMAT_BC6H_UFLOAT_BLOCK, 0, 0, "BC6H (HDR)"},
        {VK_FORMAT_R16G16B16A16_SFLOAT, 0, 0, "float"}, {VK_FORMAT_R8_UINT, 0, 0, "integer"},
        {VK_FORMAT_BC4_SNORM_BLOCK, 0, 0, "signed"}, {VK_FORMAT_D32_SFLOAT, 0, 0, "depth"},
    };
    for (const auto& x : formats) {
        const PackFormat pf = pack_format(x.f);
        if (pf.kind != x.kind || (x.kind && pf.channels != x.channels)) std::printf("FAIL: pack_format: %s\n", x.what), failures++;
    }
    // ---- the swizzle: the game's, on a plain RGBA image, the channels the format lacks reading as there ----
    const unsigned plain[4] = {NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_A};
    using S = VkComponentSwizzle;
    const S R = VK_COMPONENT_SWIZZLE_R, G = VK_COMPONENT_SWIZZLE_G, B = VK_COMPONENT_SWIZZLE_B, A = VK_COMPONENT_SWIZZLE_A,
            Z = VK_COMPONENT_SWIZZLE_ZERO, O = VK_COMPONENT_SWIZZLE_ONE;
    expect(same(pack_components(plain, 4), R, G, B, A), "RGBA: as it is (red stays red, the 5-5-5 formats too)");
    expect(same(pack_components(plain, 3), R, G, B, O), "RGB (BC1, R5G6B5): alpha one");
    expect(same(pack_components(plain, 2), R, G, Z, O), "RG (BC5, RG8): blue zero, alpha one");
    expect(same(pack_components(plain, 1), R, Z, Z, O), "R (BC4, R8): green and blue zero, alpha one");
    const unsigned grey[4] = {NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_ONE};
    expect(same(pack_components(grey, 1), R, R, R, O), "a BC4 sampled as grey: the game's swizzle kept");
    const unsigned bgra[4] = {NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_ZERO};
    expect(same(pack_components(bgra, 4), B, G, R, Z), "a swizzle that swaps: the game's, on the pack's image");
    const unsigned alpha[4] = {NVN_TEXTURE_SWIZZLE_A, NVN_TEXTURE_SWIZZLE_A, NVN_TEXTURE_SWIZZLE_A, NVN_TEXTURE_SWIZZLE_A};
    expect(same(pack_components(alpha, 3), O, O, O, O), "the alpha of an RGB format reads one");
    if (failures) return 1;
    std::printf("texture_pack lifetime: ok\n");
    return 0;
}
"""


def lifetime_source():
    """pack_attach, pack_detach, pack_format and pack_components cut out of vk_texture.cpp as they are, in LIFETIME"""
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    cut = [between(src, "enum { PACK_QUEUED", "\n") + "\n",
           block(src, "struct PackFormat {") + ";",
           block(src, "PackFormat pack_format(VkFormat f) {"),
           block(src, "VkComponentMapping pack_components(const unsigned sw[4], int channels) {"),
           block(src, "void pack_decode_queue(PackImage* img) {"),
           block(src, "void pack_detach(Texture& tex, const char* why) {"),
           block(src, "bool pack_attach(Texture& tex, const texture_pack::Wanted& w) {")]
    return LIFETIME.replace("@@CUT@@", "\n".join(cut))


def check_source():
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    for needle in ('#include "texture_pack.h"',
                   "if ((dirty || tex.uploaded) && (tex.pack || pack_on())) pack_reupload(tex, total);",
                   "pack_first_upload(tex, total);   // (texture packs: the hash just made is the full one",
                   "texture_pack::lookup(pack_table, total, known, read, bytes, &c)",
                   "pack_lookup(tex, total, tex.astc ? tex.blocks_hash : 0)",
                   "pack_frame();"):
        if needle not in src:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)
    upload = block(src, "bool upload_inner(Texture& tex, const Ranges* dirty) {")
    if upload.index("pack_reupload(tex, total)") > upload.index("reuse_upload(tex, total)"):
        raise SystemExit("upload_inner must look an upload after the first up again before the upload's other paths return")
    if "if (tex.pack && w && tex.pack->hash == w->hash) return;" not in block(src, "void pack_reupload(Texture& tex, uint64_t total) {"):
        raise SystemExit("pack_reupload no longer keeps the override for the same bytes")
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
    if "pack_view(tex, type, f, pack_sw, level0, nlevels, layer0, nlayers, format_out)" not in sample:
        raise SystemExit("texture_view must use the override in sampled views only, with the swizzle pack_view takes")
    # (the pack's image is plain RGBA: its swizzle is the descriptor's and the view's, X formats' alpha one, before the
    # game's own image's storage needs: the 5-5-5 formats' R and B, RX_VK_9E5_SWAP)
    at = sample.index("std::memcpy(pack_sw, sw, sizeof pack_sw);")
    if not sample.index("s = NVN_TEXTURE_SWIZZLE_ONE;") < at < sample.index("nf == NVN_FORMAT_RGB5A1 || nf == NVN_FORMAT_RGB5") \
            or at > sample.index("swap_9e5 && nf == NVN_FORMAT_RGB9E5F"):
        raise SystemExit("texture_view: pack_sw must be taken after the X formats' alpha and before the storage's swaps")
    hit = block((ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8"), "VkImageView texture_view_of(")
    if "it->second.pack_gen == pgen" not in hit or "{view, tex, dgen, pgen," not in hit:
        raise SystemExit("texture_view_of must look a view up again when texture_pack_generation changed")
    if "destroy_gen" in block(src, "void pack_frame() {") + block(src, "void pack_detach(Texture& tex, const char* why) {"):
        raise SystemExit("texture packs must not bump destroy_gen (the upscalers read it as a texture gone)")
    view = block(src, "VkImageView pack_view(Texture* tex,")
    # (one render thread since #1763: the pack image's layout change, copy and blits go on the upload command buffer, which
    # is submitted before the recording that samples it; no segment of a parallel replay can sample it first)
    up = block(src, "bool pack_to_gpu(")
    if "VkCommandBuffer cmd = upload_cmd();" not in up or "vkCmdPipelineBarrier2(cmd, &di);" not in up:
        raise SystemExit("pack_to_gpu must record the image's first layout change on the upload command buffer, before its copy")
    if view.count("pack_view(") != 1:
        raise SystemExit("texture_view uses the override outside its sampled views")
    on = block(src, "bool pack_on() {")
    if "host->version < 45" not in on or "!host->texture_replacement(0, &r)" not in on:
        raise SystemExit("pack_on must answer false, asking nothing more, when the host has no pack")
    frame = block(src, "void pack_frame() {")
    if frame.index("pack_on()") > frame.index("pack_images.trim"):
        raise SystemExit("pack_frame must do nothing with no pack")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    # (version 37: the three functions right after the script mods' mod_reload in MkwVkHost, and in host/rx_backend.c's
    #  vk_host, which fills it by position; a later version's come after them)
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    fns = re.findall(r"\(\*(\w+)\)", host)
    at = fns.index("mod_reload") if "mod_reload" in fns else -1
    if int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) < 37 or at < 0 or fns[at:at + 4] != [
            "mod_reload", "texture_replacement", "texture_replacement_image", "texture_replacement_free"]:
        raise SystemExit("vk_api.h: MkwVkHost's texture_replacement functions are not right after mod_reload")
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    # (mod_reload's place, after mod_dev's: both NULL, unused)
    at = names.index("modrt_prompt_answer") + 2 if "modrt_prompt_answer" in names else -1
    if at < 0 or names[at:at + 4] != ["NULL", "hos_texture_replacement", "hos_texture_replacement_image",
                                      "hos_texture_replacement_free"] or len(names) - at != len(fns) - fns.index("mod_reload"):
        raise SystemExit("host/rx_backend.c: vk_host does not have version 37's, then the texture packs', in MkwVkHost's "
                         "order (%r)" % names[at:at + 5])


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
        (tmp / "lifetime.cpp").write_text(lifetime_source(), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(ROOT / "gpu/vk"),
                        str(tmp / "lifetime.cpp"), "-o", str(tmp / "lifetime")], check=True)
        subprocess.run([str(tmp / "lifetime")], check=True)
        host = tmp / "host-hashes"
        (tmp / "host.c").write_text(HOST_HASHES, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host"),
                        str(tmp / "host.c"), str(ROOT / "host" / "texture_packs.c"), str(ROOT / "host" / "png_decode.c"),
                        str(ROOT / "host" / "ktx2_decode.c"),
                        str(ROOT / "host" / "posix" / "win32_posix.c"), str(ROOT / "third_party" / "miniz" / "miniz.c"),
                        "-I", str(ROOT / "third_party" / "miniz"), "-DMINIZ_NO_ARCHIVE_WRITING_APIS=",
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
