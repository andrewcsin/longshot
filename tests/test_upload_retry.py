"""A texture whose upload failed is tried again 30 frames on, whatever its kind; nothing it had to take is marked taken.

With the VRAM or RAM full an upload can fail for want of staging memory (gpu/vk/vk_texture.cpp texture_touch). A BC3 texture
was tried again 30 frames on; every other kind was marked uploaded with upload_gen moved on: a first upload that failed left
an empty image, drawn so until the game wrote that memory again, and a re-upload that failed dropped what the CPU had written
since (first seen in Hookshot-old's 71f26852).

The end of texture_touch, from `if (up_ok) {` on, and upload_never are cut out of the source unmodified and run against
stubs: a failed first upload, a failed re-upload, one that came from memory after an eviction, a BC3 one, an image no upload
takes, and one that worked. The order texture_touch checks things in is read from the source: the wait comes before
gpu_wrote_into and the dirty scan, so a waiting texture takes nothing as seen. No game or GPU required.

python -I -B tests/test_upload_retry.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

enum { VK_SAMPLE_COUNT_1_BIT = 1, VK_SAMPLE_COUNT_4_BIT = 4 };
enum { VK_IMAGE_ASPECT_COLOR_BIT = 1, VK_IMAGE_ASPECT_DEPTH_BIT = 2, VK_IMAGE_ASPECT_STENCIL_BIT = 4 };
struct nvn_texdesc { uint32_t flags = 0; };
struct Texture {   // (the real one is larger; these are what the cut code reads)
    uint32_t id = 1, width = 64, height = 64, depth = 1, layers = 1, levels = 1;
    int nvn_format = 0x25;
    uint64_t gpu = 0x100000, guest_size = 16384;
    nvn_texdesc d;
    int samples = VK_SAMPLE_COUNT_1_BIT, aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    bool sparse = false, bc = false;
    bool uploaded = false, gpu_written = false, released = false;
    uint32_t upload_gen = 0;
    uint64_t retry_frame = 0, gpu_wrote_seen = 0, upload_value = 0, upload_seg = 0, verify_hash = 0;
};
typedef std::vector<std::pair<uint64_t, uint64_t>> Ranges;
static uint64_t frame_no = 100, rec_value = 7, tl_seg = 0;
static const char* astc_fail = nullptr;
static Ranges dirty;
static void logf(const char*, ...) {}
static void memory_note_texture_upload(uint64_t, uint64_t) {}
static std::pair<uint32_t, uint32_t> verify_dim() { return {0, 0}; }
static uint64_t guest_hash(const Texture&, bool) { return 0; }
struct Host {
    int (*gpu_read)(uint64_t, void*, uint64_t);
    uint64_t (*tex_level_offset)(const nvn_texdesc*, unsigned);
};
static Host host_v{[](uint64_t, void*, uint64_t) { return 0; }, [](const nvn_texdesc*, unsigned) { return (uint64_t)0; }};
static Host* host = &host_v;
static std::mutex from_memory_mu;
static std::unordered_map<uint64_t, uint64_t> evicted_from_memory;
static uint64_t evicted_key(uint64_t gpu, uint32_t w, uint32_t h, uint32_t fmt) { return gpu ^ ((uint64_t)w << 40) ^ ((uint64_t)h << 20) ^ fmt; }

/* UPLOAD_NEVER */

// (texture_touch from its upload on: what the upload's outcome leaves in the texture)
static Texture* finish(Texture* tex, bool up_ok, bool partial, uint64_t gpu_dirty, bool sparse_written, uint32_t gen,
                       bool from_memory_taken) {
/* TAIL */

#define CHECK(c, what) do { if (!(c)) { std::printf("FAIL: %s\n", what); return 1; } } while (0)

int main() {
    {   // (a first upload that failed: not uploaded, tried again 30 frames on)
        Texture t;
        finish(&t, false, false, 0, false, 9, false);
        CHECK(!t.uploaded, "a texture whose first upload failed is marked uploaded: drawn empty until its memory is written");
        CHECK(t.upload_gen == 0, "its upload_gen moved on");
        CHECK(t.retry_frame == frame_no + 30, "it is not tried again 30 frames on");
    }
    {   // (a re-upload that failed: what the CPU and a GPU buffer wrote since stays to be taken)
        Texture t;
        t.uploaded = true, t.upload_gen = 5, t.gpu_wrote_seen = 42;   // (gpu_wrote_into found the GPU's write 77)
        finish(&t, false, true, 77, false, 9, false);
        CHECK(t.upload_gen == 5, "a failed re-upload moved upload_gen past what the CPU wrote: it is never taken");
        CHECK(t.gpu_wrote_seen == 42, "a failed re-upload kept the GPU buffer write as seen: it is never taken");
        CHECK(t.retry_frame == frame_no + 30, "it is not tried again 30 frames on");
    }
    {   // (one evicted and made again over storage render targets took, its entry taken to upload it from memory)
        Texture t;
        evicted_from_memory.clear();
        finish(&t, false, false, 0, false, 9, true);
        const auto e = evicted_from_memory.find(evicted_key(t.gpu, t.width, t.height, t.nvn_format));
        CHECK(e != evicted_from_memory.end() && e->second == t.guest_size,
              "its entry is gone: the next try takes the storage for rendered and marks it uploaded empty");
    }
    {   // (a BC3 one, as before)
        Texture t;
        t.bc = true;
        finish(&t, false, false, 0, false, 9, false);
        CHECK(!t.uploaded && t.retry_frame == frame_no + 30, "a BC3 texture whose upload failed is not tried again");
    }
    {   // (an image no upload takes: marked uploaded, not tried every 30 frames for ever)
        Texture t;
        t.samples = VK_SAMPLE_COUNT_4_BIT;
        finish(&t, false, false, 0, false, 9, false);
        CHECK(t.uploaded && t.upload_gen == 9 && t.retry_frame == 0, "a multisampled image is tried again for ever");
        Texture z;
        z.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        finish(&z, false, false, 0, false, 9, false);
        CHECK(z.uploaded && z.retry_frame == 0, "a depth-stencil image is tried again for ever");
    }
    {   // (one that worked)
        Texture t;
        t.uploaded = true, t.upload_gen = 5, t.gpu_written = true;
        finish(&t, true, false, 0, false, 9, false);
        CHECK(t.uploaded && t.upload_gen == 9 && !t.gpu_written, "an upload that worked is not taken");
    }
    std::printf("failed uploads: tried again with what they had to take\n");
    return 0;
}
"""


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_order(source):
    """texture_touch waits before it takes anything as seen"""
    touch = block(source, "Texture* texture_touch(Texture* tex, bool for_sampling) {")
    epoch = touch.index("    tex->checked_epoch = epoch;\n    // (longshot) one whose last upload failed")
    wait = touch.find("    if (tex->retry_frame > frame_no) return tex;")
    wrote = touch.index("gpu_wrote_into(*tex)")
    scan = touch.index("texture_dirty(*tex, since, dirty)")
    if not 0 <= epoch < wait < wrote < scan:
        raise SystemExit("texture_touch takes something as seen before a failed upload's wait")
    if touch.count("retry_frame > frame_no") != 1:
        raise SystemExit("texture_touch has more than one wait for a failed upload")
    taken = touch.index("from_memory_taken = true;")
    if not touch.index("evicted_from_memory.erase(e);") < taken < touch.index("const bool up_ok = upload("):
        raise SystemExit("an evicted texture's entry, taken before its upload, is not noted to be put back")
    if "if (upload_never(tex)) return false;" not in block(source, "bool upload_inner(Texture& tex, const Ranges* dirty) {"):
        raise SystemExit("upload_inner and texture_touch do not share the test for an image no upload takes")
    return touch


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    touch = check_order(source)
    fixture = (FIXTURE.replace("/* UPLOAD_NEVER */", block(source, "bool upload_never(const Texture& tex) {"))
               .replace("/* TAIL */", touch[touch.index("    if (up_ok) {"):]))
    with tempfile.TemporaryDirectory(prefix="longshot-upload-retry-") as temp:
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-Wno-unused-variable", "-Wno-format-security", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
