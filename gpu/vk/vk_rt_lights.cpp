// The game's local lights (lamps, torches, the fairy) for the ray tracing passes (docs/ray-tracing.md, Local lights). The game gives every
// lit draw a list of them in one storage block (the vertex stage's first: rt_lights_policy.h has its layout, found by JayDeGoodz in pull
// request #815, whose capture of it this takes over, its words read from the lit programs). It is read here once a frame, at the first draw into the scene's targets that has
// it: no pass of its own over the draws. The decoded lamps are kept; rt::lights(cmd) hands the frame's
// list to a pass as a GPU buffer (shaders/rt_lights.glsl), uploaded when it changed.
// RX_VK_RT_LIGHTS=1: the capture, on its own (no acceleration structures, no other part needed). RX_VK_RT_LIGHTS_LOG=<n>: every n-th frame
// with a list, one `vk: rt: lights:` line with the count and the first lamps. Off, the draw hook is one load (lights_on).
#include "vk_rt.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "rt_di_policy.h"   // (ours, not #727's)
#include "rt_lights_policy.h"
#include "vk_rt_emitters.h"
#include "vk_shader.h"
#include "vk_texture.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

rt_lights::Settings settings() {
    static const rt_lights::Settings s = [] {
        rt_lights::Settings r = rt_lights::settings_from(getenv("RX_VK_RT_LIGHTS"), getenv("RX_VK_RT_LIGHTS_LOG"));
        r.on = rt_di::lamp_list_wanted(r.on, mode());   // (ours, not #727's: bit 32 reads the list on its own)
        return r;
    }();
    return s;
}

struct State {
    std::mutex mu;
    std::atomic<uint64_t> done{~0ull};   // (the frame whose list was read, or whose attempts were used up: the draws after it return at once)
    uint64_t tries_frame = ~0ull;
    uint32_t tries = 0;                  // (blocks refused so far this frame)
    uint64_t refused_addr = 0, refused_size = 0;   // (the last block refused this frame: the draws after it that have the same one return at once)
    uint64_t frame = ~0ull;              // (the frame of `lamps`)
    std::vector<rt_lights::Lamp> lamps;
    uint64_t version = 0;                // (counts changes of `lamps`)
    uint64_t counted = 0;                // (frames with a list, for the log's cadence)
    bool told_found = false, told_refused = false, told_buffer = false, told_cut = false;
    VkBuffer buffer = VK_NULL_HANDLE;    // (the GPU list: made at the first rt::lights(), kept for the run as scene_materials is)
    VmaAllocation memory = nullptr;
    uint64_t uploaded = ~0ull;           // (the version in the buffer)
    uint32_t uploaded_count = 0;
    std::vector<uint8_t> bytes, sent;    // (the bytes made this call, and the ones in the buffer)
    std::vector<rt_lights::GpuLight> records;
    // (ours, not #727's: the light grid's buffer and what is in it; vk_rt_emitters.h grid_frame)
    VkBuffer grid_buffer = VK_NULL_HANDLE;
    VmaAllocation grid_memory = nullptr;
    emitters::GridFrame grid_io;
    bool grid_started = false;
};
State& st() {
    static State s;
    return s;
}

constexpr uint32_t kTries = 64;   // (different blocks a frame may be refused before the capture gives up on the frame: some of the scene's draws are given another storage block)

void log_lamps(const State& S, uint64_t frame) {
    char line[1024];
    int at = std::snprintf(line, sizeof line, "vk: rt: lights: frame %llu: %zu lamps", (unsigned long long)frame, S.lamps.size());
    for (size_t i = 0; i < S.lamps.size() && i < 4 && at > 0 && static_cast<size_t>(at) < sizeof line; i++) {
        const rt_lights::Lamp& l = S.lamps[i];
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "%s %s (%u) at %.2f %.2f %.2f range %.2f colour %.2f %.2f %.2f", i ? ";" : " :",
                            rt_lights::type_name(l.type), l.type, l.place[0], l.place[1], l.place[2], l.range, l.colour[0], l.colour[1], l.colour[2]);
        if ((l.type == rt_lights::kTypePoint || l.type == rt_lights::kTypeSpot) && at > 0 && static_cast<size_t>(at) < sizeof line)   // (the denominator: what a bulb's strength is compared with)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " denominator %.3g %.3g %.3g", l.quad[0], l.quad[1], l.quad[2]);
        if (l.type == rt_lights::kTypeSpot && at > 0 && static_cast<size_t>(at) < sizeof line)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " cone %.3f %.3f exp %.2f", l.cone[0], l.cone[1], l.exponent);
        else if (l.type == rt_lights::kTypeSphere && at > 0 && static_cast<size_t>(at) < sizeof line)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " radius %.3f", l.inv_radius > 0.0f ? 1.0f / l.inv_radius : 0.0f);
        if (l.glow && at > 0 && static_cast<size_t>(at) < sizeof line) at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " (glow)");
    }
    logf("%s", line);
}

}  // namespace

int lights_mode() { return settings().on ? 1 : 0; }

void lights_note_draw(const NvnState& s, const Program& p, uint32_t colours, VkFormat colour_format, VkFormat depth_format) {
    if (emitters::wants_light_block()) emitters::note_light_block(s);   // (ours, not #727's: `relcut=` of the control file compares a light with the scene's light now, read from the lit programs' light block)
    State& S = st();
    const uint64_t now = texture_frame_no();
    if (S.done.load(std::memory_order_relaxed) == now) return;
    // (any draw into the scene's targets, the scene's colour and D32F: the pre-pass's draws and the lit ones are given the list alike, and the
    // block's own shape says whether it is the list (rt_lights_policy.h). Which of a draw's stages stores colour, and whether it writes depth,
    // do not tell: the pre-pass's programs store a colour the pipeline masks off, and the lit draws only test the depth)
    (void)p;
    if (!colours || colour_format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || depth_format != VK_FORMAT_D32_SFLOAT) return;
    if (s.raster_discard) return;
    const nvn_p_bind_buf& list = s.ssbo[0][rt_lights::kBlock];
    if (!list.addr) return;
    std::lock_guard lk(S.mu);
    if (S.done.load(std::memory_order_relaxed) == now) return;
    if (S.tries_frame != now) S.tries_frame = now, S.tries = 0, S.refused_addr = 0, S.refused_size = 0;
    if (list.addr == S.refused_addr && list.size == S.refused_size) return;   // (the block the last draw had, refused already)
    std::vector<rt_lights::Lamp> found;
    const bool is_list = rt_lights::capture(
        settings(), list.addr, list.size, [](uint64_t at, void* to, uint64_t n) { return memory_read_as_submitted(at, to, n); }, found);
    if (!is_list) {
        S.refused_addr = list.addr, S.refused_size = list.size;
        if (++S.tries >= kTries) S.done.store(now, std::memory_order_relaxed);
        if (!S.told_refused && S.tries >= kTries) {
            S.told_refused = true;
            logf("vk: rt: lights: frame %llu: %u different storage blocks of the scene's draws are not the game's lamp list (last: %llu bytes)",
                 (unsigned long long)now, kTries, (unsigned long long)list.size);
        }
        return;
    }
    S.done.store(now, std::memory_order_relaxed);
    if (S.lamps != found) S.lamps = std::move(found), S.version++;
    S.frame = now;
    if (!S.told_found) {
        S.told_found = true;
        logf("vk: rt: lights: the game's lamp list found (frame %llu, %llu bytes, %zu lamps)", (unsigned long long)now,
             (unsigned long long)list.size, S.lamps.size());
    }
    if (settings().log_every && S.counted++ % settings().log_every == 0) log_lamps(S, now);
}

namespace {
uint64_t rt_grid_idle_bytes() { return 8 * 4; }
/// (ours, not #727's) Words into a buffer by vkCmdUpdateBuffer, 64 KB at a time (its most)
void update_words(VkCommandBuffer cmd, VkBuffer buffer, uint64_t word_offset, const uint32_t* data, size_t words) {
    constexpr size_t kChunk = 16384;
    for (size_t at = 0; at < words; at += kChunk)
        vkCmdUpdateBuffer(cmd, buffer, (word_offset + at) * 4, std::min(kChunk, words - at) * 4, data + at);
}
}  // namespace

Lights lights(VkCommandBuffer cmd) {
    Lights out;
    if (!lights_on()) return out;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.frame == ~0ull) return out;   // (no list seen yet)
    if (!S.buffer) {
        if (!create_device_buffer(rt_lights::kGpuBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, S.buffer, S.memory)) {
            S.buffer = VK_NULL_HANDLE;
            if (!S.told_buffer) S.told_buffer = true, logf("vk: rt: lights: the lamps' buffer was not made: no lights for the passes");
            return out;
        }
        S.uploaded = ~0ull;
    }
    // (the game's lamps: a short global list every pixel loops over. The lights we make are not in it: they are in the light grid, uploaded below)
    const uint32_t game_n = static_cast<uint32_t>(std::min<size_t>(S.lamps.size(), rt_lights::kGpuMost));
    std::vector<rt_lights::GpuLight>& records = S.records;
    records.clear();
    for (uint32_t i = 0; i < game_n; i++) records.push_back(rt_lights::gpu_light(S.lamps[i]));
    const uint32_t n = rt_lights::gpu_bytes_of(records, S.bytes);
    if (S.uploaded == ~0ull || S.bytes != S.sent) {
        if (S.lamps.size() > game_n && !S.told_cut) {
            S.told_cut = true;
            logf("vk: rt: lights: %zu lamps in the list, the first %u go to the passes", S.lamps.size(), game_n);
        }
        vkCmdUpdateBuffer(cmd, S.buffer, 0, S.bytes.size(), S.bytes.data());   // (1296 bytes at most: one update's most is 65536)
        full_barrier(cmd, "barrier (rt lights)");
        S.sent = S.bytes, S.uploaded = S.version, S.uploaded_count = n;
    }
    // (ours, not #727's: the light grid. A buffer of a header's size with no lights where the emitters are off: the passes bind it all the same)
    if (!S.grid_buffer) {
        const uint64_t bytes = emitters::wanted() ? emitters::grid_bytes() : rt_grid_idle_bytes();
        if (!create_device_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, S.grid_buffer, S.grid_memory)) {
            S.grid_buffer = VK_NULL_HANDLE;
            if (!S.told_buffer) S.told_buffer = true, logf("vk: rt: lights: the light grid's buffer was not made: no lantern lights for the passes");
        } else if (!emitters::wanted()) {
            const uint32_t none[8] = {};
            update_words(cmd, S.grid_buffer, 0, none, 8);
            full_barrier(cmd, "barrier (rt lights: the grid's header)");
        }
    }
    if (S.grid_buffer && emitters::wanted()) {
        emitters::GridFrame& io = S.grid_io;
        emitters::grid_frame(S.lamps, io);
        bool wrote = false;
        if (io.grid_changed && io.head.size() == 8) {
            update_words(cmd, S.grid_buffer, 0, io.head.data(), 8);
            update_words(cmd, S.grid_buffer, io.head[4], io.table.data(), io.table.size());
            update_words(cmd, S.grid_buffer, io.head[5], io.indices.data(), io.indices.size());
            wrote = true;
        }
        if (io.panes_changed && !io.panes.empty() && io.head.size() == 8) {   // (ours: the panes of the lights, the region at the header's word 7; the lights' words say where each light's are)
            update_words(cmd, S.grid_buffer, io.head[7], io.panes.data(), io.panes.size());
            wrote = true;
        }
        if (io.emissive_changed && !io.emissive.empty() && io.head.size() == 8) {   // (ours: the emissive triangles after the pane region, rt_emissive.h; the pool is written whole)
            update_words(cmd, S.grid_buffer, io.head[7] + io.capacity * rt_emitters::kPatchesMax * rt_emitters::kPatchWords, io.emissive.data(), io.emissive.size());
            wrote = true;
        }
        if (io.lights_changed || io.grid_changed) {   // (a rebuilt grid has new numbers: the lights' words are made again with it)
            update_words(cmd, S.grid_buffer, 8, io.lights.data(), std::min<size_t>(io.lights.size(), static_cast<size_t>(io.count) * 20));
            wrote = true;
        }
        if (wrote) full_barrier(cmd, "barrier (rt lights: the grid)");
    }
    out.buffer = S.buffer, out.count = S.uploaded_count, out.frame = S.frame, out.grid = S.grid_buffer;
    return out;
}

}  // namespace mkwvk::rt
