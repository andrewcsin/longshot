// Co-op, the other players' places: what a game keeps of the position messages (POS, coop_proto.h) the other members
// of its room send, and which of them it shows. No game and no socket here: host/oot_coop_players.c reads Link's place,
// sends it through the session (coop.h) and shows the others in the world; this file decides what is taken and shown.
//
// A position is taken only from a member the roster lists (never from this player's own id), in a message that parses
// (coop_pos_parse: its version, printable names, finite numbers), with a place within COOP_PLAYERS_FAR metres of the
// origin, and above the last one taken from that member in that session (coop_pos_fresh). A member is shown only
// while the player accepted it (the mask the caller passes: progress sync's accepted and identified members), it was
// heard within COOP_PLAYERS_FRESH_MS, its game sends at the full rate (COOP_POS_SLOW clear), its Link stands in a map,
// and that map is this game's. Older poses may retain an existing body, not create or move one. The caller holds its lock.
//
// Only a signed accepted presentation context sends POS. The session expands the send into accepted-session
// unicasts and cancels queued poses when consent changes. With local body display off, permitted map/health state
// uses COOP_PLAYERS_SLOW_MS; the independent arrows permission may still send precise positions at the full rate.
// Real scene loss clears IN_WORLD; unavailable poses send nothing. The list treats stale values as unknown, never zero.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "coop_follow.h"
#include "coop_proto.h"

#define COOP_PLAYERS_HIST 8          // positions kept per member
#define COOP_PLAYERS_FRESH_MS 3000   // older poses retain an existing body only
#define COOP_PLAYERS_GRACE_MS 10000 // total liveness gap permitted for an already-authorized body
// A member is shown where it was this long ago by its own clock, between the two positions received around that time: the least
// delay, and the one a clean link keeps. A link that delivers late (jitter) or not at all (loss) leaves the newest position older
// than the time shown now and then; the delay is then raised, as far as COOP_PLAYERS_BEHIND_MAX_MS, to what the arrivals ask for.
#define COOP_PLAYERS_BEHIND_MS 100
#define COOP_PLAYERS_BEHIND_MAX_MS 250
// What the arrivals ask for: after each position the receiver notes how old the newest one was just before this one came in, in the
// sender's time (the gap between their stamps, plus how much later this one arrived than the earliest of the last, as tracked by
// `offset`): the oldest the newest position got, which the delay must exceed to never run dry. The need is the third largest of the
// last 32 (a position lost or late now and then does not raise it), less COOP_PLAYERS_NEED_LEAD_MS (the carrying on below covers that
// much), and the delay moves toward it at most COOP_PLAYERS_GROW_MS_S ms a second up and COOP_PLAYERS_SHRINK_MS_S down, so the body is
// never seen to jump or change its speed visibly. It starts again from the least delay with the poses (a new session, a silence of
// COOP_POS_QUIET_MS, a change of age or of showing the others).
#define COOP_PLAYERS_NEED_N 32
#define COOP_PLAYERS_NEED_RANK 3
#define COOP_PLAYERS_NEED_LEAD_MS 30
#define COOP_PLAYERS_GROW_MS_S 300
#define COOP_PLAYERS_SHRINK_MS_S 20
// When the time shown is past the newest position anyway, the body carries on at the speed of the last two, for at most this many
// ms of the sender's time, and holds there: only in one map and age, and only from two positions at most COOP_PLAYERS_EXTRAP_GAP_MS
// apart (a sender that stalls tells nothing about its speed).
#define COOP_PLAYERS_EXTRAP_MS 100
#define COOP_PLAYERS_EXTRAP_GAP_MS 200
// The speed of a place that is more than a run, a roll, a fall or a horse can do (metres a second) is two poses a jump apart (a cutscene,
// a teleport, a hostile number), not a speed: the follower is given none and no pose is carried past its hull.
#define COOP_PLAYERS_VEL_MAX 60.0f
#define COOP_PLAYERS_SEND_MS 66      // at most one position sent in this time (15 a second)
// The reduced rate: when every other member of the room last said, within COOP_PLAYERS_FRESH_MS, that its Link stands in another map
// than this player's, one position in this time. Those members' games show nobody of this map (coop_players_show: OTHER_MAP), so a
// position every COOP_PLAYERS_SEND_MS would be sent for nothing. The full rate is back as soon as one member could show this player:
// its newest place is this map's, has no map, is unknown, or was heard longer ago than COOP_PLAYERS_FRESH_MS (a game that enters
// a map sends its new area at once, so the next position goes within COOP_PLAYERS_SEND_MS of it). A change of this player's own map or
// flags still goes at once. Below COOP_PLAYERS_FRESH_MS, so the place in a member's list and Go to friend's fresh position (3 s) stay fresh.
// Not sparser than the delay follower above allows: a receiver counts the gap between two stamps into what the arrivals ask for, so
// positions 250 ms apart held a member's delay at 220 ms for about 8 s after it came into this player's map (the stream is back at the
// full rate at once, but the follower remembers 32 positions and comes down 20 ms a second). What a position asks for is its gap plus
// how late it came, less COOP_PLAYERS_NEED_LEAD_MS: no more than the least delay while that sum is at most COOP_PLAYERS_BEHIND_MS +
// COOP_PLAYERS_NEED_LEAD_MS (130 ms). The sender runs once a frame, so 116 ms is seven frames at 60 a second (116.7 ms, 8.6 a second),
// which leaves 13 ms for lateness.
#define COOP_PLAYERS_APART_MS 116
// The low rate: below COOP_POS_QUIET_MS (3 s), so a receiver keeps its counter between two of them and a recorded one is
// not taken again (coop_pos_fresh), and below COOP_PLAYERS_FRESH_MS, so a member at the low rate never reads as stale;
// one message in 2 s is a thirtieth of the full rate's
#define COOP_PLAYERS_SLOW_MS 2000
// While a game plays an event (a cutscene, a conversation) its POS carries COOP_POS_EVENT (coop_proto.h) with the place and the animation of the
// last sample before the event, held: one message in COOP_PLAYERS_EVENT_MS (below COOP_PLAYERS_FRESH_MS, so the member never reads as stale, and
// sparser than the full rate: a held pose says the same thing again), and one at once when the flag changes (the event's start, and the first
// ordinary message after its end). The place is held only when it was sampled at most COOP_PLAYERS_EVENT_START_MS before the event's first update,
// the bound the overlay already uses for this game's own place being current: Link's update samples at every frame, so an older sample means a
// stall, or a load or a stop between, and the event began somewhere that place is not. A receiver puts a label over a body whose newest pose has
// carried EVENT for COOP_PLAYERS_EVENT_LABEL_MS on its own clock: a change of map plays an event of its own for a moment too, and must not flash it.
// That event plays in the world for about 1.2 s before the game leaves it (measured in a two-game hold: 1.21 s from the first pose with EVENT to the
// pose of the load), and for as many frames, so a game at 30 frames a second takes twice as long: the wait is 2 s, over both.
#define COOP_PLAYERS_EVENT_MS 500
#define COOP_PLAYERS_EVENT_START_MS 500
#define COOP_PLAYERS_EVENT_LABEL_MS 2000
#define COOP_PLAYERS_FAR 100000.0f   // metres from the origin: no map of the game is this large

// Native presentation state is separate from the stricter progress/travel play gate.
enum { COOP_PRESENCE_CLOSED, COOP_PRESENCE_ACTIVE, COOP_PRESENCE_HELD, COOP_PRESENCE_EXPIRED };

typedef struct {
    CoopPos pose[COOP_PLAYERS_HIST];        // the newest at head
    uint64_t recv_ms[COOP_PLAYERS_HIST];
    int n, head;
    int32_t offset;                         // this clock minus the sender's, the smallest seen (1 ms more a message, so it follows)
    uint16_t need[COOP_PLAYERS_NEED_N];     // the last needs (ms), a ring: need_n of them, the next at need_head
    int need_n, need_head;
    double behind_from, behind_to;          // the delay at behind_at and the one it moves toward (ms)
    uint64_t behind_at;
    CoopPosSeen seen;                       // the sender's counter
    uint64_t event_ms;                      // this clock: when the run of poses with COOP_POS_EVENT that the newest is part of began
} CoopPlayerTrack;

typedef struct {
    CoopPlayerTrack r[COOP_MAX_MEMBERS + 1];   // by member id
    uint64_t session[COOP_MAX_MEMBERS + 1];
    uint8_t listed[COOP_MAX_MEMBERS + 1];      // the roster lists this id
    int self, others;                          // this player's id, the other members listed
    uint32_t pseq;                             // the counter of this player's own positions
    uint64_t sent_ms;
    int sent_any;
    uint8_t sent_flags;                        // the flags and area of the last one sent: a change goes at once
    char sent_area[COOP_POS_TEXT + 1];
    unsigned taken, refused;                   // positions taken and refused since the room was joined
} CoopPlayers;

// The room's members as the session's view lists them (n 0: not in a room: everything kept is dropped). What was kept
// of a member no longer listed, or listed under another session, is dropped.
void coop_players_roster(CoopPlayers *p, int self, const int *ids, const uint64_t *sessions, int n);
// A POS from member from: 1 when taken, 0 when refused. A sender that starts or stops showing the others (COOP_POS_SLOW
// changes) starts its kept places anew: its slow ones are too far apart to move between. A pose with COOP_POS_EVENT does not enter the delay the
// poses ask for, nor does the first one after it, and the body is not carried on from it or from the pose before it (coop_players_event).
int coop_players_receive(CoopPlayers *p, int from, const uint8_t *bytes, size_t n, uint64_t now_ms);
// This player's own position me (flags, area, pos, yaw, slots) as a POS into out, with its counter and time: its
// length, or 0 when nobody else is in the room, it does not fit, or it is not yet time: one in COOP_PLAYERS_SEND_MS at
// the full rate (me in the world, COOP_POS_SLOW clear), one in COOP_PLAYERS_EVENT_MS while me carries COOP_POS_EVENT, else one in
// COOP_PLAYERS_SLOW_MS; a change of the area or the flags goes at once (but not within COOP_PLAYERS_SEND_MS of the last one).
size_t coop_players_send(CoopPlayers *p, uint8_t *out, size_t cap, CoopPos *me, uint64_t now_ms);

enum {
    COOP_PLAYER_SHOWN = 0,
    COOP_PLAYER_ABSENT,        // not a member of the room (or this player itself)
    COOP_PLAYER_NOT_ACCEPTED,  // not among the members this player accepted
    COOP_PLAYER_NOT_HEARD,     // no pose for this member/session
    COOP_PLAYER_SLOW,          // its game shows nobody and sends only at the low rate (COOP_POS_SLOW)
    COOP_PLAYER_NOT_IN_MAP,    // its Link stands in no map (COOP_POS_IN_WORLD not set)
    COOP_PLAYER_OTHER_MAP,     // its Link is in another map than map
    COOP_PLAYER_HELD,          // stale pose within the grace: retain, never create or move
    COOP_PLAYER_TIMED_OUT,     // grace exhausted; a fresh pose may request a body immediately
};
// Whether member id is shown in the map this game is in: SHOWN has an interpolated pose, HELD retains only an
// existing body, otherwise the reason for retirement. Identity, explicit state and map changes have no grace.
// accepted: bit id set for a member the player accepted. out may be NULL.
int coop_players_show(const CoopPlayers *p, int id, uint32_t accepted, const char *map, uint64_t now_ms, CoopPos *out);
// The same, and for a SHOWN member which poses the place was worked out from (the trace's record of each frame, host/
// coop_pose_trace.h): info NULL asks for nothing. at is 0 when no place was worked out (not SHOWN), COOP_PLACE_NEWEST when the
// time shown was at or after the newest pose (held at it), COOP_PLACE_BETWEEN between poses a and b at weight f, COOP_PLACE_OLDEST
// when it was older than every pose kept (held at the oldest), COOP_PLACE_EXTRAPOLATED when it was past the newest and the place is
// that pose carried on at the speed of the last two (f: how far, as a share of COOP_PLAYERS_EXTRAP_MS). target_t_ms is the
// sender-clock time shown, offset_ms the clock offset the receiver tracked (this clock minus the sender's), behind_ms the delay.
// vel is how fast the place moves there, metres a second: the slope of the two poses it is between (or carried on from), 0 when it is
// held at a pose (the follower, coop_follow.h, takes the place forward by it); a slope above COOP_PLAYERS_VEL_MAX is no speed but a
// jump between two poses and reads 0. held is 1 when the place is a held pose's (COOP_POS_EVENT, the member's game plays an event): at a held pose
// or going from one, or going on from the first pose after the event's last held one, for the gap that follows it (the poses' own sweep to a pose that is
// not held after a held one is a new place, not a speed, and it lands in that gap), whichever pose is the newest. A body walking into the place of its
// event is not held, nor is one that walks on after that gap.
enum { COOP_PLACE_NEWEST = 1, COOP_PLACE_BETWEEN, COOP_PLACE_OLDEST, COOP_PLACE_EXTRAPOLATED };
typedef struct {
    uint32_t newest_pseq, newest_t_ms, a_pseq, b_pseq, target_t_ms;
    int32_t offset_ms, behind_ms;     // the clock offset tracked, and the delay (ms) the time shown is behind it
    float f;
    float vel[3];
    uint8_t n, at, held;
} CoopPlaceInfo;
int coop_players_show_info(const CoopPlayers *p, int id, uint32_t accepted, const char *map, uint64_t now_ms, CoopPos *out, CoopPlaceInfo *info);
// A member that coop_players_show_info said is SHOWN, drawn this game frame: *at (the place and heading as show_info worked them out for
// now_ms, with info, not NULL) is replaced by what to write into the game, body keeps the follower, the turner and the smoother of that
// one body (coop_follow.h; coop_follow_body_reset when its actor is new or gone), cadence is this game's frame time (one per game, one
// step per game frame whatever the number of bodies), read is where the game had the actor before this write (NULL: not known). drawn
// says what to log: a jump, a snap, the metrics' reports. held: the place is a held pose's (info->held, host/oot_coop_players.c passes it): the follower
// and the turner stand aside and the body is drawn where the poses say, the poses' own sweep from the last held pose to the new place being the
// movement at the end of an event, which the smoother must not ease again (a 40 m move is no ease of 2.7 s at 15 m/s).
void coop_players_follow(CoopFollowBody *body, CoopCadence *cadence, CoopPos *at, const CoopPlaceInfo *info, const float *read, int held, uint64_t now_ms,
                         CoopFollowDrawn *drawn);
const char *coop_players_why(int reason);
// For the Co-op tab: 1 when a position was taken from member id in its current session (since it joined or this game
// did), with the newest one in out (its area, flags: ADULT, IN_WORLD, LOADED, SLOW) and how long ago it arrived in
// age_ms; 0 when nothing was heard from it, or it is no member of the room (or this player). Whether the player
// accepted the member is the caller's to ask. out and age_ms may be NULL.
int coop_players_last(const CoopPlayers *p, int id, uint64_t now_ms, CoopPos *out, uint64_t *age_ms);
// 1 when member id's newest pose carries COOP_POS_EVENT, and for_ms (may be NULL) how long on this clock its poses have carried it without one that
// does not (0 when it does not, or the member is unknown, itself, or not heard). A member shown with EVENT stays where it was told: no carrying on, no
// motion between identical poses, and its poses (500 ms apart) say nothing of the link, so they do not enter the delay.
int coop_players_event(const CoopPlayers *p, int id, uint64_t now_ms, uint64_t *for_ms);
