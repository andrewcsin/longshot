/* What the game gives the host and the renderer: the one header of game/ that host/ and gpu/ include (with
   game/options.h, the game's option ids). The other side of the line is host/game_host.h, what the host gives the game;
   tests/test_game_boundary.py checks both, and game/README.md says what belongs on which side.

   Each hook is a plain C function, called where the host called the game's code before it moved to game/. Names that
   said Ocarina of Time (hos_oot_*) are generic here (game_*), so the host and the renderer name no oot_ symbol; the
   game's other hooks keep the hos_ names they had (hos_cheats_frame, hos_mod_info, hos_sprint_input, ...). A table of
   function pointers is only where the host keeps one already (the control bridge's HosControlGame, host/control.h).
   C and C++.

   The functions are the game side's Rust (game/crates/longshot-game, in liblongshot_rs.a: game/DESIGN.md). */
#ifndef LONGSHOT_GAME_GAME_H
#define LONGSHOT_GAME_GAME_H

#include <stddef.h>
#include <stdint.h>
#include "options.h"   /* (the game's option ids) */

#ifdef __cplusplus
extern "C" {
#endif
#include "phases.h"    /* (GamePhase, game_phase_run: the points of the game's frame where host code runs; game/crates/game-sites) */

struct HosControlGameWatch;   /* (host/control.h) */

/* ---- the start (host/hos_main.c) */
/* The game side made: the core's engine callbacks installed on their sites, the host's parts worked out, the mods found
   (the loader's scan: the profile's mods and profile.json, the system mods, the Mods tab's rows) and their RomFS files published,
   and the mod runtime's step added to the acquire phase (the runtime itself is made at its first run, on the game's main
   thread, and starts the mods). Once, on the host's main thread, after the RomFS index is read and before the guest's
   first instruction. 1, or 0 when it was made before (a second call does nothing) */
int game_init(void);
void game_shutdown(void);                   /* (host/hos_relaunch.c) the host is quitting: the mods' stores written. Any thread */
/* The host's sandbox confines the game (1) or not (0): a player's script mod starts only in a confined game, or with
   HOS_SANDBOX=0. Any thread, before or after game_init; not confined until it is called */
void game_set_confined(int on);
/* why a player's script mod is held, as the host's sandbox says it (host/sandbox.h hos_sandbox_held_why: what was not
   confined, and what lets it: a sysctl, an AppArmor profile, a newer kernel), for the Mods tab and the log; "" or NULL
   when one may start. Copied; any thread, before or after game_init */
void game_set_held_why(const char *why);
void hos_game_layout(void);                 /* the game folder's cache/ and logs/, before anything writes there */
void hos_game_layout_log(void);             /* what it moved or made, once the log is open */
/* `longshot --version [--json]` and `longshot --help`: the host's main calls it first, with its own argc and argv
   (UTF-8), before anything of the game starts. The command's exit code, or -1 when the command line is not the tools'
   (the game starts). `longshot mod` says the mod tools are the builder's (`Longshot.exe mod`) and exits 2 */
int game_mod_tool(int argc, char **argv);
/* The start's own arguments, after game_mod_tool returned -1 and before the options file, the sandbox and the mods are
   looked at (the mods are the profile's, LONGSHOT_PROFILE, read by the loader itself: docs/dev/reference/profiles.md):
   --mod-tests <folder> (else HOS_MOD_TESTS) sets the switches the rest of the start follows for the game's test mode
   (HOS_MOD_TESTS made whole, LONGSHOT_DEV_MODS the mods tested; the results' folder made and emptied), and --mod-dev
   dev mode. -1: the game starts; else the run did not start (a path
   too long: said on stderr) and this is the exit code. The host's main thread, before any other thread */
int game_start_args(int argc, char **argv);

/* ---- the picture (host/hos_main.c, at the start) */
typedef struct GameWidePicture {
    uint32_t out_w, out_h;       /* the picture the game draws (2560 x 1440 at 16:9) */
    uint32_t scene_w, scene_h;   /* the scene its upscaler takes in: 3/4 of the picture, as shipped */
    float ratio;                 /* the picture's ratio: what the 16:9 cameras take */
    float squeeze;               /* the middle 16:9's share of the width (1 on a narrower screen) */
    float margin;                /* what is left each side of it, a share of the width */
} GameWidePicture;
/* The picture for a screen of ratio want (0: none known) at the Output resolution output_w x output_h (an output of a
   shape of its own asks for that shape): 1 with *out filled, and the widescreen system mod's sites given it; 0 for 16:9
   (within 1%), the game's own picture. Once, before the game makes its render targets; the log line is the game side's */
int game_wide_picture(double want, uint32_t output_w, uint32_t output_h, GameWidePicture *out);

/* ---- the frame */
/* game_phase_run (phases.h, host/nn_vi.c at the window acquire): a frame phase's callbacks (the mod runtime's at order 50) */
/* (host/rx_backend.c, each present, after it set hos_wide_keep_mask) the HUD's layout for the picture's shape */
void hos_wide_ui_tick(void);
/* The game presented a frame at now_ns on the host's clock, the host pacing at cap frames a second (after its own
   fps_refresh): realtime_step's game part (the Camera and Game speed rows read, the limiter, the engine's rate, the
   frame's seconds). The present's thread */
void game_presented(int64_t now_ns, uint32_t cap);
float game_camera_scale(void);              /* (host/nn_vi.c) the camera's turn speed scale this frame: 1 the game's own */
/* (host/hos_thread.c, each GetSystemTick) the clock was read by the guest code returning to lr, with x19 as it left it:
   the game side finds its graphics module there (its frame-end clock read), for the real-time step. Any game thread */
void game_clock_read(uint64_t lr, uint64_t x19);
/* (host/nn_vi.c fps_refresh) when a movie player last updated, on the host's clock (ns; 0 none yet): a movie plays for a
   quarter second after it, and the host paces it. Any thread */
int64_t game_movie_seen_ns(void);

/* ---- input (host/nn_hid.c) */
extern volatile int game_live_action;       /* (test runs) the live input file's "!cheat <action>", taken at the next frame */
int game_flight_shortcut_ready(void);       /* Flight's shortcut may toggle: Link seen and no event */
void hos_gameplay_hud_toggle(void);         /* the HUD shown or hidden (the widescreen system mod) */
/* Sprint (the sprint-walk system mod): the buttons the game gets, with Sprint's dash held, toggled or let go; blocked
   is SPRINT_BLOCKED 1, SPRINT_AWAY 2, SPRINT_PAUSE 4 */
uint64_t hos_sprint_input(uint64_t buttons, int on, int down, int l3, int toggle, int reset, int blocked);
/* Walk (the sprint-walk system mod): one read of the Walk key (down: the key now; readable 0 while the keys are not the
   game's): whether Link walks now. And the movement keys' left stick for x and y (-1, 0 or 1), at the Walk speed row's
   share of the way while he walks, else at its edge */
int game_walk_read(int down, int readable);
void game_walk_stick(int x, int y, int walking, int32_t out[2]);
/* The ocarina's note wait, for the note controls: 0 none, 1 for the note buttons (the note controls play the notes), 2
   another way (the game's own). game_note_wait_poll is the controller read's (once a read): a button wait nobody ticked
   for half a second is over there, and a change is logged. game_note_kind: the last wait's input kind (2, the song
   lesson: the note controls add to its own buttons, never replace them). Any thread */
int game_note_wait(void);
int game_note_wait_poll(void);
int game_note_kind(void);

/* ---- the control bridge's game commands (host/control.c) and the input recordings' (host/input_movie.c). Any thread:
   asks are taken at Link's next update, samples made there.
   teleport_result: 1 sent (map, *accepted), 2 Link already that age, -1 refused (why), 0 waiting, -2 replaced or
   cancelled. sample, poll: 1, 0 none yet, -1 it does not fit. */
int game_current_map(char *out, size_t cap);                          /* the map Link is in, and his age */
int game_state(int *event, int *loading, int *child);                 /* an event playing, a map loading, the child */
int game_destination(int index, const char **child, const char **adult);   /* a teleport's destination by index */
int game_teleport_ask(int index);                                     /* a teleport asked for: its ticket, or 0 */
int game_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted);
void game_teleport_cancel(int ticket);
int game_age_ask(int adult);                                          /* the age asked for: a ticket, as a teleport's */
uint64_t game_sample_ask(void);                                       /* the state tap */
void game_sample_cancel(uint64_t ticket);
int game_sample(uint64_t ticket, char *out, size_t cap);
void game_watch(int slot, const struct HosControlGameWatch *watch);   /* NULL stops it */
int game_poll(int slot, char *out, size_t cap);
/* The bridge's mod commands (docs/dev/reference/control-bridge.md#mods): one JSON request in, one JSON answer out
   (freed with game_free), NULL for a command the game side does not know. Any thread (the bridge's): the answers come
   from what the acquire phase published, the jobs are done there over the frames.
     {"cmd":"mods"}                                     the list: {"dev","mods":[...],"prompt"}
     {"cmd":"mod_logs","mod":id,"lines":n}              {"mod","lines":[{level,text}]}
     {"cmd":"mod_reload","mod":id}                      {} when queued (made at the next frame's end), or {"code","why"}
     {"cmd":"mod_restart"|"mod_test"|"mod_eval","mod":id,"filter"|"code":text}   {"ticket"} or {"code","why"}
     {"cmd":"mod_job","ticket":t}                       {"state":"waiting"}, the reply with "state":"done", or {"code","why"}
     {"cmd":"mod_drop","ticket":t}                      {} */
char *game_control_mods(const char *request_json);
/* Link's age now, "child" or "adult" ("" when not known), for a movie's header. Static text */
const char *game_movie_age(void);
/* A setting a movie recorded by its old number (HOS_OPT_*), set by key as the menu sets it (at the next acquire
   phase): 1 set, 0 no such setting */
int game_movie_setting(int legacy_id, int value);
/* That setting's value now by its old number, for a recording: 1 with *value (as game_setting_get reads it), 0 no such
   setting */
int game_movie_setting_value(int legacy_id, int *value);

/* ---- the renderer's table (host/rx_backend.c's MkwVkHost): the Insert menu's Cheats page, the performance summary (the
   Mods page's: below) */
/* The cheats of the mods (the cheats system mod): cheat i, 0 past the end (kind: MKWVK_CHEAT_*; the texts stay valid for
   the run); a data cheat switched on or off, made at the mod's next frame. Any thread */
int hos_cheat_info(int i, const char **name, const char **mod, const char **note, int *kind, int *on);
void hos_cheat_set(int i, int on);
/* A Debug tab action (the menu's code: 2 to 4 mark, return, clock, 100 + an hour, 200 + a pouch change, 999 the age...),
   taken at Link's next update: 1 taken, 0 refused (the cheats mod off, or the Debug tools) or nothing. Any thread */
int game_cheat_action(int code);
const char *hos_perf_info(char *map, int cap, int64_t movie[5], float pose[5], int *has_pose);
void hos_perf_tracking(int enabled);

/* ---- the Insert menu's Mods tab: the loader's rows (game/crates/api loader::tab), one snapshot at a time. Every
   string and array is the snapshot's and stays valid until the next game_mods_snapshot call */
enum { GAME_MOD_OFF, GAME_MOD_STARTING, GAME_MOD_RUNNING, GAME_MOD_WAITING, GAME_MOD_STOPPED, GAME_MOD_FAILED,
       GAME_MOD_NOT_LOADED, GAME_MOD_CANNOT, GAME_MOD_FILES };                       /* GameModPage.status */
enum { GAME_MOD_SETTING_TOGGLE, GAME_MOD_SETTING_CHOICE, GAME_MOD_SETTING_SLIDER, GAME_MOD_SETTING_NUMBER,
       GAME_MOD_SETTING_TEXT, GAME_MOD_SETTING_KEYBIND, GAME_MOD_SETTING_COLOR };
enum { GAME_MOD_SCOPE_GLOBAL, GAME_MOD_SCOPE_PROFILE, GAME_MOD_SCOPE_SAVE };
enum { GAME_PROMPT_ENABLE, GAME_PROMPT_START, GAME_PROMPT_UPDATE, GAME_PROMPT_REQUEST };
typedef struct GameModSetting {
    const char *id, *label, *help;             /* help "" none */
    int type, scope;                           /* GAME_MOD_SETTING_*, GAME_MOD_SCOPE_* */
    int restart, secret, editable;
    int noptions; const char *const *options;
    double min, max, step; int has_min, has_max;
    const char *unit; int max_length;
    int on; double number; const char *text, *key, *pad;   /* its value now, by type */
    int is_default;
} GameModSetting;
typedef struct GameModPermission {
    const char *name, *told;                   /* as the manifest names it; what the player is told */
    int risk;                                  /* 0 low, 1 medium, 2 high, 3 unsafe */
    int optional, granted;
} GameModPermission;
typedef struct GameModPage {
    const char *id, *name, *version, *author, *state;
    int running, settings, permissions;
    double frame_ms, frame_avg_ms;
    int status, live, can_restart;             /* GAME_MOD_* */
} GameModPage;
typedef struct GameModPrompt {
    const char *mod_id, *mod_name, *version;
    int kind, count;                           /* GAME_PROMPT_*; the permissions asked for */
    const char *const *names; const char *const *told; const int *risks;
    uint32_t serial;                           /* the answer names it (never 0) */
} GameModPrompt;
typedef struct GameModRow {
    const char *id, *detail, *note;            /* id: what an edit names it by */
    int enabled, live, system, required;
    int asks; const char *warning;             /* its code waits for the player's acceptance (edit op 4) */
    int build;                                 /* waits for a build (its sites, its ExeFS patches) */
    int ndependents; const char *const *dependents;   /* running mods that need it: asked before it goes off */
    int has_page; GameModPage page;            /* a manifest mod's */
    int nsettings; const GameModSetting *settings;
    int has_debug_key; GameModSetting debug_key;
    int npermissions; const GameModPermission *permissions;   /* required, then optional */
    const char *cheats_folder;                 /* its folder's name when it brings cheats (hos_cheat_info's mod), "" none */
    const char *modules;                       /* what the build did with its code modules (exefs/subsdk*), "" none */
    const char *changes;                       /* a page's: what its last stop undid of its writes, while off (NULL, "" none) */
} GameModRow;
/* Longshot's own registries as the game resolves them (game/crates/api services/shared.rs; Modding API spec 9.8): the
   Mods tab's Keybinds, Commands and HUD pages. A binding: a keybind setting of a running mod's (setting 1: rebound by
   game_mod_setting_set(mod_id, action, ...)) or a "keybinds" entry, and the bindings it shares a key or a chord with */
typedef struct GameModKeybind {
    const char *mod_id, *action, *label, *key, *pad;   /* key, pad "" none */
    int setting;
    int nclashes; const int *clashes;          /* places in GameModsSnapshot.keybinds */
} GameModKeybind;
enum { GAME_ARG_TOGGLE, GAME_ARG_CHOICE, GAME_ARG_NUMBER, GAME_ARG_TEXT };
typedef struct GameModCommandArg {
    const char *name, *label;
    int kind;                                  /* GAME_ARG_* */
    int noptions; const char *const *options;  /* a choice's */
    double min, max, step;                     /* a number's (step 0: any) */
    int on; double number; const char *text;   /* its default: a toggle's, a number (a choice's index), a text */
} GameModCommandArg;
/* A command of the palette: run by game_mod_setting_set(mod_id, GAME_MOD_COMMAND_KEY,
   JSON {"id": <id>, "args": {<name>: <value>, ...}}) (an argument left out is its default) */
typedef struct GameModCommand {
    const char *mod_id, *id, *label, *help;    /* help "" none */
    int nargs; const GameModCommandArg *args;
} GameModCommand;
/* One of a mod's HUD roots: moved or hidden by game_mod_setting_set(mod_id, GAME_MOD_HUD_KEY,
   JSON {"key": <key>, "region": <a Hud region name, or null: its own>, "hidden": <bool>}), kept in the mod's store */
typedef struct GameModHudRoot {
    const char *mod_id, *key, *label;
    int region;                                /* the mod's own, MKWVK_UI_REGION_* */
    int moved_to;                              /* where the player put it, -1 its own */
    int hidden;
} GameModHudRoot;
#define GAME_MOD_COMMAND_KEY "$command"
#define GAME_MOD_HUD_KEY "$hud"
typedef struct GameModsSnapshot {
    uint64_t serial;                           /* one more each one published */
    uint64_t edits;                            /* the menu's edits taken when it was built */
    uint64_t changed;                          /* 0, or a number for the order and switches (restart to apply) */
    int list_bad, unsaved;                     /* the profile's profile.json is not a list; the last change could not be written */
    int count; const GameModRow *rows;         /* the list's order, system mods first */
    int has_prompt; GameModPrompt prompt;      /* the permission prompt waiting, drawn above everything */
    int nkeybinds; const GameModKeybind *keybinds;   /* the Keybinds page: every running mod's, in load order */
    int ncommands; const GameModCommand *commands;   /* the Commands page: the palette */
    int nhud; const GameModHudRoot *hud;             /* the HUD page */
    int shared_refused;                        /* entries of those registries left out as malformed */
    uint32_t reload_paths;                     /* changed paths the map loaded: the list offers its reload (op 6); 0 none */
    int reload_busy; const char *reload_why;   /* a reload under way; the last one's failure, "" none */
    int safe_start;                            /* a Safe start (no mods but Longshot's "always" ones): 0 not, 1 set for the
                                                  game (HOS_NO_MODS: a restart keeps it), 2 the tab's (op 7), this start's */
    int nrebuild;                              /* mods on whose code waits for a build: a restart goes through the builder */
    int builder;                               /* the game has a channel to the builder that started it: such a restart can
                                                  build the game (0: the code waits until the game is started by it) */
} GameModsSnapshot;
/* The newest rows (reading 1: the tab is open, its rows built again each frame while it is). The renderer's menu
   thread, one caller */
const GameModsSnapshot *game_mods_snapshot(int reading);
/* An edit, queued for the next acquire phase (the menu's thread): op 0 off, 1 on, 2 up a place, 3 down a place, 4
   accept its code's warning, 5 start again (a mod stopped or failed). The tab's own, made at once (id not read): op 6
   reloads the map (made at the next frame, when one is offered), 7 asks for a Safe start at the next start, once (the
   menu then restarts the game) */
void game_mod_edit(const char *id, int op);
/* A mod's setting's new value as JSON (NULL: its default again): 1 queued, 0 not one of its values. Its debug key's
   row is key "$debugKey"; GAME_MOD_COMMAND_KEY runs a command of the palette and GAME_MOD_HUD_KEY moves a HUD root (their
   JSON above) */
int game_mod_setting_set(const char *id, const char *key, const char *json);
/* An optional permission switched on its page */
void game_mod_permission_set(const char *id, const char *name, int on);
/* The player's answer to the prompt numbered serial (ignored when it is not the one waiting any more) */
void game_mod_prompt_answer(uint32_t serial, int allow);
/* Whether a restart the menu asked goes through the builder: 1 when a mod on waits for a build and the builder that
   started the game took restart_to_apply over its channel (it builds the game and starts it again: the host exits with
   0), else 0 (the host starts the game again as before). game/crates/longshot-game rebuild.rs; host/hos_relaunch.c, at
   the window's close for a restart */
int game_restart_via_builder(void);

/* ---- files (host/nn_fs.c, host/prompts.c): what the mods replace, and the stand-ins for damaged files. Any thread */
int hos_mods_romfs(const char *rel, char *out, size_t cap);   /* the mods' file served for a RomFS path: 1, or 0 the game's */
int hos_mods_file(const char *rel, char *out, size_t cap);    /* a mod's own file of the path, before the button prompts' */
/* fn(arg, name, is_dir, size) for each mods' entry directly in the RomFS folder rel (all 0: only those the game's own
   folder does not list): how many */
int hos_mods_dir_extras(const char *rel, int all, void (*fn)(void *, const char *, int, uint64_t), void *arg);
int hos_stand_in_damaged(const char *guest, char *path, size_t cap);   /* a damaged texture of an incomplete dump: its stand-in */

/* ---- audio: the mods' own sounds mixed into the game's output (host/nn_audio.c) */
/* frames frames of channels interleaved 16-bit samples at 48 kHz (the mods' bus goes to the first two), after the
   game's frame and before the player's volume. The audio thread; nothing is done with no mod sound playing */
void game_audio_mix(int16_t *pcm, size_t frames, int channels);

/* ---- the game's settings: every setting the system mods declare (game/DESIGN.md "Settings"), laid out by the Game
   settings system mod, each with a getter, a setter and its value's text. The game side keeps their values (a setting is
   its mod's; a set is made at the next acquire phase) and their lines of longshot_options.ini (game_options_* below);
   the renderer only draws them, in place by key. */
enum { GAME_SETTING_TOGGLE = 0, GAME_SETTING_SLIDER = 1, GAME_SETTING_CHOICE = 2, GAME_SETTING_BUTTON = 3,
       GAME_SETTING_TEXT = 4, GAME_SETTING_KEYBIND = 5, GAME_SETTING_HEADING = 6 };
typedef struct GameSettingRow {
    const char *key;           /* its line in longshot_options.ini: never changed (tests/test_menu_ini_keys.py FROZEN) */
    const char *label, *help;
    const char *tab, *heading; /* where it goes: a tab ("gameplay"), a heading's key ("" the tab's top) */
    const char *after, *before;/* placement beside another row by key (NULL: none) */
    int order;
    int kind;                  /* GAME_SETTING_* */
    int lo, hi, step;          /* a slider's range; a choice's 0 .. nchoices - 1 */
    const char *const *choices;
    int nchoices;
    int restart, preset_exempt;
    int shown;                 /* shown now (a row with a shown_if setting off is not) */
    const char *mod_id;        /* the system mod whose setting it is ("system/<name>") */
    int default_value;         /* its default, as game_setting_get gives a value (a bug report's "default:") */
} GameSettingRow;
/* The rows: valid until game_settings_generation has changed twice. Any thread */
uint64_t game_settings_generation(void);
int game_setting_count(void);
const GameSettingRow *game_setting_row(int i);   /* NULL past the last */
/* A row's value as an int (a toggle 0 or 1, a choice's index, a slider's value), and setting it as the player does */
int game_setting_get(const char *key);
void game_setting_set(const char *key, int value);
/* (into out, cap bytes; "" none) */
void game_setting_text(const char *key, int value, char *out, size_t cap);
void game_setting_hint(const char *key, int value, char *out, size_t cap);
/* The options file read at start: each key and its text as the file holds it (the renderer's ini reader hands over
   every line it does not own; any thread, before game_init too). The game's keys to write back: those the game side
   read or set (index i, NULL past the last; index 0 takes a new list), their text, and whether a key is one of them
   (the renderer's writer leaves those out of the file's lines it keeps, so no key is written twice) */
void game_options_load(const char *key, const char *value);
const char *game_options_key(int i);
void game_options_value(const char *key, char *out, size_t cap);
int game_options_has(const char *key);

/* ---- post-process passes: the mods' screen effects and output effects; the renderer draws them, the game decides which
   (game/DESIGN.md, "The post-process interface"; MkwVkHost version 60: GamePass has no params) */
/* (1 and 2 were the CRT filter's and colour vision's, output effects of game/mods/crt and game/mods/colour-vision now) */
typedef enum { GAME_PASS_SHADER = 3, GAME_PASS_OUTPUT_FX = 4 } GamePassKind;
typedef enum { GAME_PASS_BEFORE_UPSCALE = 0, GAME_PASS_AFTER_UPSCALE = 1, GAME_PASS_OUTPUT = 2, GAME_PASS_PRESENT = 3 } GamePassPoint;
/* An output effect's pass (GAME_PASS_OUTPUT_FX, at GAME_PASS_PRESENT: gfx.outputEffect, MkwVkHost version 58): the image it
   draws, what it samples at each binding, and the params the renderer writes into its block each frame */
enum { GAME_OUT_SIZE_OUTPUT = 0, GAME_OUT_SIZE_SCALE = 1, GAME_OUT_SIZE_LINES = 2 };
enum { GAME_OUT_RGBA16F = 0, GAME_OUT_RGBA8 = 1, GAME_OUT_RGBA32F = 2 };
enum { GAME_OUT_FROM_PREVIOUS = 0, GAME_OUT_FROM_PICTURE = 1, GAME_OUT_FROM_STEP = 2 };
/* SourceSize, OutputSize, FinalViewportSize (vec4: width, height, 1/width, 1/height), hdr, paperWhite, peakNits,
   worldDrawn (float; version 59) */
enum { GAME_FILL_SOURCE_SIZE = 1, GAME_FILL_OUTPUT_SIZE = 2, GAME_FILL_FINAL_VIEWPORT_SIZE = 3, GAME_FILL_HDR = 4,
       GAME_FILL_PAPER_WHITE = 5, GAME_FILL_PEAK_NITS = 6, GAME_FILL_WORLD_DRAWN = 7 };
/* When an output effect is drawn (GamePass.when, version 59): every frame, only in frames that drew the game's 3D world (in
   the last 3 presents), only in those that did not */
enum { GAME_OUT_ALWAYS = 0, GAME_OUT_WORLD = 1, GAME_OUT_NO_WORLD = 2 };
enum { GAME_OUT_INPUTS = 4, GAME_OUT_FILLS = 8 };
typedef struct {
    uint32_t from;               /* GAME_OUT_FROM_* */
    uint32_t step;               /* GAME_OUT_FROM_STEP: that pass's index, before this one */
    uint32_t nearest;            /* sampled nearest (0: linear) */
    uint32_t black_edge;         /* outside it reads opaque black (0: its edge) */
} GameOutInput;
typedef struct {
    uint32_t what;               /* GAME_FILL_* */
    uint32_t offset;             /* bytes into the block */
} GameOutFill;
typedef struct {
    uint32_t size;               /* GAME_OUT_SIZE_*: the last pass's is the output's whatever this says */
    float scale;                 /* SCALE: a share of the output each side */
    uint32_t lines;              /* LINES: its height, as wide as the output's aspect makes it */
    float max_scale;             /* LINES: at most this share of the output's height (0: no cap) */
    uint32_t format;             /* GAME_OUT_RGBA16F, _RGBA8, _RGBA32F (62) (not the last pass's: the stage's) */
    uint32_t ninputs;
    GameOutInput inputs[GAME_OUT_INPUTS];   /* binding i samples inputs[i] */
    uint32_t nfills;
    GameOutFill fills[GAME_OUT_FILLS];
} GameOutStep;
typedef struct {
    uint64_t id;                 /* stable while the pass lives */
    uint32_t kind, point;        /* GamePassKind, GamePassPoint */
    int32_t order;               /* lower first at one point */
    const char *code;            /* GAME_PASS_SHADER: GLSL fragment source (UTF-8), else NULL */
    uint32_t code_len;
    const uint32_t *spirv;       /* GAME_PASS_SHADER: its SPIR-V, checked against the effects' template, else NULL */
    uint32_t spirv_words;
    const uint8_t *block;        /* GAME_PASS_SHADER: its params' push constant block, else NULL */
    uint32_t block_len;
    int32_t enabled;             /* drawn (a mod's effect switched off stays listed) */
    uint32_t revision;           /* moves on with each change of its params or its switch */
    const char *owner;           /* the mod whose pass it is */
    /* GAME_PASS_OUTPUT_FX (MkwVkHost version 58): one entry a pass, listed together in their order under the effect's id */
    uint32_t step, steps;        /* this pass's index in its effect, and how many it has */
    uint32_t hdr;                /* the effect takes linear nits while the game presents HDR (0: the SDR picture only; 1 in
                                    half floats, 2 in full floats where the GPU is not small: version 62) */
    uint32_t when;               /* GAME_OUT_ALWAYS, _WORLD, _NO_WORLD (version 59) */
    float split;                 /* the before/after line, 0 to 1 of the width, the effect right of it; below 0 none (61) */
    const GameOutStep *out;      /* GAME_PASS_OUTPUT_FX: the pass's images; else NULL */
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

/* ---- the mods' world layer (gfx.world): shapes the renderer draws in the scene (gpu/vk/world_list.h makes them its
   primitives, gpu/vk/vk_world_layer.cpp draws them; MkwVkHost version 55) */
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
    uint64_t image_id;           /* its image's id, never another image's in a run (the renderer's texture of it); 0 none */
} GameWorldDraw;
typedef struct {
    uint64_t generation;
    uint32_t count;
    const GameWorldDraw *draws;
} GameWorldList;
/* The shapes to draw this frame. Any thread; the list stays valid until the generation changes twice */
const GameWorldList *game_world_draws(void);
/* The world layer's models (gfx.world.model): a mod's glTF model (game/crates/content assets::gltf, read by
   api::services::models) drawn at a transform in its base colours. Each names its mesh, which the renderer copies once
   by its id (gpu/vk/world_models.h) and draws in the scene with the shapes (MkwVkHost version 56) */
enum { GAME_MODEL_OPAQUE = 0, GAME_MODEL_MASK = 1, GAME_MODEL_BLEND = 2 };
typedef struct {
    uint32_t first, count;       /* its triangles: count indices (a multiple of 3) from first in the mesh's */
    float color[4];              /* its base colour factor, linear RGBA 0 to 1 */
    int32_t texture;             /* its base colour texture, an index into the mesh's textures; -1 none */
    uint32_t alpha;              /* GAME_MODEL_* */
    float cutoff;                /* MASK: drawn where its alpha is at least this */
} GameModelPart;
typedef struct {
    uint32_t width, height;
    const uint8_t *rgba;         /* RGBA8 in sRGB, rows top first, width x height */
} GameModelTexture;
typedef struct {
    uint64_t id;                 /* never another mesh's in a run: the renderer keeps its copy and buffers by it */
    uint32_t vertex_count, index_count, part_count, texture_count;
    const float *vertices;       /* 8 floats a vertex: position (metres, the model's own space), normal, uv */
    const uint32_t *indices;     /* three a triangle, counter-clockwise from its front, each below vertex_count */
    const GameModelPart *parts;
    const GameModelTexture *textures;
} GameModelMesh;
typedef struct {
    uint64_t id;                 /* its shape's, stable while it lives */
    const GameModelMesh *mesh;
    float transform[12];         /* the world from its own space: 3 rows of 4, rotation and scale, then the position */
    float color[4];              /* a tint its colours are multiplied by, RGBA 0 to 1, sRGB (as GameWorldDraw's) */
    uint32_t occlude;            /* 0 hidden behind the scene, 1 faded, 2 drawn over it */
    float max_distance, fade;    /* not drawn past max_distance from the eye, faded over its last fade */
} GameWorldModel;
typedef struct {
    uint64_t generation;         /* the shapes' (game_world_draws'): published with them */
    uint32_t count;
    const GameWorldModel *models;
} GameWorldModelList;
/* The models to draw this frame. Any thread; the list (and the meshes it names) stays valid until the generation
   changes twice */
const GameWorldModelList *game_world_models(void);

/* ---- the mods' network engine (host/broker_net.c; the broker too: it is the same binary, and reads the table, not the
   game's memory) */
/* The build's system mods' IPC endpoints' patterns (their mod.json's "ipc"), the only endpoints the network engine
   opens: pattern i (static), 0 past the last. Any thread, any process */
int game_system_ipc(int i, const char **pattern);

/* ---- the mods' UI (game/crates/longshot-game ui.rs over api::services::ui; the block's layout is gpu/vk/modui_snapshot.h,
   MKWVK_UI_SNAPSHOT_VERSION 11) */
struct MkwVkUiSnapshot;   /* (gpu/vk/modui_snapshot.h) */
struct MkwVkUiEvent;
/* The mods' UI to draw: the newest snapshot, the one returned before until a newer one is published (the older one
   then goes back to the game side, freed at its next build on the main thread). NULL while no mod has mounted
   anything; one relaxed load while nothing changed. The renderer's thread that presents, one caller */
const struct MkwVkUiSnapshot *game_ui_snapshot(void);
/* An event of the renderer's for the mod that owns a node, copied (its text too) for the next frame: at most 256
   waiting, the rest dropped and counted. Any thread */
void game_ui_post(const struct MkwVkUiEvent *event);

/* ---- texture packs (gfx.textures): the textures the packs that are on replace, given to the renderer by MkwVkHost
   (version 54; gpu/vk/texture_pack.h has the renderer's rules, docs/dev/reference/architecture.md#texture-packs-replace-at-upload
   the why, assets/modding/docs/textures.md a pack's format). Worked out by game_init, before the renderer starts, and fixed
   from then on: none when no pack is on (game/crates/longshot-game textures.rs over content::textures) */
/* The largest side a pack's image is given at */
#define GAME_TEXTURE_PACK_MAX_SIDE 8192u
/* One texture a pack replaces: its data's full hash, shape-free signature and size in the game's file (the numbers
   texture_pack.h's lookup makes of an upload), and for the log the texture ("<file>:<name>") and the mod */
typedef struct GameTextureReplacement {
    uint64_t hash, signature, size;
    const char *name, *mod;
} GameTextureReplacement;
/* Replacement i: 1 with it in *out (its strings live as long as the process), 0 past the last. Any thread */
int game_texture_replacement(int i, GameTextureReplacement *out);
/* Replacement i's image decoded to RGBA8 (*w x *h, at most max_side a side; 0: GAME_TEXTURE_PACK_MAX_SIDE), given back
   with game_texture_replacement_free; NULL when it cannot be read (the log says why). Any thread (the renderer's decode
   thread) */
void *game_texture_replacement_image(int i, uint32_t max_side, uint32_t *w, uint32_t *h);
void game_texture_replacement_free(void *pixels);

/* ---- memory the game side hands over */
void game_free(void *p);

/* ---- the process sandbox's broker (host/broker.c, host/broker_windows.c, host/broker_grants.c;
   docs/dev/reference/sandbox.md#the-broker): the game side's readers, called in the broker process, the game's own
   executable started again, where game_init never runs. Any thread, any process */
/* Whether id is a mod's id ("owner/name", as the loader takes one): 1 or 0 */
int game_mod_id_valid(const char *id);
/* What a mod.json's text (len bytes) declares of mods' network, when it is id's manifest (system: a system mod's, read as
   the loader reads system_mods/): each required permission that is a network one ("net:*", "net.lan", "net:<origin>",
   "ipc"; never an optional one) to each(ctx, GAME_NET_PERMISSION, it), then, for a system mod that requires ipc, each of
   its "ipc" patterns to each(ctx, GAME_NET_IPC, it); the strings valid for the call. 1, or 0 (nothing called) when it
   does not parse or is another id's */
enum { GAME_NET_PERMISSION = 0, GAME_NET_IPC = 1 };
int game_manifest_net(const char *text, size_t len, const char *id, int system,
                      void (*each)(void *ctx, int kind, const char *text), void *ctx);
/* A package's (a .lsmod, or a .zip with mod.json at its root; path UTF-8) mod.json of at most 1 MiB: its text, freed with
   game_free; NULL when it has none or it cannot be read */
char *game_package_manifest(const char *path);
/* (BROKER_TRUST) a confined game's request ("<id>\0<key>\0<value>\0", n bytes) to change the trust file at path (UTF-8,
   named before the game was confined), kept, written in place, when it narrows what the file holds (a grant taken back;
   code accepted and an unsafe grant added are refused: the game may have been taken over): 0 kept, 1 refused, 2 the file
   could not be read or written; why (cap bytes) says which */
int game_trust_record(const char *path, const void *payload, size_t n, char *why, size_t cap);

#ifdef __cplusplus
}
#endif

/* ---- the Debug tab's inventory items (the menu's Inventory page draws them, the cheats system mod edits them): OOT_CHEAT_ITEMS */
#include "oot_cheat_items.h"

#endif
