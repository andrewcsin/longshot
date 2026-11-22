/* The game held still, and its 2D layer hidden, for mods (host/game/pause.c): what game.pause() and longshot/ui's
   hideGameHud() of the script mods (host/modapi/camera.c) stand on. docs/dev/reference/camera.md says how each was found.

     the pause  the game's own pause manager (the one its pause menu, its loads and its events ask): a pause is asked
                for by its type's name hash and counted, and while a type's count is above 0 the systems its row of the
                table System/CombinationDataTableData/Default_engine__system__PauseConfig marks stop (actors, effects,
                timers, sound, events, the UI's update...). The type taken is DebugPause, the developers' own: it stops
                the actors and the game's timers and keeps the 3D drawn. It also stops the game's camera, which would
                leave a mod's camera override nothing to write into: while a mod holds it, DebugPause's row is given
                the camera back (its bit cleared in the manager's copy of the row, put back after the release), as the
                game's ClickPause already has it (actors stopped, the camera running).
     the HUD    the game's 2D UI layer (Layer2D, one of the layers Main, UI_3D, Layer3D and Layer2D its event action
                OneShotSetLayerVisible shows and hides): hidden through that action, and what it was put back after.

   Both are asked for and given back on the game's main thread at the acquire phase (game_call's rule: a guest thread).
   With no mod holding either, nothing here runs (parity gate 5). tests/test_game_pause.py checks them over made-up
   guest memory (tests/game_pause_test.c). */
#ifndef LONGSHOT_GAME_PAUSE_H
#define LONGSHOT_GAME_PAUSE_H
#include <stdint.h>

/* the game's functions and data this service uses (build e0f3ccfa; another build may not have them: game_has) */
#define GAME_PAUSE_REQUEST 0x80b1b980ULL   /* the pause manager's request: (type hash) -> its count was 0 */
#define GAME_PAUSE_RELEASE 0x80b1ba70ULL   /* its release: (type hash) -> its count is 0 again */
#define GAME_PAUSE_MGR_SLOT 0x84eb7e38ULL  /* the pause manager (its request's and release's own) */
#define GAME_LAYER_SET_VISIBLE 0x82959180ULL   /* the event action OneShotSetLayerVisible's execute */
#define GAME_LAYER_NAMES_SLOT 0x84eb50a8ULL    /* (+0x38) the layers' names, as that action looks them up */
#define GAME_LAYER_LIST_SLOT 0x84ea1cf0ULL     /* the render layers (+0x20 the count, +0x28 the array) */

/* MurmurHash3 x86 32 of the names (game_flag_hash), as the game names them */
#define GAME_PAUSE_DEBUG 0x2d67e2daU        /* the pause type "DebugPause" */
#define GAME_PAUSE_ROW_CAMERA 0x06c42abfU   /* the row "Camera" */
#define GAME_LAYER_2D 0x450f9d67U           /* the layer "Layer2D" (OneShotSetLayerVisible's Layer parameter) */

/* What this build provides (bits of game_pause_features) */
enum {
    GAME_PAUSE_HOLD = 1u << 0,   /* game_pause_hold: the pause manager's request and release */
    GAME_PAUSE_HUD = 1u << 1,    /* game_hud_hide: OneShotSetLayerVisible */
    GAME_PAUSE_READ = 1u << 2,   /* game_pause_types: the pause manager read (its build: the request's address) */
    GAME_HUD_READ = 1u << 3,     /* game_hud_shown: Layer2D read (its build: OneShotSetLayerVisible's address) */
};
unsigned game_pause_features(void);

/* The game held still (on 1) or let go (on 0). Called at the first hold and after the last: 1 done; 0 when the game
   cannot now (no pause manager yet, no DebugPause in its table, not a guest thread: nothing was changed) */
int game_pause_hold(int on);
/* 1 while game_pause_hold(1) holds the game */
int game_pause_held(void);

/* The game's 2D layer hidden (on 1), or put back as it was (on 0): 1 done; 0 when it cannot now (no such layer yet, not a
   guest thread) */
int game_hud_hide(int on);
/* Each frame while hidden (the acquire phase): the layer hidden again if the game showed it (an event's action), and what
   it is put back to after made what the game last asked */
void game_hud_frame(void);

/* The game's pause types (the table's columns, docs/dev/reference/camera.md), as bits of game_pause_types' answer, in
   the order of game_pause_type_name. The pause menu asks for PreGamePause, GamePause and PostGamePause in turn; the game
   over screen GameOverPause; loads, warps and events the others */
enum {
    GAME_PAUSE_T_CLICK, GAME_PAUSE_T_DEBUG, GAME_PAUSE_T_EVENT_BANC_CHANGE, GAME_PAUSE_T_EVENT_DISABLE_CONTROLLER,
    GAME_PAUSE_T_EVENT_DISABLE_CONTROLLER_CAMERA, GAME_PAUSE_T_EVENT_PLAY_MOVIE, GAME_PAUSE_T_EVENT_SETUP_OR_RESTORE,
    GAME_PAUSE_T_GAME_OVER, GAME_PAUSE_T_GAME, GAME_PAUSE_T_LOADING, GAME_PAUSE_T_POST_GAME, GAME_PAUSE_T_PRE_GAME,
    GAME_PAUSE_T_RESET_GIMMICK, GAME_PAUSE_T_RESET_GIMMICK_FROM_SCRIPT, GAME_PAUSE_T_SCENE_BEGINNING,
    GAME_PAUSE_T_SCENE_TRANSITION, GAME_PAUSE_T_SYSTEM_WHILE_LOADING, GAME_PAUSE_T_UPDATE_BANC_RESOURCE,
    GAME_PAUSE_T_UPDATE_RESOURCE, GAME_PAUSE_T_WARP,
    GAME_PAUSE_TYPES
};
/* the types that are the game's own pause, as a player sees one: the pause menu's three and the game over screen's */
#define GAME_PAUSE_MENU_TYPES (1u << GAME_PAUSE_T_PRE_GAME | 1u << GAME_PAUSE_T_GAME | 1u << GAME_PAUSE_T_POST_GAME | \
                               1u << GAME_PAUSE_T_GAME_OVER)
/* a type's name ("GamePause"), NULL past the last */
const char *game_pause_type_name(int type);
/* The types whose count in the pause manager is above 0 now, as bits (1u << GAME_PAUSE_T_*), into *held: 1 read, 0 not (no
   manager yet, a table past any size; *held 0). DebugPause is counted too: a mod's game.pause() holds it. Every read
   bounded, any thread; one pass over the manager's entries (20 in this build) */
int game_pause_types(uint32_t *held);

/* Whether the game shows its 2D layer, as the game itself last had it: 1 shown, 0 hidden, -1 not read (no such layer yet).
   While game_hud_hide holds it hidden, what the game last asked for (the layer's bit is the mods' then) */
int game_hud_shown(void);

/* (for the checks) The pause manager's entry of a type (its address), 0 when none; the bit of a row, -1 when none */
uint64_t game_pause_entry(uint64_t mgr, uint32_t type);
int game_pause_row_bit(uint64_t mgr, uint32_t row);
/* The render layer of a name hash (its address), 0 when none */
uint64_t game_layer_of(uint32_t name);

#endif
