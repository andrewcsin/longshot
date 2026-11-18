/* (longshot) The developer console's registry on the host (host/console.c, host/oot_console.c; docs/dev/reference/console.md): one table of
   commands (gpu/vk/console_schema.h) behind every door that sends it lines of text (the live input file, later the control bridge
   and the console in the game), one parser and one set of checks (gpu/vk/console_core.h), one answer and one log line.

   Rule: parse and check on the caller's thread, run at Link's update, answer by ticket. A command that only reads or touches
   the host answers at once. One that has to happen in the game (move Link, switch his age, set the clock...) becomes a REQUEST in
   a queue of CON_SLOTS: the oldest is taken at each of Link's updates (hos_console_take), what came of it is written back by its
   ticket (hos_console_done), and a request that waited CON_WAIT_MS without being taken is withdrawn with the status timeout. */
#pragma once

#include <stdint.h>

#include "../gpu/vk/console_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CON_SLOTS 32          /* requests waiting, taken or answered and kept */
#define CON_WAIT_MS 10000     /* a request not taken (or not answered) in this time is withdrawn */
#define CON_KEEP_MS 30000     /* an answer is kept this long for hos_console_result */
#define CON_POUCH_ITEMS 5     /* the pouch editor's items (host/hos_main.c oot_edit_pouch) */

/* what Link's update is asked to do */
typedef enum {
    CON_OP_NONE,
    CON_OP_MARK,        /* the Debug tab's Mark position */
    CON_OP_RETURN,      /* Return to mark */
    CON_OP_POS,         /* pos[0..2]: mark there, then return to it */
    CON_OP_TELEPORT,    /* n[0]: the destination's index */
    CON_OP_AGE,         /* n[0]: 0 the child, 1 the adult, 2 the other one */
    CON_OP_TIME,        /* n[0]: the clock, seconds of the day */
    CON_OP_POUCH,       /* n[0]: the pouch editor's item, n[1]: the change (-10 to 10) */
    CON_OP_INVENTORY    /* n[0]: the Inventory page's item, n[1]: its op (0..127 adds op - 64, 200 unlocks or relocks) */
} ConOp;

typedef struct ConRequest {
    int ticket;
    ConOp op;
    float pos[3];
    int n[2];
} ConRequest;

/* A Debug tab action number ("!cheat N" in the live file) as a request: ok 0 when N is no action. The class is what the room
   gate sees: the clock, the pouch and the inventory are world; a position writer is refused during a journey. */
typedef struct ConCheat {
    int ok;
    ConOp op;
    unsigned char cls, journey;
    const char *why;   /* CON_WORLD: why a room refuses it */
    int n0, n1;
} ConCheat;

static inline ConCheat con_cheat_decode(long long n) {
    ConCheat d;
    memset(&d, 0, sizeof d);
    d.cls = CON_LOCAL;
    if (n >= 3000) {   /* (the item is checked where the request is taken: an item past the page's rows does nothing) */
        d.ok = 1, d.op = CON_OP_INVENTORY, d.cls = CON_WORLD, d.why = CON_WHY_SAVE;
        d.n0 = (int)((n - 3000) / 256), d.n1 = (int)((n - 3000) % 256);
    } else if (n == 999) {
        d.ok = 1, d.op = CON_OP_AGE, d.n0 = 2;
    } else if (n >= 1000) {
        d.ok = 1, d.op = CON_OP_TELEPORT, d.journey = 1, d.n0 = (int)(n - 1000);
    } else if (n >= 200) {   /* 200 + item * 32 + change + 10: change -10 to 10, never 0 */
        const int item = (int)((n - 200) / 32), change = (int)((n - 200) % 32) - 10;
        if (item < CON_POUCH_ITEMS && change && change >= -10 && change <= 10)
            d.ok = 1, d.op = CON_OP_POUCH, d.cls = CON_WORLD, d.why = CON_WHY_SAVE, d.n0 = item, d.n1 = change;
    } else if (n >= 100 && n < 124) {
        d.ok = 1, d.op = CON_OP_TIME, d.cls = CON_WORLD, d.why = CON_WHY_TIME, d.n0 = (int)(n - 100) * 3600;
    } else if (n == 2) {
        d.ok = 1, d.op = CON_OP_MARK;
    } else if (n == 3) {
        d.ok = 1, d.op = CON_OP_RETURN, d.journey = 1;
    }
    return d;
}

/* ---- the doors (any thread) ---- */

/* Runs one line from a door. door_id: the bridge connection's number (else 0). debug_tools: the Debug tools switch, which the
   console door needs. The reply is filled whatever the status. CS_PENDING: the request waits for Link's update and *ticket is its
   number (0 otherwise); ask hos_console_result for what came of it. Every line but a read from the bridge is written to the log:
   "console: <door>: <line> -> <status>: <headline>", a pending one when it ends. */
ConStatus hos_console_run(ConDoor door, int door_id, int debug_tools, const char *line, ConReply *reply, int *ticket);
/* The live input file's door (host/nn_hid.c): the line as it was read, with its "!" and its line end */
void hos_console_live(const char *line);
/* CS_PENDING while a ticket waits, else what came of it (kept CON_KEEP_MS); CS_CANCELLED for a number not known */
ConStatus hos_console_result(int ticket, ConReply *reply);
/* withdraws the requests that waited too long (every entry point does; a door that is polled anyway may call it) */
void hos_console_poll(void);

/* ---- Link's update (host/hos_main.c, host/oot_console.c) ---- */

/* the oldest request not taken yet: 1 with it in *out (the slot is now taken), else 0 */
int hos_console_take(ConRequest *out);
/* what came of a taken request: the headline is the text's first line */
void hos_console_done(int ticket, ConStatus status, const char *text);

/* What a request is as the game's update runs it (host/oot_console.c): the Debug tab's action number the update's dispatch
   takes, the position for a "pos", and the age wanted (-1 the other one). 0 when the request names nothing the update can do:
   it is answered (failed) here and nothing is left to do. */
typedef struct OotConAction {
    int action;
    int has_pos;
    float pos[3];
    int adult;
    int time_s;   /* a CON_OP_TIME's clock, seconds of the day; -1 for any other request */
} OotConAction;
int hos_oot_console_action(const ConRequest *r, OotConAction *a);

/* What the game's update last saw of where Link is: the registry's reads (pos, age, status) answer from it on the caller's thread and
   touch no guest memory. host/hos_main.c fills it at Link's update, twice a second (hos_oot_console_note); it stops being filled
   at the title, in a load or in a pause, and its age says so (hos_oot_console_read). */
typedef struct OotConSample {
    int valid;           /* 0 until Link has been updated */
    char map[80];        /* Sequence_CurrentBanc as the game spells it, "" when not read */
    int age;             /* 1 the child, 0 the adult, -1 not read */
    int have_pos;
    float pos[3];        /* Link's position, metres (the control bridge's pos) */
    int event, loading;  /* an event (a cutscene, a map change's) is playing; a map is loading */
    int clock_s;         /* the game's clock, seconds of the day (0 to 86399); -1 not read */
} OotConSample;
void hos_oot_console_note(const OotConSample *s, int64_t now_ns);                   /* Link's update only */
int hos_oot_console_read(OotConSample *out, int64_t now_ns, int64_t *age_ms);        /* any thread: 1 with the sample and how old it is, 0 none yet */
/* What Link has of each Inventory page item (the page's count: a quantity, or 1/0 for what he has or has not), taken by Link's update twice a second
   (oot_inventory_refresh) for the Insert menu and kept here too: the Vulkan back end's rx_option answers 0 for an id it has no branch for, so the
   menu's copy cannot be read back. give and take decide "has it already" from it. */
void hos_oot_console_item_note(int index, int count);   /* Link's update only: count -1 when the pouch is not readable (no save loaded) */
int hos_oot_console_item(int index);                    /* any thread: the last count, -1 not read yet or no such item */

/* The room: CON_ROOM_IN while this game is in a co-op room, CON_ROOM_JOURNEY while a Go to friend journey runs. Main has no
   co-op code, so host/oot_console.c answers 0; the co-op hook fills it in (docs/dev/reference/console.md). HOS_CONSOLE_ROOM=allow in the
   environment (never longshot_env.txt) lets the live file and the bridge run world commands in a room, as the co-op runner does. */
unsigned hos_console_room(void);

/* ---- for the console in the game (gpu/vk/vk_console.cpp, through MkwVkHost.console_*; any thread) ---- */

/* The next line another door (the live file, the bridge) ran after *seq, as the log says it without "console: " ("live: pos 1 2 3 -> ok:
   returned to 1.00 2.00 3.00"), into out; *seq moves past it. 1 with a line, 0 with none. *seq 0 starts from now on, so a console
   that opens does not replay what ran before. At most 8 lines a second are kept (the rest are only logged), the last 32 are held. */
int hos_console_feed(unsigned *seq, char *out, size_t cap);
/* The names completion offers for an argument of this kind (CA_MAP, CA_ITEM, CA_FLAG, CA_SLOT): the index-th into out, 1, or 0 past
   the last. Only the maps' (the teleport table's) so far; the other kinds answer 0 until their commands exist. */
int hos_console_name(int kind, int index, char *out, size_t cap);

/* for the tests: the handlers' ids, in the order the host binds them (NULL past the last) */
const char *hos_console_handler_id(int i);

#ifdef __cplusplus
}
#endif
