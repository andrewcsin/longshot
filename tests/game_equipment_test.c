#include "hos.h"
#include "game/equipment.h"
#include "game/sites.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
static HosSiteFn close_fn, native_fn;
static HosSiteFn visual_fn, count_fn, stock_fn, selected_fn;
static HosSiteFn focus_current_fn, focus_match_fn, hud_tick_fn, hud_name_fn, hud_current_fn;
static int blocked;
int game_has(uint64_t fn) { (void)fn; return 1; }
int game_item_name_ok(const char *s, size_t n) { return s && n && n < 64; }
void *game_guest_at(uint64_t base, uint64_t off, size_t n) {
    return base + off < base ? NULL : hos_guest_range(base + off, n);
}
int game_peek_at(uint64_t base, uint64_t off, void *dst, size_t n) {
    if (base + off < base) return 0;
    void *p = hos_guest_range(base + off, n);
    if (!p) return 0;
    memcpy(dst, p, n);
    return 1;
}
void game_pad_item_use(int custom) { blocked = custom; }
int hos_site_set(const char *name, HosSiteFn fn) {
    if (!strcmp(name, "items.shortcutConfirm")) close_fn = fn;
    else if (!strcmp(name, "items.nativeSelected")) native_fn = fn;
    else if (!strcmp(name, "items.usableVisual")) visual_fn = fn;
    else if (!strcmp(name, "items.usableCount")) count_fn = fn;
    else if (!strcmp(name, "items.usableStock")) stock_fn = fn;
    else if (!strcmp(name, "items.usableSelected")) selected_fn = fn;
    else if (!strcmp(name, "items.customFocusCurrent")) focus_current_fn = fn;
    else if (!strcmp(name, "items.customFocusMatch")) focus_match_fn = fn;
    else if (!strcmp(name, "items.customHudTick")) hud_tick_fn = fn;
    else if (!strcmp(name, "items.customHudCurrent")) hud_current_fn = fn;
    else if (!strcmp(name, "items.customHudName")) hud_name_fn = fn;
    else return 0;
    return 1;
}
static void put64(uint64_t at, uint64_t value) { memcpy(hos_guest_range(at, 8), &value, 8); }
static void highlight(const char *name) {
    put64(HEAP + 0x2b0, HEAP + 0x1000);
    put64(HEAP + 0x12b0, HEAP + 0x2000);
    strcpy(hos_guest_range(HEAP + 0x2000, 64), name);
}
int main(void) {
    assert(!game_equipment_selected(1, "Item_Test"));
    assert(game_equipment_bind(1, "Item_Test"));
    assert(game_equipment_bind(1, "Item_Test"));
    assert(!game_equipment_bind(2, "Item_Test"));
    assert(game_equipment_bind(2, "Item_Other"));
    /* A custom row must reach icon loading, hide an unspecified count and use
       custom confirmation for its equipped border rather than the donor enum. */
    assert(visual_fn && count_fn && stock_fn && selected_fn);
    Ctx ui = {0};
    ui.x[0] = HEAP + 0x3000;
    ui.x[1] = HEAP + 0x4000;
    put64(ui.x[1], HEAP + 0x4100);
    strcpy(hos_guest_range(HEAP + 0x4100, 64), "Item_Other");
    put64(ui.x[0] + 0x88, HEAP + 0x4100);
    ui.x[2] = (uint32_t)-1;
    visual_fn(&ui);
    assert(ui.x[2] == 0); /* Generic icon geometry; the actor name is unchanged. */
    ui.x[1] = 1; stock_fn(&ui); assert(ui.x[1] == 0);
    assert(!game_equipment_count(1, "Item_Other", 30));
    assert(!game_equipment_count(2, "Item_Other", 100));
    assert(game_equipment_count(2, "Item_Other", 30));
    assert(game_equipment_bind(2, "Item_Other")); /* Registration preserves count. */
    ui.x[1] = 0; stock_fn(&ui); assert(ui.x[1] == 1);
    ui.x[1] = 0; ui.x[3] = 1; count_fn(&ui); assert(ui.x[1] == 30 && ui.x[3] == 0);
    assert(game_equipment_count(2, "Item_Other", 0));
    ui.x[1] = 30; count_fn(&ui); assert(ui.x[1] == 0);
    ui.x[1] = 0; stock_fn(&ui); assert(ui.x[1] == 1); /* Empty != hidden. */
    assert(game_equipment_count(2, "Item_Other", -1));
    ui.x[1] = 1; stock_fn(&ui); assert(ui.x[1] == 0);
    ui.x[1] = 1; selected_fn(&ui); assert(ui.x[1] == 0);
    Ctx c = {0}; c.x[0] = HEAP; c.x[19] = HEAP + 0x1000;
    highlight("Item_Test");
    /* Only the confirmation path reaches this site. Skip its native equip
       call, then continue through the game's selected-row/Assign animation. */
    c.x[1] = 0; assert(close_fn && close_fn(&c) == 1);
    assert(c.x[1] == 0 && blocked && game_equipment_selected(1, "Item_Test"));
    assert(!game_equipment_selected(2, "Item_Test"));
    highlight("Item_Other"); assert(close_fn(&c) == 1);
    assert(game_equipment_selected(2, "Item_Other"));
    assert(focus_current_fn && focus_match_fn && hud_tick_fn && hud_name_fn && hud_current_fn);
    Ctx focus = {0}; focus.x[0] = (uint32_t)-1;
    focus_current_fn(&focus); assert(focus.x[0] == 0);
    focus.x[8] = HEAP + 0x4100; focus.x[9] = HEAP + 0x2000;
    assert(focus_match_fn(&focus) == 1);
    strcpy(hos_guest_range(HEAP + 0x4100, 64), "Item_Native");
    focus.x[9] = focus.x[8];
    assert(focus_match_fn(&focus) == 0 && focus.x[9] == focus.x[8] + strlen("Item_Native"));
    strcpy(hos_guest_range(HEAP + 0x4100, 64), "Item_Other");
    Ctx hud = {0}; hud.x[0] = hud.x[19] = HEAP + 0x6000; hud.x[29] = HEAP + 0x7000;
    uint32_t none_hash = 0xbe69de49, minus_one = (uint32_t)-1;
    memcpy(hos_guest_range(hud.x[0]+0x378, 4), &none_hash, 4);
    memcpy(hos_guest_range(hud.x[0]+0x384, 4), &minus_one, 4);
    hud_tick_fn(&hud); assert(*(unsigned char *)hos_guest_range(hud.x[0]+0x388,1) == 1);
    *(unsigned char *)hos_guest_range(hud.x[0]+0x388,1) = 0;
    hud_tick_fn(&hud); assert(*(unsigned char *)hos_guest_range(hud.x[0]+0x388,1) == 0);
    Ctx empty = hud; empty.x[0] = minus_one;
    hud_current_fn(&empty); assert(empty.x[0] == 0);
    uint64_t local_name = hud.x[29] - 0x54;
    put64(hud.x[29]-0x60, local_name);
    uint32_t capacity = 64; memcpy(hos_guest_range(hud.x[29]-0x58,4), &capacity,4);
    strcpy(hos_guest_range(local_name,64), "Item_Hookshot");
    hud.x[20] = 9;
    hud_name_fn(&hud); assert(!strcmp(hos_guest_range(local_name,64), "Item_Other"));
    assert(hud.x[20] == 0 && hud.x[21] == 1);
    assert(game_equipment_count(2, "Item_Other", 17));
    hud_name_fn(&hud); assert(hud.x[21] == 0);
    put64(hud.x[29]-0x60, HEAP + 0x7100);
    hud_name_fn(&hud); assert(!*(char *)hos_guest_range(HEAP+0x7100,1));
    put64(hud.x[29]-0x60, local_name);
    hud_tick_fn(&hud); assert(*(unsigned char *)hos_guest_range(hud.x[0]+0x388,1) == 1);
    ui.x[1] = 0; selected_fn(&ui); assert(ui.x[1] == 1);
    strcpy(hos_guest_range(HEAP + 0x4100, 64), "Item_Native");
    ui.x[1] = 1; selected_fn(&ui); assert(ui.x[1] == 0);
    game_equipment_drop(1);
    assert(game_equipment_selected(2, "Item_Other") && blocked);
    highlight("Item_Native"); c.x[1] = 0; assert(close_fn(&c) == 0);
    assert(c.x[1] == 0); /* Native confirmation is left intact. */
    c.x[2] = 999; native_fn(&c);
    assert(game_equipment_selected(2, "Item_Other") && blocked);
    c.x[2] = 5; c.x[1] = 42; native_fn(&c);
    assert(game_equipment_selected(2, "Item_Other") && blocked);
    c.x[1] = 0; native_fn(&c);
    assert(!game_equipment_selected(2, "Item_Other") && !blocked);
    strcpy(hos_guest_range(local_name,64), "Item_Hookshot");
    hud_name_fn(&hud); assert(!strcmp(hos_guest_range(local_name,64), "Item_Hookshot"));
    assert(focus_match_fn(&focus) == 0);
    ui.x[1] = 0; selected_fn(&ui); assert(ui.x[1] == 0);
    ui.x[1] = 1; selected_fn(&ui); assert(ui.x[1] == 1); /* Native state unchanged. */
    ui.x[1] = 7; ui.x[3] = 1; count_fn(&ui); assert(ui.x[1] == 7 && ui.x[3] == 1);
    ui.x[1] = 1; stock_fn(&ui); assert(ui.x[1] == 1);
    ui.x[1] = HEAP + 0x4000; ui.x[2] = 5; visual_fn(&ui); assert(ui.x[2] == 5);
    put64(ui.x[0] + 0x88, 0);
    ui.x[1] = 77; count_fn(&ui); stock_fn(&ui); selected_fn(&ui); assert(ui.x[1] == 77);
    put64(ui.x[0] + 0x88, HEAP + 0x4100);
    memset(hos_guest_range(HEAP + 0x4100, 64), 'x', 64);
    count_fn(&ui); stock_fn(&ui); selected_fn(&ui); assert(ui.x[1] == 77);
    highlight("Item_Other"); c.x[1] = 0; close_fn(&c);
    game_equipment_drop(2);
    assert(!blocked && !close_fn && !native_fn && !visual_fn && !count_fn && !stock_fn && !selected_fn);
    assert(!game_equipment_selected(2, "Item_Other"));
    assert(game_equipment_bind(3, "Item_Replacement"));
    strcpy(hos_guest_range(HEAP + 0x4100, 64), "Item_Replacement");
    ui.x[1] = 1; stock_fn(&ui); assert(ui.x[1] == 0); /* Reused slot starts hidden. */
    game_equipment_drop(3);
    puts("PASS: custom confirmation, presentation, owner isolation, native handoff and unload");
    return 0;
}
