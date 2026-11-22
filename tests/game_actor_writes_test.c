/* The mods' writes to actors (host/game/actors.c's game_actors_writes and the site actors.write's C) over made-up guest
   memory, for tests/test_game_actors.py: GameActors of its own (their class, components, a life component with its
   life and maximum, and a character controller whose class has the game's change-position method at its slot), the
   site's inline C as nx2/hooks.py emits it (hooks_lines.h), and game_call recorded instead of run. Nothing of the game:
   the layout is the one host/game/actors.h and rules.h name. */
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
void hos_log(const char *fmt, ...) { (void)fmt; }

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static int32_t get32(uint64_t a) {
    int32_t v;
    memcpy(&v, hos_guest_range(a, 4), 4);
    return v;
}

/* ---- the host's side of the sites and tables (host/game/sites.c's place) ---- */
static HosSiteFn update_fn;
int hos_site_set(const char *name, HosSiteFn fn) {
    if (strcmp(name, "actors.update")) return 0;
    update_fn = fn;
    return 1;
}
extern const void *volatile hos_actor_writes_table;   /* (host/game/actors.c's: the table the site reads) */
volatile uint32_t hos_table_readers_actors_writes;
extern const void *volatile hos_actor_lights_table;   /* (and the lights') */
volatile uint32_t hos_table_readers_actors_lights;
static int nlights_published, nlights_null;
static const void *published_tables[64];   /* (kept, never freed here: a test reads an old one after it was replaced) */
static int npublished, nnull;
int hos_table_publish(const char *name, const void *table) {
    if (!strcmp(name, "actors.lights")) {   /* (kept, never freed here) */
        __atomic_store_n(&hos_actor_lights_table, table, __ATOMIC_SEQ_CST);
        if (table) nlights_published++;
        else nlights_null++;
        return 1;
    }
    if (strcmp(name, "actors.writes")) return 1;   /* (rules.c's table, linked for the actors' types: unused here) */
    __atomic_store_n(&hos_actor_writes_table, table, __ATOMIC_SEQ_CST);
    if (table && npublished < 64) published_tables[npublished++] = table;
    if (!table) nnull++;
    return 1;
}
int game_has(uint64_t fn) {
    return fn == GAME_ACTOR_UPDATE || fn == GAME_RULES_LIFE_APPLY || fn == GAME_CCT_CHANGE_POSITION ||
           fn == GAME_CCT_CHANGE_ROTATION || fn == GAME_CCT_SET_VELOCITY || fn == GAME_BODY_SET_VELOCITY ||
           fn == GAME_BODY_SET_TRANSFORM || fn == GAME_QUERY_SHOOTABLE_STATE || fn == GAME_ACTOR_REGISTER_DAMAGE;
}
/* (the game's methods, recorded: what host/game/actors.c's writes called them with; v the floats x1 points at) */
static struct { int n; uint64_t fn, sp, x0, x1, x2; int nargs; float v[12]; Ctx *c; } called;
static int damage_calls, damage_total, requeue_during_call;
static GameActorWrite during_call;
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    (void)ret;
    called.n++, called.fn = fn, called.sp = sp, called.c = c, called.nargs = nargs;
    CHECK(nargs == 2 || (nargs == 3 && (fn == GAME_BODY_SET_VELOCITY || fn == GAME_ACTOR_REGISTER_DAMAGE)));
    called.x0 = args[0], called.x1 = args[1], called.x2 = nargs == 3 ? args[2] : 0x5555;
    if (fn == GAME_ACTOR_REGISTER_DAMAGE) {
        CHECK(args[1] == 0 && args[2] == sp && sp < c->x[31] && !(sp & 15));
        const uint32_t *r = hos_guest_range(args[2], 0x28);
        CHECK(r && r[0] > 0 && r[5] == 9 && r[8] == 1 && r[9] == 1);
        CHECK(!r[1] && !r[2] && !r[3] && !r[4] && !r[6] && !r[7]);
        damage_calls++, damage_total += r[0];
        if (requeue_during_call) {
            requeue_during_call = 0;
            CHECK(game_actors_writes(&during_call, 1) == 1);
        }
    } else memcpy(called.v, hos_guest_range(args[1], 48), 48);
    return 1;
}

/* the site's C, as the lift emits it */
#include "hooks_lines.h"

/* ---- actors: each 0x4000 bytes of the heap: the actor, its components at +0x1000, its life component at +0x2000, its
   controller's chain at +0x3000 ---- */
#define ACTOR(i) (HEAP + 0x4000u * (uint64_t)(i))
#define LIFE_AT(i) (ACTOR(i) + 0x2000 + 0x900 + 8)
#define CONTROLLER(i) (ACTOR(i) + 0x3300)
static void actor(int i, const char *type, int life, int max, int movable) {
    const uint64_t a = ACTOR(i), comps = a + 0x1000, lc = a + 0x2000;
    memset(hos_guest_range(a, 0x4000), 0, 0x4000);
    put64(a, GAME_ACTOR_VTABLE);
    put64(a + GAME_ACTOR_COMPONENTS_AT, comps);
    put64(comps + GAME_ACTOR_LIFE_COMPONENT_AT, lc);
    put64(lc, GAME_LIFE_VTABLE);
    put64(lc + GAME_ACTOR_INTERNAL_DAMAGE_AT + 8, a);
    put64(lc + GAME_LIFE_RESOURCE_AT, lc + 0x800);
    memcpy(hos_guest_range(lc + 0x800 + GAME_RESOURCE_NAME_AT, strlen(type) + 1), type, strlen(type) + 1);
    put64(lc + GAME_LIFE_CURRENT_AT, lc + 0x900);
    put32(lc + 0x900 + 8, (uint32_t)life);
    put64(lc + GAME_LIFE_MAX_AT, lc + 0xa00);
    put32(lc + 0xa00 + 8, (uint32_t)max);
    if (!movable) return;
    /* (components +0x50 -> +0x20 -> +0x10 -> +0x08: the controller, whose class has the method at +0xe8) */
    put64(comps + 0x50, a + 0x3000);
    put64(a + 0x3000 + 0x20, a + 0x3100);
    put64(a + 0x3100 + 0x10, a + 0x3200);
    put64(a + 0x3200 + 0x08, CONTROLLER(i));
    put64(CONTROLLER(i), a + 0x3400);
    put64(a + 0x3400 + GAME_CCT_CHANGE_POSITION_SLOT, GAME_CCT_CHANGE_POSITION);
    put64(a + 0x3400 + GAME_CCT_CHANGE_ROTATION_SLOT, GAME_CCT_CHANGE_ROTATION);
    put64(a + 0x3400 + GAME_CCT_SET_VELOCITY_SLOT, GAME_CCT_SET_VELOCITY);
    put64(comps + GAME_ACTOR_MODEL_AT, a + 0x3600);   /* (a model controller, shown) */
    memcpy(hos_guest_range(a + 0x3600 + GAME_MODEL_SHOWN_AT, 1), "\1", 1);
}
/* a physics object: no controller, a main rigid body (components +0x50 -> +0x20 -> +0x190) and a rotation and position
   of its frame's (the identity, (1, 2, 3)) */
#define BODY(i) (ACTOR(i) + 0x3700)
static void physics(int i, const char *type) {
    actor(i, type, 4, 4, 0);
    const uint64_t a = ACTOR(i), comps = a + 0x1000;
    put64(comps + 0x50, a + 0x3000);
    put64(a + 0x3000 + 0x20, a + 0x3100);
    put64(a + 0x3100 + GAME_BODIES_MAIN_AT, BODY(i));
    float m[9];
    game_rotation_from_angles(0, 0, 0, m);
    memcpy(hos_guest_range(a + GAME_ACTOR_ROT_AT, 36), m, 36);
    const float p[3] = {1, 2, 3};
    memcpy(hos_guest_range(a + GAME_ACTOR_POS_AT, 12), p, 12);
}

static Ctx ctx_of(int i) {   /* (the game's job thread at GameActor's method: x0 the actor, its stack in the heap) */
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = ACTOR(i);
    c.x[31] = HEAP + 0x80000;
    return c;
}
static void updated(int i) {   /* (the actor's frame: the record's site, then the writes' site, as the table orders them) */
    Ctx c = ctx_of(i);
    if (update_fn) update_fn(&c);
    hook_write(&c);
}
static int64_t frame;
static void poll(void) { game_actors_poll(NULL, NULL, ++frame); }
static const GameActor *of(int i) {
    for (int k = 0; k < game_actors_count(); k++)
        if (game_actors_at(k)->address == ACTOR(i)) return game_actors_at(k);
    return NULL;
}
static GameActorWrite life_write(int i, int life) {
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = of(i)->id, w.generation = of(i)->generation, w.what = GAME_ACTOR_WRITE_LIFE, w.life = life;
    return w;
}
static GameActorWrite pos_write(int i, float x, float y, float z) {
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = of(i)->id, w.generation = of(i)->generation, w.what = GAME_ACTOR_WRITE_POS;
    w.pos[0] = x, w.pos[1] = y, w.pos[2] = z;
    return w;
}

int main(void) {
    CHECK(game_actors_features() == (GAME_ACTORS_LIST | GAME_ACTORS_LIFE | GAME_ACTORS_WRITE_LIFE | GAME_ACTORS_WRITE_POS |
                                     GAME_ACTORS_WRITE_ROT | GAME_ACTORS_WRITE_VEL | GAME_ACTORS_WRITE_SHOWN |
                                     GAME_ACTORS_LIGHT | GAME_ACTORS_DAMAGE));
    game_actors_watch(1);
    actor(1, "Enemy_Octorok", 8, 8, 1);
    actor(2, "Enemy_Keese", 4, 4, 0);
    actor(3, "Player", 12, 12, 1);
    actor(4, "Enemy_Peahat", 0, 16, 1);
    for (int i = 1; i <= 4; i++) updated(i);
    poll();
    CHECK(game_actors_count() == 4);

    /* what each can take: life (not Link's, not a defeated one's), position (a character controller) */
    CHECK(game_actor_can_write(of(1)->id, of(1)->generation, GAME_ACTOR_WRITE_LIFE | GAME_ACTOR_WRITE_POS));
    CHECK(game_actor_can_write(of(2)->id, of(2)->generation, GAME_ACTOR_WRITE_LIFE));
    CHECK(!game_actor_can_write(of(2)->id, of(2)->generation, GAME_ACTOR_WRITE_POS));
    CHECK(!game_actor_can_write(of(3)->id, of(3)->generation, GAME_ACTOR_WRITE_LIFE));
    CHECK(game_actor_can_write(of(3)->id, of(3)->generation, GAME_ACTOR_WRITE_POS));
    CHECK(!game_actor_can_write(of(4)->id, of(4)->generation, GAME_ACTOR_WRITE_LIFE));
    CHECK(!game_actor_can_write(of(1)->id, of(1)->generation + 1, GAME_ACTOR_WRITE_LIFE));
    CHECK(game_actor_controller(ACTOR(1)) == CONTROLLER(1) && !game_actor_controller(ACTOR(2)));

    /* nothing queued: nothing published, and the site's C is its relaxed load */
    CHECK(game_actors_writes(NULL, 0) == 0 && !npublished && !hos_actor_writes_table);
    updated(1);
    CHECK(get32(LIFE_AT(1)) == 8 && !called.n);

    /* the frame's writes: one actor's two merged, one above its maximum (held to it at the write), a stale handle left
       out. Nothing is written until the actor's own update */
    GameActorWrite w[4] = {life_write(1, 5), pos_write(1, 1.0f, 2.0f, -3.0f), life_write(2, 9), life_write(1, 5)};
    w[3].generation += 7;
    CHECK(game_actors_writes(w, 4) == 3 && npublished == 1 && hos_actor_writes_table);
    CHECK(get32(LIFE_AT(1)) == 8 && get32(LIFE_AT(2)) == 4 && !called.n);
    updated(2);
    CHECK(get32(LIFE_AT(2)) == 4);   /* (9 held to its maximum) */
    put32(LIFE_AT(2), 1);
    updated(2);                      /* (taken once: a second update does not write again) */
    CHECK(get32(LIFE_AT(2)) == 1);
    updated(3);                      /* (an actor with no write: untouched) */
    CHECK(get32(LIFE_AT(3)) == 12 && !called.n);
    updated(1);
    CHECK(get32(LIFE_AT(1)) == 5 && called.n == 1 && called.fn == GAME_CCT_CHANGE_POSITION && called.x0 == CONTROLLER(1));
    CHECK(called.v[0] == 1.0f && called.v[1] == 2.0f && called.v[2] == -3.0f && called.v[3] == 0.0f);
    CHECK(called.x1 == called.sp && called.sp < HEAP + 0x80000 && !(called.sp & 0xf));   /* (below the caller's stack) */
    /* the next frame: both made, the table taken back */
    poll();
    CHECK(game_actors_writes(NULL, 0) == 0 && !hos_actor_writes_table && nnull == 1);
    unsigned made, dropped;
    game_actors_writes_counts(&made, &dropped);
    CHECK(made == 2 && dropped == 0);
    CHECK(game_actors_writes(NULL, 0) == 0 && nnull == 1);   /* (nothing pending: nothing done) */

    /* a write its actor does not take: kept for GAME_ACTOR_WRITE_FRAMES frames, then dropped; a site that loaded the
       table late cannot take it then */
    GameActorWrite late = life_write(1, 6);
    CHECK(game_actors_writes(&late, 1) == 1);
    const void *first = hos_actor_writes_table;
    for (int i = 1; i < GAME_ACTOR_WRITE_FRAMES; i++) {
        game_actors_writes(NULL, 0);
        CHECK(hos_actor_writes_table && hos_actor_writes_table != first);   /* (handed on, a new table each frame) */
    }
    const void *last = hos_actor_writes_table;
    game_actors_writes(NULL, 0);
    CHECK(!hos_actor_writes_table);
    game_actors_writes_counts(&made, &dropped);
    CHECK(made == 2 && dropped == 1);
    Ctx c1 = ctx_of(1);
    hos_actor_writes(&c1, last, ACTOR(1));
    hos_actor_writes(&c1, first, ACTOR(1));
    CHECK(get32(LIFE_AT(1)) == 5);

    /* handed on: a site still holding the table before cannot take it, the new table's can */
    GameActorWrite again = life_write(1, 7);
    game_actors_writes(&again, 1);
    const void *before = hos_actor_writes_table;
    game_actors_writes(NULL, 0);
    CHECK(hos_actor_writes_table && hos_actor_writes_table != before);
    hos_actor_writes(&c1, before, ACTOR(1));
    CHECK(get32(LIFE_AT(1)) == 5);
    updated(1);
    CHECK(get32(LIFE_AT(1)) == 7);
    game_actors_writes(NULL, 0);
    CHECK(!hos_actor_writes_table);

    /* a later write of the same field in another frame, before the update, wins */
    GameActorWrite a1 = life_write(1, 2), a2 = life_write(1, 3);
    game_actors_writes(&a1, 1);
    game_actors_writes(&a2, 1);
    updated(1);
    CHECK(get32(LIFE_AT(1)) == 3);
    game_actors_writes(NULL, 0);

    /* another actor in its memory before the update (its components elsewhere): not written, dropped */
    GameActorWrite k = life_write(2, 3);
    game_actors_writes(&k, 1);
    put64(ACTOR(2) + GAME_ACTOR_COMPONENTS_AT, ACTOR(2) + 0x1800);
    updated(2);
    CHECK(get32(LIFE_AT(2)) == 1);
    game_actors_writes(NULL, 0);
    game_actors_writes_counts(&made, &dropped);
    CHECK(dropped == 2);

    /* a controller gone before the update: not moved, dropped */
    GameActorWrite p = pos_write(3, 4.0f, 5.0f, 6.0f);
    game_actors_writes(&p, 1);
    put64(ACTOR(3) + 0x3400 + GAME_CCT_CHANGE_POSITION_SLOT, 0x1234);
    const int calls = called.n;
    updated(3);
    CHECK(called.n == calls);
    game_actors_writes(NULL, 0);
    game_actors_writes_counts(&made, &dropped);
    CHECK(dropped == 3 && !hos_actor_writes_table);

    /* more writes of one actor in a frame than GAME_ACTOR_WRITES_MAX: one pending write, the last value */
    static GameActorWrite many[GAME_ACTOR_WRITES_MAX + 8];
    int nmany = 0;
    for (int i = 0; i < GAME_ACTOR_WRITES_MAX + 8; i++) many[nmany++] = life_write(1, 1 + (i % 8));
    CHECK(game_actors_writes(many, nmany) == nmany);   /* (one actor: every one merged into one write) */
    updated(1);
    CHECK(get32(LIFE_AT(1)) == 1 + ((GAME_ACTOR_WRITES_MAX + 7) % 8));
    game_actors_writes(NULL, 0);
    CHECK(!hos_actor_writes_table);

    /* rotation, velocity and shown, each the game's own way: a character's controller methods (OneShotCctChangeRotation's,
       ExecutePhysicsCctSetLinearVelocityMps's), a physics object's rigid body (its transform set whole, with the
       position or rotation of its frame; its velocity with OneShotPhysicsRigidBodySetVelocityMps's setter), the model's
       shown byte and its change bit as OneShotSetModelVisible sets them */
    physics(5, "Obj_Pot");
    for (int i = 1; i <= 5; i++) updated(i);
    poll();
    const GameActor *pot = of(5), *oct = of(1);
    CHECK(pot && oct && (pot->have & GAME_ACTOR_ROT) && (pot->have & GAME_ACTOR_POS));
    CHECK(game_actor_can_write(pot->id, pot->generation, GAME_ACTOR_WRITE_POS | GAME_ACTOR_WRITE_ROT | GAME_ACTOR_WRITE_VEL));
    CHECK(!game_actor_can_write(pot->id, pot->generation, GAME_ACTOR_WRITE_SHOWN));   /* (no model) */
    CHECK(game_actor_can_write(oct->id, oct->generation, GAME_ACTOR_WRITE_ROT | GAME_ACTOR_WRITE_VEL | GAME_ACTOR_WRITE_SHOWN));
    CHECK(!game_actor_can_write(of(2)->id, of(2)->generation, GAME_ACTOR_WRITE_ROT) &&
          !game_actor_can_write(of(2)->id, of(2)->generation, GAME_ACTOR_WRITE_VEL));   /* (neither) */
    GameActorWrite r;
    memset(&r, 0, sizeof r);
    r.id = oct->id, r.generation = oct->generation, r.what = GAME_ACTOR_WRITE_ROT | GAME_ACTOR_WRITE_SHOWN;
    game_rotation_from_angles(90, 0, 0, r.rot);
    r.shown = 0;
    GameActorWrite v = r;
    v.what = GAME_ACTOR_WRITE_VEL, v.vel[0] = 0, v.vel[1] = 12, v.vel[2] = 0;   /* (merged into r's actor) */
    GameActorWrite pw[3] = {r, v, pos_write(5, 7, 8, 9)};
    CHECK(game_actors_writes(pw, 3) == 3);
    int before_calls = called.n;
    updated(1);
    CHECK(called.n == before_calls + 2 && called.fn == GAME_CCT_SET_VELOCITY && called.x0 == CONTROLLER(1) &&
          called.v[1] == 12.0f);   /* (the rotation's call first, then the velocity's) */
    uint8_t shown = 9;
    uint32_t dirty = 0;
    memcpy(&shown, hos_guest_range(ACTOR(1) + 0x3600 + GAME_MODEL_SHOWN_AT, 1), 1);
    memcpy(&dirty, hos_guest_range(ACTOR(1) + 0x3600 + GAME_MODEL_DIRTY_AT, 4), 4);
    CHECK(shown == 0 && (dirty & GAME_MODEL_DIRTY_SHOWN));
    updated(5);   /* (the pot moved: its body's transform, its rotation of the frame and the new point, by rows) */
    CHECK(called.fn == GAME_BODY_SET_TRANSFORM && called.x0 == BODY(5) && called.x1 == called.sp);
    CHECK(called.v[0] == 1 && called.v[3] == 7 && called.v[5] == 1 && called.v[7] == 8 && called.v[10] == 1 && called.v[11] == 9);
    game_actors_writes(NULL, 0);
    /* the rotation alone, with the controller: its method, given the 3x3 by rows */
    GameActorWrite r2 = r;
    r2.what = GAME_ACTOR_WRITE_ROT;
    game_actors_writes(&r2, 1);
    updated(1);
    CHECK(called.fn == GAME_CCT_CHANGE_ROTATION && called.x0 == CONTROLLER(1) && called.v[2] > 0.999f && called.v[8] < 1e-3f);
    game_actors_writes(NULL, 0);
    /* the pot's velocity: the body's setter, its third argument 0; its rotation: the transform with its frame's point */
    GameActorWrite pv;
    memset(&pv, 0, sizeof pv);
    pv.id = pot->id, pv.generation = pot->generation, pv.what = GAME_ACTOR_WRITE_VEL, pv.vel[1] = 5;
    game_actors_writes(&pv, 1);
    updated(5);
    CHECK(called.fn == GAME_BODY_SET_VELOCITY && called.nargs == 3 && called.x0 == BODY(5) && called.x2 == 0 &&
          called.v[1] == 5.0f);
    game_actors_writes(NULL, 0);
    GameActorWrite pr = pv;
    pr.what = GAME_ACTOR_WRITE_ROT;
    game_rotation_from_angles(0, 0, 90, pr.rot);
    game_actors_writes(&pr, 1);
    updated(5);
    CHECK(called.fn == GAME_BODY_SET_TRANSFORM && called.v[3] == 1 && called.v[7] == 2 && called.v[11] == 3 &&
          called.v[1] < -0.999f);
    game_actors_writes(NULL, 0);
    /* a physics object whose frame rotation is torn by its update: its rotation's write is not made */
    GameActorWrite pr2 = pr;
    game_actors_writes(&pr2, 1);
    memset(hos_guest_range(ACTOR(5) + GAME_ACTOR_ROT_AT, 36), 0xff, 36);
    before_calls = called.n;
    updated(5);
    CHECK(called.n == before_calls);
    game_actors_writes(NULL, 0);
    CHECK(!hos_actor_writes_table);

    /* a write by address (player.setPosition's: Link's actor, held by the player service, not by a handle): made by his
       own update through his controller; an address that is no GameActor, or not 8-aligned, is left out */
    put64(ACTOR(3) + 0x3400 + GAME_CCT_CHANGE_POSITION_SLOT, GAME_CCT_CHANGE_POSITION);   /* (his controller back) */
    GameActorWrite link;
    memset(&link, 0, sizeof link);
    link.address = ACTOR(3), link.what = GAME_ACTOR_WRITE_POS, link.pos[0] = 10, link.pos[1] = 20, link.pos[2] = 30;
    GameActorWrite stray = link, odd = link;
    stray.address = ACTOR(9), odd.address = ACTOR(3) + 4;   /* (memory with no GameActor; misaligned) */
    GameActorWrite by_address[3] = {link, stray, odd};
    CHECK(game_actors_writes(by_address, 3) == 1 && hos_actor_writes_table);
    before_calls = called.n;
    updated(3);
    CHECK(called.n == before_calls + 1 && called.fn == GAME_CCT_CHANGE_POSITION && called.x0 == CONTROLLER(3) &&
          called.v[0] == 10.0f && called.v[1] == 20.0f && called.v[2] == 30.0f);
    game_actors_writes(NULL, 0);
    CHECK(!hos_actor_writes_table);

    /* lights: an actor with a Shootable component (components +0x3d0) only; the query's answer at its store, for a node
       whose actor (node +8 -> +8 -> +0x1f0) was lit, is lit for GAME_ACTOR_LIGHT_FRAMES frames, every other the game's */
    physics(6, "Weapon_Bomb");
    put64(ACTOR(6) + 0x1000 + GAME_ACTOR_SHOOTABLE_AT, ACTOR(6) + 0x3800);
    updated(6);
    poll();
    const GameActor *bomb = of(6);
    CHECK(bomb && game_actor_can_light(bomb->id, bomb->generation));
    CHECK(!game_actor_can_light(of(1)->id, of(1)->generation) && !game_actor_can_light(bomb->id, bomb->generation + 1));
    /* (two query nodes in the heap: one of the bomb's tree, one of the Octorok's; the site's x0 is a node + 0x20) */
    const uint64_t node_bomb = HEAP + 0x90000, node_oct = HEAP + 0x90100, answer = HEAP + 0x90200;
    put64(node_bomb + 8, HEAP + 0x90300), put64(HEAP + 0x90300 + 8, HEAP + 0x90400),
        put64(HEAP + 0x90400 + GAME_QUERY_NODE_ACTOR_AT, ACTOR(6));
    put64(node_oct + 8, HEAP + 0x90500), put64(HEAP + 0x90500 + 8, HEAP + 0x90600),
        put64(HEAP + 0x90600 + GAME_QUERY_NODE_ACTOR_AT, ACTOR(1));
    put64(node_bomb + GAME_QUERY_ANSWER_AT, answer), put64(node_oct + GAME_QUERY_ANSWER_AT, answer);
    Ctx q;
    memset(&q, 0, sizeof q);
    /* nothing lit: nothing published, the site's C its relaxed load, the game's answer stays */
    game_actors_lights_frame();
    CHECK(!nlights_published && !hos_actor_lights_table);
    q.x[0] = node_bomb + GAME_QUERY_ANSWER_AT, q.x[19] = 0;
    hook_light(&q);
    CHECK(q.x[19] == 0);
    CHECK(game_actors_light(bomb->id, bomb->generation) && !game_actors_light(of(1)->id, of(1)->generation));
    CHECK(!hos_actor_lights_table);   /* (published by the frame, after the mods' update) */
    for (int f = 0; f < GAME_ACTOR_LIGHT_FRAMES; f++) {
        game_actors_lights_frame();
        CHECK(hos_actor_lights_table);
        q.x[0] = node_bomb + GAME_QUERY_ANSWER_AT, q.x[19] = 5;
        hook_light(&q);
        CHECK(q.x[19] == GAME_SHOOTABLE_LIT);
        q.x[0] = node_oct + GAME_QUERY_ANSWER_AT, q.x[19] = 5;
        hook_light(&q);
        CHECK(q.x[19] == 5);   /* (another actor's query: the game's) */
    }
    CHECK(nlights_published == 1);   /* (one table for its frames: nothing changed between) */
    game_actors_lights_frame();
    CHECK(!hos_actor_lights_table && nlights_null == 1);
    q.x[0] = node_bomb + GAME_QUERY_ANSWER_AT, q.x[19] = 0;
    hook_light(&q);
    CHECK(q.x[19] == 0);
    game_actors_lights_frame();   /* (nothing lit: nothing more done) */
    CHECK(nlights_null == 1);
    /* another actor in the bomb's memory (its components elsewhere) while lit: the game's answer */
    CHECK(game_actors_light(bomb->id, bomb->generation));
    game_actors_lights_frame();
    const void *held = hos_actor_lights_table;
    put64(ACTOR(6) + GAME_ACTOR_COMPONENTS_AT, ACTOR(6) + 0x1800);
    q.x[0] = node_bomb + GAME_QUERY_ANSWER_AT, q.x[19] = 1;
    CHECK(hos_actor_lights(&q, held, q.x[0], 1) == 1);
    /* a torn node (its chain 0xff...): the game's answer, nothing read where a wrap would land */
    put64(node_bomb + 8, ~0ULL);
    put64(ACTOR(6) + GAME_ACTOR_COMPONENTS_AT, ACTOR(6) + 0x1000);
    CHECK(hos_actor_lights(&q, held, node_bomb + GAME_QUERY_ANSWER_AT, 3) == 3);
    CHECK(hos_actor_lights(&q, held, 0x10, 3) == 3);
    /* Native hits remain separate, and calling the registrar never writes health directly. */
    actor(10, "Enemy_Tektite", 8, 8, 0);
    updated(10), poll();
    GameActorWrite hits[2] = {life_write(10, 0), life_write(10, 0)};
    hits[0].what = hits[1].what = GAME_ACTOR_WRITE_DAMAGE;
    hits[0].damage = 2, hits[1].damage = 3;
    hits[0].damage_source_id = hits[1].damage_source_id = of(1)->id;
    hits[0].damage_source_generation = hits[1].damage_source_generation = of(1)->generation;
    CHECK(game_actors_writes(hits, 2) == 2 && damage_calls == 0);
    updated(10);
    CHECK(damage_calls == 2 && damage_total == 5 && get32(LIFE_AT(10)) == 8);
    CHECK(called.x0 == ACTOR(10) + 0x2000 + GAME_ACTOR_INTERNAL_DAMAGE_AT);
    updated(10);
    CHECK(damage_calls == 2);
    game_actors_writes(NULL, 0);
    /* A main-thread publication while a native call is in flight must not reuse its ticket. */
    during_call = hits[1];
    requeue_during_call = 1;
    CHECK(game_actors_writes(hits, 1) == 1);
    updated(10);
    CHECK(damage_calls == 3);
    updated(10);
    CHECK(damage_calls == 4 && damage_total == 10);
    updated(10);
    CHECK(damage_calls == 4);
    game_actors_writes(NULL, 0);
    /* Health can reach zero between the snapshot and the update; do not register a hit on a corpse. */
    CHECK(game_actors_writes(hits, 1) == 1);
    put32(LIFE_AT(10), 0);
    updated(10);
    CHECK(damage_calls == 4);
    game_actors_writes(NULL, 0);
    put32(LIFE_AT(10), 8);
    updated(10), poll();
    hits[0].generation = of(10)->generation;
    /* The source is any actor, but it must still be the same actor when the worker takes the hit. */
    CHECK(game_actors_writes(hits, 1) == 1);
    put64(ACTOR(1) + GAME_ACTOR_COMPONENTS_AT, ACTOR(1) + 0x2200);
    updated(10);
    CHECK(damage_calls == 4);
    game_actors_writes(NULL, 0);
    put64(ACTOR(1) + GAME_ACTOR_COMPONENTS_AT, ACTOR(1) + 0x1000);
    CHECK(game_actors_writes(hits, 1) == 1);
    put64(ACTOR(10) + 0x1000 + GAME_ACTOR_LIFE_COMPONENT_AT, ACTOR(10) + 0x2100);
    updated(10);
    CHECK(damage_calls == 4);
    game_actors_writes(NULL, 0);
    CHECK(!game_actor_can_write(of(3)->id, of(3)->generation, GAME_ACTOR_WRITE_DAMAGE));
    puts("PASS: actor writes, native damage calls taken once (including in-flight publication), and lights");
    return 0;
}
