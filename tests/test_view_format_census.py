"""The view-format census (RX_VK_LOG_VIEW_FORMATS, gpu/vk/view_format_census.h): what colour images are viewed as, counted over a run
and read against AMD's rule for colour compression (#1512).

Every uncompressed colour image is made MUTABLE_FORMAT with no list of the formats its views will use (vk_texture.cpp create). In AMD's
Mesa driver below RDNA 3 (RADV on GFX10 and GFX10.3: the RX 5000 and 6000 series, the Steam Deck) such an image gets no delta colour
compression unless a format list proves its views compatible, and a storage image gets none if the image's format or a listed one
supports image atomics. Whether a list could cover our images was never counted. Checked here:
- gpu/vk/view_format_census.h's rules, compiled and run on made-up images: the DCC family test (the same channel count and order, a
  first channel of 8, 10, 16 or 32 bits, float against not float equal: radv_dcc_formats_compatible), the atomics test
  (radv_is_atomic_format_supported), the size rule (no DCC for 512 x 512 texels or less, or a mipmapped array), the verdict of an
  image's shape (listable, blocked by atomics, by another family, by both), the shapes' bookkeeping (a view format added once, its
  uses merged, an overflow counted, a handle taken by a new image, an image moved by the compaction, a view on an unknown image) and the
  report's lines on a small scene, exactly;
- the table of formats holds every colour format the renderer maps NVN formats to and every one storage views and the images' twins
  name, so a format added there without a row here fails;
- vk_texture.cpp tells the census of each view made (make_view, after it succeeded, not when it failed) and of each new image (create,
  not one taken from the render target pool), moves it when the compaction makes an image again, and reports where it changes (an image
  or a view made: at most one report in 900 presents, only if something changed, said outside the lock; texture_frame is not touched) and
  at close; the views made outside it (vk_draw.cpp, vk_reactive.cpp) and the close (vk_main.cpp) tell it too; the switch has its diag row
  with a removal date;
- and nothing about how an image is made changes: create chains no format list, and the colour images keep their flags and usage.

No Vulkan, GPU or game. python -I -B tests/test_view_format_census.py --headers <Vulkan-Headers/include> [--cxx clang++] [--source <tree>]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include "view_format_census.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk::view_census;
constexpr uint32_t MB = 1u << 20;
constexpr uint32_t C4 = 0x40004, C8 = 0x40008, CBC = 0x20000 | 0x50, CPACK = 0x40004 | 0x200;
Shape shape(uint32_t cls, VkFormat f, bool storage, bool big, bool compressed = false) {
    Shape s;
    s.cls = cls, s.format = (uint32_t)f, s.storage = storage, s.big = big, s.compressed = compressed;
    return s;
}
Shape with(Shape s, std::initializer_list<std::pair<VkFormat, unsigned>> views) {
    for (const auto& v : views) shape_add(s, (uint32_t)v.first, v.second);
    return s;
}
void out(const std::vector<std::string>& lines) {
    for (const std::string& line : lines) std::printf("LOG %s\n", line.c_str());
}
int main() {
    for (const FormatDesc& d : kFormats) std::printf("FORMAT %s\n", d.name);
    for (const BlockName& n : kBlockNames) std::printf("BLOCK %s\n", n.name);
    for (uint32_t c : {0x40004u, 0x40003u | 0x100u, 0x40004u | 0x200u, 0x30003u, 0x20050u, 0x10000u | 126u, 0x50000u})
        std::printf("CLASS %#x %s\n", (unsigned)c, class_name(c).c_str());

    // (the DCC family: radv_dcc_formats_compatible below GFX11)
    CHECK(dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM));
    CHECK(dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB));
    CHECK(dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UINT));   // (a sign or normalisation change keeps the encoding)
    CHECK(dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM));
    CHECK(!dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM));   // (red and blue swapped: the swizzle differs)
    CHECK(dcc_compatible(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB));
    CHECK(!dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_UINT));         // (one channel, 32 bits)
    CHECK(!dcc_compatible(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_UNORM));   // (another size)
    CHECK(!dcc_compatible(VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UINT));   // (float against not float)
    CHECK(dcc_compatible(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_UINT));
    CHECK(!dcc_compatible(VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT));
    CHECK(dcc_compatible(VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT));
    CHECK(!dcc_compatible(VK_FORMAT_R16_UNORM, VK_FORMAT_R8G8_UNORM));
    CHECK(dcc_compatible(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UINT_PACK32));
    CHECK(!dcc_compatible(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R8G8B8A8_UNORM));   // (a first channel of 10 bits against 8)
    CHECK(dcc_compatible(VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_B10G11R11_UFLOAT_PACK32));   // (the same format: always)
    CHECK(!dcc_compatible(VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R32_UINT));
    CHECK(!dcc_compatible(VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32));   // (11 and 9 bit channels have no DCC type)
    CHECK(!dcc_compatible(VK_FORMAT_R5G6B5_UNORM_PACK16, VK_FORMAT_B5G6R5_UNORM_PACK16));
    CHECK(dcc_compatible(VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK));
    CHECK(!dcc_compatible(VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_R32G32B32A32_UINT));   // (a format the table has no row for)
    // (the atomics: R32 integers and float, R64 integers)
    for (VkFormat f : {VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R64_UINT, VK_FORMAT_R64_SINT})
        CHECK(atomic_capable(f));
    for (VkFormat f : {VK_FORMAT_R32G32_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_B10G11R11_UFLOAT_PACK32})
        CHECK(!atomic_capable(f));
    // (512 x 512 texels or less: no DCC; nor a mipmapped array; a multisampled image is not held to the size)
    CHECK(!dcc_size_ok(512, 512, 1, 1, 1) && dcc_size_ok(513, 512, 1, 1, 1) && dcc_size_ok(1024, 1024, 1, 11, 1));
    CHECK(!dcc_size_ok(1024, 1024, 6, 5, 1) && dcc_size_ok(1024, 1024, 6, 1, 1) && dcc_size_ok(64, 64, 1, 1, 4));
    // (the bookkeeping of a shape)
    {
        Shape s = shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, true);
        CHECK(shape_add(s, VK_FORMAT_R8G8B8A8_SRGB, kSampled) && s.n == 1);
        CHECK(!shape_add(s, VK_FORMAT_R8G8B8A8_SRGB, kSampled));                                  // (the same view again: nothing new)
        CHECK(shape_add(s, VK_FORMAT_R8G8B8A8_SRGB, kRendered) && s.n == 1 && (s.views[0] >> 16) == (kSampled | kRendered));
        CHECK(shape_add(s, VK_FORMAT_R32_UINT, kStorage) && s.n == 2);
        CHECK(shape_add(s, VK_FORMAT_R8G8B8A8_UNORM, kSampled) && s.n == 3);
        CHECK((s.views[0] & 0xFFFF) < (s.views[1] & 0xFFFF) && (s.views[1] & 0xFFFF) < (s.views[2] & 0xFFFF));   // (by format: one shape per set)
        Shape t = shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, true);
        shape_add(t, VK_FORMAT_R8G8B8A8_UNORM, kSampled), shape_add(t, VK_FORMAT_R32_UINT, kStorage);
        shape_add(t, VK_FORMAT_R8G8B8A8_SRGB, kRendered), shape_add(t, VK_FORMAT_R8G8B8A8_SRGB, kSampled);
        CHECK(!(s < t) && !(t < s));   // (the order the views came in does not make two shapes)
    }
    {   // (more views than the census keeps: counted, not named)
        Shape s = shape(C4, VK_FORMAT_R8G8B8A8_UNORM, false, true);
        const VkFormat many[] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R16_UNORM,
                                 VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R32_UINT};
        for (size_t i = 0; i < 8; i++) CHECK(shape_add(s, (uint32_t)many[i], kSampled));
        CHECK(!s.more && s.n == 8 && shape_add(s, (uint32_t)many[8], kSampled) && s.more && s.n == 8 && !shape_add(s, (uint32_t)many[8], kSampled));
        CHECK(verdict(s) == kFamily);
    }
    // (the verdicts)
    CHECK(verdict(with(shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, true), {{VK_FORMAT_R8G8B8A8_UNORM, kSampled | kRendered}, {VK_FORMAT_R8G8B8A8_SRGB, kSampled}})) == kListable);
    CHECK(verdict(with(shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, true), {{VK_FORMAT_R32_UINT, kStorage}})) == kBoth);   // (RGBA8 seen as R32_UINT: another family, and an atomic format)
    CHECK(verdict(with(shape(C4, VK_FORMAT_B8G8R8A8_UNORM, true, true), {{VK_FORMAT_R32_UINT, kStorage}})) == kBoth);
    CHECK(verdict(with(shape(C4, VK_FORMAT_R8G8B8A8_UNORM, false, true), {{VK_FORMAT_R32_UINT, kSampled}})) == kFamily);   // (no STORAGE usage: atomics do not count)
    CHECK(verdict(with(shape(C4, VK_FORMAT_R32_SFLOAT, true, true), {{VK_FORMAT_R32_SFLOAT, kStorage}})) == kAtomic);   // (its own format has atomics, no other family)
    CHECK(verdict(shape(C4, VK_FORMAT_R32_UINT, true, true)) == kAtomic);   // (never viewed: only its own format)
    CHECK(verdict(shape(C4, VK_FORMAT_R32_UINT, false, true)) == kListable);
    CHECK(verdict(shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, false)) == kListable);   // (never viewed)
    CHECK(verdict(shape(C4, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, false, true)) == kFamily);   // (no colour buffer, no DCC)
    CHECK(verdict(with(shape(C4, VK_FORMAT_B10G11R11_UFLOAT_PACK32, true, true), {{VK_FORMAT_B10G11R11_UFLOAT_PACK32, kSampled | kStorage}})) == kListable);
    CHECK(verdict(with(shape(C4, VK_FORMAT_B10G11R11_UFLOAT_PACK32, true, true), {{VK_FORMAT_R32_UINT, kStorage}})) == kBoth);
    CHECK(verdict(with(shape(C8, VK_FORMAT_R16G16B16A16_UNORM, true, true), {{VK_FORMAT_R32G32_UINT, kStorage}})) == kFamily);   // (two channels of 32 bits: not atomic)
    CHECK(verdict(with(shape(C8, VK_FORMAT_R16G16B16A16_SFLOAT, true, true), {{VK_FORMAT_R16G16B16A16_UINT, kSampled}})) == kFamily);

    // (a scene)
    Census c;
    CHECK(!c.changed());
    const Shape rgba = shape(C4, VK_FORMAT_R8G8B8A8_UNORM, true, true), bgra = shape(C4, VK_FORMAT_B8G8R8A8_UNORM, true, true),
                half = shape(C8, VK_FORMAT_R16G16B16A16_SFLOAT, false, false), half_big = shape(C8, VK_FORMAT_R16G16B16A16_SFLOAT, true, true),
                flt = shape(C4, VK_FORMAT_R32_SFLOAT, true, true), packed = shape(CPACK, VK_FORMAT_A2B10G10R10_UNORM_PACK32, true, true),
                block = shape(CBC, VK_FORMAT_BC7_UNORM_BLOCK, true, true, true);
    c.image_made(1, rgba, 4 * MB), c.image_made(2, rgba, 4 * MB), c.image_made(3, bgra, 8 * MB), c.image_made(4, half, 1 * MB);
    c.image_made(5, half_big, 16 * MB), c.image_made(6, flt, 2 * MB), c.image_made(7, block, 3 * MB), c.image_made(8, rgba, 1 * MB);
    c.image_made(9, packed, 5 * MB);
    CHECK(c.changed() && c.images_made() == 9);
    for (uint64_t i : {1, 2}) {
        c.view_made(i, VK_FORMAT_R8G8B8A8_UNORM, kSampled);
        c.view_made(i, VK_FORMAT_R8G8B8A8_SRGB, kSampled);
        c.view_made(i, VK_FORMAT_R8G8B8A8_UNORM, kRendered);
    }
    c.view_made(3, VK_FORMAT_B8G8R8A8_UNORM, kSampled), c.view_made(3, VK_FORMAT_R32_UINT, kStorage);
    c.view_made(4, VK_FORMAT_R16G16B16A16_SFLOAT, kRendered | kSampled);
    c.view_made(5, VK_FORMAT_R16G16B16A16_UINT, kSampled);
    c.view_made(6, VK_FORMAT_R32_SFLOAT, kSampled), c.view_made(6, VK_FORMAT_R32_SFLOAT, kStorage);
    c.view_made(7, VK_FORMAT_BC7_UNORM_BLOCK, kSampled), c.view_made(7, VK_FORMAT_R32G32B32A32_UINT, kStorage);
    c.view_made(9, VK_FORMAT_A2B10G10R10_UNORM_PACK32, kSampled), c.view_made(9, VK_FORMAT_R32_UINT, kStorage);
    c.view_made(77, VK_FORMAT_R8G8B8A8_UNORM, kSampled);   // (an image the census never saw made)
    CHECK(c.images_made() == 9);
    std::printf("REPORT 1\n");
    out(c.report("play", 1800));
    CHECK(!c.changed());
    c.view_made(1, VK_FORMAT_R8G8B8A8_UNORM, kSampled);   // (nothing new)
    CHECK(!c.changed());
    // (a handle the pool gave back is the same image; a destroyed image's handle taken by a new one keeps what the old one counted)
    c.image_made(8, rgba, 1 * MB);
    CHECK(c.changed() && c.images_made() == 10);
    c.image_moved(1, 100);   // (the compaction: the same image, another handle; its views come again)
    c.view_made(100, VK_FORMAT_R8G8B8A8_UNORM, kSampled);
    CHECK(c.images_made() == 10);
    c.view_made(1, VK_FORMAT_R32_UINT, kStorage);   // (the old handle: no image now)
    c.view_made(100, VK_FORMAT_R32_UINT, kStorage);   // (a list of the formats this image was viewed as would now carry an atomic one)
    std::printf("REPORT 2\n");
    out(c.report("close", 3600));
    {
        Census empty;
        std::printf("REPORT 3\n");
        out(empty.report("close", 0));
    }
    return 0;
}
"""

RULES = ("vk: view-format census: how to read it: a format list could go on an image when every format it was viewed as and its own are of "
         "one DCC family (RADV below GFX11: the same channel count and order, a first channel of 8, 10, 16 or 32 bits, float against not float "
         "equal; an image format that is no colour buffer counts as another family) and, for an image with storage usage, none supports image "
         "atomics (R32_UINT, R32_SINT, R32_SFLOAT, R64_UINT, R64_SINT). It counts this run's views, not the formats a class could ask for; "
         "DCC also needs more than 512 x 512 texels (single sample) and no mipmapped array")
ROW_HALF = ("vk: view formats: class 8 B, image R16G16B16A16_SFLOAT: 2 images, 17.0 MB, some with storage usage; viewed as "
            "R16G16B16A16_UINT (sampled 1), R16G16B16A16_SFLOAT (sampled+rendered 1); never viewed 0; a list could cover 1 (1.0 MB), blocked by "
            "atomics 0, by another family 1, by both 0")
ROW_BGRA = ("vk: view formats: class 4 B, image B8G8R8A8_UNORM: 1 image, 8.0 MB, some with storage usage; viewed as B8G8R8A8_UNORM "
            "(sampled 1), R32_UINT (storage 1); never viewed 0; a list could cover 0 (0 KB), blocked by atomics 0, by another family 0, by both 1")
ROW_PACKED = ("vk: view formats: class 4 B RGB10A2, image A2B10G10R10_UNORM_PACK32: 1 image, 5.0 MB, some with storage usage; viewed as "
              "A2B10G10R10_UNORM_PACK32 (sampled 1), R32_UINT (storage 1); never viewed 0; a list could cover 0 (0 KB), blocked by atomics 0, "
              "by another family 0, by both 1")
ROW_FLOAT = ("vk: view formats: class 4 B, image R32_SFLOAT: 1 image, 2.0 MB, some with storage usage; viewed as R32_SFLOAT (sampled+storage "
             "1); never viewed 0; a list could cover 0 (0 KB), blocked by atomics 1, by another family 0, by both 0")
BLOCKS = ("vk: view formats: BC/ASTC images (block-texel views, outside the question): 1 image, 3.0 MB; viewed as R32G32B32A32_UINT "
          "(storage 1), BC7_UNORM_BLOCK (sampled 1)")
# (the scene by hand: images 1, 2, 8 RGBA8 (4, 4, 1 MB: the first two seen as UNORM sampled and rendered and sRGB sampled, the last never
# viewed), 3 BGRA8 8 MB (R32_UINT storage), 4 RGBA16F 1 MB not big, 5 RGBA16F 16 MB seen as RGBA16 UINT, 6 R32F 2 MB, 7 BC7 3 MB,
# 9 RGB10A2 5 MB (R32_UINT storage). Listable: 1, 2, 8 and 4 = 10 MB of 41, 9 MB of them big. Atomics only: 6. Family only: 5.
# Both: 3 and 9)
WANT = {
    1: ["vk: view-format census (play, 1800 presents): colour images made mutable: 9 (44.0 MB), 8 uncompressed (41.0 MB), 1 BC/ASTC (3.0 MB) "
        "(1 view on images it never saw made)",
        RULES,
        ROW_HALF,
        "vk: view formats: class 4 B, image R8G8B8A8_UNORM: 3 images, 9.0 MB, some with storage usage; viewed as R8G8B8A8_UNORM "
        "(sampled+rendered 2), R8G8B8A8_SRGB (sampled 2); never viewed 1; a list could cover 3 (9.0 MB), blocked by atomics 0, by another "
        "family 0, by both 0",
        ROW_BGRA, ROW_PACKED, ROW_FLOAT, BLOCKS,
        "vk: view-format census: a format list could cover 4 of 8 uncompressed colour images, 10.0 MB of 41.0 MB (24.4% of the bytes); blocked "
        "by an atomic-capable format 1 (2.0 MB), by another DCC family 1 (16.0 MB), by both 2 (13.0 MB); 9.0 MB of the coverable bytes are "
        "images big enough for DCC (22.0% of all uncompressed bytes)",
        "vk: view-format census: images rendered into (the render targets): 3 images, 9.0 MB; a list could cover 3 (9.0 MB, 100.0% of their "
        "bytes), 2 of them big enough for DCC (8.0 MB, 88.9% of their bytes)",
        "vk: view-format census: atomic-capable formats that block a list: R32_UINT 2 images, 13.0 MB, R32_SFLOAT 1 image, 2.0 MB (an image "
        "counts under each format that blocks it)",
        "vk: view-format census: formats of another family than their image's that block a list: R16G16B16A16_UINT 1 image, 16.0 MB, R32_UINT "
        "2 images, 13.0 MB (an image counts under each format that blocks it)"],
    2: ["vk: view-format census (close, 3600 presents): colour images made mutable: 10 (45.0 MB), 9 uncompressed (42.0 MB), 1 BC/ASTC (3.0 MB) "
        "(2 views on images it never saw made)",
        ROW_HALF,
        "vk: view formats: class 4 B, image R8G8B8A8_UNORM: 4 images, 10.0 MB, some with storage usage; viewed as R8G8B8A8_UNORM "
        "(sampled+rendered 2), R8G8B8A8_SRGB (sampled 2), R32_UINT (storage 1); never viewed 2; a list could cover 3 (6.0 MB), blocked by "
        "atomics 0, by another family 0, by both 1",
        ROW_BGRA, ROW_PACKED, ROW_FLOAT, BLOCKS,
        "vk: view-format census: a format list could cover 4 of 9 uncompressed colour images, 7.0 MB of 42.0 MB (16.7% of the bytes); blocked "
        "by an atomic-capable format 1 (2.0 MB), by another DCC family 1 (16.0 MB), by both 3 (17.0 MB); 6.0 MB of the coverable bytes are "
        "images big enough for DCC (14.3% of all uncompressed bytes)",
        "vk: view-format census: images rendered into (the render targets): 3 images, 9.0 MB; a list could cover 2 (5.0 MB, 55.6% of their "
        "bytes), 1 of them big enough for DCC (4.0 MB, 44.4% of their bytes)",
        "vk: view-format census: atomic-capable formats that block a list: R32_UINT 3 images, 17.0 MB, R32_SFLOAT 1 image, 2.0 MB (an image "
        "counts under each format that blocks it)",
        "vk: view-format census: formats of another family than their image's that block a list: R32_UINT 3 images, 17.0 MB, R16G16B16A16_UINT "
        "1 image, 16.0 MB (an image counts under each format that blocks it)"],
    3: ["vk: view-format census (close, 0 presents): colour images made mutable: 0 (0 KB), 0 uncompressed (0 KB), 0 BC/ASTC (0 KB)",
        RULES,
        "vk: view-format census: a format list could cover 0 of 0 uncompressed colour images, 0 KB of 0 KB (0.0% of the bytes); blocked by an "
        "atomic-capable format 0 (0 KB), by another DCC family 0 (0 KB), by both 0 (0 KB); 0 KB of the coverable bytes are images big enough "
        "for DCC (0.0% of all uncompressed bytes)",
        "vk: view-format census: images rendered into (the render targets): 0 images, 0 KB; a list could cover 0 (0 KB, 0.0% of their bytes), "
        "0 of them big enough for DCC (0 KB, 0.0% of their bytes)"],
}
WANT_CLASSES = {"0x40004": "4 B", "0x40103": "3 B widened", "0x40204": "4 B RGB10A2", "0x30003": "decoded ASTC #3", "0x20050": "BC/ASTC",
                "0x1007e": "depth", "0x50000": "class 0x50000"}


def names_in(text):
    """The Vulkan colour formats a piece of source names (not the compressed, the depth or the undefined one)"""
    return {n for n in re.findall(r"VK_FORMAT_([A-Z0-9_]+)", text)
            if not re.match(r"(BC\d|ASTC_|D16_|D24_|D32_|S8_UINT|X8_D24|UNDEFINED|FEATURE_)", n)}


def source_checks(src, fixture_formats, fixture_blocks, fails):
    vk = src / "gpu" / "vk"
    tex = (vk / "vk_texture.cpp").read_text(encoding="utf-8")
    # (the switch: a diag row with a removal date)
    defs = (vk / "switches.def").read_text(encoding="utf-8")
    row = re.search(r'^SW\(RX_VK_LOG_VIEW_FORMATS, diag, bool, "[^"]*", "([^"]*)"\)$', defs, re.M)
    if not row:
        fails.append("switches.def: no diag row for RX_VK_LOG_VIEW_FORMATS")
    elif not re.search(r"Removal date: 20\d\d-\d\d-\d\d\.", row.group(1)):
        fails.append("switches.def: RX_VK_LOG_VIEW_FORMATS has no removal date (Removal date: YYYY-MM-DD.)")
    if 'env_on("RX_VK_LOG_VIEW_FORMATS")' not in between(tex, "bool view_census_on() {", "\n}"):
        fails.append("vk_texture.cpp view_census_on: not the switch's one rule, env_on(\"RX_VK_LOG_VIEW_FORMATS\")")
    # (every view make_view makes is told, after it was made, and not one that failed)
    view = block(tex, "VkImageView make_view(")
    first_ok = between(view, "if (first == VK_SUCCESS) {", "}")
    if "view_census_note(tex, f, aspect, usage);" not in first_ok or "return v;" not in first_ok:
        fails.append("vk_texture.cpp make_view: the first view made is not told to the census when it succeeded")
    last = view.find("if (last != VK_SUCCESS) return VK_NULL_HANDLE;")
    if last < 0 or view.count("view_census_note(tex, f, aspect, usage);") != 2 or view.rindex("view_census_note(") < last:
        fails.append("vk_texture.cpp make_view: the retried view (a block-texel view of one layer) is not told after it succeeded")
    if view.index("view_census_note(") < view.index("vkCreateImageView(dev.device, &vi"):
        fails.append("vk_texture.cpp make_view: the census is told before the view is made")
    note = block(tex, "void view_census_note(")
    if "VK_IMAGE_ASPECT_COLOR_BIT" not in note or "view_census_data.view_made(" not in note or "view_census_mu" not in note:
        fails.append("vk_texture.cpp view_census_note: not colour views only, under the census's lock")
    # (every new image is told, one taken from the render target pool is not)
    create = block(tex, "Texture* create(const Key& key,")
    pooled = "(pooled = pool_take(pool_key, x.image, x.allocation, x.views))"
    told = "if (!pooled) view_census_image(x, key.cls);"
    if "bool pooled = false;" not in create or pooled not in create or create.index("bool pooled = false;") > create.index(pooled):
        fails.append("vk_texture.cpp create: whether the image came from the pool is not kept for the census")
    if told not in create or not create.index("x.pad = ") < create.index("p->key_cls = key.cls;") < create.index(told) < create.index("textures.emplace(key, std::move(tex));"):
        fails.append("vk_texture.cpp create: a new image is not told to the census once its bytes are known and it is made, and only if not pooled")
    image = block(tex, "void view_census_image(")
    for need in ("VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT", "VK_IMAGE_ASPECT_COLOR_BIT", "view_census::dcc_size_ok(", "VK_IMAGE_USAGE_STORAGE_BIT",
                 "view_census_data.image_made(", "view_census_mu"):
        if need not in image:
            fails.append("vk_texture.cpp view_census_image: no " + need)
    compact = block(tex, "void compact_step(uint64_t completed)")
    if "view_census_moved(t->image, image);" not in compact or compact.index("view_census_moved(") > compact.index("t->image = image;"):
        fails.append("vk_texture.cpp compact_step: the image the compaction replaces is not moved in the census before the texture takes the new one")
    # (the report: made where the census changes, at most one in 900 presents and only if something changed; at close always)
    due = block(tex, "std::vector<std::string> view_census_due()")
    if "now < view_census_next || !view_census_data.changed()" not in due or "view_census_next = now + 900;" not in due \
            or 'view_census_data.report("play", now)' not in due:
        fails.append("vk_texture.cpp view_census_due: not 'play', at most one in 900 presents, and only when the census changed")
    # (the replay thread writes frame_no with no lock; the census runs on the thread that made a view or an image and on the display or
    # control thread at close: it reads the frame_seen snapshot the replay thread publishes in texture_frame, never frame_no itself)
    if "std::atomic<uint64_t> frame_seen{1};" not in tex or "frame_seen.load(std::memory_order_relaxed)" not in due:
        fails.append("vk_texture.cpp view_census_due: does not read the atomic frame_seen snapshot")
    if re.search(r"\bframe_no\b", re.sub(r"//[^\n]*", "", due)):
        fails.append("vk_texture.cpp view_census_due: reads the replay thread's plain frame_no")
    frame = block(tex, "void texture_frame(uint64_t completed)")
    if not re.search(r"\n    frame_seen\.store\(frame_no \+ 1, std::memory_order_relaxed\);[^\n]*\n    frame_no\+\+;\n", frame):
        fails.append("vk_texture.cpp texture_frame: frame_seen is not published (relaxed store of the next frame number) just before frame_no++")
    for name in ("void view_census_note(", "void view_census_image("):
        body = block(tex, name)
        if "        lines = view_census_due();\n    }\n    view_census_say(lines);" not in body:
            fails.append("vk_texture.cpp %s...: the due report is not made under the lock and said after it" % name)
    if "view_census_mu" in block(tex, "void view_census_say("):
        fails.append("vk_texture.cpp view_census_say: logs under the census's lock")
    if re.search(r"view_census|view_format_census", block(tex, "void texture_frame(uint64_t completed)")):
        fails.append("vk_texture.cpp texture_frame: the census is reported from the frame again (it is made where the census changes)")
    log = block(tex, "void view_format_census_close()")
    if 'view_census_data.report("close", frame_seen.load(std::memory_order_relaxed))' not in log or "view_census_mu" not in log \
            or "view_census_say(lines);" not in log or re.search(r"\bframe_no\b", re.sub(r"//[^\n]*", "", log)):
        fails.append("vk_texture.cpp view_format_census_close: not the report at close, always, under the census's lock")
    if "void texture_view_noted(const Texture* tex, VkFormat f, VkImageUsageFlags usage) {" not in tex:
        fails.append("vk_texture.cpp: no texture_view_noted for the views made outside it")
    header = (vk / "view_format_census.h").read_text(encoding="utf-8")
    for decl in ("void texture_view_noted(const Texture* tex, VkFormat f, VkImageUsageFlags usage);", "void view_format_census_close();"):
        if decl not in header:
            fails.append("view_format_census.h: no " + decl)
    for name, text in (("vk_draw.cpp", (vk / "vk_draw.cpp").read_text(encoding="utf-8")), ("vk_reactive.cpp", (vk / "vk_reactive.cpp").read_text(encoding="utf-8")),
                       ("vk_main.cpp", (vk / "vk_main.cpp").read_text(encoding="utf-8"))):
        if '#include "view_format_census.h"' not in text:
            fails.append(name + ": does not include view_format_census.h, which declares what it calls")
    # (the views made outside vk_texture.cpp, and the close)
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    mask = "texture_view_noted(tex, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT);"
    if mask not in draw or draw.index(mask) < draw.index("vkCreateImageView(dev.device, &vc, nullptr, &mv)"):
        fails.append("vk_draw.cpp: the tree shadow mask's view of a texture's image is not told to the census after it is made")
    reactive = (vk / "vk_reactive.cpp").read_text(encoding="utf-8")
    scene = "texture_view_noted(t, t->format, VK_IMAGE_USAGE_SAMPLED_BIT);"
    if scene not in reactive or reactive.index(scene) < reactive.index("vkCreateImageView(dev.device, &vc, nullptr, &v.view)"):
        fails.append("vk_reactive.cpp: the scene view of a texture's image is not told to the census after it is made")
    main = (vk / "vk_main.cpp").read_text(encoding="utf-8")
    if 'view_format_census_close();' not in block(main, "void mkwvk_close_asked(void)"):
        fails.append("vk_main.cpp mkwvk_close_asked: the census is not reported at close")
    # (nothing about how an image is made changes: no format list, the colour images' flags and usage as they were)
    if "VkImageFormatListCreateInfo" in tex or "ci.pNext" in create:
        fails.append("vk_texture.cpp: an image is made with a format list (RX_VK_LOG_VIEW_FORMATS only counts; #1512 asks that first)")
    colour = ("flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;\n"
              "        x.usage |= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;\n"
              "        if (x.samples == VK_SAMPLE_COUNT_1_BIT) x.usage |= VK_IMAGE_USAGE_STORAGE_BIT;")
    if colour not in create or "ci.flags = flags;" not in create:
        fails.append("vk_texture.cpp create: the colour images' flags or usage changed: the census is not a change to how images are made")
    # (the table of formats holds every one the renderer makes views and twins of, and the classes decode as format_class makes them)
    formats = names_in(block((vk / "vk_formats.cpp").read_text(encoding="utf-8"), "VkFormatInfo vk_format(int nvn_format)"))
    for name in ("VkFormat linear_twin(VkFormat f)", "VkFormat widened(VkFormat f, int* from_bpb)", "VkFormat storage_view_format(VkFormat f)"):
        formats |= names_in(block(tex, name))
    for name in sorted(formats - fixture_formats):
        fails.append("view_format_census.h: no row for VK_FORMAT_%s, a format the renderer maps or views as (add it to kFormats)" % name)
    blocks = {n for n in re.findall(r"VK_FORMAT_(BC\d[A-Z0-9_]*)", (vk / "vk_formats.cpp").read_text(encoding="utf-8"))}
    for name in sorted(blocks - fixture_blocks):
        fails.append("view_format_census.h: no name for VK_FORMAT_%s (add it to kBlockNames)" % name)
    cls = block(tex, "uint32_t format_class(VkFormat vf, int nvn_format, int bpb, bool astc_decoded)")
    for need in ("0x30000u | (uint32_t)(nvn_format - 0x79) % 14", "0x10000u | (uint32_t)vf", "0x20000u | (uint32_t)linear_twin(vf)",
                 "0x40000u | (uint32_t)bpb | (from ? 0x100u : 0u) | (vf == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? 0x200u : 0u)"):
        if need not in cls:
            fails.append("vk_texture.cpp format_class no longer makes `%s`: view_format_census.h class_name decodes it" % need)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--headers", type=Path, required=True, help="the Vulkan headers' include folder")
    ap.add_argument("--source", type=Path, default=ROOT, help="the tree to check (default: this one)")
    a = ap.parse_args()
    vk = a.source / "gpu" / "vk"
    fails = []
    if not (vk / "view_format_census.h").is_file():
        fails.append("gpu/vk/view_format_census.h: no census of the formats colour images are viewed as")
    else:
        with tempfile.TemporaryDirectory(prefix="view-format-census-") as tmp:
            src, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
            src.write_text(FIXTURE, encoding="utf-8")
            r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(vk), "-isystem", str(a.headers),
                                str(src), "-o", str(exe)], capture_output=True, text=True, timeout=300)
            if r.returncode:
                print(r.stdout + r.stderr)
                fails.append("the fixture did not compile")
            else:
                got = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
                if got.returncode:
                    fails.append("the fixture failed: " + got.stderr.strip())
                else:
                    lines = got.stdout.splitlines()
                    reports, at = {}, None
                    for line in lines:
                        if line.startswith("REPORT "):
                            at = int(line.split()[1])
                            reports[at] = []
                        elif line.startswith("LOG "):
                            reports[at].append(line[4:])
                    for k, want in WANT.items():
                        if reports.get(k) != want:
                            n = max(len(reports.get(k) or []), len(want))
                            diff = ["  line %d:\n    got  %s\n    want %s" % (i, (reports.get(k) or [])[i:i + 1] or "(none)", want[i:i + 1] or "(none)")
                                    for i in range(n) if (reports.get(k) or [])[i:i + 1] != want[i:i + 1]]
                            fails.append("report %d:\n%s" % (k, "\n".join(diff)))
                    classes = {m.group(1): m.group(2) for m in (re.fullmatch(r"CLASS (\S+) (.*)", l) for l in lines) if m}
                    if classes != WANT_CLASSES:
                        fails.append("class names: got %r, want %r" % (classes, WANT_CLASSES))
                    formats = {l[7:] for l in lines if l.startswith("FORMAT ")}
                    blocks = {l[6:] for l in lines if l.startswith("BLOCK ")}
                    source_checks(a.source, formats, blocks, fails)
    for f in fails:
        print("FAIL: " + f)
    if fails:
        return 1
    print("PASS: the census counts each colour image made and the formats it is viewed as, judges which a format list could cover for AMD's "
          "colour compression (RADV's family, atomics and size rules), is told by every view and new image, and changes nothing in how "
          "an image is made")
    return 0


if __name__ == "__main__":
    sys.exit(main())
