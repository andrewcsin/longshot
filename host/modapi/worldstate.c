/* longshot/world's states, state and setState (modapi/schema/world.toml): parts of the game's story state by name, each a
   few of the game's own saved flags, written through the game's setters (host/game/flags.h). What each flag is and how
   it was found (read from the game's data and code on a developer's PC, names only): docs/dev/reference/world.md, "The
   world's state". The fake game's twin of this table is assets/modding/packages/mod-tools/lib/services.js WORLD_STATES
   (tests/test_mod_world_state.py checks the two are the same). Nothing runs until a mod calls (parity gate 5). */
#include "modrt_internal.h"
#include "game/flags.h"
#include "game/state.h"

#include <string.h>

typedef struct { const char *flag; int on; } StateFlag;   /* a Bool flag and its value when the state is on */
typedef struct { const char *name; StateFlag flags[3]; } WorldState;

/* (the table: tests/test_mod_world_state.py reads it from here, between these two lines) */
static const WorldState states[] = {
    {"openForest", {{"KokiriForest_Npc_Kokiri_007_Child_Blocker_00", 0}, {"KokiriForest_Npc_Kokiri_007_Child_Blocker", 0}}},
    {"openDoorOfTime", {{"Market_Child_TimeTempleDoor_Opened", 1}}},
    {"kakarikoGate", {{"Npc_Hylia_Soldier_003_GateOpen", 1}}},
    {"gerudoCard", {{"IsGet.Item_Token_Gerudo", 1}}},
    {"ganonCastleGate", {{"GanonCastle_IsOpenMainGate", 1}}},
    {"trialForest", {{"InsideGanonCastle_Dungeon_BarrierRemove_Forest", 1}}},
    {"trialFire", {{"InsideGanonCastle_Dungeon_BarrierRemove_Fire", 1}}},
    {"trialWater", {{"InsideGanonCastle_Dungeon_BarrierRemove_Water", 1}}},
    {"trialShadow", {{"InsideGanonCastle_Dungeon_BarrierRemove_Shadow", 1}}},
    {"trialSpirit", {{"InsideGanonCastle_Dungeon_BarrierRemove_Spirit", 1}}},
    {"trialLight", {{"InsideGanonCastle_Dungeon_BarrierRemove_Light", 1}}},
    {"trialsCleared", {{"InsideGanonCastle_IsAllBarrierClear", 1}}},
    {"ganonBossKey", {{"DungeonInfo.InsideGanonCastle.IsGetBossKey", 1}}},
};
/* (end of the table) */
#define NSTATES ((int)(sizeof states / sizeof *states))

static const WorldState *find(lsapi_str name) {
    for (int i = 0; i < NSTATES; i++)
        if (strlen(states[i].name) == name.len && !memcmp(states[i].name, name.ptr, name.len)) return &states[i];
    return NULL;
}

static lsapi_status unknown(lsapi_ctx *ctx, lsapi_str name) {
    modrt_message(ctx, "\"%.*s\" is no part of the world's state the host knows (world.states() lists them)",
                  (int)(name.len > 60 ? 60 : name.len), name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_world_states(lsapi_ctx *ctx, lsapi_str_list *out) {
    static lsapi_str names[NSTATES];
    (void)ctx;
    for (int i = 0; i < NSTATES; i++) names[i] = (lsapi_str){states[i].name, strlen(states[i].name)};
    *out = (lsapi_str_list){names, NSTATES};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_state(lsapi_ctx *ctx, lsapi_str name, bool *present, bool *out) {
    const WorldState *s = find(name);
    *present = false, *out = false;
    if (!s) return unknown(ctx, name);
    const uint64_t mgr = game_flags_mgr();
    int on = 1;
    for (int k = 0; k < 3 && s->flags[k].flag; k++) {
        int v;
        if (!mgr || !game_flag_bool(mgr, game_flag_hash(s->flags[k].flag, strlen(s->flags[k].flag)), &v)) return LSAPI_OK;
        on &= v == s->flags[k].on;
    }
    *present = true, *out = on != 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_set_state(lsapi_ctx *ctx, lsapi_str name, bool value, bool *out) {
    const WorldState *s = find(name);
    *out = false;
    if (!s) return unknown(ctx, name);
    GameState g;
    const uint64_t mgr = game_flags_mgr();
    if (!mgr || !game_state_read(&g) || g.mode != GAME_MODE_PLAY || g.loading) return LSAPI_OK;
    for (int k = 0; k < 3 && s->flags[k].flag; k++) {
        const uint32_t h = game_flag_hash(s->flags[k].flag, strlen(s->flags[k].flag));
        int v;
        if (!game_flag_bool(mgr, h, &v)) {
            hos_log_at(MODRT_LOG_WARN, "world: %s: the game has no flag %s: %s not set", ctx->mod->id, s->flags[k].flag, s->name);
            return LSAPI_OK;
        }
    }
    for (int k = 0; k < 3 && s->flags[k].flag; k++)
        game_flag_set_bool_queued(mgr, game_flag_hash(s->flags[k].flag, strlen(s->flags[k].flag)),
                                  value ? s->flags[k].on : !s->flags[k].on);
    hos_log_at(MODRT_LOG_INFO, "world: %s set %s %s", ctx->mod->id, s->name, value ? "on" : "off");
    *out = true;
    return LSAPI_OK;
}
