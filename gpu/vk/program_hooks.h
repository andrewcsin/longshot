// (longshot) The mods' program hooks (game/game.h's GameProgramHookList, MkwVkHost version 72; gfx.programs on the game
// side), taken into the renderer's own copy and matched against the draws. Game-free and Vulkan-free: the renderer knows
// a program only by its key, and nothing of what it draws; the mod that names a key does (a system mod's feature: the
// grass's reach, the shadows' bias, a tone map's replacement). gpu/vk/vk_program_hooks.cpp keeps the current table
// (refreshed once a present when the list's generation moved) and reports the watched programs; vk_draw.cpp asks it at
// each draw. tests/program_hooks_test.cpp runs the matching and the patch. The rules:
// docs/dev/reference/architecture.md#program-hooks
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "../../game/game.h"

namespace program_hooks {

/// A draw's targets, as a PIPELINE hook by shape matches them
struct Targets {
    uint32_t colors = 0;
    bool depth = false;
    uint32_t width = 0, height = 0;
};

/// Whether targets t are of shape s (each field GAME_HOOK_ANY or what it must be)
inline bool shape_matches(const GameTargetShape& s, const Targets& t) {
    if (s.colors != GAME_HOOK_ANY && s.colors != t.colors) return false;
    if (s.depth != GAME_HOOK_ANY && (s.depth != 0) != t.depth) return false;
    if (s.square != GAME_HOOK_ANY && (s.square != 0) != (t.width == t.height)) return false;
    if (s.min_side && t.width < s.min_side) return false;
    if (s.max_side && t.width > s.max_side) return false;
    return true;
}

/// A draw's depth bias: Vulkan's constant, clamp and slope factors (vk_draw.cpp DynState's order) and whether it is on
struct Bias {
    float constant = 0, clamp = 0, slope = 0;
    bool on = false;
};

struct Pipeline {
    bool by_shape = false;
    uint64_t program = 0;
    GameTargetShape shape{};
    float constant = 0, slope = 0, clamp = 0;
    bool replace = false;
};

struct Constant {
    uint64_t program = 0;
    uint32_t buffer = 0, word = 0;
    float factor = 1;
    int32_t power = 1;
};

struct Fragment {
    uint64_t id = 0, program = 0;
    std::vector<uint32_t> words;
};

/// The largest fragment shader a hook may bring, in words (as a screen effect's: fx_list.h's cap)
constexpr uint32_t kFragmentWords = 1u << 20;
/// A constant hook's factor, at most this far from 1 either way (a finite reach the GPU's floats keep)
constexpr float kFactorMax = 1024.0f;

/// The hooks of one generation of the game side's list, copied (nothing points into the list). Read-only once made:
/// the draw threads share it
struct Table {
    uint64_t generation = 0;
    std::vector<uint64_t> watched;   // (sorted, no repeats)
    std::vector<Pipeline> pipelines;
    std::vector<Constant> constants;   // (sorted by program, then buffer, then word)
    std::vector<Fragment> fragments;
    std::vector<const char*> refused;   // (a reason for each hook left out, for the log)

    bool empty() const { return watched.empty() && pipelines.empty() && constants.empty() && fragments.empty(); }

    bool is_watched(uint64_t key) const { return std::binary_search(watched.begin(), watched.end(), key); }

    /// The draw's depth bias with the hooks that match it: those by program first, then those by shape, in the list's
    /// order. True when any matched
    bool bias(uint64_t key, const Targets& t, Bias& b) const {
        bool any = false;
        for (const Pipeline& p : pipelines) {
            if (p.by_shape ? !shape_matches(p.shape, t) : p.program != key) continue;
            const bool some = p.constant != 0 || p.slope != 0;
            if (p.replace) b = {p.constant, p.clamp, p.slope, some};   // (a bias of 0 in its place: none)
            else b.constant += p.constant, b.slope += p.slope, b.clamp += p.clamp, b.on = b.on || some;
            any = true;
        }
        return any;
    }

    bool has_constants(uint64_t key) const {
        const auto it = std::lower_bound(constants.begin(), constants.end(), key,
                                         [](const Constant& c, uint64_t k) { return c.program < k; });
        return it != constants.end() && it->program == key;
    }

    /// Program key's uniform buffer `buffer` as uploaded, size bytes at data: each hook's word times its factor^power
    /// where it is positive (and finite). changed(word, was, now) for each word changed. The words changed
    template <class Changed>
    int patch(uint64_t key, uint32_t buffer, void* data, size_t size, Changed changed) const {
        int n = 0;
        auto it = std::lower_bound(constants.begin(), constants.end(), key,
                                   [](const Constant& c, uint64_t k) { return c.program < k; });
        for (; it != constants.end() && it->program == key; ++it) {
            if (it->buffer != buffer) continue;
            const size_t at = size_t(it->word) * 4;
            if (at + 4 > size) continue;
            auto* bytes = static_cast<unsigned char*>(data);
            float was;
            std::memcpy(&was, bytes + at, 4);
            if (!(was > 0.0f) || !std::isfinite(was)) continue;
            const float now = it->power >= 0 ? was * it->factor : was / it->factor;
            if (!std::isfinite(now)) continue;
            std::memcpy(bytes + at, &now, 4);
            changed(it->word, was, now);
            n++;
        }
        return n;
    }

    /// The fragment shader to run in place of program key's, or null
    const Fragment* fragment(uint64_t key) const {
        for (const Fragment& f : fragments)
            if (f.program == key) return &f;
        return nullptr;
    }
};

/// Why hook h is left out (null: it is taken)
inline const char* refuse(const GameProgramHook& h) {
    switch (h.kind) {
    case GAME_HOOK_WATCH:
        return h.program ? nullptr : "it names no program";
    case GAME_HOOK_PIPELINE:
        if (!h.by_shape && !h.program) return "it names no program";
        if (!std::isfinite(h.bias_constant) || !std::isfinite(h.bias_slope) || !std::isfinite(h.bias_clamp))
            return "its depth bias is not a number";
        return nullptr;
    case GAME_HOOK_FRAGMENT:
        if (!h.program) return "it names no program";
        if (!h.spirv || h.spirv_words < 5) return "it has no SPIR-V";
        if (h.spirv_words > kFragmentWords) return "its SPIR-V is larger than a shader may be";
        if (h.spirv[0] != 0x07230203u) return "its SPIR-V has no SPIR-V header";
        return nullptr;
    case GAME_HOOK_CONSTANT:
        if (!h.program) return "it names no program";
        if (h.buffer < 3 || h.buffer >= 3 + 16) return "its buffer is not one of the program's uniform buffers (3 to 18)";
        if (h.word >= 65536 / 4) return "its word is past a uniform buffer's 64 KiB";
        if (!(h.factor >= 1.0f / kFactorMax && h.factor <= kFactorMax)) return "its factor is out of range";
        if (h.power != 1 && h.power != -1) return "its power is neither 1 nor -1";
        return nullptr;
    default:
        return "it is of a kind the renderer does not know";
    }
}

/// The table of list l (null: none)
inline std::shared_ptr<const Table> take(const GameProgramHookList* l) {
    auto t = std::make_shared<Table>();
    if (!l) return t;
    t->generation = l->generation;
    for (uint32_t i = 0; l->hooks && i < l->count; i++) {
        const GameProgramHook& h = l->hooks[i];
        if (const char* why = refuse(h)) {
            t->refused.push_back(why);
            continue;
        }
        switch (h.kind) {
        case GAME_HOOK_WATCH: t->watched.push_back(h.program); break;
        case GAME_HOOK_PIPELINE:
            t->pipelines.push_back({h.by_shape != 0, h.by_shape ? 0 : h.program, h.shape, h.bias_constant, h.bias_slope,
                                    h.bias_clamp, h.bias_replace != 0});
            break;
        case GAME_HOOK_FRAGMENT: {
            if (t->fragment(h.program)) {   // (one replacement a program: the first in the list's order)
                t->refused.push_back("another hook replaces the same program's fragment shader");
                break;
            }
            Fragment f;
            f.id = h.id, f.program = h.program;
            f.words.assign(h.spirv, h.spirv + h.spirv_words);
            t->fragments.push_back(std::move(f));
            break;
        }
        case GAME_HOOK_CONSTANT: t->constants.push_back({h.program, h.buffer, h.word, h.factor, h.power}); break;
        default: break;
        }
    }
    std::sort(t->watched.begin(), t->watched.end());
    t->watched.erase(std::unique(t->watched.begin(), t->watched.end()), t->watched.end());
    // (stable: two hooks on one word both apply, in the list's order)
    std::stable_sort(t->constants.begin(), t->constants.end(), [](const Constant& a, const Constant& b) {
        return a.program != b.program ? a.program < b.program : a.buffer != b.buffer ? a.buffer < b.buffer : a.word < b.word;
    });
    return t;
}

/// The watched programs' last draws: marked from any draw thread, read once a present. Made for one table's watched
/// list, which it keeps in the same order
class Seen {
public:
    explicit Seen(std::vector<uint64_t> keys) : keys_(std::move(keys)), at_(new std::atomic<int64_t>[keys_.size()]) {
        for (size_t i = 0; i < keys_.size(); i++) at_[i].store(-1, std::memory_order_relaxed);
    }
    const std::vector<uint64_t>& keys() const { return keys_; }
    /// Program key drawn at present `present` (no-op for one not watched)
    void mark(uint64_t key, int64_t present) {
        const auto it = std::lower_bound(keys_.begin(), keys_.end(), key);
        if (it == keys_.end() || *it != key) return;
        at_[size_t(it - keys_.begin())].store(present, std::memory_order_relaxed);
    }
    /// The presents since each was drawn at present `now` (-1: never), into ago (keys().size() of them)
    void ago(int64_t now, int64_t* out) const {
        for (size_t i = 0; i < keys_.size(); i++) {
            const int64_t a = at_[i].load(std::memory_order_relaxed);
            out[i] = a < 0 ? -1 : std::max<int64_t>(0, now - a);
        }
    }
    /// A new list's: the keys both watch keep their last draw
    void carry(const Seen& from) {
        for (size_t i = 0; i < keys_.size(); i++) {
            const auto it = std::lower_bound(from.keys_.begin(), from.keys_.end(), keys_[i]);
            if (it != from.keys_.end() && *it == keys_[i])
                at_[i].store(from.at_[size_t(it - from.keys_.begin())].load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
        }
    }

private:
    std::vector<uint64_t> keys_;
    std::unique_ptr<std::atomic<int64_t>[]> at_;
};

} // namespace program_hooks
