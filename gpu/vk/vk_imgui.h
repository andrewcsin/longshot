// (longshot) Dear ImGui over the window's image (vk_imgui.cpp, third_party/imgui): the context, its Vulkan backend on the
// renderer's device, the fonts, and the textures. The Insert menu, the FPS counter and the start-up screen draw with it
// (vk_menu.cpp, vk_ui.h). Nothing here runs while nothing is shown: no ImGui frame, no render pass.
#pragma once

#include "vk_internal.h"

#include "vk_ui_fonts.h"

struct ImTextureData;
struct ImDrawList;

namespace mkwvk::ui {

/// A new ImGui frame for a w x h window image (the context made and the fonts loaded on the first call); false when ImGui
/// cannot draw here (no views of the window's images: the surface does not allow drawing into them)
bool begin(uint32_t w, uint32_t h);
const Fonts& fonts();
/// The start-up screen's logo (assets/longshot.png), or null; its width over its height in *aspect
ImTextureData* logo(float* aspect);
/// (longshot) A texture of its own for a mod's image (vk_modui.cpp): w x h RGBA8 pixels copied in, uploaded on the next
/// frame's record as the logo is, its copy of the pixels let go once it is up. Null while ImGui is not up (call it inside a
/// frame), or when kUserTextures are made already
ImTextureData* user_texture(int w, int h, const unsigned char* rgba);
/// One user_texture made given back: destroyed once no present in flight can still sample it
void user_texture_release(ImTextureData* tex);
/// (longshot) A texture whose pixels stay on the CPU for updates (UI2's glyph pages: vk_ui2.cpp): w x h of format
/// (ImTextureFormat_Alpha8 coverage, drawn white with it as alpha; or RGBA32), all clear. Null when ImGui has no room
ImTextureData* user_texture_kept(int w, int h, int format);   // (an ImTextureFormat: this header does not include imgui.h)
/// (longshot) The rect x, y, w, h of a kept texture replaced by bytes (its format's, tightly packed), uploaded at the next
/// record as only that rect
void user_texture_update(ImTextureData* tex, int x, int y, int w, int h, const unsigned char* bytes);
/// The textures user_texture makes at most at once (the descriptor sets the backend's pool keeps for them)
constexpr int kUserTextures = 256;
/// (longshot) The format the overlays are drawn in (the window images' views, or headless RGBA8; UNDEFINED before the
/// first frame): an image offscreen draws into is of it
VkFormat overlay_format();
/// (longshot) A draw list of this frame's own (made with ImGui::GetDrawListSharedData(), filled inside the frame) drawn into an
/// image of its own instead of over the window's: vk_modui.cpp's World roots drawn in the scene (vk_world_layer.h
/// world_labels_atlas). At this frame's record, on the present's command buffer, after its textures are up and before the
/// window's pass: all of image (w x h of overlay_format(), colour attachment and sampled) cleared to nothing and the list
/// drawn, its colours as over the window's image (made linear for an sRGB one). Its layout before: UNDEFINED when fresh,
/// else SHADER_READ_ONLY_OPTIMAL; after: SHADER_READ_ONLY_OPTIMAL. One a frame: a later call replaces it
void offscreen(ImDrawList* list, VkImage image, VkImageView view, uint32_t w, uint32_t h, bool fresh);
/// (longshot) The last frame recorded drew the offscreen list it was given (false: none, or its textures were not all up and
/// nothing of the frame was drawn: the image is as it was)
bool offscreen_drawn();
/// The frame's drawing over the window's image `index` (TRANSFER_DST_OPTIMAL before and after): new glyphs and textures
/// copied in on cmd first (no wait on the queue), then one render pass
void record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h, int colour_vision);
/// The same over another image (TRANSFER_DST_OPTIMAL before and after, colour-attachment use, a view of it; headless, the
/// shots' RGBA: vk_replay.cpp RX_VK_SHOT_MENU)
void record_to(VkCommandBuffer cmd, VkImage image, VkImageView view, uint32_t w, uint32_t h, int colour_vision = 0);
/// A present with nothing drawn: what record let go is destroyed once the GPU is done with it, all the same
void idle();
/// The glyphs (printable ASCII) of every font at these pixel sizes, baked a few sizes a frame from the next begin on: the
/// menu's sizes, before it is first opened (no hitch then). Replaces the sizes asked for before; these stay marked used on
/// every frame drawn, so ImGui does not let them go before the menu opens
void prebake(const float* px, int n);

} // namespace mkwvk::ui
