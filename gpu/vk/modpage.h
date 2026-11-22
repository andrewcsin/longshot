/* (longshot) A script mod's page in the Insert menu's Mods tab and the game's permission prompt (Modding API spec 11.5,
   12.4, 13): what the host's loader of script mods gives the menu (MkwVkHost version 45: mod_page, mod_setting,
   mod_setting_set, mod_permission, mod_permission_set, mod_prompt and mod_prompt_answer; gpu/vk/vk_api.h).
   host/modapi/modrt.h fills them (host/modapi/loader.c, settings.c, perms.c); gpu/vk/vk_menu.cpp draws them.

   Every string, and every array, is the host's and stays valid until the next call of the same function, which the menu
   makes from one thread. Plain C: the host's C and the renderer's C++ both include it. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A script mod's page: its header (the game draws it: name, version, author, the switch, permissions, frame time), then its
   declared settings drawn by the menu's own rows, or its mounted SettingsPage (the renderer finds it by id) */
typedef struct MkwVkModPage {
    const char *id;               /* its manifest id */
    const char *name, *version;
    const char *author;           /* "" when mod.json names none */
    const char *state;            /* one line: what it is doing, or what keeps it off */
    int running;                  /* its script runs now */
    int settings;                 /* its declared settings (mod_setting's k: 0 to settings - 1) */
    int permissions;              /* its permissions, then its optional permissions (mod_permission's k) */
    double frame_ms, frame_avg_ms;   /* its script's time in the last frame, and a running average; 0 when not running */
    /* (version 45) its state now, as the page shows it live, and what the player can do about it */
    int status;                   /* MKWVK_MOD_STATUS_* */
    int live;                     /* its switch takes effect at once (a script mod with nothing a start makes); 0: at the next
                                     start, as every other mod's */
    int can_restart;              /* stopped by its faults, or its entry failed: mod_restart starts it again */
} MkwVkModPage;

/* (version 45) A script mod's state (MkwVkModPage.status) */
enum { MKWVK_MOD_STATUS_OFF,         /* off */
       MKWVK_MOD_STATUS_STARTING,    /* on, starting at the next frame */
       MKWVK_MOD_STATUS_RUNNING,     /* its script runs */
       MKWVK_MOD_STATUS_WAITING,     /* on, waiting for the player to grant its permissions (the prompt asks) */
       MKWVK_MOD_STATUS_STOPPED,     /* stopped by its faults for this session (state: why) */
       MKWVK_MOD_STATUS_FAILED,      /* its entry module did not start (state: why) */
       MKWVK_MOD_STATUS_NOT_LOADED,  /* on, and the resolver does not load it (state: why: a mod it needs is off...) */
       MKWVK_MOD_STATUS_CANNOT,      /* on, and it cannot start here (state: why) */
       MKWVK_MOD_STATUS_FILES };     /* on, without a script: its files only */

/* A declared setting's type (host/mod_manifest.h ModSettingType's order), and its scope */
enum { MKWVK_SETTING_TOGGLE, MKWVK_SETTING_CHOICE, MKWVK_SETTING_SLIDER, MKWVK_SETTING_NUMBER, MKWVK_SETTING_TEXT,
       MKWVK_SETTING_KEYBIND, MKWVK_SETTING_COLOR };
enum { MKWVK_SETTING_GLOBAL, MKWVK_SETTING_PROFILE, MKWVK_SETTING_SAVE };

/* (snapshot version 10) mod_setting's and mod_setting_set's k for the host's row of a mod's debug page key, "Open debug
   page": a keybind kept in the mod's settings store ("$debugKey", never a declared id), no key and no button by default,
   for a mod whose manifest asks for ui.settings. Not counted in MkwVkModPage.settings: the menu shows it while the mod has
   a debug page mounted (vk_modui.h modui_has_debug), and reads it for the key that opens the page in play */
#define MKWVK_MOD_SETTING_DEBUG_KEY 0x10000

/* One declared setting, as its row shows it, with its value now */
typedef struct MkwVkModSetting {
    const char *id, *label;
    const char *help;             /* "" none */
    int type, scope;              /* MKWVK_SETTING_* */
    int restart;                  /* applies at the next start: the row says so */
    int secret;                   /* a text shown as dots */
    int editable;                 /* 0: shown, not changed here now (a save's setting while no save of the mod's is open) */
    int noptions;                 /* a choice's options */
    const char *const *options;
    double min, max, step;        /* a slider's; a number's when has_min, has_max (step 0: none) */
    int has_min, has_max;
    const char *unit;             /* "" none */
    int max_length;               /* a text's, in bytes */
    /* its value now: a toggle's on; a choice's index (number); a slider's or a number's number; a text's or a color's text
       ("#rrggbb"); a keybind's key and pad ("" none) */
    int on;
    double number;
    const char *text, *key, *pad;
    int is_default;               /* nothing stored: its default */
} MkwVkModSetting;

/* One permission of the mod's manifest, as the page lists it */
typedef struct MkwVkModPermission {
    const char *name;             /* as the manifest names it */
    const char *told;             /* what the player is told (the spec's 12.4), "" for one this Longshot does not have */
    int risk;                     /* 0 low, 1 medium, 2 high, 3 unsafe */
    int optional;                 /* in optionalPermissions: the player may switch it */
    int granted;
} MkwVkModPermission;

/* Why the game asks */
enum { MKWVK_PROMPT_ENABLE,       /* the player turned the mod on in the Mods tab */
       MKWVK_PROMPT_START,        /* it is on and waits for these to start */
       MKWVK_PROMPT_UPDATE,       /* a new version of it asks for more than the player granted */
       MKWVK_PROMPT_REQUEST };    /* it asks while it runs (permissions.request) */

/* The permission prompt waiting for an answer: drawn by the game above everything a mod can draw, answered only by the
   player's own keys, mouse or controller */
typedef struct MkwVkModPrompt {
    const char *mod_id, *mod_name, *version;
    int kind;                     /* MKWVK_PROMPT_* */
    int count;                    /* the permissions asked for */
    const char *const *names;     /* as the manifest names them */
    const char *const *told;      /* what each lets the mod do, in words */
    const int *risks;             /* MkwVkModPermission.risk */
    uint32_t serial;              /* this prompt's own number (never 0): the answer names it (mod_prompt_answer) */
} MkwVkModPrompt;

/* (version 46) The Mods tab from one snapshot: every row the tab reads, built by the host on the game's thread after its
   list or a row changes (a reload of the mods folder or mods.json, an edit, a mod's state) and published whole
   (MkwVkHost.mods_snapshot). Every string and array in it is the snapshot's own copy, unchanged while the renderer holds
   it: the game's thread rewrites its live rows, never these. An edit names a mod by its row's id, and a setting or a
   permission by its own id or name, resolved on the game's thread (MkwVkHost.mod_edit_id ...) */
typedef struct MkwVkModSnapSetting {
    int ok;                       /* mod_setting answered for this k */
    MkwVkModSetting s;
} MkwVkModSnapSetting;
typedef struct MkwVkModSnapPermission {
    int ok;
    MkwVkModPermission p;
} MkwVkModSnapPermission;
typedef struct MkwVkModRow {
    const char *id;               /* what the host calls the mod (mod_info's name): what an edit names it by */
    const char *detail, *note;    /* mod_info's */
    int enabled;
    int asks;                     /* mod_code's: its code waits for the player's acceptance, with warning */
    const char *warning;
    int build;                    /* mod_build's */
    int live;                     /* mod_live's */
    int dependents;               /* mod_dependents': how many running mods need it, their names */
    const char *dependent_names;
    int has_page;                 /* mod_page's, a script mod's page */
    MkwVkModPage page;
    int nsettings;                /* mod_setting's k from 0 (page.settings of them) */
    const MkwVkModSnapSetting *settings;
    int has_debug_key;            /* mod_setting's MKWVK_MOD_SETTING_DEBUG_KEY */
    MkwVkModSetting debug_key;
    int npermissions;             /* mod_permission's k from 0 (page.permissions of them) */
    const MkwVkModSnapPermission *permissions;
} MkwVkModRow;
typedef struct MkwVkModsSnapshot {
    uint64_t serial;              /* one more for each the host publishes */
    uint64_t edits;               /* the edits by id the host had taken when it built this one (applied, or refused) */
    int count;                    /* rows, in the list's order */
    const MkwVkModRow *rows;
    uint64_t changed;             /* mods_changed's answer when it was built (the menu's restart question) */
    int has_prompt;               /* mod_prompt's: a permission prompt waits, this one (its strings the snapshot's) */
    MkwVkModPrompt prompt;
} MkwVkModsSnapshot;

#ifdef __cplusplus
}
#endif
