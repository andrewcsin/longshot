// The recipe of a lit draw (vk_rt_recipe.h).
//
// Cost, and what bounds it. Per program, once: roles_find on the two modules (a few ms; the census took 13 s for the whole cache on every core), within a budget
// of kAnalysisBudgetNs a frame (one program at least, so that none waits for ever), the rest asked again by the next lit draw: such a draw keeps today's
// picture (reason "waiting its turn") meanwhile. Per lit draw: the recipe's words are read (a median of 13, 90 % at most 45, with the matrices' six or
// twelve) and hashed, and the cache looked up; a hit costs those reads and one lookup, about a microsecond; the fold (a few microseconds, the census's mean) runs
// only on a miss, and a table read at a computed index is read again and compared (it is not in the key). The cache and the table hold kTableEntries, an entry
// not used for 2 frames is reclaimed when the table is full, and a full table with nothing to reclaim leaves the draw with today's picture, counted.
#include "vk_rt_recipe.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <unordered_map>

#include "rt_recipe_unlit.h"
#include "vk_progcache.h"
#include "vk_rt_hitrec.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::recipe {
namespace {

namespace rs = rt_roles_spirv;
using Clock = std::chrono::steady_clock;

constexpr int64_t kAnalysisBudgetNs = 3'000'000;   // (a frame's: the first program of a frame is analysed whatever it takes)
constexpr size_t kStashMax = 64, kProgramsMax = 4096, kCacheMax = 8192;
constexpr uint32_t kWordsMax = 1u << 20;
constexpr uint64_t kFoldTold = 120;   // (folds the log tells: a line each for the first ones, the programs' first draws)

int64_t since(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t).count(); }
uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h *= 0xbf58476d1ce4e5b9ull;
    return h ^ (h >> 29);
}

struct ProgramRecipe {
    enum State { kReady, kRefused, kNoSpirv } state = kNoSpirv;
    uint32_t why = 0;
    bool unlit = false;                      // (no lighting loop: the recipe is the output's colour, rt_recipe_unlit.h)
    rs::Roles roles;
    std::vector<rt_recipe::WordRef> words;   // (sorted: the fold's key is made of them in this order)
};
struct Entry {
    rt_recipe::Folded f;
    uint32_t slot = rt_hitrec::kNoResid, gen = 0;
    uint64_t used = 0;    // (the last frame anything asked for it: a lit draw, or a kept record's turn, use_raw)
    uint64_t drawn = 0;   // (the last frame a LIT DRAW asked for it: an entry used and not drawn is held by kept records alone)
};
struct Stashed {
    uint64_t id = 0;
    std::vector<uint32_t> frag, vert;
};

struct Window {   // (what the log's line tells, since the last)
    uint64_t draws = 0, folds = 0, refolds = 0, hits = 0, words_read = 0, analysed = 0, pending = 0, table_full = 0;
    int64_t use_ns = 0, fold_ns = 0, analysis_ns = 0, frames = 0;
    uint64_t records[5]{};
    uint64_t unlit_exact = 0, unlit_approx = 0;   // (of the records: those of programs with no lighting loop)
    std::map<uint32_t, uint64_t> approx_kinds;   // (approximate records, by the PixelKind bits of what was replaced)
    std::map<uint32_t, uint64_t> why;       // (records that fell back or were refused, by reason)
    std::map<uint32_t, uint64_t> fold_why;  // (folds that made no residual)
    uint64_t discard_draws = 0, alpha_same = 0, alpha_other = 0, alpha_channel = 0, alpha_none = 0;
};

struct State {
    std::mutex mu;
    uint64_t frame = 0;
    int64_t analysis_ns_frame = 0;
    uint32_t analysed_frame = 0;
    std::unordered_map<uint64_t, ProgramRecipe> programs;
    std::unordered_map<uint64_t, Entry> cache;
    std::vector<rt_hitrec::Resid> table = std::vector<rt_hitrec::Resid>(kTableEntries);
    std::vector<uint64_t> slot_key = std::vector<uint64_t>(kTableEntries, 0);
    std::vector<uint32_t> free_slots, slot_gen = std::vector<uint32_t>(kTableEntries, 0);   // (a slot's generation: counted up each time it is given)
    uint32_t cursor = 0, dirty_lo = kTableEntries, dirty_hi = 0;
    Window w;
    uint64_t total_programs = 0, total_ready = 0, total_refused = 0, table_full_total = 0;
    std::map<uint32_t, uint64_t> refused_why;
    uint64_t alpha_told = 0, fold_told = 0;   // (folds the log has told: kFoldTold at most)
    std::mutex stash_mu;
    std::deque<Stashed> stash;
    State() {
        for (uint32_t i = kTableEntries; i-- > 0;) free_slots.push_back(i);
    }
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

/// The draw's constant words as the recipe asks for them: the fragment stage's blocks and the vertex stage's
struct DrawWords : rt_recipe::WordSource {
    const NvnState& s;
    const Stage* fs;
    const Stage* vs;
    mutable uint64_t reads = 0;
    DrawWords(const NvnState& state, const Stage* f, const Stage* v) : s(state), fs(f), vs(v) {}
    uint32_t read(const Stage* stage, uint32_t block, uint32_t word) const {
        reads++;
        return stage && word < kWordsMax ? stage_cbuf_word(s, *stage, block, word * 4) : 0u;
    }
    uint32_t frag(uint32_t block, uint32_t word) const override { return read(fs, block, word); }
    uint32_t vert(uint32_t block, uint32_t word) const override { return read(vs, block, word); }
};

/// A stage's SPIR-V as the program cache file has it (a program read from the cache: where its code is is noted in the stage). False: not there
bool read_from_cache(const Program& p, const Stage& stage, std::vector<uint32_t>& out) {
    if (!stage.code_words || stage.code_words > (8u << 20) || !stage.record_size || stage.record_at < 16 || disk_path.empty()) return false;
    FILE* in = fopen(disk_path.c_str(), "rb");
    if (!in) return false;
    uint64_t head[2] = {};
    out.resize(static_cast<size_t>(stage.code_words));
    // (the record's head is checked first, as the cache's own reads do: a stale place is no code, not another program's)
    const bool ok = _fseeki64(in, stage.record_at - 16, SEEK_SET) == 0 && fread(head, 8, 2, in) == 2 && head[0] == p.key && head[1] == stage.record_size &&
                    _fseeki64(in, stage.code_at, SEEK_SET) == 0 && fread(out.data(), 4, out.size(), in) == out.size();
    fclose(in);
    return ok;
}

/// A program's recipe: analysed now (false in *waiting: not within this frame's budget)
ProgramRecipe* program_of(State& S, const Program& p, uint64_t id, bool* waiting) {
    const auto known = S.programs.find(id);
    if (known != S.programs.end()) return &known->second;
    *waiting = false;
    if (S.programs.size() >= kProgramsMax) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) logf("vk: rt recipe: %zu programs analysed, no more kept: the others keep today's picture", S.programs.size());
        return nullptr;
    }
    if (S.analysed_frame && S.analysis_ns_frame >= kAnalysisBudgetNs) {
        *waiting = true;
        return nullptr;
    }
    const auto t0 = Clock::now();
    ProgramRecipe& r = S.programs[id];
    const Stage *fs = nullptr, *vs = nullptr;
    for (const Stage& stage : p.stages) {
        if (stage.nvn_stage == 1) fs = &stage;
        if (stage.nvn_stage == 0) vs = &stage;
    }
    std::vector<uint32_t> frag, vert;
    bool have = fs != nullptr;
    {
        std::lock_guard lk(S.stash_mu);
        for (auto it = S.stash.begin(); it != S.stash.end(); ++it)
            if (it->id == id) {
                frag = std::move(it->frag), vert = std::move(it->vert);
                S.stash.erase(it);
                break;
            }
    }
    if (frag.empty()) have = have && read_from_cache(p, *fs, frag) && (!vs || read_from_cache(p, *vs, vert));
    S.total_programs++;
    if (!have || frag.empty()) {
        r.state = ProgramRecipe::kNoSpirv, r.why = rt_recipe::kPlNoAnalysis;
    } else {
        const uint32_t* vsrc = vert.empty() ? nullptr : vert.data();
        rs::Reason why = rs::roles_find(frag.data(), frag.size(), vsrc, vert.size(), r.roles);
        if (why == rs::Reason::kNoLoop) {   // (a program with no lighting loop outputs its surface's colour itself: the emission analysis lifts it)
            rs::Roles unlit;
            if (rt_recipe_unlit::find(frag.data(), frag.size(), vsrc, vert.size(), unlit) == rs::Reason::kFound) r.roles = std::move(unlit), r.unlit = true, why = rs::Reason::kFound;
        }
        if (why != rs::Reason::kFound) {
            r.state = ProgramRecipe::kRefused, r.why = static_cast<uint32_t>(why);
            r.roles = rs::Roles();   // (the refused tree is not kept)
            S.total_refused++, S.refused_why[r.why]++;
        } else {
            r.state = ProgramRecipe::kReady;
            r.words = rt_recipe::detail::word_list(r.roles);
            S.total_ready++;
        }
    }
    const int64_t ns = since(t0);
    S.analysis_ns_frame += ns, S.analysed_frame++, S.w.analysed++, S.w.analysis_ns += ns;
    if (S.total_programs <= 40)
        logf_at(log_debug, "vk: rt recipe: program %016llx: %s (%zu nodes, %zu textures, %zu words, %.2f ms)", static_cast<unsigned long long>(p.key),
                r.state == ProgramRecipe::kReady ? (r.unlit ? "understood (unlit)" : "understood") : rt_recipe::why_text(r.why), r.roles.nodes.size(), r.roles.samples.size(), r.words.size(), static_cast<double>(ns) / 1e6);
    return &r;
}

uint32_t take_slot(State& S, uint64_t frame) {
    if (!S.free_slots.empty()) {
        const uint32_t i = S.free_slots.back();
        S.free_slots.pop_back();
        S.slot_gen[i]++;
        return i;
    }
    for (uint32_t n = 0; n < kTableEntries; n++) {   // (the table is full: an entry nothing used for 2 frames goes)
        const uint32_t i = (S.cursor + n) % kTableEntries;
        const auto it = S.cache.find(S.slot_key[i]);
        if (it != S.cache.end() && it->second.slot == i && it->second.used + 2 < frame) {
            S.cache.erase(it);
            S.cursor = i + 1;
            S.slot_gen[i]++;
            return i;
        }
    }
    return rt_hitrec::kNoResid;
}

/// The draw's compare against what the scene's cut bake takes today: the lowest-offset 2D colour texture of the fragment stage, its alpha channel
void compare_alpha(State& S, const Program& p, const Stage& fs, const Use& u) {
    if (!fs.info.uses_demote_to_helper_invocation) return;
    S.w.discard_draws++;
    const Shader::TextureDescriptor* td = nullptr;
    for (const auto& t : fs.info.texture_descriptors)
        if (t.type == Shader::TextureType::Color2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
    if (!u.alpha) return void(S.w.alpha_none++);
    const uint32_t bake = td ? (td->cbuf_index << 16 | td->cbuf_offset) : 0u;
    const bool same_texture = bake == u.alpha_desc, same_channel = u.alpha_chan == 3;
    if (same_texture && same_channel) return void(S.w.alpha_same++);
    (same_texture ? S.w.alpha_channel : S.w.alpha_other)++;
    if (S.alpha_told++ < 12)
        logf("vk: rt recipe: program %016llx: the discard compares texture c%u+%#x channel %u (compare %u), the cut bake takes c%u+%#x channel 3", static_cast<unsigned long long>(p.key),
             u.alpha_desc >> 16, u.alpha_desc & 0xffffu, u.alpha_chan, u.alpha_cmp, bake >> 16, bake & 0xffffu);
}

}   // namespace

bool wanted() { return hrec::wanted(); }

bool stage_from_cache(const Program& p, const Stage& stage, std::vector<uint32_t>& out) { return read_from_cache(p, stage, out); }

void begin(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    S.analysis_ns_frame = 0, S.analysed_frame = 0;
    S.w.frames++;
    if (frame % 600 == 0 && S.cache.size() > kCacheMax / 2) {   // (entries nothing has asked for in 10 s)
        for (auto it = S.cache.begin(); it != S.cache.end();) {
            if (it->second.used + 600 < frame) {
                if (it->second.slot != rt_hitrec::kNoResid) S.free_slots.push_back(it->second.slot);
                it = S.cache.erase(it);
            } else {
                ++it;
            }
        }
    }
}

namespace {

/// The log's line for a fold: what the residual is (exact or approximate and made of what, its size), or why there is none, and the words it was made from, which the
/// next census can read back (work/rt/research/recipe-census/real_words.py): block:word=value of every word the recipe names
void tell_fold(State& S, const ProgramRecipe& pr, const Program& p, const rt_recipe::Folded& f, bool made, DrawWords& words) {
    S.fold_told++;
    char head[400];
    int n;
    if (!made) {
        n = snprintf(head, sizeof head, "vk: rt recipe: program %016llx%s: no residual: %s (detail %u)", static_cast<unsigned long long>(p.key), pr.unlit ? " (unlit)" : "", rt_recipe::why_text(f.why), f.detail);
    } else {
        std::string kinds;
        for (uint32_t b = 1; b < 256; b <<= 1)
            if (f.pixel_kinds & b) kinds += std::string(kinds.empty() ? "" : ", ") + rt_recipe::pixel_kind_name(b);
        n = snprintf(head, sizeof head, "vk: rt recipe: program %016llx%s: %s%s%s, %u ops, %u textures, %u attributes%s", static_cast<unsigned long long>(p.key), pr.unlit ? " (unlit)" : "",
                     f.approx ? "approximate by " : "exact", f.approx ? (kinds.empty() ? "a neutral cancellation" : kinds.c_str()) : "", f.channels_known ? "" : ", channel order guessed", f.n, f.nsamples,
                     f.nstreams, f.alpha ? ", a discard" : "");
    }
    std::string line(head, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof head) - 1)));
    line += "; words";
    char b[48];
    for (const rt_recipe::WordRef& ref : pr.words) {
        const uint32_t v = ref.stage ? words.vert(ref.block, ref.word) : words.frag(ref.block, ref.word);
        const int m = snprintf(b, sizeof b, " %c%u:%u=%g", ref.stage ? 'v' : 'f', static_cast<unsigned>(ref.block), static_cast<unsigned>(ref.word), static_cast<double>(rt_hitrec::bits_to_float(v)));
        if (line.size() + static_cast<size_t>(m) > 3000) {
            line += " ...";
            break;
        }
        line += b;
    }
    logf("%s", line.c_str());
}

/// The cache's entry for the draw's words: found by the program and a hash of them (a table word read at an index the words made is read again and compared), or the
/// fold made now. nullptr: the table is full, and nothing was kept
Entry* entry_for(State& S, const ProgramRecipe& pr, const Program& p, uint64_t id, DrawWords& words, uint64_t frame) {
    uint64_t key = id;
    for (const rt_recipe::WordRef& ref : pr.words) key = mix(key, ref.stage ? words.vert(ref.block, ref.word) : words.frag(ref.block, ref.word));
    const auto found = S.cache.find(key);
    if (found != S.cache.end()) {
        bool same = true;
        for (const rt_recipe::DynRead& d : found->second.f.dyn) same = same && words.frag(d.block, d.word) == d.value;
        if (same) return S.w.hits++, found->second.used = frame, found->second.drawn = frame, &found->second;
        S.w.refolds++;
    }
    const auto t1 = Clock::now();
    Entry fresh;
    const bool made = rt_recipe::fold(pr.roles, words, fresh.f);
    S.w.folds++;
    S.w.fold_ns += since(t1);
    if (!made) S.w.fold_why[fresh.f.why]++;
    if (S.fold_told < kFoldTold) tell_fold(S, pr, p, fresh.f, made, words);
    if (made) {
        const uint32_t slot = take_slot(S, frame);
        if (slot == rt_hitrec::kNoResid) return S.w.table_full++, S.table_full_total++, nullptr;
        fresh.slot = slot, fresh.gen = S.slot_gen[slot];
        S.table[slot] = rt_recipe::pack(fresh.f);
        S.slot_key[slot] = key;
        S.dirty_lo = std::min(S.dirty_lo, slot), S.dirty_hi = std::max(S.dirty_hi, slot + 1);
    }
    fresh.used = frame, fresh.drawn = frame;
    if (S.cache.size() >= kCacheMax) {   // (a cache of every fold there ever was: what nothing asked for in a second goes)
        for (auto it = S.cache.begin(); it != S.cache.end();) {
            if (it->second.used + 60 < frame) {
                if (it->second.slot != rt_hitrec::kNoResid) S.free_slots.push_back(it->second.slot);
                it = S.cache.erase(it);
            } else {
                ++it;
            }
        }
    }
    const auto old = S.cache.find(key);
    if (old != S.cache.end() && old->second.slot != rt_hitrec::kNoResid && old->second.slot != fresh.slot) S.free_slots.push_back(old->second.slot);
    return &(S.cache[key] = std::move(fresh));
}

/// What an entry tells at this draw: the textures' handles are the draw's own, read now
Use use_from(const NvnState& s, const Program& p, const Stage& fs, const Entry& e, State& S, bool unlit) {
    const rt_recipe::Folded& f = e.f;
    Use u;
    u.guess = !f.channels_known, u.unlit = unlit;
    if (f.alpha) {
        u.alpha = true, u.alpha_chan = f.alpha_chan, u.alpha_cmp = f.alpha_cmp, u.alpha_desc = f.alpha_cbuf << 16 | (f.alpha_offset & 0xffffu), u.alpha_ref = f.alpha_ref;
        u.alpha_handle = stage_cbuf_word(s, fs, f.alpha_cbuf, f.alpha_offset);
    }
    compare_alpha(S, p, fs, u);
    if (f.why) {
        u.state = rt_hitrec::kRFallback, u.why = f.why;
        return u;
    }
    u.state = f.approx ? rt_hitrec::kRApprox : rt_hitrec::kRExact, u.resid = e.slot, u.gen = e.gen, u.kinds = f.pixel_kinds;
    u.nsamples = f.nsamples, u.nstreams = f.nstreams;
    for (uint32_t k = 0; k < f.nsamples; k++) u.handle[k] = stage_cbuf_word(s, fs, f.samples[k].cbuf, f.samples[k].offset);
    for (uint32_t k = 0; k < f.nstreams; k++) u.stream_loc[k] = f.stream_loc[k];
    return u;
}

}   // namespace

Use use_of(const NvnState& s, const Program& p, uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto t0 = Clock::now();
    S.w.draws++;
    Use u;
    const Stage *fs = nullptr, *vs = nullptr;
    for (const Stage& stage : p.stages) {
        if (stage.nvn_stage == 1) fs = &stage;
        if (stage.nvn_stage == 0) vs = &stage;
    }
    if (fs) {
        const uint64_t id = mix(p.key, p.variant);
        bool waiting = false;
        ProgramRecipe* pr = program_of(S, p, id, &waiting);
        if (!pr) {
            u.state = rt_hitrec::kRFallback, u.why = waiting ? rt_recipe::kPlPending : rt_recipe::kPlNoAnalysis;
            S.w.pending += waiting;
        } else if (pr->state == ProgramRecipe::kNoSpirv) {
            u.state = rt_hitrec::kRFallback, u.why = pr->why;
        } else if (pr->state == ProgramRecipe::kRefused) {
            u.state = rt_hitrec::kRRefused, u.why = pr->why;
        } else {
            DrawWords words(s, fs, vs);
            const Entry* e = entry_for(S, *pr, p, id, words, frame);
            S.w.words_read += words.reads;
            if (!e) u.state = rt_hitrec::kRFallback, u.why = rt_recipe::kPlTableFull;
            else u = use_from(s, p, *fs, *e, S, pr->unlit);
        }
    }
    S.w.use_ns += since(t0);
    return u;
}

bool current(const Use& u) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return u.resid < kTableEntries && S.slot_gen[u.resid] == u.gen;
}

void program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv) {
    if (p.compute || p.mesh || p.fallback || spirv.size() != p.stages.size()) return;
    const Stage* fs = nullptr;
    size_t fi = 0, vi = spirv.size();
    for (size_t k = 0; k < p.stages.size(); k++) {
        if (p.stages[k].nvn_stage == 1) fs = &p.stages[k], fi = k;
        if (p.stages[k].nvn_stage == 0) vi = k;
    }
    if (!fs || fs->info.texture_descriptors.empty()) return;   // (not a program with a material)
    Stashed s;
    s.id = mix(p.key, p.variant);
    s.frag = spirv[fi];
    if (vi < spirv.size()) s.vert = spirv[vi];
    State& S = st();
    std::lock_guard lk(S.stash_mu);
    S.stash.push_back(std::move(s));
    while (S.stash.size() > kStashMax) S.stash.pop_front();
}

Dirty take_dirty() {
    State& S = st();
    std::lock_guard lk(S.mu);
    Dirty d;
    d.table = S.table.data();
    if (S.dirty_hi > S.dirty_lo) d.first = S.dirty_lo, d.last = S.dirty_hi;
    S.dirty_lo = kTableEntries, S.dirty_hi = 0;
    return d;
}

uint32_t put_raw(const uint32_t* words, uint64_t frame, uint32_t* gen) {
    State& S = st();
    std::lock_guard lk(S.mu);
    uint64_t key = 0x67726f756e64ull;   // ("ground": not a program's key)
    for (uint32_t i = 0; i < rt_hitrec::kGroundWords; i++) key = mix(key, words[i]);
    const auto found = S.cache.find(key);
    if (found != S.cache.end() && found->second.slot != rt_hitrec::kNoResid && S.slot_key[found->second.slot] == key) {
        found->second.used = frame, found->second.drawn = frame;
        *gen = found->second.gen;
        return found->second.slot;
    }
    const uint32_t slot = take_slot(S, frame);
    if (slot == rt_hitrec::kNoResid) return rt_hitrec::kNoResid;
    Entry fresh;
    fresh.slot = slot, fresh.gen = S.slot_gen[slot], fresh.used = frame, fresh.drawn = frame;
    std::memcpy(&S.table[slot], words, sizeof(rt_hitrec::Resid));
    S.slot_key[slot] = key;
    S.dirty_lo = std::min(S.dirty_lo, slot), S.dirty_hi = std::max(S.dirty_hi, slot + 1);
    *gen = fresh.gen;
    S.cache[key] = std::move(fresh);   // (an entry of the cache like a fold's: reclaimed as one, when nothing asks for 2 frames and the table is full)
    return slot;
}

TableState table_state(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    TableState t;
    t.capacity = kTableEntries, t.entries = kTableEntries - static_cast<uint32_t>(S.free_slots.size()), t.refused = S.table_full_total;
    // (an entry nothing used for 2 frames is given to another residual when the table is full: that is not held. Held: used within 2 frames; by kept records alone: and not asked for by a lit draw)
    for (const auto& kv : S.cache)
        if (kv.second.slot != rt_hitrec::kNoResid && kv.second.used + 2 >= frame) {
            t.held++;
            if (kv.second.drawn + 2 < frame) t.held_by_records++;
        }
    return t;
}

bool use_raw(uint32_t index, uint32_t gen, uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (index >= kTableEntries || S.slot_gen[index] != gen) return false;
    const auto it = S.cache.find(S.slot_key[index]);
    if (it == S.cache.end() || it->second.slot != index) return false;
    it->second.used = frame;
    return true;
}

void note_approx(uint32_t kinds) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.w.approx_kinds[kinds]++;
}

void note_record(uint32_t state, uint32_t why, bool unlit) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.w.records[std::min(state, 4u)]++;
    if (unlit && state == rt_hitrec::kRExact) S.w.unlit_exact++;
    if (unlit && state == rt_hitrec::kRApprox) S.w.unlit_approx++;
    if (state == rt_hitrec::kRFallback || state == rt_hitrec::kRRefused) S.w.why[why]++;
}

void log_stats() {
    State& S = st();
    std::lock_guard lk(S.mu);
    Window& w = S.w;
    const double frames = static_cast<double>(std::max<int64_t>(1, w.frames)), draws = static_cast<double>(std::max<uint64_t>(1, w.draws));
    logf("vk: rt recipe: in the last %lld frames %llu lit draws (%.0f a frame): cache hits %llu, folds %llu (%llu of them a table word that changed), table full %llu, %llu waited for their "
         "program's analysis; records: %llu none, %llu exact, %llu approximate, %llu fell back, %llu refused",
         static_cast<long long>(w.frames), static_cast<unsigned long long>(w.draws), static_cast<double>(w.draws) / frames, static_cast<unsigned long long>(w.hits),
         static_cast<unsigned long long>(w.folds), static_cast<unsigned long long>(w.refolds), static_cast<unsigned long long>(w.table_full), static_cast<unsigned long long>(w.pending),
         static_cast<unsigned long long>(w.records[0]), static_cast<unsigned long long>(w.records[1]), static_cast<unsigned long long>(w.records[2]),
         static_cast<unsigned long long>(w.records[3]), static_cast<unsigned long long>(w.records[4]));
    logf("vk: rt recipe: CPU in those frames: recipes of lit draws %.1f us a frame (%.2f us a draw, %.1f words read a draw), folds %.1f us a frame (%.1f us a fold), analyses %llu "
         "(%.2f ms in all); programs so far: %llu analysed, %llu understood, %llu refused",
         static_cast<double>(w.use_ns) / 1000.0 / frames, static_cast<double>(w.use_ns) / 1000.0 / draws, static_cast<double>(w.words_read) / draws,
         static_cast<double>(w.fold_ns) / 1000.0 / frames, static_cast<double>(w.fold_ns) / 1000.0 / static_cast<double>(std::max<uint64_t>(1, w.folds)),
         static_cast<unsigned long long>(w.analysed), static_cast<double>(w.analysis_ns) / 1e6, static_cast<unsigned long long>(S.total_programs),
         static_cast<unsigned long long>(S.total_ready), static_cast<unsigned long long>(S.total_refused));
    if (w.unlit_exact || w.unlit_approx)
        logf("vk: rt recipe: of those records, programs with no lighting loop (their output colour is the residual): %llu exact, %llu approximate", static_cast<unsigned long long>(w.unlit_exact),
             static_cast<unsigned long long>(w.unlit_approx));
    std::string why;
    char b[160];
    for (const auto& k : w.approx_kinds) {
        std::string kinds;
        for (uint32_t bit = 1; bit < 256; bit <<= 1)
            if (k.first & bit) kinds += std::string(kinds.empty() ? "" : " + ") + rt_recipe::pixel_kind_name(bit);
        snprintf(b, sizeof b, "%s%llu", why.empty() ? "" : ", ", static_cast<unsigned long long>(k.second));
        why += std::string(b) + " " + (kinds.empty() ? "a neutral cancellation" : kinds);
    }
    if (!why.empty()) logf("vk: rt recipe: approximate records, by what was replaced by its neutral value: %s", why.c_str());
    why.clear();
    for (const auto& r : w.why) {
        snprintf(b, sizeof b, "%s%s: %llu", why.empty() ? "" : ", ", rt_recipe::why_text(r.first), static_cast<unsigned long long>(r.second));
        why += b;
    }
    if (!why.empty()) logf("vk: rt recipe: records that kept today's picture, by reason: %s", why.c_str());
    why.clear();
    for (const auto& r : w.fold_why) {
        snprintf(b, sizeof b, "%s%s: %llu", why.empty() ? "" : ", ", rt_recipe::why_text(r.first), static_cast<unsigned long long>(r.second));
        why += b;
    }
    if (!why.empty()) logf("vk: rt recipe: folds that made no residual, by reason: %s", why.c_str());
    if (w.discard_draws)
        logf("vk: rt recipe: of %llu draws of programs with a discard: the recipe's compare is the cut bake's texture and channel in %llu, another channel of that texture in %llu, another "
             "texture in %llu, not found in %llu",
             static_cast<unsigned long long>(w.discard_draws), static_cast<unsigned long long>(w.alpha_same), static_cast<unsigned long long>(w.alpha_channel),
             static_cast<unsigned long long>(w.alpha_other), static_cast<unsigned long long>(w.alpha_none));
    S.w = Window();
}

}   // namespace mkwvk::rt::recipe
