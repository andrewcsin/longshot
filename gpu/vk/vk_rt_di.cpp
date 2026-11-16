// The lantern lights as direct light in the final picture (RX_VK_RT bit 32; vk_rt_di.h, rt_di_policy.h, shaders/rt_di.comp and rt_di_up.comp, docs/ray-tracing.md, Lantern lights in
// the picture). The lights we make from the lanterns' bulbs, glass and window panes (vk_rt_emitters.cpp) lived in the light grid (rt_light_grid.h) and in the Lamps picture only; this puts
// them in the picture the player sees.
//
// THE WAY IN is global illumination's: the lit programs take `ambient = max(ambient * scale + added, 0)` (rt_gi_spirv.h) and multiply it with the surface's own albedo; `added` is an image of
// the scene's size that vk_rt_gi.cpp makes (rt_gi_upsample.comp) and the programs sample. The pass of this file adds to that image, after global illumination's own filtering and
// upsampling (so that GI's temporal and a-trous filters never blur our shadows) and before the first lit draw samples it:
//   rt_di.comp     at half the scene's size (RX_VK_RT_DI_SIZE=full: the scene's): each texel's place and normal from the scene's depth, the lights of the grid cell it is in, rt_light_radiance times
//                  one shadow ray each (the Lamps picture's own arithmetic and ray rules), times rt_di_policy.h kInjectScale
//   rt_di_up.comp  to the scene's size by the plane-aware weights of rt_gi_upsample.comp, added to GI's added image
// Only the lights WE make: the game's own lamps are lit by the game's programs (with our lamp shadows), so the pass loops over the grid alone. The pass runs where global illumination's do: after the
// depth pre-pass, before the first lit draw (vk_rt_gi.cpp compute, one hook line). The lit colour global illumination keeps for the next frame's rays has the term in it, so the light bounces too.
// No normal maps (the normal is the depth buffer's, as in the Lamps picture), no specular, and the light adds to what the game's baked glow around a lantern already shows (not solved).
//
// TWO WAYS (the second is ours, vk_rt_di_def.cpp, added with the guide buffers, vk_rt_guides.cpp): the INJECTED way above, and the DEFERRED way, a pass on the guide buffers at the fog's
// composite that adds the light to the scene's colour for every pixel with a guide: the diffuse term with the shading normal (the normal map in it) and the albedo, and a specular highlight.
// This file decides the way once a frame (rt_di_policy.h way_of: the control file's `diway=` over RX_VK_RT_DI_WAY over the guides being on); the other does not run: the two never both add.
// Only the injected way needs global illumination (bit 4).
//
// SWITCHES (all need RX_VK_RT's bit 32, which needs bit 4 only for the injected way):
//   RX_VK_RT_DI_WAY=<inject|deferred>  the way (deferred when the guides are on: RX_VK_RT_GUIDES, which is on when this is not `inject`)
//   RX_VK_RT_DI_SIZE=<half|full>       the size of the pass (the deferred way's full, the injected way's half)
//   RX_VK_RT_DI_SPECULAR=<x>           the highlights' strength against the diffuse term's (1; the deferred way only)
//   RX_VK_RT_DI_FALLBACK=<0|1>         a pixel with no guide or no albedo is lit from the depth's normal and the hue of its own lit colour (1; rt_di_policy.h fallback)
//   RX_VK_RT_DI_MID=<x>                that fallback's reflectance (0.5)
//   RX_VK_RT_LAMPS_CTL=<file>          the lamp shadows' control file, read once a frame also here: `di=<0|1>` the term is added or not, `disize=<half|full>`, `diway=<auto|inject|deferred>`,
//                                      `dispec=<x>`, `difallback=<0|1>`, `dimid=<x>`
// Bit 32 reads the game's lamp list on its own (RX_VK_RT_LIGHTS=1 is not needed). With the Ray tracing: show row Off (F8) global illumination makes no light and neither does this.
#include "vk_rt_di.h"
#include "vk_rt_path.h"   // (the path-traced mode: its picture has the lights)

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "rt_di_policy.h"
#include "rt_toggle.h"      // (the Ray tracing: show row: the deferred way adds nothing while the game's own picture is shown)
#include "vk_gprof.h"        // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "vk_menu.h"
#include "vk_rt_di_def.h"   // (the deferred way)
#include "vk_rt_emitters.h"  // (how many lights the grid holds)
#include "vk_rt_look.h"      // (the Highlights look row: the highlights' strength)
#include "vk_rt_hit.h"       // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_show.h"      // (LampRules: the lamp shadows' ray rules, which the Lamps picture traces with and so does this)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_di_alpha_comp_spv.h"
#include "shaders/rt_di_comp_spv.h"
#include "shaders/rt_di_omm_comp_spv.h"
#include "shaders/rt_di_up_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::di {
namespace {

constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           kStructure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
constexpr uint32_t kLogEvery = 600;   // (frames between status lines)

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
    rt_di::Live live{true, rt_di::size_ask_from(getenv("RX_VK_RT_DI_SIZE")), rt_guide::ask_from(getenv("RX_VK_RT_DI_WAY")), 1.0f,   // (the highlights: the Highlights look row's, spec_now; RX_VK_RT_DI_SPECULAR sets that row for the run)
                      rt_di::fallback_from(getenv("RX_VK_RT_DI_FALLBACK")), rt_di::mid_from(getenv("RX_VK_RT_DI_MID")),
                      rt_di::cut_from(getenv("RX_VK_RT_DI_CUT"), -1.0f), rt_di::floor_from(getenv("RX_VK_RT_DI_FLOOR"), -1.0f)};
    Pipe trace, up;
    VkSampler point = VK_NULL_HANDLE;
    bool sampler_tried = false;
    Image term, gbuf;   // (the pass's size: the irradiance, and the normals and depths for the upsample; gbuf 1 x 1 when the pass is the scene's size)
    uint32_t width = 0, height = 0;   // (the scene's size the images were made for)
    int div = 0;                      // (and the pass's divisor)
    std::vector<std::pair<Image, uint64_t>> dead;   // (images of another size, and the frame they were let go at)
    bool wrote = false;                // (the added image holds our term and may not be written by global illumination: cleared when we stop)
    // the frame, and the status line
    bool ran = false;                  // (inject was called this frame)
    rt_di::Why why = rt_di::Why::kNone;
    uint32_t frames = 0, added_frames = 0, lights = 0;
    bool told = false, told_deferred = false;
};
/// The highlights' strength now: `dispec=` while set, else the look row
float spec_of(const State& k) { return rt_di::spec_now(k.live, look::highlights()); }
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

/// Frame-old images are destroyed 8 presents after they were let go (every recording that named them is done)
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

/// An image of ours: in the general layout from the start (as every image of the replay), and cleared to 0 (vk_rt_gi.cpp make_image's way)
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
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 0.0f}};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &vc.subresourceRange);
    return true;
}

/// The images for a scene of this size and a pass of this divisor (k.mu held; outside a pass)
bool make_images(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height, int div) {
    if (k.width == width && k.height == height && k.div == div && k.term.image && k.gbuf.image) return true;
    let_go(k, k.term), let_go(k, k.gbuf);
    k.width = k.height = 0, k.div = 0;
    const uint32_t tw = rt_di::size_of(width, div), th = rt_di::size_of(height, div);
    const bool smaller = div > 1;
    if (!make_image(cmd, k.term, VK_FORMAT_R16G16B16A16_SFLOAT, tw, th) || !make_image(cmd, k.gbuf, VK_FORMAT_R32G32B32A32_SFLOAT, smaller ? tw : 1, smaller ? th : 1)) {
        logf("vk: rt di: its images were not made (%ux%u, %s size)", width, height, rt_di::size_name(div));
        let_go(k, k.term), let_go(k, k.gbuf);
        return false;
    }
    k.width = width, k.height = height, k.div = div;
    logf("vk: rt di: images for a scene of %ux%u: the pass at %ux%u (%s size)", width, height, tw, th, rt_di::size_name(div));
    return true;
}

/// One compute pipeline with push descriptors and push constants, tried once (vk_rt_show.cpp make_pipe's way)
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

/// The two pipelines (k.mu held). The first has the Lamps picture's three builds: with opacity micromaps, the cut-outs' bits in the ray's loop where there are none and
/// RX_VK_RT_ALPHA is on (two more buffers), else the plain one
bool make_pipes(State& k) {
    if (!k.sampler_tried) {
        k.sampler_tried = true;
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev.device, &si, nullptr, &k.point) != VK_SUCCESS) k.point = VK_NULL_HANDLE;
    }
    if (!k.point) return false;
    // (the term, the lamps' list, the grid, the geometry: the order of rt_di.comp's bindings)
    const std::vector<VkDescriptorType> base = {kStructure, kSampler, kStorage, kBuffer, kBuffer, kStorage};
    bool ok;
    if (scene_alpha()) {
        std::vector<VkDescriptorType> b = base;
        b.push_back(kBuffer), b.push_back(kBuffer);
        ok = make_pipe(k.trace, RT_DI_ALPHA_COMP_SPV, sizeof RT_DI_ALPHA_COMP_SPV, b, 128, "lantern lights, cut-outs by their bits");
    } else if (scene_cuts()) {
        ok = make_pipe(k.trace, RT_DI_OMM_COMP_SPV, sizeof RT_DI_OMM_COMP_SPV, base, 128, "lantern lights");
    } else {
        ok = make_pipe(k.trace, RT_DI_COMP_SPV, sizeof RT_DI_COMP_SPV, base, 128, "lantern lights, no micromaps");
    }
    return ok && make_pipe(k.up, RT_DI_UP_COMP_SPV, sizeof RT_DI_UP_COMP_SPV, {kSampler, kSampler, kSampler, kStorage}, 80, "lantern lights' upsample");
}

/// The descriptors of one dispatch, in the order the shader's bindings have them (vk_rt_show.cpp's Writes)
struct Writes {
    VkWriteDescriptorSet w[8]{};
    VkDescriptorImageInfo image[8]{};
    VkDescriptorBufferInfo buffer[4]{};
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
    void storage_buffer(VkBuffer b) {
        buffer[buffers] = {b, 0, VK_WHOLE_SIZE};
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

/// The term's added image cleared when we wrote it and nothing will: global illumination does not write that image when its own added strength is 0, so what we left in it would stay lit
void clear_term(VkCommandBuffer cmd, State& k, const Frame& f) {
    if (!k.wrote || f.gi_added || !f.added_image) return;
    k.wrote = false;
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, f.added_image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
}

/// The way this frame goes: the control file's (RX_VK_RT_DI_WAY at the start) over the guides being on
rt_guide::Way way_now(const State& k) { return rt_di::way_of(k.live, guides_on()); }

/// The two passes (k.mu held); why not, or kNone
rt_di::Why run(VkCommandBuffer cmd, State& k, const Frame& f) {
    using rt_di::Why;
    if (!k.live.enabled) return Why::kOff;
    if (!scene_supported() || !dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return Why::kNoDevice;
    if (!f.view || !f.view->valid || !f.depth || !f.added_view || !f.added_image) return Why::kNoViews;
    const View& v = *f.view;
    if (!make_pipes(k)) return Why::kNoPipe;
    if (!make_images(cmd, k, v.width, v.height, rt_di::size_div(k.live.size, rt_di::Way::kInject))) return Why::kNoImages;
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);   // (its builds are recorded here; it ends with a full barrier)
    if (!tlas) return Why::kNoTlas;
    const Lights list = rt::lights(cmd);   // (the frame's lamps and the grid, uploaded into cmd when they changed)
    if (!list.buffer || !list.grid) return Why::kNoList;
    k.lights = emitters::in_grid();
    if (!k.lights) return Why::kNoLights;
    const bool bits = scene_alpha();
    if (bits && (!hit::table() || !hit::bits())) return Why::kNoBits;
    const LampRules rules = lamp_rules();
    const int div = rt_di::size_div(k.live.size, rt_di::Way::kInject);
    {
        struct {
            float inv_vp[16], eye[4], bias[4], stop[4];
            int32_t size[2];
            uint32_t mask;
            int32_t div;
        } pc{};
        static_assert(sizeof pc == 128, "rt_di.comp's push constants");
        std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp), std::memcpy(pc.eye, v.eye, 12);
        std::memcpy(pc.bias, rules.bias, sizeof pc.bias), std::memcpy(pc.stop, rules.stop, sizeof rules.stop);
        pc.stop[3] = rt_di::kInjectScale;
        pc.size[0] = static_cast<int32_t>(v.width), pc.size[1] = static_cast<int32_t>(v.height);
        pc.mask = rules.mask, pc.div = div;
        GprofSpan timed(cmd, "rt di: the lights' term");
        Writes w;
        w.structure(tlas);
        w.sampled(k.point, f.depth);
        w.stored(k.term.view);
        w.storage_buffer(list.buffer);   // (the game's lamps: bound, not read)
        w.storage_buffer(list.grid);
        w.stored(k.gbuf.view);
        if (bits) w.storage_buffer(hit::table()), w.storage_buffer(hit::bits());
        w.run(cmd, k.trace, k.term.width, k.term.height, &pc, sizeof pc);
    }
    full_barrier(cmd, "barrier (rt di: the term)");   // (the upsample reads it; global illumination's added image was written before)
    {
        struct {
            float inv_vp[16];
            int32_t size[2];
            int32_t div;
            int32_t gi_added;
        } pc{};
        static_assert(sizeof pc == 80, "rt_di_up.comp's push constants");
        std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp);
        pc.size[0] = static_cast<int32_t>(v.width), pc.size[1] = static_cast<int32_t>(v.height), pc.div = div, pc.gi_added = f.gi_added ? 1 : 0;
        GprofSpan timed(cmd, "rt di: to the scene's size");
        Writes w;
        w.sampled(k.point, k.term.view);
        w.sampled(k.point, k.gbuf.view);
        w.sampled(k.point, f.depth);
        w.stored(f.added_view);
        w.run(cmd, k.up, v.width, v.height, &pc, sizeof pc);
    }
    k.wrote = true;
    if (!k.told) {
        k.told = true;
        logf("vk: rt di: the lantern lights are in the picture: %u lights in the grid, the pass at %s size (%ux%u), added to the global illumination's added term%s, "
             "strength x%.4f (pi times the Lamps view's units: a white surface has what that view shows)",
             k.lights, rt_di::size_name(div), k.term.width, k.term.height, f.gi_added ? "" : " (its own strength is 0: the term alone)", static_cast<double>(rt_di::kInjectScale));
    }
    return Why::kNone;
}

/// RX_VK_RT_LAMPS_CTL=<file>: the file's `di=`, `disize=`, `diway=` and `dispec=` words, once a frame (nothing is read without the file). The lamp shadows' reader takes the others
void read_ctl(State& k) {
    static const char* const path = getenv("RX_VK_RT_LAMPS_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    static std::string last;
    if (last == std::string(text, n)) return;
    last.assign(text, n);
    if (rt_di::apply_text(last, k.live))
        logf("vk: rt di: switches now: %s, %s way, %s size, highlights x%.2f", k.live.enabled ? "on" : "off", rt_guide::way_name(way_now(k)), rt_di::size_name(rt_di::size_div(k.live.size, way_now(k), rt_di::quality_now(k.live, opts.rt_di).div)),
             static_cast<double>(spec_of(k)));
}

}  // namespace

bool wanted() { return (mode() & rt_di::kBit) != 0; }

bool wants_added() {
    if (!wanted()) return false;
    State& k = st();
    std::lock_guard lk(k.mu);
    return k.live.enabled && way_now(k) == rt_guide::Way::kInject;   // (the deferred way does not touch the added image)
}

void inject(VkCommandBuffer cmd, const Frame& frame) {
    if (!wanted()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    free_dead(k);
    if (way_now(k) != rt_guide::Way::kInject) {   // (the deferred way adds the light after the lit draws: never both. What the injected way left in the added image goes)
        clear_term(cmd, k, frame);
        return;
    }
    k.ran = true;
    k.why = run(cmd, k, frame);
    if (k.why != rt_di::Why::kNone) clear_term(cmd, k, frame);
}

void deferred_at_fog(VkCommandBuffer cmd, const DrawTargets& at, const guides::Images& guides) {
    if (!wanted()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    if (way_now(k) != rt_guide::Way::kDeferred) return;
    k.ran = true;
    if (path::replaces_lanterns()) {   // (the path-traced mode's picture has these lights in it: the covered pixels would have them twice)
        k.why = rt_di::Why::kPath;
        return;
    }
    const rt_di::Quality q = rt_di::quality_now(k.live, opts.rt_di);   // (the row's step every frame, the control file's and the environment's words over it)
    const int div = rt_di::size_div(k.live.size, rt_guide::Way::kDeferred, q.div);
    if (!k.live.enabled) k.why = rt_di::Why::kOff;
    else if (hidden(mode(), opts.rt_shown)) k.why = rt_di::Why::kNoFog;   // (the game's own picture is shown: F8)
    else k.why = def::run(cmd, at, guides, div, spec_of(k), k.live.fallback, k.live.mid, q.cut, q.floor, &k.lights);
    if (k.why == rt_di::Why::kNone && !k.told_deferred) {
        k.told_deferred = true;
        logf("vk: rt di: the lantern lights are in the picture, the deferred way: %u lights in the grid, the pass at %s size, added to the scene's colour at the fog's composite for every pixel with a "
             "guide; strength x%.4f (pi times the Lamps view's units), highlights x%.2f",
             k.lights, rt_di::size_name(div), static_cast<double>(rt_di::kInjectScale), static_cast<double>(spec_of(k)));
    }
}

void present() {
    guides_present();   // (ours: the guide buffers' status line, whatever the lantern lights do)
    if (!wanted()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    read_ctl(k);
    const rt_guide::Way way = way_now(k);
    const rt_di::Why last = k.ran ? k.why : k.live.enabled ? (way == rt_guide::Way::kInject ? rt_di::Why::kNoGi : rt_di::Why::kNoFog) : rt_di::Why::kOff;
    k.frames++;
    if (last == rt_di::Why::kNone) k.added_frames++;
    k.ran = false;
    if (k.frames < kLogEvery) return;
    const rt_di::Quality q = rt_di::quality_now(k.live, opts.rt_di);
    const int div = rt_di::size_div(k.live.size, way, q.div);
    const guides::Images im = guides::frame_images();
    const bool deferred = way == rt_guide::Way::kDeferred && im.valid;
    logf("%s", rt_di::status_line(k.live.enabled, way, div, deferred ? im.width : k.width, deferred ? im.height : k.height, k.lights, spec_of(k), last, k.added_frames, k.frames,
                                 way == rt_guide::Way::kDeferred ? def::pixels() : rt_di::Pixels{},
                                 way == rt_guide::Way::kDeferred ? q.cut : -1.0f, way == rt_guide::Way::kDeferred ? q.floor : -1.0f).c_str());
    k.frames = k.added_frames = 0;
}

}  // namespace mkwvk::rt::di
