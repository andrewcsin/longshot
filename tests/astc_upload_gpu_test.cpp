// SPDX-License-Identifier: GPL-3.0-or-later
// Game-free Vulkan fixture for the renderer's ASTC upload path as it runs: tests/test_astc_upload_gpu.py cuts the production
// functions out of gpu/vk/vk_texture.cpp (upload_astc_gpu, texture_copy_into_bc, astc_ready, bc_ready, the converter's batch and
// output buffer, full_barrier, the recording's upload command buffer, the views, level_geo, the chunk rule) into the PRODUCTION marks
// below and runs them on a real Vulkan device (lavapipe in run_vulkan_fixtures.py) with the Khronos validation layer AND its
// synchronization validation on. What stands in for the rest of the renderer is here: the device, guest memory (a texture's
// swizzled storage, laid out as NVN lays a block-linear mip chain), staging (one host-visible arena), replay_flush_upload (submit,
// wait, re-begin the same command buffer, as vk_replay.cpp's does) and the recording's submit.
//
// Textures (ASTC blocks from astcenc's vector file): BC3 through the one-pass converter, a 5x5 and an 8x6 footprint (both tile
// classes), every mip level, several layers, sRGB and linear; RGBA8 through the decoder; a copy from a decoded texture into a BC3
// one (texture_copy_into_bc), a region inside a level and one reaching a level's odd edge, two layers; the AMD per-layer copy
// regions on (dev.policy.bc_copy_per_layer); levels whose storage offset needs a repack; a failed upload (staging refused for a
// repacked level after a dispatch) followed by another texture. RX_VK_ASTC_CHUNK_MPX=1 and a 128 KB output buffer (the cut
// source's 16 MB, made small here) make the uploads cross chunk flushes and fill the batch's buffer mid-level.
// Checks, after the recordings were submitted and waited for: every RGBA8 level and layer equal to texdecode (no tolerance);
// every BC3 level and layer byte-equal to the converter dispatched alone on that level's blocks, and decoded (the format's
// definition) within 20 dB of texdecode as a sanity floor; the copied BC3 region byte-equal to the image encoder dispatched alone
// on the source's region, the rest of the level as it was; zero validation and synchronization errors.
// All of it three times, once a BC3 route (dev.policy.astc_bc_split, RX_VK_ASTC_BC_SPLIT): 0 the one-pass converter; 1 the two steps
// (the decoder storing texels in bc3_texels, made 160 KB here so a run fills it mid-level and the 250 x 180 levels take the converter
// inside a two-step upload), every BC3 level byte-equal to the converter alone as above; 2 the two steps with the cheaper encode half,
// its levels byte-equal to that encode half run alone on texdecode's decode.
//
// --bench (no validation): the same upload_astc_gpu, the renderer's sizes (bc3_out 16 MB... as cut, and the chunk bound of the run's
// RX_VK_ASTC_CHUNK_MPX, 16 M texels unset), times each route on synthetic BC3 textures of astcenc's vector blocks: GPU timestamps at
// the start and end of every submission the upload makes (chunk flushes included), the median of --reps uploads, the routes taken in
// turn. Prints one table. Not a check: a measurement for the GPU it runs on.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "astc_convert.h"
#include "host_shaders/astc_bc3_comp_spv.h"
#include "host_shaders/astc_decoder_comp_spv.h"
#include "host_shaders/bc3_encoder_comp_spv.h"
#include "host_shaders/astc_texels_comp_spv.h"
#include "host_shaders/bc3_texels_comp_spv.h"
#include "host_shaders/bc3_texels_fast_comp_spv.h"
#include "texdecode/texdecode.h"

#define CHECK(x)                                                                                                      \
    do {                                                                                                              \
        if (!(x)) {                                                                                                   \
            std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x);                                                       \
            std::exit(1);                                                                                             \
        }                                                                                                             \
    } while (0)

// ---- the Vulkan entry points: the renderer's names. The commands that do GPU work count in work_epoch, as vk_work.h makes them
#define VK_FUNCS(X)                                                                                                   \
    X(vkCreateInstance) X(vkDestroyInstance) X(vkEnumerateInstanceLayerProperties) X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)       \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFormatProperties)      \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkGetDeviceProcAddr) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline)             \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage)        \
    X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView)   \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkDestroyCommandPool)                   \
    X(vkAllocateCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)                   \
    X(vkCmdBindPipeline) X(vkCmdPushConstants) X(vkCmdPipelineBarrier) X(vkCreateFence) X(vkDestroyFence)               \
    X(vkResetFences) X(vkQueueSubmit) X(vkWaitForFences) X(vkDeviceWaitIdle) X(vkCreateQueryPool) X(vkDestroyQueryPool)       \
    X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)
#define DECLARE_VK(n) PFN_##n n = nullptr;
VK_FUNCS(DECLARE_VK)
#undef DECLARE_VK
PFN_vkCmdDispatch pfn_vkCmdDispatch = nullptr;
PFN_vkCmdCopyBufferToImage pfn_vkCmdCopyBufferToImage = nullptr;
PFN_vkCmdCopyImageToBuffer pfn_vkCmdCopyImageToBuffer = nullptr;
PFN_vkCmdPipelineBarrier2 pfn_vkCmdPipelineBarrier2 = nullptr;
PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR = nullptr;

namespace mkwvk {
thread_local uint64_t work_epoch = 0;
thread_local bool other_work_since_barrier = true;
uint64_t dispatches_recorded = 0;   // (--bench's count)
inline void note_work() { work_epoch++; }
inline void note_other_work() { work_epoch++, other_work_since_barrier = true; }
}  // namespace mkwvk
#define vkCmdDispatch(...) (::mkwvk::note_other_work(), ++::mkwvk::dispatches_recorded, pfn_vkCmdDispatch(__VA_ARGS__))
#define vkCmdCopyBufferToImage(...) (::mkwvk::note_other_work(), pfn_vkCmdCopyBufferToImage(__VA_ARGS__))
#define vkCmdCopyImageToBuffer(...) (::mkwvk::note_other_work(), pfn_vkCmdCopyImageToBuffer(__VA_ARGS__))
#define vkCmdPipelineBarrier2(...) (::mkwvk::note_work(), pfn_vkCmdPipelineBarrier2(__VA_ARGS__))


struct VmaAllocation_T;
using VmaAllocation = VmaAllocation_T*;

namespace mkwvk {
// ---- what the cut functions take from the rest of the renderer
uint32_t find_memory_type(const VkPhysicalDeviceMemoryProperties& props, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
struct Policy { bool bc_copy_per_layer = false; uint32_t astc_bc_split = 0; };
struct Features { VkBool32 textureCompressionBC = VK_FALSE; };
struct {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memory{};
    Policy policy;
    Features features;
    bool push_descriptor = true;
} dev;
struct { int astc_rgba8 = 0; } opts;
uint64_t frame_no = 1;
constexpr uint32_t kBcDim = 2048;

/// A mip chain's storage as NVN lays it: each level block-linear (16-byte ASTC blocks) with its own GOB height, one after the other
struct nvn_texdesc {
    uint32_t width = 1, height = 1, depth = 1, levels = 1;
    uint32_t bw = 4, bh = 4;
    std::vector<uint64_t> offset;   // (each level's, from the layer's start; [levels] the layer's size)
    std::vector<unsigned> tile_h;
};
struct Host {
    uint64_t (*tex_level_offset)(const nvn_texdesc* d, uint32_t level);
    void (*tex_level_tiles)(const nvn_texdesc* d, uint32_t level, unsigned* th, unsigned* td);
};
uint64_t host_level_offset(const nvn_texdesc* d, uint32_t level) { return d->offset[level]; }
void host_level_tiles(const nvn_texdesc* d, uint32_t level, unsigned* th, unsigned* td) { *th = d->tile_h[level], *td = 0; }
const Host host_impl{host_level_offset, host_level_tiles};
const Host* host = &host_impl;

struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageUsageFlags usage = 0;
    uint32_t width = 1, height = 1, depth = 1, levels = 1, layers = 1, skip = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool astc = true, bc = false;
    int block_w = 4, block_h = 4, bpb = 16;
    uint64_t gpu = 0;
    nvn_texdesc d{};
    struct { uint64_t layer_size = 0; } L;
    int nvn_format = 0;
    uint64_t view_failed_frame = 0;
    std::unordered_map<uint64_t, VkImageView> views;
    // (the fixture's own)
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::vector<std::vector<uint8_t>> linear;   // (each level's linear ASTC blocks, every layer: [level][layer * blocks + block])
};

bool env_value_off(const char* v) { return !v || !*v || !std::strcmp(v, "0") || !std::strcmp(v, "off") || !std::strcmp(v, "false"); }
bool env_on(const char* name) { const char* v = std::getenv(name); return v && !env_value_off(v); }
int logged_lines = 0;
void logf(const char* fmt, ...) {
    std::va_list a;
    va_start(a, fmt);
    std::printf("log: ");
    std::vprintf(fmt, a);
    std::printf("\n");
    va_end(a);
    logged_lines++;
}
struct GprofSpan {
    uint64_t bytes = 0;
    GprofSpan(VkCommandBuffer, const char*) {}
};
struct IntelDriverGate {};
struct BuiltinSpv { const uint32_t* code; size_t size; };
#define BUILTIN_SPV(words) (::mkwvk::BuiltinSpv{words, sizeof words})
VkResult extern_guarded_shader_module(const VkShaderModuleCreateInfo* ci, VkShaderModule* m) {
    return vkCreateShaderModule(dev.device, ci, nullptr, m);
}
VkResult texture_compute_pipeline(const VkComputePipelineCreateInfo& ci, VkPipeline& out) {
    return vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &out);
}
bool astc_on_cpu() { return false; }
void descriptors_disturbed() {}
void memory_table_begin() {}
void memory_rb_recording_begun() {}
bool memory_rb_refresh(VkCommandBuffer) { return false; }
bool memory_table_flush() { return false; }

struct Mem { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; void* map = nullptr; };
std::map<VkBuffer, Mem> made_buffers;
bool make_buffer(uint64_t size, VkBufferUsageFlags usage, bool host_visible, VkBuffer& buffer, void** mapped) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size, bi.usage = usage, bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev.device, &bi, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev.device, buffer, &req);
    const VkMemoryPropertyFlags want = host_visible ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                    : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = find_memory_type(dev.memory, req.memoryTypeBits, want);
    if (type == UINT32_MAX && !host_visible) type = find_memory_type(dev.memory, req.memoryTypeBits, 0);
    if (type == UINT32_MAX) return false;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = type;
    Mem m{buffer};
    if (vkAllocateMemory(dev.device, &ai, nullptr, &m.memory) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(dev.device, buffer, m.memory, 0) != VK_SUCCESS) return false;
    if (host_visible && vkMapMemory(dev.device, m.memory, 0, VK_WHOLE_SIZE, 0, &m.map) != VK_SUCCESS) return false;
    if (mapped) *mapped = m.map;
    made_buffers[buffer] = m;
    return true;
}
bool create_device_buffer(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VmaAllocation& allocation, bool = false) {
    allocation = nullptr;
    return make_buffer(size, usage, false, buffer, nullptr);
}
bool create_buffer(uint64_t size, VkBufferUsageFlags usage, bool host_visible, VkBuffer& buffer, VmaAllocation& allocation,
                   void** mapped = nullptr, bool = false) {
    allocation = nullptr;
    return make_buffer(size, usage, host_visible, buffer, mapped);
}

// guest memory: each texture's storage at its GPU address
std::map<uint64_t, std::vector<uint8_t>> guest;
const uint8_t* guest_bytes(uint64_t gpu, uint64_t n, std::vector<uint8_t>& scratch) {
    for (auto& [base, bytes] : guest)
        if (gpu >= base && gpu + n <= base + bytes.size()) return bytes.data() + (gpu - base);
    scratch.assign(n, 0);
    return scratch.data();
}

thread_local VkCommandBuffer last_barrier_cmd = VK_NULL_HANDLE;
thread_local uint64_t last_barrier_epoch = 0;
std::atomic<int64_t> st_barriers_made{0}, st_barriers_left_out{0};
void full_barrier(VkCommandBuffer cmd, const char* why = "barrier (other)");
bool replay_flush_upload(VkCommandBuffer cur);
void flush_mapped_range(VmaAllocation, uint64_t, uint64_t) {}   // (the staging arena is coherent)
}  // namespace mkwvk

namespace mkwvk {
namespace {
/* STAGING_STRUCT */

// staging: one host-visible arena, its slices taken in order and given back at the recording's start (the recording before is
// waited for); `fail_at` refuses the n-th slice of a recording (a failed upload)
VkBuffer arena = VK_NULL_HANDLE;
uint8_t* arena_map = nullptr;
uint64_t arena_size = 0, arena_used = 0;
int staging_calls = 0, fail_at = 0;
Staging staging(uint64_t n, uint64_t align = 256) {
    if (++staging_calls == fail_at) return {};
    const uint64_t at = (arena_used + align - 1) & ~(align - 1);
    if (at + n > arena_size) return {};
    arena_used = at + n;
    return {arena, at, arena_map + at, nullptr};
}

/* PRODUCTION */
}  // namespace
/* PRODUCTION_PUBLIC */
}  // namespace mkwvk

using namespace mkwvk;

// ---- the device, the recording and its submit
std::atomic<int> validation_errors{0};
void* loader = nullptr;
VkInstance instance = VK_NULL_HANDLE;
VkQueue queue = VK_NULL_HANDLE;
VkCommandPool cmd_pool = VK_NULL_HANDLE;
VkCommandBuffer up = VK_NULL_HANDLE, side = VK_NULL_HANDLE;   // (the recording's upload command buffer; the fixture's own work)
VkFence fence = VK_NULL_HANDLE;
uint64_t recording = 0;
int flushes = 0;
// (--bench: timestamps around each submission of the upload command buffer, its GPU time and the wall time of submit to fence summed)
VkQueryPool timer = VK_NULL_HANDLE;
double timer_ns = 0, gpu_ns = 0, wall_ns = 0;

void begin(VkCommandBuffer c) {
    CHECK(vkResetCommandBuffer(c, 0) == VK_SUCCESS);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(c, &bi) == VK_SUCCESS);
    if (timer && c == up) {
        vkCmdResetQueryPool(c, timer, 0, 2);
        vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timer, 0);
    }
}
void submit_wait(VkCommandBuffer c) {
    if (timer && c == up) vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timer, 1);
    CHECK(vkEndCommandBuffer(c) == VK_SUCCESS);
    CHECK(vkResetFences(dev.device, 1, &fence) == VK_SUCCESS);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &c;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS);
    CHECK(vkWaitForFences(dev.device, 1, &fence, VK_TRUE, 120000000000ull) == VK_SUCCESS);
    if (timer && c == up) {
        wall_ns += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        uint64_t ts[2] = {};
        CHECK(vkGetQueryPoolResults(dev.device, timer, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS);
        gpu_ns += (double)(ts[1] - ts[0]) * timer_ns;
    }
}
namespace mkwvk {
/// vk_replay.cpp's: the upload command buffer so far submitted and waited for, then begun again in place (the same handle)
bool replay_flush_upload(VkCommandBuffer cur) {
    CHECK(cur == up);
    submit_wait(up);
    begin(up);
    flushes++;
    return true;
}
}  // namespace mkwvk
void recording_begin() {
    begin(up);
    arena_used = 0, staging_calls = 0;
    texture_begin_recording(up, ++recording);
}
void recording_submit() {
    texture_uploads_recorded();   // (its closing barrier when uploads were recorded)
    submit_wait(up);
}

int open_device(const char* want, bool validate = true, uint64_t arena_bytes = 64ull << 20) {
#ifdef _WIN32
    HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
    loader = lib;
    auto symbol = [&](const char* name) { return lib ? reinterpret_cast<void*>(GetProcAddress(lib, name)) : nullptr; };
#else
    loader = dlopen("libvulkan.so.1", RTLD_NOW);
    auto symbol = [&](const char* name) { return loader ? dlsym(loader, name) : nullptr; };
#endif
    if (!loader) return std::printf("SKIP: Vulkan loader unavailable\n"), 2;
    bool ok = true;
#define LOAD_VK(n) n = reinterpret_cast<PFN_##n>(symbol(#n)); ok = ok && n;
    VK_FUNCS(LOAD_VK)
#undef LOAD_VK
    auto gip = reinterpret_cast<PFN_vkGetInstanceProcAddr>(symbol("vkGetInstanceProcAddr"));
    if (!ok || !gip) return std::printf("SKIP: Vulkan entry points unavailable\n"), 2;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    uint32_t nl = 0;
    CHECK(vkEnumerateInstanceLayerProperties(&nl, nullptr) == VK_SUCCESS);
    std::vector<VkLayerProperties> layers(nl);
    CHECK(vkEnumerateInstanceLayerProperties(&nl, layers.data()) == VK_SUCCESS);
    bool validation = false;
    for (const auto& l : layers) validation = validation || (validate && !std::strcmp(l.layerName, layer));
    std::vector<const char*> exts;
    bool debug_utils = false, features_ext = false, settings_ext = false;
    if (validation) {
        uint32_t ne = 0;
        vkEnumerateInstanceExtensionProperties(layer, &ne, nullptr);
        std::vector<VkExtensionProperties> le(ne);
        vkEnumerateInstanceExtensionProperties(layer, &ne, le.data());
        for (const auto& e : le) {
            features_ext = features_ext || !std::strcmp(e.extensionName, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
            settings_ext = settings_ext || !std::strcmp(e.extensionName, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
        }
        uint32_t ni = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &ni, nullptr);
        std::vector<VkExtensionProperties> ie(ni);
        vkEnumerateInstanceExtensionProperties(nullptr, &ni, ie.data());
        for (const auto& e : ie) debug_utils = debug_utils || !std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (debug_utils) exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (settings_ext) exts.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
        else if (features_ext) exts.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
    }
    VkDebugUtilsMessengerCreateInfoEXT db{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    db.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    db.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    db.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) -> VkBool32 {
        // (synchronization validation reports its hazards as errors; a warning that names a hazard counts too)
        const char* id = data->pMessageIdName ? data->pMessageIdName : "";
        const bool hazard = std::strstr(id, "SYNC-HAZARD") || (data->pMessage && std::strstr(data->pMessage, "SYNC-HAZARD"));
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) || hazard) {
            validation_errors.fetch_add(1);
            std::fprintf(stderr, "validation: [%s] %s\n", id, data->pMessage);
        }
        return VK_FALSE;
    };
    const VkValidationFeatureEnableEXT enables[1] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT vf{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    vf.enabledValidationFeatureCount = 1, vf.pEnabledValidationFeatures = enables;
    // (synchronization validation, and its tracking of what shaders access through descriptors: without
    // syncval_shader_accesses_heuristic this layer does not see a dispatch's writes at all, and a missing barrier after one
    // would pass unseen; hazard_seen() below proves the two are on)
    const VkBool32 on = VK_TRUE;
    const VkLayerSettingEXT settings[2] = {{layer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on},
                                           {layer, "syncval_shader_accesses_heuristic", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on}};
    VkLayerSettingsCreateInfoEXT lsi{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT};
    lsi.settingCount = 2, lsi.pSettings = settings;
    const void* sync_chain = settings_ext ? (const void*)&lsi : features_ext ? (const void*)&vf : nullptr;
    if (debug_utils) db.pNext = sync_chain;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (validation) ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer;
    ici.enabledExtensionCount = (uint32_t)exts.size(), ici.ppEnabledExtensionNames = exts.data();
    ici.pNext = debug_utils ? (const void*)&db : sync_chain;
    const VkResult ir = vkCreateInstance(&ici, nullptr, &instance);
    if (ir == VK_ERROR_INCOMPATIBLE_DRIVER || ir == VK_ERROR_INITIALIZATION_FAILED) return std::printf("SKIP: no Vulkan driver\n"), 2;
    CHECK(ir == VK_SUCCESS);
    if (debug_utils) {
        auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(gip(instance, "vkCreateDebugUtilsMessengerEXT"));
        VkDebugUtilsMessengerEXT m{};
        db.pNext = nullptr;
        if (create) CHECK(create(instance, &db, nullptr, &m) == VK_SUCCESS);
    }
    std::printf("Khronos validation layer: %s; synchronization validation: %s\n", validation ? (debug_utils ? "enabled" : "enabled; no messenger") : "unavailable",
                validation && (settings_ext || features_ext) ? "asked for" : "unavailable");
    uint32_t nd = 0;
    CHECK(vkEnumeratePhysicalDevices(instance, &nd, nullptr) == VK_SUCCESS);
    std::vector<VkPhysicalDevice> gpus(nd);
    if (nd) CHECK(vkEnumeratePhysicalDevices(instance, &nd, gpus.data()) == VK_SUCCESS);
    uint32_t family = UINT32_MAX;
    for (VkPhysicalDevice g : gpus) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(g, &p);
        std::string name = p.deviceName, w = want ? want : "";
        std::transform(name.begin(), name.end(), name.begin(), ::tolower);
        std::transform(w.begin(), w.end(), w.begin(), ::tolower);
        if (!w.empty() && name.find(w) == std::string::npos) continue;
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> q(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, q.data());
        for (uint32_t i = 0; i < nq && family == UINT32_MAX; i++)
            if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family = i;
        if (family != UINT32_MAX) {
            dev.physical = g, dev.props = p;
            break;
        }
    }
    if (!dev.physical) {
        if (want) return std::printf("FAIL: requested Vulkan device '%s' not found\n", want), 1;
        return std::printf("SKIP: no Vulkan device\n"), 2;
    }
    std::printf("Device: %s\n", dev.props.deviceName);
    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(dev.physical, &supported);
    if (!supported.textureCompressionBC) return std::printf("UNAVAILABLE: no BC textures on %s\n", dev.props.deviceName), 2;
    VkPhysicalDeviceFeatures enabled{};
    enabled.textureCompressionBC = VK_TRUE;
    dev.features.textureCompressionBC = VK_TRUE;
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    v13.synchronization2 = VK_TRUE;
    const char* dexts[1] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &v13;
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci, dci.pEnabledFeatures = &enabled;
    dci.enabledExtensionCount = 1, dci.ppEnabledExtensionNames = dexts;
    CHECK(vkCreateDevice(dev.physical, &dci, nullptr, &dev.device) == VK_SUCCESS);
    vkGetDeviceQueue(dev.device, family, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(dev.physical, &dev.memory);
#define DEVICE_FN(var, name) var = reinterpret_cast<decltype(var)>(vkGetDeviceProcAddr(dev.device, name)); CHECK(var);
    DEVICE_FN(pfn_vkCmdDispatch, "vkCmdDispatch")
    DEVICE_FN(pfn_vkCmdCopyBufferToImage, "vkCmdCopyBufferToImage")
    DEVICE_FN(pfn_vkCmdCopyImageToBuffer, "vkCmdCopyImageToBuffer")
    DEVICE_FN(pfn_vkCmdPipelineBarrier2, "vkCmdPipelineBarrier2")
    DEVICE_FN(vkCmdPushDescriptorSetKHR, "vkCmdPushDescriptorSetKHR")
#undef DEVICE_FN
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, cpi.queueFamilyIndex = family;
    CHECK(vkCreateCommandPool(dev.device, &cpi, nullptr, &cmd_pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = cmd_pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
    CHECK(vkAllocateCommandBuffers(dev.device, &cai, &up) == VK_SUCCESS);
    CHECK(vkAllocateCommandBuffers(dev.device, &cai, &side) == VK_SUCCESS);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(dev.device, &fci, nullptr, &fence) == VK_SUCCESS);
    void* map = nullptr;
    arena_size = arena_bytes;
    VmaAllocation none = nullptr;
    CHECK(create_buffer(arena_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, arena, none, &map));
    arena_map = static_cast<uint8_t*>(map);
    return 0;
}

// ---- the textures
struct Vector { uint32_t bw, bh; uint8_t block[16]; };
std::vector<Vector> vectors;
void load_vectors(const char* path) {
    FILE* f = std::fopen(path, "rb");
    CHECK(f);
    std::vector<uint8_t> v;
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) v.insert(v.end(), buf, buf + n);
    std::fclose(f);
    CHECK(v.size() >= 12 && !std::memcmp(v.data(), "ASTCVEC1", 8));
    const uint32_t count = v[8] | v[9] << 8 | v[10] << 16 | (uint32_t)v[11] << 24;
    for (uint32_t i = 0; i < count; i++) {
        Vector x{v[12 + i * 36], v[13 + i * 36], {}};
        std::memcpy(x.block, &v[12 + i * 36 + 4], 16);
        vectors.push_back(x);
    }
}

uint64_t next_gpu = 0x10000000;
/// A texture as create() makes one: BC3 (bc) or RGBA8 (decoded ASTC, MUTABLE with storage use), every level, its storage in
/// guest memory (block-linear, a GOB height a level), filled with astcenc's vector blocks of its footprint
Texture make_texture(uint32_t bw, uint32_t bh, uint32_t w, uint32_t h, uint32_t layers, bool bc, bool srgb, uint32_t seed) {
    Texture t;
    t.block_w = (int)bw, t.block_h = (int)bh, t.width = w, t.height = h, t.layers = layers, t.bc = bc;
    t.nvn_format = srgb ? 0x87 : 0x79;
    t.levels = 1;
    while ((std::max(w, h) >> t.levels) > 0) t.levels++;
    t.format = bc ? VK_FORMAT_BC3_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
    t.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!bc) t.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    t.d.width = w, t.d.height = h, t.d.levels = t.levels, t.d.bw = bw, t.d.bh = bh;
    uint64_t off = 0;
    uint32_t at = seed % (uint32_t)vectors.size();
    t.linear.resize(t.levels);
    for (uint32_t l = 0; l < t.levels; l++) {
        const uint32_t lw = std::max(1u, w >> l), lh = std::max(1u, h >> l), bx = (lw + bw - 1) / bw, by = (lh + bh - 1) / bh;
        unsigned th = 0;   // (NVN's GOB height shrinks with the level: here up to 4 GOBs, as many as its rows of GOBs fill)
        while (th < 2 && (8u << (th + 1)) <= by) th++;
        t.d.tile_h.push_back(th);
        t.d.offset.push_back(off);
        off += texdecode::block_linear_size(16, bx, by, 1, th, 0);
        for (uint32_t k = 0; k < bx * by * layers; k++) {
            while (vectors[at].bw != bw || vectors[at].bh != bh) at = (at + 1) % (uint32_t)vectors.size();
            t.linear[l].insert(t.linear[l].end(), vectors[at].block, vectors[at].block + 16);
            at = (at + 3) % (uint32_t)vectors.size();
        }
    }
    t.d.offset.push_back(off);
    t.L.layer_size = off;
    t.gpu = next_gpu, next_gpu += (off * layers + 0xFFFF) & ~0xFFFFull;
    std::vector<uint8_t>& g = guest[t.gpu];
    g.assign(off * layers, 0);
    for (uint32_t z = 0; z < layers; z++)
        for (uint32_t l = 0; l < t.levels; l++) {
            const uint32_t lw = std::max(1u, w >> l), lh = std::max(1u, h >> l), bx = (lw + bw - 1) / bw, by = (lh + bh - 1) / bh;
            const size_t n = (size_t)bx * by * 16, sz = (size_t)(t.d.offset[l + 1] - t.d.offset[l]);
            std::vector<uint8_t> one(sz);
            CHECK(texdecode::swizzle(one, std::span<const uint8_t>(&t.linear[l][z * n], n), 16, bx, by, 1, t.d.tile_h[l], 0));
            std::memcpy(&g[z * off + t.d.offset[l]], one.data(), sz);
        }
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags = bc ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ii.imageType = VK_IMAGE_TYPE_2D, ii.format = t.format, ii.extent = {w, h, 1}, ii.mipLevels = t.levels, ii.arrayLayers = layers;
    ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL, ii.usage = t.usage;
    CHECK(vkCreateImage(dev.device, &ii, nullptr, &t.image) == VK_SUCCESS);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev.device, t.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = find_memory_type(dev.memory, req.memoryTypeBits, 0);
    CHECK(vkAllocateMemory(dev.device, &ai, nullptr, &t.memory) == VK_SUCCESS);
    CHECK(vkBindImageMemory(dev.device, t.image, t.memory, 0) == VK_SUCCESS);
    // (the renderer keeps its textures in GENERAL from their making on)
    begin(side);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image, b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.levels, 0, layers};
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    submit_wait(side);
    return t;
}

/// What an image level holds (every layer): RGBA8 texels, or BC3 blocks row by row
std::vector<uint8_t> read_level(const Texture& t, uint32_t level) {
    const uint32_t w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level);
    const size_t layer_bytes = t.bc ? (size_t)((w + 3) / 4) * ((h + 3) / 4) * 16 : (size_t)w * h * 4;
    VkBuffer buf{};
    void* map = nullptr;
    VmaAllocation none = nullptr;
    CHECK(create_buffer(layer_bytes * t.layers, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, buf, none, &map));
    begin(side);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, t.layers};
    r.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(side, t.image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &r);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    submit_wait(side);
    std::vector<uint8_t> out(static_cast<uint8_t*>(map), static_cast<uint8_t*>(map) + layer_bytes * t.layers);
    vkDestroyBuffer(dev.device, buf, nullptr);
    return out;
}

/// The converter dispatched alone, as the fixture tests/astc_decoder_gpu.cpp does, on one level of a texture (every layer):
/// its BC3 blocks, the expected content of the level
std::vector<uint8_t> converter_alone(const Texture& t, uint32_t level) {
    const uint32_t w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level);
    const uint32_t bx = (w + t.block_w - 1) / t.block_w, by = (h + t.block_h - 1) / t.block_h, th = t.d.tile_h[level];
    const uint64_t stride = texdecode::block_linear_size(16, bx, by, 1, th, 0);
    VkBuffer in{}, out{};
    void *imap = nullptr, *omap = nullptr;
    VmaAllocation none = nullptr;
    const size_t blocks = (size_t)((w + 3) / 4) * ((h + 3) / 4) * t.layers;
    CHECK(create_buffer(stride * t.layers, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, in, none, &imap));
    CHECK(create_buffer(blocks * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, out, none, &omap));
    const size_t n = (size_t)bx * by * 16;
    for (uint32_t z = 0; z < t.layers; z++) {
        std::vector<uint8_t> one(stride);
        CHECK(texdecode::swizzle(one, std::span<const uint8_t>(&t.linear[level][z * n], n), 16, bx, by, 1, th, 0));
        std::memcpy(static_cast<uint8_t*>(imap) + z * stride, one.data(), stride);
    }
    const astc_convert::Tile tile = astc_convert::tile_of((uint32_t)t.block_w, (uint32_t)t.block_h);
    astc_convert::Push pc{};
    pc.block_dims[0] = (uint32_t)t.block_w, pc.block_dims[1] = (uint32_t)t.block_h, pc.layer_stride = (uint32_t)stride;
    pc.x_shift = 9 + th, pc.block_size = ((bx * 16 + 63) >> 6) << pc.x_shift, pc.block_height = th, pc.block_height_mask = (1u << th) - 1;
    pc.native_tiling = 1, pc.blocks_x = bx, pc.blocks_y = by, pc.srgb = t.nvn_format >= 0x87 && t.nvn_format <= 0x94;
    pc.width = w, pc.height = h, pc.tile_w = tile.gx, pc.tile_h = tile.gy, pc.out_offset = 0, pc.mode = astc_convert::kBc3;
    begin(side);
    vkCmdBindPipeline(side, VK_PIPELINE_BIND_POINT_COMPUTE, conv_pipe[tile.cap == astc_convert::kTileSmall ? 0 : 1]);
    VkDescriptorBufferInfo bi[2] = {{in, 0, VK_WHOLE_SIZE}, {out, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (int i = 0; i < 2; i++)
        wr[i].dstBinding = (uint32_t)i, wr[i].descriptorCount = 1, wr[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        wr[i].pBufferInfo = &bi[i];
    vkCmdPushDescriptorSetKHR(side, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 2, wr);
    vkCmdPushConstants(side, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(side, (bx + tile.gx - 1) / tile.gx, (by + tile.gy - 1) / tile.gy, t.layers);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    submit_wait(side);
    std::vector<uint8_t> result(static_cast<uint8_t*>(omap), static_cast<uint8_t*>(omap) + blocks * 16);
    vkDestroyBuffer(dev.device, in, nullptr);
    vkDestroyBuffer(dev.device, out, nullptr);
    return result;
}

/// The image encoder dispatched alone on a region of a decoded texture (its UINT view): the expected blocks of a copy into BC3
std::vector<uint8_t> encoder_alone(Texture& src, uint32_t level, uint32_t layer, int32_t sx, int32_t sy, uint32_t w, uint32_t h, uint32_t n) {
    const size_t blocks = (size_t)((w + 3) / 4) * ((h + 3) / 4) * n;
    VkBuffer out{};
    void* omap = nullptr;
    VmaAllocation none = nullptr;
    CHECK(create_buffer(blocks * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, out, none, &omap));
    const VkImageView view = astc_target_view(&src, level);
    CHECK(view);
    begin(side);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(side, VK_PIPELINE_BIND_POINT_COMPUTE, enc_pipe);
    VkDescriptorImageInfo ii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo ob{out, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    wr[0].dstBinding = 0, wr[0].descriptorCount = 1, wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, wr[0].pImageInfo = &ii;
    wr[1].dstBinding = 1, wr[1].descriptorCount = 1, wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, wr[1].pBufferInfo = &ob;
    vkCmdPushDescriptorSetKHR(side, VK_PIPELINE_BIND_POINT_COMPUTE, enc_layout, 0, 2, wr);
    const astc_convert::ImagePush pc{sx, sy, layer, w, h, 0};
    vkCmdPushConstants(side, enc_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(side, ((w + 3) / 4 + 7) / 8, ((h + 3) / 4 + 7) / 8, n);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    submit_wait(side);
    std::vector<uint8_t> result(static_cast<uint8_t*>(omap), static_cast<uint8_t*>(omap) + blocks * 16);
    vkDestroyBuffer(dev.device, out, nullptr);
    return result;
}

/// texdecode's decode of a level (every layer), the renderer's error colour
std::vector<uint8_t> reference(const Texture& t, uint32_t level) {
    const uint32_t w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level);
    std::vector<uint8_t> rgba((size_t)w * h * 4 * t.layers);
    CHECK(texdecode::astc_decode(t.linear[level], w, h, t.layers, (uint32_t)t.block_w, (uint32_t)t.block_h,
                                 t.nvn_format >= 0x87 && t.nvn_format <= 0x94, rgba, texdecode::Rgba8{0, 0, 0, 0}) >= 0);
    return rgba;
}

/// A BC3 level's blocks decoded from the format's definition (the alpha ramps and colour thirds exact) against texels: the PSNR
double bc3_psnr(const std::vector<uint8_t>& blocks, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t layers) {
    const uint32_t cols = (w + 3) / 4, rows = (h + 3) / 4;
    double sse = 0;
    uint64_t n = 0;
    for (uint32_t z = 0; z < layers; z++)
        for (uint32_t by = 0; by < rows; by++)
            for (uint32_t bx = 0; bx < cols; bx++) {
                uint32_t wd[4];
                std::memcpy(wd, &blocks[(((size_t)z * rows + by) * cols + bx) * 16], 16);
                const uint32_t a0 = wd[0] & 255, a1 = (wd[0] >> 8) & 255;
                float ap[8] = {(float)a0, (float)a1};
                if (a0 > a1) for (int k = 2; k < 8; k++) ap[k] = ((8 - k) * ap[0] + (k - 1) * ap[1]) / 7.0f;
                else {
                    for (int k = 2; k < 6; k++) ap[k] = ((6 - k) * ap[0] + (k - 1) * ap[1]) / 5.0f;
                    ap[6] = 0, ap[7] = 255;
                }
                const uint64_t abits = (uint64_t)wd[0] >> 16 | (uint64_t)wd[1] << 16;
                float p[4][3];
                for (int e = 0; e < 2; e++) {
                    const uint32_t c = e ? wd[2] >> 16 : wd[2] & 0xFFFF, r = c >> 11, g = (c >> 5) & 63, b = c & 31;
                    p[e][0] = (float)(r << 3 | r >> 2), p[e][1] = (float)(g << 2 | g >> 4), p[e][2] = (float)(b << 3 | b >> 2);
                }
                for (int k = 0; k < 3; k++) p[2][k] = (2 * p[0][k] + p[1][k]) / 3, p[3][k] = (p[0][k] + 2 * p[1][k]) / 3;
                for (uint32_t i = 0; i < 16; i++) {
                    const uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x >= w || y >= h) continue;
                    const uint8_t* e = &rgba[(((size_t)z * h + y) * w + x) * 4];
                    const uint32_t ci = (wd[3] >> (2 * i)) & 3;
                    for (int c = 0; c < 3; c++) sse += (p[ci][c] - e[c]) * (p[ci][c] - e[c]);
                    sse += (ap[(abits >> (3 * i)) & 7] - e[3]) * (ap[(abits >> (3 * i)) & 7] - e[3]);
                    n += 4;
                }
            }
    return sse <= 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 * (double)n / sse);
}

/// The two-step route's cheaper encode half (RX_VK_ASTC_BC_SPLIT=2) dispatched alone on texdecode's decode of a level (every layer),
/// packed in a buffer as the two steps' decode stores it: the blocks that route must give a level it takes in two steps
std::vector<uint8_t> fast_alone(const Texture& t, uint32_t level) {
    const uint32_t w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level), cols = (w + 3) / 4, rows = (h + 3) / 4;
    const std::vector<uint8_t> texels = reference(t, level);   // (R, G, B, A bytes: the words R | G << 8 | B << 16 | A << 24)
    VkBuffer in{}, out{};
    void *imap = nullptr, *omap = nullptr;
    VmaAllocation none = nullptr;
    const size_t blocks = (size_t)cols * rows * t.layers;
    CHECK(create_buffer(texels.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, in, none, &imap));
    CHECK(create_buffer(blocks * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, out, none, &omap));
    std::memcpy(imap, texels.data(), texels.size());
    begin(side);
    vkCmdBindPipeline(side, VK_PIPELINE_BIND_POINT_COMPUTE, split_enc_pipe[1]);
    VkDescriptorBufferInfo bi[2] = {{in, 0, VK_WHOLE_SIZE}, {out, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (int i = 0; i < 2; i++)
        wr[i].dstBinding = (uint32_t)i, wr[i].descriptorCount = 1, wr[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        wr[i].pBufferInfo = &bi[i];
    vkCmdPushDescriptorSetKHR(side, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 2, wr);
    const astc_convert::TexelsPush pc{0, w, h, 0};
    vkCmdPushConstants(side, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(side, (cols + 7) / 8, (rows + 7) / 8, t.layers);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(side, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    submit_wait(side);
    std::vector<uint8_t> result(static_cast<uint8_t*>(omap), static_cast<uint8_t*>(omap) + blocks * 16);
    vkDestroyBuffer(dev.device, in, nullptr);
    vkDestroyBuffer(dev.device, out, nullptr);
    return result;
}

int problems = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { if (problems++ < 12) { std::printf("MISMATCH: " __VA_ARGS__); std::printf("\n"); } } } while (0)
uint32_t route = 0;   // (the BC3 route the uploads take, dev.policy.astc_bc_split)

/// Every level of a texture as the expected content: RGBA8 equal to texdecode; BC3 equal to the converter alone (routes 0 and 1: the
/// two steps with the converter's encode half give its very blocks), or, for a level route 2 takes in two steps, to its cheaper
/// encode half alone; and near texdecode
uint64_t check_texture(const char* name, Texture& t) {
    uint64_t compared = 0;
    for (uint32_t l = 0; l < t.levels; l++) {
        const std::vector<uint8_t> got = read_level(t, l), want = reference(t, l);
        const uint32_t w = std::max(1u, t.width >> l), h = std::max(1u, t.height >> l);
        if (!t.bc) {
            EXPECT(got == want, "%s level %u (%ux%u x%u): RGBA8 not equal to texdecode", name, l, w, h, t.layers);
        } else {
            const bool fast = route == 2 && (uint64_t)w * h <= kBc3TexelsWords;   // (a level the two steps' buffer holds a layer of)
            EXPECT(got == (fast ? fast_alone(t, l) : converter_alone(t, l)), "%s level %u (%ux%u x%u): BC3 not %s's blocks for it",
                   name, l, w, h, t.layers, fast ? "the cheaper encode half" : "the converter");
            const double db = bc3_psnr(got, want, w, h, t.layers);
            EXPECT(db >= 20.0, "%s level %u: BC3 %.2f dB from texdecode's decode", name, l, db);
        }
        compared += (uint64_t)w * h * t.layers;
    }
    return compared;
}

/// Synchronization validation is live and sees the converter's writes: a dispatch writing a buffer through push descriptors, then a
/// copy reading it with no barrier between, must be reported (a hazard the layer cannot see would make the checks below hollow).
/// What it does not see (layer 1.4.341, its shader-access heuristic): two dispatches writing one buffer with no barrier between.
/// So a failed upload's barrier (invariant 8) is checked by tests/test_astc_upload_chunking.py's recorded order, not here
bool hazard_seen() {
    VkBuffer in{}, out{}, dst{};
    VmaAllocation none = nullptr;
    CHECK(create_buffer(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, in, none, nullptr));
    CHECK(create_buffer(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, out, none, nullptr));
    CHECK(create_buffer(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, dst, none, nullptr));
    astc_convert::Push pc{};
    pc.block_dims[0] = pc.block_dims[1] = 4, pc.blocks_x = pc.blocks_y = 1, pc.width = pc.height = 4, pc.tile_w = pc.tile_h = 8;
    pc.x_shift = 9, pc.block_size = 512, pc.layer_stride = 512, pc.native_tiling = 1;
    const int before = validation_errors.load();
    begin(side);
    vkCmdBindPipeline(side, VK_PIPELINE_BIND_POINT_COMPUTE, conv_pipe[0]);
    VkDescriptorBufferInfo bi[2] = {{in, 0, VK_WHOLE_SIZE}, {out, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (int i = 0; i < 2; i++)
        wr[i].dstBinding = (uint32_t)i, wr[i].descriptorCount = 1, wr[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        wr[i].pBufferInfo = &bi[i];
    vkCmdPushDescriptorSetKHR(side, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 2, wr);
    vkCmdPushConstants(side, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(side, 1, 1, 1);
    PFN_vkCmdCopyBuffer copy = reinterpret_cast<PFN_vkCmdCopyBuffer>(vkGetDeviceProcAddr(dev.device, "vkCmdCopyBuffer"));
    const VkBufferCopy r{0, 0, 16};
    copy(side, out, dst, 1, &r);   // (no barrier: a read after write)
    submit_wait(side);
    const bool seen = validation_errors.load() > before;
    validation_errors.store(before);
    std::printf("synchronization validation %s a dispatch's write read by a copy with no barrier between\n", seen ? "reports" : "does NOT report");
    return seen;
}

/// (--hazard-selftest: run alone by tests/test_astc_upload_gpu.py, in a process of its own, as its report is a validation error)
int hazard_selftest(const char* device) {
    const int opened = open_device(device);
    if (opened) return opened == 2 ? 0 : 1;
    CHECK(astc_ready() && bc_ready());
    const bool seen = hazard_seen();
    std::printf("HAZARD-SELFTEST seen=%d\n", seen ? 1 : 0);
    return seen ? 0 : 1;
}

void destroy_texture(Texture& t) {
    for (auto& [key, view] : t.views) vkDestroyImageView(dev.device, view, nullptr);
    t.views.clear();
    vkDestroyImage(dev.device, t.image, nullptr);
    vkFreeMemory(dev.device, t.memory, nullptr);
    guest.erase(t.gpu);
    t.image = VK_NULL_HANDLE, t.memory = VK_NULL_HANDLE;
}

int run(const char* device) {
    const int opened = open_device(device);
    if (opened) return opened == 2 ? 0 : 1;
    dev.policy.astc_bc_split = 1;   // (bc_ready makes the two-step route's pipelines too; each pass below picks its route)
    CHECK(astc_ready() && bc_ready() && bc3_split_route() == 1);
    dev.props.limits.minStorageBufferOffsetAlignment = std::max<VkDeviceSize>(dev.props.limits.minStorageBufferOffsetAlignment, 16);
    const VkDeviceSize alignment = dev.props.limits.minStorageBufferOffsetAlignment;
    static const char* const kRoute[3] = {"one pass", "two steps", "two steps, cheaper encode half"};
    for (route = 0; route < 3; route++) {
        dev.policy.astc_bc_split = route;
        CHECK(bc3_split_route() == route);
        const int problems_before = problems, flushes_0 = flushes;
        uint64_t texels = 0;
        int textures = 0;
        char name[96];
        const auto named = [&](const char* what) { std::snprintf(name, sizeof name, "%s (%s)", what, kRoute[route]); return name; };

        // 1. one recording: BC3 5x5 (small tile class) and 8x6 sRGB (large), RGBA8 5x5; chunks cross (RX_VK_ASTC_CHUNK_MPX=1) and the
        // 128 KB output buffer fills mid-level (the 5x5's first level is 2,835 blocks a layer, 6 layers); in two steps the 160 KB
        // texel buffer fills too (a layer of the 8x6's first level, 25,641 texels, a run), and the 5x5's first level (45,000 texels
        // a layer) takes the converter
        Texture a = make_texture(5, 5, 250, 180, 6, true, false, 1);
        Texture b = make_texture(8, 6, 333, 77, 3, true, true, 2);
        Texture c = make_texture(5, 5, 250, 180, 6, false, false, 3);
        Texture src = make_texture(4, 4, 100, 100, 2, false, false, 4);
        Texture dst = make_texture(4, 4, 100, 100, 2, true, false, 5);
        recording_begin();
        for (Texture* t : {&a, &b, &c, &src, &dst}) CHECK(upload_astc_gpu(*t, t->L.layer_size * t->layers, nullptr) || !(std::printf("%s\n", astc_fail), 1));
        recording_submit();
        EXPECT(flushes > flushes_0, "the uploads crossed no chunk flush (%s)", kRoute[route]);
        EXPECT(route == 0 || bc3_texels_have, "the two steps did not make their texel buffer");
        for (auto [n, t] : std::initializer_list<std::pair<const char*, Texture*>>{{"BC3 5x5", &a}, {"BC3 8x6 sRGB", &b}, {"RGBA8 5x5", &c},
                                                                                    {"RGBA8 4x4 source", &src}, {"BC3 4x4 destination", &dst}})
            texels += check_texture(named(n), *t), textures++;

        // 2. a copy from the decoded texture into the BC3 one (texture_copy_into_bc, on another command buffer, as vk_xfer.cpp's copy):
        // a region inside level 0, both layers; and one reaching level 1's odd edge (50 x 50: 2 x 2 texels at 48, 48), the AMD per-layer
        // regions on for it. The image encoder's, whatever the route: once
        if (route == 0) {
            const std::vector<uint8_t> before0 = read_level(dst, 0), before1 = read_level(dst, 1);
            VkBuffer spare{};
            VmaAllocation none = nullptr;
            CHECK(create_buffer(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, spare, none, nullptr));
            begin(side);
            texture_begin_recording(up, ++recording);   // (the recording's state, as the replay starts one)
            {   // (bc3_out read earlier in the same command buffer, as a batch's copy reads it: the copy-in's encoder must come after)
                PFN_vkCmdCopyBuffer copy = reinterpret_cast<PFN_vkCmdCopyBuffer>(vkGetDeviceProcAddr(dev.device, "vkCmdCopyBuffer"));
                const VkBufferCopy r{0, 0, 4096};
                copy(side, bc3_out, spare, 1, &r);
                note_other_work();
            }
            CHECK(texture_copy_into_bc(side, &src, 0, 0, 12, 20, &dst, 0, 0, 8, 4, 40, 24, 2));
            dev.policy.bc_copy_per_layer = true;
            CHECK(texture_copy_into_bc(side, &src, 1, 0, 30, 6, &dst, 1, 0, 48, 48, 2, 2, 2));
            dev.policy.bc_copy_per_layer = false;
            CHECK(!texture_copy_into_bc(side, &src, 0, 0, 0, 0, &dst, 0, 0, 2, 0, 8, 8, 2));   // (a destination not on a block: refused)
            CHECK(!texture_copy_into_bc(side, &src, 0, 0, 0, 0, &dst, 0, 0, 0, 0, 6, 8, 2));   // (part of a block, not at the edge: refused)
            submit_wait(side);
            for (uint32_t l = 0; l < 2; l++) {
                const std::vector<uint8_t> after = read_level(dst, l), before = l ? before1 : before0;
                const std::vector<uint8_t> want = l ? encoder_alone(src, 1, 0, 30, 6, 2, 2, 2) : encoder_alone(src, 0, 0, 12, 20, 40, 24, 2);
                const uint32_t w = std::max(1u, dst.width >> l), h = std::max(1u, dst.height >> l), cols = (w + 3) / 4, rows = (h + 3) / 4;
                const uint32_t x0 = l ? 12 : 2, y0 = l ? 12 : 1, rw = l ? 1 : 10, rh = l ? 1 : 6;   // (the region in blocks)
                uint64_t in_region = 0, other = 0;
                for (uint32_t z = 0; z < 2; z++)
                    for (uint32_t by = 0; by < rows; by++)
                        for (uint32_t bx = 0; bx < cols; bx++) {
                            const size_t at = (((size_t)z * rows + by) * cols + bx) * 16;
                            const bool in = bx >= x0 && bx < x0 + rw && by >= y0 && by < y0 + rh;
                            const uint8_t* expect = in ? &want[(((size_t)z * rh + (by - y0)) * rw + (bx - x0)) * 16] : &before[at];
                            (in ? in_region : other) += std::memcmp(&after[at], expect, 16) != 0;
                        }
                EXPECT(!in_region && !other, "copy into BC3 level %u: %llu region blocks not the image encoder's, %llu others changed", l,
                       (unsigned long long)in_region, (unsigned long long)other);
            }
        }

        // 3. the AMD per-layer regions for whole uploads; storage offsets that need a repack (alignment 1024 > the levels' 512-byte
        // steps); then a failed upload (the repack's staging refused after the first level's dispatch) and the next texture, in one
        // recording: synchronization validation sees whether the failure left the output buffer's writes unordered
        dev.policy.bc_copy_per_layer = true;
        dev.props.limits.minStorageBufferOffsetAlignment = std::max<VkDeviceSize>(alignment, 1024);
        Texture d = make_texture(5, 5, 250, 180, 6, true, false, 1);   // (a's blocks: the same content through other copies)
        Texture e = make_texture(6, 6, 90, 70, 3, true, false, 6);
        Texture f = make_texture(6, 6, 90, 70, 3, true, false, 7);
        recording_begin();
        CHECK(upload_astc_gpu(d, d.L.layer_size * d.layers, nullptr));
        recording_submit();
        // (a recording of its own, too small for a chunk flush between the two: e's pending writes and f's first ones share a command buffer)
        const int flushes_3 = flushes;
        recording_begin();
        fail_at = staging_calls + 2;   // (e's second slice: its first repacked level, after its level 0 was dispatched)
        const bool failed = !upload_astc_gpu(e, e.L.layer_size * e.layers, nullptr);
        fail_at = 0;
        EXPECT(failed && astc_fail && std::strstr(astc_fail, "staging"), "the refused staging did not fail the upload (%s)", astc_fail ? astc_fail : "none");
        CHECK(upload_astc_gpu(f, f.L.layer_size * f.layers, nullptr));
        recording_submit();
        EXPECT(flushes == flushes_3, "a chunk flush fell between the failed upload and the next (the failure case proves nothing then)");
        dev.policy.bc_copy_per_layer = false;
        dev.props.limits.minStorageBufferOffsetAlignment = alignment;
        EXPECT(read_level(d, 0) == read_level(a, 0) && read_level(d, 3) == read_level(a, 3), "per-layer copies made other blocks than one region");
        texels += check_texture(named("BC3 5x5, per-layer copies, repacked"), d), textures++;
        texels += check_texture(named("BC3 6x6 after a failed upload"), f), textures++;
        vkDeviceWaitIdle(dev.device);
        for (Texture* t : {&a, &b, &c, &src, &dst, &d, &e, &f}) destroy_texture(*t);
        if (problems == problems_before)
            std::printf("PASS: upload_astc_gpu, BC3 %s: %d textures, %llu texels, BC3 equal to %s alone and RGBA8 to texdecode, %d chunk "
                        "flushes; a failed upload with blocks not yet copied, then the next texture right\n", kRoute[route], textures,
                        (unsigned long long)texels, route == 2 ? "the cheaper encode half (levels in two steps) or the converter" : "the converter",
                        flushes - flushes_0);
    }

    vkDeviceWaitIdle(dev.device);
    if (validation_errors.load()) std::printf("FAIL: %d validation or synchronization error(s)\n", validation_errors.load());
    if (problems) std::printf("FAIL: %d mismatch(es)\n", problems);
    if (validation_errors.load() || problems) return 1;
    std::printf("PASS: texture_copy_into_bc wrote the image encoder's blocks into the region and nothing else, per-layer regions too\n");
    std::printf("PASS: the three BC3 routes ran with synchronization validation clean\n");
    return 0;
}

/// --bench: each BC3 route's GPU time on synthetic textures of the vector blocks (the uploads as the renderer records them), one table
int bench(const char* device, uint32_t reps, uint32_t terrain_layers, const std::vector<std::pair<uint32_t, uint32_t>>& footprints, bool quick) {
    struct Shape { uint32_t w, h, layers; };
    std::vector<Shape> shapes = {{1365, 1365, terrain_layers}, {2048, 2048, 1}, {1024, 1024, 1}, {512, 512, 1}};
    if (quick) shapes = {{1365, 1365, 2}, {256, 256, 1}};
    // (the staging arena: the biggest texture's blocks, every layer, each layer's tail aligned)
    uint64_t arena = 64ull << 20;
    for (const Shape& sh : shapes)
        for (auto [bw, bh] : footprints) {
            uint64_t layer = 0;
            for (uint32_t l = 0; (std::max(sh.w, sh.h) >> l) > 0; l++) {
                const uint32_t lw = std::max(1u, sh.w >> l), lh = std::max(1u, sh.h >> l);
                layer += texdecode::block_linear_size(16, (lw + bw - 1) / bw, (lh + bh - 1) / bh, 1, 2, 0);
            }
            arena = std::max<uint64_t>(arena, ((layer + 4095) & ~4095ull) * sh.layers + (16ull << 20));
        }
    const int opened = open_device(device, false, arena);
    if (opened) return opened == 2 ? 0 : 1;
    dev.policy.astc_bc_split = 1;
    CHECK(astc_ready() && bc_ready() && bc3_split_route() == 1);
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = 2;
    const bool stamps = dev.props.limits.timestampComputeAndGraphics && dev.props.limits.timestampPeriod > 0;
    if (stamps) CHECK(vkCreateQueryPool(dev.device, &qi, nullptr, &timer) == VK_SUCCESS);
    timer_ns = dev.props.limits.timestampPeriod;
    std::printf("BC3 routes (RX_VK_ASTC_BC_SPLIT) on %s: ms of %s a texture's upload, median of %u (chunk flushes at %llu M texels "
                "included); wall ms, submit to fence, in ()\n", dev.props.deviceName, stamps ? "GPU time (timestamps)" : "wall time",
                reps, (unsigned long long)(astc_chunk_texels() / 1000000));
    std::printf("  =0 one pass (the converter), =1 two steps (decoder, then the same encode half), =2 two steps with the cheaper encode half\n");
    std::printf("%-17s %-5s %16s %16s %16s %6s %6s %11s %11s %s\n", "texture", "fp", "=0 one pass", "=1 two steps", "=2 cheaper",
                "=1/=0", "=2/=0", "dispatches", "barriers", "=1 same as =0");
    for (const Shape& sh : shapes)
        for (auto [bw, bh] : footprints) {
            Texture t = make_texture(bw, bh, sh.w, sh.h, sh.layers, true, false, bw * 16 + bh);
            const uint64_t total = t.L.layer_size * t.layers;
            std::vector<double> gpu[3], wall[3];
            uint64_t disp[3] = {}, bars[3] = {};
            const auto once = [&](uint32_t r) {
                route = r, dev.policy.astc_bc_split = r;
                gpu_ns = wall_ns = 0;
                const uint64_t d0 = dispatches_recorded;
                const int64_t b0 = st_barriers_made.load();
                recording_begin();
                if (!upload_astc_gpu(t, total, nullptr)) {
                    std::printf("FAIL: upload_astc_gpu (route %u): %s\n", r, astc_fail ? astc_fail : "?");
                    std::exit(1);
                }
                recording_submit();
                disp[r] = dispatches_recorded - d0, bars[r] = (uint64_t)(st_barriers_made.load() - b0);
            };
            // (a warm-up a route; and whether the two steps give the one pass's blocks, on a middle level)
            const uint32_t mid = std::min(2u, t.levels - 1);
            once(0);
            const std::vector<uint8_t> one = read_level(t, mid);
            once(1);
            const bool same = read_level(t, mid) == one;
            once(2);
            for (uint32_t rep = 0; rep < reps; rep++)
                for (uint32_t k = 0; k < 3; k++) {
                    const uint32_t r = (rep + k) % 3;   // (the routes in turn, each first in a third of the rounds)
                    once(r);
                    gpu[r].push_back(stamps ? gpu_ns / 1e6 : wall_ns / 1e6), wall[r].push_back(wall_ns / 1e6);
                }
            const auto median = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
            double m[3], w[3];
            for (int r = 0; r < 3; r++) m[r] = median(gpu[r]), w[r] = median(wall[r]);
            char shape[32], fp[8], cell[3][32], dc[24], bc[24];
            std::snprintf(shape, sizeof shape, "%ux%ux%u L%u", sh.w, sh.h, sh.layers, t.levels);
            std::snprintf(fp, sizeof fp, "%ux%u", bw, bh);
            for (int r = 0; r < 3; r++) std::snprintf(cell[r], sizeof cell[r], "%.2f (%.1f)", m[r], w[r]);
            std::snprintf(dc, sizeof dc, "%llu/%llu", (unsigned long long)disp[0], (unsigned long long)disp[1]);
            std::snprintf(bc, sizeof bc, "%llu/%llu", (unsigned long long)bars[0], (unsigned long long)bars[1]);
            std::printf("%-17s %-5s %16s %16s %16s %6.2f %6.2f %11s %11s %s\n", shape, fp, cell[0], cell[1], cell[2], m[1] / m[0], m[2] / m[0],
                        dc, bc, same ? "yes" : "NO");
            std::fflush(stdout);
            vkDeviceWaitIdle(dev.device);
            destroy_texture(t);
        }
    if (timer) vkDestroyQueryPool(dev.device, timer, nullptr), timer = VK_NULL_HANDLE;
    std::printf("BENCH done (a measurement on this GPU; correctness is the fixture's: run it without --bench)\n");
    return 0;
}

int main(int argc, char** argv) {
    const char* vectors_path = nullptr;
    const char* device = nullptr;
    bool gpu = false, selftest = false, bench_mode = false, quick = false;
    uint32_t reps = 7, layers = 90;
    std::vector<std::pair<uint32_t, uint32_t>> footprints = {{4, 4}, {5, 5}, {6, 6}, {8, 8}};
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--hazard-selftest")) selftest = true;
        else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) gpu = true, device = argv[++i];
        else if (!std::strcmp(argv[i], "--gpu")) gpu = true;
        else if (!std::strcmp(argv[i], "--bench")) bench_mode = gpu = true;
        else if (!std::strcmp(argv[i], "--quick")) quick = true;
        else if (!std::strcmp(argv[i], "--reps") && i + 1 < argc) reps = (uint32_t)std::max(1, std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--layers") && i + 1 < argc) layers = (uint32_t)std::max(1, std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--footprints") && i + 1 < argc) {
            footprints.clear();
            for (const char* f = argv[++i]; *f;) {
                unsigned bw = 0, bh = 0;
                int used = 0;
                if (std::sscanf(f, "%ux%u%n", &bw, &bh, &used) != 2 || !astc_convert::tile_of(bw, bh).gx)
                    return std::fprintf(stderr, "bad --footprints (e.g. 4x4,5x5,6x6,8x8)\n"), 2;
                footprints.push_back({bw, bh});
                f += used;
                if (*f == ',') f++;
            }
        } else vectors_path = argv[i];
    }
    if (!vectors_path)
        return std::fprintf(stderr, "usage: %s vectors.vec [--gpu | --device NAME] [--bench [--reps N] [--layers N] [--footprints 4x4,...] [--quick]]\n", argv[0]), 2;
    load_vectors(vectors_path);
    CHECK(vectors.size() > 1000);
    // (the checks' chunk bound: a million texels, so the uploads cross flushes; read once, before the first upload. The bench keeps
    // the run's own, the renderer's 16 M texels unset)
    if (!bench_mode) {
#ifdef _WIN32
        _putenv_s("RX_VK_ASTC_CHUNK_MPX", "1");
#else
        setenv("RX_VK_ASTC_CHUNK_MPX", "1", 1);
#endif
    }
    if (!gpu) {
        std::printf("PASS: the upload path compiles against the fixture (%zu vector blocks); GPU execution not requested\n", vectors.size());
        return 0;
    }
    if (bench_mode) return bench(device, reps, layers, footprints, quick);
    return selftest ? hazard_selftest(device) : run(device);
}
