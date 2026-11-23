// The disk texture cache's copies on a Vulkan device (gpu/vk/tex_cache.h, tex_cache.cpp, vk_texture.cpp's tc_copies), driven by
// tests/test_tex_cache_gpu.py. For each shape: synthetic ASTC (blocks from tests/texdecode_astc_vectors.vec, swizzled as the
// game's storage) decoded level by level by the renderer's decoder (host_shaders/astc_decoder.comp) straight into an RGBA8 image,
// or into a scratch and re-encoded by its BC encoder (host_shaders/bc_encoder.comp) into a BC3 image, as the renderer's
// GPU route does (both shaders as the renderer embeds them, so the fixture follows a change to either); then
//   1. the image captured with tc_copies (cut out of vk_texture.cpp by the driver) must equal the image read back a layer of a
//      level at a time with tightly packed copies, concatenated level after level, layers packed: the payload's layout;
//   2. the capture written as a file by the store and read back by it must be the capture;
//   3. a fresh image, first filled with garbage, then given the file's payload with tc_copies, must read back as the first.
// Shapes: BC3 1365 x 1365 x 3 (11 levels, no level a multiple of 4: a layer a region everywhere), BC3 683 x 683 x 1 (10 levels),
// RGBA8 683 x 683 x 3 (10 levels), RGBA8 1365 x 1365 x 1 (11 levels): every chain down to 1 x 1. Without --device: the shapes'
// regions are checked on the CPU only (the suite has no GPU).
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "host_shaders/astc_decoder_comp_spv.h"
#include "host_shaders/bc_encoder_comp_spv.h"
#include "tex_cache.h"
#include "texdecode/texdecode.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define OK(x) CHECK((x) == VK_SUCCESS)
#define APIS(X) X(vkCreateInstance) X(vkDestroyInstance) X(vkEnumerateInstanceLayerProperties) \
X(vkEnumerateInstanceExtensionProperties) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateBuffer) \
X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) \
X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkAllocateMemory) \
X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
X(vkResetCommandPool) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) \
X(vkCmdCopyBufferToImage) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) \
X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkQueueSubmit) X(vkWaitForFences) X(vkCreateShaderModule) \
X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) \
X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) \
X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkResetDescriptorPool) X(vkUpdateDescriptorSets)
#define DECLARE(n) PFN_##n n;
APIS(DECLARE)

/// The decoder's push constants, in the order of its block: what vk_texture.cpp's AstcPush is
struct AstcPush {
    uint32_t block_dims[2], layer_stride, block_size, x_shift, block_height, block_height_mask, native_tiling, blocks_x, blocks_y, srgb;
};
namespace td = mkwvk::texdecode;
namespace tc = mkwvk::tex_cache;
#include "tc_copies_cut.inc"   // (vk_texture.cpp's tc_copies, cut out by the driver: std::vector<VkBufferImageCopy> tc_copies(...))

std::atomic<int> validation_errors{0};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

struct Case {
    const char* name;
    bool bc;
    uint32_t size, levels, layers, bw, bh;   // (the image's size, levels and layers; the ASTC footprint)
    bool srgb;                               // (an sRGB NVN format: the decoder's sRGB mode)
};
const Case kCases[] = {
    {"BC3 1365 x 1365 x 3, 11 levels", true, 1365, 11, 3, 6, 6, false},
    {"BC3 683 x 683 x 1, 10 levels", true, 683, 10, 1, 8, 8, false},
    {"BC3 683 x 683 x 3, 10 levels, sRGB mode", true, 683, 10, 3, 6, 6, true},
    {"RGBA8 683 x 683 x 3, 10 levels", false, 683, 10, 3, 5, 5, false},
    {"RGBA8 1365 x 1365 x 1, 11 levels", false, 1365, 11, 1, 4, 4, false},
    {"RGBA8 683 x 683 x 1, 10 levels, sRGB mode", false, 683, 10, 1, 5, 5, true},
};
tc::Shape shape_of(const Case& c) {
    tc::Shape s;
    s.format = c.bc ? (uint32_t)VK_FORMAT_BC3_UNORM_BLOCK : (uint32_t)VK_FORMAT_R8G8B8A8_UNORM;
    s.width = s.height = c.size, s.levels = c.levels, s.layers = c.layers;
    s.block_w = s.block_h = c.bc ? 4 : 1, s.block_bytes = c.bc ? 16 : 4;
    s.nvn_format = c.srgb ? 0x87 : 0x80, s.decode_srgb = c.srgb ? 1 : 0, s.astc_w = c.bw, s.astc_h = c.bh, s.layout = 4;
    s.d_width = s.d_height = c.size, s.d_depth = 1, s.d_levels = c.levels;
    s.layer_size = 1 << 20, s.storage_size = (1ull << 20) * c.layers;
    return s;
}

/// The regions on the CPU: what the GPU part relies on (the suite runs this without a device)
void cpu_checks() {
    for (const Case& c : kCases) {
        const tc::Shape s = shape_of(c);
        CHECK(tc::payload_bytes(s) > 0);
        const std::vector<VkBufferImageCopy> r = tc_copies(s, 256);
        uint64_t at = 256;
        for (const VkBufferImageCopy& g : r) {
            CHECK(g.bufferOffset == at);
            CHECK(g.bufferRowLength % s.block_w == 0 && g.bufferImageHeight % s.block_h == 0);
            CHECK(g.bufferRowLength >= g.imageExtent.width && g.bufferImageHeight >= g.imageExtent.height);
            at += tc::layer_bytes(s, g.imageSubresource.mipLevel) * g.imageSubresource.layerCount;
        }
        CHECK(at == 256 + tc::payload_bytes(s));
        if (c.bc && c.layers > 1) CHECK(r.size() == (size_t)c.levels * c.layers);   // (1365: every level uneven)
    }
}

struct Gpu {
    VkPhysicalDevice physical{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkDescriptorSetLayout dec_set{}, enc_set{};
    VkPipelineLayout dec_layout{}, enc_layout{};
    VkPipeline dec{}, enc{};
    VkDescriptorPool dpool{};
};
Gpu G;

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < G.memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (G.memory.memoryTypes[i].propertyFlags & want) == want) return i;
    CHECK(!"no memory type");
    return 0;
}
// (the buffers in one host-visible memory object made once, a slot each, as tests/astc_port_gpu_test.cpp says why)
constexpr VkDeviceSize kSlot = 32ull << 20;
enum Slot { kInput, kEncoded, kCapture, kReference, kFill, kAgain, kSlots };
VkDeviceMemory host_block{};
uint32_t host_type = 0;
uint8_t* host_map = nullptr;
struct Buffer {
    VkBuffer buffer{};
    uint8_t* map = nullptr;
};
Buffer slot_buffer(Slot slot, VkBufferUsageFlags usage) {
    Buffer b;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = kSlot, bi.usage = usage;
    OK(vkCreateBuffer(G.device, &bi, nullptr, &b.buffer));
    VkMemoryRequirements r{};
    vkGetBufferMemoryRequirements(G.device, b.buffer, &r);
    CHECK(r.size <= kSlot && kSlot % r.alignment == 0);
    if (!host_block) {
        host_type = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = kSlots * kSlot, ai.memoryTypeIndex = host_type;
        OK(vkAllocateMemory(G.device, &ai, nullptr, &host_block));
        void* m = nullptr;
        OK(vkMapMemory(G.device, host_block, 0, VK_WHOLE_SIZE, 0, &m));
        host_map = (uint8_t*)m;
    }
    CHECK(r.memoryTypeBits & (1u << host_type));
    OK(vkBindBufferMemory(G.device, b.buffer, host_block, slot * kSlot));
    b.map = host_map + slot * kSlot;
    return b;
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
};
Image make_image(VkFormat f, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageUsageFlags usage, bool mutable_format) {
    Image im;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags = mutable_format ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    ii.imageType = VK_IMAGE_TYPE_2D, ii.format = f, ii.extent = {w, h, 1}, ii.mipLevels = levels, ii.arrayLayers = layers;
    ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL, ii.usage = usage;
    OK(vkCreateImage(G.device, &ii, nullptr, &im.image));
    VkMemoryRequirements r{};
    vkGetImageMemoryRequirements(G.device, im.image, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = r.size, ai.memoryTypeIndex = memory_type(r.memoryTypeBits, 0);
    OK(vkAllocateMemory(G.device, &ai, nullptr, &im.memory));
    OK(vkBindImageMemory(G.device, im.image, im.memory, 0));
    return im;
}
void free_image(Image& im) {
    vkDestroyImage(G.device, im.image, nullptr);
    vkFreeMemory(G.device, im.memory, nullptr);
}
VkImageView make_view(VkImage image, VkFormat f, uint32_t level, uint32_t layers, VkImageUsageFlags usage) {
    VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    vu.usage = usage;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.pNext = &vu, vi.image = image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, vi.format = f;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, layers};
    VkImageView v{};
    OK(vkCreateImageView(G.device, &vi, nullptr, &v));
    return v;
}

void begin() {
    OK(vkResetCommandPool(G.device, G.pool, 0));
    OK(vkResetDescriptorPool(G.device, G.dpool, 0));
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    b.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    OK(vkBeginCommandBuffer(G.cmd, &b));
}
void barrier() {   // (everything before, done and visible to everything after, the host included)
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(G.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, nullptr, 0, nullptr);
}
void submit() {
    barrier();
    OK(vkEndCommandBuffer(G.cmd));
    OK(vkResetFences(G.device, 1, &G.fence));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &G.cmd;
    OK(vkQueueSubmit(G.queue, 1, &si, G.fence));
    OK(vkWaitForFences(G.device, 1, &G.fence, VK_TRUE, 120000000000ull));
}
void to_general(VkImage image, uint32_t levels, uint32_t layers) {
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image, ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
    ib.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(G.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
}
VkDescriptorSet descriptors(VkDescriptorSetLayout layout, VkBuffer buffer, VkDeviceSize range, VkImageView view, uint32_t buffer_binding) {
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = G.dpool, da.descriptorSetCount = 1, da.pSetLayouts = &layout;
    VkDescriptorSet set{};
    OK(vkAllocateDescriptorSets(G.device, &da, &set));
    VkDescriptorBufferInfo dbi{buffer, 0, range};
    VkDescriptorImageInfo dii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    wr[0].dstSet = set, wr[0].dstBinding = buffer_binding, wr[0].descriptorCount = 1;
    wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, wr[0].pBufferInfo = &dbi;
    wr[1].dstSet = set, wr[1].dstBinding = 1 - buffer_binding, wr[1].descriptorCount = 1;
    wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, wr[1].pImageInfo = &dii;
    vkUpdateDescriptorSets(G.device, 2, wr, 0, nullptr);
    return set;
}

/// Every layer of every level read back, tightly packed (bufferRowLength and bufferImageHeight 0, a layer a region), level after
/// level: the payload's layout worked out by the driver's own rule, not by tex_cache.h's
std::vector<uint8_t> read_tight(VkImage image, const tc::Shape& s, Buffer& into) {
    begin();
    barrier();
    std::vector<VkBufferImageCopy> r;
    uint64_t at = 0;
    for (uint32_t level = 0; level < s.levels; level++)
        for (uint32_t layer = 0; layer < s.layers; layer++) {
            VkBufferImageCopy c{};
            c.bufferOffset = at;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
            c.imageExtent = {tc::level_dim(s.width, level), tc::level_dim(s.height, level), 1};
            r.push_back(c);
            at += tc::layer_bytes(s, level);
        }
    CHECK(at <= kSlot);
    std::memset(into.map, 0x5A, at);
    vkCmdCopyImageToBuffer(G.cmd, image, VK_IMAGE_LAYOUT_GENERAL, into.buffer, (uint32_t)r.size(), r.data());
    submit();
    return std::vector<uint8_t>(into.map, into.map + at);
}

/// One case through the GPU route, the capture, the store and the fill; false when a byte differs (said why)
bool run_case(const Case& cs, const std::vector<uint8_t>& vec, uint32_t count, const std::string& folder, Buffer* buf) {
    const tc::Shape s = shape_of(cs);
    const uint64_t payload = tc::payload_bytes(s);
    CHECK(payload <= kSlot);
    std::vector<uint32_t> ids;
    for (uint32_t i = 0; i < count; i++)
        if (vec[12 + (size_t)i * 36] == cs.bw && vec[13 + (size_t)i * 36] == cs.bh) ids.push_back(i);
    CHECK(!ids.empty());
    const VkFormat format = cs.bc ? VK_FORMAT_BC3_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                    (cs.bc ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_STORAGE_BIT);
    Image img = make_image(format, cs.size, cs.size, cs.levels, cs.layers, usage, !cs.bc);
    begin();
    to_general(img.image, cs.levels, cs.layers);
    submit();
    // the GPU route, level by level: the level's blocks swizzled a layer at a time (the layer stride a multiple of 256), decoded
    // into the image's level (RGBA8) or a scratch re-encoded to BC3 and copied in, as upload_astc_gpu and bc_encode_into do
    uint32_t pick = cs.size;
    for (uint32_t level = 0; level < cs.levels; level++) {
        const uint32_t w = tc::level_dim(cs.size, level), h = w;
        const uint32_t bx = (w + cs.bw - 1) / cs.bw, by = (h + cs.bh - 1) / cs.bh, th = std::min(level, 4u);
        const uint64_t size = td::block_linear_size(16, bx, by, 1, th, 0), stride = (size + 255) & ~255ull;
        CHECK(stride * cs.layers <= kSlot);
        std::vector<uint8_t> lin((size_t)bx * by * 16);
        for (uint32_t z = 0; z < cs.layers; z++) {
            for (size_t k = 0; k < (size_t)bx * by; k++, pick = pick * 1103515245u + 12345u)
                std::memcpy(&lin[k * 16], &vec[12 + (size_t)ids[(pick >> 8) % ids.size()] * 36 + 4], 16);
            uint8_t* dst = buf[kInput].map + z * stride;
            std::memset(dst, 0, stride);
            CHECK(td::swizzle(std::span<uint8_t>(dst, size), lin, 16, bx, by, 1, th, 0));
        }
        AstcPush pc{};
        pc.block_dims[0] = cs.bw, pc.block_dims[1] = cs.bh, pc.layer_stride = (uint32_t)stride;
        pc.x_shift = 9 + th, pc.block_size = ((bx * 16 + 63) >> 6) << pc.x_shift;
        pc.block_height = th, pc.block_height_mask = (1u << th) - 1, pc.native_tiling = 1;
        pc.blocks_x = bx, pc.blocks_y = by, pc.srgb = s.decode_srgb;
        const uint32_t groups[3] = {(bx + 7) / 8, (by + 7) / 8, cs.layers};
        Image scratch{};
        VkImageView target{}, scratch_unorm{};
        if (cs.bc) {
            scratch = make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, cs.layers, VK_IMAGE_USAGE_STORAGE_BIT, true);
            target = make_view(scratch.image, VK_FORMAT_R8G8B8A8_UINT, 0, cs.layers, VK_IMAGE_USAGE_STORAGE_BIT);
            scratch_unorm = make_view(scratch.image, VK_FORMAT_R8G8B8A8_UNORM, 0, cs.layers, VK_IMAGE_USAGE_STORAGE_BIT);
        } else {
            target = make_view(img.image, VK_FORMAT_R8G8B8A8_UINT, level, cs.layers, VK_IMAGE_USAGE_STORAGE_BIT);
        }
        begin();
        if (cs.bc) to_general(scratch.image, 1, cs.layers);
        const VkDescriptorSet ds = descriptors(G.dec_set, buf[kInput].buffer, (cs.layers - 1) * stride + size, target, 0);
        vkCmdBindPipeline(G.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, G.dec);
        vkCmdBindDescriptorSets(G.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, G.dec_layout, 0, 1, &ds, 0, nullptr);
        vkCmdPushConstants(G.cmd, G.dec_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(G.cmd, groups[0], groups[1], groups[2]);
        if (cs.bc) {
            barrier();
            const uint32_t bx4 = (w + 3) / 4, by4 = (h + 3) / 4;
            const uint32_t push[6] = {bx4, by4, w, h, 1, 0};   // (BcPush: blocks_x, blocks_y, width, height, bc3, out_offset)
            const VkDescriptorSet es = descriptors(G.enc_set, buf[kEncoded].buffer, kSlot, scratch_unorm, 1);
            vkCmdBindPipeline(G.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, G.enc);
            vkCmdBindDescriptorSets(G.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, G.enc_layout, 0, 1, &es, 0, nullptr);
            vkCmdPushConstants(G.cmd, G.enc_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
            vkCmdDispatch(G.cmd, (bx4 + 7) / 8, (by4 + 7) / 8, cs.layers);
            barrier();
            std::vector<VkBufferImageCopy> r;   // (a layer a region: the BC image as any driver takes it)
            for (uint32_t z = 0; z < cs.layers; z++)
                r.push_back({(VkDeviceSize)z * bx4 * by4 * 16, bx4 * 4, by4 * 4, {VK_IMAGE_ASPECT_COLOR_BIT, level, z, 1}, {0, 0, 0}, {w, h, 1}});
            vkCmdCopyBufferToImage(G.cmd, buf[kEncoded].buffer, img.image, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)r.size(), r.data());
        }
        submit();
        vkDestroyImageView(G.device, target, nullptr);
        if (cs.bc) vkDestroyImageView(G.device, scratch_unorm, nullptr), free_image(scratch);
    }
    const std::vector<uint8_t> reference = read_tight(img.image, s, buf[kReference]);
    CHECK(reference.size() == payload);

    // 1. the capture: tc_copies from the image into a buffer
    begin();
    barrier();
    std::memset(buf[kCapture].map, 0x3C, payload + 64);
    const std::vector<VkBufferImageCopy> regions = tc_copies(s, 0);
    vkCmdCopyImageToBuffer(G.cmd, img.image, VK_IMAGE_LAYOUT_GENERAL, buf[kCapture].buffer, (uint32_t)regions.size(), regions.data());
    submit();
    const std::vector<uint8_t> capture(buf[kCapture].map, buf[kCapture].map + payload);
    bool ok = true;
    if (capture != reference) std::printf("MISMATCH %s: the capture is not the image's layers packed level after level\n", cs.name), ok = false;
    if (buf[kCapture].map[payload] != 0x3C) std::printf("MISMATCH %s: the capture wrote past the payload\n", cs.name), ok = false;

    // 2. written by the store and read back by it
    tc::Settings st;
    st.dir = folder, st.stamp = 0x5157, st.cap_bytes_exact = 1ull << 30, st.disk_floor = false;
    CHECK(tc::open(st));
    for (int i = 0; i < 4000 && !tc::ready(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(tc::ready());
    tc::Header h;
    h.stamp = st.stamp, h.blocks_hash = 0xB10C5 + cs.size * 31 + cs.layers, h.shape = s;
    h.key = tc::fold_key(h.blocks_hash, s, h.stamp), h.payload_bytes = payload;
    tc::Job job;
    job.header = h, job.data = capture.data(), job.cookie = 7;
    CHECK(tc::write(job) == tc::WriteResult::queued);
    bool back = false;
    for (int i = 0; i < 20000 && !back; i++) {
        for (uint64_t c : tc::written()) back = back || c == 7;
        if (!back) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(back && tc::find(h.key));
    tc::close(5000);
    CHECK(tc::open(st));
    for (int i = 0; i < 4000 && !tc::ready(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::memset(buf[kFill].map, 0xE7, payload + 512);
    CHECK(tc::read(h, buf[kFill].map + 256) == tc::ReadResult::ok);   // (at 256: the staging's offset is not 0 in the renderer)
    tc::close(5000);
    if (std::memcmp(buf[kFill].map + 256, capture.data(), payload))
        std::printf("MISMATCH %s: the file read back is not the capture\n", cs.name), ok = false;

    // 3. a fresh image, garbage first (plain copies of 0xA5), then the file's payload with tc_copies at offset 256
    Image fresh = make_image(format, cs.size, cs.size, cs.levels, cs.layers, usage, !cs.bc);
    begin();
    to_general(fresh.image, cs.levels, cs.layers);
    barrier();
    std::memset(buf[kAgain].map, 0xA5, payload);
    {
        std::vector<VkBufferImageCopy> g;
        uint64_t at = 0;
        for (uint32_t level = 0; level < s.levels; level++)
            for (uint32_t layer = 0; layer < s.layers; layer++) {
                VkBufferImageCopy c{};
                c.bufferOffset = at, c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
                c.imageExtent = {tc::level_dim(s.width, level), tc::level_dim(s.height, level), 1};
                g.push_back(c);
                at += tc::layer_bytes(s, level);
            }
        vkCmdCopyBufferToImage(G.cmd, buf[kAgain].buffer, fresh.image, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)g.size(), g.data());
    }
    barrier();
    const std::vector<VkBufferImageCopy> fill = tc_copies(s, 256);
    vkCmdCopyBufferToImage(G.cmd, buf[kFill].buffer, fresh.image, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)fill.size(), fill.data());
    submit();
    const std::vector<uint8_t> filled = read_tight(fresh.image, s, buf[kAgain]);
    if (filled != reference) {
        size_t first = 0;
        while (first < filled.size() && filled[first] == reference[first]) first++;
        std::printf("MISMATCH %s: the image filled from the file differs from the decoded one, first at byte %zu of %llu\n", cs.name,
                    first, (unsigned long long)payload);
        ok = false;
    }
    free_image(fresh);
    free_image(img);
    std::printf("%s %s: %zu regions, %llu bytes\n", ok ? "ok" : "BAD", cs.name, regions.size(), (unsigned long long)payload);
    return ok;
}

VkPipeline make_pipeline(const uint32_t* code, size_t bytes, VkPipelineLayout layout) {
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule module{};
    OK(vkCreateShaderModule(G.device, &mi, nullptr, &module));
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = module, cpi.stage.pName = "main", cpi.layout = layout;
    VkPipeline p{};
    OK(vkCreateComputePipelines(G.device, VK_NULL_HANDLE, 1, &cpi, nullptr, &p));
    vkDestroyShaderModule(G.device, module, nullptr);
    return p;
}
void make_layout(VkDescriptorType b0, VkDescriptorType b1, uint32_t push, VkDescriptorSetLayout& set, VkPipelineLayout& layout) {
    const VkDescriptorSetLayoutBinding b[2] = {{0, b0, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, b1, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2, li.pBindings = b;
    OK(vkCreateDescriptorSetLayout(G.device, &li, nullptr, &set));
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1, pli.pSetLayouts = &set, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pr;
    OK(vkCreatePipelineLayout(G.device, &pli, nullptr, &layout));
}

int run_gpu(const std::vector<uint8_t>& vec, uint32_t count, const char* device_name, const std::string& folder) {
#ifdef _WIN32
    HMODULE loader = LoadLibraryW(L"vulkan-1.dll");
    auto symbol = [&](const char* name) { return loader ? (void*)GetProcAddress(loader, name) : nullptr; };
#else
    void* loader = dlopen("libvulkan.so.1", RTLD_NOW);
    auto symbol = [&](const char* name) { return loader ? dlsym(loader, name) : nullptr; };
#endif
    if (!loader) { std::printf("UNAVAILABLE: no Vulkan loader\n"); return 77; }
    bool ready = true;
#define LOAD(n) n = reinterpret_cast<PFN_##n>(symbol(#n)); ready = ready && n;
    APIS(LOAD)
#undef LOAD
    auto gip = reinterpret_cast<PFN_vkGetInstanceProcAddr>(symbol("vkGetInstanceProcAddr"));
    if (!ready || !gip) { std::printf("UNAVAILABLE: Vulkan entry points missing\n"); return 77; }
    uint32_t nl = 0;
    OK(vkEnumerateInstanceLayerProperties(&nl, nullptr));
    std::vector<VkLayerProperties> lp(nl);
    OK(vkEnumerateInstanceLayerProperties(&nl, lp.data()));
    uint32_t ne = 0;
    OK(vkEnumerateInstanceExtensionProperties(nullptr, &ne, nullptr));
    std::vector<VkExtensionProperties> ep(ne);
    OK(vkEnumerateInstanceExtensionProperties(nullptr, &ne, ep.data()));
    bool validation = false, debug_utils = false;
    for (const auto& l : lp) validation |= !std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation");
    for (const auto& e : ep) debug_utils |= !std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT db{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    db.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    db.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    db.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) -> VkBool32 {
        if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            validation_errors.fetch_add(1);
            std::fprintf(stderr, "validation: %s\n", data->pMessage);
        }
        return VK_FALSE;
    };
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (validation) ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer;
    if (validation && debug_utils) ici.enabledExtensionCount = 1, ici.ppEnabledExtensionNames = &extension, ici.pNext = &db;
    VkInstance instance{};
    const VkResult ir = vkCreateInstance(&ici, nullptr, &instance);
    if (ir == VK_ERROR_INCOMPATIBLE_DRIVER || ir == VK_ERROR_INITIALIZATION_FAILED) { std::printf("UNAVAILABLE: no Vulkan instance\n"); return 77; }
    OK(ir);
    VkDebugUtilsMessengerEXT messenger{};
    auto destroy_debug = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(gip(instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (validation && debug_utils) {
        auto create_debug = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(gip(instance, "vkCreateDebugUtilsMessengerEXT"));
        CHECK(create_debug && destroy_debug && create_debug(instance, &db, nullptr, &messenger) == VK_SUCCESS);
    }
    std::printf("Khronos validation: %s\n", validation ? (debug_utils ? "enabled" : "enabled; debug utils unavailable") : "unavailable");
    uint32_t np = 0;
    OK(vkEnumeratePhysicalDevices(instance, &np, nullptr));
    std::vector<VkPhysicalDevice> devices(np);
    OK(vkEnumeratePhysicalDevices(instance, &np, devices.data()));
    const std::string wanted = lower(device_name);
    uint32_t family = UINT32_MAX;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceFeatures have{};
    for (auto d : devices) {   // (the named device only: no fallback to another)
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(d, &p);
        if (p.apiVersion < VK_API_VERSION_1_1 || lower(p.deviceName).find(wanted) == std::string::npos) continue;
        VkFormatProperties f{}, bc{};
        vkGetPhysicalDeviceFormatProperties(d, VK_FORMAT_R8G8B8A8_UINT, &f);
        vkGetPhysicalDeviceFormatProperties(d, VK_FORMAT_BC3_UNORM_BLOCK, &bc);
        VkPhysicalDeviceFeatures feat{};
        vkGetPhysicalDeviceFeatures(d, &feat);
        if (!(f.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || !feat.textureCompressionBC ||
            !(bc.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
            continue;
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> q(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, q.data());
        for (uint32_t i = 0; i < nq && family == UINT32_MAX; i++)
            if (q[i].queueCount && (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) family = i;
        if (family == UINT32_MAX) continue;
        G.physical = d, props = p, have = feat;
        break;
    }
    if (!G.physical) {
        std::fprintf(stderr, "no Vulkan device named like '%s' with R8G8B8A8_UINT storage images, BC3 and a compute queue; devices seen:\n",
                     device_name);
        for (auto d : devices) {
            VkPhysicalDeviceProperties p{};
            vkGetPhysicalDeviceProperties(d, &p);
            std::fprintf(stderr, "  %s\n", p.deviceName);
        }
        return 1;
    }
    std::printf("GPU: %s; Vulkan %u.%u.%u; driver %#x\n", props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
                VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion), props.driverVersion);
    vkGetPhysicalDeviceMemoryProperties(G.physical, &G.memory);
    float priority = 1;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures enable{};
    enable.textureCompressionBC = VK_TRUE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci, dci.pEnabledFeatures = &enable;
    OK(vkCreateDevice(G.physical, &dci, nullptr, &G.device));
    vkGetDeviceQueue(G.device, family, 0, &G.queue);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = family;
    OK(vkCreateCommandPool(G.device, &pci, nullptr, &G.pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = G.pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
    OK(vkAllocateCommandBuffers(G.device, &cai, &G.cmd));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(G.device, &fci, nullptr, &G.fence));
    // (the renderer's bindings: the decoder's blocks buffer and storage image, the encoder's scratch and output buffer)
    make_layout(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sizeof(AstcPush), G.dec_set, G.dec_layout);
    make_layout(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 * sizeof(uint32_t), G.enc_set, G.enc_layout);
    G.dec = make_pipeline(ASTC_DECODER_COMP_SPV, sizeof ASTC_DECODER_COMP_SPV, G.dec_layout);
    G.enc = make_pipeline(BC_ENCODER_COMP_SPV, sizeof BC_ENCODER_COMP_SPV, G.enc_layout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 4, dpi.poolSizeCount = 2, dpi.pPoolSizes = ps;
    OK(vkCreateDescriptorPool(G.device, &dpi, nullptr, &G.dpool));
    Buffer buf[kSlots];
    const VkBufferUsageFlags all = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    for (int i = 0; i < kSlots; i++) buf[i] = slot_buffer((Slot)i, all);

    int bad = 0, done = 0;
    for (size_t i = 0; i < sizeof kCases / sizeof kCases[0]; i++) {
        const std::string sub = folder + "/case" + std::to_string(i);
        bad += !run_case(kCases[i], vec, count, sub, buf);
        done++;
    }
    if (!bad)
        std::printf("PASS: %d shapes decoded on the GPU, captured, written, read back and copied into a fresh image byte-equal: BC3 and "
                    "RGBA8, 1 and 3 layers, 11-level chains at 1365 and 683 down to 1 x 1\n", done);

    for (int i = 0; i < kSlots; i++) vkDestroyBuffer(G.device, buf[i].buffer, nullptr);
    vkDestroyDescriptorPool(G.device, G.dpool, nullptr);
    vkDestroyPipeline(G.device, G.dec, nullptr);
    vkDestroyPipeline(G.device, G.enc, nullptr);
    vkDestroyPipelineLayout(G.device, G.dec_layout, nullptr);
    vkDestroyPipelineLayout(G.device, G.enc_layout, nullptr);
    vkDestroyDescriptorSetLayout(G.device, G.dec_set, nullptr);
    vkDestroyDescriptorSetLayout(G.device, G.enc_set, nullptr);
    vkDestroyFence(G.device, G.fence, nullptr);
    vkDestroyCommandPool(G.device, G.pool, nullptr);
    if (host_block) vkUnmapMemory(G.device, host_block), vkFreeMemory(G.device, host_block, nullptr);
    vkDestroyDevice(G.device, nullptr);
    if (messenger) destroy_debug(instance, messenger, nullptr);
    vkDestroyInstance(instance, nullptr);
    (void)have;
    const int errors = validation_errors.load();
    if (errors) std::printf("FAIL: %d Vulkan validation errors\n", errors);
    const bool pass = !bad && !errors;
    std::printf(pass ? "PASS: the disk texture cache's copies keep every byte on the GPU\n" : "FAIL\n");
    return pass ? 0 : 1;
}

int main(int argc, char** argv) {
    const char* vectors = nullptr;
    const char* folder = nullptr;
    const char* device = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--device") && i + 1 < argc) device = argv[++i];
        else if (!vectors) vectors = argv[i];
        else if (!folder) folder = argv[i];
        else { std::fprintf(stderr, "usage: %s vectors.vec folder [--device NAME]\n", argv[0]); return 2; }
    }
    if (!vectors || !folder) { std::fprintf(stderr, "usage: %s vectors.vec folder [--device NAME]\n", argv[0]); return 2; }
    cpu_checks();
    std::printf("PASS: the shapes' regions on the CPU\n");
    if (!device) {
        std::printf("PASS: fixture compiles (GPU execution not requested)\n");
        return 0;
    }
    FILE* f = std::fopen(vectors, "rb");
    if (!f) { std::perror(vectors); return 2; }
    std::vector<uint8_t> v;
    uint8_t chunk[65536];
    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;) v.insert(v.end(), chunk, chunk + n);
    std::fclose(f);
    CHECK(v.size() >= 12 && !std::memcmp(v.data(), "ASTCVEC1", 8));
    const uint32_t count = v[8] | v[9] << 8 | v[10] << 16 | (uint32_t)v[11] << 24;
    CHECK(v.size() == 12 + (size_t)count * 36);
    return run_gpu(v, count, device, folder);
}
