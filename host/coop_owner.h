/* (longshot) Game-free peer owner election for the shared world: who runs an enemy, an animal or a made object while the other
   games show a copy. No socket, no thread, no clock of its own, no guest memory: a game layer feeds it what its actor walk lists and
   what the session delivers, and it answers with sends and events (docs/coop.md, "The shared world: owners and ledgers").

   There is no host and no server. The owner of an object is a deterministic function of what every peer already has, kept by a
   few rules that each peer applies alone:
     - A claim is (epoch, member). The higher epoch wins; at the same epoch the lower member wins. Every peer keeps the highest
       claim it has seen, so two peers that claimed at once settle on the same owner without anyone deciding.
     - An object nobody owns goes to the lowest accepted session (then the lowest member) among the members in the same area
       that list it and are fit to run it, one epoch above the last. The next in that order waits COOP_OWNER_STAGGER_MS longer, so
       a peer that fails to claim is replaced without a collision.
     - Ownership is sticky. It ends when the owner leaves, changes area, is no longer accepted, says it is loading, paused, dead or
       downed, stops listing the object, says so (RELEASE), or stays silent for COOP_OWNER_SILENT_MS (5 s: a game that freezes, holds or waits for a few seconds is not gone);
       the next lister claims epoch+1.
       A game without an owner keeps the epoch of the last as a floor (a late message of an owner that is gone cannot bring it back) and
       tells a fit claimer at or below it (COOP_CLAIM_FLOOR); an owner that gets that claims one above, so that a game that cannot take
       the object itself (its copy is not ready) is not left without an owner when a game dropped the owner on its own judgment, or a
       member that forgot the object claims epoch 1 again.
     - A move to a nearer player is asked for (ASK), answered with the state (STATE) and acknowledged (ACK) as reliable events; an
       owner that does not answer within COOP_OWNER_ASK_MS is replaced from the last sample the asker has. The state is opaque
       bytes: a hand-over does not heal because the ledger's totals (coop_ledger.h) travel in it and cap the new owner's life.
   Times are the receiver's own monotonic milliseconds (never a remote clock). Every message is bounded, versioned and refused
   unless exact; sequence numbers and epochs make a replayed, repeated or reordered message harmless. The room key is shared, so
   this engine is not protection against a trusted member lying: it makes a lie cheap to survive (one epoch, one object) and a
   stale or forged message unable to move an object backwards or to another area.

   Caller serializes every call. Callbacks run inside the call that caused them and must not call the engine again. */
#ifndef COOP_OWNER_H
#define COOP_OWNER_H
#include <stddef.h>
#include <stdint.h>

enum {
    COOP_OWNER_VERSION = 1,
    COOP_OWNER_MEMBERS = 8,        /* member ids 1..8, as COOP_MAX_MEMBERS */
    COOP_OWNER_OBJECTS = 256,      /* objects tracked in the player's own area */
    COOP_OWNER_PRESENT_MAX = 48,   /* objects one PRESENT lists */
    COOP_OWNER_OWNERS_MAX = 48,
    COOP_OWNER_STATE_MAX = 192,    /* opaque hand-over bytes */
    COOP_OWNER_LIST_CAP = 96       /* objects one member may have listed at once: a forger cannot fill the table */
};
/* milliseconds */
enum {
    COOP_OWNER_PRESENT_MS = 2000,      /* a member repeats its list */
    COOP_OWNER_PRESENT_MIN_MS = 250,   /* but not faster when it changes */
    COOP_OWNER_LIST_TTL_MS = 6000,     /* another member's listing not repeated this long is gone (three repeats) */
    COOP_OWNER_SELF_TTL_MS = 6000,     /* this game's own listing, refreshed by its actor walk: it outlasts COOP_OWNER_SILENT_MS, so a game that stopped for the grace does not drop what it owns at its first frame */
    COOP_OWNER_SILENT_MS = 5000,       /* an owner not heard this long loses the object (less than COOP_OWNER_LIST_TTL_MS): a game that freezes, holds or waits for 3 s is not gone */
    COOP_OWNER_SETTLE_MS = 600,        /* a first listing waits this long for the others' lists and OWNERS before it claims */
    COOP_OWNER_STAGGER_MS = 400,       /* each place down the order waits this much longer */
    COOP_OWNER_ASK_MS = 500,           /* an owner has this long to answer a hand-over ask */
    COOP_OWNER_GIVE_MS = 2000,         /* an owner that promised a hand-over forgets it after this */
    COOP_OWNER_REASSERT_MS = 500,      /* a stale claimer is told the winning claim at most this often per object */
    COOP_OWNER_OWNERS_MS = 1000,       /* a member is told the owners it listed at most this often */
    COOP_OWNER_QUIET_MS = 6000,        /* after this long with no list taken from a member, its next list is taken whatever its counter */
    COOP_OWNER_HOLD_MS = 3000,         /* a nearer player must stay nearer this long */
    COOP_OWNER_COOLDOWN_MS = 5000,     /* and not within this long of the last change or refusal */
    COOP_OWNER_CHASE_MS = 500,         /* a copy that chases its own Link this long asks at once */
    COOP_OWNER_FIGHT_MS = 12000,       /* an object in a fight keeps its owner this long */
    COOP_OWNER_BOSS_FIGHT_MS = 60000
};
/* metres: the distance rule of a hand-over out of a fight */
#define COOP_OWNER_NEAR_M 30.0f        /* the asker must be within this of the object */
#define COOP_OWNER_MARGIN_M 10.0f      /* and at least this much nearer than the owner */
#define COOP_OWNER_OWNER_FAR_M 40.0f   /* when the owner is farther than this, or */
#define COOP_OWNER_CHASE_NEAR_M 20.0f  /* the asker is within this of it */

/* An object's name: a placed one by the game layer's placement hash (session 0, key not 0), a made one by the member's session
   that made it and its counter (coop_ledger.h). The same name in another area is another object. */
typedef struct { uint64_t session, key; } CoopObjectId;

/* What a member says about an object it lists. */
enum { COOP_OBJ_FIGHTING = 1, COOP_OBJ_TARGETING = 2, COOP_OBJ_UNREADY = 4, COOP_OBJ_BOSS = 8, COOP_OBJ_FLAGS = 15 };
/* What a member says about itself. Any bit set makes it unfit to own: the sender's own game counts the paused 6 s and the dead 10 s. */
enum { COOP_OWNER_ST_LOADING = 1, COOP_OWNER_ST_PAUSED = 2, COOP_OWNER_ST_DEAD = 4, COOP_OWNER_ST_DOWNED = 8, COOP_OWNER_ST_ALL = 15 };

/* ---- the six messages. PRESENT and OWNERS are replaceable datagrams (the world kind), the others reliable events (the world event
   kind): the engine says which in its send. Little endian; version first, then the type; every parser takes exactly its length. */
enum { COOP_OWNER_PRESENT = 1, COOP_OWNER_CLAIM = 2, COOP_OWNER_RELEASE = 3, COOP_OWNER_ASK = 4, COOP_OWNER_STATE = 5,
       COOP_OWNER_ACK = 6, COOP_OWNER_OWNERS = 7 };
/* why a claim was made (COOP_CLAIM_FLOOR is the one that is no claim) */
enum { COOP_CLAIM_ELECTED = 0, COOP_CLAIM_SILENT = 1, COOP_CLAIM_HANDOVER = 2, COOP_CLAIM_ASK_TIMEOUT = 3, COOP_CLAIM_MADE = 4,
       COOP_CLAIM_REASSERT = 5,
       COOP_CLAIM_FLOOR = 6 };   /* not a claim: the sender has no owner for the object and `epoch` is the floor it keeps (see coop_owner.c) */
enum { COOP_OWNER_PRESENT_HEAD = 16, COOP_OWNER_CTL_BYTES = 31, COOP_OWNER_STATE_HEAD = 32, COOP_OWNER_OWNERS_HEAD = 11 };

/* u8 version, u8 type, u32 seq (one more for each PRESENT the sender makes, never 0), u64 area, u8 status, u8 n, n x (id, u8 flags). */
typedef struct {
    uint32_t seq;
    uint64_t area;
    uint8_t status, n;
    struct { CoopObjectId id; uint8_t flags; } e[COOP_OWNER_PRESENT_MAX];
} CoopOwnerPresent;
size_t coop_owner_present_pack(uint8_t *out, size_t cap, const CoopOwnerPresent *p);   /* 0 when it does not fit or is not valid */
int coop_owner_present_parse(const uint8_t *bytes, size_t n, CoopOwnerPresent *out);

/* u8 version, u8 type (CLAIM, RELEASE, ASK or ACK), u64 area, id, u32 epoch (not 0), u8 arg. arg: a CLAIM's COOP_CLAIM_*; an ACK's 1 (took
   it) or 0 (could not); 0 otherwise. The claimer, releaser, asker or acknowledger is the sealed message's sender, never a field. */
typedef struct { uint8_t type; uint64_t area; CoopObjectId id; uint32_t epoch; uint8_t arg; } CoopOwnerCtl;
size_t coop_owner_ctl_pack(uint8_t *out, size_t cap, const CoopOwnerCtl *c);
int coop_owner_ctl_parse(const uint8_t *bytes, size_t n, CoopOwnerCtl *out);

/* u8 version, u8 type, u64 area, id, u32 epoch (the owner's, before the move), u8 refused, u8 n, n bytes of the game layer's state.
   A refused answer carries no state. */
typedef struct { uint64_t area; CoopObjectId id; uint32_t epoch; uint8_t refused, n; uint8_t state[COOP_OWNER_STATE_MAX]; } CoopOwnerState;
size_t coop_owner_state_pack(uint8_t *out, size_t cap, const CoopOwnerState *s);
int coop_owner_state_parse(const uint8_t *bytes, size_t n, CoopOwnerState *out);

/* u8 version, u8 type, u64 area, u8 n (1..48), n x (id, u32 epoch): the sender owns these. */
typedef struct { uint64_t area; uint8_t n; struct { CoopObjectId id; uint32_t epoch; } e[COOP_OWNER_OWNERS_MAX]; } CoopOwnerOwners;
size_t coop_owner_owners_pack(uint8_t *out, size_t cap, const CoopOwnerOwners *o);
int coop_owner_owners_parse(const uint8_t *bytes, size_t n, CoopOwnerOwners *out);

int coop_owner_type(const uint8_t *bytes, size_t n);   /* the type of a message with this version, else 0 */
uint64_t coop_owner_area_token(const char *name);      /* FNV-1a of the area's name, never 0: the same on every peer */

/* ---- the engine */
enum { COOP_OWNER_EV_GAINED = 1, COOP_OWNER_EV_LOST, COOP_OWNER_EV_CHANGED, COOP_OWNER_EV_ASKED };
typedef struct {
    int type;
    CoopObjectId id;
    uint64_t area;
    int member;                    /* GAINED: this game. LOST: the new owner, 0 when none. CHANGED: the owner now, 0 when none. ASKED: the asker */
    uint32_t epoch;
    const uint8_t *state;          /* GAINED by a hand-over: the old owner's bytes, valid only inside the callback; else NULL */
    size_t state_n;
} CoopOwnerEvent;
typedef struct {
    /* member 0: every accepted member (a PRESENT). reliable: an event the session must deliver, else a datagram. */
    void (*send)(void *user, int member, int reliable, const uint8_t *bytes, size_t n);
    void (*event)(void *user, const CoopOwnerEvent *e);
    void *user;
} CoopOwnerSink;

typedef struct {
    uint32_t claims[6];            /* this game's claims by COOP_CLAIM_* */
    uint32_t taken;                /* claims of others that changed an owner */
    uint32_t stale;                /* claims, samples and lists that lost to a higher claim or counter */
    uint32_t refused;              /* malformed, from a member not accepted, naming another area, or made up in a member's name */
    uint32_t replays;              /* lists with a counter that did not rise */
    uint32_t reasserts, asks, answers, declines, timeouts, full;
} CoopOwnerStats;

typedef struct {
    CoopObjectId id;
    uint64_t area, first_ms, heard_ms, vacant_ms, changed_ms, fight_until_ms, reassert_ms, floor_ms, ask_ms, give_ms, block_ms,
             better_since_ms, chase_since_ms;
    uint64_t listed_ms[COOP_OWNER_MEMBERS + 1];
    uint32_t epoch, ask_epoch, give_epoch;
    uint8_t used, owner, excluded, ask_to, give_to;
    uint8_t flags[COOP_OWNER_MEMBERS + 1];
} CoopOwnerObject;
typedef struct {
    uint64_t session, area, seq_at, owners_ms;
    uint32_t seq;
    uint8_t accepted, status;
} CoopOwnerMember;
typedef struct {
    int self;
    CoopOwnerSink sink;
    CoopOwnerMember m[COOP_OWNER_MEMBERS + 1];
    CoopOwnerObject o[COOP_OWNER_OBJECTS];
    uint64_t now, present_ms;
    uint32_t seq;
    int dirty;
    CoopOwnerStats stats;
} CoopOwner;

/* A zeroed engine for member self (1..8). sink may be NULL (nothing is sent). */
void coop_owner_init(CoopOwner *o, int self, const CoopOwnerSink *sink);
/* The PRESENT counter goes on above `seq`: the last list an engine of this member sent in this same session before it was dropped (the layer's wait or stop) and
   made again. A peer takes a list only above the last one it took from the session (or after COOP_OWNER_QUIET_MS with none taken), so an engine that starts at 1 again
   is a game whose lists the peer ignores as replays for that long, keeping its last area, status and listings. Call it right after coop_owner_init, for the same member
   id and session only (a peer starts the counter of another session again: coop_owner_roster); a `seq` that is not above the counter changes nothing (it never goes back). */
void coop_owner_resume(CoopOwner *o, uint32_t seq);
/* What this game knew of a member before its engine was dropped (the layer's wait) and made again: the area the member was in and when this game last took a list of it. Given back for a member
   that is accepted, in the same session as then, and not heard from since (call after coop_owner_roster); a record older than COOP_OWNER_LIST_TTL_MS is not. Without it a game that runs again
   knows no member's area until that member's next list (up to COOP_OWNER_PRESENT_MS): its claims and its owner's batches go to nobody, so an owner that waited a few seconds would be silent to
   its peers for that long on top of the wait. The member's status and listings are not given back (what was said before the wait is not true after it): its next list says them. */
void coop_owner_recall(CoopOwner *o, int member, uint64_t session, uint64_t area, uint64_t seq_at, uint64_t now);
/* The room as consent and the roster say it: sessions[m] (0 for no member) and the bit of each accepted member. Call whenever either
   changes; a member whose session changed or who is no longer accepted loses its listings and its objects at once. */
void coop_owner_roster(CoopOwner *o, const uint64_t sessions[COOP_OWNER_MEMBERS + 1], uint32_t accepted_mask, uint64_t now);
/* This game's own area (coop_owner_area_token, 0: not in a world) and status. A new area drops every object of the old one, handing
   over what this game owned. */
void coop_owner_self(CoopOwner *o, uint64_t area, unsigned status, uint64_t now);
/* The actor walk lists an object this game has loaded, a copy or its own (every walk: a listing not repeated lasts
   COOP_OWNER_SELF_TTL_MS). flags: COOP_OBJ_*. 0 when the table is full, the area is not set or the id is not valid. */
int coop_owner_list(CoopOwner *o, CoopObjectId id, unsigned flags, uint64_t now);
/* The game unloaded it. An owner says so (RELEASE) and the next lister takes it. */
void coop_owner_unlist(CoopOwner *o, CoopObjectId id, uint64_t now);
/* The object is dead or gone for good (the kill ledger says so): forget it without handing it anywhere. */
void coop_owner_forget(CoopOwner *o, CoopObjectId id);
/* This game made the object (the maker owns it at epoch 1 and says so). 0 when the id is not (this session, counter) or it exists. */
int coop_owner_made(CoopOwner *o, CoopObjectId id, unsigned flags, uint64_t now);
/* A hit was passed on for it: it keeps its owner for COOP_OWNER_FIGHT_MS (boss: COOP_OWNER_BOSS_FIGHT_MS). */
void coop_owner_fight(CoopOwner *o, CoopObjectId id, int boss, uint64_t now);

/* A message of the owner family from member `from` (the session's sender after its checks). 1 taken, 0 valid but nothing to do (stale,
   repeated, not ours), -1 refused (malformed, a member not accepted, a made-up name, another area). */
enum { COOP_OWNER_APPLIED = 1, COOP_OWNER_IGNORED = 0, COOP_OWNER_REFUSED = -1 };
int coop_owner_receive(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now);
/* The owner's batched state datagram names this object at this epoch. APPLIED: from is its owner at that epoch, show the sample.
   IGNORED: a lower claim than the one kept (the sender is told the winner). flags: what the owner says (COOP_OBJ_*). */
int coop_owner_sample(CoopOwner *o, int from, uint64_t area, CoopObjectId id, uint32_t epoch, unsigned flags, uint64_t now);
/* The layer's walk: how far this game's Link and the owner's Link are from the object (metres; negative when unknown). Asks for a
   hand-over when this game is the one near it for COOP_OWNER_HOLD_MS, or its copy has chased its own Link for COOP_OWNER_CHASE_MS,
   and the object is out of a fight and quiet for COOP_OWNER_COOLDOWN_MS. 1 when an ASK was sent. */
int coop_owner_hint(CoopOwner *o, CoopObjectId id, float mine_m, float owner_m, uint64_t now);
/* The answer to COOP_OWNER_EV_ASKED: the state to give (up to COOP_OWNER_STATE_MAX bytes), or a refusal. The owner stays owner until
   the asker's claim arrives. */
int coop_owner_answer(CoopOwner *o, CoopObjectId id, int member, const void *state, size_t n, uint64_t now);
int coop_owner_decline(CoopOwner *o, CoopObjectId id, int member, uint64_t now);
/* Timers: elections, silence, ask timeouts, the repeated PRESENT. Call every game tick (at least every 100 ms). */
void coop_owner_tick(CoopOwner *o, uint64_t now);

/* ---- questions (in this game's own area) */
int coop_owner_owner(const CoopOwner *o, CoopObjectId id, uint32_t *epoch);   /* member, 0 for none or unknown */
unsigned coop_owner_owned(const CoopOwner *o, CoopObjectId *ids, uint32_t *epochs, unsigned cap);   /* what this game owns, to batch */
/* The members that list the object now and may own it: accepted, in this game's area, with no status (loading, paused, dead, downed) and heard within the
   listing's lifetime (this game's own listing: COOP_OWNER_SELF_TTL_MS; another member's: COOP_OWNER_LIST_TTL_MS), whatever the flags they list it with (an unready
   copy counts). Bit m of the mask is member m (this game's own member included, bits 1..8). 0 for an object nobody lists or this game does not know, and when this
   game is in no area. At the engine's own clock: the last time any call gave it. */
uint32_t coop_owner_listers(const CoopOwner *o, CoopObjectId id);
/* The same without the copies that list it UNREADY: the members that could own it now (fit and ready). */
uint32_t coop_owner_ready_listers(const CoopOwner *o, CoopObjectId id);
/* The members that COUNT in the fight for the object (a boss's life percentage, the damage Link takes in her fight): the listers above, and a member that went SILENT (no list of
   any kind taken from it for COOP_OWNER_LIST_TTL_MS: a game that stalled, or a link that dropped lists) until `grace_ms` after its last listing of the object, while it is still
   accepted, in this game's area and with no status. A member that left the room, changed area or says it is loading, paused, dead or downed stops counting at once, and one whose
   lists go on without the object is not silent: its listing lapses with COOP_OWNER_LIST_TTL_MS. This is for counting only: the election and every other question above use the
   TTL alone, because who may own an object is a question of who is there now. */
uint32_t coop_owner_counted(const CoopOwner *o, CoopObjectId id, uint64_t grace_ms);
/* The ready members that are DOWNED (unfit while they bleed out, not dead, not gone): a boss that only unready copies list is not abandoned while one is there. */
uint32_t coop_owner_downed_listers(const CoopOwner *o, CoopObjectId id);
/* The member in `area` that leads it: the lowest session, then the lowest member, among accepted members that are in that area and fit
   (this game included when it is there), except `exclude` (0 for none). 0 when there is none. The sole answerer of a newcomer's ask. */
int coop_owner_area_lead(const CoopOwner *o, uint64_t area, int exclude);
uint32_t coop_owner_area_members(const CoopOwner *o, uint64_t area);   /* bit per accepted member (not this game) known to be in it */
#endif
