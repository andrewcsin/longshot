// What the game's cut-out programs discard beyond their texture's alpha: see vk_rt_fadeout.h, rt_fade_spirv.h and rt_fade_rule.h.
#include "vk_rt_fadeout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "rt_fade_rule.h"
#include "rt_fade_spirv.h"
#include "vk_progcache.h"
#include "vk_rt_alphax.h"
#include "vk_rt_recipe.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::fadeout {
namespace {

namespace fs = rt_fade_spirv;

constexpr size_t kProgramsMax = 4096, kInstancesMax = 16384, kTop = 4;

struct Prog {
    fs::Decoded d;
    std::string words;   // (d.text(), kept: what the instance's line prints)
    bool read = false;   // (the stage's SPIR-V was found; false: not in the cache file and not seen translated)
};

struct Tally {
    uint32_t draws = 0, hidden = 0;
    double sum = 0;
};

struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, std::unique_ptr<Prog>> programs;
    std::unordered_map<uint64_t, bool> was_hidden;   // (an instance's last verdict, by geometry and place: the hysteresis)
    // (this interval's)
    uint64_t frames = 0, seen_programs = 0, undecoded_draws = 0, no_box = 0, plain_draws = 0;
    uint64_t by_class[3] = {0, 0, 0}, left_out = 0;
    std::map<uint64_t, Tally> tally;
};
State& st() {
    static State s;
    return s;
}

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

Prog* record_of(State& S, uint64_t id, const Program& p, const std::vector<uint32_t>* fresh) {
    const auto known = S.programs.find(id);
    if (known != S.programs.end() && (known->second->read || !fresh)) return known->second.get();
    if (S.programs.size() >= kProgramsMax) return nullptr;
    auto rec = std::make_unique<Prog>();
    std::vector<uint32_t> words;
    const Stage* frag = nullptr;
    for (const Stage& stage : p.stages)
        if (stage.nvn_stage == 1) frag = &stage;
    if (fresh) words = *fresh, rec->read = true;
    else if (frag && recipe::stage_from_cache(p, *frag, words)) rec->read = true;
    if (rec->read) rec->d = fs::decode(words.data(), words.size()), rec->words = rec->d.text();
    Prog* r = rec.get();
    S.programs[id] = std::move(rec);
    return r;
}

bool material_block(const Stage& st) { return (st.info.constant_buffer_mask & (1u << 5)) != 0 && st.info.constant_buffer_used_sizes[5] >= 0x1b4; }

}  // namespace

void program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv) {
    if (p.compute || p.mesh || p.fallback || spirv.size() != p.stages.size()) return;
    for (size_t k = 0; k < p.stages.size(); k++) {
        const Stage& stage = p.stages[k];
        if (stage.nvn_stage != 1 || !material_block(stage) || stage.info.texture_descriptors.empty()) continue;
        State& S = st();
        std::lock_guard lk(S.mu);
        record_of(S, mix(p.key, p.variant), p, &spirv[k]);
    }
}

Facts note(const NvnState& s, const Program& p, uint64_t key, const rt::big::Geom& g, const float m[12]) {
    Facts f;
    const bool apply = alphax::fadeout_rule();
    if (!apply && !big::wanted()) return f;
    const Stage* frag = nullptr;
    for (const Stage& stage : p.stages)
        if (stage.nvn_stage == 1) frag = &stage;
    if (!frag || p.mesh || p.compute || !material_block(*frag)) return f;
    State& S = st();
    const uint64_t id = mix(p.key, p.variant);
    const Prog* r;
    {
        std::lock_guard lk(S.mu);
        r = record_of(S, id, p, nullptr);
        if (!r) return f;
        if (!r->d.ok) {
            if (r->read && r->d.alpha_ref) S.undecoded_draws++;
            return f;
        }
        if (!r->d.extra()) {
            S.plain_draws++;
            return f;
        }
    }
    float lo[3], hi[3];
    if (!big::world_box(key, g, m, lo, hi)) {
        std::lock_guard lk(S.mu);
        S.no_box++;
        return f;
    }
    // (the draw's words, each read once: the program reads the same few over and over)
    std::unordered_map<uint64_t, uint32_t> memo;
    const fs::Env env{[&](uint32_t block, uint32_t word) {
        const uint64_t at = (static_cast<uint64_t>(block) << 32) | word;
        const auto hit = memo.find(at);
        if (hit != memo.end()) return hit->second;
        const uint32_t v = block < 32 && (frag->info.constant_buffer_mask & (1u << block)) && word < (1u << 16) ? stage_cbuf_word(s, *frag, block, word * 4) : 0u;
        return memo[at] = v;
    }};
    float eye[3];
    for (uint32_t k = 0; k < 3; k++) {
        const uint32_t w = env.uniform(4, 16 + k);
        std::memcpy(&eye[k], &w, 4);
    }
    // (the model's nearest and farthest points to the camera, relative to it)
    float near_rel[3], far_rel[3];
    for (int k = 0; k < 3; k++) {
        const float at = std::clamp(eye[k], lo[k], hi[k]);
        near_rel[k] = at - eye[k];
        far_rel[k] = (std::fabs(lo[k] - eye[k]) > std::fabs(hi[k] - eye[k]) ? lo[k] : hi[k]) - eye[k];
    }
    f.at_nearest = fs::share_at(r->d, env, near_rel), f.at_farthest = fs::share_at(r->d, env, far_rel);
    f.share = rt_fade::share_of(f.at_nearest, f.at_farthest);
    f.words = r->words.c_str();
    std::lock_guard lk(S.mu);
    uint64_t ik = key;
    for (const int k : {3, 7, 11}) ik = mix(ik, static_cast<uint64_t>(std::llround(static_cast<double>(m[k]) * 16.0)));
    if (S.was_hidden.size() >= kInstancesMax) S.was_hidden.clear();
    bool& was = S.was_hidden[ik];
    if (apply) was = f.hidden = rt_fade::hidden(was, f.share);
    S.by_class[rt_fade::share_class(f.share)]++;
    S.left_out += f.hidden ? 1u : 0u;
    Tally& t = S.tally[id];
    t.draws++, t.sum += static_cast<double>(f.share), t.hidden += f.hidden ? 1u : 0u;
    return f;
}

void tick() {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (++S.frames % 600 != 0) return;
    if (S.tally.empty() && !S.undecoded_draws && !S.no_box && !S.plain_draws) return;
    size_t decoded = 0, with_extra = 0;
    for (const auto& kv : S.programs) {
        decoded += kv.second->d.ok ? 1u : 0u;
        with_extra += kv.second->d.ok && kv.second->d.extra() ? 1u : 0u;
    }
    char line[1400];
    int n = snprintf(line, sizeof line,
                     "vk: rt fade-out: %s; the last 600 frames: %zu programs with a fade term drawn (%zu of %zu read programs have one), instances by share: %llu all drawn, %llu between, %llu nothing drawn, %llu left out of every ray; "
                     "%llu draws of programs not read, %llu plain alpha tests, %llu with no box",
                     alphax::fadeout_rule() ? "ON" : "off (probe only)", S.tally.size(), with_extra, decoded, static_cast<unsigned long long>(S.by_class[0]), static_cast<unsigned long long>(S.by_class[1]),
                     static_cast<unsigned long long>(S.by_class[2]), static_cast<unsigned long long>(S.left_out), static_cast<unsigned long long>(S.undecoded_draws), static_cast<unsigned long long>(S.plain_draws),
                     static_cast<unsigned long long>(S.no_box));
    std::vector<std::pair<uint64_t, Tally>> top(S.tally.begin(), S.tally.end());
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.draws != b.second.draws ? a.second.draws > b.second.draws : a.first < b.first; });
    for (size_t i = 0; i < top.size() && i < kTop; i++)
        n += snprintf(line + n, sizeof line - n, "%s program %016llx (%u draws, mean share %.2f, %u left out)", i ? "," : "; top:", static_cast<unsigned long long>(top[i].first), top[i].second.draws,
                      top[i].second.sum / std::max(1u, top[i].second.draws), top[i].second.hidden);
    logf("%s", line);
    S.tally.clear(), S.by_class[0] = S.by_class[1] = S.by_class[2] = S.left_out = S.undecoded_draws = S.no_box = S.plain_draws = 0;
}

}  // namespace mkwvk::rt::fadeout
