// The Ray tracing: view row's own pictures (rt_views.h, docs/ray-tracing.md, Ray tracing: view): the traced AO, the traced sun visibility and
// the direct light of the game's lamps, each a full-screen picture written over the scene's colour by a compute pass of ours. The mask
// part's own debug pictures (RX_VK_RT_DEBUG=ao, shadow) are no pictures of their own: they are written into the light mask, which the
// game lights the scene with, so the characters' and the glowing materials' own terms show on top of them.
//
// WHEN. As the scene part's debug picture (vk_rt_scene.cpp scene_after_draw, RX_VK_RT_DEBUG=tlas): right after the fog's composite of the
// world (1a7482c0ec9991ea), when the opaque scene is whole, over the scene's colour, so that the game's exposure, tone map and upscale
// run over it. Nothing is recorded, and no pass or pipeline is made, unless the row (or F7) shows AO, Sun shadows or Lamps and the Ray
// tracing: show row says the traced picture: the hooks are one load. RX_VK_RT_DEBUG=ao|shadow at the start stands, as it always did,
// until the row is moved (rt_views.h).
//
// THE PICTURES (white 1.0 times RX_VK_RT_DEBUG_GAIN, as the scene part's debug picture has it: the game's exposure follows the picture)
//   AO           shaders/rt_show_term.comp, mode 0: the light mask's r after the mask part's pass (and the game's combine, which sampled
//                the traced AO from the game's SSAO image, upsampled): the AO as the lighting takes it. 1 open, 0 occluded
//   Sun shadows  the same, mode 1: the mask's g * b * a, the product the sun is multiplied with. 1 lit, 0 in shadow. With the traced
//                shadow in all three channels (the mask part's default with a top level and traced foliage) the traced visibility alone
//   Lamps        shaders/rt_show_lamps.comp: the game's lamp list on a white diffuse surface, each lamp with a ray to it; see the shader
//   Normal, Roughness, Albedo, F0, Guide coverage (ours, not #727's)
//                shaders/rt_guide_view.comp: one of the guide buffers the lit programs stored (vk_rt_guides.cpp, rt_guide_policy.h), or by what each pixel has of them. They need no light mask
// The mask and the depth are the ones the mask part itself works on (mask_after_draw notes them here at the light mask's combine, with
// the texture generation of its depth): the traced values after its history and its filter are in the mask only, the last filter step
// writes there and nowhere else, and the AO's own images (half the scene's size, the game's SSAO among them) are not the ones the
// lighting is given.
#include "vk_rt_show.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#include "rt_guide_policy.h"
#include "rt_show_policy.h"
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)
#include "rt_views.h"    // (the Ray tracing: view row and its key)
#include "vk_gprof.h"    // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "vk_menu.h"     // (opts.rt_shown)
#include "vk_rt_guides.h"   // (ours, not #727's: the guide buffers the Normal, Roughness, Albedo, F0 and Guide coverage views show)
#include "vk_rt_emitters.h"   // (panes=point)
#include "vk_rt_hit.h"   // (the cut-outs' bits, where the device has no micromaps)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_guide_view_comp_spv.h"
#include "shaders/rt_show_lamps_alpha_comp_spv.h"
#include "shaders/rt_show_lamps_comp_spv.h"
#include "shaders/rt_show_lamps_omm_comp_spv.h"
#include "shaders/rt_show_term_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;   // (the fog's composite: the opaque scene is lit and hazed after its draws; the scene part's debug picture follows it)
constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kStorage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                           kBuffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kStructure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

struct Pipe {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    bool tried = false;
};

struct State {
    std::mutex mu;
    Pipe term, lamps, guide;
    VkSampler point = VK_NULL_HANDLE;
    bool sampler_tried = false;
    // the frame's light mask and depth, noted at the mask's combine
    Texture* mask = nullptr;
    uint32_t mask_level = 0, mask_layer = 0;
    uint64_t mask_frame = 0, depth_gen = 0;
    uint64_t drawn_frame = 0;   // (the frame a picture was last written in)
    // views of the game's textures, kept by their image's handle: all go when any texture does, as vk_rt_gi.cpp's game_view
    struct Kept {
        VkImage image;
        uint32_t aspect, level, layer;
        VkImageView view;
    };
    std::vector<Kept> views;
    uint64_t views_gen = 0;
    std::vector<std::pair<VkImageView, uint64_t>> dead_views;   // (a view, the frame it was let go: destroyed some frames on)
    const char* why = nullptr;   // (why the last frame had no picture, when it changes)
    int told = 0;                // (the views whose first picture was logged: bit by view)
};
State& st() {
    static State& s = *new State;
    return s;
}

void not_now(State& k, const char* why) {
    if (why != k.why) logf("vk: rt show: no picture (%s)", why), k.why = why;
}

/// The views let go some frames ago, destroyed (k.mu held)
void free_dead(State& k, uint64_t now) {
    for (size_t i = 0; i < k.dead_views.size();) {
        if (now - k.dead_views[i].second < 8) {
            i++;
            continue;
        }
        vkDestroyImageView(dev.device, k.dead_views[i].first, nullptr);
        k.dead_views.erase(k.dead_views.begin() + static_cast<ptrdiff_t>(i));
    }
}

/// A view of one of the game's textures (its depth or colour, one level and layer). Kept by the image's handle, so they all go when any
/// texture does: a handle may then be another image's (k.mu held)
VkImageView game_view(State& k, const Texture* tex, VkImageAspectFlags aspect, uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != k.views_gen) {
        for (const State::Kept& v : k.views) k.dead_views.push_back({v.view, texture_frame_no()});
        k.views.clear(), k.views_gen = gen;
    }
    for (const State::Kept& v : k.views)
        if (v.image == tex->image && v.aspect == static_cast<uint32_t>(aspect) && v.level == level && v.layer == layer) return v.view;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = tex->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = tex->format;
    vc.subresourceRange = {aspect, level, 1, layer, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(dev.device, &vc, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    k.views.push_back({tex->image, static_cast<uint32_t>(aspect), level, layer, view});
    return view;
}

/// One compute pipeline with push descriptors and push constants, tried once (as vk_rt_gi.cpp's make_pipe)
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
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return logf("vk: rt show: the %s's set layout was not made", what), false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set;
    if (push) pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return logf("vk: rt show: the %s's layout was not made", what), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt show: the %s's module was not made", what), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!p.pipeline) logf("vk: rt show: the %s pipeline was not made", what);
    return p.pipeline != VK_NULL_HANDLE;
}

/// The sampler of the depth and the mask, and the AO and sun pipeline (k.mu held)
bool make_term(State& k) {
    if (!k.point && !k.sampler_tried) {
        k.sampler_tried = true;
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev.device, &si, nullptr, &k.point) != VK_SUCCESS) k.point = VK_NULL_HANDLE;
    }
    return k.point && make_pipe(k.term, RT_SHOW_TERM_COMP_SPV, sizeof RT_SHOW_TERM_COMP_SPV, {kSampler, kSampler, kStorage}, 16, "AO and sun picture");
}

/// The lamps' pipeline: the build for a device with opacity micromaps (the scene cuts cards with them: scene_cuts), the one that tests the
/// cut-outs' bits in the ray's loop where the device has none and RX_VK_RT_ALPHA is on (scene_alpha: with the table and the bits as two
/// more buffers), else the plain one, as vk_rt_mask.cpp make_rq_pipe picks the AO's (k.mu held, make_term made the sampler)
bool make_lamps(State& k) {
    if (!make_term(k)) return false;
    const std::vector<VkDescriptorType> base = {kStructure, kSampler, kStorage, kBuffer, kBuffer};   // (the game's lamps, then ours: the light grid)
    if (scene_alpha()) {
        std::vector<VkDescriptorType> b = base;
        b.push_back(kBuffer), b.push_back(kBuffer);
        return make_pipe(k.lamps, RT_SHOW_LAMPS_ALPHA_COMP_SPV, sizeof RT_SHOW_LAMPS_ALPHA_COMP_SPV, b, 128, "lamps picture, cut-outs by their bits");
    }
    if (scene_cuts()) return make_pipe(k.lamps, RT_SHOW_LAMPS_OMM_COMP_SPV, sizeof RT_SHOW_LAMPS_OMM_COMP_SPV, base, 128, "lamps picture");
    return make_pipe(k.lamps, RT_SHOW_LAMPS_COMP_SPV, sizeof RT_SHOW_LAMPS_COMP_SPV, base, 128, "lamps picture, no micromaps");
}

/// vk_rt_gi.cpp's Writes: the descriptors of one dispatch, in the order the shader's bindings have them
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

/// RX_VK_RT_DEBUG_GAIN, as the scene part's debug picture reads it
float gain() {
    static const float g = getenv("RX_VK_RT_DEBUG_GAIN") ? static_cast<float>(atof(getenv("RX_VK_RT_DEBUG_GAIN"))) : 1.0f;
    return g;
}

/// The first picture of a view is told (k.mu held)
void tell(State& k, int view, const Texture* color, const DrawTargets& at) {
    if (k.told & (1 << view)) return;
    k.told |= 1 << view;
    logf("vk: rt show: the %s picture over #%u %ux%u (white 1.0 x RX_VK_RT_DEBUG_GAIN %g)", view_info(view).label, color->id, at.width, at.height,
         static_cast<double>(gain()));
}

/// One of the guide buffers, or the coverage, over the scene's colour (ours, not #727's; k.mu held). The view's number is rt_views.h's: Normal, Roughness, Albedo, F0, Guide coverage
void draw_guide(VkCommandBuffer cmd, State& k, int view, Texture* color, const DrawTargets& at, const View& v) {
    const guides::Images g = guides::frame_images();
    if (!g.valid || g.width != at.width || g.height != at.height) return not_now(k, "no guide buffers this frame (no patched lit draw into the scene yet)");
    if (!make_term(k) || !make_pipe(k.guide, RT_GUIDE_VIEW_COMP_SPV, sizeof RT_GUIDE_VIEW_COMP_SPV, {kSampler, kSampler, kSampler, kSampler, kStorage}, 112, "guide picture"))
        return not_now(k, "its pipeline was not made");
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    if (!scene || !depth) return not_now(k, "no view of the scene's colour or depth");
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    full_barrier(cmd, "barrier (rt show: before the guide picture)");   // (the scene's colour and the guides, written before)
    {
        GprofSpan timed(cmd, "rt show: guide picture");
        Writes w;
        w.sampled(k.point, g.normal);
        w.sampled(k.point, g.albedo);
        w.sampled(k.point, g.specular);
        w.sampled(k.point, depth);
        w.stored(scene);
        static const float view_gamma = rt_guide::view_gamma_from(getenv("RX_VK_RT_VIEW_GAMMA")), white = rt_guide::detail_white_from(getenv("RX_VK_RT_VIEW_DETAIL"));
        struct {
            float inv_vp[16], eye[4];
            int32_t size[2];
            int32_t mode;
            float gain, f0_scale, gamma, range, pad;
        } pc{};
        static_assert(sizeof pc == 112, "rt_guide_view.comp's push constants");
        std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp), std::memcpy(pc.eye, v.eye, 12);
        pc.size[0] = static_cast<int32_t>(at.width), pc.size[1] = static_cast<int32_t>(at.height), pc.mode = view - kViewNormal;
        pc.gain = gain(), pc.f0_scale = rt_guide::kF0ViewScale, pc.gamma = view_gamma, pc.range = white * 0.017453292519943295f;
        w.run(cmd, k.guide, at.width, at.height, &pc, sizeof pc);
    }
    texture_written(color);   // (no reason: as above)
    full_barrier(cmd, "barrier (rt show: the guide picture)");
    k.drawn_frame = texture_frame_no(), k.why = nullptr;
    tell(k, view, color, at);
}

/// AO (mode 0) or the sun's visibility (mode 1) from the light mask (k.mu held)
void draw_term(VkCommandBuffer cmd, State& k, int view, Texture* color, const DrawTargets& at, const View& v) {
    if (!make_term(k)) return not_now(k, "its pipeline was not made");
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    const VkImageView mask = game_view(k, k.mask, VK_IMAGE_ASPECT_COLOR_BIT, k.mask_level, k.mask_layer);
    if (!scene || !depth || !mask) return not_now(k, "no view of the scene's colour, depth or the light mask");
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    full_barrier(cmd, "barrier (rt show: before the picture)");   // (the scene's colour and depth, the mask, drawn before)
    {
        GprofSpan timed(cmd, "rt show: AO or sun picture");
        Writes w;
        w.sampled(k.point, depth);
        w.sampled(k.point, mask);
        w.stored(scene);
        const struct { int32_t size[2]; int32_t mode; float gain; } pc{{static_cast<int32_t>(at.width), static_cast<int32_t>(at.height)},
                                                                       view == kViewAO ? 0 : 1, gain()};
        static_assert(sizeof pc == 16, "rt_show_term.comp's push constants");
        w.run(cmd, k.term, at.width, at.height, &pc, sizeof pc);
    }
    texture_written(color);   // (no reason: the lit draw that drew it noted its page map, under the ParLock or in the dry pass; this hook holds no ParLock)
    full_barrier(cmd, "barrier (rt show: the picture)");
    k.drawn_frame = texture_frame_no(), k.why = nullptr;
    tell(k, view, color, at);
}

/// The lamps' direct light with their traced shadows (k.mu held)
void draw_lamps(VkCommandBuffer cmd, State& k, Texture* color, const DrawTargets& at, const View& v) {
    if (!scene_supported()) return not_now(k, "the device does not trace");
    if (!make_lamps(k)) return not_now(k, "its pipeline was not made");
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, at.color_level[0], at.color_layer[0]);
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    if (!scene || !depth) return not_now(k, "no view of the scene's colour or depth");
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);   // (its builds are recorded here; it ends with a full barrier)
    if (!tlas) return not_now(k, "no top level this frame");
    const Lights list = rt::lights(cmd);   // (the frame's lamps, uploaded into cmd when they changed: outside a render pass)
    if (!list.buffer || !list.grid) return not_now(k, "the game's lamp list is not here (RX_VK_RT_LIGHTS=1)");
    const bool bits = scene_alpha();
    if (bits && (!hit::table() || !hit::bits())) return not_now(k, "the cut-outs' bits are not baked yet");
    const LampRules rules = lamp_rules();
    struct {
        float inv_vp[16], eye[4], bias[4], stop[4];
        int32_t size[2];
        uint32_t mask;
        int32_t flags;
    } pc{};
    static_assert(sizeof pc == 128, "rt_show_lamps.comp's push constants");
    std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp), std::memcpy(pc.eye, v.eye, 12);
    std::memcpy(pc.bias, rules.bias, sizeof pc.bias), std::memcpy(pc.stop, rules.stop, sizeof rules.stop);
    // (a list the game did not give this frame is the frame before's: the picture is black, as for a frame with no lamps)
    pc.stop[3] = list.frame == texture_frame_no() ? gain() : 0.0f;
    pc.size[0] = static_cast<int32_t>(at.width), pc.size[1] = static_cast<int32_t>(at.height);
    static const rt_show::LampFilter which = rt_show::lamp_filter_from(getenv("RX_VK_RT_SHOW_LAMPS"));   // (all, game or emitters)
    pc.mask = rules.mask | (emitters::panes_point() ? 0x100u : 0u), pc.flags = static_cast<int32_t>(rt_show::lamp_flags(rules.fairy, which, rules.marks != 0));
    full_barrier(cmd, "barrier (rt show: before the picture)");   // (the scene's colour and depth, drawn before)
    {
        GprofSpan timed(cmd, "rt show: lamps picture");
        Writes w;
        w.structure(tlas);
        w.sampled(k.point, depth);
        w.stored(scene);
        w.storage_buffer(list.buffer);
        w.storage_buffer(list.grid);   // (ours: the light grid)
        if (bits) w.storage_buffer(hit::table()), w.storage_buffer(hit::bits());
        w.run(cmd, k.lamps, at.width, at.height, &pc, sizeof pc);
    }
    texture_written(color);   // (no reason: as above)
    full_barrier(cmd, "barrier (rt show: the picture)");
    k.drawn_frame = texture_frame_no(), k.why = nullptr;
    tell(k, kViewLamps, color, at);
}

}  // namespace

void show_note_mask(const DrawTargets& at, uint64_t depth_gen) {
    if (view_drawn() == kViewOff) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    k.mask = at.n > 0 ? at.color[0] : nullptr, k.mask_level = at.color_level[0], k.mask_layer = at.color_layer[0];
    k.mask_frame = texture_frame_no(), k.depth_gen = depth_gen;
}

void show_after_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    const int which = view_drawn();
    if (which == kViewOff || p.key != kFog || hidden(mode(), opts.rt_shown)) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    if (k.drawn_frame == now) return;
    free_dead(k, now);
    Texture* color = at.n > 0 ? at.color[0] : nullptr;
    const View& v = view();
    if (!color || !color->image || !v.valid || v.frame != now || !v.depth || !v.depth->image || at.width != v.width || at.height != v.height)
        return not_now(k, "no view of this frame");
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT))
        return not_now(k, "the scene's colour is not a storage image of its format");
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return not_now(k, "no push descriptors");
    if (is_guide_view(which)) return draw_guide(cmd, k, which, color, at, v);   // (ours, not #727's: the guide buffers need no light mask)
    // (the depth the mask part works on, and the mask it wrote: this frame's, and no texture destroyed since the depth was taken)
    if (k.mask_frame != now || !k.mask || !k.mask->image || k.depth_gen != texture_destroy_generation() || k.mask->format != VK_FORMAT_R8G8B8A8_UNORM ||
        !(k.mask->usage & VK_IMAGE_USAGE_SAMPLED_BIT))
        return not_now(k, "the light mask is not this frame's");
    if (which == kViewLamps) draw_lamps(cmd, k, color, at, v);
    else draw_term(cmd, k, which, color, at, v);
}

}  // namespace mkwvk::rt
