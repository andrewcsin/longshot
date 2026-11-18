/* (longshot) The developer console's registry on the host: binds a handler to each row of the command table
   (gpu/vk/console_schema.h), runs a door's line through the shared parser and checks (gpu/vk/console_core.h) and the room gate,
   keeps the queue of requests for Link's update with their tickets, and writes one log line for what a door sent. host/console.h
   has the rules and the interface; docs/dev/reference/console.md the commands. No guest memory is touched here: what has to happen in the game
   is a request that host/hos_main.c's update takes (host/oot_console.c says what each one is).

   Standalone: this file needs only the log, the clock and the host calls the legacy lines make (declared below), so
   tests/console_registry_test.c builds it with stand-ins for them. */
#include "console.h"
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/oot_cheat_items.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void hos_log(const char *fmt, ...);   /* host/hos_thread.c */
int64_t hos_now_ns(void);             /* host/hos.h */
int hos_oot_destination(int index, const char **child, const char **adult);   /* host/hos_main.c: the teleport table, 0 past its end */

/* ---- the request queue (any thread) ---- */

enum { SLOT_FREE, SLOT_QUEUED, SLOT_TAKEN, SLOT_DONE };
typedef struct Slot {
    int ticket, state;
    ConRequest req;
    int64_t at;   /* when it entered its state */
    ConStatus status;
    int door, door_id, log;   /* log: write the log line when it ends (a door that has no other answer) */
    char line[208];
    char text[256];
} Slot;
typedef struct Finished {
    int door, door_id;
    ConStatus status;
    char line[208];
    char text[256];
} Finished;

static Slot slots[CON_SLOTS];
static int next_ticket, waiting;   /* waiting: requests queued and not taken (read without the lock by Link's update) */
static int q_lock;

/* a spin on one int, held for a few copies and scans of a table of 32, never over a log line or a call out */
static void q_enter(void) { while (__atomic_exchange_n(&q_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void q_leave(void) { __atomic_store_n(&q_lock, 0, __ATOMIC_RELEASE); }

static void door_label(int door, int id, char *out, size_t cap) {
    if (door == CON_DOOR_UI) snprintf(out, cap, "ui");
    else if (door == CON_DOOR_LIVE) snprintf(out, cap, "live");
    else snprintf(out, cap, "bridge#%d", id);
}

/* a line as the log shows it: its control characters dropped, at most 200 bytes */
static void clean_line(const char *line, char *out, size_t cap) {
    size_t n = 0;
    for (; *line && n + 1 < cap && n < 200; line++)
        if ((unsigned char)*line >= 0x20 && (unsigned char)*line < 0x7f) out[n++] = *line;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

/* ---- the other doors' lines, for the console in the game (gpu/vk/vk_console.cpp reads them through MkwVkHost.console_feed) ----
   Each line the live file or the bridge ran is logged as "console: <door>: <line> -> <status>: <headline>" (log_reply); the same
   text, without "console: ", is kept here for the console to show in its output and its notify lines. The console's own lines are
   not kept (it prints them itself). At most FEED_PER_SECOND a second are kept, the rest are only logged. */
enum { FEED_LINES = 32, FEED_LEN = 512, FEED_PER_SECOND = 8 };   /* (a line: the label, the line's 200 bytes, the status, a headline cut at 230) */
static char feed_text[FEED_LINES][FEED_LEN];
static unsigned feed_next = 1;   /* the number the next line gets (0 is no line's: a reader's "from now on") */
static int feed_lock;
static int64_t feed_second;      /* the second feed_budget is for */
static int feed_budget;

static void feed_enter(void) { while (__atomic_exchange_n(&feed_lock, 1, __ATOMIC_ACQUIRE)) {} }
static void feed_leave(void) { __atomic_store_n(&feed_lock, 0, __ATOMIC_RELEASE); }

static void feed_put(const char *label, const char *line, ConStatus status, const char *head) {
    const int64_t second = hos_now_ns() / 1000000000LL;
    feed_enter();
    if (second != feed_second) feed_second = second, feed_budget = FEED_PER_SECOND;
    if (feed_budget > 0) {
        feed_budget--;
        snprintf(feed_text[feed_next % FEED_LINES], FEED_LEN, "%.23s: %.200s -> %s%s%.230s", label, line, con_status_name(status), *head ? ": " : "", head);
        feed_next++;
    }
    feed_leave();
}

int hos_console_feed(unsigned *seq, char *out, size_t cap) {
    int got = 0;
    if (!cap) return 0;
    out[0] = 0;
    feed_enter();
    if (*seq == 0 || *seq > feed_next) *seq = feed_next;                          /* (the first ask, or a stale one: from now on) */
    else if (feed_next - *seq > FEED_LINES) *seq = feed_next - FEED_LINES;          /* (what was overwritten is gone) */
    if (*seq < feed_next) {
        snprintf(out, cap, "%s", feed_text[*seq % FEED_LINES]);
        (*seq)++;
        got = 1;
    }
    feed_leave();
    return got;
}

/* the names completion offers for an argument kind: only the maps so far (the teleport table's, each destination's child map and then
   its adult map, once when they are the same); the index-th into out, 1, or 0 past the last */
int hos_console_name(int kind, int index, char *out, size_t cap) {
    const char *child, *adult;
    int at = 0;
    if (kind != CA_MAP || index < 0 || !cap) return 0;
    for (int d = 0; hos_oot_destination(d, &child, &adult); d++) {
        const char *names[2] = {child, adult};
        for (int k = 0; k < 2; k++) {
            if (!names[k] || !*names[k] || (k == 1 && child && !strcmp(child, adult))) continue;
            if (at++ == index) {
                snprintf(out, cap, "%s", names[k]);
                return 1;
            }
        }
    }
    return 0;
}

static void log_reply(int door, int door_id, const char *line, ConStatus status, const char *text) {
    char label[24], head[300];
    size_t n = strcspn(text, "\n");
    const char *rest = text[n] ? text + n + 1 : "";
    int lines = 0;
    if (n >= sizeof head) n = sizeof head - 1;
    memcpy(head, text, n);
    head[n] = 0;
    door_label(door, door_id, label, sizeof label);
    hos_log("console: %s: %s -> %s%s%s", label, line, con_status_name(status), *head ? ": " : "", head);
    if (door != CON_DOOR_UI) feed_put(label, line, status, head);
    for (; door != CON_DOOR_BRIDGE && *rest && lines < 40; lines++) {   /* (the live file has no answer but the log: every line of it) */
        n = strcspn(rest, "\n");
        hos_log("console: %s: | %.*s", label, (int)(n > 300 ? 300 : n), rest);
        rest += n + (rest[n] ? 1 : 0);
    }
}

static void log_finished(const Finished *f, int count) {
    for (int i = 0; i < count; i++) log_reply(f[i].door, f[i].door_id, f[i].line, f[i].status, f[i].text);
}

static void finish_locked(Slot *s, ConStatus status, const char *text, int64_t now, Finished *out, int *count) {
    if (s->state == SLOT_QUEUED) __atomic_fetch_sub(&waiting, 1, __ATOMIC_RELAXED);
    s->state = SLOT_DONE, s->status = status, s->at = now;
    snprintf(s->text, sizeof s->text, "%s", text);
    if (s->log && *count < CON_SLOTS) {
        Finished *f = &out[(*count)++];
        f->door = s->door, f->door_id = s->door_id, f->status = status;
        memcpy(f->line, s->line, sizeof f->line);
        memcpy(f->text, s->text, sizeof f->text);
    }
    s->log = 0;
}

/* withdraws what waited too long, forgets the answers kept long enough */
static void sweep_locked(int64_t now, Finished *out, int *count) {
    for (int i = 0; i < CON_SLOTS; i++) {
        Slot *s = &slots[i];
        const int64_t age = now - s->at;
        if (s->state == SLOT_QUEUED && age > (int64_t)CON_WAIT_MS * 1000000)
            finish_locked(s, CS_TIMEOUT, "Link was not updated for 10 s: the request was withdrawn", now, out, count);
        else if (s->state == SLOT_TAKEN && age > (int64_t)CON_WAIT_MS * 1000000)
            finish_locked(s, CS_FAILED, "the game did not answer", now, out, count);
        else if (s->state == SLOT_DONE && age > (int64_t)CON_KEEP_MS * 1000000)
            s->state = SLOT_FREE, s->ticket = 0;
    }
}

void hos_console_poll(void) {
    Finished fin[CON_SLOTS];
    int count = 0;
    q_enter();
    sweep_locked(hos_now_ns(), fin, &count);
    q_leave();
    log_finished(fin, count);
}

/* 1 with the request queued and its ticket, 0 when CON_SLOTS are in use */
static int enqueue(const ConRequest *req, int door, int door_id, int log, const char *line, int *ticket) {
    Finished fin[CON_SLOTS];
    int count = 0, ok = 0;
    const int64_t now = hos_now_ns();
    q_enter();
    sweep_locked(now, fin, &count);
    Slot *pick = NULL;
    for (int i = 0; i < CON_SLOTS; i++) {
        Slot *s = &slots[i];
        if (s->state == SLOT_FREE) { pick = s; break; }
        if (s->state == SLOT_DONE && (!pick || s->at < pick->at)) pick = s;   /* (the oldest answer goes first) */
    }
    if (pick) {
        memset(pick, 0, sizeof *pick);
        pick->ticket = ++next_ticket;
        if (pick->ticket <= 0) pick->ticket = next_ticket = 1;
        pick->state = SLOT_QUEUED, pick->at = now, pick->req = *req, pick->req.ticket = pick->ticket;
        pick->door = door, pick->door_id = door_id, pick->log = log;
        snprintf(pick->line, sizeof pick->line, "%s", line);
        __atomic_fetch_add(&waiting, 1, __ATOMIC_RELAXED);
        *ticket = pick->ticket;
        ok = 1;
    }
    q_leave();
    log_finished(fin, count);
    return ok;
}

int hos_console_take(ConRequest *out) {
    Finished fin[CON_SLOTS];
    int count = 0, found = 0;
    if (!__atomic_load_n(&waiting, __ATOMIC_RELAXED)) return 0;   /* (the common case: one load per update of Link) */
    const int64_t now = hos_now_ns();
    q_enter();
    sweep_locked(now, fin, &count);
    Slot *oldest = NULL;
    for (int i = 0; i < CON_SLOTS; i++)
        if (slots[i].state == SLOT_QUEUED && (!oldest || slots[i].ticket < oldest->ticket)) oldest = &slots[i];
    if (oldest) {
        oldest->state = SLOT_TAKEN, oldest->at = now;
        __atomic_fetch_sub(&waiting, 1, __ATOMIC_RELAXED);
        *out = oldest->req;
        found = 1;
    }
    q_leave();
    log_finished(fin, count);
    return found;
}

void hos_console_done(int ticket, ConStatus status, const char *text) {
    Finished fin[CON_SLOTS];
    int count = 0;
    const int64_t now = hos_now_ns();
    q_enter();
    for (int i = 0; i < CON_SLOTS; i++)
        if (slots[i].ticket == ticket && ticket > 0 && slots[i].state == SLOT_TAKEN) {
            finish_locked(&slots[i], status, text ? text : "", now, fin, &count);
            break;
        }
    q_leave();
    log_finished(fin, count);
}

ConStatus hos_console_result(int ticket, ConReply *reply) {
    Finished fin[CON_SLOTS];
    int count = 0, found = 0;
    ConStatus status = CS_CANCELLED;
    char text[256] = "no such ticket (an answer is kept for 30 s)";
    q_enter();
    sweep_locked(hos_now_ns(), fin, &count);
    for (int i = 0; i < CON_SLOTS && ticket > 0; i++)
        if (slots[i].ticket == ticket && slots[i].state != SLOT_FREE) {
            found = 1;
            status = slots[i].state == SLOT_DONE ? slots[i].status : CS_PENDING;
            snprintf(text, sizeof text, "%s", slots[i].state == SLOT_DONE ? slots[i].text : "waiting for Link's update");
            break;
        }
    (void)found;
    q_leave();
    log_finished(fin, count);
    memset(reply, 0, sizeof *reply);
    reply->status = status;
    snprintf(reply->text, sizeof reply->text, "%s", text);
    return status;
}

/* ---- the handlers ---- */

typedef struct ConCall {
    const ConCommand *row;
    const ConLine *line;
    const ConParsed *p;
    ConEnv env;
} ConCall;
/* answers at once (the reply's text), or fills *req and returns CS_PENDING to have Link's update do it */
typedef ConStatus (*ConHandler)(const ConCall *call, ConReply *r, ConRequest *req);

static ConStatus say(ConReply *r, ConStatus status, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(r->text, sizeof r->text, fmt, args);
    va_end(args);
    return status;
}

static ConStatus h_help(const ConCall *c, ConReply *r, ConRequest *req) {
    int n;
    const ConCommand *rows = con_commands(&n);
    (void)req;
    const long w = con_help(rows, n, &c->env, c->line->argc ? c->line->argv[0] : NULL, r->text, sizeof r->text);
    if (w < 0) memcpy(r->text + sizeof r->text - 4, "...", 4);   /* (cut: the whole table is the renderer's, through console_core.h) */
    return CS_OK;
}

/* the sample's words: how old it is when it is not fresh (Link is updated while he is in play: not at the title, in a load or a pause) */
static void stale_note(char *out, size_t cap, int64_t age_ms) {
    if (age_ms > 2000) snprintf(out, cap, "\n(read %lld s ago: Link is not being updated now)", (long long)(age_ms / 1000));
    else out[0] = 0;
}
static const char *age_name(int age) { return age == 1 ? "child" : age == 0 ? "adult" : "unknown"; }

static ConStatus h_pos_get(const ConCall *c, ConReply *r, ConRequest *req) {
    OotConSample s;
    int64_t age;
    char stale[80];
    (void)c, (void)req;
    if (!hos_oot_console_read(&s, hos_now_ns(), &age)) return say(r, CS_UNAVAILABLE, "Link has not been updated yet: no save is loaded");
    if (!s.have_pos) return say(r, CS_UNAVAILABLE, "Link's position could not be read");
    stale_note(stale, sizeof stale, age);
    snprintf(r->json, sizeof r->json, "{\"pos\":[%.3f,%.3f,%.3f],\"map\":\"%s\",\"age\":\"%s\"}", (double)s.pos[0], (double)s.pos[1], (double)s.pos[2], s.map, age_name(s.age));
    return say(r, CS_OK, "pos %.2f %.2f %.2f   # %s %s%s", (double)s.pos[0], (double)s.pos[1], (double)s.pos[2], s.map[0] ? s.map : "?", age_name(s.age), stale);
}
static ConStatus h_age_get(const ConCall *c, ConReply *r, ConRequest *req) {
    OotConSample s;
    int64_t age;
    char stale[80];
    (void)c, (void)req;
    if (!hos_oot_console_read(&s, hos_now_ns(), &age) || s.age < 0) return say(r, CS_UNAVAILABLE, "Link's age is not known: no save is loaded");
    stale_note(stale, sizeof stale, age);
    snprintf(r->json, sizeof r->json, "{\"age\":\"%s\"}", age_name(s.age));
    return say(r, CS_OK, "%s%s", age_name(s.age), stale);
}

/* "H", "H:MM" (an hour of one or two digits, minutes of two), "noon", "midnight" as seconds of the day, or -1 */
static int parse_time_of_day(const char *w) {
    int h = 0, m = 0, digits = 0;
    const char *p = w;
    if (con_name_eq(w, "noon")) return 12 * 3600;
    if (con_name_eq(w, "midnight")) return 0;
    while (con_is_digit((unsigned char)*p) && digits < 2) h = h * 10 + (*p++ - '0'), digits++;
    if (!digits || con_is_digit((unsigned char)*p)) return -1;
    if (*p == ':') {
        p++;
        if (!(con_is_digit((unsigned char)p[0]) && con_is_digit((unsigned char)p[1]) && !p[2])) return -1;
        m = (p[0] - '0') * 10 + (p[1] - '0');
        p += 2;
    }
    return *p || h > 23 || m > 59 ? -1 : h * 3600 + m * 60;
}

static ConStatus h_time_get(const ConCall *c, ConReply *r, ConRequest *req) {
    OotConSample s;
    int64_t age;
    char stale[80];
    (void)c, (void)req;
    if (!hos_oot_console_read(&s, hos_now_ns(), &age) || s.clock_s < 0) return say(r, CS_UNAVAILABLE, "the game's clock is not readable: no save is loaded");
    stale_note(stale, sizeof stale, age);
    snprintf(r->json, sizeof r->json, "{\"clock\":\"%02d:%02d\",\"seconds\":%d}", s.clock_s / 3600, s.clock_s % 3600 / 60, s.clock_s);
    return say(r, CS_OK, "%02d:%02d%s", s.clock_s / 3600, s.clock_s % 3600 / 60, stale);
}
static ConStatus h_time_set(const ConCall *c, ConReply *r, ConRequest *req) {
    const char *word = c->line->argv[0];
    const int seconds = parse_time_of_day(word);
    if (seconds < 0) return say(r, CS_USAGE, "H[:MM]|noon|midnight: not a time of day (an hour 0 to 23, then :00 to :59 if you like; noon; midnight): %.24s\nusage: time H[:MM]|noon|midnight", word);
    req->op = CON_OP_TIME, req->n[0] = seconds;
    return say(r, CS_PENDING, "set the clock to %02d:%02d", seconds / 3600, seconds % 3600 / 60);
}

/* ---- the Inventory page's items: give, take, items ---- */

#define OOT_ITEM_LABEL(label, name, kind) label,
#define OOT_ITEM_NAME(label, name, kind) name,
#define OOT_ITEM_KIND(label, name, kind) kind,
#define OOT_NO_SECTION(name)
static const char *const item_labels[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_LABEL)};
static const char *const item_names[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_NAME)};
static const unsigned char item_kinds[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_KIND)};   /* 0 has or has not (unlock, relock), 1 a quantity */
#define ITEM_COUNT ((int)(sizeof item_names / sizeof item_names[0]))

/* an item by its pouch name (Item_Bomb) or its label on the page ("Bombs"; quoted when it has blanks), or -1 */
static int find_item(const char *word) {
    for (int i = 0; i < ITEM_COUNT; i++)
        if (con_name_eq(item_names[i], word) || con_name_eq(item_labels[i], word)) return i;
    return -1;
}

/* give (sign 1) or take (sign -1): a quantity item by N (1 to 63 given, 1 to 64 taken, 1 by default); one that Link has or has not
   (equipment, songs, the quest items) is unlocked or relocked, whole: a number is refused, and an item he already has (or has not) is
   answered at once with nothing to do. What he has comes from the counts the game side publishes twice a second (hos_oot_console_item): a count is at most
   half a second old, so a second "give" of such an item within that time can still see the old count. */
static ConStatus give_or_take(const ConCall *c, ConReply *r, ConRequest *req, int sign) {
    const char *verb = sign > 0 ? "give" : "take";
    const int item = find_item(c->line->argv[0]);
    const int has_n = c->line->argc > 1;
    const int n = has_n ? (int)c->p->ival[1] : 1;
    int have;
    if (item < 0) return say(r, CS_USAGE, "ITEM: no inventory item is called %.40s (items lists them)\nusage: %s ITEM [N]", c->line->argv[0], verb);
    have = hos_oot_console_item(item);
    if (have < 0) return say(r, CS_UNAVAILABLE, "the inventory is not readable yet: no save is loaded");
    if (item_kinds[item] == 0) {
        if (has_n) return say(r, CS_USAGE, "N: %s has no quantity: %s it without a number\nusage: %s ITEM [N]", item_names[item], verb, verb);
        if ((sign > 0) == (have > 0)) return say(r, CS_OK, "%s: %s: nothing to do", item_names[item], have > 0 ? "Link has it already" : "Link does not have it");
        req->op = CON_OP_INVENTORY, req->n[0] = item, req->n[1] = 200;
        return say(r, CS_PENDING, "%s %s", sign > 0 ? "unlock" : "relock", item_names[item]);
    }
    req->op = CON_OP_INVENTORY, req->n[0] = item, req->n[1] = 64 + sign * n;   /* (an op of 0 to 127 changes the count by op - 64) */
    return say(r, CS_PENDING, "%s %s %+d", verb, item_names[item], sign * n);
}
static ConStatus h_give(const ConCall *c, ConReply *r, ConRequest *req) { return give_or_take(c, r, req, 1); }
static ConStatus h_take(const ConCall *c, ConReply *r, ConRequest *req) { return give_or_take(c, r, req, -1); }

/* whether needle is anywhere in hay, without regard to case */
static int contains_nocase(const char *hay, const char *needle) {
    const size_t n = strlen(needle);
    for (; *hay || !n; hay++) {
        size_t k = 0;
        while (k < n && hay[k] && con_lower((unsigned char)hay[k]) == con_lower((unsigned char)needle[k])) k++;
        if (k == n) return 1;
        if (!*hay) break;
    }
    return 0;
}

static ConStatus h_items(const ConCall *c, ConReply *r, ConRequest *req) {
    const char *filter = c->line->argc ? c->line->argv[0] : "";
    size_t used = 0;
    int shown = 0, matched = 0;
    (void)req;
    r->text[0] = 0;
    for (int i = 0; i < ITEM_COUNT; i++) {
        if (!contains_nocase(item_names[i], filter) && !contains_nocase(item_labels[i], filter)) continue;
        matched++;
        if (used + 100 >= sizeof r->text) continue;   /* (the text is full: the rest is counted) */
        used += (size_t)snprintf(r->text + used, sizeof r->text - used, "%s  %-26s %s%s", shown ? "\n" : "", item_names[i], item_labels[i],
                                 item_kinds[i] ? "  (quantity)" : "");
        shown++;
    }
    if (!matched) return say(r, CS_OK, "no item matches %.40s", filter);
    if (shown < matched) snprintf(r->text + used, sizeof r->text - used, "\n(+%d more: items FILTER narrows them)", matched - shown);
    return CS_OK;
}

/* status: what the game side saw of Link (the sample), and whether this game is in a co-op room; answered at once */
static ConStatus h_status(const ConCall *c, ConReply *r, ConRequest *req) {
    OotConSample s;
    int64_t age;
    char stale[80], pos[120] = "", clock[40] = "", pos_json[120] = "null", clock_json[40] = "null";
    ConBuf b;
    const unsigned room = hos_console_room();
    const char *room_text = (room & CON_ROOM_JOURNEY) ? "in a co-op room, a Go to friend journey is running" : (room & CON_ROOM_IN) ? "in a co-op room" : "no room";
    (void)c, (void)req;
    con_buf_init(&b, r->text, sizeof r->text);
    if (!hos_oot_console_read(&s, hos_now_ns(), &age)) {
        con_buf_addf(&b, "game: Link has not been updated yet (the title, or no save is loaded)\nroom: %s", room_text);
        snprintf(r->json, sizeof r->json, "{\"link\":false,\"room\":\"%s\"}", (room & CON_ROOM_IN) ? "in" : "none");
        return CS_OK;
    }
    stale_note(stale, sizeof stale, age);
    if (s.have_pos) {
        snprintf(pos, sizeof pos, "\npos %.2f %.2f %.2f", (double)s.pos[0], (double)s.pos[1], (double)s.pos[2]);
        snprintf(pos_json, sizeof pos_json, "[%.3f,%.3f,%.3f]", (double)s.pos[0], (double)s.pos[1], (double)s.pos[2]);
    }
    if (s.clock_s >= 0) {
        snprintf(clock, sizeof clock, "\nclock %02d:%02d", s.clock_s / 3600, s.clock_s % 3600 / 60);
        snprintf(clock_json, sizeof clock_json, "\"%02d:%02d\"", s.clock_s / 3600, s.clock_s % 3600 / 60);
    }
    con_buf_addf(&b, "map %s (%s)\nstate: %s%s%s\nroom: %s%s", s.map[0] ? s.map : "?", age_name(s.age),
                 s.loading ? "a map is loading" : s.event ? "an event is playing" : "in play", pos, clock, room_text, stale);
    snprintf(r->json, sizeof r->json, "{\"link\":true,\"map\":\"%s\",\"age\":\"%s\",\"event\":%s,\"loading\":%s,\"pos\":%s,\"clock\":%s,\"room\":\"%s\"}", s.map,
             age_name(s.age), s.event ? "true" : "false", s.loading ? "true" : "false", pos_json, clock_json, (room & CON_ROOM_IN) ? "in" : "none");
    return CS_OK;
}

static ConStatus h_pos(const ConCall *c, ConReply *r, ConRequest *req) {
    req->op = CON_OP_POS;
    for (int i = 0; i < 3; i++) req->pos[i] = (float)c->p->num[i];
    return say(r, CS_PENDING, "put Link at %g %g %g", (double)req->pos[0], (double)req->pos[1], (double)req->pos[2]);
}
static ConStatus h_mark(const ConCall *c, ConReply *r, ConRequest *req) {
    (void)c;
    req->op = CON_OP_MARK;
    return say(r, CS_PENDING, "mark Link's position");
}
static ConStatus h_return(const ConCall *c, ConReply *r, ConRequest *req) {
    (void)c;
    req->op = CON_OP_RETURN;
    return say(r, CS_PENDING, "return Link to the mark");
}

/* a map's index by its name as the teleport table spells it (the child's or the adult's), or -1; count: how many there are */
static int destination_index(const char *name, int *count) {
    const char *child, *adult;
    int found = -1, n = 0;
    for (; hos_oot_destination(n, &child, &adult); n++)
        if (found < 0 && ((child && con_name_eq(child, name)) || (adult && con_name_eq(adult, name)))) found = n;
    *count = n;
    return found;
}
static ConStatus h_teleport_list(const ConCall *c, ConReply *r, ConRequest *req) {
    const char *child, *adult;
    size_t used = (size_t)snprintf(r->text, sizeof r->text, "destinations (teleport INDEX or a map's name; the map is the one of Link's age):");
    (void)c, (void)req;
    for (int i = 0; hos_oot_destination(i, &child, &adult) && used + 100 < sizeof r->text; i++)
        used += (size_t)snprintf(r->text + used, sizeof r->text - used, "\n  %2d  %s / %s", i, child ? child : "-", adult ? adult : "-");
    return CS_OK;
}
static ConStatus h_teleport(const ConCall *c, ConReply *r, ConRequest *req) {
    long long index;
    int count;
    const char *word = c->line->argv[0];
    if (!con_parse_int(word, &index)) {
        index = destination_index(word, &count);
        if (index < 0) return say(r, CS_USAGE, "INDEX|MAP: no destination is called %s (0 to %d)\nusage: teleport INDEX|MAP", word, count - 1);
    } else {
        destination_index("", &count);
        if (index < 0 || index >= count) return say(r, CS_USAGE, "INDEX|MAP: no destination %lld (0 to %d)\nusage: teleport INDEX|MAP", index, count - 1);
    }
    req->op = CON_OP_TELEPORT, req->n[0] = (int)index;
    return say(r, CS_PENDING, "teleport to destination %d", (int)index);
}
static ConStatus h_age(const ConCall *c, ConReply *r, ConRequest *req) {
    static const char *const names[] = {"the child", "the adult", "the other age"};
    req->op = CON_OP_AGE, req->n[0] = c->p->choice[0];
    return say(r, CS_PENDING, "switch Link to %s", names[c->p->choice[0]]);
}

/* the live file's old "!cheat N": a Debug tab action number, as the request it is (the gate has seen its class already) */
static ConStatus h_cheat(const ConCall *c, ConReply *r, ConRequest *req) {
    const ConCheat d = con_cheat_decode(c->p->ival[0]);
    if (!d.ok) return say(r, CS_USAGE, "N: no Debug tab action has the number %lld", c->p->ival[0]);
    req->op = d.op, req->n[0] = d.n0, req->n[1] = d.n1;
    return say(r, CS_PENDING, "Debug tab action %lld", c->p->ival[0]);
}

/* the host's own old lines: their effects are in other host files, as nn_hid.c called them */
static ConStatus h_bind(const ConCall *c, ConReply *r, ConRequest *req) {
    void hos_bind(int set, int button, int slot, int code);   /* host/nn_hid.c: as the Controls page binds */
    (void)req;
    hos_bind(HOS_BIND_PAD, (int)c->p->ival[0], 0, (int)c->p->ival[1]);
    return say(r, CS_OK, "bound button %d to pad input %d", (int)c->p->ival[0], (int)c->p->ival[1]);
}
static ConStatus h_prompts(const ConCall *c, ConReply *r, ConRequest *req) {
    extern volatile int hos_prompts_row;   /* host/prompts.c */
    (void)req;
    __atomic_store_n(&hos_prompts_row, (int)c->p->ival[0], __ATOMIC_RELAXED);
    return say(r, CS_OK, "button prompts row %d", (int)c->p->ival[0]);
}
static ConStatus h_shots(const ConCall *c, ConReply *r, ConRequest *req) {
    int rx_set_screenshot_ms(int64_t ms);   /* 1 when the renderer takes timed pictures (the WebGPU renderer's), 0 when it has none: host/posix/linux_stubs.c, host/rx_nowgpu.c */
    (void)req;
    if (!rx_set_screenshot_ms((int64_t)c->p->ival[0]))
        return say(r, CS_UNAVAILABLE, "no effect: this renderer takes no timed pictures; RX_VK_SHOTS (with RX_VK_SHOT_EVERY) sets pictures when the game starts");
    return say(r, CS_OK, "a picture every %lld ms", c->p->ival[0]);
}
static ConStatus h_rdoc(const ConCall *c, ConReply *r, ConRequest *req) {
    void rx_request_rdoc_capture(int frames);
    const int frames = c->line->argc ? (int)c->p->ival[0] : 0;
    (void)req;
    rx_request_rdoc_capture(frames);
    return say(r, CS_OK, "capture of %d frames requested", frames);
}
static ConStatus h_dump(const ConCall *c, ConReply *r, ConRequest *req) {
    void rx_request_frame_dump(void);
    (void)c, (void)req;
    rx_request_frame_dump();
    return say(r, CS_OK, "frame dump requested");
}
static ConStatus h_synclog(const ConCall *c, ConReply *r, ConRequest *req) {
    extern volatile int hos_nvn_sync_log_on;   /* host/nvn_native.c */
    (void)c, (void)req;
    hos_nvn_sync_log_on = 1;
    return say(r, CS_OK, "NVN sync log on");
}
static ConStatus h_flasharm(const ConCall *c, ConReply *r, ConRequest *req) {
    void rx_flash_dark_arm(void);
    (void)c, (void)req;
    rx_flash_dark_arm();
    return say(r, CS_OK, "flash dump armed");
}

static const struct { const char *id; ConHandler fn; } handlers[] = {
    {"help", h_help}, {"pos.get", h_pos_get}, {"pos.set", h_pos}, {"mark", h_mark}, {"return", h_return}, {"teleport.list", h_teleport_list},
    {"teleport.go", h_teleport}, {"age.get", h_age_get}, {"age.set", h_age}, {"time.get", h_time_get}, {"time.set", h_time_set},
    {"give", h_give}, {"take", h_take}, {"items", h_items}, {"status", h_status},
    {"cheat", h_cheat}, {"bind", h_bind}, {"prompts", h_prompts}, {"shots", h_shots}, {"rdoc", h_rdoc}, {"dump", h_dump},
    {"synclog", h_synclog}, {"flasharm", h_flasharm},
};

const char *hos_console_handler_id(int i) { return i >= 0 && i < (int)(sizeof handlers / sizeof handlers[0]) ? handlers[i].id : NULL; }

static ConHandler handler_for(const char *id) {
    for (size_t i = 0; i < sizeof handlers / sizeof handlers[0]; i++)
        if (!strcmp(handlers[i].id, id)) return handlers[i].fn;
    return NULL;
}

/* ---- running a line ---- */

static int room_override(void) {
    const char *e = getenv("HOS_CONSOLE_ROOM");   /* (the environment only: host/hos_main.c keeps it out of longshot_env.txt) */
    return e && con_name_eq(e, "allow");
}

ConStatus hos_console_run(ConDoor door, int door_id, int debug_tools, const char *line, ConReply *reply, int *ticket) {
    int n, row, t, cls = -1, queued = 0;
    const ConCommand *rows = con_commands(&n);
    ConLine ln;
    ConParsed p;
    ConStatus st = CS_FAILED;
    char shown[208], why[CON_TEXT_MAX];
    const char *gate_why = "";
    ConCall call;
    if (ticket) *ticket = 0;
    memset(reply, 0, sizeof *reply);
    hos_console_poll();
    clean_line(line, shown, sizeof shown);
    t = con_tokenize(line, &ln);
    if (t == CT_EMPTY) return reply->status = CS_OK;
    if (t != CT_OK) {
        st = say(reply, t == CT_BAD_NAME ? CS_UNKNOWN : CS_USAGE, "%s", con_tokenize_error(t));
        goto out;
    }
    row = con_find(rows, n, &ln, &p, why, sizeof why);
    if (row == -1) {
        st = say(reply, CS_UNKNOWN, "no command %s: help lists them", ln.name);
        goto out;
    }
    if (row == -2) {
        st = say(reply, CS_USAGE, "%s", why);
        if (door == CON_DOOR_LIVE && !strcmp(ln.name, "pos"))   /* (the line #1351's "!pos" logged: the test player reads it) */
            hos_log("hid: !pos takes exactly X Y Z (three finite numbers, metres): line ignored");
        goto out;
    }
    {
        ConCommand effective = rows[row];   /* (the gate sees an old "!cheat N" as the command N stands for) */
        cls = rows[row].cls;
        if (!strcmp(rows[row].id, "cheat")) {
            const ConCheat d = con_cheat_decode(p.ival[0]);
            if (!d.ok) {
                st = say(reply, CS_USAGE, "N: no Debug tab action has the number %lld\nusage: cheat N", p.ival[0]);
                goto out;
            }
            effective.cls = d.cls, effective.room_why = d.why, effective.journey = d.journey;
            cls = d.cls;
        }
        memset(&call.env, 0, sizeof call.env);
        call.env.door = door, call.env.debug_tools = debug_tools, call.env.room = hos_console_room(), call.env.room_override = room_override();
        st = con_gate(&effective, &call.env, &gate_why);
        if (st != CS_OK) {
            say(reply, st, "%s", gate_why);
            goto out;
        }
    }
    {
        const ConHandler fn = handler_for(rows[row].id);
        ConRequest req;
        memset(&req, 0, sizeof req);
        call.row = &rows[row], call.line = &ln, call.p = &p;
        if (!fn) {
            st = say(reply, CS_FAILED, "no handler for %s", rows[row].id);
            goto out;
        }
        st = fn(&call, reply, &req);
        if (st == CS_PENDING) {
            if (req.op == CON_OP_NONE) {
                st = say(reply, CS_FAILED, "the command named nothing to do");
            } else if (!enqueue(&req, door, door_id, door != CON_DOOR_BRIDGE, shown, &t)) {
                st = say(reply, CS_REFUSED, "busy: %d requests are waiting for Link's update", CON_SLOTS);
            } else {
                if (ticket) *ticket = t;
                queued = 1;
            }
        }
    }
out:
    reply->status = st;
    if (!queued && (door != CON_DOOR_BRIDGE || cls != CON_READ)) log_reply(door, door_id, shown, st, reply->text);
    return st;
}

void hos_console_live(const char *line) {
    ConReply reply;
    hos_console_run(CON_DOOR_LIVE, 0, 0, line, &reply, NULL);
}
