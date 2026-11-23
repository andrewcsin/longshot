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

/* The game side made: the core's engine callbacks installed on their sites, the services made, the system mods and
   the player's mods found (their start waits for the first frame). Once, on the host's main thread, after the RomFS
   index is read and before the guest's first instruction. 1, or 0 when the game side cannot run (the log says why). */
int game_init(void);
/* The frame phase GAME_PHASE_ACQUIRE (0): the host calls it at the window's texture acquire on the game's main thread,
   once per game frame, with the game frame's number (game/crates/game-sites phase). */
void game_phase_run(int phase, uint64_t frame);
/* The host is quitting: the mods stopped (each lifecycle.stopping told), their stores written. Main thread. */
void game_shutdown(void);

/* ---- input (host/nn_hid.c) ---- */

/* At each read of the controller by the game, on the reading thread: the game side's presses (Skip title screen's) and
   what the mods' filters publish, before the host hands the read to the game */
void game_input_read(void);
/* A line of the input channel ("!cheat <n>": the Cheats page's live action) */
void game_input_line(const char *line);
/* Whether the Debug tab's flight shortcut may act now (Link in play, not in an event) */
int game_flight_shortcut_ready(void);
/* Sprint as the Controls page reads it: 1 held (or toggled on) now. The host passes what it read (key | pad | L3 bits) */
int game_sprint_input(int held_bits, int blocked_bits);

/* ---- the control bridge (host/control.c's HosControlGame takes these) ---- */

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
/* (watch: host/control.h's HosControlOotWatch, NULL to stop) */
void game_control_watch(int slot, const void *watch);
int game_control_poll(int slot, char *out, size_t cap);
/* The bridge's mod commands (docs/dev/reference/control-bridge.md#mods): one JSON request in, one JSON answer out
   (malloc'd, freed with game_free), NULL for a command the game side does not know. Main thread, at the acquire phase */
char *game_control_mods(const char *request_json);

/* ---- the input movie's game hooks (host/input_movie.c) ---- */

/* Link's age now, "child" or "adult" ("" when not known), for a movie's header */
const char *game_movie_age(void);
/* A setting a movie recorded by its old number (HOS_OPT_*), set by key as the menu sets it: 1 set, 0 no such setting */
int game_movie_setting(int legacy_id, int value);

/* ---- the frame's numbers the host's own C reads (host/nn_vi.c) ---- */

/* The camera's turn speed scale for this frame (Controls' Camera speed): 1 the game's own */
float game_camera_scale(void);

/* ---- the RomFS as the game is served it: the mods' layers over the host's index (host/nn_fs.c) ---- */

/* The host path of the top layer's copy of rel when a mod's layer has one: 1 (out filled), 0 the base's (the host's
   own index serves it). Any thread; never blocks on a rebuild */
int game_romfs_resolve(const char *rel, char *out, size_t cap);
/* Whether the game opened key (a RomFS path's key) since its map began loading: the reload of the map after a mod's
   files changed. 1 or 0 */
int game_romfs_opened(const char *key);

/* ---- audio: the mods' own sounds mixed into the game's output (host/nn_audio.c) ---- */

/* frames stereo float samples at rate added into out, after the game's frame. The audio thread */
void game_audio_mix(float *out, size_t frames, int rate);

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
    const char *shown_if;      /* shown only while that row (by key) is not 0, NULL always */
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
/* The options file read at start: each game key and its text as the file holds it (the renderer's ini reader hands
   over every key it does not own), and the game's keys to write back (index i, NULL past the last) */
void game_options_load(const char *key, const char *value);
const char *game_options_key(int i);
void game_options_value(const char *key, char *out, size_t cap);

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
} GamePass;
typedef struct {
    uint64_t generation;
    uint32_t count;
    const GamePass *passes;
} GamePassList;
/* The passes to draw this frame. Any thread; the list stays valid until the generation changes twice */
const GamePassList *game_post_passes(void);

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
