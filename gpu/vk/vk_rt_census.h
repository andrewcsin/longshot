// The census of the draws the ray tracing scene takes (docs/ray-tracing.md, Census): what a hit shader would need to know about each distinct
// program, told once in the log (vertex attributes, the fragment stage's textures, which texture the scene's own rules pick), and totals by
// geometry class. RX_VK_RT_CENSUS=<n> reads every n-th frame; off, the hooks in vk_rt_scene.cpp cost one load (on()). It changes nothing.
#pragma once

#include <cstdlib>
#include <string>

#include "rt_census_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::census {

inline uint32_t every() {
    static const uint32_t n = rt_census::every_from(getenv("RX_VK_RT_CENSUS"));
    return n;
}
inline bool on() { return every() != 0; }

inline constexpr int kStatic = rt_census::kStatic, kSkinned = rt_census::kSkinned, kTerrain = rt_census::kTerrain, kMesh = rt_census::kMesh;

/// A texture as the scene kept it (vk_rt_scene.cpp's MeanJob): the one its colour rule picked for a geometry
struct Pick {
    const nvn_tex* tex = nullptr;
    const nvn_view* view = nullptr;
    bool has_view = false;
};

/// A draw the scene takes (or, a lit draw, takes the material of)
struct Draw {
    int cls = kStatic;
    uint32_t mask = 0;          // (the instance mask the scene gives it: vk_rt.h's kOpaque, kCutout, ...)
    bool lit = false;           // (into the scene's colour: its fragment stage is the lighting's)
    bool cascade = false;
    Pick colour;                // (the colour rule's pick for the draw's geometry: null when none is known)
    uint32_t ground = 0;        // (terrain: the texture id of the ground's map, ground_map)
    uint32_t mesh_uv = 0;       // (mesh: the records' coordinate word, 0 when not a card)
    uint32_t mesh_tex = 0;      // (mesh: the alpha texture's handle)
};

/// The fragment stage's textures of a program as the census tells them (` tex(n): [c<buffer>+<offset> <type> #<texture> n<NVN format> i<image format> v<view format> <w>x<h>x<layers>/<levels> ...]`),
/// for the list of the lantern lights (vk_rt_emitters.cpp), which tells a program's draw the first time it made a light
std::string fragment_textures(const NvnState& s, const Program& p);

/// A draw, before it is recorded. Only the sampled frames do anything
void note(const NvnState& s, const Program& p, const Draw& d);

/// The scene's colour pick for a geometry, by what vk_rt_scene.cpp keeps: its materials by geometry hash (a `.slot`) and, by slot, the
/// texture asked of the GPU for the mean (`.tex`, `.view`, `.has_view`). A template so that the scene's own types stay its own
template <class Materials, class Means>
Pick colour_of(const Materials& materials, const Means& means, uint64_t geo_hash) {
    const auto m = materials.find(geo_hash);
    if (m == materials.end() || !m->second.slot) return {};
    const auto j = means.find(m->second.slot);
    if (j == means.end()) return {};
    return {&j->second.tex, &j->second.view, j->second.has_view};
}

}  // namespace mkwvk::rt::census
