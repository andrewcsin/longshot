/* What the game gives the host and the renderer: the one header of game/ that host/ and gpu/ include (with
   game/options.h, the game's option ids). The other side of the line is host/game_host.h, what the host gives the game;
   tests/test_game_boundary.py checks both, and game/README.md says what belongs on which side.

   Each hook is a plain C function, called where the host called the game's code before it moved to game/. Names that
   said Ocarina of Time (hos_oot_*) are generic here (game_*), so the host and the renderer name no oot_ symbol; the
   game's other hooks keep the hos_ names they had (hos_cheats_frame, hos_mod_info, hos_sprint_input, ...). A table of
   function pointers is only where the host keeps one already (the control bridge's HosControlGame, host/control.h).
   C and C++. */
#ifndef LONGSHOT_GAME_GAME_H
#define LONGSHOT_GAME_GAME_H

#include <stddef.h>
#include <stdint.h>
#include "options.h"   /* (the game's option ids) */

#ifdef __cplusplus
extern "C" {
#endif
#include "phases.h"    /* (GamePhase, game_phase_run: the points of the game's frame where host code runs) */

struct HosControlGameWatch;   /* (host/control.h) */

/* ---- the start (host/hos_main.c) */
void game_init(void);                       /* the game's switches (game/oot_tools.c), before the renderer starts */
void hos_game_layout(void);                 /* the game folder's cache/ and logs/, before anything writes there (game_layout.c) */
void hos_game_layout_log(void);             /* what it moved or made, once the log is open */
void hos_discord_start(void);               /* the Discord status (discord_rpc.c) */
void hos_mods_init(const char *image_path); /* the mods that are on (mods.c) */
void hos_cheats_init(void);                 /* the cheats of the mods that are on (cheats.c) */

/* ---- the frame */
/* game_phase_run (phases.h, host/nn_vi.c at the window acquire): a frame phase's callbacks */
void hos_cheats_frame(void);                /* (host/nn_vi.c, each present) the cheats' writes (cheats.c) */
void hos_wide_ui_tick(void);                /* (host/rx_backend.c, each present) the HUD's layout for the picture's shape */

/* ---- input (host/nn_hid.c) */
extern volatile int game_live_action;       /* (test runs) the live input file's "!cheat <action>" (oot_tools.c) */
int game_flight_shortcut_ready(void);       /* Flight's shortcut may toggle: Link seen and no event */
void game_autoload_input(void);             /* Skip title screen's presses, each input poll (oot_autoload.c) */
void hos_gameplay_hud_toggle(void);         /* the HUD shown or hidden (hos_wide_ui.c) */
/* Sprint (oot_sprint.c): the buttons the game gets, with Sprint's dash held, toggled or let go */
uint64_t hos_sprint_input(uint64_t buttons, int on, int down, int l3, int toggle, int reset, int blocked);

/* ---- the control bridge's game commands (host/control.c) and the input recordings' (host/input_movie.c) */
int game_current_map(char *out, size_t cap);                          /* the map Link is in, and his age */
int game_state(int *event, int *loading, int *child);                 /* an event playing, a map loading, the child */
int game_destination(int index, const char **child, const char **adult);   /* a teleport's destination by index */
int game_teleport_ask(int index);                                     /* a teleport asked for: its ticket, or 0 */
int game_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted);
void game_teleport_cancel(int ticket);
int game_age_ask(int adult);                                          /* the age asked for: a ticket, as a teleport's */
uint64_t game_sample_ask(void);                                       /* the state tap (oot_state_tap.c) */
void game_sample_cancel(uint64_t ticket);
int game_sample(uint64_t ticket, char *out, size_t cap);
void game_watch(int slot, const struct HosControlGameWatch *watch);
int game_poll(int slot, char *out, size_t cap);

/* ---- the renderer's table (host/rx_backend.c's MkwVkHost): the Insert menu's Mods and Cheats pages, the performance summary */
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
void hos_mod_edit(int i, int op);
uint64_t hos_mods_changed(void);
int hos_cheat_info(int i, const char **name, const char **mod, const char **note, int *kind, int *on);
void hos_cheat_set(int i, int on);
const char *hos_perf_info(char *map, int cap, int64_t movie[5], float pose[5], int *has_pose);
void hos_perf_tracking(int enabled);

/* ---- files (host/nn_fs.c, host/prompts.c): what the mods replace, and the stand-ins for damaged files */
int hos_mods_romfs(const char *rel, char *out, size_t cap);
int hos_mods_file(const char *rel, char *out, size_t cap);
int hos_mods_dir_extras(const char *rel, int all, void (*fn)(void *, const char *, int, uint64_t), void *arg);
int hos_stand_in_damaged(const char *guest, char *path, size_t cap);

/* ---- the Insert menu's rows of the game (game/menu/): plain data, which the renderer adds to its menu at the start, in
   place, as a module of gpu/vk/menu/ adds its own (gpu/vk/menu/game_rows.cpp, through MkwVkHost's game_menu_rows). A row is
   the game's when it changes the game, not the picture. The renderer keeps each row's value by its option id, saves it
   under its key in longshot_options.ini and answers rx_option for it. A row that needs the renderer's code (ImGui, hooks)
   is the renderer's, in gpu/vk/menu/. */
enum GameMenuKind { GAME_MENU_CHOICE, GAME_MENU_TOGGLE, GAME_MENU_SLIDER };
enum GameMenuText { GAME_MENU_TEXT_NUMBER, GAME_MENU_TEXT_PERCENT };
typedef struct GameMenuRow {
    const char *key;      /* its line in longshot_options.ini and its name over the control bridge: never changes */
    const char *label;    /* (label, help, choices and hints are the menu's text ids, its English text: a row moved keeps
                             them to the character) */
    const char *help;
    const char *tab;      /* the tab it is on, by its id ("graphics", "gameplay": gpu/vk/vk_menu.cpp kTabIds) */
    int kind;             /* GAME_MENU_*: a Choice steps through its values and wraps; a Toggle is off or on; a Slider stops at its ends */
    int option;           /* its option id (game/options.h): the value the game reads with rx_option */
    int lo, hi, step;
    int default_value;    /* (out of the box) */
    const char *const *choices;   /* a Choice's names, lo first, hi - lo + 1 of them; NULL: by text */
    const char *const *hints;     /* a line about each value, lo first, hi - lo + 1 of them (NULL for a value without); NULL none */
    int text;             /* a value's text without choices: GAME_MENU_TEXT_NUMBER, or PERCENT ("%d%%"); a Toggle's: On, Off */
    const char *default_text;     /* the default value's own text, over text ("100% (original)"); NULL none */
    const char *after;    /* where it goes: right after the row (or section) of this key, or before this one; NULL none */
    const char *before;
    int order;            /* among the rows placed beside the same key, by this */
    int restart;          /* a change waits for a restart */
    int preset_exempt;    /* the Quality preset leaves it alone */
} GameMenuRow;
/* The game's rows (game/menu/rows.c), *count of them */
const GameMenuRow *game_menu_rows(int *count);

/* ==== The Rust game side (game/crates/longshot-game, in liblongshot_rs.a): what takes over from the C above as it is
   ported (game/DESIGN.md). Where a name below and one above are the same feature, the Rust one replaces the C at the
   integration (game/README.md, "Stand-ins"). ==== */

typedef struct GuestContext Ctx;   /* (builder/rt/a64.h's) */

/* ---- start-up and the frame ---- */

/* The game side made: the core's engine callbacks installed on their sites, the host's parts worked out, and the mod
   runtime's step added to the acquire phase. The runtime itself (the services, the loader, the script engine) is made
   at that step's first run, on the game's main thread, where the system mods and the player's mods are found (their
   start waits for the next frames). Once, on the host's main thread, after the RomFS index is read and before the
   guest's first instruction. 1, or 0 when it was made before. */
int game_init(void);
/* The frame phase GAME_PHASE_ACQUIRE (0): the host calls it at the window's texture acquire on the game's main thread,
   once per game frame, with the game frame's number (game/crates/game-sites phase; the mod runtime runs at order 50). */
void game_phase_run(int phase, uint64_t frame);
/* The host is quitting: the mods' stores written (the mods are not told: no main thread here). Any thread. */
void game_shutdown(void);
/* The host's sandbox confines the game (1) or not (0): a player's script mod starts only in a confined game, or with
   HOS_SANDBOX=0. Any thread, before or after game_init; not confined until it is called. */
void game_set_confined(int on);

/* ---- input (host/nn_hid.c) ---- */

/* (Skip title's presses, the mods' input filters and Sprint go through the mod API's input service, which publishes
   through host_sys::input: no per-read hook is needed.) */
/* A line of the input channel ("!cheat <n>": the Cheats page's live action, which was hos_oot_live_action). Any thread */
void game_input_line(const char *line);
/* Whether the Debug tab's flight shortcut may act now (Link in play): hos_oot_flight_shortcut_ready's other name */
int game_flight_shortcut_ready(void);

/* ---- the Cheats system mod (host/cheats.c's hos_cheat_info and hos_cheat_set, the menu's cheat_action) ---- */

/* A Debug tab action (the menu's code), taken at Link's next update: 1 taken, 0 refused (the mod off, or the Debug
   tools) or nothing. The renderer's thread */
int game_cheat_action(int code);
typedef struct {
    char name[128], mod_folder[128], note[128]; /* NUL-terminated, cut on a character */
    int kind;                                   /* 0 heading, 1 data, 2 master, 3 not supported */
    int on;
} GameCheatRow;
/* The Mods tab's cheats: how many, one by place (1, or 0 past the end), switched (made at the mod's next frame).
   Any thread */
int game_cheat_count(void);
int game_cheat_info(int i, GameCheatRow *out);
void game_cheat_set(int i, int on);

/* ---- the control bridge (host/control.c's HosControlGame takes these) ----
   Each is also exported under the name of the C it replaced (host/hos_main.c's travel bridge, host/oot_state_tap.c),
   so control.c and input_movie.c call it unchanged until the boundary renames them: hos_oot_current_map,
   hos_oot_destination, hos_oot_teleport_ask, hos_oot_teleport_result, hos_oot_teleport_cancel, hos_oot_age_ask,
   hos_oot_state, hos_oot_sample_ask, hos_oot_sample_cancel, hos_oot_sample, hos_oot_watch, hos_oot_poll; and
   hos_oot_stats, hos_oot_player_seen_ns, hos_oot_player_seen, hos_oot_loading, hos_oot_flight_shortcut_ready. Any
   thread: asks are taken at Link's next update, samples made there.
   teleport_result: 1 sent (map, *accepted), 2 Link already that age, -1 refused (why), 0 waiting, -2 replaced or
   cancelled. sample, poll: 1, 0 none yet, -1 it does not fit. */

int game_control_map(char *out, size_t cap);
int game_control_destination(int index, const char **child, const char **adult);
int game_control_teleport(int index);
int game_control_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted);
void game_control_teleport_cancel(int ticket);
int game_control_age(int adult);
int game_control_state(int *event, int *loading, int *child);
uint64_t game_control_sample_ask(void);
void game_control_sample_cancel(uint64_t ticket);
int game_control_sample(uint64_t ticket, char *out, size_t cap);
/* (watch: host/control.h's HosControlOotWatch {int64_t every; int nflags, changes; char flags[64][48];}, NULL stops) */
void game_control_watch(int slot, const void *watch);
int game_control_poll(int slot, char *out, size_t cap);
/* The bridge's mod commands (docs/dev/reference/control-bridge.md#mods): one JSON request in, one JSON answer out
   (freed with game_free), NULL for a command the game side does not know. Any thread (the bridge's): the answers come
   from what the acquire phase published, the jobs are done there over the frames.
     {"cmd":"mods"}                                     the list: {"dev","mods":[...],"prompt"}
     {"cmd":"mod_logs","mod":id,"lines":n}              {"mod","lines":[{level,text}]}
     {"cmd":"mod_reload","mod":id}                      refused: hot reload is not in this build
     {"cmd":"mod_restart"|"mod_test"|"mod_eval","mod":id,"filter"|"code":text}   {"ticket"} or {"code","why"}
     {"cmd":"mod_job","ticket":t}                       {"state":"waiting"}, the reply with "state":"done", or {"code","why"}
     {"cmd":"mod_drop","ticket":t}                      {} */
char *game_control_mods(const char *request_json);

/* ---- the input movie's game hooks (host/input_movie.c) ---- */

/* (the movie's teleports and ages: the hos_oot_* travel functions above, under their old names) */
/* Link's age now, "child" or "adult" ("" when not known), for a movie's header. Static text */
const char *game_movie_age(void);
/* A setting a movie recorded by its old number (HOS_OPT_*), set by key as the menu sets it (at the next acquire
   phase): 1 set, 0 no such setting */
int game_movie_setting(int legacy_id, int value);

/* ---- the frame's numbers the host's own C reads (host/nn_vi.c) ---- */

/* The camera's turn speed scale for this frame (Controls' Camera speed): 1 the game's own */
float game_camera_scale(void);
/* The game presented a frame at now_ns on the host's clock, the host pacing at cap frames a second (after its own
   fps_refresh): realtime_step's game part (the Camera and Game speed rows read, the limiter, the engine's rate, the
   frame's seconds). The present's thread */
void game_presented(int64_t now_ns, uint32_t cap);

/* ---- the RomFS as the game is served it: the mods' layers over the host's index (host/nn_fs.c) ---- */

/* The host path of the top layer's copy of rel when a mod's layer has one: 1 (out filled), 0 the base's (the host's
   own index serves it). Any thread; never blocks on a rebuild */
int game_romfs_resolve(const char *rel, char *out, size_t cap);
/* Whether the game opened key (a RomFS path's key) since its map began loading: the reload of the map after a mod's
   files changed. 1 or 0 */
int game_romfs_opened(const char *key);
/* (also exported as host/romfs_layers.c named them: hos_romfs_resolve, hos_romfs_file, hos_romfs_dir_extras,
   romfs_opened) */
/* OpenFile's host path for a game file (nn_fs.c): one of the damaged textures of an incomplete dump becomes its whole
   stand-in: 1 with path rewritten, 0 left as it is. Any thread */
int hos_stand_in_damaged(const char *guest, char *path, size_t cap);

/* ---- audio: the mods' own sounds mixed into the game's output (host/nn_audio.c) ---- */

/* The mods' sounds mixed into the game's output: frames frames of channels interleaved 16-bit samples at 48 kHz (the
   mods' bus goes to the first two), after the game's frame and before the player's volume. The audio thread; nothing
   is done with no mod sound playing */
void game_audio_mix(int16_t *pcm, size_t frames, int channels);

/* ---- the menu: the game's rows (gpu/vk/vk_menu.cpp adds them in place, as MENU_MODULE did) ---- */

enum { GAME_ROW_TOGGLE = 0, GAME_ROW_SLIDER = 1, GAME_ROW_CHOICE = 2, GAME_ROW_BUTTON = 3, GAME_ROW_TEXT = 4,
       GAME_ROW_KEYBIND = 5, GAME_ROW_HEADING = 6 };
typedef struct {
    const char *key;           /* its line in longshot_options.ini: never changed (tests/test_menu_ini_keys.py FROZEN) */
    const char *label, *help;
    const char *tab, *heading; /* where it goes: a tab ("gameplay"), a heading's key ("" the tab's top) */
    const char *after, *before;/* placement beside another row by key (NULL: none) */
    int order;
    int kind;                  /* GAME_ROW_* */
    int lo, hi, step;          /* a slider's range; a choice's 0 .. nchoices - 1 */
    const char *const *choices;
    int nchoices;
    int restart, preset_exempt;
    int shown;                 /* shown now (a row with a shown_if setting off is not) */
    const char *mod_id;        /* the system mod whose setting it is ("system/<name>") */
} GameMenuRow;
/* The rows, laid out by the Game settings system mod: valid until game_menu_generation changes. Any thread */
uint64_t game_menu_generation(void);
int game_menu_row_count(void);
const GameMenuRow *game_menu_row(int i);
/* A row's value, its text and its hint, and setting it as the player does (the menu's thread) */
int game_menu_get(const char *key);
void game_menu_set(const char *key, int value);
/* (into out, cap bytes; "" none) */
void game_menu_text(const char *key, int value, char *out, size_t cap);
void game_menu_hint(const char *key, int value, char *out, size_t cap);
/* The options file read at start: each key and its text as the file holds it (the renderer's ini reader hands over
   every line it does not own; any thread, before game_init too). The game's keys to write back: those the game side
   read or set (index i, NULL past the last; index 0 takes a new list), their text, and whether a key is one of them
   (the renderer's writer leaves those out of the file's lines it keeps, so no key is written twice) */
void game_options_load(const char *key, const char *value);
const char *game_options_key(int i);
void game_options_value(const char *key, char *out, size_t cap);
int game_options_has(const char *key);

/* ---- post-process passes: the renderer draws them, the game decides which (game/DESIGN.md) ---- */

typedef enum { GAME_PASS_CRT = 1, GAME_PASS_COLOUR_VISION = 2, GAME_PASS_SHADER = 3 } GamePassKind;
typedef enum { GAME_PASS_BEFORE_UPSCALE = 0, GAME_PASS_AFTER_UPSCALE = 1, GAME_PASS_OUTPUT = 2 } GamePassPoint;
typedef struct {
    uint64_t id;                 /* stable while the pass lives */
    uint32_t kind, point;        /* GamePassKind, GamePassPoint */
    int32_t order;               /* lower first at one point */
    int32_t params[4];           /* CRT: filter (1..4), lines (0..2); colour vision: mode (1..3) */
    const char *code;            /* GAME_PASS_SHADER: GLSL fragment source (UTF-8), else NULL */
    uint32_t code_len;
    const uint32_t *spirv;       /* GAME_PASS_SHADER: its SPIR-V, checked against the effects' template, else NULL */
    uint32_t spirv_words;
    const uint8_t *block;        /* GAME_PASS_SHADER: its params' push constant block, else NULL */
    uint32_t block_len;
    int32_t enabled;             /* drawn (a mod's effect switched off stays listed) */
    uint32_t revision;           /* moves on with each change of its params or its switch */
    const char *owner;           /* the mod whose pass it is */
} GamePass;
typedef struct {
    uint64_t generation;
    uint32_t count;
    const GamePass *passes;
} GamePassList;
/* The passes to draw this frame. Any thread; the list stays valid until the generation changes twice */
const GamePassList *game_post_passes(void);
enum { GAME_PASS_WAITING = 0, GAME_PASS_RUNNING = 1, GAME_PASS_STOPPED = 2, GAME_PASS_UNSUPPORTED = 3 };
/* What the renderer makes of a shader pass: its state, its GPU time last frame (us, 0 not measured), why it stopped
   (NULL none). The renderer's thread */
void game_post_report(uint64_t id, int state, uint32_t gpu_us, const char *why);

/* ---- the mods' world layer (gfx.world): shapes the renderer draws in the scene ---- */

enum { GAME_WORLD_LINE = 1, GAME_WORLD_BOX = 2, GAME_WORLD_CIRCLE = 3, GAME_WORLD_BILLBOARD = 4 };
typedef struct {
    uint64_t id;                 /* stable while the shape lives */
    uint32_t shape;              /* GAME_WORLD_* */
    uint32_t occlude;            /* 0 hidden behind the scene, 1 faded, 2 drawn over it */
    float a[3], b[3];            /* a line's ends, a box's corners; a circle's centre and a billboard's place in a (metres) */
    float radius, width, size;   /* a circle's radius; a line's width (pixels); a billboard's size (metres, or pixels) */
    float max_distance, fade;    /* not drawn past max_distance from the eye (0: no limit), faded over its last fade */
    float color[4], background[4];
    int32_t pixels;              /* a billboard sized in pixels on the screen */
    const char *text;            /* a billboard's text, else NULL */
    const uint8_t *image;        /* a billboard's RGBA8 image, image_w x image_h, else NULL */
    uint32_t image_w, image_h;
} GameWorldDraw;
typedef struct {
    uint64_t generation;
    uint32_t count;
    const GameWorldDraw *draws;
} GameWorldList;
/* The shapes to draw this frame. Any thread; the list stays valid until the generation changes twice */
const GameWorldList *game_world_draws(void);

/* ---- the game binary's own command line for mod authors (game/crates/longshot-game/src/modtool.rs) ---- */

/* `longshot mod <command> ...`, `longshot --version [--json]` and `longshot --help`: the host's main calls it first,
   with its own argc and argv (UTF-8), before anything of the game starts. The command's exit code, or -1 when the
   command line is not the tools' (the game starts). `mod` runs the SDK's mod-tools in QuickJS (game/DESIGN.md "Node is
   optional for mods") */
int game_mod_tool(int argc, char **argv);

/* longshot mod format: the mod at dir's JavaScript and TypeScript formatted (check 1: nothing written), its lines on the
   standard output and error: the command's exit code */
int game_mod_format(const char *dir, int check);

/* ---- memory the game side hands over ---- */

void game_free(void *p);

#ifdef __cplusplus
}
#endif

/* ---- the Debug tab's inventory items (the menu's Inventory page draws them, oot_tools.c edits them): OOT_CHEAT_ITEMS */
#include "oot_cheat_items.h"

#endif
