// Global illumination's hit: see vk_rt_gi_hit.h
#include "vk_rt_gi_hit.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "rt_di_policy.h"   // (kInjectScale: the grid's lights in the picture's units)
#include "vk_internal.h"
#include "vk_rt_alphax.h"
#include "vk_rt_bindless.h"
#include "vk_rt_hitrec.h"
#include "vk_rt_show.h"   // (LampRules: the shadow rays of the lights at a hit are the Lamps picture's)
#include "vk_work.h"      // (after the others: counts the commands that do GPU work, for full_barrier)

#include "shaders/rt_gi_trace_hit_alpha_comp_spv.h"
#include "shaders/rt_gi_trace_hit_alpha_exact_comp_spv.h"
#include "shaders/rt_gi_trace_hit_alpha_exact_fetch_comp_spv.h"
#include "shaders/rt_gi_trace_hit_alpha_exact_fetch_lite_comp_spv.h"
#include "shaders/rt_gi_trace_hit_alpha_fetch_comp_spv.h"
#include "shaders/rt_gi_trace_hit_full_comp_spv.h"
#include "shaders/rt_gi_trace_hit_rq_comp_spv.h"

namespace mkwvk::rt::gihit {
namespace {

constexpr uint32_t kExtraSlots = 8, kExtraStride = 256, kDummyBytes = 256, kCountWords = 16, kCountEvery = 16, kCountRead = 8;

enum class Mode { kOff, kOn, kNoGuess, kLite };

struct Live {
    int hit = 1;       // (the colour: 0 off, 1 on, 2 on without the one-texture guess)
    int lights = 1;
    int rays = 1;
    int ops = 128;
    float lod = 0.0f;
};

struct State {
    std::mutex mu;
    Mode mode = Mode::kOff;
    bool read = false;
    Live live;
    VkBuffer extra = VK_NULL_HANDLE, counts = VK_NULL_HANDLE, dummy = VK_NULL_HANDLE;
    VmaAllocation extra_memory = nullptr, counts_memory = nullptr, dummy_memory = nullptr;
    uint8_t* extra_at = nullptr;
    uint32_t* counts_at = nullptr;
    bool buffers_tried = false, buffers_ok = false, on_told = false, grid_told = false;
    std::string missing_told;
    uint64_t counted = 0;           // (the frame whose counters are not read yet)
    uint64_t sums[kCountWords]{};   // (since the last status line)
    uint64_t counted_frames = 0, used_frames = 0, frames_since = 0;
    bool in_use = false;            // (the last frame's pass was the hit one)
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

int env_int(const char* name, int otherwise, int lo, int hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? atoi(e) : otherwise, lo, hi);
}

void read_env(State& S) {
    if (S.read) return;
    S.read = true;
    const char* e = getenv("RX_VK_RT_GI_HIT");
    if (e && *e) S.mode = !strcmp(e, "lite") ? Mode::kLite : atoi(e) == 2 ? Mode::kNoGuess : atoi(e) != 0 ? Mode::kOn : Mode::kOff;
    S.live.hit = S.mode == Mode::kNoGuess ? 2 : 1;
    S.live.lights = env_int("RX_VK_RT_GI_HITLIGHTS", 1, 0, 1);
    S.live.rays = env_int("RX_VK_RT_GI_HITRAYS", 1, 0, 4);
    S.live.ops = env_int("RX_VK_RT_GI_HITOPS", 128, 0, 128);
    S.live.lod = static_cast<float>(env_int("RX_VK_RT_GI_HITLOD", 0, -8, 8));
}

bool make_buffers(State& S) {
    if (S.buffers_tried) return S.buffers_ok;
    S.buffers_tried = true;
    void* at = nullptr;
    if (!create_buffer(kExtraSlots * kExtraStride, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, S.extra, S.extra_memory, &at) || !at) return false;
    S.extra_at = static_cast<uint8_t*>(at);
    std::memset(S.extra_at, 0, kExtraSlots * kExtraStride);
    if (!create_buffer(kCountWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, S.counts, S.counts_memory, &at) || !at) return false;
    S.counts_at = static_cast<uint32_t*>(at);
    std::memset(S.counts_at, 0, kCountWords * 4);
    if (!create_buffer(kDummyBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, S.dummy, S.dummy_memory, &at) || !at) return false;
    std::memset(at, 0, kDummyBytes);
    return S.buffers_ok = true;
}

}   // namespace

bool wanted() {
    State& S = st();
    std::lock_guard lk(S.mu);
    read_env(S);
    return S.mode != Mode::kOff;
}
bool lite() {
    State& S = st();
    std::lock_guard lk(S.mu);
    read_env(S);
    return S.mode == Mode::kLite;
}

const uint32_t* shader(bool alpha, bool exact, bool full, bool fetch, size_t* words) {
    const auto pick = [&](const uint32_t* code, size_t bytes) {
        *words = bytes / 4;
        return code;
    };
    if (exact) {
        if (fetch && lite()) return pick(RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_LITE_COMP_SPV, sizeof RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_LITE_COMP_SPV);
        return fetch ? pick(RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_COMP_SPV, sizeof RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_COMP_SPV)
                     : pick(RT_GI_TRACE_HIT_ALPHA_EXACT_COMP_SPV, sizeof RT_GI_TRACE_HIT_ALPHA_EXACT_COMP_SPV);
    }
    if (alpha)
        return fetch ? pick(RT_GI_TRACE_HIT_ALPHA_FETCH_COMP_SPV, sizeof RT_GI_TRACE_HIT_ALPHA_FETCH_COMP_SPV) : pick(RT_GI_TRACE_HIT_ALPHA_COMP_SPV, sizeof RT_GI_TRACE_HIT_ALPHA_COMP_SPV);
    return full ? pick(RT_GI_TRACE_HIT_FULL_COMP_SPV, sizeof RT_GI_TRACE_HIT_FULL_COMP_SPV) : pick(RT_GI_TRACE_HIT_RQ_COMP_SPV, sizeof RT_GI_TRACE_HIT_RQ_COMP_SPV);
}

const VkDescriptorType* binding_types() {
    static const VkDescriptorType t[Frame::kBindings] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                                         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    return t;
}

bool prepare(VkCommandBuffer cmd, uint64_t now, Frame& out) {
    State& S = st();
    std::lock_guard lk(S.mu);
    read_env(S);
    S.in_use = false;
    if (S.mode == Mode::kOff) return false;
    // (EVERY object the pass binds must exist: a null buffer in a push descriptor write took the driver's own pointer to 0x18 on AMD in the reflection buffer's pass. A missing lights' list or grid is
    // the zeroed buffer of ours with an explicit range, and the block says "no lights". Anything else missing: the plain pass this frame, said once)
    const char* missing = nullptr;
    VkBuffer records = VK_NULL_HANDLE, resids = VK_NULL_HANDLE;
    if (!hrec::wanted()) missing = "the instances' records are made only with RX_VK_RT_HIT=1";
    else if (!bindless::ready()) missing = bindless::missing();
    else if (!bindless::usable()) missing = "the bindless table is not ready yet";
    else if (!bindless::set()) missing = "the bindless table's descriptor set";
    else if (!bindless::layout()) missing = "the bindless table's set layout";
    else if (!(records = hrec::table())) missing = "the records' buffer (no frame has made it yet)";
    else if (!(resids = hrec::resids())) missing = "the residuals' buffer (no frame has made it yet)";
    else if (!make_buffers(S)) missing = "the pass's own buffers";
    if (missing) {
        if (S.missing_told != missing) {
            S.missing_told = missing;
            logf("vk: rt gi hit: the hit's colour from the game's textures and the grid's lights are not in the bounce light's rays: %s is missing; hits are lit from the instances' mean albedo (said again when what is missing changes)", missing);
        }
        return false;
    }
    S.missing_told.clear();
    const Lights list = lights(cmd);   // (the frame's lamps and the grid, uploaded into cmd when they changed; it ends with a barrier)
    if (!S.on_told) {
        S.on_told = true;
        logf("vk: rt gi hit: the bounce light's rays that end on what neither the picture nor the camera's memory shows take the hit's colour from the game's textures (%s, at most %d ops, level bias %.1f; "
             "the table's %u slots) and the light grid's lights at the hit (%s: %d shadow ray%s a hit, the heaviest first)",
             S.mode == Mode::kLite ? "lite: no recipe" : S.live.hit == 2 ? "no one-texture guess" : "the recipe, the texture, the card, the ground", S.live.ops, static_cast<double>(S.live.lod), bindless::capacity(),
             S.live.lights ? (list.grid ? "on" : "on, no grid yet") : "off", S.live.rays, S.live.rays == 1 ? "" : "s");
    }
    if (!S.grid_told && S.live.lights && list.buffer && list.grid) {   // (the first line said "no grid yet" where the grid was not there: said again when it is)
        S.grid_told = true;
        logf("vk: rt gi hit: the light grid is there now: its lights are at the hits (%d shadow ray%s a hit)", S.live.rays, S.live.rays == 1 ? "" : "s");
    }
    const bool counting = now % kCountEvery == 0 && !S.counted;
    const LampRules rules = lamp_rules();
    struct {
        float hit[4], lights[4], bias[4], stop[4];
        uint32_t misc[4];
    } hx{};
    hx.hit[0] = static_cast<float>(S.live.hit), hx.hit[1] = static_cast<float>(S.live.ops), hx.hit[2] = S.live.lod, hx.hit[3] = static_cast<float>(bindless::capacity());
    hx.lights[0] = S.live.lights && list.buffer && list.grid ? 1.0f : 0.0f, hx.lights[1] = static_cast<float>(S.live.rays), hx.lights[2] = rt_di::kInjectScale, hx.lights[3] = counting ? 1.0f : 0.0f;
    std::memcpy(hx.bias, rules.bias, sizeof hx.bias), std::memcpy(hx.stop, rules.stop, sizeof rules.stop);
    hx.misc[0] = rules.mask;
    const uint32_t slot = static_cast<uint32_t>(now % kExtraSlots);
    std::memcpy(S.extra_at + static_cast<size_t>(slot) * kExtraStride, &hx, sizeof hx);
    flush_mapped(S.extra_memory, kExtraSlots * kExtraStride);
    if (counting) {
        vkCmdFillBuffer(cmd, S.counts, 0, kCountWords * 4, 0);
        S.counted = now;
    }
    out.records = records, out.resids = resids, out.extra = S.extra, out.extra_offset = static_cast<VkDeviceSize>(slot) * kExtraStride;
    out.lights = list.buffer ? list.buffer : S.dummy, out.lights_range = list.buffer ? VK_WHOLE_SIZE : kDummyBytes;   // (never null)
    out.grid = list.grid ? list.grid : S.dummy, out.grid_range = list.grid ? VK_WHOLE_SIZE : kDummyBytes;
    out.counts = S.counts;
    S.in_use = true;
    S.used_frames++;
    return true;
}

void after(uint64_t now) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.mode == Mode::kOff) return;
    if (S.counted && now >= S.counted + kCountRead && S.counts_at) {   // (the GPU finished that frame long ago: the replay keeps within a few frames)
        invalidate_mapped(S.counts_memory, kCountWords * 4);
        for (uint32_t i = 0; i < kCountWords; i++) S.sums[i] += S.counts_at[i];
        S.counted = 0, S.counted_frames++;
    }
    if (!S.in_use) return;
    if (++S.frames_since < 600) return;
    S.frames_since = 0;
    if (!S.counted_frames) return;
    const double f = static_cast<double>(S.counted_frames);
    static const char* const names[8] = {"no record", "an exact recipe", "an approximate recipe", "the one texture", "a mesh card", "the ground", "a record that could not be used", "the colour off"};
    char by[400];
    int n = 0;
    by[0] = 0;
    for (int i = 0; i < 8 && n < 360; i++)
        if (S.sums[1 + i]) n += snprintf(by + n, sizeof by - n, "%s%.1f %s", n ? ", " : "", static_cast<double>(S.sums[1 + i]) / f, names[i]);
    logf("vk: rt gi hit: over %llu counted frames of the last 600, a frame had %.1f hits that neither the picture nor the memory showed, shaded here (%s); %.1f with a light of the grid near, %.1f shadow rays",
         static_cast<unsigned long long>(S.counted_frames), static_cast<double>(S.sums[0]) / f, n ? by : "none", static_cast<double>(S.sums[9]) / f, static_cast<double>(S.sums[10]) / f);
    std::memset(S.sums, 0, sizeof S.sums);
    S.counted_frames = 0;
}

bool ctl_word(const char* w) {
    State& S = st();
    std::lock_guard lk(S.mu);
    read_env(S);
    const auto changed = [&] {
        logf("vk: rt gi hit: switches now: colour %d, lights %d (%d shadow ray%s), at most %d ops, level bias %.1f", S.live.hit, S.live.lights, S.live.rays, S.live.rays == 1 ? "" : "s", S.live.ops,
             static_cast<double>(S.live.lod));
        return true;
    };
    if (!strncmp(w, "hit=", 4)) return S.live.hit = std::clamp(atoi(w + 4), 0, 2), changed();
    if (!strncmp(w, "hitlights=", 10)) return S.live.lights = atoi(w + 10) != 0, changed();
    if (!strncmp(w, "hitrays=", 8)) return S.live.rays = std::clamp(atoi(w + 8), 0, 4), changed();
    if (!strncmp(w, "hitops=", 7)) return S.live.ops = std::clamp(atoi(w + 7), 0, 128), changed();
    if (!strncmp(w, "hitlod=", 7)) return S.live.lod = std::clamp(static_cast<float>(atof(w + 7)), -8.0f, 8.0f), changed();
    return false;
}

}   // namespace mkwvk::rt::gihit
