/* The mods' damage rules on the game's side (host/game/rules.c) over made-up guest memory, for tests/test_game_rules.py:
   the rules' arithmetic (game_rules_life_apply), the table published and taken back (game_rules_life_set), and the
   site's inline C as nx2/hooks.py emits it (hooks_lines.h, written by the test) calling hos_rules_life on a life
   component of its own: Link's and an enemy's, with their resources' names and their life and maximum. Nothing of the
   game. The components are built from the offsets written out here (docs/dev/reference/actors.md's), not from rules.h's names, so an
   offset wrong there fails here. */
#include "hos.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/rules.h"
#include "game/sites.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
void hos_log(const char *fmt, ...) { (void)fmt; }

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static void put8(uint64_t a, uint8_t v) { *(uint8_t *)hos_guest_range(a, 1) = v; }

/* ---- the table's host side (host/game/sites.c's place) ---- */
volatile uint32_t hos_table_readers_rules_life, hos_table_readers_rules_spawn;
static int published;
static int spawn_published;
int hos_table_publish(const char *name, const void *table) {
    if (!strcmp(name, "rules.spawn")) {
        const void *old = __atomic_exchange_n(&hos_rules_spawn_table, table, __ATOMIC_SEQ_CST);
        free((void *)old);
        spawn_published++;
        return 1;
    }
    if (strcmp(name, "rules.life")) return 0;
    const void *old = __atomic_exchange_n(&hos_rules_life_table, table, __ATOMIC_SEQ_CST);
    free((void *)old);   /* (no reader here: the real one retires it until its readers are seen at 0) */
    published++;
    return 1;
}
int game_has(uint64_t fn) { return fn == GAME_RULES_LIFE_APPLY || fn == GAME_RULES_LIFE_INIT; }

/* the sites' inline C, as the lift emits it (tests/test_game_rules.py writes it) */
#include "hooks_lines.h"

/* ---- a life component: its class (0x84b6c460), its resource (+0x10) and the name in it (+0x58), its life's and its
   maximum's parameters (+0x1c10, +0x1c18: the value at +8 of each), this frame's hit's source (+0x1370, bit 0) ---- */
#define LINK (HEAP + 0x1000)
#define ENEMY (HEAP + 0x10000)
static void component(uint64_t at, const char *name, uint32_t life, uint32_t max, int from_player) {
    put64(at, 0x84b6c460ull);
    put64(at + 0x10, at + 0x8000);
    memset(hos_guest_range(at + 0x8000 + 0x58, 64), 0, 64);
    memcpy(hos_guest_range(at + 0x8000 + 0x58, strlen(name)), name, strlen(name));
    put64(at + 0x1c10, at + 0x9000);
    put32(at + 0x9000 + 8, life);
    put64(at + 0x1c18, at + 0x9100);
    put32(at + 0x9100 + 8, max);
    put8(at + 0x1370, (uint8_t)from_player);
    put8(at + 0x18b8, (uint8_t)!from_player);   /* (the last frame's copy: never what the rule reads) */
}

/* a write as the game makes it at the site: next = min(old - hit, max), 0 when below; twice, the second as after a
   failed compare-and-swap (the game computes w12 from w9 again and reaches the site again): the same life both times */
static uint32_t write_at(uint64_t comp, uint32_t old, uint32_t next, uint32_t hit) {
    uint32_t out[2];
    for (int k = 0; k < 2; k++) {
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[19] = comp, c.x[13] = comp + 0x9000 + 8, c.x[11] = old, c.x[12] = next, c.x[9] = hit;
        hook_hit(&c);
        CHECK(c.x[19] == comp && c.x[11] == old && c.x[9] == hit);   /* (the rule writes the new life only) */
        out[k] = (uint32_t)c.x[12];
    }
    CHECK(out[0] == out[1]);
    return out[0];
}
static uint32_t hit_site(uint64_t comp, uint32_t old, uint32_t hit) {
    const uint32_t max = *(const uint32_t *)hos_guest_range(comp + 0x9100 + 8, 4);
    int64_t next = (int64_t)old - hit;
    if (next < 0) next = 0;
    if (next > max) next = max;
    return write_at(comp, old, (uint32_t)next, hit);
}

static GameLifeRule rule(int side) {
    GameLifeRule r;
    memset(&r, 0, sizeof r);
    r.side = (uint8_t)side;
    return r;
}
static GameLifeRule scale(int side, double k) {
    GameLifeRule r = rule(side);
    r.has_scale = 1, r.scale = k;
    return r;
}
#define APPLY(rules, n, player, type, from, old, next, hit, cap) \
    game_rules_life_apply(rules, n, player, type, from, old, next, hit, cap)

int main(void) {
    const uint32_t octorok = game_flag_hash("Enemy_Octorok", 13), keese = game_flag_hash("Enemy_Keese", 11);

    /* ---- the arithmetic ---- */
    GameLifeRule half = scale(GAME_RULE_TAKEN, 0.5);
    CHECK(APPLY(NULL, 0, 1, 0, -1, 12, 9, 3, 12) == 9);                    /* no rule: the game's life */
    CHECK(APPLY(&half, 1, 1, 0, -1, 12, 9, 3, 12) == 10);                  /* 1.5 rounds to 2 */
    CHECK(APPLY(&half, 1, 1, 0, -1, 12, 11, 1, 12) == 11);                 /* 0.5 rounds up: a quarter still hurts */
    CHECK(APPLY(&half, 1, 0, octorok, -1, 12, 9, 3, 12) == 9);             /* taken: not an enemy's hit */
    CHECK(APPLY(&half, 1, 1, 0, -1, 9, 12, 0, 12) == 12);                  /* a heal is never changed */
    CHECK(APPLY(&half, 1, 1, 0, -1, 12, 12, 0, 12) == 12);                 /* nor the same life */
    {   /* scales multiply in the table's order, then adds, then the clamp */
        GameLifeRule t[3] = {scale(GAME_RULE_DEALT, 2), scale(GAME_RULE_DEALT, 1.5), rule(GAME_RULE_DEALT)};
        t[2].has_add = 1, t[2].add = -1;
        CHECK(APPLY(t, 3, 0, keese, -1, 20, 18, 2, 20) == 15);              /* 2 * 2 * 1.5 = 6, - 1 = 5 */
        t[2].has_min = 1, t[2].min = 8;
        CHECK(APPLY(t, 3, 0, keese, -1, 20, 18, 2, 20) == 12);              /* at least 8 */
        t[1].has_max = 1, t[1].max = 3;
        CHECK(APPLY(t, 3, 0, keese, -1, 20, 18, 2, 20) == 17);              /* min 8 and max 3 cross: the max wins */
        t[2].add = -1000, t[2].has_min = 0;
        CHECK(APPLY(t, 3, 0, keese, -1, 20, 18, 2, 20) == 20);              /* never below 0: no heal */
    }
    {   /* where: the target's type, the source's kind (unknown: the rule does not apply), the hit's size */
        GameLifeRule t = scale(GAME_RULE_DEALT, 3);
        t.has_target = 1, t.target_hash = octorok;
        CHECK(APPLY(&t, 1, 0, octorok, -1, 20, 18, 2, 20) == 14);
        CHECK(APPLY(&t, 1, 0, keese, -1, 20, 18, 2, 20) == 18);
        CHECK(APPLY(&t, 1, 0, 0, -1, 20, 18, 2, 20) == 18);                 /* a type not read: not a match */
        t.has_target = 0, t.has_source_kind = 1, t.source_kind = GAME_RULE_FROM_PLAYER;
        CHECK(APPLY(&t, 1, 0, keese, GAME_RULE_FROM_PLAYER, 20, 18, 2, 20) == 14);
        CHECK(APPLY(&t, 1, 0, keese, GAME_RULE_FROM_OTHER, 20, 18, 2, 20) == 18);
        CHECK(APPLY(&t, 1, 0, keese, -1, 20, 18, 2, 20) == 18);
        t.has_source_kind = 0, t.has_damage_min = 1, t.damage_min = 3, t.has_damage_max = 1, t.damage_max = 4;
        CHECK(APPLY(&t, 1, 0, keese, -1, 20, 18, 2, 20) == 18);             /* 2: below the range */
        CHECK(APPLY(&t, 1, 0, keese, -1, 20, 17, 3, 20) == 11);             /* 3: in it, 9 */
        CHECK(APPLY(&t, 1, 0, keese, -1, 20, 15, 5, 20) == 15);             /* 5: above it */
    }
    {   /* the life written: at least 0, at most the maximum (a hit's old life above the maximum is the game's case) */
        GameLifeRule t = rule(GAME_RULE_TAKEN);
        t.has_add = 1, t.add = 100;
        CHECK(APPLY(&t, 1, 1, 0, -1, 12, 8, 4, 12) == 0);
        t.add = -3;
        CHECK(APPLY(&t, 1, 1, 0, -1, 30, 26, 4, 12) == 12);
        CHECK(APPLY(&t, 1, 1, 0, -1, 30, 26, 4, -1) == 29);                 /* no maximum known: none */
        GameLifeRule z = scale(GAME_RULE_TAKEN, 0);
        CHECK(APPLY(&z, 1, 1, 0, -1, 12, 0, 40, 12) == 12);                 /* scale 0: no damage, even a lethal one */
        GameLifeRule big = scale(GAME_RULE_TAKEN, 1000);
        CHECK(APPLY(&big, 1, 1, 0, -1, 12, 8, 4000000000u, 12) == 0);       /* (held, never overflowing) */
    }

    /* ---- the sites' C: nothing published, then a table, then none ---- */
    component(LINK, "Player", 12, 12, 0);
    component(ENEMY, "Enemy_Octorok", 8, 8, 1);
    CHECK(game_rules_features() == (GAME_RULES_DAMAGE | GAME_RULES_SPAWN));
    CHECK(!hos_rules_life_table);
    CHECK(hit_site(LINK, 12, 3) == 9 && hos_table_readers_rules_life == 0);
    GameLifeRule t[2] = {scale(GAME_RULE_TAKEN, 0.5), scale(GAME_RULE_DEALT, 2)};
    t[1].has_source_kind = 1, t[1].source_kind = GAME_RULE_FROM_PLAYER;
    t[1].has_target = 1, t[1].target_hash = octorok;
    CHECK(game_rules_life_set(t, 2) && published == 1 && hos_rules_life_table);
    t[0].scale = 4;   /* (copied: the caller's array is its own) */
    CHECK(hit_site(LINK, 12, 3) == 10);                                       /* Link: taken, halved */
    CHECK(hos_rules_hit(LINK, 12, 3) == 2 && hos_rules_hit(LINK, 12, 3) == 3);   /* the ruled hit, once; then the game's */
    CHECK(hit_site(LINK, 12, 3) == 10 && hos_rules_hit(LINK, 11, 3) == 3);  /* (another life: not this write's) */
    CHECK(hit_site(LINK, 2, 3) == 0);                                         /* (a lethal 3 halved is 2, 0 left) */
    CHECK(hit_site(LINK, 2, 9) == 0 && hos_rules_hit(LINK, 2, 9) == 5);     /* (lethal: the ruled hit whole, 9 halved) */
    /* every actor's life is written every frame, with a hit of 0 most frames: the same life, untouched */
    CHECK(write_at(LINK, 12, 12, 0) == 12 && hos_rules_hit(LINK, 12, 0) == 0);
    /* a hit of 0 that lowers a life above its maximum (the game's clamp), and a heal: untouched */
    CHECK(write_at(LINK, 14, 12, 0) == 12);
    CHECK(write_at(LINK, 8, 12, 0) == 12);
    CHECK(hit_site(ENEMY, 8, 2) == 4);                                        /* Link's hit on an Octorok, doubled */
    put8(ENEMY + 0x1370, 0);
    CHECK(hit_site(ENEMY, 8, 2) == 6);                                        /* not Link's: as the game had it */
    put8(ENEMY + 0x1370, 1);
    CHECK(hos_table_readers_rules_life == 0);                                  /* every reader left */
    {   /* a write that is not the component's life (another field the same code writes): untouched */
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[19] = LINK, c.x[13] = LINK + 0x9100 + 8, c.x[11] = 12, c.x[12] = 9, c.x[9] = 3;
        hook_hit(&c);
        CHECK(c.x[12] == 9);
    }
    {   /* Link's class with another name is not Link: dealt, not taken */
        component(ENEMY + 0x20000, "Npc_Mido", 8, 8, 1);
        CHECK(hit_site(ENEMY + 0x20000, 8, 2) == 6);                          /* (dealt's rule is the Octorok's only) */
        put64(LINK, 0x1234);   /* (a component of another class named Player: not Link either) */
        CHECK(hit_site(LINK, 12, 3) == 9);
        put64(LINK, 0x84b6c460ull);
    }
    {   /* a name that is not a word (a torn record) reads as no type, and its hit is left as the game had it, even by a
           rule that names no type: never taken for another actor */
        char name[8];
        GameLifeRule all[2] = {scale(GAME_RULE_TAKEN, 0.5), scale(GAME_RULE_DEALT, 0.5)};
        CHECK(game_rules_life_set(all, 2));
        memcpy(hos_guest_range(ENEMY + 0x8000 + 0x58, 4), "a b", 4);
        CHECK(game_life_type(ENEMY, name, sizeof name) == 0 && !name[0]);
        CHECK(hit_site(ENEMY, 8, 4) == 4);
        memcpy(hos_guest_range(LINK + 0x8000 + 0x58, 4), "P\x01y", 4);
        CHECK(hit_site(LINK, 12, 4) == 8);
        memcpy(hos_guest_range(LINK + 0x8000 + 0x58, 7), "Player", 7);
        CHECK(hit_site(LINK, 12, 4) == 10);
        CHECK(game_life_type(LINK, name, sizeof name) == game_flag_hash("Player", 6) && !strcmp(name, "Player"));
        CHECK(game_life_type(0, NULL, 0) == 0);
    }
    CHECK(game_rules_life_set(NULL, 0) && published == 3 && !hos_rules_life_table);   /* taken back */
    CHECK(hit_site(LINK, 12, 3) == 9);
    CHECK(hos_rules_hit(LINK, 12, 3) == 3);   /* (no table: the game's hit for the Debug tab) */

    /* ---- actors.damaged: while watched, a table even with no rule, and each lowering write noted after the rules ---- */
    GameDamage d[8];
    CHECK(!game_rules_damage_watching() && game_rules_damage_take(d, 8) == 0);
    CHECK(game_rules_damage_watch(1) && game_rules_damage_watching() && hos_rules_life_table && published == 4);
    put8(ENEMY + 0x1370, 1), put8(LINK + 0x1370, 0);
    CHECK(hit_site(LINK, 12, 3) == 9);                       /* (no rule: the game's life, noted once for both passes) */
    CHECK(hit_site(ENEMY, 8, 2) == 6);
    CHECK(write_at(LINK, 12, 12, 0) == 12 && write_at(LINK, 8, 12, 0) == 12 && write_at(LINK, 14, 12, 0) == 12);
    int n = game_rules_damage_take(d, 8);   /* (the same life, a heal and the clamp are not hits) */
    CHECK(n == 2 && d[0].target == LINK && d[0].old == 12 && d[0].life == 9 && d[0].hit == 3 &&
          d[0].from == GAME_RULE_FROM_OTHER);
    CHECK(d[1].target == ENEMY && d[1].old == 8 && d[1].life == 6 && d[1].hit == 2 && d[1].from == GAME_RULE_FROM_PLAYER);
    CHECK(game_rules_damage_take(d, 8) == 0);
    /* a rule set while watched keeps the watch; the note is the hit after the rule, and the life it left */
    GameLifeRule halved = scale(GAME_RULE_TAKEN, 0.5);
    CHECK(game_rules_life_set(&halved, 1) && hos_rules_life_table);
    CHECK(hit_site(LINK, 12, 4) == 10);
    n = game_rules_damage_take(d, 8);
    CHECK(n == 1 && d[0].hit == 2 && d[0].life == 10 && d[0].old == 12);
    CHECK(hos_rules_hit(LINK, 12, 4) == 2);                  /* (the Debug tab's guard still gets the ruled hit) */
    /* an unreadable type is noted all the same (the list names its actor, or leaves it out) */
    memcpy(hos_guest_range(ENEMY + 0x8000 + 0x58, 4), "a b", 4);
    CHECK(hit_site(ENEMY, 8, 3) == 5);
    n = game_rules_damage_take(d, 8);
    CHECK(n == 1 && d[0].target == ENEMY && d[0].hit == 3);
    /* more than the ring holds between two takes: the newest 256, the oldest counted lost */
    for (int i = 0; i < 300; i++) hit_site(i & 1 ? ENEMY + 0x20000 : ENEMY, 8, 1);
    int total = 0;
    while ((n = game_rules_damage_take(d, 8)) > 0) total += n;
    CHECK(total == 256 && game_rules_damage_lost() == 44);
    /* the watch off: the rules' table alone; with no rule, none */
    CHECK(game_rules_damage_watch(0) && !game_rules_damage_watching() && hos_rules_life_table);
    CHECK(game_rules_life_set(NULL, 0) && !hos_rules_life_table);
    CHECK(game_rules_damage_watch(1) && hos_rules_life_table && game_rules_damage_watch(0) && !hos_rules_life_table);

    /* ---- rules.actorLife: their own table; the maximum's store ruled, the life's held to it ---- */
    memcpy(hos_guest_range(ENEMY + 0x8000 + 0x58, 14), "Enemy_Octorok", 14);
    GameLifeRule sp[3] = {scale(GAME_RULE_SPAWN, 2), rule(GAME_RULE_SPAWN), scale(GAME_RULE_TAKEN, 0.5)};
    sp[1].has_add = 1, sp[1].add = 1, sp[1].has_target = 1, sp[1].target_hash = keese;
    CHECK(game_rules_spawn_max(sp, 3, octorok, 8) == 16 && game_rules_spawn_max(sp, 3, keese, 4) == 9);
    CHECK(game_rules_spawn_max(sp, 1, 0, 8) == 16 && game_rules_spawn_max(&sp[1], 1, octorok, 8) == -1);
    {   /* never below 1; min, max */
        GameLifeRule z = scale(GAME_RULE_SPAWN, 0), m = rule(GAME_RULE_SPAWN);
        CHECK(game_rules_spawn_max(&z, 1, octorok, 8) == 1);
        m.has_max = 1, m.max = 5;
        CHECK(game_rules_spawn_max(&m, 1, octorok, 8) == 5);
    }
    CHECK(game_rules_life_set(sp, 3) && hos_rules_spawn_table && spawn_published == 1 && hos_rules_life_table);
    CHECK(hit_site(LINK, 12, 4) == 10);   /* (the damage rule still applies: its own table) */
    game_rules_damage_take(d, 8);
    {   /* the set-up's two stores, as the game makes them: the maximum, then the life (the default: loaded again from the
           maximum's parameter, so the ruled one; or the placement's own) */
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[19] = ENEMY, c.x[9] = ENEMY + 0x9100, c.x[8] = 8;
        hook_init_max(&c);
        CHECK(c.x[8] == 16 && c.x[19] == ENEMY && c.x[9] == ENEMY + 0x9100);
        c.x[9] = ENEMY + 0x9000, c.x[8] = 16;
        hook_init_life(&c);
        CHECK(c.x[8] == 16);   /* (the default path: the new maximum) */
        c.x[9] = ENEMY + 0x9100, c.x[8] = 8;
        hook_init_max(&c);
        c.x[9] = ENEMY + 0x9000, c.x[8] = 6;
        hook_init_life(&c);
        CHECK(c.x[8] == 6);    /* (the placement's own life, below: kept) */
        GameLifeRule low = rule(GAME_RULE_SPAWN);
        low.has_max = 1, low.max = 3;
        CHECK(game_rules_life_set(&low, 1) && !hos_rules_life_table && hos_rules_spawn_table);
        c.x[9] = ENEMY + 0x9100, c.x[8] = 8;
        hook_init_max(&c);
        CHECK(c.x[8] == 3);
        c.x[9] = ENEMY + 0x9000, c.x[8] = 6;
        hook_init_life(&c);
        CHECK(c.x[8] == 3);    /* (above the new maximum: held to it) */
        c.x[9] = ENEMY + 0x9000, c.x[8] = 6;
        hook_init_life(&c);
        CHECK(c.x[8] == 6);    /* (no maximum ruled just before on this thread: the game's) */
        /* another cell than the component's (a torn record), and Link: the game's */
        c.x[9] = ENEMY + 0x9000, c.x[8] = 8;
        hook_init_max(&c);
        CHECK(c.x[8] == 8);
        c.x[19] = LINK, c.x[9] = LINK + 0x9100, c.x[8] = 12;
        hook_init_max(&c);
        CHECK(c.x[8] == 12);
    }
    CHECK(game_rules_life_set(NULL, 0) && !hos_rules_spawn_table && !hos_rules_life_table && spawn_published == 3);
    CHECK(game_rules_life_set(NULL, 0) && spawn_published == 3);   /* (none before, none now: nothing published) */
    puts("PASS: the damage rules' arithmetic, their table, and the sites' inline C over made-up life components; the damage notes; the actor-life rules");
    return 0;
}
