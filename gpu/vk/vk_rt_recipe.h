// The recipe of a lit draw (docs/ray-tracing.md, Textured hits, "The recipe at a hit"; RX_VK_RT_HIT=1, off by default: nothing here runs or is made without it).
// Per program, once: its fragment and vertex modules are read for the base colour (rt_roles_spirv.h's roles_find) and the recipe kept, or the analyser's reason.
// Per draw: the constant words the recipe names are read and the recipe folded with them into a residual (rt_recipe_fold.h), kept in a table of residuals the hit
// shader reads (rt_hitrec_math.h's Resid); the fold is cached by the program and a hash of those words, and made again only when they change. What a hit
// record needs of the draw beyond that (the textures' handles, the attributes' streams) is read at each draw by vk_rt_hitrec.cpp from what this tells.
#pragma once

#include <string>
#include <vector>

#include "rt_hitrec_math.h"
#include "rt_recipe_fold.h"
#include "vk_rt.h"

namespace mkwvk {
struct Stage;   // (vk_progcache.h)
}

namespace mkwvk::rt::recipe {

/// The residuals the table keeps (a draw's residual is one of them: its index is Use::resid)
constexpr uint32_t kTableEntries = 2048;

/// What a lit draw's recipe says
struct Use {
    uint32_t state = rt_hitrec::kRNone;   // (rt_hitrec_math.h's kRNone .. kRRefused)
    uint32_t why = 0;                     // (rt_recipe_fold.h's Why, for the states that are not a residual)
    uint32_t resid = rt_hitrec::kNoResid; // (the residual's index in the table)
    uint32_t gen = 0;                     // (the table entry's generation when this was made: it is the residual's while `current` says so)
    bool guess = false;                   // (the channel order is the analyser's guess)
    bool unlit = false;                   // (the program has no lighting loop: the residual is its output colour)
    uint32_t kinds = 0;                   // (an approximate residual: rt_recipe_fold.h's PixelKind bits of what was replaced by its neutral value)
    uint32_t nsamples = 0, nstreams = 0;
    uint32_t handle[6] = {};              // (the textures' handles at this draw: the low 20 bits name the texture; 0: none)
    uint32_t stream_loc[4] = {};          // (the vertex attributes the residual reads, by location)
    bool alpha = false;                   // (the recipe names the discard's compare)
    uint32_t alpha_handle = 0, alpha_chan = 0, alpha_cmp = 0, alpha_desc = 0;   // (alpha_desc: constant block << 16 | offset)
    float alpha_ref = 0.0f;
};

/// RX_VK_RT_HIT, as vk_rt_hitrec.h reads it
bool wanted();

/// A stage's SPIR-V as the program cache file has it (a program read from the cache). False: it is not there (a program translated in this run has no place in the file until the next start)
bool stage_from_cache(const Program& p, const Stage& stage, std::vector<uint32_t>& out);

/// A frame begins: this frame's analysis budget
void begin(uint64_t frame);

/// A lit draw's recipe (the program analysed on its first lit draw, within the frame's budget; the fold cached). Thread-safe
Use use_of(const NvnState& s, const Program& p, uint64_t frame);

/// Whether the residual a Use names is still in its table entry (an entry nothing used for 2 frames is given to another residual when the table is full; a geometry's
/// last lit draw may be older than that)
bool current(const Use& u);

/// A program translated in this run (vk_progcache.cpp's program_cache_save): its modules are kept, a few, until the program's first lit draw asks for them,
/// since a program that was not read from the cache has no place in the file to read them from. Thread-safe
void program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv);

/// The table's entries made or changed since the last call: [first, last), the table itself (valid until the next call into this file)
struct Dirty {
    uint32_t first = 0, last = 0;
    const rt_hitrec::Resid* table = nullptr;
};
Dirty take_dirty();

/// A table entry that holds words of its own, not a residual (the ground's table of materials, rt_hitrec_math.h's ground_pack): `words` is rt_hitrec::kGroundWords long, the entry
/// found by them or made now. Returns its index (kNoResid: the table is full) and its generation in *gen; it is kept while something asks again within 2 frames (use_raw)
uint32_t put_raw(const uint32_t* words, uint64_t frame, uint32_t* gen);
/// Whether entry `index` is still the one of generation `gen`, marking it used this frame (false: it was given to another)
bool use_raw(uint32_t index, uint32_t gen, uint64_t frame);

/// The entries of the table of residuals in use (a table that is full leaves the draws that come after with today's picture: what the instance store's bound looks at)
struct TableState {
    uint32_t capacity = 0;
    uint32_t entries = 0;           // (given out: a table that has been running a while has them all, reclaimable ones among them: no measure of pressure)
    uint32_t held = 0;              // (used within 2 frames: not to be given to another residual)
    uint32_t held_by_records = 0;   // (of them: asked for by no lit draw in those frames, only by a kept record's turn: what letting the kept records go frees)
    uint64_t refused = 0;           // (residuals made and not taken in, the table having no entry to give, since the start)
};
TableState table_state(uint64_t frame);

/// An instance record made, by the recipe's state and reason (and whether the program is unlit); an approximate one's kinds
void note_record(uint32_t state, uint32_t why, bool unlit);
void note_approx(uint32_t kinds);

/// The log's lines since the last (every 600 frames: hit_rec's own line says when)
void log_stats();

}   // namespace mkwvk::rt::recipe
