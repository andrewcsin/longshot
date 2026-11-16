// The sun probes (vk_rt_scene_who.h). The pass is shaders/rt_scene_who.comp; this is its pipeline, its eight-probe buffer, and the telling of the answers.
#include "vk_rt_scene_who.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "vk_gprof.h"
#include "vk_internal.h"
#include "vk_rt_scene_big.h"
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_scene_who_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::who {
namespace {

constexpr uint32_t kEvery = 120, kWords = 16, kGiveUp = 90;   // (frames between probes; words a probe; presents to wait for an answer)

struct State {
    std::mutex mu;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkSampler point = VK_NULL_HANDLE;
    bool tried = false;
    VkBuffer out = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    void* map = nullptr;
    uint32_t calls = 0, stamp = 0;          // (rays dispatches seen; the stamp of the probes asked, never 0)
    uint32_t pending = 0, waited = 0;       // (the stamp whose answer is awaited; presents waited)
    float pts[8][2]{};
    int count = 0;
};
State& st() {
    static State s;
    return s;
}

bool make(State& S) {
    if (S.pipeline) return true;
    if (S.tried) return false;
    S.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return false;
    const VkDescriptorType types[4] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    VkDescriptorSetLayoutBinding b[4];
    for (uint32_t i = 0; i < 4; i++) b[i] = {i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 4, li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &S.set) != VK_SUCCESS) return logf("vk: rt scene who: the set layout was not made"), false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 72};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &S.set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.layout) != VK_SUCCESS) return logf("vk: rt scene who: the layout was not made"), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_WHO_COMP_SPV, mi.pCode = RT_SCENE_WHO_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt scene who: the module was not made"), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.pipeline) != VK_SUCCESS) S.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev.device, &si, nullptr, &S.point) != VK_SUCCESS) S.point = VK_NULL_HANDLE;
    if (!create_buffer_cached(8 * kWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, S.out, S.memory, &S.map)) S.out = VK_NULL_HANDLE;
    if (S.map) std::memset(S.map, 0, 8 * kWords * 4);
    if (!S.pipeline || !S.point || !S.out || !S.map) return logf("vk: rt scene who: the pipeline or its buffer was not made"), S.pipeline = VK_NULL_HANDLE, false;
    logf("vk: rt scene who: the sun probes are made (every %u frames, the mask part's sun ray from the surface at each point, every candidate taken as solid)", kEvery);
    return true;
}

float word_float(const uint32_t* w, uint32_t i) {
    float f;
    std::memcpy(&f, &w[i], 4);
    return f;
}

/// One probe's answer as a line
void tell(const State& S, int i, const uint32_t* w) {
    const uint32_t status = w[1];
    char head[200];
    std::snprintf(head, sizeof head, "vk: rt scene who: point %.2f,%.2f", static_cast<double>(S.pts[i][0]), static_cast<double>(S.pts[i][1]));
    if (status == 1) return logf("%s: the sky", head);
    char at[160];
    std::snprintf(at, sizeof at, "at %.1f %.1f %.1f (view depth %.1f m)", static_cast<double>(word_float(w, 9)), static_cast<double>(word_float(w, 10)), static_cast<double>(word_float(w, 11)),
                  static_cast<double>(word_float(w, 12)));
    if (status == 2) return logf("%s %s: the sun's direction is not known", head, at);
    if (status == 3) return logf("%s %s: lit", head, at);
    const bool solid = w[2] != 0, cards = w[6] != 0;
    const bool first_solid = solid && (!cards || word_float(w, 4) <= word_float(w, 8));
    const uint32_t inst = (first_solid ? w[2] : w[6]) - 1, tri = first_solid ? w[3] : w[7];
    const float t = word_float(w, first_solid ? 4 : 8);
    logf("vk: rt scene who: point %.2f,%.2f %s: shadowed after %.1f m by instance %u triangle %u (%s query%s): %s", static_cast<double>(S.pts[i][0]), static_cast<double>(S.pts[i][1]), at,
         static_cast<double>(t), inst, tri, first_solid ? "solid-world" : "cards, foliage and cascades", first_solid ? (w[5] ? ", front face" : ", back face") : "", big::describe_held(inst).c_str());
    if (solid && cards) {
        const uint32_t other = (first_solid ? w[6] : w[2]) - 1;
        logf("vk: rt scene who:   and the other query: after %.1f m by instance %u triangle %u: %s", static_cast<double>(word_float(w, first_solid ? 8 : 4)), other, first_solid ? w[7] : w[3],
             big::describe_held(other).c_str());
    }
}

}  // namespace

void run(VkCommandBuffer cmd, VkBuffer params, VkImageView depth, VkAccelerationStructureKHR tlas, uint32_t width, uint32_t height) {
    if (!big::wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.calls++ % kEvery != 0 || S.pending) return;
    float pts[8][2];
    const int n = big::who_points(pts);
    if (!n || !params || !depth || !tlas || !make(S)) return;
    S.count = n;
    std::memcpy(S.pts, pts, sizeof pts);
    S.stamp = S.stamp % 0xfffffff0u + 1;
    big::hold();   // (the numbers of this frame's top level, for the answer's lines)
    struct {
        float pt[16];
        uint32_t count, frame;
    } pc{};
    static_assert(sizeof pc == 72, "rt_scene_who.comp's push constants");
    for (int i = 0; i < n; i++) pc.pt[2 * i] = pts[i][0], pc.pt[2 * i + 1] = pts[i][1];
    pc.count = static_cast<uint32_t>(n), pc.frame = S.stamp;
    (void)width, (void)height;
    GprofSpan span(cmd, "rt scene who: the sun probes");
    VkDescriptorBufferInfo ub{params, 0, VK_WHOLE_SIZE}, ob{S.out, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo di{S.point, depth, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
    VkWriteDescriptorSet w[4]{};
    for (uint32_t i = 0; i < 4; i++) w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &ub;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &di;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[2].pNext = &as;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[3].pBufferInfo = &ob;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.pipeline);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 0, 4, w);
    vkCmdPushConstants(cmd, S.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cmd, 1, 1, 1);
    descriptors_disturbed();
    S.pending = S.stamp, S.waited = 0;
}

void present() {
    if (!big::wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.pending) return;
    invalidate_mapped(S.memory, 8 * kWords * 4);
    uint32_t w[8 * kWords];
    std::memcpy(w, S.map, sizeof w);
    bool done = true;
    for (int i = 0; i < S.count; i++) done &= w[i * kWords] == S.pending;
    if (!done) {
        if (++S.waited >= kGiveUp) logf("vk: rt scene who: the answer of the probes of frame %u did not come in %u presents", S.pending, kGiveUp), S.pending = 0;
        return;
    }
    S.pending = 0;
    for (int i = 0; i < S.count; i++) tell(S, i, w + i * kWords);
}

}  // namespace mkwvk::rt::who
