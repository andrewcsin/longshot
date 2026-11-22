/* The game held still, and its 2D layer hidden, for mods: host/game/pause.h. How the pause manager and the layers were
   found, and what each layout below is: docs/dev/reference/camera.md, "Pause and the HUD".

   The pause manager (GAME_PAUSE_MGR_SLOT), as its request, its release and its readers (f_80428cc0) use it:
     +0x00 the count of pause types, +0x08 their entries (0x20 bytes each, sorted by the type's hash at +0x08), each with
           the rows it stops as a 128-bit mask at +0x0c and its count of requests at +0x1c (the low 31 bits);
     +0x10 the rows' hashes (u32, open addressing from hash % capacity, 0 empty), +0x18 each row's bit (a byte),
     +0x24 the capacity.
   A reader ORs the masks of the entries whose count is not 0 and tests a row's bit: so a bit cleared in DebugPause's mask
   before its request, and set again after its release, keeps that row running through it and nothing else.

   The layers (OneShotSetLayerVisible, f_82959180): the names at [GAME_LAYER_NAMES_SLOT] + 0x38, 32 lists (+0x08 + 8 * i,
   live where bit i of +0x108 is set), each with its count at +0x10, its capacity at +0x00, its hashes (u32, sorted) at
   +0x08 and the layer's index at +0x38; the layer is that index in [GAME_LAYER_LIST_SLOT]'s array (+0x28, the count at
   +0x20), and is shown while bit 0 of its u16 at +0x88 is set. The action takes the layer's lock and sets that bit. */
#include "../hos.h"
#include "flags.h"
#include "game.h"
#include "pause.h"
#include <string.h>

#define PAUSE_TYPES_MAX 4096u   /* (a pause table or a row table larger than this is not one) */
#define LAYER_NAMES_MAX 4096u

static uint64_t peek64(uint64_t a) {
    uint64_t v = 0;
    return game_peek(a, &v, 8) ? v : 0;
}
static uint32_t peek32(uint64_t a) {
    uint32_t v = 0;
    return game_peek(a, &v, 4) ? v : 0;
}

unsigned game_pause_features(void) {
    if (hos_game_is_mkw()) return 0;
    return (game_has(GAME_PAUSE_REQUEST) && game_has(GAME_PAUSE_RELEASE) ? GAME_PAUSE_HOLD | GAME_PAUSE_READ : 0) |
           (game_has(GAME_LAYER_SET_VISIBLE) ? GAME_PAUSE_HUD | GAME_HUD_READ : 0);
}

uint64_t game_pause_entry(uint64_t mgr, uint32_t type) {
    const uint32_t n = peek32(mgr);
    const uint64_t entries = peek64(mgr + 0x08);
    if (!mgr || !entries || n > PAUSE_TYPES_MAX) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t e = entries + 0x20ull * i;
        uint32_t hash;
        if (!game_peek(e + 0x08, &hash, 4)) return 0;
        if (hash == type) return e;
    }
    return 0;
}

int game_pause_row_bit(uint64_t mgr, uint32_t row) {
    const uint64_t keys = peek64(mgr + 0x10), bits = peek64(mgr + 0x18);
    const uint32_t cap = peek32(mgr + 0x24);
    if (!mgr || !keys || !bits || !cap || cap > PAUSE_TYPES_MAX || !row) return -1;
    for (uint32_t k = 0, i = row % cap; k < cap; k++, i = i + 1 < cap ? i + 1 : 0) {
        uint32_t key;
        if (!game_peek(keys + 4ull * i, &key, 4) || !key) return -1;
        if (key == row) {
            uint8_t b;
            return game_peek(bits + i, &b, 1) && b < 128 ? b : -1;
        }
    }
    return -1;
}

/* ---- the pause types held (the paused event: host/modapi/game_events.c) ---- */

static const char *const type_names[GAME_PAUSE_TYPES] = {
    "ClickPause", "DebugPause", "EventBancChangePause", "EventDisableController", "EventDisableController_Camera",
    "EventPlayMovie", "EventSetupOrRestore", "GameOverPause", "GamePause", "LoadingPause", "PostGamePause",
    "PreGamePause", "ResetGimmick", "ResetGimmickFromScript", "SceneBeginning", "SceneTransition",
    "SystemPauseWhileLoading", "UpdateBancResource", "UpdateResourcePause", "WarpPause",
};

const char *game_pause_type_name(int type) { return type >= 0 && type < GAME_PAUSE_TYPES ? type_names[type] : NULL; }

int game_pause_types(uint32_t *held) {
    static uint32_t hashes[GAME_PAUSE_TYPES];   /* (the names' hashes, made at the first read: the game's MurmurHash3) */
    *held = 0;
    if (!(game_pause_features() & GAME_PAUSE_READ)) return 0;
    if (!hashes[0])
        for (int t = GAME_PAUSE_TYPES - 1; t >= 0; t--) hashes[t] = game_flag_hash(type_names[t], strlen(type_names[t]));
    const uint64_t mgr = peek64(GAME_PAUSE_MGR_SLOT);
    const uint32_t n = mgr ? peek32(mgr) : 0;
    const uint64_t entries = mgr ? peek64(mgr + 0x08) : 0;
    if (!mgr || !entries || n > PAUSE_TYPES_MAX) return 0;
    for (uint32_t i = 0; i < n; i++) {
        struct { uint32_t pad[2], hash, mask[4], count; } e;   /* (0x20 bytes: the hash at +0x08, the count at +0x1c) */
        if (!game_peek(entries + 0x20ull * i, &e, sizeof e)) return *held = 0, 0;
        if (!(e.count & 0x7fffffffu)) continue;   /* (the count's low 31 bits, as the release's cas loop keeps them) */
        for (int t = 0; t < GAME_PAUSE_TYPES; t++)
            if (hashes[t] == e.hash) *held |= 1u << t;
    }
    return 1;
}

/* ---- the pause ---- */

static struct {
    int held;
    uint64_t entry;   /* DebugPause's entry, its camera bit cleared while held when cleared */
    uint64_t word;    /* (the mask's word that holds the bit, and the bit) */
    uint32_t bit;
    int cleared;
} hold;

int game_pause_held(void) { return __atomic_load_n(&hold.held, __ATOMIC_RELAXED); }

static void mask_set(uint64_t word, uint32_t bit, int on) {
    uint32_t w;
    if (!game_peek(word, &w, 4) || !hos_guest_range(word, 4)) return;
    w = on ? w | bit : w & ~bit;
    hos_guest_copy(word, &w, 4);
}

int game_pause_hold(int on) {
    if (!on) {
        if (!hold.held) return 1;
        if (!game_call(NULL, GAME_PAUSE_RELEASE, 0, 1, (const uint64_t[]){GAME_PAUSE_DEBUG}, NULL)) return 0;
        /* (the mask put back after the release: the manager sees the same rows go as it saw come) */
        if (hold.cleared) mask_set(hold.word, hold.bit, 1);
        memset(&hold, 0, sizeof hold);
        return 1;
    }
    if (hold.held) return 1;
    if (!(game_pause_features() & GAME_PAUSE_HOLD) || !hos_self()) return 0;
    const uint64_t mgr = peek64(GAME_PAUSE_MGR_SLOT);
    const uint64_t entry = mgr ? game_pause_entry(mgr, GAME_PAUSE_DEBUG) : 0;
    if (!entry) return 0;
    const int row = game_pause_row_bit(mgr, GAME_PAUSE_ROW_CAMERA);
    uint64_t word = 0;
    uint32_t bit = 0, w = 0;
    int cleared = 0;
    if (row >= 0) {
        word = entry + 0x0c + 4ull * (unsigned)(row >> 5), bit = 1u << (row & 31);
        if (game_peek(word, &w, 4) && (w & bit)) mask_set(word, bit, 0), cleared = 1;
    }
    if (!game_call(NULL, GAME_PAUSE_REQUEST, 0, 1, (const uint64_t[]){GAME_PAUSE_DEBUG}, NULL)) {
        if (cleared) mask_set(word, bit, 1);
        return 0;
    }
    hold.entry = entry, hold.word = word, hold.bit = bit, hold.cleared = cleared;
    __atomic_store_n(&hold.held, 1, __ATOMIC_RELAXED);
    return 1;
}

/* ---- the HUD ---- */

uint64_t game_layer_of(uint32_t name) {
    const uint64_t names = peek64(peek64(GAME_LAYER_NAMES_SLOT) + 0x38);
    if (!names) return 0;
    const uint32_t live = peek32(names + 0x108);
    int64_t index = -1;
    for (int i = 0; i < 32 && index < 0; i++) {
        if (!(live >> i & 1u)) continue;
        const uint64_t list = peek64(names + 0x08 + 8ull * (unsigned)i);
        if (!list) continue;
        const uint32_t n = peek32(list + 0x10), cap = peek32(list);
        const uint64_t hashes = peek64(list + 0x08);
        if (n < 1 || n - 1 >= cap || n > LAYER_NAMES_MAX || !hashes) continue;   /* (as the action: 1 to cap names) */
        for (uint32_t k = 0; k < n; k++) {
            uint32_t h;
            if (!game_peek(hashes + 4ull * k, &h, 4)) break;
            if (h == name) {
                index = (int64_t)(int32_t)peek32(list + 0x38);
                break;
            }
        }
    }
    if (index < 0) return 0;
    const uint64_t layers = peek64(GAME_LAYER_LIST_SLOT);
    const uint32_t count = peek32(layers + 0x20);
    const uint64_t array = peek64(layers + 0x28);
    if (!layers || !array || !count) return 0;
    return peek64(array + 8ull * ((uint64_t)index < count ? (uint64_t)index : 0));
}

/* 1 shown, 0 hidden, -1 not read */
static int layer_shown(uint64_t layer) {
    uint16_t v;
    return layer && game_peek(layer + 0x88, &v, 2) ? (int)(v & 1u) : -1;
}

/* The layer Layer2D shown or hidden by the game's own action, called as an event would: its parameters below the
   caller's stack, read through pointers (+0x20 the layer's name hash, +0x28 the visibility's byte; +0x18 its state) */
static int layer_set(int shown) {
    Ctx *const c = hos_self() ? hos_ctx() : NULL;
    if (!c) return 0;
    const uint64_t event = (c->x[31] - 0x80) & ~0xfULL;
    if (!hos_guest_range(event, 0x80)) return 0;
    for (unsigned o = 0; o < 0x80; o += 8) recomp_store64_sp(c, event + o, 0);
    recomp_store64_sp(c, event + 0x20, event + 0x40);
    recomp_store64_sp(c, event + 0x28, event + 0x48);
    recomp_store32_sp(c, event + 0x40, GAME_LAYER_2D);
    recomp_store32_sp(c, event + 0x48, shown ? 1u : 0u);
    return game_call(c, GAME_LAYER_SET_VISIBLE, event, 1, (const uint64_t[]){event}, NULL);
}

static struct {
    int hidden;
    int was;   /* what it is put back to: shown when hidden, or the game showed it since */
} hud;

int game_hud_hide(int on) {
    if (!on) {
        if (!hud.hidden) return 1;
        if (hud.was && !layer_set(1)) return 0;
        memset(&hud, 0, sizeof hud);
        return 1;
    }
    if (hud.hidden) return 1;
    if (!(game_pause_features() & GAME_PAUSE_HUD) || !hos_self()) return 0;
    const int shown = layer_shown(game_layer_of(GAME_LAYER_2D));
    if (shown < 0 || (shown && !layer_set(0))) return 0;
    hud.hidden = 1, hud.was = shown;
    return 1;
}

int game_hud_shown(void) {
    if (!(game_pause_features() & GAME_HUD_READ)) return -1;
    if (hud.hidden) return hud.was;   /* (the layer's bit is the mods' while hidden: what the game last asked) */
    return layer_shown(game_layer_of(GAME_LAYER_2D));
}

void game_hud_frame(void) {
    if (!hud.hidden) return;
    if (layer_shown(game_layer_of(GAME_LAYER_2D)) == 1) {   /* (the game showed it: hidden again, and shown after) */
        hud.was = 1;
        layer_set(0);
    }
}
