/* The actor service (host/game/actors.c) over made-up guest memory, for tests/test_game_actors.py: GameActors of its own
   (their class, their components, a life component with its resource's name, life and maximum), the site actors.update
   called as the game's job threads would call it, and the poll's events. Nothing of the game: the layout is the one
   host/game/actors.h and rules.h name. */
#include "hos.h"
#include "game/actors.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/rules.h"
#include "game/sites.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
static int logged;
void hos_log(const char *fmt, ...) { (void)fmt, logged++; }

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }

/* ---- the site's host side (host/game/sites.c's place) ---- */
static HosSiteFn update_fn;
int hos_site_set(const char *name, HosSiteFn fn) {
    if (strcmp(name, "actors.update")) return 0;
    update_fn = fn;
    return 1;
}
int game_has(uint64_t fn) { return fn == GAME_ACTOR_UPDATE || fn == GAME_RULES_LIFE_APPLY; }
/* (the writes' call into the game: tests/game_actor_writes_test.c checks those; none is made here) */
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    (void)c, (void)fn, (void)sp, (void)nargs, (void)args, (void)ret;
    return 0;
}
/* (host/game/rules.c is linked for game_life_type, the reader of an actor's type; its table is not used here) */
int hos_table_publish(const char *name, const void *table) { (void)name, (void)table; return 1; }

/* ---- actors: each 0x4000 bytes of the heap: the actor, its components at +0x1000, its life component at +0x2000 ---- */
#define ACTOR(i) (HEAP + 0x4000u * (uint64_t)(i))
static void actor(int i, const char *type, int life, int max) {
    const uint64_t a = ACTOR(i), comps = a + 0x1000, lc = a + 0x2000;
    memset(hos_guest_range(a, 0x4000), 0, 0x4000);
    put64(a, GAME_ACTOR_VTABLE);
    put32(a + GAME_ACTOR_POS_AT, 0x3fc00000u);       /* 1.5 */
    put32(a + GAME_ACTOR_POS_AT + 4, 0x40000000u);   /* 2.0 */
    put32(a + GAME_ACTOR_POS_AT + 8, 0xc0400000u);   /* -3.0 */
    if (!type) return;   /* (no components) */
    put64(a + GAME_ACTOR_COMPONENTS_AT, comps);
    put64(comps + GAME_ACTOR_LIFE_COMPONENT_AT, lc);
    put64(lc, GAME_LIFE_VTABLE);
    put64(lc + GAME_LIFE_RESOURCE_AT, lc + 0x800);
    memcpy(hos_guest_range(lc + 0x800 + GAME_RESOURCE_NAME_AT, strlen(type) + 1), type, strlen(type) + 1);
    if (life < 0) return;
    put64(lc + GAME_LIFE_CURRENT_AT, lc + 0x900);
    put32(lc + 0x900 + 8, (uint32_t)life);
    put64(lc + GAME_LIFE_MAX_AT, lc + 0xa00);
    put32(lc + 0xa00 + 8, (uint32_t)max);
}
static void set_life(int i, int life) { put32(ACTOR(i) + 0x2000 + 0x900 + 8, (uint32_t)life); }

static void updated(int i) {   /* (the game's job thread, at GameActor's method) */
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = ACTOR(i);
    CHECK(update_fn);
    update_fn(&c);
}

/* ---- the poll's events ---- */
static char said[4096];
static int count_at_event = -1;   /* (the list's length a listener sees: the poll's whole list) */
static void say(const char *what, const GameActor *a) {
    char line[160];
    snprintf(line, sizeof line, "%s %s %u.%u;", what, a->type[0] ? a->type : "-", a->id, a->generation);
    strncat(said, line, sizeof said - strlen(said) - 1);
    count_at_event = game_actors_count();
}
static void on_spawned(void *u, const GameActor *a) { (void)u, say("spawned", a); }
static void on_removed(void *u, const GameActor *a) { (void)u, say("removed", a); }
static void on_died(void *u, const GameActor *a) { (void)u, say("died", a); }
static const GameActorsSink sink = {on_spawned, on_removed, on_died, NULL, NULL, NULL};
static int64_t frame;
static void poll(void) {
    said[0] = 0;
    game_actors_poll(&sink, NULL, ++frame);
}
static const GameActor *of(int i) {
    for (int k = 0; k < game_actors_count(); k++)
        if (game_actors_at(k)->address == ACTOR(i)) return game_actors_at(k);
    return NULL;
}

int main(void) {
    /* (no character controller's method in this made-up build: no position writes) */
    CHECK(game_actors_features() == (GAME_ACTORS_LIST | GAME_ACTORS_LIFE | GAME_ACTORS_WRITE_LIFE | GAME_ACTORS_WRITE_SHOWN));
    /* off: nothing set, nothing read */
    poll();
    CHECK(!update_fn && !said[0] && game_actors_count() == 0);
    game_actors_watch(1);
    CHECK(update_fn && game_actors_watching());

    actor(1, "Enemy_Octorok", 8, 8);
    actor(2, "Enemy_Keese", 4, 4);
    actor(3, NULL, -1, -1);   /* (an actor with no components: no type, no life) */
    updated(1), updated(2), updated(3), updated(2);   /* (twice in a frame: once) */
    poll();
    CHECK(game_actors_count() == 3);
    CHECK(strstr(said, "spawned Enemy_Octorok 1.1;") || strstr(said, "spawned Enemy_Octorok"));
    CHECK(strstr(said, "spawned Enemy_Keese") && strstr(said, "spawned -") && !strstr(said, "removed"));
    const GameActor *a = of(1), *c = of(3);
    CHECK(a && !strcmp(a->type, "Enemy_Octorok") && (a->have & GAME_ACTOR_POS) && a->pos[0] == 1.5f && a->pos[2] == -3.0f);
    CHECK((a->have & GAME_ACTOR_HAS_LIFE) && a->life == 8 && (a->have & GAME_ACTOR_HAS_MAX_LIFE) && a->max_life == 8);
    CHECK(c && !c->type[0] && !(c->have & (GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE)) && (c->have & GAME_ACTOR_POS));
    const uint32_t a_id = a->id, a_gen = a->generation;
    CHECK(game_actors_find(a_id, a_gen) == a && !game_actors_find(a_id, a_gen + 1) && !game_actors_find(0, 1));

    /* a frame where nothing was updated (paused, loading): nothing changes */
    poll();
    poll();
    poll();
    CHECK(!said[0] && game_actors_count() == 3);

    /* a life read each frame; going to 0 dies, once */
    set_life(1, 3);
    updated(1), updated(2), updated(3);
    poll();
    CHECK(!said[0] && of(1)->life == 3);
    set_life(1, 0);
    updated(1), updated(2), updated(3);
    poll();
    CHECK(!strcmp(said, "died Enemy_Octorok 1.1;") || strstr(said, "died Enemy_Octorok"));
    updated(1), updated(2), updated(3);
    poll();
    CHECK(!said[0]);

    /* not updated for GAME_ACTORS_GONE_FRAMES frames that updated others: removed, its handle stale */
    const GameActor *k = of(2);
    const uint32_t k_id = k->id, k_gen = k->generation;
    for (int i = 1; i < GAME_ACTORS_GONE_FRAMES; i++) {
        updated(1), updated(3);
        poll();
        CHECK(!said[0] && of(2));
    }
    updated(1), updated(3);
    poll();
    CHECK(strstr(said, "removed Enemy_Keese") && !of(2) && !game_actors_find(k_id, k_gen));

    /* deleted (its class gone from its memory): removed at once */
    put64(ACTOR(3), 0);
    updated(1);
    poll();
    CHECK(strstr(said, "removed -") && !of(3) && game_actors_count() == 1);

    /* another actor at the same address (a new type there): the old one removed, the new one spawned, a new handle */
    actor(1, "Npc_Mido", 6, 6);
    updated(1);
    poll();
    CHECK(strstr(said, "removed Enemy_Octorok") && strstr(said, "spawned Npc_Mido"));
    CHECK(!game_actors_find(a_id, a_gen) && of(1) && of(1)->generation != a_gen);

    /* an address updated whose memory is not a GameActor is not listed */
    put64(ACTOR(5), 0x1234);
    Ctx x;
    memset(&x, 0, sizeof x);
    x.x[0] = ACTOR(5);
    update_fn(&x);
    updated(1);
    poll();
    CHECK(!said[0] && game_actors_count() == 1);

    /* the events come once the list is whole, removed before spawned: an actor gone and another new in one frame */
    actor(6, "Enemy_Keese", 2, 2);
    put64(ACTOR(1), 0);
    updated(1), updated(6);
    poll();
    CHECK(!strncmp(said, "removed Npc_Mido", 16) && strstr(said, "spawned Enemy_Keese") && count_at_event == 1);
    CHECK(of(6) && !of(1));

    /* another actor of the same type at the same address within the gone frames (a new life component): the old one
       removed, the new one spawned with a new handle, so neither its key nor a death carries over */
    actor(7, "Enemy_Octorok", 8, 8);
    updated(6), updated(7);
    poll();
    const GameActor *o = of(7);
    const uint32_t o_gen = o->generation;
    put64(ACTOR(7) + 0x2000 + GAME_LIFE_RESOURCE_AT, 0);   /* (the old record torn) */
    put64(ACTOR(7) + 0x1000 + GAME_ACTOR_LIFE_COMPONENT_AT, ACTOR(7) + 0x3000);   /* (a new life component) */
    put64(ACTOR(7) + 0x3000, GAME_LIFE_VTABLE);
    put64(ACTOR(7) + 0x3000 + GAME_LIFE_RESOURCE_AT, ACTOR(7) + 0x2800);
    put64(ACTOR(7) + 0x3000 + GAME_LIFE_CURRENT_AT, ACTOR(7) + 0x2900);
    put64(ACTOR(7) + 0x3000 + GAME_LIFE_MAX_AT, ACTOR(7) + 0x2a00);
    updated(6), updated(7);
    poll();
    CHECK(strstr(said, "removed Enemy_Octorok") && strstr(said, "spawned Enemy_Octorok") && of(7)->generation != o_gen);
    CHECK(!game_actors_find(of(7)->id, o_gen));

    /* dead, then alive again at the same address: a new actor (a reused or revived one), and its death is told again */
    set_life(6, 0);
    updated(6), updated(7);
    poll();
    CHECK(strstr(said, "died Enemy_Keese"));
    const uint32_t k6 = of(6)->generation;
    set_life(6, 2);
    updated(6), updated(7);
    poll();
    CHECK(strstr(said, "removed Enemy_Keese") && strstr(said, "spawned Enemy_Keese") && of(6)->generation != k6);
    set_life(6, 0);
    updated(6), updated(7);
    poll();
    CHECK(strstr(said, "died Enemy_Keese"));

    /* a type unreadable at its spawn and readable later: spawned again with the type, so a filter by type hears of it */
    actor(8, NULL, -1, -1);
    updated(6), updated(7), updated(8);
    poll();
    CHECK(strstr(said, "spawned -") && of(8));
    const uint32_t g8 = of(8)->generation;
    actor(8, "Enemy_Peahat", 16, 16);
    updated(6), updated(7), updated(8);
    poll();
    CHECK(strstr(said, "removed -") && strstr(said, "spawned Enemy_Peahat") && of(8)->generation != g8);

    /* every actor's file is its actor file's name ([actor + 0x260], GAME_ACTOR_FILE_AT); an actor with no life component
       has it as its type too; one with a life component keeps its life's name whatever its file is called; a file name
       that is not a word is none. The text is read once (again only when the pointer changes); another file is another
       actor */
    {
        const char *file = "Obj_Pot_A_01", *other = "Npc_Mido_Child", *bad = "Obj Pot!";
        memcpy(hos_guest_range(HEAP + 0xf0000, 16), file, strlen(file) + 1);
        memcpy(hos_guest_range(HEAP + 0xf0100, 16), other, strlen(other) + 1);
        memcpy(hos_guest_range(HEAP + 0xf0200, 16), bad, strlen(bad) + 1);
        actor(20, NULL, -1, -1);
        put64(ACTOR(20) + 0x260, HEAP + 0xf0000);
        actor(21, "NpcCommon", 6, 6);
        put64(ACTOR(21) + 0x260, HEAP + 0xf0100);
        actor(22, NULL, -1, -1);
        put64(ACTOR(22) + 0x260, HEAP + 0xf0200);
        actor(23, NULL, -1, -1);
        put64(ACTOR(23) + 0x260, ~0ull - 3);   /* (torn: past the end) */
        updated(6), updated(7), updated(8), updated(20), updated(21), updated(22), updated(23);
        poll();
        CHECK(strstr(said, "spawned Obj_Pot_A_01") && of(20) && !strcmp(of(20)->type, "Obj_Pot_A_01"));
        CHECK(!strcmp(of(20)->file, "Obj_Pot_A_01"));
        CHECK(of(21) && !strcmp(of(21)->type, "NpcCommon") && !strcmp(of(21)->file, "Npc_Mido_Child"));
        CHECK(of(22) && !of(22)->type[0] && !of(22)->file[0] && of(23) && !of(23)->type[0] && !of(23)->file[0]);
        CHECK(!of(6)->file[0]);   /* (no pointer there: no file) */
        const uint32_t g20 = of(20)->generation, g21 = of(21)->generation;
        updated(6), updated(7), updated(8), updated(20), updated(21), updated(22), updated(23);
        poll();
        CHECK(!said[0] && of(20)->generation == g20);   /* (the same pot the next frame: no event) */
        /* (the text at the same pointer is not read again: an actor's file does not change) */
        memcpy(hos_guest_range(HEAP + 0xf0000, 16), "Obj_Pot_Z_99", 13);
        updated(6), updated(7), updated(8), updated(20), updated(21), updated(22), updated(23);
        poll();
        CHECK(!said[0] && !strcmp(of(20)->file, "Obj_Pot_A_01") && of(20)->generation == g20);
        memcpy(hos_guest_range(HEAP + 0xf0000, 16), file, strlen(file) + 1);
        /* another pointer, another file: the character is another actor, with the same type */
        put64(ACTOR(21) + 0x260, HEAP + 0xf0000);
        updated(6), updated(7), updated(8), updated(20), updated(21), updated(22), updated(23);
        poll();
        CHECK(strstr(said, "removed NpcCommon") && strstr(said, "spawned NpcCommon") && of(21)->generation != g21 &&
              !strcmp(of(21)->file, "Obj_Pot_A_01") && !strcmp(of(21)->type, "NpcCommon"));
    }

    /* off: the site unset, the list emptied; on again, every actor there spawns again */
    game_actors_watch(0);
    CHECK(!update_fn && game_actors_count() == 0 && !game_actors_watching());
    game_actors_watch(1);
    updated(6);
    poll();
    CHECK(strstr(said, "spawned Enemy_Keese") && game_actors_count() == 1);
    /* actors caught half built or half torn down (a working spawner's notes: garbage names and 0xFFFFFFFFFFFFFFFF
       component pointers): every pointer the walk reads is offset with game_peek_at, which refuses a sum that wraps, so
       nothing is read from where a wrapped address would land; they are listed with no type and no life, never a crash */
    {
        uint64_t v = 0;
        CHECK(!game_peek_at(~0ull, 8, &v, 8) && !game_peek_at(~0ull - 4, 8, &v, 8) && !game_peek_at(8, ~0ull - 4, &v, 8));
        actor(10, NULL, -1, -1);
        CHECK(game_peek_at(ACTOR(10), 0, &v, 8) && v == GAME_ACTOR_VTABLE);
        put64(ACTOR(10) + GAME_ACTOR_COMPONENTS_AT, ~0ull);   /* (its components: all ones) */
        actor(11, "Enemy_Torn", 4, 4);
        put64(ACTOR(11) + 0x1000 + GAME_ACTOR_LIFE_COMPONENT_AT, ~0ull - 3);   /* (its life component: past the end) */
        actor(12, "Enemy_Half", 4, 4);
        put64(ACTOR(12) + 0x2000 + GAME_LIFE_RESOURCE_AT, ~0ull - GAME_RESOURCE_NAME_AT + 1);   /* (its resource) */
        put64(ACTOR(12) + 0x2000 + GAME_LIFE_CURRENT_AT, ~0ull - 7);   /* (its life's parameter: + 8 wraps to 0) */
        put64(ACTOR(12) + 0x2000 + GAME_LIFE_MAX_AT, ~0ull);
        actor(13, "Enemy_Garbled", 4, 4);
        static const unsigned char garbage[8] = {0xff, 0x01, 'a', 'b', 0x7f, '-', '?', 0};
        memcpy(hos_guest_range(ACTOR(13) + 0x2000 + 0x800 + GAME_RESOURCE_NAME_AT, 8), garbage, sizeof garbage);
        updated(6), updated(10), updated(11), updated(12), updated(13);
        poll();
        const GameActor *t10 = of(10), *t11 = of(11), *t12 = of(12), *t13 = of(13);
        CHECK(t10 && t11 && t12 && t13);
        CHECK(!t10->type[0] && !(t10->have & (GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE)) && (t10->have & GAME_ACTOR_POS));
        CHECK(!t11->type[0] && !(t11->have & (GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE)));
        CHECK(!t12->type[0] && !(t12->have & (GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE)));
        CHECK(!t13->type[0]);   /* (a name of bytes no type has: not a name) */
        /* and the life rule's reader of the same records (host/game/rules.c): no type, so the game's own hit */
        CHECK(!game_life_type(~0ull, NULL, 0) && !game_life_type(ACTOR(12) + 0x2000, NULL, 0));
    }

    puts("PASS: the actor service's record, list, handles and events over made-up actors");
    return 0;
}
