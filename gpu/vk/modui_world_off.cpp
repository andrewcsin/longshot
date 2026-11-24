// (longshot) The mods' World roots in the scene, as this tree has them: not at all. The mod API branch tests a World root
// against the scene's depth (vk_world_depth.cpp) and draws an occlude="depth" root in the scene through the world layer
// (vk_world_layer.cpp, gfx.world), neither of which is in this tree yet. vk_modui.cpp, brought over unchanged, asks them;
// here they answer as a renderer without them would: nothing is tested (every World root is drawn over the picture, its
// occlude taken as "none"), no label atlas can be made (a "depth" root is drawn over the picture too), and the world
// layer has nothing to draw. Replaced by the branch's files when the world layer joins.
#include "vk_imgui.h"
#include "vk_world_depth.h"
#include "vk_world_layer.h"

namespace mkwvk {

void world_depth_publish(const std::vector<WorldAnchor>&) {}
bool world_depth_wanted() { return false; }
void world_depth_record(VkCommandBuffer, VkImage, VkFormat, VkImageAspectFlags, VkSampleCountFlagBits, uint32_t, uint32_t,
                        uint32_t, uint32_t, const float*) {}
bool world_depth_collect(std::vector<std::pair<uint64_t, float>>&) { return false; }

void world_layer_poll() {}
bool world_layer_any() { return false; }
bool world_layer_run(VkCommandBuffer, Texture*) { return false; }
bool world_labels_atlas(VkFormat, WorldLabelAtlas*) { return false; }
void world_labels_publish(const world_layer::Label*, size_t, uint64_t) {}
void world_labels_release() {}

namespace ui {
VkFormat overlay_format() { return VK_FORMAT_UNDEFINED; }
void offscreen(ImDrawList*, VkImage, VkImageView, uint32_t, uint32_t, bool) {}
bool offscreen_drawn() { return false; }
}  // namespace ui

}  // namespace mkwvk
