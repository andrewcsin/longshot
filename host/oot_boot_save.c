/* (longshot) HOS_OOT_BOOT_SAVE: the game starts in a save, with no title screen and no presses (oot_boot_save.h).

   HOS_OOT_BOOT_SAVE=1 loads the newest save (its progress.sav's mtime, as the Skip title row finds it), =slot_NN the save
   in that slot (00 to 05). Unset, 0 or off: the title as always. For test and development runs; the Skip title row is the
   players' way.

   The game's title is a script graph, Sequence/NormalTitle.module.ainb. When the game reads it, the save branch is pointed
   past the title screen at the step that Continue, a save card and Yes end in (oot_title_graph.c), and once the graph has
   started (the game data UI_Debug_IsOpenedTitle, which its first node sets) the save is put where a pick on the save list
   puts it: the slot into CaptionData's SelectedSavePathIndex (hos_main.c, hos_oot_boot_save_write, as SaveCard_Pick does).
   The game then loads that save its own way: the title's setup (the maps' preload, Master Quest mode, the account save)
   and everything after the pick run as they do after a press. A game with no save keeps its title, and the change is made
   only when the save is there: a file left unchanged is the title as always, and a changed one with no slot would load
   whatever the list last held. */
#include "oot_boot_save.h"
#include "oot_autoload.h"
#include "oot_title_graph.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern const char *hos_user_dir;   /* (host/nn_fs.c) */
extern void hos_log(const char *fmt, ...);
extern int hos_oot_boot_save_write(unsigned slot);   /* (host/hos_main.c: 1 written, 0 not yet, -1 cannot) */
extern int hos_oot_title_opened(void);   /* (host/hos_main.c: 1 once the title's graph has started) */
extern int hos_oot_player_seen(void);   /* (host/hos_main.c: the lifted player's movement ran lately) */

enum { SLOTS = 6 };   /* (the game's own slots, slot_00 to slot_05; Master Quest's are 06 to 11) */

static int slot_chosen = -2;   /* (-2 not yet read; -1 off) */
static int patched, written, refused, failed, restored;
/* (the title's graph as the game keeps it, in guest memory, and the node its save branch had: put back once the save
   has loaded, so a title the game opens again from the copy it kept, Back to title, is the title) */
static uint8_t *graph;
static size_t graph_size;
static uint32_t title_node;

void hos_oot_boot_save_reset(void) {
    slot_chosen = -2, patched = written = refused = failed = restored = 0;
    graph = NULL, graph_size = 0, title_node = 0;
}

/* The NN of the last "slot_NN" folder in path, or -1. */
static int slot_of(const char *path) {
    const char *at = NULL;
    for (const char *p = path; (p = strstr(p, "slot_")); p++) at = p;
    if (!at || at[5] < '0' || at[5] > '9' || at[6] < '0' || at[6] > '9') return -1;
    return (at[5] - '0') * 10 + at[6] - '0';
}

int hos_oot_boot_save_slot(const char *user_dir, const char *value) {
    if (!value || !*value || !strcmp(value, "0") || !strcmp(value, "off")) return -1;
    char newest[1024] = "";
    if (!hos_oot_newest_save(user_dir, newest, sizeof newest)) {
        hos_log("boot save: no saved game yet: the title screen stays");
        return -1;
    }
    int slot = slot_of(newest);
    if (strcmp(value, "1")) {   /* (slot_NN: that slot, in the newest save's profile) */
        const int wanted = !strncmp(value, "slot_", 5) ? slot_of(value) : -1;
        if (wanted < 0 || strlen(value) != 7) {
            hos_log("boot save: HOS_OOT_BOOT_SAVE=%s is neither 1 nor slot_NN: the title screen stays", value);
            return -1;
        }
        char *at = NULL;
        for (char *p = newest; (p = strstr(p, "slot_")); p++) at = p;
        if (at) at[5] = (char)('0' + wanted / 10), at[6] = (char)('0' + wanted % 10);
        struct stat st;
        if (!at || stat(newest, &st)) {
            hos_log("boot save: no save in %s: the title screen stays", value);
            return -1;
        }
        slot = wanted;
    }
    if (slot < 0 || slot >= SLOTS) {
        hos_log("boot save: slot_%02d is a Master Quest slot, which this does not load: the title screen stays", slot);
        return -1;
    }
    hos_log("boot save: starting in %s (slot_%02d), past the title screen", newest, slot);
    return slot;
}

static int chosen(void) {
    if (slot_chosen == -2) slot_chosen = hos_oot_boot_save_slot(hos_user_dir, getenv("HOS_OOT_BOOT_SAVE"));
    return slot_chosen;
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
    if (__atomic_load_n(&patched, __ATOMIC_RELAXED) || __atomic_load_n(&refused, __ATOMIC_RELAXED)) {
        /* (the start is made once: a title the game opens again later, Back to title, is the title) */
        hos_log("boot save: %s read again: left as it is (the start was made once)", guest_path);
        return;
    }
    if (got != file_size) {
        hos_log("boot save: %s was read in parts (%llu of %llu bytes): left as it is, the title screen stays", guest_path,
                (unsigned long long)got, (unsigned long long)file_size);
        __atomic_store_n(&refused, 1, __ATOMIC_RELAXED);
        return;
    }
    char why[200];
    uint32_t was = 0;
    const int ok = hos_oot_title_graph_patch(data, (size_t)got, why, sizeof why, &was);
    if (ok) graph = data, graph_size = (size_t)got, title_node = was;
    hos_log("boot save: %s: %s%s", guest_path, why, ok ? "" : ": left as it is, the title screen stays");
    __atomic_store_n(ok ? &patched : &refused, 1, __ATOMIC_RELAXED);
}

int hos_oot_boot_save_tick(void) {
    if (chosen() < 0 || __atomic_load_n(&refused, __ATOMIC_RELAXED)) return 0;
    if (!__atomic_load_n(&patched, __ATOMIC_RELAXED)) {
        /* (the title's graph started and its file was never changed: read some other way than the host's file reads.
           The title shows, so the start is given back: the Skip title row and a test's driver press through it) */
        if (!hos_oot_title_opened()) return 1;
        hos_log("boot save: the title's graph started unchanged (its file was not read whole through the host): the "
                "title screen stays");
        __atomic_store_n(&refused, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (written) {
        /* (in play: the save branch back as it was, in the graph the game keeps; only if those bytes are still that graph
           with the change in it, so memory the game has since given to something else is never written) */
        if (!restored && graph && hos_oot_player_seen()) {
            restored = 1;
            const int undone = hos_oot_title_graph_unpatch(graph, graph_size, title_node);
            hos_log("boot save: in play: %s", undone ? "the title's graph is as the game shipped it again"
                                                     : "the title's graph is no longer where it was read: left alone");
        }
        return 1;
    }
    const int r = hos_oot_boot_save_write((unsigned)slot_chosen);
    if (r > 0) {
        __atomic_store_n(&written, 1, __ATOMIC_RELAXED);
        hos_log("boot save: slot_%02d is the picked save; the game loads it", slot_chosen);
    } else if (r < 0) {
        /* (logged by hos_oot_boot_save_write; the graph goes on with what the list last held) */
        __atomic_store_n(&failed, 1, __ATOMIC_RELAXED), __atomic_store_n(&written, 1, __ATOMIC_RELAXED);
    }
    return 1;
}

const char *hos_oot_boot_save_state(void) {
    /* (asked from the control bridge's thread, maybe before the host knows its user folder: the slot is not chosen here) */
    const int slot = __atomic_load_n(&slot_chosen, __ATOMIC_RELAXED);
    if (slot == -1) return "off";
    if (__atomic_load_n(&refused, __ATOMIC_RELAXED)) return "refused";
    if (__atomic_load_n(&failed, __ATOMIC_RELAXED)) return "failed";
    if (__atomic_load_n(&written, __ATOMIC_RELAXED)) return "loaded";
    if (__atomic_load_n(&patched, __ATOMIC_RELAXED)) return "picked";
    if (slot == -2) {
        const char *v = getenv("HOS_OOT_BOOT_SAVE");
        if (!v || !*v || !strcmp(v, "0") || !strcmp(v, "off")) return "off";
    }
    return "waiting";
}
