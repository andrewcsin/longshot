// SPDX-License-Identifier: GPL-3.0-or-later
//
// Co-op's down but not out, the room's side, with no game, no socket and no clock in it (host/coop_downed.h is the engine it drives; the
// game side is host/oot_coop_downed.c). One CoopDownedRoom is one game's part of a room: the machine, what the others said (a roster
// of statuses and threats), the reviver, the threat teller and the life guard the game's Life step asks. It reads the maker's signed
// rules, takes a message of kind 23 only from the member the session names and only as a receiver would, and turns one frame of what
// the game gives it into what the game has to do: a life to write, messages to send, the pad to apply, what the screen shows, and the
// moves and the camera of a spectator.
//
// The game's hooks of the engine (CoopDownedGame) are answered here from the frame's input and recorded in its output, so the game
// side asks for a move in one frame and gives its answer in a later one (`moved`).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "coop_downed.h"
#include "coop_proto.h"
#include "coop_state.h"

// The numbers of the registry (docs/coop.md, "Reserved numbers"): 56 the mode (0 or absent off, only 1 on), 58 the bleed-out seconds, 59 the
// revive hold in tenths of a second, 61 spectating (0 or absent: a bled-out player is out), 62 the quarter hearts a revive gives.
enum {
    COOP_DOWNED_RULE_MODE = COOP_RULE_DOWNED, COOP_DOWNED_RULE_BLEED = COOP_RULE_DOWNED_BLEED, COOP_DOWNED_RULE_HOLD = COOP_RULE_DOWNED_HOLD,
    COOP_DOWNED_RULE_SPECTATE = COOP_RULE_DOWNED_SPECTATE, COOP_DOWNED_RULE_HEARTS = COOP_RULE_DOWNED_HEARTS
};

// The rules a room's offer signs: a value the offer does not carry is absent, so it is off or the default (coop_downed_rules).
CoopDownedRules coop_downed_room_rules(const CoopRules *rules);

// What the pad gives the game now.
typedef enum {
    COOP_DOWNED_PADMODE_GAME,       // as the player holds it
    COOP_DOWNED_PADMODE_DOWNED,     // crawling: coop_downed_downed_pad
    COOP_DOWNED_PADMODE_REVIVER,    // beside a downed player: everything but A (the hold is A)
    COOP_DOWNED_PADMODE_SPECTATOR,  // watching: coop_downed_spectator_pad
} CoopDownedPadMode;

// Another member as the game's presence shows it (host/coop_players.h): in a map, or loading and for how long, where.
typedef struct {
    uint8_t number;
    int in_game, loading;
    uint64_t loading_us;
    char scene[COOP_DOWNED_SCENE];
    int has_position;
    float position[3];
} CoopDownedMember;

enum { COOP_DOWNED_SENDS = 3 };   // a status, a revive and a threat: the most a frame says
// A message of kind 23 to send: to member `to`, or to every member (0).
typedef struct {
    uint8_t to;
    uint8_t bytes[COOP_DOWNED_WIRE_MAX];
    size_t n;
} CoopDownedSend;

typedef struct {
    CoopDownedMachine machine;
    CoopDownedRoster roster;
    CoopDownedReviver reviver;
    CoopDownedThreatTeller teller;
    CoopDownedLifeGuard guard;
    uint8_t self;
} CoopDownedRoom;

typedef struct {
    uint64_t now_us;
    uint8_t self;                 // our member number (0: not in a room)
    int connected;                // in a room this player accepted, its rules heard and signed
    CoopDownedRules rules;
    int guard_live;               // the game's Life step asks the guard (it is bound); the guard stays off while it is not
    int has_life;                 // our Link's life, quarter hearts; none: no Link to read
    int32_t life;
    int has_max_life;
    int32_t max_life;
    char scene[COOP_DOWNED_SCENE];
    float position[3];
    int button;                   // A as the player holds it
    int able;                     // the game is played, no event has control
    int enemy_near;               // an enemy of the game, alive, is near our Link
    CoopDownedMoved moved;        // how the move asked in an earlier frame went (none: no answer yet)
    int move_beside_takes;        // the game takes a move beside a member now (it would refuse at once otherwise)
    int move_entrance_takes;
    const CoopDownedMember *members;
    size_t members_n;
} CoopDownedRoomIn;

typedef struct {
    CoopDownedOutput frame;       // the machine's, for the screen (state, left_us, reviver, progress, watching, offset)
    int has_write_life;           // set our Link's life to write_life now
    int32_t write_life;
    CoopDownedSend send[COOP_DOWNED_SENDS];
    size_t n_send;
    CoopDownedPadMode pad;
    uint8_t revive_target;        // we stand beside this downed member and the revive button is ours (0: none)
    int revive_holding;
    uint8_t move_beside;          // spectating, coming back: move our Link beside this member (0 none)
    int move_entrance;            // else to the entrance of our own map
    int camera_calls;             // the camera was told this frame: watching, here, offset
    uint8_t camera_watching;
    int camera_here;
    float camera_offset[3];
} CoopDownedRoomOut;

// A new room, or the room left: the machine is up and says nothing, nobody is down or watching, the guard is off (plain zero: a zeroed room is one).
void coop_downed_room_reset(CoopDownedRoom *r);
// A message of kind 23 from member `from` (the session's word for who sent it, never the bytes'), `now_us` on the frame's clock. One that is not
// well formed, is from nobody or ourselves, or means nothing to us (a revive for another player) is dropped.
void coop_downed_room_receive(CoopDownedRoom *r, uint8_t from, const uint8_t *bytes, size_t n, uint64_t now_us);
// A member left: its state and threat are forgotten.
void coop_downed_room_left(CoopDownedRoom *r, uint8_t member);
// Someone joined, or we are connected again: our state is told once more.
void coop_downed_room_joined(CoopDownedRoom *r);
// What a member last said of itself, for the room list and the screen: its state (0 up), and when it lies down the bleed-out time left (the game's own count
// from its last status, which a reviver stops), who is reviving it and how far the ring is; whether an enemy near it is told (and not stale). 1 when its state is
// not up.
typedef struct {
    uint8_t state;
    uint64_t left_us;
    uint8_t reviver, progress;
    int enemy_near;
} CoopDownedView;
int coop_downed_room_view(const CoopDownedRoom *r, uint8_t number, uint64_t now_us, CoopDownedView *out);
// The guard the game's Life step asks for our own Link (any game thread).
CoopDownedLifeGuard *coop_downed_room_guard(CoopDownedRoom *r);
// One frame, on the game's thread.
void coop_downed_room_frame(CoopDownedRoom *r, const CoopDownedRoomIn *in, CoopDownedRoomOut *out);
// The pad as the game gets it, by the mode the last frame chose.
CoopDownedPad coop_downed_room_pad(CoopDownedPadMode mode, const CoopDownedPad *in);
