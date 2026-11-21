/* longshot/world's states, state and setState (host/modapi/worldstate.c) over scripted game flags, for
   tests/test_mod_world_state.py: the names, a state read from its flags (null with no save, a flag the game lacks), set
   on and off through the game's queued setter in play only, an unknown name. */
#include "modrt_internal.h"
#include "game/flags.h"
#include "game/state.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

void hos_log_at(int level, const char *fmt, ...) { (void)level, (void)fmt; }
void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(ctx->mod->message, sizeof ctx->mod->message, fmt, a);
    va_end(a);
}

/* ---- the game's flags, scripted: a few by name ---- */
static struct { const char *name; int value; } flags[] = {
    {"Market_Child_TimeTempleDoor_Opened", 0}, {"KokiriForest_Npc_Kokiri_007_Child_Blocker_00", 1},
    {"KokiriForest_Npc_Kokiri_007_Child_Blocker", 1}};
static uint64_t mgr = 0x1000;
static int mode = GAME_MODE_PLAY, sets;
uint32_t game_flag_hash(const char *name, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)name[i]) * 16777619u;
    return h;
}
static int find(uint32_t hash) {
    for (int i = 0; i < 3; i++)
        if (game_flag_hash(flags[i].name, strlen(flags[i].name)) == hash) return i;
    return -1;
}
uint64_t game_flags_mgr(void) { return mgr; }
int game_flag_bool(uint64_t m, uint32_t hash, int *value) {
    const int i = find(hash);
    if (!m || i < 0) return 0;
    *value = flags[i].value;
    return 1;
}
int game_flag_set_bool_queued(uint64_t m, uint32_t hash, int value) {
    const int i = find(hash);
    if (!m || i < 0) return 0;
    flags[i].value = value, sets++;
    return 1;
}
int game_state_read(GameState *s) {
    memset(s, 0, sizeof *s);
    s->mode = (GameMode)mode;
    return 1;
}

static ModRt mod_a;
static lsapi_ctx ctx = {.mod = &mod_a, .where = LSAPI_CONTEXT_MOD};
static lsapi_str S(const char *s) { return (lsapi_str){s, strlen(s)}; }

int main(void) {
    mod_a.id = "a/one";
    lsapi_str_list names;
    CHECK(lsapi_impl_world_states(&ctx, &names) == LSAPI_OK && names.len >= 10);
    CHECK(names.ptr[0].len == 10 && !memcmp(names.ptr[0].ptr, "openForest", 10));
    bool present, on, took;
    CHECK(lsapi_impl_world_state(&ctx, S("openDoorOfTime"), &present, &on) == LSAPI_OK && present && !on);
    CHECK(lsapi_impl_world_state(&ctx, S("openForest"), &present, &on) == LSAPI_OK && present && !on);
    CHECK(lsapi_impl_world_state(&ctx, S("trialFire"), &present, &on) == LSAPI_OK && !present);   /* (no such flag here) */
    CHECK(lsapi_impl_world_state(&ctx, S("nope"), &present, &on) == LSAPI_E_UNKNOWN_NAME && strstr(mod_a.message, "nope"));
    /* on: every flag at its value for on, through the setter; then off back */
    CHECK(lsapi_impl_world_set_state(&ctx, S("openForest"), true, &took) == LSAPI_OK && took && sets == 2);
    CHECK(flags[1].value == 0 && flags[2].value == 0);
    CHECK(lsapi_impl_world_state(&ctx, S("openForest"), &present, &on) == LSAPI_OK && present && on);
    CHECK(lsapi_impl_world_set_state(&ctx, S("openForest"), false, &took) == LSAPI_OK && took && flags[1].value == 1);
    CHECK(lsapi_impl_world_set_state(&ctx, S("openDoorOfTime"), true, &took) == LSAPI_OK && took && flags[0].value == 1);
    /* a flag the game lacks: nothing written; out of play: false; no save: null */
    sets = 0;
    CHECK(lsapi_impl_world_set_state(&ctx, S("trialFire"), true, &took) == LSAPI_OK && !took && !sets);
    mode = GAME_MODE_TITLE;
    CHECK(lsapi_impl_world_set_state(&ctx, S("openDoorOfTime"), false, &took) == LSAPI_OK && !took && !sets);
    CHECK(lsapi_impl_world_set_state(&ctx, S("nope"), true, &took) == LSAPI_E_UNKNOWN_NAME);
    mgr = 0;
    CHECK(lsapi_impl_world_state(&ctx, S("openDoorOfTime"), &present, &on) == LSAPI_OK && !present);
    puts("world state: ok");
    return 0;
}
