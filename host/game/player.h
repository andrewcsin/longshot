/* Link (host/game/player.c), read-only: whether he is in play, where he stands, which way he faces, his life and rupees.
   The control bridge's samples (host/oot_state_tap.c) and the script runtime's player.state() read here. (hos_main.c's
   Discord status and performance pose still read the same flags and offset on Link's update.)

   Made for the acquire phase (host/game/phases.h GAME_PHASE_ACQUIRE) as host/game/state.h is: bounded guest reads, no
   lock, no allocation, no call into the game, any thread. Link's actor is the one his last update handed the host
   (game_player_seen, from host/hos_main.c hos_oot_lift_player, on whichever job worker updates him); at the phase it is
   used only when that update was within GAME_PLAYER_PRESENT_NS and the actor still is Link (his vtable, and his
   components' movement pointing back at him, as hos_oot_lift_player checks), so an actor deleted by a background
   thread since reads as Link absent, not as another object's floats.

   What may be mid-update (spike S1): the job worker that updates Link is not proven joined at the phase, and the
   background threads run through it. Each field is read whole and checked: the position's three floats are copied at
   once and must be finite and within 1e6 m (a torn or freed actor's floats are not), the flags are read as
   host/game/flags.h reads them. A position can still be one frame's x with the next frame's z if Link's update overlaps
   the read; nothing here tells that apart. A field that cannot be read is absent from `have`, never a guess. */
#ifndef LONGSHOT_GAME_PLAYER_H
#define LONGSHOT_GAME_PLAYER_H
#include <stdint.h>

/* the flags and the offsets read (all known to the host before this service: hos_main.c, oot_state_tap.c) */
#define GAME_FLAG_PLAYER_ROT 0xa4aee8cdu   /* Player_Rot_For_Map (Float): Link's facing on the map, degrees */
#define GAME_FLAG_LIFE 0x31ab5580u         /* PlayerStatus.Life (Int), quarter hearts */
#define GAME_FLAG_MAX_LIFE 0xfbe01da1u     /* PlayerStatus.MaxLife (Int), quarter hearts */
#define GAME_FLAG_RUPEES 0xa77921d7u       /* PlayerStatus.CurrentRupee (Int) */
#define GAME_FLAG_MAX_RUPEES 0xe0010a50u   /* the Int flag the pouch's caps' struct names for its member Rupee: the wallet's
                                              size, what QueryIsRupeeMax (f_80a876a0) compares the rupees with */
/* Link's velocity: his character controller (his components +0x50 -> +0x20 -> +0x10 -> +0x08, its class's +0xe8 the
   game's ChangePosition, as host/game/actors.h game_actor_controller finds it), its body at +0x20, the linear velocity
   at +0xe0 (what the controller's +0x120, QueryPhysicsCctGetLinearVelocity's getter f_838b3f40, reads) */
#define GAME_PLAYER_CCT_METHOD 0x806d2530ULL
#define GAME_PLAYER_CCT_SLOT 0xe8
#define GAME_PLAYER_CCT_BODY_AT 0x20
#define GAME_PLAYER_CCT_VELOCITY_AT 0xe0
#define GAME_PLAYER_VTABLE 0x84b45e18ULL   /* Link's actor's (hos_oot_lift_player) */
#define GAME_PLAYER_COMPONENTS_AT 624         /* his components; their +800 his movement, whose +24 is him again */
#define GAME_PLAYER_POS_AT 0x31c              /* his position, three floats in metres (hos_main.c's actor + 796) */

/* the fields, as bits of GamePlayer.have and of game_player_features() */
enum {
    GAME_PLAYER_PRESENT = 1u << 0,
    GAME_PLAYER_POS = 1u << 1,
    GAME_PLAYER_VEL = 1u << 2,      /* his controller's body's linear velocity (GAME_PLAYER_CCT_*) */
    GAME_PLAYER_LIFE = 1u << 3,
    GAME_PLAYER_MAX_LIFE = 1u << 4,
    GAME_PLAYER_RUPEES = 1u << 5,
    GAME_PLAYER_WALLET = 1u << 6,   /* the wallet's size: the Int flag GAME_FLAG_MAX_RUPEES, when above 0 */
    GAME_PLAYER_FACING = 1u << 7,
    GAME_PLAYER_TOKENS = 1u << 8,   /* his Gold Skulltula tokens: the pouch's count, game_player_progress's (every 2 s) */
    GAME_PLAYER_PIECES = 1u << 9,   /* the pieces of heart he found in all (host/oot_heart_containers.c), the same */
};

typedef struct {
    unsigned have;      /* GAME_PLAYER_* read this time; a field not in it is 0 */
    int present;        /* Link is in play: updated within GAME_PLAYER_PRESENT_NS, and his actor still his */
    float pos[3];       /* metres, the game's axes */
    float vel[3];       /* metres a second (GAME_PLAYER_VEL) */
    int64_t life, max_life;   /* quarter hearts */
    int64_t rupees, wallet;   /* (wallet: how many rupees it holds) */
    double facing;      /* degrees in [-180, 180): 0 toward +z, 90 toward +x */
    int64_t tokens, pieces;   /* (GAME_PLAYER_TOKENS, _PIECES) */
} GamePlayer;

/* The fields this build can provide (GAME_PLAYER_*): 0 on a game that is not OoT. */
unsigned game_player_features(void);

/* Link now into *p: 1 when he is present. When he is not, the position is not read; life, rupees and facing are read from
   the game's flags whenever they exist (they hold the save's values in menus and loads too). */
int game_player_read(GamePlayer *p);

/* Link's actor while he is present (as game_player_read tells it: updated within GAME_PLAYER_PRESENT_NS, his vtable,
   his movement pointing back at him), else 0. For host code that queues a write to him (host/game/actors.h
   GameActorWrite.address: player.setPosition); bounded reads, any thread */
uint64_t game_player_actor(void);

/* His Gold Skulltula tokens and the pieces of heart he found, -1 each not known: counted on the game's thread every 2 s
   (host/hos_main.c oot_map_refresh: a call into the game, the pouch's count, which no acquire-phase read may make), kept
   here for game_player_read (any thread) */
void game_player_progress(int tokens, int pieces);

/* Link's update (host/hos_main.c hos_oot_lift_player, after its checks): his actor, and when (hos_now_ns). */
void game_player_seen(uint64_t actor);
int64_t game_player_seen_ns(void);   /* 0 never */

/* One field each, for host code that has Link's actor in hand (the bridge's samples, in his update). 0 when not read. */
int game_player_pos(uint64_t actor, float pos[3]);
int game_player_vel(uint64_t actor, float vel[3]);   /* his controller's body's: finite, within 1e4 m/s */
int game_player_facing(uint64_t mgr, double *degrees);
int game_player_number(uint64_t mgr, uint32_t flag, int64_t *v);   /* an Int flag: GAME_FLAG_LIFE, _MAX_LIFE, _RUPEES */

#endif
