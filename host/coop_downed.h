// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ported from daurosk/oot-remake-multiplayer dbb31c81, lichii/hook/coop_dbno.h (GPL-3.0-or-later), translated to C and fitted to Longshot co-op's consent rules
// The loading rule and the last-standing route are translated from the same file at 00ed8297 (v0.11.4; its SPDX line is the same there)
//
// Down but not out, the rules, with no game, no socket and no lock in them (their coop_dbno_game.cpp is the game's side, and ours
// is not written yet: docs/coop.md, "Down but not out (engine only)", lists what it needs). Co-op only, and OFF unless the room's
// maker signed the rule with 1: a charter without the rule, or with any other value, leaves death as the game has it.
//
// - A hit that would take our Link's last life leaves a quarter heart and downs him instead (the life guard, asked by the game's
//   own Life step): he crawls slowly, uses nothing, takes no more damage, and bleeds out.
// - A teammate standing beside him holds A (the reviver sends a revive message); the downed player's own game counts the hold
//   (the machine) and tells everyone (a status), so both see the same ring. A full hold: up again with the rules' hearts.
// - Bled out, or nobody left standing: out. The game's own death runs then, as without co-op (a fairy in a bottle still saves
//   Link there).
//
// What is not taken from them: their host and server (the mode is the room's signed rules here, built by coop_downed_rules from the
// three signed values), the chat command and the English notices (presentation: the game side and its translations). The messages
// are plain structs for the game side to pack on whatever wire it is given (CoopDownedStatus, CoopDownedRevive); their numbers
// are the ones their protocol 11 gives them, with the member limit this repository has.
//
// Nothing here reads a clock: every call is given `now_us` (microseconds, any origin, steady). The caller serialises calls of one
// machine, roster or reviver; only the life guard and the lowering are shared with the game's threads and are atomic.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Member numbers are 1 to COOP_DOWNED_MAX_PLAYERS (coop_proto.h's COOP_MAX_MEMBERS); 0 is nobody, and in a message a sender
// sends is "me". A scene is the map's text as POS carries it (coop_proto.h: COOP_POS_TEXT + 1 bytes with the NUL); an empty
// scene is no scene, and a scene text that is not terminated within COOP_DOWNED_SCENE bytes is none either.
enum { COOP_DOWNED_MAX_PLAYERS = 8, COOP_DOWNED_SCENE = 48 };

// States: the wire's DbnoState, with its numbers.
typedef enum {
    COOP_DOWNED_STATE_UP = 0,
    COOP_DOWNED_STATE_DOWNED = 1,   // crawling, bleeding out, can be revived
    COOP_DOWNED_STATE_OUT = 2,      // bled out, or nobody was left standing: the game's own death runs
} CoopDownedState;

// --- The room's rules (rules 56, 58 and 59 of the registry: reserved in the plan, not registered here) ---

// The limits of the numbers, as their codec has them.
enum {
    COOP_DOWNED_MIN_BLEED_S = 10,        // bleed-out time, seconds
    COOP_DOWNED_MAX_BLEED_S = 240,
    COOP_DOWNED_MIN_REVIVE_TENTHS = 5,   // how long a revive is held, tenths of a second
    COOP_DOWNED_MAX_REVIVE_TENTHS = 100,
    COOP_DOWNED_MIN_REVIVE_LIFE = 1,     // life a revived player gets, quarter hearts
    COOP_DOWNED_MAX_REVIVE_LIFE = 80,
    COOP_DOWNED_DEFAULT_BLEED_S = 45,    // what a number the charter does not carry is
    COOP_DOWNED_DEFAULT_REVIVE_TENTHS = 30,
    COOP_DOWNED_DEFAULT_REVIVE_LIFE = 12,
    COOP_DOWNED_MAX_LEFT_TENTHS = 10 * COOP_DOWNED_MAX_BLEED_S,   // most bleed-out time a status may carry, tenths of a second
};
// What the caller passes for a value the charter does not carry (coop_feature_present false).
#define COOP_DOWNED_ABSENT (-2147483647 - 1)

// A game that has not been given the rules is off: a zeroed CoopDownedRules is the game's own death. `on` is 0 or 1 here: the signed
// value's meaning (absent and anything but 1 is off) is coop_downed_rules'. The frame brings the numbers of a struct a caller made by
// hand within the limits too (no bleed-out of nothing, no revive in no time).
typedef struct {
    int on;
    uint8_t bleed_s;         // bleed-out time
    uint8_t revive_tenths;   // how long a revive is held
    uint8_t revive_life;     // quarter hearts a revived player gets
} CoopDownedRules;

// The rules from the room's signed values: `on` (rule 56), `bleed_s` (58), `revive_tenths` (59) and `revive_life`, each
// COOP_DOWNED_ABSENT when the charter does not carry it. ABSENT MEANS OFF, and so does any value of `on` but 1. Each number is
// brought within its limits (an absent one is the default), so the charter may hand over anything.
CoopDownedRules coop_downed_rules(int on, int bleed_s, int revive_tenths, int revive_life);
uint64_t coop_downed_bleed_us(const CoopDownedRules *rules);
uint64_t coop_downed_revive_us(const CoopDownedRules *rules);

// --- The life guard ---

// Life a downed Link keeps: a quarter heart, so the game never sees him dead.
#define COOP_DOWNED_LIFE 1

typedef enum {
    COOP_DOWNED_GUARD_OFF,         // the game's own rules (mode off, nobody to revive us, or out)
    COOP_DOWNED_GUARD_LAST_STAND,  // up: a hit that would take the last life leaves COOP_DOWNED_LIFE
    COOP_DOWNED_GUARD_SHIELDED,    // downed, or just revived: nothing is taken
} CoopDownedGuard;

typedef struct {
    int32_t sum;     // what the Life step takes off this frame
    int lethal;      // last stand only: the hit was held back from killing
} CoopDownedTaken;

// What a Life step that was about to take `sum` off `life` takes instead. A negative sum is healing, which the guard never holds
// back from a Link who is up.
CoopDownedTaken coop_downed_guarded(CoopDownedGuard guard, int32_t life, int32_t sum);

// A Life step that takes `sum` off `life` when the rules want the life lowered to `to` (-1: they do not): it takes at least down
// to `to`, so the game's own step does it (its death at 0). Never less than the game's own.
int32_t coop_downed_lowered(int32_t life, int32_t sum, int32_t to);

// How long a lowering waits for the game's Life step before it is written directly (the step skips some frames: no life value).
enum { COOP_DOWNED_TAKE_WAIT_US = 250000 };

// A lowering of our Link's life for the Life step (coop_downed_lowered's `to`). The frame asks (_ask, each frame it wants it); the
// Life step takes it (_take, any game thread). An ask the step has not taken within COOP_DOWNED_TAKE_WAIT_US comes back from _ask
// as the life to write directly instead. Zeroed memory asks nothing (`want` is one more than the life asked, 0 for none).
typedef struct {
    uint32_t want;      // atomic: shared with the Life step
    uint64_t since_us;  // the frame's own
} CoopDownedLowering;
// 1 and *write when `to` (a life, 0 or more) is to be written directly now; else 0. A `to` below 0 asks nothing.
int coop_downed_lowering_ask(CoopDownedLowering *l, int32_t to, uint64_t now_us, int32_t *write);
// The frame's ask is over (nothing to lower now).
void coop_downed_lowering_drop(CoopDownedLowering *l);
// The life asked, taken now: -1 when nothing is asked.
int32_t coop_downed_lowering_take(CoopDownedLowering *l);

// The guard as the game's threads see it. The frame sets it (_set); the Life step of our own Link asks it (_step, any game thread)
// and its lethal hits are counted for the next frame (_take_lethal). Zeroed memory is off, not live and with nothing counted.
typedef struct {
    int guard, lethal, live;   // all atomic
} CoopDownedLifeGuard;
void coop_downed_life_guard_set(CoopDownedLifeGuard *g, CoopDownedGuard guard);
CoopDownedGuard coop_downed_life_guard_get(const CoopDownedLifeGuard *g);
// Our Link's Life step: the sum to take. A lethal hit turns the guard to shielded at once, so a second hit in the same frame
// takes nothing, and two game threads that step at once can not both be the lethal one.
int32_t coop_downed_life_guard_step(CoopDownedLifeGuard *g, int32_t life, int32_t sum);
// Whether a lethal hit was held back since the last call.
int coop_downed_life_guard_take_lethal(CoopDownedLifeGuard *g);
// That a Life step asks the guard at all in this build (the native Life step hook): without it nothing can hold a lethal hit back,
// and the rules stay out of the way.
void coop_downed_life_guard_set_live(CoopDownedLifeGuard *g, int live);
int coop_downed_life_guard_live(const CoopDownedLifeGuard *g);

// A life our own code writes to our Link past the game's Life step (PvP's write when the game's own hit did not come in time):
// what the guard lets it lower `life` to when `to` is asked, as the Life step would (a lethal one leaves COOP_DOWNED_LIFE and
// downs him; downed or just revived, nothing). Their player report 34: PvP wrote 0 over a Link the game's hit had just downed.
int32_t coop_downed_guarded_write(CoopDownedLifeGuard *g, int32_t life, int32_t to);

// --- The messages (plain structs: the game side packs them) ---

// The sender's own state, as its game decided it. `player_number` is 0 when we send ("me") and the sender's member number as the
// receiver fills it in. `state` is a CoopDownedState a sender gave: a receiver must not trust it (coop_downed_status_valid).
typedef struct {
    uint8_t player_number;
    uint8_t state;
    uint16_t left_tenths;   // downed: bleed-out time left, tenths of a second; else 0
    uint8_t reviver;        // downed: who is reviving (1 to COOP_DOWNED_MAX_PLAYERS, not the player); 0 nobody
    uint8_t progress;       // downed with a reviver: 0 to 255 of the revive; else 0
} CoopDownedStatus;

// The sender holds (or let go of) the revive button beside a downed player on the sender's screen; the downed player's game decides.
typedef struct {
    uint8_t player_number;  // the reviver: 0 when we send
    uint8_t target;         // 1 to COOP_DOWNED_MAX_PLAYERS, not the reviver
    int holding;
} CoopDownedRevive;

// Whether a status is one a receiver would accept, as their codec has it, with `self` our own member number (0: not known): a
// player number of 0 (ours, as sent) or another member's (not ours); a state of up, downed or out; time left only while downed and
// within COOP_DOWNED_MAX_LEFT_TENTHS; a reviver only while downed, a member and not the player; progress only with a reviver.
int coop_downed_status_valid(const CoopDownedStatus *status, uint8_t self);
// The same for a revive: the reviver a member (0 as sent) and not us, a target a member who is not the reviver, `holding` 0 or 1.
int coop_downed_revive_valid(const CoopDownedRevive *revive, uint8_t self);

// --- The downed player's side ---

#define COOP_DOWNED_REVIVE_REACH_M 2.5f   // level distance, feet to feet
#define COOP_DOWNED_REVIVE_HIGH_M 2.0f    // height apart at most
// The downed game sees the reviver through its puppet, a little late: it takes a hold from this much further than the reviver's
// own game asks.
#define COOP_DOWNED_REVIVE_SLACK 1.3f
// The reviver's own game keeps the one it is at a little past the reach, so standing on its edge does not flicker.
#define COOP_DOWNED_KEEP_SLACK 1.2f
enum {
    COOP_DOWNED_HOLD_SEND_US = 200000,        // a held revive is sent this often
    COOP_DOWNED_HOLD_LIVE_US = 700000,        // and counts this long after its last message
    COOP_DOWNED_WIPE_GRACE_US = 3000000,      // nobody up this long: out
    COOP_DOWNED_MERCY_US = 2000000,           // shielded this long after a revive
    COOP_DOWNED_MAX_STEP_US = 250000,         // a frame counts as at most this (a hitch, a load)
    COOP_DOWNED_OUT_AGAIN_US = 500000,        // out and still alive: the life is written again
    // Downed with no Link this long (not a load: back on the title screen): up again without a word, as the save that is loaded
    // next decides the life.
    COOP_DOWNED_GONE_US = 20000000,
    COOP_DOWNED_STATE_SEND_US = 500000,       // a status while downed, with nobody reviving
    COOP_DOWNED_STATE_SEND_REVIVING_US = 100000,   // and while the ring fills
    // Up at no life with the life guard off (the last one standing, or a pit): out only when the Link is gone (the game over screen,
    // a reload) or the life stays 0 this long, so a fairy in a bottle that reads 0 while it revives him never ends the others' game.
    // Their number, "to be measured" there (a fallback only: the game over screen is the sign); here too: not measured.
    COOP_DOWNED_DYING_US = 8000000,
};

// Another player as presence and their status show them.
typedef struct {
    uint8_t number;
    uint8_t state;                 // a CoopDownedState; any other value is not up
    int in_game;                   // has a Link in a map now (not on the title screen, not loading)
    // A scene load of a Link that exists (a door, a loading zone, a teleport, however long it takes; a pause too): the teammate is
    // connected and still standing for the wipe and the last stand, though not in a map. The title screen and no Link are neither
    // this nor in_game. It revives and is watched only while in_game.
    int loading;
    char scene[COOP_DOWNED_SCENE];
    int has_position;
    float position[3];             // at the feet, as our game shows them
} CoopDownedTeammate;

// Whether `at` is near enough to `self` to revive, `slack` times the reach (1.0: the reviver's own game's).
int coop_downed_in_reach(const float self[3], const float at[3], float slack);

typedef struct {
    uint64_t now_us;
    CoopDownedRules rules;
    uint8_t self;                  // our own member number (0: not known): a teammate with it is no one
    int connected;                 // in a room whose rules these are
    int guard_live;                // the life guard is live
    int lethal;                    // the life guard counted a lethal hit
    int has_life;                  // our Link's life, quarter hearts; none: no Link to read
    int32_t life;
    int has_max_life;
    int32_t max_life;
    char scene[COOP_DOWNED_SCENE];
    float position[3];
    const CoopDownedTeammate *team;
    size_t team_n;
} CoopDownedInput;

typedef enum {
    COOP_DOWNED_EVENT_WENT_DOWN,
    COOP_DOWNED_EVENT_REVIVED,     // by `by`
    COOP_DOWNED_EVENT_BLED_OUT,
    COOP_DOWNED_EVENT_WIPED,       // nobody was left standing
    COOP_DOWNED_EVENT_DIED,        // the game took the life anyway (a pit, a script)
    COOP_DOWNED_EVENT_GOT_UP,      // the rules turned the mode off
    COOP_DOWNED_EVENT_BACK,        // alive again after out (a fairy, a continue)
} CoopDownedEvent;

// A frame has at most one event (a state changes at most once in a frame).
typedef struct {
    CoopDownedState state;
    CoopDownedGuard guard;
    int has_write_life;            // set our Link's life to write_life now
    int32_t write_life;
    int has_send;                  // tell everyone (player field 0)
    CoopDownedStatus send;
    int has_event;                 // what happened in this frame, if anything
    CoopDownedEvent event;
    uint8_t by;                    // revived: who did it
    // For the screen, while downed.
    uint64_t left_us;
    uint8_t reviver;
    float progress;                // 0 to 1
} CoopDownedOutput;

// Zeroed memory is a machine that is up and has said nothing.
typedef struct {
    CoopDownedState state;
    uint64_t last_us;
    uint64_t left_us;              // downed: bleed-out time left
    uint64_t held_us;              // downed: how long the revive has been held
    uint8_t reviver;
    uint64_t alone_us;             // downed: how long nobody has been up
    uint64_t gone_since_us;        // since when there has been no Link to read; 0: there is one
    uint64_t mercy_until_us;
    uint64_t out_written_us;
    int out_seen_dead;
    uint64_t dying_since_us;       // up at no life: since when; 0: not
    uint64_t hold_us[COOP_DOWNED_MAX_PLAYERS + 1];   // last hold per player; 0 none
    int has_sent;
    CoopDownedStatus sent;
    uint64_t sent_us;
    int tell_again;
} CoopDownedMachine;

void coop_downed_machine_init(CoopDownedMachine *m);
void coop_downed_frame(CoopDownedMachine *m, const CoopDownedInput *in, CoopDownedOutput *out);
// A revive message that reached us (from the member it came from; not a number we know: nothing).
void coop_downed_hold(CoopDownedMachine *m, uint8_t from, int holding, uint64_t now_us);
// Someone joined, or we are connected again: our state is told once more (only a state other than up is news to them).
void coop_downed_tell_again(CoopDownedMachine *m);
CoopDownedState coop_downed_now(const CoopDownedMachine *m);

// --- The other players' states (statuses), for the screen and the reviver ---

typedef struct {
    int present;
    CoopDownedStatus status;
    uint64_t at_us;
} CoopDownedEntry;

typedef struct {
    uint8_t self;                  // our own member number: a status that says it is ours is nobody's
    CoopDownedEntry entries[COOP_DOWNED_MAX_PLAYERS + 1];
} CoopDownedRoster;

void coop_downed_roster_init(CoopDownedRoster *r, uint8_t self);
// A status that reached us, from the member it names. 1 when it was kept; 0 when it is not one a receiver accepts
// (coop_downed_status_valid), names no member or names us: the roster is as it was.
int coop_downed_roster_set(CoopDownedRoster *r, const CoopDownedStatus *status, uint64_t now_us);
void coop_downed_roster_left(CoopDownedRoster *r, uint8_t number);
void coop_downed_roster_clear(CoopDownedRoster *r);
CoopDownedState coop_downed_roster_state_of(const CoopDownedRoster *r, uint8_t number);
// A downed player's entry (1 and *out); none for anyone else.
int coop_downed_roster_downed(const CoopDownedRoster *r, uint8_t number, CoopDownedEntry *out);
// Bleed-out time left now: what they said, less the time since (it stands still while someone revives them).
uint64_t coop_downed_roster_left_us(const CoopDownedEntry *entry, uint64_t now_us);

// --- The reviver's side ---

typedef struct {
    uint8_t number;
    char scene[COOP_DOWNED_SCENE];
    float position[3];
} CoopDownedFallen;

typedef struct {
    uint8_t target;
    int holding;
    uint64_t sent_us;
} CoopDownedReviver;

typedef struct {
    int has_send;
    CoopDownedRevive send;         // player field 0
    uint8_t target;                // the downed player in reach; 0 none
    int holding;
} CoopDownedReviverOut;

void coop_downed_reviver_reset(CoopDownedReviver *r);
// Each frame. `able`: we are up, have a Link, no event has control and the mode is on. `button`: the revive button is held.
// `scene` is none (NULL or empty) when we are in no map; `self` is our member number (never the target).
void coop_downed_reviver_frame(CoopDownedReviver *r, uint64_t now_us, int able, int button, const float self_position[3],
                               const char *scene, uint8_t self, const CoopDownedFallen *fallen, size_t fallen_n,
                               CoopDownedReviverOut *out);
// Whether the revive button is ours and not the game's now (a downed player is in reach): Link must not roll away from them.
int coop_downed_reviver_takes_button(const CoopDownedReviver *r);

// --- The pad ---

// Switch pad bits (nn::hid::NpadButton) the rules name.
#define COOP_DOWNED_PAD_A (1ull << 0)
#define COOP_DOWNED_PAD_PLUS (1ull << 10)
#define COOP_DOWNED_PAD_MINUS (1ull << 11)
#define COOP_DOWNED_PAD_STICK_L_DIRS (0xFull << 16)   // the left stick as four buttons
#define COOP_DOWNED_PAD_STICK_R_DIRS (0xFull << 20)

typedef struct {
    uint64_t buttons;
    int32_t stick[4];   // left x, y, right x, y
} CoopDownedPad;

// How far a downed Link's stick reaches: a slow walk under the crawl.
#define COOP_DOWNED_CRAWL_STICK_PERCENT 30

// What the game gets from a downed player: the pause buttons, the camera, and the left stick held to a slow walk. No items, no
// sword, no roll.
CoopDownedPad coop_downed_downed_pad(const CoopDownedPad *in);
// What it gets from a player beside a downed one: everything but A.
CoopDownedPad coop_downed_reviver_pad(const CoopDownedPad *in);

// --- What the screen shows ---

// "0:45", "1:02": rounds up, so 0:00 is only at the end. Returns the length of the text (snprintf's).
int coop_downed_clock(uint64_t left_us, char *out, size_t cap);
