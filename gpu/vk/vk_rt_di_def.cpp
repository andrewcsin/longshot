// The lantern lights, the deferred way (vk_rt_di_def.h, rt_di_policy.h, shaders/rt_di_def.comp and rt_di_def_up.comp, docs/ray-tracing.md, Lantern lights in the picture): at the fog's
// composite of the world, when every opaque lit draw is in the scene's colour and the guides (vk_rt_guides.cpp) hold what those draws stored, a compute pass adds the lantern lights to
// the colour for every pixel with a guide: the diffuse light with the guide's shading normal times its albedo, and the specular highlight with its normal, roughness and F0. It runs
// before the game's fog and tone mapping, where global illumination's composite way runs (vk_rt_gi.cpp: the fog's draw, the scene's colour before it is hazed), and before global
// illumination keeps the lit colour for its next frame's rays, so the light bounces as the injected way's does. Where it runs the injected way does not (vk_rt_di.cpp decides the way
// once a frame: never both).
//   at the scene's size (the default)  one pass writes the scene's colour (rt_di_def.comp -DFULL)
//   half size (RX_VK_RT_DI_SIZE=half)  rt_di_def.comp writes the sums of a half-size texel (the diffuse irradiance, the highlight, and the pixel's plane), rt_di_def_up.comp takes them to the
//                                      scene's size with global illumination's weights, multiplies the diffuse sum with each pixel's own albedo and adds to the colour
// The shadow rays are rt_di.comp's: the Lamps picture's own start, stop, mask and cut-out rules (the lamp shadows' LampRules; three builds as for that picture). The counts of pixels with
// and without a guide are written by the pass to a host-visible buffer (a slot a frame) and read back a few frames on, for the status line.
#include "vk_rt_di_def.h"

#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#include "vk_gprof.h"        // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "vk_rt_emitters.h"  // (how many lights the grid holds)
#include "vk_rt_hit.h"       // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_show.h"      // (LampRules: the lamp shadows' ray rules, which the Lamps picture traces with and so does this)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_di_def_alpha_comp_spv.h"
#include "shaders/rt_di_def_comp_spv.h"
#include "shaders/rt_di_def_half_alpha_comp_spv.h"
#include "shaders/rt_di_def_half_comp_spv.h"
#include "shaders/rt_di_def_half_omm_comp_spv.h"
#include "shaders/rt_di_def_omm_comp_spv.h"
#include "shaders/rt_di_def_up_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::di::def {
namespace {

constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           kStructure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
constexpr uint32_t kSlots = 8, kSlotStride = 256, kReadBehind = 5, kCountBytes = 32;   // (counter slots in turn, a slot's bytes (a storage buffer's offset alignment is at most 256), frames before a slot is read)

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

struct State {
    std::mutex mu;
    Pipe full, half, up;
    VkSampler point = VK_NULL_HANDLE;
    bool sampler_tried = false;
    Image term_diffuse, term_specular, gbuf;   // (the half-size pass's: the pass's size)
    uint32_t width = 0, height = 0;            // (the scene's size they were made for)
    std::vector<std::pair<Image, uint64_t>> dead;
    // views of the game's textures, kept by their image's handle: all go when any texture does (vk_rt_show.cpp game_view's way)
    struct Kept {
        VkImage image;
        uint32_t aspect;
        VkImageView view;
    };
    std::vector<Kept> views;
    uint64_t views_gen = 0;
    std::vector<std::pair<VkImageView, uint64_t>> dead_views;
    // the counts
    VkBuffer counts = VK_NULL_HANDLE;
    VmaAllocation counts_memory = nullptr;
    uint8_t* counts_at = nullptr;
    uint64_t written[kSlots]{};   // (the frame a slot was written in, 0: never)
    rt_di::Pixels pixels;
    bool counts_tried = false;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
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
    for (size_t i = 0; i < k.dead_views.size();) {
        if (now - k.dead_views[i].second < 8) {
            i++;
            continue;
        }
        vkDestroyImageView(dev.device, k.dead_views[i].first, nullptr);
        k.dead_views.erase(k.dead_views.begin() + static_cast<ptrdiff_t>(i));
    }
}
void let_go(State& k, Image& im) {
    if (im.image) k.dead.push_back({im, texture_frame_no()});
    im = Image{};
}

/// A view of one of the game's textures (its depth or colour). Kept by the image's handle, so they all go when any texture does: a handle may then be another image's
VkImageView game_view(State& k, const Texture* tex, VkImageAspectFlags aspect, uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != k.views_gen) {
        for (const State::Kept& v : k.views) k.dead_views.push_back({v.view, texture_frame_no()});
        k.views.clear(), k.views_gen = gen;
    }
    for (const State::Kept& v : k.views)
        if (v.image == tex->image && v.aspect == static_cast<uint32_t>(aspect)) return v.view;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = tex->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = tex->format;
    vc.subresourceRange = {aspect, level, 1, layer, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(dev.device, &vc, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    k.views.push_back({tex->image, static_cast<uint32_t>(aspect), view});
    return view;
}

bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {width, height, 1}, ic.mipLevels = 1, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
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
    return true;
}

/// The half-size pass's images for a scene of this size (k.mu held; outside a render pass)
bool make_images(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height, int div) {
    const uint32_t tw = rt_di::size_of(width, div), th = rt_di::size_of(height, div);
    if (k.width == width && k.height == height && k.term_diffuse.width == tw && k.term_diffuse.image && k.gbuf.image) return true;
    let_go(k, k.term_diffuse), let_go(k, k.term_specular), let_go(k, k.gbuf);
    k.width = k.height = 0;
    if (!make_image(cmd, k.term_diffuse, VK_FORMAT_R16G16B16A16_SFLOAT, tw, th) || !make_image(cmd, k.term_specular, VK_FORMAT_R16G16B16A16_SFLOAT, tw, th) ||
        !make_image(cmd, k.gbuf, VK_FORMAT_R32G32B32A32_SFLOAT, tw, th)) {
        logf("vk: rt di: the deferred way's half-size images were not made (%ux%u)", width, height);
        let_go(k, k.term_diffuse), let_go(k, k.term_specular), let_go(k, k.gbuf);
        return false;
    }
    k.width = width, k.height = height;
    logf("vk: rt di: the deferred way's images for a scene of %ux%u: the pass at %ux%u (half size)", width, height, tw, th);
    return true;
}

/// One compute pipeline with push descriptors and push constants, tried once (vk_rt_di.cpp make_pipe's way)
bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& bindings, uint32_t push, const char* what) {
    if (p.pipeline) return true;
    if (p.tried) return false;
    p.tried = true;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < bindings.size(); i++) b.push_back({static_cast<uint32_t>(i), bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = static_cast<uint32_t>(b.size()), li.pBindings = b.data();
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return logf("vk: rt di: the %s's set layout was not made", what), false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return logf("vk: rt di: the %s's layout was not made", what), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt di: the %s's module was not made", what), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!p.pipeline) logf("vk: rt di: the %s pipeline was not made", what);
    return p.pipeline != VK_NULL_HANDLE;
}

/// The pass's pipeline for the size and the device's cut-out build (k.mu held), and the upsample's for half. Three builds, as the Lamps picture's: with opacity micromaps, the cut-outs' bits in
/// the ray's loop where there are none and RX_VK_RT_ALPHA is on (two more buffers), else the plain one
bool make_pipes(State& k, bool half) {
    if (!k.sampler_tried) {
        k.sampler_tried = true;
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev.device, &si, nullptr, &k.point) != VK_SUCCESS) k.point = VK_NULL_HANDLE;
    }
    if (!k.point) return false;
    // (the structure, the depth and the three guides, the counts, the game's lamps (bound, not read), the grid: the order of rt_di_def.comp's bindings; then its outputs)
    std::vector<VkDescriptorType> b = {kStructure, kSampler, kSampler, kSampler, kSampler, kBuffer, kBuffer, kBuffer};
    if (half) b.push_back(kStorage), b.push_back(kStorage), b.push_back(kStorage), b.push_back(kStorage);   // (the sums, the normals and depths, and the scene's colour read for the floor)
    else b.push_back(kStorage);
    if (scene_alpha()) b.push_back(kBuffer), b.push_back(kBuffer);
    Pipe& p = half ? k.half : k.full;
    bool ok;
    if (scene_alpha()) ok = half ? make_pipe(p, RT_DI_DEF_HALF_ALPHA_COMP_SPV, sizeof RT_DI_DEF_HALF_ALPHA_COMP_SPV, b, 128, "deferred lantern lights, half size, cut-outs by their bits")
                                 : make_pipe(p, RT_DI_DEF_ALPHA_COMP_SPV, sizeof RT_DI_DEF_ALPHA_COMP_SPV, b, 128, "deferred lantern lights, cut-outs by their bits");
    else if (scene_cuts()) ok = half ? make_pipe(p, RT_DI_DEF_HALF_OMM_COMP_SPV, sizeof RT_DI_DEF_HALF_OMM_COMP_SPV, b, 128, "deferred lantern lights, half size")
                                     : make_pipe(p, RT_DI_DEF_OMM_COMP_SPV, sizeof RT_DI_DEF_OMM_COMP_SPV, b, 128, "deferred lantern lights");
    else ok = half ? make_pipe(p, RT_DI_DEF_HALF_COMP_SPV, sizeof RT_DI_DEF_HALF_COMP_SPV, b, 128, "deferred lantern lights, half size, no micromaps")
                   : make_pipe(p, RT_DI_DEF_COMP_SPV, sizeof RT_DI_DEF_COMP_SPV, b, 128, "deferred lantern lights, no micromaps");
    return ok && (!half || make_pipe(k.up, RT_DI_DEF_UP_COMP_SPV, sizeof RT_DI_DEF_UP_COMP_SPV, {kSampler, kSampler, kSampler, kSampler, kSampler, kSampler, kStorage}, 96,
                                     "deferred lantern lights' upsample"));
}

/// The descriptors of one dispatch, in the order the shader's bindings have them (vk_rt_di.cpp's Writes)
struct Writes {
    VkWriteDescriptorSet w[16]{};
    VkDescriptorImageInfo image[16]{};
    VkDescriptorBufferInfo buffer[6]{};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    uint32_t n = 0, buffers = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
    }
    void sampled(VkSampler s, VkImageView v) {
        image[n] = {s, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kSampler).pImageInfo = &image[at];
    }
    void stored(VkImageView v) {
        image[n] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(kStorage).pImageInfo = &image[at];
    }
    void storage_buffer(VkBuffer b, VkDeviceSize offset = 0, VkDeviceSize range = VK_WHOLE_SIZE) {
        buffer[buffers] = {b, offset, range};
        next(kBuffer).pBufferInfo = &buffer[buffers++];
    }
    void structure(VkAccelerationStructureKHR a) {
        tlas = a, as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
        next(kStructure).pNext = &as;
    }
    void run(VkCommandBuffer cmd, const Pipe& p, uint32_t width, uint32_t height, const void* push, uint32_t push_size) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, n, w);
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    }
};

/// The counters' buffer (k.mu held), made when first asked for: a slot of 256 bytes for each of 8 frames in turn, host-visible
bool make_counts(State& k) {
    if (k.counts) return true;
    if (k.counts_tried) return false;
    k.counts_tried = true;
    void* at = nullptr;
    if (!create_buffer(static_cast<uint64_t>(kSlots) * kSlotStride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, k.counts, k.counts_memory, &at) || !at) {
        logf("vk: rt di: the pixel counts' buffer was not made: the status line has none");
        return false;
    }
    k.counts_at = static_cast<uint8_t*>(at);
    std::memset(k.counts_at, 0, static_cast<size_t>(kSlots) * kSlotStride);
    return true;
}

/// The counts of the slot written kReadBehind frames ago, read (k.mu held)
void read_counts(State& k, uint64_t now) {
    if (!k.counts_at) return;
    const uint32_t slot = static_cast<uint32_t>((now + kSlots - kReadBehind) % kSlots);
    if (!k.written[slot] || now - k.written[slot] != kReadBehind) return;
    invalidate_mapped(k.counts_memory, static_cast<uint64_t>(kSlots) * kSlotStride);
    uint32_t c[7];
    std::memcpy(c, k.counts_at + static_cast<size_t>(slot) * kSlotStride, sizeof c);
    k.pixels = {true, c[0], c[1], c[2], c[3], c[4], c[6], c[5]};
    k.written[slot] = 0;
}

}  // namespace

rt_di::Pixels pixels() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return k.pixels;
}

rt_di::Why run(VkCommandBuffer cmd, const DrawTargets& at, const guides::Images& guides, int div, float spec, int fallback, float mid, float cut, float floor, uint32_t* lights) {
    using rt_di::Why;
    State& k = st();
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    free_dead(k);
    read_counts(k, now);
    if (!scene_supported() || !dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return Why::kNoDevice;
    if (!guides.valid) return Why::kNoGuides;
    Texture* color = at.n > 0 ? at.color[0] : nullptr;
    const View& v = view();
    if (!color || !color->image || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT) || !v.valid || v.frame != now || !v.depth || !v.depth->image || guides.width != v.width ||
        guides.height != v.height || at.width != v.width || at.height != v.height)
        return Why::kNoViews;
    const bool half = div > 1;
    if (!make_pipes(k, half)) return Why::kNoPipe;
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    if (!scene || !depth) return Why::kNoViews;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const Lights list = rt::lights(cmd);   // (the frame's lamps and the grid, uploaded into cmd when they changed: the grid's count is the frame's only after this)
    *lights = emitters::in_grid();
    if (!list.buffer || !list.grid) return Why::kNoList;
    if (!*lights) return Why::kNoLights;
    if (half && !make_images(cmd, k, v.width, v.height, div)) return Why::kNoImages;
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);   // (its builds are recorded here; it ends with a full barrier)
    if (!tlas) return Why::kNoTlas;
    const bool bits = scene_alpha();
    if (bits && (!hit::table() || !hit::bits())) return Why::kNoBits;
    const LampRules rules = lamp_rules();
    if (!make_counts(k)) return Why::kNoImages;
    const uint32_t slot = static_cast<uint32_t>(now % kSlots);
    vkCmdFillBuffer(cmd, k.counts, static_cast<VkDeviceSize>(slot) * kSlotStride, kCountBytes, 0);   // (cnt[0..2]: with every guide, with none and not lit, lit by the fallback; 3 lights looked at, 4 rays traced, 5 pixels the floor took, 6 lit pixels)
    k.written[slot] = now;
    full_barrier(cmd, "barrier (rt di: the deferred way, before: the lit colour and the guides)");   // (the lit draws' colour and stores, the counter's clear)
    {
        struct {
            float inv_vp[16], eye[4], bias[4], stop[4];
            int32_t size[2];
            uint32_t mask;
            int32_t div;
        } pc{};
        static_assert(sizeof pc == 128, "rt_di_def.comp's push constants");
        std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp), std::memcpy(pc.eye, v.eye, 12);
        pc.eye[3] = spec;
        std::memcpy(pc.bias, rules.bias, sizeof pc.bias), std::memcpy(pc.stop, rules.stop, sizeof rules.stop);
        pc.stop[3] = rt_di::kInjectScale;
        pc.size[0] = static_cast<int32_t>(v.width), pc.size[1] = static_cast<int32_t>(v.height);
        pc.mask = rules.mask | (emitters::panes_point() ? 0x100u : 0u), pc.div = rt_di::pack_div(half ? div : 1, fallback, mid, cut, floor);
        GprofSpan timed(cmd, "rt di: deferred, the lights on the guides");
        Writes w;
        w.structure(tlas);
        w.sampled(k.point, depth);
        w.sampled(k.point, guides.normal);
        w.sampled(k.point, guides.albedo);
        w.sampled(k.point, guides.specular);
        w.storage_buffer(k.counts, static_cast<VkDeviceSize>(slot) * kSlotStride, kCountBytes);
        w.storage_buffer(list.buffer);   // (the game's lamps: bound, not read)
        w.storage_buffer(list.grid);
        if (half) w.stored(k.term_diffuse.view), w.stored(k.term_specular.view), w.stored(k.gbuf.view), w.stored(scene);
        else w.stored(scene);
        if (bits) w.storage_buffer(hit::table()), w.storage_buffer(hit::bits());
        w.run(cmd, half ? k.half : k.full, half ? k.term_diffuse.width : v.width, half ? k.term_diffuse.height : v.height, &pc, sizeof pc);
    }
    if (half) {
        full_barrier(cmd, "barrier (rt di: the deferred way, the sums)");   // (the upsample reads them)
        struct {
            float inv_vp[16];
            int32_t size[2];
            int32_t div;
            float scale, spec, mid;
            int32_t fallback;
            float pad;
        } pc{};
        static_assert(sizeof pc == 96, "rt_di_def_up.comp's push constants");
        std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp);
        pc.size[0] = static_cast<int32_t>(v.width), pc.size[1] = static_cast<int32_t>(v.height), pc.div = div, pc.scale = rt_di::kInjectScale, pc.spec = spec, pc.mid = mid, pc.fallback = fallback;
        GprofSpan timed(cmd, "rt di: deferred, to the scene's size");
        Writes w;
        w.sampled(k.point, k.term_diffuse.view);
        w.sampled(k.point, k.term_specular.view);
        w.sampled(k.point, k.gbuf.view);
        w.sampled(k.point, depth);
        w.sampled(k.point, guides.albedo);
        w.sampled(k.point, guides.specular);
        w.stored(scene);
        w.run(cmd, k.up, v.width, v.height, &pc, sizeof pc);
    }
    texture_written(color);   // (no reason: the lit draw that drew it noted its page map, under the ParLock or in the dry pass; this hook holds no ParLock)
    full_barrier(cmd, "barrier (rt di: the deferred way, after: the colour)");   // (the fog's composite and the rest read it)
    return Why::kNone;
}

}  // namespace mkwvk::rt::di::def
