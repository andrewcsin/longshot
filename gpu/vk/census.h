// (longshot) The draw-tuple census (RX_VK_CENSUS=<file>): each draw's and dispatch's abstract tuple (draw_tuple.h's D line,
// tuple::op_hash) counted under the path of recording sites it was recorded in, and written every 300 presents. The engine
// port compares the main path's census with its own (EnginePortDesign §8.2 (b)): the distinct tuples per path and their
// counts, within two main runs' spread (scripts/profiling/draw_census.py).
//
// A site is a recording's BeginRecording return address: host/nvn_native.c records NOP_CENSUS_SITE{site} first in every
// recording and NOP_CENSUS_SITE{0} last, with HOS_NVN_SITES=1 only. A called recording is copied into its caller whole
// (inline_recording), so its two site ops nest inside the caller's: the replay's case calls census_site, which pushes a
// site and pops at 0. The path holds the outermost 4 sites; deeper ones are counted (depth) but not kept.
//
// A path is a state's: the replay runs every queue's submissions on its thread, each queue with its NvnState, and stops a
// queue's recording at a wait not met to run another queue's before the rest of it. So a context keeps the path of the
// state it last saw a site op of (owner) in path, and the others' aside: a site op, or a note of a state that has one aside,
// swaps it in. An engine list (E1, E2) sets ccx().path and depth from its MkwVkEngListDesc::census_site directly, with owner
// null: its notes use that path as it is (its state never has a site op).
//
// Nothing shared is written per draw: the counts are the calling context's (TLS_OBJECT ccx), each behind its own lock
// (uncontended but at census_present), and census_present merges every context's under the census mutex.
//
// The file: one line per (path, hash) of the window, appended at the 300th present of each:
//   <window> <path> <hash> <count>
// window counts from 1; path the sites outermost first, as hex joined by '<' ("-": none); hash 16 hex digits.
#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "draw_tuple.h"

namespace mkwvk {

/// A window's key: the path (depth up to 4, the rest 0) and the tuple's hash
struct CensusKey {
    uint64_t path[4];
    uint8_t depth;
    uint64_t hash;
    bool operator==(const CensusKey& o) const;
};
struct CensusKeyHash {
    size_t operator()(const CensusKey& k) const;
};

/// A context's census: the site path it records under and its counts since the last window
struct CensusCtx {
    uint64_t path[4] = {};   // (outermost first)
    uint8_t depth = 0;       // (sites entered; past 4 they are not in path)
    const void* owner = nullptr;   // (the state whose path this is: the replay's; null: set directly)
    struct Aside {
        const void* owner;
        uint64_t path[4];
        uint8_t depth;
    };
    std::vector<Aside> aside;   // (the other states' paths)
    std::mutex mu;           // (the counts': census_note's and census_present's)
    std::unordered_map<CensusKey, uint64_t, CensusKeyHash> window;
    CensusCtx();    // (registers it with census_present)
    ~CensusCtx();   // (its counts left for the next window, unregistered)
    CensusCtx(const CensusCtx&) = delete;
    CensusCtx& operator=(const CensusCtx&) = delete;
};

/// The calling context's census (made at its first note or site)
CensusCtx& ccx();
/// It, if made (null: none yet)
CensusCtx* ccx_made();

/// RX_VK_CENSUS is set to a file (read once, at load)
extern const bool census_enabled;
inline bool census_on() { return census_enabled; }

/// One draw or dispatch as the game asked for it: its tuple's hash counted under the path of s (the context's path when s
/// has none aside). prog: the program key (0: none)
void census_note(const NvnState& s, const tuple::Args& a, uint64_t prog);
/// NOP_CENSUS_SITE in s's stream: a recording's site entered (site != 0), or the innermost left (0). Nothing with the
/// census off
void census_site(const NvnState& s, uint64_t site);
/// A present: every 300th, the window's counts from every context appended to the file. Nothing with the census off
void census_present();

/// A draw's arguments (DrawArgs: vk_draw.h) as the tuple's: a mesh draw's task groups as its count, its first task as its
/// first; a non-indexed draw's index type and address 0
template <class D>
tuple::Args census_draw_args(const D& d) {
    tuple::Args a;
    a.op = 1;
    a.count = d.mesh ? (uint32_t)d.groups[0] : (uint32_t)d.count;
    a.instances = (uint32_t)d.instances;
    a.first = d.mesh ? d.first_task : (uint32_t)d.first;
    a.base_vertex = (uint32_t)d.base_vertex;
    a.base_instance = (uint32_t)d.base_instance;
    a.primitive = (uint32_t)d.prim;
    a.index_type = d.indexed ? (uint32_t)d.itype : 0;
    a.index_address = d.indexed ? d.ibuf : 0;
    a.indirect = d.indirect;
    return a;
}
/// A dispatch's: an indirect one's groups 0 (read on the GPU)
inline tuple::Args census_dispatch_args(uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {
    tuple::Args a;
    a.op = 0;
    a.x = indirect ? 0 : x, a.y = indirect ? 0 : y, a.z = indirect ? 0 : z;
    a.indirect = indirect;
    return a;
}

} // namespace mkwvk
