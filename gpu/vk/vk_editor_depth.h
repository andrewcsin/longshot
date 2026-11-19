// (longshot) The map editor's depth pick: the scene's depth at one texel, copied into a small buffer the way the tree's own read-backs are
// (vk_editor_depth.cpp: through vk_work.h's macros, so through the recorder, in order with the pass's own commands) and read once the GPU has
// passed it. ON by default since it was validated (RX_VK_EDITOR_DEPTH=0 turns it off; a raw copy recorded outside the recorder's macros faulted the device, which is why it is built this way); with it off,
// or the editor mode off, or no click waiting, nothing here records or allocates. The pure part (formats, the texel, the world point) is
// vk_editor_depth_logic.h.
#pragma once

#include <cstdint>
#include <string>

#include "vk_internal.h"

namespace mkwvk {

struct Texture;

namespace editor_depth {

/// The depth pick is on for this run (read once): ON BY DEFAULT; RX_VK_EDITOR_DEPTH=0 turns it off
bool switch_on();
/// vk_editor.cpp, each tick: whether the editor mode is on (requests are taken only then)
void set_editor_on(bool on);
/// A copy waits to be recorded (the hook's one test: an atomic that is true only while the editor is on, the switch is on and a click is pending)
bool wants();
/// The scene's own depth target of this frame (the largest draw with the camera block: vk_editor.cpp's note_scene_draw): only a pass that ends with
/// this texture is read from
void note_scene_target(const Texture* depth, uint32_t width, uint32_t height);
/// A pass ended (vk_draw.cpp's end_pass, only when wants()): the waiting requests' texels are copied from the scene's depth, once per pass that
/// ends with it (the last of a frame is the final depth)
void note_pass_end(VkCommandBuffer cmd, Texture* depth, uint32_t level, uint32_t layer, uint32_t width, uint32_t height);

struct Result {
    uint32_t word = 0;     // the first word of the copy
    uint32_t format = 0;   // the depth image's VkFormat
    uint64_t frame = 0;    // the frame the copy was recorded in (texture_frame_no)
};
/// Asks for the depth at a texel of the scene's target (scene_w x scene_h, from note_scene_draw): a request number, or -1 (switch off, mode off,
/// the four places taken, the buffer not made)
int request(uint32_t texel_x, uint32_t texel_y);
enum class Poll { kWaiting, kDone, kFailed };
/// Never waits. kDone: *out is set and the request is free again. kFailed: *why says why (the request is free again)
Poll poll(int id, Result* out, std::string* why);
/// The editor mode ended: every request is dropped and nothing is waited for or recorded any more
void abandon_all();
/// The requests made, the copies recorded and the results read, as one log line, and whether they are equal (as they must be when every request was
/// read): logged when the editor is left and by the `report` verb. `when` names the moment
void log_counters(const char* when);
/// What the last refusal was ("" none): multisampled depth, a format not handled, no pass
const std::string& status();

}  // namespace editor_depth
}  // namespace mkwvk
