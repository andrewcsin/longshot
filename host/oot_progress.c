/* (longshot) The Debug tools' Progress editor, the game side (oot_progress.h): the game's progress flags read for the menu and
   changed for it, at Link's update, through the game's own setters.

   The flag database is the game's GameDataMgr ([[0x84c9e180]], as host/hos_main.c's debug tools reach it; its layout is
   written in host/oot_coop.c's header and in docs/oot/game-data.md of the function map). Typed containers of 0x60 bytes from
   mgr+8, of which this file reads three: Bool at +0x008, Int at +0x0c8, Enum at +0x248. A container holds its entry count
   (+0x08), its entries (+0x10), an open-addressing table of {u32 hash, u32 entry} slots probed from hash % capacity (+0x18,
   capacity +0x24) and a ring of pending sets (+0x28 capacity, +0x30 slots, +0x38 a word whose bits 0-19 count the slots
   taken). A Bool entry is 0x18 bytes with its live value at +0x16, an Int entry 0x28 and an Enum entry 0x38 with theirs
   (a u32) at +0x1c. The 64-bit key container at mgr+0xc58 holds its record count (+0x00), the records (+0x08: 16 bytes,
   {u64 key, u32 file mask, u8 live at +0xc, ...}, sorted ascending as unsigned numbers), a ring of 8-byte slots (capacity
   +0x10, slots +0x18, word +0x20). Flags are named by the 32-bit MurmurHash3 of their names, keys by a placement's id: no name
   or id of the game is in this file, the menu's catalogue makes them from the player's own game files.

   Reads run on the caller's thread (the menu's) straight from guest memory, as the co-op branch's present-thread reads do:
   no guest context, every pointer the game holds checked to lie in the guest window before it is read (pg_ok). Writes run
   only at Link's update, one at a time, through SetBool (f_806a2b20), SetInt (f_80183b70), SetEnum (f_80400980) and SetKey64
   (f_83781720), which queue the change on the container's ring for the game's per-frame applier: never a direct write of a
   table. The game ends when a ring is full, so a setter is called only while its ring has room (pg_ring_room) and else the
   batch waits for the next update.

   A batch (MKWVK_PROGRESS_MAX_OPS changes at most) is kept whole in one slot, behind a lock the menu's thread and Link's update
   share; the lock is never held across a call into the game. Link's update takes at most 32 changes of it, in order. A change
   that cannot be made now (a ring full, the pouch not ready, a map change that cannot start) is asked again at the next update,
   and the batch stops, state 2, after 120 updates without progress; a flag the game has none of is skipped. Link is not updated
   while a map loads, in a menu or at the title: a batch is never carried across 5 s without his updates (it would reach another
   save), and none is taken while he is not being updated. HOS_OOT_TRACE_PROGRESS=1 logs one line for each change (flags by their
   hash); the batch's own lines are few and rate-limited. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "oot_progress.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define PG_GAMEDATA_SLOT 0x84c9e180ULL   /* GameDataMgr's holder (host/hos_main.c OOT_GAMEDATA_SLOT), dereferenced twice */
#define PG_POUCH_SLOT 0x84e98e28ULL      /* the pouch manager's holder (host/hos_main.c oot_pouch_count), dereferenced once */
#define PG_SET_BOOL_FN 0x806a2b20ULL     /* SetBool(mgr, value, hash) */
#define PG_SET_INT_FN 0x80183b70ULL      /* SetInt(mgr, value, hash) */
#define PG_SET_ENUM_FN 0x80400980ULL     /* SetEnum(mgr, the enumerator's name hash, flag hash) */
#define PG_SET_KEY_FN 0x83781720ULL      /* SetKey64(mgr, value, key) */

enum {
    PG_C_BOOL = 0x008, PG_C_INT = 0x0c8, PG_C_ENUM = 0x248, PG_C_KEYS = 0xc58, PG_MGR_SIZE = 0xd38,
    PG_CN_COUNT = 0x08, PG_CN_ENTRIES = 0x10, PG_CN_TABLE = 0x18, PG_CN_CAP = 0x24,
    PG_BOOL_SIZE = 0x18, PG_INT_SIZE = 0x28, PG_ENUM_SIZE = 0x38, PG_BOOL_LIVE = 0x16, PG_WORD_LIVE = 0x1c,
    PG_KEY_COUNT = 0x00, PG_KEY_RECORDS = 0x08, PG_KEY_SIZE = 16, PG_KEY_LIVE = 0x0c,
    PG_RING_MAX = 0xFFFFF,        /* the most slots a ring can have: its word counts the slots taken in 20 bits */
    PG_PER_UPDATE = 32,           /* changes made at one update of Link's */
    PG_GIVE_UP = 120,             /* updates without progress after which a batch stops */
    PG_SAY_LINES = 30,            /* log lines a window lets through (the batch's trace excepted) */
};
#define PG_STALE_NS 5000000000LL   /* Link not updated for this long: a load, a menu, the title */
#define PG_SAY_WINDOW_NS 10000000000LL

/* a flag type kept in one of the typed containers: where, how big its entries are, where the live value lies and how wide it
   is, the setter and the ring */
typedef struct { unsigned cap, slots, word, size; } PgRing;
typedef struct {
    unsigned container, stride, live, live_bytes;
    uint64_t setter;
    const PgRing *ring;
    const char *name;
} PgType;
static const PgRing pg_ring_bool = {0x28, 0x30, 0x38, 8}, pg_ring_int = {0x28, 0x30, 0x38, 12},
                    pg_ring_enum = {0x28, 0x30, 0x38, 8}, pg_ring_key = {0x10, 0x18, 0x20, 8};
static const PgType pg_types[] = {
    [MKWVK_FLAG_BOOL] = {PG_C_BOOL, PG_BOOL_SIZE, PG_BOOL_LIVE, 1, PG_SET_BOOL_FN, &pg_ring_bool, "Bool"},
    [MKWVK_FLAG_INT] = {PG_C_INT, PG_INT_SIZE, PG_WORD_LIVE, 4, PG_SET_INT_FN, &pg_ring_int, "Int"},
    [MKWVK_FLAG_KEY64] = {PG_C_KEYS, PG_KEY_SIZE, PG_KEY_LIVE, 1, PG_SET_KEY_FN, &pg_ring_key, "key"},
    [MKWVK_FLAG_ENUM] = {PG_C_ENUM, PG_ENUM_SIZE, PG_WORD_LIVE, 4, PG_SET_ENUM_FN, &pg_ring_enum, "Enum"},
};

/* ---- reading the game's memory (a pointer the game holds is read only inside the guest window, above its first MB) */

static int pg_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static int pg_rd8(uint64_t a, uint8_t *v) {
    const void *p = a >= 0x100000 ? hos_guest_range(a, 1) : NULL;
    return p && (memcpy(v, p, 1), 1);
}
static int pg_rd32(uint64_t a, uint32_t *v) {
    const void *p = a >= 0x100000 ? hos_guest_range(a, 4) : NULL;
    return p && (memcpy(v, p, 4), 1);
}
static int pg_rd64(uint64_t a, uint64_t *v) {
    const void *p = a >= 0x100000 ? hos_guest_range(a, 8) : NULL;
    return p && (memcpy(v, p, 8), 1);
}

/* the game's data manager, 0 when it is not there */
static uint64_t pg_manager(void) {
    uint64_t holder, mgr;
    if (!pg_rd64(PG_GAMEDATA_SLOT, &holder) || !pg_rd64(holder, &mgr) || !pg_ok(mgr, PG_MGR_SIZE)) return 0;
    return mgr;
}

/* Whether a save is loaded, and its data manager. The same test as oot_inventory_refresh's, without a guest call (this runs on
   the menu's thread, where there is no guest context): the pouch manager is there. oot_pouch_count answers -1 while
   [0x84e98e28] is 0, and the first item's count being -1 is what the inventory takes for "no save loaded"; the game makes the
   pouch with a save's data, and the data manager alone is there from the title on. */
static int pg_loaded(uint64_t *mgr) {
    uint64_t pouch;
    *mgr = pg_manager();
    return *mgr && pg_rd64(PG_POUCH_SLOT, &pouch) && pg_ok(pouch, 8);
}

/* The entry of hash in the typed container of t, its guest address, 0 when absent (or when the container does not read as one) */
static uint64_t pg_entry_of(uint64_t mgr, const PgType *t, uint32_t hash) {
    const uint64_t k = mgr + t->container;
    uint64_t table, entries;
    uint32_t cap, count;
    if (!hash || !pg_rd64(k + PG_CN_TABLE, &table) || !pg_rd64(k + PG_CN_ENTRIES, &entries) || !pg_rd32(k + PG_CN_CAP, &cap) ||
        !pg_rd32(k + PG_CN_COUNT, &count) || !cap || !count || !pg_ok(table, 8ull * cap) || !pg_ok(entries, (uint64_t)count * t->stride))
        return 0;
    for (uint32_t i = hash % cap, n = 0; n < cap; n++, i = i + 1 == cap ? 0 : i + 1) {
        uint32_t h, index;
        if (!pg_rd32(table + 8ull * i, &h)) return 0;
        if (h == hash) return pg_rd32(table + 8ull * i + 4, &index) && index < count ? entries + (uint64_t)index * t->stride : 0;
        if (!h) return 0;
    }
    return 0;
}

/* The record of key in the key container, its guest address, 0 when absent: a binary search of the records, sorted ascending as
   unsigned numbers (a key can have its top bit set) */
static uint64_t pg_key_record(uint64_t mgr, uint64_t key) {
    const uint64_t k = mgr + PG_C_KEYS;
    uint64_t records;
    uint32_t count;
    if (!key || !pg_rd32(k + PG_KEY_COUNT, &count) || !pg_rd64(k + PG_KEY_RECORDS, &records) || !count ||
        !pg_ok(records, (uint64_t)count * PG_KEY_SIZE))
        return 0;
    for (uint32_t lo = 0, hi = count; lo < hi;) {
        const uint32_t mid = lo + (hi - lo) / 2;
        uint64_t found;
        if (!pg_rd64(records + (uint64_t)mid * PG_KEY_SIZE, &found)) return 0;
        if (found == key) return records + (uint64_t)mid * PG_KEY_SIZE;
        if (found < key) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

/* Room in a container's ring of pending sets for one more of ours (k: the container's base). The game takes a set by a slot of
   that ring and ends the game when the ring is full, or when its drain empties the ring between a setter's taking a slot and
   its finishing (the ring word: bits 0-19 the slots taken, 20-27 finished, 28-31 the round); so sets of ours are made only
   while the slots taken stay under half of the ring, which leaves the game's own sets in the same frame their room. A ring that
   does not read as such (no capacity, a capacity beyond what a ring holds, slots outside the guest, more taken than there are)
   has none: the set waits. */
static int pg_ring_room(uint64_t k, const PgRing *r) {
    uint32_t cap, word;
    uint64_t slots;
    if (!pg_rd32(k + r->cap, &cap) || !pg_rd32(k + r->word, &word) || !pg_rd64(k + r->slots, &slots)) return 0;
    const uint32_t taken = word & PG_RING_MAX;
    return cap && cap <= PG_RING_MAX && taken <= cap && taken < cap / 2 && pg_ok(slots, (uint64_t)cap * r->size);
}

/* The live value of one flag as MkwVkHost's progress_read gives it */
static int32_t pg_read_one(uint64_t mgr, const MkwVkFlag *f) {
    if (f->type > MKWVK_FLAG_ENUM) return MKWVK_FLAG_NONE;
    const PgType *t = &pg_types[f->type];
    uint8_t byte;
    uint32_t word;
    if (f->type == MKWVK_FLAG_KEY64) {
        const uint64_t record = pg_key_record(mgr, f->key);
        return record && pg_rd8(record + t->live, &byte) ? byte & 1 : MKWVK_FLAG_NONE;
    }
    const uint64_t entry = f->key > UINT32_MAX ? 0 : pg_entry_of(mgr, t, (uint32_t)f->key);
    if (!entry) return MKWVK_FLAG_NONE;
    if (t->live_bytes == 1) return pg_rd8(entry + t->live, &byte) ? byte & 1 : MKWVK_FLAG_NONE;
    return pg_rd32(entry + t->live, &word) ? (int32_t)word : MKWVK_FLAG_NONE;   /* (an Enum: the hash of its enumerator's name) */
}

int hos_oot_progress_read(const MkwVkFlag *flags, int n, int32_t *values) {
    uint64_t mgr = 0;
    if (n < 0 || (n && (!flags || !values)) || !pg_loaded(&mgr)) return -1;
    for (int i = 0; i < n; i++) values[i] = pg_read_one(mgr, &flags[i]);
    return n;
}

/* ---- the log: a line for a batch when it is queued, waits and ends, in a window that lets 30 through and says how many it left out */

static SRWLOCK pg_say_lock = SRWLOCK_INIT;
static int64_t pg_say_window;
static int pg_say_count, pg_say_left_out;
static int pg_say_ok(void) {
    const int64_t now = hos_now_ns();
    int left = 0, ok;
    AcquireSRWLockExclusive(&pg_say_lock);
    if (now - pg_say_window >= PG_SAY_WINDOW_NS || now < pg_say_window) {
        left = pg_say_left_out;
        pg_say_window = now, pg_say_count = pg_say_left_out = 0;
    }
    ok = pg_say_count < PG_SAY_LINES;
    if (ok) pg_say_count++;
    else pg_say_left_out++;
    ReleaseSRWLockExclusive(&pg_say_lock);
    if (left) hos_log("progress: %d log lines left out", left);
    return ok;
}
#define PG_SAY(...) do { if (pg_say_ok()) hos_log(__VA_ARGS__); } while (0)

/* ---- the batch: one slot, behind a lock the menu's thread (apply, state) and Link's update share */

enum { PG_WAITING, PG_DONE, PG_STOPPED };
enum { PG_CLASS_BOOL, PG_CLASS_INT, PG_CLASS_KEY, PG_CLASS_ENUM, PG_CLASS_POUCH, PG_CLASS_TRAVEL, PG_CLASSES };   /* (MKWVK_FLAG_* order) */
static SRWLOCK pg_lock = SRWLOCK_INIT;
static struct {
    int pending;         /* a batch is waiting for Link's updates (atomic: read without the lock first) */
    int ticket;          /* the last batch's; the counter, which wraps past INT_MAX to 1 */
    int state;           /* the last batch's: PG_WAITING, PG_DONE, PG_STOPPED */
    int n, next;         /* its changes, how many are made or skipped */
    int applied, skipped, waited, trace;   /* of them made, skipped; updates without progress; the trace switch when it was queued */
    const char *said;    /* the reason it was last said to wait for */
    int64_t last_update; /* when Link was last updated (atomic) */
    MkwVkProgressOp ops[MKWVK_PROGRESS_MAX_OPS];
} progress;

typedef struct { int ticket, next, n, applied, skipped; } PgEnd;
/* the batch ended: its numbers for the log, which is written after the lock is let go (pg_lock held) */
static void pg_end_locked(int state, PgEnd *e) {
    e->ticket = progress.ticket, e->next = progress.next, e->n = progress.n, e->applied = progress.applied, e->skipped = progress.skipped;
    progress.state = state;
    __atomic_store_n(&progress.pending, 0, __ATOMIC_RELEASE);
}
static void pg_say_end(const PgEnd *e, int state, const char *why) {
    if (state == PG_DONE)
        PG_SAY("progress: batch %d done: %d changes, %d made, %d skipped (the game has no such flag)", e->ticket, e->n, e->applied, e->skipped);
    else
        PG_SAY("progress: batch %d stopped at change %d of %d (%d made, %d skipped): %s", e->ticket, e->next, e->n, e->applied, e->skipped, why);
}
static const char pg_gap_why[] = "Link was not updated for 5 s (a load, a menu or the title)";

/* A name of letters, digits and underscores at text, ended inside room bytes: its length, 0 when it is empty, has any other
   character or has no end (the pouch's calls read it as a C string of fewer than 0x60 bytes) */
static size_t pg_name(const char *text, size_t room) {
    size_t i = 0;
    for (; i < room && text[i]; i++) {
        const char ch = text[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return 0;
    }
    return i < room ? i : 0;
}

/* Why a change can never be made, whatever the game holds (NULL: it can). The game's own state (a flag it has none of) is
   not asked here: that is a skip at the update */
static const char *pg_fault(const MkwVkProgressOp *op) {
    switch (op->op) {
    case MKWVK_PROGRESS_SET:
        if (op->flag.type > MKWVK_FLAG_ENUM) return "a flag of a type the host does not know";
        if ((op->flag.type == MKWVK_FLAG_BOOL || op->flag.type == MKWVK_FLAG_KEY64) && (op->value & ~1)) return "a Bool or key set to something but 0 or 1";
        return NULL;
    case MKWVK_PROGRESS_POUCH:
        if (!op->value) return "a pouch change of 0";
        return pg_name(op->text, sizeof op->text) ? NULL : "a pouch name that is not letters, digits and underscores";
    case MKWVK_PROGRESS_TRAVEL: {
        const size_t area = pg_name(op->text, sizeof op->text);
        return area && pg_name(op->text + area + 1, sizeof op->text - area - 1) ? NULL : "a travel that does not name an area and a start";
    }
    }
    return "a change the host does not know";
}
static int pg_class(const MkwVkProgressOp *op) {
    return op->op == MKWVK_PROGRESS_SET ? (op->flag.type == MKWVK_FLAG_BOOL ? PG_CLASS_BOOL : op->flag.type == MKWVK_FLAG_INT ? PG_CLASS_INT :
            op->flag.type == MKWVK_FLAG_KEY64 ? PG_CLASS_KEY : PG_CLASS_ENUM) : op->op == MKWVK_PROGRESS_POUCH ? PG_CLASS_POUCH : PG_CLASS_TRAVEL;
}

int hos_oot_progress_apply(const MkwVkProgressOp *ops, int n) {
    if (!ops || n <= 0 || n > MKWVK_PROGRESS_MAX_OPS) {
        PG_SAY("progress: batch refused: %d changes (1 to %d are taken)", n, (int)MKWVK_PROGRESS_MAX_OPS);
        return 0;
    }
    int counts[PG_CLASSES] = {0};
    for (int i = 0; i < n; i++) {
        const char *fault = pg_fault(&ops[i]);
        if (fault) {
            PG_SAY("progress: batch refused: change %d is %s", i, fault);
            return 0;
        }
        counts[pg_class(&ops[i])]++;
    }
    uint64_t mgr = 0;
    if (!pg_loaded(&mgr)) {
        PG_SAY("progress: batch refused: no save is loaded");
        return 0;
    }
    const int64_t now = hos_now_ns();
    if (now - __atomic_load_n(&progress.last_update, __ATOMIC_RELAXED) > PG_STALE_NS) {
        PG_SAY("progress: batch refused: Link is not being updated (a load, a menu or the title)");
        return 0;
    }
    PgEnd end = {0};
    int stopped = 0, ticket = 0;
    AcquireSRWLockExclusive(&pg_lock);
    if (progress.pending && now - __atomic_load_n(&progress.last_update, __ATOMIC_RELAXED) > PG_STALE_NS) {
        pg_end_locked(PG_STOPPED, &end);
        stopped = 1;
    }
    if (!progress.pending) {
        memcpy(progress.ops, ops, (size_t)n * sizeof ops[0]);
        progress.ticket = progress.ticket >= INT_MAX ? 1 : progress.ticket + 1;
        progress.state = PG_WAITING, progress.n = n, progress.next = progress.applied = progress.skipped = progress.waited = 0;
        progress.said = NULL, progress.trace = env_on("HOS_OOT_TRACE_PROGRESS");
        ticket = progress.ticket;
        __atomic_store_n(&progress.pending, 1, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&pg_lock);
    if (stopped) pg_say_end(&end, PG_STOPPED, pg_gap_why);
    if (!ticket) {
        PG_SAY("progress: batch refused: an earlier batch is still waiting");
        return 0;
    }
    PG_SAY("progress: batch %d queued: %d changes (%d Bool, %d Int, %d key, %d Enum, %d pouch, %d travel)", ticket, n, counts[PG_CLASS_BOOL],
           counts[PG_CLASS_INT], counts[PG_CLASS_KEY], counts[PG_CLASS_ENUM], counts[PG_CLASS_POUCH], counts[PG_CLASS_TRAVEL]);
    return ticket;
}

int hos_oot_progress_state(int ticket) {
    const int64_t now = hos_now_ns();
    PgEnd end = {0};
    int stopped = 0, state;
    AcquireSRWLockExclusive(&pg_lock);
    if (progress.pending && now - __atomic_load_n(&progress.last_update, __ATOMIC_RELAXED) > PG_STALE_NS) {
        pg_end_locked(PG_STOPPED, &end);   /* (nobody is updating Link: the batch would wait for another save) */
        stopped = 1;
    }
    state = ticket > 0 && ticket == progress.ticket ? progress.state : -1;
    ReleaseSRWLockExclusive(&pg_lock);
    if (stopped) pg_say_end(&end, PG_STOPPED, pg_gap_why);
    return state;
}

/* ---- Link's update */

enum { PG_OP_MADE, PG_OP_SKIPPED, PG_OP_WAIT, PG_OP_STOP };

/* One change. PG_OP_MADE or PG_OP_SKIPPED (the game has none of that flag): done with. PG_OP_WAIT: not now, why says why; asked
   again at the next update. PG_OP_STOP: the game would not take it (a setter that is not there). Never a direct write: the
   game's setter, from the registers c holds, which the caller puts back */
static int pg_run_set(Ctx *c, const MkwVkProgressOp *op, const char **why) {
    const uint64_t mgr = pg_manager();
    if (!mgr) return *why = "the game's data manager is not there", PG_OP_WAIT;
    const MkwVkFlag *f = &op->flag;
    const PgType *t = &pg_types[f->type];
    if (f->type == MKWVK_FLAG_KEY64 ? !pg_key_record(mgr, f->key) : (f->key > UINT32_MAX || !pg_entry_of(mgr, t, (uint32_t)f->key)))
        return PG_OP_SKIPPED;
    A64Fn set = a64_lookup(t->setter);
    if (!set) return *why = "the game's setter was not found", PG_OP_STOP;
    if (!pg_ring_room(mgr + t->container, t->ring)) return *why = "a ring of the game is full", PG_OP_WAIT;
    c->x[0] = mgr, c->x[1] = (uint64_t)(uint32_t)op->value, c->x[2] = f->key;
    set(c);
    return PG_OP_MADE;
}

static int pg_run_op(Ctx *c, uint64_t actor, const MkwVkProgressOp *op, const OotProgressHooks *game, const char **why) {
    switch (op->op) {
    case MKWVK_PROGRESS_SET:
        return pg_run_set(c, op, why);
    case MKWVK_PROGRESS_POUCH:
        if (game->pouch(c, op->text, op->value) >= 0) return PG_OP_MADE;
        return *why = "the pouch is not ready", PG_OP_WAIT;
    default: {
        const size_t area = pg_name(op->text, sizeof op->text);
        if (game->travel(c, actor, op->text, op->text + area + 1, "Dm_SY_BancChangeArrive")) return PG_OP_MADE;
        return *why = "a map change cannot start (an event is playing, a map is loading or the last teleport is less than 8 s old)", PG_OP_WAIT;
    }
    }
}

/* the trace's line for a change: its kind and key (a flag by its hash), value and what came of it */
static void pg_trace(int index, int total, int ticket, const MkwVkProgressOp *op, int result, const char *why) {
    static const char *const answers[] = {"made", "skipped (the game has no such flag)", "waits", "stops"};
    char what[160];
    if (op->op == MKWVK_PROGRESS_SET)
        snprintf(what, sizeof what, "set %s %llx = %d", pg_types[op->flag.type].name, (unsigned long long)op->flag.key, (int)op->value);
    else if (op->op == MKWVK_PROGRESS_POUCH)
        snprintf(what, sizeof what, "pouch %s %+d", op->text, (int)op->value);
    else
        snprintf(what, sizeof what, "travel to %s at %s", op->text, op->text + strlen(op->text) + 1);
    hos_log("progress: op %d of %d (batch %d): %s: %s%s%s", index + 1, total, ticket, what, answers[result], result >= PG_OP_WAIT ? ": " : "",
            result >= PG_OP_WAIT ? why : "");
}

void hos_oot_progress_update(Ctx *c, uint64_t actor, int64_t now, const OotProgressHooks *game) {
    const int64_t before = __atomic_exchange_n(&progress.last_update, now, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&progress.pending, __ATOMIC_ACQUIRE)) return;
    MkwVkProgressOp work[PG_PER_UPDATE];
    PgEnd end = {0};
    int ticket = 0, first = 0, total = 0, take = 0, trace = 0, stopped = 0;
    AcquireSRWLockExclusive(&pg_lock);
    if (!progress.pending) {
        ReleaseSRWLockExclusive(&pg_lock);
        return;
    }
    if (now - before > PG_STALE_NS) {   /* (a load, a menu, the title between two updates: not carried over to another save) */
        pg_end_locked(PG_STOPPED, &end);
        stopped = 1;
    } else {
        ticket = progress.ticket, first = progress.next, total = progress.n, trace = progress.trace;
        take = total - first < PG_PER_UPDATE ? total - first : PG_PER_UPDATE;
        memcpy(work, progress.ops + first, (size_t)take * sizeof work[0]);
    }
    ReleaseSRWLockExclusive(&pg_lock);
    if (stopped) {
        pg_say_end(&end, PG_STOPPED, pg_gap_why);
        return;
    }

    /* the changes, in order, until one cannot be made now (the lock is not held: these call into the game) */
    const Ctx saved = *c;
    int made = 0, skipped = 0, outcome = PG_OP_MADE;
    const char *why = "";
    for (int k = 0; k < take; k++) {
        const int result = pg_run_op(c, actor, &work[k], game, &why);
        *c = saved;
        if (trace) pg_trace(first + k, total, ticket, &work[k], result, why);
        if (result >= PG_OP_WAIT) {
            outcome = result;
            break;
        }
        if (result == PG_OP_MADE) made++;
        else skipped++;
        if (work[k].op == MKWVK_PROGRESS_TRAVEL) break;   /* (the map is changing: what follows is made at the next update) */
    }

    char reason[200] = "";
    int say_wait = 0, state = PG_WAITING, live;
    AcquireSRWLockExclusive(&pg_lock);
    live = progress.pending && progress.ticket == ticket;   /* (not ended meanwhile) */
    if (live) {
        progress.next += made + skipped, progress.applied += made, progress.skipped += skipped;
        if (made + skipped) progress.waited = 0;
        else if (outcome == PG_OP_WAIT) progress.waited++;
        if (outcome == PG_OP_WAIT && progress.said != why) progress.said = why, say_wait = 1;   /* (a wait is said once for each reason) */
        if (outcome == PG_OP_STOP) {
            snprintf(reason, sizeof reason, "%s", why);
            state = PG_STOPPED;
        } else if (progress.waited >= PG_GIVE_UP) {
            snprintf(reason, sizeof reason, "no progress for %d updates: %s", PG_GIVE_UP, why);
            state = PG_STOPPED;
        } else if (progress.next >= progress.n) {
            state = PG_DONE;
        }
        if (state != PG_WAITING) pg_end_locked(state, &end);
        else end.ticket = progress.ticket, end.next = progress.next, end.n = progress.n;
    }
    ReleaseSRWLockExclusive(&pg_lock);
    if (!live) return;
    if (say_wait && state == PG_WAITING) PG_SAY("progress: batch %d waits at change %d of %d: %s", end.ticket, end.next + 1, end.n, why);
    if (state != PG_WAITING) pg_say_end(&end, state, reason);
}
