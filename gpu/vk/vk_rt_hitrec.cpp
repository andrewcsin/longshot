// Textured ray hits (vk_rt_hitrec.h): the per-instance records, their buffer, and the debug picture over them.
#include "vk_rt_hitrec.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "vk_rt_bindless.h"
#include "vk_rt_hit.h"
#include "vk_texture.h"

#include "shaders/rt_hit_debug_alpha_comp_spv.h"
#include "shaders/rt_hit_debug_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::hrec {
namespace {

int env_int(const char* name, int unset, int low, int high) {
    const char* e = getenv(name);
    return e && *e ? std::clamp(atoi(e), low, high) : unset;
}

constexpr uint32_t kRecordsMin = 1024;   // (64 bytes each: one vkCmdUpdateBuffer's worth)
constexpr uint64_t kDeadFrames = 8;      // (frames a buffer is kept after it was let go: the recordings that named it are done)
constexpr uint32_t kCounters = 16;

struct Dead {
    uint64_t frame;
    VkBuffer buffer;
    VmaAllocation memory;
};
struct Cached {
    uint64_t gpu = 0, size = 0, address = 0;
};

struct State {
    std::mutex mu;
    uint64_t frame = 0;
    std::vector<rt_hitrec::Rec> records;
    std::unordered_map<uint64_t, Cached> addresses;   // (this frame's: a range of guest memory as this recording binds it)
    VkBuffer table = VK_NULL_HANDLE;
    VmaAllocation table_memory = nullptr;
    uint32_t table_capacity = 0;
    std::vector<Dead> dead;
    bool prepared_asked = false;
    // the debug picture
    bool tried = false, ready = false, told_refused = false;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkBuffer counters = VK_NULL_HANDLE;
    VmaAllocation counters_memory = nullptr;
    uint32_t* counters_map = nullptr;
    uint32_t counters_last[kCounters]{};
    uint64_t debug_frames = 0;
    // the log: records made since the last line
    uint64_t st_frames = 0, st_records[3]{}, st_why[rt_hitrec::kWhys]{}, st_class[5]{};
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &da);
}

/// A range of guest memory as this recording binds it, by its device address (the answer kept for the frame); 0: in no buffer, or in one whose
/// address is not a multiple of 4 (rt_hitrec_math.h: the shader reads words)
uint64_t guest_address(State& S, uint64_t gpu, uint64_t size) {
    if (!gpu || !size) return 0;
    const uint64_t key = rt_hitrec::words_end(gpu, 1) * 0x9e3779b97f4a7c15ull ^ size;
    Cached& c = S.addresses[key];
    if (c.gpu == gpu && c.size == size && c.address) return c.address;
    c = {gpu, size, 0};
    const BufferRef r = gpu_buffer_bind(gpu, size, false);
    if (!r) return 0;
    const uint64_t base = address_of(r.buffer);
    if (!base || (base & 3)) return 0;
    return c.address = base + r.offset;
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

void set_record(State& S, uint32_t instance, const rt_hitrec::Rec& r) {
    if (S.records.size() <= instance) S.records.resize(static_cast<size_t>(instance) + 1, rt_hitrec::no_texture(rt_hitrec::kWhyNoRecord, 0));
    S.records[instance] = r;
    S.st_records[std::min(rt_hitrec::kind_of(r), 2u)]++;
    if (rt_hitrec::kind_of(r) != rt_hitrec::kKindTextured) S.st_why[rt_hitrec::why_of(r) % rt_hitrec::kWhys]++;
    S.st_class[std::min(rt_hitrec::class_of(r), 4u)]++;
}

}   // namespace

bool wanted() {
    static const bool on = env_int("RX_VK_RT_HIT", 0, 0, 1) != 0;
    return on;
}

int mode_of(const char* view) { return wanted() && !strcmp(view, "hitc") ? 12 : wanted() && !strcmp(view, "hitu") ? 13 : 0; }

Uv uv_of(const NvnState& s) {
    Uv u;
    if (s.nvattr <= 8) return u;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[8]);
    const uint32_t stream = a.stream & 15;
    if (!rt_hitrec::uv_format_ok(a.fmt) || !s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor ||
        s.vbuf[stream].size < static_cast<uint64_t>(a.offset) + rt_hitrec::uv_bytes(a.fmt))
        return u;
    u.buffer = s.vbuf[stream].address, u.size = s.vbuf[stream].size, u.stride = s.vstream[stream].stride, u.offset = a.offset, u.format = a.fmt;
    return u;
}

void begin(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    S.records.clear(), S.addresses.clear();
    free_dead(S);
    if (bindless::ready()) bindless::frame(frame);
}

void place(uint32_t instance, const Draw& d) {
    State& S = st();
    std::lock_guard lk(S.mu);
    rt_hitrec::Inputs in;
    in.cls = d.cls;
    in.has_uv = d.uv.format != 0 && d.count > 0 && (d.itype == 1 || d.itype == 2);
    if (in.has_uv) {
        in.index_unit = 1u << d.itype, in.count = static_cast<uint32_t>(d.count), in.base_vertex = static_cast<uint32_t>(std::max(d.base_vertex, 0));
        in.index_address = guest_address(S, d.ibuf, static_cast<uint64_t>(d.count) * in.index_unit);
        in.vertex_address = guest_address(S, d.uv.buffer, d.uv.size);
        in.vertex_bytes = d.uv.size, in.stride = d.uv.stride, in.offset = d.uv.offset, in.format = d.uv.format;
        if (d.colour.tex && d.colour.view) {
            in.has_colour = true;
            if (bindless::ready()) in.slot = bindless::slot_for(d.colour.tex, d.colour.view, d.colour.has_view, S.frame);
        }
        if (d.m) std::memcpy(in.m, d.m, sizeof in.m);
    }
    set_record(S, instance, rt_hitrec::make(in));
}

void mesh(uint32_t instance) {
    State& S = st();
    std::lock_guard lk(S.mu);
    set_record(S, instance, rt_hitrec::no_texture(rt_hitrec::kWhyMesh, rt_hitrec::kMesh));
}

void flush(VkCommandBuffer cmd, uint32_t instances) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (bindless::ready()) bindless::prepare(cmd);
    if (!instances) return;
    if (instances > S.table_capacity) {   // (grown: the old one is let go when the frames that read it are done)
        const uint32_t capacity = std::max<uint32_t>(kRecordsMin, instances + instances / 2);
        VkBuffer table = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        if (!create_device_buffer(static_cast<uint64_t>(capacity) * sizeof(rt_hitrec::Rec), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  table, memory)) {
            logf("vk: rt hit: the instances' records were not made for %u instances", instances);
            return;
        }
        if (S.table) S.dead.push_back({S.frame, S.table, S.table_memory});
        S.table = table, S.table_memory = memory, S.table_capacity = capacity;
    }
    S.records.resize(instances, rt_hitrec::no_texture(rt_hitrec::kWhyNoRecord, 0));
    full_barrier(cmd, "barrier (rt hit: before the instances' records)");   // (the rays of the frames before have read them)
    for (uint32_t at = 0; at < instances; at += kRecordsMin) {   // (65536 bytes an update at most)
        const uint32_t n = std::min<uint32_t>(kRecordsMin, instances - at);
        vkCmdUpdateBuffer(cmd, S.table, static_cast<uint64_t>(at) * sizeof(rt_hitrec::Rec), static_cast<uint64_t>(n) * sizeof(rt_hitrec::Rec), &S.records[at]);
    }
    if (++S.st_frames % 600 == 0) {
        const bindless::Stats b = bindless::stats();
        logf("vk: rt hit: in the last 600 frames %llu instance records (%llu textured, %llu with the coordinate alone, %llu with none: terrain %llu, mesh %llu, "
             "no coordinate %llu, no colour %llu, texture not borrowable %llu, address %llu, none made %llu), static %llu, characters %llu; bindless table: %u of %u "
             "slots, %llu given, %llu let go, %llu textures looked at (%llu refused, %llu while full)",
             static_cast<unsigned long long>(S.st_records[0] + S.st_records[1] + S.st_records[2]), static_cast<unsigned long long>(S.st_records[1]),
             static_cast<unsigned long long>(S.st_records[2]), static_cast<unsigned long long>(S.st_records[0]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyTerrain]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyMesh]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoUv]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoColour]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoSlot]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyAddress]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoRecord]), static_cast<unsigned long long>(S.st_class[rt_hitrec::kStatic]),
             static_cast<unsigned long long>(S.st_class[rt_hitrec::kSkinned]), b.used, bindless::capacity(), static_cast<unsigned long long>(b.given),
             static_cast<unsigned long long>(b.expired), static_cast<unsigned long long>(b.resolved), static_cast<unsigned long long>(b.refused),
             static_cast<unsigned long long>(b.full));
        std::memset(S.st_records, 0, sizeof S.st_records), std::memset(S.st_why, 0, sizeof S.st_why), std::memset(S.st_class, 0, sizeof S.st_class);
    }
}

namespace {

/// The debug picture's pipeline, counters (S.mu held). False: not made (said once)
bool make_debug(State& S) {
    if (S.tried) return S.ready;
    S.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR || !bindless::ready()) {
        logf("vk: rt hit: no textured hit picture (%s)", !dev.push_descriptor ? "no push descriptors" : bindless::missing());
        return false;
    }
    const bool alpha = scene_alpha();
    VkDescriptorSetLayoutBinding b[7] = {{0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},   // (5 and 6: rt::hit's table and bits,
                                         {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};  // with scene_alpha() only)
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = alpha ? 7 : 5, li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &S.set) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout sets[2] = {S.set, bindless::layout()};
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 2, pi.pSetLayouts = sets, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = alpha ? sizeof RT_HIT_DEBUG_ALPHA_COMP_SPV : sizeof RT_HIT_DEBUG_COMP_SPV;
    mi.pCode = alpha ? RT_HIT_DEBUG_ALPHA_COMP_SPV : RT_HIT_DEBUG_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    const uint32_t slots = bindless::capacity();   // (the shader's kSlots: it refuses a slot at or past it)
    const VkSpecializationMapEntry entry{0, 0, sizeof slots};
    const VkSpecializationInfo spec{1, &entry, sizeof slots, &slots};
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", &spec};
    ci.layout = S.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.pipeline) != VK_SUCCESS) S.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    void* map = nullptr;
    if (create_buffer(kCounters * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, S.counters, S.counters_memory, &map) && map) {
        S.counters_map = static_cast<uint32_t*>(map);
        std::memset(map, 0, kCounters * 4);
        flush_mapped(S.counters_memory, kCounters * 4);
    }
    S.ready = S.pipeline && S.counters_map;
    logf("vk: rt hit: the textured hit picture (RX_VK_RT_DEBUG=hitc | hitu, texture level 0, %u slots, %s) %s", slots, alpha ? "cut-outs tested in the loop" : "whole triangles",
         S.ready ? "ready" : "not made");
    return S.ready;
}

void log_counters(State& S) {
    invalidate_mapped(S.counters_memory, kCounters * 4);
    uint32_t now[kCounters], d[kCounters];
    std::memcpy(now, S.counters_map, sizeof now);
    for (uint32_t i = 0; i < kCounters; i++) d[i] = now[i] - S.counters_last[i];
    std::memcpy(S.counters_last, now, sizeof now);
    const double hits = static_cast<double>(d[3]) + d[4] + d[5] + d[6] + d[7] + d[8] + d[9] + d[10] + d[11];
    if (!d[0] || hits <= 0) return;
    const auto pct = [&](uint32_t n) { return 100.0 * n / hits; };
    logf("vk: rt hit: primary rays, %.1f M pixels of 120 frames: %.1f M hit, of which %.2f%% with a texture (static %.2f%%, characters %.2f%%) and %.2f%% without "
         "(terrain %.2f%%, mesh cards %.2f%%, no coordinate %.2f%%, no colour texture %.2f%%, texture not borrowable %.2f%%, stream unreadable %.2f%%, coordinate out of "
         "range %.2f%%, no record %.2f%%); %.2f%% of all pixels missed where the game drew, %.2f%% sky",
         d[0] / 1e6, hits / 1e6, pct(d[3]), pct(d[12]), pct(d[13]), 100.0 - pct(d[3]), pct(d[5]), pct(d[6]), pct(d[7]), pct(d[8]), pct(d[9]), pct(d[10]), pct(d[11]),
         pct(d[4]), 100.0 * d[2] / d[0], 100.0 * d[1] / d[0]);
}

}   // namespace

void debug(VkCommandBuffer cmd, VkAccelerationStructureKHR tlas, VkSampler point, VkImageView depth, VkImageView color, const void* pc, uint32_t width,
           uint32_t height) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!make_debug(S) || !bindless::usable() || !S.table || !tlas || !point || !depth || !color) return;
    const bool alpha = scene_alpha();
    const VkDescriptorImageInfo di{point, depth, VK_IMAGE_LAYOUT_GENERAL}, ci{VK_NULL_HANDLE, color, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo bi[4] = {{S.counters, 0, kCounters * 4}, {S.table, 0, VK_WHOLE_SIZE}, {hit::table(), 0, VK_WHOLE_SIZE}, {hit::bits(), 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    wa.accelerationStructureCount = 1, wa.pAccelerationStructures = &tlas;
    VkWriteDescriptorSet w[7]{};
    for (uint32_t i = 0; i < 7; i++) w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[0].pNext = &wa;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &di;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[2].pImageInfo = &ci;
    for (uint32_t i = 3; i < 7; i++) w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[i].pBufferInfo = &bi[i - 3];
    VkDescriptorSet set = bindless::set();
    full_barrier(cmd, "barrier (rt hit: before the textured hit picture)");   // (the scene's colour and depth, the records, drawn before)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.pipeline);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 0, alpha ? 7 : 5, w);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 1, 1, &set, 0, nullptr);
    descriptors_disturbed();   // (the next dispatch pushes and binds all of its own again)
    vkCmdPushConstants(cmd, S.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    full_barrier(cmd, "barrier (rt hit: the textured hit picture drawn)");
    if (++S.debug_frames % 120 == 0) log_counters(S);
}

}   // namespace mkwvk::rt::hrec
