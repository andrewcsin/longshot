// No game or GPU: vk_replay.cpp's shot asks (the control bridge's shots and the bug report's picture) run on a made-up
// present; the blit, the readback copy and the PNG writer are stand-ins that note the size each is given.
#include <vulkan/vulkan.h>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "vk_present_rect.h"
using VmaAllocation = void*;
struct MkwVkHost { float (*aspect_ratio)(void); };
float g_aspect = 0.0f;
float aspect_now() { return g_aspect; }
const MkwVkHost host_here{aspect_now};
void need(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
namespace mkwvk {
const MkwVkHost* host = &host_here;
const uint32_t kShotW = 1280, kShotH = 720;
int64_t presents = 0;
uint64_t done_value = 0;
uint64_t completed() { return done_value; }
bool shot_dimensions_ready() { return true; }
void logf(const char*, ...) {}
std::vector<uint8_t> buffer_bytes;
bool create_image(const VkImageCreateInfo& ci, VkImage& image, VmaAllocation& allocation, bool = false, bool = false, bool = false) {
    need(ci.extent.width == kShotW && ci.extent.height == kShotH, "the shot's image is not kShotW x kShotH");
    image = reinterpret_cast<VkImage>(uintptr_t(7)), allocation = nullptr;
    return true;
}
bool create_buffer(uint64_t size, VkBufferUsageFlags, bool, VkBuffer& buffer, VmaAllocation& allocation, void** mapped,
                   bool = false) {
    buffer_bytes.assign(size, 0);
    buffer = reinterpret_cast<VkBuffer>(uintptr_t(8)), allocation = nullptr, *mapped = buffer_bytes.data();
    return true;
}
void destroy_image(VkImage, VmaAllocation) {}
void image_barrier(VkCommandBuffer, VkImage, VkImageLayout, VkImageLayout) {}
uint64_t barrier_bytes = 0, invalidated_bytes = 0;   // (what the GPU's write and the CPU's read of the readback cover)
void capture_host_read_barrier(VkCommandBuffer, VkBuffer, VkDeviceSize bytes) { barrier_bytes = bytes; }
void invalidate_mapped(VmaAllocation, uint64_t bytes) { invalidated_bytes = bytes; }
PresentRect blitted{0, 0, 0, 0};   // (where the picture was scaled to in the shot's image)
void blit_crop_to_rect(VkCommandBuffer, VkImage, uint32_t, uint32_t, const int*, VkImage, VkImageLayout, PresentRect rect) {
    blitted = rect;
}
[[maybe_unused]] void blit_crop(VkCommandBuffer cmd, VkImage src, uint32_t sw, uint32_t sh, const int crop[4], VkImage dst,
                                VkImageLayout layout, uint32_t dw, uint32_t dh) {
    blit_crop_to_rect(cmd, src, sw, sh, crop, dst, layout, {0, 0, dw, dh});
}
std::atomic<uint32_t> png_w{0}, png_h{0};
std::atomic<size_t> png_bytes_ok{0};
bool write_png(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h) {
    png_w = w, png_h = h;
    // (the pixels handed over: the rows of the picture as copied, w x h)
    png_bytes_ok = rgba && rgba[0] == 0x11 && rgba[(size_t)w * h * 4 - 1] == 0x22;
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fputs("png", f);
    std::fclose(f);
    return true;
}
}  // namespace mkwvk
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t n,
                                                  const VkBufferImageCopy* c) {
    need(n == 1, "one region copied back");
    const uint32_t row = c->bufferRowLength ? c->bufferRowLength : c->imageExtent.width;
    need(c->imageOffset.x == 0 && c->imageOffset.y == 0, "the picture copied back from its image's corner");
    const size_t bytes = (size_t)row * c->imageExtent.height * 4;
    need(bytes <= mkwvk::buffer_bytes.size(), "the copy back is larger than the shot's buffer");
    std::memset(mkwvk::buffer_bytes.data(), 0x55, mkwvk::buffer_bytes.size());
    mkwvk::buffer_bytes[0] = 0x11, mkwvk::buffer_bytes[bytes - 1] = 0x22;   // (the first and last byte the copy writes)
}
namespace mkwvk {
// PRODUCTION
}  // namespace mkwvk

std::atomic<int> done_ok{-1};
void done(void*, int64_t, int ok) { done_ok = ok; }

int main(int argc, char** argv) {
    need(argc == 6, "usage: <case> <aspect> <source w> <source h> <want WxH>");
    const std::string which = argv[1];
    g_aspect = (float)std::atof(argv[2]);
    const uint32_t sw = (uint32_t)std::atoi(argv[3]), sh = (uint32_t)std::atoi(argv[4]);
    uint32_t want_w = 0, want_h = 0;
    need(std::sscanf(argv[5], "%ux%u", &want_w, &want_h) == 2, "want WxH");
    const std::string path = std::string(std::getenv("PICTURE_DIR") ? std::getenv("PICTURE_DIR") : ".") + "/" + which + ".png";
    // the bug report's picture (vk_menu.cpp bug_report_picture), or the control bridge's shot (host/control.c, after -1)
    const int asked = which.rfind("report", 0) == 0 ? mkwvk::shot_ask_next(path.c_str(), done, nullptr)
                                                     : mkwvk::shot_ask(path.c_str(), -1, done, nullptr);
    need(asked == 1, "the shot was not taken in");
    mkwvk::presents = 1;
    const VkImage src = reinterpret_cast<VkImage>(uintptr_t(3));
    const VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t(4));
    // (CROP=x,y,w,h: the part of the frame the window shows, as the window's present passes it)
    int crop[4] = {0, 0, 0, 0};
    const char* c = std::getenv("CROP");
    const bool cropped = c && *c && std::sscanf(c, "%d,%d,%d,%d", &crop[0], &crop[1], &crop[2], &crop[3]) == 4;
    mkwvk::shot_ask_record(cmd, src, sw, sh, cropped ? crop : nullptr, 5);
    mkwvk::done_value = 5;
    mkwvk::shot_ask_take();
    for (int i = 0; i < 400 && done_ok < 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    need(done_ok == 1, "the picture was not written");
    std::printf("%s: aspect %.4f, a %ux%u frame: blitted to %ux%u at %u,%u; the PNG %ux%u\n", which.c_str(), g_aspect, sw, sh,
                mkwvk::blitted.w, mkwvk::blitted.h, mkwvk::blitted.x, mkwvk::blitted.y, mkwvk::png_w.load(),
                mkwvk::png_h.load());
    need(mkwvk::png_w == want_w && mkwvk::png_h == want_h, "the picture's size is not the screen's shape");
    need(mkwvk::blitted.x == 0 && mkwvk::blitted.y == 0 && mkwvk::blitted.w == want_w && mkwvk::blitted.h == want_h,
         "the frame was not scaled to the picture's own size, at the image's corner");
    need(mkwvk::png_bytes_ok, "the PNG was not given the copied picture's rows");
    const uint64_t bytes = (uint64_t)want_w * want_h * 4;
    need(mkwvk::barrier_bytes >= bytes && mkwvk::invalidated_bytes >= bytes,
         "the readback's barrier or the CPU's view of it covers less than the picture");
    return 0;
}
