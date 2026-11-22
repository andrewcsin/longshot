/* The answers mods give to the game's behaviour-tree queries (host/game/queries.c): a table per query, published by the
   main thread, read where the query stores its answer. Shared host code: the script API's actors.answer
   (host/modapi/attach.c) fills it. What was read of each query and how sure it is: docs/dev/reference/actors.md#answers.

   A query node's main function (its vtable +0xa0) reads its actor at node +8 -> +8 -> +0x1f0 and stores its answer
   through the pointer at node +0x20 (masked with ~3), after a compare with the answer before it (a change calls a
   notifier, f_83c61cf0/f_83c61d00, with the game's own value). The site of each query is an inline table rule
   (query_answer, nx2/hooks.py) just before that store, the generalised form of the bombs' actors.lights
   (host/game/actors.h): with no table, one relaxed load; with one, hos_query_answer finds the node's actor in it and
   answers the mod's value, the game's own for every other actor. Never a mod's callback on the game's thread (the
   worker-outcome rule, docs/dev/reference/hooks.md#who-may-change-the-outcome): the mods' functions ran at the frame's
   serial point, and the table holds what they answered.

   The queries (build e0f3ccfa; each function read, its sites in host/game/sites/<build>/locations.toml):

     DEAD     QueryDeathIsDead, f_808541b0: components +0x1c0 (the death component) flags +0x20: dead when (flags & 0xe)
              and (flags & 0x6000) != 0x2000; a byte stored at +0x74 (strb w21), x0 the node on every path there. Its
              two other outputs (+0x28, +0x30: parts of the same flags) are left as the game made them. An actor without
              a death component never reaches the store (the shared bool setter f_80854960 answers false): not answered.
     THROWN   QueryLiftableIsThrownState, f_82a6b220: the liftable component (components +0x2c0) active and its state 6;
              a byte stored at +0x8c (strb w19), x0 the node. Without a liftable component the output stays the false it
              stored first: not answered.
     PUT      QueryLiftableIsPutState, f_82a6aeb0: active and state 8 or 9 (putting away, put away); the answer in w1 at
              +0x40, x19 the node, on the way to the shared setter f_80854960 (every path, an actor without a liftable
              component too: 0).

   Not answered, and why (each read): QueryActorLife (f_829cfbc0) sets three outputs through shared setters and works its
   ratio out from the component again, so no one store is its answer; QueryLiftableIsBindState (f_82a6a600) stores false
   itself but answers true through the shared setter on another path, so one site cannot answer both ways;
   QueryIsPlayerChild (f_82a58470) reads a game flag, not its actor. */
#ifndef LONGSHOT_GAME_QUERIES_H
#define LONGSHOT_GAME_QUERIES_H
#include <stdint.h>

#define GAME_QUERIES_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define GAME_QUERY_DEAD_FN 0x808541b0ULL     /* QueryDeathIsDead's main function */
#define GAME_QUERY_THROWN_FN 0x82a6b220ULL   /* QueryLiftableIsThrownState's */
#define GAME_QUERY_PUT_FN 0x82a6aeb0ULL      /* QueryLiftableIsPutState's */
#define GAME_QUERY_NODE_OWNER_AT 0x08        /* a node's +8 -> +8 -> +0x1f0: its actor */
#define GAME_QUERY_OWNER_ACTOR_AT 0x1f0

enum { GAME_QUERY_DEAD, GAME_QUERY_THROWN, GAME_QUERY_PUT, GAME_QUERY_COUNT };

/* The queries this build has (bit 1 << GAME_QUERY_*) */
unsigned game_queries_features(void);

typedef struct {
    uint64_t actor;       /* the actor's address (the host's own) */
    uint32_t value;       /* the answer: 0 or 1 */
} GameQueryAnswer;

#define GAME_QUERY_ANSWERS_MAX 256   /* answers a query at once, every mod's together */

/* The answers to one query from now (main thread, once a frame after the mods' update): each actor's components read
   now (an actor whose memory holds another later is not answered). n 0: the table taken back (the site one load again).
   Nothing published or changed when the answers are the ones published already. Returns how many were published */
int game_queries_set(int query, const GameQueryAnswer *a, int n);

/* What a query's site met while a table of it was up, since the start (the log's, to say whether a tree asked it of
   an answered actor at all): reached, the site run with a table; no_actor, its node's actor unreadable; found, the
   actor one answered for (its components where they were); changed, of those, the mod's answer not the game's */
typedef struct { unsigned reached, no_actor, found, changed; } GameQueryCounts;
void game_queries_counts(int query, GameQueryCounts *out);

/* The node's actor, as the queries read it (node +8 -> +8 -> +0x1f0), with bounded reads; 0 when not one */
uint64_t game_query_node_actor(uint64_t node);

/* (the sites' inline C, nx2/hooks.py query_answer: node the query's node, answer the game's; the answer to store) */
typedef struct GuestContext Ctx;
uint32_t hos_query_answer(Ctx *c, const void *table, uint64_t node, uint32_t answer);

#endif
