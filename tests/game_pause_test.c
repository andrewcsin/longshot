/* The game held still and its 2D layer hidden (host/game/pause.c) over made-up guest memory, for tests/test_game_pause.py:
   a pause manager of its own (three pause types, a row table with a collision walked past), the layers' names and the
   render layers, and a game_call that plays the pause manager's request and release and OneShotSetLayerVisible as the
   game's code does (host/game/sites/<build>: docs/dev/reference/camera.md). Nothing of the game. */
#include "hos.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/pause.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest = 1;
Ctx self_ctx;
void hos_log(const char *fmt, ...) { (void)fmt; }

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static void put16(uint64_t a, uint16_t v) { memcpy(hos_guest_range(a, 2), &v, 2); }
static void put8(uint64_t a, uint8_t v) { *(uint8_t *)hos_guest_range(a, 1) = v; }
static uint64_t get64(uint64_t a) { uint64_t v; memcpy(&v, hos_guest_range(a, 8), 8); return v; }
static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, hos_guest_range(a, 4), 4); return v; }
static uint16_t get16(uint64_t a) { uint16_t v; memcpy(&v, hos_guest_range(a, 2), 2); return v; }

/* ---- the pause manager ---- */
#define MGR (HEAP + 0x1000)
#define ENTRIES (HEAP + 0x2000)
#define ROW_KEYS (HEAP + 0x3000)
#define ROW_BITS (HEAP + 0x3400)
#define CAP 16u
#define GAME_PAUSE 0xba597383u   /* "GamePause" */
#define CLICK_PAUSE 0xfbad2d6au  /* "ClickPause" */
#define CAMERA_BIT 37            /* the row's bit: word 1, bit 5 */
#define ACTOR_BIT 3

static uint64_t entry_at(int i) { return ENTRIES + 0x20ull * (unsigned)i; }
/* the three types sorted by hash, each with its rows' mask */
static void make_mgr(int with_debug, int debug_has_camera) {
    memset(heap, 0, 0x4000);
    put64(GAME_PAUSE_MGR_SLOT, MGR);
    const uint32_t types[3] = {GAME_PAUSE_DEBUG, GAME_PAUSE, CLICK_PAUSE};   /* (0x2d.., 0xba.., 0xfb..) */
    int n = 0;
    for (int i = 0; i < 3; i++) {
        if (types[i] == GAME_PAUSE_DEBUG && !with_debug) continue;
        const uint64_t e = entry_at(n++);
        put32(e + 0x08, types[i]);
        uint32_t mask[4] = {1u << ACTOR_BIT, 0, 0, 0};
        if (types[i] != CLICK_PAUSE && (types[i] != GAME_PAUSE_DEBUG || debug_has_camera)) mask[CAMERA_BIT >> 5] |= 1u << (CAMERA_BIT & 31);
        for (int w = 0; w < 4; w++) put32(e + 0x0c + 4u * (unsigned)w, mask[w]);
    }
    put32(MGR, (uint32_t)n);
    put64(MGR + 0x08, ENTRIES);
    /* the rows: Camera where another row took its slot first (probed past it), and one more */
    const uint32_t home = GAME_PAUSE_ROW_CAMERA % CAP;
    put32(ROW_KEYS + 4 * home, GAME_PAUSE_ROW_CAMERA + CAP), put8(ROW_BITS + home, ACTOR_BIT);
    put32(ROW_KEYS + 4 * ((home + 1) % CAP), GAME_PAUSE_ROW_CAMERA), put8(ROW_BITS + (home + 1) % CAP, CAMERA_BIT);
    put64(MGR + 0x10, ROW_KEYS);
    put64(MGR + 0x18, ROW_BITS);
    put32(MGR + 0x24, CAP);
}
static uint32_t debug_word(void) {
    const uint64_t e = game_pause_entry(MGR, GAME_PAUSE_DEBUG);
    return e ? get32(e + 0x0c + 4 * (CAMERA_BIT >> 5)) : 0;
}

/* ---- the layers ---- */
#define NAMES_OBJ (HEAP + 0x5000)
#define NAMES (HEAP + 0x5100)
#define LIST (HEAP + 0x5400)
#define LIST_HASHES (HEAP + 0x5500)
#define LAYERS (HEAP + 0x6000)
#define LAYER_ARRAY (HEAP + 0x6100)
#define LAYER(i) (HEAP + 0x7000 + 0x100ull * (unsigned)(i))
static void make_layers(uint16_t shown_bits) {
    memset(heap + 0x5000, 0, 0x3000);
    put64(GAME_LAYER_NAMES_SLOT, NAMES_OBJ);
    put64(NAMES_OBJ + 0x38, NAMES);
    put32(NAMES + 0x108, 1u << 3);   /* (list 3 live; the others empty) */
    put64(NAMES + 0x08 + 8 * 3, LIST);
    const uint32_t names[4] = {0x1b6ce343u, GAME_LAYER_2D, 0xabb747f4u, 0xb9f65e9au};   /* (sorted: Main, Layer2D, ...) */
    for (int i = 0; i < 4; i++) put32(LIST_HASHES + 4u * (unsigned)i, names[i]);
    put32(LIST, 8), put32(LIST + 0x10, 4), put64(LIST + 0x08, LIST_HASHES), put32(LIST + 0x38, 2);
    put64(GAME_LAYER_LIST_SLOT, LAYERS);
    put32(LAYERS + 0x20, 3), put64(LAYERS + 0x28, LAYER_ARRAY);
    for (int i = 0; i < 3; i++) put64(LAYER_ARRAY + 8u * (unsigned)i, LAYER(i)), put16(LAYER(i) + 0x88, 0x0101);
    put16(LAYER(2) + 0x88, shown_bits);
}

/* ---- the game's functions ---- */
static int has_all = 1, refuse_next;
static struct { uint64_t fn; uint64_t arg; uint32_t word_then; int shown_asked; } call_log[16];
static int ncalls;
int game_has(uint64_t fn) {
    return has_all && (fn == GAME_PAUSE_REQUEST || fn == GAME_PAUSE_RELEASE || fn == GAME_LAYER_SET_VISIBLE);
}
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    (void)ret;
    CHECK(self_is_guest && nargs == 1);
    if (refuse_next) {
        refuse_next = 0;
        return 0;
    }
    CHECK(ncalls < 16);
    call_log[ncalls].fn = fn, call_log[ncalls].arg = args[0], call_log[ncalls].shown_asked = -1;
    if (fn == GAME_PAUSE_REQUEST || fn == GAME_PAUSE_RELEASE) {
        CHECK(c == NULL && sp == 0);   /* (on the thread's own stack) */
        const uint64_t e = game_pause_entry(MGR, (uint32_t)args[0]);
        CHECK(e);
        call_log[ncalls].word_then = get32(e + 0x0c + 4 * (CAMERA_BIT >> 5));
        const uint32_t n = get32(e + 0x1c);
        put32(e + 0x1c, fn == GAME_PAUSE_REQUEST ? n + 1 : n ? n - 1 : 0);
    } else if (fn == GAME_LAYER_SET_VISIBLE) {
        /* OneShotSetLayerVisible: the parameters through pointers below the caller's stack, as the game's execute reads them */
        const uint64_t ev = args[0];
        CHECK(c == &self_ctx && sp == ev && ev < self_ctx.x[31] && ev % 16 == 0);
        CHECK(get32(get64(ev + 0x20) & ~3ull) == GAME_LAYER_2D);
        const int shown = *(uint8_t *)hos_guest_range(get64(ev + 0x28), 1);
        call_log[ncalls].shown_asked = shown;
        const uint64_t layer = game_layer_of(GAME_LAYER_2D);
        put16(layer + 0x88, (uint16_t)((get16(layer + 0x88) & ~1u) | (unsigned)shown));
        put32(ev + 0x18, 0x80000000u);
    } else {
        CHECK(0);
    }
    ncalls++;
    return 1;
}

int main(void) {
    self_ctx.x[31] = HEAP + 0x80000;

    /* the lookups */
    make_mgr(1, 1);
    CHECK(game_pause_entry(MGR, GAME_PAUSE_DEBUG) == entry_at(0));
    CHECK(game_pause_entry(MGR, GAME_PAUSE) == entry_at(1));
    CHECK(game_pause_entry(MGR, 0x12345678u) == 0);
    CHECK(game_pause_row_bit(MGR, GAME_PAUSE_ROW_CAMERA) == CAMERA_BIT);   /* (past the row in its home slot) */
    CHECK(game_pause_row_bit(MGR, 0x77777777u) == -1);                      /* (an empty slot ends the walk) */
    CHECK(game_pause_entry(0, GAME_PAUSE_DEBUG) == 0 && game_pause_row_bit(0, GAME_PAUSE_ROW_CAMERA) == -1);
    CHECK(game_pause_features() == (GAME_PAUSE_HOLD | GAME_PAUSE_HUD | GAME_PAUSE_READ | GAME_HUD_READ));

    /* the types held (the paused event): none, then GamePause (the menu's), then DebugPause too while a mod holds it */
    uint32_t held = 0xffffffffu;
    CHECK(game_pause_types(&held) && held == 0);
    put32(entry_at(1) + 0x1c, 2);
    CHECK(game_pause_types(&held) && held == 1u << GAME_PAUSE_T_GAME && (held & GAME_PAUSE_MENU_TYPES));
    put32(entry_at(2) + 0x1c, 0x80000000u);            /* (ClickPause: only the count's flag bit, no request) */
    CHECK(game_pause_types(&held) && held == 1u << GAME_PAUSE_T_GAME);
    put32(entry_at(2) + 0x1c, 1);
    CHECK(game_pause_types(&held) && held == (1u << GAME_PAUSE_T_GAME | 1u << GAME_PAUSE_T_CLICK));
    CHECK(!strcmp(game_pause_type_name(GAME_PAUSE_T_GAME), "GamePause") && !game_pause_type_name(GAME_PAUSE_TYPES));
    put32(entry_at(1) + 0x1c, 0), put32(entry_at(2) + 0x1c, 0);

    /* the hold: DebugPause asked for with its camera row cleared, given back, then the row put back */
    const uint32_t camera = 1u << (CAMERA_BIT & 31);
    CHECK(debug_word() & camera);
    const uint32_t game_pause_word = get32(entry_at(1) + 0x0c + 4);
    CHECK(!game_pause_held() && game_pause_hold(1) && game_pause_held());
    CHECK(ncalls == 1 && call_log[0].fn == GAME_PAUSE_REQUEST && call_log[0].arg == GAME_PAUSE_DEBUG);
    CHECK(!(call_log[0].word_then & camera));          /* (cleared before the request) */
    CHECK(get32(entry_at(0) + 0x0c) == 1u << ACTOR_BIT);   /* (its other rows as they were) */
    CHECK(get32(entry_at(1) + 0x0c + 4) == game_pause_word);   /* (no other type touched) */
    CHECK(get32(entry_at(0) + 0x1c) == 1);
    CHECK(game_pause_types(&held) && held == 1u << GAME_PAUSE_T_DEBUG && !(held & GAME_PAUSE_MENU_TYPES));
    CHECK(game_pause_hold(1) && ncalls == 1);          /* (held already: nothing asked) */
    CHECK(game_pause_hold(0) && !game_pause_held());
    CHECK(ncalls == 2 && call_log[1].fn == GAME_PAUSE_RELEASE && call_log[1].arg == GAME_PAUSE_DEBUG);
    CHECK(!(call_log[1].word_then & camera));          /* (the release sees the rows the request saw) */
    CHECK(debug_word() & camera);                      /* (put back after) */
    CHECK(get32(entry_at(0) + 0x1c) == 0);
    CHECK(game_pause_hold(0) && ncalls == 2);          /* (let go already: nothing asked) */

    /* a DebugPause without the camera's row: nothing cleared, nothing set after */
    make_mgr(1, 0);
    ncalls = 0;
    CHECK(game_pause_hold(1) && game_pause_hold(0) && ncalls == 2);
    CHECK(!(debug_word() & camera) && !(call_log[0].word_then & camera));

    /* the game refusing the request: the row put back, nothing held */
    make_mgr(1, 1);
    ncalls = 0, refuse_next = 1;
    CHECK(!game_pause_hold(1) && !game_pause_held() && ncalls == 0 && (debug_word() & camera));
    /* no DebugPause in the table, no manager, not a guest thread, a build without the functions: nothing changed */
    make_mgr(0, 1);
    CHECK(!game_pause_hold(1) && ncalls == 0);
    make_mgr(1, 1);
    put64(GAME_PAUSE_MGR_SLOT, 0);
    CHECK(!game_pause_hold(1) && ncalls == 0);
    make_mgr(1, 1);
    self_is_guest = 0;
    CHECK(!game_pause_hold(1) && ncalls == 0 && (debug_word() & camera));
    self_is_guest = 1;
    has_all = 0;
    CHECK(game_pause_features() == 0 && !game_pause_hold(1) && ncalls == 0);
    has_all = 1;
    /* a manager whose counts are past any table: no entry, no row, no types read */
    put32(MGR, 1u << 20), put32(MGR + 0x24, 1u << 20);
    CHECK(game_pause_entry(MGR, GAME_PAUSE_DEBUG) == 0 && game_pause_row_bit(MGR, GAME_PAUSE_ROW_CAMERA) == -1);
    CHECK(!game_pause_types(&held) && held == 0);
    put64(GAME_PAUSE_MGR_SLOT, 0);
    CHECK(!game_pause_types(&held) && held == 0);

    /* the HUD: Layer2D found (list 3, its index 2), hidden by the game's action, kept hidden, and shown again */
    make_layers(0x0101);
    CHECK(game_layer_of(GAME_LAYER_2D) == LAYER(2));
    CHECK(game_layer_of(0x99999999u) == 0);
    CHECK(game_hud_shown() == 1);
    ncalls = 0;
    CHECK(game_hud_hide(1));
    CHECK(game_hud_shown() == 1);                      /* (hidden by a mod: the game's own wish, shown) */
    CHECK(ncalls == 1 && call_log[0].fn == GAME_LAYER_SET_VISIBLE && call_log[0].shown_asked == 0);
    CHECK(get16(LAYER(2) + 0x88) == 0x0100 && get16(LAYER(1) + 0x88) == 0x0101);   /* (that layer's bit 0 only) */
    CHECK(game_hud_hide(1) && ncalls == 1);
    game_hud_frame();
    CHECK(ncalls == 1);                                /* (still hidden: nothing asked) */
    put16(LAYER(2) + 0x88, 0x0101);                    /* (an event's action shows it) */
    game_hud_frame();
    CHECK(ncalls == 2 && call_log[1].shown_asked == 0 && get16(LAYER(2) + 0x88) == 0x0100);
    CHECK(game_hud_hide(0));
    CHECK(ncalls == 3 && call_log[2].shown_asked == 1 && get16(LAYER(2) + 0x88) == 0x0101);
    game_hud_frame();
    CHECK(ncalls == 3);                                /* (not hidden: the frame does nothing) */
    /* hidden by the game already: nothing asked, nothing shown after */
    make_layers(0x0100);
    CHECK(game_hud_shown() == 0);
    ncalls = 0;
    CHECK(game_hud_hide(1) && game_hud_hide(0) && ncalls == 0 && get16(LAYER(2) + 0x88) == 0x0100);
    /* ... but shown by the game meanwhile: hidden, and shown after */
    CHECK(game_hud_hide(1) && ncalls == 0);
    put16(LAYER(2) + 0x88, 0x0101);
    game_hud_frame();
    CHECK(game_hud_hide(0) && ncalls == 2 && call_log[1].shown_asked == 1 && get16(LAYER(2) + 0x88) == 0x0101);
    /* no names yet, a list whose count is past its capacity, an index past the layers: the first layer, as the action */
    put64(NAMES_OBJ + 0x38, 0);
    CHECK(game_layer_of(GAME_LAYER_2D) == 0 && !game_hud_hide(1) && game_hud_shown() == -1);
    make_layers(0x0101);
    put32(LIST + 0x10, 9);
    CHECK(game_layer_of(GAME_LAYER_2D) == 0);
    make_layers(0x0101);
    put32(LIST + 0x38, 7);
    CHECK(game_layer_of(GAME_LAYER_2D) == LAYER(0));
    /* not a guest thread: refused, nothing changed */
    make_layers(0x0101);
    ncalls = 0, self_is_guest = 0;
    CHECK(!game_hud_hide(1) && ncalls == 0 && get16(LAYER(2) + 0x88) == 0x0101);
    self_is_guest = 1;
    puts("game_pause_test: ok");
    return 0;
}
