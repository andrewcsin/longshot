/* The mods' damage rules on the game's side (host/game/rules.c): one table of rules, applied in C where the game writes an
   actor's life, never by script (the Modding API spec's 8.2: a data rule). The script API's `longshot/rules`
   (host/modapi/rules.c) builds the table from the running mods' rules and publishes it here at the acquire phase.

   Where it applies: the inline site rules.lifeHit (game/<build>/sites.toml, template life_rules_hit of nx2/hooks.py),
   before the damage's compare-and-swap, reads the table published as "rules.life" (host/game/sites.def's HOS_TABLE line)
   and, for a write that lowers a life while one is published, calls hos_rules_life with the actor's life component, the
   life loaded, the life the game is about to write and the hit. A write that does not lower a life (every actor's, every
   frame, most frames) costs one compare; one that does, with no table, a load more. What the damage path is, and how
   sure each part is: docs/dev/reference/actors.md.

   The Debug tab's Damage taken, at the same write after the rule (the site player.lifeHit, host/oot_sites.c), scales the
   hit the rules made, not the game's: hos_rules_hit gives it that hit (the rules first, then the Debug tab's scale, then
   its heart protection).

   How the rules combine, for one hit (the mods' doc, docs/modding/rules.md, says the same):

     1. the rules that apply: those of the hit's side (damage taken: Link's life is lowered; damage dealt: any other
        actor's), whose `where` all hold (the hit actor's type, the source's kind, the hit's size before any rule);
     2. the hit multiplied by every `scale`, in the table's order (the mods' load order, then the order each mod added
        them), then rounded to the nearest quarter heart (halves away from zero);
     3. every `add` added;
     4. clamped: at least the largest `min`, at most the smallest `max` (the smallest max wins when they cross), and
        never below 0 (a rule never heals);
     5. the life written is the life loaded minus that hit, at least 0 and at most the actor's maximum.

   A write that does not lower the life (a heal, the same life) and a hit of 0 (the game lowering a life that is above its
   maximum, a clamp) are never changed. */
#ifndef LONGSHOT_GAME_RULES_H
#define LONGSHOT_GAME_RULES_H
#include <stdint.h>

/* the function whose two life writes the rules' sites are at (build e0f3ccfa: docs/dev/reference/actors.md) */
#define GAME_RULES_LIFE_APPLY 0x804bd8c0ULL

/* an actor's life component, as this build lays it out (the event query QueryActorLife reads the first two) */
#define GAME_LIFE_CURRENT_AT 0x1c10   /* a pointer to the life's parameter; the life is the int at +8 */
#define GAME_LIFE_MAX_AT 0x1c18       /* the same for the maximum */
#define GAME_LIFE_RESOURCE_AT 0x10    /* the actor's resource record; its name, inline, at +0x58 ("Player") */
#define GAME_LIFE_FROM_PLAYER_AT 0x1370   /* bit 0: this frame's hit came from Link (set before the damage's write; the
                                             apply copies it to +0x18b8 after the write, which
                                             QueryGetLastInternalDamageIsDamagedFromPlayer reads: docs/dev/reference/actors.md) */
#define GAME_RESOURCE_NAME_AT 0x58
#define GAME_RULE_TYPE_NAME 64        /* an actor type's name read, its NUL included */
#define GAME_LIFE_VTABLE 0x84b6c460ULL    /* the life component's class (Link's and the others') */

enum { GAME_RULE_TAKEN, GAME_RULE_DEALT };            /* GameLifeRule.side */
enum { GAME_RULE_FROM_PLAYER, GAME_RULE_FROM_OTHER };  /* GameLifeRule.source_kind */

/* one rule, as a mod set it: each part present or not (has) */
typedef struct GameLifeRule {
    uint8_t side;                /* GAME_RULE_TAKEN or GAME_RULE_DEALT */
    uint8_t has_scale, has_add, has_min, has_max;
    uint8_t has_target, has_source_kind, has_damage_min, has_damage_max;
    uint8_t source_kind;         /* GAME_RULE_FROM_* */
    double scale;                /* finite, 0 or more */
    int32_t add, min, max;       /* quarter hearts */
    uint32_t target_hash;        /* the hit actor's type name, by game_flag_hash */
    int32_t damage_min, damage_max;   /* the hit before any rule, in quarter hearts: within these (both included) */
} GameLifeRule;

/* What this build provides: 1 when the damage path the rules' sites are at is in it */
unsigned game_rules_features(void);

/* The rules from now on, in the order they apply (n 0: none, and the sites go back to costing one load). Copied: the
   caller keeps its own. Any thread; the table replaced is freed once no site can still hold it (host/game/sites.h). 1
   when published, 0 when it could not be (no memory: the rules before stay) */
int game_rules_life_set(const GameLifeRule *rules, int n);

/* The rules' arithmetic alone, for one hit (the steps above): the life to write. player: the hit actor is Link; type: its
   type's hash (0 when unknown: a rule with a target never applies then); from: GAME_RULE_FROM_*, or -1 when unknown (a
   rule with a source kind never applies then); cap: the actor's maximum life, or a negative number when unknown.
   Pure: tests/game_rules_test.c calls it over made-up hits */
uint32_t game_rules_life_apply(const GameLifeRule *rules, int n, int player, uint32_t type, int from, uint32_t old,
                               uint32_t next, uint32_t hit, int64_t cap);
/* Steps 1 to 3's hit alone: the hit the rules make of hit (0 or more), or -1 when no rule applies to it (or hit is 0) */
int64_t game_rules_hit(const GameLifeRule *rules, int n, int player, uint32_t type, int from, uint32_t hit);

/* The type hash of an actor's life component (its resource's name, game_flag_hash), 0 when it cannot be read; name, when
   not NULL, gets the name (cap bytes, NUL included). Bounded reads: any thread */
uint32_t game_life_type(uint64_t component, char *name, int cap);

/* (the Debug tab's guard at the same write, after the rule: player.lifeHit's callback, host/oot_sites.c) The hit to
   scale: the one the rules made of this write's hit, when they ran for this component, this life and this hit on this
   thread just before (and a table is published), else the game's hit. Read once: the record is spent */
uint32_t hos_rules_hit(uint64_t target, uint32_t old, uint32_t hit);

#endif
