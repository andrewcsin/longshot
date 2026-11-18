// (longshot) Mirror Mode: the gameplay picture flipped left to right right after the upscale wrote it and before the game
// draws its HUD over it (vk_mirror.h). The world is mirrored and the hearts, the text, the menus and the movies are not.
// Culling, depth, the temporal upscalers and frame generation all run on the picture as the game made it: only the
// finished picture is turned over, so nothing the game decides from its own view is mirrored.
//
// In place, with one scratch image of the picture's size and format: a blit from the picture into the scratch with its
// source rectangle reversed in x, then a copy back. Both images stay GENERAL, as the renderer keeps the game's textures.
#include "vk_mirror.h"
#include "vk_menu.h"
#include "vk_texture.h"

#include <mutex>
#include <vector>

#include "vk_work.h"   // (after the others: every vkCmd* below goes through the recorder, as the replay's own do; called
                       // directly, the blit ran on the replay's thread while the recorder thread recorded the same command
                       // buffer, and the driver crashed in the recorder, an RTX 4070 Ti)

namespace mkwvk {

namespace {
struct Scratch {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
};
struct MirrorState {
    std::mutex mu;   // (called from the replay's workers)
    Scratch scratch;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t w = 0, h = 0;
    struct Dead {
        uint64_t frame, value;
        Scratch s;
    };
    std::vector<Dead> dead;   // (scratch images of an earlier size, freed once the GPU is past them)
    bool told = false, refused = false;
} st;

void free_dead() {
    const uint64_t now = texture_frame_no(), done = vk_timeline_completed();
    for (size_t i = 0; i < st.dead.size();) {
        if (now - st.dead[i].frame > 4 && st.dead[i].value && done >= st.dead[i].value) {
            destroy_image(st.dead[i].s.image, st.dead[i].s.alloc);
            st.dead[i] = st.dead.back();
            st.dead.pop_back();
        } else {
            i++;
        }
    }
}

/// The scratch image made GENERAL at every use, its old contents dropped (UNDEFINED): the replay records a frame's parts on
/// several workers and submits them in order, so a one-time change in whichever part recorded first could run after another
/// part used the image (the GPU was lost, Xid 32, on an RTX 4070 Ti). Nothing in it is kept from one use to the next.
void scratch_general(VkCommandBuffer cmd) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = st.scratch.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

bool make_scratch(uint32_t w, uint32_t h, VkFormat f) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = f;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Scratch s;
    if (!create_image(ci, s.image, s.alloc)) return false;
    st.scratch = s;
    return true;
}
} // namespace

bool mirror_on() {
    return opts.mirror_mode != 0;
}

void mirror_picture(VkCommandBuffer cmd, Texture* picture, uint32_t level) {
    if (!mirror_on() || !picture || level || !picture->image || picture->samples != VK_SAMPLE_COUNT_1_BIT ||
        picture->levels != 1 || picture->layers != 1 || picture->type != VK_IMAGE_TYPE_2D || picture->width < 2)
        return;
    std::lock_guard lk(st.mu);
    free_dead();
    if (st.refused) return;
    if (st.format != picture->format || st.w != picture->width || st.h != picture->height) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(dev.physical, picture->format, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if ((fp.optimalTilingFeatures & need) != need) {
            st.refused = true;
            logf("vk: mirror mode: the picture's format %d takes no blit on this GPU: the world is not mirrored", (int)picture->format);
            return;
        }
        if (st.scratch.image) st.dead.push_back({texture_frame_no(), vk_retirement_value(), st.scratch}), st.scratch = {};
        st.format = picture->format, st.w = picture->width, st.h = picture->height;
        if (!make_scratch(st.w, st.h, st.format)) {
            st.refused = true;
            logf("vk: mirror mode: its %ux%u image was not made: the world is not mirrored", st.w, st.h);
            return;
        }
    }
    const int32_t w = (int32_t)st.w, h = (int32_t)st.h;
    full_barrier(cmd, "barrier (mirror mode)");   // (the upscale's writes before the blit reads them)
    scratch_general(cmd);
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[0] = {w, 0, 0}, b.srcOffsets[1] = {0, h, 1};   // (x reversed: the mirror)
    b.dstOffsets[0] = {0, 0, 0}, b.dstOffsets[1] = {w, h, 1};
    vkCmdBlitImage(cmd, picture->image, VK_IMAGE_LAYOUT_GENERAL, st.scratch.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                   VK_FILTER_NEAREST);
    full_barrier(cmd, "barrier (mirror mode)");
    const VkImageCopy c{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
                        {st.w, st.h, 1}};
    vkCmdCopyImage(cmd, st.scratch.image, VK_IMAGE_LAYOUT_GENERAL, picture->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    full_barrier(cmd, "barrier (mirror mode)");   // (the copy before the HUD's draws)
    if (!st.told) {
        st.told = true;
        logf("vk: mirror mode: the gameplay picture mirrored before the HUD (%ux%u, format %d)", st.w, st.h, (int)st.format);
    }
}

} // namespace mkwvk
