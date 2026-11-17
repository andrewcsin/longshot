/* (longshot) The controller notices: what the system's own would say on the console (pad_battery.h has why, and the
   rules for a battery). Whatever reads the pads only reports what happened to one, by reader and slot:

     hos_pad_opened   a pad is there: its name, its family, whether it was there at the game's start
     hos_pad_power    its battery reading (host/pad_sdl.c: each second; host/nn_hid.c: every 5 s)
     hos_pad_quiet    whether its coming and going is said (not for a pad that is another's second face)
     hos_pad_closed   it went away

   and everything that follows is decided here, in one place: what is worth telling the player, the log lines, and
   the notices the renderer draws over the game (MkwVkHost.pad_notice, gpu/vk/vk_menu.cpp draw_pad_notice):

   - the battery is low, then very low: once each as it falls (pad_battery.h);
   - the controller disconnected, and whether its battery was low when it did;
   - a controller connected while the game ran (not the ones there at its start), with its battery's percentage when
     the pad gives a measured one. A low battery read as it connects is told in its place.

   The notices wait in a short queue and show one after another, so one pad's warning is not lost to another's:
   very low and disconnected ahead of low, low ahead of connected, and the one on screen is never cut short by
   another pad's. A notice's time counts only while it is being drawn and the player can be looking (the game's window
   in front, or the pads set to count behind other windows): one that came up while the game was behind another window
   is still there, whole, when the player is back. A newer notice for the same pad (the same opening of it, not
   whatever sits in its slot later) takes the older one's place, and a pad that connects takes down the "disconnected"
   notice of its name.

   The game's own pause menu names the first pad and its battery, under the controller picture of its System page
   (MkwVkHost.pad_status: while the game finds that page in front, where it finds the picture: game/game.h's
   game_controller_page).

   HOS_PAD_NOTICE=0 (or off, false, no, or empty): none of it (no battery is read, nothing is shown or logged, the
   pause menu names no pad). HOS_PAD_BATTERY_TEST=<percent>[,xbox|switch|sony][,plugged]: every pad reads as on
   its battery at that level, whatever it really is on, to see the notices without running one down; with a family
   named, as a pad of that family, to see what a controller not at hand would get (an Xbox pad's "low" at 40 with no
   number, say); with "plugged", as plugged in at that level. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "pad_battery.h"
#include "../gpu/vk/vk_api.h"   /* (MkwVkPadNotice, MkwVkPadStatus, HOS_PAD_NOTICE_*) */
#include "../game/game.h"       /* (game_controller_page: the game's page that shows the controller, and where) */
#ifndef LONGSHOT_ENV_H   /* (env_value_off, env_int: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

void hos_log(const char *fmt, ...);   /* (hos.h's two; declared here so tests/test_pad_battery.py builds this file alone) */
int64_t hos_now_ns(void);
int hos_window_attended(void);        /* nn_hid.c: whether the player can be looking at the game */

enum { SLOTS = 8, QUEUE = 8, ANNOUNCE_READS = 2, SILENT_READS = 5 };
#define MS 1000000LL

/* A pad as its reader reported it. serial: this opening of it (a pad that takes the slot later is another). announce:
   it connected while the game ran and that is still to be said (with its first reading, so the percentage comes with
   it). reads: readings taken since it opened; known: one said something */
typedef struct {
    int open, family, quiet, announce, reads, known;
    uint32_t serial;
    char name[sizeof ((MkwVkPadNotice *)0)->name];
    PadBatteryWatch watch;
} Pad;
/* A notice in the queue: whose it is, how long it has been shown of how long, and whether a frame has drawn it yet */
typedef struct {
    MkwVkPadNotice n;
    uint32_t serial;
    int started;
    int64_t shown_ns, total_ns;
} Item;

static SRWLOCK lock = SRWLOCK_INIT;   /* (all below) */
static Pad pads[PAD_READERS][SLOTS];
static uint32_t opened;
static Item queue[QUEUE];
static int queued;
static int64_t fetched_ns;
static volatile LONG queued_now;      /* queued, read without the lock: a frame with no notice takes none */
static int settings = -1, test_percent = -1, test_family = -1, test_plugged;   /* (settings: -1 not read yet, 0 off, 1 on) */

/* How long each shows, by HOS_PAD_NOTICE_* */
static int64_t notice_ns(int kind) {
    return (kind == HOS_PAD_NOTICE_BACK ? 6 : kind == HOS_PAD_NOTICE_LOW ? 8 : kind == HOS_PAD_NOTICE_GONE_LOW ? 12 : 10) * 1000 * MS;
}
/* Which goes first: very low and gone, then low, then connected */
static int notice_rank(int kind) { return kind == HOS_PAD_NOTICE_BACK ? 0 : kind == HOS_PAD_NOTICE_LOW ? 1 : 2; }
static int notice_gone(int kind) { return kind == HOS_PAD_NOTICE_GONE || kind == HOS_PAD_NOTICE_GONE_LOW; }

/* The two switches, read once (under the lock) */
static int notices_on(void) {
    if (settings < 0) {
        const char *off = getenv("HOS_PAD_NOTICE");
        const char *how = getenv("HOS_PAD_BATTERY_TEST");
        const int test = env_int("HOS_PAD_BATTERY_TEST", -1);
        test_percent = test < 0 ? -1 : test > 100 ? 100 : test;
        if (test_percent >= 0) {   /* (what follows the number: a family to stand in for, and "plugged") */
            test_family = strstr(how, "xbox") ? PAD_FAMILY_XBOX : strstr(how, "switch") ? PAD_FAMILY_SWITCH
                        : strstr(how, "sony") ? PAD_FAMILY_SONY : -1;
            test_plugged = strstr(how, "plugged") != NULL;
        }
        settings = !(off && env_value_off(off));
    }
    return settings;
}
int hos_pad_notice_on(void) {
    AcquireSRWLockExclusive(&lock);
    const int on = notices_on();
    ReleaseSRWLockExclusive(&lock);
    return on;
}

static Pad *pad_at(int reader, int slot) {
    return reader >= 0 && reader < PAD_READERS && slot >= 0 && slot < SLOTS ? &pads[reader][slot] : NULL;
}

/* A name into a pad, cut at a whole UTF-8 character when it is too long */
static void name_copy(char *out, size_t cap, const char *name) {
    size_t n = name ? strlen(name) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)name[n] & 0xC0) == 0x80) n--;
    }
    if (n) memcpy(out, name, n);
    out[n] = 0;
}

static void queue_remove(int i) {
    memmove(&queue[i], &queue[i + 1], (size_t)(queued - i - 1) * sizeof queue[0]);
    queued--;
    InterlockedExchange(&queued_now, queued);
}
/* A pad's notices out of the queue (0: all of them; else those whose kind passes), the one on screen too */
static void queue_drop(uint32_t serial, int (*which)(int kind)) {
    for (int i = queued - 1; i >= 0; i--)
        if (queue[i].serial == serial && (!which || which(queue[i].n.kind))) queue_remove(i);
}

/* A notice for a pad into the queue: in that pad's older notices' place (the newest is the one that holds), behind
   those of its rank and above, and never ahead of the one on screen. A full queue lets its least pressing waiting
   notice go, the oldest of them, or this one when it is no more pressing than any */
static void post(int kind, int percent, const Pad *p) {
    queue_drop(p->serial, NULL);
    const int rank = notice_rank(kind);
    if (queued == QUEUE) {
        int drop = -1;
        for (int i = queued - 1; i >= 0; i--)
            if (!queue[i].started && (drop < 0 || notice_rank(queue[i].n.kind) <= notice_rank(queue[drop].n.kind))) drop = i;
        if (drop < 0 || notice_rank(queue[drop].n.kind) >= rank) return;
        queue_remove(drop);
    }
    int at = queued;
    while (at > 0 && !queue[at - 1].started && notice_rank(queue[at - 1].n.kind) < rank) at--;
    memmove(&queue[at + 1], &queue[at], (size_t)(queued - at) * sizeof queue[0]);
    queued++;
    Item *q = &queue[at];
    memset(q, 0, sizeof *q);
    q->n.kind = kind, q->n.percent = percent;
    snprintf(q->n.name, sizeof q->n.name, "%s", p->name);
    q->serial = p->serial, q->total_ns = notice_ns(kind);
    InterlockedExchange(&queued_now, queued);
}

static int is_warning(int kind) { return kind == HOS_PAD_NOTICE_LOW || kind == HOS_PAD_NOTICE_CRITICAL; }
static int is_back(int kind) { return kind == HOS_PAD_NOTICE_BACK; }

/* A pad's battery warnings out of the queue: it has stayed plugged in. One on screen fades out now */
static void retire_warnings(uint32_t serial) {
    if (queued && queue[0].serial == serial && queue[0].started && is_warning(queue[0].n.kind)) {
        if (queue[0].total_ns - queue[0].shown_ns > 400 * MS) queue[0].shown_ns = queue[0].total_ns - 400 * MS;
        for (int i = queued - 1; i >= 1; i--)
            if (queue[i].serial == serial && is_warning(queue[i].n.kind)) queue_remove(i);
        return;
    }
    queue_drop(serial, is_warning);
}

/* A reading in words, for the log */
static void describe(PadBattery b, int family, char *out, size_t cap) {
    static const char *const stage[] = {"", ", low", ", very low"}, *const step[] = {"empty", "low", "medium", "full"};
    const char *where = b.power == PAD_POWER_CHARGING ? "plugged in" : "on its battery";
    if (b.power == PAD_POWER_WIRED) snprintf(out, cap, "wired, no battery");
    else if (b.step >= 0) snprintf(out, cap, "%s, its level \"%s\" (one of four steps)", where, step[b.step]);
    else if (b.percent < 0) snprintf(out, cap, "%s, its level not known", where);
    else snprintf(out, cap, "%s, its battery at %s%d%%%s", where, pad_battery_number(b, family) < 0 ? "about " : "", b.percent,
                  stage[pad_battery_stage(b, family)]);
}

/* A pad is there. at_start: it was there when its reader first looked (every pad "connects" then: not said).
   quiet: its coming and going is not said, only its battery (hos_pad_quiet). One that connects while the game runs
   takes down the "disconnected" notice of its name: it is the pad that came back, whatever is said of it next */
void hos_pad_opened(int reader, int slot, const char *name, int family, int at_start, int quiet) {
    Pad *p = pad_at(reader, slot);
    if (!p) return;
    AcquireSRWLockExclusive(&lock);
    if (notices_on()) {
        memset(p, 0, sizeof *p);
        p->open = 1, p->family = test_family >= 0 ? test_family : family, p->quiet = quiet, p->serial = ++opened;
        p->announce = !at_start;
        name_copy(p->name, sizeof p->name, name);
        if (!at_start && !quiet)
            for (int i = queued - 1; i >= 0; i--)
                if (notice_gone(queue[i].n.kind) && !strcmp(queue[i].n.name, p->name)) queue_remove(i);
    }
    ReleaseSRWLockExclusive(&lock);
}

/* Whether a pad's coming and going is said. Not for a pad that is another's second face (a real Valve pad beside
   Steam's stand-in for it, host/steam_pads.h): which of the two opened first is chance, so its reader says so
   whenever that changes. Its battery is told either way */
void hos_pad_quiet(int reader, int slot, int quiet) {
    Pad *p = pad_at(reader, slot);
    if (!p) return;
    AcquireSRWLockExclusive(&lock);
    if (notices_on() && p->open && p->quiet != (quiet != 0)) {
        p->quiet = quiet != 0;
        if (p->quiet) queue_drop(p->serial, is_back);   /* (its "connected", if that was already waiting) */
    }
    ReleaseSRWLockExclusive(&lock);
}

/* A pad's battery reading. Logs the first one, each change of power source and each warning; posts the notice when
   the battery got low or very low, or else that the pad connected, with its percentage. SDL's pad that says nothing
   yet (over Bluetooth the first report takes a moment) is given a second reading before "connected" goes out without
   one, and a percentage that comes later still joins it */
void hos_pad_power(int reader, int slot, PadBattery b) {
    Pad *p = pad_at(reader, slot);
    if (!p) return;
    AcquireSRWLockExclusive(&lock);
    if (notices_on() && p->open) {
        if (test_percent >= 0)   /* (whatever the pad says: on its battery at the test level, or plugged in when asked) */
            b.power = test_plugged ? PAD_POWER_CHARGING : PAD_POWER_BATTERY, b.percent = test_percent, b.step = -1;
        p->reads++;
        const PadBattery was = p->watch.last;
        const int plugged = p->watch.plugged;
        const int tell = pad_battery_tell(&p->watch, b, p->family);
        if (b.power != PAD_POWER_UNKNOWN) {
            const int number = pad_battery_number(b, p->family);
            if (!p->known || was.power != b.power || tell) {
                char text[96];
                describe(b, p->family, text, sizeof text);
                hos_log("hid: \"%s\": %s", p->name, text);
            }
            p->known = 1;
            /* (plugged in long enough that the warnings are armed again: what was said of its battery is over) */
            if (plugged < PAD_BATTERY_PLUGGED_READS && p->watch.plugged == PAD_BATTERY_PLUGGED_READS) retire_warnings(p->serial);
            for (int i = 0; i < queued; i++)   /* (its "connected" that went out before it gave a number) */
                if (queue[i].serial == p->serial && is_back(queue[i].n.kind) && queue[i].n.percent < 0) queue[i].n.percent = number;
        } else if (!p->known && p->reads == SILENT_READS) {
            hos_log("hid: \"%s\": no battery reading from it so far (its driver here may report none): no battery notices "
                    "for it until it gives one", p->name);
        }
        if (tell) {
            post(tell == PAD_BATTERY_CRITICAL ? HOS_PAD_NOTICE_CRITICAL : HOS_PAD_NOTICE_LOW,
                 pad_battery_number(b, p->family), p);
            p->announce = 0;
        } else if (p->announce && (b.power != PAD_POWER_UNKNOWN || reader != PAD_READER_SDL || p->reads >= ANNOUNCE_READS)) {
            if (!p->quiet) post(HOS_PAD_NOTICE_BACK, pad_battery_number(b, p->family), p);
            p->announce = 0;
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

/* A pad went away (its reader logs that itself): what was waiting to be said of it is dropped, and the notice says
   it went, and when its battery was low */
void hos_pad_closed(int reader, int slot) {
    Pad *p = pad_at(reader, slot);
    if (!p) return;
    AcquireSRWLockExclusive(&lock);
    if (notices_on() && p->open) {
        const int low = pad_battery_gone_low(&p->watch, p->family);
        if (low) hos_log("hid: \"%s\" was on its battery, and that was low when it went", p->name);
        queue_drop(p->serial, NULL);
        if (!p->quiet) post(low ? HOS_PAD_NOTICE_GONE_LOW : HOS_PAD_NOTICE_GONE, -1, p);
        p->open = 0;
    }
    ReleaseSRWLockExclusive(&lock);
}

/* MkwVkHost.pad_notice: the notice to draw now into out, 1; 0 when there is none (out untouched). Asked by each frame
   that draws the overlays: the time since the last asking (a quarter second at most, so a pause in the drawing is no
   time shown) is added to the notice on screen, while the player can be looking */
int hos_pad_notice(MkwVkPadNotice *out) {
    if (!InterlockedCompareExchange(&queued_now, 0, 0)) return 0;
    const int attended = hos_window_attended();
    int live = 0;
    AcquireSRWLockExclusive(&lock);
    const int64_t now = hos_now_ns();
    int64_t step = now - fetched_ns;
    fetched_ns = now;
    if (step < 0) step = 0;
    if (step > 250 * MS) step = 250 * MS;
    if (queued && attended && queue[0].started) {
        queue[0].shown_ns += step;
        if (queue[0].shown_ns >= queue[0].total_ns) queue_remove(0);
    }
    if (queued) {
        if (attended) queue[0].started = 1;
        *out = queue[0].n;
        out->age_ms = (int)(queue[0].shown_ns / MS);
        out->left_ms = (int)((queue[0].total_ns - queue[0].shown_ns) / MS);
        live = 1;
    }
    ReleaseSRWLockExclusive(&lock);
    return live;
}

/* MkwVkHost.pad_status: the pad named under the controller picture of the game's pause menu (its System page), into
   out, 1; 0 while that page is not in front or its picture's place is not known (game_controller_page)
   or no pad is open. The first pad whose coming and going is said (SDL's before XInput's, by slot). Asked every frame
   the overlays are drawn: the page first, two reads while it is not there */
int hos_pad_status(MkwVkPadStatus *out) {
    float x, y, unit;
    const int age = game_controller_page(&x, &y, &unit);
    if (age < 0) return 0;
    int found = 0;
    AcquireSRWLockShared(&lock);
    for (int r = 0; r < PAD_READERS && !found; r++)
        for (int s = 0; s < SLOTS && !found; s++) {
            const Pad *p = &pads[r][s];
            if (!p->open || p->quiet) continue;
            snprintf(out->name, sizeof out->name, "%s", p->name);
            out->percent = pad_battery_number(p->watch.last, p->family);
            out->charging = p->watch.last.power == PAD_POWER_CHARGING;
            out->age_ms = age, out->x = x, out->y = y, out->unit = unit;
            found = 1;
        }
    ReleaseSRWLockShared(&lock);
    return found;
}
