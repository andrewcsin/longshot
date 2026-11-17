/* (longshot) The native duel adapter, for the supported build e0f3ccfa. See oot_coop_pvp.h and docs/coop.md ("Native duel").

   Every decision is this game's own: the game-free observer (coop_pvp.c) is handed, once per update of Link, this game's Link
   (place, facing), the remote body as shown, and four native readings of this game's own Link that no packet can supply:
   the shield's guard-front bit, the two invulnerability counts of the life component, the sword's own attack power (read
   from the native attack setups of Link and his held sword), and the equipped sword. The only thing written into the game is a
   placement of Link at his own arena spawn (the Go-to-friend controller call, position only). No health, item, flag or
   save is written, so there is no native death and the temporary copy keeps what it had.

   Link's update runs on a guest worker, one at a time (the caller holds the cheats lock). The session thread only queues the
   other game's control messages (coop_pvp_push); a message is handled on the next update, so a hitch cannot age the
   engine's context out from under it.

   The game's routines read here (this build's addresses):
   - the life component: actor+0x270 -> +0x2b8 (f_80853e00); +7280 and +7224 are the invulnerability registration counts
     (f_82a52460, QueryIsInvincibleAny): either above 0 is invulnerable.
   - the guard-front query (f_82a0c530): the equipment component actor+0x270 -> +472 (f_82c3f780); f_80813ea0(eq+32) says the
     slot is usable; f_809575f0(eq+32, 0, 1) gives the equipped actor; its player component actor+0x270 -> +856 (f_8084acc0)
     has the guard-front flag in bit 4 of the byte at +50.
   Switches (environment only): HOS_COOP_PVP_NATIVE=1; HOS_COOP_PVP_TUNE="reach_child=..,cone=.." (coop_pvp.h);
   HOS_COOP_PVP_TRACE=1 logs Link, the remote body and the native readings twice a second. */
#include "coop_net.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "coop.h"
#include "coop_chat.h"
#include "coop_duel_menu.h"
#include "coop_profile.h"
#include "coop_pvp.h"
#include "oot_coop.h"
#include "oot_coop_hits.h"
#include "oot_coop_pvp.h"
#include "oot_coop_warp.h"
#include "../gpu/vk/vk_api.h"
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif

int rx_option(int id, int otherwise);
int hos_oot_is_player(Ctx *c, uint64_t component);
int hos_oot_current_map(char *out, size_t cap);

#define PVP_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define FN_EQUIP_USABLE 0x80813ea0ULL   /* (equipment+32): the slot can hold equipment */
#define FN_EQUIP_GET 0x809575f0ULL      /* (equipment+32, 0, 1): the equipped actor of the guard slot */
enum {
    A_ID = 0x18, A_STATE = 0x2c, A_FILE = 0x260, A_PARTS = 0x270, A_POS = 0x31c, A_ROT = 0x328, A_SIZE = 0x400,
    PARTS_EQUIP_USER = 0x200, PARTS_EQUIPMENT = 472, PARTS_PLAYER = 856, PARTS_LIFE = 0x2b8,
    LIFE_INVULNERABLE_A = 7280, LIFE_INVULNERABLE_B = 7224, PLAYER_GUARD_BYTE = 50,
    SLOW_MS = 250, KIT_HOLD_MS = 600, SETTLE_MS = 300, PLACE_TIMEOUT_MS = 4000, RETRY_MS = 2000, HUD_MS = 250, TRACE_MS = 500,
    CONTACT_HOLD_MS = 1500,   /* the contact capability outlives a failed read of the other body by this long */
    SLOW_HOLD_MS = 1500,      /* the accepted players and the room's terms outlive a failed read by this long (a busy lock, a view a tick behind) */
    PLAYING_HOLD_MS = 1500,   /* the game's play flag outlives a stall of its play clock by this long (the host closes it after 2.5 s without a tick) */
    QUEUE_TRACE_MS = 1000, QUEUE_TRACE_SAMPLES = 90,   /* HOS_COOP_PVP_TRACE: the game-data manager's pending-set rings, once a second in a room */
    SPAWN_TOLERANCE_MM = 750,
};

static struct {
    int enabled;                 /* the switch, read once */
    int started, fns, known;
    int noshield;                /* HOS_COOP_PVP_NOSHIELD: an unreadable guard reading counts as not guarding (test runs only) */
    unsigned guard_traces;       /* guard readings that were unknown or null, logged with their pointers (bounded) */
    SRWLOCK lock, update;        /* lock: the match and its queues (session thread and Link's update); update: one update at a time */
    CoopPvp pvp;                 /* under lock */
    CoopPvpTune tune;
    int trace;
    int want_ready, want_cancel; /* from the menu or the live file, atomics */
    int arm;                     /* 0 idle, 1 place Link, 2 wait for him to settle */
    uint64_t arm_at, settled_at;
    int placed;                  /* Link stands at his spawn for this match */
    char map[COOP_POS_TEXT + 1];
    /* slow reads, refreshed every SLOW_MS by the update */
    uint64_t slow_at;
    CoopView view;
    CoopOffer offer;
    CoopDuelTerms terms;
    unsigned self;
    int terms_ok, kit;
    uint64_t kit_at, gen[3];
    uint32_t members;
    /* sends that were not queued yet */
    struct { uint8_t bytes[COOP_DUEL_CONTROL_BYTES]; int member; uint64_t at; } retry[COOP_PVP_OUT];
    unsigned retry_n;
    uint64_t hud_at, trace_at, power_logged, queue_at, owner_at, drop_at;
    uint64_t contact_at, contact_lost_at, contact_say_at, interrupt_id;   /* the last good read of the other body, since when it fails, its log line, the match whose interruption was explained */
    int contact_lost_logged;
    uint64_t play_at, play_lost_at, play_say_at;   /* the last update with the game's play flag on, since when it is off, its last line */
    int play_lost_logged;
    char peer_text[96];          /* the text of a read that failed on the pose's age */
    uint64_t members_at, terms_at, held_since[2], held_say_at[2];   /* the last good read of the accepted players and of the room's terms; since when each failed, and its last line */
    uint32_t members_epoch;      /* the rules epoch the accepted players were read for */
    int held_logged[2];
    char terms_text[160];        /* why the room's terms could not be read (copied: the producer's text may be a shared buffer) */
    unsigned queue_samples;
    char consent_stamp[64];      /* the kit consent already taken: offer, epoch, room session and save load */
    unsigned hud_key[8];
    int hud_any;
} D = {.lock = SRWLOCK_INIT, .update = SRWLOCK_INIT};

int hos_oot_coop_pvp_enabled(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
    if (v < 0) {
        v = env_on("HOS_COOP_PVP_NATIVE");
        __atomic_store_n(&cached, v, __ATOMIC_RELEASE);
    }
    return v;
}

/* ---- reading this game's own Link (every pointer checked against the guest window before it is followed) */
static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static uint64_t rd64(Ctx *c, uint64_t a) { return rd_ok(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t rd32(Ctx *c, uint64_t a) { return rd_ok(a, 4) ? (uint32_t)recomp_load32(c, a) : 0; }
static float rdf(Ctx *c, uint64_t a) { const uint32_t bits = rd32(c, a); float f; memcpy(&f, &bits, 4); return f; }

static const char *text_at(Ctx *c, uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; i + 1 < cap && rd_ok(a + i, 1); i++) {
        const char ch = (char)recomp_load8(c, a + i);
        if (!ch) break;
        if (ch < 0x20 || ch > 0x7e) return out[0] = 0, out;
        out[i] = ch;
    }
    out[i] = 0;
    return out;
}

typedef struct { uint64_t x[8]; } Call;
/* A routine of the game, called from Link's update with the guest's registers as they were afterwards (as host/oot_coop_players.c). */
static uint64_t game_call(Ctx *c, uint64_t fn, const Call *k) {
    A64Fn f = a64_lookup(fn);
    if (!f) return 0;
    const Ctx saved = *c;
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;   /* below what the hook's function holds under its stack pointer */
    for (int i = 0; i < 8; i++) c->x[i] = k->x[i];
    c->x[31] = sp, c->x[30] = 0;
    f(c);
    const uint64_t r = c->x[0];
    *c = saved;
    return r;
}

typedef struct {
    float pos[3], yaw;
    int adult, guard, invulnerable;   /* guard and invulnerable: 1, 0, or -1 when this game could not read them */
    uint32_t link_id, sword_id;
    char file[48];
} Native;

/* The game's own guard-front query (f_82a0c530) gives "not guarding" when the equipped actor of the slot or its player component is
   null (f_8084acc0 returns 0 for an actor without a parts pointer); only a pointer that is not readable stays unknown. The first
   unknown or null readings are logged with every pointer of the chain: the real game gave -1 on the first run and nothing said why. */
static void guard_trace(int stage, uint64_t equipment, uint64_t usable, uint64_t item, uint64_t parts, uint64_t player) {
    if (D.guard_traces >= 8) return;
    D.guard_traces++;
    hos_log("coop: duel: guard trace: stage %d equipment %#llx usable %llu item %#llx parts %#llx player %#llx", stage,
            (unsigned long long)equipment, (unsigned long long)usable, (unsigned long long)item, (unsigned long long)parts,
            (unsigned long long)player);
}
static int guard_read(Ctx *c, uint64_t actor) {
    if (!D.fns) return -1;
    const uint64_t equipment = rd64(c, rd64(c, actor + A_PARTS) + PARTS_EQUIPMENT);
    if (!rd_ok(equipment, 0x60)) return guard_trace(1, equipment, 0, 0, 0, 0), -1;
    const Call usable = {{equipment + 32}};
    const uint64_t can = game_call(c, FN_EQUIP_USABLE, &usable) & 1;
    if (!can) return guard_trace(2, equipment, can, 0, 0, 0), 0;
    const Call get = {{equipment + 32, 0, 1}};
    const uint64_t item = game_call(c, FN_EQUIP_GET, &get);
    if (!item) return guard_trace(3, equipment, can, item, 0, 0), 0;
    if (!rd_ok(item, A_SIZE)) return guard_trace(4, equipment, can, item, 0, 0), -1;
    const uint64_t parts = rd64(c, item + A_PARTS);
    if (!parts) return guard_trace(5, equipment, can, item, parts, 0), 0;
    if (!rd_ok(parts + PARTS_PLAYER, 8)) return guard_trace(6, equipment, can, item, parts, 0), -1;
    const uint64_t player = rd64(c, parts + PARTS_PLAYER);
    if (!player) return guard_trace(7, equipment, can, item, parts, player), 0;
    if (!rd_ok(player, PLAYER_GUARD_BYTE + 1)) return guard_trace(8, equipment, can, item, parts, player), -1;
    return (recomp_load8(c, player + PLAYER_GUARD_BYTE) >> 4) & 1;
}

static int invulnerable_read(Ctx *c, uint64_t actor) {
    const uint64_t life = rd64(c, rd64(c, actor + A_PARTS) + PARTS_LIFE);
    if (!rd_ok(life, LIFE_INVULNERABLE_A + 4) || !hos_oot_is_player(c, life)) return -1;
    return (int32_t)rd32(c, life + LIFE_INVULNERABLE_A) > 0 || (int32_t)rd32(c, life + LIFE_INVULNERABLE_B) > 0;
}

/* The held sword's actor number: the slot 0 link of the equipment user, as the body adapter reads it (generation-checked). */
static uint32_t sword_read(Ctx *c, uint64_t actor) {
    const uint64_t user = rd64(c, rd64(c, actor + A_PARTS) + PARTS_EQUIP_USER);
    if (!rd_ok(user, 0x13c4) || rd64(c, user + 0x18) != actor) return 0;
    const uint64_t link = user + 0x20, holder = rd64(c, link + 8);
    const uint32_t generation = rd32(c, link + 16);
    if (!holder || generation == UINT32_MAX || !rd_ok(holder, 0x50) || rd32(c, holder + 0x48) != generation) return 0;
    const uint64_t sword = rd64(c, holder + 0x40);
    if (!rd_ok(sword, A_SIZE)) return 0;
    const unsigned state = rd32(c, sword + A_STATE);
    return state >= 3 && state <= 6 ? rd32(c, sword + A_ID) : 0;
}

static int native_read(Ctx *c, uint64_t actor, Native *n) {
    memset(n, 0, sizeof *n);
    if (!rd_ok(actor, A_SIZE)) return 0;
    float rot[9];
    for (unsigned i = 0; i < 3; i++) n->pos[i] = rdf(c, actor + A_POS + 4 * i);
    for (unsigned i = 0; i < 9; i++) rot[i] = rdf(c, actor + A_ROT + 4 * i);
    n->yaw = atan2f(rot[2], rot[8]);
    if (!isfinite(n->pos[0]) || !isfinite(n->pos[1]) || !isfinite(n->pos[2]) || !isfinite(n->yaw)) return 0;
    text_at(c, rd64(c, actor + A_FILE), n->file, sizeof n->file);
    if (!strcmp(n->file, "Player_Adult")) n->adult = 1;
    else if (strcmp(n->file, "Player_Child")) return 0;
    n->link_id = rd32(c, actor + A_ID);
    n->guard = guard_read(c, actor);
    if (n->guard < 0 && D.noshield) n->guard = 0;
    n->invulnerable = invulnerable_read(c, actor);
    n->sword_id = sword_read(c, actor);
    return n->link_id != 0;
}

/* The practice swing comes BEFORE the first Ready, and the native attack setups only count for the actors named to the hits reader:
   without this the swing before Ready was never recorded (the first real run: "swing your sword once" after the driver's swing).
   Link and his held sword are named from the first update in a room whose terms are available, not only from a Ready on. */
static void owners_read(Ctx *c, uint64_t actor) {
    if (!rd_ok(actor, A_SIZE)) return;
    char file[48];
    text_at(c, rd64(c, actor + A_FILE), file, sizeof file);
    if (strcmp(file, "Player_Adult") && strcmp(file, "Player_Child")) return;
    hos_oot_hits_pvp_owner(rd32(c, actor + A_ID), sword_read(c, actor));
}

/* Why this Link cannot be placed at his spawn now, or NULL when he can (the reasons the game's own state gives). */
static const char *unplaceable(int read, int local_ok, const OotCoopWarpLocal *l) {
    if (!read) return "Link's place or equipment could not be read";
    if (!local_ok) return "the game's map, loading or age flag could not be read";
    if (l->event) return "an event is playing";
    if (l->loading) return "a map is loading";
    if (!l->safe) return "Link's controller is not reachable, or flight is on";
    return NULL;
}

/* A Ready that was placing Link and lost what it needed says so. */
static void arm_lost(int read) {
    hos_log("coop: duel: Ready refused: %s while Link was being placed",
            !D.terms_ok ? "the room's duel terms went away" : !read ? "Link could not be read" : "the game's map, loading or age flag could not be read");
}

/* What the engine judged when it refused a Ready: its own reason is one sentence for several facts ("close menus and chat" also
   covers a save, scene or kit generation of 0 and a game that is not playing), so the facts go in the line. */
static void context_facts(const CoopDuelContext *c, char *out, size_t cap) {
    snprintf(out, cap, "joined %d accepted %d offer %llu epoch %llu temporary %d playing %d menu_or_chat %d self %u generations %llu/%llu/%llu capabilities %#x",
             c->joined, c->accepted, (unsigned long long)c->offer, (unsigned long long)c->epoch, c->temporary, c->playing, c->menu_or_chat, c->self,
             (unsigned long long)c->save_generation, (unsigned long long)c->area_generation, (unsigned long long)c->kit_generation, c->capabilities);
}

/* ---- the other game's control messages */
static void on_control(int from, uint64_t session, uint64_t event, const uint8_t *bytes, size_t n, void *user) {
    (void)event, (void)user;
    if (!hos_oot_coop_pvp_enabled() || !coop_member_present(from)) return;
    AcquireSRWLockExclusive(&D.lock);
    const int queued = coop_pvp_push(&D.pvp, from, session, bytes, n);
    const uint64_t now = coop_now_ms();
    const int say = !queued && (!D.drop_at || now - D.drop_at >= 1000);   /* the session thread: at most a line a second */
    if (say) D.drop_at = now;
    ReleaseSRWLockExclusive(&D.lock);
    if (say) hos_log("coop: duel: a control message from member %d was dropped before it was read (%u bytes: wrong size, a full queue or an unknown member)", from, (unsigned)n);
}

static void start(Ctx *c) {
    (void)c;
    D.started = 1;
    D.known = !strcmp(hos_main_build_id, PVP_BUILD);
    D.fns = D.known && a64_lookup(FN_EQUIP_USABLE) && a64_lookup(FN_EQUIP_GET);
    D.trace = env_on("HOS_COOP_PVP_TRACE");
    D.noshield = env_on("HOS_COOP_PVP_NOSHIELD");
    if (D.noshield) hos_log("coop: duel: HOS_COOP_PVP_NOSHIELD: an unreadable shield reading counts as not guarding; blocks may go undetected in this run");
    coop_pvp_tune_default(&D.tune);
    const char *tune = getenv("HOS_COOP_PVP_TUNE");
    if (tune && *tune) {
        if (coop_pvp_tune_parse(&D.tune, tune)) hos_log("coop: duel: tuning from HOS_COOP_PVP_TUNE: %s", tune);
        else hos_log("coop: duel: HOS_COOP_PVP_TUNE refused (unknown key, empty item or out of range); the default numbers stay");
    }
    hos_log("coop: duel: native duel switch on; reach %.2f/%.2f m, cone %.0f deg, height %.2f m, shield arc %.0f deg, swing window frames %.0f..%.0f%s",
            (double)D.tune.reach[0], (double)D.tune.reach[1], (double)D.tune.cone_deg, (double)D.tune.height, (double)D.tune.shield_deg,
            (double)D.tune.window_lo, (double)D.tune.window_hi, D.known ? "" : "; this game build is not the supported one: no duel");
    coop_pvp_init(&D.pvp, &D.tune);
    if (!D.known) return;
    hos_oot_hits_pvp(1);
    if (!coop_on_event(COOP_K_COMBAT_CONTROL, on_control, NULL)) {
        hos_log("coop: duel: cannot register the duel message handler; no duel");
        D.known = 0;
    }
    if (!D.fns) hos_log("coop: duel: the game's shield query routines are missing from this build: no duel");
}

int hos_oot_coop_pvp_request(void) {
    if (!hos_oot_coop_pvp_enabled()) return 0;
    __atomic_store_n(&D.want_ready, 1, __ATOMIC_RELEASE);
    hos_log("coop: duel: Ready accepted for the next update of Link");
    return 1;
}

void hos_oot_coop_pvp_cancel(void) {
    if (hos_oot_coop_pvp_enabled()) __atomic_store_n(&D.want_cancel, 1, __ATOMIC_RELEASE);
}

int hos_oot_coop_pvp_hud(char *out, size_t cap) {
    if (!out || !cap || !hos_oot_coop_pvp_enabled() || !TryAcquireSRWLockExclusive(&D.lock)) return 0;
    const int has = D.pvp.has;
    if (has) coop_pvp_hud(&D.pvp, out, cap);
    ReleaseSRWLockExclusive(&D.lock);
    return has;
}

/* The kit is verified by readback only under this switch (host/oot_coop_kit.c): nothing is given or selected, so there is no
   inventory change to consent to. The adapter takes the same consent the Co-op tab's two presses would give, once per offer, rules
   epoch, room session and save load, as soon as the copy has accepted see-and-talk. A normal save never gets one. */
static void take_kit_consent(void) {
    char stamp[64];
    if (!coop_profile_active() || !D.offer.presence_accepted) return;
    if (!hos_oot_coop_kit_token(stamp, sizeof stamp) || !strcmp(stamp, D.consent_stamp)) return;
    if (!hos_oot_coop_kit_accept(stamp, D.offer.token)) return;
    snprintf(D.consent_stamp, sizeof D.consent_stamp, "%s", stamp);
    hos_log("coop: kit: native duel switch: the kit is verified by readback only; its consent was taken for the copy (nothing is given or selected)");
}

/* A slow read that fails may only mean that a lock was busy or that the engine's copy of the room was a tick behind the session's (they
   are refreshed on different threads): the last good value outlives the failure by SLOW_HOLD_MS, and a read that stays failed that long
   is a real loss. While a duel runs or a Ready is pending the failure is one line a second, and its end one line (pvp2-e-01: the terms
   vanished for one refresh, 250 ms, and a Ready that was placing Link was refused). */
static void held_note(unsigned which, const char *what, int failed, const char *why, uint64_t good_at, uint64_t now) {
    if (!failed) {
        if (D.held_logged[which]) hos_log("coop: duel: the room's %s can be read again after %llu ms", what, (unsigned long long)(now - D.held_since[which]));
        D.held_since[which] = 0, D.held_logged[which] = 0;
        return;
    }
    if (!D.held_since[which]) D.held_since[which] = now;
    if (!((D.pvp.has && D.pvp.duel.state >= COOP_DUEL_PREVIEW && D.pvp.duel.state <= COOP_DUEL_SETTLING) || D.arm || __atomic_load_n(&D.want_ready, __ATOMIC_ACQUIRE))) return;
    if (D.held_logged[which] && now - D.held_say_at[which] < 1000) return;
    D.held_say_at[which] = now, D.held_logged[which] = 1;
    hos_log("coop: duel: the room's %s could not be read: %s (%llu ms since the last good read; the last good value is kept for %d ms)", what, why,
            (unsigned long long)(good_at ? now - good_at : 0), SLOW_HOLD_MS);
}

/* ---- the slow reads: the room, the kit, the generations and the signed terms (every SLOW_MS, not every frame) */
static void refresh(uint64_t now) {
    D.slow_at = now;
    coop_view_get(&D.view);
    memset(&D.offer, 0, sizeof D.offer);
    hos_oot_coop_offer(&D.offer);
    take_kit_consent();
    CoopRules rules;
    uint32_t members = 0;
    const int presented = hos_oot_coop_presentation(&rules, &members) && rules.epoch == D.offer.rules.epoch;
    if (presented) D.members = members, D.members_at = now, D.members_epoch = rules.epoch;
    else if (D.members && (D.members_epoch != D.offer.rules.epoch || now - D.members_at >= SLOW_HOLD_MS)) D.members = 0;
    held_note(0, "accepted players", !presented, "the accepted-players read gave nothing (a lock was busy, the engine's copy of the room was a tick behind, or the room is not accepted)",
              D.members_at, now);
    if (hos_oot_coop_kit_ready(D.offer.token, D.offer.rules.epoch)) D.kit = 1, D.kit_at = now;
    else if (now - D.kit_at >= KIT_HOLD_MS) D.kit = 0;
    if (!hos_oot_coop_duel_generations(&D.gen[0], &D.gen[1], &D.gen[2])) D.gen[2] = 0;
    CoopDuelTerms terms;
    unsigned self = 0;
    const char *terms_why = NULL;
    const int ok = hos_coop_duel_native_terms(&terms, &self, &terms_why);
    if (ok) {
        D.terms_at = now;
        if (!D.terms_ok || memcmp(terms.digest, D.terms.digest, 32)) {
            AcquireSRWLockExclusive(&D.lock);
            D.terms = terms, D.self = self, D.terms_ok = 1;
            coop_pvp_prepare(&D.pvp, &terms);
            ReleaseSRWLockExclusive(&D.lock);
            hos_log("coop: duel: the room's duel terms are ready (each match's id derives from the signed rules epoch)");
        } else D.self = self;
    } else {
        snprintf(D.terms_text, sizeof D.terms_text, "%s", terms_why ? terms_why : "no reason given");
        if (D.terms_ok && now - D.terms_at >= SLOW_HOLD_MS) D.terms_ok = 0;
    }
    held_note(1, "duel terms", !ok, D.terms_text, D.terms_at, now);
}

static void send_out(CoopPvpMsg *m, unsigned n, int member, uint64_t now) {
    for (unsigned i = 0; i < n; i++) {
        if (coop_send_event(member, COOP_K_COMBAT_CONTROL, m[i].bytes, sizeof m[i].bytes) == COOP_EVENT_QUEUED) continue;
        if (D.retry_n < COOP_PVP_OUT) {
            memcpy(D.retry[D.retry_n].bytes, m[i].bytes, sizeof m[i].bytes);
            D.retry[D.retry_n].member = member, D.retry[D.retry_n].at = now;
            D.retry_n++;
        } else hos_log("coop: duel: a control message to member %d was lost (the event queue is full)", member);
    }
}

static void retry_sends(uint64_t now) {
    unsigned keep = 0;
    for (unsigned i = 0; i < D.retry_n; i++) {
        if (coop_send_event(D.retry[i].member, COOP_K_COMBAT_CONTROL, D.retry[i].bytes, COOP_DUEL_CONTROL_BYTES) == COOP_EVENT_QUEUED) continue;
        if (now - D.retry[i].at >= RETRY_MS) { hos_log("coop: duel: a control message to member %d could not be queued in 2 s", D.retry[i].member); continue; }
        if (keep != i) D.retry[keep] = D.retry[i];
        keep++;
    }
    D.retry_n = keep;
}

static void hud(uint64_t now) {
    if (!TryAcquireSRWLockExclusive(&D.lock)) return;
    const CoopDuel *d = &D.pvp.duel;
    const unsigned key[8] = {D.pvp.has ? d->state : 99u, d->round, d->score[0], d->score[1], d->hp[0], d->hp[1], d->ready[0], d->ready[1]};
    char text[160] = "";
    const int changed = D.pvp.has && (!D.hud_any || memcmp(key, D.hud_key, sizeof key)) && now - D.hud_at >= HUD_MS;
    if (changed) coop_pvp_hud(&D.pvp, text, sizeof text), memcpy(D.hud_key, key, sizeof key), D.hud_any = 1, D.hud_at = now;
    ReleaseSRWLockExclusive(&D.lock);
    if (changed) hos_coop_chat_note("Duel", text);
}

/* A duel is running (preview to settling) or a Ready is placing Link: the only time a held read is worth a line. */
static int duel_live(void) { return (D.pvp.has && D.pvp.duel.state >= COOP_DUEL_PREVIEW && D.pvp.duel.state <= COOP_DUEL_SETTLING) || D.arm; }

void hos_oot_coop_pvp_update(Ctx *c, uint64_t actor, uint64_t components) {
    if (!hos_oot_coop_pvp_enabled()) return;
    if (!TryAcquireSRWLockExclusive(&D.update)) return;
    if (!D.started) start(c);
    if (!D.known) {   /* an unsupported game or a handler that did not register: no duel, and a Ready says so */
        if (__atomic_exchange_n(&D.want_ready, 0, __ATOMIC_ACQ_REL)) hos_log("coop: duel: Ready refused: this game build cannot run the native duel");
        ReleaseSRWLockExclusive(&D.update);
        return;
    }
    const uint64_t now = coop_now_ms();
    if (!D.slow_at || now - D.slow_at >= SLOW_MS) refresh(now);
    if (D.trace && D.view.state == COOP_JOINED && D.queue_samples < QUEUE_TRACE_SAMPLES && now - D.queue_at >= QUEUE_TRACE_MS) {
        D.queue_at = now, D.queue_samples++;
        oot_coop_kit_queue_trace(c);   /* the native flag queue as Link's update sees it: why the r16 kit never read it quiet */
    }
    AcquireSRWLockExclusive(&D.lock);
    const int busy = D.pvp.has || D.pvp.in_n || __atomic_load_n(&D.want_ready, __ATOMIC_ACQUIRE) || D.arm;
    ReleaseSRWLockExclusive(&D.lock);
    if (!busy) {   /* idle: only the sword's owners are kept named for the power reader (a quarter-second job, in a room with terms) */
        if (D.terms_ok && (!D.owner_at || now - D.owner_at >= SLOW_MS)) D.owner_at = now, owners_read(c, actor);
        ReleaseSRWLockExclusive(&D.update);
        return;
    }

    Native n;
    const int read = native_read(c, actor, &n);
    if (read) hos_oot_hits_pvp_owner(n.link_id, n.sword_id);
    char map[COOP_POS_TEXT + 1] = {0};   /* (a game with no map yet leaves it empty: no stale stack bytes to compare) */
    hos_oot_current_map(map, sizeof map);
    if (strcmp(map, D.map)) {   /* a map change: nothing is placed any more */
        snprintf(D.map, sizeof D.map, "%s", map);
        if (D.arm) hos_log("coop: duel: Ready refused: the map changed while Link was being placed");
        D.placed = 0, D.arm = 0;
    }
    uint32_t units = 0, owner = 0;
    uint64_t power_at = 0;
    const int have_power = hos_oot_hits_pvp_power(&units, &owner, &power_at);
    const int power = have_power && read && (owner == n.link_id || owner == n.sword_id);
    if (power && power_at != D.power_logged) {
        D.power_logged = power_at;
        hos_log("coop: duel: native sword power read: %u quarter hearts a hit (owner actor %u)", units, owner);
    } else if (have_power && read && !power && power_at != D.power_logged) {
        D.power_logged = power_at;
        hos_log("coop: duel: a native attack power was read from actor %u, which is neither this Link (%u) nor his held sword (%u): not used",
                owner, n.link_id, n.sword_id);
    }
    const int peer_id = D.terms_ok ? D.terms.member[1 - D.self] : D.pvp.has ? D.pvp.duel.terms.member[1 - D.pvp.duel.context.self] : 0;
    CoopPos peer = {0};
    uint64_t age = 0;
    const char *peer_why = "";
    int peer_ok = 0;   /* this update's read of the other body: what a swing may be judged on */
    if (!read) peer_why = "Link could not be read";
    else if (peer_id <= 0) peer_why = "no opponent is named by the signed terms";
    else if (!hos_oot_coop_players_shown(peer_id, &peer, &age, &peer_why)) { if (!peer_why) peer_why = "the body could not be read"; }
    else if (age > D.tune.fresh_ms) {
        snprintf(D.peer_text, sizeof D.peer_text, "the newest pose is %llu ms old (the limit is %u ms)", (unsigned long long)age, D.tune.fresh_ms);
        peer_why = D.peer_text;
    } else peer_ok = 1;
    /* The contact capability is the means to see the other body, not a promise that this very update could: a read that failed for a
       frame (a lock another thread held, a grant that changed as it was read) must not end a duel, so the capability lasts
       CONTACT_HOLD_MS after the last good read. A swing is judged only on a good read (f.peer_valid), never on a held one. */
    if (peer_ok) {
        if (D.contact_lost_logged) hos_log("coop: duel: the other player's body is readable again after %llu ms", (unsigned long long)(now - D.contact_lost_at));
        D.contact_at = now, D.contact_lost_at = 0, D.contact_lost_logged = 0;
    } else {
        if (!D.contact_lost_at) D.contact_lost_at = now;
        if ((D.pvp.has && D.pvp.duel.state >= COOP_DUEL_PREVIEW && D.pvp.duel.state <= COOP_DUEL_SETTLING) || D.arm) {
            if (!D.contact_lost_logged || now - D.contact_say_at >= 1000) {
                D.contact_say_at = now, D.contact_lost_logged = 1;
                hos_log("coop: duel: the other player's body is not readable: %s (%llu ms since the last good read; the contact proof is kept for %d ms)",
                        peer_why, (unsigned long long)(D.contact_at ? now - D.contact_at : 0), CONTACT_HOLD_MS);
            }
        }
    }
    const int contact = peer_ok || (D.contact_at && now - D.contact_at < CONTACT_HOLD_MS);
    OotCoopWarpLocal local = {0};
    const int local_ok = read && hos_oot_coop_warp_local(c, actor, components, &local);

    /* The player's Ready: Link is placed at his spawn first, then the engine's own Ready runs with every capability proven. A Ready
       during a running duel is refused before anything moves. */
    int go_ready = 0;
    if (__atomic_exchange_n(&D.want_ready, 0, __ATOMIC_ACQ_REL)) {
        AcquireSRWLockExclusive(&D.lock);
        const int state = D.pvp.has ? (int)D.pvp.duel.state : COOP_DUEL_OFF, waiting = D.pvp.has && D.pvp.duel.ready[D.pvp.duel.context.self];
        ReleaseSRWLockExclusive(&D.lock);
        if (state == COOP_DUEL_COUNTDOWN || state == COOP_DUEL_ACTIVE || state == COOP_DUEL_SETTLING || waiting)
            hos_log("coop: duel: Ready refused: a duel is already running or this player is already ready");
        else if (!D.terms_ok) hos_log("coop: duel: Ready refused: the room's duel terms are not available now");
        else if (!power) hos_log("coop: duel: Ready refused: swing your sword once so the game can read its native damage");
        else if (n.guard < 0 || n.invulnerable < 0) hos_log("coop: duel: Ready refused: the native shield or invulnerability reading is not available");
        else if (strcmp(map, D.terms.arena.map))   /* the descriptor is for one map: the placement is position only, in whatever map Link is in */
            hos_log("coop: duel: Ready refused: Link is in the map '%s' and the arena is in '%s'; no fight started", map[0] ? map : "(none)", D.terms.arena.map);
        else if (unplaceable(read, local_ok, &local)) hos_log("coop: duel: Ready refused: Link cannot be placed now: %s", unplaceable(read, local_ok, &local));
        else D.arm = 1, D.arm_at = now;
    }
    if (D.arm && D.terms_ok && local_ok && read) {
        const float *spawn = D.terms.arena.spawn[D.self];
        const float dx = n.pos[0] - spawn[0], dz = n.pos[2] - spawn[2], dy = n.pos[1] - spawn[1];
        const int at_spawn = hypotf(dx, dz) * 1000.0f <= (float)SPAWN_TOLERANCE_MM && fabsf(dy) <= 1.0f;
        if (D.arm == 1) {
            if (!at_spawn && !hos_oot_coop_warp_place(c, components, spawn)) {
                hos_log("coop: duel: Ready refused: the game would not place Link at the arena spawn");
                D.arm = 0;
            } else D.arm = 2, D.arm_at = now, D.settled_at = 0;
        } else if (D.arm == 2) {
            if (at_spawn && !D.settled_at) D.settled_at = now;
            if (!at_spawn) D.settled_at = 0;
            if (D.settled_at && now - D.settled_at >= SETTLE_MS) D.placed = 1, go_ready = 1;
            else if (now - D.arm_at >= PLACE_TIMEOUT_MS) {
                hos_log("coop: duel: Ready refused: Link did not settle at the arena spawn in %d ms", PLACE_TIMEOUT_MS);
                D.arm = 0;
            }
        }
    } else if (D.arm) {
        arm_lost(read);
        D.arm = 0;
    }

    /* The game's play flag is the host's gate (host/oot_coop.c): it goes off when the game's play clock has not ticked for 2.5 s and on at the next
       tick, so a game that stalled that long closes it for a moment (pvp2-f-02: one update with the flag off ended a round). Like the other reads it
       is held PLAYING_HOLD_MS after it was last on and said; a flag off for longer is a real pause. An event or a load is read directly below and is
       never held. */
    const int flag = hos_oot_coop_playing();
    if (flag) {
        if (D.play_lost_logged) hos_log("coop: duel: the game's play flag is on again after %llu ms", (unsigned long long)(now - D.play_lost_at));
        D.play_at = now, D.play_lost_at = 0, D.play_lost_logged = 0;
    } else {
        if (!D.play_lost_at) D.play_lost_at = now;
        if (duel_live() && (!D.play_lost_logged || now - D.play_say_at >= 1000)) {
            D.play_say_at = now, D.play_lost_logged = 1;
            hos_log("coop: duel: the game's play flag is off: its play clock has not ticked lately (%llu ms since it was last on; the flag is kept for %d ms)",
                    (unsigned long long)(D.play_at ? now - D.play_at : 0), PLAYING_HOLD_MS);
        }
    }
    const int playing = flag || (D.play_at && now - D.play_at < PLAYING_HOLD_MS);

    /* the engine's context: receiver-owned facts only */
    CoopDuelContext ctx = {0};
    ctx.enabled = 1, ctx.diagnostic = 1;
    ctx.joined = D.view.state == COOP_JOINED;
    ctx.accepted = D.offer.token != 0 && peer_id > 0 && (D.members & (1u << peer_id)) != 0;
    ctx.temporary = coop_profile_active();
    ctx.menu_or_chat = rx_option(HOS_OPT_CHAT_FOCUS, 0) || rx_option(1, 0);
    ctx.playing = playing && local_ok && !local.event && !local.loading;
    ctx.self = D.terms_ok ? D.self : D.pvp.duel.context.self;
    ctx.offer = D.offer.token, ctx.epoch = D.offer.rules.epoch;
    ctx.save_generation = D.gen[0], ctx.area_generation = D.gen[1], ctx.kit_generation = D.gen[2];
    ctx.sampled_ms = now;
    const CoopArena *arena = D.terms_ok ? &D.terms.arena : &D.pvp.duel.terms.arena;
    const int arena_known = D.terms_ok || D.pvp.has;
    ctx.capabilities = D.fns ? COOP_DUEL_CAP_BUILD : 0;
    if (ctx.temporary) ctx.capabilities |= COOP_DUEL_CAP_COPY;
    if (D.kit) ctx.capabilities |= COOP_DUEL_CAP_KIT;
    if (D.placed && arena_known && read && coop_arena_contains(arena, n.pos)) ctx.capabilities |= COOP_DUEL_CAP_SPAWN;
    if (arena_known && arena->environment == COOP_ARENA_CLEAR) ctx.capabilities |= COOP_DUEL_CAP_ENVIRONMENT;
    if (contact) ctx.capabilities |= COOP_DUEL_CAP_CONTACT;
    if (power && units) ctx.capabilities |= COOP_DUEL_CAP_DAMAGE;
    if (read && n.guard >= 0 && n.invulnerable >= 0) ctx.capabilities |= COOP_DUEL_CAP_SHIELD;

    CoopPvpFrame f;
    memset(&f, 0, sizeof f);
    f.now_ms = now, f.peer_valid = peer_ok;
    if (peer_ok) f.local.peer = peer;
    if (read) {
        memcpy(f.local.self_pos, n.pos, sizeof n.pos);
        f.local.self_yaw = n.yaw, f.local.self_adult = n.adult;
        f.local.guard = n.guard, f.local.invulnerable = n.invulnerable;
    } else f.local.guard = f.local.invulnerable = -1;
    f.local.native_units = power ? units : 0;
    f.local.kit_sword = arena_known && arena->age ? COOP_SWORD_MASTER : COOP_SWORD_KOKIRI;
    f.local.tune = D.tune;

    CoopPvpMsg out[COOP_PVP_OUT];
    char notes[COOP_PVP_NOTES][COOP_PVP_NOTE];
    unsigned nout, nnote;
    int peer_member = peer_id, pending_ready = 0;
    AcquireSRWLockExclusive(&D.lock);
    if (__atomic_exchange_n(&D.want_cancel, 0, __ATOMIC_ACQ_REL)) {
        coop_pvp_cancel(&D.pvp, &ctx, now);
        D.arm = 0, D.placed = 0;
    }
    if (go_ready) {   /* Link stands at his spawn: the Ready itself, with the spawn capability proven */
        const int why = coop_pvp_ready(&D.pvp, &ctx, now);
        if (why) {
            char facts[240];
            context_facts(&ctx, facts, sizeof facts);
            hos_log("coop: duel: Ready refused: %s (%s)", coop_duel_reason(why, ctx.capabilities), facts);
        }
        else pending_ready = 1;
        D.arm = 0;
    }
    coop_pvp_frame(&D.pvp, &ctx, &f);
    if (D.pvp.has && (D.pvp.duel.state == COOP_DUEL_FINISHED || D.pvp.duel.state == COOP_DUEL_INTERRUPTED)) D.placed = 0;
    const int interrupted = D.pvp.has && D.pvp.duel.state == COOP_DUEL_INTERRUPTED && D.pvp.duel.terms.id != D.interrupt_id;
    if (interrupted) D.interrupt_id = D.pvp.duel.terms.id;
    if (D.pvp.has && D.pvp.duel.state > COOP_DUEL_PREVIEW) peer_member = D.pvp.duel.terms.member[1 - D.pvp.duel.context.self];
    nout = coop_pvp_take_out(&D.pvp, out, COOP_PVP_OUT);
    nnote = coop_pvp_take_notes(&D.pvp, notes, COOP_PVP_NOTES);
    ReleaseSRWLockExclusive(&D.lock);
    if (pending_ready) hos_log("coop: duel: Ready sent (Link stands at his spawn; swing power %u quarter hearts)", units);
    if (interrupted) {   /* the engine's reason is one sentence for several facts: the facts it judged are the line */
        char facts[240];
        context_facts(&ctx, facts, sizeof facts);
        hos_log("coop: duel: interrupted with: %s; the other player's body: %s; native power %u (owner actor %u, Link %u, sword %u)", facts,
                peer_ok ? "readable" : peer_why, power ? units : 0, owner, n.link_id, n.sword_id);
        hos_log("coop: duel: interrupted, the parts of playing: the game's flag %d, Link read %d, map and event read %d (event %d, loading %d)",
                flag, read, local_ok, local.event, local.loading);
    }
    for (unsigned i = 0; i < nnote; i++) hos_log("%s", notes[i]);
    if (nout && peer_member > 0) send_out(out, nout, peer_member, now);
    if (D.retry_n) retry_sends(now);
    hud(now);
    if (D.trace && now - D.trace_at >= TRACE_MS) {
        D.trace_at = now;
        hos_log("coop: duel: trace: link %.2f %.2f %.2f yaw %.0f guard %d invulnerable %d power %u (actors %u/%u) | peer %s %.2f %.2f %.2f yaw %.0f %s %.1f age %llu | caps %x state %d",
                (double)n.pos[0], (double)n.pos[1], (double)n.pos[2], (double)n.yaw * 57.29578, n.guard, n.invulnerable, power ? units : 0,
                n.link_id, n.sword_id,
                peer_ok ? "shown" : "none", (double)peer.pos[0], (double)peer.pos[1], (double)peer.pos[2], (double)peer.yaw * 57.29578,
                peer_ok && peer.nslots ? peer.slot[0].node : "-", peer_ok && peer.nslots ? (double)peer.slot[0].frame : 0.0,
                (unsigned long long)age, ctx.capabilities, D.pvp.has ? D.pvp.duel.state : -1);
    }
    ReleaseSRWLockExclusive(&D.update);
}
