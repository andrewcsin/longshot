/* (longshot) Turning the actors of an area off: the game's side of the Debug tab's Actors page, the live command `!actors` and the
   switch HOS_OOT_ACTORS_OFF (rules and counts: host/oot_actor_filter.h; what a layout ties: host/oot_actor_ties.h).

   A map's actors are placed by its two layout files, the Static and the Dynamic one. The game reads each on the BancModule thread
   (BancLayout_Parse, f_80c1ba50): for every entry of the file's Actors it parses the entry and asks the actor registry
   (ActorRegistry_AddInstance, f_83b072b0) for an instance of its kind. The registry answers 0 for a kind it cannot make, with the id
   0xffffffff, and the parse goes on without an instance: that is the answer given here for an entry the rules leave out. The
   entry then is never created: it costs no update, no drawing, no physics, writes nothing to the save, and is made by no one.
   (The game's own creation by name, for events, shots and spawners, is not touched: those are not placed in the area.)

   nx2/oot_patches.py (patch_actor_layout) makes two calls: at the head of the layout reader, hos_oot_actors_layout, which says a
   layout is begun (x0 its slot), and in place of the registry call, hos_oot_actor_add, which is given the game's function. At the
   call the layout reader keeps the entry it is registering in its frame: the name is [x2]'s C string, the entry's hash the
   64 bits at sp+200, the Actors array's iterator at x29-88 (its first 8 bytes the start of the file in memory). The first call of
   a layout reads the whole file's links from that memory (host/oot_actor_ties.h); then each call is checked against it, hash and
   kind together, which also proves the offsets above. A layout that cannot be read whole, or whose entry does not agree, is
   counted but left alone: nothing is left out on a guess, and the log says so.

   HOS_OOT_ACTORS_OFF=<area>:<pattern>[!],... : rules from the start (docs/development.md). The live command's words and the page
   are in host/oot_actor_filter.h's oaf_command and gpu/vk/vk_menu.cpp; the log shows each rule, each kind left out the first
   time, and a summary a second after the area's layouts have been read. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include "oot_actor_filter.h"
#include "oot_actor_ties.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (SRWLOCK; on Linux host/posix's) */

int rx_option(int id, int otherwise);
int hos_oot_current_map(char *out, size_t cap);   /* host/hos_main.c: the map the game is in (Sequence_CurrentBanc) */
int hos_oot_reload_area(void);                    /* host/hos_main.c: the Teleport's map change to this map again */

enum { LAYOUT_SLOTS = 4, FILE_LIMIT = 8 << 20, FRAME_ACTORS = 88, FRAME_HASH = 200, LOG_LEFT_OUT = 60 };

static SRWLOCK lock = SRWLOCK_INIT;   /* the rules and counts (oaf): the BancModule thread, the menu's, the game's and the live command's */
static Oaf oaf;
static int env_done;

/* a layout being read, by its slot (the layout reader's x0 and then x20): the scan of its file and what was decided */
typedef struct {
    uint64_t slot;
    OalScan scan;
    int begun, scanned, trusted, debug_on;   /* the first call's counts: scanned, then trusted (the file's entries agree with the calls) */
    char map[OAF_NAME];
    unsigned entries, left_out, tied_kept, logged;
} Layout;
static Layout layouts[LAYOUT_SLOTS];
static unsigned next_layout;
/* the last call's time and the area, for the summary line the game's thread logs when a load has gone quiet */
static int64_t last_add_ns;
static char last_map[OAF_NAME];

static void env_once(void) {   /* under the lock */
    if (env_done) return;
    env_done = 1;
    const char *spec = getenv("HOS_OOT_ACTORS_OFF");
    if (!spec || !*spec) return;
    char err[160];
    const int bad = oaf_parse_env(&oaf, spec, err, sizeof err);
    hos_log("actors: HOS_OOT_ACTORS_OFF: %d rule%s%s%s", oaf.nrules, oaf.nrules == 1 ? "" : "s", bad ? ", a bad item skipped: " : "", bad ? err : "");
}

/* a C string of the guest into out (cap bytes), cut where it does not fit; 0 when the pointer is not the guest's */
static int guest_text(Ctx *c, uint64_t at, char *out, size_t cap) {
    if (!at || !hos_guest_range(at, 1)) return 0;
    size_t i = 0;
    for (; i + 1 < cap; i++) {
        out[i] = (char)recomp_load8(c, at + i);
        if (!out[i]) return 1;
    }
    out[i] = 0;
    return 1;
}

/* the layout begun for a slot (make: a fresh one, the oldest table slot's, its earlier scan freed); under the lock */
static Layout *layout_of(uint64_t slot, int make) {
    if (!make) {
        for (unsigned i = 0; i < LAYOUT_SLOTS; i++)
            if (layouts[i].slot == slot && layouts[i].begun) return &layouts[i];
        return NULL;
    }
    Layout *l = NULL;
    for (unsigned i = 0; i < LAYOUT_SLOTS && !l; i++)   /* (the slot read again: its table place) */
        if (layouts[i].slot == slot && layouts[i].begun) l = &layouts[i];
    if (!l) l = &layouts[next_layout++ % LAYOUT_SLOTS];
    oal_free(&l->scan);
    memset(l, 0, sizeof *l);
    l->slot = slot;
    return l;
}

/* The layout reader begins a layout (nx2/oot_patches.py): x0 is its slot */
void hos_oot_actors_layout(Ctx *c) {
    AcquireSRWLockExclusive(&lock);
    env_once();
    Layout *l = layout_of(c->x[0], 1);
    l->begun = 1;
    l->debug_on = rx_option(HOS_OPT_CHEAT_ACTORS, 1) != 0;
    ReleaseSRWLockExclusive(&lock);
}

/* The first registration of a layout: its file read whole, and the area told that a layout of it has begun */
static void scan_layout(Ctx *c, Layout *l) {
    l->scanned = 1;
    const uint64_t base = recomp_load64(c, c->x[29] - FRAME_ACTORS);   /* the Actors iterator's file */
    uint64_t span = FILE_LIMIT;
    while (span > 4096 && !hos_guest_range(base, span)) span >>= 1;
    const uint8_t *file = base ? hos_guest_range(base, span) : NULL;
    if (!file || !oal_scan(file, (size_t)span, &l->scan)) {
        hos_log("actors: a layout's file could not be read (%s): its entries are counted, none is left out",
                l->scan.why ? l->scan.why : "no file at the frame's place");
        return;
    }
    l->trusted = l->scan.map[0] != 0;
    if (!l->trusted) hos_log("actors: a layout has no FilePath: its entries are counted, none is left out");
    oaf_copy(l->map, sizeof l->map, l->scan.map, (size_t)-1);
    hos_log("actors: reading the %s layout of %s: %zu entries, %u links%s", l->scan.is_static ? "Static" : "Dynamic", l->scan.map[0] ? l->scan.map : "?",
            l->scan.n, l->scan.links, l->debug_on ? "" : " (the Debug tools are off: the menu's switches wait)");
    AcquireSRWLockExclusive(&lock);
    oaf_layout(&oaf, l->map[0] ? l->map : "?", l->scan.is_static);
    ReleaseSRWLockExclusive(&lock);
}

/* ActorRegistry_AddInstance(registry, unit, &name, callback, &id, flag), in place of the game's call (nx2/oot_patches.py): game
   is its function. An entry that is left out gets what the registry says for a kind it cannot make: 0, and id 0xffffffff */
void hos_oot_actor_add(Ctx *c, A64Fn game) {
    AcquireSRWLockShared(&lock);
    Layout *l = layout_of(c->x[20], 0);
    ReleaseSRWLockShared(&lock);
    if (!l) {   /* a layout read before the hook was there, or the table's oldest slot reused: not ours to count */
        game(c);
        return;
    }
    if (!l->scanned) scan_layout(c, l);
    char kind[OAF_NAME];
    const uint64_t name_at = recomp_load64(c, c->x[2]);
    if (!l->map[0] || !guest_text(c, name_at, kind, sizeof kind)) {
        game(c);
        return;
    }
    unsigned ties = 0;
    int skip = 0;
    if (l->trusted) {   /* the entry must be the file's: the same hash with the same kind, or the offsets this reads are wrong */
        const OalEntry *e = oal_find(&l->scan, recomp_load64(c, c->x[31] + FRAME_HASH));
        if (e && !strcmp(e->kind, kind)) {
            ties = e->ties;
        } else {
            l->trusted = 0;
            hos_log("actors: %s: entry %u (%s) is not the file's entry for its hash: the layout is counted from here, none is left out", l->map,
                    l->entries, kind);
        }
    }
    AcquireSRWLockExclusive(&lock);
    skip = l->trusted && oaf_wants_skip(&oaf, l->map, kind, ties, l->debug_on);
    const uint32_t first = oaf_note(&oaf, l->map, kind, ties, skip);
    last_add_ns = hos_now_ns();
    oaf_copy(last_map, sizeof last_map, l->map, (size_t)-1);
    ReleaseSRWLockExclusive(&lock);
    l->entries++;
    if (!skip) {
        l->tied_kept += (ties != 0 && !oaf_refusal(kind));
        game(c);
        return;
    }
    l->left_out++;
    if (first == 1 && l->logged < LOG_LEFT_OUT) {
        l->logged++;
        hos_log("actors: %s: left out %s", l->map, kind);
    }
    const uint64_t out_id = c->x[4];
    if (out_id) recomp_store32(c, out_id, 0xffffffffu);
    c->x[0] = 0;
}

/* The game's thread, with Link's update: a load has gone quiet for a second, so its summary is logged once */
void hos_oot_actors_tick(int64_t now) {
    char map[OAF_NAME], line[256];
    AcquireSRWLockExclusive(&lock);
    const int due = last_add_ns && now - last_add_ns > 1000000000LL;
    if (due) {
        last_add_ns = 0;
        oaf_copy(map, sizeof map, last_map, (size_t)-1);
        char text[1024];
        oaf_list_text(&oaf, map, 1, text, sizeof text);
        const char *end = strchr(text, '\n');
        snprintf(line, sizeof line, "%.*s", end ? (int)(end - text) : (int)strlen(text), text);
    }
    ReleaseSRWLockExclusive(&lock);
    if (due) hos_log("actors: %s", line);
}

/* The Debug tab's Actors page: the families of the area the game is in (MkwVkHost actors_list) */
int hos_oot_actors_list(MkwVkActorRow *rows, int max, char *area, int area_cap, int32_t *never) {
    char map[OAF_NAME];
    if (never) *never = 0;
    if (area && area_cap > 0) area[0] = 0;
    if (!hos_oot_current_map(map, sizeof map)) return 0;
    if (area && area_cap > 0) oaf_copy(area, (size_t)area_cap, map, (size_t)-1);
    OafFamily fam[OAF_KINDS];
    uint32_t never_placed = 0;
    AcquireSRWLockExclusive(&lock);
    env_once();
    const int n = oaf_families(&oaf, map, 1, fam, max < OAF_KINDS ? max : OAF_KINDS, &never_placed);
    ReleaseSRWLockExclusive(&lock);
    if (never) *never = (int32_t)never_placed;
    for (int i = 0; i < n && i < max && i < OAF_KINDS; i++) {
        memset(&rows[i], 0, sizeof rows[i]);
        oaf_copy(rows[i].name, sizeof rows[i].name, fam[i].name, (size_t)-1);
        rows[i].total = (int32_t)fam[i].total, rows[i].tied = (int32_t)fam[i].tied, rows[i].gone = (int32_t)fam[i].gone;
        rows[i].state = fam[i].state;
    }
    return n;
}

/* The page's switch (MkwVkHost actors_set): the family off or back on in the area the game is in, for this session */
void hos_oot_actors_set(const char *family, int off) {
    char map[OAF_NAME];
    if (!family || !hos_oot_current_map(map, sizeof map)) return;
    AcquireSRWLockExclusive(&lock);
    const int r = oaf_rule_set(&oaf, map, family, off != 0, 0, 0);
    ReleaseSRWLockExclusive(&lock);
    if (r) hos_log("actors: the menu's switch %s %s was not kept (%s)", map, family, r == -1 ? "no room for another rule" : "the text is not usable");
    else hos_log("actors: menu: %s %s %s (applies when the area loads again)", map, family, off ? "off" : "on");
}

int hos_oot_actors_reload(void) { return hos_oot_reload_area(); }

/* The live input file's "!actors ..." (host/nn_hid.c): 1 when the line was this command's. The answer goes to the log */
int hos_oot_actors_command(const char *line) {
    char here[OAF_NAME] = "", reply[256] = "", list_map[OAF_NAME] = "", text[4096];
    hos_oot_current_map(here, sizeof here);
    AcquireSRWLockExclusive(&lock);
    env_once();
    const OafCmd r = oaf_command(&oaf, line, here, reply, sizeof reply, list_map, sizeof list_map);
    text[0] = 0;
    if (r == OAF_CMD_LIST) oaf_list_text(&oaf, list_map, rx_option(HOS_OPT_CHEAT_ACTORS, 1) != 0, text, sizeof text);
    ReleaseSRWLockExclusive(&lock);
    if (r == OAF_CMD_NONE) return 0;
    if (r == OAF_CMD_LIST) {
        for (char *p = text; *p;) {
            char *end = strchr(p, '\n');
            if (end) *end = 0;
            hos_log("actors: %s", p);
            if (!end) break;
            p = end + 1;
        }
    } else if (r == OAF_CMD_RELOAD) {
        hos_log("actors: reload %s", hos_oot_reload_area() ? "asked: the area loads again, Link at its entrance" : "refused (see above)");
    } else {
        hos_log("actors: %s%s", r == OAF_CMD_ERROR ? "not done: " : "", reply);
    }
    return 1;
}
