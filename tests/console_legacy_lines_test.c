/* The live input file's "!" lines against the real reader (host/nn_hid.c live_input), with the effects spied.
   tests/test_console_legacy_lines.py cuts the reader out of the source and runs this file's cases through it.

   Each case is some bytes appended to the live file, then one poll of the reader (the clock moves a second between cases, so the
   log's "at N.0 s" is the case's number), then what Link's update would do with what the reader left for it:
     - before the command registry: "hos_oot_live_action" (the last "!cheat <n>" of the poll) and the newest "!pos" request;
     - with it (LIVE_NEW): the requests the registry queued, taken in order (hos_console_take) and answered (hos_console_done).
   Every effect and every log line is printed as one line, "EFFECT <text>" and "LOG <text>", and the case's start as "CASE <n>".
   An effect is written in words, not in the numbers the reader stored: legacy_effect() below is the Debug tab's action table
   (docs/development.md, "Debug tools") written out on its own, so the same table checks the old reader and the registry. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS   /* (before the first include, as the Windows-target check wants) */
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu/vk/vk_api.h"
#include "gpu/vk/oot_cheat_items.h"

#define OOT_ITEM_ONE(label, name, kind) + 1
#define OOT_NO_SECTION(name)
enum { ITEM_COUNT = 0 OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_ONE) };   /* (the Inventory page's rows) */

typedef int64_t LONG64;
volatile LONG64 hos_present_count;
static int64_t now_ns;
int64_t hos_now_ns(void) { return now_ns; }
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 value, LONG64 expected) {
    const LONG64 old = *p;
    if (old == expected) *p = value;
    return old;
}

static void effect(const char *format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    printf("EFFECT %s\n", text);
}
void hos_log(const char *format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    printf("LOG %s\n", text);
}

/* the effects the reader has outside the game's update: the renderer's and the host's own */
void rx_request_frame_dump(void) { effect("dump"); }
volatile int hos_nvn_sync_log_on;
int rx_set_screenshot_ms(int64_t ms) { effect("shots %lld", (long long)ms); return 1; }
void rx_request_rdoc_capture(int frames) { effect("rdoc %d", frames); }
void rx_flash_dark_arm(void) { effect("flasharm"); }
void hos_bind(int set, int button, int slot, int code) { effect("bind %d %d %d %d", set, button, slot, code); }
#define PROMPTS_UNSET (-12345)
volatile int hos_prompts_row = PROMPTS_UNSET;

#ifdef LIVE_NEW
#include "host/console.h"
/* the Insert menu's values (the Inventory page's counts live there): none is read here */
int rx_option(int id, int otherwise) { (void)id; return otherwise; }
/* the teleport table's five stand-in destinations ("teleport 3" is a command now: it is checked against the table) */
int hos_oot_destination(int index, const char **child, const char **adult) {
    static const char *const maps[] = {"Alpha_Child", "Beta_Child", "Gamma_Child", "Delta_Child", "Epsilon_Child"};
    if (index < 0 || index >= 5) return 0;
    *child = maps[index], *adult = NULL;
    return 1;
}
#else
volatile int hos_oot_live_action;
static int pos_waiting;
static float pos_waiting_v[3];
void hos_oot_pos_ask(const float v[3]) { pos_waiting = 1; memcpy(pos_waiting_v, v, sizeof pos_waiting_v); }   /* (the newest request waits as one value) */
#endif

/* the reader's own statics, as the part cut out of host/nn_hid.c has them */
static int64_t script_t0, script_frame0;
static int script_frame_clock;
static int parse_presses(const char *s, int64_t base_ms, int live) { (void)s, (void)base_ms, (void)live; printf("LOG presses\n"); return 0; }

#include "live_reader.inc"

#ifndef LIVE_NEW
/* The Debug tab's action numbers in words: what the game's update did with each (host/hos_main.c oot_update_player_cheats, in the
   order it tests them). Nothing is said for a number no row takes. */
static void legacy_effect(int n) {
    if (n >= OOT_CHEAT_ITEM_ACTION && n < OOT_CHEAT_ITEM_ACTION + 256 * ITEM_COUNT) {
        effect("inventory %d %d", (n - OOT_CHEAT_ITEM_ACTION) / 256, (n - OOT_CHEAT_ITEM_ACTION) % 256);
    } else if (n == 999) {
        effect("age toggle");
    } else if (n >= 1000) {
        effect("teleport %d", n - 1000);
    } else if (n >= 200) {
        const int item = (n - 200) / 32, delta = (n - 200) % 32 - 10;
        if (item < 5 && delta && delta >= -10 && delta <= 10) effect("pouch %d %d", item, delta);
    } else if (n >= 100 && n < 124) {
        effect("time %d", n - 100);
    } else if (n == 2) {
        effect("mark");
    } else if (n == 3) {
        effect("return");
    }
}
#else
/* what the registry queued for Link's update, in words (the requests' fields: host/console.h) */
static void take_all(void) {
    ConRequest r;
    while (hos_console_take(&r)) {
        switch (r.op) {
        case CON_OP_MARK: effect("mark"); break;
        case CON_OP_RETURN: effect("return"); break;
        case CON_OP_POS: effect("pos %g %g %g", (double)r.pos[0], (double)r.pos[1], (double)r.pos[2]); break;
        case CON_OP_TELEPORT: effect("teleport %d", r.n[0]); break;
        case CON_OP_AGE: effect(r.n[0] == 2 ? "age toggle" : r.n[0] ? "age adult" : "age child"); break;
        case CON_OP_TIME: effect("time %d", r.n[0] / 3600); break;
        case CON_OP_POUCH: effect("pouch %d %d", r.n[0], r.n[1]); break;
        case CON_OP_INVENTORY: effect("inventory %d %d", r.n[0], r.n[1]); break;
        default: effect("op %d", (int)r.op); break;
        }
        hos_console_done(r.ticket, CS_OK, "done");
    }
}
#endif

int main(int argc, char **argv) {
    if (argc != 3) return 2;   /* cases file (NUL between cases), live file */
    FILE *in = fopen(argv[1], "rb");
    if (!in) return 3;
    static char cases[1 << 16];
    const size_t size = fread(cases, 1, sizeof cases - 1, in);
    fclose(in);
    cases[size] = 0;
#ifdef _WIN32
    _putenv_s("HOS_INPUT_LIVE", argv[2]);
#else
    setenv("HOS_INPUT_LIVE", argv[2], 1);
#endif
    int number = 0;
    for (size_t at = 0; at < size;) {
        const char *text = cases + at;
        const size_t length = strlen(text);
        at += length + 1;
        FILE *live = fopen(argv[2], "ab");
        if (!live) return 4;
        fwrite(text, 1, length, live);
        fclose(live);
        now_ns = (int64_t)(++number) * 1000000000LL;
        printf("CASE %d\n", number);
        hos_nvn_sync_log_on = 0;
        hos_prompts_row = PROMPTS_UNSET;
        live_input();
#ifdef LIVE_NEW
        take_all();
#else
        for (int update = 0; update < 8; update++) {   /* Link's updates: an action first; a "!pos" waits for an update with no action */
            const int action = __atomic_exchange_n(&hos_oot_live_action, 0, __ATOMIC_RELAXED);
            if (action) {
                legacy_effect(action);
            } else if (pos_waiting) {
                effect("pos %g %g %g", (double)pos_waiting_v[0], (double)pos_waiting_v[1], (double)pos_waiting_v[2]);
                pos_waiting = 0;
            } else {
                break;
            }
        }
#endif
        if (hos_nvn_sync_log_on) effect("synclog");
        if (hos_prompts_row != PROMPTS_UNSET) effect("prompts %d", hos_prompts_row);
    }
    printf("END\n");
    return 0;
}
