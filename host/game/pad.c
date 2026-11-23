/* The controller between the player and the game, for mods: host/game/pad.h. The game reads the controller on several
   threads (its main thread and its job workers) while the acquire phase sets what mods want: each side copies whole records
   under a sequence count (one writer at a time; readers retry a torn copy), so no lock is taken on the game's read. The
   records' bytes are atomics, 8-byte words loaded and stored relaxed (as host/game/camera.c's), so a copy made while a
   writer writes is a torn copy, never a data race. `active` is recomputed by whoever changes what it is made of, on any
   thread, and looked at again after it is stored: a store of a value already stale (a worker's 0 after the main thread's
   press stored 1) is followed by its own fix (tests/test_game_pad_race.py). */
#include "pad.h"

#include <string.h>

int64_t hos_now_ns(void);

typedef struct {
    int replace;
    GamePad pad;
    uint32_t consume;
    int64_t at_ns;
} Set;
enum { LAST_WORDS = sizeof(GamePad) / 8, SET_WORDS = sizeof(Set) / 8, MOST_WORDS = 8 };
_Static_assert(sizeof(GamePad) % 8 == 0 && sizeof(Set) % 8 == 0, "the records are copied in 8-byte words");
_Static_assert(LAST_WORDS <= MOST_WORDS && SET_WORDS <= MOST_WORDS, "a record's copy fits its buffer");

static int active;                 /* anything watched, set or pressed: the hook does its work */
static int watching, set_any, pointer_held;
static unsigned last_seq;          /* (odd while written) */
static uint64_t last_w[LAST_WORDS];   /* a GamePad */
static int have_last;
static unsigned set_seq;
static uint64_t set_w[SET_WORDS];  /* a Set */
static int64_t press_until[GAME_PAD_BUTTONS];
static unsigned item_use; /* bit 0: custom selected; bit 1: waiting for release */

static void words_out(const uint64_t *w, void *to, int n) {
    uint64_t v[MOST_WORDS];
    for (int i = 0; i < n; i++) v[i] = __atomic_load_n(&w[i], __ATOMIC_RELAXED);
    memcpy(to, v, (size_t)n * 8);
}
static void words_in(uint64_t *w, const void *from, int n) {
    uint64_t v[MOST_WORDS];
    memcpy(v, from, (size_t)n * 8);
    for (int i = 0; i < n; i++) __atomic_store_n(&w[i], v[i], __ATOMIC_RELAXED);
}

/* (any thread: atomics only, in one order across threads) what active is made of, now */
static int active_now(void) {
    int on = __atomic_load_n(&watching, __ATOMIC_SEQ_CST) || __atomic_load_n(&set_any, __ATOMIC_SEQ_CST) ||
        __atomic_load_n(&item_use, __ATOMIC_SEQ_CST);
    for (int i = 0; i < GAME_PAD_BUTTONS && !on; i++) on = __atomic_load_n(&press_until[i], __ATOMIC_SEQ_CST) != 0;
    return on;
}
/* (any thread) active stored, and stored again while what it is made of changed meanwhile: the last store of all is then
   one made after the last change, whichever thread made it */
static void update_active(void) {
    for (int on = active_now();;) {
        __atomic_store_n(&active, on, __ATOMIC_SEQ_CST);
        const int again = active_now();
        if (again == on) return;
        on = again;
    }
}

/* A concurrent aggregate refresh may have sampled before custom selection.
   Read the equipment guard directly so that stale aggregate cannot bypass it. */
int game_pad_active(void) {
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE) || __atomic_load_n(&item_use, __ATOMIC_ACQUIRE);
}

void game_pad_item_use(int custom) {
    __atomic_store_n(&item_use, custom ? 1u : 2u, __ATOMIC_RELEASE);
    update_active();
}

void game_pad_watch(int on) {
    __atomic_store_n(&watching, on != 0, __ATOMIC_SEQ_CST);
    if (!on) __atomic_store_n(&have_last, 0, __ATOMIC_RELAXED);
    update_active();
}

int game_pad_last(GamePad *out) {
    for (int tries = 0; tries < 64; tries++) {
        const unsigned a = __atomic_load_n(&last_seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        GamePad copy;
        words_out(last_w, &copy, LAST_WORDS);
        const int have = __atomic_load_n(&have_last, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&last_seq, __ATOMIC_RELAXED) != a) continue;
        if (!have) return 0;
        *out = copy;
        return 1;
    }
    return -1;
}

void game_pad_set(int replace, const GamePad *pad, uint32_t consume) {
    Set s;   /* (the main thread is its one writer: the words it had, then the changes) */
    words_out(set_w, &s, SET_WORDS);
    s.replace = replace != 0;
    if (replace && pad) s.pad = *pad;
    s.consume = consume;
    s.at_ns = hos_now_ns();
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_ACQ_REL);
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* (the odd count before any of the words written after it) */
    words_in(set_w, &s, SET_WORDS);
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&set_any, replace || consume, __ATOMIC_SEQ_CST);
    update_active();
}

void game_pad_press(int button, int64_t until_ns) {
    if (button < 0 || button >= GAME_PAD_BUTTONS) return;
    int64_t was = __atomic_load_n(&press_until[button], __ATOMIC_RELAXED);
    while (was < until_ns &&
           !__atomic_compare_exchange_n(&press_until[button], &was, until_ns, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
    }
    update_active();
}

void game_pad_press_set(int button, int64_t until_ns) {
    if (button < 0 || button >= GAME_PAD_BUTTONS) return;
    __atomic_store_n(&press_until[button], until_ns > 0 ? until_ns : 0, __ATOMIC_SEQ_CST);
    update_active();
}

void game_pointer_hold(int on) { __atomic_store_n(&pointer_held, on != 0, __ATOMIC_RELAXED); }
int game_pointer_held(void) { return __atomic_load_n(&pointer_held, __ATOMIC_RELAXED); }

void game_pad_hook(int connected, uint64_t *buttons, int32_t stick[4]) {
    if (!game_pad_active()) return;
    const uint64_t raw_buttons = *buttons;
    if (__atomic_load_n(&watching, __ATOMIC_RELAXED)) {
        /* (several threads may read at once: the one that gets the odd count writes, the others skip this record) */
        unsigned s = __atomic_load_n(&last_seq, __ATOMIC_RELAXED);
        if (!(s & 1u) && __atomic_compare_exchange_n(&last_seq, &s, s + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            __atomic_thread_fence(__ATOMIC_RELEASE);   /* (the odd count before any of the words written after it) */
            GamePad rec;
            memset(&rec, 0, sizeof rec);
            rec.connected = connected;
            rec.buttons = (uint32_t)(*buttons & 0xffffu);
            memcpy(rec.stick, stick, sizeof rec.stick);
            words_in(last_w, &rec, LAST_WORDS);
            __atomic_store_n(&have_last, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&last_seq, s + 2u, __ATOMIC_RELEASE);
        }
    }
    if (!connected) return;
    const int64_t now = hos_now_ns();
    if (__atomic_load_n(&set_any, __ATOMIC_RELAXED))
        for (int tries = 0; tries < 64; tries++) {
            const unsigned a = __atomic_load_n(&set_seq, __ATOMIC_ACQUIRE);
            if (a & 1u) continue;
            Set cur;
            words_out(set_w, &cur, SET_WORDS);
            const int replace = cur.replace;
            const GamePad pad = cur.pad;
            const uint32_t consume = cur.consume;
            const int64_t at = cur.at_ns;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&set_seq, __ATOMIC_RELAXED) != a) continue;
            if (now - at > GAME_PAD_SET_LIVE_NS) break;   /* (lapsed: the acquire phase no longer runs) */
            if (replace) {
                *buttons = (*buttons & ~(uint64_t)0xffffu) | pad.buttons;
                memcpy(stick, pad.stick, sizeof pad.stick);
            }
            *buttons &= ~(uint64_t)consume;
            break;
        }
    for (int i = 0; i < GAME_PAD_BUTTONS; i++) {
        int64_t until = __atomic_load_n(&press_until[i], __ATOMIC_RELAXED);
        if (!until) continue;
        if (now < until) *buttons |= 1ull << i;
        else if (__atomic_compare_exchange_n(&press_until[i], &until, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
            update_active();   /* (the last press gone: the hook is one load again) */
    }
    unsigned use = __atomic_load_n(&item_use, __ATOMIC_ACQUIRE);
    if (use) {
        const uint64_t triggers = (1ull << 8) | (1ull << 9);
        const int released = !((raw_buttons | *buttons) & triggers);
        *buttons &= ~triggers;
        if (use == 2 && released &&
            __atomic_compare_exchange_n(&item_use, &use, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            update_active();
    }
}

int game_pad_key_vk(const char *name) {
    static const struct { const char *name; int vk; } named[] = {
        {"Backspace", 0x08}, {"Tab", 0x09}, {"Enter", 0x0D}, {"Shift", 0x10}, {"Ctrl", 0x11}, {"Alt", 0x12},
        {"Space", 0x20}, {"PageUp", 0x21}, {"PageDown", 0x22}, {"End", 0x23}, {"Home", 0x24}, {"Left", 0x25},
        {"Up", 0x26}, {"Right", 0x27}, {"Down", 0x28}, {"Delete", 0x2E}, {"Num*", 0x6A}, {"Num+", 0x6B},
        {"Num-", 0x6D}, {"Num.", 0x6E}, {"Num/", 0x6F}, {"LShift", 0xA0}, {"RShift", 0xA1}, {"LCtrl", 0xA2},
        {"RCtrl", 0xA3}, {"LAlt", 0xA4}, {"RAlt", 0xA5}, {";", 0xBA}, {"=", 0xBB}, {",", 0xBC}, {"-", 0xBD},
        {".", 0xBE}, {"/", 0xBF},
    };
    if (!name || !name[0]) return 0;
    if (!name[1] && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9'))) return name[0];
    if (name[0] == 'F' && name[1] >= '1' && name[1] <= '9') {
        const int n = name[2] ? (name[2] >= '0' && name[2] <= '9' && !name[3] ? (name[1] - '0') * 10 + name[2] - '0' : 0)
                              : name[1] - '0';
        return n >= 1 && n <= 24 ? 0x6F + n : 0;
    }
    if (!strncmp(name, "Num", 3) && name[3] >= '0' && name[3] <= '9' && !name[4]) return 0x60 + name[3] - '0';
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (!strcmp(named[i].name, name)) return named[i].vk;
    return 0;
}
