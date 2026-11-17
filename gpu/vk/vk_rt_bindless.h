// The ray tracing scene's bindless table of the game's textures (docs/ray-tracing.md, Textured hits; RX_VK_RT_HIT=1): one descriptor set, not pushed,
// binding 0 an array of sampled 2D_ARRAY views (every plain 2D texture is viewed as an array of one layer: one binding, one path in the shader) and
// binding 1 the sampler they are read through, so that a compute shader can read a texture by a number in a record. The slots are kept by
// rt_bindless_math.h's SlotTable. Not thread-safe by itself: every function takes the table's own lock.
//
// What goes in. The table borrows: a texture that is not resident (uploaded, not rendered by the GPU, not sparse, not a cube) is refused, and asking
// for a slot never makes the game's texture upload (texture_get(.., false): the image if it exists, as the scene's colour pick asks for it). A slot is
// keyed by the texture and the view it resolved to; the scene asks again every frame for the textures its instances use, which keeps the texture's
// last use current so that its view outlives the GPU's reads of the frame; a slot nothing asked for in 8 frames is let go and written as the dummy (a 1x1
// white image), and a slot is never written while a frame that may read it can be in flight. A device without the descriptor indexing features
// (or with too few descriptors) is refused: ready() says no and missing() says why, once, in the log.
#pragma once

#include "rt_bindless_math.h"
#include "vk_internal.h"
#include "vk_texture.h"

namespace mkwvk::rt::bindless {

/// The first feature or limit the device lacks (empty: none; a device that cannot is refused for the run)
const char* missing();
/// Made at the first call: the layout, pool, set and sampler. False is final (and logged once)
bool ready();
/// The dummy image is made and every slot written (prepare has run): slots are given only then
bool usable();
VkDescriptorSetLayout layout();
VkDescriptorSet set();
/// Descriptors the layout has: the number the shader's specialisation constant must be
uint32_t capacity();
/// The dummy image and the slots' first descriptors, recorded into cmd (outside a render pass), once
void prepare(VkCommandBuffer cmd);
/// The slot of a game texture as the scene resolves it at `frame`, or 0xffff (rt_hitrec_math.h's kNoSlot) when it cannot be borrowed. The first
/// call of a frame for a texture does the work; the rest of the frame take its answer
uint32_t slot_for(const nvn_tex* t, const nvn_view* v, bool has_view, uint64_t frame);
/// A slot a record names is in use at `frame` (a kept instance's: no texture is asked for, the slot is kept as the slot_for of the frame would keep it). False: no key holds it
bool touch(uint32_t slot, uint64_t frame, uint32_t incarnation = 0);
/// How many times the slot has been given to a texture (a record that names it keeps this: a slot let go and given again to another is not its slot any more)
uint32_t incarnation(uint32_t slot);
/// Once a frame: slots nothing used for more than 8 frames are let go
void frame(uint64_t now);

struct Stats {
    uint64_t given = 0, expired = 0, full = 0, refused = 0, resolved = 0, stale = 0, repointed = 0;   // (repointed: slots set to the dummy because their texture's image went or moved)
    uint32_t used = 0, held_by_records = 0;   // (held_by_records: in use only by kept records' touches, no texture asked for in 8 frames)
};
Stats stats(uint64_t frame = 0);

}   // namespace mkwvk::rt::bindless
