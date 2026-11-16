// SPDX-License-Identifier: GPL-3.0-or-later
//
// Co-op's shared day and night, the game-free part: what a game keeps of its own clock and of the clocks the other members of
// its room send (kind 13, below), and when it moves its own clock to another's. No game, no socket and no lock here:
// host/oot_coop_clock.c reads the game's clock, sends and receives through the session and sets the clock through the
// game's own routine; this file decides what is sent, what is taken and what is set. The caller holds its lock.
//
// Adapted from daurosk/oot-remake-multiplayer 866b2b86, lichii/hook/coop_time_sync.h and coop_time_sync.cpp
// (SPDX-License-Identifier: GPL-3.0-or-later), translated to C: the guards (a clock must be seen to run for two seconds before it
// may lead or be set, no set while an event plays, quiet for three seconds after a set of this game's own and for five after a
// load, stop after a set that did not take) and their numbers. Their host, their hourly set, their nudge of the seconds word and
// their acceptance of any sender's time are not taken; docs/coop.md, "Shared day and night", says what replaces them.
//
// The rule (docs/coop.md, section "Shared day and night"; reports/SharedClock.md, option (b)):
//  - A game keeps an unwrapped total T of the game seconds its clock has moved forward since the layer started: a reading that
//    is ahead of the last one adds the distance (the day word is kept mod 8, so a reading of day 0 after day 7 is a day on, and a
//    set to an earlier hour that the game counts a day for adds what running across midnight would have added). A step of more
//    than 36 hours in one reading is no clock: it is counted and never added. A load or a map change is a break in the readings,
//    not a step. A game's own song or bed is a big forward step, so it raises T.
//  - It sends T, the time of day and the day, whether its clock is running and whether an event plays, and its map, about once a
//    second and at once after a big step or a change; only to members this player accepted, only when the maker signed the rule
//    with 1 and the player did not opt out.
//  - It follows only accepted members in the same map, heard within 3 seconds, whose clock is running (their total grew between
//    their last two messages) and who are in no event, and only when its own clock has been seen to run for 2 seconds, no event
//    plays here, nothing was loaded or changed in the last 5 seconds, and no set was made in the last 5.
//  - The furthest ahead wins: when the highest total among those members, carried on at 120 game seconds a second by the age of
//    its message, is more than 600 game seconds (5 real seconds) above this game's, this game sets its clock to that member's time
//    of day, carried on the same way. Nobody is ever set backward; a game that is ahead is never touched. A set that is seen to
//    take (the clock moved by what was asked within 3 seconds) makes this game's total the member's (adopted, never added: two
//    games whose totals started apart would otherwise pass a day between them); one that did not take is counted and never tried
//    again until the next load. When the two times of day already agree to 600 seconds, the total is adopted without a set.
//  - The join. The totals only say who has lived longer: two games that start together have totals within the five seconds of each
//    other whatever their skies, and the rule above would leave their skies half a day apart. So the first time this game meets a
//    member that counts (same map, running, no event, under the same guards as a set) after the layer was switched on, once, it
//    decides who the room's hour is: the highest total among this game and the members that count, totals within COOP_CLOCK_THRESHOLD_S
//    of the highest being equal, and among equals the room's maker (else the lowest member id; this game is id 0 when it does not
//    know its own). If that is another member, this game sets its clock to that member's time of day the shortest way FORWARD (at most
//    24 game hours), whatever the totals say; the total after the set is the member's or this game's own, whichever is higher, so a
//    set never lowers it and no member is set back by it. If it is this game, nothing is set (the others follow it, by the rule
//    above or by their own join). Afterwards only the rule above applies. A game that is ahead or equal and the maker, off, in an
//    event, loading, or alone, never sets at a join; one that is not asked until it can be.
//  - A total that grew faster than any clock can between two messages of one member, and is above everything else this game knows,
//    is refused and counted. A message with an older counter than the last taken from the member in that session is dropped.
//
// Cutscene-fixed hours (the opening's, a field's, the Door of Time's) move the clock by an event's own set like a song does, so
// they spread the same way: nothing separates them from a song in v1.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "coop_proto.h"
#include "coop_state.h"

// The wire. Kind 13 (coop_proto.h names it COOP_K_CLOCK) and rule 57 (coop_state.h, COOP_RULE_CLOCK; 0 off, 1 same map) are the
// numbers the registry reserves for this layer; the first four lines below are the layer's own names for them.
enum { COOP_CLOCK_KIND = 13, COOP_CLOCK_RULE = 57 };
// The bytes after the kind, little endian: u8 version (COOP_CLOCK_VERSION), u8 flags, u32 seq (the sender's counter: one more for
// each message, never reset while the game runs), u64 total (game seconds), u32 time of day (0 to 86399), u8 day (0 to 7), u8 map
// length (1 to COOP_POS_TEXT), the map's name (printable ASCII: the text POS carries). A parser takes exactly its version and
// refuses any flag it does not know and any length that is not exact.
enum { COOP_CLOCK_VERSION = 1, COOP_CLOCK_HEAD = 20 };
enum { COOP_CLOCK_RUNNING = 1, COOP_CLOCK_EVENT = 2, COOP_CLOCK_FLAGS = 3 };
enum { COOP_CLOCK_DAY_S = 86400, COOP_CLOCK_DAYS = 8, COOP_CLOCK_RATE = 120 };   // game seconds in a day; the day word's modulus; game s per real s

// The numbers (ms and game seconds).
enum {
    COOP_CLOCK_SEND_MS = 1000,        // a message about every second
    COOP_CLOCK_SEND_GAP_MS = 200,     // and not two within this, whatever changed
    COOP_CLOCK_FRESH_MS = 3000,       // a member heard longer ago than this is nobody; the age a message is carried on by is at most this
    COOP_CLOCK_RUNNING_MS = 2000,     // the clock must be seen to move for this long before it may lead or be set
    COOP_CLOCK_STAND_MS = 1000,       // no forward step for this long: the clock stands
    COOP_CLOCK_QUIET_LOAD_MS = 5000,  // after a load or a map change: nothing sent, nothing set
    COOP_CLOCK_QUIET_SET_MS = 3000,   // after a set of this game's own: nothing sent
    COOP_CLOCK_SET_EVERY_MS = 5000,   // at most one set in this time
    COOP_CLOCK_VERIFY_MS = 3000,      // a set must be seen to take within this time
    COOP_CLOCK_THRESHOLD_S = 600,     // ten game minutes, five real seconds: a lead of less is the same sky
    COOP_CLOCK_JUMP_MAX_S = 129600,   // 36 game hours: the most one step, or one member's total between two messages besides its own flow
    COOP_CLOCK_SLACK_MS = 2000        // what a message may be late or early against the one before it, when the growth of a total is judged
};

typedef struct {
    uint8_t flags;
    uint32_t seq;
    uint64_t total;
    uint32_t sec;      // time of day, seconds since midnight
    uint8_t day;       // 0 to 7
    char area[COOP_POS_TEXT + 1];
} CoopClockMsg;
size_t coop_clock_pack(uint8_t *out, size_t cap, const CoopClockMsg *m);   // 0 when it does not fit or m is not a message
int coop_clock_parse(const uint8_t *p, size_t n, CoopClockMsg *m);        // 1 when p is exactly one message

// 1 when the maker signed rule 57 with 1 in rules: absent (and 0, and any other value) is off.
int coop_clock_rule_on(const CoopRules *rules);

// What one member's last message left.
typedef struct {
    int any;                     // a message was taken in this session
    uint64_t session, recv_ms;   // the session it came in and when it was taken
    uint64_t total;              // its total at that time
    uint64_t prev_total, prev_recv_ms;
    uint64_t grew_ms;            // when its total last went up
    uint32_t sec;
    uint8_t flags, day, advanced, plausible;   // advanced: the total went up between the last two messages
    CoopPosSeen seen;            // the member's counter
    char area[COOP_POS_TEXT + 1];
} CoopClockPeer;

typedef struct {
    unsigned taken, replayed, bad, refused;      // messages taken, dropped as older than the last, not messages, refused as implausible
    unsigned local_refused;                      // steps of this game's own clock of more than 36 hours (never added)
    unsigned jumps;                              // forward steps of more than 600 seconds that were this game's own (a song, a bed, an event)
    unsigned sets, aligned, denied, failed;      // sets that took, totals adopted without a set, sets the game refused, sets that did not take
} CoopClockStats;

typedef struct {
    int on;                                      // the layer is on: signed rule, own consent, no opt-out
    // this game's own clock
    uint64_t total;
    int have;                                    // a reading was kept (last_sec, last_day)
    uint32_t last_sec, last_day;
    uint32_t sec, day;                           // the newest reading
    int playing, event;
    uint64_t now_ms;
    uint64_t running_since, last_step_ms;        // the clock moved forward on every look since running_since (0: not running)
    uint64_t quiet_until;                        // after a load or a map change
    uint64_t quiet_set_until;                    // after a set of this game's own
    uint64_t last_issue_ms;
    int issued_once;
    int stopped;                                 // a set did not take: no more tries until the next load
    int joined;                                  // the join was decided (below): once for each time the layer is switched on
    int self_id, maker_id;                       // this game's member id and the room's maker's (0 unknown): who the room's hour is among equal totals
    char area[COOP_POS_TEXT + 1];
    // a set under way
    int pending;
    uint64_t pending_ms, pending_total;          // when it was made; the member's total carried on to then
    uint32_t pending_sec, pending_day, pending_fwd;
    // sending
    uint32_t seq;
    int sent_any;
    uint64_t sent_ms;
    uint64_t sent_total;
    uint8_t sent_flags;
    char sent_area[COOP_POS_TEXT + 1];
    int jumped;                                  // a big forward step is not yet sent
    // the others, by member id
    CoopClockPeer peer[COOP_MAX_MEMBERS + 1];
    CoopClockStats st;
} CoopClock;

// Starts the layer over: nothing kept, the counter of the messages sent too. Once, at start-up.
void coop_clock_init(CoopClock *c);
// Switches the layer on or off. Off drops everything it kept (the others' messages, the total, the quiet times), but not the counter
// of the messages it sent, so a receiver does not take a message again after the layer was on once before; a layer that is off sends
// nothing and takes nothing. On starts a total of 0: a game that has just started never leads a group.
void coop_clock_set_enabled(CoopClock *c, int on);
// This game's member id and the room's maker's (1 to 8; 0 when not known), for the join: kept when the layer is switched on or off. The caller says it
// whenever the room's view changes, before coop_clock_poll.
void coop_clock_room(CoopClock *c, int self_id, int maker_id);

// This game's clock as it reads now, from the game's update (any rate; every call is a reading).
//   valid: the clock was read (seconds and day in range); playing: a save is being played (no load, no change of map, the
//   game's clock running as far as the game's own gate knows); event: a cutscene or a conversation plays; area: the map's name
//   ("" when unknown). Not playing, or no valid reading: the next reading starts again (a break, not a step) and the next sends
//   and sets wait COOP_CLOCK_QUIET_LOAD_MS. A load or a change of map is such a break; so is a pause.
typedef struct {
    uint64_t now_ms;
    int valid, playing, event;
    uint32_t sec, day;
    const char *area;
} CoopClockLook;
void coop_clock_look(CoopClock *c, const CoopClockLook *look);

// A message of member from (1 to 8) that came in the session session: 1 when taken. 0 and the reason: the layer is off (COOP_CLOCK_OFF),
// not a message (COOP_CLOCK_BAD), no member, or older than the last taken from it (COOP_CLOCK_REPLAY), or taken as an implausible total
// (COOP_CLOCK_REFUSED: kept as the member's newest, but it never leads).
enum { COOP_CLOCK_TAKEN = 1, COOP_CLOCK_OFF = 0, COOP_CLOCK_BAD = -1, COOP_CLOCK_REPLAY = -2, COOP_CLOCK_REFUSED = -3 };
int coop_clock_receive(CoopClock *c, int from, uint64_t session, uint64_t now_ms, const uint8_t *bytes, size_t n);

// This game's message into out, its length, or 0 when none is due: the layer is off, no reading, not playing, in the quiet time, a
// set under way, no map, or it is not yet time (one a second; at once, but not within COOP_CLOCK_SEND_GAP_MS of the last, after a big
// forward step of the clock or a change of the flags or the map).
size_t coop_clock_outgoing(CoopClock *c, uint64_t now_ms, uint8_t *out, size_t cap);

// What to do about the others now. accepted: bit id set for a member this player accepted (a member that is not has everything kept
// of it dropped). Returns 1 and fills set when this game's clock is to be set now; 0 when nothing is to be done (a total adopted
// without a set is done inside, and counted). The caller then tells whether the game took the request: coop_clock_issued (the clock
// was asked to move: its readings must now show it), coop_clock_denied (the game refused, or the permission was gone: nothing was
// set; the next try waits as for a set).
typedef struct {
    uint32_t sec;           // the time of day to set the clock to, 0 to 86399
    int member;
    uint64_t session;
    uint64_t total;         // the member's total carried on: what this game adopts when the set takes
    uint32_t from_sec, from_day, forward;   // this game's reading now; how far forward the set moves the clock (a day counted when sec is earlier)
} CoopClockSet;
int coop_clock_poll(CoopClock *c, uint64_t now_ms, uint32_t accepted, CoopClockSet *set);
void coop_clock_issued(CoopClock *c, uint64_t now_ms, const CoopClockSet *set);
void coop_clock_denied(CoopClock *c, uint64_t now_ms);

// The member this game follows now, 0 when none, with how far ahead (game seconds) its carried total is: for the log.
int coop_clock_leader(const CoopClock *c, uint64_t now_ms, uint32_t accepted, uint64_t *ahead);
// Whether the clock is seen to run (moved forward for COOP_CLOCK_RUNNING_MS).
int coop_clock_running(const CoopClock *c, uint64_t now_ms);
// The forward distance in game seconds from (sec0, day0) to (sec1, day1): the day words are mod 8, so it is always 0 to 8 days.
uint32_t coop_clock_forward(uint32_t sec0, uint32_t day0, uint32_t sec1, uint32_t day1);
