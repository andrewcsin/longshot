/* Attaching and the query answers (host/game/attach.c and host/game/queries.c, with host/game/flags.c's bounded reads)
   over made-up guest memory, for tests/test_game_attach.py: GameActors with components, a ModelBind component and the
   engine's handle object, query nodes naming their actor, and the game's routines recorded instead of run (game_call),
   each answering as the game's would: the link setter points a link at an actor, the bind keeps the link's parent and
   id in the component, the clear empties it. Nothing of the game: the layout and the calls are the ones
   host/game/attach.h and queries.h name. */
#include "hos.h"
#include "game/actors.h"
#include "game/attach.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/queries.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x200000];
unsigned long guest_reads;
char hos_main_build_id[64] = GAME_ATTACH_BUILD;
void hos_log(const char *fmt, ...) { (void)fmt; }
int64_t hos_now_ns(void) { return 0; }

static void *at(uint64_t a, uint64_t n) { void *p = hos_guest_range(a, n); CHECK(p); return p; }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a, 4), &v, 4); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, at(a, 8), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, at(a, 4), 4); return v; }
static uint8_t r8(uint64_t a) { uint8_t v; memcpy(&v, at(a, 1), 1); return v; }
static float rf(uint64_t a) { float v; memcpy(&v, at(a, 4), 4); return v; }

static uint64_t heap_next = HEAP + 0x100;
static uint64_t alloc(uint64_t n) {
    const uint64_t a = heap_next;
    heap_next += (n + 15) & ~15ull;
    CHECK(heap_next < HEAP + 0x1f0000);
    memset(at(a, n), 0, n);
    return a;
}
static int sys_refuse, sys_allocs;
uint64_t hos_sys_alloc(uint64_t size, uint64_t align) {
    (void)align;
    sys_allocs++;
    return sys_refuse ? 0 : alloc(size);
}

/* ---- the tables (host/game/sites.c's hos_table_publish: the pointer stored, as the lifted code would load it) ---- */
extern const void *volatile hos_actor_binds_table, *volatile hos_query_dead_table, *volatile hos_query_thrown_table,
    *volatile hos_query_put_table;
static int publishes;
int hos_table_publish(const char *name, const void *table) {
    const void *volatile *slot = !strcmp(name, "actors.binds") ? &hos_actor_binds_table :
                                 !strcmp(name, "actors.answers.isDead") ? &hos_query_dead_table :
                                 !strcmp(name, "actors.answers.isThrown") ? &hos_query_thrown_table :
                                 !strcmp(name, "actors.answers.isPutAway") ? &hos_query_put_table : NULL;
    CHECK(slot);
    publishes++;
    *slot = table;   /* (the old one leaked here: the real one retires it once no reader holds it) */
    return 1;
}

/* ---- actors ---- */
#define LINK_CLASS 0x84d00000ull
static uint32_t next_id = 700;
typedef struct { uint64_t actor, components, mb, handle; uint32_t id; } Actor;
static Actor actor_new(int with_bind) {
    Actor a = {alloc(0x400), alloc(0x400), 0, alloc(0x60), next_id++};
    w64(a.actor, GAME_ACTOR_VTABLE), w64(a.actor + GAME_ACTOR_COMPONENTS_AT, a.components);
    w32(a.actor + GAME_ACTOR_ID_AT, a.id), w32(a.actor + GAME_ACTOR_STATE_AT, 4);
    w64(a.actor + GAME_ACTOR_HANDLE_AT, a.handle);
    w64(a.handle + GAME_HANDLE_ACTOR_AT, a.actor), w32(a.handle + GAME_HANDLE_ID_AT, a.id);
    if (with_bind) {
        a.mb = alloc(0x200);
        w64(a.mb, GAME_MODELBIND_VTABLE), w32(a.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);
        w64(a.components + GAME_MODELBIND_AT, a.mb);
    }
    return a;
}

/* ---- the game's routines, recorded ---- */
enum { LINKSET, BIND, CLEAR, NFN };
static const uint64_t fn_addr[NFN] = {GAME_LINK_SET_FN, GAME_MODELBIND_SET_FN, GAME_MODELBIND_CLEAR_FN};
static int missing = -1;
int game_has(uint64_t fn) {
    if (fn == GAME_ACTOR_UPDATE || fn == GAME_QUERY_DEAD_FN || fn == GAME_QUERY_THROWN_FN || fn == GAME_QUERY_PUT_FN) return 1;
    for (int i = 0; i < NFN; i++)
        if (fn == fn_addr[i]) return i != missing;
    return 0;
}
typedef struct { int fn; uint64_t x[4]; } Called;
static Called calls[64];
static int ncalls, bind_takes = 1;
static Ctx ctx;
static void order(const char *want) {   /* the calls since the last look: L (link set), B (bind), C (clear) */
    char got[65];
    for (int i = 0; i < ncalls; i++) got[i] = "LBC"[calls[i].fn];
    got[ncalls] = 0;
    if (strcmp(got, want)) fprintf(stderr, "calls: got %s, want %s\n", got, want);
    CHECK(!strcmp(got, want));
    ncalls = 0;
}
static float req_offset[12];
static char req_bone[64];
static uint32_t req_type;
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    int k = 0;
    while (k < NFN && fn_addr[k] != fn) k++;
    CHECK(k < NFN && c == &ctx && ncalls < 64 && nargs <= 4);
    CHECK(sp && !(sp & 15) && sp < c->x[31]);   /* (below the caller's stack, aligned) */
    Called *e = &calls[ncalls++];
    e->fn = k;
    for (int i = 0; i < nargs; i++) e->x[i] = args[i];
    uint64_t r = 0;
    if (k == LINKSET) {   /* (f_802dc440: an empty link pointed at the actor) */
        const uint64_t link = args[0], a = args[1];
        CHECK(nargs == 3 && args[2] == 0 && r32(link + 0x10) == 0xffffffffu && r64(link) == LINK_CLASS + 0x10);
        w64(link + 8, r64(a + GAME_ACTOR_HANDLE_AT)), w32(link + 0x10, r32(a + GAME_ACTOR_ID_AT));
        r = 1;
    } else if (k == BIND) {   /* (f_808b01e0: the request read as the game reads it) */
        const uint64_t mb = args[0], q = args[1], link = r64(q + 0x08);
        CHECK(nargs == 2 && r64(mb) == GAME_MODELBIND_VTABLE);
        CHECK(r64(q + 0x00) == 0 && link && r64(q + 0x10) == LINK_CLASS + 0x10 && r64(q + 0x18) == 0);
        CHECK(r32(q + 0x20) == 0xffffffffu && r32(q + 0x24) == 1 && r8(q + 0x30) == 1 && r8(q + 0x3c) == 1 &&
              r8(q + 0x3d) == 1 && r8(q + 0x3e) == 0 && r8(q + 0x3f) == 0 && r8(q + 0x88) == 1 && r8(q + 0x89) == 0 &&
              r8(q + 0x8a) == 0 && r8(q + 0x8b) == 0);
        CHECK(isnan(rf(q + 0x70)) && isnan(rf(q + 0x7c)) && isnan(rf(q + 0x8c)) && !isnan(rf(q + 0x40)));
        req_type = r32(q + 0x38);
        for (int i = 0; i < 12; i++) req_offset[i] = rf(q + 0x40 + 4u * (unsigned)i);
        snprintf(req_bone, sizeof req_bone, "%s", (const char *)at(r64(q + 0x28), 1));
        if (bind_takes) w64(mb + GAME_MODELBIND_HANDLE_AT, r64(link + 8)), w32(mb + GAME_MODELBIND_ID_AT, r32(link + 0x10));
    } else {   /* (f_80980340: the clear) */
        CHECK(nargs == 1 && r64(args[0]) == GAME_MODELBIND_VTABLE);
        w64(args[0] + GAME_MODELBIND_HANDLE_AT, 0), w32(args[0] + GAME_MODELBIND_ID_AT, 0xffffffffu);
    }
    if (ret) *ret = r;
    return 1;
}

static void update(const Actor *a) {   /* the actor's frame begins: the site, with what is published */
    ctx.x[31] = HEAP + 0x1fff00;
    if (hos_actor_binds_table) hos_actor_binds(&ctx, hos_actor_binds_table, a->actor);
}
static GameAttachAsk ask_of(const Actor *child, const Actor *parent, const char *bone, uint32_t type) {
    GameAttachAsk q;
    memset(&q, 0, sizeof q);
    q.child = child->actor, q.parent = parent->actor, q.type = type;
    snprintf(q.bone, sizeof q.bone, "%s", bone);
    const float m[12] = {0, 0, 1, 0.5f, 0, 1, 0, 0.25f, -1, 0, 0, 0};
    memcpy(q.offset, m, sizeof m);
    return q;
}
static GameAttachState state(int slot, GameAttachWhy *why) { return game_attach_poll(slot, why); }

static void attach_cases(void) {
    /* (the build: another one's id, or a routine missing, offers nothing) */
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "0000000000000000000000000000000000000000");
    CHECK(game_attach_features() == 0);
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "%s", GAME_ATTACH_BUILD);
    missing = CLEAR;
    CHECK(game_attach_features() == 0);
    missing = -1;
    CHECK(game_attach_features() == GAME_ATTACH_ON);
    w64(GAME_LINK_CLASS_SLOT, LINK_CLASS);

    /* nothing asked: the frame reads nothing, publishes nothing */
    unsigned long reads = guest_reads;
    game_attach_frame();
    CHECK(guest_reads == reads && !hos_actor_binds_table && publishes == 0 && sys_allocs == 0);

    Actor link = actor_new(0), pot = actor_new(1), oct = actor_new(1), rock = actor_new(1), bare = actor_new(0);
    CHECK(game_attach_free(pot.actor) && !game_attach_free(bare.actor) && game_attach_parent_ok(link.actor));
    /* why one cannot be bound, for the log: NULL when it can */
    char why_buf[120];
    CHECK(!game_attach_why_not(pot.actor, why_buf, sizeof why_buf));
    CHECK(game_attach_why_not(bare.actor, why_buf, sizeof why_buf) && strstr(why_buf, "no ModelBind component"));
    w64(rock.components + GAME_MODELBIND_AT, rock.components + 0x100);   /* (another class there) */
    CHECK(game_attach_why_not(rock.actor, why_buf, sizeof why_buf) && strstr(why_buf, "not a ModelBind"));
    /* (a subclass of the ModelBind, 0x84b6f1d8: its own set-up and calc at +0x68/+0xf8, read nowhere, so not taken) */
    w64(rock.components + 0x100, 0x84b6f1d8ULL);
    CHECK(game_attach_why_not(rock.actor, why_buf, sizeof why_buf) && strstr(why_buf, "(class 0x84b6f1d8)") &&
          !game_attach_free(rock.actor));
    w64(rock.components + GAME_MODELBIND_AT, rock.mb);
    w32(rock.mb + GAME_MODELBIND_ID_AT, 9);
    CHECK(game_attach_why_not(rock.actor, why_buf, sizeof why_buf) && strstr(why_buf, "bound already"));
    w32(rock.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);
    w32(rock.actor + GAME_ACTOR_STATE_AT, 8);
    CHECK(game_attach_why_not(rock.actor, why_buf, sizeof why_buf) && strstr(why_buf, "not a live GameActor"));
    w32(rock.actor + GAME_ACTOR_STATE_AT, 4);
    /* bad asks */
    GameAttachAsk q = ask_of(&pot, &link, "Head Bone", GAME_BIND_TRANS);
    CHECK(!game_attach_bind(&q));
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_MULTI_BONE);
    CHECK(!game_attach_bind(&q));
    q = ask_of(&pot, &pot, "Weapon_R", GAME_BIND_TRANS);
    CHECK(!game_attach_bind(&q));
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS), q.offset[3] = NAN;
    CHECK(!game_attach_bind(&q));
    q = ask_of(&bare, &link, "Weapon_R", GAME_BIND_TRANS);
    CHECK(!game_attach_bind(&q));   /* (no model bind) */
    CHECK(game_attach_busy() == 0 && ncalls == 0);

    /* a bind: published at the frame, made at the child's update (link set, then the game's bind), the table taken back */
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    const int s1 = game_attach_bind(&q);
    CHECK(s1 == 1 && sys_allocs == 1 && state(s1, NULL) == GAME_ATTACH_ASKED && !hos_actor_binds_table);
    game_attach_frame();
    CHECK(hos_actor_binds_table && publishes == 1);
    update(&oct);   /* (another actor's frame: nothing) */
    order("");
    update(&pot);
    order("LB");
    CHECK(calls[0].x[1] == link.actor && calls[1].x[0] == pot.mb);
    CHECK(req_type == GAME_BIND_TRANS && !strcmp(req_bone, "Weapon_R") && req_offset[3] == 0.5f && req_offset[7] == 0.25f &&
          req_offset[2] == 1 && req_offset[8] == -1);
    CHECK(state(s1, NULL) == GAME_ATTACH_MADE && r32(pot.mb + GAME_MODELBIND_ID_AT) == link.id);
    /* its bone as the parent's model resolves it (the component's +0x38): 0xffff not yet, then its index */
    memset(at(pot.mb + GAME_MODELBIND_BONE_AT, 2), 0xff, 2);
    CHECK(game_attach_bone_index(s1) == -1 && game_attach_bone_index(s1 + 1) == -2 && game_attach_bone_index(0) == -2);
    memset(at(pot.mb + GAME_MODELBIND_BONE_AT, 2), 0, 2), *(uint8_t *)at(pot.mb + GAME_MODELBIND_BONE_AT, 1) = 12;
    CHECK(game_attach_bone_index(s1) == 12);
    update(&pot);   /* (taken once) */
    order("");
    game_attach_frame();
    CHECK(!hos_actor_binds_table);

    /* the child held by the game when its update comes: nothing called, BUSY; the parent torn down: PARENT */
    q = ask_of(&oct, &link, "Head", GAME_BIND_ROT_TRANS);
    const int s2 = game_attach_bind(&q);
    w32(oct.mb + GAME_MODELBIND_ID_AT, 9);
    game_attach_frame();
    update(&oct);
    GameAttachWhy why;
    order("");
    CHECK(state(s2, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_BUSY);
    game_attach_release(s2);
    w32(oct.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);
    q = ask_of(&oct, &rock, "Head", GAME_BIND_ROT_TRANS);
    const int s3 = game_attach_bind(&q);
    w32(rock.actor + GAME_ACTOR_STATE_AT, 8);
    game_attach_frame();
    update(&oct);
    order("");
    CHECK(state(s3, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_PARENT);
    game_attach_release(s3);
    w32(rock.actor + GAME_ACTOR_STATE_AT, 4);

    /* a detach: a clear at the child's next update, only while the component names the parent */
    game_attach_unbind(s1);
    game_attach_frame();
    CHECK(state(s1, NULL) == GAME_ATTACH_UNBINDING && hos_actor_binds_table);
    update(&pot);
    order("C");
    CHECK(calls[0].x[0] == pot.mb);
    CHECK(state(s1, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_DETACHED &&
          r32(pot.mb + GAME_MODELBIND_ID_AT) == 0xffffffffu);
    game_attach_release(s1);

    /* replaced by the game: seen at the frame (no clear); a clear asked of a replaced one: not made */
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    int s = game_attach_bind(&q);
    game_attach_frame(), update(&pot), order("LB");
    w32(pot.mb + GAME_MODELBIND_ID_AT, rock.id), w64(pot.mb + GAME_MODELBIND_HANDLE_AT, rock.handle);
    game_attach_frame();
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_REPLACED);
    game_attach_release(s);
    w32(pot.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    s = game_attach_bind(&q);
    game_attach_frame(), update(&pot), order("LB");
    game_attach_unbind(s);
    game_attach_frame();
    w32(pot.mb + GAME_MODELBIND_ID_AT, rock.id);   /* (the game took it between the frame and the update) */
    update(&pot);
    order("");
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_REPLACED);
    game_attach_release(s);
    w32(pot.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);

    /* attached again: the old bind's clear, then the new bind, in the same update */
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    const int a1 = game_attach_bind(&q);
    game_attach_frame(), update(&pot), order("LB");
    game_attach_unbind(a1);
    q = ask_of(&pot, &oct, "Head", GAME_BIND_ROT_TRANS);
    const int a2 = game_attach_bind(&q);
    game_attach_frame();
    update(&pot);
    order("CLB");
    CHECK(state(a1, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_DETACHED && state(a2, NULL) == GAME_ATTACH_MADE &&
          r32(pot.mb + GAME_MODELBIND_ID_AT) == oct.id);
    game_attach_release(a1);

    /* the child gone: forgotten, nothing read or called again */
    game_attach_forget(a2);
    CHECK(state(a2, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_GONE);
    game_attach_release(a2);
    w32(pot.mb + GAME_MODELBIND_ID_AT, 0xffffffffu);

    /* cancelled before its update; given up when the update does not come; the bind refused by the game */
    q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    s = game_attach_bind(&q);
    game_attach_unbind(s);
    game_attach_frame();
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_CANCELLED);
    update(&pot);
    order("");
    game_attach_release(s);
    s = game_attach_bind(&q);
    for (int i = 0; i <= GAME_ATTACH_ASK_FRAMES; i++) game_attach_frame();
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_TIMEOUT);
    game_attach_release(s);
    s = game_attach_bind(&q);
    bind_takes = 0;
    game_attach_frame(), update(&pot), order("LB");
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_REFUSED);
    game_attach_release(s);
    bind_takes = 1;

    /* another actor in the child's memory (its components moved): the site does nothing */
    s = game_attach_bind(&q);
    game_attach_frame();
    w64(pot.actor + GAME_ACTOR_COMPONENTS_AT, alloc(0x400));
    update(&pot);
    order("");
    w64(pot.actor + GAME_ACTOR_COMPONENTS_AT, pot.components);
    game_attach_unbind(s);
    game_attach_frame();
    game_attach_release(s);

    /* an update that holds an old table (its site loaded it before the frame took it back) while the slot it names is
       cancelled, released and asked again for another child: the old entry takes nothing of the new ask, which is made
       at its own child's update */
    s = game_attach_bind(&q);
    game_attach_frame();
    const void *old = hos_actor_binds_table;
    CHECK(old);
    game_attach_unbind(s);
    game_attach_frame();
    CHECK(state(s, &why) == GAME_ATTACH_ENDED && why == GAME_ATTACH_WHY_CANCELLED && !hos_actor_binds_table);
    game_attach_release(s);
    const GameAttachAsk again = ask_of(&oct, &link, "Head", GAME_BIND_ROT_TRANS);
    CHECK(game_attach_bind(&again) == s);   /* (the same slot) */
    ctx.x[31] = HEAP + 0x1fff00;
    hos_actor_binds(&ctx, old, pot.actor);   /* (pot's update, with the table it loaded before) */
    order("");
    CHECK(state(s, NULL) == GAME_ATTACH_ASKED && r32(oct.mb + GAME_MODELBIND_ID_AT) == 0xffffffffu);
    game_attach_frame();
    update(&oct);
    order("LB");
    CHECK(state(s, NULL) == GAME_ATTACH_MADE && r32(oct.mb + GAME_MODELBIND_ID_AT) == link.id);
    game_attach_unbind(s);
    game_attach_frame();
    update(&oct);
    order("C");
    game_attach_release(s);

    /* the slots' limit; then all free again, and the frame back to nothing */
    int got[GAME_ATTACH_SLOTS + 1];
    for (int i = 0; i <= GAME_ATTACH_SLOTS; i++) got[i] = game_attach_bind(&q);
    CHECK(got[GAME_ATTACH_SLOTS - 1] == GAME_ATTACH_SLOTS && got[GAME_ATTACH_SLOTS] == 0);
    for (int i = 0; i < GAME_ATTACH_SLOTS; i++) game_attach_unbind(got[i]);
    game_attach_frame();
    for (int i = 0; i < GAME_ATTACH_SLOTS; i++) game_attach_release(got[i]);
    CHECK(game_attach_busy() == 0);
    game_attach_frame();
    CHECK(!hos_actor_binds_table);
    reads = guest_reads;
    const int was = publishes;
    game_attach_frame();
    CHECK(guest_reads == reads && publishes == was);
    order("");
}

/* the request's cells not to be had: nothing asked */
static void memory_case(void) {
    sys_refuse = 1;
    w64(GAME_LINK_CLASS_SLOT, LINK_CLASS);
    Actor link = actor_new(0), pot = actor_new(1);
    GameAttachAsk q = ask_of(&pot, &link, "Weapon_R", GAME_BIND_TRANS);
    CHECK(game_attach_bind(&q) == 0 && game_attach_busy() == 0);
}

/* ---- the queries ---- */
static uint64_t node_of(uint64_t actor) {   /* a node naming its actor at +8 -> +8 -> +0x1f0 */
    const uint64_t n = alloc(0x40), a = alloc(0x20), b = alloc(0x200);
    w64(n + 8, a), w64(a + 8, b), w64(b + GAME_QUERY_OWNER_ACTOR_AT, actor);
    return n;
}
static void query_cases(void) {
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "0000000000000000000000000000000000000000");
    CHECK(game_queries_features() == 0);
    GameQueryAnswer none = {0, 0};
    CHECK(game_queries_set(GAME_QUERY_DEAD, &none, 1) == 0);
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "%s", GAME_QUERIES_BUILD);
    CHECK(game_queries_features() == 7u);
    const int p0 = publishes;
    CHECK(game_queries_set(GAME_QUERY_DEAD, NULL, 0) == 0 && publishes == p0 && !hos_query_dead_table);

    Actor keese = actor_new(0), other = actor_new(0), pot = actor_new(0);
    const uint64_t junk = alloc(0x400);   /* (not a GameActor) */
    const uint64_t nk = node_of(keese.actor), no = node_of(other.actor), np = node_of(pot.actor);
    const GameQueryAnswer a[4] = {{keese.actor, 1}, {pot.actor, 0}, {keese.actor, 0}, {junk, 1}};
    CHECK(game_queries_set(GAME_QUERY_DEAD, a, 4) == 2 && hos_query_dead_table && publishes == p0 + 1);
    const void *t = hos_query_dead_table;
    CHECK(hos_query_answer(&ctx, t, nk, 0) == 1);       /* (the mod's: dead; the first answer for it stands) */
    CHECK(hos_query_answer(&ctx, t, np, 1) == 0);       /* (the mod's: not dead) */
    CHECK(hos_query_answer(&ctx, t, no, 1) == 1 && hos_query_answer(&ctx, t, no, 0) == 0);   /* (the game's own) */
    CHECK(hos_query_answer(&ctx, t, 0, 1) == 1 && hos_query_answer(&ctx, t, alloc(0x40), 0) == 0);   /* (no actor) */
    CHECK(hos_query_answer(&ctx, NULL, nk, 0) == 0);
    /* what the site met, for the log: 6 calls with the table (2 without an actor), 2 of an answered actor, both changed */
    GameQueryCounts k;
    game_queries_counts(GAME_QUERY_DEAD, &k);
    CHECK(k.reached == 6 && k.no_actor == 2 && k.found == 2 && k.changed == 2);
    game_queries_counts(GAME_QUERY_THROWN, &k);
    CHECK(k.reached == 0 && k.found == 0);
    CHECK(game_query_node_actor(nk) == keese.actor && game_query_node_actor(0) == 0);
    /* the same answers again: nothing published; another actor in the keese's memory: the game's answer */
    CHECK(game_queries_set(GAME_QUERY_DEAD, a, 4) == 2 && publishes == p0 + 1 && hos_query_dead_table == t);
    w64(keese.actor + GAME_ACTOR_COMPONENTS_AT, alloc(0x400));
    CHECK(hos_query_answer(&ctx, t, nk, 0) == 0);
    w64(keese.actor + GAME_ACTOR_COMPONENTS_AT, keese.components);
    /* the other queries are tables of their own */
    CHECK(!hos_query_thrown_table && !hos_query_put_table);
    const GameQueryAnswer thrown = {pot.actor, 1};
    CHECK(game_queries_set(GAME_QUERY_THROWN, &thrown, 1) == 1 && hos_query_thrown_table && !hos_query_put_table);
    CHECK(hos_query_answer(&ctx, hos_query_thrown_table, np, 0) == 1 && hos_query_answer(&ctx, hos_query_dead_table, np, 1) == 0);
    /* no answers: the table taken back */
    CHECK(game_queries_set(GAME_QUERY_DEAD, NULL, 0) == 0 && !hos_query_dead_table);
    CHECK(game_queries_set(GAME_QUERY_THROWN, NULL, 0) == 0 && !hos_query_thrown_table);
    CHECK(game_queries_set(GAME_QUERY_COUNT, &thrown, 1) == 0 && game_queries_set(-1, &thrown, 1) == 0);
}

int main(void) {
    if (getenv("ATTACH_MEMORY_CASE")) {
        memory_case();
        printf("game_attach_test: no memory, nothing asked\n");
        return 0;
    }
    attach_cases();
    query_cases();
    printf("game_attach_test: binds made, cleared, refused, replaced, given up; queries answered\n");
    return 0;
}
