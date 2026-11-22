/* longshot/world's destinations and travel, and longshot/player's setAge (modapi/schema/world.toml, player.toml): Link
   taken to another map, or made the other age, through the host's own map change (host/hos_main.c oot_teleport: the
   event request the game's entrances send, which the Debug tab's Teleport and Switch age and the control bridge use).

   An ask goes into the host's one queue of map changes (hos_oot_teleport_ask, hos_oot_age_ask: one at a time, a later
   ask replacing one not taken yet), is taken at Link's next update in play, and its outcome is read by ticket
   (hos_oot_teleport_result) at each acquire phase after update (modrt_travel_frame), which settles the mod's Promise.
   With nothing asked, a frame costs one load (parity gate 5). The destinations are the host's table (the Debug tab's
   names of the game's maps), nothing read from the game's files. */
#include "modrt.h"
#include "modrt_internal.h"

#include <stdio.h>
#include <string.h>

/* (host/hos_main.c: the Debug tab's destinations and the bridge's queue of map changes) */
int hos_oot_destination(int index, const char **child, const char **adult);
int hos_oot_teleport_ask(int index);
int hos_oot_age_ask(int adult);
int hos_oot_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted);
void hos_oot_teleport_cancel(int ticket);

#define TRAVEL_WAIT_FRAMES 1800   /* an ask not taken in this many frames (30 s at 60): cancelled, done false */
#define TRAVELS 8                 /* asks waiting at once (all mods): one is taken, the others replaced */

typedef struct {
    lsapi_promise promise;   /* 0: a free slot */
    int ticket;
    int64_t frames;          /* frames waited */
    int age;                 /* 1: an age switch (its "already" is done) */
} Travel;
static Travel travels[TRAVELS];
static int ntravels;

static void settle(lsapi_promise p, int done, const char *map, const char *why) {
    char json[400], m[120] = "null", w[200] = "null";
    if (map && *map) snprintf(m, sizeof m, "\"%.100s\"", map);
    if (why && *why) {   /* (the host's own words: no quote or backslash in them, cut short) */
        size_t k = 0;
        w[k++] = '"';
        for (const char *s = why; *s && k + 2 < sizeof w; s++) w[k++] = (*s == '"' || *s == '\\' || (unsigned char)*s < 0x20) ? ' ' : *s;
        w[k++] = '"', w[k] = 0;
    }
    const int n = snprintf(json, sizeof json, "{\"done\":%s,\"map\":%s,\"why\":%s}", done ? "true" : "false", m, w);
    lsapi_value v;
    v.kind = LSAPI_V_JSON, v.as.s = (lsapi_str){json, n > 0 ? (size_t)n : 0};
    lsapi_host_settle(p, LSAPI_OK, &v, NULL);
}

static int queue(lsapi_ctx *ctx, int ticket, int age, lsapi_promise promise) {
    int i = 0;
    while (i < TRAVELS && travels[i].promise) i++;
    if (i == TRAVELS || ticket <= 0) {   /* (more waiting than any game takes: the oldest is replaced anyway) */
        settle(promise, 0, NULL, ticket <= 0 ? "the game has no such destination" : "too many travels waiting");
        return 1;
    }
    travels[i] = (Travel){promise, ticket, 0, age};
    ntravels++;
    hos_log_at(MODRT_LOG_INFO, "travel: %s asked for %s (ticket %d)", ctx->mod->id, age ? "an age switch" : "a map change", ticket);
    return 1;
}

lsapi_status lsapi_impl_world_destinations(lsapi_ctx *ctx, lsapi_json *out) {
    static char json[16384];
    size_t k = 0;
    const char *child, *adult;
    json[k++] = '[';
    for (int i = 0; hos_oot_destination(i, &child, &adult) && k + 300 < sizeof json; i++) {
        k += (size_t)snprintf(json + k, sizeof json - k, "%s{\"child\":%s%.100s%s,\"adult\":%s%.100s%s}", i ? "," : "",
                              child ? "\"" : "", child ? child : "null", child ? "\"" : "",
                              adult ? "\"" : "", adult ? adult : "null", adult ? "\"" : "");
    }
    json[k++] = ']', json[k] = 0;
    (void)ctx;
    *out = (lsapi_json){json, k};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_travel(lsapi_ctx *ctx, lsapi_str map, lsapi_promise promise) {
    const char *child, *adult;
    for (int i = 0; hos_oot_destination(i, &child, &adult); i++) {
        if ((child && strlen(child) == map.len && !memcmp(child, map.ptr, map.len)) ||
            (adult && strlen(adult) == map.len && !memcmp(adult, map.ptr, map.len))) {
            queue(ctx, hos_oot_teleport_ask(i), 0, promise);
            return LSAPI_OK;
        }
    }
    modrt_message(ctx, "\"%.*s\" is no destination's map (world.destinations() lists them)", (int)(map.len > 80 ? 80 : map.len), map.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_player_set_age(lsapi_ctx *ctx, lsapi_str age, lsapi_promise promise) {
    const int adult = age.len == 5 && !memcmp(age.ptr, "adult", 5);
    if (!adult && !(age.len == 5 && !memcmp(age.ptr, "child", 5))) {
        modrt_message(ctx, "an age is \"child\" or \"adult\", not \"%.*s\"", (int)(age.len > 40 ? 40 : age.len), age.ptr);
        return LSAPI_E_ARGUMENT;
    }
    queue(ctx, hos_oot_age_ask(adult), 1, promise);
    return LSAPI_OK;
}

void modrt_travel_frame(void) {
    if (!ntravels) return;
    for (int i = 0; i < TRAVELS; i++) {
        Travel *t = &travels[i];
        if (!t->promise) continue;
        char why[120] = "", map[96] = "";
        int accepted = 0;
        const int r = hos_oot_teleport_result(t->ticket, why, sizeof why, map, sizeof map, &accepted);
        if (r == 0 && ++t->frames < TRAVEL_WAIT_FRAMES) continue;
        if (r == 0) {
            hos_oot_teleport_cancel(t->ticket);
            settle(t->promise, 0, NULL, "not taken: Link was not in play (a menu, an event, a load) for 30 s");
        } else if (r == 1) {
            settle(t->promise, 1, map, accepted ? NULL : "the game's event manager did not take the request");
        } else if (r == 2) {
            settle(t->promise, 1, NULL, NULL);   /* (an age switch: Link was that age already) */
        } else if (r == -1) {
            settle(t->promise, 0, NULL, why[0] ? why : "refused");
        } else {
            settle(t->promise, 0, NULL, "replaced by a later travel (a mod's, the Debug tab's or the control bridge's)");
        }
        t->promise = 0;
        ntravels--;
    }
}
