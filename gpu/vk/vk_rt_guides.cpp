// The guide buffers (vk_rt_guides.h, rt_guide_policy.h, rt_guide_spirv.h, docs/ray-tracing.md, Guide buffers). The game's lit fragment programs are given stores of the shading normal, the
// roughness, the diffuse albedo and F0 beside their colour, into three storage images of the scene's size, by a SPIR-V patch (rt_guide_spirv.h) made where the programs' modules are made
// (vk_progcache.cpp, after global illumination's, the reflections' and the lamp shadows' patches: a module can carry all four). The images are a descriptor set of ours, the one after the
// sets those take (vk_draw.cpp ensure_layout, one line); a lit draw binds it with the images, or with a scratch set of one-texel images when it is a draw the guides must not take.
//
// WHY STORAGE IMAGES AND NOT EXTRA COLOUR ATTACHMENTS. The design study (work/rt/research/design-guide-buffers.md section 2a) asked for extra colour attachments on the lit draws. In this replay
// that is every place that knows a draw's targets: Targets (vk_draw.cpp) is built of the game's own textures and a pass's identity, its barriers, the pipeline key, the prepared
// pipelines' records on disk, the clears and the temporal chain's copies all count `at.n` attachments of Texture objects, in some sixty places; a draw into the scene with the extra
// attachments would need a write mask of 0 on all of them for every program that is not patched, and the prepared pipelines of an existing cache would all miss. The refl patch's debug
// build already stores into an image from the lit programs, and a descriptor set with its own hooks is the way global illumination, the reflections and the lamp shadows go in. The costs
// the other way: the stores are not ordered against the colour by the rasterizer (the module is given early fragment tests, and the lit draws test EQUAL after the pre-pass and write no
// depth, so a pixel is stored by the fragment that is drawn; two coplanar surfaces may race), and a blended draw (water, glass, translucents) must not write: it binds the scratch set.
//
// THE FRAME. At the first lit draw of a patched program into the scene's colour (the target most such draws of the frame before went into: rt_lamps_policy.h SceneVotes), outside a render
// pass: the images are made for the scene's size when they are not (the pass is ended; a resize makes new ones and lets the old go), cleared to 0 (a pixel no patched program writes is "no
// guide": nothing is last frame's), and a barrier. From there each patched lit draw into the scene binds the real set (unless it blends); any other draw of a patched program binds the
// scratch set, whose stores land in one texel nobody reads (the patch holds the store's place inside the image's size).
//
// SWITCH. RX_VK_RT_GUIDES=<0|1>: unset, on when the lantern lights' deferred way is wanted (RX_VK_RT_DI_WAY is not `inject`). Off: no module is patched, no set made, each hook is one load.
// STATUS LINE every 600 frames: `vk: rt guides:` (rt_guide_policy.h status_line).
#include "vk_rt_guides.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rt_di_policy.h"
#include "rt_guide_policy.h"
#include "rt_guide_spirv.h"
#include "rt_lamps_policy.h"   // (SceneVotes)
#include "vk_menu.h"
#include "vk_rt_di.h"          // (the deferred pass at the fog's composite)
#include "vk_rt_path.h"        // (the path-traced mode: its pass at the fog's composite, ahead of the lantern lights')
#include "vk_shader.h"
#include "vk_texture.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;   // (the fog's composite: the opaque scene is lit before its first draw; the deferred pass runs just before it)
constexpr uint32_t kLogEvery = 600, kSets = 16;
constexpr int kReasons = static_cast<int>(rt_guide_spirv::Reason::kCount);
constexpr VkFormat kFormats[rt_guide::kBindings] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B10G11R11_UFLOAT_PACK32};   // (the fourth: the emission guide's, the scene's own colour format)

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;
};
struct Set3 {
    Image image[rt_guide::kBindings];
};

struct State {
    std::mutex mu;
    bool tried = false, ready = false, images_ok = true;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    // (the late layers' marker, for the path-traced mode: a blended draw of a lit program binds a set whose F0-and-flags image is this one, so its stores mark the pixels it touches; Images::mark)
    Image mark, mark_surface, mark_writing;   // (mark_writing: the same for the depth-writing alpha layers, class 2)   // (mark_surface: the same for the blended lit draws that are surface layers (rt_guide::surface_layer), a marker of their own so that the late rule can tell them from effects)
    VkDescriptorSet set_mark = VK_NULL_HANDLE, ring_mark[kSets]{}, set_mark_surface = VK_NULL_HANDLE, ring_mark_surface[kSets]{}, set_mark_writing = VK_NULL_HANDLE, ring_mark_writing[kSets]{};
    VkDescriptorSet set_none = VK_NULL_HANDLE, set_real = VK_NULL_HANDLE, ring[kSets]{};   // (the images' set is the next of a ring when the images are made again: a resize)
    uint32_t turn = 0;
    std::map<uint64_t, uint32_t> sets_made;   // (ours: the image sets made since the start, by scene size: one each when the guides follow the main scene alone)
    uint64_t layer_real = 0;   // (ours: the draws of surface layers (class 1) that stored into the real guides, since the start)
    std::mutex mu_no_diffuse;   // (ours: the programs the patch found no diffuse environment lookup in)
    std::unordered_set<uint64_t> no_diffuse;
    std::mutex mu_programs;   // (ours: the blended lit draws by program and class since the last report)
    std::unordered_map<uint64_t, std::array<uint32_t, 2>> programs;
    Set3 none, real;                       // (the scratch images of one texel; the scene's size)
    uint32_t width = 0, height = 0;        // (the scene's size the real images are made for)
    std::vector<std::pair<Image, uint64_t>> dead;   // (images of another size, and the frame they were let go at)
    // the frame
    uint64_t frame = ~0ull, cleared_frame = ~0ull;
    Texture* scene = nullptr;              // (the scene's colour target: where most of the frame before's patched lit draws went)
    uint32_t scene_id = 0;
    rt_lamps::SceneVotes votes;
    uint32_t with = 0, none_set = 0, without = 0;   // (this frame's lit draws: real set, scratch set, a program of another part's patch with no guides)
    uint32_t last_with = 0, last_none = 0, last_without = 0;
    uint32_t frames = 0;
    // the patch's counts
    std::atomic<int64_t> modules{0}, full{0}, shading{0}, unpatched{0}, order_guess{0}, material_f0{0}, f0_approx{0};
    std::atomic<int64_t> refused[kReasons]{};
    std::atomic<int64_t> told_sets{0};
    // (ours: the emission guide, rt_guide_emission.h: the programs whose module stores its emission term, and why the others (lit programs with the guides) do not)
    std::mutex mu_emission;
    std::unordered_set<uint64_t> emission_programs;
    std::unordered_map<uint64_t, uint8_t> emission_refused;   // (program -> rt_guide_emission::Why)
    std::atomic<int64_t> emission_ok{0};
    std::atomic<int64_t> emission_why[static_cast<int>(rt_guide_emission::Why::kCount)]{};
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid && v.frame == texture_frame_no() && at.width == v.width && at.height == v.height;
}

/// The lit programs' set of ours (k.mu held): three storage images for the fragment stage, made on its own, as a program's layout may be made before any draw
bool make_set_layout(State& k) {
    if (k.set_layout) return true;
    VkDescriptorSetLayoutBinding b[rt_guide::kBindings];
    for (uint32_t i = 0; i < rt_guide::kBindings; i++) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = rt_guide::kBindings, li.pBindings = b;
    return vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.set_layout) == VK_SUCCESS;
}

/// An image of ours: storage and sampled, in the general layout from the start, cleared to 0 (vk_rt_di.cpp make_image's way)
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
void let_go(State& k, Set3& s) {
    for (Image& im : s.image) {
        if (im.image) k.dead.push_back({im, texture_frame_no()});
        im = Image{};
    }
}

/// A set of ours written with three images
void write_set(VkDescriptorSet set, const Set3& s) {
    VkDescriptorImageInfo info[rt_guide::kBindings];
    VkWriteDescriptorSet w[rt_guide::kBindings]{};
    for (uint32_t i = 0; i < rt_guide::kBindings; i++) {
        info[i] = {VK_NULL_HANDLE, s.image[i].view, VK_IMAGE_LAYOUT_GENERAL};
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1, w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w[i].pImageInfo = &info[i];
    }
    vkUpdateDescriptorSets(dev.device, rt_guide::kBindings, w, 0, nullptr);
}

/// The pool, and the scratch images and their set (k.mu held; commands are recorded into cmd, outside a render pass)
bool make_once(VkCommandBuffer cmd, State& k) {
    if (k.tried) return k.ready;
    k.tried = true;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_set_layout(k)) return logf("vk: rt guides: the set layout was not made: off"), false;
    const uint32_t sets = 4 * kSets + 1;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets * rt_guide::kBindings};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = sets, pc.poolSizeCount = 1, pc.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev.device, &pc, nullptr, &k.pool) != VK_SUCCESS) return logf("vk: rt guides: no descriptor pool: off"), false;
    VkDescriptorSetLayout layouts[4 * kSets + 1];
    VkDescriptorSet made[4 * kSets + 1]{};
    for (VkDescriptorSetLayout& l : layouts) l = k.set_layout;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = k.pool, ai.descriptorSetCount = sets, ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(dev.device, &ai, made) != VK_SUCCESS) return logf("vk: rt guides: no descriptor sets: off"), false;
    k.set_none = made[4 * kSets];
    for (uint32_t i = 0; i < kSets; i++) k.ring[i] = made[i], k.ring_mark[i] = made[kSets + i], k.ring_mark_surface[i] = made[2 * kSets + i], k.ring_mark_writing[i] = made[3 * kSets + i];
    for (uint32_t i = 0; i < rt_guide::kBindings; i++)
        if (!make_image(cmd, k.none.image[i], kFormats[i], 1, 1)) return logf("vk: rt guides: the scratch images were not made: off"), false;
    write_set(k.set_none, k.none);
    logf("vk: rt guides: on: the lit programs store the shading normal and roughness (RGBA16F), the albedo (RGBA8) and F0 with its flags (RGBA8) into images of the scene's size; "
         "%lld of %lld fragment modules patched so far; device limit of %u bound sets",
         static_cast<long long>(k.full.load() + k.shading.load()), static_cast<long long>(k.modules.load()), dev.props.limits.maxBoundDescriptorSets);
    return k.ready = true;
}

/// This frame's images, made and cleared (k.mu held), before the first lit draw into the scene that has the patch; false: none this frame (the lit draws then bind the scratch set)
bool prepare(VkCommandBuffer cmd, State& k) {
    const View& v = view();
    if (!v.valid || v.frame != texture_frame_no() || v.width < 64 || v.height < 64 || !k.images_ok) return false;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (k.width != v.width || k.height != v.height || !k.set_real) {
        let_go(k, k.real);
        if (k.mark.image) k.dead.push_back({k.mark, texture_frame_no()});
        if (k.mark_surface.image) k.dead.push_back({k.mark_surface, texture_frame_no()});
        if (k.mark_writing.image) k.dead.push_back({k.mark_writing, texture_frame_no()});
        k.mark = Image{}, k.mark_surface = Image{}, k.mark_writing = Image{};
        k.width = k.height = 0, k.set_real = k.set_mark = k.set_mark_surface = k.set_mark_writing = VK_NULL_HANDLE;
        bool ok = true;
        for (uint32_t i = 0; i < rt_guide::kBindings && ok; i++) ok = make_image(cmd, k.real.image[i], kFormats[i], v.width, v.height);
        ok = ok && make_image(cmd, k.mark, kFormats[2], v.width, v.height) && make_image(cmd, k.mark_surface, kFormats[2], v.width, v.height) && make_image(cmd, k.mark_writing, kFormats[2], v.width, v.height);
        if (!ok) {
            let_go(k, k.real);
            if (k.mark.image) k.dead.push_back({k.mark, texture_frame_no()});
            if (k.mark_surface.image) k.dead.push_back({k.mark_surface, texture_frame_no()});
            if (k.mark_writing.image) k.dead.push_back({k.mark_writing, texture_frame_no()});
            k.mark = Image{}, k.mark_surface = Image{}, k.mark_writing = Image{};
            k.images_ok = false;
            return logf("vk: rt guides: the images were not made (%ux%u): the lit draws bind the scratch set", v.width, v.height), false;
        }
        const uint32_t turn = k.turn++ % kSets;
        k.set_real = k.ring[turn];   // (the next of 16: the one before may be in a recording still; a resize is not 16 times in a few frames)
        write_set(k.set_real, k.real);
        Set3 marked;   // (the scratch images but for the F0-and-flags one: the marker)
        marked.image[0] = k.none.image[0], marked.image[1] = k.none.image[1], marked.image[2] = k.mark, marked.image[3] = k.none.image[3];   // (the emission guide's scratch: a blended draw's emission is not stored)
        k.set_mark = k.ring_mark[turn];
        write_set(k.set_mark, marked);
        Set3 marked_surface = marked;   // (ours: the same but for the marker of the surface layers)
        marked_surface.image[2] = k.mark_surface;
        k.set_mark_surface = k.ring_mark_surface[turn];
        write_set(k.set_mark_surface, marked_surface);
        Set3 marked_writing = marked;
        marked_writing.image[2] = k.mark_writing;
        k.set_mark_writing = k.ring_mark_writing[turn];
        write_set(k.set_mark_writing, marked_writing);
        k.width = v.width, k.height = v.height;
        k.sets_made[(static_cast<uint64_t>(v.width) << 32) | v.height]++;
        logf("vk: rt guides: images for a scene of %ux%u: normal and roughness RGBA16F, albedo RGBA8, F0 and flags RGBA8", v.width, v.height);
    } else {
        // (every pixel is "no guide" until a patched program writes it: nothing is the frame before's)
        const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 0.0f}};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        full_barrier(cmd, "barrier (rt guides: before the clear)");   // (what the last frame's consumers read)
        for (const Image& im : k.real.image) vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
        vkCmdClearColorImage(cmd, k.mark.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
        vkCmdClearColorImage(cmd, k.mark_surface.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
        vkCmdClearColorImage(cmd, k.mark_writing.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
    }
    full_barrier(cmd, "barrier (rt guides: the images cleared)");   // (the lit draws store into them)
    return true;
}

void count_modules(State& k, uint32_t flags) {
    namespace pol = mkwvk::rt_guide;
    if (flags & pol::kFlagAlbedo) k.full++;
    else k.shading++;
    if (flags & pol::kFlagOrderGuess) k.order_guess++;
    if (!(flags & pol::kFlagF0Fixed)) (flags & pol::kFlagF0Read ? k.material_f0 : k.f0_approx)++;
}

std::string refusals(const State& k) {
    std::string s;
    char t[96];
    for (int i = 1; i < kReasons; i++) {
        const long long n = k.refused[i].load();
        if (!n) continue;
        std::snprintf(t, sizeof t, "%s%s: %lld", s.empty() ? "" : ", ", rt_guide_spirv::reason_text(static_cast<rt_guide_spirv::Reason>(i)), n);
        s += t;
    }
    return s;
}

/// The frame's counts (k.mu held)
void new_frame(State& k, uint64_t now) {
    k.last_with = k.with, k.last_none = k.none_set, k.last_without = k.without;
    k.frame = now;
    if (const rt_lamps::SceneVotes::Vote* best = k.votes.best()) k.scene = static_cast<Texture*>(best->target), k.scene_id = best->id;
    k.votes = {};
    k.with = k.none_set = k.without = 0;
    free_dead(k);
}

}  // namespace

namespace guides {

bool on() {
    static const bool v = [] {
        if (!rt::on()) return false;
        const rt_guide::Ask ask = rt_guide::ask_from(getenv("RX_VK_RT_DI_WAY"));
        const bool consumer = ((mode() & kDI) != 0 && rt_guide::deferred_wanted(ask)) || (mode() & kPath) != 0;   // (the path-traced mode is a consumer too)
        return rt_guide::guides_from(getenv("RX_VK_RT_GUIDES"), consumer);
    }();
    return v;
}

Images frame_images() {
    State& k = st();
    std::lock_guard lk(k.mu);
    Images im;
    if (k.cleared_frame != texture_frame_no() || !k.set_real) return im;
    im.valid = true, im.width = k.width, im.height = k.height;
    im.normal_image = k.real.image[0].image, im.albedo_image = k.real.image[1].image, im.specular_image = k.real.image[2].image;
    im.normal = k.real.image[0].view, im.albedo = k.real.image[1].view, im.specular = k.real.image[2].view;
    im.emission_image = k.real.image[3].image, im.emission = k.real.image[3].view;   // (ours: the emission guide)
    im.mark = k.mark.view, im.mark_image = k.mark.image, im.mark_surface = k.mark_surface.view, im.mark_writing = k.mark_writing.view;
    return im;
}

}  // namespace guides

bool guides_on() { return guides::on(); }

uint64_t guides_layer_real() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return k.layer_real;
}

std::string guides_sets_made() {
    State& k = st();
    std::lock_guard lk(k.mu);
    std::string out;
    char b[48];
    for (const auto& [key, n] : k.sets_made) {
        std::snprintf(b, sizeof b, "%s%ux%u %u", out.empty() ? "" : ", ", static_cast<unsigned>(key >> 32), static_cast<unsigned>(key & 0xffffffffu), n);
        out += b;
    }
    return out;
}

bool guides_emission_program(uint64_t key, std::string* why) {
    State& k = st();
    std::lock_guard lk(k.mu_emission);
    if (k.emission_programs.count(key)) return true;
    if (why) {
        const auto r = k.emission_refused.find(key);
        *why = r == k.emission_refused.end() ? "" : rt_guide_emission::why_text(static_cast<rt_guide_emission::Why>(r->second));
    }
    return false;
}

std::string guides_emission_summary() {
    State& k = st();
    std::string out;
    char t[128];
    std::snprintf(t, sizeof t, "stores its emission term: %lld", static_cast<long long>(k.emission_ok.load()));
    out = t;
    for (int i = 1; i < static_cast<int>(rt_guide_emission::Why::kCount); i++) {
        const long long n = k.emission_why[i].load();
        if (!n) continue;
        std::snprintf(t, sizeof t, ", %s: %lld", rt_guide_emission::why_text(static_cast<rt_guide_emission::Why>(i)), n);
        out += t;
    }
    return out;
}

bool guides_no_diffuse(uint64_t key) {
    State& k = st();
    std::lock_guard lk(k.mu_no_diffuse);
    return k.no_diffuse.count(key) != 0;
}

// ---- the way out: the lit programs' fragment modules, their set, and what is bound there ------------------------------------

uint32_t guides_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi, uint32_t refl_set, uint32_t lamp_set, uint64_t key) {
    if (!guides::on()) return 0;
    State& k = st();
    const uint32_t set = rt_guide::set_index(after_gi, refl_set, lamp_set);
    // (a program needs sets 0 .. set: the device's limit is at least 4, and the four other parts and ours with the game's own are five: a device with fewer leaves a program that
    // would need more as it is, and says so once)
    if (!rt_guide::sets_fit(set, dev.props.limits.maxBoundDescriptorSets)) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            logf("vk: rt guides: a lit program would need %u descriptor sets and this device binds %u: those programs get no guides", set + 1, dev.props.limits.maxBoundDescriptorSets);
        return 0;
    }
    if (!dev.features.fragmentStoresAndAtomics) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) logf("vk: rt guides: the device has no stores from fragment shaders: off");
        return 0;
    }
    k.modules++;
    std::vector<uint32_t> out;
    rt_guide_spirv::Result r;
    if (!rt_guide_spirv::patch(spirv, out, set, r)) {
        if (r.why != rt_guide_spirv::Reason::kNoSpecular) k.unpatched++;   // (a module with no specular lookup is no lit program: not counted as one with no guides)
        if (key && r.why == rt_guide_spirv::Reason::kNoNormal) {
            std::lock_guard nl(k.mu_no_diffuse);
            k.no_diffuse.insert(key);
        }
        if (key && r.why != rt_guide_spirv::Reason::kNoSpecular) {   // (ours: which program keeps no guide stores, and why, once each: the census names the ones that remain)
            static std::mutex told_mu;
            static std::unordered_set<uint64_t> told;
            std::lock_guard tl(told_mu);
            if (told.insert(key).second) logf("vk: rt guides: program %016llx keeps no guide stores: %s", static_cast<unsigned long long>(key), rt_guide_spirv::reason_text(r.why));
        }
        k.refused[static_cast<int>(r.why)]++;
        return 0;
    }
    spirv.swap(out);
    count_modules(k, r.flags);
    {   // (ours: the emission guide's verdict for this module, by program for the emitters' census)
        const int w = static_cast<int>(r.emission ? rt_guide_emission::Why::kFound : r.emission_why);
        k.emission_why[w]++;
        if (key) {
            std::lock_guard el(k.mu_emission);
            if (r.emission) k.emission_programs.insert(key), k.emission_ok++;
            else k.emission_refused[key] = static_cast<uint8_t>(r.emission_why);
        }
    }
    const int64_t n = k.full.load() + k.shading.load();
    static std::atomic<bool> told_pipelines{false};
    if (!told_pipelines.exchange(true))
        logf("vk: rt guides: the guides change the module of every lit program, so all the lit pipelines are made again (the pipeline cache is keyed by the shader's own code, so patched and unpatched ones never mix, "
             "and switching RX_VK_RT_GUIDES back and forth makes each set once). On the first start with them, with the default pipeline loading (RX_VK_LOAD not start), the lit objects are drawn only as their "
             "pipelines are ready: for about a minute the picture has holes where the game's sky shows through, and they fill in; RX_VK_LOAD=start prepares them before the title instead (a long 'Preparing shaders').");
    if (n == 1 || n == 100 || n % 4000 == 0)
        logf("vk: rt guides: the stores added to %lld fragment modules (of %lld read from the program cache), set %u; %lld with the normal and roughness only; left alone: %s", static_cast<long long>(n),
             static_cast<long long>(k.modules.load()), set, static_cast<long long>(k.shading.load()), refusals(k).c_str());
    return set;
}

VkDescriptorSetLayout guides_set_layout() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return make_set_layout(k) ? k.set_layout : VK_NULL_HANDLE;
}

void guides_bind_set(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawTargets& at) {
    State& k = st();
    // (no lock: set_none is made before the first draw is recorded (guides_before_draw), and the frame's flags are the recording thread's own)
    VkDescriptorSet set = k.set_none;
    if (!set) return;
    if (scene_sized(at)) {
        if (k.cleared_frame == texture_frame_no() && k.set_real && at.color[0] == k.scene && at.color[0]->id == k.scene_id && !(s.color.blend_en & 1u)) set = k.set_real, k.with++;
        else if (k.cleared_frame == texture_frame_no() && k.set_mark && at.color[0] == k.scene && at.color[0]->id == k.scene_id)
        {   // (ours: a blended lit draw's class for the late rule (rt_guide_policy.h surface_class): a decal marks its pixels in the surface marker, a depth-writing alpha layer in the writing marker, an effect in the plain one; the draws are counted by program)
            const int mode = path::late_surface();
            const uint32_t cls = mode > 0 ? rt_guide::surface_class(s.ds.dt, s.ds.dw, s.blend[0].src_rgb, s.blend[0].dst_rgb) : 0u;
            // (ours: a surface layer of class 1 (a terrain blend, a decal: depth tested, not written, the standard alpha) is the surface the game shows where it lies: its stores go into the real guides, over the opaque draw's under it, and the late rule leaves those pixels to the mode (their guide changed after the copy: lateguide). Before, its stores went to the marker alone and the guides kept the surface UNDER it, which the mode lit (Hyrule Field's path: the dark violet) while the game shows the layer's brown; `layerguides=0` brings the marker back)
            const int layer_real = path::layer_guides();
            set = (cls == 1u && layer_real >= 1) || (cls == 2u && layer_real >= 2) ? k.set_real : k.set_mark_surface && cls == 1u ? k.set_mark_surface : k.set_mark_writing && cls == 2u && mode >= 2 ? k.set_mark_writing : k.set_mark;
            if (cls != 0u && set == k.set_real) k.layer_real++;
            k.none_set++;
            if (cls != 0u) {
                std::lock_guard lk(k.mu_programs);
                k.programs[p.key][cls - 1]++;
            }
        }
        else k.none_set++;
    }
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, p.rt_guide, 1, &set, 0, nullptr);
}

bool guides_store(const NvnState& s, const Program& p, const DrawTargets& at) {
    State& k = st();
    return p.rt_guide && k.set_real && scene_sized(at) && k.cleared_frame == texture_frame_no() && at.color[0] == k.scene && at.color[0]->id == k.scene_id && !(s.color.blend_en & 1u);
}

/// Before a draw is recorded (the pass may be open: ended here when something is recorded). The images are made and cleared before the first patched lit draw into the scene; the
/// fog's composite is where the deferred lantern lights go in
void guides_before_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    if (!guides::on()) return;
    path::after_draw(cmd, p, at);   // (ours: the path-traced mode measures the fog's effect at the first draw into the scene after the composite)
    path::before_late_draw(cmd, p, at);   // (ours: and copies the scene's colour before the first late draw, and probes the late draws)
    const bool fog = p.key == kFog;
    if (!p.rt_guide && !fog && !p.rt_gi && !p.rt_refl && !p.rt_lamp) return;
    State& k = st();
    {
        std::lock_guard lk(k.mu);
        const uint64_t now = texture_frame_no();
        if (k.frame != now) new_frame(k, now);
        if (!p.rt_guide) {
            if (!fog && scene_sized(at) && at.color[0] == k.scene && at.color[0]->id == k.scene_id) k.without++;   // (a program the other parts patched, with no guides)
        } else if (make_once(cmd, k) && scene_sized(at)) {
            k.votes.count(at.color[0], at.color[0]->id);
            if (at.color[0] == k.scene && at.color[0]->id == k.scene_id && k.cleared_frame != now && prepare(cmd, k)) k.cleared_frame = now;
        }
        if (!fog) return;
    }
    // (the fog's composite into the scene: the opaque world is lit; the lantern lights' deferred pass, with this frame's guides, before it. The lock is not held: it asks for the images)
    if (!scene_sized(at) || at.color[0] != k.scene || at.color[0]->id != k.scene_id) return;
    const guides::Images im = guides::frame_images();
    path::at_fog(cmd, at, im);   // (the path-traced mode's pass first: the lantern lights' deferred pass adds on top of its picture)
    di::deferred_at_fog(cmd, at, im);
}

/// Once a frame, at the game's present (vk_rt_di.cpp present, which gi_present calls): the status line every 600 frames
void guides_present() {
    if (!guides::on()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    if (++k.frames < kLogEvery) return;
    k.frames = 0;
    rt_guide::Counts c;
    c.modules = k.modules.load(), c.full = k.full.load(), c.shading = k.shading.load(), c.none = k.unpatched.load(), c.order_guess = k.order_guess.load(), c.material_f0 = k.material_f0.load();
    logf("%s", rt_guide::status_line(true, k.width, k.height, c, refusals(k), k.last_with, k.last_none, k.last_without).c_str());
}

}  // namespace mkwvk::rt

namespace mkwvk::rt::guides {
/// (ours) The blended lit draws since the last call, by program and class (a decal: depth tested, not written; a depth-writing alpha layer), most draws first, as a text; "" when there were none
std::string surface_programs() {
    State& k = st();
    std::vector<std::pair<uint64_t, std::array<uint32_t, 2>>> list;
    {
        std::lock_guard lk(k.mu_programs);
        list.assign(k.programs.begin(), k.programs.end());
        k.programs.clear();
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.second[0] + a.second[1] > b.second[0] + b.second[1]; });
    std::string out;
    for (size_t i = 0; i < std::min<size_t>(list.size(), 8); i++) {
        char b[100];
        std::snprintf(b, sizeof b, "%s%016llx %u draws as a decal, %u as a depth-writing layer", i ? "; " : "", static_cast<unsigned long long>(list[i].first), list[i].second[0], list[i].second[1]);
        out += b;
    }
    return out;
}
}  // namespace mkwvk::rt::guides
