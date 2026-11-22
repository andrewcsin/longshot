/* The actor service's other fields (host/game/actors.c: rotation, scale, velocity, ground, shown, the liftable's state
   and its events) over made-up guest memory, for tests/test_game_actors.py, and what a half-built or torn actor's memory
   does to it: pointers of 0xffffffffffffffff and names that are not names. Nothing of the game: the layout is the one
   host/game/actors.h names (each offset written out there), the chains as the game's own queries walk them. */
#include "hos.h"
#include "game/actors.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/rules.h"
#include "game/sites.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-3)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
void hos_log(const char *fmt, ...) { (void)fmt; }

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static void putf(uint64_t a, const float *v, int n) { memcpy(hos_guest_range(a, 4u * (unsigned)n), v, 4u * (unsigned)n); }
static void put8(uint64_t a, uint8_t v) { memcpy(hos_guest_range(a, 1), &v, 1); }

static HosSiteFn update_fn;
int hos_site_set(const char *name, HosSiteFn fn) {
    if (strcmp(name, "actors.update")) return 0;
    update_fn = fn;
    return 1;
}
int game_has(uint64_t fn) { return fn == GAME_ACTOR_UPDATE || fn == GAME_RULES_LIFE_APPLY; }
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    (void)c, (void)fn, (void)sp, (void)nargs, (void)args, (void)ret;
    return 0;
}
extern const void *volatile hos_actor_writes_table;
volatile uint32_t hos_table_readers_actors_writes;
int hos_table_publish(const char *name, const void *table) {
    if (!strcmp(name, "actors.writes")) __atomic_store_n(&hos_actor_writes_table, table, __ATOMIC_SEQ_CST);
    return 1;
}

/* ---- actors: each 0x4000 bytes of the heap. The actor; its components at +0x1000; the physics chain at +0x1400 to the
   controller at +0x1700 (its class at +0x1800, its ground state at +0x1900 and +0x1a00); its life component at +0x2000;
   in that component's unused middle, the main rigid body (+0x2b00), the model controller (+0x2c00) and the liftable
   (+0x2d00) ---- */
#define ACTOR(i) (HEAP + 0x4000u * (uint64_t)(i))
#define COMPS(i) (ACTOR(i) + 0x1000)
#define CONTROLLER(i) (ACTOR(i) + 0x1700)
#define BODY(i) (ACTOR(i) + 0x2b00)
#define MODEL(i) (ACTOR(i) + 0x2c00)
#define LIFTABLE(i) (ACTOR(i) + 0x2d00)
enum { WITH_CONTROLLER = 1, WITH_BODY = 2, WITH_MODEL = 4, WITH_LIFTABLE = 8 };

static void actor(int i, const char *type, unsigned with) {
    const uint64_t a = ACTOR(i), comps = COMPS(i), lc = a + 0x2000;
    memset(hos_guest_range(a, 0x4000), 0, 0x4000);
    put64(a, GAME_ACTOR_VTABLE);
    const float pos[3] = {1, 2, 3}, scale[3] = {1, 1, 1};
    float rot[9];
    game_rotation_from_angles(0, 0, 0, rot);
    putf(a + GAME_ACTOR_POS_AT, pos, 3);
    putf(a + GAME_ACTOR_ROT_AT, rot, 9);
    putf(a + GAME_ACTOR_SCALE_AT, scale, 3);
    put64(a + GAME_ACTOR_COMPONENTS_AT, comps);
    put64(comps + GAME_ACTOR_LIFE_COMPONENT_AT, lc);
    put64(lc, GAME_LIFE_VTABLE);
    put64(lc + GAME_LIFE_RESOURCE_AT, lc + 0x800);
    memcpy(hos_guest_range(lc + 0x800 + GAME_RESOURCE_NAME_AT, strlen(type) + 1), type, strlen(type) + 1);
    if (with & (WITH_CONTROLLER | WITH_BODY)) {
        put64(comps + GAME_ACTOR_PHYSICS_AT, a + 0x1400);
        put64(a + 0x1400 + GAME_PHYSICS_BODIES_AT, a + 0x1500);
    }
    if (with & WITH_CONTROLLER) {   /* (+0x10, +0x08: the controller, whose class has the position method at +0xe8) */
        put64(a + 0x1500 + 0x10, a + 0x1600);
        put64(a + 0x1600 + 0x08, CONTROLLER(i));
        put64(CONTROLLER(i), a + 0x1800);
        put64(a + 0x1800 + GAME_CCT_CHANGE_POSITION_SLOT, GAME_CCT_CHANGE_POSITION);
        put64(CONTROLLER(i) + GAME_CCT_STATE_AT, a + 0x1900);   /* (state: index 1, its record's word 0: on the ground) */
        put32(a + 0x1900 + 0x58, 1);
        put64(a + 0x1900 + 0x40 + 8, a + 0x1a00);
        put32(a + 0x1a00 + 0x10, 0);
    }
    if (with & WITH_BODY) put64(a + 0x1500 + GAME_BODIES_MAIN_AT, BODY(i));
    if (with & WITH_MODEL) put64(comps + GAME_ACTOR_MODEL_AT, MODEL(i)), put8(MODEL(i) + GAME_MODEL_SHOWN_AT, 1);
    if (with & WITH_LIFTABLE) put64(comps + GAME_ACTOR_LIFTABLE_AT, LIFTABLE(i)), put8(LIFTABLE(i) + GAME_LIFTABLE_ACTIVE_AT, 1);
}
static void lift(int i, uint32_t state) { put32(LIFTABLE(i) + GAME_LIFTABLE_STATE_AT, state); }

static void updated(int i) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = ACTOR(i);
    c.x[31] = HEAP + 0x80000;
    CHECK(update_fn);
    update_fn(&c);
}
static const GameActor *of(int i) {
    for (int k = 0; k < game_actors_count(); k++)
        if (game_actors_at(k)->address == ACTOR(i)) return game_actors_at(k);
    return NULL;
}

/* ---- the poll's liftable events ---- */
static char said[2048];
static void say(const char *what, const GameActor *a, int fell) {
    char line[96];
    snprintf(line, sizeof line, "%s %u%s;", what, a->id, fell > 0 ? " fell" : "");
    strncat(said, line, sizeof said - strlen(said) - 1);
}
static void on_lifted(void *u, const GameActor *a) { (void)u, say("lifted", a, -1); }
static void on_thrown(void *u, const GameActor *a) {
    (void)u, say("thrown", a, -1);
    CHECK(a->lift == GAME_LIFT_THROWN && a->thrown[1] == 6.0f);
}
static void on_dropped(void *u, const GameActor *a, int fell) { (void)u, say("dropped", a, fell); }
static const GameActorsSink sink = {NULL, NULL, NULL, on_lifted, on_thrown, on_dropped};
static int64_t frame;
static void frame_of(const int *who, int n) {
    for (int k = 0; k < n; k++) updated(who[k]);
    said[0] = 0;
    game_actors_poll(&sink, NULL, ++frame);
}

static void rotation_round_trips(void) {
    static const double angles[][3] = {{0, 0, 0}, {90, 0, 0}, {-135, 20, 0}, {45, -30, 60}, {170, 89, -10}, {12, 90, 0}};
    for (size_t k = 0; k < sizeof angles / sizeof angles[0]; k++) {
        float m[9];
        double y, p, r;
        game_rotation_from_angles(angles[k][0], angles[k][1], angles[k][2], m);
        CHECK(game_rotation_to_angles(m, &y, &p, &r));
        CHECK(NEAR(y, angles[k][0]) && NEAR(p, angles[k][1]) && NEAR(r, angles[k][2]));
    }
    float m[9];
    game_rotation_from_angles(90, 0, 0, m);   /* (yaw 90 faces +x: the third column, forward, is (1, 0, 0)) */
    CHECK(NEAR(m[2], 1) && NEAR(m[5], 0) && NEAR(m[8], 0));
    game_rotation_from_angles(0, 30, 0, m);   /* (pitch up: forward's y positive) */
    CHECK(NEAR(m[5], 0.5) && NEAR(m[8], cos(30 * 3.14159265358979 / 180)));
    double y, p, r;
    game_rotation_from_angles(400, 0, 0, m);  /* (back from -180 up to 180) */
    CHECK(game_rotation_to_angles(m, &y, &p, &r) && NEAR(y, 40));
    m[0] *= 2;                                /* (not a rotation: a torn or scaled record) */
    CHECK(!game_rotation_to_angles(m, &y, &p, &r));
}

int main(void) {
    rotation_round_trips();
    /* (the one check of a pointer plus an offset, flags.c's: a torn pointer's field wraps to no address) */
    CHECK(game_guest_at(HEAP, 8, 8) && !game_guest_at(0xffffffffffffffffull, 8, 4) &&
          !game_guest_at(0xfffffffffffffff8ull, 0x10, 4) && !game_guest_at(0x1000, 0, 8) && !game_guest_at(0, 8, 4));
    game_actors_watch(1);

    /* the fields: a character (controller, model), a physics object (rigid body, model, liftable), and one with none */
    actor(1, "Enemy_Octorok", WITH_CONTROLLER | WITH_MODEL);
    actor(2, "Obj_Pot", WITH_BODY | WITH_MODEL | WITH_LIFTABLE);
    actor(3, "Npc_Plain", 0);
    float rot[9];
    game_rotation_from_angles(90, 10, 0, rot);
    putf(ACTOR(1) + GAME_ACTOR_ROT_AT, rot, 9);
    const float vel[3] = {0.5f, -9.0f, 2.0f}, scale[3] = {2, 2, 2};
    putf(BODY(2) + GAME_BODY_LINEAR_VELOCITY_AT, vel, 3);
    putf(ACTOR(2) + GAME_ACTOR_SCALE_AT, scale, 3);
    const int all[] = {1, 2, 3};
    frame_of(all, 3);
    const GameActor *a = of(1), *b = of(2), *c = of(3);
    CHECK(a && b && c);
    double y, p, r;
    CHECK((a->have & GAME_ACTOR_ROT) && game_rotation_to_angles(a->rot, &y, &p, &r) && NEAR(y, 90) && NEAR(p, 10));
    CHECK((a->have & GAME_ACTOR_GROUND) && a->on_ground == 1 && (a->have & GAME_ACTOR_SHOWN) && a->shown == 1);
    CHECK(!(a->have & GAME_ACTOR_VEL) && !(a->have & GAME_ACTOR_LIFT));   /* (the controller's own body: none here) */
    CHECK((b->have & GAME_ACTOR_VEL) && b->vel[1] == -9.0f && (b->have & GAME_ACTOR_SCALE) && b->scale[0] == 2.0f);
    CHECK(!(b->have & GAME_ACTOR_GROUND) && (b->have & GAME_ACTOR_LIFT) && b->lift == GAME_LIFT_FREE);
    CHECK((c->have & (GAME_ACTOR_POS | GAME_ACTOR_ROT | GAME_ACTOR_SCALE)) == (GAME_ACTOR_POS | GAME_ACTOR_ROT | GAME_ACTOR_SCALE));
    CHECK(!(c->have & (GAME_ACTOR_VEL | GAME_ACTOR_GROUND | GAME_ACTOR_SHOWN | GAME_ACTOR_LIFT)));
    CHECK(game_actor_controller(ACTOR(1)) == CONTROLLER(1) && !game_actor_body(ACTOR(1)) && game_actor_body(ACTOR(2)) == BODY(2));
    CHECK(game_actor_model(ACTOR(2)) == MODEL(2) && !game_actor_model(ACTOR(3)));

    /* in the air (the record's word not 0), another index (5: past the three, the first pointer), hidden, a matrix that
       is not a rotation */
    put32(ACTOR(1) + 0x1a00 + 0x10, 2);
    put8(MODEL(1) + GAME_MODEL_SHOWN_AT, 0);
    rot[0] = 3;
    putf(ACTOR(2) + GAME_ACTOR_ROT_AT, rot, 9);
    frame_of(all, 3);
    CHECK(of(1)->on_ground == 0 && of(1)->shown == 0 && !(of(2)->have & GAME_ACTOR_ROT));
    put32(ACTOR(1) + 0x1900 + 0x58, 5);
    put64(ACTOR(1) + 0x1900 + 0x40, ACTOR(1) + 0x1b00);   /* (word 0 there: on the ground) */
    frame_of(all, 3);
    CHECK((of(1)->have & GAME_ACTOR_GROUND) && of(1)->on_ground == 1);

    /* the liftable's changes, one frame each: lifted; carried (nothing); thrown, with its velocity; free (nothing: a
       thrown one is not dropped); lifted again; put away (still bound: nothing), put away (dropped, put); lifted, then
       the game drops it (7: dropped, fell); carried, put down (dropped, put); a state not the game's, or one not active, is
       free */
    const float thrown[3] = {1, 6, 0};
    putf(LIFTABLE(2) + GAME_LIFTABLE_THROWN_AT, thrown, 3);
    static const struct { uint32_t state; const char *said; } steps[] = {
        {GAME_LIFT_LIFTING, "lifted 2;"}, {GAME_LIFT_CARRIED, ""}, {GAME_LIFT_THROWN, "thrown 2;"}, {GAME_LIFT_FREE, ""},
        {GAME_LIFT_CARRIED, "lifted 2;"}, {GAME_LIFT_PUTTING_AWAY, ""}, {GAME_LIFT_PUT_AWAY, "dropped 2;"},
        {GAME_LIFT_LIFTING, "lifted 2;"}, {GAME_LIFT_FELL, "dropped 2 fell;"}, {GAME_LIFT_CARRIED, "lifted 2;"},
        {GAME_LIFT_PUTTING_DOWN, ""}, {GAME_LIFT_PUT_DOWN, "dropped 2;"}, {77, ""},
    };
    for (size_t k = 0; k < sizeof steps / sizeof steps[0]; k++) {
        lift(2, steps[k].state);
        frame_of(all, 3);
        if (strcmp(said, steps[k].said)) fprintf(stderr, "step %zu said %s\n", k, said);
        CHECK(!strcmp(said, steps[k].said));
    }
    CHECK(of(2)->lift == GAME_LIFT_FREE);   /* (77: no state of the game's) */
    lift(2, GAME_LIFT_CARRIED);
    put8(LIFTABLE(2) + GAME_LIFTABLE_ACTIVE_AT, 0);
    frame_of(all, 3);
    CHECK(of(2)->lift == GAME_LIFT_FREE && !said[0]);

    /* a pooled bomb (put away: the game hides it and keeps it to use again). Updated while hidden: the same actor, the
       same handle, shown 0. Not updated for GAME_ACTORS_GONE_FRAMES frames: removed; updated again: a new handle */
    actor(4, "Weapon_Bomb", WITH_BODY | WITH_MODEL | WITH_LIFTABLE);
    const int four[] = {1, 2, 3, 4};
    frame_of(four, 4);
    const uint32_t gen = of(4)->generation;
    put8(MODEL(4) + GAME_MODEL_SHOWN_AT, 0);
    lift(4, GAME_LIFT_PUT_AWAY);
    frame_of(four, 4);
    CHECK(of(4) && of(4)->generation == gen && of(4)->shown == 0 && of(4)->lift == GAME_LIFT_PUT_AWAY && !said[0]);
    for (int k = 0; k < GAME_ACTORS_GONE_FRAMES; k++) frame_of(all, 3);
    CHECK(!of(4));
    put8(MODEL(4) + GAME_MODEL_SHOWN_AT, 1);
    lift(4, GAME_LIFT_FREE);
    frame_of(four, 4);
    CHECK(of(4) && of(4)->generation != gen && of(4)->shown == 1);

    /* half-built or torn actors: components 0xffffffffffffffff; every component pointer so (and its type not a name);
       its life's parameter so. Listed (a GameActor), nothing read through those pointers, nothing writable there */
    actor(5, "Enemy_Keese", WITH_CONTROLLER | WITH_BODY | WITH_MODEL | WITH_LIFTABLE);
    put64(ACTOR(5) + GAME_ACTOR_COMPONENTS_AT, 0xffffffffffffffffull);
    actor(6, "Enemy_Keese", WITH_CONTROLLER | WITH_BODY | WITH_MODEL | WITH_LIFTABLE);
    for (unsigned at = 0; at < 0x300; at += 8) put64(COMPS(6) + at, 0xffffffffffffffffull);
    put64(ACTOR(6) + 0x1500 + GAME_BODIES_MAIN_AT, 0xfffffffffffffff8ull);
    actor(7, "Enemy_Keese", WITH_CONTROLLER | WITH_MODEL);
    memcpy(hos_guest_range(ACTOR(7) + 0x2000 + 0x800 + GAME_RESOURCE_NAME_AT, 4), "\x01\xff?", 4);
    put64(ACTOR(7) + 0x2000 + GAME_LIFE_CURRENT_AT, 0xffffffffffffffffull);
    put64(ACTOR(7) + 0x2000 + GAME_LIFE_MAX_AT, 0xffffffffffffffffull);
    put64(CONTROLLER(7) + GAME_CCT_STATE_AT, 0xffffffffffffffffull);
    put64(CONTROLLER(7), 0xffffffffffffff00ull);   /* (its class: so too) */
    put64(COMPS(7) + GAME_ACTOR_MODEL_AT, 0xffffffffffffffffull);
    const int torn[] = {5, 6, 7};
    frame_of(torn, 3);
    for (int i = 5; i <= 7; i++) {
        const GameActor *t = of(i);
        CHECK(t && (t->have & GAME_ACTOR_POS));
        CHECK(!(t->have & (GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE | GAME_ACTOR_VEL | GAME_ACTOR_GROUND |
                           GAME_ACTOR_SHOWN | GAME_ACTOR_LIFT)));
        CHECK(!game_actor_controller(ACTOR(i)) && !game_actor_body(ACTOR(i)) && !game_actor_model(ACTOR(i)));
        CHECK(!game_actor_can_write(t->id, t->generation, GAME_ACTOR_WRITE_POS) &&
              !game_actor_can_write(t->id, t->generation, GAME_ACTOR_WRITE_ROT) &&
              !game_actor_can_write(t->id, t->generation, GAME_ACTOR_WRITE_VEL) &&
              !game_actor_can_write(t->id, t->generation, GAME_ACTOR_WRITE_SHOWN) &&
              !game_actor_can_write(t->id, t->generation, GAME_ACTOR_WRITE_LIFE));
    }
    CHECK(!of(6)->type[0] || !strcmp(of(6)->type, "Enemy_Keese"));
    CHECK(!of(7)->type[0]);   /* (not a name: unread) */

    /* a write queued for an actor whose life's parameter turns to 0xffff... before its update: not made, no write to
       guest memory near 0 (the bound check is on the pointer, never on a sum that wraps) */
    actor(8, "Enemy_Keese", WITH_CONTROLLER);
    put64(ACTOR(8) + 0x2000 + GAME_LIFE_CURRENT_AT, ACTOR(8) + 0x2900);
    put32(ACTOR(8) + 0x2900 + 8, 4);
    put64(ACTOR(8) + 0x2000 + GAME_LIFE_MAX_AT, ACTOR(8) + 0x2a00);
    put32(ACTOR(8) + 0x2a00 + 8, 8);
    const int eight[] = {8};
    frame_of(eight, 1);
    CHECK(of(8) && of(8)->life == 4 && game_actor_can_write(of(8)->id, of(8)->generation, GAME_ACTOR_WRITE_LIFE));
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = of(8)->id, w.generation = of(8)->generation, w.what = GAME_ACTOR_WRITE_LIFE, w.life = 6;
    CHECK(game_actors_writes(&w, 1) == 1 && hos_actor_writes_table);
    put64(ACTOR(8) + 0x2000 + GAME_LIFE_CURRENT_AT, 0xffffffffffffffffull);
    Ctx c8;
    memset(&c8, 0, sizeof c8);
    c8.x[0] = ACTOR(8), c8.x[31] = HEAP + 0x80000;
    hos_actor_writes(&c8, hos_actor_writes_table, ACTOR(8));
    game_actors_writes(NULL, 0);
    unsigned made, dropped;
    game_actors_writes_counts(&made, &dropped);
    CHECK(made == 0 && dropped == 1);
    /* (a write whose fields are not the service's is left out) */
    w.what = 1u << 20;
    CHECK(game_actors_writes(&w, 1) == 0);
    puts("PASS: the actors' rotation, scale, velocity, ground, shown and liftable state, its events, and torn actors");
    return 0;
}
