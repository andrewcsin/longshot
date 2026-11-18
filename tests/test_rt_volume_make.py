"""The fog volume's store is made, or says why not (vk_rt_path.cpp volume_make): a failure to make anything cannot pass silently.

In the full6 run the store's pieces were never made and the fill never ran, with no Vulkan error and no line saying why: volume_make set the fill pipe's own `tried` flag before calling make_pipe, whose first
lines are `if (p.pipeline) return true; if (p.tried) return false;`, so make_pipe refused at once without making or saying anything. This takes volume_make's own text out of vk_rt_path.cpp and runs it in
C++ against stand-ins for Vulkan (make_pipe with the real head lines, images, the buffer, the device's format answer), with these outcomes:

  1. everything is made: it returns true, the pipeline IS made (what the bug broke), and a second call is true too;
  2. the device does not offer the store's format as a 3D storage image: false, with a reason and a log line, nothing made;
  3. the store's image cannot be made: false, the reason names the store;
  4. the owner stamps' image cannot be made: false, names them;
  5. the block's buffer cannot be made: false, names it;
  6. the fill pipeline cannot be made: false, names the pipeline, make_pipe's own line is the cause's; a second call says the same without trying again;
  and every `return false` of volume_make goes through fail() (which logs), and volume_make never sets a pipe's own `tried`.

python -I -B tests/test_rt_volume_make.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

STUBS = r"""
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
using VkFormat = int;
using VkImageUsageFlags = unsigned;
using VkResult = int;
using VkCommandBuffer = void*;
using VkBuffer = void*;
using VmaAllocation = void*;
constexpr VkResult VK_SUCCESS = 0;
constexpr VkFormat VK_FORMAT_R16G16B16A16_SFLOAT = 97, VK_FORMAT_R32_UINT = 98;
constexpr unsigned VK_IMAGE_USAGE_STORAGE_BIT = 8, VK_IMAGE_USAGE_SAMPLED_BIT = 4, VK_IMAGE_USAGE_TRANSFER_DST_BIT = 2, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT = 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT = 32, VK_BUFFER_USAGE_TRANSFER_DST_BIT = 1;
constexpr int VK_IMAGE_TYPE_3D = 2, VK_IMAGE_TILING_OPTIMAL = 0;
struct Ext { uint32_t width, height, depth; };
struct VkImageFormatProperties { Ext maxExtent; };
struct Dev { void* physical = nullptr; } dev;
static VkResult format_result[2] = {0, 0};
static uint32_t format_depth = 2048;
VkResult vkGetPhysicalDeviceImageFormatProperties(void*, VkFormat f, int, int, VkImageUsageFlags, unsigned, VkImageFormatProperties* p) {
    p->maxExtent = {2048, 2048, format_depth};
    return format_result[f == VK_FORMAT_R32_UINT ? 1 : 0];
}
static std::vector<std::string> lines;
void logf(const char* fmt, ...) {
    char buf[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    lines.push_back(buf);
}
struct Image { void* image = nullptr; void* view = nullptr; };
struct Pipe { void* pipeline = nullptr; void* layout = nullptr; bool tried = false; };
constexpr int kSampler = 1, kStorage = 2, kBuffer = 3, kUniform = 4;
constexpr unsigned kFrameSlots = 8;
const uint32_t RT_VOLUME_FILL_COMP_SPV[] = {1, 2, 3};
const uint32_t RT_VOLUME_CHECK_COMP_SPV[] = {4, 5, 6};
const uint32_t RT_VOLUME_CAL_COMP_SPV[] = {7, 8, 9};
struct State {
    Image vol_dummy, vol_store, vol_owner;
    Pipe vol_fill, vol_check, vol_cal_pipe;
    VkBuffer vol_cal = nullptr;
    VmaAllocation vol_cal_memory = nullptr;
    volatile uint32_t* vol_cal_at = nullptr;
    VkBuffer vol_ubo = nullptr;
    VmaAllocation vol_ubo_memory = nullptr;
    uint8_t* vol_ubo_at = nullptr;
    std::string vol_made_why;
};
static bool fail_image[3] = {false, false, false}, fail_buffer = false, fail_pipe = false;
static int image_calls = 0, pipe_tries = 0;
static uint8_t block_memory[8 * 512];
bool make_image3d(VkCommandBuffer, Image& im, VkFormat, uint32_t, uint32_t, uint32_t, uint32_t texel_bytes) {
    image_calls++;
    const int which = texel_bytes == 8 ? (im.image == nullptr && &im == nullptr ? 0 : 1) : 2;   // (the stand-in and the store are 8 bytes, the stamps 4)
    (void)which;
    return false;
}
bool create_buffer(uint64_t, unsigned, bool, VkBuffer& b, VmaAllocation& m, void** at) {
    if (fail_buffer) return false;
    b = block_memory, m = block_memory, *at = block_memory;
    return true;
}
// (make_pipe's head, as vk_rt_path.cpp has it: checked by the test against the file's text)
bool make_pipe(Pipe& p, const uint32_t*, size_t, const std::vector<int>&, uint32_t, const char* what) {
    if (p.pipeline) return true;
    if (p.tried) return false;
    p.tried = true;
    pipe_tries++;
    if (fail_pipe) return logf("vk: rt path: the %s pipeline was not made", what), false;
    p.pipeline = block_memory;
    return true;
}
"""


def function_of(text, head):
    i = text.index(head)
    j = text.index("\n}\n", i)
    return text[i:j + 3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    host = (ROOT / "gpu/vk/vk_rt_path.cpp").read_text(encoding="utf-8")
    make = function_of(host, "bool volume_make(VkCommandBuffer cmd, State& k, std::string& why) {")
    bad = []
    head = function_of(host, "bool make_pipe(Pipe& p, const uint32_t* code")
    if "    if (p.pipeline) return true;\n    if (p.tried) return false;\n    p.tried = true;\n" not in head:
        bad.append("make_pipe's head is not what the stand-in has (if (p.pipeline) return true; if (p.tried) return false; p.tried = true;)")
    if re.search(r"vol_fill\.tried\s*=", make):
        bad.append("volume_make sets the fill pipe's own `tried`: make_pipe then refuses without trying or saying (the full6 run)")
    # every `return false` goes through fail() (the lambda that logs), apart from the cached one and the lambda itself
    returns = [l.strip() for l in make.splitlines() if "return" in l and "false" in l]
    for l in returns:
        if not ("fail(" in l or "return why = k.vol_made_why, false" in l or "return false" == l.rstrip(";") and False):
            if "const auto fail" not in l and "k.vol_made_why = what" not in l:
                bad.append("a return false of volume_make that does not go through fail(): " + l[:120])
    if bad:
        for b in bad:
            print("FAIL: " + b)
        return 1
    # the make_image3d stand-in: fails by the image asked for (its byte size and extent say which)
    stubs = STUBS.replace("""bool make_image3d(VkCommandBuffer, Image& im, VkFormat, uint32_t, uint32_t, uint32_t, uint32_t texel_bytes) {
    image_calls++;
    const int which = texel_bytes == 8 ? (im.image == nullptr && &im == nullptr ? 0 : 1) : 2;   // (the stand-in and the store are 8 bytes, the stamps 4)
    (void)which;
    return false;
}""", """bool make_image3d(VkCommandBuffer, Image& im, VkFormat, uint32_t w, uint32_t, uint32_t, uint32_t texel_bytes) {
    image_calls++;
    const int which = texel_bytes == 4 ? 2 : (w == 1 ? 0 : 1);   // (0 the stand-in, 1 the store, 2 the stamps)
    if (fail_image[which]) return false;
    im.image = block_memory, im.view = block_memory;
    return true;
}""")
    driver = stubs + "\n" + make + r"""
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
static void reset() { format_result[0] = format_result[1] = 0, format_depth = 2048, fail_image[0] = fail_image[1] = fail_image[2] = fail_buffer = fail_pipe = false, image_calls = pipe_tries = 0, lines.clear(); }
int main() {
    {   // 1. everything is made
        reset();
        State k;
        std::string why;
        CHECK(volume_make(nullptr, k, why));
        CHECK(k.vol_fill.pipeline != nullptr && k.vol_store.image && k.vol_owner.image && k.vol_dummy.image && k.vol_ubo && k.vol_ubo_at && k.vol_cal && k.vol_cal_at && k.vol_cal_pipe.pipeline);
        CHECK(pipe_tries == 3 && why.empty());   // (the fill pipeline, the check's and the calibration's resolve)
        CHECK(volume_make(nullptr, k, why) && pipe_tries == 3);   // (a second call is true and makes nothing again)
    }
    {   // 2. the device does not offer the store's format
        reset();
        format_result[0] = -11;
        State k;
        std::string why;
        CHECK(!volume_make(nullptr, k, why) && has(why, "the store (rgba16f)") && !k.vol_made_why.empty());
        CHECK(k.vol_fill.pipeline == nullptr && image_calls == 0);
        bool said = false;
        for (const std::string& l : lines) said |= has(l, "the fog volume:") && has(l, "not offered");
        CHECK(said);
        std::string again;
        CHECK(!volume_make(nullptr, k, again) && again == why);   // (the same reason, without asking again)
        reset();
        format_depth = 64;   // (a device with a 3D extent under 192 deep)
        State j;
        CHECK(!volume_make(nullptr, j, why) && has(why, "not offered"));
    }
    {   // 3. the store's image
        reset();
        fail_image[1] = true;
        State k;
        std::string why;
        CHECK(!volume_make(nullptr, k, why) && has(why, "store image") && k.vol_fill.pipeline == nullptr);
    }
    {   // 4. the stamps' image
        reset();
        fail_image[2] = true;
        State k;
        std::string why;
        CHECK(!volume_make(nullptr, k, why) && has(why, "owner stamps"));
    }
    {   // 5. the block's buffer
        reset();
        fail_buffer = true;
        State k;
        std::string why;
        CHECK(!volume_make(nullptr, k, why) && has(why, "block's buffer"));
    }
    {   // 6. the fill pipeline
        reset();
        fail_pipe = true;
        State k;
        std::string why;
        CHECK(!volume_make(nullptr, k, why) && has(why, "fill pipeline") && pipe_tries == 1);
        bool cause = false;
        for (const std::string& l : lines) cause |= has(l, "the fog volume store pipeline was not made");
        CHECK(cause);
        std::string again;
        CHECK(!volume_make(nullptr, k, again) && again == why && pipe_tries == 1);   // (said again, not tried again)
        for (const std::string& l : lines) (void)l;
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "make.cpp", Path(tmp) / "make.exe"
        src.write_text(driver, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wno-unused-function", "-Wno-unused-parameter", str(src), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print("FAIL: volume_make did not build against the stand-ins:\n" + r.stderr[-3000:])
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout.strip())
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
