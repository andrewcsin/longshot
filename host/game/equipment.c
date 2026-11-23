#include "../hos.h"
#include "equipment.h"
#include "flags.h"
#include "game.h"
#include "items.h"
#include "pad.h"
#include "sites.h"
#include <string.h>

/* The menu can confirm on a game worker. No script, guest call, allocation or
   borrowed mod pointer crosses this lock. Skip only the native equip dispatch;
   the menu still runs its own confirmation animation and cleanup. */
static volatile long lock;
enum { MAX_ITEMS = 64, NO_ITEM = -1 };
static struct {
    uint64_t owner;
    char id[GAME_ITEM_NAME];
    int count; /* Display only. -1 hides the number. */
} items[MAX_ITEMS];
static int equipped = NO_ITEM;
static uint64_t presentation_revision;
static struct { uint64_t widget, revision; } hud_seen[8];
static void enter(void) { while (__sync_lock_test_and_set(&lock, 1)) {} }
static void leave(void) { __sync_lock_release(&lock); }

/* Caller holds lock. An owner of zero marks a free slot. */
static int find_item(const char *name) {
    for (int i = 0; i < MAX_ITEMS; i++)
        if (items[i].owner && !strcmp(items[i].id, name)) return i;
    return NO_ITEM;
}

static int read_name(uint64_t text, char name[GAME_ITEM_NAME]) {
    for (size_t n = 0; n < GAME_ITEM_NAME; n++) {
        if (!game_peek_at(text, n, &name[n], 1)) return 0;
        if (!name[n]) return n != 0;
    }
    return 0;
}

static int widget_name(uint64_t widget, char name[GAME_ITEM_NAME]) {
    uint64_t text = 0;
    return game_peek_at(widget, 0x88, &text, sizeof text) && read_name(text, name);
}

/* The assignable-item HUD's normal binding (not a fixed/minigame override). */
static int primary_hud(uint64_t widget) {
    uint32_t override = 0, slot = 0;
    return game_peek_at(widget, 0x378, &override, 4) &&
        game_peek_at(widget, 0x384, &slot, 4) &&
        override == 0xbe69de49u && slot == UINT32_MAX;
}

static int custom_focus_current(Ctx *c) {
    enter();
    if (equipped >= 0 && (uint32_t)c->x[0] == UINT32_MAX)
        c->x[0] = 0; /* Enter the name search even without native equipment. */
    leave();
    return 0;
}

int game_equipment_focus_match(Ctx *c) {
    char candidate[GAME_ITEM_NAME];
    if (!read_name(c->x[8], candidate)) return 0;
    enter();
    int selected = equipped;
    int match = selected >= 0 && !strcmp(candidate, items[selected].id);
    /* A different nonempty candidate compares unequal to its own terminator.
       This also skips a stale native selection with the same two pointers. */
    if (selected >= 0 && !match) c->x[9] = c->x[8] + strlen(candidate);
    leave();
    return match;
}

static int custom_hud_current(Ctx *c) {
    if ((uint32_t)c->x[0] == UINT32_MAX && primary_hud(c->x[19])) {
        enter();
        if (equipped >= 0) c->x[0] = 0;
        leave();
    }
    return 0;
}

static int custom_hud_tick(Ctx *c) {
    if (!primary_hud(c->x[0])) return 0;
    unsigned char *dirty = game_guest_at(c->x[0], 0x388, 1);
    if (!dirty) return 0;
    enter();
    size_t index = 0;
    for (; index < 8 && hud_seen[index].widget && hud_seen[index].widget != c->x[0]; index++) {}
    /* Bounded identity cache. Eviction only asks the UI to refresh again. */
    if (index == 8) index = (c->x[0] >> 4) % 8;
    if (hud_seen[index].widget != c->x[0]) {
        hud_seen[index].widget = c->x[0];
        hud_seen[index].revision = 0;
    }
    if (hud_seen[index].revision != presentation_revision) {
        *dirty = 1;
        hud_seen[index].revision = presentation_revision;
    }
    leave();
    return 0;
}

static int custom_hud_name(Ctx *c) {
    if (!primary_hud(c->x[19]) || c->x[29] < 0x60) return 0;
    uint64_t buffer = 0;
    uint32_t capacity = 0;
    if (!game_peek_at(c->x[29] - 0x60, 0, &buffer, 8) ||
        !game_peek_at(c->x[29] - 0x58, 0, &capacity, 4) ||
        buffer != c->x[29] - 0x54 || capacity != GAME_ITEM_NAME) return 0;
    char *text = game_guest_at(buffer, 0, capacity);
    if (!text) return 0;
    enter();
    int selected = equipped;
    if (selected >= 0) {
        memcpy(text, items[selected].id, strlen(items[selected].id) + 1);
        c->x[20] = 0; /* Icon geometry only; no native equip dispatch. */
        c->x[21] = items[selected].count < 0;
    }
    leave();
    return 0;
}

/* These are presentation methods, not native item dispatch. A neutral icon
   layout lets the existing loader use the custom actor's own icon filename. */
static int usable_visual(Ctx *c) {
    uint64_t text = 0;
    char name[GAME_ITEM_NAME];
    if (!game_peek_at(c->x[1], 0, &text, sizeof text) || !read_name(text, name)) return 0;
    enter();
    if (find_item(name) >= 0) c->x[2] = 0;
    leave();
    return 0;
}

static int usable_count(Ctx *c) {
    char name[GAME_ITEM_NAME];
    if (!widget_name(c->x[0], name)) return 0;
    enter();
    int item = find_item(name);
    if (item >= 0) {
        c->x[1] = items[item].count < 0 ? 0 : (uint32_t)items[item].count;
        c->x[3] = 0; /* The donor's native capacity must not colour this count. */
    }
    leave();
    return 0;
}

static int usable_stock(Ctx *c) {
    char name[GAME_ITEM_NAME];
    if (!widget_name(c->x[0], name)) return 0;
    enter();
    int item = find_item(name);
    if (item >= 0) c->x[1] = items[item].count >= 0;
    leave();
    return 0;
}

static int usable_selected(Ctx *c) {
    char name[GAME_ITEM_NAME];
    if (!widget_name(c->x[0], name)) return 0;
    enter();
    int item = find_item(name);
    if (item >= 0 || equipped >= 0)
        c->x[1] = item >= 0 && equipped == item; /* State 1: equipped. */
    leave();
    return 0;
}

int game_equipment_confirm(Ctx *c) {
    /* This site is only reached after native confirmation validation, directly
       before the built-in equip call. B/cancel never reaches it. */
    uint64_t text = 0;
    char name[GAME_ITEM_NAME] = {0};
    if (!game_peek_at(c->x[19], 0x2b0, &text, sizeof text) || !read_name(text, name)) return 0;
    enter();
    int item = find_item(name);
    if (item >= 0) {
        equipped = item;
        presentation_revision++;
        game_pad_item_use(1);
    }
    leave();
    return item >= 0;
}

static int native_selected(Ctx *c) {
    /* This dispatcher is for usable-item enums, with child/adult in w1 (not
       equipment category). A request for the already equipped native item is
       still an explicit handoff from custom equipment; malformed IDs are not. */
    int32_t item = (int32_t)(uint32_t)c->x[2];
    if (!c->x[0] || (uint32_t)c->x[1] > 1 || item < -1 || item > 0x36) return 0;
    enter();
    if (equipped != NO_ITEM) {
        equipped = NO_ITEM;
        presentation_revision++;
        game_pad_item_use(0);
    }
    leave();
    return 0;
}

int game_equipment_available(void) {
    return !hos_game_is_mkw() && game_has(0x833e98f0ULL) && game_has(0x81231c00ULL) &&
        game_has(0x80a95ef0ULL) && game_has(0x80a95df0ULL) &&
        game_has(0x833dcdd0ULL) && game_has(0x833dce60ULL) &&
        game_has(0x833e8c40ULL) && game_has(0x802ef010ULL) && game_has(0x80a95770ULL);
}

int game_equipment_bind(uint64_t owner, const char *name) {
    if (!owner || !name || !game_item_name_ok(name, strlen(name)) ||
        !game_equipment_available()) return 0;
    enter();
    int item = find_item(name);
    int ok = item >= 0 && items[item].owner == owner;
    if (item < 0) {
        for (int i = 0; i < MAX_ITEMS; i++) {
            if (items[i].owner) continue;
            items[i].owner = owner;
            strcpy(items[i].id, name); /* game_item_name_ok bounds it before the lock */
            items[i].count = -1;
            ok = 1;
            break;
        }
    }
    leave();
    if (ok) {
        hos_site_set("items.shortcutConfirm", game_equipment_confirm);
        hos_site_set("items.nativeSelected", native_selected);
        hos_site_set("items.usableVisual", usable_visual);
        hos_site_set("items.usableCount", usable_count);
        hos_site_set("items.usableStock", usable_stock);
        hos_site_set("items.usableSelected", usable_selected);
        hos_site_set("items.customFocusCurrent", custom_focus_current);
        hos_site_set("items.customFocusMatch", game_equipment_focus_match);
        hos_site_set("items.customHudTick", custom_hud_tick);
        hos_site_set("items.customHudCurrent", custom_hud_current);
        hos_site_set("items.customHudName", custom_hud_name);
    }
    return ok;
}

int game_equipment_count(uint64_t owner, const char *name, int count) {
    if (!owner || !name || count < -1 || count > 99) return 0;
    enter();
    int item = find_item(name);
    int ok = item >= 0 && items[item].owner == owner;
    if (ok && items[item].count != count) {
        items[item].count = count;
        if (equipped == item) presentation_revision++;
    }
    leave();
    return ok;
}

int game_equipment_selected(uint64_t owner, const char *name) {
    enter();
    int item = equipped;
    int yes = item >= 0 && items[item].owner == owner && !strcmp(items[item].id, name);
    leave();
    return yes;
}

void game_equipment_drop(uint64_t owner) {
    enter();
    int count = 0;
    if (equipped >= 0 && items[equipped].owner == owner) {
        equipped = NO_ITEM;
        presentation_revision++;
        game_pad_item_use(0);
    }
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (items[i].owner == owner) items[i].owner = 0;
        count += items[i].owner != 0;
    }
    leave();
    if (!count) {
        hos_site_set("items.shortcutConfirm", NULL);
        hos_site_set("items.nativeSelected", NULL);
        hos_site_set("items.usableVisual", NULL);
        hos_site_set("items.usableCount", NULL);
        hos_site_set("items.usableStock", NULL);
        hos_site_set("items.usableSelected", NULL);
        hos_site_set("items.customFocusCurrent", NULL);
        hos_site_set("items.customFocusMatch", NULL);
        /* Keep the HUD dirty observer until its next update restores native UI;
           it never retains or dereferences a former widget or mod pointer. */
        hos_site_set("items.customHudName", NULL);
        hos_site_set("items.customHudCurrent", NULL);
    }
}
