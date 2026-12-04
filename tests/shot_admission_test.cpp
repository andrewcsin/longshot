// Stubs for Vulkan and the filesystem. The actual admission, readback and writer functions are inserted.
#include <atomic>
#include <cassert>
#include <algorithm>
#include <string_view>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using VkCommandBuffer = int;
using VkImage = int;
using VkBuffer = int;
using VkDeviceSize = uint64_t;
using VmaAllocation = void*;
constexpr int VK_NULL_HANDLE = 0, VK_IMAGE_LAYOUT_UNDEFINED = 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 1,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 2, VK_IMAGE_ASPECT_COLOR_BIT = 1;
struct Subresource { int aspect, mip, layer, count; };
struct Offset { int x, y, z; };
struct Extent { uint32_t w, h, d; };
struct VkBufferImageCopy { uint64_t bytes; int row, height; Subresource resource; Offset origin; Extent extent; };
struct PresentSourceRect { uint32_t w, h; };
constexpr uint32_t kShotW = 2, kShotH = 2;
static int64_t presents = 0;
static uint64_t completed_value = 0;
static bool dimensions_ready = true;
uint64_t completed() { return completed_value; }
bool shot_dimensions_ready() { return dimensions_ready; }
PresentSourceRect present_source_rect(uint32_t w, uint32_t h, const int[4]) { return {w, h}; }
void image_barrier(VkCommandBuffer, VkImage, int, int) {}
void blit_crop(VkCommandBuffer, VkImage, uint32_t, uint32_t, const int[4], VkImage, int, uint32_t, uint32_t) {}
void vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage, int, VkBuffer, int, const VkBufferImageCopy*) {}
void capture_host_read_barrier(VkCommandBuffer, VkBuffer, VkDeviceSize) {}
void invalidate_mapped(VmaAllocation, VkDeviceSize) {}
void logf(const char*, ...) {}

static std::mutex probe_mu;
static std::condition_variable probe_changed;
static bool writing = false, release_writer = false, should_write = false;
static int callbacks = 0, last_ok = -1;
bool write_png(const char* path, const uint8_t*, uint32_t, uint32_t) {
    std::unique_lock lock(probe_mu);
    writing = true;
    probe_changed.notify_all();
    if (!probe_changed.wait_for(lock, std::chrono::seconds(5), [] { return release_writer; })) std::abort();
    if (!should_write) return false;
    FILE* file = std::fopen(path, "wb");
    return file && std::fclose(file) == 0;
}
void done(void*, int64_t, int ok) {
    std::lock_guard lock(probe_mu);
    last_ok = ok;
    ++callbacks;
    probe_changed.notify_all();
}

using VkImageView = int;
static bool menu_record_test_image(VkCommandBuffer, VkImage, VkImageView, uint32_t, uint32_t) { return true; }
static int write_shot_pair(const std::string&, const uint8_t*, const uint8_t*, uint32_t, uint32_t, std::string&) { return 1; }
bool shot_ask_init(uint32_t w, uint32_t h, bool pair);
/* PRODUCTION */

bool shot_ask_init(uint32_t w, uint32_t h, bool pair) {
    (void)pair;
    static uint8_t pixels[16];
    ask_w = w;
    ask_h = h;
    ask_map = pixels;
    return w == 2 && h == 2;
}
void next_present() {
    const int crop[4] = {};
    ++presents;
    std::mutex ui;
    std::unique_lock ui_lock(ui, std::defer_lock);
    shot_ask_record(1, 1, kShotW, kShotH, crop, static_cast<uint64_t>(presents), ui_lock);
}
void begin_writer() {
    completed_value = static_cast<uint64_t>(presents);
    shot_ask_take();
    std::unique_lock lock(probe_mu);
    assert(probe_changed.wait_for(lock, std::chrono::seconds(5), [] { return writing; }));
}
void finish_writer(int expected) {
    std::unique_lock lock(probe_mu);
    const int previous = callbacks;
    release_writer = true;
    probe_changed.notify_all();
    assert(probe_changed.wait_for(lock, std::chrono::seconds(5), [&] { return callbacks > previous; }));
    assert(last_ok == expected);
    writing = release_writer = false;
}

int main() {
    assert(!shot_full("", done, nullptr));
    assert(!shot_ask("unused.png", -1, nullptr, nullptr));
    for (int i = 0; i < 8; ++i) {
        assert(shot_ask("bridge.png", -1, done, nullptr));
        assert(shot_full("mod.png", done, nullptr));
    }
    assert(!shot_full("busy.png", done, nullptr));
    next_present();
    if (shot_full("busy.png", done, nullptr)) {
        std::fputs("readback freed admission before completion\n", stderr);
        return 1;
    }
    should_write = true;
    begin_writer();
    assert(!shot_ask("busy.png", -1, done, nullptr));
    finish_writer(1);
    assert(shot_ask("next.png", -1, done, nullptr));
    assert(!shot_full("busy.png", done, nullptr));

    next_present();
    should_write = false;
    begin_writer();
    assert(!shot_full("busy.png", done, nullptr));
    finish_writer(0);
    assert(shot_full("next.png", done, nullptr));
    assert(!shot_full("busy.png", done, nullptr));

    dimensions_ready = false;
    next_present();
    assert(last_ok == 0 && callbacks == 3);
    assert(shot_ask("next.png", -1, done, nullptr));
    assert(!shot_full("busy.png", done, nullptr));
    std::puts("shot admission covers queued, readback and writing phases and returns capacity after success or failure");
}
