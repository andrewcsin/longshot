/* (longshot) Where Link is: one line a person can paste, the log carries (place:) and the Insert menu's Bug report gives as
   "Where in the game" (host/oot_place.c, docs/dev/developing.md "Where Link is"). */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* What is read of where Link is (hos_oot_place_read, host/oot_state_tap.c) */
typedef struct HosPlace {
    char map[64];        /* Sequence_CurrentBanc: the scene's name as the game spells it */
    int age;             /* 1 the child, 0 the adult, -1 not known */
    int have_pos;
    float pos[3];        /* x, y, z: Link's position, what the control bridge's status.game calls pos (metres) */
    int have_facing;
    float facing;        /* degrees in [-180, 180): 0 toward +z, 90 toward +x (the bridge's facing) */
    int have_camera;     /* the gameplay camera's yaw and pitch are both read (the view is readable and looks neither straight up nor down) */
    float camera_yaw;    /* degrees in [-180, 180): 0 toward +z, 90 toward +x (the bridge's camera) */
    float camera_pitch;  /* degrees: 0 level, positive looking down (the bridge's camera_pitch) */
    int clock_s;         /* the game's clock, seconds of the day (0 to 86399); -1 not known */
} HosPlace;

/* A line is at most this many bytes with its end: the map's 63 and every part at its widest (166 bytes; see oot_place.c) */
#define HOS_PLACE_LINE 176
/* Link's place is read at most twice a second; written into the log when the map or the age changed (and again 2 s later when
   Link's place then says something else), else after 5 s and 3 units */
#define HOS_PLACE_SAMPLE_NS 500000000LL
#define HOS_PLACE_LOG_NS 5000000000LL
#define HOS_PLACE_SETTLE_NS 2000000000LL
#define HOS_PLACE_LOG_MOVE 3.0f

/* The line: "KokiriForest_Child (child), 13:20, facing 90, camera 45 12, !pos -52.5 149.9 180.2": the map, the age, the game's clock,
   which way Link faces ("facing", whole degrees), where the gameplay camera looks ("camera" yaw and pitch, whole degrees), and last
   the live input file's "!pos X Y Z" command with Link's position, so that the line from "!pos" to its end can be pasted into that
   file. A part that was not read, or is no number, is left out with its comma (the camera needs its yaw and its pitch both, "!pos"
   the position); no map, no line (0, out ""). At most cap - 1 bytes and an end are written; the length is returned */
size_t hos_place_format(const HosPlace *p, char *out, size_t cap);
/* Whether a place is worth a line in the log after the one written last (last, at last_ns; NULL: none yet): the map or the age
   changed; or last was the arrival at a map or age (settling: the first reading of a map has Link where the load put him and the
   rotation and camera of the map before, a second after it his entry has moved him and turned him) and 2 s have passed since, and
   the line would now say something else (position, facing or camera; the clock does not count); or 5 s have passed and Link is
   3 units from where that line put him */
int hos_place_worth_logging(const HosPlace *last, int64_t last_ns, int settling, const HosPlace *now, int64_t now_ns);
/* Whether a place is to be read now (at most twice a second: the caller reads one when this says 1). Link's update only */
int hos_place_due(int64_t now_ns);
/* A place read at now_ns: kept for hos_oot_place_line, written into the log when it is worth a line. Link's update only, one at a time */
void hos_place_note(const HosPlace *p, int64_t now_ns);
/* Whether a save is loaded (host/hos_main.c oot_inventory_refresh, twice a second while Link is updated): back at the title or the
   file select the place read before is not where anything is. It is forgotten (hos_oot_place_line says none: the Bug report takes the
   log's last place: line), and none is noted until a save is loaded again, whose first place is written whatever the last was */
void hos_place_loaded(int loaded);
/* (MkwVkHost.place, for the Insert menu's Bug report; any thread) The place read last as its line, cut to cap bytes with an end,
   and how many ms ago it was read: 1. 0 and "" when none was read in this run */
int hos_oot_place_line(char *out, int cap, int64_t *age_ms);
/* (host/oot_state_tap.c; Link's update only, with the actor hos_oot_lift_player is given) 1 with the place read, 0 when there
   is no map or one is loading (then the map's name and Link's position are not of one map) */
int hos_oot_place_read(uint64_t actor, HosPlace *out);
