/* (longshot) The minimap toggle: the Controls tab's Minimap button (Off, D-pad down) shows or hides the minimap during
   gameplay whatever the game's In-Game Interface option does with it (Normal shows it, Pro and Master do not). The choice
   it makes is kept (the ini line minimap=, no row of its own: 0 game, 1 shown, 2 hidden); with the button off the game
   decides, whatever is kept.

   The minimap is the screen MapMenu_00 (class UIMapMenuScreen, vtable 0x84c08300) in its small form: the game finds it
   through the screen manager **0x84c9e098 by the MurmurHash3 of its name (f_80b45cd0), and the pause menu's map is the same
   screen in its large form. The game's SeqOneShotOpenMapMenu writes the form at +0x2350 (IsMiniMap, 1 for the minimap) and
   +0x2354 (IsDirect), then asks the screen to open: vtable +0x28 with 3 (which only raises the request byte +0x1a5);
   closing is vtable +0x30 with -4. The screen's state is +0x1a6 (0 closed, 1 opening, 2 open, 3 closing), and +0x1a8 is
   whether it is drawn: the game's own SeqOneShotSetScreenVisible only writes that byte.
   - Hidden: while the screen is in its small form its drawn byte is 0, so it still opens and closes as the game asks and
     nothing that waits for it sees a difference; the pause menu's map (+0x2350 = 0) is never touched.
   - Shown: the drawn byte is 1 while the screen is the minimap, and when the game leaves the screen closed in gameplay (the
     Pro interface never opens it) it is opened in its small form as SeqOneShotOpenMapMenu does, once it has stayed closed
     through REOPEN_POLLS reads of gameplay without an event, so a screen the game closes on its way into a menu, a cutscene
     or a load (which stop Link's update) is not opened behind it. During an event (a cutscene or a conversation, while the
     event manager **0x84c9e090 has its +0x68) it is never opened, and one opened here is closed, as the game closes its
     interface for an event.
   - Game's own: the game decides; a drawn byte held here is handed back as 1.
   The button counts only in gameplay: while Link's movement update runs (f_804caa80, nx2/oot_patches.py patch_minimap_link)
   and no event does. There the D-pad's down is also the game's boots button, so the minimap takes a hold: a press is kept
   from the game, and held HOLD_NS it switches the minimap and the choice is kept (rx_option_set), the button kept from the
   game until it is released. Let go sooner, it was a tap: the game gets it then, held for TAP_NS over its next reads, so
   the boots change as before, a tap's length later (press_step). A menu or an event during the hold gives the press to
   the game as it is. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include <stdint.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int rx_option(int id, int otherwise);
void rx_option_set(int id, int value);
int hos_mem_region(uint64_t addr, uint64_t size);
uint64_t hos_call_guest(Ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);

#define SCREEN_MGR 0x84c9e098ull       /* main+0x4c7e098: the pointer to the UI's screen manager pointer */
#define EVENT_MGR 0x84c9e090ull        /* main+0x4c7e090: ... and to the event manager pointer */
#define SCREEN_FIND 0x80b45cd0ull      /* (manager, hash): the screen of that name cast to its class, or 0 */
#define MAP_SCREEN_HASH 0xc3332ad4u    /* MurmurHash3 of "MapMenu_00" */
#define MAP_SCREEN_CLASS 0x84c08300ull
#define LINK_CLASS 0x84b6dfc0ull
enum { SCR_REQUEST = 0x1a5, SCR_STATE = 0x1a6, SCR_VISIBLE = 0x1a8, MAP_IS_MINI = 0x2350, MAP_IS_DIRECT = 0x2354 };
enum { VT_OPEN = 0x28, VT_CLOSE = 0x30 };
enum { ST_CLOSED, ST_OPENING, ST_OPEN, ST_CLOSING };
enum { MODE_GAME, MODE_SHOWN, MODE_HIDDEN };   /* (the Minimap row's values) */
#define B_DOWN 15                      /* (host/nn_hid.c's button bits) */
#define GAMEPLAY_POLLS 8               /* a press counts while Link's update ran within this many reads */
#define REOPEN_POLLS 20                /* shown: reads of gameplay with the screen closed before it is opened */
#define HOLD_NS 250000000ll            /* a press held this long switches the minimap; a shorter one is the game's */
#define TAP_NS 100000000ll             /* a tap handed to the game: shown held this long, over several of its reads */

static volatile LONG polls = GAMEPLAY_POLLS;   /* reads since Link's last movement update (none yet: not gameplay) */
static int closed_polls, opened;

/* The button's press, read by read (hos_minimap_buttons): a hold of HOLD_NS switches the minimap, a shorter tap is handed
   to the game when it ends. Returns 1 at the read the hold switches it; *pass is whether the game sees the button held */
typedef struct { int pending, latched, last_held; int64_t since, tap_until; } Press;
static int press_step(Press *p, int held, int gameplay, int64_t now, int *pass) {
    int fire = 0;
    if (held && !p->last_held && gameplay && !p->latched) p->pending = 1, p->since = now;
    if (p->pending) {
        if (!gameplay) p->pending = 0;   /* (a menu or an event during the hold: the press is the game's from here) */
        else if (!held) p->pending = 0, p->tap_until = now + TAP_NS;   /* (a tap: the game's, now) */
        else if (now - p->since >= HOLD_NS) p->pending = 0, p->latched = 1, fire = 1;
    }
    if (!held) p->latched = 0;
    p->last_held = held;
    *pass = (held && !p->pending && !p->latched) || now < p->tap_until;
    return fire;
}
static Press press;
static uint64_t drawn_screen, ours;

static uint64_t rd64(uint64_t a) { return a && hos_mem_region(a, 8) ? G64(a) : 0; }
static uint8_t rd8(uint64_t a) { return a && hos_mem_region(a, 1) ? *(volatile uint8_t *)GP(a) : 0; }
static void wr8(uint64_t a, uint8_t v) { if (hos_mem_region(a, 1)) *(volatile uint8_t *)GP(a) = v; }

/* (nx2/oot_patches.py: the head of Link's movement update, the actor in x0) */
void hos_minimap_link(uint64_t actor) {
    if (rd64(actor) == g_module_base + LINK_CLASS) InterlockedExchange(&polls, 0);
}

static int event_running(void) {
    const uint64_t m = rd64(rd64(g_module_base + EVENT_MGR));
    return m && rd64(m + 0x68);
}

/* the minimap's screen, through the game's own lookup; 0 before the interface exists */
static uint64_t map_screen(Ctx *c) {
    const uint64_t mgr = rd64(rd64(g_module_base + SCREEN_MGR));
    if (!mgr || !rd64(mgr + 0x48)) return 0;
    const uint64_t s = hos_call_guest(c, g_module_base + SCREEN_FIND, mgr, MAP_SCREEN_HASH, 0, 0);
    return s && rd64(s) == g_module_base + MAP_SCREEN_CLASS ? s : 0;
}

/* open or opening with no close asked for, or a request to open pending */
static int screen_up(uint64_t s) {
    const int st = rd8(s + SCR_STATE), req = (int8_t)rd8(s + SCR_REQUEST);
    return req > 0 || ((st == ST_OPENING || st == ST_OPEN) && req >= 0);
}
static int minimap_seen(uint64_t s) { return s && screen_up(s) && rd8(s + MAP_IS_MINI) && rd8(s + SCR_VISIBLE); }

/* The drawn byte while held here. Handed back it is 1: not the value found when it was first written, which can be the 0
   of a screen the game had not shown yet, and would leave the pause menu's map undrawn. */
static void set_drawn(uint64_t s, uint8_t v) {
    drawn_screen = s;
    if (rd8(s + SCR_VISIBLE) != v) wr8(s + SCR_VISIBLE, v);
}
static void restore_drawn(uint64_t s) {
    if (drawn_screen && drawn_screen == s && !rd8(s + SCR_VISIBLE)) wr8(s + SCR_VISIBLE, 1);
    drawn_screen = 0;
}

/* host/nn_hid.c npad_states, the game's thread: each read of the first controller's buttons */
uint64_t hos_minimap_buttons(Ctx *c, uint64_t buttons) {
    const int button = rx_option(HOS_OPT_MINIMAP_BUTTON, 0) == 1;
    int mode = button ? rx_option(HOS_OPT_MINIMAP, MODE_GAME) : MODE_GAME;   /* (the button off: the game decides, whatever is saved) */
    const LONG n = polls;
    const int event = event_running(), gameplay = n < GAMEPLAY_POLLS && !event && !rx_option(1, 0);
    if (n <= GAMEPLAY_POLLS) InterlockedExchange(&polls, n + 1);
    uint64_t s = 0;
    int looked = 0;

    const int held = button && (buttons >> B_DOWN & 1);
    int pass = held;
    if (button && press_step(&press, held, gameplay, hos_now_ns(), &pass)) {
        if (mode == MODE_GAME) s = map_screen(c), looked = 1;
        mode = mode == MODE_SHOWN || (mode == MODE_GAME && minimap_seen(s)) ? MODE_HIDDEN : MODE_SHOWN;
        rx_option_set(HOS_OPT_MINIMAP, mode);   /* (kept in the options file as minimap=) */
        closed_polls = REOPEN_POLLS;   /* (a hold shows it at once when the screen is closed) */
    }
    if (button) buttons = pass ? buttons | (1ull << B_DOWN) : buttons & ~(1ull << B_DOWN);

    if (mode == MODE_GAME && !drawn_screen) return buttons;   /* (nothing looked up while the game decides) */
    if (!looked) s = map_screen(c);
    if (drawn_screen && s && drawn_screen != s) drawn_screen = 0;   /* (another screen: nothing of ours on it) */
    if (!s) return buttons;
    if (mode == MODE_GAME || !rd8(s + MAP_IS_MINI)) {   /* (the game's, or the pause menu's map: as the game left it) */
        restore_drawn(s);
        closed_polls = 0;
        return buttons;
    }
    if (mode == MODE_HIDDEN) {
        set_drawn(s, 0);
        closed_polls = 0;
        return buttons;
    }
    set_drawn(s, 1);
    if (screen_up(s)) {
        closed_polls = 0;
        if (event && ours == s) {   /* (an event the Pro interface would leave it on for) */
            hos_call_guest(c, rd64(rd64(s) + VT_CLOSE), s, (uint64_t)(int64_t)-4, 0, 0);
            ours = 0;
        }
        return buttons;
    }
    ours = 0;
    if (!gameplay) {
        closed_polls = 0;
        return buttons;
    }
    /* (Link's update runs once between two reads in gameplay: a read after none, the first of a menu or a second read in one
       frame, does not count and does not break the run yet) */
    if (n > 0) return buttons;
    if (++closed_polls < REOPEN_POLLS) return buttons;
    closed_polls = 0;
    wr8(s + MAP_IS_MINI, 1);
    wr8(s + MAP_IS_DIRECT, 0);
    hos_call_guest(c, rd64(rd64(s) + VT_OPEN), s, 3, 0, 0);
    ours = s;
    if (opened++ < 20) hos_log("minimap: opened the minimap the game left closed (state %d)", rd8(s + SCR_STATE));
    return buttons;
}
