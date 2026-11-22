/* Attaching an actor to a bone of another (host/game/attach.c): the game's own model bind, asked for on the main thread
   and made at the child's own update, as the game's behaviour-tree action OneShotModelBindSetModelBind (f_829108c0) makes
   it from the child's tree. Shared host code: the script API's actors.attach and actors.detach (host/modapi/attach.c)
   use it. What was read of the game and how sure it is: docs/dev/reference/actors.md#attaching.

   The model bind (read from the lifted code of build e0f3ccfa, not run):

     - an actor's ModelBind component is its components' +0x18 (class 0x84c81350: the vtable its constructor f_83b3d8a0
       stores, [0x84ca7960] + 0x10, with the fields below; the notes' 0x84c81388 is 0x38 into that table, held by no
       object; a subclass, such as 0x84b6f1d8 with its own set-up and calc, is not taken). It keeps the bound parent as
       an actor link at +0x70 (+0x78 the parent's handle object, +0x80 the parent's id, -1 while nothing is bound), the
       bone's name in a buffer at +0x88 (its capacity at +0x90), the bind type at +0x1a0 and flags at +0x1a4, and the
       offset from the bone as a 3x4 matrix by rows at +0x40..+0x6f (the rotation, the translation in the fourth lane).
       The component's
       per-frame calc (its vtable +0xf8, f_83b3dea0) resolves the bone by name once (into +0x38/+0x3a; 0xffff: not yet)
       and gives the child's transform as the bone's world matrix times the offset;
     - the action's execute builds a request on its stack and hands it to f_808b01e0(component, request), which clears
       any old bind first (f_80980340) and then reads: +0x08 an actor link to the parent; +0x10 a second, empty link (its
       class [0x84c9e270] + 0x10, id -1 at +0x20, the byte at +0x24 1); +0x28 the bone's name and +0x30 = 1 to set it;
       +0x38 the bind type (7: unchanged); +0x3c a flag and +0x3d = 1 to set it (bit 0 of +0x1a4); +0x3e/+0x3f bit 6, not
       set; +0x40..+0x6f the offset matrix (NaN at +0x40: unchanged, the action's choice, which then writes it itself);
       +0x70 and +0x7c NaN; +0x88 = 1; +0x89..+0x8b 0; +0x8c NaN. attach.c fills it the same way, with the offset in the
       request instead of written after, and the parent's link made with the engine's own link setter f_802dc440(link,
       actor, 0) (what f_802dc200, the link copy, calls: link +0x08 the actor's handle object [actor + 0x1b0], +0x10 its
       id [actor + 0x18]);
     - an actor link is the engine's stale-handle test: its handle object's +0x48 must still be the id and its +0x40 the
       actor, whose state (+0x2c) is not 7 to 11 (being torn down). The engine checks it each frame, so a parent that goes
       leaves the child unbound by the engine's own rules; the host undoes it too (attach.c's caller, at the poll);
     - the clear is f_80980340(component), the action OneShotModelBindClearModelBind's (f_82910260).

   Where it runs: every call into the game is made at the child's own update (the site actors.bind, at the entry of
   GameActor's per-frame method, f_82c3d740, after actors.write: an inline table rule, the worker-outcome rule's), on the
   thread about to update it, as the game's action runs from the child's own tree. The main thread fills a slot and
   flips its state; the child's update does the rest and says what came of it. With no slot asking for a bind or a
   clear, no table is published and the site is one relaxed load (parity gate 5).

   Not offered: a bind type of 5 (MultiBone: a list of sub-binds at +0x1a8/+0x1b0), and a physics joint between two
   rigid bodies (the Liftable's constraint): the joint's create (f_80c07c00) needs a heap that lives as long as the
   constraint, and what a constraint in the world does when one of its bodies is deleted was not read
   (docs/dev/reference/actors.md#attaching). */
#ifndef LONGSHOT_GAME_ATTACH_H
#define LONGSHOT_GAME_ATTACH_H
#include <stddef.h>
#include <stdint.h>

#define GAME_ATTACH_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define GAME_MODELBIND_AT 0x18                /* of the components: the ModelBind component */
#define GAME_MODELBIND_VTABLE 0x84c81350ULL   /* its class (f_83b3d8a0 stores it) */
#define GAME_MODELBIND_LINK_AT 0x70           /* its link to the parent ... */
#define GAME_MODELBIND_HANDLE_AT 0x78         /* ... the parent's handle object */
#define GAME_MODELBIND_ID_AT 0x80             /* ... the parent's id; 0xffffffff while nothing is bound */
#define GAME_MODELBIND_BONE_AT 0x38           /* u16: the bone's index once the calc resolved its name; 0xffff not yet */
#define GAME_MODELBIND_SET_FN 0x808b01e0ULL   /* (component, request): the bind, after a clear */
#define GAME_MODELBIND_CLEAR_FN 0x80980340ULL /* (component): the clear */
#define GAME_LINK_SET_FN 0x802dc440ULL        /* (link, actor, 0): an empty actor link pointed at an actor */
#define GAME_LINK_CLASS_SLOT 0x84c9e270ULL    /* [..] + 0x10: an actor link's class, as the action makes its empty one */
#define GAME_ACTOR_ID_AT 0x18                 /* an actor's id (u32), as its links keep it */
#define GAME_ACTOR_STATE_AT 0x2c              /* its state (u32): 7 to 11 while it is torn down */
#define GAME_ACTOR_HANDLE_AT 0x1b0            /* its handle object: +0x40 the actor, +0x48 its id */
#define GAME_HANDLE_ACTOR_AT 0x40
#define GAME_HANDLE_ID_AT 0x48

#define GAME_ATTACH_SLOTS 64                  /* binds at once, every user's together */
#define GAME_ATTACH_BONE 64                   /* a bone's name, its NUL included */
#define GAME_ATTACH_ASK_FRAMES 30             /* a bind or a clear the child's update has not taken in this many frames
                                                 (frozen out of range, or gone): given up */

enum { GAME_ATTACH_ON = 1u << 0 };   /* (game_attach_features) the build and every routine above are this build's */
unsigned game_attach_features(void);

/* The game's bind types (the enum's names in order in the image at 0x83f19f80; the calc's branches fit them) */
enum {
    GAME_BIND_ROT_TRANS = 0, GAME_BIND_ROT_Y_ONLY_TRANS = 1, GAME_BIND_SCALE_ROT_TRANS = 2, GAME_BIND_TRANS = 3,
    GAME_BIND_TRANS_MODEL_ROT = 4, GAME_BIND_MULTI_BONE = 5, GAME_BIND_SCALE_TRANS = 6,
};

typedef enum {
    GAME_ATTACH_NONE = 0,   /* free, or not a slot */
    GAME_ATTACH_ASKED,      /* the bind is asked of the child's next update */
    GAME_ATTACH_MADE,       /* the child is bound to the parent's bone */
    GAME_ATTACH_UNBINDING,  /* the clear is asked of the child's next update */
    GAME_ATTACH_ENDED,      /* over (why says how): game_attach_release frees the slot */
} GameAttachState;

typedef enum {
    GAME_ATTACH_WHY_NONE = 0,
    GAME_ATTACH_WHY_DETACHED,   /* cleared as asked */
    GAME_ATTACH_WHY_BUSY,       /* the child was bound already when its update came (the game's own bind): not made */
    GAME_ATTACH_WHY_PARENT,     /* the parent was gone or torn down when the child's update came: not made */
    GAME_ATTACH_WHY_REFUSED,    /* the game's bind did not take (the child is not a GameActor with a model bind now, or
                                   the component did not keep the parent) */
    GAME_ATTACH_WHY_REPLACED,   /* the game bound the child to something else since: its bind stands, nothing cleared */
    GAME_ATTACH_WHY_TIMEOUT,    /* the child's update did not come within GAME_ATTACH_ASK_FRAMES */
    GAME_ATTACH_WHY_CANCELLED,  /* given up before the child's update took it */
    GAME_ATTACH_WHY_GONE,       /* the child went (game_attach_forget): nothing of it to clear */
    GAME_ATTACH_WHY_NO_MEMORY,  /* the request's cells could not be allocated */
} GameAttachWhy;

typedef struct {
    uint64_t child, parent;          /* the actors' addresses (the host's own, never a script's) */
    char bone[GAME_ATTACH_BONE];     /* 1 to 63 bytes of printable ASCII */
    uint32_t type;                   /* GAME_BIND_*, not MULTI_BONE */
    float offset[12];                /* from the bone: a 3x4 by rows, the rotation and the translation (metres) */
} GameAttachAsk;

/* ---- the main thread's side ---- */

/* Whether the actor can be bound now: a GameActor with a ModelBind component that is not bound (by the game or anyone),
   read with bounded reads. 1 or 0 */
int game_attach_free(uint64_t child);
/* Whether the actor can be a parent now: a GameActor whose handle object names it, not torn down. 1 or 0 */
int game_attach_parent_ok(uint64_t parent);
/* Why the actor cannot be bound now, in words (into buf), or NULL when it can (game_attach_free): for the log */
const char *game_attach_why_not(uint64_t child, char *buf, size_t cap);
/* A made bind's bone as the parent's model resolved it (the component's +0x38): its index, -1 while not resolved
   (0xffff: the calc has not found a bone of that name, or not run yet), -2 when the slot is not made or unreadable */
int game_attach_bone_index(int slot);
/* Asks for a bind: the slot (1 to GAME_ATTACH_SLOTS), or 0 (no spawner build, a bad ask, no slot free) */
int game_attach_bind(const GameAttachAsk *a);
/* The slot's bind undone at the child's next update: cancelled when not made yet, cleared when it is (only if the
   component still names the parent bound: else REPLACED). Once a slot */
void game_attach_unbind(int slot);
/* The slot's child is gone (the list removed it): nothing of it is read or cleared again; the slot ends GONE */
void game_attach_forget(int slot);
/* What the slot is now (why: the reason it ended, may be NULL) */
GameAttachState game_attach_poll(int slot, GameAttachWhy *why);
/* An ENDED slot freed. Nothing for another state */
void game_attach_release(int slot);
/* Once a frame after the mods' update: the asks and clears published for the children's updates (the table taken back
   when none is left), the waits aged, and a made bind the game replaced ended. One load with no slot in use */
void game_attach_frame(void);
/* Slots in use */
int game_attach_busy(void);

/* Counts since the start: binds made, clears made, refused (busy, parent, refused), replaced, given up */
typedef struct { unsigned made, cleared, refused, replaced, timeouts; } GameAttachCounts;
void game_attach_counts(GameAttachCounts *out);

/* ---- the child's update (the site's inline C, nx2/hooks.py actor_binds: the actor entering its frame, while a table
   is published) ---- */
typedef struct GuestContext Ctx;
void hos_actor_binds(Ctx *c, const void *table, uint64_t actor);

#endif
