/* Script mods' writes to the game (Modding API spec 9.3, plan M7 piece 1): game.flags.set, player.setLife and
   player.setRupees (host/modapi/longshot_api.h's lsapi_impl_*), behind the permission state.write (spec 12.4: "Can change
   your game and what gets saved", medium), which the generated thunks check before anything here runs.

   The rules are not written here: they are modapi/schema/game.flags.toml's [[writable]], [[deny]] and [[range]], which
   the generator puts into longshot_api.h (lsapi_flag_kinds, lsapi_flag_deny, lsapi_flag_ranges), into the fake game
   (modapi/packages/mod-tools/lib/services.js applies the same tables in the same order) and into the reference's Writes.
   docs/modding/writes.md explains each entry. Every write is checked in this order, the fake game's too:

     where      the acquire phase on the game's main thread, where scripts run (host/game/phases.h)   WrongContext
     deny       a flag on the deny list, by hash (a name that hashes the same is the same flag)    Denied
     mode       the game in play (game.state()'s mode): Link in a map, nothing loading, no event
                or movie (a write in a load lands in data the load replaces, or in the save the
                file select is about to load)                                                       Denied
     the flag   one the game has: game.flags.set UnknownName; player.set* NotAvailable (the flag
                its field is, missing in this build)
     kind       a switch ("bool") or a counter ("int"); an Enum, UInt, Float or text flag is not
                written, its meaning is not known well enough to check                              Denied
     value      the kind's values (0..1; 32 bits signed), then the flag's range when it has one,
                whose max_flag (Link's heart containers for his life) is read at the write.
                Refused, not clamped: the mod learns it asked for too much                          BadArgument

   Then the write itself, through the game's half (modrt_internal.h: services_game.c over host/game/flags.h): a switch
   through the game's own Bool setter (host/game/flag_set.c), which queues the save's copy too and applies at the game's
   next update; a counter in place (game_flag_set_int), the host knowing no setter of the game's for Int flags.

   Each attempt, taken or refused, goes into a ring of the last MODRT_WRITE_TRACE (modrt_write_trace: for dev mode, and
   the tests) and the log: a mod's first write the game took at info ("<mod> changed the game: ..."), so a bug report
   shows a mod wrote, and every write at debug. */
#include "modrt_internal.h"

#include <stdio.h>
#include <string.h>

#include "game/phases.h"

/* ---- the trace ---- */

static ModRtWrite trace[MODRT_WRITE_TRACE];
static int trace_next, trace_count;   /* (main thread only: the acquire phase) */

int modrt_write_trace(int i, ModRtWrite *out) {
    if (i < 0 || i >= trace_count) return 0;
    *out = trace[(trace_next - 1 - i + MODRT_WRITE_TRACE) % MODRT_WRITE_TRACE];
    return 1;
}

static void record(lsapi_ctx *ctx, const ModRtWrite *w) {
    trace[trace_next] = *w;
    trace_next = (trace_next + 1) % MODRT_WRITE_TRACE;
    if (trace_count < MODRT_WRITE_TRACE) trace_count++;
    ModRt *m = ctx->mod;
    if (w->status != LSAPI_OK) {
        hos_log_at(MODRT_LOG_DEBUG, "mod runtime: %s: write refused: %s %s %lld (%s: %s)", m->id, w->call, w->flag,
                   (long long)w->value, lsapi_status_names[w->status], m->message);
        return;
    }
    const int first = m->writes++ == 0;
    hos_log_at(first ? MODRT_LOG_INFO : MODRT_LOG_DEBUG, "mod runtime: %s: %s%s %s %lld -> %lld", m->id,
               first ? "changed the game (state.write; later writes at debug): " : "write: ", w->call, w->flag,
               (long long)w->before, (long long)w->value);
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

/* The checks and the write (the order above). w->before is filled once the flag is read. */
static lsapi_status check_and_write(lsapi_ctx *ctx, lsapi_str name, int64_t value, int player, ModRtWrite *w) {
    const int show = name.len > 80 ? 80 : (int)name.len;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) {   /* (the runtime runs nowhere else; a write never does either) */
        modrt_message(ctx, "writes are made at the frame's acquire phase on the game's main thread only");
        return LSAPI_E_CONTEXT;
    }
    const uint32_t hash = modrt_game_flag_hash(name.ptr, name.len);
    for (int i = 0; lsapi_flag_deny[i]; i++)
        if (hash == modrt_game_flag_hash(lsapi_flag_deny[i], strlen(lsapi_flag_deny[i]))) {
            modrt_message(ctx, "\"%.*s\" is on the deny list (%s): no mod writes it (docs/modding/writes.md)", show,
                          name.ptr, lsapi_flag_deny[i]);
            return LSAPI_E_WRITE_REFUSED;
        }
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    if (lsapi_impl_game_state(ctx, &gs) != LSAPI_OK || gs.mode != LSAPI_GAME_MODE_PLAY) {
        modrt_message(ctx, "writes are taken only in play (Link in a map, nothing loading, no event or movie), and the "
                      "game is in %s", mode_name(gs.mode));
        return LSAPI_E_WRITE_REFUSED;
    }
    const char *kind = NULL;
    int64_t before = 0;
    const int found = modrt_game_flag_find(hash, &kind, &before);
    if (found <= 0) {
        modrt_message(ctx, found < 0 ? "the game's flags are not made yet" : "no flag named \"%.*s\" in this game build",
                      show, name.ptr);
        return player ? LSAPI_E_NOT_AVAILABLE : LSAPI_E_UNKNOWN_NAME;
    }
    const lsapi_flag_kind_info *k = kind ? kind_info(kind) : NULL;
    if (!k) {
        modrt_message(ctx, "\"%.*s\" is a flag of a kind no mod writes (%s; only a switch or a counter)", show, name.ptr,
                      kind ? kind : "unknown");
        return LSAPI_E_WRITE_REFUSED;
    }
    w->before = before;
    if (value < k->min || value > k->max) {
        modrt_message(ctx, "%lld is outside the values of its kind, %s: %lld to %lld", (long long)value, k->kind,
                      (long long)k->min, (long long)k->max);
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_flag_range *r = range_of(name);
    if (r) {
        int64_t max = r->max, bound = 0;
        const char *bound_kind = NULL;
        if (r->max_flag) {
            if (modrt_game_flag_find(modrt_game_flag_hash(r->max_flag, strlen(r->max_flag)), &bound_kind, &bound) <= 0 ||
                !bound_kind || !kind_info(bound_kind)) {
                modrt_message(ctx, "\"%.*s\"'s bound %s cannot be read now", show, name.ptr, r->max_flag);
                return LSAPI_E_WRITE_REFUSED;
            }
            if (bound < max) max = bound;
        }
        if (value < r->min || value > max) {
            modrt_message(ctx, "%lld is outside \"%s\"'s range, %lld to %lld%s%s%s", (long long)value, r->flag,
                          (long long)r->min, (long long)max, r->max_flag ? " (" : "", r->max_flag ? r->max_flag : "",
                          r->max_flag ? " now)" : "");
            return LSAPI_E_ARGUMENT;
        }
    }
    if (!modrt_game_flag_write(hash, k->kind, value)) {
        modrt_message(ctx, "the game did not take the write of \"%.*s\" (its flag moved, or its setter is missing)", show,
                      name.ptr);
        return LSAPI_E_WRITE_REFUSED;
    }
    return LSAPI_OK;
}

static lsapi_status write_flag(lsapi_ctx *ctx, const char *call, lsapi_str name, int64_t value, int player) {
    ModRtWrite w;
    memset(&w, 0, sizeof w);
    w.at_ns = hos_now_ns();
    snprintf(w.mod, sizeof w.mod, "%s", ctx->mod->id);
    snprintf(w.call, sizeof w.call, "%s", call);
    for (size_t i = 0; i < name.len && i < sizeof w.flag - 1; i++)   /* (the log's copy: printable ASCII, as flag names are) */
        w.flag[i] = name.ptr[i] >= 0x20 && name.ptr[i] < 0x7f ? name.ptr[i] : '?';
    w.value = value;
    w.status = check_and_write(ctx, name, value, player, &w);
    record(ctx, &w);
    return w.status;
}

/* The flag a player.set<Field> writes: the range whose field it is (the generator checks there is one each way) */
static lsapi_str player_flag(const char *field) {
    for (int i = 0; lsapi_flag_ranges[i].flag; i++)
        if (lsapi_flag_ranges[i].field && !strcmp(lsapi_flag_ranges[i].field, field))
            return (lsapi_str){lsapi_flag_ranges[i].flag, strlen(lsapi_flag_ranges[i].flag)};
    return (lsapi_str){"", 0};
}

/* ---- the services ---- */

lsapi_status lsapi_impl_game_flags_set(lsapi_ctx *ctx, lsapi_str name, int64_t value) {
    return write_flag(ctx, "game.flags.set", name, value, 0);
}

lsapi_status lsapi_impl_player_set_life(lsapi_ctx *ctx, int64_t life) {
    return write_flag(ctx, "player.setLife", player_flag("life"), life, 1);
}

lsapi_status lsapi_impl_player_set_rupees(lsapi_ctx *ctx, int64_t rupees) {
    return write_flag(ctx, "player.setRupees", player_flag("rupees"), rupees, 1);
}
