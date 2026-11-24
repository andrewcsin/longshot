// (longshot) The mods' screen effects taken from the game side's post-process passes (game/game.h game_post_passes): each
// GAME_PASS_SHADER pass, in the list's order, as the renderer's MkwVkEffect (mod_gfx.h) with its SPIR-V. The game side's
// other passes (the CRT filter, colour vision) are the Insert menu's (gpu/vk/menu/game_rows.cpp), not these. No Vulkan:
// gpu/vk/vk_effects.cpp takes the list once a present when its generation moved, and tests/test_gfx_effects.py runs it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../../game/game.h"
#include "mod_gfx.h"

namespace fx_list {

/// The effects' point of a pass's (GamePassPoint), or -1 for one the effects do not know
inline int point_of(uint32_t game_point) {
    switch (game_point) {
    case GAME_PASS_BEFORE_UPSCALE: return MKWVK_FX_BEFORE_UPSCALE;
    case GAME_PASS_AFTER_UPSCALE: return MKWVK_FX_AFTER_UPSCALE;
    case GAME_PASS_OUTPUT: return MKWVK_FX_BEFORE_HUD;
    default: return -1;
    }
}

/// One effect of the list: its copy, its SPIR-V (copied: the game side's list goes two generations later), and why it
/// cannot be one (empty: it can; the renderer reports it stopped with that reason)
struct Taken {
    MkwVkEffect e{};
    std::vector<uint32_t> words;
    const char* why = nullptr;
};

/// The shader passes of `l` (null: none), at most MKWVK_FX_MAX, in its order. `words_cap`: the most words a shader may
/// have (fx_spirv.h FX_SPIRV_MAX_WORDS); one past it keeps no words and says why
inline std::vector<Taken> take(const GamePassList* l, size_t words_cap) {
    std::vector<Taken> out;
    for (uint32_t i = 0; l && l->passes && i < l->count && out.size() < MKWVK_FX_MAX; i++) {
        const GamePass& p = l->passes[i];
        if (p.kind != GAME_PASS_SHADER || !p.id) continue;
        Taken t;
        t.e.id = p.id;
        t.e.revision = p.revision;
        const int point = point_of(p.point);
        t.e.point = point < 0 ? MKWVK_FX_AFTER_UPSCALE : point;
        t.e.on = p.enabled != 0;
        if (p.owner) {
            std::strncpy(t.e.mod, p.owner, MKWVK_FX_MOD - 1);
            t.e.mod[MKWVK_FX_MOD - 1] = 0;
        }
        if (point < 0) t.why = "it asks for a point the renderer does not know";
        else if (!p.spirv || !p.spirv_words) t.why = "it has no SPIR-V";
        else if (p.spirv_words > words_cap) t.why = "its SPIR-V is larger than a shader may be";
        else if (p.block_len > MKWVK_FX_PARAM_BYTES || (p.block_len && !p.block)) t.why = "its params block is larger than 128 bytes";
        if (!t.why) {
            t.words.assign(p.spirv, p.spirv + p.spirv_words);
            t.e.push_bytes = p.block_len;
            if (p.block_len) std::memcpy(t.e.params, p.block, p.block_len);
        }
        out.push_back(std::move(t));
    }
    return out;
}

/// Whether the list holds any shader pass (the effects' work is only for a list that does: the CRT filter's alone is not)
inline bool any_shader(const GamePassList* l) {
    for (uint32_t i = 0; l && l->passes && i < l->count; i++)
        if (l->passes[i].kind == GAME_PASS_SHADER) return true;
    return false;
}

} // namespace fx_list
