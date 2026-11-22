/* Script mods' writes to the game (Modding API spec 9.3, plan M7 piece 1): game.flags.set and player.set
   (host/modapi/longshot_api.h's lsapi_impl_game_flags_set and lsapi_impl_player_set), behind the permission state.write
   (spec 12.4: "Can change your game and what gets saved", medium), which the generated thunks check before anything here
   runs.

   The rules are not written here: they are modapi/schema/game.flags.toml's [[writable]], [[deny]] and [[range]], which
   the generator puts into longshot_api.h (lsapi_flag_kinds, lsapi_flag_deny, lsapi_flag_ranges), into the fake game
   (assets/modding/packages/mod-tools/lib/services.js applies the same tables in the same order) and into the reference's Writes.
   assets/modding/docs/writes.md explains each entry. Every write is checked at the call, in this order, the fake game's too:

     where      the acquire phase on the game's main thread, where scripts run (host/game/phases.h)   ContextError
     deny       a flag on the deny list, by hash (a name that hashes the same is the same flag)    WriteRefusedError deny
     mode       the game in play (game.state()'s mode): Link in a map, nothing loading, no event
                or movie. Outside play nothing is written and the call returns false: a refusal
                for now, not for ever, which a mod waits out rather than catches                      false
     the flag   one the game has: game.flags.set UnknownNameError; player.set false (the game's
                flags not made yet; a build without the field's flag lacks player.set's feature)
     kind       a switch ("bool") or a counter ("int"); an Enum, UInt, Float or text flag is not
                written, its meaning is not known well enough to check                              WriteRefusedError kind
     value      the kind's values (0..1; 32 bits signed), then the flag's range when it has one,
                whose max_flag (Link's heart containers for his life) is read at the call.
                Refused, not clamped: the mod learns it asked for too much                          ArgumentError

   player.set checks every field it is given before it queues any: all are written or none.

   When a write lands (the API's write semantics, assets/modding/docs/writes.md#when-a-write-lands): a write that passed is
   queued, and the queue is applied after the frame's update listeners have run (modrt_writes_apply, which the loader calls
   at the same acquire phase), in the order the calls were made, so a later write of a flag wins. Every read within a frame
   therefore sees that frame's state (the state() records are its snapshot, and game.flags.get the flags before the
   writes), and a write takes effect by the next frame. The write itself goes through the game's half (modrt_internal.h:
   services_game.c over host/game/flags.h): a switch through the game's own Bool setter (host/game/flag_set.c), which
   queues the save's copy too and applies at the game's next update; a counter in place (game_flag_set_int), the host
   knowing no setter of the game's for Int flags.

   Each attempt, taken or refused, goes into a ring of the last MODRT_WRITE_TRACE (modrt_write_trace: for dev mode, and
   the tests) and the log: a mod's first write the game took at info ("<mod> changed the game: ..."), so a bug report
   shows a mod wrote, and every write at debug. */
#include "modrt_internal.h"
#include "mod_content.h"

#include <stdio.h>
#include <string.h>

#include "game/actors.h"
#include "game/phases.h"
#include "game/player.h"

/* ---- the trace ---- */

static ModRtWrite trace[MODRT_WRITE_TRACE];
static int trace_next, trace_count;   /* (main thread only: the acquire phase) */

int modrt_write_trace(int i, ModRtWrite *out) {
    if (i < 0 || i >= trace_count) return 0;
    *out = trace[(trace_next - 1 - i + MODRT_WRITE_TRACE) % MODRT_WRITE_TRACE];
    return 1;
}

static void record(const ModRtWrite *w, const char *why) {
    trace[trace_next] = *w;
    trace_next = (trace_next + 1) % MODRT_WRITE_TRACE;
    if (trace_count < MODRT_WRITE_TRACE) trace_count++;
    if (w->status == MODRT_WRITE_LATER)
        hos_log_at(MODRT_LOG_DEBUG, "mod runtime: %s: write not now (not in play): %s %s %lld", w->mod, w->call, w->flag,
                   (long long)w->value);
    else if (w->status != LSAPI_OK)
        hos_log_at(MODRT_LOG_DEBUG, "mod runtime: %s: write refused: %s %s %lld (%s: %s)", w->mod, w->call, w->flag,
                   (long long)w->value, (unsigned)w->status < LSAPI_STATUS_COUNT ? lsapi_status_names[w->status] : "?",
                   why ? why : "");
}

/* ---- the queue: the writes of this frame, made after update ---- */

typedef struct {
    ModRtWrite w;
    uint32_t hash;
    const char *kind;   /* lsapi_flag_kinds[].kind: static */
    int first;          /* the mod's first write the game took: logged at info */
} Pending;
static Pending queue[MODRT_WRITES_A_FRAME];
static int nqueue;

static const lsapi_flag_range *range_of(lsapi_str flag);

/* the running mod of that id, not stopped: NULL when its entry failed, it was stopped or it is gone */
static const ModRt *runs(const char *id) {
    for (int i = 0; i < modrt_nrunning; i++)
        if (!strcmp(modrt_running[i]->id, id)) return modrt_running[i]->stopped ? NULL : modrt_running[i];
    return NULL;
}

/* A write's range checked again when it is made: its bound (Link's heart containers for his life) may have changed since
   the call, by a write of the same frame. 1 inside it, 0 not (or its bound cannot be read now) */
static int still_in_range(const Pending *p) {
    const lsapi_flag_range *r = range_of((lsapi_str){p->w.flag, strlen(p->w.flag)});
    if (!r || !r->max_flag) return 1;
    int64_t bound = 0;
    const char *bound_kind = NULL;
    if (modrt_game_flag_find(modrt_game_flag_hash(r->max_flag, strlen(r->max_flag)), &bound_kind, &bound) <= 0 || !bound_kind)
        return 0;
    return p->w.value >= r->min && p->w.value <= (bound < r->max ? bound : r->max);
}

void modrt_writes_drop(const char *id) {
    int k = 0;
    for (int i = 0; i < nqueue; i++) {
        if (!strcmp(queue[i].w.mod, id)) {
            queue[i].w.status = LSAPI_E_WRITE_REFUSED;
            record(&queue[i].w, "its mod stopped before the write was made");
            continue;
        }
        queue[k++] = queue[i];
    }
    nqueue = k;
}

/* ---- Link's life after a write ----

   The game copies Link's life component into PlayerStatus.Life each frame, and does it before his update, where his
   component's write is made (actors.c modrt_actor_player_life, at the site actors.write: a write is never made from the
   main thread). So the frame after a write of his life the flag read his old life again, and only the frame after that
   the new one (the feature suite's game run of 2026-11-20 17:02: flagChanged 12 -> 8, 8 -> 12, 12 -> 8, and the test's
   read of the flag in between 12). For LIFE_HOLD_FRAMES frames after such a write, at the start of each acquire phase
   (modrt_writes_frame, before any script runs or reads), the flag is set to his life component's value when that is the
   value written and the flag is not: the game's own copy, made before anything reads the flag. What each of those frames
   found is logged at info for the first LIFE_HOLD_TOLD writes (debug after), so a game run says which of the two the game
   undid if a write still does not hold. Nothing at all without a write of his life */
#define LIFE_HOLD_FRAMES 4   /* (GAME_ACTOR_WRITE_FRAMES, the frames the site has to make the write, and one) */
#define LIFE_HOLD_TOLD 3
static struct { int frames, step, told, writes; int64_t value; } life_hold;

void modrt_writes_frame(void) {
    if (!life_hold.frames) return;
    life_hold.frames--, life_hold.step++;
    if (!modrt_nrunning) {   /* (every mod gone: nothing of theirs is kept up) */
        life_hold.frames = 0;
        return;
    }
    const uint32_t hash = modrt_game_flag_hash("PlayerStatus.Life", 17);
    const char *kind = NULL;
    int64_t flag = 0;
    int32_t life = 0;
    const int has_flag = modrt_game_flag_find(hash, &kind, &flag) > 0 && kind;
    const int has_life = game_actor_life_now(game_player_actor(), &life);
    const int set = has_flag && has_life && life == life_hold.value && flag != life &&
                    modrt_game_flag_write(hash, kind, life);
    char f[32] = "unread", l[32] = "unread";
    if (has_flag) snprintf(f, sizeof f, "%lld", (long long)flag);
    if (has_life) snprintf(l, sizeof l, "%d", (int)life);
    hos_log_at(life_hold.told ? MODRT_LOG_INFO : MODRT_LOG_DEBUG, "mod runtime: Link's life written %lld, frame +%d: "
               "PlayerStatus.Life %s, his life component %s%s", (long long)life_hold.value, life_hold.step, f, l,
               set ? " (the game's copy came first: the flag set to his component's)" : "");
}

void modrt_writes_apply(void) {
    if (!modrt_nrunning) {   /* (never a write with no mod running: what was queued goes with them) */
        nqueue = 0;
        return;
    }
    for (int i = 0; i < nqueue; i++) {
        Pending *p = &queue[i];
        if (!runs(p->w.mod)) {   /* (its mod stopped, or its entry failed, after the call: nothing of it is made) */
            p->w.status = LSAPI_E_WRITE_REFUSED;
            record(&p->w, "its mod stopped before the write was made");
            continue;
        }
        if (!still_in_range(p)) {
            p->w.status = LSAPI_E_WRITE_REFUSED;
            hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: %s %s %lld not made: outside its range by the time it was made", p->w.mod,
                       p->w.call, p->w.flag, (long long)p->w.value);
            record(&p->w, "outside its range when it was made");
            continue;
        }
        if (!modrt_game_flag_write(p->hash, p->kind, p->w.value)) {
            p->w.status = LSAPI_E_WRITE_REFUSED;
            hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: the game did not take the write of %s %s %lld (its flag moved, or "
                       "its setter is missing)", p->w.mod, p->w.call, p->w.flag, (long long)p->w.value);
            record(&p->w, "the game did not take it");
            continue;
        }
        record(&p->w, NULL);
        if (p->hash == modrt_game_flag_hash("PlayerStatus.Life", 17)) {   /* (Link's life: his life component too) */
            modrt_actor_player_life((ModRt *)runs(p->w.mod), p->w.value);
            life_hold.value = p->w.value, life_hold.frames = LIFE_HOLD_FRAMES, life_hold.step = 0;
            life_hold.told = life_hold.writes++ < LIFE_HOLD_TOLD;
        }
        hos_log_at(p->first ? MODRT_LOG_INFO : MODRT_LOG_DEBUG, "mod runtime: %s: %s%s %s %lld -> %lld", p->w.mod,
                   p->first ? "changed the game (state.write; later writes at debug): " : "write: ", p->w.call, p->w.flag,
                   (long long)p->w.before, (long long)p->w.value);
    }
    nqueue = 0;
}

/* ---- the rules ---- */

static int str_is(lsapi_str s, const char *c) { return c && strlen(c) == s.len && !memcmp(s.ptr, c, s.len); }

static const lsapi_flag_kind_info *kind_info(const char *kind) {
    for (int i = 0; lsapi_flag_kinds[i].kind; i++)
        if (!strcmp(lsapi_flag_kinds[i].kind, kind)) return &lsapi_flag_kinds[i];
    return NULL;
}

static const lsapi_flag_range *range_of(lsapi_str flag) {
    for (int i = 0; lsapi_flag_ranges[i].flag; i++)
        if (str_is(flag, lsapi_flag_ranges[i].flag)) return &lsapi_flag_ranges[i];
    return NULL;
}

static const char *mode_name(lsapi_game_mode mode) {
    return (unsigned)mode < LSAPI_GAME_MODE_COUNT ? lsapi_game_mode_names[mode] : "an unknown mode";
}

/* WriteRefusedError, its fields the flag and the reason */
static lsapi_status refused(lsapi_ctx *ctx, lsapi_str name, const char *reason) {
    char flag[96];
    snprintf(flag, sizeof flag, "%.*s", name.len > 80 ? 80 : (int)name.len, name.ptr);
    modrt_error_fields(ctx, flag, reason);
    return LSAPI_E_WRITE_REFUSED;
}

/* The checks of one write (the order above), without making it. MODRT_WRITE_LATER: not now (the call returns false);
   LSAPI_OK with p filled: it may be queued. */
static lsapi_status check(lsapi_ctx *ctx, const char *call, lsapi_str name, int64_t value, int player, Pending *p) {
    const int show = name.len > 80 ? 80 : (int)name.len;
    memset(p, 0, sizeof *p);
    p->w.at_ns = hos_now_ns();
    snprintf(p->w.mod, sizeof p->w.mod, "%s", ctx->mod->id);
    snprintf(p->w.call, sizeof p->w.call, "%s", call);
    for (size_t i = 0; i < name.len && i < sizeof p->w.flag - 1; i++)   /* (the log's copy: printable ASCII, as flag names are) */
        p->w.flag[i] = name.ptr[i] >= 0x20 && name.ptr[i] < 0x7f ? name.ptr[i] : '?';
    p->w.value = value;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) {   /* (the runtime runs nowhere else; a write never does either) */
        modrt_message(ctx, "writes are made at the frame's acquire phase on the game's main thread only");
        return LSAPI_E_CONTEXT;
    }
    const uint32_t hash = modrt_game_flag_hash(name.ptr, name.len);
    for (int i = 0; lsapi_flag_deny[i]; i++)
        if (hash == modrt_game_flag_hash(lsapi_flag_deny[i], strlen(lsapi_flag_deny[i]))) {
            modrt_message(ctx, "\"%.*s\" is on the deny list (%s): no mod writes it (docs/modding/writes.md)", show,
                          name.ptr, lsapi_flag_deny[i]);
            return refused(ctx, name, "deny");
        }
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    if (lsapi_impl_game_state(ctx, &gs) != LSAPI_OK || gs.mode != LSAPI_GAME_MODE_PLAY) {
        modrt_message(ctx, "not in play now (%s)", mode_name(gs.mode));
        return MODRT_WRITE_LATER;
    }
    const char *kind = NULL;
    int64_t before = 0;
    const int found = modrt_game_flag_find(hash, &kind, &before);
    if (found < 0 || (found == 0 && player)) return MODRT_WRITE_LATER;   /* (the game's flags are not made yet) */
    if (found == 0) {
        modrt_message(ctx, "no flag named \"%.*s\" in this game build", show, name.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    const lsapi_flag_kind_info *k = kind ? kind_info(kind) : NULL;
    if (!k) {
        modrt_message(ctx, "\"%.*s\" is a flag of a kind no mod writes (%s; only a switch or a counter)", show, name.ptr,
                      kind ? kind : "unknown");
        return refused(ctx, name, "kind");
    }
    p->w.before = before;
    if (value < k->min || value > k->max) {
        modrt_message(ctx, "%lld is outside the values of %s's kind, %s: %lld to %lld", (long long)value, p->w.flag,
                      k->kind, (long long)k->min, (long long)k->max);
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_flag_range *r = range_of(name);
    if (r) {
        int64_t max = r->max, bound = 0;
        const char *bound_kind = NULL;
        if (r->max_flag) {
            if (modrt_game_flag_find(modrt_game_flag_hash(r->max_flag, strlen(r->max_flag)), &bound_kind, &bound) <= 0 ||
                !bound_kind || !kind_info(bound_kind))
                return MODRT_WRITE_LATER;   /* (its bound cannot be read now) */
            if (bound < max) max = bound;
        }
        if (value < r->min || value > max) {
            modrt_message(ctx, "%lld is outside \"%s\"'s range, %lld to %lld%s%s%s", (long long)value, r->flag,
                          (long long)r->min, (long long)max, r->max_flag ? " (" : "", r->max_flag ? r->max_flag : "",
                          r->max_flag ? " now)" : "");
            return LSAPI_E_ARGUMENT;
        }
    }
    p->hash = hash;
    p->kind = k->kind;
    return LSAPI_OK;
}

/* The checked writes queued for after update (all, or none when the frame's queue has no room for them) */
static lsapi_status enqueue(lsapi_ctx *ctx, Pending *ps, int n) {
    if (nqueue + n > MODRT_WRITES_A_FRAME) {
        modrt_message(ctx, "more than %d writes in one frame (all mods together): nothing of this call was written",
                      MODRT_WRITES_A_FRAME);
        for (int i = 0; i < n; i++) ps[i].w.status = LSAPI_E_LIMIT, record(&ps[i].w, "the frame's queue is full");
        return LSAPI_E_LIMIT;
    }
    for (int i = 0; i < n; i++) {
        ps[i].w.status = LSAPI_OK;
        ps[i].first = ctx->mod->writes++ == 0;
        queue[nqueue++] = ps[i];
    }
    return LSAPI_OK;
}

/* The flag a field of player.set writes: the range whose field it is (the generator checks there is one each way) */
static lsapi_str player_flag(const char *field) {
    for (int i = 0; lsapi_flag_ranges[i].flag; i++)
        if (lsapi_flag_ranges[i].field && !strcmp(lsapi_flag_ranges[i].field, field))
            return (lsapi_str){lsapi_flag_ranges[i].flag, strlen(lsapi_flag_ranges[i].flag)};
    return (lsapi_str){"", 0};
}

/* ---- the services ---- */

lsapi_status lsapi_impl_game_flags_set(lsapi_ctx *ctx, lsapi_str name, int64_t value, bool *out) {
    Pending p;
    *out = false;
    char buf[MOD_CONTENT_NAME];   /* (":Sung": the mod's own content flag, by its game name) */
    if (!modrt_flag_name(ctx->mod, name, buf, sizeof buf, &name)) {
        modrt_message(ctx, "no flag named \"%.*s\" in this game build (\":id\" names one of your mod's content flags, "
                      "\"<mod>:id\" another mod's)", (int)(name.len > 80 ? 80 : name.len), name.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    lsapi_status st = check(ctx, "game.flags.set", name, value, 0, &p);
    if (st == MODRT_WRITE_LATER) {
        p.w.status = st;
        record(&p.w, NULL);
        ctx->mod->message[0] = 0;
        return LSAPI_OK;
    }
    if (st != LSAPI_OK) {
        p.w.status = st;
        record(&p.w, ctx->mod->message);
        return st;
    }
    st = enqueue(ctx, &p, 1);
    *out = st == LSAPI_OK;
    return st;
}

lsapi_status lsapi_impl_player_set(lsapi_ctx *ctx, const lsapi_player_changes *changes, bool *out) {
    /* (one entry a field of PlayerChanges: the generator holds them to the ranges' fields) */
    const struct { const char *field; bool has; int64_t value; } fields[] = {
        {"life", changes->has_life, changes->life},
        {"rupees", changes->has_rupees, changes->rupees},
    };
    Pending ps[sizeof fields / sizeof *fields];
    int n = 0;
    *out = false;
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        if (!fields[i].has) continue;
        const lsapi_status st = check(ctx, "player.set", player_flag(fields[i].field), fields[i].value, 1, &ps[n]);
        if (st == MODRT_WRITE_LATER) {   /* (not now: none of them) */
            ps[n].w.status = st;
            record(&ps[n].w, NULL);
            ctx->mod->message[0] = 0;
            return LSAPI_OK;
        }
        if (st != LSAPI_OK) {
            ps[n].w.status = st;
            record(&ps[n].w, ctx->mod->message);
            return st;
        }
        n++;
    }
    if (!n) {
        modrt_message(ctx, "player.set was given no field to change (PlayerChanges: life, rupees)");
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_status st = enqueue(ctx, ps, n);
    *out = st == LSAPI_OK;
    return st;
}
