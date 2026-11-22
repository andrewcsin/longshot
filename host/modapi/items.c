/* The module longshot/items (modapi/schema/items.toml): its events from the item service (host/game/items.h) and the mods'
   grants, with their queue kept on the PC. What the game's item path is and what each piece covers: docs/dev/reference/items.md.

   Events. While a running mod holds items.read or items.grant, the service watches (its sites on, the flags compared at
   each poll) and is polled after `update` at the acquire phase (loader.c, modrt_items_frame): each check it reports fires
   `items.checked`, each add `items.granted`, in the order the game made them. With no such mod nothing is watched.

   Grants. `grant(item, { count, key })` puts a grant in its mod's queue: (mod, item, count, key), in one of three states:

     queued   waits; at most one grant a frame is given, when the game can take one (game_items_ready) and its mod runs
     given    the game took it since its last save: a save loaded (the service's `reloaded`) puts it back to queued, since
              the save loaded does not have it; so does the next start of the game, which always begins from a save
     saved    the game was asked to save after it was given (the service's `saved`): it is in the save. A grant with a key
              is kept as saved for ever, so the key stays known; one without is dropped then

   The queue is one file in the player's user folder (beside longshot_options.ini), longshot_mod_items.txt, written whole
   at each change (host/hos_atomic_file.h): a crash loses no grant. One line a grant, `<q|g|s> <count> <mod id> <item>
   <key>`, the key %-escaped and `-` for none. It is per mod and not per save slot: two save slots share it (docs/dev/reference/items.md
   says what that means; save profiles, milestone M6, give each its own). */
#include "modrt.h"
#include "modrt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/items.h"
#include "hos_atomic_file.h"
#include "options_path.h"

#define GRANTS_MAX 65536
#define KEY_MAX 200
/* (the file's most: GRANTS_MAX lines of the longest (a 600-character key, a 127-byte id, a 63-byte item) fit, so it is
   always read whole; past it the rest is not read, and the log says so loudly: keys are never forgotten quietly) */
#define JOURNAL_MAX ((size_t)GRANTS_MAX * 820)
/* the grants with a key a mod keeps (each kept for ever, so its key stays known): past it a grant with a key is
   LimitError, said in the log, rather than the file growing without end */
#define KEYED_PER_MOD 16384
/* frames after a grant was given in which a reload only the flags tell of (no save.load) leaves it given: giving an item
   can replace the flags' container, which reads as a load, and the grant was given again every frame (the feature
   suite's first game run, 2026-11-20: a bomb bag 428 times) */
#define GIVEN_GRACE_FRAMES 600
/* frames a grant waits after the game took nothing of it (a full pouch) before it is tried again */
#define FULL_RETRY_FRAMES 300
#define JOURNAL_NAME "longshot_mod_items.txt"

enum { G_QUEUED, G_GIVEN, G_SAVED };

typedef struct {
    char *mod;       /* the mod's id (malloc'd) */
    char *key;       /* "" for none (malloc'd) */
    char item[GAME_ITEM_NAME];
    int count, state;
    uint32_t tag;    /* this session's number for the add the game reports back (0: not given this session) */
    int64_t retry;   /* the frame (frames_seen) from which it is tried again (a full pouch took nothing of it); 0 now */
    int64_t given_at; /* the frame it was given (frames_seen), for GIVEN_GRACE_FRAMES */
    int told_full;   /* (a full pouch said once in the log for it) */
} Grant;

static Grant *grants;
static int ngrants, capgrants;
static int journal_read;   /* (the file read: once, at the first use) */
static uint32_t next_tag = 1;

/* ---- the file ---- */

static const char state_char[] = "qgs";   /* (G_QUEUED, G_GIVEN, G_SAVED) */

/* key %-escaped into out: [A-Za-z0-9._~:/] as they are, every other byte %XX; "-" for an empty key */
static size_t key_escape(const char *key, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t k = 0;
    if (!*key) return cap > 1 ? (out[0] = '-', out[1] = 0, 1) : 0;
    for (const unsigned char *p = (const unsigned char *)key; *p && k + 4 < cap; p++) {
        const unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
            c == '~' || c == ':' || c == '/')
            out[k++] = (char)c;
        else
            out[k++] = '%', out[k++] = hex[c >> 4], out[k++] = hex[c & 15];
    }
    out[k] = 0;
    return k;
}

static int hexval(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* the escaped key back, into out (cap bytes): 1, or 0 when it is not one key_escape writes */
static int key_unescape(const char *in, char *out, size_t cap) {
    size_t k = 0;
    if (!strcmp(in, "-")) return out[0] = 0, 1;
    for (const char *p = in; *p; p++) {
        if (k + 1 >= cap) return 0;
        if (*p == '%') {
            const int a = hexval(p[1]), b = a >= 0 ? hexval(p[2]) : -1;
            if (b < 0) return 0;
            out[k++] = (char)(a << 4 | b), p += 2;
        } else {
            out[k++] = *p;
        }
    }
    out[k] = 0;
    return k > 0 && k <= KEY_MAX;
}

/* the journal's path: the options file's folder, "" when there is none (the queue is then this session's only) */
static const char *journal_path(void) {
    static char path[HOS_AF_PATH];
    if (path[0]) return path;
    const char *o = hos_options_file();
    if (!o || !o[0]) return "";
    const char *base = hos_af_base(o);
    const size_t dir = (size_t)(base - o);
    if (dir + sizeof JOURNAL_NAME >= sizeof path) return "";
    memcpy(path, o, dir);
    memcpy(path + dir, JOURNAL_NAME, sizeof JOURNAL_NAME);
    return path;
}

static Grant *grant_add(const char *mod, const char *item, int count, const char *key, int state) {
    if (ngrants >= GRANTS_MAX) return NULL;
    if (ngrants == capgrants) {
        const int cap = capgrants ? capgrants * 2 : 64;
        Grant *g = (Grant *)realloc(grants, (size_t)cap * sizeof *g);
        if (!g) return NULL;
        grants = g, capgrants = cap;
    }
    Grant *g = &grants[ngrants];
    memset(g, 0, sizeof *g);
    g->mod = strdup(mod), g->key = strdup(key);
    if (!g->mod || !g->key) {
        free(g->mod), free(g->key);
        return NULL;
    }
    snprintf(g->item, sizeof g->item, "%s", item);
    g->count = count, g->state = state;
    ngrants++;
    return g;
}

static void grant_remove(int i) {
    free(grants[i].mod), free(grants[i].key);
    memmove(&grants[i], &grants[i + 1], (size_t)(ngrants - i - 1) * sizeof *grants);
    ngrants--;
}

/* One line of the journal into the queue: 1, or 0 when it is not one this file writes (skipped, and said) */
int modrt_items_parse_line(const char *line) {
    /* (key_esc: the longest escaped key, 3 * KEY_MAX, and one more so a longer one is seen, not cut to fit; %603s writes
       at most 604 bytes with its NUL) */
    char st[4], mod[128], item[GAME_ITEM_NAME + 1], key_esc[3 * KEY_MAX + 4], key[KEY_MAX + 1];
    _Static_assert(3 * KEY_MAX + 4 == 604, "the escaped key's width in the sscanf below");
    int count = 0;
    if (sscanf(line, "%3s %d %127s %64s %603s", st, &count, mod, item, key_esc) != 5 || st[1] || count < 1 ||
        count > 999 || strlen(key_esc) > 3 * KEY_MAX || !game_item_name_ok(item, strlen(item)) ||
        !key_unescape(key_esc, key, sizeof key))
        return 0;
    const char *at = strchr(state_char, st[0]);
    if (!at || !st[0]) return 0;
    int state = (int)(at - state_char);
    if (state == G_GIVEN) state = G_QUEUED;   /* (a new start begins from a save, which does not have it) */
    return grant_add(mod, item, count, key, state) != NULL;
}

static int journal_frozen;   /* (the file was too big to read whole: never written over this session) */

static void journal_load(void) {
    if (journal_read) return;
    journal_read = 1;
    const char *path = journal_path();
    if (!path[0]) {
        hos_log_at(MODRT_LOG_WARN, "items: no user folder: the mods' grants are kept for this session only");
        return;
    }
    FILE *f = fopen(path, "rb");   /* (a UTF-8 path: the game's code page is UTF-8, tests/test_utf8_paths.py) */
    if (!f) return;
    char line[1024];
    int bad = 0, n = 0;
    size_t total = 0;
    while (fgets(line, sizeof line, f) && total < JOURNAL_MAX) {
        total += strlen(line);
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        if (modrt_items_parse_line(line)) n++;
        else bad++;
    }
    if (total >= JOURNAL_MAX && !feof(f)) {   /* (never written over: what was not read would be lost with it) */
        journal_frozen = 1;
        hos_log_at(MODRT_LOG_ERROR, "items: %s is larger than %zu bytes: the rest of it is not read, and it is not written "
                   "this session (its grants and keys stay as they are in it)", JOURNAL_NAME, JOURNAL_MAX);
    }
    fclose(f);
    hos_log_at(bad ? MODRT_LOG_WARN : MODRT_LOG_INFO, "items: %d grant(s) of the mods read from %s%s", n, JOURNAL_NAME,
               bad ? " (some lines were not grants: skipped)" : "");
}

/* The queue as the file's text (malloc'd; *len its length), NULL when out of memory */
char *modrt_items_format(size_t *len) {
    size_t cap = 64 + (size_t)ngrants * (24 + 128 + GAME_ITEM_NAME + 3 * KEY_MAX), k = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    k += (size_t)snprintf(out, cap, "# Longshot: the grants of script mods (items.grant). Written by the game: do not edit.\n");
    for (int i = 0; i < ngrants && k < cap; i++) {
        char esc[3 * KEY_MAX + 2];
        key_escape(grants[i].key, esc, sizeof esc);
        k += (size_t)snprintf(out + k, cap - k, "%c %d %s %s %s\n", state_char[grants[i].state], grants[i].count,
                              grants[i].mod, grants[i].item, esc);
    }
    *len = k < cap ? k : cap - 1;
    return out;
}

static int journal_dirty;   /* (a change not written yet: written once at the frame's end, modrt_items_frame) */

static void journal_write(void) {
    journal_dirty = 0;
    const char *path = journal_path();
    if (!path[0] || journal_frozen) return;
    size_t len = 0;
    char *text = modrt_items_format(&len);
    static int told;
    if (!text || !hos_atomic_write(path, text, len))
        if (!told++) hos_log_at(MODRT_LOG_ERROR, "items: %s could not be written: the mods' grants may be lost", JOURNAL_NAME);
    free(text);
}

/* ---- the services ---- */

static int holds(const ModRt *m, lsapi_permission p) { return !m->stopped && (m->granted >> p & 1u); }

static int find_key(const char *mod, const char *key) {
    for (int i = 0; i < ngrants; i++)
        if (!strcmp(grants[i].mod, mod) && !strcmp(grants[i].key, key)) return i;
    return -1;
}

/* (longshot) an item a mod's content declared, by its id ("owner/name:id", ":id" the mod's own: host/modapi/content.c), as
   its game name; any other text as it is */
static lsapi_str mod_item(lsapi_ctx *ctx, lsapi_str item) {
    static char named[GAME_ITEM_NAME];
    if (memchr(item.ptr, ':', item.len) && modrt_content_resolve(ctx->mod->id, item.ptr, item.len, named, sizeof named))
        return (lsapi_str){named, strlen(named)};
    return item;
}

lsapi_status lsapi_impl_items_grant(lsapi_ctx *ctx, lsapi_str item, const lsapi_grant_options *options,
                                    lsapi_grant_state *out) {
    char name[GAME_ITEM_NAME], k[KEY_MAX + 1];
    /* (the options record: each field may be left out, never null: one with no key) */
    const int64_t count = options->has_count ? options->count : 1;
    const lsapi_str key = options->has_key ? options->key : (lsapi_str){"", 0};
    item = mod_item(ctx, item);
    if (!game_item_name_ok(item.ptr, item.len)) {
        modrt_message(ctx, "\"%.*s\" is not an item's name (the game's actor names: letters, digits and _, as Item_Bomb)",
                      (int)(item.len > 64 ? 64 : item.len), item.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    if (count < 1 || count > 999) {
        modrt_message(ctx, "count: 1 to 999, not %lld", (long long)count);
        return LSAPI_E_ARGUMENT;
    }
    if ((options->has_key && !key.len) || key.len > KEY_MAX || memchr(key.ptr, 0, key.len)) {
        modrt_message(ctx, "key: 1 to %d bytes, without a NUL (leave it out for none)", KEY_MAX);
        return LSAPI_E_ARGUMENT;
    }
    memcpy(name, item.ptr, item.len), name[item.len] = 0;
    memcpy(k, key.ptr, key.len), k[key.len] = 0;
    journal_load();
    if (k[0] && find_key(ctx->mod->id, k) >= 0) {
        *out = LSAPI_GRANT_STATE_KNOWN;
        return LSAPI_OK;
    }
    if (k[0]) {   /* (a key is kept for ever: a mod's keys are capped, and said, rather than the file growing without end) */
        int keyed = 0;
        for (int i = 0; i < ngrants; i++) keyed += grants[i].key[0] && !strcmp(grants[i].mod, ctx->mod->id);
        if (keyed >= KEYED_PER_MOD) {
            static int told;
            if (!told++)
                hos_log_at(MODRT_LOG_WARN, "items: %s has %d grants with a key, the most a mod keeps: more are refused",
                           ctx->mod->id, KEYED_PER_MOD);
            modrt_message(ctx, "the mod has %d grants with a key, the most it may keep", KEYED_PER_MOD);
            return LSAPI_E_LIMIT;
        }
    }
    if (!grant_add(ctx->mod->id, name, (int)count, k, G_QUEUED)) {
        modrt_message(ctx, "the grants' queue is full (%d) or out of memory", GRANTS_MAX);
        return LSAPI_E_LIMIT;
    }
    journal_dirty = 1;
    *out = LSAPI_GRANT_STATE_QUEUED;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_items_pending(lsapi_ctx *ctx, int64_t *out) {
    journal_load();
    int64_t n = 0;
    for (int i = 0; i < ngrants; i++) n += grants[i].state == G_QUEUED && !strcmp(grants[i].mod, ctx->mod->id);
    *out = n;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_items_held(lsapi_ctx *ctx, lsapi_str item, bool *present, int64_t *out) {
    char name[GAME_ITEM_NAME];
    *present = false, *out = 0;
    item = mod_item(ctx, item);
    if (!game_item_name_ok(item.ptr, item.len)) {
        modrt_message(ctx, "\"%.*s\" is not an item's name (the game's actor names: letters, digits and _, as Item_Bomb)",
                      (int)(item.len > 64 ? 64 : item.len), item.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    memcpy(name, item.ptr, item.len), name[item.len] = 0;
    const int n = game_items_held(name);
    if (n >= 0) *present = true, *out = n;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_items_remove(lsapi_ctx *ctx, lsapi_str item, const lsapi_remove_options *options, bool *out) {
    char name[GAME_ITEM_NAME];
    *out = false;
    item = mod_item(ctx, item);
    if (!game_item_name_ok(item.ptr, item.len)) {
        modrt_message(ctx, "\"%.*s\" is not an item's name (the game's actor names: letters, digits and _, as Item_Bomb)",
                      (int)(item.len > 64 ? 64 : item.len), item.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    const int64_t count = options && options->has_count ? options->count : 1;
    if (count < 1 || count > 999) {
        modrt_message(ctx, "a remove's count is 1 to 999, not %lld", (long long)count);
        return LSAPI_E_ARGUMENT;
    }
    memcpy(name, item.ptr, item.len), name[item.len] = 0;
    if (!game_items_ready()) return LSAPI_OK;   /* (out of play, in an event, loading: nothing taken, false) */
    const int r = game_items_take(name, (int)count);
    if (r < 0) {
        modrt_message(ctx, "the game takes no \"%s\" (no pouch content of that name, or this build cannot)", name);
        return LSAPI_E_UNKNOWN_NAME;
    }
    *out = r == 1;
    if (*out) hos_log_at(MODRT_LOG_INFO, "items: %s took %lld %s", ctx->mod->id, (long long)count, name);
    return LSAPI_OK;
}

/* ---- the frame: the service's events, then one grant given ---- */

static void on_checked(void *user, const GameItemCheck *e) {
    (void)user;
    char id[17], location[64 + 1 + 17];
    snprintf(id, sizeof id, "%016llx", (unsigned long long)e->id);
    const size_t map_len = strnlen(e->map, sizeof e->map);
    const int map_ok = map_len && modrt_utf8(e->map, map_len);   /* (the game's names are ASCII; anything else: "") */
    snprintf(location, sizeof location, "%s/%s", map_ok ? e->map : "", id);
    const lsapi_item_checked_event ev = {{location, strlen(location)}, {map_ok ? e->map : "", map_ok ? map_len : 0},
                                         {id, 16}, e->resets != 0};
    lsapi_fire_items_checked(&ev);
}

/* the given grants with no key a save dropped, by their tag: the add the game made may be reported after the save was
   asked for, and still names its mod (on_granted). A ring: the newest RECENT */
#define RECENT 64
static struct { uint32_t tag; char mod[128]; } recent[RECENT];
static int recent_next;

static void on_granted(void *user, const GameItemGrant *e) {
    (void)user;
    const size_t n = strnlen(e->item, sizeof e->item);
    if (!n || !modrt_utf8(e->item, n)) return;
    lsapi_item_granted_event ev;
    memset(&ev, 0, sizeof ev);
    ev.item = (lsapi_str){e->item, n};
    ev.count = e->count;
    ev.reason = e->reason >= 0 && e->reason < GAME_ITEM_REASONS ? (lsapi_item_reason)e->reason : LSAPI_ITEM_REASON_UNKNOWN;
    for (int i = 0; e->tag && i < ngrants; i++)
        if (grants[i].tag == e->tag) {
            ev.has_mod = true, ev.mod = (lsapi_str){grants[i].mod, strlen(grants[i].mod)};
            if (grants[i].key[0]) ev.has_key = true, ev.key = (lsapi_str){grants[i].key, strlen(grants[i].key)};
            break;
        }
    for (int i = 0; e->tag && !ev.has_mod && i < RECENT; i++)   /* (one a save dropped before its add was reported) */
        if (recent[i].tag == e->tag) ev.has_mod = true, ev.mod = (lsapi_str){recent[i].mod, strlen(recent[i].mod)};
    lsapi_fire_items_granted(&ev);
}

static int64_t frames_seen;   /* (modrt_items_frame's calls: the clock of a full pouch's retry and of a give's grace) */

static void on_reloaded(void *user, int certain) {
    (void)user;
    int back = 0, kept = 0;
    for (int i = 0; i < ngrants; i++) {
        if (grants[i].state != G_GIVEN) continue;
        if (!certain && frames_seen - grants[i].given_at < GIVEN_GRACE_FRAMES) {   /* (its own give, most likely) */
            kept++;
            continue;
        }
        grants[i].state = G_QUEUED, back++;
    }
    static int told;
    if (kept && !told++)
        hos_log_at(MODRT_LOG_INFO, "items: the flags changed as a load changes them, with no save loaded, just after a grant "
                   "was given: the grants given since stay given");
    if (back) {
        hos_log_at(MODRT_LOG_INFO, "items: a save was loaded: %d grant(s) of the mods given since the last save will be "
                   "given again", back);
        journal_dirty = 1;
    }
}

static void on_saved(void *user) {
    (void)user;
    int changed = 0;
    for (int i = ngrants - 1; i >= 0; i--) {
        if (grants[i].state != G_GIVEN) continue;
        changed = 1;
        if (grants[i].key[0]) {
            grants[i].state = G_SAVED;
        } else {
            if (grants[i].tag) {
                recent[recent_next].tag = grants[i].tag;
                snprintf(recent[recent_next].mod, sizeof recent[recent_next].mod, "%s", grants[i].mod);
                recent_next = (recent_next + 1) % RECENT;
            }
            grant_remove(i);
        }
    }
    if (changed) journal_dirty = 1;
}

static const GameItemsSink sink = {on_checked, on_granted, on_reloaded, on_saved};

/* the running mod of that id, when it holds items.grant */
static int grant_runs(const char *mod) {
    for (int k = 0; k < modrt_nrunning; k++)
        if (!strcmp(modrt_running[k]->id, mod)) return holds(modrt_running[k], LSAPI_PERM_ITEMS_GRANT);
    return 0;
}

static void give_one(void) {
    int i = 0;
    for (; i < ngrants; i++)
        if (grants[i].state == G_QUEUED && grants[i].retry <= frames_seen && grant_runs(grants[i].mod)) break;
    if (i == ngrants || !game_items_ready()) return;
    Grant *g = &grants[i];
    if (!next_tag) next_tag = 1;   /* (never 0: 0 is the game's own adds) */
    g->tag = next_tag++;
    const int r = game_items_give(g->item, g->count, g->tag);
    if (r == 0) return;   /* (not now: the next frame tries again) */
    if (r == GAME_ITEMS_FULL) {   /* (the game ran it and took nothing: no room. It waits, and is tried again later) */
        g->retry = frames_seen + FULL_RETRY_FRAMES, g->tag = 0;
        if (!g->told_full++)
            hos_log_at(MODRT_LOG_INFO, "items: no room for %d %s from %s: the grant waits and is tried again", g->count,
                       g->item, g->mod);
        return;
    }
    if (r > 0) {
        g->state = G_GIVEN, g->given_at = frames_seen;
    } else {
        hos_log_at(MODRT_LOG_WARN, "items: the game would not take %d %s from %s: the grant is dropped", g->count, g->item,
                   g->mod);
        grant_remove(i);
    }
    journal_dirty = 1;
}

void modrt_items_frame(void) {
    frames_seen++;
    int read = 0, grant = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        read |= holds(modrt_running[k], LSAPI_PERM_ITEMS_READ);
        grant |= holds(modrt_running[k], LSAPI_PERM_ITEMS_GRANT);
    }
    const int watch = (read || grant) && game_items_features();
    if (watch != game_items_watching()) game_items_watch(watch);
    if (watch) {
        if (grant) journal_load();
        game_items_poll(&sink, NULL);
        if (grant && (game_items_features() & GAME_ITEMS_GIVE)) give_one();
    }
    /* (the grants' file once a frame at most, when anything changed: one write, not one a grant) */
    if (journal_dirty) journal_write();
}
