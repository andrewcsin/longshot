/* Timers (Modding API spec 7.4: nothing blocks, and what waits is delivered at a serial phase): longshot/time's after and
   every, in real time, and longshot/game's after, in game time. Each holds one callback of the mod's (a ModRtSub of event
   MODRT_CALLBACK, bindings.c), whose Subscription cancels it, and lives on the ModRt, so a stopped mod's timers go with it.

   modrt_timers_frame runs at the acquire phase after frame and storage.save.loaded and before update (host/modapi/loader.c
   on_frame), on the game's main thread: the game clock moves on by the frame's dt while the game is in play, and each timer
   that is due is called, mods in load order and each mod's in the order they were made, under the callback budget. A timer
   made during that round waits for the next frame; a late `every` does not make up for the calls it missed. The fake game's
   are assets/modding/packages/mod-tools/lib/fake-game.js's, by the same rules (tests/test_modrt.py holds them together). */
#include "modrt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TIMER_MAX_S 31536000.0   /* a year: the longest a timer waits (time.toml, game.toml) */

static double game_clock;         /* seconds of game time: frames' dt while in play */
static uint64_t timer_round;      /* the frames modrt_timers_frame has run */
static int firing;                /* modrt_timers_frame is calling timers: a timer made now is appended, nothing pruned */

static double real_now(void) { return (double)hos_now_ns() / 1e9; }

static lsapi_status add(lsapi_ctx *ctx, double seconds, lsapi_callback fn, int game, int every) {
    ModRt *m = ctx->mod;
    if (!(seconds >= 0 && seconds <= TIMER_MAX_S) || (every && seconds <= 0)) {
        modrt_message(ctx, every ? "seconds is more than 0, up to %.0f (a year), not %g"
                                 : "seconds is 0 to %.0f (a year), not %g", TIMER_MAX_S, seconds);
        return LSAPI_E_ARGUMENT;
    }
    if (m->ntimers == m->captimers && !firing) {
        /* (pruned first: timers whose callbacks were cancelled or have run) */
        int k = 0;
        for (int i = 0; i < m->ntimers; i++)
            if (modrt_callback_live(m, m->timers[i].cb)) m->timers[k++] = m->timers[i];
        m->ntimers = k;
    }
    if (m->ntimers == m->captimers) {
        const int cap = m->captimers ? m->captimers * 2 : 8;
        ModRtTimer *grown = (ModRtTimer *)realloc(m->timers, sizeof *grown * (size_t)cap);
        if (!grown) {
            modrt_message(ctx, "out of memory");
            return LSAPI_E_LIMIT;
        }
        m->timers = grown, m->captimers = cap;
    }
    m->timers[m->ntimers++] = (ModRtTimer){fn, game, (game ? game_clock : real_now()) + seconds, every ? seconds : 0,
                                           timer_round};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_time_after(lsapi_ctx *ctx, double seconds, lsapi_callback fn) { return add(ctx, seconds, fn, 0, 0); }
lsapi_status lsapi_impl_time_every(lsapi_ctx *ctx, double seconds, lsapi_callback fn) { return add(ctx, seconds, fn, 0, 1); }
/* longshot/time gameStarted(): the game's start, as hos_main.c noted it (modrt_note_game_start); a host that never
   noted one (a test) has the first ask's time, kept */
static int64_t game_started;   /* (__atomic) Unix seconds, 0 not yet */
void modrt_note_game_start(void) {
    int64_t none = 0;
    __atomic_compare_exchange_n(&game_started, &none, (int64_t)time(NULL), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
lsapi_status lsapi_impl_time_game_started(lsapi_ctx *ctx, int64_t *out) {
    (void)ctx;
    modrt_note_game_start();   /* (a no-op once noted) */
    *out = __atomic_load_n(&game_started, __ATOMIC_SEQ_CST);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_game_after(lsapi_ctx *ctx, double seconds, lsapi_callback fn) { return add(ctx, seconds, fn, 1, 0); }

void modrt_timers_frame(double dt) {
    const uint64_t round = ++timer_round;
    if (modrt_game_mode() == LSAPI_GAME_MODE_PLAY && dt > 0 && dt < 10) game_clock += dt;   /* (a stall is not game time) */
    const double now = real_now();
    for (int k = 0; k < modrt_nrunning; k++) {
        ModRt *m = modrt_running[k];
        const int n = m->ntimers;   /* (a timer made during this round waits for the next) */
        firing = 1;
        for (int i = 0; i < n && !m->stopped; i++) {
            /* (by index: a callback that makes a timer can move the array) */
            ModRtTimer t = m->timers[i];
            if (t.round == round || t.due > (t.game ? game_clock : now)) continue;
            if (t.period > 0) {   /* (the next one from its due time, or from now when it is a whole period late) */
                double next = t.due + t.period;
                if (next <= now) next = now + t.period;
                m->timers[i].due = next;
                if (!modrt_callback_fire(m, t.cb, "longshot/time every() callback")) m->timers[i].due = 1e300;
            } else {
                m->timers[i].due = 1e300;   /* (once: never due again; its slot is let go after the call) */
                modrt_callback_fire(m, t.cb, t.game ? "longshot/game after() callback" : "longshot/time after() callback");
                modrt_callback_release(m, t.cb);
            }
        }
        firing = 0;
        /* (the ones done or cancelled taken out, the rest kept in order) */
        int keep = 0;
        for (int i = 0; i < m->ntimers; i++)
            if (m->timers[i].due < 1e299 && modrt_callback_live(m, m->timers[i].cb)) m->timers[keep++] = m->timers[i];
        m->ntimers = keep;
    }
}
