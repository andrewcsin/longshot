/* (longshot) Co-op's down but not out, the game side (host/coop_downed_room.h decides; docs/coop.md, "Down but not out", says what it is for
   and what it asks of the players).

   What it reads: Link's Life component, the object at [[actor+0x270]+0x2b8] whose +0x18 is the actor (function map: Actor_GetLifeComponent), its life
   cell (the value object at +0x1c10, the quarter hearts at +8 of it, the word host/oot_coop_hits.c's Life hook asks the policy about) and its maximum (the
   cell at +0x1c18, used only when it reads like quarter hearts), Link's place (+0x31c of the actor, the place host/oot_coop_world.c reads), the map's
   name and whether an event plays (as host/oot_coop_clock.c reads them), and what the other players' presence says of each member (a map, a Link in it or
   loading, and where it stands: host/oot_coop_players.c). What it writes: Link's life cell, never beyond what the engine asked (a revive, a respawn, the
   life put back at a quarter heart, the 0 that lets the game's own death run), through the gameplay owner's DOWNED writer (the durable capability: the life goes into the save, so
   only on a normal save the room accepted in full, never on a temporary copy; the temporary capability is Go to friend's and needs rule 64),
   on Link's own update; and the pad the game reads (host/nn_hid.c npad_states), through one hook that is two loads while the layer is off.

   The guard. The one Life policy slot (host/oot_coop_hits.c) is the shared world's dispatcher (host/oot_coop_world.c); it asks hos_oot_coop_downed_life
   first. When the request is a loss on Link's own life cell the engine's guard (coop_downed_life_guard_step) answers: a lethal hit while a teammate
   stands leaves a quarter heart and the next Link update downs him; a downed Link, or one just revived, loses nothing. Everything else is the world's.
   The guard is live only while the maker's rule 56 is on, the room is accepted and the Life hook is bound, so a room without the rule, a build without
   the hook and a lone player keep the game's own death.

   Where it runs. Link's own update (host/hos_main.c hos_oot_lift_player, under the debug tools' lock) reads, asks the room layer and applies what it says;
   the receive handler runs on the co-op thread and only puts what arrived into the room layer, under its lock, for a member whose current accepted
   session holds a ticket. Co-op off, or no save being played, and the layer on nothing: two reads and a return.

   Switches (test only). HOS_COOP_TEST_DOWN=<n>: at Link's n-th update with a friend standing (the updates are counted only while the guard stands), once, a lethal hit as the
   Life step takes it, through the guard (so the player goes down; a lone game never counts). HOS_COOP_TEST_HOLD=1: this game counts A as held (a game with no controller reviving a downed
   friend beside it).

   Credit: the engine's rules are translated from daurosk/oot-remake-multiplayer (host/coop_downed.h names the files); this file is Longshot's own. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_downed_room.h"
#include "oot_coop.h"
#include "oot_coop_hits.h"
#include "oot_coop_warp.h"
#include "oot_coop_downed_hud.h"
#ifndef LONGSHOT_ENV_H   /* (env_value_off: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

int hos_oot_current_map(char *out, size_t cap);   /* (hos_main.c: Sequence_CurrentBanc, read every 250 ms in Link's update) */

#define DOWNED_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"

enum {
    A_PARTS = 0x270, A_POS = 0x31c, PARTS_LIFE = 0x2b8, LIFE_OWNER = 0x18, LIFE_CELL = 0x1c10, LIFE_MAX_CELL = 0x1c18, CELL_VALUE = 8,
    CONSENT_MS = 250, DENY_MS = 1000, FRESH_MS = 5000, WRITE_RETRY_MS = 3000, STATUS_MS = 10000, POSE_HOLD_MS = 1500,
    MOVE_TRY_MS = 3000, MOVE_KEEP_MS = 250, MOVE_FAIL_MS = 2000, MOVE_NEAR_SQ = 4,   /* the respawn's move: the owner may be busy this long; Link is read this long after the placement, and given up on after this; near is within 2 m */
    TRAVEL_FAIL_MS = 15000, TRAVEL_GAP_MS = 400, TRAVEL_SETTLE_MS = 750,   /* the respawn at the own map's entrance: given up on after this; Link's updates stopped this long means the map reloaded; no event and no loading this long after, and it is done */
    CAM_FRESH_MS = 250,   /* the spectator camera is the game's own again when no frame has set it for this long */
    MAX_PLAUSIBLE_MIN = 12, MAX_PLAUSIBLE_MAX = 80   /* a maximum in quarter hearts: three hearts to twenty */
};

enum { DW_LIFE, DW_PLACE, DW_TRAVEL };
_Static_assert((int)COOP_MAX_MEMBERS == (int)OOT_HUD_MEMBERS, "the HUD's names table has a row for every member of a room");
typedef struct { uint64_t cell; uint32_t life; int op; float pos[3]; int dest; } DownedWrite;   /* op DW_LIFE writes `life` to `cell`; DW_PLACE puts Link at `pos`; DW_TRAVEL asks the map change to destination `dest` */
typedef struct { uint64_t at; float position[3], yaw; char scene[COOP_POS_TEXT + 1]; } HeldPlace;
typedef struct { Ctx *c; uint64_t actor; } DownedGame;

static struct {
    SRWLOCK lock, game_lock;       /* the room layer's (game thread and co-op thread); one update at a time */
    CoopDownedRoom room;
    int on;                        /* the layer runs on this build (atomic) */
    int live;                      /* the layer is on now: rule 56 signed, the room accepted (atomic; the co-op thread and the pad read it) */
    uint64_t cell;                 /* Link's life cell, 0 when unknown (atomic; the Life policy reads it on guest workers) */
    int pad_mode, raw_a;           /* the pad mode of the last frame, and A as the player holds it (atomic) */
    int consent, self, was_playing, guard_on, guard_bound, trace, test_hold, test_down_at, test_down_updates;
    uint64_t consent_at, deny_since, status_at, write_since, loading_since[COOP_MAX_MEMBERS + 1];
    uint32_t pending_life, shown_was;
    HeldPlace held[COOP_MAX_MEMBERS + 1];   /* each member's last place read, for a moment */
    struct { int phase, answer, dest, reloaded; uint8_t member; float target[3]; uint64_t since, busy_at, last_at, actor0; } mv;   /* the respawn's move (move_start: beside a member; entrance_start: the own map's entrance) */
    int entrance_dest;             /* the destination of Link's own map while spectating, -1 when it has none (entrance_dest) */
    SRWLOCK cam_lock;              /* the spectator camera: set on Link's update, read by the view hook, maybe on another worker thread of the game */
    struct { int on; uint8_t member; uint64_t at; double eye[3], target[3]; } cam;
    uint8_t cam_logged;            /* the member the camera was last said to follow (0 none) */
    int pending, active, last_state, last_reviver;
    uint64_t last_left_us;         /* the bleed-out time left, as this game's last frame said (atomic) */
    uint8_t last_target, last_holding;
    CoopDownedRules rules;         /* the signed rules, as the last consent read them */
} D = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT, .cam_lock = SRWLOCK_INIT};
static char hud_names[OOT_HUD_MEMBERS + 1][32];   /* each member's name by number, read with the consent: the HUD's captions (game thread only; a table of its own, so a number past the end is caught as the overflow it is) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static uint64_t rd64(Ctx *c, uint64_t a) { return rd_ok(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t rd32(Ctx *c, uint64_t a) { return rd_ok(a, 4) ? (uint32_t)recomp_load32(c, a) : 0; }
static float rdf(Ctx *c, uint64_t a) {
    const uint32_t u = rd32(c, a);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

typedef struct {
    uint64_t cell;
    int32_t life;
    int has_max;
    int32_t max;
} LinkLife;

/* Link's life cell, its quarter hearts and, when the maximum cell reads like quarter hearts, that: 0 when any link of the chain is not readable or the Life
   component is not Link's. */
static int read_life(Ctx *c, uint64_t actor, LinkLife *out) {
    const uint64_t parts = rd64(c, actor + A_PARTS), life = parts ? rd64(c, parts + PARTS_LIFE) : 0;
    if (!life || !rd_ok(life, LIFE_MAX_CELL + 8) || rd64(c, life + LIFE_OWNER) != actor) return 0;
    const uint64_t value = rd64(c, life + LIFE_CELL), top = rd64(c, life + LIFE_MAX_CELL);
    if (!value || !rd_ok(value + CELL_VALUE, 4)) return 0;
    out->cell = value + CELL_VALUE;
    out->life = (int32_t)recomp_load32(c, out->cell);
    out->has_max = 0, out->max = 0;
    if (top && rd_ok(top + CELL_VALUE, 4)) {
        const int32_t m = (int32_t)recomp_load32(c, top + CELL_VALUE);
        if (m >= MAX_PLAUSIBLE_MIN && m <= MAX_PLAUSIBLE_MAX && m % 4 == 0) out->has_max = 1, out->max = m;
    }
    return 1;
}

/* Called under the gameplay owner's lock (hos_oot_coop_gameplay_dispatch), on Link's update: the last look before the game is written. A game being played,
   and the cell is still Link's. */
static int place_link(const DownedGame *g, const float pos[3]) {
    const uint64_t parts = rd64(g->c, g->actor + A_PARTS);
    OotCoopWarpLocal local;
    return parts && hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && hos_oot_coop_warp_place(g->c, parts, pos);
}
static int travel_link(const DownedGame *g, int dest) {
    const uint64_t parts = rd64(g->c, g->actor + A_PARTS);
    OotCoopWarpLocal local;
    return parts && hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && !local.travelling && hos_oot_coop_warp_travel(g->c, g->actor, dest);
}
static int downed_write(void *game, const void *payload) {
    const DownedWrite *w = payload;
    const DownedGame *g = game;
    if (w->op == DW_TRAVEL) return g && g->c && hos_oot_coop_playing() && travel_link(g, w->dest);
    if (w->op == DW_PLACE) return g && g->c && hos_oot_coop_playing() && place_link(g, w->pos);
    LinkLife now;
    if (!g || !g->c || !hos_oot_coop_playing() || !read_life(g->c, g->actor, &now) || now.cell != w->cell) return 0;
    recomp_store32(g->c, w->cell, w->life);
    return 1;
}

static void log_state(const CoopDownedRoomOut *o, int32_t life) {
    if ((int)o->frame.state != D.last_state) {
        static const char *const name[] = {"up", "down", "out", "watching"};
        hos_log("coop: downed: this player is now %s (life %d quarter hearts, bleed-out %llu ms left)", o->frame.state < 4 ? name[o->frame.state] : "?", (int)life,
                (unsigned long long)(o->frame.left_us / 1000));
        D.last_state = (int)o->frame.state;
    }
    if (o->revive_target != D.last_target || o->revive_holding != D.last_holding) {
        if (o->revive_holding) hos_log("coop: downed: holding A beside member %u", o->revive_target);
        else if (D.last_holding) hos_log("coop: downed: let go of member %u", D.last_target);
        D.last_target = o->revive_target, D.last_holding = (uint8_t)o->revive_holding;
    }
    if (o->frame.reviver != D.last_reviver) {
        if (o->frame.reviver) hos_log("coop: downed: member %u is reviving this player", o->frame.reviver);
        D.last_reviver = o->frame.reviver;
    }
}

/* The maker's signed rule 56 is 1, this player accepted the room (the DOWNED writer holds the durable capability): read at most four times a second. A
   moment in which the owner is busy is not a revocation: the layer drops only after DENY_MS of refusals. */
static void refresh_consent(uint64_t now) {
    if (D.consent_at && now - D.consent_at < CONSENT_MS) return;
    D.consent_at = now;
    CoopOffer offer;
    CoopGameplayTicket ticket;
    CoopDownedRules rules = {0};
    int ok = hos_oot_coop_offer(&offer) && offer.accepted && (rules = coop_downed_room_rules(&offer.rules)).on &&
             hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket);
    if (ok) {
        CoopView view;
        coop_view_get(&view);
        memset(hud_names, 0, sizeof hud_names);
        for (int i = 0; i < view.n && i < COOP_MAX_MEMBERS; i++)
            if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf(hud_names[view.member[i].id], sizeof hud_names[0], "%s", view.member[i].name);
        D.self = view.state == COOP_JOINED ? view.self : 0;
        ok = D.self != 0;
        D.deny_since = 0;
    } else if (!D.deny_since) {
        D.deny_since = now;
    }
    if (!ok && D.consent && now - D.deny_since < DENY_MS) return;
    if (ok != D.consent)
        hos_log("coop: downed: down but not out is %s", ok ? "on: the maker signed rule 56 with 1 and the room is accepted; a lethal hit while a friend stands downs the player" :
                                                          "off: the rule is not signed with 1, or the room is not accepted");
    D.consent = ok;
    if (ok) D.rules = rules;
}

static void send_to_members(const CoopDownedSend *s) {
    if (s->to) {
        coop_send_to(s->to, COOP_K_DOWNED, s->bytes, s->n);
        return;
    }
    const uint32_t shown = hos_oot_coop_shown();
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if ((shown >> id & 1) && id != D.self) coop_send_to(id, COOP_K_DOWNED, s->bytes, s->n);
}

/* The members as the presence layer shows them: heard in the last FRESH_MS, a Link in a map or loading (a save is played and Link stands in none),
   how long it has been loading, and where it stands when its pose is readable. */
static size_t members_of(uint64_t now, CoopDownedMember *out) {
    size_t n = 0;
    const uint32_t shown = hos_oot_coop_shown();
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (id == D.self || !(shown >> id & 1)) {
            D.loading_since[id] = 0;
            continue;
        }
        CoopDownedMember *m = &out[n++];
        memset(m, 0, sizeof *m);
        m->number = (uint8_t)id;
        char area[COOP_POS_TEXT + 1];
        uint8_t flags = 0;
        uint64_t age = 0;
        const int heard = hos_oot_coop_players_last(id, area, &flags, &age) && age < FRESH_MS;
        m->in_game = heard && (flags & COOP_POS_IN_WORLD) != 0;
        m->loading = heard && (flags & COOP_POS_LOADED) && !(flags & COOP_POS_IN_WORLD);
        if (m->loading) {
            if (!D.loading_since[id]) D.loading_since[id] = now;
            m->loading_us = (now - D.loading_since[id]) * 1000;
        } else {
            D.loading_since[id] = 0;
        }
        CoopPos pose;
        if (m->in_game && hos_oot_coop_players_snapshot(id, &pose, &age) && age < FRESH_MS && (pose.flags & COOP_POS_IN_WORLD) && !(pose.flags & COOP_POS_SLOW) && pose.area[0]) {
            m->has_position = 1;
            memcpy(m->position, pose.pos, sizeof m->position);
            memcpy(m->scene, pose.area, sizeof m->scene);
            D.held[id].at = now;
            D.held[id].yaw = pose.yaw;
            memcpy(D.held[id].position, pose.pos, sizeof D.held[id].position);
            memcpy(D.held[id].scene, pose.area, sizeof D.held[id].scene);
        } else if (m->in_game && D.held[id].at && now - D.held[id].at < POSE_HOLD_MS) {
            /* (the presence layer's snapshot is tried, never waited for: a busy lock must not make a friend who lies beside us vanish for a frame, which lets go of the hold) */
            m->has_position = 1;
            memcpy(m->position, D.held[id].position, sizeof m->position);
            memcpy(m->scene, D.held[id].scene, sizeof m->scene);
        } else if (heard) {
            memcpy(m->scene, area, sizeof m->scene);
        }
    }
    return n;
}

/* HOS_COOP_TEST_DOWN: a lethal hit as the Life step takes it: the policy's answer (the guard) of a loss of all the life, written as the game would. */
static void test_down(Ctx *c, const LinkLife *ll) {
    const int32_t take = coop_downed_life_guard_step(coop_downed_room_guard(&D.room), ll->life, ll->life);
    recomp_store32(c, ll->cell, (uint32_t)(ll->life - take));
    hos_log("coop: test: HOS_COOP_TEST_DOWN: a lethal hit at Link's update %d: life %d -> %d (the guard left %d)", D.test_down_updates, (int)ll->life, (int)(ll->life - take),
            (int)(ll->life - take));
}

/* The respawn's move beside a member (the engine's move_beside, asked once; it then polls `moved` until DONE, FAILED or 20 s). Link is placed 1.25 m from the member along its
   heading and 0.1 m up, as Go to friend places a traveller (host/oot_coop_warp.c), but through the DOWNED writer, so the room's rule 64 does not gate it, and only in the map Link is
   in. A failed move leaves the engine to ask for the entrance of Link's own map (entrance_start), and after that to get him up where he lies. The answer comes in a later frame: DONE once Link reads near the place,
   FAILED when no fresh precise place of the member is known in this map, the game refuses, Link is not near the place MOVE_FAIL_MS after it was made, or the owner stays busy MOVE_TRY_MS. */
enum { MV_NONE, MV_PLACE, MV_CHECK, MV_TRAVEL, MV_RELOAD };

static void move_fail(const char *why) {
    if (D.mv.member) hos_log("coop: downed: the move beside member %u failed: %s", D.mv.member, why);
    else hos_log("coop: downed: the move to the entrance of this player's own map failed: %s", why);
    D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_FAILED;
}

static void move_start(const CoopDownedRoomIn *in, uint8_t number, uint64_t now) {
    memset(&D.mv, 0, sizeof D.mv);
    D.mv.member = number;
    hos_log("coop: downed: the respawn moves this player beside member %u", number);
    if (number < 1 || number > COOP_MAX_MEMBERS) {
        move_fail("not a member");
        return;
    }
    const HeldPlace *h = &D.held[number];
    if (!h->at || now - h->at >= POSE_HOLD_MS) {
        move_fail("no place of that member is known");
        return;
    }
    if (strcmp(h->scene, in->scene)) {
        move_fail("it is in another map");
        return;
    }
    if (!isfinite(h->yaw)) {
        move_fail("its heading is not readable");
        return;
    }
    D.mv.target[0] = h->position[0] + 1.25f * cosf(h->yaw);
    D.mv.target[1] = h->position[1] + 0.1f;
    D.mv.target[2] = h->position[2] - 1.25f * sinf(h->yaw);
    D.mv.phase = MV_PLACE, D.mv.since = now;
}

/* The respawn at the entrance of Link's own map (the engine's move_entrance, asked after the move beside a friend failed: no friend in this map, no place of his, a refusal). The entrance is the
   start position of the destination whose map is Link's own map and age in the host's list (host/hos_main.c: the Go to friend layer proved two, Kokiri Forest and Hyrule Field; any other map has
   none and Link gets up where he lies), reached by the game's own map change, whose arrival event puts him there. Through the DOWNED writer, so rule 64 does not gate it. Link's updates stop during
   the load: it counts as reloaded when his actor changed or two updates were TRAVEL_GAP_MS apart, and it is done when no event, no load and no travel has been seen for TRAVEL_SETTLE_MS after that. */
static int entrance_dest(Ctx *c, uint64_t actor, const char *scene) {
    const uint64_t parts = rd64(c, actor + A_PARTS);
    OotCoopWarpLocal local;
    if (!parts || !hos_oot_coop_warp_local(c, actor, parts, &local)) return -1;
    return hos_oot_coop_warp_destination(scene, local.child);
}

static void entrance_start(uint64_t now) {
    memset(&D.mv, 0, sizeof D.mv);
    D.mv.dest = D.entrance_dest;
    hos_log("coop: downed: the respawn moves this player to the entrance of his own map");
    D.mv.phase = MV_TRAVEL, D.mv.since = now;
}

static void travel_step(Ctx *c, uint64_t actor, uint64_t now) {
    if (D.mv.phase == MV_TRAVEL) {
        CoopGameplayTicket ticket;
        int result = -1;
        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {
            const DownedWrite w = {0, 0, DW_TRAVEL, {0, 0, 0}, D.mv.dest};
            const DownedGame g = {c, actor};
            result = hos_oot_coop_gameplay_dispatch(&ticket, &w, sizeof w, (void *)&g);
        }
        if (result == 1) D.mv.phase = MV_RELOAD, D.mv.since = D.mv.busy_at = D.mv.last_at = now, D.mv.actor0 = actor;
        else if (result == 0) move_fail("the game refused the map change");
        else if (now - D.mv.since >= MOVE_TRY_MS) move_fail("the owner was busy");
        return;
    }
    if (actor != D.mv.actor0 || now - D.mv.last_at >= TRAVEL_GAP_MS) D.mv.reloaded = 1;
    D.mv.last_at = now;
    const uint64_t parts = rd64(c, actor + A_PARTS);
    OotCoopWarpLocal local;
    if (!parts || !hos_oot_coop_warp_local(c, actor, parts, &local) || local.event || local.loading || !local.safe || local.travelling) D.mv.busy_at = now;
    if (D.mv.reloaded && now - D.mv.busy_at >= TRAVEL_SETTLE_MS) {
        hos_log("coop: downed: back at the entrance of this player's own map");
        D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_DONE;
    } else if (now - D.mv.since >= TRAVEL_FAIL_MS) {
        move_fail("the map did not come back");
    }
}

static void move_step(Ctx *c, uint64_t actor, const CoopDownedRoomIn *in, uint64_t now) {
    if (D.mv.phase == MV_NONE) return;
    if (D.mv.phase == MV_TRAVEL || D.mv.phase == MV_RELOAD) {
        travel_step(c, actor, now);
        return;
    }
    if (D.mv.phase == MV_PLACE) {
        CoopGameplayTicket ticket;
        int result = -1;
        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {
            const DownedWrite w = {0, 0, DW_PLACE, {D.mv.target[0], D.mv.target[1], D.mv.target[2]}, 0};
            const DownedGame g = {c, actor};
            result = hos_oot_coop_gameplay_dispatch(&ticket, &w, sizeof w, (void *)&g);
        }
        if (result == 1) D.mv.phase = MV_CHECK, D.mv.since = now;
        else if (result == 0) move_fail("the game refused the placement");
        else if (now - D.mv.since >= MOVE_TRY_MS) move_fail("the owner was busy");   /* (-1: busy this frame, or no ticket: the same placement comes again) */
        return;
    }
    if (now - D.mv.since < MOVE_KEEP_MS) return;
    float d2 = 0;
    for (int i = 0; i < 3; i++) d2 += (in->position[i] - D.mv.target[i]) * (in->position[i] - D.mv.target[i]);
    if (isfinite(d2) && d2 <= MOVE_NEAR_SQ) {
        hos_log("coop: downed: placed beside member %u", D.mv.member);
        D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_DONE;
    } else if (now - D.mv.since >= MOVE_FAIL_MS) {
        move_fail("the game did not keep the place");
    }
}

/* The spectator camera (down but not out): while this player watches a friend who is in this map with a place read in the last 1.5 s, the gameplay view is a third-person look at
   that friend: the target his chest (1 m up), the eye 2.5 m behind him along his heading and 1.5 m up (host/hos_main.c hos_oot_free_view makes the matrix: host/oot_spectator_view.h). The eye is kept near
   because nothing here casts a ray against the game's geometry (no row of the function map says where its physics world is or how a cast is asked: docs/coop.md says so): in a small room a far eye sat behind a pillar. Nothing
   else turns it on: not watching, a friend in another map or with no fresh place, and the camera is the game's own. */
static void camera_set(const CoopDownedRoomOut *out, uint64_t now) {
    const uint8_t who = out->camera_here ? out->camera_watching : 0;   /* (the engine says 0 or a member number, 1 to COOP_MAX_MEMBERS, and `here` only for one in this map with a place; held[0] is never read) */
    const HeldPlace *h = &D.held[who];
    const int on = who && isfinite(h->yaw);   /* (a member who is watched and here has a place read in the last 1.5 s: members_of says so, the engine's `here` repeats it) */
    double eye[3] = {0, 0, 0}, target[3] = {0, 0, 0};
    if (on) {
        for (int i = 0; i < 3; i++) target[i] = h->position[i];
        target[1] += 1.0;
        eye[0] = target[0] - 2.5 * cos(h->yaw), eye[1] = target[1] + 1.5, eye[2] = target[2] + 2.5 * sin(h->yaw);
    }
    AcquireSRWLockExclusive(&D.cam_lock);
    D.cam.on = on, D.cam.member = on ? who : 0, D.cam.at = now;
    memcpy(D.cam.eye, eye, sizeof eye), memcpy(D.cam.target, target, sizeof target);
    ReleaseSRWLockExclusive(&D.cam_lock);
    if (D.cam.member != D.cam_logged) {
        if (D.cam.member) hos_log("coop: downed: the camera follows member %u", D.cam.member);
        else hos_log("coop: downed: the camera is back on this player's Link");
        D.cam_logged = D.cam.member;
    }
}

/* The gameplay view's matrix (host/hos_main.c hos_oot_free_view, on a worker thread of the game): 1 with the eye and the target while this player watches a friend whose place is fresh
   (the frame that set them is not older than CAM_FRESH_MS), else 0 and the game's own camera. */
int hos_oot_coop_downed_camera(double eye[3], double target[3]) {
    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE)) return 0;
    AcquireSRWLockExclusive(&D.cam_lock);
    const int ok = D.cam.on && coop_now_ms() - D.cam.at < CAM_FRESH_MS;
    if (ok) memcpy(eye, D.cam.eye, sizeof D.cam.eye), memcpy(target, D.cam.target, sizeof D.cam.target);
    ReleaseSRWLockExclusive(&D.cam_lock);
    return ok;
}

static void update(Ctx *c, uint64_t actor) {
    const uint64_t now = coop_now_ms();
    const int playing = hos_oot_coop_playing();
    if (playing || (D.consent && D.was_playing)) refresh_consent(now);
    const int enabled = D.consent;
    __atomic_store_n(&D.live, enabled, __ATOMIC_RELEASE);
    if (enabled != D.guard_on) {
        D.guard_bound = hos_oot_hits_guard_on(enabled);
        D.guard_on = enabled;
        if (enabled && !D.guard_bound) hos_log("coop: downed: the Life policy slot is not bound: a lethal hit cannot be held back, so no player goes down (the rest of the layer runs)");
    }
    LinkLife ll;
    const int has = enabled && playing && read_life(c, actor, &ll);
    __atomic_store_n(&D.cell, has ? ll.cell : 0, __ATOMIC_RELEASE);
    /* (HOS_COOP_TEST_DOWN counts the updates in which the guard stands, that is while a friend is up: a lone game would only die, and the other game of a pair is not there yet at its start) */
    if (has && D.test_down_at && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND && ++D.test_down_updates >= D.test_down_at)
        D.test_down_at = 0, test_down(c, &ll), ll.life = (int32_t)recomp_load32(c, ll.cell);
    if (!enabled && !D.active) {   /* (not on, and nothing left to put away) */
        oot_coop_downed_hud_publish(NULL);
        D.was_playing = playing;
        return;
    }

    CoopDownedRoomIn in;
    memset(&in, 0, sizeof in);
    in.now_us = now * 1000, in.self = (uint8_t)D.self, in.connected = enabled, in.rules = D.rules;
    in.guard_live = enabled && D.guard_bound && has;
    in.has_life = has, in.life = has ? ll.life : 0, in.has_max_life = has && ll.has_max, in.max_life = has ? ll.max : 0;
    in.able = !hos_oot_coop_warp_event(c);   /* (no Link to read, which is what not playing is, is already no hold: the room layer needs a life) */
    in.button = __atomic_load_n(&D.raw_a, __ATOMIC_RELAXED) || D.test_hold;
    if (has) {
        for (int i = 0; i < 3; i++) in.position[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
        hos_oot_current_map(in.scene, sizeof in.scene);
    }
    CoopDownedMember members[COOP_MAX_MEMBERS];
    in.members = members;
    in.members_n = enabled ? members_of(now, members) : 0;
    in.move_beside_takes = has;   /* (placed in this map: a failed placement leaves the engine to ask for the entrance of Link's own map, and after that to get him up where he lies) */
    D.entrance_dest = has && D.last_state == COOP_DOWNED_STATE_SPECTATING ? entrance_dest(c, actor, in.scene) : -1;
    in.move_entrance_takes = D.entrance_dest >= 0;
    in.moved = (CoopDownedMoved)D.mv.answer, D.mv.answer = COOP_DOWNED_MOVED_NONE;
    const uint32_t shown = enabled ? hos_oot_coop_shown() : 0;

    CoopDownedRoomOut out;
    AcquireSRWLockExclusive(&D.lock);
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if ((D.shown_was >> id & 1) && !(shown >> id & 1)) coop_downed_room_left(&D.room, (uint8_t)id);
        if (!(D.shown_was >> id & 1) && (shown >> id & 1)) coop_downed_room_joined(&D.room);
    }
    D.shown_was = shown;
    coop_downed_room_frame(&D.room, &in, &out);
    CoopDownedView target_view = {0};
    const int has_target_view = out.revive_target && coop_downed_room_view(&D.room, out.revive_target, in.now_us, &target_view);
    if (!enabled) coop_downed_room_reset(&D.room), memset(&D.mv, 0, sizeof D.mv);   /* (the frame that said so has put the guard and the state away) */
    ReleaseSRWLockExclusive(&D.lock);
    __atomic_store_n(&D.pad_mode, enabled ? (int)out.pad : (int)COOP_DOWNED_PADMODE_GAME, __ATOMIC_RELEASE);
    for (size_t i = 0; i < out.n_send; i++) send_to_members(&out.send[i]);
    if (out.move_beside) move_start(&in, out.move_beside, now);
    if (out.move_entrance && in.move_entrance_takes) entrance_start(now);
    move_step(c, actor, &in, now);
    camera_set(&out, now);

    if (out.has_write_life) D.pending = 1, D.pending_life = (uint32_t)out.write_life, D.write_since = now;
    if (D.pending && has) {
        CoopGameplayTicket ticket;
        int result = 0;
        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {
            const DownedWrite w = {ll.cell, D.pending_life, DW_LIFE, {0}, 0};
            const DownedGame g = {c, actor};
            result = hos_oot_coop_gameplay_dispatch(&ticket, &w, sizeof w, (void *)&g);
        }
        if (result == 1) {   /* (0: the owner or the game refused; -1: the owner was busy this frame: the same write comes again, until it is old) */
            hos_log("coop: downed: life written: %u quarter hearts", D.pending_life);
            D.pending = 0;
        }
    }
    if (D.pending && now - D.write_since >= WRITE_RETRY_MS) {
        hos_log("coop: downed: the life write was not taken for %d ms: dropped", WRITE_RETRY_MS);
        D.pending = 0;
    }
    __atomic_store_n(&D.last_left_us, out.frame.left_us, __ATOMIC_RELAXED);
    log_state(&out, in.life);
    {   /* (the screen's numbers: host/oot_coop_downed_hud.h; `live` needs the layer on, so a frame of a layer that has just gone off shows nothing and the early return above takes it back on every later update; a ring that is another member's help is not shown as ours) */
        OotCoopDownedHudIn hud;
        memset(&hud, 0, sizeof hud);
        hud.live = has;
        hud.state = (uint8_t)out.frame.state, hud.left_us = out.frame.left_us, hud.reviver = out.frame.reviver;
        hud.progress = (uint8_t)(out.frame.progress * 255.0f);   /* (the engine's ring is 0 to 1) */
        hud.watching = out.frame.watching, hud.revive_target = out.revive_target;
        hud.target_progress = has_target_view && target_view.reviver == D.self ? target_view.progress : 0;
        memcpy(hud.names, hud_names, sizeof hud.names);
        oot_coop_downed_hud_publish(&hud);
    }
    if (D.trace && enabled && playing && (!D.status_at || now - D.status_at >= STATUS_MS)) {
        hos_log("coop: downed: state %d, life %d, max %s, %zu members, pad mode %d, guard %d", (int)out.frame.state, (int)in.life,
                in.has_max_life ? "read" : "not plausible", in.members_n, (int)out.pad, (int)out.frame.guard);
        D.status_at = now;
    }
    D.active = enabled, D.was_playing = playing;
}

void hos_oot_coop_downed_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&D.on, __ATOMIC_ACQUIRE)) return;
    /* co-op off, the title screen, a load: nothing to read and nothing to say, until a save is played */
    if (!hos_oot_coop_playing() && !D.was_playing) return;
    if (!TryAcquireSRWLockExclusive(&D.game_lock)) return;
    update(c, actor);
    ReleaseSRWLockExclusive(&D.game_lock);
}

/* The Life policy's first question (host/oot_coop_world.c policy_before), on any guest worker: a loss on Link's own life cell is the guard's to answer. */
int hos_oot_coop_downed_life(const OotCoopLifeChange *ch, uint32_t *answer) {
    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || !ch->cell || ch->cell != __atomic_load_n(&D.cell, __ATOMIC_ACQUIRE)) return 0;
    const int64_t before = (int32_t)ch->before, wanted = (int32_t)ch->requested;
    if (before < 1 || wanted >= before) return 0;
    const int64_t sum = before - wanted;
    const int32_t take = coop_downed_life_guard_step(coop_downed_room_guard(&D.room), (int32_t)before, sum > INT32_MAX ? INT32_MAX : (int32_t)sum);
    *answer = (uint32_t)(before - take);
    return 1;
}

/* The pad as the game reads it (host/nn_hid.c npad_states, after the chat-focus filter): the player's A is kept for the reviver, and the pad mode of the
   last frame filters what the game gets. The bits are the Switch's: A is bit 0; the stick is left x, y, right x, y. Layer off: one load. */
void hos_oot_coop_downed_pad(uint64_t *buttons, int32_t stick[4]) {
    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&D.raw_a, (int)(*buttons & COOP_DOWNED_PAD_A), __ATOMIC_RELAXED);
    const CoopDownedPadMode mode = (CoopDownedPadMode)__atomic_load_n(&D.pad_mode, __ATOMIC_ACQUIRE);
    CoopDownedPad pad = {*buttons, {stick[0], stick[1], stick[2], stick[3]}};
    pad = coop_downed_room_pad(mode, &pad);
    *buttons = pad.buttons;
    for (int i = 0; i < 4; i++) stick[i] = pad.stick[i];
}

/* For the Co-op tab's players rows (host/coop_menu.c), from the menu's thread, never waiting: what member `id` last said of itself, or this game's own state for its own number.
   1 with *state (1 down, 2 out, 3 watching: the engine's numbers) and, while down, *left_s the seconds of bleed-out left (rounded up); 0 when the layer is off, the member is up or
   nothing was heard, or the layer's lock is busy this moment (the row keeps what it showed). */
int hos_oot_coop_downed_member(int id, uint8_t *state, uint32_t *left_s) {
    *state = 0, *left_s = 0;
    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || id < 1 || id > COOP_MAX_MEMBERS) return 0;
    uint64_t left_us = 0;
    uint8_t said = 0;
    if (id == D.self) {
        said = (uint8_t)__atomic_load_n(&D.last_state, __ATOMIC_RELAXED);
        left_us = __atomic_load_n(&D.last_left_us, __ATOMIC_RELAXED);
    } else {
        CoopDownedView v;
        if (!TryAcquireSRWLockExclusive(&D.lock)) return 0;
        coop_downed_room_view(&D.room, (uint8_t)id, coop_now_ms() * 1000, &v);
        ReleaseSRWLockExclusive(&D.lock);
        said = v.state, left_us = v.left_us;
    }
    if (said == COOP_DOWNED_STATE_UP) return 0;   /* (the roster and the frame hold the engine's four states and no other) */
    *state = said;
    if (said == COOP_DOWNED_STATE_DOWNED) *left_s = (uint32_t)((left_us + 999999) / 1000000);
    return 1;
}

static void on_downed(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    CoopGameplayTicket ticket;
    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || from < 1 || from > COOP_MAX_MEMBERS || !hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, (unsigned)from, &ticket))
        return;   /* a member this player has not accepted in a room it accepted is nobody */
    AcquireSRWLockExclusive(&D.lock);
    coop_downed_room_receive(&D.room, (uint8_t)from, bytes, n, coop_now_ms() * 1000);
    ReleaseSRWLockExclusive(&D.lock);
}

/* Once, from co-op's start, whether co-op is on or not (the Co-op tab may switch it on later): registers the DOWNED writer and the handler of kind 23, on the
   build of the game whose Life component this reads. The layer does nothing until the room says so. */
void hos_oot_coop_downed_start(void) {
    if (__atomic_load_n(&D.on, __ATOMIC_ACQUIRE)) return;
    if (strcmp(hos_main_build_id, DOWNED_BUILD)) {
        hos_log("coop: downed: down but not out is not available: this is not the build of the game (%.8s) whose Life component it knows", DOWNED_BUILD);
        return;
    }
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_DOWNED, COOP_GAMEPLAY_DURABLE, sizeof(DownedWrite), downed_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: downed: another writer already owns the downed slot; this adapter stays off");
        return;
    }
    D.trace = env_on("HOS_COOP_TRACE");
    D.test_hold = env_on("HOS_COOP_TEST_HOLD");
    D.test_down_at = env_int("HOS_COOP_TEST_DOWN", 0);   /* (a number: the Link update of the lethal hit; main's check wants env_int for a number) */
    if (D.test_down_at > 0) hos_log("coop: test: HOS_COOP_TEST_DOWN is on: a lethal hit at Link's update %d", D.test_down_at);
    if (D.test_hold) hos_log("coop: test: HOS_COOP_TEST_HOLD is on: this game holds A");
    coop_downed_room_reset(&D.room);
    coop_on_message(COOP_K_DOWNED, on_downed, NULL);
    __atomic_store_n(&D.on, 1, __ATOMIC_RELEASE);
}
