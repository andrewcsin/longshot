// Textured ray hits, stage 2 of docs/ray-tracing.md's Textured hits (RX_VK_RT_HIT=1, off by default; nothing here runs or is made without it): for
// each instance of the scene's top level a record (rt_hitrec_math.h's Rec) that says where a hit's texture coordinate and colour texture are, kept in a
// buffer the ray's shader reads by the instance's number (as rt::hit's table is, vk_rt_hit.h), and the bindless table of the game's textures the
// records name (vk_rt_bindless.h). The one reader so far is a debug picture, RX_VK_RT_DEBUG=hitc (primary rays shaded with each hit's colour texture at its
// coordinate) or hitu (the coordinate as red and green): no pass of the normal picture changes. Static and skinned geometry is recorded (the game's own index
// buffer and its attribute 8, the coordinate every program of the census has). The height-field ground (the world's x and z through the patch's table of materials) and
// the mesh-shader cards (a soup of their coordinates, vk_rt_hitmesh.h) have records of their own kinds (rt_hitrec_math.h: kKindGround, kKindCard); where either is not
// known (a ground program of another family, a mesh draw that is not cards) the record says so with a reason.
#pragma once

#include "rt_hitrec_math.h"
#include "vk_rt.h"
#include "vk_rt_hitmesh.h"
#include "vk_rt_census.h"

namespace mkwvk::rt::hrec {

constexpr uint32_t kStatic = rt_hitrec::kStatic, kSkinned = rt_hitrec::kSkinned, kTerrain = rt_hitrec::kTerrain, kMesh = rt_hitrec::kMesh;

/// RX_VK_RT_HIT, read once: 1 on, 0 off (the default)
bool wanted();
/// (ours) The instances' records and the residuals' table as buffers (null until a frame made them), read by the reflection buffer's trace pass (vk_rt_refl_buf.cpp)
VkBuffer table();
VkBuffer resids();
/// The mesh cards' coordinates are kept (vk_rt_hitmesh.h): for the textured hit picture (RX_VK_RT_HIT), or for the exact alpha test (vk_rt_alphax.h)
bool cards_wanted();
/// RX_VK_RT_DEBUG's view for the textured hits: 12 for hitc, 13 hitu, 14 hitp, 15 hitc0, 16 hitv, 17 hitb, 18 hita (the scene's debug_mode numbering), else 0
int mode_of(const char* view);
/// Whether a debug_mode number is one of those views
inline bool is_mode(int dm) { return dm >= 12 && dm <= 18; }

/// A draw's texture coordinate stream (vertex attribute 8, in a format rt_hitrec_math.h reads): format 0 when it has none
struct Uv {
    uint64_t buffer = 0, size = 0;       // (the stream's GPU address and bound size)
    uint32_t stride = 0, offset = 0, format = 0;
};
Uv uv_of(const NvnState& s);

/// What the scene knows of an instance's draw
struct Draw {
    Uv uv;
    uint64_t ibuf = 0;                   // (the first index, a GPU address)
    int32_t count = 0, base_vertex = 0;  // (indices; added to each index)
    uint8_t itype = 0;                   // (1: 16-bit indices, 2: 32-bit)
    uint32_t cls = kStatic;
    const float* m = nullptr;            // (the coordinate's 2 x 3 matrix where the scene knows one, else identity)
    census::Pick colour;                 // (the scene's colour texture for the geometry, null when none)
    uint64_t program = 0;                // (the draw's program key)
    uint64_t geo = 0;                    // (the draw's geometry's hash, the scene's GeoHash: what the lit draw's values are found by)
    uint32_t mask = 0;                   // (the instance's mask in the top level, vk_rt.h: what the draw is to the rays)
};

/// (ours) A kept instance's record, made again as the old rules make it now from the draw, with no log or count: what RX_VK_RT_PERSIST=check compares the stored record with
rt_hitrec::Rec expected(const Draw& d);
/// (ours) The residuals' table's entries in use, and its size in *capacity (the instance store's bound looks at what the records keep in use)
struct Residuals {
    uint32_t capacity = 0, entries = 0, held = 0, held_by_records = 0;   // (the table of residuals: its size, entries given out, used within 2 frames, and of those asked for by kept records alone)
    uint64_t refused = 0;                                                 // (residuals made and not taken in for want of an entry, since the start)
};
Residuals residuals_state(uint64_t frame);
/// (ours) The stored row, as the table has it (false: no such row)
bool row_of(uint32_t row, rt_hitrec::Rec* out);
/// (ours) A kept instance's record looked after, on its turn (the store's slot's number is its row): the bindless slots it names are kept in use and its residual's entry used this frame; false: the
/// pools or the textures changed since it was made, or its residual's entry was given to another: it is to be made again
bool keep_row(uint32_t row, uint64_t frame);

/// A lit draw's program and the values its stages read (the scene's material_note, with its geometry's hash): the depth pre-pass's draw of the same geometry
/// has no fragment stage, and a hit's instance is made from that one
void lit_draw(uint64_t geo, const NvnState& s, const Program& p);

/// The top level's frame starts (scene_tlas): last frame's records are forgotten, idle texture slots go
void begin(uint64_t frame);
/// Instance number `instance` of this frame's top level
void place(uint32_t instance, const Draw& d);
/// ... is a mesh-shader draw (key: the scene's, as vk_rt_hitmesh.h keeps its cards' coordinates by): a record with the card soup and the card array's slot where the draw's
/// cards were kept, else no texture, said so
void mesh(uint32_t instance, uint64_t key);
/// The frame's records written to the table's buffer and the bindless table made ready, recorded into cmd (outside a render pass), before the top level is built
void flush(VkCommandBuffer cmd, uint32_t instances);
/// The debug picture (mode 12 or 13): the camera's primary rays over the scene's colour. pc: the scene's debug push constants (128 bytes, vk_rt_scene.cpp).
/// Records into cmd (outside a render pass)
void debug(VkCommandBuffer cmd, VkAccelerationStructureKHR tlas, VkSampler point, VkImageView depth, VkImageView color, const void* pc, uint32_t width,
           uint32_t height);

}   // namespace mkwvk::rt::hrec
