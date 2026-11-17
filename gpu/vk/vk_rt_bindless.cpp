// The ray tracing scene's bindless table of the game's textures: see vk_rt_bindless.h and rt_bindless_math.h.
#include "vk_rt_bindless.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rt_hitrec_math.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::bindless {
namespace {

struct State {
    std::mutex mu;
    bool tried = false, ok = false, prepared = false, dummy_tried = false;
    const char* missing = "";
    uint32_t capacity = 0;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkImage dummy_image = VK_NULL_HANDLE;
    VmaAllocation dummy_memory = nullptr;
    VkImageView dummy = VK_NULL_HANDLE;
    rt_bindless::SlotTable slots{0};
    std::vector<uint32_t> freed;
    // (this frame's answers, by the texture the scene named: the first look at a texture does the work)
    uint64_t answers_frame = ~0ull;
    std::unordered_map<const nvn_tex*, uint32_t> answers;
    Stats counts;
    // (ours: what each slot was given for, to see whether the texture and view it names are still the ones: a record a kept instance keeps names the slot, not the texture)
    struct Held {
        nvn_tex tex{};
        nvn_view view{};
        bool has_view = false, live = false, stale = false;
        uint32_t id = 0;
        uint64_t view_handle = 0;
    };
    std::vector<Held> held;
    uint64_t seen_destroy = 0;
    // (textures whose image went or moved, said by the texture side from any thread: their slots are pointed at the dummy at the table's next call, before the next recording that could read them)
    std::mutex gone_mu;
    std::vector<uint32_t> gone;
    std::atomic<bool> has_gone{false}, listening{false};   // (listening: the table is made; before that, and with the ray tracing off, nothing is kept)
    std::unordered_set<uint32_t> told;   // (textures whose refusal the log has told, by their id; 0: the ones with no image yet)
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

/// The first feature of the descriptor indexing set the table needs that the device did not enable ("" when all are)
const char* missing_feature() {
    const VkPhysicalDeviceVulkan12Features& f = dev.vk12;
    if (!f.descriptorBindingPartiallyBound) return "descriptorBindingPartiallyBound";
    if (!f.descriptorBindingSampledImageUpdateAfterBind) return "descriptorBindingSampledImageUpdateAfterBind";
    if (!f.descriptorBindingUpdateUnusedWhilePending) return "descriptorBindingUpdateUnusedWhilePending";
    if (!f.runtimeDescriptorArray) return "runtimeDescriptorArray";
    if (!f.shaderSampledImageArrayNonUniformIndexing) return "shaderSampledImageArrayNonUniformIndexing";
    if (!f.bufferDeviceAddress) return "bufferDeviceAddress";
    if (!dev.features.shaderInt64) return "shaderInt64";
    return "";
}

bool make(State& s) {
    s.missing = missing_feature();
    if (*s.missing) return false;
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(dev.physical, &p2);
    const uint32_t n = rt_bindless::slots_for_limits(p12.maxPerStageDescriptorUpdateAfterBindSampledImages, p12.maxDescriptorSetUpdateAfterBindSampledImages,
                                                     p12.maxPerStageUpdateAfterBindResources);
    if (n < rt_bindless::kMinSlots || p2.properties.limits.maxBoundDescriptorSets < 2 || p12.maxPerStageDescriptorUpdateAfterBindSamplers < 2) {
        s.missing = "room for 256 updatable sampled images";
        return false;
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, si.maxLod = VK_LOD_CLAMP_NONE;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (vkCreateSampler(dev.device, &si, nullptr, &s.sampler) != VK_SUCCESS) return s.missing = "a sampler", false;
    // (binding 0: texture2DArray rt_tex[n], binding 1: the sampler, immutable. Partially bound: a slot nothing named is never read)
    const VkDescriptorBindingFlags flag = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                          VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    const VkDescriptorBindingFlags flags[2] = {flag, 0};
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount = 2, fi.pBindingFlags = flags;
    const VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                      {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &s.sampler}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &fi, li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, li.bindingCount = 2, li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &s.layout) != VK_SUCCESS) return s.missing = "a descriptor set layout", false;
    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, pi.maxSets = 1, pi.poolSizeCount = 2, pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev.device, &pi, nullptr, &s.pool) != VK_SUCCESS) return s.missing = "a descriptor pool", false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = s.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &s.layout;
    if (vkAllocateDescriptorSets(dev.device, &ai, &s.set) != VK_SUCCESS) return s.missing = "a descriptor set", false;
    s.capacity = n;
    s.slots = rt_bindless::SlotTable(n);
    logf("vk: rt hit: the bindless table is ready: %u slots (sampled images updatable after bind)", n);
    return true;
}

/// Slots written as the dummy (every descriptor of the range names the dummy view)
void write_dummy(State& s, uint32_t first, uint32_t count) {
    if (!s.dummy || !count) return;
    const std::vector<VkDescriptorImageInfo> infos(count, VkDescriptorImageInfo{VK_NULL_HANDLE, s.dummy, VK_IMAGE_LAYOUT_GENERAL});
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = s.set, w.dstBinding = 0, w.dstArrayElement = first, w.descriptorCount = count, w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(dev.device, 1, &w, 0, nullptr);
}

}   // namespace

const char* missing() { return st().missing; }

void texture_gone(uint32_t id) {
    State& s = st();
    if (!s.listening.load(std::memory_order_acquire)) return;
    std::lock_guard lk(s.gone_mu);
    s.gone.push_back(id);
    s.has_gone.store(true, std::memory_order_release);
}
namespace {
/// Slots that name a texture whose image went or moved: the dummy now (the descriptor names a view that is destroyed once the GPU is past the copy or the last use, and an image whose memory
/// the allocator then gives back: a ray that samples it is a GPU page fault), and stale: a touch is refused, the record that names it is made again. s.mu held
void drain_gone(State& s) {
    if (!s.has_gone.load(std::memory_order_acquire)) return;
    std::vector<uint32_t> ids;
    {
        std::lock_guard lk(s.gone_mu);
        ids.swap(s.gone);
        s.has_gone.store(false, std::memory_order_release);
    }
    if (!s.prepared) return;
    const std::unordered_set<uint32_t> set(ids.begin(), ids.end());
    uint32_t n = 0;
    for (uint32_t slot = 0; slot < s.held.size(); slot++) {
        State::Held& h = s.held[slot];
        if (!h.live || !set.count(h.id)) continue;
        write_dummy(s, slot, 1);
        if (!h.stale) h.stale = true, s.counts.stale++;
        s.counts.repointed++, n++;
    }
    static int told = 0;
    if (n && told++ < 40) logf("vk: rt bindless: %u slots pointed at the dummy (%zu textures' images moved or went; %llu so far): their records are made again at their turn", n, set.size(), static_cast<unsigned long long>(s.counts.repointed));
}
}   // namespace

bool ready() {
    State& s = st();
    std::lock_guard lk(s.mu);
    if (s.tried) return s.ok;
    s.tried = true;
    s.ok = make(s);
    if (!s.ok) logf("vk: rt hit: no bindless table of textures (%s): hits have no texture", *s.missing ? s.missing : "not made");
    return s.ok;
}
bool usable() {
    State& s = st();
    std::lock_guard lk(s.mu);
    return s.ok && s.prepared;
}
VkDescriptorSetLayout layout() { return st().layout; }
VkDescriptorSet set() { return st().set; }
uint32_t capacity() { return st().capacity; }

void prepare(VkCommandBuffer cmd) {
    State& s = st();
    std::lock_guard lk(s.mu);
    drain_gone(s);
    if (!s.ok || s.dummy_tried) return;
    s.dummy_tried = true;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = VK_FORMAT_R8G8B8A8_UNORM, ci.extent = {1, 1, 1};
    ci.mipLevels = ci.arrayLayers = 1, ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, vi.format = ci.format, vi.subresourceRange = range;
    if (!create_image(ci, s.dummy_image, s.dummy_memory) || (vi.image = s.dummy_image, vkCreateImageView(dev.device, &vi, nullptr, &s.dummy) != VK_SUCCESS)) {
        s.dummy = VK_NULL_HANDLE;
        s.ok = false, s.missing = "the dummy image";
        logf("vk: rt hit: the dummy image of the bindless table was not made: hits have no texture");
        return;
    }
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = s.dummy_image, b.subresourceRange = range;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue white{{1.0f, 1.0f, 1.0f, 1.0f}};
    vkCmdClearColorImage(cmd, s.dummy_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &range);
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier2(cmd, &di);
    write_dummy(s, 0, s.capacity);   // (every slot names the dummy until a texture is given it)
    s.prepared = true;
    s.listening.store(true, std::memory_order_release);
}

uint32_t slot_for(const nvn_tex* t, const nvn_view* v, bool has_view, uint64_t frame) {
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.ok || !s.prepared || !t) return rt_hitrec::kNoSlot;
    drain_gone(s);
    if (s.answers_frame != frame) s.answers.clear(), s.answers_frame = frame;
    if (const auto it = s.answers.find(t); it != s.answers.end()) return it->second;
    uint32_t answer = rt_hitrec::kNoSlot;
    s.counts.resolved++;
    Texture* tex = texture_get(t, false);   // (the image if there is one: never an upload)
    // (resident only: uploaded, not rendered by the GPU, a plain 2D texture of one sample. `cube` is CUBE_COMPATIBLE, which every square array has: not a reason, a 2D array view of it is as good. A sparse array is borrowed too: the game's draws made its layers resident,
    // and a sampled read of a tile that is not is a zero or undefined, not a fault)
    const char* why = !tex ? "no image (not made, or a format with no Vulkan one)" : !tex->uploaded ? "not uploaded" : tex->gpu_written ? "written by the GPU" :
                      tex->type != VK_IMAGE_TYPE_2D ? "not a 2D image" : tex->samples != VK_SAMPLE_COUNT_1_BIT ? "multisampled" : tex->depth != 1 ? "a volume" : nullptr;
    if (!why) {
        const VkImageView view = texture_view(tex, t, has_view ? v : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
        if (!view) why = "no 2D array view of it";
        if (view) {
            bool fresh = false;
            const int slot = s.slots.slot_for(rt_bindless::key_of(tex->id, reinterpret_cast<uint64_t>(view)), frame, &fresh);
            if (slot < 0) {
                s.counts.full++;
                why = "the table is full";
            } else {
                answer = static_cast<uint32_t>(slot);
                if (fresh) {   // (a slot nothing in flight reads: let go at least 8 frames ago, or never given)
                    const VkDescriptorImageInfo info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
                    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    w.dstSet = s.set, w.dstBinding = 0, w.dstArrayElement = answer, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    w.pImageInfo = &info;
                    vkUpdateDescriptorSets(dev.device, 1, &w, 0, nullptr);
                    s.counts.given++;
                    if (s.held.size() <= answer) s.held.resize(s.capacity);
                    State::Held& h = s.held[answer];
                    h = State::Held{};
                    h.tex = *t, h.has_view = has_view, h.live = true, h.id = tex->id, h.view_handle = reinterpret_cast<uint64_t>(view);
                    if (has_view && v) h.view = *v;
                }
            }
        }
    }
    if (why && s.told.size() < 400 && s.told.insert(tex ? tex->id : 0u).second)   // (once for each texture: what the next run needs to know of the ones left out)
        logf("vk: rt bindless: texture %s#%u refused: %s; VkFormat %d, NVN format %#x, %ux%u, %u layers, %u levels, image type %d, samples %d, sparse %d, uploaded %d, gpu_written %d, view %s",
             tex ? "" : "(no image) ", tex ? tex->id : 0u, why, tex ? static_cast<int>(tex->format) : 0, t->d.format, tex ? tex->width : 0u, tex ? tex->height : 0u, tex ? tex->layers : 0u,
             tex ? tex->levels : 0u, tex ? static_cast<int>(tex->type) : 0, tex ? static_cast<int>(tex->samples) : 0, tex ? tex->sparse : 0, tex ? tex->uploaded : 0, tex ? tex->gpu_written : 0,
             has_view ? "the game's" : "the texture's own");
    if (answer == rt_hitrec::kNoSlot) s.counts.refused++;
    s.answers[t] = answer;
    return answer;
}

bool touch(uint32_t slot, uint64_t frame, uint32_t incarnation) {
    State& s = st();
    std::lock_guard lk(s.mu);
    drain_gone(s);
    if (!s.ok || !s.prepared || (slot < s.held.size() && s.held[slot].stale)) return false;
    return s.slots.touch(slot, frame, incarnation);
}
uint32_t incarnation(uint32_t slot) {
    State& s = st();
    std::lock_guard lk(s.mu);
    return s.slots.given(slot);
}

void frame(uint64_t now) {
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.ok || !s.prepared) return;
    drain_gone(s);
    s.freed.clear();
    s.counts.expired += s.slots.expire(now, &s.freed);
    for (const uint32_t slot : s.freed) {
        write_dummy(s, slot, 1);
        if (slot < s.held.size()) s.held[slot].live = false;
    }
    // (textures went since the last frame: each slot's texture and view are asked for again, and the slot of one that is not the one it was given for is no longer kept in use by a touch: its record is made again)
    if (const uint64_t gen = texture_destroy_generation(); gen != s.seen_destroy) {
        s.seen_destroy = gen;
        for (State::Held& h : s.held) {
            if (!h.live || h.stale) continue;
            Texture* tex = texture_get(&h.tex, false);
            const VkImageView view = tex ? texture_view(tex, &h.tex, h.has_view ? &h.view : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample) : VK_NULL_HANDLE;
            if (!tex || tex->id != h.id || reinterpret_cast<uint64_t>(view) != h.view_handle) h.stale = true, s.counts.stale++;
        }
    }
}

Stats stats(uint64_t frame) {
    State& s = st();
    std::lock_guard lk(s.mu);
    Stats out = s.counts;
    out.used = static_cast<uint32_t>(s.slots.used());
    if (frame) out.held_by_records = static_cast<uint32_t>(s.slots.held_by_touch(frame));
    return out;
}

}   // namespace mkwvk::rt::bindless
