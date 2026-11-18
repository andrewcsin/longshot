/* (longshot) The developer console's game side (host/console.h): what a request is as the game's update runs it, and the room.

   The registry (host/console.c) queues requests; Link's update (host/hos_main.c oot_update_player_cheats) takes the oldest and
   runs it through the routines the Debug tab's actions already use, by the action number that tab sends (docs/development.md,
   "Debug tools"): hos_oot_console_action turns a request into that number, and into the position a "pos" carries. Nothing here
   touches guest memory. */
#include "console.h"
#include "../gpu/vk/oot_cheat_items.h"

#include <stdio.h>
#include <string.h>

/* The Inventory page's rows (gpu/vk/oot_cheat_items.h), as host/hos_main.c counts them */
#define OOT_ITEM_ONE(label, name, kind) + 1
#define OOT_NO_SECTION(name)
enum { OOT_CONSOLE_ITEMS = 0 OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_ONE) };

/* The room. Main has no co-op code, so no game is in a room and no journey runs: the co-op hook (docs/dev/reference/console.md, "The room")
   replaces this with Co-op's own state (CON_ROOM_IN while joined or reconnecting, CON_ROOM_JOURNEY while a Go to friend
   journey is not idle). It is the only place the registry asks. */
unsigned hos_console_room(void) { return 0; }

/* ---- what the registry's reads answer from ---- */

static OotConSample sample;
static int64_t sample_at;
static int sample_lock;

void hos_oot_console_note(const OotConSample *s, int64_t now_ns) {
    while (__atomic_exchange_n(&sample_lock, 1, __ATOMIC_ACQUIRE)) {}
    sample = *s;
    sample.valid = 1;
    sample_at = now_ns;
    __atomic_store_n(&sample_lock, 0, __ATOMIC_RELEASE);
}

int hos_oot_console_read(OotConSample *out, int64_t now_ns, int64_t *age_ms) {
    int valid;
    while (__atomic_exchange_n(&sample_lock, 1, __ATOMIC_ACQUIRE)) {}
    valid = sample.valid;
    *out = sample;
    *age_ms = valid ? (now_ns - sample_at) / 1000000 : 0;
    __atomic_store_n(&sample_lock, 0, __ATOMIC_RELEASE);
    return valid;
}

/* ---- what Link has of each Inventory page item ---- */

/* One word per item, count + 1 so that zero is "not read": the update stores, any thread loads. */
static int item_have[OOT_CONSOLE_ITEMS];

void hos_oot_console_item_note(int index, int count) {
    if (index >= 0 && index < OOT_CONSOLE_ITEMS) __atomic_store_n(&item_have[index], count < 0 ? 0 : count + 1, __ATOMIC_RELAXED);
}

int hos_oot_console_item(int index) {
    return index >= 0 && index < OOT_CONSOLE_ITEMS ? __atomic_load_n(&item_have[index], __ATOMIC_RELAXED) - 1 : -1;
}

int hos_oot_console_action(const ConRequest *r, OotConAction *a) {
    const char *why = NULL;
    memset(a, 0, sizeof *a);
    a->adult = -1;
    a->time_s = -1;
    switch (r->op) {
    case CON_OP_MARK:
        a->action = 2;
        break;
    case CON_OP_RETURN:
        a->action = 3;
        break;
    case CON_OP_POS:
        a->action = 3, a->has_pos = 1;
        memcpy(a->pos, r->pos, sizeof a->pos);
        break;
    case CON_OP_TELEPORT:   /* (1000 + the destination: the table has far fewer than the 2000 the number can hold) */
        if (r->n[0] < 0 || r->n[0] >= 2000) why = "no such destination";
        else a->action = 1000 + r->n[0];
        break;
    case CON_OP_AGE:
        a->action = 999;
        a->adult = r->n[0] == 2 ? -1 : r->n[0] ? 1 : 0;
        break;
    case CON_OP_TIME:   /* (any second of the day; the update's dispatch takes 100 + the hour, and the second from time_s) */
        if (r->n[0] < 0 || r->n[0] >= 24 * 3600) why = "the clock is set to a time of day";
        else a->action = 100 + r->n[0] / 3600, a->time_s = r->n[0];
        break;
    case CON_OP_POUCH:
        if (r->n[0] < 0 || r->n[0] >= CON_POUCH_ITEMS || !r->n[1] || r->n[1] < -10 || r->n[1] > 10) why = "no such pouch change";
        else a->action = 200 + r->n[0] * 32 + r->n[1] + 10;
        break;
    case CON_OP_INVENTORY:
        if (r->n[0] < 0 || r->n[0] >= OOT_CONSOLE_ITEMS) why = "the Inventory page has no such item";
        else if (r->n[1] < 0 || r->n[1] > 255) why = "no such inventory operation";
        else a->action = OOT_CHEAT_ITEM_ACTION + r->n[0] * 256 + r->n[1];
        break;
    default:
        why = "not a request the game can run";
        break;
    }
    if (why) {
        hos_console_done(r->ticket, CS_FAILED, why);
        memset(a, 0, sizeof *a);
        return 0;
    }
    return 1;
}
