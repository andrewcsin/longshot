/* (longshot) Co-op's shared day and night, the game side (host/coop_clock.h decides; docs/coop.md, "Shared day and night", says
   what it is for and what it asks of the players).

   What it reads: the world manager (holder 0x84c9e898, as host/hos_main.c's debug tools reach it), its clock at +0x510, the time
   of day in seconds at clock +0x28 and the day (mod 8) at +0x2c; the map's name and whether an event plays, from the same
   places host/oot_coop_players.c and host/oot_coop_warp.c read them. What it writes: the game's own setter of the time of day
   (f_834722d0, which the Debug tab's "set the hour" calls), once, for a member this player accepted, through the gameplay owner's
   CLOCK writer (coop_gameplay.h): durable, because the time of day goes into the save; so only on a normal save the player
   accepted in full, never on a temporary copy, and only while the maker's signed rule 57 says 1 and the player's own switch
   (below) does not say no. Nothing else of the game is written; the clock's seconds word is never written directly.

   Where it runs. Link's own update (host/hos_main.c hos_oot_lift_player, under the debug tools' lock, as Go to friend's native
   steps) reads the clock, sends and asks the engine what to do; the receive handler runs on the co-op thread and only puts
   what arrived into the engine, under the engine's lock, for a member whose current accepted session holds a ticket. Co-op off,
   or no save being played: one read of two values and a return, before any guest memory is read.

   Switches. coop_clock_follow in the options file (default 1) or HOS_COOP_CLOCK_FOLLOW (0, off, no, false): 0 and this game
   neither follows nor leads, sends nothing and applies nothing, whatever the room signed; read again every few seconds while a
   save is played. There is no menu row for it; the room's rule is a row of the Room rules page by its name and help text.

   Credit: the guards come from daurosk/oot-remake-multiplayer 866b2b86, lichii/hook/coop_time_sync.h and .cpp
   (SPDX-License-Identifier: GPL-3.0-or-later); host/coop_clock.h names them. This file is Longshot's own. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_clock.h"
#include "oot_coop.h"
#include "oot_coop_warp.h"
#ifndef LONGSHOT_ENV_H   /* (env_value_off: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

int hos_ini_option(const char *key, int otherwise);   /* (nn_applet.c: the options file) */
int hos_oot_current_map(char *out, size_t cap);        /* (hos_main.c: Sequence_CurrentBanc, read every 250 ms in Link's update) */

#define CLOCK_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define CLOCK_HOLDER 0x84c9e898ULL   /* [holder] the world manager, [world + 0x510] its clock */
#define CLOCK_SET_FN 0x834722d0ULL   /* WorldMgr_SetTime (world, seconds since midnight): the one the Debug tab's hour row calls */

enum {
    W_CLOCK = 0x510,
    K_SEC = 0x28,   /* the time of day, seconds */
    K_DAY = 0x2c,   /* the day, kept mod 8 */
    K_SIZE = 0x80,
    CONSENT_MS = 250, FOLLOW_MS = 5000, DENY_MS = 1000, STATUS_MS = 10000,
    TICKET_WAITS = 30   /* frames (about half a second) of a busy owner before a missing ticket is a refusal */
};

typedef struct { uint32_t seconds; } ClockWrite;
typedef struct { Ctx *c; } ClockGame;

static struct {
    SRWLOCK lock, game_lock;   /* the engine's (game thread and co-op thread); one update at a time */
    CoopClock eng;
    int on, live;              /* the layer runs on this build; the layer is on now (read by the co-op thread) */
    int follow, consent, self, maker, was_playing, trace, ticket_waits;
    uint64_t consent_at, deny_since, follow_at, status_at;
    CoopClockStats said;
} K = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT};

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }

/* The clock's seconds, day and the world manager, 0 when any link is not readable. */
static int read_clock(Ctx *c, uint32_t *sec, uint32_t *day, uint64_t *world) {
    const uint64_t holder = rd_ok(CLOCK_HOLDER, 8) ? recomp_load64(c, CLOCK_HOLDER) : 0;
    const uint64_t w = holder && rd_ok(holder, 8) ? recomp_load64(c, holder) : 0;
    const uint64_t clock = w && rd_ok(w + W_CLOCK, 8) ? recomp_load64(c, w + W_CLOCK) : 0;
    if (!clock || !rd_ok(clock, K_SIZE)) return 0;
    *sec = (uint32_t)recomp_load32(c, clock + K_SEC), *day = (uint32_t)recomp_load32(c, clock + K_DAY), *world = w;
    return 1;
}

/* The game's own request, as the Debug tab makes it: x0 the world manager, x1 the seconds since midnight. */
static int set_time(Ctx *c, uint64_t world, uint32_t seconds) {
    A64Fn set = a64_lookup(CLOCK_SET_FN);
    if (!set || !world || seconds >= COOP_CLOCK_DAY_S) return 0;
    const Ctx saved = *c;
    c->x[0] = world, c->x[1] = seconds;
    set(c);
    *c = saved;
    return 1;
}

/* Called under the gameplay owner's lock (hos_oot_coop_gameplay_dispatch), on Link's update: the last look before the game is
   asked. No event, a game being played, a clock that reads. */
static int clock_write(void *game, const void *payload) {
    const ClockWrite *w = payload;
    const ClockGame *g = game;
    uint32_t sec, day;
    uint64_t world;
    if (!g || !g->c || !hos_oot_coop_playing() || hos_oot_coop_warp_event(g->c) ||
        !read_clock(g->c, &sec, &day, &world) || sec >= COOP_CLOCK_DAY_S || day >= COOP_CLOCK_DAYS)
        return 0;
    return set_time(g->c, world, w->seconds);
}

static int follow_wanted(void) {
    const char *e = getenv("HOS_COOP_CLOCK_FOLLOW");
    return e ? !env_value_off(e) : hos_ini_option("coop_clock_follow", 1) != 0;
}

/* The maker's signed rule is 1, this player accepted the room in full (a normal save, backed up), and the clock writer holds the
   durable capability: read at most four times a second. A moment in which the owner is busy is not a revocation: the layer drops
   only after DENY_MS of refusals; every set asks the owner again at its own moment. */
static void refresh_consent(uint64_t now) {
    if (K.consent_at && now - K.consent_at < CONSENT_MS) return;
    K.consent_at = now;
    CoopOffer offer;
    CoopGameplayTicket ticket;
    int ok = hos_oot_coop_offer(&offer) && offer.accepted && coop_clock_rule_on(&offer.rules) &&
             hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, 0, &ticket);
    if (ok) {
        CoopView view;
        coop_view_get(&view);
        K.self = view.state == COOP_JOINED ? view.self : 0;
        K.maker = view.state == COOP_JOINED ? view.maker : 0;
        ok = K.self != 0;
        K.deny_since = 0;
    } else if (!K.deny_since) {
        K.deny_since = now;
    }
    if (!ok && K.consent && now - K.deny_since < DENY_MS) return;
    if (ok != K.consent)
        hos_log("coop: clock: %s", ok ? "shared day and night is on: the maker signed rule 57 with 1 and the room is accepted; "
                                        "players in the same map follow the furthest-ahead clock" :
                                        "shared day and night is off: the rule is not signed with 1, or the room is not accepted in full, "
                                        "or this is a temporary copy");
    K.consent = ok;
}

static void say_changes(const CoopClockStats *now) {
    const CoopClockStats *was = &K.said;
    if (now->sets != was->sets) hos_log("coop: clock: the set took: this game's clock now follows the room's (set %u)", now->sets);
    if (now->failed != was->failed)
        hos_log("coop: clock: a set did not take within %d ms (the game's clock did not move as asked): no more tries until the next load", COOP_CLOCK_VERIFY_MS);
    if (now->denied != was->denied) hos_log("coop: clock: the game or the owner refused a set (denied %u)", now->denied);
    if (now->aligned != was->aligned) hos_log("coop: clock: the same sky as a member that is ahead: its total taken without a set (%u)", now->aligned);
    if (now->refused != was->refused)
        hos_log("coop: clock: a total that grew faster than any clock was refused (%u): it leads nobody", now->refused);
    if (now->local_refused != was->local_refused)
        hos_log("coop: clock: this game's clock moved forward by more than 36 hours in one reading (%u): not added to the total", now->local_refused);
    if (now->jumps != was->jumps)
        hos_log("coop: clock: a clock jump that no time set of the game named: this game's clock moved forward by more than 10 minutes at once "
                "(a song, a bed or an event; %u)", now->jumps);
    K.said = *now;
}

static void send_to_members(const uint8_t *bytes, size_t n) {
    const uint32_t shown = hos_oot_coop_shown();
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if ((shown >> id & 1) && id != K.self) coop_send_to(id, COOP_CLOCK_KIND, bytes, n);
}

static void update(Ctx *c) {
    const uint64_t now = coop_now_ms();
    const int playing = hos_oot_coop_playing();
    if (playing) {
        if (!K.follow_at || now - K.follow_at >= FOLLOW_MS) {
            const int follow = follow_wanted();
            if (follow != K.follow)
                hos_log("coop: clock: %s", follow ? "this game follows and leads the room's clock (coop_clock_follow is on)" :
                                                    "local opt-out (coop_clock_follow is off): this game neither follows nor leads, sends nothing and applies nothing");
            K.follow = follow, K.follow_at = now;
        }
        refresh_consent(now);
    } else if (K.consent && K.was_playing) {
        refresh_consent(now);   /* (the room may have changed while the game paused or loaded) */
    }
    const int enabled = K.consent && K.follow;
    __atomic_store_n(&K.live, enabled, __ATOMIC_RELEASE);
    char area[COOP_POS_TEXT + 1] = "";
    uint32_t sec = 0, day = 0;
    uint64_t world = 0;
    const int valid = enabled && playing && read_clock(c, &sec, &day, &world);
    if (valid) hos_oot_current_map(area, sizeof area);
    const CoopClockLook look = {.now_ms = now, .valid = valid, .playing = playing && enabled, .event = valid && hos_oot_coop_warp_event(c),
                                .sec = sec, .day = day, .area = area};
    uint8_t out[COOP_MAX_MESSAGE];
    size_t n = 0;
    CoopClockSet set = {0};
    int want = 0;
    CoopClockStats stats;
    AcquireSRWLockExclusive(&K.lock);
    if (K.eng.on != enabled) memset(&K.said, 0, sizeof K.said);   /* (a layer that was switched starts its counters again) */
    coop_clock_set_enabled(&K.eng, enabled);
    coop_clock_room(&K.eng, K.self, K.maker);   /* (who the room's hour is among equal totals at the join) */
    coop_clock_look(&K.eng, &look);
    if (enabled) {
        n = coop_clock_outgoing(&K.eng, now, out, sizeof out);
        want = coop_clock_poll(&K.eng, now, hos_oot_coop_shown(), &set);
    }
    stats = K.eng.st;
    if (K.trace && enabled && playing && (!K.status_at || now - K.status_at >= STATUS_MS)) {
        uint64_t ahead = 0;
        const int leader = coop_clock_leader(&K.eng, now, hos_oot_coop_shown(), &ahead);
        hos_log("coop: clock: total %llu, %02u:%02u day %u, running %d, member %d leads by %llu game s (taken %u, replayed %u, bad %u)",
                (unsigned long long)K.eng.total, sec / 3600, sec / 60 % 60, day, coop_clock_running(&K.eng, now), leader, (unsigned long long)ahead,
                stats.taken, stats.replayed, stats.bad);
        K.status_at = now;
    }
    ReleaseSRWLockExclusive(&K.lock);
    if (n) send_to_members(out, n);
    if (want) {
        CoopGameplayTicket ticket;
        int result = 0;
        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, (unsigned)set.member, &ticket)) {
            K.ticket_waits = 0;
            if (ticket.session == set.session) {
                const ClockWrite write = {set.sec};
                const ClockGame game = {c};
                result = hos_oot_coop_gameplay_dispatch(&ticket, &write, sizeof write, (void *)&game);
            }
        } else if (++K.ticket_waits < TICKET_WAITS) {
            result = -1;   /* (the owner's lock is tried, never waited for: busy this frame looks like a ticket that is gone) */
        } else {
            K.ticket_waits = 0;
        }
        if (result >= 0) {   /* -1: the owner is busy this frame; the same set comes again */
            AcquireSRWLockExclusive(&K.lock);
            if (result) coop_clock_issued(&K.eng, now, &set);
            else coop_clock_denied(&K.eng, now);
            stats = K.eng.st;
            ReleaseSRWLockExclusive(&K.lock);
            if (result)
                hos_log("coop: clock: member %d is ahead: this game's clock is set to %02u:%02u (forward %u game s, the member's total %llu)",
                        set.member, set.sec / 3600, set.sec / 60 % 60, set.forward, (unsigned long long)set.total);
        }
    }
    say_changes(&stats);
    K.was_playing = playing;
}

void hos_oot_coop_clock_update(Ctx *c, uint64_t actor) {
    (void)actor;
    if (!__atomic_load_n(&K.on, __ATOMIC_ACQUIRE)) return;
    /* co-op off, the title screen, a load: nothing to read and nothing to say, until a save is played */
    if (!hos_oot_coop_playing() && !K.was_playing) return;
    if (!TryAcquireSRWLockExclusive(&K.game_lock)) return;
    update(c);
    ReleaseSRWLockExclusive(&K.game_lock);
}

static void on_clock(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    CoopGameplayTicket ticket;
    if (!__atomic_load_n(&K.live, __ATOMIC_ACQUIRE) || from < 1 || from > COOP_MAX_MEMBERS ||
        !hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, (unsigned)from, &ticket))
        return;   /* a member this player has not accepted in a room it accepted in full is nobody */
    AcquireSRWLockExclusive(&K.lock);
    coop_clock_receive(&K.eng, from, ticket.session, coop_now_ms(), bytes, n);
    ReleaseSRWLockExclusive(&K.lock);
}

/* Once, from co-op's start, whether co-op is on or not (the Co-op tab may switch it on later): registers the clock's writer and
   the handler of kind 13, on the build of the game whose addresses these are. The layer does nothing until the room says so. */
void hos_oot_coop_clock_start(void) {
    if (__atomic_load_n(&K.on, __ATOMIC_ACQUIRE)) return;
    if (strcmp(hos_main_build_id, CLOCK_BUILD)) {
        hos_log("coop: clock: shared day and night is not available: this is not the build of the game (%.8s) whose clock it knows", CLOCK_BUILD);
        return;
    }
    if (!a64_lookup(CLOCK_SET_FN)) {
        hos_log("coop: clock: shared day and night is not available: this build has no setter of the time of day where the clock layer expects it");
        return;
    }
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_CLOCK, COOP_GAMEPLAY_DURABLE, sizeof(ClockWrite), clock_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: clock: another writer already owns the clock; this adapter stays off");
        return;
    }
    K.trace = env_on("HOS_COOP_TRACE");
    K.follow = 1;
    coop_clock_init(&K.eng);
    coop_on_message(COOP_CLOCK_KIND, on_clock, NULL);
    __atomic_store_n(&K.on, 1, __ATOMIC_RELEASE);
}
