// The path-traced mode's denoiser plug-in (vk_rt_nrd.h, rt_nrd_policy.h, rt_nrd_shim.h, shaders/rt_nrd_front.comp, rt_nrd_back.comp, docs/ray-tracing.md, Path-traced mode, the plug-in). Ours, not #727's.
//
// THE SPLIT. A production denoiser's library is under a licence this tree cannot take in (not a line of it, no shader, no binary, is here). It lives in a DLL built outside the tree (the shim, a plain C interface:
// rt_nrd_shim.h, which is ours): the DLL says what the denoiser is made of (its compute shaders as SPIR-V, the images it keeps, its two samplers, its constant block) and gives each frame's dispatches; this file
// makes the Vulkan pipelines, images and descriptor writes from that and records them. Without the DLL nothing here runs and the mode's own denoiser (denoise=1) does.
//
// A FRAME. front pass (rt_nrd_front.comp: the trace pass's two signals, the guides, the depth and the camera's two frames into the plug-in's inputs) -> the plug-in's dispatches (each: its pipeline, a push
// of its images at the bindings the layout names, its constants in a slot of a ring bound with a dynamic offset) -> back pass (rt_nrd_back.comp: the albedos back, into the scene's colour). Every image is in the
// general layout and a full barrier follows each pass: the plug-in's seven dispatches a frame are small against the trace pass's.
#include "vk_rt_nrd.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <dlfcn.h>
#endif

#include "rt_nrd_policy.h"
#include "vk_gprof.h"
#include "vk_paths.h"
#include "vk_texture.h"

#include "shaders/rt_nrd_back_comp_spv.h"
#include "shaders/rt_nrd_front_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::nrd {
namespace {

namespace pol = mkwvk::rt_nrd;

constexpr uint32_t kSlots = 8, kBlockSlot = 512, kRingAlign = 256;   // (frames in flight the rings hold; a frame's block of the front and back passes; the constants' slots)
constexpr const char* kFile =
#ifdef _WIN32
    "longshot_nrd.dll";
#else
    "liblongshot_nrd.so";
#endif

struct Img {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView read = VK_NULL_HANDLE, write = VK_NULL_HANDLE;   // (the same view unless the image is viewed as another format to be read)
    uint64_t bytes = 0;
};
struct Pipe {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout images = VK_NULL_HANDLE;
};
/// The block of the front and back passes (rt_nrd_front.comp NrdFrame, std140, row major)
struct Block {
    float inv_view_proj[16], vp[16], vp_prev[16];
    float vz[4], vz_prev[4], eye[4];
    int32_t size[4];
    float hit[4];
    int32_t scale[4];
};
static_assert(sizeof(Block) == 288 && sizeof(Block) <= kBlockSlot, "rt_nrd_front.comp's block");

struct Api {
    lsnrd_abi_fn abi = nullptr;
    lsnrd_library_fn library = nullptr;
    lsnrd_create_fn create = nullptr;
    lsnrd_destroy_fn destroy = nullptr;
    lsnrd_layout_fn layout = nullptr;
    lsnrd_defaults_fn defaults = nullptr;
    lsnrd_run_fn run = nullptr;
};

struct State {
    std::mutex mu;
    pol::Params params = pol::from_env();
    // the DLL
    bool tried_load = false, loaded = false, failed = false;
    std::string why_not;
    Api api;
    lsnrd_library_info info{};
    std::string path;
    // the instance and what is made of it, for one size
    lsnrd_instance* inst = nullptr;
    const lsnrd_layout* layout = nullptr;
    uint32_t width = 0, height = 0;
    bool ready = false, told_ready = false, statics = false;   // (statics: the pipelines, samplers, sets and rings are made)
    std::vector<Pipe> pipes;
    VkDescriptorSetLayout constants_layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet constants_set = VK_NULL_HANDLE;
    VkSampler samplers[2]{};
    VkBuffer blocks = VK_NULL_HANDLE, constants = VK_NULL_HANDLE;
    VmaAllocation blocks_memory = nullptr, constants_memory = nullptr;
    uint8_t* blocks_at = nullptr;
    uint8_t* constants_at = nullptr;
    uint32_t constant_slot_bytes = 0, constant_slots = 0;
    Pipe front, back;
    VkSampler point = VK_NULL_HANDLE;
    std::vector<Img> permanent, transient;
    Img motion, normal, view_z, diffuse_in, specular_in, diffuse_out, specular_out, validation;
    bool with_validation = false;
    lsnrd_settings settings{};
    lsnrd_frame frame_defaults{};
    // the frame before's camera (the front pass's previous matrices and the plug-in's)
    bool have_last = false;
    uint64_t last_frame = 0, nrd_frames = 0;
    float last_vp[16]{}, last_vz[4]{}, last_view[16]{}, last_proj_col[16]{}, last_jitter[2]{}, last_sample_jitter[2]{};
    // images and views let go wait for their frames to pass
    std::vector<std::pair<Img, uint64_t>> dead;
    // the pipelines, layouts, samplers, pool and rings let go wait the same frames (command buffers of the last frames use them)
    struct Statics {
        std::vector<Pipe> pipes;
        Pipe front, back;
        VkDescriptorSetLayout constants_layout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkSampler samplers[2]{}, point = VK_NULL_HANDLE;
        VkBuffer blocks = VK_NULL_HANDLE, constants = VK_NULL_HANDLE;
        VmaAllocation blocks_memory = nullptr, constants_memory = nullptr;
    };
    std::vector<std::pair<Statics, uint64_t>> dead_statics;
    uint32_t retries = 0;   // (nrdretry words acted on: the mode's side reads it to say a refusal again)
    uint32_t made = 0, freed = 0;
    uint64_t bytes_live = 0, bytes_pending = 0;
    uint32_t idle = 0;
    // for the status line
    uint32_t last_dispatches = 0;
    double build_ms = 0.0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

// ---- the DLL ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
std::vector<std::string> dll_places() {
    std::vector<std::string> d;
    if (const char* e = getenv("RX_VK_RT_NRD_DLL"); e && *e) {
        std::string s = e;
#ifdef _WIN32
        char full[MAX_PATH];
        const DWORD n = GetFullPathNameA(e, MAX_PATH, full, nullptr);   // (a relative path is refused by the loader's search flags)
        if (n && n < MAX_PATH) s.assign(full, n);
#endif
        d.push_back(s);
        return d;   // (named: only that)
    }
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (n && n < MAX_PATH) {
        std::string s(exe, n);
        d.push_back(s.substr(0, s.find_last_of("\\/") + 1) + kFile);
    }
    n = game_module_path(exe, MAX_PATH);
    if (n && n < MAX_PATH) {
        std::string s(exe, n);
        s = s.substr(0, s.find_last_of("\\/") + 1) + kFile;
        if (d.empty() || d.back() != s) d.push_back(s);
    }
    return d;
}
void* symbol(void* lib, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
#else
    return dlsym(lib, name);
#endif
}
/// The DLL, once (k.mu held): false when it is not there or not ours
bool load_dll(State& k) {
    if (k.tried_load) return k.loaded;
    k.tried_load = true;
    void* lib = nullptr;
    std::string where;
    for (const std::string& path : dll_places()) {
        where += (where.empty() ? "" : ", ") + path;
#ifdef _WIN32
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        lib = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!lib) logf("vk: rt nrd: %s is there but was not loaded (Windows error %lu)", path.c_str(), static_cast<unsigned long>(GetLastError()));
#else
        lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) continue;
#endif
        if (lib) {
            k.path = path;
            break;
        }
    }
    if (!lib) {
        k.why_not = "no " + std::string(kFile) + " in " + (where.empty() ? "the game's folders" : where);
        logf("vk: rt nrd: the denoiser plug-in is not there (%s): denoise=2 runs the mode's own denoiser (docs/ray-tracing.md, Path-traced mode, the plug-in, says how to make it)", k.why_not.c_str());
        return false;
    }
    Api& a = k.api;
    a.abi = reinterpret_cast<lsnrd_abi_fn>(symbol(lib, "lsnrd_abi"));
    a.library = reinterpret_cast<lsnrd_library_fn>(symbol(lib, "lsnrd_library"));
    a.create = reinterpret_cast<lsnrd_create_fn>(symbol(lib, "lsnrd_create"));
    a.destroy = reinterpret_cast<lsnrd_destroy_fn>(symbol(lib, "lsnrd_destroy"));
    a.layout = reinterpret_cast<lsnrd_layout_fn>(symbol(lib, "lsnrd_layout_of"));
    a.defaults = reinterpret_cast<lsnrd_defaults_fn>(symbol(lib, "lsnrd_defaults"));
    a.run = reinterpret_cast<lsnrd_run_fn>(symbol(lib, "lsnrd_run_frame"));
    if (!a.abi || !a.library || !a.create || !a.destroy || !a.layout || !a.defaults || !a.run) {
        k.why_not = k.path + " does not have the plug-in's entry points";
        logf("vk: rt nrd: %s: not the denoiser plug-in (its entry points are missing): denoise=2 runs the mode's own denoiser", k.path.c_str());
        return false;
    }
    if (a.abi() != LSNRD_ABI || a.library(&k.info) != 0) {
        k.why_not = k.path + " is of another interface version";
        logf("vk: rt nrd: %s is version %u of the plug-in's interface, this build takes %u: denoise=2 runs the mode's own denoiser", k.path.c_str(), a.abi(), LSNRD_ABI);
        return false;
    }
    k.loaded = true;
    logf("vk: rt nrd: the denoiser plug-in: %s (%s)", k.path.c_str(), k.info.text);
    return true;
}

// ---- Vulkan objects ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------
VkFormat vk_format(uint32_t f) {
    switch (f) {
        case LSNRD_FMT_R8_UNORM: return VK_FORMAT_R8_UNORM;
        case LSNRD_FMT_R8_SNORM: return VK_FORMAT_R8_SNORM;
        case LSNRD_FMT_R8_UINT: return VK_FORMAT_R8_UINT;
        case LSNRD_FMT_R8_SINT: return VK_FORMAT_R8_SINT;
        case LSNRD_FMT_RG8_UNORM: return VK_FORMAT_R8G8_UNORM;
        case LSNRD_FMT_RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
        case LSNRD_FMT_RG8_UINT: return VK_FORMAT_R8G8_UINT;
        case LSNRD_FMT_RG8_SINT: return VK_FORMAT_R8G8_SINT;
        case LSNRD_FMT_RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case LSNRD_FMT_RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
        case LSNRD_FMT_RGBA8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
        case LSNRD_FMT_RGBA8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
        case LSNRD_FMT_R16_UNORM: return VK_FORMAT_R16_UNORM;
        case LSNRD_FMT_R16_SNORM: return VK_FORMAT_R16_SNORM;
        case LSNRD_FMT_R16_UINT: return VK_FORMAT_R16_UINT;
        case LSNRD_FMT_R16_SINT: return VK_FORMAT_R16_SINT;
        case LSNRD_FMT_R16_SFLOAT: return VK_FORMAT_R16_SFLOAT;
        case LSNRD_FMT_RG16_UNORM: return VK_FORMAT_R16G16_UNORM;
        case LSNRD_FMT_RG16_SNORM: return VK_FORMAT_R16G16_SNORM;
        case LSNRD_FMT_RG16_UINT: return VK_FORMAT_R16G16_UINT;
        case LSNRD_FMT_RG16_SINT: return VK_FORMAT_R16G16_SINT;
        case LSNRD_FMT_RG16_SFLOAT: return VK_FORMAT_R16G16_SFLOAT;
        case LSNRD_FMT_RGBA16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
        case LSNRD_FMT_RGBA16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
        case LSNRD_FMT_RGBA16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
        case LSNRD_FMT_RGBA16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
        case LSNRD_FMT_RGBA16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case LSNRD_FMT_R32_UINT: return VK_FORMAT_R32_UINT;
        case LSNRD_FMT_R32_SINT: return VK_FORMAT_R32_SINT;
        case LSNRD_FMT_R32_SFLOAT: return VK_FORMAT_R32_SFLOAT;
        case LSNRD_FMT_RG32_UINT: return VK_FORMAT_R32G32_UINT;
        case LSNRD_FMT_RG32_SINT: return VK_FORMAT_R32G32_SINT;
        case LSNRD_FMT_RG32_SFLOAT: return VK_FORMAT_R32G32_SFLOAT;
        case LSNRD_FMT_RGBA32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
        case LSNRD_FMT_RGBA32_SINT: return VK_FORMAT_R32G32B32A32_SINT;
        case LSNRD_FMT_RGBA32_SFLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case LSNRD_FMT_A2B10G10R10_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case LSNRD_FMT_A2B10G10R10_UINT: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case LSNRD_FMT_B10G11R11_UFLOAT: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        default: return VK_FORMAT_UNDEFINED;
    }
}
bool format_ok(VkFormat f, VkFormatFeatureFlags need) {
    VkFormatProperties p{};
    vkGetPhysicalDeviceFormatProperties(dev.physical, f, &p);
    return (p.optimalTilingFeatures & need) == need;
}

/// An image of the plug-in's, general layout, cleared. `read_format`: a format its texels are also read as (the same size), through a view of its own
bool make_img(VkCommandBuffer cmd, State& k, Img& im, VkFormat format, uint32_t width, uint32_t height, uint32_t texel, VkFormat read_format = VK_FORMAT_UNDEFINED) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.flags = read_format != VK_FORMAT_UNDEFINED ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {width, height, 1}, ic.mipLevels = 1, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(ic, im.image, im.memory)) return false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = format, vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.write) != VK_SUCCESS) return false;
    im.read = im.write;
    if (read_format != VK_FORMAT_UNDEFINED) {
        VkImageViewUsageCreateInfo uc{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
        uc.usage = VK_IMAGE_USAGE_SAMPLED_BIT;   // (the other format cannot be stored to: the view says it is only read)
        vc.pNext = &uc, vc.format = read_format;
        if (vkCreateImageView(dev.device, &vc, nullptr, &im.read) != VK_SUCCESS) return false;
    }
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_NONE, ib.srcAccessMask = VK_ACCESS_2_NONE;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = im.image, ib.subresourceRange = vc.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue black{};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &vc.subresourceRange);
    im.bytes = std::max<uint64_t>(allocation_size(im.memory), static_cast<uint64_t>(width) * height * texel);   // (what the allocation really takes; the texels' own size where it is not told)
    k.made++, k.bytes_live += im.bytes;
    return true;
}
void let_go(State& k, Img& im) {
    if (im.image) k.dead.push_back({im, texture_frame_no()}), k.bytes_live -= std::min(k.bytes_live, im.bytes), k.bytes_pending += im.bytes;
    im = Img{};
}
void destroy_pipe(Pipe& p);
void free_dead(State& k, bool all) {
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < k.dead_statics.size();) {
        if (!pol::dead_due(now, k.dead_statics[i].second, all)) {
            i++;
            continue;
        }
        State::Statics& d = k.dead_statics[i].first;
        for (Pipe& p : d.pipes) destroy_pipe(p);
        destroy_pipe(d.front), destroy_pipe(d.back);
        if (d.constants_layout) vkDestroyDescriptorSetLayout(dev.device, d.constants_layout, nullptr);
        if (d.pool) vkDestroyDescriptorPool(dev.device, d.pool, nullptr);
        for (VkSampler s : d.samplers)
            if (s) vkDestroySampler(dev.device, s, nullptr);
        if (d.point) vkDestroySampler(dev.device, d.point, nullptr);
        if (d.blocks) destroy_buffer(d.blocks, d.blocks_memory);
        if (d.constants) destroy_buffer(d.constants, d.constants_memory);
        k.dead_statics.erase(k.dead_statics.begin() + static_cast<ptrdiff_t>(i));
    }
    for (size_t i = 0; i < k.dead.size();) {
        if (!pol::dead_due(now, k.dead[i].second, all)) {
            i++;
            continue;
        }
        const Img& im = k.dead[i].first;
        if (im.read && im.read != im.write) vkDestroyImageView(dev.device, im.read, nullptr);
        if (im.write) vkDestroyImageView(dev.device, im.write, nullptr);
        destroy_image(im.image, im.memory);
        k.freed++, k.bytes_pending -= std::min(k.bytes_pending, im.bytes);
        k.dead.erase(k.dead.begin() + static_cast<ptrdiff_t>(i));
    }
}

/// A compute pipeline from SPIR-V: the set layout of its images (push descriptors, the bindings given) and, when `constants` is set, that set too, at the index the layout names
bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorSetLayoutBinding>& bindings, const VkDescriptorSetLayout* extra, uint32_t images_set, uint32_t extra_set, const char* what) {
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = static_cast<uint32_t>(bindings.size()), li.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &p.images) != VK_SUCCESS) return logf("vk: rt nrd: the %s's set layout was not made", what), false;
    VkDescriptorSetLayout sets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    sets[images_set] = p.images;
    if (extra) sets[extra_set] = *extra;
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = extra ? 2 : 1, pi.pSetLayouts = sets;
    if (!extra && images_set != 0) return logf("vk: rt nrd: the %s's sets", what), false;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return logf("vk: rt nrd: the %s's layout was not made", what), false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return logf("vk: rt nrd: the %s's module was not made", what), false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!p.pipeline) logf("vk: rt nrd: the %s pipeline was not made", what);
    return p.pipeline != VK_NULL_HANDLE;
}
void destroy_pipe(Pipe& p) {
    if (p.pipeline) vkDestroyPipeline(dev.device, p.pipeline, nullptr);
    if (p.layout) vkDestroyPipelineLayout(dev.device, p.layout, nullptr);
    if (p.images) vkDestroyDescriptorSetLayout(dev.device, p.images, nullptr);
    p = Pipe{};
}

/// A pass of ours: its images' bindings in order, types given
std::vector<VkDescriptorSetLayoutBinding> own_bindings(const std::vector<VkDescriptorType>& types) {
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < types.size(); i++) b.push_back({static_cast<uint32_t>(i), types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    return b;
}

/// The push of a pass of ours: image writes in binding order, then the block
struct OwnWrites {
    static constexpr uint32_t kMax = 12;
    VkWriteDescriptorSet w[kMax]{};
    VkDescriptorImageInfo image[kMax]{};
    VkDescriptorBufferInfo buffer{};
    uint32_t n = 0;
    bool overflow = false;
    void image_at(VkDescriptorType type, VkSampler s, VkImageView v) {
        if (n >= kMax) return void(overflow = true);
        image[n] = {s, v, VK_IMAGE_LAYOUT_GENERAL};
        w[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, n, 0, 1, type, &image[n], nullptr, nullptr};
        n++;
    }
    void sampled(VkSampler s, VkImageView v) { image_at(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s, v); }
    void stored(VkImageView v) { image_at(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_NULL_HANDLE, v); }
    void uniform(VkBuffer b, VkDeviceSize offset, VkDeviceSize range) {
        if (n >= kMax) return void(overflow = true);
        buffer = {b, offset, range};
        w[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, n, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buffer, nullptr};
        n++;
    }
};
void dispatch_own(VkCommandBuffer cmd, const Pipe& p, const OwnWrites& w, uint32_t width, uint32_t height) {
    if (w.overflow) return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, w.n, w.w);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
}

/// The instance and the images let go (k.mu held); `full`: the pipelines, samplers, sets and rings too. A change of the scene's size lets go only the first: frames in flight may still be using the others, and
/// they do not depend on the size. `full` is for a plug-in that has been of no use for 300 frames, or one that failed
void teardown(State& k, bool full) {
    if (k.inst && k.api.destroy) k.api.destroy(k.inst);
    k.inst = nullptr, k.layout = nullptr, k.ready = false;
    if (full) {
        State::Statics d;
        d.pipes = std::move(k.pipes), d.front = k.front, d.back = k.back, d.constants_layout = k.constants_layout, d.pool = k.pool, d.samplers[0] = k.samplers[0], d.samplers[1] = k.samplers[1], d.point = k.point;
        d.blocks = k.blocks, d.blocks_memory = k.blocks_memory, d.constants = k.constants, d.constants_memory = k.constants_memory;
        if (!d.pipes.empty() || d.front.pipeline || d.back.pipeline || d.pool || d.blocks || d.constants || d.samplers[0] || d.point) k.dead_statics.push_back({std::move(d), texture_frame_no()});
        k.pipes.clear(), k.front = Pipe{}, k.back = Pipe{};
        k.constants_layout = VK_NULL_HANDLE, k.pool = VK_NULL_HANDLE, k.constants_set = VK_NULL_HANDLE;
        k.samplers[0] = k.samplers[1] = VK_NULL_HANDLE, k.point = VK_NULL_HANDLE;
        k.blocks = k.constants = VK_NULL_HANDLE, k.blocks_memory = k.constants_memory = nullptr, k.blocks_at = k.constants_at = nullptr;
        k.statics = false;
    }
    for (Img& im : k.permanent) let_go(k, im);
    for (Img& im : k.transient) let_go(k, im);
    k.permanent.clear(), k.transient.clear();
    for (Img* im : {&k.motion, &k.normal, &k.view_z, &k.diffuse_in, &k.specular_in, &k.diffuse_out, &k.specular_out, &k.validation}) let_go(k, *im);
    k.have_last = false, k.nrd_frames = 0;
}

/// A sampler of the plug-in's two (nearest, linear: clamped)
bool make_sampler(VkFilter filter, VkSampler& s) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = filter;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return vkCreateSampler(dev.device, &si, nullptr, &s) == VK_SUCCESS;
}

/// The instance for this size and all that is made of it (k.mu held; a failure leaves nothing half made, says why and is not tried again)
bool make_all(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto fail = [&](const std::string& why) {
        teardown(k, true);
        k.failed = true, k.why_not = why;
        logf("vk: rt nrd: the plug-in cannot run at %ux%u (%s): denoise=2 runs the mode's own denoiser", width, height, why.c_str());
        return false;
    };
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return fail("no push descriptors");
    if (!dev.features.shaderStorageImageExtendedFormats || !dev.features.shaderStorageImageReadWithoutFormat || !dev.features.shaderStorageImageWriteWithoutFormat) return fail("the device lacks the storage images' extended formats or access without a format");
    if (int r = k.api.create(width, height, &k.inst)) return fail("the plug-in's create returned " + std::to_string(r));
    k.layout = k.api.layout(k.inst);
    if (!k.layout) return fail("the plug-in gave no layout");
    const lsnrd_layout& l = *k.layout;
    if (const std::string why = pol::layout_refusal(k.info, l); !why.empty()) return fail(why);
    if (l.max_descriptors > dev.max_push_descriptors) return fail("it binds " + std::to_string(l.max_descriptors) + " images in a dispatch, the device pushes " + std::to_string(dev.max_push_descriptors));
    if (l.constants_set > 1 || l.resources_set > 1) return fail("sets other than 0 and 1");
    // what does not depend on the size: the samplers and the constant block's set, shared by every pipeline, the rings, the pipelines, our two passes (made once, kept while the plug-in is in use)
    if (!k.statics) {
        if (!make_sampler(VK_FILTER_NEAREST, k.samplers[0]) || !make_sampler(VK_FILTER_LINEAR, k.samplers[1]) || !make_sampler(VK_FILTER_NEAREST, k.point)) return fail("the samplers were not made");
        {
            std::vector<VkDescriptorSetLayoutBinding> b;
            for (uint32_t i = 0; i < l.samplers_n; i++) b.push_back({l.sampler_binding + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &k.samplers[i]});
            b.push_back({l.constants_binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = static_cast<uint32_t>(b.size()), li.pBindings = b.data();
            if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.constants_layout) != VK_SUCCESS) return fail("the constants' set layout was not made");
            const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLER, l.samplers_n}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1}};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = 1, pi.poolSizeCount = 2, pi.pPoolSizes = sizes;
            if (vkCreateDescriptorPool(dev.device, &pi, nullptr, &k.pool) != VK_SUCCESS) return fail("the constants' pool was not made");
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = k.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &k.constants_layout;
            if (vkAllocateDescriptorSets(dev.device, &ai, &k.constants_set) != VK_SUCCESS) return fail("the constants' set was not made");
        }
        // the rings: a block a frame for our two passes, the plug-in's constants (a slot for each dispatch of a frame, a ring of frames)
        k.constant_slot_bytes = (std::max(l.constants_bytes, 16u) + kRingAlign - 1) / kRingAlign * kRingAlign;
        k.constant_slots = std::max(l.max_dispatches, 1u);
        void* at = nullptr;
        if (!create_buffer(static_cast<uint64_t>(kSlots) * kBlockSlot, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.blocks, k.blocks_memory, &at) || !at) return fail("the block ring was not made");
        k.blocks_at = static_cast<uint8_t*>(at), std::memset(k.blocks_at, 0, static_cast<size_t>(kSlots) * kBlockSlot);
        at = nullptr;
        const uint64_t ring = static_cast<uint64_t>(kSlots) * k.constant_slots * k.constant_slot_bytes;
        if (!create_buffer(ring, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.constants, k.constants_memory, &at) || !at) return fail("the constants' ring was not made");
        k.constants_at = static_cast<uint8_t*>(at), std::memset(k.constants_at, 0, static_cast<size_t>(ring));
        {
            const VkDescriptorBufferInfo bi{k.constants, 0, k.constant_slot_bytes};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = k.constants_set, w.dstBinding = l.constants_binding, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, w.pBufferInfo = &bi;
            vkUpdateDescriptorSets(dev.device, 1, &w, 0, nullptr);
        }
        // the plug-in's pipelines: the images' set from what each shader declares, checked against what the layout says it has
        k.pipes.assign(l.pipelines_n, Pipe{});
        std::vector<pol::Binding> decl;
        std::vector<uint32_t> caps;
        uint32_t needs = 0;
        for (uint32_t i = 0; i < l.pipelines_n; i++) {
            const lsnrd_pipeline& p = l.pipelines[i];
            if (!p.spirv || (p.spirv_bytes & 3) || !pol::scan_spirv(static_cast<const uint32_t*>(p.spirv), static_cast<size_t>(p.spirv_bytes / 4), decl, caps)) return fail(std::string("pipeline ") + p.name + " is not SPIR-V");
            for (uint32_t c : caps) needs |= pol::capability_need(c);
            if (const std::string why = pol::declaration_refusal(l, p, decl); !why.empty()) return fail(std::string("pipeline ") + p.name + ": " + why);
            std::vector<VkDescriptorSetLayoutBinding> b;
            for (const pol::Binding& d : decl)
                if (d.set == l.resources_set)
                    b.push_back({d.binding, d.kind == pol::Decl::kStorageImage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            if (!make_pipe(k.pipes[i], static_cast<const uint32_t*>(p.spirv), static_cast<size_t>(p.spirv_bytes), b, &k.constants_layout, l.resources_set, l.constants_set, p.name)) return fail(std::string("pipeline ") + p.name + " was not made");
        }
        if (needs & pol::kUnknown) return fail("a shader asks for a capability this build has not run");
        if (((needs & pol::kNeedExtendedFormats) && !dev.features.shaderStorageImageExtendedFormats) || ((needs & pol::kNeedReadNoFormat) && !dev.features.shaderStorageImageReadWithoutFormat) ||
            ((needs & pol::kNeedWriteNoFormat) && !dev.features.shaderStorageImageWriteWithoutFormat))
            return fail("a shader needs a storage image feature the device lacks");
        // our two passes
        {
            const VkDescriptorType s = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, u = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            if (!make_pipe(k.front, RT_NRD_FRONT_COMP_SPV, sizeof RT_NRD_FRONT_COMP_SPV, own_bindings({s, s, w, u, w, w, w, w, w}), nullptr, 0, 0, "front pass")) return fail("the front pass was not made");
            if (!make_pipe(k.back, RT_NRD_BACK_COMP_SPV, sizeof RT_NRD_BACK_COMP_SPV, own_bindings({s, s, s, s, s, w, w, u, s}), nullptr, 0, 0, "back pass")) return fail("the back pass was not made");
        }
        k.statics = true;
    }
    // the images: the plug-in's two pools, and the inputs and outputs of ours
    const auto pool_made = [&](const lsnrd_texture* t, uint32_t n, std::vector<Img>& out, const char* what) {
        out.assign(n, Img{});
        for (uint32_t i = 0; i < n; i++) {
            const VkFormat f = vk_format(t[i].format);
            if (f == VK_FORMAT_UNDEFINED || !format_ok(f, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return std::string("a ") + what + " image of a format the device does not store and sample (format " + std::to_string(t[i].format) + ")";
            if (!make_img(cmd, k, out[i], f, pol::pool_extent(width, t[i].downsample), pol::pool_extent(height, t[i].downsample), pol::texel_bytes(t[i].format))) return std::string("a ") + what + " image was not made";
        }
        return std::string();
    };
    if (const std::string why = pool_made(l.permanent, l.permanent_n, k.permanent, "permanent"); !why.empty()) return fail(why);
    if (const std::string why = pool_made(l.transient, l.transient_n, k.transient, "transient"); !why.empty()) return fail(why);
    if (!format_ok(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) || !format_ok(VK_FORMAT_R32_UINT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ||
        !format_ok(VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        return fail("the device lacks a format of the plug-in's inputs or outputs");
    if (!make_img(cmd, k, k.motion, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 8) || !make_img(cmd, k, k.normal, VK_FORMAT_R32_UINT, width, height, 4, VK_FORMAT_A2B10G10R10_UNORM_PACK32) ||
        !make_img(cmd, k, k.view_z, VK_FORMAT_R32_SFLOAT, width, height, 4) || !make_img(cmd, k, k.diffuse_in, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 8) ||
        !make_img(cmd, k, k.specular_in, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 8) || !make_img(cmd, k, k.diffuse_out, VK_FORMAT_B10G11R11_UFLOAT_PACK32, width, height, 4) ||
        !make_img(cmd, k, k.specular_out, VK_FORMAT_B10G11R11_UFLOAT_PACK32, width, height, 4))
        return fail("an input or an output image was not made");
    k.api.defaults(&k.frame_defaults, &k.settings);
    k.width = width, k.height = height, k.ready = true, k.with_validation = false;
    k.build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const uint64_t pools = pol::pool_bytes(l.permanent, l.permanent_n, width, height) + pol::pool_bytes(l.transient, l.transient_n, width, height);
    logf("vk: rt nrd: ready at %ux%u in %.0f ms: %u pipelines, the plug-in's images %.1f MB (%u permanent, %u transient) and our inputs and outputs %.1f MB (motion, normal, view depth, two signals in, two out), constants up to %u bytes, up to %u dispatches a frame",
         width, height, k.build_ms, l.pipelines_n, static_cast<double>(pools) / 1048576.0, l.permanent_n, l.transient_n,
         static_cast<double>(k.motion.bytes + k.normal.bytes + k.view_z.bytes + k.diffuse_in.bytes + k.specular_in.bytes + k.diffuse_out.bytes + k.specular_out.bytes) / 1048576.0, l.constants_bytes, l.max_dispatches);
    return true;
}

/// The view of a dispatch's resource (written: the view that stores)
VkImageView view_of(const State& k, const lsnrd_resource& r) {
    const bool w = r.storage != 0;
    const Img* im = nullptr;
    switch (r.kind) {
        case LSNRD_RES_MOTION: im = &k.motion; break;
        case LSNRD_RES_NORMAL_ROUGHNESS: im = &k.normal; break;
        case LSNRD_RES_VIEW_Z: im = &k.view_z; break;
        case LSNRD_RES_DIFFUSE_IN: im = &k.diffuse_in; break;
        case LSNRD_RES_SPECULAR_IN: im = &k.specular_in; break;
        case LSNRD_RES_DIFFUSE_OUT: im = &k.diffuse_out; break;
        case LSNRD_RES_SPECULAR_OUT: im = &k.specular_out; break;
        case LSNRD_RES_VALIDATION_OUT: im = &k.validation; break;
        case LSNRD_RES_TRANSIENT: im = r.index < k.transient.size() ? &k.transient[r.index] : nullptr; break;
        case LSNRD_RES_PERMANENT: im = r.index < k.permanent.size() ? &k.permanent[r.index] : nullptr; break;
        default: break;
    }
    return im ? (w ? im->write : im->read) : VK_NULL_HANDLE;
}

}  // namespace

bool word(const char* w) {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (!pol::word(k.params, w)) return false;
    if (k.params.retry) {   // nrdretry=1: what the plug-in's objects were is let go (deferred, like the images) and the refusal forgotten; a DLL that was there is kept, one that was not is looked for again
        k.params.retry = false;
        if (k.ready || k.inst || k.statics) teardown(k, true);
        k.failed = false, k.why_not.clear(), k.told_ready = false, k.idle = 0, k.retries++;
        if (!k.loaded) k.tried_load = false;
        logf("vk: rt nrd: nrdretry: the plug-in is tried again (%s)", k.loaded ? "its library stays loaded" : "its library is looked for again");
    }
    return true;
}
uint32_t retries() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return k.retries;
}

bool failed() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return k.failed;
}

bool prepare(VkCommandBuffer cmd, uint32_t width, uint32_t height) {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (k.failed || !width || !height) return false;
    if (!load_dll(k)) return k.failed = true, false;
    if (k.ready && k.width == width && k.height == height && (k.params.validate == k.with_validation || !k.layout)) return true;
    if (k.ready && (k.width != width || k.height != height)) {
        logf("vk: rt nrd: the scene is %ux%u now (it was %ux%u): the plug-in's objects are made again", width, height, k.width, k.height);
        teardown(k, false);
    }
    if (!k.ready && !make_all(cmd, k, width, height)) return false;
    if (k.params.validate && !k.with_validation) {   // (the debug layer's image, made when it is first asked for)
        if (!format_ok(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) || !make_img(cmd, k, k.validation, VK_FORMAT_R8G8B8A8_UNORM, width, height, 4)) {
            k.params.validate = false;
            logf("vk: rt nrd: the debug layer's image was not made: nrdvalidate is off");
        } else {
            k.with_validation = true;
        }
    } else if (!k.params.validate && k.with_validation) {
        let_go(k, k.validation), k.with_validation = false;
    }
    return k.ready;
}

bool run(const Inputs& in) {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (!k.ready || k.failed || in.width != k.width || in.height != k.height || !in.view_mat || !in.proj || !in.inv_view_proj || !in.eye || !in.jitter) return false;
    const lsnrd_layout& l = *k.layout;
    const uint32_t slot = static_cast<uint32_t>(in.frame % kSlots);
    // the camera's two frames: the frame before's is what this module kept of the frame it last ran, if that was recent
    float vp[16], vz[4];
    pol::world_to_clip_unjittered(in.view_mat, in.proj, vp);
    std::memcpy(vz, in.view_mat + 8, sizeof vz);
    const bool gap = pol::frame_gap_restart(k.last_frame, in.frame, k.have_last);
    if (gap) std::memcpy(k.last_vp, vp, sizeof vp), std::memcpy(k.last_vz, vz, sizeof vz), std::memcpy(k.last_view, in.view_mat, sizeof k.last_view), pol::projection_for_plugin(in.proj, k.last_proj_col), k.last_jitter[0] = in.jitter[0], k.last_jitter[1] = in.jitter[1], k.last_sample_jitter[0] = in.sample_jitter[0], k.last_sample_jitter[1] = in.sample_jitter[1];
    lsnrd_frame f = k.frame_defaults;
    pol::projection_for_plugin(in.proj, f.view_to_clip);
    std::memcpy(f.view_to_clip_prev, k.last_proj_col, sizeof f.view_to_clip_prev);
    pol::transpose_for_plugin(in.view_mat, f.world_to_view);
    pol::transpose_for_plugin(k.last_view, f.world_to_view_prev);
    // (2.5 dimensional: the uv's motion and the depth's. The plug-in works with the depth's magnitude (its shaders take abs of the view depth) and adds the motion's third
    // component to it for the depth before; the front pass writes that component from our view depths, which are negative, so its sign is turned here. With +1 every pixel's
    // history was looked for at the wrong depth whenever the camera moved along its view, and was thrown away: the owner's first run, 2026-11-17)
    f.motion_scale[0] = f.motion_scale[1] = 1.0f, f.motion_scale[2] = -1.0f;
    pol::jitter_pixels(in.jitter, in.width, in.height, f.jitter);
    pol::jitter_pixels(k.last_jitter, in.width, in.height, f.jitter_prev);
    // the indirect light at a lower resolution: the sample pixel of a block is not the scaled pixel's centre, and the plug-in is told how far it is (assumed: its jitter is the sample's place against the pixel's
    // centre, x to the right and y down, as jitter_pixels gives the camera's, so the two add; the sign of the camera's own is not verified either)
    f.jitter[0] += in.sample_jitter[0], f.jitter[1] += in.sample_jitter[1];
    f.jitter_prev[0] += k.last_sample_jitter[0], f.jitter_prev[1] += k.last_sample_jitter[1];
    f.width = in.width, f.height = in.height;
    f.frame_index = static_cast<uint32_t>(k.nrd_frames);
    f.restart = (in.restart || gap) ? 1u : 0u;
    f.validation = k.with_validation ? 1u : 0u;
    lsnrd_settings s = k.settings;
    pol::apply(k.params, s);
    const lsnrd_dispatch* d = nullptr;
    uint32_t dn = 0;
    const auto refuse = [&](const std::string& why) {
        k.failed = true, k.why_not = why;
        logf("vk: rt nrd: the plug-in's frame is refused (%s): denoise=2 runs the mode's own denoiser from now on", why.c_str());
        return false;
    };
    if (k.api.run(k.inst, &f, &s, &d, &dn) != 0 || !d) return refuse("its frame call failed");
    if (dn > k.constant_slots) return refuse(std::to_string(dn) + " dispatches, the ring has " + std::to_string(k.constant_slots));
    for (uint32_t i = 0; i < dn; i++)
        if (const std::string why = pol::dispatch_refusal(l, d[i], k.with_validation); !why.empty()) return refuse(std::string("dispatch ") + (d[i].name ? d[i].name : "?") + ": " + why);
    for (uint32_t i = 0; i < dn; i++)
        for (uint32_t r = 0; r < d[i].resources_n; r++)
            if (!view_of(k, d[i].resources[r])) return refuse(std::string("dispatch ") + (d[i].name ? d[i].name : "?") + " names an image that is not there");
    k.last_dispatches = dn;
    // the front pass's block (also the back pass's)
    Block b{};
    std::memcpy(b.inv_view_proj, in.inv_view_proj, sizeof b.inv_view_proj);
    std::memcpy(b.vp, vp, sizeof vp), std::memcpy(b.vp_prev, k.last_vp, sizeof vp), std::memcpy(b.vz, vz, sizeof vz), std::memcpy(b.vz_prev, k.last_vz, sizeof vz);
    for (int i = 0; i < 3; i++) b.eye[i] = in.eye[i];
    const uint32_t full_w = in.full_width ? in.full_width : in.width, full_h = in.full_height ? in.full_height : in.height;
    b.size[0] = static_cast<int32_t>(full_w), b.size[1] = static_cast<int32_t>(full_h), b.size[2] = static_cast<int32_t>(in.stamp_plane), b.size[3] = k.with_validation && in.view == 0 ? 20 : in.view;
    b.hit[0] = s.hit_a, b.hit[1] = s.hit_b, b.hit[2] = s.hit_c, b.hit[3] = f.denoising_range;
    b.scale[0] = std::max(in.scale, 1), b.scale[1] = in.offset[0], b.scale[2] = in.offset[1], b.scale[3] = in.sun_plane ? 1 : 0;
    std::memcpy(k.blocks_at + static_cast<size_t>(slot) * kBlockSlot, &b, sizeof b);
    VkCommandBuffer cmd = in.cmd;
    {
        OwnWrites w;
        w.sampled(k.point, in.depth), w.sampled(k.point, in.guide_normal), w.stored(in.accum);
        w.uniform(k.blocks, static_cast<VkDeviceSize>(slot) * kBlockSlot, kBlockSlot);
        w.stored(k.motion.write), w.stored(k.normal.write), w.stored(k.view_z.write), w.stored(k.diffuse_in.write), w.stored(k.specular_in.write);
        GprofSpan timed(cmd, "rt path nrd: the front pass (the inputs)");
        dispatch_own(cmd, k.front, w, in.width, in.height);
    }
    full_barrier(cmd, "barrier (rt path nrd: the inputs)");
    // the plug-in's dispatches
    for (uint32_t i = 0; i < dn; i++) {
        const lsnrd_dispatch& x = d[i];
        const Pipe& pipe = k.pipes[x.pipeline];
        VkWriteDescriptorSet w[pol::kMaxDescriptors]{};
        VkDescriptorImageInfo info[pol::kMaxDescriptors]{};
        uint32_t reads = 0, writes = 0;
        for (uint32_t r = 0; r < x.resources_n; r++) {
            const lsnrd_resource& res = x.resources[r];
            const VkImageView v = view_of(k, res);
            info[r] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
            w[r] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, res.storage ? l.storage_binding + writes++ : l.texture_binding + reads++, 0, 1,
                    res.storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &info[r], nullptr, nullptr};
        }
        const uint32_t offset = (slot * k.constant_slots + i) * k.constant_slot_bytes;
        if (x.constants_bytes) std::memcpy(k.constants_at + offset, x.constants, x.constants_bytes);
        GprofSpan timed(cmd, x.name && *x.name ? x.name : "rt path nrd: a dispatch");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, l.constants_set, 1, &k.constants_set, 1, &offset);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.layout, l.resources_set, x.resources_n, w);
        vkCmdDispatch(cmd, x.grid_w, x.grid_h, 1);
        full_barrier(cmd, "barrier (rt path nrd: a dispatch)");
    }
    {
        OwnWrites w;
        w.sampled(k.point, in.guide_normal), w.sampled(k.point, in.guide_albedo), w.sampled(k.point, in.guide_specular);
        w.sampled(k.point, k.diffuse_out.read), w.sampled(k.point, k.specular_out.read);
        w.stored(in.accum), w.stored(in.scene);
        w.uniform(k.blocks, static_cast<VkDeviceSize>(slot) * kBlockSlot, kBlockSlot);
        w.sampled(k.point, k.with_validation ? k.validation.read : k.diffuse_out.read);   // (the debug layer when it is made; a stand-in image else, never read)
        GprofSpan timed(cmd, "rt path nrd: the back pass (the albedos, the picture)");
        dispatch_own(cmd, k.back, w, full_w, full_h);
    }
    full_barrier(cmd, "barrier (rt path nrd: the picture)");
    // the camera of this frame is the next one's previous
    std::memcpy(k.last_vp, vp, sizeof vp), std::memcpy(k.last_vz, vz, sizeof vz), std::memcpy(k.last_view, in.view_mat, sizeof k.last_view), pol::projection_for_plugin(in.proj, k.last_proj_col);
    k.last_jitter[0] = in.jitter[0], k.last_jitter[1] = in.jitter[1], k.last_sample_jitter[0] = in.sample_jitter[0], k.last_sample_jitter[1] = in.sample_jitter[1];
    k.last_frame = in.frame, k.have_last = true, k.nrd_frames++;
    if (!k.told_ready) k.told_ready = true, logf("vk: rt nrd: the first frame: %u dispatches, restart %d, jitter %.3f %.3f pixels", dn, static_cast<int>(f.restart), static_cast<double>(f.jitter[0]), static_cast<double>(f.jitter[1]));
    return true;
}

void tick(uint64_t frame, bool in_use) {
    (void)frame;
    State& k = st();
    std::lock_guard lk(k.mu);
    free_dead(k, false);
    k.idle = pol::counts_in_use(in_use, k.failed) ? 0 : k.idle + 1;   // (a plug-in that failed is not in use: its images go after 300 frames)
    if (k.idle == 300 && (k.ready || k.inst || k.statics)) {
        teardown(k, true);
        logf("vk: rt nrd: the plug-in's objects let go (no use for 300 frames)");
    }
}

void release() {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (k.ready || k.inst || k.statics) teardown(k, true), logf("vk: rt nrd: the plug-in's objects let go");
}

Stats stats() {
    State& k = st();
    std::lock_guard lk(k.mu);
    Stats s;
    s.made = k.made, s.freed = k.freed, s.pending = static_cast<uint32_t>(k.dead.size() + k.dead_statics.size()), s.bytes_live = k.bytes_live, s.bytes_pending = k.bytes_pending, s.active = k.ready;
    return s;
}

std::string status_text() {
    State& k = st();
    std::lock_guard lk(k.mu);
    if (!k.ready) return "";
    char text[400];
    std::snprintf(text, sizeof text, "vk: rt path: denoiser plug-in on (%s): %u dispatches last frame, %u frames run, built in %.0f ms; its images %.1f MB, our inputs and outputs %.1f MB",
                  k.info.text, k.last_dispatches, static_cast<unsigned>(k.nrd_frames), k.build_ms,
                  static_cast<double>(pol::pool_bytes(k.layout->permanent, k.layout->permanent_n, k.width, k.height) + pol::pool_bytes(k.layout->transient, k.layout->transient_n, k.width, k.height)) / 1048576.0,
                  static_cast<double>(k.motion.bytes + k.normal.bytes + k.view_z.bytes + k.diffuse_in.bytes + k.specular_in.bytes + k.diffuse_out.bytes + k.specular_out.bytes) / 1048576.0);
    return text;
}

}  // namespace mkwvk::rt::nrd
