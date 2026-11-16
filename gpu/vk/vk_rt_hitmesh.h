// A mesh-shader card draw's texture coordinates, kept for the hit shader (RX_VK_RT_HIT=1; nothing here runs or is made without it).
// The cards (grass, flowers, ferns, leaves) have no vertex buffer: their coordinates are words in the mesh stage's records (the compute fallback's buffer), which the next
// mesh draw overwrites, while the bottom level built from the same records stands for several frames. The scene part (vk_rt_scene.cpp's capture_mesh) calls card_capture
// right after it turned the records into triangles: shaders/rt_hit_cardsuv.comp copies each triangle's coordinates and layer into a buffer of ours, one for each draw (its
// key as the scene keeps its bottom level), as large as the draw's triangle count, made again when that changes and let go when no frame asked for it in a while.
// Triangle t of the soup is primitive t of the draw's bottom level. vk_rt_hitrec.cpp's mesh() makes the instance's record from it (rt_hitrec_math.h's kKindCard).
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::hrec {

/// What the hit record of a card draw needs: the soup's device address, its triangles, and the card array texture's handle (the low 20 bits name the texture)
struct Card {
    uint64_t address = 0;
    uint32_t prims = 0, handle = 0;
};

/// The soup of draw `key` made from `records` (the fallback's buffer, `words` a record, the coordinates at word `uv`, `prims` triangles), recorded into cmd outside a render
/// pass, right after the triangles were written. handle: the card texture's, as the program's fragment stage names it
void card_capture(VkCommandBuffer cmd, uint64_t key, uint64_t records, uint32_t words, uint32_t uv, uint32_t prims, uint32_t handle, uint64_t frame, uint64_t program = 0);
/// What a captured draw that has no soup was: kSolid (no coordinate word in its records: trunks, rocks), kShape (coordinates and no texture: the large leaves' outlines), or kUnseen
/// (never captured here: a pooled draw of the static shadow map, a transform-feedback capture, one whose capture was dropped). *program: the draw's, where it was captured
enum CardKind { kSolid, kShape, kUnseen };
CardKind card_kind(uint64_t key, uint64_t* program);
/// The draw's soup as last made (false: none)
bool card_of(uint64_t key, Card* out);
/// The frame starts: a soup nothing made or placed for 600 frames is let go (its buffer when the frames that read it are done)
void cards_begin(uint64_t frame);

}   // namespace mkwvk::rt::hrec
