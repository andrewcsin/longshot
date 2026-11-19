// (longshot) The map editor's depth pick (vk_editor_depth.h). THE COPY IS RECORDED THROUGH THE TREE'S MACROS: this file includes vk_work.h last, so
// vkCmdCopyImageToBuffer is the recorder's, in the command buffer in order with the pass's own commands, as probe_image's is. The depth image is in
// VK_IMAGE_LAYOUT_GENERAL there (the tree keeps every image in it), so there is no layout transition: full_barrier before the copy (the pass's
// writes) and after it (the next pass's use). One buffer of four 16-byte places, made once at the first request.
#include "vk_editor_depth.h"

#include <atomic>
#include <cstdlib>
#include <mutex>

#include "longshot_env.h"
#include "vk_editor_depth_logic.h"
#include "vk_texture.h"
#include "vk_work.h"   // (last: it turns the vkCmd calls below into the recorder's)

namespace mkwvk::editor_depth {
namespace {

constexpr uint32_t kSentinel = 0xDEADBEEFu;
constexpr int kSlots = 4;
constexpr int kPollsBeforeGivingUp = 900;   // (presents a request waits for a pass that draws the scene's depth)

struct Slot {
    enum State { kFree, kQueued, kRecorded, kFailed } state = kFree;
    uint32_t x = 0, y = 0;
    uint64_t frame = 0;   // recorded in
    uint64_t sent = 0;    // the timeline value to be reached before the read
    uint32_t format = 0;
    int polls = 0;
    int skips = 0;        // passes that drew the scene's depth but are too small for the texel
    std::string why;
};

std::mutex g_mu;
Slot g_slots[kSlots];
std::atomic<bool> g_wants{false}, g_editor_on{false};
VkBuffer g_buf = VK_NULL_HANDLE;
VmaAllocation g_mem = nullptr;
volatile uint32_t* g_map = nullptr;
std::atomic<const Texture*> g_scene_depth{nullptr};
std::atomic<uint32_t> g_scene_w{0}, g_scene_h{0};
std::string g_status;
std::atomic<uint64_t> g_requests{0}, g_recorded{0}, g_read{0}, g_failed{0};   // (the proof that nothing is recorded but for a request: they end equal)

void update_wants() {   // (g_mu held)
    bool any = false;
    for (const Slot& s : g_slots) any = any || s.state == Slot::kQueued || s.state == Slot::kRecorded;
    g_wants.store(any, std::memory_order_relaxed);
}

/// Every waiting request fails with the reason (a depth that cannot be copied is not tried again by the same click)
void refuse(const char* why) {   // (g_mu held)
    g_status = why;
    for (Slot& s : g_slots)
        if (s.state == Slot::kQueued || s.state == Slot::kRecorded) s.state = Slot::kFailed, s.why = why;
    update_wants();
}

}  // namespace

bool switch_on() {
    static const bool on = enabled_by(std::getenv("RX_VK_EDITOR_DEPTH"));   // (on by default; RX_VK_EDITOR_DEPTH=0 turns it off)
    return on;
}

void set_editor_on(bool on) { g_editor_on.store(on, std::memory_order_relaxed); }

bool wants() { return g_wants.load(std::memory_order_relaxed); }

void note_scene_target(const Texture* depth, uint32_t width, uint32_t height) {
    g_scene_depth.store(depth, std::memory_order_relaxed), g_scene_w.store(width, std::memory_order_relaxed), g_scene_h.store(height, std::memory_order_relaxed);
}

const std::string& status() { return g_status; }

void log_counters(const char* when) {
    const uint64_t q = g_requests.load(), c = g_recorded.load(), r = g_read.load(), f = g_failed.load();
    const uint64_t flying = q >= r + f ? q - r - f : 0;
    logf("vk: map editor: depth pick (%s): %llu requests made, %llu copies recorded, %llu results read, %llu failed or dropped, %llu still in flight: %s", when, (unsigned long long)q, (unsigned long long)c,
         (unsigned long long)r, (unsigned long long)f, (unsigned long long)flying,
         q == r + f + flying && c <= q && r <= c ? "BALANCED: every request is read, counted as failed or in flight, and nothing was recorded without one" : "NOT BALANCED (see the log above)");
}

void abandon_all() {
    std::lock_guard lk(g_mu);
    for (Slot& s : g_slots) {
        if (s.state != Slot::kFree) g_failed.fetch_add(1, std::memory_order_relaxed);   // (dropped: counted, so the line still adds up)
        s = Slot{};
    }
    update_wants();
}

int request(uint32_t texel_x, uint32_t texel_y) {
    if (!switch_on() || !g_editor_on.load(std::memory_order_relaxed)) return -1;
    static const bool at_exit = std::atexit([] { log_counters("the run ended"); }) == 0;   // (the proof line, once, at the end of a run)
    (void)at_exit;
    std::lock_guard lk(g_mu);
    if (!g_buf) {   // (once)
        void* map = nullptr;
        if (!create_buffer(uint64_t{kSlots} * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, g_buf, g_mem, &map) || !map) {
            g_buf = VK_NULL_HANDLE, g_status = "the depth pick's buffer could not be made";
            return -1;
        }
        g_map = (volatile uint32_t*)map;
    }
    for (int i = 0; i < kSlots; i++) {
        if (g_slots[i].state != Slot::kFree) continue;
        g_slots[i] = Slot{};
        g_slots[i].state = Slot::kQueued, g_slots[i].x = texel_x, g_slots[i].y = texel_y;
        for (int k = 0; k < 4; k++) g_map[i * 4 + k] = kSentinel;   // (until the copy has run)
        g_status.clear();
        g_requests.fetch_add(1, std::memory_order_relaxed);
        update_wants();
        return i;
    }
    return -1;
}

Poll poll(int id, Result* out, std::string* why) {
    if (id < 0 || id >= kSlots) return *why = "no such request", Poll::kFailed;
    std::lock_guard lk(g_mu);
    Slot& s = g_slots[id];
    const auto fail = [&](const std::string& text) {
        g_failed.fetch_add(1, std::memory_order_relaxed);
        *why = text, s.state = Slot::kFree;
        update_wants();
        return Poll::kFailed;
    };
    switch (s.state) {
    case Slot::kFree: return fail("the request is not there");
    case Slot::kFailed: return fail(s.why);
    case Slot::kQueued:
        if (++s.polls > kPollsBeforeGivingUp) return fail("no pass drew the scene's depth in " + std::to_string(kPollsBeforeGivingUp) + " presents");
        return Poll::kWaiting;
    case Slot::kRecorded: {
        // (the frame the copy was recorded in is over: its recordings are all submitted; the copy is done when the GPU has passed what was sent by now)
        if (texture_frame_no() <= s.frame) return Poll::kWaiting;
        if (!s.sent) s.sent = std::max<uint64_t>(vk_timeline_sent(), 1);
        if (vk_timeline_completed() < s.sent) return Poll::kWaiting;
        invalidate_mapped(g_mem, uint64_t{kSlots} * 16);   // (non-coherent host memory: what the GPU wrote)
        const uint32_t word = g_map[id * 4];
        if (word == kSentinel) return fail("the copy did not run");
        out->word = word, out->format = s.format, out->frame = s.frame;
        g_read.fetch_add(1, std::memory_order_relaxed);
        s.state = Slot::kFree;
        update_wants();
        return Poll::kDone;
    }
    }
    return Poll::kWaiting;
}

void note_pass_end(VkCommandBuffer cmd, Texture* depth, uint32_t level, uint32_t layer, uint32_t width, uint32_t height) {
    if (!wants() || !depth || !depth->image || depth == nullptr || depth != g_scene_depth.load(std::memory_order_relaxed)) return;
    std::lock_guard lk(g_mu);
    if (depth->samples != VK_SAMPLE_COUNT_1_BIT) return refuse("the scene's depth is multisampled: a copy of it is not allowed, no depth pick");
    if (!(depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) return refuse("the scene's depth image has no depth aspect");
    if (kind_of_format((uint32_t)depth->format) == Kind::kUnsupported)
        return refuse(("the scene's depth format " + std::to_string((unsigned)depth->format) + " is not handled (D32, D24 and D16 are): no depth pick").c_str());
    if (level != 0 || width != g_scene_w.load(std::memory_order_relaxed) || height != g_scene_h.load(std::memory_order_relaxed)) return;
    const uint64_t frame = texture_frame_no();
    VkBufferImageCopy copies[kSlots];
    int slot_of[kSlots], n = 0;
    for (int i = 0; i < kSlots; i++) {
        Slot& s = g_slots[i];
        const bool open = s.state == Slot::kQueued || (s.state == Slot::kRecorded && s.frame == frame);   // (a frame's later passes record again: the last is the final depth)
        if (open && s.state == Slot::kQueued && (s.x >= width || s.y >= height)) {   // (a pass of another size drew it: tried again with the next, and failed, counted, after many)
            if (++g_slots[i].skips > 120) {
                g_slots[i].state = Slot::kFailed;
                g_slots[i].why = "the texel (" + std::to_string(s.x) + ", " + std::to_string(s.y) + ") is outside the passes that drew the scene's depth (" + std::to_string(width) + "x" + std::to_string(height) + ")";
            }
            continue;
        }
        if (!open || s.x >= width || s.y >= height) continue;
        copies[n] = VkBufferImageCopy{(VkDeviceSize)i * 16, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, level, std::min(layer, depth->layers - 1), 1}, {(int32_t)s.x, (int32_t)s.y, 0}, {1, 1, 1}};
        slot_of[n++] = i;
    }
    if (!n) return;
    full_barrier(cmd, "barrier (before the editor's depth read)");   // (the pass's writes to the depth)
    for (int k = 0; k < n; k++) vkCmdCopyImageToBuffer(cmd, depth->image, VK_IMAGE_LAYOUT_GENERAL, g_buf, 1, &copies[k]);
    full_barrier(cmd, "barrier (after the editor's depth read)");
    for (int k = 0; k < n; k++) {
        Slot& s = g_slots[slot_of[k]];
        if (s.state == Slot::kQueued) g_recorded.fetch_add(1, std::memory_order_relaxed);   // (once per request: a frame's later passes record the same one again)
        s.state = Slot::kRecorded, s.frame = frame, s.format = (uint32_t)depth->format, s.sent = 0;
    }
    update_wants();
}

}  // namespace mkwvk::editor_depth
