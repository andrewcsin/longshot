/* (longshot) A script mod's page in the Insert menu's Mods tab, the game's permission prompt, and the dev overlay (Modding API
   spec 11.5, 12.4, 13): what the host's loader of script mods gives the menu (MkwVkHost version 39: mod_page, mod_setting,
   mod_setting_set, mod_permission, mod_permission_set, mod_prompt, mod_prompt_answer, mod_dev and mod_reload; gpu/vk/vk_api.h).
   host/modapi/modrt.h fills them (host/modapi/loader.c, settings.c, perms.c, dev.c); gpu/vk/vk_menu.cpp draws them.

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
} MkwVkModPage;

/* A declared setting's type (host/mod_manifest.h ModSettingType's order), and its scope */
enum { MKWVK_SETTING_TOGGLE, MKWVK_SETTING_CHOICE, MKWVK_SETTING_SLIDER, MKWVK_SETTING_NUMBER, MKWVK_SETTING_TEXT,
       MKWVK_SETTING_KEYBIND, MKWVK_SETTING_COLOR };
enum { MKWVK_SETTING_GLOBAL, MKWVK_SETTING_PROFILE, MKWVK_SETTING_SAVE };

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

/* A running mod as the dev overlay shows it */
typedef struct MkwVkModDev {
    const char *id;
    double frame_ms, frame_avg_ms, frame_max_ms;   /* its script's time: the last frame, a running average, the most */
    double heap_kb;               /* its heap in use */
    int subs, faults;             /* live subscriptions and callbacks; faults since it started */
    const char *last_error;       /* its last fault, "" none */
    int folder;                   /* it is a folder: it reloads when its files change */
} MkwVkModDev;

#ifdef __cplusplus
}
#endif
