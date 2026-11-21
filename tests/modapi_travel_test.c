/* longshot/world's destinations and travel and longshot/player's setAge (host/modapi/travel.c) with the host's queue of
   map changes scripted in host/hos_main.c's place, for tests/test_mod_travel.py: the destinations' JSON, an ask by either
   age's map, an unknown map, an age refused, and each outcome the queue gives (sent, refused, already that age, replaced,
   not taken in 30 s) settling the Promise once, with nothing done while nothing waits. */
#include "modrt_internal.h"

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

/* ---- the host's queue, scripted ---- */
static const char *const dest[][2] = {{"MapA_Child", "MapA_Adult"}, {"MapB_Child", NULL}, {NULL, "MapC_Adult"}};
static int asked_index = -1, asked_age = -1, ticket, results, cancelled;
static int answer;                   /* what the next result call gives */
static const char *answer_why = "", *answer_map = "";
int hos_oot_destination(int index, const char **child, const char **adult) {
    if (index < 0 || index >= 3) return 0;
    *child = dest[index][0], *adult = dest[index][1];
    return 1;
}
int hos_oot_teleport_ask(int index) { asked_index = index; return ++ticket; }
int hos_oot_age_ask(int adult) { asked_age = adult; return ++ticket; }
int hos_oot_teleport_result(int t, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted) {
    (void)t;
    results++;
    snprintf(why, why_cap, "%s", answer_why);
    snprintf(map, map_cap, "%s", answer_map);
    *accepted = 1;
    return answer;
}
void hos_oot_teleport_cancel(int t) { (void)t; cancelled++; }

/* ---- the Promises settled ---- */
static int settled;
static lsapi_promise last_promise;
static char last_json[512];
void lsapi_host_settle(lsapi_promise promise, int status, const lsapi_value *value, const char *message) {
    (void)message;
    CHECK(status == LSAPI_OK && value && value->kind == LSAPI_V_JSON);
    settled++, last_promise = promise;
    snprintf(last_json, sizeof last_json, "%.*s", (int)value->as.s.len, value->as.s.ptr);
}

static ModRt mod_a;
static lsapi_ctx ctx = {.mod = &mod_a, .where = LSAPI_CONTEXT_MOD};
static lsapi_str S(const char *s) { return (lsapi_str){s, strlen(s)}; }
#define DESTS "[{\"child\":\"MapA_Child\",\"adult\":\"MapA_Adult\"},{\"child\":\"MapB_Child\",\"adult\":null}," \
              "{\"child\":null,\"adult\":\"MapC_Adult\"}]"

int main(void) {
    mod_a.id = "a/one";
    /* nothing waits: a frame asks nothing */
    modrt_travel_frame();
    CHECK(results == 0);

    lsapi_json j;
    CHECK(lsapi_impl_world_destinations(&ctx, &j) == LSAPI_OK);
    CHECK(j.len == strlen(DESTS) && !memcmp(j.ptr, DESTS, j.len));

    /* by either age's map; unknown: UnknownNameError, nothing asked */
    CHECK(lsapi_impl_world_travel(&ctx, S("MapC_Adult"), 11) == LSAPI_OK && asked_index == 2);
    CHECK(lsapi_impl_world_travel(&ctx, S("Nowhere"), 12) == LSAPI_E_UNKNOWN_NAME && strstr(mod_a.message, "Nowhere"));
    answer = 0;
    modrt_travel_frame();
    CHECK(results == 1 && settled == 0);   /* (not taken yet: waits) */
    answer = 1, answer_map = "MapC_Adult";
    modrt_travel_frame();
    CHECK(settled == 1 && last_promise == 11 && !strcmp(last_json, "{\"done\":true,\"map\":\"MapC_Adult\",\"why\":null}"));
    modrt_travel_frame();
    CHECK(results == 2 && settled == 1);   /* (once; then nothing waits) */

    /* refused, with the host's words (a quote in them made safe) */
    CHECK(lsapi_impl_world_travel(&ctx, S("MapB_Child"), 13) == LSAPI_OK && asked_index == 1);
    answer = -1, answer_why = "an event is \"playing\"";
    modrt_travel_frame();
    CHECK(settled == 2 && !strcmp(last_json, "{\"done\":false,\"map\":null,\"why\":\"an event is  playing \"}"));

    /* the age: refused names, already that age, replaced */
    CHECK(lsapi_impl_player_set_age(&ctx, S("old"), 14) == LSAPI_E_ARGUMENT);
    CHECK(lsapi_impl_player_set_age(&ctx, S("adult"), 15) == LSAPI_OK && asked_age == 1);
    answer = 2;
    modrt_travel_frame();
    CHECK(settled == 3 && last_promise == 15 && !strcmp(last_json, "{\"done\":true,\"map\":null,\"why\":null}"));
    CHECK(lsapi_impl_player_set_age(&ctx, S("child"), 16) == LSAPI_OK && asked_age == 0);
    answer = -2;
    modrt_travel_frame();
    CHECK(settled == 4 && strstr(last_json, "\"done\":false") && strstr(last_json, "replaced"));

    /* not taken in 1800 frames: cancelled, done false */
    CHECK(lsapi_impl_world_travel(&ctx, S("MapA_Child"), 17) == LSAPI_OK && asked_index == 0);
    answer = 0;
    for (int i = 0; i < 1799; i++) modrt_travel_frame();
    CHECK(settled == 4 && !cancelled);
    modrt_travel_frame();
    CHECK(settled == 5 && cancelled == 1 && strstr(last_json, "not taken"));
    puts("travel: ok");
    return 0;
}
