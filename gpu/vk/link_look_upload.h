// The renderer's side of Link's colours (link_look.h is the menu's): vk_texture.cpp asks, for each texture it uploads, whether a recipe of the table
// (link_look_recipes.h) names it, and if the player chose a colour it lays a recoloured copy of the bytes over the guest's for that one upload, so the game's
// memory is never written. One upload at a time on a thread: begin() ... overlay() ... end(), the overlay belonging to the calling thread (the replay's segments
// upload in parallel). tests/test_link_look_seam.py
#pragma once
#include <cstdint>
#include <string>

namespace mkwvk::link_look {

/// Where the builder put the recipe table (<game folder>/look/recipes.txt). Read at the next ask, once; a new path reads again. Without it, or with a
/// table that names nothing, wanted() is false and no texture is looked at
void set_recipes_path(const std::string& path);

/// Cheap, any thread: a recipe could match a texture of w x h texels whose storage is `total` bytes
bool wanted(uint64_t total, uint32_t w, uint32_t h);

/// The texture an upload is for (what the log says about a hit)
struct Upload {
    uint64_t gpu = 0, total = 0;
    uint32_t width = 0, height = 0;
    int nvn_format = 0;
    bool partial = false, astc = false, bc = false;
    int vk_format = 0;
};

struct Hit {
    bool hit = false;          // a recipe names this texture
    bool overlay = false;      // and a colour is chosen: this thread now has a recoloured copy to lay over the guest's bytes
    uint32_t generation = 0;   // the choice it was made under (link_look::generation()); the texture is stale() when that moves
};

/// At the start of an upload of [gpu, gpu + total): `raw` is the guest's storage, `total` bytes. Hashes it against the recipes that could match
Hit begin(const Upload& up, const uint8_t* raw);
/// This thread's overlay covers any of [gpu, gpu + n)
bool overlaps(uint64_t gpu, uint64_t n);
/// Lays the overlay over `data`, which holds the guest's bytes of [gpu, gpu + n)
void overlay(uint64_t gpu, uint8_t* data, uint64_t n);
/// The upload is over: this thread has no overlay
void end();

/// A texture made under choice `made_under` (Hit::generation; 0: not a recipe's texture) is out of date: the choice moved since
bool stale(uint32_t made_under);

struct Stats {
    uint64_t hashed = 0, hits = 0, painted = 0, from_cache = 0;
    double hash_ms = 0, paint_ms = 0;
};
Stats stats();

}  // namespace mkwvk::link_look
