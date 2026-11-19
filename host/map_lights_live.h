/* (longshot) Live editing of the game's lights while the map editor is on (docs/development.md, "Lights live in the game"): the editor queues the values
   of a light, and the game's own thread writes them into the light's object in guest memory at its next update. PROVEN by a live round of the study (see docs/map-data.md, "What the feed writes"): a write to a placed light's object changes its lamp record at the next read; the range is derived and never
   written; a rig light's objects are written again by the game every frame (not editable); nothing survives a load of the map (the objects are rebuilt
   at other addresses). A WRONG WRITE CORRUPTS THE GAME'S MEMORY, so before every write the module proves the build and checks the whole chain; if any
   check fails it writes nothing and switches itself off until the next map load (one log line, shown by the editor).

   Off, costing nothing, unless the map editor is on (ml_live_init is called only with HOS_MAP_EDITOR set). The addresses are those of build e0f3ccfa: on
   another build the module stays off and says so. Plain C, game memory reached only through MlLiveMem, so tests/test_map_lights_live.py runs it on an
   invented memory image laid out by the offsets below. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* the two kinds the game's manager has for a light of ours (the two classes of the module's header) */
enum { MLL_POINT = 0, MLL_SPOT = 1 };

/* which fields of MlLiveValues are to be written */
enum { MLL_SET_INTENSITY = 1, MLL_SET_COLOR = 2, MLL_SET_POSITION = 4, MLL_SET_DIRECTION = 8, MLL_SET_CONE = 16, MLL_SET_ATTENUATION = 32, MLL_SET_RADIUS = 64 };

/* the editor's values, in the editor's units: intensity the game's own, colour as the editor has it (the game stores it divided by its luma), the cone's half
   angles in degrees as the files say them, the spot's near fade distance, the source radius in metres. position and direction in the world */
typedef struct MlLiveValues {
    uint32_t set;
    float intensity, color[3], position[3], direction[3], inner, outer, attenuation, radius;
} MlLiveValues;

/* what the module read of a light's object (the object's own units: colour divided by its luma, the cone's FULL angles in radians, range derived) */
typedef struct MlLiveLight {
    int found;                    /* its object was found by its name and passed every check */
    int kind;                     /* what its class table says it is (MLL_POINT, MLL_SPOT) */
    uint64_t object;
    float intensity, color[3], position[3], direction[3], inner_rad, outer_rad, attenuation, radius, range;
    float exposure;               /* range^2 x 0.3 / intensity (the light block's exposure scale: what the range is derived from); 0 when not known */
} MlLiveLight;

typedef struct MlLiveInfo {
    int available;                /* the module is on and the build is the supported one */
    int off;                      /* switched off by a failed check, until the next map load */
    char reason[160];             /* why it is not available or off, one line */
    uint32_t generation;          /* changes at every load of a map: what was written is gone, the spares are free again */
    int spares_free[2];           /* free spares of each kind (MLL_POINT, MLL_SPOT) whose object was found */
    int loading;                  /* a map is loading, or the module is quiet (the editor sends nothing then) */
} MlLiveInfo;

/* Game memory, as the module sees it. host(addr, size): a host pointer when [addr, addr + size) lies wholly in the memory the game has mapped, else NULL
   (hos_mem_region); wrote(p, n): called after a write (the soft write watch) */
typedef struct MlLiveMem {
    void *(*host)(uint64_t addr, uint64_t size);
    void (*wrote)(void *p, size_t n);
} MlLiveMem;

/* The module on (the map editor is on) with its memory, and whether the game's build is the supported one (hos_main_build_id). log: one line */
void ml_live_init(const MlLiveMem *mem, int build_ok, void (*log)(const char *line));

/* THE GAME'S OWN THREAD, once a frame (host/hos_main.c, with the player's update): map = the map the game is in, loading = a map is loading. Applies the
   queued writes (never while loading), looks the watched lights up again, and notices a new map */
void ml_live_tick(const char *map, int loading, int leaving);
/* `leaving`: the earliest sign the host has that the scene is going away (a map reserved next, an event playing, read fresh at each update). Like `loading` it makes the
   module QUIET: the queue is dropped and nothing of the game's memory is read or written until neither is set (and, after a quiet() request, until a map was loaded) */

/* ANY THREAD. QUIET FIRST, THEN ASK THE GAME: called before a map change is asked for (the reload, a teleport): the queue is dropped at once and the module is quiet,
   no write and no read of the game's memory, until the next map's generation is confirmed (or MLL_QUIET_TICKS ticks pass with no map change following) */
void ml_live_quiet(const char *why);
/* A line for every write and every probe of the module with its tick number (HOS_MAP_LIVE_LOG); "quiet on" and "quiet off" are always logged */
void ml_live_trace(int on);

/* ANY THREAD. Queue the values of the light named `name` (its SearchHash text, host/map_lights_names.h) of kind (MLL_*) in `scene`: the latest wins. 0 when the
   module is off or the scene is not the map the game is in */
int ml_live_queue(const char *scene, const char *name, int kind, const MlLiveValues *v);
/* A free spare of a kind in `scene`: its name in name; 0 when none is free (or the module is off). Release gives it back (its light should be set to
   intensity 0 first) */
int ml_live_spare_take(const char *scene, int kind, char *name, size_t cap);
void ml_live_spare_release(const char *scene, const char *name);
/* The last look at a light's object, of either kind (its class table says which: out->kind; the module watches every light it is asked about, and the
   scene's spares). 1 when it has been looked at (out->found says whether the object is there) */
int ml_live_read(const char *scene, const char *name, MlLiveLight *out);
void ml_live_info(const char *scene, MlLiveInfo *out);
