// A mesh-shader card draw's texture coordinates, kept for the hit shader (vk_rt_hitmesh.h).
#include "vk_rt_hitmesh.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "vk_rt_hitrec.h"
#include "vk_texture.h"

#include "shaders/rt_hit_cardsuv_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::hrec {
namespace {

constexpr uint64_t kDeadFrames = 8;      // (frames a buffer is kept after it was let go: the recordings that named it are done)
constexpr uint64_t kIdleFrames = 600;    // (a soup nobody made or asked for in this long is let go)
constexpr uint32_t kMinTris = 1024;      // (a soup is made at least this large: the draw's count grows by steps, as the scene's bottom levels')

/// rt_hit_cardsuv.comp's push constants
struct Push {
    uint64_t records, soup;
    uint32_t words, count, uv, header;
};
static_assert(sizeof(Push) == 32, "rt_hit_cardsuv.comp's push constants");

struct Soup {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    uint64_t address = 0, used = 0;
    uint32_t prims = 0, capacity = 0, handle = 0;   // (prims: the draw's triangles, capacity: the buffer's)
};
struct Dead {
    uint64_t frame;
    VkBuffer buffer;
    VmaAllocation memory;
};
struct Seen {
    CardKind kind = kUnseen;
    uint64_t program = 0, used = 0;
};
struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, Soup> soups;
    std::unordered_map<uint64_t, Seen> seen;   // (captured draws that have no soup, by the scene's key)
    std::vector<Dead> dead;
    uint64_t frame = 0;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool tried = false;
    uint64_t st_made = 0, st_buffers = 0, st_bytes = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

bool make_pipeline(State& S) {
    if (S.tried) return S.pipeline != VK_NULL_HANDLE;
    S.tried = true;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_HIT_CARDSUV_COMP_SPV, mi.pCode = RT_HIT_CARDSUV_COMP_SPV;
    VkShaderModule m{};
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.layout) != VK_SUCCESS || vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) {
        logf("vk: rt hit: the mesh cards' coordinates are not kept (no pipeline layout or module): their hits stay untextured");
        return false;
    }
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.pipeline) != VK_SUCCESS) S.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    logf("vk: rt hit: the mesh cards' coordinates (rt_hit_cardsuv.comp) %s", S.pipeline ? "ready" : "not made: their hits stay untextured");
    return S.pipeline != VK_NULL_HANDLE;
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &da);
}

void free_dead(State& S) {
    for (size_t i = 0; i < S.dead.size();) {
        if (S.frame - S.dead[i].frame <= kDeadFrames) {
            i++;
            continue;
        }
        destroy_buffer(S.dead[i].buffer, S.dead[i].memory);
        S.dead[i] = S.dead.back();
        S.dead.pop_back();
    }
}

}   // namespace

void card_capture(VkCommandBuffer cmd, uint64_t key, uint64_t records, uint32_t words, uint32_t uv, uint32_t prims, uint32_t handle, uint64_t frame, uint64_t program) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!uv || !handle) {   // (captured, and not cards with a texture: said, so that the record can tell which it is)
        if (S.seen.size() < 8192) S.seen[key] = {uv ? kShape : kSolid, program, frame};
        return;
    }
    if (!records || !words || !prims || prims > (1u << 24) || !make_pipeline(S)) return;
    Soup& c = S.soups[key];
    if (!c.buffer || c.capacity < prims) {   // (made, or too small: the draw's triangle count grew; the old one is let go when the frames that read it are done)
        const uint32_t capacity = std::max<uint32_t>(kMinTris, prims + prims / 4);
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        if (!create_device_buffer(static_cast<uint64_t>(capacity) * rt_hitrec::kCardWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, buffer,
                                  memory)) {
            logf("vk: rt hit: no room for a mesh draw's cards' coordinates (%u triangles)", capacity);
            if (!c.buffer) S.soups.erase(key);
            return;
        }
        if (c.buffer) S.dead.push_back({S.frame, c.buffer, c.memory});
        c.buffer = buffer, c.memory = memory, c.address = address_of(buffer), c.capacity = capacity;
        S.st_buffers++, S.st_bytes += static_cast<uint64_t>(capacity) * rt_hitrec::kCardWords * 4;
    }
    c.prims = prims, c.handle = handle, c.used = frame;
    // (the records as the triangles were written from them: the barrier the scene's triangles' dispatch has just had says they are there; ours is for the hit shader's reads)
    const Push p{records, c.address, words, prims, uv, 8};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.pipeline);
    vkCmdPushConstants(cmd, S.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vkCmdDispatch(cmd, (prims + 63) / 64, 1, 1);
    full_barrier(cmd, "barrier (rt hit: a mesh draw's cards' coordinates kept)");
    descriptors_disturbed();   // (the push constants are ours now: the next dispatch pushes all of its own again)
    S.st_made++;
}

CardKind card_kind(uint64_t key, uint64_t* program) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto it = S.seen.find(key);
    if (it == S.seen.end()) return kUnseen;
    if (program) *program = it->second.program;
    it->second.used = S.frame;
    return it->second.kind;
}

bool card_of(uint64_t key, Card* out) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto it = S.soups.find(key);
    if (it == S.soups.end() || !it->second.buffer || !it->second.prims) return false;
    it->second.used = S.frame;   // (placed: the draw is seen)
    *out = {it->second.address, it->second.prims, it->second.handle};
    return true;
}

void cards_begin(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    for (auto it = S.soups.begin(); it != S.soups.end();)
        if (frame - it->second.used > kIdleFrames) {
            S.dead.push_back({frame, it->second.buffer, it->second.memory});
            it = S.soups.erase(it);
        } else {
            ++it;
        }
    for (auto it = S.seen.begin(); it != S.seen.end();) it = frame - it->second.used > kIdleFrames ? S.seen.erase(it) : std::next(it);
    free_dead(S);
}

}   // namespace mkwvk::rt::hrec
