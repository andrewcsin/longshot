/* The developer console's registry on the host (host/console.c) and the game side's request mapping (host/oot_console.c), built as
   the host builds them with the host calls they make replaced by stand-ins: the log, the clock, the renderer's and the Controls
   page's calls, the teleport table, the room. tests/test_console_registry.py builds and runs it, one case by name; tests/
   test_console_queue.py runs the threads case under ThreadSanitizer.
   A failed check prints "FAIL:<line> <check>" and exits 1; a case ends with a "PASS: ..." line. */
#define _GNU_SOURCE
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS   /* (before the first include, as the Windows-target check wants) */
#endif
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/console.h"
#include "gpu/vk/oot_cheat_items.h"
#include "gpu/vk/vk_api.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* the environment: a value, or none (Windows has no setenv; an empty value removes a variable there, which the cases that set "" allow) */
#ifdef _WIN32
static void put_env(const char *name, const char *value) { _putenv_s(name, value ? value : ""); }
#else
static void put_env(const char *name, const char *value) { if (value) setenv(name, value, 1); else unsetenv(name); }
#endif

#define OOT_ITEM_ONE(label, name, kind) + 1
#define OOT_NO_SECTION(name)
enum { ITEMS = 0 OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_ONE) };   /* (the Inventory page's rows) */
#define OOT_ITEM_NAME_(label, name, kind) name,
static const char *const test_item_names[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_NAME_)};
static int item_index(const char *name) {
    for (int i = 0; i < ITEMS; i++)
        if (!strcmp(test_item_names[i], name)) return i;
    return -1;
}

/* ---- the stand-ins ---- */
static int64_t now_ns = 1000000000000LL;
int64_t hos_now_ns(void) { return __atomic_load_n(&now_ns, __ATOMIC_RELAXED); }
static void tick_ms(int64_t ms) { __atomic_fetch_add(&now_ns, ms * 1000000, __ATOMIC_RELAXED); }

static char logs[512][420];
static int nlogs;
static int log_lock;
void hos_log(const char *format, ...) {
    va_list args;
    while (__atomic_exchange_n(&log_lock, 1, __ATOMIC_ACQUIRE)) {}
    va_start(args, format);
    if (nlogs < 512) vsnprintf(logs[nlogs++], sizeof logs[0], format, args);
    va_end(args);
    __atomic_store_n(&log_lock, 0, __ATOMIC_RELEASE);
}
static int log_count(const char *text) {   /* how many lines contain text */
    int n = 0;
    for (int i = 0; i < nlogs; i++) n += strstr(logs[i], text) != NULL;
    return n;
}
static void clear_logs(void) { nlogs = 0; }

static int effects;
static char effect_text[200];
static void effect(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(effect_text, sizeof effect_text, fmt, args);
    va_end(args);
    effects++;
}
void rx_request_frame_dump(void) { effect("dump"); }
volatile int hos_nvn_sync_log_on;
static int shots_taken;   /* what the renderer says: 1 it takes timed pictures (the WebGPU renderer's), 0 it has none (every build of this tree: the stubs) */
int rx_set_screenshot_ms(int64_t ms) { effect("shots %lld", (long long)ms); return shots_taken; }
void rx_request_rdoc_capture(int frames) { effect("rdoc %d", frames); }
void rx_flash_dark_arm(void) { effect("flasharm"); }
void hos_bind(int set, int button, int slot, int code) { effect("bind %d %d %d %d", set, button, slot, code); }
volatile int hos_prompts_row = -1;
/* The Insert menu's side of the Inventory page, as the Vulkan back end has it (gpu/vk/vk_replay.cpp, gpu/vk/vk_menu.cpp): the game side's rx_option_set stores
   a count (-1 not read), and rx_option answers 0 for every id it has no branch for, the page's counts included: they cannot be read back through it. */
static int menu_counts[ITEMS];
void rx_option_set(int id, int value) { if (id >= OOT_CHEAT_ITEM_BASE && id < OOT_CHEAT_ITEM_BASE + ITEMS) menu_counts[id - OOT_CHEAT_ITEM_BASE] = value; }
int rx_option(int id, int otherwise) { (void)id; (void)otherwise; return 0; }
/* what the game's update does twice a second for each item (host/hos_main.c oot_inventory_refresh: tests/test_console_registry.py reads that the two calls are
   there): publishes what Link has of it to the menu, and to the registry, which is where give and take read it */
static void publish_have(int item, int n) { rx_option_set(OOT_CHEAT_ITEM_BASE + item, n); hos_oot_console_item_note(item, n); }
static void set_all_have(int n) { for (int i = 0; i < ITEMS; i++) publish_have(i, n); }

#define DESTINATIONS 5
int hos_oot_destination(int index, const char **child, const char **adult) {
    static const char *const kids[DESTINATIONS] = {"KokiriForest_Child", "HyruleField_Child", NULL, "Market_Child", "DeathMountain_Child"};
    static const char *const adults[DESTINATIONS] = {"KokiriForest_Adult", "HyruleField_Adult", "Fortress_Adult", "Market_Adult", "DeathMountain_Adult"};
    if (index < 0 || index >= DESTINATIONS) return 0;
    *child = kids[index], *adult = adults[index];
    return 1;
}

static unsigned room_bits;
unsigned hos_console_room(void) { return room_bits; }   /* (host/oot_console.c's is built as oot_room_stub below) */

/* ---- helpers ---- */
static ConReply reply;
static int ticket;
static ConStatus run(ConDoor door, int debug, const char *line) { return hos_console_run(door, 7, debug, line, &reply, &ticket); }
static ConStatus run_bridge(int id, const char *line) { return hos_console_run(CON_DOOR_BRIDGE, id, 0, line, &reply, &ticket); }
static ConStatus live(const char *line) { return run(CON_DOOR_LIVE, 0, line); }

/* the oldest request, taken and answered ok: 1 with it in *r */
static int take(ConRequest *r) { return hos_console_take(r); }

static void drain(void) {   /* (clear what an earlier case left) */
    ConRequest r;
    tick_ms(60000);
    hos_console_poll();
    while (take(&r)) hos_console_done(r.ticket, CS_OK, "x");
    tick_ms(60000);
    hos_console_poll();
}

/* ---- cases ---- */

static void bound(void) {
    int n, i, j, handlers = 0;
    const ConCommand *rows = con_commands(&n);
    for (i = 0; hos_console_handler_id(i); i++) handlers++;
    CHECK(handlers == n);   /* every row has one handler and every handler a row */
    for (i = 0; i < n; i++) {
        int bound = 0;
        for (j = 0; j < handlers; j++) bound += !strcmp(hos_console_handler_id(j), rows[i].id);
        CHECK(bound == 1);
    }
    for (j = 0; j < handlers; j++) {
        int rows_with = 0;
        for (i = 0; i < n; i++) rows_with += !strcmp(hos_console_handler_id(j), rows[i].id);
        CHECK(rows_with == 1);
    }
    CHECK(hos_console_handler_id(handlers) == NULL && hos_console_handler_id(-1) == NULL);
    /* what the schema takes as bounds matches the build's own constants */
    for (i = 0; i < n; i++)
        if (!strcmp(rows[i].id, "bind")) CHECK(rows[i].args[0].lo == 0 && rows[i].args[0].hi == HOS_SW_N - 1);
    CHECK(CON_POUCH_ITEMS == 5);
    puts("PASS: every row has one handler and every handler one row");
}

static void commands(void) {
    ConRequest r;
    drain();
    clear_logs();
    CHECK(live("!pos 1.5 2 -3.25") == CS_PENDING && ticket > 0 && !strncmp(reply.text, "put Link at 1.5 2 -3.25", 23));
    CHECK(take(&r) && r.op == CON_OP_POS && r.pos[0] == 1.5f && r.pos[1] == 2.0f && r.pos[2] == -3.25f && r.ticket == ticket);
    hos_console_done(r.ticket, CS_OK, "returned to 1.50 2.00 -3.25");
    CHECK(log_count("console: live: !pos 1.5 2 -3.25 -> ok: returned to 1.50 2.00 -3.25") == 1);   /* (the line is logged when it ends) */
    CHECK(live("mark") == CS_PENDING && take(&r) && r.op == CON_OP_MARK);
    hos_console_done(r.ticket, CS_OK, "marked");
    CHECK(live("return") == CS_PENDING && take(&r) && r.op == CON_OP_RETURN);
    hos_console_done(r.ticket, CS_FAILED, "no mark");
    CHECK(live("teleport 3") == CS_PENDING && take(&r) && r.op == CON_OP_TELEPORT && r.n[0] == 3);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("tp Market_Adult") == CS_PENDING && take(&r) && r.op == CON_OP_TELEPORT && r.n[0] == 3);   /* the adult map's name */
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("teleport market-child") == CS_PENDING && take(&r) && r.n[0] == 3);                          /* '-' and case */
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("teleport fortress_adult") == CS_PENDING && take(&r) && r.n[0] == 2);                        /* a destination with no child map */
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("teleport 5") == CS_USAGE && ticket == 0 && strstr(reply.text, "no destination 5 (0 to 4)") && !take(&r));   /* past the table */
    CHECK(live("teleport -1") == CS_USAGE && live("teleport Nowhere") == CS_USAGE && strstr(reply.text, "no destination is called Nowhere"));
    CHECK(live("teleport 1 2") == CS_USAGE);   /* (a bare "teleport" lists: reads) */
    CHECK(live("age child") == CS_PENDING && take(&r) && r.op == CON_OP_AGE && r.n[0] == 0);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("age ADULT") == CS_PENDING && take(&r) && r.n[0] == 1);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("age toggle") == CS_PENDING && take(&r) && r.n[0] == 2);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("age old") == CS_USAGE && strstr(reply.text, "expected child|adult|toggle, not old"));   /* (a bare "age" reads) */
    /* the legacy numbers: a request the number stands for */
    CHECK(live("!cheat 122") == CS_PENDING && take(&r) && r.op == CON_OP_TIME && r.n[0] == 22 * 3600);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 2") == CS_PENDING && take(&r) && r.op == CON_OP_MARK);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 999") == CS_PENDING && take(&r) && r.op == CON_OP_AGE && r.n[0] == 2);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 1019") == CS_PENDING && take(&r) && r.op == CON_OP_TELEPORT && r.n[0] == 19);          /* (the game checks the table) */
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 10880") == CS_PENDING && take(&r) && r.op == CON_OP_INVENTORY && r.n[0] == 30 && r.n[1] == 200);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 220") == CS_PENDING && take(&r) && r.op == CON_OP_POUCH && r.n[0] == 0 && r.n[1] == 10);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("!cheat 150") == CS_USAGE && strstr(reply.text, "no Debug tab action has the number 150") && ticket == 0 && !take(&r));
    CHECK(live("!cheat 210") == CS_USAGE);                                                                       /* (a pouch change of nothing) */
    CHECK(live("!cheat x") == CS_USAGE && live("!cheat 1 2") == CS_USAGE && live("!cheat") == CS_USAGE);
    /* the host's own lines: their effects at once, nothing queued */
    effects = 0;
    CHECK(live("!bind 3 7") == CS_OK && effects == 1 && !strcmp(effect_text, "bind 0 3 0 7") && ticket == 0);
    CHECK(live("!bind 16 7") == CS_USAGE && effects == 1);
    CHECK(live("!prompts 2") == CS_OK && hos_prompts_row == 2);
    CHECK(live("!shots 500") == CS_UNAVAILABLE && !strcmp(effect_text, "shots 500") && ticket == 0);   /* (a Vulkan build: the line did nothing, and the answer says so) */
    CHECK(strstr(reply.text, "no effect") && strstr(reply.text, "RX_VK_SHOTS") && !strstr(reply.text, "a picture every"));
    CHECK(log_count("console: live: !shots 500 -> unavailable: no effect: this renderer takes no timed pictures; RX_VK_SHOTS") == 1);
    shots_taken = 1;
    CHECK(live("!shots 250") == CS_OK && !strcmp(effect_text, "shots 250") && !strcmp(reply.text, "a picture every 250 ms"));
    shots_taken = 0;
    CHECK(live("!rdoc") == CS_OK && !strcmp(effect_text, "rdoc 0") && live("!rdoc 4") == CS_OK && !strcmp(effect_text, "rdoc 4"));
    CHECK(live("!dump now please") == CS_OK && !strcmp(effect_text, "dump") && live("!flasharm") == CS_OK && !strcmp(effect_text, "flasharm"));
    hos_nvn_sync_log_on = 0;
    CHECK(live("!synclog") == CS_OK && hos_nvn_sync_log_on == 1);
    /* unknown, empty, malformed */
    CHECK(live("!foo") == CS_UNKNOWN && strstr(reply.text, "no command foo"));
    CHECK(live("!") == CS_OK && !reply.text[0] && live("") == CS_OK && live("# comment") == CS_OK);
    CHECK(live("!1x") == CS_UNKNOWN && live("say \"x") == CS_USAGE);   /* (a quote that is not closed is refused before the name is looked up) */
    CHECK(live("pos 1 2 \"3") == CS_USAGE && strstr(reply.text, "quote"));
    CHECK(live("pos 1 2 3 4") == CS_USAGE && live("pos nan 1 2") == CS_USAGE && live("pos 1e39 0 0") == CS_USAGE);
    CHECK(live("pos 3.4028234663852886e38 -3.4028234663852886e38 0") == CS_PENDING && take(&r) && r.pos[0] == 3.40282347e38f);   /* the float's own largest */
    hos_console_done(r.ticket, CS_OK, "x");
    puts("PASS: every command, its request and its checks");
}

static void legacy_pos_log(void) {
    clear_logs();
    CHECK(live("!pos 1 2") == CS_USAGE);
    CHECK(log_count("hid: !pos takes exactly X Y Z (three finite numbers, metres): line ignored") == 1);   /* (the line #1351's test player reads) */
    CHECK(log_count("console: live: !pos 1 2 -> usage: missing argument Z") == 1);
    clear_logs();
    CHECK(run(CON_DOOR_UI, 1, "pos 1 2") == CS_USAGE && log_count("hid: !pos") == 0);   /* (only the live file's old line) */
    CHECK(live("!posx 1 2 3") == CS_UNKNOWN && log_count("hid: !pos") == 0);
    puts("PASS: the old \"!pos\" refusal line");
}

static void tickets(void) {
    ConRequest r;
    ConReply got;
    int t;
    drain();
    clear_logs();
    CHECK(live("mark") == CS_PENDING);
    t = ticket;
    CHECK(hos_console_result(t, &got) == CS_PENDING && got.status == CS_PENDING);
    CHECK(take(&r) && r.ticket == t);
    CHECK(hos_console_result(t, &got) == CS_PENDING);                         /* taken, not answered */
    CHECK(!take(&r));                                                         /* (not twice) */
    hos_console_done(t, CS_OK, "marked 1.00 2.00 3.00\nsecond line");
    CHECK(hos_console_result(t, &got) == CS_OK && !strcmp(got.text, "marked 1.00 2.00 3.00\nsecond line"));
    hos_console_done(t, CS_FAILED, "again");                                   /* (answered once: a second answer changes nothing) */
    CHECK(hos_console_result(t, &got) == CS_OK);
    CHECK(log_count("console: live: mark -> ok: marked 1.00 2.00 3.00") == 1);
    CHECK(hos_console_result(t + 1000, &got) == CS_CANCELLED && strstr(got.text, "no such ticket"));
    CHECK(hos_console_result(0, &got) == CS_CANCELLED && hos_console_result(-5, &got) == CS_CANCELLED);
    hos_console_done(999999, CS_OK, "nobody");                                  /* (an answer to no ticket is ignored) */
    tick_ms(29000);
    CHECK(hos_console_result(t, &got) == CS_OK);                              /* (kept 30 s) */
    tick_ms(2000);
    CHECK(hos_console_result(t, &got) == CS_CANCELLED);
    /* the bridge's door: pending answers are its own, nothing is logged for it; a read from it is not logged either */
    clear_logs();
    CHECK(run_bridge(3, "mark") == CS_PENDING && ticket > 0);
    t = ticket;
    CHECK(take(&r));
    hos_console_done(t, CS_OK, "done");
    CHECK(nlogs == 0 && hos_console_result(t, &got) == CS_OK);
    CHECK(run_bridge(3, "help") == CS_OK && nlogs == 0);
    CHECK(run_bridge(3, "nosuch") == CS_UNKNOWN && log_count("console: bridge#3: nosuch -> unknown") == 1);   /* (what failed is) */
    CHECK(run_bridge(3, "pos 1 2") == CS_USAGE && log_count("console: bridge#3: pos 1 2 -> usage") == 1);
    puts("PASS: tickets");
}

static void queue(void) {
    ConRequest r;
    ConReply got;
    int i, t[CON_SLOTS + 2];
    char line[40];
    drain();
    clear_logs();
    /* order kept; capacity; busy when full; room again once an answer is old or taken */
    for (i = 0; i < CON_SLOTS; i++) {
        snprintf(line, sizeof line, "pos %d %d %d", i, i, i);
        CHECK(live(line) == CS_PENDING);
        t[i] = ticket;
        CHECK(i == 0 || t[i] > t[i - 1]);
    }
    CHECK(live("pos 9 9 9") == CS_REFUSED && strstr(reply.text, "busy: 32 requests are waiting") && ticket == 0);
    CHECK(run(CON_DOOR_UI, 1, "mark") == CS_REFUSED);
    for (i = 0; i < 5; i++) {   /* the oldest first, whole: X, Y and Z of one line */
        CHECK(take(&r) && r.ticket == t[i] && r.pos[0] == (float)i && r.pos[1] == (float)i && r.pos[2] == (float)i);
        hos_console_done(r.ticket, CS_OK, "ok");
    }
    CHECK(live("mark") == CS_PENDING);                                         /* (answered slots are reused, the oldest answer first) */
    t[CON_SLOTS] = ticket;
    CHECK(hos_console_result(t[0], &got) == CS_CANCELLED && hos_console_result(t[4], &got) == CS_OK);
    for (i = 5; i < CON_SLOTS; i++) CHECK(take(&r) && r.ticket == t[i]);
    CHECK(take(&r) && r.ticket == t[CON_SLOTS] && r.op == CON_OP_MARK && !take(&r));
    drain();
    /* withdrawn after 10 s without being taken: timeout, once, in the log */
    clear_logs();
    CHECK(live("pos 1 2 3") == CS_PENDING);
    t[0] = ticket;
    tick_ms(9000);
    hos_console_poll();
    CHECK(hos_console_result(t[0], &got) == CS_PENDING);
    tick_ms(1500);
    CHECK(hos_console_result(t[0], &got) == CS_TIMEOUT && strstr(got.text, "Link was not updated for 10 s"));
    CHECK(!take(&r));                                                          /* (and it is gone from the queue) */
    CHECK(log_count("console: live: pos 1 2 3 -> timeout: Link was not updated for 10 s") == 1);
    hos_console_poll();
    CHECK(log_count("-> timeout") == 1);
    /* the poll alone withdraws it, with nobody asking: the live door's 30 ms */
    clear_logs();
    CHECK(live("mark") == CS_PENDING);
    tick_ms(10500);
    hos_console_poll();
    CHECK(log_count("console: live: mark -> timeout") == 1 && !take(&r));
    /* taken but never answered: failed after 10 s */
    clear_logs();
    CHECK(live("return") == CS_PENDING);
    t[0] = ticket;
    CHECK(take(&r));
    tick_ms(10500);
    hos_console_poll();
    CHECK(hos_console_result(t[0], &got) == CS_FAILED && strstr(got.text, "the game did not answer") && log_count("console: live: return -> failed") == 1);
    /* the later request waits its turn: an old one withdrawn, a newer taken */
    CHECK(live("mark") == CS_PENDING);
    t[0] = ticket;
    tick_ms(6000);
    CHECK(live("return") == CS_PENDING);
    t[1] = ticket;
    tick_ms(5000);                                                             /* (the first has waited 11 s, the second 5) */
    CHECK(take(&r) && r.ticket == t[1] && r.op == CON_OP_RETURN && !take(&r));
    CHECK(hos_console_result(t[0], &got) == CS_TIMEOUT);
    hos_console_done(r.ticket, CS_OK, "x");
    puts("PASS: the queue keeps its order, is bounded, withdraws what Link never took, and keeps answers 30 s");
}

static void logging(void) {
    char text[310];
    drain();
    clear_logs();
    /* the live file's help: every line of the answer is in the log, the first as the headline */
    CHECK(live("!help") == CS_OK);
    CHECK(log_count("console: live: !help -> ok: commands (help NAME describes one") == 1 && log_count("console: live: | ") >= 6);
    CHECK(log_count("console: live: |   pos X Y Z") == 1);
    /* the console logs everything; the cleaned line: control characters dropped, at most 200 bytes */
    clear_logs();
    CHECK(run(CON_DOOR_UI, 1, "help pos") == CS_OK && log_count("console: ui: help pos -> ok: pos") == 1);
    clear_logs();
    CHECK(run(CON_DOOR_UI, 1, "pos 1 2 \x01" "3\x7f") == CS_PENDING);
    drain();
    CHECK(log_count("console: ui: pos 1 2 3 -> timeout") == 1);
    clear_logs();
    memset(text, 'a', 250), text[250] = 0;
    CHECK(run(CON_DOOR_UI, 1, text) == CS_UNKNOWN);
    CHECK(nlogs > 0 && strlen(logs[nlogs - 1]) < 13 + 200 + 100 && strspn(logs[nlogs - 1] + 13, "a") == 200 && !strncmp(logs[nlogs - 1], "console: ui: ", 13));   /* (a line is logged cut at 200 bytes) */
    memset(text, 'a', 300), text[300] = 0;                                      /* longer than a line may be: refused, and logged cut */
    CHECK(run(CON_DOOR_UI, 1, text) == CS_USAGE && strstr(reply.text, "longer than 255 bytes"));
    puts("PASS: one log line per line a door sent (every line of an answer for the doors with no other)");
}

static int note_clock = -1;   /* (the sample's clock: seconds of the day, -1 not read) */
static int note_event, note_loading;
static void note(const char *map, int age, int have_pos, float x, float y, float z) {
    OotConSample smp;
    memset(&smp, 0, sizeof smp);
    snprintf(smp.map, sizeof smp.map, "%s", map);
    smp.age = age, smp.have_pos = have_pos, smp.pos[0] = x, smp.pos[1] = y, smp.pos[2] = z, smp.clock_s = note_clock;
    smp.event = note_event, smp.loading = note_loading;
    hos_oot_console_note(&smp, hos_now_ns());
}

static void item_counts(void) {   /* the registry's own copy of what Link has: the Vulkan getter cannot give it back (rx_option answers 0), so this is where give and take look */
    const int bomb = item_index("Item_Bomb"), bag = item_index("Item_BombBag_Small");
    ConRequest r;
    CHECK(bomb >= 0 && bag >= 0 && rx_option(OOT_CHEAT_ITEM_BASE + bomb, -1) == 0);                    /* (the stand-in is the getter that hid the defect) */
    for (int i = 0; i < ITEMS; i++) CHECK(hos_oot_console_item(i) == -1);                               /* (nothing published yet: the title, no save) */
    hos_oot_console_item_note(bomb, 0);
    CHECK(hos_oot_console_item(bomb) == 0 && hos_oot_console_item(bomb + 1) == -1);                     /* (0 is a count, not "not read") */
    hos_oot_console_item_note(bomb, 17);
    CHECK(hos_oot_console_item(bomb) == 17);
    hos_oot_console_item_note(bomb, -1);                                                                /* (the pouch is not readable: no save loaded) */
    CHECK(hos_oot_console_item(bomb) == -1);
    hos_oot_console_item_note(-1, 5), hos_oot_console_item_note(ITEMS, 5), hos_oot_console_item_note(ITEMS + 1000, 5), hos_oot_console_item_note(-1000, 5);
    CHECK(hos_oot_console_item(-1) == -1 && hos_oot_console_item(ITEMS) == -1 && hos_oot_console_item(ITEMS + 1000) == -1 && hos_oot_console_item(-1000) == -1);
    for (int i = 0; i < ITEMS; i++) CHECK(hos_oot_console_item(i) == -1);                               /* (an item the page has no row for is ignored, not stored elsewhere) */
    /* the run that found it: a bomb bag unlocked, then given again. Link has it by the next refresh, and "give" says so instead of taking it away */
    drain();
    hos_oot_console_item_note(bag, 0);
    CHECK(live("give Item_BombBag_Small") == CS_PENDING && take(&r) && r.n[0] == bag && r.n[1] == 200 && !strcmp(reply.text, "unlock Item_BombBag_Small"));
    hos_console_done(r.ticket, CS_OK, "x");
    hos_oot_console_item_note(bag, 1);                                                                  /* (the game's next refresh) */
    CHECK(live("give Item_BombBag_Small") == CS_OK && ticket == 0 && !strcmp(reply.text, "Item_BombBag_Small: Link has it already: nothing to do") && !take(&r));
    CHECK(live("take Item_BombBag_Small") == CS_PENDING && take(&r) && r.n[1] == 200 && !strcmp(reply.text, "relock Item_BombBag_Small"));
    hos_console_done(r.ticket, CS_OK, "x");
    hos_oot_console_item_note(bag, 0);
    CHECK(live("take Item_BombBag_Small") == CS_OK && ticket == 0 && !strcmp(reply.text, "Item_BombBag_Small: Link does not have it: nothing to do") && !take(&r));
    hos_oot_console_item_note(bag, -1);                                                                 /* (back to the title) */
    CHECK(live("give Item_BombBag_Small") == CS_UNAVAILABLE && ticket == 0 && live("take Item_BombBag_Small") == CS_UNAVAILABLE && !take(&r));
    for (int i = 0; i < ITEMS; i++) hos_oot_console_item_note(i, -1);
    puts("PASS: give and take read what Link has from the registry's own copy of the counts (the Vulkan getter answers 0)");
}

static void give_take(void) {   /* give, take and items: the Inventory page's items by name or label */
    ConRequest r;
    OotConAction a;
    ConReply got;
    const int bomb = item_index("Item_Bomb"), longshot = item_index("Item_Longshot"), stick = item_index("Item_DekuStick"), song = item_index("Item_Melody_ZeldaLullaby");
    char line[80];
    CHECK(bomb >= 0 && longshot >= 0 && stick >= 0 && song >= 0);
    drain();
    clear_logs();
    set_all_have(-1);                                                                                   /* no save loaded: nothing is read */
    CHECK(live("give Item_Bomb") == CS_UNAVAILABLE && strstr(reply.text, "no save is loaded") && ticket == 0 && live("take Item_Bomb") == CS_UNAVAILABLE);
    set_all_have(3);
    CHECK(live("give Item_Bomb 5") == CS_PENDING && ticket > 0 && !strcmp(reply.text, "give Item_Bomb +5") && take(&r));
    CHECK(r.op == CON_OP_INVENTORY && r.n[0] == bomb && r.n[1] == 69);                                  /* (an op of 0 to 127 changes the count by op - 64) */
    CHECK(hos_oot_console_action(&r, &a) && a.action == OOT_CHEAT_ITEM_ACTION + bomb * 256 + 69);      /* (the number the old reader took for it) */
    hos_console_done(r.ticket, CS_OK, "inventory Item_Bomb +5 (had 3, now 8, event status 2)");
    CHECK(log_count("console: live: give Item_Bomb 5 -> ok: inventory Item_Bomb +5 (had 3, now 8, event status 2)") == 1);
    static const struct { const char *line; int op; } counted[] = {
        {"give Bombs", 65}, {"give bombs 63", 127}, {"give item-bomb 2", 66}, {"give \"Deku Sticks\" 2", 66}, {"take Item_Bomb 3", 61}, {"take Bombs 64", 0}, {"take bombs", 63}, {"TAKE BOMBS 1", 63}};
    for (size_t i = 0; i < sizeof counted / sizeof counted[0]; i++) {
        CHECK(live(counted[i].line) == CS_PENDING && take(&r) && r.op == CON_OP_INVENTORY && r.n[1] == counted[i].op);
        CHECK(r.n[0] == (strstr(counted[i].line, "Stick") ? stick : bomb));
        hos_console_done(r.ticket, CS_OK, "x");
    }
    static const char *const bad[] = {"give", "give bombs 64", "give bombs 0", "give bombs -1", "give bombs 1.5", "give bombs x", "give a b c", "take bombs 65", "take",
                                      "give Nonesuch", "give \"\"", "take Item_"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(live(bad[i]) == CS_USAGE && ticket == 0 && !take(&r));
    CHECK(live("give Nonesuch") == CS_USAGE && strstr(reply.text, "no inventory item is called Nonesuch (items lists them)"));
    /* the items Link has or has not (equipment, songs): unlocked or relocked whole; what he has says whether anything is done */
    publish_have(longshot, 0);
    CHECK(live("give Item_Longshot") == CS_PENDING && take(&r) && r.n[0] == longshot && r.n[1] == 200 && !strcmp(reply.text, "unlock Item_Longshot"));
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("take Item_Longshot") == CS_OK && ticket == 0 && strstr(reply.text, "Link does not have it") && !take(&r));
    publish_have(longshot, 1);
    CHECK(live("give Item_Longshot") == CS_OK && ticket == 0 && strstr(reply.text, "Link has it already") && !take(&r));
    CHECK(live("take Item_Longshot") == CS_PENDING && take(&r) && r.n[1] == 200 && !strcmp(reply.text, "relock Item_Longshot"));
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("give Item_Longshot 2") == CS_USAGE && strstr(reply.text, "Item_Longshot has no quantity: give it without a number"));
    publish_have(song, 0);
    CHECK(live("give Item_Melody_ZeldaLullaby") == CS_PENDING && take(&r) && r.n[0] == song && r.n[1] == 200);
    hos_console_done(r.ticket, CS_OK, "x");
    /* the game's update refuses what the Inventory page has no row for, and the answer is the request's */
    memset(&r, 0, sizeof r);
    r.op = CON_OP_INVENTORY, r.n[0] = bomb, r.n[1] = 127;
    CHECK(hos_oot_console_action(&r, &a) && a.action == OOT_CHEAT_ITEM_ACTION + bomb * 256 + 127);
    /* a world command: a room refuses it, the override lets the live file in, the console never */
    room_bits = CON_ROOM_IN;
    put_env("HOS_CONSOLE_ROOM", NULL);
    CHECK(live("give Item_Bomb") == CS_REFUSED && strstr(reply.text, "progress sync would hand the change") && live("take Item_Bomb") == CS_REFUSED && !take(&r));
    CHECK(live("items") == CS_OK);                                                                      /* (the list is a read) */
    put_env("HOS_CONSOLE_ROOM", "allow");
    CHECK(live("give Item_Bomb") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(run(CON_DOOR_UI, 1, "give Item_Bomb") == CS_REFUSED);
    put_env("HOS_CONSOLE_ROOM", NULL);
    room_bits = 0;
    /* items */
    CHECK(live("items") == CS_OK && ticket == 0 && strstr(reply.text, "\n  Item_Bomb                  Bombs  (quantity)") && strstr(reply.text, "\n  Item_Longshot") && !strstr(reply.text, "Item_Longshot  (quantity)"));
    CHECK(live("items bomb") == CS_OK && strstr(reply.text, "Item_Bomb ") && strstr(reply.text, "Item_Bombchu") && !strstr(reply.text, "Item_Longshot") && !strstr(reply.text, "more:"));
    CHECK(live("items BOMBCHU") == CS_OK && strstr(reply.text, "Item_Bombchu") && !strstr(reply.text, "Item_Bomb  "));
    CHECK(live("items \"deku sticks\"") == CS_OK && strstr(reply.text, "Item_DekuStick") && strstr(reply.text, "Deku Sticks"));
    CHECK(live("items zzz") == CS_OK && !strcmp(reply.text, "no item matches zzz"));
    CHECK(live("items a b") == CS_USAGE);
    snprintf(line, sizeof line, "%s", "items");
    CHECK(hos_console_result(0, &got) == CS_CANCELLED);
    puts("PASS: give, take and items: names and labels, counts and unlocks, the numbers the old reader took, what a room refuses");
}

static void status_case(void) {   /* status: what the game side saw of Link, and the room */
    drain();
    clear_logs();
    note_clock = 13 * 3600 + 20 * 60;
    note("KokiriForest_Child", 1, 1, 1, 2, 3);
    CHECK(live("status") == CS_OK && ticket == 0);
    CHECK(!strcmp(reply.text, "map KokiriForest_Child (child)\nstate: in play\npos 1.00 2.00 3.00\nclock 13:20\nroom: no room"));
    CHECK(!strcmp(reply.json, "{\"link\":true,\"map\":\"KokiriForest_Child\",\"age\":\"child\",\"event\":false,\"loading\":false,\"pos\":[1.000,2.000,3.000],\"clock\":\"13:20\",\"room\":\"none\"}"));
    CHECK(log_count("console: live: status -> ok: map KokiriForest_Child (child)") == 1 && log_count("console: live: | state: in play") == 1);
    note_event = 1;
    note("Market_Adult", 0, 1, -1.5f, 0, 0);
    CHECK(live("status") == CS_OK && strstr(reply.text, "map Market_Adult (adult)\nstate: an event is playing\npos -1.50 0.00 0.00") && strstr(reply.json, "\"event\":true,\"loading\":false"));
    note_event = 0, note_loading = 1;
    note("", -1, 0, 0, 0, 0);
    note_clock = -1;
    note("", -1, 0, 0, 0, 0);                                                                           /* nothing read but a loading map */
    CHECK(live("status") == CS_OK && !strcmp(reply.text, "map ? (unknown)\nstate: a map is loading\nroom: no room") && strstr(reply.json, "\"pos\":null,\"clock\":null"));
    note_loading = 0;
    note_clock = 0;
    note("KokiriForest_Child", 1, 1, 0, 0, 0);
    room_bits = CON_ROOM_IN;
    CHECK(live("status") == CS_OK && strstr(reply.text, "clock 00:00\nroom: in a co-op room") && strstr(reply.json, "\"room\":\"in\""));
    room_bits = CON_ROOM_IN | CON_ROOM_JOURNEY;
    CHECK(live("status") == CS_OK && strstr(reply.text, "room: in a co-op room, a Go to friend journey is running"));
    room_bits = 0;
    tick_ms(4000);
    CHECK(live("status") == CS_OK && strstr(reply.text, "room: no room\n(read 4 s ago: Link is not being updated now)"));
    CHECK(live("status now") == CS_USAGE && strstr(reply.text, "too many arguments") && run(CON_DOOR_UI, 0, "status") == CS_REFUSED && run(CON_DOOR_UI, 1, "status") == CS_OK);
    note_clock = -1;
    puts("PASS: status says the map, age, state, position, clock and room, and what it could not read");
}

static void time_of_day(void) {   /* time reads the clock and sets it to any hour and minute */
    ConRequest r;
    OotConAction a;
    static const struct { const char *word; int seconds; } good[] = {
        {"19:30", 70200}, {"19", 68400}, {"0", 0}, {"00:00", 0}, {"23:59", 86340}, {"noon", 43200}, {"MIDNIGHT", 0}, {"07:05", 25500}, {"7:05", 25500},
        {"7", 25200}, {"07", 25200}, {"12:00", 43200}, {"Noon", 43200}};
    static const char *const bad[] = {"24", "12:60", "7:5", "123", "12:", ":30", "12:30:00", "-1", "noon2", "x", "1.5", "12:3x", "+7", "24:00", "99"};
    char line[80];
    size_t i;
    drain();
    clear_logs();
    note_clock = -1;
    note("KokiriForest_Child", 1, 1, 0, 0, 0);
    CHECK(live("time") == CS_UNAVAILABLE && strstr(reply.text, "clock is not readable"));                      /* a clock that could not be read */
    note_clock = 13 * 3600 + 20 * 60;
    note("KokiriForest_Child", 1, 1, 0, 0, 0);
    CHECK(live("time") == CS_OK && ticket == 0 && !strcmp(reply.text, "13:20") && !strcmp(reply.json, "{\"clock\":\"13:20\",\"seconds\":48000}"));
    CHECK(log_count("console: live: time -> ok: 13:20") == 1);
    note_clock = 86399;
    note("KokiriForest_Child", 1, 1, 0, 0, 0);
    CHECK(live("time") == CS_OK && !strcmp(reply.text, "23:59"));
    note_clock = 0;
    note("KokiriForest_Child", 1, 1, 0, 0, 0);
    CHECK(live("time") == CS_OK && !strcmp(reply.text, "00:00"));
    tick_ms(5000);
    CHECK(live("time") == CS_OK && !strcmp(reply.text, "00:00\n(read 5 s ago: Link is not being updated now)"));   /* a sample that is not fresh says so */
    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        snprintf(line, sizeof line, "time %s", good[i].word);
        CHECK(live(line) == CS_PENDING && ticket > 0 && take(&r) && r.op == CON_OP_TIME && r.n[0] == good[i].seconds);
        CHECK(hos_oot_console_action(&r, &a) && a.action == 100 + good[i].seconds / 3600 && a.time_s == good[i].seconds);   /* (what the update runs) */
        hos_console_done(r.ticket, CS_OK, "x");
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        snprintf(line, sizeof line, "time %s", bad[i]);
        CHECK(live(line) == CS_USAGE && ticket == 0 && strstr(reply.text, "not a time of day") && strstr(reply.text, "usage: time H[:MM]|noon|midnight") && !take(&r));
    }
    CHECK(live("time 1 2") == CS_USAGE && live("time \"\"") == CS_USAGE);
    /* a world command: a room refuses it at every door but the live file's and the bridge's with the override, the console never */
    room_bits = CON_ROOM_IN;
    put_env("HOS_CONSOLE_ROOM", NULL);
    CHECK(live("time 12") == CS_REFUSED && strstr(reply.text, "clock of the whole room") && live("time") == CS_OK && !take(&r));
    CHECK(run(CON_DOOR_UI, 1, "time 12") == CS_REFUSED);
    put_env("HOS_CONSOLE_ROOM", "allow");
    CHECK(live("time 12") == CS_PENDING && take(&r) && r.op == CON_OP_TIME && r.n[0] == 43200);
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(run(CON_DOOR_UI, 1, "time 12") == CS_REFUSED);
    put_env("HOS_CONSOLE_ROOM", NULL);
    room_bits = 0;
    note_clock = -1;
    puts("PASS: time reads the clock, sets any hour and minute (noon, midnight), refuses what is no time of day, and is a world command");
}

static void reads(void) {   /* pos, age and the teleport list answer at once, from the sample and the table */
    ConRequest r;
    char text[4200];
    drain();
    clear_logs();
    CHECK(live("pos") == CS_UNAVAILABLE && strstr(reply.text, "no save is loaded") && ticket == 0);          /* nothing sampled yet */
    CHECK(live("age") == CS_UNAVAILABLE);
    CHECK(live("status") == CS_OK && strstr(reply.text, "game: Link has not been updated yet") && strstr(reply.text, "room: no room") && !strcmp(reply.json, "{\"link\":false,\"room\":\"none\"}"));
    note("KokiriForest_Child", 1, 1, -52.5f, 149.9f, 180.2f);
    CHECK(live("pos") == CS_OK && ticket == 0 && !strcmp(reply.text, "pos -52.50 149.90 180.20   # KokiriForest_Child child"));
    CHECK(!strcmp(reply.json, "{\"pos\":[-52.500,149.900,180.200],\"map\":\"KokiriForest_Child\",\"age\":\"child\"}"));
    CHECK(log_count("console: live: pos -> ok: pos -52.50 149.90 180.20   # KokiriForest_Child child") == 1);   /* (the live file's answer is the log) */
    snprintf(text, sizeof text, "%s", reply.text);
    CHECK(live(text) == CS_PENDING && take(&r) && r.op == CON_OP_POS && r.pos[0] == -52.5f && r.pos[1] == 149.9f && r.pos[2] == 180.2f);   /* it is a command: paste it back */
    hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("age") == CS_OK && !strcmp(reply.text, "child") && !strcmp(reply.json, "{\"age\":\"child\"}"));
    note("Market_Adult", 0, 1, 0, 0, 0);
    CHECK(live("age") == CS_OK && !strcmp(reply.text, "adult") && live("pos") == CS_OK && strstr(reply.text, "pos 0.00 0.00 0.00   # Market_Adult adult"));
    note("", -1, 0, 0, 0, 0);
    CHECK(live("age") == CS_UNAVAILABLE && live("pos") == CS_UNAVAILABLE && strstr(reply.text, "position could not be read"));
    note("Market_Child", 1, 1, 1, 2, 3);
    tick_ms(3500);                                                                                        /* a sample that is not fresh says so */
    CHECK(live("pos") == CS_OK && strstr(reply.text, "(read 3 s ago: Link is not being updated now)"));
    CHECK(live("age") == CS_OK && strstr(reply.text, "child\n(read 3 s ago"));
    /* the forms of one name: no argument reads, an argument acts */
    CHECK(live("pos 1 2 3") == CS_PENDING && take(&r) && r.op == CON_OP_POS); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("age toggle") == CS_PENDING && take(&r) && r.op == CON_OP_AGE); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("pos 1 2") == CS_USAGE && strstr(reply.text, "usage: pos\n") && strstr(reply.text, "usage: pos X Y Z"));   /* (both forms are named) */
    /* the teleport list */
    CHECK(live("teleport") == CS_OK && ticket == 0);
    CHECK(!strncmp(reply.text, "destinations (teleport INDEX or a map's name", 43));
    CHECK(strstr(reply.text, "\n   0  KokiriForest_Child / KokiriForest_Adult") && strstr(reply.text, "\n   2  - / Fortress_Adult") &&
          strstr(reply.text, "\n   4  DeathMountain_Child / DeathMountain_Adult") && !strstr(reply.text, "\n   5  "));
    CHECK(live("tp") == CS_OK && live("teleport 3") == CS_PENDING && take(&r) && r.op == CON_OP_TELEPORT); hos_console_done(r.ticket, CS_OK, "x");
    /* reads are allowed in a room, at every door, and the console needs Debug tools for them too */
    room_bits = CON_ROOM_IN | CON_ROOM_JOURNEY;
    CHECK(live("pos") == CS_OK && live("age") == CS_OK && live("teleport") == CS_OK);
    CHECK(run(CON_DOOR_UI, 0, "pos") == CS_REFUSED && run(CON_DOOR_UI, 1, "pos") == CS_OK);
    room_bits = 0;
    puts("PASS: pos, age and teleport read: the sample, the table, and the forms of one name");
}

/* ---- for the console in the game: the other doors' lines, and the names completion offers ---- */

static int next_feed(unsigned *seq, char *out) { return hos_console_feed(seq, out, 320); }

static void feed_and_names(void) {
    char line[320], tiny[6];
    unsigned a = 0, b = 0;
    int n;
    drain();
    tick_ms(5000);   /* (a new second for the budget) */
    CHECK(!next_feed(&a, line) && a > 0);                                      /* (the first ask: from now on, nothing replayed) */
    /* the live file's line, whole headline, as the log says it without "console: " */
    CHECK(live("!help") == CS_OK);
    CHECK(next_feed(&a, line) && !strncmp(line, "live: !help -> ok: commands (help NAME describes one", 52));
    CHECK(!next_feed(&a, line));                                               /* (nothing else: the answer's other lines are in the log only) */
    /* the console's own line is not kept, nor is a bridge's read, a bridge's mistake is */
    CHECK(run(CON_DOOR_UI, 1, "help pos") == CS_OK && !next_feed(&a, line));
    CHECK(run_bridge(3, "help") == CS_OK && !next_feed(&a, line));
    CHECK(run_bridge(3, "pos 1") == CS_USAGE);
    CHECK(next_feed(&a, line) && !strncmp(line, "bridge#3: pos 1 -> usage: ", 26));
    /* a second reader has its own place, and starts from now */
    CHECK(!next_feed(&b, line));
    CHECK(live("!help") == CS_OK && next_feed(&b, line) && next_feed(&a, line) && !next_feed(&b, line) && !next_feed(&a, line));
    /* a reader that fell behind, or came with a number from the future, is put right */
    {
        unsigned stale = 0xfffffff0u;
        CHECK(!next_feed(&stale, line) && stale < 0xfffffff0u);
        CHECK(live("!help") == CS_OK && next_feed(&stale, line));
    }
    /* at most 8 lines a second are kept (the rest are logged only), a new second has 8 more */
    clear_logs();
    tick_ms(1000);
    {
        unsigned c = 0;
        next_feed(&c, line);
        for (n = 0; n < 20; n++) live("!help");
        CHECK(log_count("console: live: !help -> ok: commands") == 20);        /* (every line is logged) */
        for (n = 0; next_feed(&c, line); n++) {}
        CHECK(n == 8);
        tick_ms(1000);
        for (n = 0; n < 20; n++) live("!help");
        for (n = 0; next_feed(&c, line); n++) {}
        CHECK(n == 8);
    }
    /* only the last 32 are held: a reader 40 lines behind is moved up to the oldest held */
    {
        unsigned slow = 0, last = 0;
        char kept[320] = "";
        next_feed(&slow, line);
        for (n = 0; n < 5; n++) {
            tick_ms(1000);
            for (int k = 0; k < 8; k++) {
                char text[40];
                snprintf(text, sizeof text, "!rdoc %d", n * 8 + k);
                live(text);
            }
        }
        for (n = 0; next_feed(&slow, line); n++) last = (unsigned)atoi(strstr(line, "!rdoc ") + 6) + 1, snprintf(kept, sizeof kept, "%s", line);
        CHECK(n == 32 && last == 40);
        CHECK(strstr(kept, "live: !rdoc 39 -> ok"));
    }
    /* the cut: a reader's buffer is never overrun, and the text is terminated */
    {
        unsigned c = 0;
        next_feed(&c, line);
        tick_ms(1000);
        live("!help");
        CHECK(hos_console_feed(&c, tiny, sizeof tiny) == 1 && strlen(tiny) == 5 && !strcmp(tiny, "live:"));
        CHECK(hos_console_feed(&c, tiny, 0) == 0);
    }
    /* the names of the maps: each destination's child map, then its adult map, once when they are the same, none for another kind */
    {
        static const char *const want[] = {"KokiriForest_Child", "KokiriForest_Adult", "HyruleField_Child", "HyruleField_Adult", "Fortress_Adult",
                                           "Market_Child", "Market_Adult", "DeathMountain_Child", "DeathMountain_Adult"};
        for (n = 0; n < 9; n++) CHECK(hos_console_name(CA_MAP, n, line, sizeof line) == 1 && !strcmp(line, want[n]));
        CHECK(hos_console_name(CA_MAP, 9, line, sizeof line) == 0);
        CHECK(hos_console_name(CA_MAP, -1, line, sizeof line) == 0);
        CHECK(hos_console_name(CA_ITEM, 0, line, sizeof line) == 0 && hos_console_name(CA_FLAG, 0, line, sizeof line) == 0 && hos_console_name(CA_SLOT, 0, line, sizeof line) == 0);
        CHECK(hos_console_name(CA_MAP, 1, tiny, sizeof tiny) == 1 && !strcmp(tiny, "Kokir") && hos_console_name(CA_MAP, 0, tiny, 0) == 0);
    }
    puts("PASS: the other doors' lines for the console (from now on, 8 a second, 32 held, a reader's own place) and the maps' names");
}

/* ---- the gate through the host ---- */

static const char *sample(const ConCommand *r, char *out, size_t cap) {
    /* a line that satisfies a row: its arguments from their kinds (a word that is no kind's: the row's own example) */
    static const struct { const char *id, *line; } examples[] = {{"time.set", "time 12"}, {"give", "give Item_Bomb"}, {"take", "take Item_Bomb"}};
    size_t n = (size_t)snprintf(out, cap, "%s", r->name);
    int i;
    for (i = 0; i < (int)(sizeof examples / sizeof examples[0]); i++)
        if (!strcmp(r->id, examples[i].id)) return snprintf(out, cap, "%s", examples[i].line), out;
    for (i = 0; i < r->nargs; i++) {
        const ConArg *a = &r->args[i];
        if (a->optional) continue;
        if (a->kind == CA_CHOICE) n += (size_t)snprintf(out + n, cap - n, " %.*s", (int)strcspn(a->choices, "|"), a->choices);
        else if (a->kind == CA_NUM || a->kind == CA_INT) n += (size_t)snprintf(out + n, cap - n, " %d", a->lo <= 1 && 1 <= a->hi ? 1 : 0);
        else if (a->kind == CA_MAP) n += (size_t)snprintf(out + n, cap - n, " 0");
        else n += (size_t)snprintf(out + n, cap - n, " x");
    }
    return out;
}

static void gate(void) {   /* every row (and the numbers a "!cheat" stands for) x door x Debug tools x room x override: "host-gate ..." */
    int n, door, debug, room, over, k;
    const ConCommand *rows = con_commands(&n);
    static const char *const cheats[] = {"cheat 2", "cheat 3", "cheat 100", "cheat 123", "cheat 200", "cheat 220", "cheat 999", "cheat 1000", "cheat 1004", "cheat 3000", "cheat 3064"};
    char line[120];
    const int lines = n + (int)(sizeof cheats / sizeof cheats[0]);
    note_clock = 43200;
    set_all_have(3);
    shots_taken = 1;   /* (this matrix is about the gate: the renderer takes the pictures, so a line the gate lets through answers ok) */
    note("KokiriForest_Child", 1, 1, 1, 2, 3);   /* (the reads answer from a sample: one is there, with a clock) */
    for (k = 0; k < lines; k++) {
        const ConCommand *r = k < n ? &rows[k] : NULL;
        const char *text = k < n ? NULL : cheats[k - n];
        if (r && !strcmp(r->id, "cheat")) continue;   /* (the numbers below) */
        if (r) sample(r, line, sizeof line);
        else snprintf(line, sizeof line, "%s", text);
        for (door = 0; door < 3; door++)
            for (debug = 0; debug < 2; debug++)
                for (room = 0; room < 4; room++)
                    for (over = 0; over < 2; over++) {
                        ConStatus st;
                        ConRequest rq;
                        room_bits = (unsigned)room;
                        if (over) put_env("HOS_CONSOLE_ROOM", "allow");
                        else put_env("HOS_CONSOLE_ROOM", NULL);
                        clear_logs();
                        st = hos_console_run((ConDoor)door, 1, debug, line, &reply, &ticket);
                        printf("host-gate %s | %s | %d %d %d %d | %s | %s\n", r ? r->id : "cheat", line, door, debug, room, over, con_status_name(st), st == CS_REFUSED ? reply.text : "-");
                        while (take(&rq)) hos_console_done(rq.ticket, CS_OK, "x");
                    }
    }
    room_bits = 0;
    put_env("HOS_CONSOLE_ROOM", NULL);
}

static void room_override(void) {
    ConRequest r;
    drain();
    room_bits = CON_ROOM_IN;
    put_env("HOS_CONSOLE_ROOM", NULL);
    CHECK(live("!cheat 122") == CS_REFUSED && strstr(reply.text, "clock of the whole room"));
    CHECK(live("!cheat 200") == CS_REFUSED && strstr(reply.text, "progress sync would hand the change"));
    CHECK(live("!cheat 3000") == CS_REFUSED);
    CHECK(live("!cheat 2") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");               /* local: the room carries nothing */
    CHECK(live("age toggle") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(live("pos 1 2 3") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");               /* (position: not in a journey) */
    CHECK(live("help") == CS_OK);
    put_env("HOS_CONSOLE_ROOM", "1");                                                                       /* only the word "allow" */
    CHECK(live("!cheat 122") == CS_REFUSED);
    put_env("HOS_CONSOLE_ROOM", "");
    CHECK(live("!cheat 122") == CS_REFUSED);
    put_env("HOS_CONSOLE_ROOM", "allow");
    CHECK(live("!cheat 122") == CS_PENDING && take(&r) && r.op == CON_OP_TIME); hos_console_done(r.ticket, CS_OK, "x");
    put_env("HOS_CONSOLE_ROOM", "ALLOW");
    CHECK(live("!cheat 122") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(run_bridge(1, "cheat 200") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");   /* the bridge too */
    CHECK(run(CON_DOOR_UI, 1, "cheat 122") == CS_REFUSED);                                                    /* never at the console */
    room_bits = CON_ROOM_IN | CON_ROOM_JOURNEY;                                                               /* a journey: position is refused, override or not */
    CHECK(live("pos 1 2 3") == CS_REFUSED && strstr(reply.text, "Go to friend journey"));
    CHECK(live("return") == CS_REFUSED && live("teleport 1") == CS_REFUSED && live("!cheat 1001") == CS_REFUSED && live("!cheat 3") == CS_REFUSED);
    CHECK(live("mark") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");                   /* (a mark moves nothing) */
    CHECK(live("age child") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    put_env("HOS_CONSOLE_ROOM", NULL);
    room_bits = 0;
    CHECK(run(CON_DOOR_UI, 0, "pos 1 2 3") == CS_REFUSED && strstr(reply.text, "needs Debug tools"));          /* the console needs Debug tools, the live file does not */
    CHECK(live("pos 1 2 3") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    CHECK(run(CON_DOOR_UI, 1, "pos 1 2 3") == CS_PENDING && take(&r)); hos_console_done(r.ticket, CS_OK, "x");
    puts("PASS: the room gate and its override");
}

/* ---- the game side: a request as the update runs it ---- */

static const char *old_effect(long n, char *out, size_t cap) {   /* the Debug tab's action table, as host/hos_main.c tests it, in words */
    out[0] = 0;
    if (n >= OOT_CHEAT_ITEM_ACTION && n < OOT_CHEAT_ITEM_ACTION + 256 * ITEMS) snprintf(out, cap, "inventory %ld %ld", (n - OOT_CHEAT_ITEM_ACTION) / 256, (n - OOT_CHEAT_ITEM_ACTION) % 256);
    else if (n == 999) snprintf(out, cap, "age toggle");
    else if (n >= 1000) snprintf(out, cap, "teleport %ld", n - 1000);
    else if (n >= 200) {
        const long item = (n - 200) / 32, delta = (n - 200) % 32 - 10;
        if (item < 5 && delta && delta >= -10 && delta <= 10) snprintf(out, cap, "pouch %ld %ld", item, delta);
    } else if (n >= 100 && n < 124) snprintf(out, cap, "time %ld", n - 100);
    else if (n == 2) snprintf(out, cap, "mark");
    else if (n == 3) snprintf(out, cap, "return");
    return out;
}

static void actions(void) {   /* every number from -50 to past the Inventory page's last: the request it decodes to is run by the same action number the old reader stored */
    long n;
    int differ = 0;
    drain();
    for (n = -50; n <= OOT_CHEAT_ITEM_ACTION + 256 * ITEMS + 300; n++) {
        const ConCheat d = con_cheat_decode(n);
        char want[80], got[80];
        old_effect(n, want, sizeof want);
        got[0] = 0;
        if (d.ok) {
            ConRequest r;
            OotConAction a;
            memset(&r, 0, sizeof r);
            r.op = d.op, r.n[0] = d.n0, r.n[1] = d.n1, r.ticket = 0;
            if (hos_oot_console_action(&r, &a)) {
                CHECK(a.action == (int)n);                                   /* (the number the update's dispatch takes: the very one) */
                old_effect(a.action, got, sizeof got);
            }
        }
        if (strcmp(want, got)) {   /* only the numbers past the Inventory page's last row: the old reader taught the teleport "no such destination" */
            CHECK(n >= OOT_CHEAT_ITEM_ACTION && !strncmp(want, "teleport", 8) && !got[0]);
            differ++;
        }
        if (!d.ok) CHECK(!want[0]);   /* (a number the decode refuses is a number no row takes) */
    }
    CHECK(differ > 0);
    /* classes: what a room refuses */
    CHECK(con_cheat_decode(122).cls == CON_WORLD && con_cheat_decode(122).why && strstr(con_cheat_decode(122).why, "clock"));
    CHECK(con_cheat_decode(200).cls == CON_WORLD && con_cheat_decode(3000).cls == CON_WORLD && con_cheat_decode(3000).why == con_cheat_decode(200).why);
    CHECK(con_cheat_decode(2).cls == CON_LOCAL && !con_cheat_decode(2).journey && con_cheat_decode(3).journey && con_cheat_decode(1000).journey &&
          !con_cheat_decode(999).journey && con_cheat_decode(999).cls == CON_LOCAL);
    {   /* the update's fields: a position, the age wanted, a request the game cannot run is answered failed there */
        OotConAction a;
        ConRequest r;
        ConReply got;
        memset(&r, 0, sizeof r);
        r.op = CON_OP_POS, r.pos[0] = 1, r.pos[1] = 2, r.pos[2] = 3;
        CHECK(hos_oot_console_action(&r, &a) && a.action == 3 && a.has_pos && a.pos[2] == 3.0f && a.adult == -1);
        r.op = CON_OP_AGE, r.n[0] = 1;
        CHECK(hos_oot_console_action(&r, &a) && a.action == 999 && a.adult == 1 && !a.has_pos);
        r.n[0] = 0;
        CHECK(hos_oot_console_action(&r, &a) && a.adult == 0);
        r.n[0] = 2;
        CHECK(hos_oot_console_action(&r, &a) && a.adult == -1);
        CHECK(live("mark") == CS_PENDING);
        {
            ConRequest taken;
            CHECK(take(&taken) && taken.op == CON_OP_MARK);
            r = taken;
            r.op = CON_OP_TELEPORT, r.n[0] = 2000;
            CHECK(!hos_oot_console_action(&r, &a));      /* (answered failed through the ticket, nothing left to do) */
            CHECK(hos_console_result(taken.ticket, &got) == CS_FAILED && strstr(got.text, "no such destination"));
        }
        r.op = CON_OP_INVENTORY, r.n[0] = 9999, r.n[1] = 0;
        CHECK(!hos_oot_console_action(&r, &a));
        r.op = CON_OP_TIME, r.n[0] = 3600 + 60;                                  /* (any second of the day: the hour is the action's, the second travels) */
        CHECK(hos_oot_console_action(&r, &a) && a.action == 101 && a.time_s == 3660 && !a.has_pos);
        r.n[0] = 24 * 3600;
        CHECK(!hos_oot_console_action(&r, &a));
        r.n[0] = -1;
        CHECK(!hos_oot_console_action(&r, &a));
        r.op = CON_OP_POUCH, r.n[0] = 5, r.n[1] = 1;
        CHECK(!hos_oot_console_action(&r, &a));
        r.op = CON_OP_NONE;
        CHECK(!hos_oot_console_action(&r, &a));
    }
    puts("PASS: every Debug tab action number is its request and back, as the old reader stored it");
}

/* ---- threads ---- */
#define N 200000
static volatile int producers_done;
static void *sampler(void *arg) {   /* (Link's update: the sample as one value, (k, k, k)) */
    int k;
    (void)arg;
    for (k = 1; k <= N / 4; k++) {
        char name[16];
        snprintf(name, sizeof name, "M%d", k);
        note(name, k & 1, 1, (float)k, (float)k, (float)k);
    }
    return NULL;
}
static void *producer(void *arg) {
    int k;
    (void)arg;
    for (k = 1; k <= N; k++) {
        char line[64];
        ConReply r;
        int t;
        snprintf(line, sizeof line, "pos %d %d %d", k, k, k);
        while (hos_console_run(CON_DOOR_LIVE, 0, 0, line, &r, &t) == CS_REFUSED) {}   /* (a full queue: wait for the consumer) */
    }
    __atomic_store_n(&producers_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void threads(void) {
    pthread_t th;
    unsigned long takes = 0, torn = 0, backwards = 0, fed = 0, fed_bad = 0;
    unsigned fseq = 0;
    char fl[320];
    float last = 0;
    ConRequest r;
    drain();
    clear_logs();
    pthread_t th2;
    unsigned long reads_n = 0, torn_reads = 0;
    pthread_create(&th2, NULL, sampler, NULL);
    pthread_create(&th, NULL, producer, NULL);
    for (;;) {
        const int done = __atomic_load_n(&producers_done, __ATOMIC_ACQUIRE);
        {   /* (the registry's reads, while Link's update writes the sample: never a torn one) */
            OotConSample smp;
            int64_t age;
            if (hos_oot_console_read(&smp, hos_now_ns(), &age)) {
                reads_n++;
                if (smp.pos[0] != smp.pos[1] || smp.pos[1] != smp.pos[2] || (smp.map[0] && atoi(smp.map + 1) != (int)smp.pos[0])) torn_reads++;
            }
        }
        if (take(&r)) {
            takes++;
            if (r.pos[0] != r.pos[1] || r.pos[1] != r.pos[2]) torn++;
            else if (r.pos[0] <= last) backwards++;
            else last = r.pos[0];
            hos_console_done(r.ticket, CS_OK, "x");
            if (takes % 2000 == 0) tick_ms(1000);                       /* (a new second: the feed keeps 8 more) */
            while (next_feed(&fseq, fl)) fed++, fed_bad += strncmp(fl, "live: pos ", 10) != 0 || !(strstr(fl, " -> ok: x") || strstr(fl, " -> timeout: "));   /* (a reader beside the writers: whole lines; under load a request can wait 10 test seconds and be withdrawn: its line is whole too) */
        } else if (done) {
            break;
        }
    }
    pthread_join(th, NULL);
    pthread_join(th2, NULL);
    printf("queue: %lu takes of %d requests, torn %lu, out of order %lu, last %g; sample: %lu reads, torn %lu; %lu lines fed, %lu torn\n", takes, N, torn, backwards, (double)last, reads_n, torn_reads, fed, fed_bad);
    CHECK(takes == N && torn == 0 && backwards == 0 && last == (float)N);   /* every request comes out, whole, in the order it went in */
    CHECK(reads_n > 0 && torn_reads == 0);
    CHECK(fed > 0 && fed_bad == 0);
    puts("PASS: a thread putting requests while another takes them loses none, tears none and keeps the order");
}

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "all";
    if (!strcmp(name, "gate")) { gate(); return 0; }
    if (!strcmp(name, "threads")) { threads(); return 0; }
    bound();
    commands();
    reads();         /* (before anything has sampled: the first thing it checks) */
    item_counts();   /* (before anything is published: the first thing it checks) */
    give_take();
    status_case();
    time_of_day();
    legacy_pos_log();
    tickets();
    queue();
    logging();
    feed_and_names();
    room_override();
    actions();
    return 0;
}
