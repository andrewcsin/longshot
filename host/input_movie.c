/* (longshot, issue 1113) Input recordings for repeatable test runs: the glue of host/input_movie.h (what a recording is, and
   the format) to the switches, the file and the log. The places that call here are the ones where input reaches the game:
   host/nn_hid.c (each read of controller No.1, and of the motion sensors), host/mouse_native.c (the native mouse camera,
   in the player camera's update), host/oot_menu.c (the mouse in the game's menus) and host/hos_main.c (Link's update: the
   marks).

   HOS_INPUT_RECORD=<file>: writes what the game was given. HOS_INPUT_FROM=play (the default) starts at the first read of
   the game frame after Link's first update, so a load that takes more or fewer frames on another run or PC does not move
   the inputs against the game; =boot starts at the first read of the game (the title, its menus and the load are in the
   recording). The unit is the game frame, by the game clock (hos_step_probe's +0xd58: +1 a frame at the Per frame step):
   the game reads controller No.1 from its job graphs, twice in most frames, once or three times in some, while Link's
   update runs on another worker. An input that changed between a frame's two reads reached Link or not as the race went,
   so replays given the same reads left the recording at the first stick change (2026-11-18: the same update, 1348, in
   every pair of runs). So a frame has one pad: recording, its first read takes the input and its later reads are given
   the same; a replay gives every read of frame n the recording's pad of frame n. The reads each frame had are written
   down (frames lines) for a look, not used.
   HOS_INPUT_PLAY=<file>: gives the game the recording from the same point (the header's "from"), and nothing of the player's
   devices, the script or the bridge until it ends; then the game's input is the player's again. Each of Link's updates is
   held to the recording's marks: the first that differs is logged with the frame and how far apart, and the end says how
   many did. Both set: the replay is recorded too (to HOS_INPUT_RECORD): its own marks, views and frames beside the
   recording's, for analysis/ or a test to set side by side (the same pads, written again). Not to the file it plays (the
   same name, a link or another spelling of it): its start would open that for writing and wipe it, so it is refused and
   the playback goes on unrecorded.
   Neither set (a player's game): every hook returns after one atomic load (movie_mode_now), and its callers read and copy
   nothing for it (hos_input_movie_active).
   HOS_INPUT_SNAP=1 (with HOS_INPUT_PLAY): where the replay leaves a fingerprint it is put back: the camera's state block
   (the view line's 14 words) at the start of its update, and Link at the mark's position through the game's own move of
   his character controller (host/hos_main.c). The input stays the recording's; everything else the game has (velocities,
   other actors, timers) is not put back, so a snapped replay follows the recording without proving that it would have.
   Every snap is counted, and the end says how many and the largest.

   A replay is exact only where the game is: the 60 cap with the Per frame game speed (HOS_REALTIME_STEP=0), the same clock
   (HOS_FIXED_TIME), the same save and the same settings. The log says at the start when the step is the wall clock's. */
#include "hos.h"
#include "input_movie.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (SRWLOCK, LONG64; on Linux host/posix's) */
#ifndef _WIN32
#include <sys/stat.h>   /* (movie_same_file) */
#endif

extern volatile LONG64 hos_present_count;          /* (host/nvn_native.c: the game's presents) */
extern volatile uint32_t hos_frame_seconds_bits;   /* (host/nn_vi.c: 0 while the step is the game's own) */
extern volatile uint64_t hos_step_probe;           /* (host/nn_vi.c: the game's step object, its +0xd58 the game clock) */
int rx_option(int id, int otherwise);              /* (host/rx_backend.c: 0, the Game speed row: 1 Real time) */
const char *hos_version(void);                     /* (host/hos_main.c) */

enum { MOVIE_OFF, MOVIE_RECORD, MOVIE_PLAY };

static SRWLOCK movie_lock = SRWLOCK_INIT;
/* (-1 until the first hook decides, then for good: written once under movie_lock (movie_decide), read without it, so a
   player's game, with neither switch set, returns from every hook before any lock, guest read or copy: movie_mode_now) */
static int movie_mode = -1;
static int movie_from_play = 1;
static int movie_started, movie_over;
static uint32_t movie_reads;    /* (controller reads since the start) */
static uint32_t movie_updates;  /* (Link's updates seen, all of them; movie_k0 the count at the start) */
static uint32_t movie_k0;
static uint32_t movie_cams, movie_gyros;   /* (the camera's updates and the motion reads since the start) */
static uint32_t movie_cams_before;         /* (the camera's updates before the start: what a start shares with another) */
static FILE *movie_file;
static MovieRun movie_run;
static MovieAt movie_cam_at, movie_gyro_at, movie_link_at;   /* (each hook's calls within the frame: the points' i) */
static MovieCamRec movie_cam_rec_state;
static MovieGyroRec movie_gyro_rec_state;
static float movie_last_pos[3];
static int movie_have_pos;
static MovieTape movie_tape;
static uint32_t movie_drifts, movie_checked, movie_menu_missed, movie_menu_given;
static double movie_last_clock = -1.0, movie_link_clock = -1.0;   /* (the game clock at the last read, at Link's first update) */
static double movie_clock0;                                       /* (at the start: frame 0) */
static int movie_by_clock;                                        /* (frames are the clock's: the Per frame step) */
static uint32_t movie_frame, movie_frame_first, movie_resyncs;    /* (the frame since the start, the read it began at) */
static MoviePad movie_frame_pad;                                  /* (the frame's pad: taken at its first read, or the recording's) */
static int64_t movie_pad_frame = -1;                              /* (the frame movie_frame_pad is for) */
static MovieFramesRec movie_frames_rec;
static MovieView movie_last_view;
static int movie_have_view;
static uint32_t movie_view_drifts, movie_view_checked, movie_input_drifts, movie_snaps_input;
static int movie_snap;                                /* (HOS_INPUT_SNAP: put the fingerprints back) */
static uint32_t movie_snaps_view, movie_snaps_link;
static float movie_snap_largest;                      /* (metres, Link's largest) */

/* the game clock (1/60 s, +1 a frame at the 60 cap's Per frame step), or -1 in a build without the step's hook */
static double movie_clock(void) {
    const uint64_t step = __atomic_load_n(&hos_step_probe, __ATOMIC_RELAXED);
    if (!step) return -1.0;
    double v;
    memcpy(&v, GP(step + 0xd58), sizeof v);
    return v;
}
static char movie_path[1024];
static int movie_rec;               /* (a recording is written: HOS_INPUT_RECORD, with or without a playback) */
static char movie_rec_path[1024];

static int movie_on(void) {   /* (started and not over: under movie_lock) */
    return movie_mode > MOVIE_OFF && movie_started && !movie_over;
}

/* (under movie_lock, started) The frame a hook runs in, by the game clock as the pads' frames are (else the pads' frame):
   from the camera's, the motion's and Link's own threads, so not the frame the last controller read began */
static uint32_t movie_hook_frame(void) {
    if (!movie_by_clock) return movie_frame;
    const double d = movie_clock() - movie_clock0;
    return d > 0 ? (uint32_t)(d + 0.5) : 0;
}

static void movie_write(const char *line, int n) {
    if (!movie_file || n <= 0) return;
    if (fwrite(line, 1, (size_t)n, movie_file) != (size_t)n || fflush(movie_file)) {
        hos_log("input: writing the recording %s failed: it stops here", movie_path);
        fclose(movie_file);
        movie_file = NULL;
    }
}

static void movie_summary(const char *how) {
    hos_log("input: playback %s at frame %u of %u: %u of %u updates of Link's apart from the recording; %u menu choices given, "
            "%u not met; %u of %u camera updates apart from it (its inputs at %u); %u frames had another count of reads", how,
            movie_frame, movie_tape.end, movie_drifts, movie_checked, movie_menu_given, movie_menu_missed, movie_view_drifts,
            movie_view_checked, movie_input_drifts, movie_resyncs);
    if (movie_snap)
        hos_log("input: HOS_INPUT_SNAP: put back the camera's inputs at %u updates, the camera at %u and Link at %u (the "
                "largest %.4f m)", movie_snaps_input, movie_snaps_view, movie_snaps_link, (double)movie_snap_largest);
}

/* (the game's close work, host/hos_relaunch.c hos_close_finish, and atexit for any other way out: ExitProcess runs no atexit
   handler of the exe's. Once: the last run written, the file closed, the playback's count said) */
void hos_input_movie_close(void) {
    AcquireSRWLockExclusive(&movie_lock);
    static int closed;
    if (closed) {
        ReleaseSRWLockExclusive(&movie_lock);
        return;
    }
    closed = 1;
    if (movie_rec && movie_file) {
        char line[256];
        MovieFrames done;
        if (movie_started && movie_reads > movie_frame_first &&   /* (the last frame, if it had reads: a replay ends at one that had none) */
            movie_frames_step(&movie_frames_rec, movie_frame, movie_frame_first, movie_reads - movie_frame_first, &done))
            movie_write(line, movie_frames_line(line, sizeof line, &done));
        if (movie_frames_rec.open) movie_write(line, movie_frames_line(line, sizeof line, &movie_frames_rec.run));
        movie_frames_rec.open = 0;
        if (movie_run.open) movie_write(line, movie_pad_line(line, sizeof line, movie_run.f, movie_run.frames, &movie_run.pad));
        movie_run.open = 0;
        if (movie_file) fclose(movie_file);
        movie_file = NULL;
        hos_log("input: recorded %u frames (%u reads), %u camera updates and %u motion reads to %s", movie_frame + 1, movie_reads,
                movie_cams, movie_gyros, movie_rec_path);
    }
    if (movie_mode == MOVIE_PLAY && movie_started && !movie_over) {
        movie_over = 1;
        movie_summary("stopped");
    }
    ReleaseSRWLockExclusive(&movie_lock);
}
static void movie_at_exit(void) { hos_input_movie_close(); }

static int movie_load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        hos_log("input: HOS_INPUT_PLAY: cannot open %s: no playback", path);
        return 0;
    }
    static char line[8192];
    unsigned n = 0;
    int ok = 1;
    while (fgets(line, sizeof line, f)) {
        n++;
        if (movie_parse_line(&movie_tape, line) < 0) {
            hos_log("input: HOS_INPUT_PLAY: line %u of %s is not %s: no playback", n, path, MOVIE_FORMAT);
            ok = 0;
            break;
        }
    }
    fclose(f);
    if (ok && !movie_tape.header) {
        hos_log("input: HOS_INPUT_PLAY: %s has no %s header: no playback", path, MOVIE_FORMAT);
        ok = 0;
    }
    if (!ok) {
        movie_tape_free(&movie_tape);
        return 0;
    }
    movie_from_play = !strcmp(movie_tape.from, "play");
    hos_log("input: playing %s: %u frames in %zu runs, %zu camera lines, %zu motion reads, %zu menu choices, %zu marks, from %s%s",
            path, movie_tape.end, movie_tape.ne, movie_tape.ncam, movie_tape.ngyro, movie_tape.nmenu, movie_tape.nm,
            movie_from_play ? "Link's first update" : "the game's first read",
            movie_tape.skipped ? " (other commands passed over)" : "");
    return 1;
}

/* Whether two paths name one file: the same name, or (a link, another spelling, a hard link) the same file on the same
   volume. A path that does not name a file yet is no other file. (Paths here are UTF-8 strings: the exe's manifest makes
   the process's code page UTF-8, so getenv, fopen and the A functions take them as they are: nx2/win_manifest.py) */
#ifdef _WIN32
static int movie_file_id(const char *path, BY_HANDLE_FILE_INFORMATION *id) {
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    const int ok = GetFileInformationByHandle(h, id) != 0;
    CloseHandle(h);
    return ok;
}
static int movie_same_file(const char *a, const char *b) {
    if (!_stricmp(a, b)) return 1;
    BY_HANDLE_FILE_INFORMATION x, y;
    return movie_file_id(a, &x) && movie_file_id(b, &y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
           x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}
#else
static int movie_same_file(const char *a, const char *b) {
    if (!strcmp(a, b)) return 1;
    struct stat x, y;
    return !stat(a, &x) && !stat(b, &y) && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
#endif

/* (once, at the first hook: what this run does, from the switches; under movie_lock) */
static void movie_decide(void) {
    const char *rec = getenv("HOS_INPUT_RECORD"), *play = getenv("HOS_INPUT_PLAY");
    int mode = MOVIE_OFF;
    if (rec && *rec) movie_rec = 1, snprintf(movie_rec_path, sizeof movie_rec_path, "%s", rec);
    if (play && *play) {
        snprintf(movie_path, sizeof movie_path, "%s", play);
        if (movie_load(play)) mode = MOVIE_PLAY;
        /* (the replay recorded to the file it plays: its start would open that with "wb" and wipe the recording. Refused,
           the playback kept: "record a replay too" names another file) */
        if (movie_rec && mode == MOVIE_PLAY && movie_same_file(rec, play)) {
            hos_log("input: HOS_INPUT_RECORD names the recording HOS_INPUT_PLAY plays (%s): the replay is not recorded, so the "
                    "recording is kept; name another file to record the replay", rec);
            movie_rec = 0;
        }
        if (movie_rec && mode == MOVIE_PLAY) hos_log("input: the replay is recorded too, to %s", rec);
        const char *snap = getenv("HOS_INPUT_SNAP");
        movie_snap = mode == MOVIE_PLAY && snap && *snap && strcmp(snap, "0");
        if (movie_snap) hos_log("input: HOS_INPUT_SNAP: the camera and Link are put back where the replay leaves the recording");
        if (mode != MOVIE_PLAY) movie_rec = 0;   /* (a playback that cannot play records nothing: it is no replay) */
    } else if (rec && *rec) {
        const char *from = getenv("HOS_INPUT_FROM");
        movie_from_play = !(from && !strcmp(from, "boot"));
        if (from && *from && strcmp(from, "boot") && strcmp(from, "play"))
            hos_log("input: HOS_INPUT_FROM=%s is neither boot nor play: from play", from);
        mode = MOVIE_RECORD;
        hos_log("input: recording to %s from %s", rec, movie_from_play ? "Link's first update" : "the game's first read");
    }
    if (mode != MOVIE_OFF) atexit(movie_at_exit);
    __atomic_store_n(&movie_mode, mode, __ATOMIC_RELEASE);   /* (last: a hook that sees it sees the rest decided) */
}

/* The run's mode, decided at the first call: after that one atomic load, so every hook of a player's game (no switch set)
   returns at once */
static int movie_mode_now(void) {
    int mode = __atomic_load_n(&movie_mode, __ATOMIC_ACQUIRE);
    if (mode >= 0) return mode;
    AcquireSRWLockExclusive(&movie_lock);
    if (movie_mode < 0) movie_decide();
    mode = movie_mode;
    ReleaseSRWLockExclusive(&movie_lock);
    return mode;
}

/* (the hooks' callers: whether to read and copy what a recording takes at all; 0 with neither switch set, or a playback
   that could not load) */
int hos_input_movie_active(void) {
    return movie_mode_now() > MOVIE_OFF;
}

/* (the start: the header, and what makes a replay differ from the run said once) */
static void movie_start(double clock) {
    movie_started = 1, movie_reads = 0, movie_k0 = movie_updates, movie_cams = movie_gyros = 0;
    const double clock_from = clock - movie_link_clock;
    const int realtime = rx_option(0, 1) != 0, timed = __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED) != 0;
    movie_clock0 = clock, movie_by_clock = clock >= 0 && !realtime && !timed;   /* (else each change of the clock a frame) */
    if (realtime || timed)
        hos_log("input: the game's step follows the wall clock here (%s): a %s will not match frame for frame; the 60 cap and "
                "HOS_REALTIME_STEP=0 make it the game's own", timed ? "a cap above 60" : "Game speed Real time",
                movie_mode == MOVIE_RECORD ? "replay of this recording" : "replay");
    const long long present = (long long)__atomic_load_n(&hos_present_count, __ATOMIC_RELAXED);
    if (movie_rec) {
        movie_file = fopen(movie_rec_path, "wb");
        if (!movie_file) hos_log("input: HOS_INPUT_RECORD: cannot write %s: no recording", movie_rec_path);
    }
    if (movie_file) {
        const char *fixed = getenv("HOS_FIXED_TIME");
        char line[512];
        const int n = snprintf(line, sizeof line, "{\"format\":\"%s\",\"fps\":60,\"start\":%lld,\"source\":\"longshot\","
                               "\"from\":\"%s\",\"build\":\"%s\",\"fixed_time\":\"%s\",\"step\":\"%s\",\"camera_before\":%u,"
                               "\"link_before\":%u,\"clock\":%.1f}\n", MOVIE_FORMAT, present, movie_from_play ? "play" : "boot",
                               hos_version(), fixed ? fixed : "", realtime || timed ? "wall clock" : "per frame", movie_cams_before,
                               movie_updates, clock);
        movie_write(line, n > 0 && (size_t)n < sizeof line ? n : 0);
    }
    hos_log("input: %s from frame 0 at present %lld, game clock %.1f (%.1f after Link's first update), after %u camera updates and "
            "%u of Link's", movie_mode == MOVIE_RECORD ? "recording" : "playback", present, clock, clock_from, movie_cams_before,
            movie_updates);
}

/* ---- the controller (nn_hid.c npad_states) ---- */

/* Before each read of controller No.1: 0 when the read is to be made (the merge runs, and recording, hos_input_movie_end
   takes its pad as the frame's); 1 when *given is the read's pad: a replay's (the recording's for this frame), or
   recording, the frame's pad taken at its first read. */
int hos_input_movie_begin(MoviePad *given) {
    if (movie_mode_now() == MOVIE_OFF) return 0;   /* (a player's game: no lock, no guest read) */
    AcquireSRWLockExclusive(&movie_lock);
    const double clock = movie_clock();
    const int clocked = clock >= 0, new_frame = !clocked || clock != movie_last_clock;   /* (no clock: each read a frame) */
    movie_last_clock = clock;
    if (movie_mode != MOVIE_OFF && !movie_started) {
        /* (a frame's first read: from play, the first frame after the one Link was first updated in) */
        if (new_frame && (!movie_from_play || (movie_updates > 0 && (!clocked || clock > movie_link_clock)))) {
            movie_start(clock);
            movie_frame = movie_frame_first = 0;
        }
    } else if (movie_on() && new_frame) {
        if (movie_rec) {   /* (the frame before ended: its reads) */
            MovieFrames done;
            char line[128];
            if (movie_frames_step(&movie_frames_rec, movie_frame, movie_frame_first, movie_reads - movie_frame_first, &done))
                movie_write(line, movie_frames_line(line, sizeof line, &done));
        }
        uint32_t had;
        if (movie_mode == MOVIE_PLAY && movie_tape_frame_reads(&movie_tape, movie_frame, &had) &&
            had != movie_reads - movie_frame_first) {
            if (!movie_resyncs)
                hos_log("input: frame %u had %u reads in the recording, %u here (each given the frame's pad)", movie_frame, had,
                        movie_reads - movie_frame_first);
            movie_resyncs++;
        }
        const double d = clock - movie_clock0;
        movie_frame = movie_by_clock ? (uint32_t)(d + 0.5) : movie_frame + 1;   /* (a frame with no read is still counted) */
        movie_frame_first = movie_reads;
    }
    int r = 0;
    if (movie_on()) {
        if (movie_mode == MOVIE_PLAY && movie_frame >= movie_tape.end) {
            movie_over = 1;   /* (this read is the player's again: the recording ended with the frame before) */
            movie_summary("over");
            hos_log("input: the player's input from here");
        } else if (movie_mode == MOVIE_PLAY) {
            if (movie_pad_frame != movie_frame) {
                movie_tape_pad(&movie_tape, movie_frame, &movie_frame_pad);
                movie_pad_frame = movie_frame;
                MovieRun ended;
                char line[256];
                if (movie_rec && movie_rec_step(&movie_run, movie_frame, &movie_frame_pad, &ended))
                    movie_write(line, movie_pad_line(line, sizeof line, ended.f, ended.frames, &ended.pad));
            }
            *given = movie_frame_pad, r = 1;
        } else if (movie_pad_frame == movie_frame) {
            *given = movie_frame_pad, r = 1;   /* (recording: a later read of the frame gets its first read's pad) */
        }
        if (!movie_over) movie_reads++;
    }
    ReleaseSRWLockExclusive(&movie_lock);
    return r;
}

/* recording: the pad a frame's first read made (after the merge), the frame's pad: recorded, and given to its later reads */
void hos_input_movie_end(const MoviePad *p) {
    if (__atomic_load_n(&movie_mode, __ATOMIC_ACQUIRE) != MOVIE_RECORD) return;   /* (decided by the read's begin) */
    AcquireSRWLockExclusive(&movie_lock);
    if (movie_on() && movie_mode == MOVIE_RECORD && movie_pad_frame != movie_frame) {
        movie_frame_pad = *p, movie_pad_frame = movie_frame;
        MovieRun ended;
        char line[256];
        if (movie_rec_step(&movie_run, movie_frame, p, &ended))
            movie_write(line, movie_pad_line(line, sizeof line, ended.f, ended.frames, &ended.pad));
    }
    ReleaseSRWLockExclusive(&movie_lock);
}

/* (whether the recording has the game's input now: the motion sensors and the menu mouse then the recording's alone) */
int hos_input_movie_playing(void) {
    return __atomic_load_n(&movie_mode, __ATOMIC_RELAXED) == MOVIE_PLAY && __atomic_load_n(&movie_started, __ATOMIC_RELAXED) &&
           !__atomic_load_n(&movie_over, __ATOMIC_RELAXED);
}

/* ---- the motion sensors (nn_hid.c GetSixAxisSensorStates) ---- */

/* each motion read: recording, h holds the live readings (newest first) and their count is returned; playing, h is
   filled with the recording's and their count returned */
int hos_input_movie_gyro(MovieMotion *h, int max, int live) {
    if (movie_mode_now() == MOVIE_OFF) return live;
    AcquireSRWLockExclusive(&movie_lock);
    if (!movie_on()) {
        ReleaseSRWLockExclusive(&movie_lock);
        return live;
    }
    const uint32_t c = movie_gyros++, fr = movie_hook_frame(), at = movie_at_step(&movie_gyro_at, fr);
    if (movie_mode == MOVIE_PLAY) live = movie_tape_gyro(&movie_tape, fr, at, h, max);
    if (movie_rec && live > 0) {
        int from;
        const int k = movie_gyro_new(&movie_gyro_rec_state, h, live, &from);
        char line[640];
        for (int i = from; i > from - k; i--) {   /* (the new ones, oldest first) */
            movie_write(line, movie_motion_line(line, sizeof line, fr, &h[i]));
            movie_gyro_rec_state.written++;
        }
        MovieGyro g = {c, fr, (uint32_t)live, movie_gyro_rec_state.written, h[0].n, at};
        movie_write(line, movie_gyro_line(line, sizeof line, &g));
    }
    ReleaseSRWLockExclusive(&movie_lock);
    return live;
}

/* ---- the native mouse camera (mouse_native.c hos_mouse_camera) ---- */

/* At each of the camera's updates, before it decides, with its state block then (block: MOVIE_VIEW_WORDS words from
   +0x178) and its inputs (MOVIE_VIEW_IN_WORDS words, NULL when their object is not there): the view, recorded, or held to
   the recording's, and with HOS_INPUT_SNAP put back where it differs, the inputs first. -1 nothing recorded or played; 0
   recording (c->n set: fill the rest and give it to hos_input_movie_cam_end); 1 playing (c is the recording's: on or not,
   free, held and the turn) */
int hos_input_movie_cam_begin(MovieCam *c, uint32_t *block, uint32_t *inputs) {
    if (movie_mode_now() == MOVIE_OFF) return -1;
    AcquireSRWLockExclusive(&movie_lock);
    if (!movie_on()) {
        if (!movie_started) movie_cams_before++;
        ReleaseSRWLockExclusive(&movie_lock);
        return -1;
    }
    const uint32_t m = movie_cams++, fr = movie_hook_frame(), at = movie_at_step(&movie_cam_at, fr);
    int r = 0;
    MovieView v = movie_view_of(m, fr, block, inputs);
    v.i = at;
    if (movie_mode == MOVIE_PLAY) {
        movie_tape_cam(&movie_tape, fr, at, c);
        r = 1;
        c->n = m;
        const MovieView *w = movie_tape_view(&movie_tape, fr, at);
        if (w) {
            movie_view_checked++;
            if (!movie_view_inputs_same(w, inputs)) {   /* (what the camera eases to is made from: apart before the camera is) */
                if (!movie_input_drifts)
                    hos_log("input: playback's camera inputs left the recording at its update %u (frame %u)", m, fr);
                movie_input_drifts++;
                if (movie_snap) memcpy(inputs, w->in, sizeof w->in), movie_snaps_input++;
            }
            if (!movie_view_same(w, block)) {
                if (!movie_view_drifts)
                    hos_log("input: playback's camera left the recording at its update %u (frame %u): yaw %.9g pitch %.9g, the "
                            "recording's %.9g %.9g", m, fr, (double)v.yaw, (double)v.pitch, (double)w->yaw,
                            (double)w->pitch);
                movie_view_drifts++;
                if (movie_snap) {   /* (put back: the block, or the yaw and pitch of an older recording) */
                    if (w->has_w) memcpy(block, w->w, sizeof w->w);
                    else memcpy(&block[MOVIE_VIEW_YAW], &w->yaw, 4), memcpy(&block[MOVIE_VIEW_PITCH], &w->pitch, 4);
                    movie_snaps_view++;
                }
            }
        }
    } else {
        memset(c, 0, sizeof *c);
        c->n = m;
    }
    if (movie_rec && (!movie_have_view || memcmp(movie_last_view.w, v.w, sizeof v.w) || movie_last_view.has_in != v.has_in ||
                      memcmp(movie_last_view.in, v.in, sizeof v.in))) {
        char line[448];   /* (the block's 112 hex digits and the inputs' 104 besides) */
        movie_write(line, movie_view_line(line, sizeof line, &v));
        movie_last_view = v, movie_have_view = 1;
    }
    c->f = fr, c->i = at;
    ReleaseSRWLockExclusive(&movie_lock);
    return r;
}

void hos_input_movie_cam_end(const MovieCam *c) {
    if (!__atomic_load_n(&movie_rec, __ATOMIC_RELAXED)) return;   /* (only a recording takes it) */
    AcquireSRWLockExclusive(&movie_lock);
    if (movie_rec && movie_on()) {
        char line[200];
        int n;
        if (movie_cam_rec(&movie_cam_rec_state, c, line, sizeof line, &n)) movie_write(line, n);
    }
    ReleaseSRWLockExclusive(&movie_lock);
}

/* ---- the menu mouse (oot_menu.c) ---- */

/* recording: a focus change (kind 1, the button) or an Items page choice (kind 2, the key) the mouse made on this screen */
void hos_input_movie_menu(int kind, uint64_t screen, uint64_t button, const char *key) {
    if (!__atomic_load_n(&movie_rec, __ATOMIC_RELAXED)) return;
    AcquireSRWLockExclusive(&movie_lock);
    if (movie_on()) {
        MovieMenu m;
        memset(&m, 0, sizeof m);
        m.f = movie_hook_frame(), m.kind = (uint8_t)kind, m.screen = screen, m.button = button;
        if (key) snprintf(m.key, sizeof m.key, "%s", key);
        char line[256];
        movie_write(line, movie_menu_line(line, sizeof line, &m));
    }
    ReleaseSRWLockExclusive(&movie_lock);
}

/* playing: the next of the recording's menu choices for this screen at this frame (1, *out filled), else 0. The caller
   says with hos_input_movie_menu_done whether the game took it: the file's button is checked against the screen first */
int hos_input_movie_menu_take(uint64_t screen, MovieMenu *out) {
    if (!hos_input_movie_playing()) return 0;
    AcquireSRWLockExclusive(&movie_lock);
    const MovieMenu *m = movie_on() ? movie_tape_menu(&movie_tape, movie_hook_frame(), screen, &movie_menu_missed) : NULL;
    if (m) *out = *m;
    ReleaseSRWLockExclusive(&movie_lock);
    return m != NULL;
}

/* (a menu choice taken: given (met), or not met: its button not one of the screen's, its item not the page's, or the
   game's setter refused it) */
void hos_input_movie_menu_done(int met) {
    AcquireSRWLockExclusive(&movie_lock);
    if (met) movie_menu_given++;
    else movie_menu_missed++;
    ReleaseSRWLockExclusive(&movie_lock);
}

/* ---- Link's update (hos_main.c): the marks ---- */

/* Link's update, his position after it: recorded as a mark, or held to the recording's; 1 (and *to) when HOS_INPUT_SNAP asks
   for him to be put back there */
int hos_input_movie_link(const float pos[3], float to[3]) {
    if (movie_mode_now() == MOVIE_OFF) return 0;
    int put = 0;
    AcquireSRWLockExclusive(&movie_lock);
    if (!movie_updates) movie_link_clock = movie_clock();   /* (the frame he was first updated in: the start is the next) */
    const uint32_t k = movie_updates++ - movie_k0;
    if (!movie_on()) {
        ReleaseSRWLockExclusive(&movie_lock);
        return 0;
    }
    const uint32_t fr = movie_hook_frame(), at = movie_at_step(&movie_link_at, fr);
    if (movie_rec && (!movie_have_pos || memcmp(pos, movie_last_pos, sizeof movie_last_pos))) {
        char line[160];
        movie_write(line, movie_mark_line(line, sizeof line, fr, at, k, pos));
        memcpy(movie_last_pos, pos, sizeof movie_last_pos);
        movie_have_pos = 1;
    }
    if (movie_mode == MOVIE_PLAY) {
        const MovieMark *m = movie_tape_mark(&movie_tape, fr, at);
        if (m) {
            movie_checked++;
            if (memcmp(pos, m->pos, sizeof m->pos)) {
                const float dx = pos[0] - m->pos[0], dy = pos[1] - m->pos[1], dz = pos[2] - m->pos[2];
                if (movie_snap) {
                    memcpy(to, m->pos, sizeof m->pos);
                    put = 1, movie_snaps_link++;
                    const float d = sqrtf(dx * dx + dy * dy + dz * dz);
                    if (d > movie_snap_largest) movie_snap_largest = d;
                }
                if (!movie_drifts) {
                    hos_log("input: playback left the recording at Link's update %u (frame %u): at %.9g %.9g %.9g, the recording "
                            "%.9g %.9g %.9g (%.4f m apart)", k, fr, (double)pos[0], (double)pos[1], (double)pos[2],
                            (double)m->pos[0], (double)m->pos[1], (double)m->pos[2], (double)sqrtf(dx * dx + dy * dy + dz * dz));
                }
                movie_drifts++;
            }
        }
    }
    ReleaseSRWLockExclusive(&movie_lock);
    return put;
}
