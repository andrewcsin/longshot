/* longshot/game's moments (modapi/schema/game.toml mapLoading, mapLoaded, saveWriting, flagChanged, paused) over the
   game's watch service (host/game/watch.h) and its pause manager (host/game/pause.h game_pause_types). What each comes from in the game and how sure it is: docs/dev/reference/game-events.md;
   for authors, assets/modding/docs/game-events.md.

   paused (order 23) is the game's own pause, the pause manager holding one of the pause menu's types or the game over
   screen's (GAME_PAUSE_MENU_TYPES), and the mods' (camera.c modrt_pause_held), compared with the last frame's: read only
   while a running mod granted state.read listens, the first read a baseline that tells nothing.

   Each frame, after dev.reloading and lifecycle.stopping (orders 19 to 23: host/modapi/loader.c on_update), the running mods' subscriptions are
   looked at: the maps are watched while some running mod granted state.read listens to mapLoading or mapLoaded, the save
   requests while one listens to saveWriting, and the flags the flagChanged listeners name (their filters, which on()
   requires: the event's filter_required) are the service's watched set, each name hashed once (the game's name hash,
   modrt_game_flag_hash). Then the service is polled and what it saw fired. With no listener, every watch is off and
   nothing of the game is read (parity gate 5); with no mod running, the loader still calls this once so the last
   watches go off.

   A flag's payload names it as the listener's filter did (filter_takes compares the text): two names of one hash (a
   collision, or the same name twice) are each told. */
#include "modrt_internal.h"
#include "mod_content.h"

#include <stdlib.h>
#include <string.h>

#include "game/pause.h"
#include "game/watch.h"

#define FLAG_NAME 256   /* a watched flag's name, at most this many bytes */

static int listens(const ModRt *m) { return !m->stopped && (m->granted >> LSAPI_PERM_STATE_READ & 1u); }

/* the watched names this frame: their text (copied: a listener's off() frees its filter) and hash */
static struct { char name[FLAG_NAME]; size_t len; uint32_t hash; } names[GAME_WATCH_FLAGS_MAX];
static int nnames;
static uint32_t hashes[GAME_WATCH_FLAGS_MAX];   /* (distinct, for the service) */
static int nhashes;
static int told_full;

/* a name added to the frame's list (once); 0 when the list is full */
static int add_name(const lsapi_str *flag) {
    const uint32_t h = modrt_game_flag_hash(flag->ptr, flag->len);
    for (int i = 0; i < nnames; i++)
        if (names[i].hash == h && names[i].len == flag->len && !memcmp(names[i].name, flag->ptr, flag->len)) return 1;
    if (nnames == GAME_WATCH_FLAGS_MAX || flag->len > FLAG_NAME) return 0;
    memcpy(names[nnames].name, flag->ptr, flag->len);
    names[nnames].len = flag->len, names[nnames].hash = h;
    nnames++;
    int seen = 0;
    for (int i = 0; i < nhashes && !seen; i++) seen = hashes[i] == h;
    if (!seen) hashes[nhashes++] = h;
    return 1;
}

static const lsapi_flag_filter *flag_filter(const ModRtSub *s) {
    if (s->event != LSAPI_EVENT_GAME_FLAG_CHANGED || JS_IsUndefined(s->fn) || !s->match) return NULL;
    const lsapi_flag_filter *f = (const lsapi_flag_filter *)s->match;
    return f->has_flag ? f : NULL;
}

/* (the service's sinks: fired at once, at the acquire phase) */
static void on_loading(void *user, const char *from) {
    (void)user;
    lsapi_map_loading e;
    memset(&e, 0, sizeof e);
    e.frame = modrt_frame_no;
    if (from[0]) e.has_from = true, e.from = (lsapi_str){from, strlen(from)};
    lsapi_fire_game_map_loading(&e);
}
static void on_loaded(void *user, const char *map, const char *from) {
    (void)user;
    lsapi_map_loaded e;
    memset(&e, 0, sizeof e);
    e.frame = modrt_frame_no;
    e.map = (lsapi_str){map, strlen(map)};
    if (from[0]) e.has_from = true, e.from = (lsapi_str){from, strlen(from)};
    lsapi_fire_game_map_loaded(&e);
}
static void on_flag(void *user, uint32_t hash, int64_t value, int64_t previous) {
    (void)user;
    for (int i = 0; i < nnames; i++) {
        if (names[i].hash != hash) continue;
        const lsapi_flag_change e = {modrt_frame_no, {names[i].name, names[i].len}, value, previous};
        lsapi_fire_game_flag_changed(&e);
    }
}

/* the pause as the last frame saw it (paused_seen 0: no baseline yet, as when nothing listened) */
static int paused_seen, was_game, was_mod;

static void pause_poll(void) {
    uint32_t held = 0;
    const int game = game_pause_types(&held) && (held & GAME_PAUSE_MENU_TYPES) != 0;
    const int mod = modrt_pause_held() != 0;
    if (paused_seen && (game != was_game || mod != was_mod)) {
        const lsapi_game_paused e = {modrt_frame_no, game || mod, game != 0, mod != 0};
        lsapi_fire_game_paused(&e);
    }
    paused_seen = 1, was_game = game, was_mod = mod;
}

void modrt_game_events_frame(void) {
    int maps = 0, saves = 0, full = 0, pauses = 0;
    nnames = 0, nhashes = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (!listens(m)) continue;
        for (int i = 0; i < m->nsubs; i++) {
            const ModRtSub *s = &m->subs[i];
            if (JS_IsUndefined(s->fn)) continue;
            maps |= s->event == LSAPI_EVENT_GAME_MAP_LOADING || s->event == LSAPI_EVENT_GAME_MAP_LOADED;
            saves |= s->event == LSAPI_EVENT_GAME_SAVE_WRITING;
            pauses |= s->event == LSAPI_EVENT_GAME_PAUSED;
            const lsapi_flag_filter *f = flag_filter(s);
            if (f && !add_name(&f->flag)) full = 1;
        }
    }
    maps = maps && lsapi_host_feature(LSAPI_FEATURE_GAME_MAP_LOADING);
    saves = saves && lsapi_host_feature(LSAPI_FEATURE_GAME_SAVE_WRITING);
    if (!lsapi_host_feature(LSAPI_FEATURE_GAME_FLAG_CHANGED)) nnames = nhashes = 0;
    if (full && !told_full++)   /* (on() refuses past the limit: only names given before a permission came back) */
        hos_log_at(MODRT_LOG_WARN, "script runtime: more than %d flags named by flagChanged listeners: the first %d are "
                   "watched", GAME_WATCH_FLAGS_MAX, GAME_WATCH_FLAGS_MAX);

    if (maps != game_watch_maps_on()) game_watch_maps(maps);
    if (saves != game_watch_saves_on()) game_watch_saves(saves);
    if (nhashes || game_watch_flags_count()) game_watch_flags_set(hashes, nhashes);

    if (maps) {
        static const GameMapSink sink = {on_loading, on_loaded};
        game_watch_maps_poll(&sink, NULL);
    }
    if (saves)
        for (int n = game_watch_saves_take(); n > 0; n--) {   /* (each request its own event: two in a frame, two) */
            const lsapi_save_writing e = {modrt_frame_no};
            lsapi_fire_game_save_writing(&e);
        }
    if (nhashes) game_watch_flags_poll(on_flag, NULL);
    if (pauses) pause_poll();
    else paused_seen = 0;   /* (no listener: nothing read; the next listener's first frame is a baseline) */
}

/* (modrt_internal.h: game.flags' names and flagChanged's, here beside the watch, which every runtime build links) */
int modrt_flag_name(const ModRt *m, lsapi_str name, char *buf, size_t cap, lsapi_str *out) {
    *out = name;
    if (!memchr(name.ptr, ':', name.len)) return 1;
    if (!mod_content_flag_ref(m ? m->id : NULL, name.ptr, name.len, buf, cap)) return 0;
    *out = (lsapi_str){buf, strlen(buf)};
    return 1;
}

int modrt_watch_refused(ModRt *m, int event, void **match) {
    if (event != LSAPI_EVENT_GAME_FLAG_CHANGED) return 0;
    const lsapi_flag_filter *f = (const lsapi_flag_filter *)*match;
    if (f->flag.len && memchr(f->flag.ptr, ':', f->flag.len)) {   /* (":Sung": kept as the game's name, which the event tells) */
        char buf[MOD_CONTENT_NAME];
        lsapi_str named;
        if (!modrt_flag_name(m, f->flag, buf, sizeof buf, &named)) {
            char name[FLAG_NAME + 1];
            const size_t n = f->flag.len > FLAG_NAME ? FLAG_NAME : f->flag.len;
            memcpy(name, f->flag.ptr, n);
            name[n] = 0;
            modrt_throw(m, LSAPI_E_UNKNOWN_NAME, "flags", name, "longshot/game flagChanged.on(): no flag named \"%.80s\" "
                        "(\":id\" names one of your mod's content flags, \"<mod>:id\" another mod's)", name);
            return 1;
        }
        lsapi_flag_filter *g = (lsapi_flag_filter *)malloc(sizeof *g + named.len + 1);
        if (!g) {
            JS_ThrowOutOfMemory(m->cx);
            return 1;
        }
        char *text = (char *)(g + 1);
        memcpy(text, named.ptr, named.len);
        text[named.len] = 0;
        g->has_flag = true, g->flag = (lsapi_str){text, named.len};
        free(*match);
        *match = g, f = g;
    }
    if (f->flag.len < 1 || f->flag.len > FLAG_NAME) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/game flagChanged.on(): a flag's name is 1 to %d bytes "
                    "(this one is %zu)", FLAG_NAME, f->flag.len);
        return 1;
    }
    const uint32_t h = modrt_game_flag_hash(f->flag.ptr, f->flag.len);
    int64_t v;
    if (game_watch_flag_value(h, &v) == 0) {   /* (-1: the game's flags not made yet, so not known: taken) */
        char name[FLAG_NAME + 1];
        memcpy(name, f->flag.ptr, f->flag.len);
        name[f->flag.len] = 0;
        modrt_throw(m, LSAPI_E_UNKNOWN_NAME, "flags", name, "longshot/game flagChanged.on(): no flag named \"%.80s\" in "
                    "this game build", name);
        return 1;
    }
    /* (the distinct names watched with this one: the running mods' and this mod's own, which may not be running yet) */
    int distinct = 0, found = 0;
    static uint32_t seen[GAME_WATCH_FLAGS_MAX];
    for (int k = -1; k < modrt_nrunning && !found; k++) {
        const ModRt *o = k < 0 ? m : modrt_running[k];
        if (k >= 0 && o == m) continue;
        for (int i = 0; i < o->nsubs && !found; i++) {
            const lsapi_flag_filter *g = flag_filter(&o->subs[i]);
            if (!g) continue;
            const uint32_t gh = modrt_game_flag_hash(g->flag.ptr, g->flag.len);
            if (gh == h) found = 1;
            int dup = 0;
            for (int j = 0; j < distinct && !dup; j++) dup = seen[j] == gh;
            if (!dup && distinct < GAME_WATCH_FLAGS_MAX) seen[distinct++] = gh;
        }
    }
    if (!found && distinct >= GAME_WATCH_FLAGS_MAX) {
        modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/game flagChanged.on(): %d flags are watched already, all mods "
                    "together", GAME_WATCH_FLAGS_MAX);
        return 1;
    }
    return 0;
}
