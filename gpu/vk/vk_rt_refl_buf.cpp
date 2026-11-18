// The reflection buffer (vk_rt_refl_buf.h, rt_refl_buf_policy.h, shaders/rt_refl_buf_lookup.frag, rt_refl_buf_count.comp, docs/ray-tracing.md, Reflection buffer): RX_VK_RT_REFL_WAY=buffer.
// Ours, not #727's: vk_rt_refl.cpp calls into this at four marked lines.
//
// WHY. #727's reflections are a ray query in every lit fragment (rt_refl_lookup.frag): every shaded fragment, overdraw included, in about 800 pipelines. Here the lit programs' lookup is small:
// it stores a REQUEST (the ray's origin and vector, the roughness, flags: rt_refl_buf_policy.h) into storage images beside the colour, and one compute pass traces the requests.
//
// THE FRAME.
//   at the first lit draw into the scene's colour (after #727's prepare(): the frame's block, the top level and the kept picture are there):
//     [the counters, on the frame after a sampled one: rt_refl_buf_count.comp over the requests and outcomes of the frame before]
//     [the trace pass over the requests of the frame before: stage 2]
//     the request images cleared (and, on a sampled frame, the outcome image), the frame's blocks written
//   every lit draw of a patched program: the request is stored where the lookup is (a draw into the scene, blended or not: the water is blended and wants its request kept; any other
//     draw binds the "off" set and the lookup returns before the store, as #727's does)
// The stores need early fragment tests (the linker gives them): a fragment that does not pass the depth test does not store.
//
// SWITCHES (read once): RX_VK_RT_REFL_WAY=inline|buffer (inline: not this file), RX_VK_RT_REFL_SIZE=full|half (stage 2), RX_VK_RT_REFL_BUF_VECTOR=<degrees> (stage 2).
// STATUS LINE: `vk: rt refl buffer: ...`, a few frames after each sampled frame (the first, then every 600).
#include "vk_rt_refl_buf.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "rt_di_policy.h"   // (kInjectScale: the light grid's lights in the picture's units)
#include "rt_refl_buf_policy.h"
#include "rt_refl_spirv.h"
#include "vk_gprof.h"   // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "vk_rt_bindless.h"   // (the game's textures a hit's colour is made of)
#include "vk_rt_cost.h"   // (ours: the finer timers of the draws' hook)
#include "vk_rt_path.h"      // (ours: the path-traced mode's skip of the draws it lights)
#include "vk_rt_hitrec.h"     // (the records and the residuals: RX_VK_RT_HIT=1)
#include "vk_rt_show.h"       // (LampRules: the shadow rays of the lights at a hit are the Lamps picture's)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_refl_buf_count_comp_spv.h"
#include "shaders/rt_refl_buf_view_comp_spv.h"
#include "shaders/rt_refl_buf_weight_comp_spv.h"
#include "shaders/rt_refl_buf_lookup_frag_spv.h"
#include "shaders/rt_refl_buf_trace_alpha_comp_spv.h"
#include "shaders/rt_refl_buf_trace_alpha_fetch_comp_spv.h"
#include "shaders/rt_refl_buf_trace_comp_spv.h"
#include "shaders/rt_refl_buf_trace_full_comp_spv.h"
#include "shaders/rt_refl_buf_trace_hit_alpha_comp_spv.h"
#include "shaders/rt_refl_buf_trace_hit_alpha_fetch_comp_spv.h"
#include "shaders/rt_refl_buf_trace_hit_comp_spv.h"
#include "shaders/rt_refl_buf_trace_hit_full_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::reflbuf {
namespace {

namespace pol = mkwvk::rt_refl_buf;

constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           kUniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kStructure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
constexpr uint32_t kSets = 16;                          // (the lit programs' real set: the next of a ring when the images are made again)
constexpr uint32_t kBindings = 7;                       // (rt_refl_buf_lookup.frag's set: #727's block, ours, the two requests, the buffer and its second image, the outcomes)
constexpr uint32_t kFrameSlots = 8, kExtrasStride = 256, kSampledBase = 1 + kFrameSlots * pol::kClasses;   // (slot 0: zero, "off"; then a frame's classes in turn; then a sampled frame's, a program and class each)
constexpr uint32_t kExtrasSlots = kSampledBase + pol::kSlots * pol::kClasses;
constexpr uint32_t kCountersBytes = pol::kCounterWords * 4;
constexpr uint32_t kDummyBytes = 256;

struct Pipe {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    bool tried = false;
};
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
};
/// The block of ours a lit lookup reads (rt_refl_buf_lookup.frag BufFrame, std140, row major): 96 bytes
struct Extras {
    float req_view_proj[16];       // (the camera the requests were stored in: the world to its clip space)
    float req_inv_view_proj[16];   // (and back)
    float req_eye[4];
    float kind[4];   // (x: the draw's class; y: the buffer is valid; z: the vector tolerance's chord; w: a sampled frame)
    float spare[4];  // (x: the program's slot, a sampled frame's; y: the search's radius; z: the virtual position)
};
static_assert(sizeof(Extras) <= kExtrasStride);

struct State {
    std::mutex mu;
    bool tried = false, ready = false;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set_none = VK_NULL_HANDLE, ring[kSets]{}, set_real = VK_NULL_HANDLE;
    uint32_t turn = 0;
    VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
    Pipe count, trace, trace_hit, view, weight;
    VkBuffer hit_extra = VK_NULL_HANDLE;   // (the hit pass's block, a slot a frame in turn: rt_refl_buf_trace.comp HitExtra)
    VmaAllocation hit_extra_memory = nullptr;
    uint8_t* hit_extra_at = nullptr;
    VkBuffer dummy = VK_NULL_HANDLE;   // (zeroed, kDummyBytes: stands in for a lights' list or grid the frame has none of)
    VmaAllocation dummy_memory = nullptr;
    const char* hit_missing = nullptr;
    bool hit_told = false, hit_on_told = false, hit_traced = false, hit_traced_when_counted = false;
    int hit_estimator = 0, hit_estimator_when_counted = 0;   // (ours: what the hits' lights are: 0 none, 1 the grid's heaviest, 2 the path-traced mode's emissive sampling)
    uint32_t hit_extra_slot = 0;
    VkBuffer extras = VK_NULL_HANDLE, counters = VK_NULL_HANDLE;
    VmaAllocation extras_memory = nullptr, counters_memory = nullptr;
    uint8_t* extras_at = nullptr;
    uint8_t* counters_at = nullptr;
    VkBuffer block = VK_NULL_HANDLE;   // (#727's frame block, the set's binding 0: the set is written when it changes)
    uint32_t block_range = 0;
    Image none[5];                     // (1 x 1: what the "off" set holds: req0, req1, buf, buf2, outcome)
    Image req0, req1, buf, buf2, outcome;
    uint32_t width = 0, height = 0;    // (the scene's size the request images are made for)
    uint32_t buf_width = 0, buf_height = 0;
    std::vector<std::pair<Image, uint64_t>> dead;
    // the frame
    uint64_t frame = ~0ull;
    bool began = false;                // (this frame's work is done)
    uint32_t extras_frame_slot = 0;
    // the draw being recorded (after_draw -> bind_set)
    bool draw_scene = false;
    uint32_t draw_class = 0, draw_inline_offset = 0;
    // what the requests of the frame before are
    uint64_t req_frame = 0;            // (the frame the request images hold the requests of; 0: none)
    uint32_t req_width = 0, req_height = 0;
    float req_view_proj[16]{}, req_inv_view_proj[16]{}, req_eye[4]{};
    pol::Live live = pol::live_from_env();
    std::string ctl_last;
    // the counters
    uint64_t last_sample = 0, sample_frame = 0, count_frame = 0;
    bool counted = false, traced_when_counted = false;
    pol::Counts counts;
    bool sampling = false;                // (this frame is a sampled one: the programs get slots)
    std::vector<uint64_t> slot_keys, counted_keys;
    std::unordered_map<uint64_t, uint32_t> slot_of;   // (ours: slot_keys by key: the sampled frame's slot of a program, no scan)   // (the program keys of the sampled frame's slots, 1.., and of the one counted)
    uint32_t draw_extras_slot = 0;
    uint64_t pixels = 0;
    pol::Draws draws, last_draws;
    uint32_t told = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

pol::Size size_step() {
    static const pol::Size s = pol::size_from(getenv("RX_VK_RT_REFL_SIZE"));
    return s;
}

bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid && v.frame == texture_frame_no() && at.width == v.width && at.height == v.height;
}

void free_dead(State& k) {
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < k.dead.size();) {
        if (now - k.dead[i].second < 8) {
            i++;
            continue;
        }
        const Image& im = k.dead[i].first;
        if (im.view) vkDestroyImageView(dev.device, im.view, nullptr);
        destroy_image(im.image, im.memory);
        k.dead.erase(k.dead.begin() + static_cast<ptrdiff_t>(i));
    }
}
void let_go(State& k, Image& im) {
    if (im.image) k.dead.push_back({im, texture_frame_no()});
    im = Image{};
}

/// An image of ours: storage and sampled, in the general layout from the start, cleared to 0 (vk_rt_guides.cpp make_image's way)
bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {width, height, 1}, ic.mipLevels = 1, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!create_image(ic, im.image, im.memory)) return false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.view) != VK_SUCCESS) return false;
    im.width = width, im.height = height;
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_NONE, ib.srcAccessMask = VK_ACCESS_2_NONE;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = im.image, ib.subresourceRange = vc.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue black{};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &vc.subresourceRange);
    return true;
}
void clear_image(VkCommandBuffer cmd, const Image& im) {
    const VkClearColorValue black{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
}

/// The lit programs' set of ours (k.mu held): made on its own, as a program's layout may be made before any draw
bool make_set_layout(State& k) {
    if (k.set_layout) return true;
    const VkShaderStageFlags f = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding b[kBindings] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, f, nullptr}, {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, f, nullptr}, {2, kStorage, 1, f, nullptr}, {3, kStorage, 1, f, nullptr},
        {4, kSampler, 1, f, nullptr},                                  {5, kSampler, 1, f, nullptr},                                  {6, kStorage, 1, f, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = kBindings, li.pBindings = b;
    return vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.set_layout) == VK_SUCCESS;
}

/// A set written with the block, ours and the five images
void write_set(State& k, VkDescriptorSet set, const Image& req0, const Image& req1, const Image& buf, const Image& buf2, const Image& outcome) {
    const VkDescriptorBufferInfo inline_block{k.block, 0, k.block_range}, extras{k.extras, 0, sizeof(Extras)};
    const VkDescriptorImageInfo i0{VK_NULL_HANDLE, req0.view, VK_IMAGE_LAYOUT_GENERAL}, i1{VK_NULL_HANDLE, req1.view, VK_IMAGE_LAYOUT_GENERAL},
        i4{k.nearest, buf.view, VK_IMAGE_LAYOUT_GENERAL}, i5{k.nearest, buf2.view, VK_IMAGE_LAYOUT_GENERAL}, i6{VK_NULL_HANDLE, outcome.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[kBindings]{};
    const VkDescriptorType types[kBindings] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kStorage, kStorage, kSampler, kSampler, kStorage};
    for (uint32_t i = 0; i < kBindings; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1, w[i].descriptorType = types[i];
    }
    w[0].pBufferInfo = &inline_block, w[1].pBufferInfo = &extras, w[2].pImageInfo = &i0, w[3].pImageInfo = &i1, w[4].pImageInfo = &i4, w[5].pImageInfo = &i5, w[6].pImageInfo = &i6;
    vkUpdateDescriptorSets(dev.device, kBindings, w, 0, nullptr);
}

/// One compute pipeline with push descriptors and push constants, tried once (vk_rt_di_def.cpp make_pipe's way)
bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& bindings, uint32_t push, const char* what, VkDescriptorSetLayout second = VK_NULL_HANDLE) {
    if (p.pipeline) return true;
    if (p.tried) return false;
    p.tried = true;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < bindings.size(); i++) b.push_back({static_cast<uint32_t>(i), bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = static_cast<uint32_t>(b.size()), li.pBindings = b.data();
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return logf("vk: rt refl buffer: the %s's set layout was not made", what), false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkDescriptorSetLayout sets[2] = {set, second};
    pi.setLayoutCount = second ? 2 : 1, pi.pSetLayouts = sets, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return logf("vk: rt refl buffer: the %s's layout was not made", what), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt refl buffer: the %s's module was not made", what), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!p.pipeline) logf("vk: rt refl buffer: the %s pipeline was not made", what);
    return p.pipeline != VK_NULL_HANDLE;
}

/// The descriptors of one dispatch, in the order the shader's bindings have them
/// The writes of a push: at most kMaxWrites bindings, kMaxBuffers of them buffers. THE HIT PASS WITH THE CUT-OUTS' TABLES PUSHES 17 WRITES, 10 OF THEM BUFFERS: with the arrays the plain pass needed (16 and 8) the
/// tenth buffer's info was written over the acceleration structure's write (the next members), and the driver read a null in vkCmdPushDescriptorSetKHR (AMD, access violation at 0x18). A write past the arrays
/// is refused (overflow), and the pass does not run
constexpr uint32_t kMaxWrites = 24, kMaxBuffers = 16;
struct Writes {
    VkWriteDescriptorSet w[kMaxWrites]{};
    VkDescriptorImageInfo image[kMaxWrites]{};
    VkDescriptorBufferInfo buffer[kMaxBuffers]{};
    bool overflow = false;
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    uint32_t n = 0, buffers = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        if (n >= kMaxWrites) return overflow = true, w[kMaxWrites - 1];
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
    }
    void sampled(VkSampler s, VkImageView v) {
        if (n >= kMaxWrites) return void(overflow = true);
        image[n] = {s, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kSampler).pImageInfo = &image[at];
    }
    void stored(VkImageView v) {
        if (n >= kMaxWrites) return void(overflow = true);
        image[n] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kStorage).pImageInfo = &image[at];
    }
    void storage_buffer(VkBuffer b, VkDeviceSize offset = 0, VkDeviceSize range = VK_WHOLE_SIZE) {
        if (buffers >= kMaxBuffers) return void(overflow = true);
        buffer[buffers] = {b, offset, range};
        next(kBuffer).pBufferInfo = &buffer[buffers++];
    }
    void uniform_buffer(VkBuffer b, VkDeviceSize offset, VkDeviceSize range) {
        if (buffers >= kMaxBuffers) return void(overflow = true);
        buffer[buffers] = {b, offset, range};
        next(kUniform).pBufferInfo = &buffer[buffers++];
    }
    void structure(VkAccelerationStructureKHR a) {
        tlas = a, as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
        next(kStructure).pNext = &as;
    }
    void run(VkCommandBuffer cmd, const Pipe& p, uint32_t width, uint32_t height, const void* push, uint32_t push_size, VkDescriptorSet second = VK_NULL_HANDLE) {
        if (overflow) return;   // (never pushed: see kMaxWrites)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, n, w);
        if (second) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 1, 1, &second, 0, nullptr);
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    }
};

/// The trace pass's pipeline for the device's cut-out build (k.mu held), the builds the inline lookup has (vk_rt_refl.cpp lookup()): with opacity micromaps and position fetch, the cut-outs' bits in the
/// ray's loop where there are no micromaps and RX_VK_RT_ALPHA is on (with the hit's triangle where the device gives it), else the plain one
bool make_trace_pipe(State& k) {
    std::vector<VkDescriptorType> b = {kUniform, kStructure, kSampler, kSampler, kBuffer, kStorage, kStorage, kStorage, kStorage, kBuffer};
    if (scene_alpha()) b.push_back(kBuffer), b.push_back(kBuffer);
    const uint32_t push = 96;
    if (scene_alpha()) {
        if (scene_position_fetch()) return make_pipe(k.trace, RT_REFL_BUF_TRACE_ALPHA_FETCH_COMP_SPV, sizeof RT_REFL_BUF_TRACE_ALPHA_FETCH_COMP_SPV, b, push, "trace, cut-outs by their bits, position fetch");
        return make_pipe(k.trace, RT_REFL_BUF_TRACE_ALPHA_COMP_SPV, sizeof RT_REFL_BUF_TRACE_ALPHA_COMP_SPV, b, push, "trace, cut-outs by their bits");
    }
    if (scene_cuts() && scene_position_fetch()) return make_pipe(k.trace, RT_REFL_BUF_TRACE_FULL_COMP_SPV, sizeof RT_REFL_BUF_TRACE_FULL_COMP_SPV, b, push, "trace, micromaps and position fetch");
    return make_pipe(k.trace, RT_REFL_BUF_TRACE_COMP_SPV, sizeof RT_REFL_BUF_TRACE_COMP_SPV, b, push, "trace");
}

/// The trace pass's pipeline with the hit's colour and the lights (the same four builds, bindless table as set 1), made when first wanted: false when it cannot be (told once)
bool make_hit_pipe(State& k) {
    if (k.trace_hit.pipeline) return true;
    if (k.trace_hit.tried) return false;
    std::vector<VkDescriptorType> b = {kUniform, kStructure, kSampler, kSampler, kBuffer, kStorage, kStorage, kStorage, kStorage, kBuffer};
    if (scene_alpha()) b.push_back(kBuffer), b.push_back(kBuffer);
    for (VkDescriptorType t : {kBuffer, kBuffer, kUniform, kBuffer, kBuffer}) b.push_back(t);   // (the records, the residuals, the block, the lights' list and grid)
    const VkDescriptorSetLayout bindless_layout = bindless::layout();
    if (!bindless_layout) return k.trace_hit.tried = true, false;
    const uint32_t push = 96;
    if (scene_alpha()) {
        if (scene_position_fetch()) return make_pipe(k.trace_hit, RT_REFL_BUF_TRACE_HIT_ALPHA_FETCH_COMP_SPV, sizeof RT_REFL_BUF_TRACE_HIT_ALPHA_FETCH_COMP_SPV, b, push, "trace with textured hits, cut-outs by their bits, position fetch", bindless_layout);
        return make_pipe(k.trace_hit, RT_REFL_BUF_TRACE_HIT_ALPHA_COMP_SPV, sizeof RT_REFL_BUF_TRACE_HIT_ALPHA_COMP_SPV, b, push, "trace with textured hits, cut-outs by their bits", bindless_layout);
    }
    if (scene_cuts() && scene_position_fetch()) return make_pipe(k.trace_hit, RT_REFL_BUF_TRACE_HIT_FULL_COMP_SPV, sizeof RT_REFL_BUF_TRACE_HIT_FULL_COMP_SPV, b, push, "trace with textured hits, micromaps and position fetch", bindless_layout);
    return make_pipe(k.trace_hit, RT_REFL_BUF_TRACE_HIT_COMP_SPV, sizeof RT_REFL_BUF_TRACE_HIT_COMP_SPV, b, push, "trace with textured hits", bindless_layout);
}

/// Everything that does not depend on the scene's size (k.mu held; outside a pass: the 1 x 1 images are cleared here)
bool make_once(VkCommandBuffer cmd, State& k, const Frame& f) {
    if (k.tried) return k.ready;
    k.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return logf("vk: rt refl buffer: no push descriptors: lit draws keep the game's lookup"), false;
    if (!make_set_layout(k)) return false;
    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.nearest) != VK_SUCCESS) return false;
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR, sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.linear) != VK_SUCCESS) return false;
    const uint32_t sets = kSets + 1;
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * sets}, {kStorage, 3 * sets}, {kSampler, 2 * sets}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = sets, pc.poolSizeCount = 3, pc.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev.device, &pc, nullptr, &k.pool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout layouts[kSets + 1];
    VkDescriptorSet made[kSets + 1]{};
    for (VkDescriptorSetLayout& l : layouts) l = k.set_layout;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = k.pool, ai.descriptorSetCount = sets, ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(dev.device, &ai, made) != VK_SUCCESS) return false;
    k.set_none = made[kSets];
    for (uint32_t i = 0; i < kSets; i++) k.ring[i] = made[i];
    void* at = nullptr;
    if (!create_buffer(static_cast<uint64_t>(kExtrasSlots) * kExtrasStride, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.extras, k.extras_memory, &at) || !at) return false;
    k.extras_at = static_cast<uint8_t*>(at);
    std::memset(k.extras_at, 0, static_cast<size_t>(kExtrasSlots) * kExtrasStride);
    at = nullptr;
    if (!create_buffer(kCountersBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, k.counters, k.counters_memory, &at) || !at) return false;
    k.counters_at = static_cast<uint8_t*>(at);
    std::memset(k.counters_at, 0, kCountersBytes);
    if (!make_pipe(k.count, RT_REFL_BUF_COUNT_COMP_SPV, sizeof RT_REFL_BUF_COUNT_COMP_SPV, {kStorage, kStorage, kBuffer}, 8, "request counter")) return false;
    if (!make_trace_pipe(k)) return false;
    at = nullptr;
    if (!create_buffer(8 * 256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.hit_extra, k.hit_extra_memory, &at) || !at) return false;
    k.hit_extra_at = static_cast<uint8_t*>(at);
    std::memset(k.hit_extra_at, 0, 8 * 256);
    at = nullptr;
    if (create_buffer(kDummyBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, k.dummy, k.dummy_memory, &at) && at) std::memset(at, 0, kDummyBytes);
    else k.dummy = VK_NULL_HANDLE;
    const VkFormat formats[5] = {VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM};
    for (int i = 0; i < 5; i++)
        if (!make_image(cmd, k.none[i], formats[i], 1, 1)) return logf("vk: rt refl buffer: the 1 x 1 images were not made"), false;
    k.block = f.block, k.block_range = f.block_range;
    write_set(k, k.set_none, k.none[0], k.none[1], k.none[2], k.none[3], k.none[4]);
    logf("vk: rt refl buffer: on (RX_VK_RT_REFL_WAY=buffer): the lit programs store a request (origin and vector 16 B, roughness, flags and normal 4 B a pixel) where the specular lookup is, "
         "no ray in any lit fragment; the requests are counted on a sampled frame in %u (the status line is `vk: rt refl buffer:`)", pol::kSampleEvery);
    return k.ready = true;
}

/// The request images for the scene's size (k.mu held; outside a pass). false: they could not be made
bool make_sized(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    if (k.width == width && k.height == height && k.req0.image) return true;
    for (Image* im : {&k.req0, &k.req1, &k.buf, &k.buf2, &k.outcome}) let_go(k, *im);
    k.width = k.height = 0, k.req_frame = 0, k.set_real = VK_NULL_HANDLE;
    const int div = pol::size_div(size_step());
    const uint32_t bw = pol::size_of(width, div), bh = pol::size_of(height, div);
    if (!make_image(cmd, k.req0, VK_FORMAT_R32G32B32A32_UINT, width, height) || !make_image(cmd, k.req1, VK_FORMAT_R8G8B8A8_UNORM, width, height) ||
        !make_image(cmd, k.buf, VK_FORMAT_R16G16B16A16_SFLOAT, bw, bh) || !make_image(cmd, k.buf2, VK_FORMAT_R16G16B16A16_SFLOAT, bw, bh) ||
        !make_image(cmd, k.outcome, VK_FORMAT_R8G8B8A8_UNORM, width, height)) {
        for (Image* im : {&k.req0, &k.req1, &k.buf, &k.buf2, &k.outcome}) let_go(k, *im);
        return logf("vk: rt refl buffer: the images were not made (%ux%u)", width, height), false;
    }
    k.set_real = k.ring[k.turn++ % kSets];   // (the next of 16: the one before may be in a recording still)
    write_set(k, k.set_real, k.req0, k.req1, k.buf, k.buf2, k.outcome);
    k.width = width, k.height = height, k.buf_width = bw, k.buf_height = bh;
    logf("vk: rt refl buffer: images for a scene of %ux%u: requests RGBA32UI and RGBA8, outcomes RGBA8, the buffer %ux%u (%s size) RGBA16F twice", width, height, bw, bh, pol::size_name(size_step()));
    return true;
}

/// The frame's blocks of ours, one for each class of draw (k.mu held)
void write_extras(State& k, uint64_t now, bool buffer_valid, bool sampled) {
    k.extras_frame_slot = 1 + static_cast<uint32_t>(now % kFrameSlots) * pol::kClasses;
    for (uint32_t c = 0; c < pol::kClasses; c++) {
        Extras e{};
        std::memcpy(e.req_view_proj, k.req_view_proj, sizeof e.req_view_proj);
        std::memcpy(e.req_inv_view_proj, k.req_inv_view_proj, sizeof e.req_inv_view_proj);
        std::memcpy(e.req_eye, k.req_eye, sizeof e.req_eye);
        e.kind[0] = static_cast<float>(pol::class_flags(c)), e.kind[1] = buffer_valid ? 1.0f : 0.0f, e.kind[2] = pol::chord_of(k.live.vector_deg), e.kind[3] = sampled ? 1.0f : 0.0f;
        e.spare[1] = static_cast<float>(k.live.search), e.spare[2] = k.live.virtual_on ? 1.0f : 0.0f;
        std::memcpy(k.extras_at + static_cast<size_t>(k.extras_frame_slot + c) * kExtrasStride, &e, sizeof e);
    }
}

/// The counters read, a few frames after the pass wrote them (k.mu held)
void read_counts(State& k, uint64_t now) {
    if (!k.counted || !k.counters_at || now < k.count_frame + pol::kReadBehind) return;
    k.counted = false;
    invalidate_mapped(k.counters_memory, kCountersBytes);
    std::memcpy(k.counts.w, k.counters_at, sizeof k.counts.w);
    std::memcpy(k.counts.slot, k.counters_at + pol::kSlotAt * 4, sizeof k.counts.slot);
    logf("%s", pol::status_line(size_step(), k.width, k.height, k.last_draws, k.sample_frame, static_cast<uint64_t>(k.width) * k.height, k.counts, k.traced_when_counted, k.live.vector_deg, k.hit_traced_when_counted, k.hit_estimator_when_counted).c_str());
    logf("vk: rt refl buffer: the requests' sources, lit draws a frame into the scene: %u opaque and %u opaque writing depth (those the mode covers are left out below), %u blended, %u of the water programs by the old list and %u of the water's kind by the rule; %u opaque draws stored no request because the path-traced mode lights them (reflskip), %u blended draws of other programs than the water's kept the game's lookup", k.last_draws.opaque, k.last_draws.opaque_depth_write, k.last_draws.blended, k.last_draws.water, k.last_draws.water_kind, k.last_draws.mode_covered, k.last_draws.blended_left);
    logf("%s", pol::programs_line(k.counted_keys, k.counts).c_str());
}

/// RX_VK_RT_REFL_CTL's words that are ours (rt_refl_buf_policy.h Live), once a frame: the file is read only when its text changed (#727's read_ctl reads the same file and takes the words it knows)
void read_ctl(State& k) {
    static const char* const path = getenv("RX_VK_RT_REFL_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (k.ctl_last == std::string(text, n)) return;
    k.ctl_last.assign(text, n);
    bool ours = false;
    static const char* const gaps = " \r\n\t";
    std::string words_all, words_taken;   // (every word of the file, and the ones the buffer way took: a word nobody takes is no word of this file's other readers' either, which this line lets the reader see)
    for (char* w = strtok(text, gaps); w; w = strtok(nullptr, gaps)) {
        const bool took = pol::live_word(k.live, w);
        ours |= took;
        words_all += (words_all.empty() ? "" : " ") + std::string(w);
        if (took) words_taken += (words_taken.empty() ? "" : " ") + std::string(w);
    }
    logf("vk: rt refl buffer: the control file (RX_VK_RT_REFL_CTL) was read: words [%s], taken by the buffer way [%s]", words_all.c_str(), words_taken.c_str());   // (ours: every change confirmed, whatever the words)
    if (ours)
        logf("vk: rt refl buffer: switches now: virtual position %d, search %d, vector %.1f degrees, hit %d, hit lights %d (%d shadow rays; walk at most %d lights, floor %.2f, below roughness %.2f), at most %d ops, level bias %.1f", k.live.virtual_on ? 1 : 0, k.live.search,
             static_cast<double>(k.live.vector_deg), k.live.hit, k.live.hit_lights, k.live.hit_rays, k.live.hit_walk, static_cast<double>(k.live.hit_floor), static_cast<double>(k.live.hit_rough), k.live.hit_steps, static_cast<double>(k.live.hit_lod));
}

/// The frame's work, at the first lit draw into the scene's colour of a prepared frame (k.mu held)
void begin_frame(VkCommandBuffer cmd, State& k, const Frame& f, uint64_t now) {
    k.began = true;
    read_ctl(k);
    const View& v = view();
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_sized(cmd, k, v.width, v.height)) {
        k.ready = false;
        return;
    }
    const bool requests = k.req_frame && now - k.req_frame <= 2 && k.req_width == k.width && k.req_height == k.height;
    const bool counting = k.sample_frame && now > k.sample_frame && !k.counted && requests && now - k.sample_frame <= 2;
    bool traced = false;
    k.hit_traced = false;
    full_barrier(cmd, "barrier (rt refl buffer: the requests, before they are read)");   // (the lit draws' stores of the frame before, what read the buffer then)
    // the counters: the frame after a sampled one counts that frame's requests and outcomes (they are still in the images: the clear is below)
    if (counting) {
        vkCmdFillBuffer(cmd, k.counters, 0, kCountersBytes, 0);
        full_barrier(cmd, "barrier (rt refl buffer: the counters cleared)");
        GprofSpan timed(cmd, "rt refl buffer: the requests counted");
        Writes w;
        w.stored(k.req1.view);
        w.stored(k.outcome.view);
        w.storage_buffer(k.counters, 0, kCountersBytes);
        const int32_t size[2] = {static_cast<int32_t>(k.width), static_cast<int32_t>(k.height)};
        w.run(cmd, k.count, k.width, k.height, size, sizeof size);
    }
    // the trace: the requests of the frame before, against this frame's top level, with the frame before's lit picture for the light level and the hits on it
    if (requests && f.kept && f.tlas && f.block && f.materials && f.kept_color && f.kept_depth && k.trace.pipeline && (!scene_alpha() || (f.alpha_table && f.alpha_bits))) {
        struct {
            float req_view_proj[16];
            int32_t size[2];
            int32_t step;
            int32_t count;
            float more[4];
        } pc{};
        static_assert(sizeof pc == 96, "rt_refl_buf_trace.comp's push constants");
        std::memcpy(pc.req_view_proj, k.req_view_proj, sizeof pc.req_view_proj);
        const int div = pol::size_div(size_step());
        pc.size[0] = static_cast<int32_t>(k.width), pc.size[1] = static_cast<int32_t>(k.height), pc.step = div, pc.count = counting ? 1 : 0;
        pc.more[0] = 2.0f / (std::max(std::fabs(v.proj[5]), 1e-3f) * static_cast<float>(k.height));   // (a pixel's angle at the picture's middle)
        // the hit's colour (RX_VK_RT_HIT=1 makes the records) and the grid's lights: the pipeline that has them, where the device and the scene can serve it and the switch says so
        VkBuffer records = VK_NULL_HANDLE, resids = VK_NULL_HANDLE;
        const bool want_hit = k.live.hit != 0 || k.live.hit_lights != 0 || k.live.hit_pipe;
        bool hit_use = false;
        Lights list{};
        // (EVERY object the pass pushes or binds must exist: a null buffer in a push descriptor write took the driver's own pointer to 0x18 (AMD, at the pond by day, where the grid has no lights: its buffer is null).
        // None is pushed null: a missing lights' list or grid is the zeroed buffer of ours, 256 bytes, with an explicit range, and the block says "no lights". Anything else missing: the plain pass this frame, said once)
        const char* missing = nullptr;
        if (want_hit) {
            if (!hrec::wanted()) missing = "the instances' records are made only with RX_VK_RT_HIT=1";
            else if (!bindless::ready()) missing = bindless::missing();
            else if (!bindless::usable()) missing = "the bindless table is not ready yet";
            else if (!bindless::set()) missing = "the bindless table's descriptor set";
            else if (!bindless::layout()) missing = "the bindless table's set layout";
            else if (!(records = hrec::table())) missing = "the records' buffer (no frame has made it yet)";
            else if (!(resids = hrec::resids())) missing = "the residuals' buffer (no frame has made it yet)";
            else if (!k.hit_extra || !k.hit_extra_at) missing = "the hit pass's block";
            else if (!k.dummy) missing = "the zeroed stand-in buffer";
            else if (!f.materials) missing = "the scene's materials buffer";
            else if (!make_hit_pipe(k)) missing = "the hit pass's pipeline";
        }
        if (want_hit && !missing) {
            hit_use = true;
            list = lights(cmd);   // (the frame's lamps and the grid, uploaded into cmd when they changed; it ends with a barrier)
        } else if (want_hit && missing && (!k.hit_told || k.hit_missing != missing)) {
            k.hit_told = true, k.hit_missing = missing;
            logf("vk: rt refl buffer: the hit's colour from the game's textures and the grid's lights are not in this pass: %s is missing; hits are lit flat from the instances' mean albedo (said again when what is missing changes)", missing);
        }
        if (hit_use && !k.hit_on_told) {
            k.hit_on_told = true;
            logf("vk: rt refl buffer: the trace pass takes a hit's colour from the game's textures (mode %d, at most %d ops, level bias %.1f; the table's %u slots) and the light grid's lights at the hit (%s: %d shadow rays, the heaviest first)",
                 k.live.hit, k.live.hit_steps, static_cast<double>(k.live.hit_lod), bindless::capacity(), list.grid ? "on" : "no grid this frame", k.live.hit_rays);
        }
        if (hit_use) {
            const LampRules rules = lamp_rules();
            struct {
                float hit[4], lights[4], bias[4], stop[4];
                uint32_t misc[4];
                float em0[4], em1[4];   // (ours: the mode's own estimator at a hit, rt_refl_buf_trace.comp)
                float gate[4];
            } hx{};
            hx.hit[0] = static_cast<float>(k.live.hit), hx.hit[1] = static_cast<float>(k.live.hit_steps), hx.hit[2] = k.live.hit_lod, hx.hit[3] = static_cast<float>(bindless::capacity());
            float est[6]{};
            const bool mode_est = k.live.hit_lights >= 2 && path::hit_estimator(est);
            k.hit_estimator = !(k.live.hit_lights && list.buffer && list.grid) ? 0 : mode_est ? 2 : 1;   // (what the hits use: for the status line)
            if (mode_est) hx.em0[0] = k.live.hit_seed ? 2.0f : 1.0f, hx.em0[1] = est[0], hx.em0[2] = est[1], hx.em0[3] = est[2], hx.em1[0] = est[3], hx.em1[1] = est[4], hx.em1[2] = est[5];
            hx.em1[3] = path::reflection_view() == 2 ? 1.0f : 0.0f;   // (ours: view=reflhit: the trace writes the hit's parts into the buffer)
            hx.lights[0] = static_cast<float>(k.hit_estimator), hx.lights[1] = static_cast<float>(k.live.hit_rays), hx.lights[2] = rt_di::kInjectScale, hx.lights[3] = counting ? 1.0f : 0.0f;
            std::memcpy(hx.bias, rules.bias, sizeof hx.bias), std::memcpy(hx.stop, rules.stop, sizeof rules.stop);
            hx.misc[0] = rules.mask;
            hx.gate[0] = k.live.hit_rough, hx.gate[1] = k.live.hit_floor, hx.gate[2] = static_cast<float>(k.live.hit_walk), hx.gate[3] = k.live.hit_bound;
            k.hit_extra_slot = static_cast<uint32_t>(now % 8);
            std::memcpy(k.hit_extra_at + static_cast<size_t>(k.hit_extra_slot) * 256, &hx, sizeof hx);
            full_barrier(cmd, "barrier (rt refl buffer: the lights, before the pass)");
        }
        GprofSpan timed(cmd, hit_use ? "rt refl buffer: rays (textured hits, lights)" : "rt refl buffer: rays");
        Writes w;
        w.uniform_buffer(f.block, f.block_offset, f.block_range);
        w.structure(f.tlas);
        w.sampled(k.linear, f.kept_color);
        w.sampled(k.nearest, f.kept_depth);
        w.storage_buffer(f.materials);
        w.stored(k.req0.view), w.stored(k.req1.view), w.stored(k.buf.view), w.stored(k.buf2.view);
        w.storage_buffer(k.counters, 0, kCountersBytes);
        if (scene_alpha()) w.storage_buffer(f.alpha_table), w.storage_buffer(f.alpha_bits);
        if (hit_use) {
            w.storage_buffer(records), w.storage_buffer(resids);
            w.uniform_buffer(k.hit_extra, static_cast<VkDeviceSize>(k.hit_extra_slot) * 256, 256);
            w.storage_buffer(list.buffer ? list.buffer : k.dummy, 0, list.buffer ? VK_WHOLE_SIZE : kDummyBytes);   // (never null: the block says "no lights" where there are none)
            w.storage_buffer(list.grid ? list.grid : k.dummy, 0, list.grid ? VK_WHOLE_SIZE : kDummyBytes);
            w.run(cmd, k.trace_hit, k.buf_width, k.buf_height, &pc, sizeof pc, bindless::set());
        } else {
            w.run(cmd, k.trace, k.buf_width, k.buf_height, &pc, sizeof pc);
        }
        k.hit_traced = hit_use;
        traced = true;
    }
    if (counting) k.counted = true, k.count_frame = now, k.traced_when_counted = traced, k.hit_traced_when_counted = k.hit_traced && traced, k.hit_estimator_when_counted = k.hit_estimator, k.counted_keys = k.slot_keys;
    // the requests of this frame come: cleared (a pixel no lit fragment wrote is "no request"), and on a sampled frame the outcomes
    const bool sampled = pol::sampled(now, k.last_sample);
    full_barrier(cmd, "barrier (rt refl buffer: the buffer made, before the clear)");   // (the lit draws read the buffer; the clear is after what read the requests)
    clear_image(cmd, k.req0), clear_image(cmd, k.req1);
    if (sampled) clear_image(cmd, k.outcome), k.sample_frame = k.last_sample = now;
    full_barrier(cmd, "barrier (rt refl buffer: the requests cleared)");   // (the lit draws store into them)
    write_extras(k, now, traced, sampled);
    k.sampling = sampled;
    if (sampled) k.slot_keys.clear(), k.slot_of.clear();
    k.req_frame = now, k.req_width = k.width, k.req_height = k.height;
    std::memcpy(k.req_view_proj, v.view_proj, sizeof k.req_view_proj);
    std::memcpy(k.req_inv_view_proj, v.inv_view_proj, sizeof k.req_inv_view_proj);
    k.req_eye[0] = v.eye[0], k.req_eye[1] = v.eye[1], k.req_eye[2] = v.eye[2], k.req_eye[3] = 1.0f;
}

}  // namespace

int view_mode() { return path::reflection_view(); }

bool show_view(VkCommandBuffer cmd, VkImageView scene, uint32_t width, uint32_t height) {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (!k.ready || !k.buf.image || !k.buf2.image || !scene || !k.set_real) return false;
    if (!make_pipe(k.view, RT_REFL_BUF_VIEW_COMP_SPV, sizeof RT_REFL_BUF_VIEW_COMP_SPV, {kSampler, kStorage, kSampler, kSampler}, 48, "reflection view")) return false;
    VkImageView cube = VK_NULL_HANDLE;
    float decode[4]{}, sky[4]{};
    bool has_cube = false;
    if (!path::sky_for_views(&cube, decode, sky, &has_cube)) return false;
    Writes w;
    w.sampled(k.nearest, k.buf.view);
    w.stored(scene);
    w.sampled(k.nearest, k.buf2.view);
    w.sampled(k.linear, cube);
    struct Push {
        int32_t size[2], panel_lines, cube;
        float decode[4], sky_col[4];
    } pc{{static_cast<int32_t>(width), static_cast<int32_t>(height)}, path::reflection_view() == 2 ? 1 : 0, has_cube ? 1 : 0, {decode[0], decode[1], decode[2], 0.0f}, {sky[0], sky[1], sky[2], sky[3]}};
    w.run(cmd, k.view, width, height, &pc, sizeof pc);
    return true;
}

/// (ours) On a sampled frame, at the moment the debug picture would go: the lit picture over the pixels that hold a request, against the buffer's radiance there: the means of both and of their ratio, into the counters
/// (kCntWeight), told in the status line. Never draws
void measure_weight(VkCommandBuffer cmd, VkImageView scene, uint32_t width, uint32_t height) {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (!k.ready || !k.buf.image || !k.buf2.image || !scene || !k.set_real || !k.sampling || !k.counters) return;
    if (!make_pipe(k.weight, RT_REFL_BUF_WEIGHT_COMP_SPV, sizeof RT_REFL_BUF_WEIGHT_COMP_SPV, {kSampler, kStorage, kSampler, kBuffer}, 8, "request weight measure")) return;
    Writes w;
    w.sampled(k.nearest, k.buf.view);
    w.stored(scene);
    w.sampled(k.nearest, k.buf2.view);
    w.storage_buffer(k.counters, 0, kCountersBytes);
    const int32_t pc[2] = {static_cast<int32_t>(width), static_cast<int32_t>(height)};
    w.run(cmd, k.weight, width, height, pc, sizeof pc);
}

bool sampling_now() {
    State& k = st();
    return k.sampling;
}

bool wanted() {
    static const bool w = [] {
        if (!(mode() & kRefl)) return false;
        return pol::way_from(getenv("RX_VK_RT_REFL_WAY")) == pol::Way::kBuffer;
    }();
    return w;
}

uint32_t patch_fragment(std::vector<uint32_t>& spirv, bool after_gi) {
    if (!scene_supported()) return 0;
    if (!dev.features.fragmentStoresAndAtomics) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) logf("vk: rt refl buffer: the device has no stores from fragment shaders: lit draws keep the game's lookup");
        return 0;
    }
    // (a module that writes the fragment's depth cannot have early tests: left alone, as the guides' patch does)
    for (size_t at = 5; at < spirv.size();) {
        const uint32_t n = spirv[at] >> 16, code = spirv[at] & 0xffff;
        if (!n || at + n > spirv.size()) break;
        if (code == 16 && n >= 3 && spirv[at + 2] == 12) return 0;   // OpExecutionMode ... DepthReplacing
        at += n;
    }
    static const rt_refl_spirv::Lookup lk(RT_REFL_BUF_LOOKUP_FRAG_SPV, sizeof RT_REFL_BUF_LOOKUP_FRAG_SPV / 4, true);
    const uint32_t set = after_gi ? 2u : 1u;
    std::vector<uint32_t> out;
    const char* why = "";
    if (!rt_refl_spirv::patch(spirv, out, lk, set, &why)) {
        static std::atomic<bool> told{false};
        if (!lk.ok && !told.exchange(true)) logf("vk: rt refl buffer: the lookup's module is not usable (%s): lit draws keep the game's lookup", why);
        return 0;
    }
    spirv.swap(out);
    static std::atomic<int64_t> patched{0};
    const int64_t n = ++patched;
    if (n == 1 || n == 100 || n % 4000 == 0) logf("vk: rt refl buffer: the request lookup linked into %lld fragment modules", static_cast<long long>(n));
    return set;
}

VkDescriptorSetLayout set_layout() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return make_set_layout(k) ? k.set_layout : VK_NULL_HANDLE;
}

void after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawTargets& at, const Frame& f) {
    // (ours, not #727's: a draw that stores no request costs next to nothing here. A lit draw is classified without a lock from the program and the state (the water kind per program once a frame, the counts in
    // thread-local tallies the next frame's first draw merges); the lock is taken for a frame's first draw and for the draws that store a request, the water's kind with the mode on. Every hook is the recording
    // thread's own, which is what makes the tallies and the flag below safe)
    State& k = st();
    if (!p.rt_refl) {   // (not a lit program of the buffer way: nothing is bound or counted for it; bind_set reads the flag only for a program with a set)
        return;
    }
    cost::timed(cost::kReflBufAfter, [&] {
        k.draw_scene = false;
        const uint64_t now = texture_frame_no();
        thread_local pol::Draws tally;
        thread_local uint64_t tally_frame = 0;
        thread_local std::unordered_map<uint64_t, bool> water_kind_of;   // (the water's kind by program, this frame's: water_variant takes the water's lock)
        const auto locked_start = [&] {   // (the frame's first lit draw, and the "off" set before the first lit draw is recorded with it: the original's two steps)
            std::lock_guard lk(k.mu);
            if (k.frame != now) {
                k.draws.opaque += tally.opaque, k.draws.opaque_depth_write += tally.opaque_depth_write, k.draws.blended += tally.blended, k.draws.water += tally.water;
                k.draws.other_target += tally.other_target, k.draws.mode_covered += tally.mode_covered, k.draws.water_kind += tally.water_kind, k.draws.blended_left += tally.blended_left;
                tally = pol::Draws{};
                k.frame = now, k.began = false;
                k.last_draws = k.draws, k.draws = pol::Draws{};
                free_dead(k);
                read_counts(k, now);
            }
            if (!k.tried) {
                struct Disturbed {
                    ~Disturbed() { descriptors_disturbed(); }
                } disturbed;
                end_pass(cmd);
                make_once(cmd, k, f);
            }
        };
        if (tally_frame != now || !k.tried) {
            cost::timed(cost::kReflBufLocked, locked_start);
            if (tally_frame != now) water_kind_of.clear();
            tally_frame = now;
        }
        // (the draw's class)
        const bool sized = scene_sized(at);
        if (!f.into_scene) {
            tally.other_target++;
            return;
        }
        const bool blended = (s.color.blend_en & 1u) != 0, dw = at.depth && s.ds.dw, water = pol::is_water(p.key);
        if (blended) tally.blended++;
        else if (dw) tally.opaque_depth_write++;
        else tally.opaque++;
        if (water) tally.water++;
        bool water_kind;
        const auto cached = water_kind_of.find(p.key);
        if (cached != water_kind_of.end()) water_kind = cached->second;
        else water_kind = rt::water_variant(p) != VK_NULL_HANDLE, water_kind_of.emplace(p.key, water_kind);
        if (water_kind) tally.water_kind++;
        // (ours, not #727's: with the path-traced mode on and shown, an opaque lit draw whose pixels the mode lights (it stores guides) stores no request: the mode traces its own specular ray for the smooth surfaces, and the pass
        // would trace a second, so that draw is left out; the water's kind is not (it has no guides)). Counted
        if (path::reflection_skipped(s, p, at)) {
            tally.mode_covered++;
            return;
        }
        // (ours, not #727's: a blended lit draw that is not the water's kind (a character's eye layer, a decal, a particle) keeps the game's own lookup: its colour is an iris or a texture over a face, and the traced reflection of
        // the surface behind it is wrong there)
        if (blended && !water && !water_kind) {
            tally.blended_left++;
            return;
        }
        if (!f.prepared || !sized) return;
        cost::timed(cost::kReflBufLocked, [&] {   // (the draw stores a request)
            std::lock_guard lk(k.mu);
            if (!k.ready) return;
            if (!k.began) begin_frame(cmd, k, f, now);
            if (!k.ready || !k.set_real) return;
            k.draw_scene = true, k.draw_class = pol::class_index(pol::draw_flags(blended, water, dw)), k.draw_inline_offset = f.block_offset;
            k.draw_extras_slot = k.extras_frame_slot + k.draw_class;
            if (k.sampling) {   // (a sampled frame: the program has a slot, stored beside each lookup's outcome; its block is the class's with the slot in it)
                uint32_t slot = 0;
                const auto known = k.slot_of.find(p.key);   // (a table by key, not a scan of the keys)
                if (known != k.slot_of.end()) slot = known->second;
                if (!slot) {
                    if (k.slot_keys.size() + 1 < pol::kSlots) k.slot_keys.push_back(p.key), slot = static_cast<uint32_t>(k.slot_keys.size()), k.slot_of[p.key] = slot;
                    else slot = pol::kSlots - 1;
                }
                k.draw_extras_slot = kSampledBase + slot * pol::kClasses + k.draw_class;
                Extras e;
                std::memcpy(&e, k.extras_at + static_cast<size_t>(k.extras_frame_slot + k.draw_class) * kExtrasStride, sizeof e);
                e.spare[0] = static_cast<float>(slot);
                std::memcpy(k.extras_at + static_cast<size_t>(k.draw_extras_slot) * kExtrasStride, &e, sizeof e);
            }
        });
    });
}

void bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets&) {
    State& k = st();
    // (no lock: the set is made before the first draw is recorded (after_draw), and the draw's own flags are the recording thread's)
    VkDescriptorSet set = k.set_none;
    uint32_t offsets[2] = {0, 0};
    if (k.draw_scene && k.set_real) set = k.set_real, offsets[0] = k.draw_inline_offset, offsets[1] = k.draw_extras_slot * kExtrasStride;
    k.draw_scene = false;
    if (!set) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, p.rt_refl, 1, &set, 2, offsets);
}

}  // namespace mkwvk::rt::reflbuf
