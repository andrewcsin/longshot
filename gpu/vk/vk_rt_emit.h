// The emission census of the ray tracing scene (docs/ray-tracing.md, Emission census): which draws into the scene's colour emit light of their
// own (a glowing material that the game's lamp list has no lamp for), found by reading each fragment program once (rt_emit_spirv.h) and
// folding what it emits with the draw's own words. RX_VK_RT_EMIT_CENSUS=<n> reads every n-th frame; off, the hooks in vk_rt_scene.cpp cost
// one load (on()). It changes nothing.
#pragma once

#include <cstdlib>
#include <vector>

#include "rt_emit_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::emit {

inline uint32_t every() {
    static const uint32_t n = rt_emit::every_from(getenv("RX_VK_RT_EMIT_CENSUS"));
    return n;
}
inline bool on() { return every() != 0; }

/// A draw into the scene's colour, before it is recorded. Only the sampled frames do anything
void draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);

/// A draw's bounds (the position stream's vertices the index range names, up to 384 of them, through the object block's matrix: block ubo[0][1]).
/// `origin` is the block's words 16 to 18 as they were read, added to the matrix' place when `add_origin` is true. ok: an indexed triangle list
/// with a position of RGB32F or RGBA16F and a block that is there
struct Bounds {
    bool ok = false;
    float centre[3] = {0, 0, 0}, radius = 0, m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, origin[3] = {0, 0, 0};
    uint64_t key = 0;
};
Bounds bounds_of(const NvnState& s, const DrawArgs& d, bool add_origin);

/// What an unlit program with nothing but draw words in its colour gives a draw (rt_emit_spirv.h: verdict unlit, dependence solid): its colour
/// folded with the draw's words, the alpha, and the blend state. false for any other program (a lit one, one with textures, storage blocks or
/// a varying in its colour). Reads the program once, as the census does, with or without RX_VK_RT_EMIT_CENSUS
struct Unlit {
    float rgb[3] = {0, 0, 0}, alpha = 1.0f;
    bool exact = false, alpha_exact = true, blended = false;
    int src = 0, dst = 0;
    uint64_t shape = 0;
    uint64_t frag_hash = 0;   // (the fragment stage's words' FNV-1a, 0 when not read: a flip-book flame's is rt_emit::kFlipbookHash)
};
bool unlit_of(const NvnState& s, const Program& p, Unlit& out);

/// A sprite's candidate: an unlit program (no lighting loop) with textures and nothing screen-dependent in its colour: a tint of draw words times a texture at the vertex stage's coordinates (a flame, a glow,
/// a decal; the blend and the depth state tell which). `out.rgb` takes the texture channels as 1 (an upper bound: exact is false). kPending: the program has not been read yet (at most 3 programs a frame)
/// What a particle system's draw reads, for the flame census (vk_rt_emitters.cpp, `flamecensus=1`): the storage blocks of the vertex and the fragment stage (their number and sizes as the draw has
/// them bound), the layout the vertex stage's own reads give (rt_emit_records.h: the instance table, the record block, the record's stride and fields), and for up to `max_records` instances of the
/// draw the record's bytes (the words raw) with each field the stage reads and, where the layout is one `place_of` knows, the place the stage would give the particle. `map_ok` false: no layout was found
/// (`map` says why: a batch of quads picked by the vertex number, not by an instance, is that). Read on the CPU at the time of the draw, from the memory the game wrote
struct ParticleLook {
    bool map_ok = false, particle = false;
    std::string map;
    uint32_t record_stride = 0, table_stride = 0;
    uint32_t vs_blocks = 0, fs_blocks = 0;
    uint64_t vs_bytes[4]{}, fs_bytes[4]{};
    std::vector<std::string> records;   // (a line a record: the instance, its index, the words and the fields' reading)
};
/// Whether either stage of the program reads a storage block (a particle system's records)
bool reads_storage(const Program& p);
/// One live particle of a draw: where it is in the world (the stage's own arithmetic on its record, rt_emit_records.h place_of), and a size the record gives (the largest component of a vec4 at +192 or +208
/// whose three components are between a millimetre and 8: a scale; 0 none)
struct ParticleState {
    float place[3]{};
    uint32_t instance = 0, index = 0;   // (the instance in the draw and the record's number: the particle's identity, stable while it lives)
    float origin[3]{};   // (where the record's own matrix puts a particle at its local origin: the emitter's place; a torch's flame body is at it, its embers rise from it)
    float scale = 0;
};
/// The particles of a draw that have a place: up to `max` instances spread over the draw, each its record read through the instance table (the table's word read directly at the layout's offset and stride).
/// `out.layout` is set when the vertex stage's records were found; `out.read` how many instances were read. An unused slot (the game fills it with 0x6f6f6f6f) and any record whose place is not finite or is
/// beyond 100 km is not live
struct ParticleRead {
    std::vector<ParticleState> live;
    bool layout = false;     // (the vertex stage's records were found)
    uint32_t read = 0;       // (instances read)
};
bool particle_places(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max, ParticleRead& out);
bool particle_look(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max_records, ParticleLook& out);

/// One sprite of a flip-book flame draw, as its vertex stage puts it in the world this frame (rt_spv_vm.h runs the stage on the draw's own words): the quad's corners (the stage's location 15, world place) and
/// texture coordinates (location 11), the flip-book layer (location 1, x), the colour pair and the opacity weights the fragment stage mixes (locations 4, 5, 12) and the opacity (location 9, x)
struct FlipSprite {
    uint32_t instance = 0, corners = 0;
    float corner[4][3]{}, uv[4][2]{};
    float layer = 0, in4[4]{}, in5[4]{}, in12[4]{}, opacity = 0;
    float size = 0;   // (the largest distance between two corners, metres)
};
struct FlipRead {
    std::vector<FlipSprite> sprites;
    bool ran = false;
    std::string why;   // (why the vertex stage could not be run, when it could not)
    uint32_t vertices = 0;
};
/// The sprites of a flip-book flame draw (up to `max` instances spread over the draw): the vertex stage run for each of the draw's vertices of an instance (a quad: 4)
bool flip_sprites(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max, FlipRead& out);

/// A flame drawn as a mesh (the torch's program a2debe06673a442c): the world places of one instance's vertices as its vertex stage puts them this frame, three floats each in the order of the draw's primitives
/// (the stage's location 15, or 12 when it has no 15: a2debe06's world place), up to `max_vertices` of the draw's. `strip`: the draw's primitive is a triangle strip
struct MeshRead {
    std::vector<float> places;
    uint32_t vertices = 0, location = 0;
    bool strip = false, ran = false;
    std::string why;
};
bool flame_mesh(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t instance, uint32_t max_vertices, MeshRead& out);

/// (the storage rule: a program that reads storage blocks is a particle system's; `allow_storage` reads its folded colour and verdict anyway, for the census)
enum class SpriteAnswer { kNo, kPending, kStorage, kLit, kScreen, kYes };
SpriteAnswer sprite_of(const NvnState& s, const Program& p, Unlit& out, bool allow_storage = false);

/// What a lit program's emission with the lights off is for a draw (rt_emit_spirv.h: verdict emits; class solid with dependence solid: draw words, textures at the
/// vertex stage's coordinates and nothing per pixel, so the same from every camera position), folded with the draw's words, the texture channels taken as 1.
/// `accept` says which classes count (RX_VK_RT_GLOW): kGlowSolid the class above, kGlowView also a class `pixel` whose dependence is `view` (a factor of a normal or
/// a view vector, such as a rim: taken as 1, so an upper bound), kGlowResidue also a class `residue` with dependence `solid` (no word of the material block gates it:
/// an experiment, it may be baked light). kPending: the program has not been read yet (at most 3 programs are read a frame; ask again next frame); kNo: it is none of them
struct Lit {
    float rgb[3] = {0, 0, 0};
    bool exact = false;
    uint64_t shape = 0;
    const char* cls = "", *dep = "";             // (the program's class and dependence, as the census names them)
    uint32_t assumed_textures = 0, assumed_vertex = 0;   // (texture channels and per-vertex or per-pixel values taken as 1)
};
enum GlowClass : unsigned { kGlowSolid = 1, kGlowView = 2, kGlowResidue = 4, kGlowFamily = 8 };
enum class LitAnswer { kNo, kPending, kYes };
LitAnswer lit_of(const NvnState& s, const Program& p, Lit& out, unsigned accept = kGlowSolid);

/// A lit draw of the glow family #727's `emission_note` reads (vk_rt_scene.cpp: the colour table `c5[4j+32..34]`, `j = c5[78]`, times `c5[106] * c5[75] / clamp(c5[72], 0.01, 1)^2`, a
/// falloff of the draw's vertices from the point `c5[56..58]`, and a mask texture `c5[79]`): the colour as it gives it, the mask's mean not in it (`assumed_textures` is 1). The same
/// decision as `emission_note`'s, so that a glass it gives a glowing material slot gets a light too; the lanterns' glass, the doors' panes. false: not that family, or not glowing
bool glow_family_of(const NvnState& s, const Program& p, const DrawArgs& d, Lit& out);

/// A key for a draw's geometry: its index range, its position stream, the winding and the object block's matrix with its origin; 0 for a draw that is not an indexed triangle list
/// with a position of RGB32F or RGBA16F. Two draws of one key have the same triangles in the world (the cache of a draw's islands)
uint64_t geometry_key(const NvnState& s, const DrawArgs& d);

/// The draw's triangles in the world (nine floats each): an indexed triangle list with a position of RGB32F or RGBA16F, at most `max_tris` triangles,
/// the object block's matrix with its origin when `add_origin`. false: the draw is not that, or has more
bool triangles_of(const NvnState& s, const DrawArgs& d, bool add_origin, uint32_t max_tris, std::vector<float>& out);

/// A program translated in this run (its code is in no file yet): read at once, so that a draw of it finds it
void program(const Program& p, const std::vector<std::vector<uint32_t>>& spirv);

}  // namespace mkwvk::rt::emit
