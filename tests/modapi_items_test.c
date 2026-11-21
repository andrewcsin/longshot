/* The `items` namespace's host side (host/modapi/items.c) with a scripted item service in place of host/game/items.c, for
   tests/test_game_items.py: the grants' queue and its file, keys, the states through a save and a load, one grant a frame to
   running mods only, and the events' payloads. argv[1]: a folder of the test's own (the user folder). */
#include "modrt_internal.h"
#include "game/items.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* ---- the host and the runtime, as items.c sees them ---- */
static char options[1024], journal[1024], said[1024];
const char *hos_options_file(void) { return options; }
void hos_log_at(int level, const char *fmt, ...) {
    (void)level;
    va_list a;
    va_start(a, fmt);
    vsnprintf(said, sizeof said, fmt, a);
    va_end(a);
}
void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(ctx->mod->message, sizeof ctx->mod->message, fmt, a);
    va_end(a);
}
int modrt_utf8(const char *s, size_t n) { (void)s, (void)n; return 1; }
static ModRt mod_a, mod_b;
static ModRt *running[2];
ModRt **modrt_running = running;
int modrt_nrunning;

/* what fired: the last payload of each event, copied */
static int nchecked, ngranted;
static char loc[128], gitem[64], gmod[64], gkey[256], gid[32];
static int64_t gcount;
static int greason, ghas_mod, ghas_key, gresets;
static void copy(char *dst, size_t cap, lsapi_str s) { snprintf(dst, cap, "%.*s", (int)s.len, s.ptr); }
void lsapi_host_fire(int event, const void *payload) {
    if (event == LSAPI_EVENT_ITEMS_CHECKED) {
        const lsapi_item_checked_event *e = (const lsapi_item_checked_event *)payload;
        nchecked++, copy(loc, sizeof loc, e->location), copy(gid, sizeof gid, e->id), gresets = e->resets;
    } else if (event == LSAPI_EVENT_ITEMS_GRANTED) {
        const lsapi_item_granted_event *e = (const lsapi_item_granted_event *)payload;
        ngranted++, copy(gitem, sizeof gitem, e->item), gcount = e->count, greason = (int)e->reason;
        ghas_mod = e->has_mod, ghas_key = e->has_key;
        gmod[0] = gkey[0] = 0;
        if (e->has_mod) copy(gmod, sizeof gmod, e->mod);
        if (e->has_key) copy(gkey, sizeof gkey, e->key);
    }
}

/* ---- the item service, scripted ---- */
static int watching, ready = 1, give_answer = 1, held_answer = -1;
static int gives;
static char gave[64];
static uint32_t gave_tag;
/* what the next poll tells the sink */
static int tell_reload, tell_save, tell_check, tell_grant;
static GameItemGrant tell;
unsigned game_items_features(void) { return GAME_ITEMS_CHECKED | GAME_ITEMS_GRANTED | GAME_ITEMS_GIVE | GAME_ITEMS_HELD; }
void game_items_watch(int on) { watching = on; }
int game_items_watching(void) { return watching; }
int game_items_ready(void) { return ready; }
int game_items_held(const char *name) { (void)name; return held_answer; }
static int take_answer = 1, takes, took_count;
static char took[64];
int game_items_take(const char *name, int count) {
    takes++, took_count = count;
    snprintf(took, sizeof took, "%s", name);
    return take_answer;
}
int game_items_give(const char *name, int count, uint32_t tag) {
    (void)count;
    gives++;
    snprintf(gave, sizeof gave, "%s", name);
    gave_tag = tag;
    return give_answer;
}
int game_item_name_ok(const char *s, size_t n) {
    if (!n || n >= GAME_ITEM_NAME) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}
void game_items_poll(const GameItemsSink *sink, void *user) {
    if (tell_check) {
        GameItemCheck c;
        memset(&c, 0, sizeof c);
        snprintf(c.map, sizeof c.map, "%s", tell_check == 2 ? "" : "TestMap");
        c.id = 0x00a1b2c3d4e5f607ULL, c.resets = 1;
        sink->checked(user, &c);
    }
    if (tell_reload) sink->reloaded(user, tell_reload == 1);   /* (1: save.load reached; 2: only the flags said so) */
    if (tell_save) sink->saved(user);
    if (tell_grant) sink->granted(user, &tell);
    tell_check = tell_reload = tell_save = tell_grant = 0;
}

/* ---- helpers ---- */
/* (host/modapi/content.c: a mod's content by its id; here a/one declared one item, Rupee7) */
static char resolved_by[64];
int modrt_content_resolve(const char *caller, const char *ref, size_t len, char *out, size_t cap) {
    snprintf(resolved_by, sizeof resolved_by, "%s", caller);
    if ((len == 7 && !memcmp(ref, ":Rupee7", 7) && !strcmp(caller, "a/one")) || (len == 12 && !memcmp(ref, "a/one:Rupee7", 12)))
        return snprintf(out, cap, "Obj_M11111111_Rupee7") < (int)cap;
    return 0;
}
static lsapi_str S(const char *s) { return (lsapi_str){s, strlen(s)}; }
static lsapi_ctx ctx_a = {.mod = &mod_a, .where = LSAPI_CONTEXT_MOD};
/* grant(item, { count, key }): count -1 and key NULL are left out of the options record; key "" is given empty */
static lsapi_grant_state grant_with(const char *item, int64_t count, const char *key, lsapi_status want) {
    lsapi_grant_state st = LSAPI_GRANT_STATE_COUNT;
    lsapi_grant_options o;
    memset(&o, 0, sizeof o);
    if (count >= 0) o.has_count = true, o.count = count;
    if (key) o.has_key = true, o.key = S(key);
    CHECK(lsapi_impl_items_grant(&ctx_a, S(item), &o, &st) == want);
    return st;
}
/* (the common case: a count, and a key unless it is "") */
static lsapi_grant_state grant(const char *item, int64_t count, const char *key, lsapi_status want) {
    return grant_with(item, count, key[0] ? key : NULL, want);
}
static int64_t pending(void) {
    int64_t n = -1;
    CHECK(lsapi_impl_items_pending(&ctx_a, &n) == LSAPI_OK);
    return n;
}
static char file[8192];
static const char *read_journal(void) {
    FILE *f = fopen(journal, "rb");
    size_t n = f ? fread(file, 1, sizeof file - 1, f) : 0;
    if (f) fclose(f);
    file[n] = 0;
    return file;
}
static void frame(void) { modrt_items_frame(); }

int main(int argc, char **argv) {
    CHECK(argc == 2);
    snprintf(options, sizeof options, "%s/longshot_options.ini", argv[1]);
    snprintf(journal, sizeof journal, "%s/longshot_mod_items.txt", argv[1]);
    mod_a.id = (char *)"a/one", mod_b.id = (char *)"b/two";
    mod_a.granted = 1u << LSAPI_PERM_ITEMS_READ | 1u << LSAPI_PERM_ITEMS_GRANT;
    mod_b.granted = 1u << LSAPI_PERM_ITEMS_READ | 1u << LSAPI_PERM_ITEMS_GRANT;

    /* a journal from an earlier session: a saved grant with an escaped key, one given and not saved, a line that is not a
       grant, and another mod's grant with the same key as one of a's below */
    FILE *f = fopen(journal, "wb");
    CHECK(f);
    fputs("# comment\ns 1 a/one Item_Bomb old%20key\ng 3 a/one Item_DekuNut -\nthis is no grant\nq 1 b/two Item_Bomb k1\n", f);
    fclose(f);

    /* grants: queued, known, refused */
    CHECK(grant("Item_Bomb", 1, "old key", LSAPI_OK) == LSAPI_GRANT_STATE_KNOWN);   /* (read back, unescaped) */
    CHECK(strstr(said, "3 grant(s)") && strstr(said, "some lines were not grants"));
    CHECK(pending() == 1);   /* (the one given and not saved waits again: a new start begins from a save) */
    CHECK(grant("Item_Bomb", 2, "k1", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);   /* (b's k1 is b's) */
    CHECK(grant("Item_Bomb", 2, "k1", LSAPI_OK) == LSAPI_GRANT_STATE_KNOWN);
    grant("Item Bomb", 1, "", LSAPI_E_UNKNOWN_NAME);
    CHECK(strstr(mod_a.message, "not an item's name"));
    grant("Item_Bomb", 0, "", LSAPI_E_ARGUMENT);
    grant("Item_Bomb", 1000, "", LSAPI_E_ARGUMENT);
    char big[202];
    memset(big, 'k', 201), big[201] = 0;
    grant("Item_Bomb", 1, big, LSAPI_E_ARGUMENT);
    CHECK(grant("Item_Arrow_Normal", 5, "", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);
    CHECK(grant("Item_Arrow_Normal", 5, "", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);   /* (no key: every one is a grant) */
    CHECK(grant("Item_DekuSeed", 1, "x y%\xc3\xa9", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);
    CHECK(pending() == 5);
    grant_with("Item_Bomb", -1, "", LSAPI_E_ARGUMENT);   /* (a key given empty: leave it out for none) */
    CHECK(strstr(mod_a.message, "leave it out"));

    frame();   /* (the file is written once a frame, at its end: no running mod here, so nothing else happens) */
    read_journal();
    CHECK(strstr(file, "\ns 1 a/one Item_Bomb old%20key\n") && strstr(file, "\nq 3 a/one Item_DekuNut -\n"));
    CHECK(strstr(file, "\nq 1 b/two Item_Bomb k1\n") && strstr(file, "\nq 2 a/one Item_Bomb k1\n"));
    CHECK(strstr(file, "\nq 1 a/one Item_DekuSeed x%20y%25%C3%A9\n") && !strstr(file, "this is no grant"));

    /* the frame: one grant given, to a running mod only, and only when the game can take one */
    modrt_nrunning = 0;
    frame();
    CHECK(!watching && !gives);   /* (no running mod with items.*: nothing watched) */
    running[0] = &mod_a, modrt_nrunning = 1;
    ready = 0;
    frame();
    CHECK(watching && !gives);
    ready = 1;
    frame();
    CHECK(gives == 1 && !strcmp(gave, "Item_DekuNut") && gave_tag);
    read_journal();
    CHECK(strstr(file, "\ng 3 a/one Item_DekuNut -\n"));
    /* its add, as the service reports it: the mod and no key */
    memset(&tell, 0, sizeof tell);
    snprintf(tell.item, sizeof tell.item, "Item_DekuNut");
    tell.count = 3, tell.reason = GAME_ITEM_SCRIPT, tell.tag = gave_tag, tell_grant = 1;
    frame();
    CHECK(ngranted == 1 && !strcmp(gitem, "Item_DekuNut") && gcount == 3 && greason == LSAPI_ITEM_REASON_SCRIPT);
    CHECK(ghas_mod && !strcmp(gmod, "a/one") && !ghas_key);
    CHECK(gives == 2 && !strcmp(gave, "Item_Bomb"));   /* (a's k1: b's is never given, b does not run) */
    tell.tag = gave_tag, tell_grant = 1;
    snprintf(tell.item, sizeof tell.item, "Item_Bomb");
    give_answer = 0;   /* (the game cannot take the next now: it waits) */
    frame();
    CHECK(ghas_key && !strcmp(gkey, "k1") && gives == 3 && pending() == 3);
    give_answer = 1;
    /* the game's own add: no mod, no key; a reason past the API's is unknown */
    tell.tag = 0, tell.reason = 40, tell_grant = 1;
    ready = 0;
    frame();
    CHECK(!ghas_mod && !ghas_key && greason == LSAPI_ITEM_REASON_UNKNOWN);

    /* a load before a save: what was given waits again */
    tell_reload = 1;
    frame();
    CHECK(pending() == 5 && strstr(said, "2 grant(s)"));
    ready = 1;
    for (int i = 0; i < 5; i++) frame();
    CHECK(pending() == 0);
    /* only the flags say a load, just after the gives (a give can replace the flags' container): they stay given, not
       given again and again; past GIVEN_GRACE_FRAMES the same is taken as a load */
    said[0] = 0;
    tell_reload = 2;
    frame();
    CHECK(pending() == 0 && strstr(said, "stay given"));
    ready = 0;
    for (int i = 0; i < 600; i++) frame();
    tell_reload = 2;
    frame();
    CHECK(pending() == 5);
    ready = 1;
    for (int i = 0; i < 5; i++) frame();
    CHECK(pending() == 0);
    read_journal();
    CHECK(strstr(file, "\ng 2 a/one Item_Bomb k1\n") && strstr(file, "\ng 5 a/one Item_Arrow_Normal -\n"));
    /* a save: the keyed ones are kept as saved (their keys stay known), the others gone */
    tell_save = 1;
    frame();
    read_journal();
    CHECK(strstr(file, "\ns 2 a/one Item_Bomb k1\n") && !strstr(file, "Item_Arrow_Normal") && !strstr(file, "Item_DekuNut"));
    CHECK(strstr(file, "\ns 1 a/one Item_DekuSeed x%20y%25%C3%A9\n") && strstr(file, "\nq 1 b/two Item_Bomb k1\n"));
    tell_reload = 1;
    frame();
    CHECK(pending() == 0);   /* (saved stays saved) */

    /* refused by the game: dropped, and said (its options left out: one, with no key) */
    CHECK(grant_with("Item_Nope", -1, NULL, LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);
    give_answer = -1;
    frame();
    CHECK(pending() == 0 && strstr(said, "would not take 1 Item_Nope from a/one"));
    give_answer = 1;

    /* a full pouch: the game ran it and took nothing; the grant waits, said once, and is not tried every frame */
    CHECK(grant("Item_Arrow_Fire", 3, "", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);
    give_answer = GAME_ITEMS_FULL;
    said[0] = 0;
    int before_full = gives;
    frame();
    CHECK(gives == before_full + 1 && pending() == 1 && strstr(said, "no room for 3 Item_Arrow_Fire"));
    frame();
    CHECK(gives == before_full + 1);   /* (not again at once) */
    give_answer = 1;
    for (int i = 0; i < 300; i++) frame();
    CHECK(gives == before_full + 2 && pending() == 0);   /* (tried again later, and taken) */
    /* a grant with no key given, the save asked for, then its add reported: it still names its mod */
    const uint32_t its_tag = gave_tag;
    tell_save = 1;
    frame();
    memset(&tell, 0, sizeof tell);
    snprintf(tell.item, sizeof tell.item, "Item_Arrow_Fire");
    tell.count = 3, tell.reason = GAME_ITEM_SCRIPT, tell.tag = its_tag, tell_grant = 1;
    frame();
    CHECK(ngranted && ghas_mod && !strcmp(gmod, "a/one") && !ghas_key);

    /* without items.grant nothing is given, and the queue keeps it */
    CHECK(grant("Item_Bomb", 1, "", LSAPI_OK) == LSAPI_GRANT_STATE_QUEUED);
    mod_a.granted = 1u << LSAPI_PERM_ITEMS_READ;
    const int before = gives;
    frame();
    CHECK(gives == before && watching);
    mod_a.granted = 0;
    frame();
    CHECK(!watching);
    mod_a.granted = 1u << LSAPI_PERM_ITEMS_READ | 1u << LSAPI_PERM_ITEMS_GRANT;

    /* checks: the location is map/id */
    tell_check = 1;
    frame();
    CHECK(nchecked == 1 && !strcmp(loc, "TestMap/00a1b2c3d4e5f607") && !strcmp(gid, "00a1b2c3d4e5f607") && gresets);
    tell_check = 2;
    frame();
    CHECK(nchecked == 2 && !strcmp(loc, "/00a1b2c3d4e5f607"));

    /* held */
    bool present = true;
    int64_t n = -1;
    CHECK(lsapi_impl_items_held(&ctx_a, S("Item_Bomb"), &present, &n) == LSAPI_OK && !present && n == 0);
    held_answer = 7;
    CHECK(lsapi_impl_items_held(&ctx_a, S("Item_Bomb"), &present, &n) == LSAPI_OK && present && n == 7);
    CHECK(lsapi_impl_items_held(&ctx_a, S("../x"), &present, &n) == LSAPI_E_UNKNOWN_NAME);
    /* remove: at the call, only when the game can take one; a count of 1 to 999; a refusal is an unknown name */
    {
        bool took_it = false;
        lsapi_remove_options o = {0};
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Bomb"), NULL, &took_it) == LSAPI_OK && took_it && takes == 1 && took_count == 1
              && !strcmp(took, "Item_Bomb"));
        o.has_count = true, o.count = 5;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Arrow"), &o, &took_it) == LSAPI_OK && took_it && took_count == 5);
        o.count = 0;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Arrow"), &o, &took_it) == LSAPI_E_ARGUMENT && takes == 2);
        o.count = 1000;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Arrow"), &o, &took_it) == LSAPI_E_ARGUMENT && takes == 2);
        CHECK(lsapi_impl_items_remove(&ctx_a, S("../x"), NULL, &took_it) == LSAPI_E_UNKNOWN_NAME && takes == 2);
        ready = 0;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Bomb"), NULL, &took_it) == LSAPI_OK && !took_it && takes == 2);
        ready = 1, take_answer = 0;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Bomb"), NULL, &took_it) == LSAPI_OK && !took_it && takes == 3);
        take_answer = -1;
        CHECK(lsapi_impl_items_remove(&ctx_a, S("Item_Bomb"), NULL, &took_it) == LSAPI_E_UNKNOWN_NAME && !took_it);
        take_answer = 1;
        CHECK(lsapi_impl_items_pending(&ctx_a, &n) == LSAPI_OK);   /* (nothing queued by a remove) */
    }
    /* a mod's content by its id: its game name (":id" the caller's own); one no mod declared is no item's name */
    CHECK(lsapi_impl_items_held(&ctx_a, S(":Rupee7"), &present, &n) == LSAPI_OK && present && n == 7 && !strcmp(resolved_by, "a/one"));
    CHECK(lsapi_impl_items_held(&ctx_a, S("a/one:Rupee8"), &present, &n) == LSAPI_E_UNKNOWN_NAME);
    {
        lsapi_grant_options o = {0};
        lsapi_grant_state st;
        o.has_key = true, o.key = S("content-key");
        CHECK(lsapi_impl_items_grant(&ctx_a, S("a/one:Rupee7"), &o, &st) == LSAPI_OK && st == LSAPI_GRANT_STATE_QUEUED);
        /* (key_escape: "-" alone is the empty key, so a key's "-" is written %2D) */
        CHECK(strstr(modrt_items_format(&(size_t){0}), "a/one Obj_M11111111_Rupee7 content%2Dkey") != NULL);
    }

    /* a line of every kind reads back */
    CHECK(modrt_items_parse_line("s 2 c/three Item_Bomb a%2Fb") && !modrt_items_parse_line("x 2 c/three Item_Bomb -"));
    CHECK(!modrt_items_parse_line("q 0 c/three Item_Bomb -") && !modrt_items_parse_line("q 2 c/three Item_Bomb %zz"));
    CHECK(!modrt_items_parse_line("q 2 c/three Item-Bomb -") && !modrt_items_parse_line("q 2"));
    /* the longest key, every byte escaped (600 characters), reads back; one byte more (603) is no grant, never cut to fit */
    {
        static char longest[700], over[700];
        int k = snprintf(longest, sizeof longest, "s 1 c/three Item_Bomb "), o = snprintf(over, sizeof over, "s 1 c/three Item_Bomb ");
        for (int i = 0; i < 200; i++) k += snprintf(longest + k, sizeof longest - (size_t)k, "%%41");
        for (int i = 0; i < 201; i++) o += snprintf(over + o, sizeof over - (size_t)o, "%%41");
        CHECK(modrt_items_parse_line(longest) && !modrt_items_parse_line(over));
    }
    puts("modapi items: ok");
    return 0;
}
