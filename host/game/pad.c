/* The controller between the player and the game, for mods: host/game/pad.h. The game reads the controller on several
   threads (its main thread and its job workers) while the acquire phase sets what mods want: each side copies whole records
   under a sequence count (one writer at a time; readers retry a torn copy), so no lock is taken on the game's read. */
#include "pad.h"

#include <string.h>

int64_t hos_now_ns(void);

static int active;                 /* anything watched, set or pressed: the hook does its work */
static int watching, set_any, pointer_held;
static unsigned last_seq;          /* (odd while written) */
static GamePad last;
static int have_last;
static unsigned set_seq;
static struct {
    int replace;
    GamePad pad;
    uint32_t consume;
    int64_t at_ns;
} set;
static int64_t press_until[GAME_PAD_BUTTONS];

/* (any thread: atomics only) */
static void update_active(void) {
    int on = __atomic_load_n(&watching, __ATOMIC_RELAXED) || __atomic_load_n(&set_any, __ATOMIC_RELAXED);
    for (int i = 0; i < GAME_PAD_BUTTONS && !on; i++) on = __atomic_load_n(&press_until[i], __ATOMIC_RELAXED) != 0;
    __atomic_store_n(&active, on, __ATOMIC_RELEASE);
}

int game_pad_active(void) { return __atomic_load_n(&active, __ATOMIC_ACQUIRE); }

void game_pad_watch(int on) {
    __atomic_store_n(&watching, on != 0, __ATOMIC_RELAXED);
    if (!on) __atomic_store_n(&have_last, 0, __ATOMIC_RELAXED);
    update_active();
}

int game_pad_last(GamePad *out) {
    for (int tries = 0; tries < 64; tries++) {
        const unsigned a = __atomic_load_n(&last_seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        GamePad copy;
        memcpy(&copy, &last, sizeof copy);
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
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_ACQ_REL);
    set.replace = replace != 0;
    if (replace && pad) set.pad = *pad;
    set.consume = consume;
    set.at_ns = hos_now_ns();
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&set_any, replace || consume, __ATOMIC_RELAXED);
    update_active();
}

void game_pad_press(int button, int64_t until_ns) {
    if (button < 0 || button >= GAME_PAD_BUTTONS) return;
    int64_t was = __atomic_load_n(&press_until[button], __ATOMIC_RELAXED);
    while (was < until_ns &&
           !__atomic_compare_exchange_n(&press_until[button], &was, until_ns, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    update_active();
}

void game_pad_press_set(int button, int64_t until_ns) {
    if (button < 0 || button >= GAME_PAD_BUTTONS) return;
    __atomic_store_n(&press_until[button], until_ns > 0 ? until_ns : 0, __ATOMIC_RELAXED);
    update_active();
}

void game_pointer_hold(int on) { __atomic_store_n(&pointer_held, on != 0, __ATOMIC_RELAXED); }
int game_pointer_held(void) { return __atomic_load_n(&pointer_held, __ATOMIC_RELAXED); }

void game_pad_hook(int connected, uint64_t *buttons, int32_t stick[4]) {
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&watching, __ATOMIC_RELAXED)) {
        /* (several threads may read at once: the one that gets the odd count writes, the others skip this record) */
        unsigned s = __atomic_load_n(&last_seq, __ATOMIC_RELAXED);
        if (!(s & 1u) && __atomic_compare_exchange_n(&last_seq, &s, s + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            last.connected = connected;
            last.buttons = (uint32_t)(*buttons & 0xffffu);
            memcpy(last.stick, stick, sizeof last.stick);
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
            const int replace = set.replace;
            const GamePad pad = set.pad;
            const uint32_t consume = set.consume;
            const int64_t at = set.at_ns;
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
        else if (__atomic_compare_exchange_n(&press_until[i], &until, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            update_active();   /* (the last press gone: the hook is one load again) */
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
