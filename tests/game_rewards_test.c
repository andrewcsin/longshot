/* What a placement gives (host/game/rewards.c and the sites rewards.drop and rewards.dropOther's C) over made-up guest
   memory, for tests/test_game_rewards.py: a drop's record (its name's buffer and size), the reader's record of the
   dropping actor, and the actor's placement record (its saved bit and its id), built from the offsets written out here
   rather than rewards.h's names, so a wrong offset there fails. Nothing of the game. */
#include "hos.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/rewards.h"
#include "game/sites.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
void hos_log(const char *fmt, ...) { (void)fmt; }

extern const void *volatile hos_rewards_drop_table, *volatile hos_rewards_gift_table;
volatile uint32_t hos_table_readers_rewards_drop, hos_table_readers_rewards_gift;
static int npublished, ngifts_published;
int hos_table_publish(const char *name, const void *table) {
    CHECK(!strcmp(name, "rewards.drop") || !strcmp(name, "rewards.gift"));
    if (!strcmp(name, "rewards.gift")) {
        __atomic_store_n(&hos_rewards_gift_table, table, __ATOMIC_SEQ_CST);
        ngifts_published++;
        return 1;
    }
    __atomic_store_n(&hos_rewards_drop_table, table, __ATOMIC_SEQ_CST);   /* (the old one kept: never freed here) */
    npublished++;
    return 1;
}
/* (host/game/state.c's place: the map the gifts' site asks for) */
static const char *current_map = "LostWoods";
int game_state_map(uint64_t mgr, char *buf, size_t size) {
    (void)mgr;
    snprintf(buf, size, "%s", current_map);
    return 1;
}
int hos_site_set(const char *name, HosSiteFn fn) { (void)name, (void)fn; return 0; }
int game_has(uint64_t fn) { return fn == 0x80bf1c00ULL; }

#include "hooks_lines.h"

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }

/* a dropping actor at HEAP + 0x10000 * i: the reader's record (+0), the actor (+0x1000), its placement record (+0x2000),
   the drop's record (+0x3000) and its name's buffer (+0x4000, size cap) holding the placement's own drop */
#define AT(i) (HEAP + 0x10000u * (uint64_t)(i))
#define INFO(i) AT(i)
#define DROP(i) (AT(i) + 0x3000)
#define NAME(i) ((const char *)hos_guest_range(AT(i) + 0x4000, 64))
static void dropper(int i, uint64_t id, int saved, int cap, const char *own) {
    memset(hos_guest_range(AT(i), 0x10000), 0, 0x10000);
    put64(INFO(i) + 0x40, AT(i) + 0x1000);               /* (the reader's second argument: the actor at +0x40) */
    put64(AT(i) + 0x1000 + 0x3d8, AT(i) + 0x2000);       /* (the actor's placement record) */
    put32(AT(i) + 0x2000 + 0x14, saved ? 0x8u | 0x1u : 0x1u);   /* (bit 3: the save keeps it by id) */
    put64(AT(i) + 0x2000 + 0x88, id);
    put64(DROP(i) + 0x48, AT(i) + 0x4000);               /* (the drop's name: its buffer, then its size) */
    put32(DROP(i) + 0x50, (uint32_t)cap);
    memcpy(hos_guest_range(AT(i) + 0x4000, strlen(own) + 1), own, strlen(own) + 1);
}
static void read_drop(int i, int other) {   /* (the game just read the drop of dropper i: the site after the call) */
    Ctx c;
    memset(&c, 0, sizeof c);
    if (!other) {
        c.x[24] = DROP(i), c.x[22] = INFO(i);
        hook_drop(&c);
    } else {
        c.x[22] = DROP(i), c.x[23] = INFO(i);
        hook_drop_other(&c);
    }
}
static GameReward reward(uint64_t id, const char *item) {
    GameReward r;
    memset(&r, 0, sizeof r);
    r.id = id;
    snprintf(r.item, sizeof r.item, "%s", item);
    return r;
}

int main(void) {
    CHECK(game_rewards_features() == 1);
    dropper(1, 0x00a1b2c3d4e5f607ull, 1, 64, "Item_Rupee_Blue");
    dropper(2, 0x0123456789abcdefull, 1, 64, "Item_Arrow");
    dropper(3, 0x1111111111111111ull, 0, 64, "Item_Bomb");             /* (not kept by id: never matched) */
    dropper(4, 0x2222222222222222ull, 1, 8, "Item_Nut");               /* (a buffer too small for the reward) */

    /* no table: the sites are a relaxed load, nothing changes */
    read_drop(1, 0);
    CHECK(!strcmp(NAME(1), "Item_Rupee_Blue") && game_rewards_given() == 0);

    /* a table: by id; the same id twice, the later wins; an id 0 left out */
    const GameReward t[] = {reward(0x0123456789abcdefull, "Item_Bomb"), reward(0x00a1b2c3d4e5f607ull, "Item_Arrow"),
                            reward(0x00a1b2c3d4e5f607ull, "Obj_Heart_Piece"), reward(0, "Item_Bomb"),
                            reward(0x1111111111111111ull, "Item_Shield"), reward(0x2222222222222222ull, "Item_Long_Name")};
    CHECK(game_rewards_set(t, 6) == 1 && npublished == 1 && hos_rewards_drop_table);
    read_drop(1, 0);
    CHECK(!strcmp(NAME(1), "Obj_Heart_Piece"));
    read_drop(2, 1);   /* (the other caller's site) */
    CHECK(!strcmp(NAME(2), "Item_Bomb"));
    read_drop(3, 0);
    CHECK(!strcmp(NAME(3), "Item_Bomb"));   /* (its own: no saved id) */
    read_drop(4, 0);
    CHECK(!strcmp(NAME(4), "Item_Nut"));    /* (its own: the reward does not fit, never a cut name) */
    CHECK(game_rewards_given() == 2);
    CHECK(game_actor_placement_id(AT(1) + 0x1000) == 0x00a1b2c3d4e5f607ull && !game_actor_placement_id(AT(3) + 0x1000));

    /* a record with no actor, or an actor with no placement record: its own */
    dropper(5, 0x0123456789abcdefull, 1, 64, "Item_Seed");
    put64(INFO(5) + 0x40, 0);
    read_drop(5, 0);
    CHECK(!strcmp(NAME(5), "Item_Seed"));
    put64(INFO(5) + 0x40, AT(5) + 0x1000);
    put64(AT(5) + 0x1000 + 0x3d8, 0);
    read_drop(5, 1);
    CHECK(!strcmp(NAME(5), "Item_Seed"));
    /* (an info register that points nowhere the guest has: a bounded read, nothing written) */
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[22] = DROP(5), c.x[23] = 0x7000000000ull;
    hook_drop_other(&c);
    CHECK(!strcmp(NAME(5), "Item_Seed") && game_rewards_given() == 2);

    /* taken back: no table, the drop its own again */
    CHECK(game_rewards_set(NULL, 0) == 1 && !hos_rewards_drop_table);
    dropper(1, 0x00a1b2c3d4e5f607ull, 1, 64, "Item_Rupee_Blue");
    read_drop(1, 0);
    CHECK(!strcmp(NAME(1), "Item_Rupee_Blue"));
    /* a table of only id 0: nothing published but the NULL */
    const GameReward z[] = {reward(0, "Item_Bomb")};
    CHECK(game_rewards_set(z, 1) == 1 && !hos_rewards_drop_table);
    /* ---- what an event gives (rewards.gift): the action's frame (x29) with its name's text pointer at -0x98, its
       capacity at -0x90 and the buffer after it; the node (x19) whose [[+8]+8]+0x1f0 is the owner actor ---- */
    {
        const uint64_t frame = HEAP + 0xa0000, node = HEAP + 0xa1000, owner = AT(6) + 0x1000;
        char *buf = (char *)hos_guest_range(frame - 0x88, 0x80);
#define GIVE(name) do { put64(frame - 0x98, frame - 0x88); put32(frame - 0x90, 0x80); strcpy(buf, name); \
                        Ctx g; memset(&g, 0, sizeof g); g.x[29] = frame, g.x[19] = node; hook_gift(&g); } while (0)
        dropper(6, 0x3333333333333333ull, 1, 64, "Npc");   /* (the owner's placement record: its saved id) */
        put64(node + 8, HEAP + 0xa2000), put64(HEAP + 0xa2000 + 8, HEAP + 0xa3000), put64(HEAP + 0xa3000 + 0x1f0, owner);
        GIVE("Item_Melody_SariaSong");
        CHECK(!strcmp(buf, "Item_Melody_SariaSong") && game_gifts_given() == 0);   /* (no table: one load) */
        GameGift gs[4];
        memset(gs, 0, sizeof gs);
        strcpy(gs[0].gives, "Item_Melody_SariaSong"), strcpy(gs[0].item, "Item_Hookshot");
        strcpy(gs[1].gives, "Item_Melody_SariaSong"), strcpy(gs[1].map, "LostWoods"), strcpy(gs[1].item, "Item_Bomb");
        strcpy(gs[2].gives, "Item_Bottle_Empty"), gs[2].giver = 0x3333333333333333ull, strcpy(gs[2].item, "Item_Arrow");
        strcpy(gs[3].gives, "Item_Bottle_Empty"), strcpy(gs[3].map, "LostWoods"), strcpy(gs[3].item, "Item_Seed");
        CHECK(game_gifts_set(gs, 4) == 1 && hos_rewards_gift_table && ngifts_published == 1);
        GIVE("Item_Melody_SariaSong");
        CHECK(!strcmp(buf, "Item_Bomb"));            /* (the map's over any map's) */
        current_map = "KokiriForest";
        GIVE("Item_Melody_SariaSong");
        CHECK(!strcmp(buf, "Item_Hookshot"));        /* (another map: the one for any map) */
        current_map = "LostWoods";
        GIVE("Item_Bottle_Empty");
        CHECK(!strcmp(buf, "Item_Arrow"));           /* (the giver's over the map's) */
        put64(HEAP + 0xa3000 + 0x1f0, 0);            /* (no owner: no giver; the map's) */
        GIVE("Item_Bottle_Empty");
        CHECK(!strcmp(buf, "Item_Seed"));
        GIVE("Item_Bomb");
        CHECK(!strcmp(buf, "Item_Bomb") && game_gifts_given() == 4);   /* (nothing for it: its own) */
        /* a text that is not the frame's own buffer, or a capacity too small: never written */
        put64(frame - 0x98, AT(6) + 0x4000), put32(frame - 0x90, 0x80);
        { Ctx g; memset(&g, 0, sizeof g); g.x[29] = frame, g.x[19] = node; hook_gift(&g); }
        CHECK(!strcmp(NAME(6), "Npc"));
        put64(frame - 0x98, frame - 0x88), put32(frame - 0x90, 8), strcpy(buf, "Item_Melody_SariaSong");
        { Ctx g; memset(&g, 0, sizeof g); g.x[29] = frame, g.x[19] = node; hook_gift(&g); }
        CHECK(!strcmp(buf, "Item_Melody_SariaSong"));
        CHECK(game_gifts_set(NULL, 0) == 1 && !hos_rewards_gift_table);
#undef GIVE
    }
    puts("PASS: the rewards' table and the drop sites' C over made-up drops");
    return 0;
}
