/* (longshot) Where Link is: the line, when the log gets one, and what the Insert menu's Bug report asks for.

   The line is "<map> (<age>)[, <HH>:<MM>][, facing <F>][, camera <yaw> <pitch>][, !pos <x> <y> <z>]": the map is the scene's name as the
   game spells it (the name the log's map: line has), the age child, adult or "age not known", the clock the game's 24 hours, his
   facing and the gameplay camera's yaw whole degrees from -180 to 179 (0 toward +z, 90 toward +x), the camera's pitch whole
   degrees (0 level, positive looking down), and last his position, one decimal in the game's units (metres). They are the control
   bridge's facing, camera, camera_pitch and pos. The position is last and written as the live input file's "!pos X Y Z" command,
   so that the line from "!pos" to its end can be pasted into that file: the command takes those three numbers and nothing
   else, which is why the facing and the camera, which it does not set, come before it. A part that was not read, or is no number,
   is left out with its comma: the camera needs its yaw and its pitch both, "!pos" the position. docs/dev/developing.md ("Where
   Link is") has the grammar; tests/test_oot_place.py reads every line back with it and gives the end of each from "!pos" to a copy of
   the live input file's parser.

   Link's update reads a place at most twice a second (hos_place_due, hos_oot_place_read in host/oot_state_tap.c) and notes it:
   kept as text for the renderer (MkwVkHost.place: the Bug report asks when its key is pressed), and written into
   longshot_log.txt as "place: <line>" when it is worth a line, so that a log from a crash says where the game was. The log stays
   quiet: a line when the map or the age changed (at once; the first reading of a map has Link where the load put him and the
   rotation and camera of the map before, so a second line follows 2 s later when his entry has changed what the line says), else
   only after 5 s and when Link is 3 units from where the last line put him: standing still writes nothing, running writes one
   line every 5 s at most. */
#include "oot_place.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void hos_log(const char *fmt, ...);   /* (hos.h; declared here so tests/test_oot_place.py builds this file alone) */
int64_t hos_now_ns(void);

/* The line being made: text added at its end, cut at the buffer's (the widest line is 166 bytes, so a cut is never seen) */
typedef struct {
    char text[HOS_PLACE_LINE];
    size_t n;
} Line;
static void add(Line *l, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    const int k = vsnprintf(l->text + l->n, sizeof l->text - l->n, fmt, a);
    va_end(a);
    if (k > 0) l->n = l->n + (size_t)k < sizeof l->text ? l->n + (size_t)k : sizeof l->text - 1;
}
/* "<lead><sign><whole>.<tenth>": -0.04 is 0.0, never -0.0 */
static void add_tenths(Line *l, const char *lead, float v) {
    const long n = lroundf(v * 10.0f), a = n < 0 ? -n : n;
    add(l, "%s%s%ld.%ld", lead, n < 0 ? "-" : "", a / 10, a % 10);
}
/* A number of a game's world: not infinite or "not a number", not past a place a game has */
static int in_world(float v) { return isfinite(v) && fabsf(v) <= 1e8f; }
/* An angle in degrees: not infinite or "not a number", not absurd */
static int in_angle(float v) { return isfinite(v) && fabsf(v) < 1e6f; }
/* A heading in whole degrees, from -180 to 179 */
static long heading(float v) { return ((lroundf(v) + 180) % 360 + 360) % 360 - 180; }

size_t hos_place_format(const HosPlace *p, char *out, size_t cap) {
    Line l = {{0}, 0};
    if (!cap) return 0;
    out[0] = 0;
    if (!p->map[0]) return 0;
    for (size_t i = 0; i < sizeof p->map - 1 && p->map[i]; i++) {   /* (a name of the game's: printable, as the grammar reads it) */
        const unsigned char c = (unsigned char)p->map[i];
        l.text[l.n++] = c > ' ' && c < 0x7f ? (char)c : '?';
    }
    add(&l, " (%s)", p->age == 1 ? "child" : p->age == 0 ? "adult" : "age not known");
    if (p->clock_s >= 0 && p->clock_s < 86400) add(&l, ", %02d:%02d", p->clock_s / 3600, p->clock_s % 3600 / 60);
    if (p->have_facing && in_angle(p->facing)) add(&l, ", facing %ld", heading(p->facing));
    if (p->have_camera && in_angle(p->camera_yaw) && in_angle(p->camera_pitch))   /* (the pitch is not wrapped, only rounded) */
        add(&l, ", camera %ld %ld", heading(p->camera_yaw), lroundf(p->camera_pitch));
    if (p->have_pos && in_world(p->pos[0]) && in_world(p->pos[1]) && in_world(p->pos[2])) {   /* (last: the live input file's !pos command) */
        add_tenths(&l, ", !pos ", p->pos[0]);
        add_tenths(&l, " ", p->pos[1]);
        add_tenths(&l, " ", p->pos[2]);
    }
    const size_t n = l.n < cap ? l.n : cap - 1;
    memcpy(out, l.text, n);
    out[n] = 0;
    return n;
}

/* Whether two places make the same line but for the clock (the position to a tenth, the facing, the camera's yaw and its pitch to a degree) */
static int says_the_same(const HosPlace *a, const HosPlace *b) {
    HosPlace x = *a, y = *b;
    char la[HOS_PLACE_LINE], lb[HOS_PLACE_LINE];
    x.clock_s = y.clock_s = -1;
    hos_place_format(&x, la, sizeof la);
    hos_place_format(&y, lb, sizeof lb);
    return !strcmp(la, lb);
}

int hos_place_worth_logging(const HosPlace *last, int64_t last_ns, int settling, const HosPlace *now, int64_t now_ns) {
    if (!last) return 1;
    if (strcmp(last->map, now->map) || last->age != now->age) return 1;
    if (settling && now_ns - last_ns >= HOS_PLACE_SETTLE_NS && now->have_pos && !says_the_same(last, now)) return 1;
    if (now_ns - last_ns < HOS_PLACE_LOG_NS || !now->have_pos) return 0;
    if (!last->have_pos) return 1;   /* (the line gains a position) */
    float apart = 0;
    for (int i = 0; i < 3; i++) {
        const float d = now->pos[i] - last->pos[i];
        apart += d * d;
    }
    return apart >= HOS_PLACE_LOG_MOVE * HOS_PLACE_LOG_MOVE;
}

int hos_place_due(int64_t now_ns) {
    static int64_t next;
    if (now_ns < next) return 0;
    next = now_ns + HOS_PLACE_SAMPLE_NS;
    return 1;
}

/* What the renderer's thread reads while Link's update writes it: the line and when it was read, a line is copied whole under
   this lock (a few ns; two threads only) */
static struct {
    int lock;
    int64_t at;
    char line[HOS_PLACE_LINE];
} shared;

static void shared_lock(void) {
    while (__atomic_exchange_n(&shared.lock, 1, __ATOMIC_ACQUIRE)) {}
}
static void shared_unlock(void) { __atomic_store_n(&shared.lock, 0, __ATOMIC_RELEASE); }

/* Link's update only, one at a time: the place of the last line written, whether it was the arrival at a map or age that no
   reading has judged yet (settling), and whether a save is loaded */
static HosPlace logged;
static int64_t logged_ns;
static int have_logged, settling, no_save;

void hos_place_loaded(int loaded) {
    if (loaded) {
        no_save = 0;
        return;
    }
    if (no_save) return;
    no_save = 1, have_logged = 0;   /* (the first place after the next load is written whatever it is) */
    shared_lock();
    shared.line[0] = 0;
    shared_unlock();
}

void hos_place_note(const HosPlace *p, int64_t now_ns) {
    char line[HOS_PLACE_LINE];
    if (no_save || !hos_place_format(p, line, sizeof line)) return;
    shared_lock();
    memcpy(shared.line, line, strlen(line) + 1);
    shared.at = now_ns;
    shared_unlock();
    const HosPlace *last = have_logged ? &logged : NULL;
    const int arrival = last && (strcmp(last->map, p->map) || last->age != p->age);   /* (the first place after a load is not) */
    const int worth = hos_place_worth_logging(last, logged_ns, settling, p, now_ns);
    if (now_ns - logged_ns >= HOS_PLACE_SETTLE_NS) settling = 0;   /* (judged once: what Link does later is the 3 units' business) */
    if (worth) {
        logged = *p, logged_ns = now_ns, have_logged = 1, settling = arrival;
        hos_log("place: %s", line);
    }
}

int hos_oot_place_line(char *out, int cap, int64_t *age_ms) {
    char line[HOS_PLACE_LINE];
    int64_t at;
    shared_lock();
    memcpy(line, shared.line, sizeof line);
    at = shared.at;
    shared_unlock();
    if (cap <= 0) return line[0] != 0;
    if (!line[0]) {
        out[0] = 0;
        return 0;
    }
    snprintf(out, (size_t)cap, "%s", line);
    if (age_ms) {
        const int64_t apart = hos_now_ns() - at;
        *age_ms = apart > 0 ? apart / 1000000 : 0;
    }
    return 1;
}
