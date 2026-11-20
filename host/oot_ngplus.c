/* (longshot) New Game+ that never touches the story (docs/dev/reference/new-game-plus.md).

   New Game+ is a switch on the save (a Longshot user folder holds one: its slot_NN folders are the game's own autosaves).
   The row's On, with a file loaded, copies the saves aside and then marks this save New Game+ for good ("locked" in
   user/ngplus.json): after that the row's Off changes nothing. A finished save (the credits seen, or the save the ending
   goes back to, its barriers cleared) is recorded and waits for the next new file; any other file gets the record's gear
   at once, up to what it has. With no clear recorded and no finished save loaded, or no copy made, the save is left as it
   is and the row goes back to Off.

   On a New Game+ save, a clear (IsGameClear or the ending's Sequence_ToTitleFromGameClear going from false to true while
   Link is updated, or the Record press on a file at the final battle or past it) records the file's safe gear. The next
   new file, at its first control, gets the safe-at-start part once; the bag sizes wait until the story gives the bag
   itself. The damage step rises with the cycle.

   The rules (docs/dev/reference/new-game-plus.md, "The rule"):
   1. Nothing the story hands out is given and no Bool or event flag is written: NgOps has no Bool writer, and every pouch
      change goes through ng_give, which refuses a name ngplus_carry does not list.
   2. Everything given is got through the game's own item event (host/hos_main.c oot_pouch_change), as a pickup is: heart
      containers, a wallet, rupees, bags. No flag is written: PlayerStatus.MaxLife and CurrentRupee are copies the game writes
      again or does not save (both checked in the game), and the event sets what a pickup sets.
   3. Once, and backed up: the saves are copied to user/ngplus-backup/<when>/ and "granted" is written to user/ngplus.json
      before the grant, so a crash or a restart cannot grant twice. After a later clear only a fresh file (no more hearts,
      rupees or sword than a new one) is granted; turning On gives a file in play only what it lacks, never takes.
   4. Nothing given is taken back: what was granted is ordinary inventory, and a New Game+ save stays one.
   A missing user/ngplus.json is an empty record; one that is not New Game+'s is left alone and nothing is granted from it. */
#include "oot_ngplus.h"
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/oot_ngplus.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rx_option(int id, int otherwise);
void rx_option_set(int id, int value);

/* GameData hashes (MurmurHash3 x86-32 of the names, seed 0; their types and saving read from GameDataList, docs/dev/reference/new-game-plus.md) */
#define NG_MAX_LIFE 0xfbe01da1u   /* PlayerStatus.MaxLife (Int, quarter hearts, 12 on a new file) */
#define NG_RUPEES 0xa77921d7u     /* PlayerStatus.CurrentRupee (Int) */
#define NG_CLEAR 0xb4962feeu      /* IsGameClear (Bool, saved in progress.sav) */
#define NG_CHILD 0xcea220d3u      /* Sequence_IsChildhood (Bool) */
/* The ending (Event/EventFlow/Defeat_Ganon) sets this, not saved, then takes the game back to the title and to the save made
   before the final battle: the clear is seen only while it plays, and no file keeps it */
#define NG_ENDING 0x04d31e64u     /* Sequence_ToTitleFromGameClear (Bool, not saved) */
#define NG_BARRIERS 0x36aadc2du   /* InsideGanonCastle_IsAllBarrierClear (Bool, saved): the save the ending goes back to */

#define NG_LIFE_START 12          /* three hearts */
#define NG_LIFE_CAP 80            /* twenty hearts: the game's own limit */
#define NG_RUN_CAP (1000LL * 3600 * 1000000000LL)   /* (a thousand hours: anything above is not a time) */

/* What New Game+ may ever put in the pouch. Anything else is never carried (docs/dev/reference/new-game-plus.md, "Never carried"). */
enum { NG_AT_START = 1, NG_DEFERRED = 2, NG_FILL = 3 };
#define NG_HEART_CONTAINER "Obj_Heart_Container"   /* (pouch content "got many times": Pack/Actor/Obj_Heart_Container's HeartUtuwa) */
static const struct { const char *name; unsigned char when; } ngplus_carry[] = {
    {"Item_Wallet_Medium", NG_AT_START},
    {"Item_Wallet_Large", NG_AT_START},
    {"Obj_Heart_Container", NG_AT_START},   /* (NG_HEART_CONTAINER) */
    {"Obj_Rupee_Gold", NG_AT_START},
    {"Obj_Rupee_Purple", NG_AT_START},
    {"Obj_Rupee_Red", NG_AT_START},
    {"Obj_Rupee_Blue", NG_AT_START},
    {"Obj_Rupee_Green", NG_AT_START},
    {"Item_BombBag_Medium", NG_DEFERRED},
    {"Item_BombBag_Large", NG_DEFERRED},
    {"Item_Quiver_Medium", NG_DEFERRED},
    {"Item_Quiver_Large", NG_DEFERRED},
    {"Item_BulletBag_Medium", NG_DEFERRED},
    {"Item_BulletBag_Large", NG_DEFERRED},
    {"Item_Bomb", NG_FILL},
    {"Item_Arrow_Normal", NG_FILL},
    {"Item_DekuSeed", NG_FILL},
};

/* The bags whose size waits for the story: the base the story gives (and the weapon it comes with), the sizes, the ammo and
   each size's capacity */
#define NG_BAGS 3
static const struct {
    const char *key, *base, *with, *sizes[2], *ammo;
    int cap[3];
} ng_bags[NG_BAGS] = {
    {"bomb_bag", "Item_BombBag_Small", NULL, {"Item_BombBag_Medium", "Item_BombBag_Large"}, "Item_Bomb", {20, 30, 40}},
    {"quiver", "Item_Quiver_Small", "Weapon_Range_Bow", {"Item_Quiver_Medium", "Item_Quiver_Large"}, "Item_Arrow_Normal",
     {30, 40, 50}},
    {"bullet_bag", "Item_BulletBag_Small", "Weapon_Range_SlingShot", {"Item_BulletBag_Medium", "Item_BulletBag_Large"},
     "Item_DekuSeed", {30, 40, 50}},
};
static const char *const ng_wallets[2] = {"Item_Wallet_Medium", "Item_Wallet_Large"};
/* (each wallet's MaxNum in its actor's ExpansionMaxNumActor: Adult's 500, Giant's 1000; the child's has no actor, and 99
   is the least it can hold) */
static const int ng_wallet_cap[3] = {99, 500, 1000};
/* Rupees as the game's own rupees, the largest first: each is got once per event (BundleActorNum in its actor's
   PouchContentParam) */
static const struct { const char *name; int value; } ng_rupees[] = {
    {"Obj_Rupee_Gold", 200}, {"Obj_Rupee_Purple", 50}, {"Obj_Rupee_Red", 20}, {"Obj_Rupee_Blue", 5}, {"Obj_Rupee_Green", 1}};
/* Read only: a file that has any of these is not a new one */
static const char *const ng_fresh_none[] = {"Weapon_Sword_Kokiri", "Weapon_Shield_Deku", "Item_Ocarina_Fairy"};

typedef struct {
    int cycle;      /* clears recorded */
    int granted;    /* the cycle whose start grant a new file got */
    int max_life;   /* quarter hearts */
    int wallet;     /* 0 the child's, 1 Adult's, 2 Giant's */
    int rupees;
    int bag[NG_BAGS];   /* 0 none, 1 the story's, 2 big, 3 biggest */
    long long run_ns, best_ns;
    int split[OOT_NGPLUS_DUNGEON_COUNT], best_split[OOT_NGPLUS_DUNGEON_COUNT];   /* (seconds of the run at each dungeon) */
    int locked;     /* 1: this user folder's save is New Game+, for good (the row turned on, the save backed up first) */
} NgRecord;

#define NG_DUNGEON_MAP(map, name) map,
static const char *const ng_dungeons[OOT_NGPLUS_DUNGEON_COUNT] = {OOT_NGPLUS_DUNGEONS(NG_DUNGEON_MAP)};
#define NG_SPLIT_CAP (1000 * 3600)   /* (a thousand hours, in seconds) */

static struct {
    int loaded, unreadable;
    NgRecord r;
    int prev_clear;                 /* -1 not known (no file) */
    int prev_base[NG_BAGS], prev_with[NG_BAGS];
    int64_t next_check, last_tick, next_save, last_seen;
    int run_dirty, result, last_split;
    int lock_tried;                 /* (the row's On was tried and refused: not again until it is turned off and on) */
} ng = {.prev_clear = -1, .prev_base = {-1, -1, -1}, .prev_with = {-1, -1, -1}};

static volatile int ng_active_cycle;   /* (hos_ngplus_damage_step, from the life write's thread) */

static void ng_log(const NgOps *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ng_log(const NgOps *o, const char *fmt, ...) {
    char line[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    if (o->log) o->log(o->u, line);
}

static int ng_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- user/ngplus.json: {"version":1,"cycle":N,...}, every key once, every value a whole number in its range */

static const char *ng_find(const char *text, const char *key) {
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *at = strstr(text, pat);
    if (!at || strstr(at + 1, pat)) return NULL;   /* (missing, or twice) */
    return at + strlen(pat);
}

static int ng_number(const char *text, const char *key, long long lo, long long hi, long long *out) {
    const char *at = ng_find(text, key);
    if (!at) return 0;
    while (*at == ' ') at++;
    if (*at < '0' || *at > '9') return 0;
    char *end;
    const long long v = strtoll(at, &end, 10);
    while (*end == ' ') end++;
    if ((*end != ',' && *end != '}') || v < lo || v > hi) return 0;
    *out = v;
    return 1;
}

/* 1 and *r: a record (a missing file is an empty one); 0: the file is there and is not one, left as it is */
/* An optional list of n whole numbers: 1 with out[] (zeros when the key is missing, as in a record from before the
   splits), 0 when it is there and not such a list */
static int ng_list(const char *text, const char *key, int n, long long hi, int *out) {
    memset(out, 0, sizeof *out * (size_t)n);
    const char *at = ng_find(text, key);
    if (!at) {
        char pat[40];
        snprintf(pat, sizeof pat, "\"%s\":", key);
        return !strstr(text, pat);   /* (missing: fine; twice: not a record) */
    }
    while (*at == ' ') at++;
    if (*at++ != '[') return 0;
    for (int i = 0; i < n; i++) {
        while (*at == ' ') at++;
        if (*at < '0' || *at > '9') return 0;
        char *end;
        const long long v = strtoll(at, &end, 10);
        if (v > hi) return 0;
        out[i] = (int)v;
        at = end;
        while (*at == ' ') at++;
        if (*at++ != (i + 1 < n ? ',' : ']')) return 0;
    }
    return 1;
}

/* An optional whole number: 1 with *out (0 when the key is missing, as in a record from before it), 0 when not one */
static int ng_optional(const char *text, const char *key, long long lo, long long hi, int *out) {
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    *out = 0;
    if (!strstr(text, pat)) return 1;
    long long v;
    if (!ng_number(text, key, lo, hi, &v)) return 0;
    *out = (int)v;
    return 1;
}

static int ng_parse(const char *text, NgRecord *r) {
    memset(r, 0, sizeof *r);
    const char *s = text;
    while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') s++;
    const size_t n = strlen(s);
    if (*s != '{' || !n) return 0;
    size_t e = n;
    while (e && (s[e - 1] == ' ' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\t')) e--;
    if (!e || s[e - 1] != '}') return 0;
    long long v;
    if (!ng_number(s, "version", 1, 1, &v)) return 0;
    struct { const char *key; long long lo, hi; } f[] = {
        {"cycle", 0, 999}, {"granted", 0, 999}, {"max_life", 0, NG_LIFE_CAP}, {"wallet", 0, 2}, {"rupees", 0, 1000},
        {"bomb_bag", 0, 3}, {"quiver", 0, 3}, {"bullet_bag", 0, 3}, {"run_ns", 0, NG_RUN_CAP}, {"best_ns", 0, NG_RUN_CAP}};
    long long got[sizeof f / sizeof f[0]];
    for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++)
        if (!ng_number(s, f[i].key, f[i].lo, f[i].hi, &got[i])) return 0;
    r->cycle = (int)got[0], r->granted = (int)got[1], r->max_life = (int)got[2], r->wallet = (int)got[3];
    r->rupees = (int)got[4], r->bag[0] = (int)got[5], r->bag[1] = (int)got[6], r->bag[2] = (int)got[7];
    r->run_ns = got[8], r->best_ns = got[9];
    if (!ng_list(s, "splits", OOT_NGPLUS_DUNGEON_COUNT, NG_SPLIT_CAP, r->split) ||
        !ng_list(s, "best_splits", OOT_NGPLUS_DUNGEON_COUNT, NG_SPLIT_CAP, r->best_split) ||
        !ng_optional(s, "locked", 0, 1, &r->locked)) return 0;
    return r->granted <= r->cycle;
}

static int ng_write(const NgOps *o, const NgRecord *r) {
    char text[1024];
    int n = snprintf(text, sizeof text,
                     "{\"version\":1,\"cycle\":%d,\"granted\":%d,\"max_life\":%d,\"wallet\":%d,\"rupees\":%d,"
                     "\"bomb_bag\":%d,\"quiver\":%d,\"bullet_bag\":%d,\"run_ns\":%lld,\"best_ns\":%lld,\"locked\":%d",
                     r->cycle, r->granted, r->max_life, r->wallet, r->rupees, r->bag[0], r->bag[1], r->bag[2],
                     r->run_ns, r->best_ns, r->locked);
    for (int list = 0; list < 2 && n > 0 && (size_t)n < sizeof text; list++) {
        const int *v = list ? r->best_split : r->split;
        n += snprintf(text + n, sizeof text - (size_t)n, ",\"%s\":[", list ? "best_splits" : "splits");
        for (int i = 0; i < OOT_NGPLUS_DUNGEON_COUNT && (size_t)n < sizeof text; i++)
            n += snprintf(text + n, sizeof text - (size_t)n, "%s%d", i ? "," : "", v[i]);
        if ((size_t)n < sizeof text) n += snprintf(text + n, sizeof text - (size_t)n, "]");
    }
    if (n > 0 && (size_t)n < sizeof text) n += snprintf(text + n, sizeof text - (size_t)n, "}\n");
    return n > 0 && (size_t)n < sizeof text && o->save && o->save(o->u, text, (size_t)n) == 1;
}

static void ng_load(const NgOps *o) {
    char text[2048];
    const long n = o->load ? o->load(o->u, text, sizeof text - 1) : -1;
    ng.loaded = 1;
    ng.unreadable = 0;
    memset(&ng.r, 0, sizeof ng.r);
    if (n < 0) return;   /* (none yet: an empty record) */
    const int fits = (size_t)n < sizeof text - 1;   /* (a record is far shorter: one this long is not one) */
    text[fits ? n : 0] = 0;
    if (!fits || strlen(text) != (size_t)n || !ng_parse(text, &ng.r)) {
        memset(&ng.r, 0, sizeof ng.r);
        ng.unreadable = 1;
        ng_log(o, "ngplus: user/ngplus.json is not New Game+'s record: left as it is, nothing granted or recorded");
    }
}

/* ---- the pouch, only through the list */

static int ng_give(const NgOps *o, const char *name, int delta, int when) {
    for (unsigned i = 0; i < sizeof ngplus_carry / sizeof ngplus_carry[0]; i++) {
        if (strcmp(ngplus_carry[i].name, name)) continue;
        if (ngplus_carry[i].when != when || delta <= 0) break;
        const int status = o->pouch_add ? o->pouch_add(o->u, name, delta) : -1;
        ng_log(o, "ngplus: gave %s %+d (event status %d)", name, delta, status);
        return status >= 0;
    }
    ng_log(o, "ngplus: refused %s %+d: not New Game+'s to give", name, delta);
    return 0;
}

static int ng_count(const NgOps *o, const char *name) { return o->pouch_count ? o->pouch_count(o->u, name) : -1; }

static int ng_wallet_level(const NgOps *o) {
    return ng_count(o, ng_wallets[1]) > 0 ? 2 : ng_count(o, ng_wallets[0]) > 0 ? 1 : 0;
}

static int ng_bag_level(const NgOps *o, int i) {
    return ng_count(o, ng_bags[i].sizes[1]) > 0 ? 3 : ng_count(o, ng_bags[i].sizes[0]) > 0 ? 2 :
           ng_count(o, ng_bags[i].base) > 0 || (ng_bags[i].with && ng_count(o, ng_bags[i].with) > 0) ? 1 : 0;
}

/* ---- a clear: the file's gear into the record */

static int ng_record(const NgOps *o, int active) {
    if (ng.unreadable) return OOT_NGPLUS_RESULT_UNREADABLE;
    NgRecord r = ng.r;
    int life = 0, rupees = 0;
    if (o->get_int(o->u, NG_MAX_LIFE, &life)) r.max_life = ng_clamp(life > r.max_life ? life : r.max_life, 0, NG_LIFE_CAP);
    if (o->get_int(o->u, NG_RUPEES, &rupees)) r.rupees = ng_clamp(rupees > r.rupees ? rupees : r.rupees, 0, 1000);
    const int wallet = ng_wallet_level(o);
    if (wallet > r.wallet) r.wallet = wallet;
    for (int i = 0; i < NG_BAGS; i++) {
        const int level = ng_bag_level(o, i);
        if (level > r.bag[i]) r.bag[i] = level;
    }
    if (r.granted >= r.cycle) r.cycle++;   /* (the last cycle's grant was taken: this clear starts the next one) */
    if (active && r.run_ns > 0 && (!r.best_ns || r.run_ns < r.best_ns)) r.best_ns = r.run_ns;
    for (int i = 0; active && i < OOT_NGPLUS_DUNGEON_COUNT; i++)   /* (each dungeon's best: kept from any run) */
        if (r.split[i] > 0 && (!r.best_split[i] || r.split[i] < r.best_split[i])) r.best_split[i] = r.split[i];
    if (active) r.run_ns = 0, memset(r.split, 0, sizeof r.split), ng.last_split = 0;
    if (!ng_write(o, &r)) {
        ng_log(o, "ngplus: user/ngplus.json could not be written: nothing recorded");
        return OOT_NGPLUS_RESULT_WRITE_FAILED;
    }
    ng.r = r;
    ng_log(o, "ngplus: recorded cycle %d: max life %d, wallet %d, rupees %d, bags %d %d %d, best %llds", r.cycle,
           r.max_life, r.wallet, r.rupees, r.bag[0], r.bag[1], r.bag[2], r.best_ns / 1000000000LL);
    return OOT_NGPLUS_RESULT_RECORDED;
}

/* ---- a new file: the safe-at-start part, once */

static int ng_fresh(const NgOps *o, int child) {
    int life = -1, rupees = -1;
    if (!child || !o->get_int(o->u, NG_MAX_LIFE, &life) || life != NG_LIFE_START ||
        !o->get_int(o->u, NG_RUPEES, &rupees) || rupees != 0) return 0;
    for (unsigned i = 0; i < sizeof ng_fresh_none / sizeof ng_fresh_none[0]; i++)
        if (ng_count(o, ng_fresh_none[i]) != 0) return 0;
    return ng_wallet_level(o) == 0;
}

/* The record's gear, given up to what the file has: the wallet if bigger, rupees and hearts up to the record's (a new
   file has three hearts, no rupees and the child's wallet: all of it). Nothing is ever taken. */
static void ng_grant(const NgOps *o, const NgRecord *r) {
    int wallet = ng_wallet_level(o);
    if (r->wallet > wallet && ng_give(o, ng_wallets[r->wallet - 1], 1, NG_AT_START)) wallet = r->wallet;
    int have = 0;
    if (o->get_int(o->u, NG_RUPEES, &have) && have >= 0) {   /* (rupees: real ones, the largest first, one an event) */
        int rupees = ng_clamp(r->rupees, 0, ng_wallet_cap[wallet]) - have;
        for (unsigned k = 0; k < sizeof ng_rupees / sizeof ng_rupees[0] && rupees > 0; k++)
            while (rupees >= ng_rupees[k].value && ng_give(o, ng_rupees[k].name, 1, NG_AT_START)) rupees -= ng_rupees[k].value;
    }
    /* Hearts: the game's own heart containers, one a heart, through the item event as a boss's is got. (PlayerStatus.MaxLife
       is a copy the game writes again from Link's own: a write of it was gone at the next update, checked in the game.) */
    /* One event a container: the event takes a container as one get whatever its count (+17 gave one heart, in the game). */
    int life = 0;
    if (!o->get_int(o->u, NG_MAX_LIFE, &life) || life <= 0) return;
    const int hearts = (ng_clamp(r->max_life, NG_LIFE_START, NG_LIFE_CAP) - life) / 4;
    for (int i = 0; i < hearts; i++)
        if (!ng_give(o, NG_HEART_CONTAINER, 1, NG_AT_START)) break;
}

/* r's run started anew: its splits from nothing (the bests stay) */
static void ng_new_run(NgRecord *r) {
    r->run_ns = 0;
    memset(r->split, 0, sizeof r->split);
    ng.last_split = 0;
}

/* A new file on a New Game+ save, after another clear: the next cycle's grant, once */
static void ng_start(const NgOps *o) {
    NgRecord r = ng.r;
    r.granted = r.cycle;
    ng_new_run(&r);
    if (!o->backup || !o->backup(o->u)) {   /* (the saves copied aside first: no copy, no grant) */
        ng_log(o, "ngplus: the saves could not be copied aside: no New Game+ grant");
        return;
    }
    if (!ng_write(o, &r)) {   /* (the marker next: no marker, no grant) */
        ng_log(o, "ngplus: user/ngplus.json could not be written: no New Game+ grant");
        return;
    }
    ng.r = r;
    ng_log(o, "ngplus: new file, New Game+ %d", r.granted);
    ng_grant(o, &r);
}

/* The row turned On with a file loaded: this save becomes New Game+ for good. A finished save (the credits seen, or the
   barriers cleared: the save the ending goes back to) is recorded first and waits for the next new file; any other gets
   the record's gear now, up to what it has. The saves are copied aside before anything is written: no copy, no change. */
static int ng_lock(const NgOps *o, int finished) {
    if (finished) {
        const int recorded = ng_record(o, 0);
        if (recorded != OOT_NGPLUS_RESULT_RECORDED) return recorded;
    }
    if (ng.r.cycle < 1) return OOT_NGPLUS_RESULT_NO_CLEAR;   /* (nothing to carry: the save stays as it is) */
    NgRecord r = ng.r;
    const int grant = !finished && r.granted < r.cycle;
    r.locked = 1;
    if (grant) r.granted = r.cycle, ng_new_run(&r);
    if (!o->backup || !o->backup(o->u)) {
        ng_log(o, "ngplus: the saves could not be copied aside: this save stays as it is");
        return OOT_NGPLUS_RESULT_BACKUP_FAILED;
    }
    if (!ng_write(o, &r)) {
        ng_log(o, "ngplus: user/ngplus.json could not be written: this save stays as it is");
        return OOT_NGPLUS_RESULT_WRITE_FAILED;
    }
    ng.r = r;
    ng_log(o, "ngplus: this save is New Game+ now, for good (backed up first)%s", grant ? "; its gear given" : "");
    if (grant) ng_grant(o, &r);
    return OOT_NGPLUS_RESULT_LOCKED;
}

/* ---- the story's bag in the pouch: the size carried, filled */

static void ng_watch(const NgOps *o) {
    for (int i = 0; i < NG_BAGS; i++) {
        const int base = ng_count(o, ng_bags[i].base), with = ng_bags[i].with ? ng_count(o, ng_bags[i].with) : -1;
        const int given = (ng.prev_base[i] == 0 && base > 0) || (ng.prev_with[i] == 0 && with > 0);
        ng.prev_base[i] = base, ng.prev_with[i] = with;
        if (!given) continue;
        const int level = ng_bag_level(o, i), carried = ng.r.bag[i];
        if (carried <= level || carried < 2) continue;
        if (!ng_give(o, ng_bags[i].sizes[carried - 2], 1, NG_DEFERRED)) continue;
        const int have = ng_count(o, ng_bags[i].ammo), fill = ng_bags[i].cap[carried - 1] - (have > 0 ? have : 0);
        if (have >= 0 && fill > 0) ng_give(o, ng_bags[i].ammo, fill, NG_FILL);
    }
}

/* The run timer's split: the run's time when a dungeon is first entered in this run */
static int ng_dungeon_of(const char *map) {
    for (int i = 0; i < OOT_NGPLUS_DUNGEON_COUNT; i++) {
        const size_t n = strlen(ng_dungeons[i]);
        if (!strncmp(map, ng_dungeons[i], n) && (map[n] == 0 || map[n] == '_')) return i;
    }
    return -1;
}

static void ng_split(const NgOps *o) {
    char map[80];
    if (!o->map || !o->map(o->u, map, sizeof map)) return;
    const int d = ng_dungeon_of(map);
    const int seconds = (int)(ng.r.run_ns / 1000000000LL);
    if (d < 0 || ng.r.split[d] || seconds <= 0) return;
    ng.r.split[d] = seconds;
    ng.last_split = d + 1;
    ng.run_dirty = 1, ng.next_save = 0;   /* (written at the next update) */
    ng_log(o, "ngplus: split %s at %ds (best %ds)", ng_dungeons[d], seconds, ng.r.best_split[d]);
}

static void ng_forget_file(void) {
    ng.prev_clear = -1;
    for (int i = 0; i < NG_BAGS; i++) ng.prev_base[i] = ng.prev_with[i] = -1;
}

void hos_ngplus_tick(const NgOps *o, int64_t now) {
    if (!ng.loaded) ng_load(o);
    /* Link not updated for a while (the title, the file select, a load): what was seen may be another file's, so a change
       from it is no change: no bag given and no clear recorded for a file switched to */
    if (ng.last_seen && now - ng.last_seen > 2000000000LL) ng_forget_file();
    ng.last_seen = now;
    /* The row asks; the record says: once this save is New Game+ (locked), the row's Off changes nothing */
    const int asked = rx_option(HOS_OPT_NGPLUS, 0) == 1;
    if (!asked) ng.lock_tried = 0;
    const int on = ng.r.locked && !ng.unreadable;
    int clear = 0, child = 0, life = 0;
    const int file = o->get_bool(o->u, NG_CLEAR, &clear) && o->get_bool(o->u, NG_CHILD, &child) &&
                     o->get_int(o->u, NG_MAX_LIFE, &life) && life > 0;
    int ending = 0, barriers = 0;
    if (file && o->get_bool(o->u, NG_ENDING, &ending) && ending) clear = 1;
    if (file) o->get_bool(o->u, NG_BARRIERS, &barriers);
    const int active = on && file && !clear && !ng.unreadable && ng.r.granted >= 1 ? ng.r.granted : 0;
    __atomic_store_n(&ng_active_cycle, active, __ATOMIC_RELAXED);

    if (active) {   /* (the run's play time: Link's updates, a pause or a load not counted) */
        const int64_t gap = ng.last_tick ? now - ng.last_tick : 0;
        if (gap > 0 && gap < 250000000LL && ng.r.run_ns < NG_RUN_CAP) ng.r.run_ns += gap, ng.run_dirty = 1;
        ng.last_tick = now;
        if (ng.run_dirty && now >= ng.next_save) {
            ng.next_save = now + 30000000000LL;
            if (ng_write(o, &ng.r)) ng.run_dirty = 0;
        }
    } else {
        ng.last_tick = 0;
    }

    const int action = rx_option(HOS_OPT_NGPLUS_ACTION, 0);
    if (action == 1) {   /* (Record: on a file past the credits, on or off) */
        ng.result = !file ? OOT_NGPLUS_RESULT_NO_FILE : !clear && !barriers ? OOT_NGPLUS_RESULT_NOT_CLEARED : ng_record(o, 0);
        rx_option_set(OOT_NGPLUS_RESULT_ID, ng.result);
    }
    if (file) {   /* (the clear at every update: the ending's flag need not last half a second) */
        if (on && clear && (ng.prev_clear == 0 || (ng.prev_clear < 0 && !ng.r.cycle && !ng.unreadable)))
            ng.result = ng_record(o, ng.prev_clear == 0 && ng.r.granted >= 1), rx_option_set(OOT_NGPLUS_RESULT_ID, ng.result);
        ng.prev_clear = clear;
    }
    if (now < ng.next_check) return;
    ng.next_check = now + 500000000LL;

    if (!file) ng_forget_file();
    else {
        if (asked && !on && !ng.lock_tried) {   /* (the row turned On: this save made New Game+, or why not) */
            ng.lock_tried = 1;
            ng.result = ng.unreadable ? OOT_NGPLUS_RESULT_UNREADABLE : ng_lock(o, clear || barriers);
            rx_option_set(OOT_NGPLUS_RESULT_ID, ng.result);
        } else if (on && !clear && !ng.unreadable && ng.r.granted < ng.r.cycle && ng_fresh(o, child)) ng_start(o);
        if (active) ng_watch(o), ng_split(o);
        else for (int i = 0; i < NG_BAGS; i++) ng.prev_base[i] = ng.prev_with[i] = -1;
    }
    rx_option_set(OOT_NGPLUS_CYCLE_ID, ng.unreadable ? -1 : ng.r.cycle);
    rx_option_set(OOT_NGPLUS_LOCKED_ID, on);
    rx_option_set(OOT_NGPLUS_ACTIVE_ID, on && file && !clear && !ng.unreadable ? ng.r.granted : 0);
    rx_option_set(OOT_NGPLUS_RUN_ID, (int)(ng.r.run_ns / 1000000000LL));
    rx_option_set(OOT_NGPLUS_BEST_ID, (int)(ng.r.best_ns / 1000000000LL));
    {   /* (the latest split of this run: the last set by the run, else the latest of the record's) */
        int d = ng.last_split - 1;
        if (d < 0)
            for (int i = 0; i < OOT_NGPLUS_DUNGEON_COUNT; i++)
                if (ng.r.split[i] && (d < 0 || ng.r.split[i] > ng.r.split[d])) d = i;
        rx_option_set(OOT_NGPLUS_SPLIT_ID, d + 1);
        rx_option_set(OOT_NGPLUS_SPLIT_TIME_ID, d >= 0 ? ng.r.split[d] : 0);
        rx_option_set(OOT_NGPLUS_SPLIT_BEST_ID, d >= 0 ? ng.r.best_split[d] : 0);
    }
}

int hos_ngplus_damage_step(void) {
    const int cycle = __atomic_load_n(&ng_active_cycle, __ATOMIC_RELAXED);
    if (cycle <= 0) return 1;   /* (only a New Game+ save's file: and that is for good) */
    const int hero = rx_option(HOS_OPT_NGPLUS_HERO, 0);   /* 0 Auto (by the cycle), 1 Normal, 2 Double, 3 Quadruple */
    if (hero >= 1 && hero <= 3) return hero;
    return cycle == 1 ? 2 : 3;
}
