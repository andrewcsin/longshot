// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ported from daurosk/oot-remake-multiplayer dbb31c81, lichii/hook/coop_follow.h and lichii/hook/coop_snap.h (both GPL-3.0-or-later),
// translated to C and fitted to Longshot co-op's consent rules (the body of another player is presentation: nothing here writes the
// game's saved state, sends anything or reads a game; host/oot_coop_players.c places the body, host/coop_players.c hands the machines their
// numbers). Their lichii/hook/coop_frame_clock.h is not taken: it only moves the stamp of a reading made on the present thread to the
// game frame that made it, and co-op's poses are already read and drawn inside Link's own update (the game frame).
//
// Co-op's smooth movement of the other players. A body is shown where it was a short time ago by its own clock, between the two
// poses received around that time (coop_players.h). That place is worked out each game frame at the real time, and the game's frames
// come 22 to over 40 ms apart at 28 frames a second while the world, the camera and this player's own Link move one even step a
// frame: a body whose step is the real time between frames is drawn 0.7 to 1.5 steps a frame ("a little choppy", daurosk's jitter-b,
// 0.11 playtest). Three small machines, each stepped once a game frame per body:
//
// - CoopCadence: the game frame's time made even. It goes on by the mean frame time and pulls a tenth of its distance to the real time
//   each frame, so steps are even and it never drifts; a frame far off (a load, a hitch) starts it from the real time again.
// - CoopFollower: the place taken forward (or back) to the frame's even time by the velocity it came with, then followed with the
//   velocity fed forward (smoothed over COOP_FOLLOW_VEL_TAU_MS) and what is left of the gap closed by a short exponential. Steady
//   movement is drawn in even steps with no lag, it never passes the place it follows (at most COOP_FOLLOW_PASS_M while moving), and at
//   a stop it settles exactly there in a few frames and is held exactly still (idle-twitch: a standing player is not drawn twitching).
//   A gap past COOP_FOLLOW_JUMP_M (a late pose, a teleport) is taken at once: the CoopSmoother below eases it, or it is a real warp.
// - CoopTurner: the heading (a turn about the vertical axis, co-op sends no more) followed the same way, never turning past the
//   heading it follows, a turn past COOP_TURN_JUMP_RAD taken at once.
//
// And the jump after a cutscene (the other player's game sends nothing while an event runs; when it ends the body would be drawn at
// the new place in one frame): CoopSmoother eases a move of the place of COOP_SNAP_M to COOP_SNAP_WARP_M over at least COOP_SNAP_EASE_MS,
// so no drawn frame steps past COOP_SNAP_M at 20 frames a second; a longer jump is a real warp and is drawn at once. A new body is
// eased from where the game made it. CoopSnapMeter, CoopFollowSteps and CoopFollowStillness are the proof metrics that the log
// prints: drawn steps past COOP_SNAP_M, how uneven the steps of a moving body are (0 for a steady run, 0.5 for a 0.5x/1.5x wobble),
// and how still a standing body is drawn.
// (Longshot: the other game does say that an event runs, the POS flag COOP_POS_EVENT, and coop_players_follow passes it as `held` below. From the last held pose
// to the place the event ends at the follower, the turner and the ease all stand aside: the receiver's own sweep between the two poses is the movement, and easing
// it again drew a move of 40 m at COOP_SNAP_EASE_SPEED for 2.7 s. The ease is for the jumps that are no event's: a late pose, a body made away from its player.)
//
// tests/coop_follow_test.c runs every rule with no game; the constants and comments are daurosk's, from the four rounds of
// owner re-tests he iterated them over (jitter-b, jitter-2, jitter-3, idle-twitch, issue 194).
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- the follower
// The place is taken forward from when it was worked out by at most this.
#define COOP_FOLLOW_AHEAD_MAX_MS 150u
// What is left of the gap closes by 1 - e^(-dt/COOP_FOLLOW_TAU_MS) a frame (a 30 fps frame: 56 %).
#define COOP_FOLLOW_TAU_MS 40.0f
// A gap past this (metres) is taken at once.
#define COOP_FOLLOW_JUMP_M 0.75f
// Still and this close: exactly there.
#define COOP_FOLLOW_REST_M 0.005f
// A frame counts as at most this (a hitch, a load).
#define COOP_FOLLOW_MAX_STEP_MS 100u
// The velocity handed in each frame is the slope of the poses around the time shown, which wobbles from pose to pose (~0.3 m/s on a
// walk: a few mm a frame on a 3.6 cm step). The follower carries the place by that velocity smoothed over this.
#define COOP_FOLLOW_VEL_TAU_MS 60.0f
// While moving, a gap under COOP_FOLLOW_SOFT_M is mostly that wobble of the place handed in (~1 cm), not lag: it closes slower (up to
// COOP_FOLLOW_SOFT_TAU_MS at no gap), so the wobble is not drawn as uneven steps. A gap past it (a turn, a start) closes at
// COOP_FOLLOW_TAU_MS; still, the gap always closes at COOP_FOLLOW_TAU_MS (a stop settles as fast as it did).
#define COOP_FOLLOW_SOFT_M 0.05f
#define COOP_FOLLOW_SOFT_TAU_MS 160.0f
// While moving, the velocity may carry it up to this past the place it follows (the wobble); further, or still, it is cut at the place.
#define COOP_FOLLOW_PASS_M 0.02f
// Held only when the remote is really still: the velocity handed in is ~0 and the place is the one it landed on. Then it is drawn
// exactly there, every frame. Any velocity or any change of the place: it follows as before, at once. No distance dead-band (a steady
// slow move under a band was drawn stop-go).
#define COOP_FOLLOW_SAME_M 1e-5f
// The still meter counts frames where the place handed in moves slower than this (metres a second). For the log only.
#define COOP_FOLLOW_IDLE_SPEED 0.1f

typedef struct {
    int have, resting;       // a place was drawn; and it is held exactly (rest)
    float drawn[3], rest[3], vel[3];   // vel: the velocity handed in, smoothed
    double last_ms;
} CoopFollower;

// Where to draw the body this game frame (now_ms, the even time of the frame below; any steady clock in ms). target is where it is as
// of target_ms (the same clock; 0: now), moving at velocity metres a second; now_ms may be up to COOP_FOLLOW_AHEAD_MAX_MS before or
// after target_ms: the place is then taken back or forward by the velocity. A place or velocity that is not a number is passed
// through and the follower starts afresh. out may be target or velocity's own memory.
void coop_follower_step(CoopFollower *f, const float target[3], const float velocity[3], uint64_t target_ms, double now_ms, float out[3]);
void coop_follower_reset(CoopFollower *f);
int coop_follower_resting(const CoopFollower *f);
float coop_follow_distance(const float a[3], const float b[3]);

// ---- the frame's even time
#define COOP_CADENCE_PULL 0.1
#define COOP_CADENCE_PERIOD_BLEND 0.1
#define COOP_CADENCE_RESYNC_MS 150.0
#define COOP_CADENCE_RESYNC_FRAMES 2.5   // or this many mean frames, if more
#define COOP_CADENCE_SLOWEST_MS 500.0    // a first frame time up to this is taken
#define COOP_CADENCE_SAME_FRAME_MS 3u    // game frames are further apart than this

typedef struct {
    int have;
    uint64_t raw_ms;
    double smooth_ms, period_ms;
} CoopCadence;

// The even time of the game frame that ran at now_ms (a steady clock in ms). Once a game frame; several bodies in one frame get the
// same time.
double coop_cadence_at(CoopCadence *c, uint64_t now_ms);
double coop_cadence_period_ms(const CoopCadence *c);

// ---- the heading
// A turn past this is taken at once (a warp, a respawn).
#define COOP_TURN_JUMP_RAD 2.0f   // ~115 degrees
#define COOP_TURN_REST_RAD 0.003f
#define COOP_TURN_STILL_RAD 0.01f // rad a second: under this, not turning
#define COOP_TURN_LAG_MS 20.0     // a frame's age and a little: it is drawn as of this long before the frame, so only ever taken back
                                   // along the turn, never on past it (a turn that stops is not yet known to stop)
#define COOP_TURN_SAME_RAD 1e-5f

typedef struct {
    int have, resting, have_target;
    float drawn, rest, target, rate;   // rate: rad a second, smoothed
    float want;                        // the heading followed this frame (the handed-in one taken back along the turn): the drawn one never passes it
    uint64_t target_ms;
    double last_ms;
} CoopTurner;

// Like coop_follower_step: target is the heading (radians, any multiple of a turn) as of target_ms (0: now). out is in -pi..pi.
void coop_turner_step(CoopTurner *t, float target, uint64_t target_ms, double now_ms, float *out);
void coop_turner_reset(CoopTurner *t);
// The shortest turn from b to a, radians (-pi..pi).
float coop_turn_between(float a, float b);

// ---- the jump after a cutscene
// A drawn step longer than this in one frame is a snap. Running is about 0.2 m a frame at 30 frames a second, a roll about 0.3 m.
#define COOP_SNAP_M 0.75f
// Longer than this is a warp (a scene's spawn point, a teleport): drawn at once.
#define COOP_SNAP_WARP_M 20.0f
// How long a jump takes to close: at least COOP_SNAP_EASE_MS, longer gaps at COOP_SNAP_EASE_SPEED, so no drawn frame steps past
// COOP_SNAP_M at 20 frames a second or more.
#define COOP_SNAP_EASE_MS 250u
#define COOP_SNAP_EASE_SPEED 15.0f   // metres a second
// A new body is made where its player was a few frames before it shows: at most this far.
#define COOP_SNAP_SPAWN_LAG_M 3.0f
// A frame that took long moves a running player well past COOP_SNAP_M in that one frame (owner-deku 20261114-100649: "target jump
// 0.8-2.3 m while the game ran at 7-18 fps"), and each such frame began a new ease, so the body was held back and let go over and over.
// A move counts as a jump only past COOP_SNAP_M plus what COOP_SNAP_MOVE_SPEED covers in the frame's time (at most COOP_SNAP_MOVE_FRAME_MS);
// the first step after a Set or a spawn has no frame time: COOP_SNAP_M alone.
#define COOP_SNAP_MOVE_SPEED 10.0f   // metres a second: a run, a roll, a horse
#define COOP_SNAP_MOVE_FRAME_MS 250u

uint64_t coop_snap_ease_ms(float gap);

typedef struct {
    int have_drawn, have_last_target, have_offset, have_last_ms, spawned, from_spawn;
    float drawn[3], last_target[3], offset[3];   // offset: drawn minus target when the ease began
    uint64_t last_ms, start_ms, ease_ms;
} CoopSmoother;

// Where to draw the body this frame, for target (where its player is now). A jump is the target's own move since the last frame (not
// the drawn step, so a long ease plus their running never starts a new ease). With ease a jump of COOP_SNAP_M to COOP_SNAP_WARP_M is
// eased; without, and past COOP_SNAP_WARP_M, it is drawn at once. *jump (may be NULL) gets the target's move when it was a jump, 0 when not.
void coop_smoother_step(CoopSmoother *s, const float target[3], uint64_t now_ms, int ease, float *jump, float out[3]);
// A new body the game made at made_at (where its player was when it was asked for, a few frames ago): drawn from there, so the first
// step eases to where the player is now instead of a one-frame step. Only before the first step, and only when made_at is within
// COOP_SNAP_SPAWN_LAG_M of target: a place read from a half-made actor is not eased from.
void coop_smoother_spawned(CoopSmoother *s, const float made_at[3], const float target[3]);
int coop_smoother_from_spawn(const CoopSmoother *s);   // the last step was a new body's first, eased from where the game made it
void coop_smoother_set(CoopSmoother *s, const float at[3]);   // drawn here from now on, no ease
void coop_smoother_reset(CoopSmoother *s);
int coop_smoother_easing(const CoopSmoother *s);

typedef struct {
    int have;
    float last[3];
    int snaps, near_snaps;
} CoopSnapMeter;

// drawn is where the body was drawn (read back from the game). Returns 1 and the step when it was past COOP_SNAP_M.
int coop_snap_meter_step(CoopSnapMeter *m, const float drawn[3], float *snap);
void coop_snap_meter_reset(CoopSnapMeter *m);

// ---- the proof metrics (the log's numbers)
#define COOP_FOLLOW_REPORT_MS 5000u
#define COOP_FOLLOW_MOVING_M 0.01f

typedef struct {
    int frames, moving;
    float mean_step, uneven, uneven_max, game_moved, game_moved_max;
} CoopFollowStepsReport;

typedef struct {
    int have_last, frames, moving, reads;
    float last_drawn[3], last_step, sum_step, sum_uneven, uneven_max, sum_game, game_max;
    uint64_t start_ms;
} CoopFollowSteps;

// Each game frame: the place drawn and the place the game had (read, may be NULL: read back before the write). Returns 1 with a report
// every COOP_FOLLOW_REPORT_MS. uneven is the mean |1 - step / last step| over frames that both moved; game_moved how far the game itself
// moved the body between our writes (a second writer, its own root motion).
int coop_follow_steps_step(CoopFollowSteps *s, const float *read, const float drawn[3], uint64_t now_ms, CoopFollowStepsReport *out);
void coop_follow_steps_break(CoopFollowSteps *s);   // a jump, a hide, a new actor: the next frame starts afresh

typedef struct {
    int frames, held;                  // still frames; of them, drawn exactly where the last frame was (place and heading)
    float drawn_step, drawn_path, drawn_turn;   // the most the drawn place stepped / turned in one frame; all the steps in metres a second of still time
    float in_step, in_path, in_turn;            // the same for what was handed in (the sender's and the interpolation's noise apart from ours)
} CoopFollowStillReport;

typedef struct {
    int have_last;
    struct { float in[3], drawn[3], in_turn, drawn_turn; int has_in_turn, has_drawn_turn; } last;
    uint64_t last_ms, start_ms, still_ms;
    CoopFollowStillReport r;
} CoopFollowStillness;

// Each game frame where still says the place handed in moves slower than COOP_FOLLOW_IDLE_SPEED: how far the drawn place stepped and
// turned since the last frame, and how far the place and heading handed in did. Returns 1 with a report every COOP_FOLLOW_REPORT_MS
// when there were still frames. A still player's body reads drawn 0 (and held on every frame) whatever the handed-in numbers.
int coop_follow_stillness_step(CoopFollowStillness *s, int still, const float in[3], const float *in_yaw, const float drawn[3],
                               const float *drawn_yaw, uint64_t now_ms, CoopFollowStillReport *out);
void coop_follow_stillness_break(CoopFollowStillness *s);

// ---- one body, one game frame
typedef struct {
    CoopFollower follow;
    CoopTurner turn;
    CoopSmoother smooth;
    CoopSnapMeter meter;
    CoopFollowSteps steps;
    CoopFollowStillness still;
} CoopFollowBody;

typedef struct {
    float pos[3], yaw;                 // the place and heading to draw
    float jump;                        // the place's own move since the last frame when it was a jump (0: none)
    int eased, warp, from_spawn;       // that jump: eased, a warp (drawn at once), or the new body's catch-up
    int snap;                          // the place read back from the game stepped past COOP_SNAP_M since the last frame ...
    float snap_m;                      // ... by this much
    int steps_report, still_report;    // the metrics' reports of this frame
    CoopFollowStepsReport steps;
    CoopFollowStillReport still;
} CoopFollowDrawn;

void coop_follow_body_reset(CoopFollowBody *b);   // a new body (made, removed): nothing carried
void coop_follow_body_break(CoopFollowBody *b);   // held (its player is silent): follow it afresh, keep where it is drawn

// One game frame of one shown body. place and yaw are where the player is as of now_ms (the poses interpolated at the time shown),
// velocity their speed there in metres a second (0 when the body is held at a pose); read is where the game had the body before this
// write (NULL: not known); even_ms is coop_cadence_at(now_ms). held: the player's event runs (a jump then is a real teleport, drawn at
// once). Returns the place and heading to write, and what to log.
void coop_follow_body_frame(CoopFollowBody *b, const float *read, const float place[3], const float velocity[3], float yaw, int held,
                            uint64_t now_ms, double even_ms, CoopFollowDrawn *out);
