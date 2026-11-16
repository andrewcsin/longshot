// A terrain patch open where the game's map says hole: see vk_rt_holes.h and rt_terrain_holes_math.h.
#include "vk_rt_holes.h"

#include <algorithm>
#include <cstdio>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "rt_terrain_holes_math.h"
#include "vk_rt_alphax.h"
#include "vk_texture.h"

#include "shaders/rt_terrain_holes_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::holes {
namespace {

/// shaders/rt_terrain_holes.comp's push constants
struct Push {
    uint64_t vertices, indices, data;
    float pad[2];   // (the shader's vec4 starts at a multiple of 16)
    float m[6];
    float threshold;
    uint32_t count, vertex_count, level;
};
static_assert(sizeof(Push) == 72 && offsetof(Push, m) == 32 && offsetof(Push, threshold) == 56 && offsetof(Push, level) == 68, "rt_terrain_holes.comp's push constants");

struct Job {
    Push push;
    VkImageView view;
};
struct Patch {
    hit::Region region;
    Map map;
    uint32_t prims = 0;
    uint64_t used = 0;
};
struct State {
    std::mutex mu;
    bool tried = false, ready = false;
    uint32_t level = 4;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, Patch> patches;
    std::vector<Job> jobs;
    uint64_t frame = 0;
    // the status line: patches noted since the last (per 600 frames' worth of calls)
    uint64_t st_calls = 0, st_baked = 0, st_kept = 0, st_tris = 0, st_off = 0, st_none = 0;
    uint64_t st_why[5]{};   // (left solid: no texture, no room in the arena, the pipeline, a map that is not a texture the table can read, off)
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}
constexpr const char* kWhy[5] = {"its map texture is not there yet", "no room for its bits in the arena", "the bake's pipeline was not made", "its triangle list is empty", "the switch is off"};

int env_int(const char* name, int unset, int low, int high) {
    const char* e = getenv(name);
    return e && *e ? std::clamp(atoi(e), low, high) : unset;
}

bool make_once(State& S) {
    if (S.tried) return S.ready;
    S.tried = true;
    S.level = static_cast<uint32_t>(env_int("RX_VK_RT_TERRAIN_HOLES_LEVEL", 4, 3, 5));
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return logf("vk: rt terrain holes: no push descriptors: the patches stay whole"), false;
    const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 1, li.pBindings = &b;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &S.set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};   // (the nearest texel, the edge's beyond the map: the game's gather picks a texel, never a blend)
    si.magFilter = si.minFilter = VK_FILTER_NEAREST, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, si.maxLod = 0.0f;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_TERRAIN_HOLES_COMP_SPV, mi.pCode = RT_TERRAIN_HOLES_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &S.set) != VK_SUCCESS || vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.layout) != VK_SUCCESS ||
        vkCreateSampler(dev.device, &si, nullptr, &S.sampler) != VK_SUCCESS || vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS)
        return logf("vk: rt terrain holes: the bake's layout, sampler or module was not made: the patches stay whole"), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.pipeline) != VK_SUCCESS) S.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    logf("vk: rt terrain holes: %s (RX_VK_RT_TERRAIN_HOLES): a patch's holes baked at level %u (%u words a triangle) from its map, the nearest texel, a micro-triangle solid where any of four of its places is",
         S.pipeline ? "on" : "the bake's pipeline was not made", S.level, (1u << (2 * S.level)) / 32);
    return S.ready = S.pipeline != VK_NULL_HANDLE;
}

void tell(State& S) {
    if (++S.st_calls % 2400 != 0) return;   // (patches noted: a few tens a frame; about every 600 frames' worth)
    char why[400] = "";
    int n = 0;
    for (size_t i = 0; i < 5; i++)
        if (S.st_why[i]) n += snprintf(why + n, sizeof why - n, "%s%llu %s", n ? ", " : "", static_cast<unsigned long long>(S.st_why[i]), kWhy[i]);
    logf("vk: rt terrain holes: %llu patches noted since the last line: %llu with no hole map in their note, %llu baked this time (%llu triangles), %llu kept as they were, left solid: %s",
         static_cast<unsigned long long>(S.st_baked + S.st_kept + S.st_none + S.st_off), static_cast<unsigned long long>(S.st_none), static_cast<unsigned long long>(S.st_baked),
         static_cast<unsigned long long>(S.st_tris), static_cast<unsigned long long>(S.st_kept), n ? why : "none");
    S.st_baked = S.st_kept = S.st_tris = S.st_off = S.st_none = 0;
    std::memset(S.st_why, 0, sizeof S.st_why);
}

}   // namespace

bool wanted() {
    static const bool on = hit::wanted() && (env_int("RX_VK_RT_TERRAIN_HOLES", 1, 0, 1) != 0 || getenv("RX_VK_RT_ALPHA_CTL"));
    return on;
}

bool placed_now() { return alphax::holes_on(); }

hit::Region patch(uint64_t key, const Map& map, uint32_t prims, uint32_t vertex_count, uint64_t vertices, uint64_t indices, uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    tell(S);
    if (!make_once(S)) return S.st_why[2]++, hit::Region{};
    if (!prims) return S.st_why[3]++, hit::Region{};
    nvn_tex nt;
    nvn_view nv;
    bool has_view = false;
    VkImageView view = VK_NULL_HANDLE;
    if (texture_of(static_cast<int>(map.handle & 0xFFFFF), &nt, &nv, &has_view))
        if (Texture* t = texture_get(&nt, true)) view = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
    if (!view) return S.st_why[0]++, hit::Region{};
    uint64_t data = 0;
    const hit::Region r = hit::region_for(key ^ 0x401e5ull, prims, S.level, frame, &data);   // (salted: not a mesh draw's key)
    if (!r) return S.st_why[1]++, hit::Region{};
    Job j{};
    j.push.vertices = vertices, j.push.indices = indices, j.push.data = data;
    std::memcpy(j.push.m, map.m, sizeof j.push.m);
    j.push.threshold = rt_terrain_holes::kThreshold, j.push.count = prims, j.push.vertex_count = vertex_count, j.push.level = r.level;
    j.view = view;
    S.jobs.push_back(j);
    Patch& p = S.patches[key];
    p.region = r, p.region.key = key ^ 0x401e5ull, p.map = map, p.prims = prims, p.used = frame;
    S.st_baked++, S.st_tris += prims;
    alphax::note_holes(p.region.key, map.m, rt_terrain_holes::kThreshold, map.handle, prims);
    if (!placed_now()) return S.st_off++, S.st_why[4]++, hit::Region{};
    return p.region;
}

hit::Region keep(uint64_t key, uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    tell(S);
    const auto it = S.patches.find(key);
    if (it == S.patches.end() || !it->second.region) return {};
    Patch& p = it->second;
    p.used = frame;
    uint64_t data = 0;
    const hit::Region r = hit::region_for(key ^ 0x401e5ull, p.region.prims, p.region.level, frame, &data);   // (asked again: it is in use)
    if (!r || r.offset != p.region.offset) return p.region = {}, hit::Region{};   // (its range was let go and given again: no bits now, solid until it is built again)
    S.st_kept++;
    alphax::note_holes(p.region.key, p.map.m, rt_terrain_holes::kThreshold, p.map.handle, p.prims);
    if (!placed_now()) return hit::Region{};
    return p.region;
}

void bake(VkCommandBuffer cmd) {
    State& S = st();
    std::lock_guard lk(S.mu);
    for (auto it = S.patches.begin(); S.frame % 128 == 0 && it != S.patches.end();) it = S.frame - it->second.used > 600 ? S.patches.erase(it) : std::next(it);
    if (S.jobs.empty()) return;
    full_barrier(cmd, "barrier (rt terrain holes: before the patches' holes are baked)");   // (the patches' vertices written; the rays of the frames before have read the bits)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.pipeline);
    for (const Job& j : S.jobs) {
        const VkDescriptorImageInfo ii{S.sampler, j.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 0, 1, &w);
        vkCmdPushConstants(cmd, S.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j.push, &j.push);
        vkCmdDispatch(cmd, (j.push.count + 63) / 64, 1, 1);
    }
    full_barrier(cmd, "barrier (rt terrain holes: the patches' holes baked)");
    descriptors_disturbed();   // (the push constants are ours now: the next dispatch pushes all of its own again)
    S.jobs.clear();
}

void note_none() {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.st_none++;
}

}   // namespace mkwvk::rt::holes
