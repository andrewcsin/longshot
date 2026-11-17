/* (longshot) All runtime entry points are here. Until the test switch HOS_COOP_PVP_NATIVE=1 installs the native receiver
   adapter (host/oot_coop_pvp.c), Ready is a diagnostic refusal, never a synthetic collision or a success inferred from a
   pose. With the switch, a Ready that passes every check here is queued for the adapter, which places Link, checks the
   native proofs and readies. The game-free state machine has no frame hook at all: co-op off runs none of this per game
   frame. */
#include "coop_duel_menu.h"
#include "coop_duel.h"
#include "coop_profile.h"
#include "../gpu/vk/compat/longshot_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int hos_oot_coop_offer(CoopOffer *out);
int hos_oot_coop_presentation_wait(CoopRules *rules, uint32_t *members, uint32_t wait_ms);
int hos_oot_coop_kit_check(uint32_t offer, uint32_t epoch, uint32_t wait_ms, char *why, size_t cap);
enum { KIT_WAIT_MS = 600 };   /* a Ready waits a busy kit lock out as long as the PvP update holds its last good read of the kit (host/oot_coop_pvp.c, KIT_HOLD_MS) */
int hos_oot_coop_pvp_enabled(void);
int hos_oot_coop_pvp_request(void);
void hos_oot_coop_pvp_cancel(void);
int hos_oot_coop_pvp_hud(char *out, size_t cap);
int rx_option(int id, int otherwise);
void hos_log(const char *fmt, ...);

static int diagnostic(void) { return env_on("HOS_COOP_HITS_TRACE") || hos_oot_coop_pvp_enabled(); }

/* Whether this room, as the view and offer show it, can hold a duel at all: the one list of checks the menu text, Ready and the
   native adapter share. On a refusal why says it in the menu's words. */
static int room_checks(const CoopView *v, const CoopOffer *o, const char **why, uint32_t wait_ms) {
    const char *cannot = hos_oot_coop_pvp_enabled() ? "Native duel test switch is on." : "This build cannot start a fight.";
    static char text[160];
    int mode = 0;
    if (!v || !o || v->state != COOP_JOINED || !coop_feature_present(&o->rules, COOP_RULE_ROOM_MODE, &mode) ||
        mode != COOP_ROOM_PVP_SETUP) { *why = "Not a PvP room"; return 0; }
    CoopRules rules;
    uint32_t members = 0;
    const int presented = hos_oot_coop_presentation_wait(&rules, &members, wait_ms);
    if (presented < 0) {   /* the lock was busy for the whole wait: nothing was read, so the terms are neither accepted nor refused */
        snprintf(text, sizeof text, "The room's state is busy this moment; press Ready again. %s", cannot); *why = text; return 0;
    }
    if (!presented || rules.epoch != o->rules.epoch) {
        snprintf(text, sizeof text, "Accept these signed terms first. %s", cannot); *why = text; return 0;
    }
    if (!coop_profile_active()) {
        snprintf(text, sizeof text, "Use a temporary save copy. %s", cannot); *why = text; return 0;
    }
    if (v->n != 2 || v->member[0].away || v->member[1].away ||
        (v->member[0].id != v->self && !(members & (1u << v->member[0].id))) ||
        (v->member[1].id != v->self && !(members & (1u << v->member[1].id)))) {
        snprintf(text, sizeof text, "Exactly two present accepted players are required. %s", cannot); *why = text; return 0;
    }
    return 1;
}

/* The descriptor named by HOS_COOP_ARENA_FILE: a small exact-size local file, read once per path that read well (the adapter asks for
   the terms every quarter second; a descriptor that is missing or invalid is asked for again). */
static int load_arena(const char *path, CoopArena *out) {
    static char kept_path[1024];
    static CoopArena kept;
    static int kept_ok;
    if (!path) return 0;
    if (kept_ok && !strcmp(path, kept_path)) { *out = kept; return 1; }
    if (!coop_arena_load(path, out) || strlen(path) >= sizeof kept_path) return 0;
    kept = *out, kept_ok = 1;
    snprintf(kept_path, sizeof kept_path, "%s", path);
    return 1;
}

/* The arena and signed terms of this room (id: the rules epoch; the adapter derives each match's own id). */
static int make_terms(const CoopView *v, const CoopOffer *o, CoopDuelTerms *terms, int *no_arena) {
    CoopArena arena;
    const char *path = getenv("HOS_COOP_ARENA_FILE");
    if (no_arena) *no_arena = 0;
    if (!load_arena(path, &arena)) { if (no_arena) *no_arena = 1; return 0; }
    unsigned first = v->member[0].id < v->member[1].id ? 0 : 1;
    uint8_t members[2] = {(uint8_t)v->member[first].id, (uint8_t)v->member[1 - first].id};
    uint64_t sessions[2] = {v->member[first].session, v->member[1 - first].session}, maker = 0;
    return coop_sync_key_parse(o->maker_key, &maker) &&
           coop_duel_terms(terms, &o->rules, &arena, o->rules.epoch, maker, members, sessions);
}

int hos_coop_duel_native_terms(CoopDuelTerms *out, unsigned *self, const char **why) {
    CoopView view;
    CoopOffer offer = {0};
    const char *reason = NULL;
    if (why) *why = NULL;
    if (!out || !hos_oot_coop_pvp_enabled()) { if (why) *why = "the native duel switch is off"; return 0; }
    coop_view_get(&view); hos_oot_coop_offer(&offer);
    if (!room_checks(&view, &offer, &reason, 0)) { if (why) *why = reason; return 0; }
    if (!make_terms(&view, &offer, out, NULL)) { if (why) *why = "the arena descriptor or the signed rules did not make duel terms"; return 0; }
    if (self) *self = view.self == out->member[0] ? 0 : 1;
    return 1;
}

static void view_with_wait(MkwVkCoopView *out, const CoopView *v, const CoopOffer *o, uint32_t wait_ms) {
    int mode = 0;
    if (!out || !v || !o || v->state != COOP_JOINED ||
        !coop_feature_present(&o->rules, COOP_RULE_ROOM_MODE, &mode) || mode != COOP_ROOM_PVP_SETUP ||
        !diagnostic()) return;
    const int native = hos_oot_coop_pvp_enabled();
    out->duel_diagnostic = 1;
    snprintf(out->duel_note, sizeof out->duel_note, native ? "Native duel test: Ready places you at your spawn once the native checks pass." :
             "This build cannot start a fight: native contact and damage are not proven.");
    int hearts = 0, rounds = 0, arena = 0, age = -1, kit = 0;
    coop_feature_present(&o->rules, 31, &hearts); coop_feature_present(&o->rules, 34, &rounds);
    coop_feature_present(&o->rules, 37, &arena); coop_feature_present(&o->rules, 32, &age);
    coop_feature_present(&o->rules, 40, &kit);
    snprintf(out->duel_terms, sizeof out->duel_terms, "Arena %d; %d duel hearts; best of %d; %s kit mask %d (see signed Room rules)",
             arena, hearts, rounds, age == 0 ? "child" : age == 1 ? "adult" : "unspecified", kit);
    const char *why = NULL;
    if (!room_checks(v, o, &why, wait_ms)) { snprintf(out->duel_note, sizeof out->duel_note, "%s", why); return; }
    /* File IO is explicit, local and diagnostic, on an attempted Ready only (never menu drawing).
       Preview binds the complete signed rules and participant sessions without leaking coordinates. */
    uint8_t bytes[256] = {0}, digest[32];
    memcpy(bytes, "longshot-coop/1 duel-preview", 27);
    for (unsigned i = 0; i < 4; i++) bytes[28 + i] = (uint8_t)(o->rules.epoch >> (8 * i));
    if (o->rules.features.count > COOP_FEATURE_MAX) return;
    memcpy(bytes + 32, o->rules.mode, COOP_CAT_N); bytes[39] = o->rules.features.count;
    memcpy(bytes + 40, o->rules.features.bytes, 3u * o->rules.features.count);
    for (unsigned p = 0; p < 2; p++) for (unsigned i = 0; i < 8; i++) bytes[232 + p * 8 + i] = (uint8_t)(v->member[p].session >> (8 * i));
    coop_blake2b(digest, sizeof digest, o->maker_key, strlen(o->maker_key), bytes, sizeof bytes);
    for (unsigned i = 0; i < 32; i++) snprintf(out->duel_digest + 2 * i, 3, "%02x", digest[i]);
    snprintf(out->duel_score, sizeof out->duel_score, "Not ready | score 0-0 | no duel hearts have changed");
    if (native) hos_oot_coop_pvp_hud(out->duel_score, sizeof out->duel_score);
}

/* The menu's drawing never waits for the room's lock (wait 0); a Ready and the live input's Ready wait it out as long as they wait the kit's. */
void hos_coop_duel_menu_view(MkwVkCoopView *out, const CoopView *v, const CoopOffer *o) { view_with_wait(out, v, o, 0); }

int hos_coop_duel_menu_ready(const char *digest, uint32_t epoch) {
    if (!diagnostic()) return 0;
    CoopView view; CoopOffer offer = {0}; MkwVkCoopView menu = {0};
    coop_view_get(&view); hos_oot_coop_offer(&offer);
    const char *room_why = NULL;   /* a room that cannot hold a duel at all (terms not accepted, not a copy, not exactly two present accepted players) says so in its own words */
    if (!room_checks(&view, &offer, &room_why, KIT_WAIT_MS)) { hos_log("coop: duel: Ready refused: %s (no fight started)", room_why); return 0; }
    view_with_wait(&menu, &view, &offer, KIT_WAIT_MS);
    if (!menu.duel_diagnostic || !digest || !*digest || epoch != offer.rules.epoch ||
        strcmp(digest, menu.duel_digest)) {
        hos_log("coop: duel: Ready refused: terms, consent or participant sessions changed"); return 0;
    }
    if (rx_option(HOS_OPT_CHAT_FOCUS, 0) || rx_option(1, 0)) {   /* existing Insert-menu input owner */
        hos_log("coop: duel: Ready refused while the menu or chat owns input; no fight started"); return 0;
    }
    char why[200];
    if (hos_oot_coop_kit_check(offer.token, offer.rules.epoch, KIT_WAIT_MS, why, sizeof why) != 1) {
        hos_log("coop: duel: Ready refused: this copy's sword-practice kit is not verified (%s); no fight started", why); return 0;
    }
    int no_arena = 0;
    CoopDuelTerms terms;
    const char *path = getenv("HOS_COOP_ARENA_FILE");
    CoopArena arena;
    if (!load_arena(path, &arena)) {
        hos_log("coop: duel: Ready refused: no valid local surveyed arena descriptor; no fight started"); return 0;
    }
    if (!make_terms(&view, &offer, &terms, &no_arena)) {
        hos_log("coop: duel: Ready refused: unsupported sword-kit, arena or duel terms; no fight started"); return 0;
    }
    if (hos_oot_coop_pvp_enabled()) return hos_oot_coop_pvp_request();
    hos_log("coop: duel: Ready refused: native sword contact, damage, shield and arena safety are not proven; no fight started");
    return 0;
}

/* The live input file's "!duel ready" and "!duel cancel" (a test's, like "!cheat"): the same Ready as the menu's two presses. */
int hos_coop_duel_live(const char *action) {
    if (!action || !hos_oot_coop_pvp_enabled()) return 0;
    if (!strncmp(action, "cancel", 6)) { hos_oot_coop_pvp_cancel(); return 1; }
    if (strncmp(action, "ready", 5)) return 0;
    CoopView view; CoopOffer offer = {0}; MkwVkCoopView menu = {0};
    coop_view_get(&view); hos_oot_coop_offer(&offer);
    view_with_wait(&menu, &view, &offer, KIT_WAIT_MS);
    return hos_coop_duel_menu_ready(menu.duel_digest, offer.rules.epoch);
}
