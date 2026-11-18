// The kept class and the preload set's words (docs/ray-tracing.md, "A kept real model"): in the path-traced mode a remembered model, and a static shadow map caster whose geometry the camera has drawn,
// carry their own camera class (kOpaque 0x01 or kCutout 0x02) instead of the caster's 0x80, so that a ray with mask 0x17 (the mode's suncards=visible) takes every real model, drawn now or kept, and
// leaves the shadow-only instances (stand-ins, the cascades' cards) out. `keptclass=0|1` is the live word (the path mode's control file, RX_VK_RT_PT_CTL; RX_VK_RT_KEPTCLASS at the start), `keepall=1|0`
// marks every model now remembered as the preload set (its own cap, no age, the first let go under memory pressure) or puts it back among the ordinary ones. Nothing of Vulkan here
// (tests/test_rt_kept.cpp builds it).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace mkwvk::rt::kept {

constexpr uint8_t kOpaque = 0x01, kCutout = 0x02, kBlocker = 0x40, kCaster = 0x80;

struct Live {
    bool keptclass = false;   // (keptclass=1)
    int keepall = -1;         // (the last keepall word: 1 mark, 0 unmark, -1 none yet; a word is an action, read when it changes)
    int keptswap = -1;        // (keptswap=0|1|2: 2 also takes a coarser replacer, 1 only one with at least half the copy's triangles; a remembered copy a level of detail has replaced is let go, rt_kept_swap.h; -1 not said: the environment's, default OFF; keptgone=0 turns it off too)
    int keptgone = -1;        // (keptgone=0|1: a remembered copy the game has replaced is let go, rt_kept_gone.h; -1 not said: the environment's, default OFF)
    int clothscan = -1;       // (clothscan=0|1: only the programs a frame word feeds are the swaying cloth, vk_rt_cloth.h scan_tight; -1 not said: the environment's, default off)
    int warpfree = -1;        // (warpfree=0|1: after the camera's jump the bottom levels nothing refers to are freed at once, vk_rt_scene_inst.inc; -1 not said: the environment's RX_VK_RT_WARP_FREE, default on)
    int clothkeep = -1;       // (clothkeep=0|1: a swaying draw's last captured shape stays a caster while the draw is not issued, vk_rt_scene.cpp; -1 not said: RX_VK_RT_CLOTH_KEEP, default on)
    int jumpclear = -1;       // (jumpclear=0|1: a camera jump of 30 m with no loading screen lets the remembered models go, as #727's did; -1 not said: RX_VK_RT_JUMP_CLEAR, default OFF: they stay)
    int idlekeep = -1;        // (idlekeep=<frames>: a bottom level nothing refers to is freed only when unused for that long; -1 not said: RX_VK_RT_IDLE_KEEP, default 600)
    int vramline = -1;        // (vramline=<pct>: the driver's count, in percent of what it allows, above which the textures give up the excess in the path-traced mode, 50 to 99; -1 not said: RX_VK_RT_VRAM_LINE, default 86; 0 leaves the replay's own line)
    int glassintake = -1;     // (glassintake=0|1: a lit draw of a window program that writes no depth is taken as an ordinary camera instance, vk_rt_scene.cpp; -1 not said: RX_VK_RT_GLASS_INTAKE, default on)
    int preupgrade = -1;      // (preupgrade=0|1: a lit draw with a cut-out gives its cut-out to the instances of its geometry the pre-pass made as solid; -1 not said: RX_VK_RT_PRE_UPGRADE, default on)
    int budgetkeep = -1;      // (budgetkeep=0|1: over the bottom levels' budget only the bottom levels nothing refers to are freed, up to a quarter more than the budget; -1 not said: RX_VK_RT_BUDGET_KEEP, default on)
    int hulls = -1;           // (hulls=0|1: a plain pre-pass draw (constant output, no texture, no discard) of a geometry no lit draw ever drew, sharing its object block with a lit cut-out draw, is a hull of a cut-out object and is not a ray's surface; -1 not said: RX_VK_RT_HULLS, default on)
    int cascut = -1;          // (cascut=0|1: a sun cascade's mesh draw whose program cuts out and whose cut could not be baked is a blocker (the sun's rays near the camera do not take it), not a solid caster; -1 not said: RX_VK_RT_CASCADE_CUT, default on)
    int clothkey = -1;        // (clothkey=0|1: a swaying draw's entry is keyed by its program, place and pass (0), or also by its index stream's shape (1, the default since full7); -1 not said: RX_VK_RT_CLOTH_KEY)
    int roomrule = -1;        // (roomrule=0|1: the textures' squeeze waits for room in VMA's blocks only where the IMAGE pools hold it, not our buffers' free space; -1 not said: RX_VK_RT_ROOM_RULE, default OFF)
    int blascompact = -1;     // (blascompact=0|1: the kept models' bottom levels are built with ALLOW_COMPACTION, their compacted size asked for and copied smaller, rt_blas_compact.h; -1 not said: RX_VK_RT_BLAS_COMPACT, default OFF)
    int cloth = -1;           // (cloth=0|1: the swaying cloth's capture, vk_rt_cloth.h; -1 not said: the environment's, default on)
};

/// Whether two states of the words are the same (the line that confirms a changed word)
inline bool same(const Live& a, const Live& b) {
    return a.keptclass == b.keptclass && a.keepall == b.keepall && a.keptswap == b.keptswap && a.keptgone == b.keptgone && a.clothscan == b.clothscan && a.warpfree == b.warpfree && a.clothkeep == b.clothkeep &&
           a.jumpclear == b.jumpclear && a.idlekeep == b.idlekeep && a.cloth == b.cloth && a.vramline == b.vramline && a.glassintake == b.glassintake && a.preupgrade == b.preupgrade && a.budgetkeep == b.budgetkeep && a.hulls == b.hulls && a.cascut == b.cascut && a.clothkey == b.clothkey && a.roomrule == b.roomrule && a.blascompact == b.blascompact;
}

/// The words of a control file's text (any words but these are not ours and are left alone); true when one of ours changed the state. `keepall_now` is set to the word's value when it was written
inline bool apply_text(const std::string& text, Live& l, int* keepall_now = nullptr) {
    bool changed = false;
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t' || text[at] == ';' || text[at] == ',')) at++;
        size_t end = at;
        while (end < text.size() && text[end] != ' ' && text[end] != '\n' && text[end] != '\r' && text[end] != '\t' && text[end] != ';') end++;
        const std::string w = text.substr(at, end - at);
        at = end;
        if (w.rfind("keptclass=", 0) == 0) {
            const bool on = std::atoi(w.c_str() + 10) != 0;
            if (on != l.keptclass) l.keptclass = on, changed = true;
        } else if (w.rfind("keptswap=", 0) == 0) {
            const int n = std::atoi(w.c_str() + 9), v = n <= 0 ? 0 : n == 1 ? 1 : 2;   // (1: a copy is replaced by what is not coarser than half of it; 2: by any level of detail, the probe's rule)
            if (v != l.keptswap) l.keptswap = v, changed = true;
        } else if (w.rfind("keptgone=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 9) != 0 ? 1 : 0;
            if (v != l.keptgone) l.keptgone = v, changed = true;
        } else if (w.rfind("clothscan=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 10) != 0 ? 1 : 0;
            if (v != l.clothscan) l.clothscan = v, changed = true;
        } else if (w.rfind("warpfree=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 9) != 0 ? 1 : 0;
            if (v != l.warpfree) l.warpfree = v, changed = true;
        } else if (w.rfind("clothkeep=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 10) != 0 ? 1 : 0;
            if (v != l.clothkeep) l.clothkeep = v, changed = true;
        } else if (w.rfind("jumpclear=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 10) != 0 ? 1 : 0;
            if (v != l.jumpclear) l.jumpclear = v, changed = true;
        } else if (w.rfind("idlekeep=", 0) == 0) {
            const int v = std::max(0, std::atoi(w.c_str() + 9));
            if (v != l.idlekeep) l.idlekeep = v, changed = true;
        } else if (w.rfind("vramline=", 0) == 0) {
            const int n = std::atoi(w.c_str() + 9), v = n <= 0 ? 0 : std::clamp(n, 50, 99);
            if (v != l.vramline) l.vramline = v, changed = true;
        } else if (w.rfind("glassintake=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 12) != 0 ? 1 : 0;
            if (v != l.glassintake) l.glassintake = v, changed = true;
        } else if (w.rfind("preupgrade=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 11) != 0 ? 1 : 0;
            if (v != l.preupgrade) l.preupgrade = v, changed = true;
        } else if (w.rfind("budgetkeep=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 11) != 0 ? 1 : 0;
            if (v != l.budgetkeep) l.budgetkeep = v, changed = true;
        } else if (w.rfind("hulls=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 6) != 0 ? 1 : 0;
            if (v != l.hulls) l.hulls = v, changed = true;
        } else if (w.rfind("cascut=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 7) != 0 ? 1 : 0;
            if (v != l.cascut) l.cascut = v, changed = true;
        } else if (w.rfind("clothkey=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 9) != 0 ? 1 : 0;
            if (v != l.clothkey) l.clothkey = v, changed = true;
        } else if (w.rfind("roomrule=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 9) != 0 ? 1 : 0;
            if (v != l.roomrule) l.roomrule = v, changed = true;
        } else if (w.rfind("blascompact=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 12) != 0 ? 1 : 0;
            if (v != l.blascompact) l.blascompact = v, changed = true;
        } else if (w.rfind("cloth=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 6) != 0 ? 1 : 0;
            if (v != l.cloth) l.cloth = v, changed = true;
        } else if (w.rfind("keepall=", 0) == 0) {
            const int v = std::atoi(w.c_str() + 8) != 0 ? 1 : 0;
            if (v != l.keepall) {
                l.keepall = v, changed = true;
                if (keepall_now) *keepall_now = v;
            }
        }
    }
    return changed;
}

/// The mask of an instance the scene made of a shadow pass's draw of geometry the camera has drawn (`shown`), where it would be a caster (0x80): a remembered model or a static shadow map caster (`kept_source`)
/// takes the class of its own note (kOpaque, or kCutout) when the kept class is on and the path-traced mode runs; else the caster's
inline uint8_t caster_mask(uint8_t note_mask, bool shown, bool path_mode, bool keptclass, bool kept_source) {
    if (!shown) return kBlocker;
    return path_mode && keptclass && kept_source ? (note_mask == kCutout ? kCutout : kOpaque) : kCaster;
}

/// Which kind of instance for the status: 0 real and drawn now (the camera's class, placed from a draw of this frame), 1 real and kept (a remembered model, a static shadow map caster of the camera's geometry),
/// 2 shadow-only (a stand-in, a cascade's card or solid draw)
enum Real : uint8_t { kDrawnNow = 0, kKept, kShadowOnly, kReals };
inline const char* real_name(uint8_t r) { return r == kDrawnNow ? "real, drawn now" : r == kKept ? "real, kept" : "shadow-only"; }
inline Real real_of(int source, bool shown, bool camera_draw) {
    if (camera_draw) return kDrawnNow;
    const bool remembered = source == 4, static_map = source == 3;   // (rt_caster_census.h Source: kStaticMap 3, kRemembered 4)
    return remembered || (static_map && shown) ? kKept : kShadowOnly;
}

}  // namespace mkwvk::rt::kept
