/* (longshot) Co-op, the other players in the world (oot_coop.h; docs/coop.md), for the supported build e0f3ccfa.

   A game with accepted signed presentation permission says where its permitted-age Link is (POS, coop_proto.h).
   The local display switch chooses precise poses or low-rate map/state only (hos_oot_coop_players_last).
   A game that shows others sends its map, position, facing and permitted sword/shield state about 15 times a second,
   and shows each permitted member in the same map as an age-specific actor at that place: made by the game's routine for
   making an actor by its file name, moved every frame, and removed when the member leaves the map or the room, is not
   heard for the shared ten-second body grace, or is not a member the player accepted (coop_players.h has the rules).
   A permitted game that shows nobody (the local display switch off) sends no place: only its map and play state
   (COOP_POS_SLOW), every 2 s and at once at a change; the title screen (no save: no map) and a load or map change
   (the last map) go out the same way from the present (hos_oot_coop_players_tick). A missing pose sends nothing:
   peers hold the existing body until their last-pose grace expires, without mistaking a stall for a map exit.
   While this game's event manager plays an event (a cutscene, a conversation) Link is not sampled: the scene moves him. What goes out is the last place
   and animation sampled before the event, with COOP_POS_EVENT, held (coop_players.h has the rate and the bound), so that the others see his body where
   the scene began and a label over it. Only a place sampled in the update before the event, in the map the game is still in, is held; it goes through
   place_hidden like every pose, which drops the flag where no place is disclosed. No event manager to ask is not a cutscene: nothing is said.

   Where it runs. Everything that calls the game runs in Link's own update (host/hos_main.c hos_oot_lift_player, the
   hook nx2/oot_patches.py patch_movement puts into f_82c415e0), on the guest thread that updates him, as the game's
   own actors ask for actors from their updates. Active play may create and move authorized bodies; liveness
   grace only retains actors that already exist. Real scene or consent loss still retires this adapter's actors.
   Held updates never create or move one, and the native progress/travel gate remains strict. All native calls
   still run on Link's update worker.

   The game's routines (their addresses are this build's):
   - The create request f_80392a70(manager [0x84eb1888], x1 the address of the actor file name's pointer, x2 a
     placement, x3 a cell the game puts its request into, w4 1, x5..x7 0; on the stack a byte 0, a pointer to an
     outcome word, 0). The game loads Pack/Actor/<name>.pack and makes the actor over the next frames. The placement:
     +0x00 position, +0x0c a 3x3 rotation (row-major), +0x30 scale, +0x40 a pointer to "", +0x98 a byte 1 (as the
     game's own node that makes an actor in play sets it).
   - The request's first word holds its state in the low 16 bits: 3 when the actor is made. The asker then takes the
     actor, f_8038fbd0(request, 1, 0): that puts it in the actor system's list, from where it enters the map (actor
     state 4 at +0x2c) and is updated and drawn. An actor never taken is never drawn. State 4: the game gave the
     request up (dropped with f_8038fde0); 5 and 6: it failed.
   - A request whose actor is not yet taken is cancelled: found in the queue of pending creates (f_80b4e020 over
     [[0x84eb0d90] + 0x458] with a matcher {vtable 0x84c795e0, the request cell's address}) and freed (f_80b4e6e0), or
     its actor deleted (f_80b4e2e0(request, 1)).
   - A taken actor is removed with the game's generic delete, f_800c6490(actor, 0).
   - An actor is placed with the engine's transform setter, f_80c8fd60(actor, a 3x4 row-major matrix, 0), which
     hands the transform to the actor's physics body or keeps it for the actor's next update; the actor's own copies
     (+0x31c position, +0x328 rotation, +0x2ec and +0x2f8 a second copy) are written too.
   - Link: position +0x31c, rotation +0x328 (a turn about the vertical axis: yaw = atan2(m[2], m[8]), 0 facing +z),
     the name of his actor file at [+0x260] (Player_Child or Player_Adult); the map is the String64 flag
     Sequence_CurrentBanc of GameDataMgr (**0x84c9e180: container +0x608, entries of 0x108 bytes, the text's pointer
     at +0x68).
   The memory the request's cells live in is the host's own block of the guest's system region (hos_sys_alloc), since
   the game keeps their addresses over frames. Every pointer read from the game is checked against the guest window
   before it is followed. On another build of the game than e0f3ccfa, or when one of the routines is not in the
   image, the other players are not shown and one line says so.

   Switches: the other players are shown unless HOS_COOP_PLAYERS=0 or coop_players=0 in longshot_options.ini says not (the
   environment wins; 0, off, no or false is off, gpu/vk/compat/longshot_env.h). Off, a game on the known build still says its
   map and state only with signed permission and accepted context. Without that permission or with co-op off, a
   never-active update returns before guest reads; an active adapter only retires its own existing actors.
   HOS_COOP_PLAYERS_ACTOR=<child>[,<adult>] is a local diagnostic override, never a network-selected actor.
   Animation uses generated assets by default; HOS_COOP_PLAYERS_ANIM=0 forces standing age-correct menu models.
   HOS_COOP_TRACE adds a line per request, take and removal. For
   tests from the environment only (longshot_env.txt sets no HOS_COOP name: host/hos_main.c env_line_allowed):
   HOS_COOP_PLAYERS_TEST=<file> supplies member8's positions through the same admission path. It still requires that
   member's current accepted presentation ticket; the diagnostic feed is never permission. Lines are:
     <seconds> actor <name>                          the actor file shown from then on
     <seconds> at <map> <right> <up> <ahead> <turn>  metres and degrees from where Link stood and faced when the test
                                                     began; "=" for the map Link is in; between two "at" lines of
                                                     one map the place moves evenly
     <seconds> abs <map> <x> <y> <z> <turn>          a place in the map's own coordinates, facing <turn> degrees; "="
                                                     and the even move between two "abs" lines as for "at"
     <seconds> shadow <right>                        Link's own place of a second ago, that far to his right
     <seconds> gone                                  nothing sent from then on (the member falls silent)
   Seconds count from the first update of Link in play. With HOS_COOP_TRACE the test also logs Link's own place
   twice a second. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_players.h"
#include "coop_pose_trace.h"
#include "oot_coop.h"
#include "../gpu/vk/vk_api.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

int hos_ini_option(const char *key, int otherwise);  /* (nn_applet.c: the options file) */
int hos_coop_players_assets(void);   /* mods.c: generated files indexed without a conflicting user mod */

#define PLAYERS_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define GAMEDATA_HOLDER 0x84c9e180ULL  /* GameDataMgr's holder (host/oot_coop.c GAMEDATA_SLOT), dereferenced twice */
#define EVENTMGR_HOLDER 0x84c9e090ULL  /* EventMgr's (host/hos_main.c OOT_EVENTMGR_SLOT): +104 an event is playing */
#define ACTOR_MGR 0x84eb1888ULL        /* [..]: the actor manager, the create request's x0 */
#define ACTOR_SYS 0x84eb0d90ULL        /* [..] + 0x458: the queue of pending creates */
#define MATCH_VTBL 0x84c795e0ULL       /* the matcher that finds a pending create by its request cell */
#define EMPTY_TEXT 0x83f04f8cULL       /* "" in the game's read-only data */
#define CREATE_FN 0x80392a70ULL
#define TAKE_FN 0x8038fbd0ULL
#define DROP_FN 0x8038fde0ULL
#define QUEUE_FIND_FN 0x80b4e020ULL
#define REQUEST_FREE_FN 0x80b4e6e0ULL
#define REQUEST_DELETE_FN 0x80b4e2e0ULL
#define ACTOR_DELETE_FN 0x800c6490ULL
#define SET_MTX_FN 0x80c8fd60ULL
#define AS_PLAY_FN 0x802222a0ULL       /* (a request block): a node by name on one of an actor's animation slots */
#define AS_FRAME_SET_FN 0x837d5d70ULL  /* (animation control, slot, s0) */
#define EQUIP_FN 0x82e17b20ULL        /* (EquipmentUser, kind, &name, state, variant, 1, 0): local cosmetic piece request */
#define EQUIP_STATE_FN 0x80d07ab0ULL  /* (EquipmentUser, hand slot): lasting state, including after request bytes clear */
#define EQUIP_HAND_FN 0x80e54c40ULL   /* (EquipmentUser, hand slot, 1 drawn / 2 sheathed) */
#define EQUIP_REMOVE_FN 0x82e1d1b0ULL /* (EquipmentUser, hand slot, 1, 0, 0, 0, 0, 1): cancel pending and delete piece */
#define OUTFIT_REMOVE_FN 0x810cceb0ULL /* (EquipmentUser, armour link slot, 0): removes the piece linked there (the game's own "no tunic" uses it) */
static const uint64_t game_fns[] = {CREATE_FN, TAKE_FN, DROP_FN, QUEUE_FIND_FN, REQUEST_FREE_FN, REQUEST_DELETE_FN, ACTOR_DELETE_FN, SET_MTX_FN,
                                    AS_PLAY_FN, AS_FRAME_SET_FN};

enum {
    A_ID = 0x18,            /* u32: the actor's number, another for each actor made */
    A_STATE = 0x2c,         /* u32: 3 made, 4 in the map */
    A_FILE = 0x260,         /* char *: the actor file's name */
    A_PARTS = 0x270,        /* -> +0x40 -> +0x18 -> +0x18: the animation control (+0x18 its slot count, +0x20 the slots, 0x48 apart) */
    A_POS2 = 0x2ec, A_ROT2 = 0x2f8, A_POS = 0x31c, A_ROT = 0x328,
    A_SIZE = 0x400,
    AS_SLOT_NAME = 0x10,    /* a slot: the name of the node it plays (char *) */
    AS_SLOT_FRAME = 0x10c,  /* current frame, as QueryASGetCurrentFrame reads it; f_837d57c0 is the length */
    S64_BASE = 0x608, S64_SIZE = 0x108, S64_TEXT = 0x68,   /* GameDataMgr's String64 container */
    CN_COUNT = 0x08, CN_ENTRIES = 0x10, CN_TABLE = 0x18, CN_CAP = 0x24,
    /* the host's block of guest memory for one request */
    B_NAME = 0x00,          /* char *: the create's x1 points here */
    B_REQUEST = 0x08,       /* the request: the create's x3 points here */
    B_OUTCOME = 0x10,       /* u32 */
    B_PLACE = 0x20,         /* 0xa0 bytes: the create's x2 */
    B_MATCHER = 0xc0,       /* {vtable, the request cell's address} */
    B_TEXT = 0xd0,          /* the name's bytes */
    B_GEAR = 0x120, B_GEAR_STRIDE = 0x50, /* two persistent name cells; native requests can outlive this frame */
    B_OUTFIT = B_GEAR + 2 * B_GEAR_STRIDE,   /* three more, for the tunic, boots and mask pieces */
    B_SIZE = B_OUTFIT + 3 * B_GEAR_STRIDE,
    SCRATCH_MTX = 0x00, SCRATCH_PLAY = 0x40, SCRATCH_NODE = 0x80, SCRATCH_SIZE = 0xc0,
    NAME_MAX_LEN = 63,
    ASK_MS = 20000,         /* a request not made after this long is cancelled */
    AGAIN_MS = 2000,        /* failed/cancelled creation, unexpected actor loss and semantic removals keep this backoff */
    OUTFIT_ASKS = 4,        /* requests for one wanted piece that is never seen worn: no more after these */
    TEST_MEMBER = COOP_MAX_MEMBERS,
    TEST_STEPS = 64,
    RING = 128,
    RX_QUEUE = 64,          /* received poses held for Link's update to trace (HOS_COOP_POSE_TRACE only) */
};
#define F_CURRENT_MAP 0x1d6189dau   /* Sequence_CurrentBanc (String64) */
#define F_EQUIP_ARMOR 0x008d7f0cu   /* PlayerStatus.EquipArmor (String64): the worn tunic, as the pouch names it */
#define F_EQUIP_BOOT 0xd107a85du    /* PlayerStatus.EquipBoot: the worn iron or hover boots, "" the ordinary ones */
#define F_EQUIP_HEAD 0x59d9c7b3u    /* PlayerStatus.EquipHeadArmor: the worn mask, "" none */

enum { PP_NONE, PP_ASKED, PP_SHOWN };
typedef struct {
    int state;
    uint64_t block;         /* guest: this member's request cells */
    uint64_t actor;
    uint32_t actor_id;
    char name[NAME_MAX_LEN + 1];    /* the actor file asked for */
    uint64_t asked_ms, again_ms;    /* when it was asked for; no new request before again_ms */
    char map[COOP_POS_TEXT + 1];    /* the member's map as last said in the log ("": not seen) */
    uint64_t said_ms;
    char node[COOP_POS_SLOTS][COOP_POS_TEXT + 1];   /* the node each animation slot was last asked to play */
    uint8_t plays[COOP_POS_SLOTS];                  /* the actor's animation set has that node */
    uint8_t gear[2], gear_set[2];
    uint64_t gear_at[2];             /* bound asynchronous equip requests to at most one per 2 seconds per piece */
    uint8_t outfit[3], outfit_set[3];   /* the tunic, boots and mask number last asked for (0: none), and whether that is known */
    uint64_t outfit_at[3];              /* when each was asked: no second request before the backoff */
    uint8_t outfit_asks[3];             /* requests for the wanted piece so far without seeing it worn (a bound, not a retry loop) */
    CoopFollowBody follow;              /* where its place and heading are drawn, followed in even steps (coop_follow.h); reset with each actor */
} Puppet;

enum { T_ACTOR, T_AT, T_ABS, T_SHADOW, T_GONE };
typedef struct { float t; int kind; char text[NAME_MAX_LEN + 1]; float v[4]; } TestStep;
typedef struct { uint64_t ms; int from, taken; CoopPos pose; } RxNote;   /* a received pose, for the pose trace */

static struct {
    int on;                 /* registered with the session: Link's update and the present's tick run (atomic) */
    int show;               /* the switch: the other players are shown, and this game's place is sent at the full rate */
    int trace;
    int probe;              /* HOS_COOP_EQUIP_PROBE with the trace: log what an EquipmentUser holds, per kind and hand slot (a diagnostic) */
    unsigned die_at, die_updates;   /* HOS_COOP_TEST_DIE (a test switch): Link's life cell is set to 0 at his die_at-th update, once; die_updates counts them */
    int outfit;             /* the tunic, boots and mask of a body are drawn (HOS_COOP_PLAYERS_OUTFIT, the routine that removes a piece is in the image) */
    int follow;             /* bodies are drawn followed in even steps (host/coop_follow.h); HOS_COOP_FOLLOW=0 draws the place as it is worked out (a diagnostic for before/after traces) */
    int anim;               /* generated animation by default; environment is a diagnostic override */
    int gear;               /* native equipment routines available; still requires signed equipment permission */
    char actor_name[2][NAME_MAX_LEN + 1];   /* child and adult; never substitute one age for the other */

    SRWLOCK lock;           /* around store, last_me and me_ms (the co-op thread takes positions; the game's threads only try it) */
    CoopPlayers store;
    CoopGameplayTicket ticket[COOP_MAX_MEMBERS + 1];   /* admission at receive; checked again before native effects */
    uint64_t mismatch[COOP_MAX_MEMBERS + 1], mismatch_warned[COOP_MAX_MEMBERS + 1];
    CoopPos last_me;        /* Link's last place in play, as Link's update last read it: the present's tick sends from it */
    uint64_t me_ms;         /* when */

    unsigned view_version;  /* of the session's view the roster was last taken from */
    int view_any;
    int in_room;            /* the same view says this player is in a room (joined, or joining it again): atomic, read by Link's update */
    int relay_lost;         /* the same view says the session is joining its room again after the relay went silent or lost the room: atomic, read by Link's update */
    uint32_t forced;        /* members shown without an acceptance: the test's made-up one */

    SRWLOCK game_lock;      /* Link's update: one guest worker at a time */
    uint64_t blocks, scratch;
    Puppet puppet[COOP_MAX_MEMBERS + 1];
    CoopCadence cadence;    /* the game frames' time made even for every body (coop_follow.h): stepped once a frame, by whichever body comes first */
    int was_playing, was_in_room, shown_now;
    int sample_live;        /* Link's last update that was not in an event read his place (a stop, a load or a failed read clears it); Link's update only */
    int event_hold;         /* this game's event: 0 none, 1 the place sampled before it is sent held (COOP_POS_EVENT), 2 it has none to send; Link's update only */
    unsigned made, deleted, taken_away, failed;   /* actors made; removed here; found gone (the game removed them); requests that failed */
    int storage_failed;     /* retain startup allocation failure; never retry an allocation every frame */
    char own_map[COOP_POS_TEXT + 1];
    struct { int any; uint8_t flags; char area[COOP_POS_TEXT + 1]; } heard[COOP_MAX_MEMBERS + 1];   /* (HOS_COOP_TRACE: last said) */

    /* the test feed */
    int test, nsteps, at;   /* at: the steps before this one were carried out */
    TestStep step[TEST_STEPS];
    int mode, seg;          /* T_AT or T_ABS (seg: the step of its line), T_SHADOW or T_GONE */
    float side;
    uint64_t began_ms, fed_ms, own_said_ms;
    uint32_t test_pseq;
    float base_pos[3], base_yaw;
    struct { uint64_t ms; float pos[3], yaw; } ring[RING];
    unsigned ring_at;

    /* HOS_COOP_POSE_TRACE (coop_pose_trace.h): armed at the start, the file made at the first active update; every write
       is from Link's update (game_lock); the co-op thread's received poses wait in rx (under lock) */
    CoopPoseTrace pose;
    CoopPlaceInfo place[COOP_MAX_MEMBERS + 1];   /* the poses this update's place for each member was worked out from */
    int pose_self, pose_members, pose_said;      /* what the trace last said of this player's id and the room's size; that it stopped */
    RxNote rx[RX_QUEUE];
    unsigned rx_n, rx_lost;
} P = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT};

/* ---- reading the game (a pointer the game holds is followed only inside the guest window, above its first MB) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static uint64_t rd64(Ctx *c, uint64_t a) { return rd_ok(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t rd32(Ctx *c, uint64_t a) { return rd_ok(a, 4) ? (uint32_t)recomp_load32(c, a) : 0; }

/* s into out (cap bytes), cut to fit. */
static void text_copy(char *out, size_t cap, const char *s) {
    const size_t n = strnlen(s, cap - 1);
    memcpy(out, s, n), out[n] = 0;
}

/* The text at a (at most cap - 1 bytes) when all of it is printable ASCII, else "". */
static const char *text_at(uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; i + 1 < cap && rd_ok(a + i, 1); i++) {
        const char ch = *(const char *)GP(a + i);
        if (!ch) break;
        if (ch < 0x20 || ch > 0x7e) return out[0] = 0, out;
        out[i] = ch;
    }
    out[i] = 0;
    return out;
}

static void floats_at(uint64_t a, float *out, int n) { memcpy(out, GP(a), sizeof(float) * (size_t)n); }

static void put_floats(Ctx *c, uint64_t a, const float *v, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, &v[i], 4);
        recomp_store32(c, a + 4u * (unsigned)i, bits);
    }
}

/* The text of a String64 flag of GameDataMgr by the hash of its name (Sequence_CurrentBanc, PlayerStatus.EquipArmor, ...),
   "" when it cannot be read or is not plain printable text. */
static const char *string64_at(Ctx *c, uint32_t hash, char *out, size_t cap) {
    out[0] = 0;
    const uint64_t mgr = rd64(c, rd64(c, GAMEDATA_HOLDER)), cn = mgr + S64_BASE;
    if (!rd_ok(cn, 0x28)) return out;
    const uint64_t table = recomp_load64(c, cn + CN_TABLE), entries = recomp_load64(c, cn + CN_ENTRIES);
    const uint32_t cap_n = (uint32_t)recomp_load32(c, cn + CN_CAP), count = (uint32_t)recomp_load32(c, cn + CN_COUNT);
    if (!cap_n || !count || !rd_ok(table, 8ull * cap_n) || !rd_ok(entries, (uint64_t)count * S64_SIZE)) return out;
    for (uint32_t i = hash % cap_n, k = 0; k < cap_n; k++, i = i + 1 == cap_n ? 0 : i + 1) {
        const uint32_t h = (uint32_t)recomp_load32(c, table + 8ull * i);
        if (h == hash) {
            const uint32_t idx = (uint32_t)recomp_load32(c, table + 8ull * i + 4);
            return idx < count ? text_at(recomp_load64(c, entries + (uint64_t)idx * S64_SIZE + S64_TEXT), out, cap) : out;
        }
        if (!h) return out;
    }
    return out;
}

/* The map Link is in (Sequence_CurrentBanc), "" when it cannot be read. */
static const char *map_now(Ctx *c, char *out, size_t cap) { return string64_at(c, F_CURRENT_MAP, out, cap); }

/* Read-only Int flags used by the native heart HUD. Unknown never becomes an empty meter. */
static int health_number(Ctx *c, uint32_t hash, uint16_t *out) {
    const uint64_t mgr = rd64(c, rd64(c, GAMEDATA_HOLDER)), cn = mgr + 0xc8;
    if (!mgr || !rd_ok(cn, 0x28)) return 0;
    const uint32_t count = rd32(c, cn + CN_COUNT), cap = rd32(c, cn + CN_CAP);
    const uint64_t entries = rd64(c, cn + CN_ENTRIES), table = rd64(c, cn + CN_TABLE);
    if (!count || !cap || count > (1u << 20) || cap > (1u << 20) ||
        !rd_ok(entries, 0x28ull * count) || !rd_ok(table, 8ull * cap)) return 0;
    for (uint32_t k = 0, i = hash % cap; k < cap; k++, i = i + 1 == cap ? 0 : i + 1) {
        const uint32_t h = rd32(c, table + 8ull * i);
        if (!h) return 0;
        if (h != hash) continue;
        const uint32_t index = rd32(c, table + 8ull * i + 4);
        if (index >= count) return 0;
        const uint32_t value = rd32(c, entries + 0x28ull * index + 0x1c);
        if (value > COOP_POS_HEALTH_MAX) return 0;
        *out = (uint16_t)value;
        return 1;
    }
    return 0;
}

static void health_read(Ctx *c, CoopPos *me) {
    if (!(hos_oot_coop_presence() & COOP_PRESENCE_HEALTH)) return;
    uint16_t life, maximum;
    if (health_number(c, 0x31ab5580u, &life) && health_number(c, 0xfbe01da1u, &maximum) &&
        maximum && life <= maximum) me->health_q = life, me->max_health_q = maximum;
}

/* 1 when an event is playing, 0 when none, -1 when there is no event manager to ask: nothing is known then, nothing is sampled and nothing is said. */
static int event_read(Ctx *c) {
    const uint64_t events = rd64(c, rd64(c, EVENTMGR_HOLDER));
    return !events ? -1 : rd64(c, events + 104) != 0;
}

/* ---- calling the game from Link's update: the guest's registers as they were afterwards */

typedef struct { uint64_t x[8]; uint64_t stack[3]; int nstack; float s0; } Call;

/* s0_out (NULL: not wanted): the routine's float result. */
static uint64_t game_call(Ctx *c, uint64_t fn, const Call *k, float *s0_out) {
    A64Fn f = a64_lookup(fn);
    if (!f) return 0;
    const Ctx saved = *c;
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;   /* below what the hook's function holds under its stack pointer */
    uint32_t bits;
    for (int i = 0; i < k->nstack; i++) recomp_store64_sp(c, sp + 8u * (unsigned)i, k->stack[i]);
    for (int i = 0; i < 8; i++) c->x[i] = k->x[i];
    memcpy(&bits, &k->s0, 4);
    c->vreg[0][0] = bits;
    c->x[31] = sp, c->x[30] = 0;
    f(c);
    const uint64_t r = c->x[0];
    bits = (uint32_t)c->vreg[0][0];
    if (s0_out) memcpy(s0_out, &bits, 4);
    *c = saved;
    return r;
}

/* ---- an actor asked for, taken, placed and removed */

static void yaw_rot(float yaw, float rot[9]) {
    const float s = sinf(yaw), co = cosf(yaw);
    const float m[9] = {co, 0, s, 0, 1, 0, -s, 0, co};   /* a turn about +y: the third column (forward) is (sin, 0, cos) */
    memcpy(rot, m, sizeof m);
}

/* Asks the game for actor file name at pos, turned by yaw. 1 when the game took the request. */
static int actor_ask(Ctx *c, Puppet *p, const char *name, const float pos[3], float yaw) {
    const uint64_t b = p->block, mgr = rd64(c, ACTOR_MGR);
    if (!mgr || !rd_ok(b, B_SIZE)) return 0;
    memset(GP(b), 0, B_SIZE);
    text_copy(p->name, sizeof p->name, name);
    memcpy(GP(b + B_TEXT), p->name, strlen(p->name) + 1);
    recomp_store64(c, b + B_NAME, b + B_TEXT);
    float rot[9];
    const float one[3] = {1, 1, 1};
    yaw_rot(yaw, rot);
    put_floats(c, b + B_PLACE + 0x00, pos, 3);
    put_floats(c, b + B_PLACE + 0x0c, rot, 9);
    put_floats(c, b + B_PLACE + 0x30, one, 3);
    recomp_store64(c, b + B_PLACE + 0x40, EMPTY_TEXT);
    recomp_store8(c, b + B_PLACE + 0x98, 1);
    const Call k = {.x = {mgr, b + B_NAME, b + B_PLACE, b + B_REQUEST, 1, 0, 0, 0}, .stack = {0, b + B_OUTCOME, 0}, .nstack = 3};
    const int taken = (int)(game_call(c, CREATE_FN, &k, NULL) & 1);
    const uint64_t request = recomp_load64(c, b + B_REQUEST);
    if (P.trace)
        hos_log("coop: puppet: asked the game for %s at %.2f %.2f %.2f: %s (outcome %u, request %#llx)", name, pos[0], pos[1], pos[2],
                taken ? "taken" : "refused", (unsigned)recomp_load32(c, b + B_OUTCOME), (unsigned long long)request);
    return taken && request;
}

/* The actor is still the one made for the request and alive: its number and file name are the ones noted at the take
   (a removed actor's memory may hold another), its state made (3) or in the map (4). */
static int actor_alive(Ctx *c, const Puppet *p) {
    char n[NAME_MAX_LEN + 1];
    const uint64_t a = p->actor;
    if (!a || !rd_ok(a, A_SIZE)) return 0;
    const uint32_t st = (uint32_t)recomp_load32(c, a + A_STATE);
    return (st == 3 || st == 4) && (uint32_t)recomp_load32(c, a + A_ID) == p->actor_id &&
           !strcmp(text_at(recomp_load64(c, a + A_FILE), n, sizeof n), p->name);
}

/* Cancels a request whose actor was not taken: out of the pending queue and freed, or its actor deleted. */
static void request_cancel(Ctx *c, Puppet *p) {
    const uint64_t b = p->block, request = recomp_load64(c, b + B_REQUEST), queue = rd64(c, rd64(c, ACTOR_SYS) + 0x458);
    if (!request || !rd_ok(request, 0x30)) return;
    recomp_store64(c, b + B_MATCHER, MATCH_VTBL);
    recomp_store64(c, b + B_MATCHER + 8, b + B_REQUEST);
    const Call find = {.x = {queue, b + B_MATCHER}};
    const int pending = queue && (game_call(c, QUEUE_FIND_FN, &find, NULL) & 1);
    const Call end = {.x = {request, 1}};
    game_call(c, pending ? REQUEST_FREE_FN : REQUEST_DELETE_FN, &end, NULL);
    recomp_store64(c, b + B_REQUEST, 0);
    if (P.trace) hos_log("coop: puppet: the request for %s is cancelled (%s)", p->name, pending ? "it was still waiting" : "its actor is deleted");
}

enum { TAKE_FAILED = -1, TAKE_WAIT = 0, TAKE_MADE = 1 };

/* Follows a request: once the actor is made (state 3) it is taken, as the game's own askers take theirs. */
static int actor_take(Ctx *c, Puppet *p) {
    const uint64_t b = p->block, request = recomp_load64(c, b + B_REQUEST);
    if (!request || !rd_ok(request, 0x30)) return TAKE_FAILED;
    const uint32_t st = (uint32_t)recomp_load32(c, request) & 0xffff;
    if (st == 3) {
        const Call k = {.x = {request, 1, 0}};
        const uint64_t a = game_call(c, TAKE_FN, &k, NULL);
        recomp_store64(c, b + B_REQUEST, 0);
        if (!rd_ok(a, A_SIZE)) return TAKE_FAILED;
        p->actor = a, p->actor_id = (uint32_t)recomp_load32(c, a + A_ID);
        return TAKE_MADE;
    }
    if (st == 4) {   /* the game gave the request up */
        const Call k = {.x = {request}};
        game_call(c, DROP_FN, &k, NULL);
        recomp_store64(c, b + B_REQUEST, 0);
        return TAKE_FAILED;
    }
    if (st == 5 || st == 6) {
        request_cancel(c, p);
        return TAKE_FAILED;
    }
    return TAKE_WAIT;
}

static void actor_place(Ctx *c, const Puppet *p, const float pos[3], float yaw) {
    float rot[9], m[12];
    yaw_rot(yaw, rot);
    for (int r = 0; r < 3; r++) memcpy(m + 4 * r, rot + 3 * r, 12), m[4 * r + 3] = pos[r];
    put_floats(c, P.scratch + SCRATCH_MTX, m, 12);
    const Call k = {.x = {p->actor, P.scratch + SCRATCH_MTX, 0}};
    game_call(c, SET_MTX_FN, &k, NULL);
    put_floats(c, p->actor + A_POS, pos, 3), put_floats(c, p->actor + A_ROT, rot, 9);
    put_floats(c, p->actor + A_POS2, pos, 3), put_floats(c, p->actor + A_ROT2, rot, 9);
}

/* ---- animation: an actor's animation control and its slots, each playing a node of the actor's animation set by name */

static uint64_t anim_control(Ctx *c, uint64_t actor) {
    const uint64_t control = rd64(c, rd64(c, rd64(c, rd64(c, actor + A_PARTS) + 0x40) + 0x18) + 0x18);
    return rd_ok(control, 0x28) ? control : 0;
}

static int anim_slots(Ctx *c, uint64_t control) {
    const uint32_t n = control ? (uint32_t)recomp_load32(c, control + 0x18) : 0;
    return n <= 64 ? (int)n : 0;
}

static uint64_t anim_slot(Ctx *c, uint64_t control, int i) { return rd64(c, recomp_load64(c, control + 0x20) + 0x48ull * (unsigned)i); }

/* What Link plays, into the first slots of me: each slot's node and its frame. */
static void anim_read(Ctx *c, uint64_t actor, CoopPos *me) {
    const uint64_t control = anim_control(c, actor);
    const int n = anim_slots(c, control);
    me->nslots = 0;
    for (int i = 0; i < n && i < COOP_POS_SLOTS; i++) {
        const uint64_t slot = anim_slot(c, control, i);
        float frame = 0;
        text_at(rd64(c, slot + AS_SLOT_NAME), me->slot[i].node, sizeof me->slot[i].node);
        if (me->slot[i].node[0] && rd_ok(slot + AS_SLOT_FRAME, sizeof frame))
            floats_at(slot + AS_SLOT_FRAME, &frame, 1);
        me->slot[i].frame = isfinite(frame) ? frame : 0;
        me->nslots = (uint8_t)(i + 1);
    }
}

/* The member's animation on its actor: a slot is asked for a node when the member's changed (the game's own request:
   rate 1, no start frame, the node's own blend, nothing when the slot plays it already), and where the actor's
   animation set has the node, its frame is set every frame. */
static void anim_play(Ctx *c, Puppet *p, const CoopPos *at) {
    const uint64_t control = anim_control(c, p->actor);
    const int n = anim_slots(c, control);
    for (int i = 0; i < n && i < at->nslots && i < COOP_POS_SLOTS; i++) {
        if (!at->slot[i].node[0]) continue;
        if (strcmp(at->slot[i].node, p->node[i])) {
            const uint64_t req = P.scratch + SCRATCH_PLAY, text = P.scratch + SCRATCH_NODE;
            const float rate = 1, none = -1;
            text_copy(p->node[i], sizeof p->node[i], at->slot[i].node);
            memset(GP(req), 0, 0x30);
            memcpy(GP(text), p->node[i], strlen(p->node[i]) + 1);
            recomp_store64(c, req + 0x00, p->actor), recomp_store64(c, req + 0x08, text), recomp_store32(c, req + 0x10, (uint32_t)i);
            put_floats(c, req + 0x14, &rate, 1), put_floats(c, req + 0x18, &none, 1), put_floats(c, req + 0x1c, &none, 1);
            recomp_store8(c, req + 0x20, 1);
            const Call k = {.x = {req}};
            p->plays[i] = (uint8_t)(game_call(c, AS_PLAY_FN, &k, NULL) & 1);
            if (P.trace) hos_log("coop: puppet: %s slot %d: asked to play '%s': %s", p->name, i, p->node[i], p->plays[i] ? "played" : "its animation set has no such node");
        }
        if (p->plays[i]) {
            const Call k = {.x = {control, (uint64_t)i}, .s0 = at->slot[i].frame};
            game_call(c, AS_FRAME_SET_FN, &k, NULL);
        }
    }
}

/* ---- cosmetic sword/shield. Native kinds differ from hand slots; neither comes from the packet. */
static const unsigned gear_slot[2] = {0, 4}, gear_kind[2] = {0, 6};
static const char *const swords[COOP_SWORD_COUNT] = {
    "", "Weapon_Sword_Kokiri", "Weapon_Sword_Master", "Weapon_Sword_Biggoron", "Weapon_Sword_Giant"
};
static const char *const shields[COOP_SHIELD_COUNT] = {
    "", "Weapon_Shield_Deku", "Weapon_Shield_Hylian", "Weapon_Shield_Mirror"
};

static int age_permitted(uint8_t flags) {
    const int bit = flags & COOP_POS_ADULT ? COOP_PRESENCE_ADULT_BODY : COOP_PRESENCE_CHILD_BODY;
    return (hos_oot_coop_presence() & bit) != 0;
}

static uint8_t gear_id(unsigned piece, unsigned id, int adult) {
    if (!piece) return id < COOP_SWORD_COUNT && (!id || (adult ? id != COOP_SWORD_KOKIRI : id == COOP_SWORD_KOKIRI)) ? (uint8_t)id : 0;
    return id < COOP_SHIELD_COUNT && (!id || (adult ? id != COOP_SHIELD_DEKU : id != COOP_SHIELD_MIRROR)) ? (uint8_t)id : 0;
}

static const char *gear_name(unsigned piece, unsigned id) {
    return piece ? (id < COOP_SHIELD_COUNT ? shields[id] : "") : (id < COOP_SWORD_COUNT ? swords[id] : "");
}

/* ---- cosmetic outfit: the worn tunic, boots and mask. The game's own pouch names, read from the player's game data,
   and the wire's numbers (coop_proto.h): a name this table does not have is 0, and a number goes back through the receiver's
   own table, never as a name. */
typedef struct { const char *name; uint8_t id; } OutfitName;
static const OutfitName outfit_tunics[] = {
    {"Armor_Adult_Normal", COOP_TUNIC_KOKIRI}, {"Obj_Armor_Child_Normal", COOP_TUNIC_KOKIRI},
    {"Armor_Adult_Goron", COOP_TUNIC_GORON}, {"Armor_Adult_Zora", COOP_TUNIC_ZORA}};
static const OutfitName outfit_boots[] = {{"Armor_Adult_HeavyBoot", COOP_BOOTS_IRON}, {"Armor_Adult_HoverBoot", COOP_BOOTS_HOVER}};
static const OutfitName outfit_masks[] = {
    {"Armor_Child_Mask_Keaton", COOP_MASK_KEATON}, {"Armor_Child_Mask_Skull", COOP_MASK_SKULL}, {"Armor_Child_Mask_Spooky", COOP_MASK_SPOOKY},
    {"Armor_Child_Mask_Bunny", COOP_MASK_BUNNY}, {"Armor_Child_Mask_Goron", COOP_MASK_GORON}, {"Armor_Child_Mask_Zora", COOP_MASK_ZORA},
    {"Armor_Child_Mask_Gerudo", COOP_MASK_GERUDO}, {"Armor_Child_Mask_Truth", COOP_MASK_TRUTH}};
enum { OUTFIT_TUNIC, OUTFIT_BOOTS, OUTFIT_MASK };

/* The wire number of a pouch name in table t (0: not in it). */
static uint8_t outfit_number(const OutfitName *t, size_t n, const char *name) {
    for (size_t i = 0; i < n; i++)
        if (!strcmp(name, t[i].name)) return t[i].id;
    return 0;
}

/* Whether a number is something this age wears: the Goron and Zora tunics and both boots are the adult's, the masks the child's.
   Anything else (another age's, or a number this build does not know) is nothing. */
static int outfit_fits(unsigned part, unsigned id, int adult) {
    if (part == OUTFIT_TUNIC) return id == COOP_TUNIC_KOKIRI || (adult && (id == COOP_TUNIC_GORON || id == COOP_TUNIC_ZORA));
    if (part == OUTFIT_BOOTS) return adult && (id == COOP_BOOTS_IRON || id == COOP_BOOTS_HOVER);
    return !adult && id > COOP_MASK_NONE && id < COOP_MASK_COUNT;
}

/* What Link wears now, from his game data (the pouch's chosen names): into me->tunic, boots and mask. */
static void outfit_read(Ctx *c, CoopPos *me) {
    char name[NAME_MAX_LEN + 1];
    const int adult = (me->flags & COOP_POS_ADULT) != 0;
    uint8_t id = outfit_number(outfit_tunics, sizeof outfit_tunics / sizeof outfit_tunics[0], string64_at(c, F_EQUIP_ARMOR, name, sizeof name));
    me->tunic = outfit_fits(OUTFIT_TUNIC, id, adult) ? id : 0;
    id = outfit_number(outfit_boots, sizeof outfit_boots / sizeof outfit_boots[0], string64_at(c, F_EQUIP_BOOT, name, sizeof name));
    me->boots = outfit_fits(OUTFIT_BOOTS, id, adult) ? id : 0;
    id = outfit_number(outfit_masks, sizeof outfit_masks / sizeof outfit_masks[0], string64_at(c, F_EQUIP_HEAD, name, sizeof name));
    me->mask = outfit_fits(OUTFIT_MASK, id, adult) ? id : 0;
}

static uint64_t equipment_user(Ctx *c, uint64_t actor) {
    const uint64_t eu = rd64(c, rd64(c, actor + A_PARTS) + 0x200);
    return rd_ok(eu, 0x13c4) && rd64(c, eu + 0x18) == actor ? eu : 0;
}

/* The live piece in the equipment user's link record n (0 to 7 the hand slots, 8 to 20 the 13 armour links that follow them). The
   local native link, not a peer-chosen address. Generation belongs to the holder, not the actor ID. */
static uint64_t piece_at(Ctx *c, uint64_t eu, unsigned n) {
    const uint64_t link = eu + 0x20 + 0x18 * n, holder = rd64(c, link + 8);
    const uint32_t generation = rd32(c, link + 16);
    if (!holder || generation == UINT32_MAX || !rd_ok(holder, 0x50) || rd32(c, holder + 0x48) != generation) return 0;
    const uint64_t actor = rd64(c, holder + 0x40);
    if (!rd_ok(actor, A_SIZE)) return 0;
    const unsigned state = rd32(c, actor + A_STATE);
    return state >= 3 && state <= 6 ? actor : 0;
}

static uint64_t equipment_actor(Ctx *c, uint64_t eu, unsigned piece) { return piece_at(c, eu, gear_slot[piece]); }

static void equipment_read(Ctx *c, uint64_t actor, CoopPos *me) {
    const uint64_t eu = equipment_user(c, actor);
    if (!eu) return;
    for (unsigned piece = 0; piece < 2; piece++) {
        const uint64_t item = equipment_actor(c, eu, piece);
        char name[NAME_MAX_LEN + 1];
        if (!item || !text_at(rd64(c, item + A_FILE), name, sizeof name)[0]) continue;
        const unsigned count = piece ? COOP_SHIELD_COUNT : COOP_SWORD_COUNT;
        for (unsigned id = 1; id < count; id++) {
            if (strcmp(name, gear_name(piece, id))) continue;
            const uint8_t value = gear_id(piece, id, (me->flags & COOP_POS_ADULT) != 0);
            if (!value) break;
            const Call state = {.x = {eu, gear_slot[piece]}};
            const uint64_t hand = game_call(c, EQUIP_STATE_FN, &state, NULL);
            if (hand != 1 && hand != 2) break;   /* inactive or unknown binding: draw nothing, not a guessed sheath */
            if (piece) me->shield = value; else me->sword = value;
            if (hand == 1) me->hands |= (uint8_t)(1u << piece);
            break;
        }
    }
}

/* ---- diagnostic (HOS_COOP_EQUIP_PROBE=1 with HOS_COOP_TRACE=1): what an EquipmentUser holds, per kind (the table at +0x10b0,
   one record pointer for each of the 18 kinds) and per hand slot (the live links at +0x20), as the names of the pieces found in
   or just behind each record, so that a run says which kind carries the tunic, the boots, the mask and a held item. Reads only,
   guarded; logs when what it finds changes. */
static int piece_name(const char *s) {
    return !strncmp(s, "Armor_", 6) || !strncmp(s, "Weapon_", 7) || !strncmp(s, "Item_", 5) || !strncmp(s, "Obj_Armor", 9);
}

/* The piece name a qword w stands for: the text itself, a cell that holds the text, or an actor (state 3..6) of that file. */
static const char *probe_word(Ctx *c, uint64_t w, char *out, size_t cap) {
    if (!rd_ok(w, 8)) return NULL;
    if (piece_name(text_at(w, out, cap))) return out;
    if (piece_name(text_at(rd64(c, w), out, cap))) return out;
    if (rd_ok(w, A_SIZE)) {
        const uint32_t st = rd32(c, w + A_STATE);
        if (st >= 3 && st <= 6 && piece_name(text_at(rd64(c, w + A_FILE), out, cap))) return out;
    }
    return NULL;
}

static void equipment_probe(Ctx *c, uint64_t eu, const char *who) {
    static uint64_t last[2];
    char line[1800], name[NAME_MAX_LEN + 1];
    size_t used = 0;
    uint64_t sum = 1469598103934665603ull;
    for (unsigned kind = 0; kind < 18; kind++) {
        const uint64_t record = rd64(c, eu + 0x10b0 + 8ull * kind);
        if (!record) continue;
        used += (size_t)snprintf(line + used, sizeof line - used, " kind %u record %#llx:", kind, (unsigned long long)record);
        unsigned hits = 0;
        for (unsigned off = 0; off < 0xe0 && hits < 4 && rd_ok(record, 0xe8); off += 8) {
            const uint64_t w = rd64(c, record + off);
            const char *n = probe_word(c, w, name, sizeof name);
            if (n) {
                used += (size_t)snprintf(line + used, sizeof line - used, " +%#x %s;", off, n), hits++;
                continue;
            }
            if (!rd_ok(w, 0x68)) continue;   /* one more step: a holder or a request behind the record's pointer */
            for (unsigned off2 = 0; off2 < 0x60 && hits < 4; off2 += 8)
                if ((n = probe_word(c, rd64(c, w + off2), name, sizeof name)))
                    used += (size_t)snprintf(line + used, sizeof line - used, " +%#x->+%#x %s;", off, off2, n), hits++;
        }
        if (used + 200 > sizeof line) break;
    }
    for (unsigned slot = 0; slot < 21 && used + 100 < sizeof line; slot++) {   /* the live links (hands 0 to 7, armour 8 to 20): a holder whose generation still matches */
        const uint64_t actor = piece_at(c, eu, slot);
        if (!actor || !text_at(rd64(c, actor + A_FILE), name, sizeof name)[0]) continue;
        used += (size_t)snprintf(line + used, sizeof line - used, " %s %u %s (actor state %u);", slot < 8 ? "slot" : "armour link", slot < 8 ? slot : slot - 8, name,
                                 (unsigned)rd32(c, actor + A_STATE));
    }
    for (size_t i = 0; i < used; i++) sum = (sum ^ (uint8_t)line[i]) * 1099511628211ull;
    uint64_t *seen = &last[!strcmp(who, "own")];
    if (sum == *seen) return;
    *seen = sum;
    hos_log("coop: equip probe (%s): eu %#llx:%s", who, (unsigned long long)eu, used ? line : " no kind holds a record");
}

/* ---- the outfit on a remote body (POS v4): its tunic, boots and mask, asked of its equipment user by kind. The game's own names of
   the kinds (the table read from the image: Weapon 0, SubWeapon 1, ThirdWeapon 2, Sheath 3, Quiver 4, Bow 5, Shield 6, ArmorHead 7,
   ArmorUpper 8, ArmorLower 9, ArmorHand 10, Tool 11, SubTool 12, Accessory1 to 4, Extra 17) make the tunic ArmorUpper, the boots
   ArmorLower and the mask ArmorHead. A piece lives in one of 13 armour links, each of one kind (the game's table, in the
   image: link 1 is ArmorUpper's, 2 ArmorLower's, 0 ArmorHead's as seen in a game); the game's own "no tunic" removes link 1. */
static const unsigned outfit_kind[3] = {8, 9, 7};
static const uint8_t armour_link_kind[13] = {7, 8, 9, 10, 3, 7, 7, 4, 13, 14, 15, 17, 16};   /* (link 0 is ArmorHead's in a game: a mask landed there, as the player's own does) */
static const unsigned outfit_link[3] = {1, 2, 0};   /* where a piece of each part is removed when none is seen (a request still waiting) */
static const struct { const OutfitName *names; size_t n; } outfit_parts[3] = {
    {outfit_tunics, sizeof outfit_tunics / sizeof outfit_tunics[0]}, {outfit_boots, sizeof outfit_boots / sizeof outfit_boots[0]},
    {outfit_masks, sizeof outfit_masks / sizeof outfit_masks[0]}};

/* The piece a body wears for a wire number: the game's own name, "" for none and for the Kokiri tunic (the body wears it: the game's
   "no tunic" is that very name on ArmorUpper). Nothing outside the table is ever a name. */
static const char *outfit_piece(unsigned part, unsigned id) {
    if (!id || (part == OUTFIT_TUNIC && id == COOP_TUNIC_KOKIRI)) return "";
    for (size_t i = 0; i < outfit_parts[part].n; i++)
        if (outfit_parts[part].names[i].id == id) return outfit_parts[part].names[i].name;
    return "";
}

/* Whether name is a piece this adapter asks for in part (a default head or any other piece the game gave the body is not). */
static int outfit_ours(unsigned part, const char *name) {
    for (size_t i = 0; i < outfit_parts[part].n; i++)
        if (!strcmp(name, outfit_parts[part].names[i].name) && *outfit_piece(part, outfit_parts[part].names[i].id)) return 1;
    return 0;
}

/* The live piece of this adapter's in the armour links of part's kind: its actor, its name in name, its link (0 to 12) in link. */
static uint64_t outfit_find(Ctx *c, uint64_t eu, unsigned part, char *name, size_t cap, unsigned *link) {
    for (unsigned n = 0; n < 13; n++) {
        if (armour_link_kind[n] != outfit_kind[part]) continue;
        const uint64_t actor = piece_at(c, eu, 8 + n);
        if (actor && outfit_ours(part, text_at(rd64(c, actor + A_FILE), name, cap))) return *link = n, actor;
    }
    name[0] = 0;
    return 0;
}

static void outfit_remove(Ctx *c, Puppet *p, uint64_t eu, unsigned part, unsigned link, const char *why) {
    const Call remove = {.x = {eu, link, 0}};
    game_call(c, OUTFIT_REMOVE_FN, &remove, NULL);
    p->outfit[part] = 0, p->outfit_set[part] = 1, p->outfit_asks[part] = 0;
    if (P.trace) hos_log("coop: puppet: %s %s removed (armour link %u): %s", p->name, part == OUTFIT_TUNIC ? "tunic" : part == OUTFIT_BOOTS ? "boots" : "mask", link, why);
}

/* The outfit the member's pose says, on its body: each part is what its wire number names for this age within the equipment permission;
   another of this adapter's pieces, or one no longer wanted, is removed first; a missing piece is asked for, no more than once in the backoff. */
static void outfit_play(Ctx *c, Puppet *p, uint64_t eu, const CoopPos *at, int permitted, uint64_t now) {
    if (!P.outfit) return;
    const int adult = (at->flags & COOP_POS_ADULT) != 0;
    const uint8_t wire[3] = {at->tunic, at->boots, at->mask};
    for (unsigned part = 0; part < 3; part++) {
        const uint8_t id = permitted && outfit_fits(part, wire[part], adult) ? wire[part] : 0;
        const char *wanted = outfit_piece(part, id);
        char name[NAME_MAX_LEN + 1];
        unsigned link = 0;
        const uint64_t item = outfit_find(c, eu, part, name, sizeof name, &link);
        if (item && strcmp(name, wanted)) {   /* another of ours, or none wanted: it goes (a new one is asked for on a later frame) */
            outfit_remove(c, p, eu, part, link, wanted[0] ? "another is wanted" : "none is wanted");
            continue;
        }
        if (!wanted[0]) {
            if (p->outfit_set[part] && p->outfit[part]) outfit_remove(c, p, eu, part, outfit_link[part], "a request still waiting is cancelled");
            p->outfit[part] = 0, p->outfit_set[part] = 1, p->outfit_asks[part] = 0;
            continue;
        }
        if (item) {
            p->outfit[part] = id, p->outfit_set[part] = 1, p->outfit_asks[part] = 0;
            continue;
        }
        const int again = p->outfit_set[part] && p->outfit[part] == id;   /* the same piece asked for before, not seen worn */
        if (again && now - p->outfit_at[part] < AGAIN_MS) continue;
        if (again && p->outfit_asks[part] >= OUTFIT_ASKS) {
            if (p->outfit_asks[part] == OUTFIT_ASKS && P.trace)
                hos_log("coop: puppet: %s %s %s was asked for %d times and not seen; no more requests for it", p->name,
                        part == OUTFIT_TUNIC ? "tunic" : part == OUTFIT_BOOTS ? "boots" : "mask", wanted, OUTFIT_ASKS);
            p->outfit_asks[part] = OUTFIT_ASKS + 1;   /* (said once) */
            continue;
        }
        const uint64_t cell = p->block + B_OUTFIT + part * B_GEAR_STRIDE, text = cell + 8;
        memcpy(GP(text), wanted, strlen(wanted) + 1);
        recomp_store64(c, cell, text);
        const Call equip = {.x = {eu, outfit_kind[part], cell, 0, UINT32_MAX, 1, 0}};
        const int requested = (int)(game_call(c, EQUIP_FN, &equip, NULL) & 1);
        p->outfit_asks[part] = again ? (uint8_t)(p->outfit_asks[part] + 1) : 1;
        p->outfit[part] = id, p->outfit_set[part] = 1, p->outfit_at[part] = now;
        if (P.trace) hos_log("coop: puppet: %s %s %s request: %s", p->name, part == OUTFIT_TUNIC ? "tunic" : part == OUTFIT_BOOTS ? "boots" : "mask", wanted, requested ? "taken" : "not taken");
    }
}

static void equipment_play(Ctx *c, Puppet *p, const CoopPos *at, uint64_t now) {
    if (!P.gear) return;
    const uint64_t eu = equipment_user(c, p->actor);
    if (!eu) return;
    if (P.probe) equipment_probe(c, eu, "puppet");
    const int permitted = (hos_oot_coop_presence() & COOP_PRESENCE_EQUIPMENT) != 0;
    for (unsigned piece = 0; piece < 2; piece++) {
        const uint8_t id = permitted ? gear_id(piece, piece ? at->shield : at->sword, (at->flags & COOP_POS_ADULT) != 0) : 0;
        const uint64_t item = equipment_actor(c, eu, piece);
        char name[NAME_MAX_LEN + 1] = {0};
        if (item) text_at(rd64(c, item + A_FILE), name, sizeof name);
        const char *wanted = gear_name(piece, id);
        if (!id) {
            /* Unknown, unsupported age or removed equipment never leaves the previous piece visible. */
            if (item || (p->gear_set[piece] && p->gear[piece])) {
                const Call remove = {.x = {eu, gear_slot[piece], 1, 0, 0, 0, 0, 1}};
                game_call(c, EQUIP_REMOVE_FN, &remove, NULL);
            }
            p->gear[piece] = 0, p->gear_set[piece] = 1;
            continue;
        }
        if (strcmp(name, wanted)) {
            if (p->gear_set[piece] && p->gear[piece] == id && now - p->gear_at[piece] < AGAIN_MS) continue;
            const uint64_t cell = p->block + B_GEAR + piece * B_GEAR_STRIDE, text = cell + 8;
            memcpy(GP(text), wanted, strlen(wanted) + 1);
            recomp_store64(c, cell, text);
            const Call equip = {.x = {eu, gear_kind[piece], cell, 2, UINT32_MAX, 1, 0}};
            const int requested = (int)(game_call(c, EQUIP_FN, &equip, NULL) & 1);
            p->gear[piece] = id, p->gear_set[piece] = 1, p->gear_at[piece] = now;
            if (P.trace) hos_log("coop: puppet: %s %s request %u: %s", p->name, piece ? "shield" : "sword", id, requested ? "taken" : "not taken");
            continue;   /* no hand call until the native piece is observed, not just requested */
        }
        p->gear[piece] = id, p->gear_set[piece] = 1;
        const Call state = {.x = {eu, gear_slot[piece]}};
        const unsigned want = (at->hands & (1u << piece)) ? 1 : 2;
        if (game_call(c, EQUIP_STATE_FN, &state, NULL) != want) {
            const Call hand = {.x = {eu, gear_slot[piece], want}};
            game_call(c, EQUIP_HAND_FN, &hand, NULL);
        }
    }
    outfit_play(c, p, eu, at, permitted, now);
}

/* ---- a member's actor */

static void say_counts(const char *when) {
    hos_log("coop: players: %s: made %u, deleted %u (%u by this game, %u gone with their map), %u still shown, %u requests failed", when, P.made,
            P.deleted + P.taken_away, P.deleted, P.taken_away, P.made - P.deleted - P.taken_away, P.failed);
}

/* Removes what was made or asked for member id: nothing of it is left in the game. */
static void puppet_remove(Ctx *c, int id, const char *why, uint64_t now, uint64_t retry_ms) {
    Puppet *p = &P.puppet[id];
    if (p->state == PP_NONE) return;
    if (p->state == PP_ASKED) {
        request_cancel(c, p), P.failed++;
        retry_ms = AGAIN_MS;
    } else if (actor_alive(c, p)) {
        const Call k = {.x = {p->actor, 0}};
        game_call(c, ACTOR_DELETE_FN, &k, NULL);
        P.deleted++;
    } else {
        P.taken_away++;   /* the game removed it (its map went) */
        retry_ms = AGAIN_MS;
    }
    hos_log("coop: puppet: member %d is hidden (%s)", id, why);
    p->state = PP_NONE, p->actor = 0, p->again_ms = now + retry_ms;
    coop_follow_body_reset(&p->follow);
}

static void remove_all(Ctx *c, const char *why, uint64_t now, uint64_t retry_ms) {
    int any = 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) any |= P.puppet[id].state != PP_NONE, puppet_remove(c, id, why, now, retry_ms);
    if (any) say_counts(why);
}

/* HOS_COOP_POSE_TRACE: member id's body this update, as it is drawn (held: nothing was placed, the body stays where was says) */
static void pose_trace_drawn(int id, const Puppet *p, const CoopPos *at, const float was[3], int held, uint64_t now) {
    CoopPoseDrawn d = {.member = id, .held = (uint8_t)held, .at = *at, .was_valid = 1, .info = P.place[id]};
    for (int i = 0; i < COOP_POS_SLOTS; i++) d.plays |= (uint8_t)(p->plays[i] ? 1u << i : 0u);
    memcpy(d.was, was, sizeof d.was);
    coop_pose_trace_drawn(&P.pose, now, &d);
}

/* HOS_COOP_TRACE: what the follower did with member id's body this frame (coop_follow.h): the jumps it eased, the steps the game read back
   past COOP_SNAP_M, and the metrics every few seconds (how uneven the steps of a moving body are; how still a standing one is drawn). */
static void follow_say(int id, const CoopFollowDrawn *d) {
    if (d->snap) hos_log("coop: puppet: member %d snap %.2f m (%s)", id, d->snap_m, d->snap_m >= COOP_SNAP_WARP_M ? "warp" : "shown");
    if (d->jump > 0.0f) {
        if (d->from_spawn) hos_log("coop: puppet: member %d eased from where it was made, %.2f m", id, d->jump);
        else hos_log("coop: puppet: member %d target jump %.2f m (%s)", id, d->jump, d->warp ? "warp, at once" : d->eased ? "eased" : "at once");
    }
    if (d->steps_report)
        hos_log("coop: puppet: member %d steps: %d frames (%d moving), mean %.3f m, uneven %.2f (worst %.2f), frame %.1f ms, game moved %.3f m (max %.3f)", id,
                d->steps.frames, d->steps.moving, d->steps.mean_step, d->steps.uneven, d->steps.uneven_max, coop_cadence_period_ms(&P.cadence),
                d->steps.game_moved, d->steps.game_moved_max);
    if (d->still_report)
        hos_log("coop: puppet: member %d still: %d frames (%d held), drawn max step %.1f mm (%.1f mm/s), max turn %.2f deg; handed in max step %.1f mm (%.1f mm/s), max turn %.2f deg",
                id, d->still.frames, d->still.held, d->still.drawn_step * 1000.0f, d->still.drawn_path * 1000.0f, d->still.drawn_turn * 57.29578f,
                d->still.in_step * 1000.0f, d->still.in_path * 1000.0f, d->still.in_turn * 57.29578f);
}

/* Member id this frame: reason (coop_players_show) and, when it is heard, its place. */
static void puppet_step(Ctx *c, int id, int reason, const CoopPos *at, uint64_t now) {
    Puppet *p = &P.puppet[id];
    const int heard = reason == COOP_PLAYER_SHOWN || reason == COOP_PLAYER_HELD || reason == COOP_PLAYER_OTHER_MAP;
    if (!heard) p->map[0] = 0;
    else if (strcmp(p->map, at->area)) {   /* the first sight, and each change of map */
        text_copy(p->map, sizeof p->map, at->area);
        hos_log("coop: puppet: member %d is in %s at %.2f %.2f %.2f, %s Link%s", id, at->area, at->pos[0], at->pos[1], at->pos[2],
                at->flags & COOP_POS_ADULT ? "adult" : "child", reason != COOP_PLAYER_OTHER_MAP ? "" : " (another map than this game's: not shown)");
    }
    const char *name = P.actor_name[(at->flags & COOP_POS_ADULT) != 0];
    if (p->state != PP_NONE && ((reason != COOP_PLAYER_SHOWN && reason != COOP_PLAYER_HELD) || strcmp(p->name, name)))
        puppet_remove(c, id, reason != COOP_PLAYER_SHOWN && reason != COOP_PLAYER_HELD ? coop_players_why(reason) : "another actor is shown for it",
                      now, reason == COOP_PLAYER_TIMED_OUT ? 0 : AGAIN_MS);
    if (reason == COOP_PLAYER_HELD) coop_follow_body_break(&p->follow);   /* (silent: followed afresh when it moves again) */
    if (reason != COOP_PLAYER_SHOWN) {
        if (reason == COOP_PLAYER_HELD && P.pose.armed && p->state == PP_SHOWN && actor_alive(c, p)) {
            float was[3];
            floats_at(p->actor + A_POS, was, 3);
            pose_trace_drawn(id, p, at, was, 1, now);
        }
        return;
    }
    if (p->state == PP_NONE) {
        if (now < p->again_ms) return;
        if (!actor_ask(c, p, name, at->pos, at->yaw)) {
            P.failed++, p->again_ms = now + AGAIN_MS;
            return;
        }
        p->state = PP_ASKED, p->asked_ms = now;
    }
    if (p->state == PP_ASKED) {
        const int r = actor_take(c, p);
        if (r == TAKE_WAIT && now - p->asked_ms < ASK_MS) return;
        if (r != TAKE_MADE) {
            if (r == TAKE_WAIT) request_cancel(c, p);
            hos_log("coop: puppet: %s for member %d was not made (%s)", p->name, id, r == TAKE_WAIT ? "not after 20 s" : "the game gave it up");
            P.failed++, p->state = PP_NONE, p->again_ms = now + AGAIN_MS;
            return;
        }
        P.made++, p->state = PP_SHOWN, p->said_ms = now;
        memset(p->node, 0, sizeof p->node), memset(p->plays, 0, sizeof p->plays);
        memset(p->gear_set, 0, sizeof p->gear_set);
        memset(p->outfit, 0, sizeof p->outfit), memset(p->outfit_set, 0, sizeof p->outfit_set), memset(p->outfit_asks, 0, sizeof p->outfit_asks);   /* a new body wears nothing */
        coop_follow_body_reset(&p->follow);   /* a new body: nothing carried, eased from where the game made it */
        hos_log("coop: puppet: member %d is shown as %s at %.2f %.2f %.2f (made in %u ms)", id, p->name, at->pos[0], at->pos[1], at->pos[2],
                (unsigned)(now - p->asked_ms));
    }
    if (!actor_alive(c, p)) {   /* the game removed it: no longer this file's to delete */
        P.taken_away++, p->state = PP_NONE, p->actor = 0, p->again_ms = now + AGAIN_MS, coop_follow_body_reset(&p->follow);
        hos_log("coop: puppet: member %d's actor is gone (the game removed it)", id);
        return;
    }
    float was[3];   /* (where the game has the actor now, a frame after it was last placed) */
    floats_at(p->actor + A_POS, was, 3);
    CoopPos drawn = *at;   /* the place worked out for this frame, followed in even steps (coop_follow.h) */
    CoopFollowDrawn followed;
    if (P.follow) {   /* (held: the place is a held pose's, the member's game plays an event: the follower stands aside, the poses' own sweep to where the event ends is the movement) */
        coop_players_follow(&p->follow, &P.cadence, &drawn, &P.place[id], was, P.place[id].held, now, &followed);
    } else {   /* (HOS_COOP_FOLLOW=0: as it is worked out; the steps metric still reads what is drawn, so the log's numbers compare) */
        memset(&followed, 0, sizeof followed);
        followed.steps_report = coop_follow_steps_step(&p->follow.steps, was, drawn.pos, now, &followed.steps);
    }
    actor_place(c, p, drawn.pos, drawn.yaw);
    if (P.anim) anim_play(c, p, &drawn);
    equipment_play(c, p, &drawn, now);
    if (P.pose.armed) pose_trace_drawn(id, p, &drawn, was, 0, now);
    if (P.trace) follow_say(id, &followed);
    if (P.trace && now - p->said_ms >= 2000) {
        p->said_ms = now;
        hos_log("coop: puppet: member %d's %s at %.2f %.2f %.2f, facing %.0f degrees (the actor: state %u, was at %.2f %.2f %.2f, %d animation slots)",
                id, p->name, drawn.pos[0], drawn.pos[1], drawn.pos[2], drawn.yaw * 57.29578f, (unsigned)recomp_load32(c, p->actor + A_STATE), was[0], was[1],
                was[2], anim_slots(c, anim_control(c, p->actor)));
    }
}
typedef struct { int member; uint64_t now; const CoopPos *pose; int hold; } BodyWrite;

static int body_write(void *game, const void *payload) {
    const BodyWrite *body = payload;
    if (!(hos_oot_coop_presence() & COOP_PRESENCE_CHILD_BODY)) return 0;
    if (P.storage_failed) return 0;
    if (!P.show || body->member < 1 || body->member > COOP_MAX_MEMBERS || !body->pose || !age_permitted(body->pose->flags)) return 0;
    if (body->hold) {
        puppet_step(game, body->member, COOP_PLAYER_HELD, body->pose, body->now);
        return 1;   /* ticket checked by the owner; no allocation, creation or pose update */
    }
    if (!P.blocks) {
        P.blocks = hos_sys_alloc((uint64_t)B_SIZE * (COOP_MAX_MEMBERS + 1) + SCRATCH_SIZE, 16);
        if (!P.blocks) {
            P.storage_failed = 1;
            hos_log("coop: players: body request storage could not be allocated; no bodies are created this start");
            return 0;
        }
        P.scratch = P.blocks + (uint64_t)B_SIZE * (COOP_MAX_MEMBERS + 1);
        for (int id = 0; id <= COOP_MAX_MEMBERS; id++) P.puppet[id].block = P.blocks + (uint64_t)B_SIZE * (unsigned)id;
    }
    puppet_step(game, body->member, COOP_PLAYER_SHOWN, body->pose, body->now);
    return 1;
}


/* ---- the test feed (HOS_COOP_PLAYERS_TEST): a made-up member whose positions come from a file */

static void test_read(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        hos_log("coop: players: HOS_COOP_PLAYERS_TEST: %s cannot be read", path);
        return;
    }
    char line[256];
    while (fgets(line, sizeof line, f) && P.nsteps < TEST_STEPS) {
        TestStep s = {0};
        char what[16] = "";
        int n = 0;
        if (sscanf(line, "%f %15s %n", &s.t, what, &n) < 2 || what[0] == '#') continue;
        const char *rest = line + n;
        if (!strcmp(what, "actor") && sscanf(rest, "%63s", s.text) == 1) s.kind = T_ACTOR;
        else if (!strcmp(what, "at") && sscanf(rest, "%47s %f %f %f %f", s.text, &s.v[0], &s.v[1], &s.v[2], &s.v[3]) == 5) s.kind = T_AT;
        else if (!strcmp(what, "abs") && sscanf(rest, "%47s %f %f %f %f", s.text, &s.v[0], &s.v[1], &s.v[2], &s.v[3]) == 5) s.kind = T_ABS;
        else if (!strcmp(what, "shadow") && sscanf(rest, "%f", &s.v[0]) == 1) s.kind = T_SHADOW;
        else if (!strcmp(what, "gone")) s.kind = T_GONE;
        else continue;
        P.step[P.nsteps++] = s;
    }
    fclose(f);
    P.test = P.nsteps > 0, P.mode = T_GONE;
    hos_log("coop: players: HOS_COOP_PLAYERS_TEST: %d steps from %s; member %d is made up", P.nsteps, path, TEST_MEMBER);
}

/* HOS_COOP_POSE_TRACE, P.lock held: a pose that parses waits for Link's update to write it (the co-op thread never touches the file). */
static void rx_note(int from, int taken, const uint8_t *bytes, size_t n, uint64_t now) {
    if (P.rx_n >= RX_QUEUE) {
        P.rx_lost++;
        return;
    }
    RxNote *note = &P.rx[P.rx_n];
    if (!coop_pos_parse(bytes, n, &note->pose)) return;   /* (a message that does not parse is no pose) */
    note->ms = now, note->from = from, note->taken = taken != 0;
    P.rx_n++;
}

/* P.lock held. A fresh grant starts fresh interpolation, but never resets the session's replay floor. */
static int receive_pose(int from, const uint8_t *bytes, size_t n, uint64_t now, const CoopGameplayTicket *ticket) {
    if (from < 1 || from > COOP_MAX_MEMBERS) return 0;
    const CoopGameplayTicket *old = &P.ticket[from];
    if (old->owner != ticket->owner || old->generation != ticket->generation || old->member_generation != ticket->member_generation ||
        old->session != ticket->session)
        P.store.r[from].n = 0;
    const int taken = coop_players_receive(&P.store, from, bytes, n, now);
    if (__atomic_load_n(&P.pose.armed, __ATOMIC_RELAXED)) rx_note(from, taken, bytes, n, now);
    if (taken) P.ticket[from] = *ticket;
    return taken;
}

/* The made-up member's position now, sent through the message path (packed, parsed, checked, kept). me: Link's own. */
static void test_feed(const CoopPos *me, uint64_t now) {
    if (!P.began_ms) {
        P.began_ms = now, P.base_yaw = me->yaw;
        memcpy(P.base_pos, me->pos, sizeof P.base_pos);
    }
    const float t = (float)(now - P.began_ms) / 1000.0f;
    if (P.trace && now - P.own_said_ms >= 500) {
        P.own_said_ms = now;
        hos_log("coop: players: test: %.1f s: this game's Link at %.2f %.2f %.2f, facing %.0f degrees", t, me->pos[0], me->pos[1], me->pos[2],
                me->yaw * 57.29578f);
    }
    P.ring[P.ring_at % RING].ms = now, P.ring[P.ring_at % RING].yaw = me->yaw;
    memcpy(P.ring[P.ring_at++ % RING].pos, me->pos, sizeof me->pos);
    for (; P.at < P.nsteps && P.step[P.at].t <= t; P.at++) {
        const TestStep *s = &P.step[P.at];
        if (s->kind == T_ACTOR) {
            text_copy(P.actor_name[(me->flags & COOP_POS_ADULT) != 0], sizeof P.actor_name[0], s->text);
            hos_log("coop: players: test: the actor shown is %s from %.1f s", s->text, t);
        } else {
            P.mode = s->kind, P.seg = P.at, P.side = s->v[0];
        }
    }
    if (P.mode == T_GONE || now - P.fed_ms < COOP_PLAYERS_SEND_MS) return;
    P.fed_ms = now;
    CoopPos pos = *me;
    if (P.mode != T_SHADOW) pos.nslots = 0;   /* (the shadow plays what Link plays now, where he stood a second ago) */
    if (P.mode == T_SHADOW) {
        for (unsigned k = 1; k <= RING && k <= P.ring_at; k++) {
            const unsigned i = (P.ring_at - k) % RING;
            pos.yaw = P.ring[i].yaw, memcpy(pos.pos, P.ring[i].pos, sizeof pos.pos);
            if (now - P.ring[i].ms >= 1000) break;
        }
        pos.pos[0] += -cosf(pos.yaw) * P.side, pos.pos[2] += sinf(pos.yaw) * P.side;   /* his right: (-cos, 0, sin) */
    } else {
        const TestStep *a = &P.step[P.seg], *b = P.seg + 1 < P.nsteps ? a + 1 : NULL;
        float v[4];
        memcpy(v, a->v, sizeof v);
        if (b && b->kind == a->kind && !strcmp(a->text, b->text) && b->t > a->t) {
            const float f = fminf(1.0f, fmaxf(0.0f, (t - a->t) / (b->t - a->t)));
            for (int i = 0; i < 4; i++) v[i] += (b->v[i] - a->v[i]) * f;
        }
        if (a->kind == T_ABS) {
            memcpy(pos.pos, v, sizeof pos.pos);
            pos.yaw = v[3] / 57.29578f;
        } else {
            const float s = sinf(P.base_yaw), co = cosf(P.base_yaw);
            pos.pos[0] = P.base_pos[0] - co * v[0] + s * v[2];
            pos.pos[1] = P.base_pos[1] + v[1];
            pos.pos[2] = P.base_pos[2] + s * v[0] + co * v[2];
            pos.yaw = P.base_yaw + v[3] / 57.29578f;
        }
        if (strcmp(a->text, "=")) text_copy(pos.area, sizeof pos.area, a->text);
    }
    pos.pseq = ++P.test_pseq, pos.t_ms = (uint32_t)now;
    uint8_t buf[COOP_MAX_MESSAGE];
    const size_t n = coop_pos_pack(buf, sizeof buf, &pos);
    CoopGameplayTicket ticket;
    if (!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_BODIES, TEST_MEMBER, &ticket)) return;
    AcquireSRWLockExclusive(&P.lock);
    if (n) receive_pose(TEST_MEMBER, buf, n, now, &ticket);
    ReleaseSRWLockExclusive(&P.lock);
}

/* ---- the session's side (the co-op thread) */

/* With HOS_COOP_TRACE, a line at each change of what a member says of itself: its map and state, as the Co-op tab reads
   them (hos_oot_coop_players_last). */
static void say_heard(int from, const CoopPos *p) {
    const char *state = !(p->flags & COOP_POS_LOADED) ? "the title screen" : p->flags & COOP_POS_IN_WORLD ? "in the world" : "a save is played, not in the world";
    hos_log("coop: players: member %d says: %s, %s, %s Link%s%s", from, p->area[0] ? p->area : "no map", state, p->flags & COOP_POS_ADULT ? "adult" : "child",
            p->flags & COOP_POS_SLOW ? ", its game shows nobody" : "", p->flags & COOP_POS_EVENT ? ", its game plays an event" : "");
}

static void on_pos(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    CoopPos last;
    int say = 0;
    CoopGameplayTicket ticket;
    if (!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_BODIES, (unsigned)from, &ticket)) return;
    AcquireSRWLockExclusive(&P.lock);
    int mismatch_notice = 0;
    const int incompatible = n && bytes[0] != COOP_POS_VERSION;
    int taken = 0;
    if (incompatible) {
        P.store.r[from].n = 0;
        __atomic_store_n(&P.mismatch[from], ticket.session, __ATOMIC_RELEASE);
        mismatch_notice = P.mismatch_warned[from] != ticket.session;
        P.mismatch_warned[from] = ticket.session;
    } else {
        taken = receive_pose(from, bytes, n, coop_now_ms(), &ticket);
        if (taken) __atomic_store_n(&P.mismatch[from], 0, __ATOMIC_RELEASE);
    }
    if (taken && P.trace && coop_players_last(&P.store, from, 0, &last, NULL)) {
        say = !P.heard[from].any || last.flags != P.heard[from].flags || strcmp(last.area, P.heard[from].area);
        P.heard[from].any = 1, P.heard[from].flags = last.flags;
        memcpy(P.heard[from].area, last.area, sizeof last.area);
    }
    ReleaseSRWLockExclusive(&P.lock);
    if (mismatch_notice)
        hos_log("coop: players: member %d uses a different build; their body is not shown. Use the same build.", from);
    if (say) say_heard(from, &last);
}

int hos_oot_coop_players_mismatch(int member, uint64_t session) {
    return member >= 1 && member <= COOP_MAX_MEMBERS && session &&
           __atomic_load_n(&P.mismatch[member], __ATOMIC_ACQUIRE) == session;
}

static void on_view(const CoopView *v, void *user) {
    (void)user;
    int ids[COOP_MAX_MEMBERS], n = 0;
    uint64_t sessions[COOP_MAX_MEMBERS];
    const int in_room = v->state == COOP_JOINED || v->state == COOP_RECONNECTING;
    for (int i = 0; in_room && i < v->n && i < COOP_MAX_MEMBERS; i++) ids[n] = v->member[i].id, sessions[n++] = v->member[i].session;
    AcquireSRWLockExclusive(&P.lock);
    if (!P.view_any || (int)(v->version - P.view_version) >= 0) {   /* (not an older view than the last one taken) */
        P.view_any = 1, P.view_version = v->version;
        __atomic_store_n(&P.in_room, in_room, __ATOMIC_RELEASE);
        __atomic_store_n(&P.relay_lost, v->state == COOP_RECONNECTING, __ATOMIC_RELEASE);
        coop_players_roster(&P.store, v->self, ids, sessions, n);
    }
    ReleaseSRWLockExclusive(&P.lock);
}

/* ---- Link's update */

/* Strip fields whose purpose the accepted charter did not permit, before packing either send path. COOP_POS_EVENT goes with the place: it holds a
   place, so where none is disclosed (SLOW) it is no flag. */
static void place_hidden(CoopPos *me) {
    const int permissions = hos_oot_coop_presence();
    const int body = P.show && age_permitted(me->flags);
    if (!(permissions & COOP_PRESENCE_HEALTH)) me->health_q = me->max_health_q = 0;
    if (!(permissions & (COOP_PRESENCE_BODIES | COOP_PRESENCE_ARROWS | COOP_PRESENCE_PLACE))) me->area[0] = 0;
    if (!body || !(permissions & COOP_PRESENCE_EQUIPMENT)) me->sword = me->shield = me->hands = me->tunic = me->boots = me->mask = 0;
    if (!body) me->nslots = 0, memset(me->slot, 0, sizeof me->slot);
    if (!body && !(permissions & COOP_PRESENCE_ARROWS)) {
        me->flags |= COOP_POS_SLOW;
        memset(me->pos, 0, sizeof me->pos), me->yaw = 0;
    } else me->flags &= (uint8_t)~COOP_POS_SLOW;
    if (me->flags & COOP_POS_SLOW) me->flags &= (uint8_t)~COOP_POS_EVENT;
}

static int sample_pose(Ctx *c, uint64_t actor, uint64_t now, CoopPos *me) {
    if (!rd_ok(actor, A_SIZE)) return 0;
    *me = (CoopPos){.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED | (P.show ? 0 : COOP_POS_SLOW)};
    float rot[9];
    char file[NAME_MAX_LEN + 1];
    floats_at(actor + A_POS, me->pos, 3), floats_at(actor + A_ROT, rot, 9);
    me->yaw = atan2f(rot[2], rot[8]);
    if (!isfinite(me->pos[0]) || !isfinite(me->pos[1]) || !isfinite(me->pos[2]) || !isfinite(me->yaw)) return 0;
    text_at(recomp_load64(c, actor + A_FILE), file, sizeof file);
    if (!strcmp(file, "Player_Adult")) me->flags |= COOP_POS_ADULT;
    else if (strcmp(file, "Player_Child")) return 0;
    if (!map_now(c, me->area, sizeof me->area)[0]) return 0;
    if (strcmp(me->area, P.own_map)) {
        text_copy(P.own_map, sizeof P.own_map, me->area);
        if (P.trace) hos_log("coop: players: this game's Link (%s) is in %s at %.2f %.2f %.2f", file, me->area, me->pos[0], me->pos[1], me->pos[2]);
    }
    const int disclose = age_permitted(me->flags);
    if (P.show && disclose && P.anim) anim_read(c, actor, me);
    if (P.show && disclose && P.gear && (hos_oot_coop_presence() & COOP_PRESENCE_EQUIPMENT)) equipment_read(c, actor, me);
    if (P.show && disclose && (hos_oot_coop_presence() & COOP_PRESENCE_EQUIPMENT)) outfit_read(c, me);
    if (P.probe && P.show) {
        const uint64_t own_eu = equipment_user(c, actor);
        if (own_eu) equipment_probe(c, own_eu, "own");
    }
    health_read(c, me);
    if (P.pose.armed) coop_pose_trace_local(&P.pose, now, me);   /* (Link as the game has him, before anything is held back for privacy) */
    if (P.test) test_feed(me, now);
    place_hidden(me);
    return 1;
}

/* This game's event is playing (event_read says 1): whether the place sampled before it goes out, held. Decided at the event's first update and kept
   for the event: the update before it read Link's place (sample_live: no stop, load or failed read between), at most COOP_PLAYERS_EVENT_START_MS before
   (after a longer stall the place is not where the event began), in the map the game is in now (a load changes it). It ends when the game's map is
   no longer the one that place is in, and nothing more is sent for the rest of that event. */
static int event_place(Ctx *c, uint64_t now) {
    char map[COOP_POS_TEXT + 1];
    if (!P.event_hold) P.event_hold = P.sample_live && now - P.me_ms <= COOP_PLAYERS_EVENT_START_MS ? 1 : 2;
    if (P.event_hold == 1 && (!map_now(c, map, sizeof map)[0] || strcmp(map, P.last_me.area))) P.event_hold = 2;
    return P.event_hold == 1;
}

/* HOS_COOP_POSE_TRACE: the file is made at the first update in play and never before, so a game with co-op off, or at the title
   screen, makes none. */
static void pose_trace_begin(uint64_t now) {
    if (coop_pose_trace_begin(&P.pose, now)) {
        hos_log("coop: players: pose trace is writing %s (at most %u MiB)", P.pose.path, (unsigned)(P.pose.max_bytes >> 20));
        return;
    }
    hos_log("coop: players: pose trace could not be made at %s: the game goes on without it", P.pose.path);
    P.pose_said = 1;
    AcquireSRWLockExclusive(&P.lock);   /* (nothing is written any more: what the co-op thread queued is dropped) */
    P.rx_n = P.rx_lost = 0;
    ReleaseSRWLockExclusive(&P.lock);
}

/* What the co-op thread received since the last update, and who this player is in how large a room. */
static void pose_trace_inbox(uint64_t now, int self, int members, const RxNote *rx, unsigned n) {
    if (self && (self != P.pose_self || members != P.pose_members)) {
        coop_pose_trace_self(&P.pose, now, self, members);
        P.pose_self = self, P.pose_members = members;
    }
    for (unsigned i = 0; i < n; i++) coop_pose_trace_rx(&P.pose, rx[i].ms, rx[i].from, rx[i].taken, &rx[i].pose);
    if (P.pose.state == 2 && !P.pose_said)
        P.pose_said = 1, hos_log("coop: players: pose trace stopped: %s (%llu records written)",
                                 P.pose.stop == COOP_POSE_TRACE_FULL ? "it reached its size bound" : "its file could not be written", (unsigned long long)P.pose.records);
}

static void update(Ctx *c, uint64_t actor) {
    const uint64_t now = coop_now_ms();
    const int play = hos_oot_coop_presence_play(), permitted = hos_oot_coop_presence();
    if (play == COOP_PRESENCE_CLOSED || !permitted || play == COOP_PRESENCE_EXPIRED) {
        const int timeout = permitted && play == COOP_PRESENCE_EXPIRED;
        /* the real cause: this player is in no room (it left, or co-op is off), the game is not played (a map change, a load, the title
           screen), the relay was lost (the session asks for its room again, and the room's permission is not in force while it does: a restarted relay
           or 8 s of silence), the room's permission is not in force for another reason (the room is not accepted now: changed rules or permissions, another save,
           a withdrawn acceptance; a newcomer, a member not yet identified or one that left takes nobody else's), or the grace ran out. Leaving closes the game's presence too, which is not "a map change or a load" */
        const char *why = !__atomic_load_n(&P.in_room, __ATOMIC_ACQUIRE) ? "this game is not in a room (it left the room, or co-op is off)" :
                          play == COOP_PRESENCE_CLOSED ? "this game stopped being played: a map change or a load" :
                          !permitted && __atomic_load_n(&P.relay_lost, __ATOMIC_ACQUIRE) ? "the relay was lost (this game asks for the room again)" :
                          !permitted ? "the room is not accepted now (changed rules or permissions, another save, or a withdrawn acceptance)" :
                                       "this game's body liveness grace expired";
        if (P.was_playing) remove_all(c, why, now, timeout ? 0 : AGAIN_MS);
        __atomic_store_n(&P.was_playing, 0, __ATOMIC_RELAXED);
        P.sample_live = P.event_hold = 0;   /* (nothing is held across a stop: a load's arrival event begins somewhere else) */
        return;
    }
    __atomic_store_n(&P.was_playing, 1, __ATOMIC_RELAXED);
    if (P.pose.armed && !P.pose.state) pose_trace_begin(now);
    CoopPos me;
    const int event = play == COOP_PRESENCE_ACTIVE ? event_read(c) : 0;   /* (1 playing, -1 no event manager: nothing is sampled either way) */
    const int sampled = play == COOP_PRESENCE_ACTIVE && !event && sample_pose(c, actor, now, &me);
    const int hold = event == 1 && event_place(c, now);   /* this game's event: the place sampled before it, held */
    if (!event) P.sample_live = sampled, P.event_hold = 0;
    uint8_t buf[COOP_MAX_MESSAGE];
    int reason[COOP_MAX_MEMBERS + 1], in_room;
    static CoopPos at[COOP_MAX_MEMBERS + 1];   /* Link's update holds game_lock */
    CoopGameplayTicket tickets[COOP_MAX_MEMBERS + 1];
    static RxNote rx_out[RX_QUEUE];   /* (Link's update holds game_lock) */
    unsigned rx_got = 0;
    int self_id = 0, members = 0;
    const uint32_t accepted = P.show ? hos_oot_coop_shown() | P.forced : 0;
    if (!TryAcquireSRWLockExclusive(&P.lock)) return;
    if (sampled) P.last_me = me, P.me_ms = now;
    if (hold) me = P.last_me, me.flags |= COOP_POS_EVENT, place_hidden(&me);
    const size_t n = (sampled || hold) && age_permitted(me.flags) ? coop_players_send(&P.store, buf, sizeof buf, &me, now) : 0;
    for (int id = 1; P.show && id <= COOP_MAX_MEMBERS; id++)
        reason[id] = coop_players_show_info(&P.store, id, accepted, P.last_me.area, now, &at[id], &P.place[id]);   /* (the place's poses and speed: the trace's record, and what the follower is carried by) */
    in_room = P.store.others > 0;
    if (P.pose.armed) {   /* (the trace: what was received since the last update, and who this player is) */
        rx_got = P.rx_n, P.rx_n = 0;
        memcpy(rx_out, P.rx, rx_got * sizeof rx_out[0]);
        P.pose.dropped += P.rx_lost, P.rx_lost = 0;
        self_id = P.store.self, members = P.store.others + (P.store.self ? 1 : 0);
    }
    memcpy(tickets, P.ticket, sizeof tickets);
    ReleaseSRWLockExclusive(&P.lock);
    if (n) {
        coop_send(COOP_K_POS, buf, n);
        if (P.pose.armed) coop_pose_trace_sent(&P.pose, now, &me);
    }
    if (P.pose.armed || (P.pose.state == 2 && !P.pose_said)) pose_trace_inbox(now, self_id, members, rx_out, rx_got);
    if (!P.show) return;
    int shown = 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        const BodyWrite body = {id, now, &at[id], !sampled || reason[id] == COOP_PLAYER_HELD};
        if (reason[id] != COOP_PLAYER_SHOWN && reason[id] != COOP_PLAYER_HELD) {
            puppet_step(c, id, reason[id], &at[id], now);   /* retirement only; never a new grant */
        } else {
            const int result = hos_oot_coop_gameplay_dispatch(&tickets[id], &body, sizeof body, c);
            if (!result) puppet_remove(c, id, "presentation permission or pose expired", now, AGAIN_MS);
        }
        shown += P.puppet[id].state != PP_NONE;
    }
    if ((P.was_in_room && !in_room) || (P.shown_now && !shown)) say_counts(in_room ? "nobody is shown now" : "left the room");
    P.was_in_room = in_room, P.shown_now = shown;
}

/* HOS_COOP_TEST_DIE: Link's life is set to 0 as a lethal hit's own write does it (host/oot_coop_hits.c: the word at +8 of the value object at +7184 of the player object holds the quarter hearts). The player
   object is found as hos_oot_lift_player (host/hos_main.c) finds it: the actor's +624 components, their +800 movement (whose +24 is the actor), minus 0x1d50. (Not at the actor's own +7184: the first
   version read the life there and found 0x2f, hold fold68-final-a.) The Int PlayerStatus.Life in the game's data table is only a copy the game rewrites from that word within a frame, so setting that Int
   (HOS_COOP_TEST_SET) does not kill (hold fold68-reload). */
static void test_die(Ctx *c, uint64_t actor) {
    const uint64_t components = actor ? rd64(c, actor + 624) : 0, movement = components ? rd64(c, components + 800) : 0;
    const uint64_t player = movement >= 0x1d50 && rd64(c, movement + 24) == actor ? movement - 0x1d50 : 0;
    const uint64_t value = player ? rd64(c, player + 7184) : 0;
    if (!value || !rd_ok(value + 8, 4)) {
        hos_log("coop: test: HOS_COOP_TEST_DIE: Link's life could not be found (his actor %#llx, the player object %#llx, the value object %#llx)", (unsigned long long)actor,
                (unsigned long long)player, (unsigned long long)value);
        return;
    }
    const uint32_t before = (uint32_t)recomp_load32(c, value + 8);
    recomp_store32(c, value + 8, 0);
    hos_log("coop: test: Link's life set to 0 (was %u quarter hearts) at his update %u", before, P.die_updates);
}

void hos_oot_coop_players_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&P.on, __ATOMIC_ACQUIRE)) return;
    /* co-op off, the title screen, a load: nothing to send from here and nothing made to remove */
    if ((hos_oot_coop_presence_play() == COOP_PRESENCE_CLOSED || !hos_oot_coop_presence()) &&
        !__atomic_load_n(&P.was_playing, __ATOMIC_RELAXED)) return;
    if (!TryAcquireSRWLockExclusive(&P.game_lock)) return;
    if (P.die_at && ++P.die_updates >= P.die_at) P.die_at = 0, test_die(c, actor);
    update(c, actor);
    ReleaseSRWLockExclusive(&P.game_lock);
}

void hos_oot_coop_players_tick(int loaded, int open) {
    if (!__atomic_load_n(&P.on, __ATOMIC_ACQUIRE) || !hos_oot_coop_presence()) return;
    const uint64_t now = coop_now_ms();
    uint8_t buf[COOP_MAX_MESSAGE];
    size_t n = 0;
    if (!TryAcquireSRWLockExclusive(&P.lock)) return;   /* (the next present) */
    /* Missing updates are silence, not evidence of a map exit. Only a real native-context closure sends this status. */
    if (P.store.others && !open && hos_oot_coop_presence_play() == COOP_PRESENCE_CLOSED) {
        CoopPos me = {.flags = P.show ? 0 : COOP_POS_SLOW};   /* no place: Link stands in no map now */
        if (loaded) {   /* a save is played: the last map; else the title screen, no map */
            me.flags |= COOP_POS_LOADED | (P.last_me.flags & COOP_POS_ADULT);
            memcpy(me.area, P.last_me.area, sizeof me.area);
        }
        place_hidden(&me);
        n = coop_players_send(&P.store, buf, sizeof buf, &me, now);
    }
    ReleaseSRWLockExclusive(&P.lock);
    if (n) coop_send(COOP_K_POS, buf, n);
}

int hos_oot_coop_players_last(int id, char area[COOP_POS_TEXT + 1], uint8_t *flags, uint64_t *age_ms) {
    if (!__atomic_load_n(&P.on, __ATOMIC_ACQUIRE)) return 0;
    CoopPos at;
    AcquireSRWLockExclusive(&P.lock);
    const int has = coop_players_last(&P.store, id, coop_now_ms(), &at, age_ms);
    ReleaseSRWLockExclusive(&P.lock);
    if (has && area) memcpy(area, at.area, COOP_POS_TEXT + 1);
    if (has && flags) *flags = at.flags;
    return has;
}

static int same_ticket(const CoopGameplayTicket *a, const CoopGameplayTicket *b) {
    return a->owner == b->owner && a->generation == b->generation && a->member_generation == b->member_generation && a->session == b->session;
}

/* Why the snapshot could not be read, as text (NULL why: not wanted). Every refusal path is one of these. */
static int snapshot_read(int id, CoopPos *out, uint64_t *age_ms, const char **why) {
    const char *none;
    if (!why) why = &none;
    if (!out || id < 1 || id > COOP_MAX_MEMBERS || !__atomic_load_n(&P.on, __ATOMIC_ACQUIRE)) return *why = "no such member, or body presentation is off", 0;
    if (!(hos_oot_coop_shown() & (1u << id))) return *why = "the member is not accepted for bodies", 0;
    CoopGameplayTicket ticket, after;
    if (!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_BODIES, (unsigned)id, &ticket)) return *why = "no gameplay ticket (the gameplay lock was busy, or no grant)", 0;
    if (!TryAcquireSRWLockExclusive(&P.lock)) return *why = "the players lock was busy", 0;
    const int same = same_ticket(&P.ticket[id], &ticket);
    const int has = same && coop_players_last(&P.store, id, coop_now_ms(), out, age_ms);
    ReleaseSRWLockExclusive(&P.lock);
    if (!same) return *why = "the body writer holds an older grant than the current one", 0;
    if (!has) return *why = "no pose heard from the member", 0;
    if (!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_BODIES, (unsigned)id, &after)) return *why = "no gameplay ticket on the second read (the gameplay lock was busy)", 0;
    if (!same_ticket(&ticket, &after)) return *why = "the grant changed while the pose was read", 0;
    return 1;
}

int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms) {
    return snapshot_read(id, out, age_ms, NULL);
}

/* The remote body as this game shows it (100 ms behind the newest pose, interpolated), for the PvP receiver: only while the player
   accepted the member, the member's pose is current and in this game's map. age_ms: how old its newest pose is. why (when not NULL):
   0 returned means the text of the condition that failed. */
int hos_oot_coop_players_shown(int id, CoopPos *out, uint64_t *age_ms, const char **why) {
    CoopPos newest;
    uint64_t age = 0;
    if (!snapshot_read(id, &newest, &age, why)) return 0;
    const uint64_t now = coop_now_ms();
    if (!TryAcquireSRWLockExclusive(&P.lock)) {
        if (why) *why = "the players lock was busy";
        return 0;
    }
    const int shown = coop_players_show(&P.store, id, 1u << id, P.last_me.area, now, out);
    ReleaseSRWLockExclusive(&P.lock);
    if (shown != COOP_PLAYER_SHOWN) {
        if (why) *why = coop_players_why(shown);
        return 0;
    }
    if (age_ms) *age_ms = age;
    return 1;
}

int hos_coop_overlay_snapshot(MkwVkCoopOverlay *out, int labels) {
    out->nmarks = 0;
    if (labels < 1 || labels > 2 || !hos_oot_coop_playing() || !hos_oot_coop_presence()) return 0;
    CoopOffer offer;
    CoopRules rules;
    uint32_t members = 0;
    if (!hos_oot_coop_presentation(&rules, &members) || !hos_oot_coop_offer(&offer)) return 0;
    int names = 0, permissions = 0;
    coop_feature_present(&rules, COOP_RULE_NAMES, &names);
    coop_feature_present(&rules, COOP_RULE_PRESENCE, &permissions);
    const int arrows = labels == 2 && (permissions & COOP_PRESENCE_ARROWS);
    /* (a mark exists when it has a name, an arrow or the cutscene label to show; with the maker's names off and no arrows the label is the whole mark) */
    if (!TryAcquireSRWLockExclusive(&P.game_lock)) return 0;
    const uint64_t now = coop_now_ms();
    for (int i = 0; i < offer.n && out->nmarks < HOS_COOP_MEMBERS; i++) {
        const int id = offer.member[i].id;
        if (id < 1 || id > COOP_MAX_MEMBERS || !(members & (1u << id))) continue;
        CoopPos pose;
        uint64_t age = 0;
        if (!hos_oot_coop_players_snapshot(id, &pose, &age) || age >= COOP_PLAYERS_FRESH_MS ||
            now < P.me_ms || now - P.me_ms >= 500 || !(pose.flags & COOP_POS_IN_WORLD) ||
            (pose.flags & COOP_POS_SLOW) || !pose.area[0] || strcmp(pose.area, P.last_me.area)) continue;
        const int body = age_permitted(pose.flags) && P.puppet[id].state == PP_SHOWN;   /* a body of this game's to put the name or the label over */
        const int name = names && body;
        if (!name && !arrows && !(body && (pose.flags & COOP_POS_EVENT))) continue;
        if (!TryAcquireSRWLockExclusive(&P.lock)) continue;
        const int shown = coop_players_show(&P.store, id, 1u << id, P.last_me.area, now, &pose);
        uint64_t held = 0;   /* the label: its newest pose holds, and has for COOP_PLAYERS_EVENT_LABEL_MS on this clock (a map change plays an event for a moment too) */
        const int event = body && coop_players_event(&P.store, id, now, &held) && held >= COOP_PLAYERS_EVENT_LABEL_MS;
        ReleaseSRWLockExclusive(&P.lock);
        if (shown != COOP_PLAYER_SHOWN || (!name && !arrows && !event)) continue;
        MkwVkCoopMark *m = &out->mark[out->nmarks++];
        memset(m, 0, sizeof *m);
        memcpy(m->position, pose.pos, sizeof m->position);
        m->position[1] += pose.flags & COOP_POS_ADULT ? 1.9f : 1.3f;
        m->flags = (uint8_t)((name ? HOS_COOP_MARK_NAME : 0) | (arrows ? HOS_COOP_MARK_ARROW : 0) | (event ? HOS_COOP_MARK_EVENT : 0));
        if (names) coop_name_clean(m->name, sizeof m->name, (const uint8_t *)offer.member[i].name,
                                   strnlen(offer.member[i].name, sizeof offer.member[i].name));
    }
    ReleaseSRWLockExclusive(&P.game_lock);
    if (!hos_oot_coop_presence() || !hos_oot_coop_playing()) out->nmarks = 0;
    return out->nmarks != 0;
}
void hos_oot_coop_players_start(void) {
    if (__atomic_load_n(&P.on, __ATOMIC_ACQUIRE)) return;
    const char *e = getenv("HOS_COOP_PLAYERS"), *names = getenv("HOS_COOP_PLAYERS_ACTOR"), *test = getenv("HOS_COOP_PLAYERS_TEST");
    const int show = e ? !env_value_off(e) : hos_ini_option("coop_players", 1) != 0;   /* (on unless one says no; as host/oot_coop.c reads HOS_COOP) */
    int known = !strcmp(hos_main_build_id, PLAYERS_BUILD);
    for (size_t i = 0; known && i < sizeof game_fns / sizeof game_fns[0]; i++) known = a64_lookup(game_fns[i]) != NULL;
    if (!known) {
        if (show) hos_log("coop: players: the other players are not shown: this is not the build of the game (%.8s) their actors are known for", PLAYERS_BUILD);
        return;
    }
    P.trace = env_on("HOS_COOP_TRACE");
    P.probe = P.trace && env_on("HOS_COOP_EQUIP_PROBE");
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_BODIES,
                                      COOP_GAMEPLAY_PRESENTATION, sizeof(BodyWrite), body_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: players: another body writer already owns presentation; this adapter stays off");
        return;
    }
    coop_pose_trace_arm(&P.pose, getenv("HOS_COOP_POSE_TRACE"), 0);   /* (a test switch: off, nothing below runs; see coop_pose_trace.h) */
    if (P.pose.armed)
        hos_log("coop: players: pose trace is on (HOS_COOP_POSE_TRACE): %s is written once co-op is in play, at most %u MiB", P.pose.path,
                (unsigned)(P.pose.max_bytes >> 20));
    const char *die = getenv("HOS_COOP_TEST_DIE");   /* (a test switch: Link's life is set to 0 at his Nth update, once; see test_die) */
    if (die && *die && (P.die_at = (unsigned)strtoul(die, NULL, 0)))
        hos_log("coop: test: HOS_COOP_TEST_DIE is on: Link's life is set to 0 at his update %u", P.die_at);
    if (show) {
        P.show = 1;
        const char *animation = getenv("HOS_COOP_PLAYERS_ANIM");
        const int animate = !animation || !env_value_off(animation);
        P.anim = animate && hos_coop_players_assets();
        P.gear = a64_lookup(EQUIP_FN) && a64_lookup(EQUIP_STATE_FN) && a64_lookup(EQUIP_HAND_FN) && a64_lookup(EQUIP_REMOVE_FN);
        if (!P.gear) hos_log("coop: players: sword/shield display unavailable: native equipment routines are missing");
        const char *outfit = getenv("HOS_COOP_PLAYERS_OUTFIT");
        P.outfit = P.gear && a64_lookup(OUTFIT_REMOVE_FN) && (!outfit || !env_value_off(outfit));
        if (P.gear && !P.outfit && !outfit) hos_log("coop: players: tunic, boots and mask display unavailable: the native routine that removes a piece is missing");
        const char *follow = getenv("HOS_COOP_FOLLOW");
        P.follow = !follow || !env_value_off(follow);   /* a diagnostic for before/after traces: 0 draws a body at the place as it is worked out, as before coop_follow.h */
        if (!P.follow) hos_log("coop: players: HOS_COOP_FOLLOW is off: bodies are drawn at the place as it is worked out each frame (no even frame time, no feed-forward, no easing of jumps)");
        if (animate && !P.anim)
            hos_log("coop: players: animation unavailable: using standing child/adult models of the correct age; the body assets "
                    "are loaded at start, when co-op is on then or coop_players is set (restart with co-op on), and rebuild local "
                    "assets or remove the conflicting mod if that is not the cause");
        text_copy(P.actor_name[0], sizeof P.actor_name[0], P.anim ? "CoopPuppet_Child" : "PouchPlayer_Child");
        text_copy(P.actor_name[1], sizeof P.actor_name[1], P.anim ? "CoopPuppet_Adult" : "PouchPlayer_Adult");
        if (names && *names) {
            const char *comma = strchr(names, ',');
            size_t n = comma ? (size_t)(comma - names) : strlen(names);
            if (n && n <= NAME_MAX_LEN) memcpy(P.actor_name[0], names, n), P.actor_name[0][n] = 0;
            if (comma && comma[1]) text_copy(P.actor_name[1], sizeof P.actor_name[1], comma + 1);
            P.anim = animation && !env_value_off(animation);   /* explicit test actors opt into animation */
        }
        if (test && *test) test_read(test);
    }
    if (P.test) {   /* a room of this player (1) and the made-up member, whatever the session says */
        const int ids[2] = {1, TEST_MEMBER};
        const uint64_t sessions[2] = {1, 2};
        coop_players_roster(&P.store, 1, ids, sessions, 2);
        P.forced = 1u << TEST_MEMBER;
        P.in_room = 1;
    } else {
        coop_on_message(COOP_K_POS, on_pos, NULL);
        coop_on_view(on_view, NULL);
        CoopView v;   /* a room joined before the hooks were there */
        coop_view_get(&v);
        on_view(&v, NULL);
    }
    if (show)
        hos_log("coop: players: child/adult bodies configured as %s / %s; waiting for signed presence permission", P.actor_name[0], P.actor_name[1]);
    else
        hos_log("coop: players: the other players are not shown (coop_players is off): a room hears only this game's map and whether a save "
                "is played, every 2 s and at each change");
    __atomic_store_n(&P.on, 1, __ATOMIC_RELEASE);
}
