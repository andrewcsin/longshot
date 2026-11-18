/* (longshot) HOS_OOT_BOOT_SAVE: the game starts in a save, with no title screen and no presses (oot_boot_save.h).

   HOS_OOT_BOOT_SAVE=1 loads the newest save (its progress.sav's mtime, as the Skip title row finds it), =slot_NN the save
   in that slot (00 to 05). Unset, 0 or off: the title as always. For test and development runs; the Skip title row is the
   players' way.

   The game's title is a script graph, Sequence/NormalTitle.module.ainb. When the game reads it, the save branch is pointed
   past the title screen at the step that Continue, a save card and Yes end in (oot_title_graph.c), and once the graph has
   started (the game data UI_Debug_IsOpenedTitle, which its first node sets) the save is put where a pick on the save list
   puts it: the slot into CaptionData's SelectedSavePathIndex (hos_main.c, hos_oot_boot_save_write, as SaveCard_Pick does).
   The game then loads that save its own way: the title's setup (the maps' preload, Master Quest mode, the account save)
   and everything after the pick run as they do after a press.

   The change is made only for a slot the save list could pick (its progress.sav and caption.sav there): once the graph
   is changed there is no title to fall back to, so a pick that cannot be made is "failed", and the game loads whatever
   the list last held. Every whole read of the graph is changed until the pick is made (the game may read it more than
   once at its start), and later ones are left alone; once the player is seen, each copy changed is put back as it was,
   so a title the game opens again (Back to title) is the title. A start that never gets there gives up: the graph never
   read whole within GIVE_UP_NS of the game's first controller read (the title shows: "refused", and presses take over),
   or the pick not made within GIVE_UP_NS of the change ("failed").

   Threads: the file hook runs on the game's loader threads, the tick on whichever thread reads the controllers (more
   than one may), the state on the control bridge's. Shared values are atomics; the graphs' list is published with a
   release store of its count and read with acquire. */
#include "oot_boot_save.h"
#include "oot_autoload.h"
#include "oot_title_graph.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern const char *hos_user_dir;   /* (host/nn_fs.c) */
extern void hos_log(const char *fmt, ...);
extern int64_t hos_now_ns(void);   /* (host/hos_main.c) */
extern int hos_oot_boot_save_write(unsigned slot);   /* (host/hos_main.c: 1 written, 0 not yet, -1 cannot) */
extern int hos_oot_title_opened(void);   /* (host/hos_main.c: 1 once the title's graph has started) */
extern int hos_oot_player_seen(void);   /* (host/hos_main.c: the lifted player's movement ran lately) */

enum { SLOTS = 6, GRAPHS = 4 };   /* (the game's own slots, slot_00 to slot_05; Master Quest's are 06 to 11) */
#define GIVE_UP_NS 90000000000LL

static int slot_chosen = -2;   /* (-2 not yet read; -1 off) */
/* The start's one state word, moved only by compare-exchange: NONE (the graph not changed yet), CHANGED (changed, the pick
   to make), LOADED (picked), FAILED (changed, but no pick made: no title, an unknown save loads), REFUSED (the graph never
   changed: the title shows). A change that loses the race with a refusal is undone at once, so the two never meet. */
enum { NONE, CHANGED, LOADED, FAILED, REFUSED };
static int stage, restored, graphs_n;
static int64_t first_tick_ns, opened_ns;
/* (each copy of the title's graph changed, in guest memory, and the node its save branch had) */
static struct { uint8_t *data; size_t size; uint32_t title_node; } graphs[GRAPHS];
static int graphs_lock;   /* (the list's: two loader threads may add at once, and the restore reads it whole) */
static void graphs_take(void) { while (__atomic_exchange_n(&graphs_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void graphs_give(void) { __atomic_store_n(&graphs_lock, 0, __ATOMIC_RELEASE); }

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

/* stage from `from` to `to`; 1 when it moved */
static int move(int from, int to) {
    return __atomic_compare_exchange_n(&stage, &from, to, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void hos_oot_boot_save_reset(void) {
    STORE(slot_chosen, -2);
    stage = restored = graphs_n = 0;
    first_tick_ns = opened_ns = 0;
    memset(graphs, 0, sizeof graphs);
}

/* The NN of the last "slot_NN" folder in path, or -1. */
static int slot_of(const char *path) {
    const char *at = NULL;
    for (const char *p = path; (p = strstr(p, "slot_")); p++) at = p;
    if (!at || at[5] < '0' || at[5] > '9' || at[6] < '0' || at[6] > '9') return -1;
    return (at[5] - '0') * 10 + at[6] - '0';
}

static int is_file(const char *path) {
    struct stat st;
    return !stat(path, &st) && (st.st_mode & S_IFMT) == S_IFREG;
}

int hos_oot_boot_save_slot(const char *user_dir, const char *value) {
    if (!value || !*value || !strcmp(value, "0") || !strcmp(value, "off")) return -1;
    char newest[1024] = "";
    if (!hos_oot_newest_save(user_dir, newest, sizeof newest)) {
        hos_log("boot save: no saved game yet: the title screen stays");
        return -1;
    }
    char *at = NULL;   /* (newest is <profile>/slot_NN/progress.sav: at is its "slot_") */
    for (char *p = newest; (p = strstr(p, "slot_")); p++) at = p;
    int slot = slot_of(newest);
    if (strcmp(value, "1")) {   /* (slot_NN: that slot, in the newest save's profile) */
        const int wanted = !strncmp(value, "slot_", 5) && strlen(value) == 7 ? slot_of(value) : -1;
        if (wanted < 0) {
            hos_log("boot save: HOS_OOT_BOOT_SAVE=%s is neither 1 nor slot_NN: the title screen stays", value);
            return -1;
        }
        if (at) at[5] = (char)('0' + wanted / 10), at[6] = (char)('0' + wanted % 10);
        if (!at || !is_file(newest)) {
            hos_log("boot save: no save in %s: the title screen stays", value);
            return -1;
        }
        slot = wanted;
    }
    if (slot < 0 || slot >= SLOTS) {
        hos_log("boot save: slot_%02d is a Master Quest slot, which this does not load: the title screen stays", slot);
        return -1;
    }
    /* (the save list picks a slot by its caption: without caption.sav the game has no record of it to pick, and the pick
       would fail with the title already gone) */
    char caption[1024];
    const char *sep = strrchr(newest, '/'), *bsep = strrchr(newest, '\\');
    if (bsep > sep) sep = bsep;
    if (!sep || (size_t)(sep - newest) + sizeof "/caption.sav" > sizeof caption) {
        hos_log("boot save: the save's path is too long: the title screen stays");
        return -1;
    }
    snprintf(caption, sizeof caption, "%.*s%ccaption.sav", (int)(sep - newest), newest, *sep);
    if (!is_file(caption)) {
        hos_log("boot save: slot_%02d has no caption.sav, so the save list could not pick it: the title screen stays", slot);
        return -1;
    }
    hos_log("boot save: starting in %s (slot_%02d), past the title screen", newest, slot);
    return slot;
}

static int chosen(void) {
#if !defined(_WIN32) && !defined(__linux__)
    return -1;   /* (the game's side, host/hos_main.c, is there only on Windows and Linux: elsewhere the title as always) */
#else
    int slot = LOAD(slot_chosen);
    if (slot == -2) {
        slot = hos_oot_boot_save_slot(hos_user_dir, getenv("HOS_OOT_BOOT_SAVE"));
        int expected = -2;   /* (two threads at once: one choice kept, the other's dropped) */
        if (!__atomic_compare_exchange_n(&slot_chosen, &expected, slot, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) slot = expected;
    }
    return slot;
#endif
}

static int ends_with(const char *s, const char *tail) {
    const size_t n = strlen(s), m = strlen(tail);
    if (n < m) return 0;
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i], b = tail[i];
        if (a == '\\') a = '/';
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

int hos_oot_boot_save_wants(const char *guest_path) {
    return guest_path && ends_with(guest_path, "/Sequence/NormalTitle.module.ainb") && chosen() >= 0;
}

void hos_oot_boot_save_file(const char *guest_path, uint8_t *data, uint64_t got, int64_t offset, uint64_t file_size) {
    if (offset != 0 || !hos_oot_boot_save_wants(guest_path)) return;
    const int at = LOAD(stage);
    if (at != NONE && at != CHANGED) {
        /* (the start is made, or given up: a title the game opens again later, Back to title, is the title) */
        hos_log("boot save: %s read again: left as it is", guest_path);
        return;
    }
    if (got != file_size) {
        hos_log("boot save: %s was read in parts (%llu of %llu bytes): left as it is", guest_path, (unsigned long long)got,
                (unsigned long long)file_size);
        if (move(NONE, REFUSED)) hos_log("boot save: the title screen stays");
        return;
    }
    graphs_take();
    const int room = graphs_n < GRAPHS;
    graphs_give();
    if (!room) {   /* (a copy that could not be put back later is not changed) */
        hos_log("boot save: %s: more copies of the title's graph than %d: left as it is", guest_path, GRAPHS);
        return;
    }
    char why[200];
    uint32_t was = 0;
    const int ok = hos_oot_title_graph_patch(data, (size_t)got, why, sizeof why, &was);
    hos_log("boot save: %s: %s%s", guest_path, why, ok ? "" : ": left as it is");
    if (!ok) {
        if (move(NONE, REFUSED)) hos_log("boot save: the title screen stays");
        return;
    }
    if (!move(NONE, CHANGED) && LOAD(stage) != CHANGED) {
        /* (given up meanwhile: the title it chose must show, so this copy is undone at once) */
        if (ok == 1) hos_oot_title_graph_unpatch(data, (size_t)got, was);
        hos_log("boot save: %s: the start was given up meanwhile: undone", guest_path);
        return;
    }
    if (ok == 1) {   /* (ours: kept to put back once in play; a file that came changed is not ours to undo) */
        graphs_take();
        if (graphs_n < GRAPHS) graphs[graphs_n].data = data, graphs[graphs_n].size = (size_t)got, graphs[graphs_n++].title_node = was;
        graphs_give();
    }
}

/* Each copy of the graph changed, put back once in play (only where its bytes are still that graph with the change in
   it, so memory the game has given to something else is never written). Once, by whichever thread gets there first. */
static void restore(void) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&restored, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    graphs_take();
    const int n = graphs_n;
    int undone = 0;
    for (int i = 0; i < n; i++) undone += hos_oot_title_graph_unpatch(graphs[i].data, graphs[i].size, graphs[i].title_node);
    graphs_give();
    hos_log("boot save: in play: %d of %d copies of the title's graph as the game shipped them again%s", undone, n,
            undone < n ? " (the others no longer where they were read: left alone)" : "");
}

int hos_oot_boot_save_tick(void) {
    if (chosen() < 0) return 0;
    const int64_t now = hos_now_ns();
    int64_t first = __atomic_load_n(&first_tick_ns, __ATOMIC_RELAXED);
    if (!first) {
        int64_t zero = 0;
        first = now ? now : 1;
        if (!__atomic_compare_exchange_n(&first_tick_ns, &zero, first, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) first = zero;
    }
    switch (LOAD(stage)) {
    case REFUSED: return 0;
    case LOADED: case FAILED:
        if (hos_oot_player_seen()) restore();
        return 1;
    case NONE: {
        /* (the title's graph started and its file was never changed: read some other way than whole through the host's
           file reads; or it never came. The title shows, so the start is given back: the Skip title row and a test's
           driver press through it. The game reads no controller while it prepares its pipelines: not counted) */
        const int opened = hos_oot_title_opened();
        if (!opened && now - first < GIVE_UP_NS) return 1;
        if (!move(NONE, REFUSED)) return 1;   /* (changed meanwhile: carried on at the next tick) */
        hos_log(opened ? "boot save: the title's graph started unchanged (its file was not read whole through the host): "
                         "the title screen stays"
                       : "boot save: the title's graph was not read within 90 s of the game's start: the title screen stays");
        return 0;
    }
    default: break;
    }
    /* (CHANGED: the pick, once the graph has started; its 90 s count from then, so a slow title's setup is not counted) */
    if (!hos_oot_title_opened()) return 1;
    int64_t opened = __atomic_load_n(&opened_ns, __ATOMIC_RELAXED);
    if (!opened) {
        int64_t zero = 0;
        opened = now ? now : 1;
        if (!__atomic_compare_exchange_n(&opened_ns, &zero, opened, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) opened = zero;
    }
    const int r = hos_oot_boot_save_write((unsigned)chosen());
    if (r > 0) {
        if (move(CHANGED, LOADED)) hos_log("boot save: slot_%02d is the picked save; the game loads it", chosen());
    } else if (r < 0 || now - opened >= GIVE_UP_NS) {
        /* (hos_oot_boot_save_write logged why; the graph goes on with what the list last held) */
        if (move(CHANGED, FAILED) && r == 0) hos_log("boot save: the save could not be picked within 90 s of the title's start");
    }
    return 1;
}

const char *hos_oot_boot_save_state(void) {
    /* (asked from the control bridge's thread, maybe before the host knows its user folder: the slot is not chosen here) */
    const int slot = LOAD(slot_chosen);
    if (slot == -1) return "off";
    switch (LOAD(stage)) {
    case REFUSED: return "refused";
    case FAILED: return "failed";
    case LOADED: return "loaded";
    case CHANGED: return "picked";
    default: break;
    }
    if (slot == -2) {
#if !defined(_WIN32) && !defined(__linux__)
        return "off";
#else
        const char *v = getenv("HOS_OOT_BOOT_SAVE");
        if (!v || !*v || !strcmp(v, "0") || !strcmp(v, "off")) return "off";
#endif
    }
    return "waiting";
}
