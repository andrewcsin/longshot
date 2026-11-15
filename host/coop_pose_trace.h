// Co-op's dense pose trace: a test switch (HOS_COOP_POSE_TRACE=<file>) that writes, every update of this game's Link, where Link
// is, where each shown member's body is drawn (and the poses that place was worked out from), and every position message sent
// and received, to one bounded binary file. It measures how smoothly the other players' bodies move (the coop-play runner's jank
// detector reads it) and is nothing else: it changes no decision of the game, sends nothing and reads nothing the game does
// not already read for the bodies.
//
// Off (the default) a game does nothing for it: no file, no buffer touched, and a caller's whole cost is the one test of
// t->armed. Armed with a file name, still nothing is made until the first coop_pose_trace_begin, which the adapter calls at the
// first update that is in active play with co-op on, so a game with co-op off, or sitting at the title screen, never makes
// the file. The file is bounded (COOP_POSE_TRACE_MAX_BYTES unless the caller gives another): on reaching it a STAT and a TRUNC
// record are written, the file is closed and the trace disarms itself.
//
// Single threaded: every call comes from the one thread that updates Link (host/oot_coop_players.c holds its game lock); the
// co-op thread's received messages reach it through the adapter's own queue. All times are the caller's clock in ms (co-op's
// coop_now_ms, the one the interpolation reads).
//
// File: a 32-byte header (CPTR, u16 version, u16 header length, u64 clock reading at open in ms, u64 unix seconds at open, u64
// size bound), then records each a type byte and a fixed little-endian body (tests/test_coop_pose_trace.py lists them: the
// reader in the coop-play runner, cppose.py, and that test read the same layout). Map and animation-node names are written once
// (a STR record) and referred to by a 16-bit number.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "coop_players.h"
#include "coop_proto.h"

enum {
    COOP_POSE_TRACE_VERSION = 1,
    COOP_POSE_TRACE_HEADER = 32,
    COOP_POSE_TRACE_BUF = 1 << 16,      // bytes buffered before a write
    COOP_POSE_TRACE_NAMES = 255,        // distinct map and node names kept; later ones are written as COOP_POSE_TRACE_OTHER
    COOP_POSE_TRACE_OTHER = 0xffff,
    COOP_POSE_TRACE_FLUSH_MS = 1000,    // a trace that is being written reaches the file at least this often
    COOP_POSE_TRACE_WAS_VALID = 16,     // DRAWN flags: the actor's own position before the placement was read
};
#define COOP_POSE_TRACE_MAX_BYTES (48u << 20)
#define COOP_POSE_TRACE_DEFAULT_FILE "coop_pose_trace.bin"   // for a switch that names no file ("1", "on", "true", "yes")

enum { CPT_STR = 1, CPT_SELF, CPT_LOCAL, CPT_SENT, CPT_RX, CPT_DRAWN, CPT_STAT, CPT_TRUNC };
enum { COOP_POSE_TRACE_RUNNING = 0, COOP_POSE_TRACE_FULL, COOP_POSE_TRACE_OPEN_FAILED, COOP_POSE_TRACE_WRITE_FAILED };

typedef struct {
    int member;
    uint8_t held;            // 1: nothing was placed this update (the body stays where it was)
    uint8_t plays;           // bit i: slot i is played on the body (the actor's animation set has that node)
    CoopPos at;              // the place and animation applied: position, facing, slots (node, frame), area
    float was[3];            // where the game had the actor before this placement
    uint8_t was_valid;
    CoopPlaceInfo info;      // the poses it was worked out from
} CoopPoseDrawn;

typedef struct {
    int armed;               // set by _arm for a file name, cleared when the trace stops: callers test this and nothing else
    int state;               // 0 not begun, 1 open
    int stop;                // why it stopped (COOP_POSE_TRACE_*), when it did
    char path[512];
    FILE *f;
    uint64_t max_bytes, written, records, dropped, flushed_ms;
    uint32_t seq;            // the update's number: LOCAL counts it, the DRAWN records of that update carry it
    uint16_t nnames;
    struct { uint8_t kind; char text[COOP_POS_TEXT + 1]; } names[COOP_POSE_TRACE_NAMES];
    size_t used;
    uint8_t buf[COOP_POSE_TRACE_BUF];
} CoopPoseTrace;

// value is the switch's text: NULL, "", "0", "off", "false" or "no" arm nothing; "1", "on", "true" or "yes" the default file
// name in the current folder; anything else is the file's path. max_bytes 0: COOP_POSE_TRACE_MAX_BYTES. Makes no file.
void coop_pose_trace_arm(CoopPoseTrace *t, const char *value, uint64_t max_bytes);
// Makes the file and writes the header (now_ms: the clock's reading). 1 when it is open (also when it already was), 0 when it
// could not be made: the trace is then off (t->stop).
int coop_pose_trace_begin(CoopPoseTrace *t, uint64_t now_ms);
// Each of these does nothing unless the trace is open.
void coop_pose_trace_self(CoopPoseTrace *t, uint64_t now_ms, int member, int members);      // this player's member id and the room's size
void coop_pose_trace_local(CoopPoseTrace *t, uint64_t now_ms, const CoopPos *me);          // Link's own pose this update (starts a new update)
void coop_pose_trace_sent(CoopPoseTrace *t, uint64_t now_ms, const CoopPos *me);           // a POS this game sent (me: with its pseq and stamp)
void coop_pose_trace_rx(CoopPoseTrace *t, uint64_t now_ms, int from, int taken, const CoopPos *p);   // a POS received, taken or not
void coop_pose_trace_drawn(CoopPoseTrace *t, uint64_t now_ms, const CoopPoseDrawn *d);     // a member's body this update
// Writes what is buffered, and a STAT record. Also done by every call that finds COOP_POSE_TRACE_FLUSH_MS gone since the last.
void coop_pose_trace_flush(CoopPoseTrace *t, uint64_t now_ms);
void coop_pose_trace_close(CoopPoseTrace *t);                                              // flush, close the file, disarm
