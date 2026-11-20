/* The mods' damage rules and the Debug tab's Damage taken at the same write, together, for
   tests/test_rules_debug_damage.py: the site rules.lifeHit's inline C and then the site player.lifeHit's hook (as
   nx2/hooks.py emits both, in the table's order) with its callback (host/oot_sites.c hos_site_life_hit), over
   host/game/rules.c and host/oot_damage.c, on a made-up life component of Link's. The rules come first, the Debug tab's scale is applied to the hit they made, heart
   protection last; a failed compare-and-swap (the game recomputing w12 from w9) gives the same life; x9 is never changed;
   a hit of 0 is left as the game had it. Nothing of the game. */
#include "hos.h"
#include "game/rules.h"
#include "game/sites.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
void hos_log(const char *fmt, ...) { (void)fmt; }
int game_has(uint64_t fn) { return fn == GAME_RULES_LIFE_APPLY; }
volatile uint32_t hos_table_readers_rules_life;
int hos_table_publish(const char *name, const void *table) {
    const void *old = __atomic_exchange_n(&hos_rules_life_table, table, __ATOMIC_SEQ_CST);
    free((void *)old);
    return !strcmp(name, "rules.life");
}

/* the Debug tab's: its setting (0 Half, 1 Normal, 2 Double, 3 Quadruple) and heart protection */
enum { HOS_OPT_DAMAGE_TAKEN = 55 };
static int setting = 1, protection;
int rx_option(int id, int otherwise) { (void)id; (void)otherwise; return setting; }
int hos_oot_hearts_enabled(void) { return protection; }
uint32_t hos_oot_damage(uint32_t old, uint32_t next, uint32_t hit);

/* Link's life component, built from the offsets written out (not rules.h's names): class, resource name, life, max */
#define LINK (HEAP + 0x1000)
static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static int hos_oot_is_player(Ctx *c, uint64_t actor) { (void)c; return actor == LINK; }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v = 0; (void)c; memcpy(&v, hos_guest_range(a, 8), 8); return v; }

#include "site.h"   /* (written by the test: the callback, its slot, and static void site(Ctx *c): the rule, then the hook) */

/* the hit the rules make, worked out here by hand for each set below */
static long long ref(int set, long long h) {
    long long q;
    switch (set) {
    case 1: return (long long)((double)h * 0.5 + 0.5);
    case 2: return 2 * h + 1;
    case 3: return h < 3 ? 3 : h;
    case 4: return h > 2 ? 2 : h;
    case 5:
        q = (long long)((double)h * 0.5 + 0.5) - 1;
        if (q < 1) q = 1;
        if (q > 6) q = 6;
        return q;
    default: return h;   /* (no rule) */
    }
}
static GameLifeRule taken(void) {
    GameLifeRule r;
    memset(&r, 0, sizeof r);
    r.side = GAME_RULE_TAKEN;
    return r;
}

int main(void) {
    put64(LINK, 0x84b6c460ull);
    put64(LINK + 0x10, LINK + 0x8000);
    memcpy(hos_guest_range(LINK + 0x8000 + 0x58, 7), "Player", 7);
    put64(LINK + 0x1c10, LINK + 0x9000);
    put64(LINK + 0x1c18, LINK + 0x9100);
    put32(LINK + 0x9100 + 8, 60);
    for (int set = 0; set <= 5; set++) {
        GameLifeRule r[3] = {taken(), taken(), taken()};
        int n = 1;
        if (set == 1) r[0].has_scale = 1, r[0].scale = 0.5;
        if (set == 2) r[0].has_scale = 1, r[0].scale = 2, r[0].has_add = 1, r[0].add = 1;
        if (set == 3) r[0].has_min = 1, r[0].min = 3;
        if (set == 4) r[0].has_max = 1, r[0].max = 2;
        if (set == 5) {   /* (three rules: the scale, the add, then min and max) */
            r[0].has_scale = 1, r[0].scale = 0.5;
            r[1].has_add = 1, r[1].add = -1;
            r[2].has_min = 1, r[2].min = 1, r[2].has_max = 1, r[2].max = 6;
            n = 3;
        }
        CHECK(game_rules_life_set(r, set ? n : 0));
        for (setting = 0; setting < 4; setting++)
            for (protection = 0; protection < 2; protection++)
                for (uint32_t old = 1; old <= 40; old++)
                    for (uint32_t hit = 0; hit <= 60; hit++) {
                        const uint32_t next = hit >= old ? 0 : old - hit;
                        uint32_t want = next;
                        if (hit) {
                            const long long q = ref(set, hit);
                            long long d = q;
                            if (setting == 0) d = (q + 1) / 2;
                            if (setting >= 2) d = q << (setting - 1);
                            want = (uint32_t)(d >= (long long)old ? 0 : (long long)old - d);
                            if (protection && want < old) want = old;
                        }
                        put32(LINK + 0x9000 + 8, old);
                        for (int tries = 0; tries < 2; tries++) {   /* (the second: a failed CAS, w12 from w9 again) */
                            Ctx c;
                            memset(&c, 0, sizeof c);
                            c.x[19] = LINK, c.x[13] = LINK + 0x9000 + 8, c.x[11] = old, c.x[12] = next, c.x[9] = hit;
                            site(&c);
                            if ((uint32_t)c.x[12] != want)
                                fprintf(stderr, "set %d setting %d protection %d old %u hit %u: %u, want %u\n", set,
                                        setting, protection, old, hit, (uint32_t)c.x[12], want);
                            CHECK((uint32_t)c.x[12] == want && c.x[9] == hit && c.x[11] == old);
                        }
                    }
    }
    CHECK(hos_table_readers_rules_life == 0);
    puts("PASS: the mods' damage rules first, then the Debug tab's scale of the hit they made, then heart protection");
    return 0;
}
