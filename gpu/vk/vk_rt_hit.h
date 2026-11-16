// The alpha test of the scene's rays on a device with no opacity micromaps (docs/ray-tracing.md, Cut-outs without micromaps; stage 1 of
// the design for ray hits). What the scene part cuts a card by with a micromap where the device has one, it cuts here by bits:
// the same per-micro-triangle opacity (shaders/rt_scene_cut.comp, run as it is), kept in a buffer, tested by the ray's own shader in
// the loop over its candidate hits (shaders/rt_alpha.glsl). A bottom level's instance that has bits is FORCE_NO_OPAQUE, so a ray
// without the Opaque flag is offered its triangles; the others stay opaque and the rays take them at once.
// RX_VK_RT_ALPHA=1 turns it on (default off: tests/test_rt_hit.py, docs/ray-tracing.md). Nothing here runs without it.
#pragma once

#include "rt_hit_math.h"
#include "vk_rt.h"

namespace mkwvk::rt::hit {

/// RX_VK_RT_ALPHA, read once: 1 on, 0 off (the default)
bool wanted();

/// A cut-out draw as the scene noted it (vk_rt_scene.cpp): the geometry's own identity and where its texture coordinates and alpha are
struct Source {
    uint64_t geometry = 0;               // (the scene's hash of the vertex stream and the index range)
    uint64_t vbuf = 0, vsize = 0;        // (the position stream: what the bottom level was built from; GPU addresses)
    uint64_t ibuf = 0;                   // (the draw's first index)
    int32_t count = 0, base_vertex = 0;  // (indices; the index added to each vertex)
    uint8_t itype = 0;                   // (1: 16-bit indices, 2: 32-bit)
    uint64_t cbuf = 0, csize = 0;        // (the texture coordinates' vertex stream)
    uint32_t cstride = 0, coffset = 0, cformat = 0, ctexture = 0;   // (its stride, the coordinates' place in it, NVN's format, the alpha texture's handle)
    float m[6]{};                        // (the coordinates' 2 x 3 matrix)
    float threshold = 0.5f;              // (alpha at or over it is opaque)
    bool skinned = false;                // (a skinned cut-out: the exact test's status line says so)
};

/// Why an instance of the top level has no bits (or that it has them), for the census of RX_VK_RT_ALPHA_CENSUS=1: the instance classes' lines say it
enum class Why : uint8_t {
    kNone,         // (not a draw that is cut: solid geometry, terrain without holes)
    kBits,         // (it has bits)
    kNotInFamily,  // (a cut-out whose program is not of the family cut_note reads: no coordinates, matrix or texture found)
    kSkinned,      // (a skinned cut-out, RX_VK_RT_ALPHA_SKINNED=0)
    kHoles,        // (a terrain patch's holes: a map of its own)
    kNoTexture,    // (its alpha texture is not there yet, or its coordinates' memory is in no pool)
    kWaiting,      // (the frame's budget of bakes is used: its turn comes)
    kArenaFull,    // (no room for its bits)
    kNotBaked,     // (not made: no pipeline, or more triangles than the scratch has room for)
    kSolidMesh,    // (a mesh draw that is not cards: the solid world's trunks and rocks)
    kPooled,       // (a mesh draw of the static shadow map: its triangles are solid)
    kCount
};

/// A draw's bits in the arena: level 0 is none (the instance stays opaque, a whole triangle as it was)
struct Region {
    uint32_t level = 0, prims = 0;
    explicit operator bool() const { return level != 0; }
    friend bool operator==(const Region&, const Region&) = default;
    uint32_t offset = 0;
    uint64_t key = 0;       // (what the exact test finds the draw's record by, vk_rt_alphax.h: hit::cut's key, or a mesh draw's)
    uint8_t kind = 0;       // (kKindCut or kKindMesh: whose key it is; 0: none)
    static constexpr uint8_t kKindCut = 1, kKindMesh = 2, kKindHoles = 3;   // (kKindHoles: a terrain patch, vk_rt_holes.h)
};

/// A range of the arena for bits that are not a cut-out draw's or a mesh draw's (a terrain patch's holes, vk_rt_holes.h), by the caller's key: kept while this is asked for each frame, made
/// again when its triangle count or level change, a lower level when the arena has no room for the one asked. *data: the device address of its first word. Level 0: none
Region region_for(uint64_t key, uint32_t prims, uint32_t level, uint64_t frame, uint64_t* data);

/// RX_VK_RT_ALPHA_EXACT is on (vk_rt_alphax.h): the cards' coordinates are kept for the exact test (vk_rt_hitmesh.h)
bool exact_wanted();

/// The top level's frame starts (scene_tlas, once a frame): last frame's unfinished bakes are forgotten, what no frame used for long goes
void begin(uint64_t frame);
/// The bits of a cut-out draw, baked when there are none or the memory they were made from was written since (the bake runs in flush(),
/// before any ray of the frame). Level 0 when it cannot be had (no texture yet, no room, the budget of the frame used)
Region cut(const Source& s, uint64_t frame, Why* why = nullptr);
/// An instance of this frame's top level, by its number in it, has these bits
void place(uint32_t instance, const Region& r, bool far_only = false);
/// A kBlocker instance is placed (the sun's mask alone holds them, with GI's sun ray toward a hit): far_only when a sun ray from a receiver near the camera passes it (RX_VK_RT_BLOCKER_NEAR); counted for the status line
void note_blocker(bool far_only);
/// The frame's bakes and the table of instances' records, recorded into cmd (outside a render pass), before the top level is built
void flush(VkCommandBuffer cmd, uint32_t instances);

/// A cascade's or the static shadow map's draw whose fragment stage discards by something the cut family does not read (no 2D colour texture): left whole, counted for the status line
void note_unread_discard();

/// The census: an instance of the top level placed, by its mask (vk_rt.h) and what it got. Counted only with RX_VK_RT_ALPHA_CENSUS=1
void tally(uint8_t mask, const Region& r, Why why);

/// A mesh-shader draw's cards (grass, ferns, leaves; vk_rt_scene.cpp capture_mesh): what rt_scene_omm.comp bakes from the draw's records
struct MeshBake {
    uint64_t records = 0;        // (the compute fallback's records buffer of this draw, as it is now)
    uint32_t words = 0, uv = 0;  // (a record's words; the coordinates' first word in it)
    uint32_t level = 3;          // (subdivision level)
    uint32_t prims = 0;          // (triangles the bottom level is sized for: the bits are made for them all, the ones past the draw's count transparent)
    float threshold = 0.5f, lod = 0.0f;
    bool shape = false;          // (a leaf's outline from the coordinates alone, no texture)
    VkImageView alpha = VK_NULL_HANDLE;   // (the card array's view, 2D_ARRAY)
};
/// The bits of a mesh draw's cards, made now (recorded into cmd, outside a render pass) into a range of the arena that lasts as long as the draw is
/// seen: the bottom level of such a draw lives longer than the arena the capture is written to. key: the draw's, as the scene keeps its
/// bottom level. Level 0: none (no room), the draw's cards stay whole
Region mesh_bake(VkCommandBuffer cmd, uint64_t key, const MeshBake& b, uint64_t frame, Why* why = nullptr);
/// The subdivision level a mesh draw's cards are baked at: RX_VK_RT_ALPHA_MESH_LEVEL (3 to 5, default 5; a card's texture holds many leaves)
uint32_t mesh_level();

/// The ALPHA builds of the shaders (shaders/rt_alpha_build.sh), by the device's position fetch and whether the reflections' debug pictures are
/// asked for: the SPIR-V of rt_refl_lookup.frag to be linked into the game's lit modules, and its words' count
const uint32_t* refl_lookup(bool views, bool fetch, size_t* words);
/// The scene's debug picture, the AO / sun pass and the global illumination's: the same, by the device's position fetch
const uint32_t* debug_shader(bool fetch, size_t* words);
const uint32_t* ao_shader(size_t* words);
const uint32_t* gi_shader(bool fetch, size_t* words);

/// The two buffers a ray's shader reads: the table (a uvec4 an instance) and the bits. VK_NULL_HANDLE before the first flush
VkBuffer table();
VkBuffer bits();

}   // namespace mkwvk::rt::hit
