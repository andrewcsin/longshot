/* (longshot) The game's side of a player's profile (docs/dev/reference/profiles.md): the folder LONGSHOT_PROFILE names,
   which longshot-builder's play gives the game it starts (builder/crates/build-driver/src/play.rs; its reader and
   writer of profile.json is builder/crates/launcher-profile):
     <profile>/profile.json   which profile it is; the game reads none of it (its start slot is handed over by the
                              builder as HOS_START_SLOT, build_core::game_env)
     <profile>/settings/      the game's settings, a folder of its own the confined game may write (its file written
                              beside itself and moved over, never left cut short): settings.toml, one table per mod
                              (game/crates/longshot-game/src/settings_file.rs). An older Longshot's settings.ini (at the
                              profile's top, or in settings/) is read once into it by the game (host/options_path.c)
     <profile>/saves/         the saves alone, save/<uid>/ and save-work/ (host/save_dir.h, host/nn_fs.c)
   These three come from the profile alone: no switch and no command line names another place (a developer's or a
   test's run plays a profile of its own, scripts/longshot_bridge.py). Everything else of the game's stays where it is
   without a profile: the user folder (the recordings, the mouse's sensitivity, the game's cache storage; --user names
   another), the game folder's logs/ and cache/ (longshot-game's layout.rs).
   Plain C, no system call: tests/test_game_start.py builds it alone. The Mod API's sandbox takes the same paths from
   here. */
#pragma once

#include <stddef.h>
#include <string.h>

/* The variable the builder gives the game its profile in (absolute): launcher_profile::SWITCH */
#define LONGSHOT_PROFILE "LONGSHOT_PROFILE"
/* The variable a dev run (longshot-builder mod run) gives the game extra mod folders in: the OS's path-separator-joined
   list (build_driver::play::DEV_MODS_VAR). The Mod API's game side links each folder's mod in beside the profile's. */
#define LONGSHOT_DEV_MODS "LONGSHOT_DEV_MODS"
#define LONGSHOT_PROFILE_SETTINGS_DIR "settings"
#define LONGSHOT_PROFILE_SETTINGS "settings.toml"   /* (in LONGSHOT_PROFILE_SETTINGS_DIR) */
/* An older Longshot's settings file, longshot_options.ini's lines: in LONGSHOT_PROFILE_SETTINGS_DIR, at the profile's top
   before that. The game reads it once into LONGSHOT_PROFILE_SETTINGS (settings_file::OLD_FILES) */
#define LONGSHOT_PROFILE_SETTINGS_OLD "settings.ini"
#define LONGSHOT_PROFILE_SAVES "saves"

/* <profile><sep><name> into out (the profile's trailing separators left out): 0 when there is no profile, or it does
   not fit */
static inline int longshot_profile_path(const char *profile, char sep, const char *name, char *out, size_t cap) {
    if (!profile || !profile[0]) return 0;
    size_t n = strlen(profile);
    while (n > 1 && (profile[n - 1] == '/' || profile[n - 1] == '\\')) n--;
    const size_t k = strlen(name);
    if (n + 1 + k + 1 > cap) return 0;
    memcpy(out, profile, n);
    out[n] = sep;
    memcpy(out + n + 1, name, k + 1);
    return 1;
}
/* The profile's saves/ (getenv(LONGSHOT_PROFILE) as profile) */
static inline int longshot_profile_saves(const char *profile, char sep, char *out, size_t cap) {
    return longshot_profile_path(profile, sep, LONGSHOT_PROFILE_SAVES, out, cap);
}
/* The profile's settings/ folder */
static inline int longshot_profile_settings_dir(const char *profile, char sep, char *out, size_t cap) {
    return longshot_profile_path(profile, sep, LONGSHOT_PROFILE_SETTINGS_DIR, out, cap);
}
/* settings/<file> of the profile */
static inline int longshot_profile_in_settings(const char *profile, char sep, const char *file, char *out, size_t cap) {
    char name[sizeof LONGSHOT_PROFILE_SETTINGS_DIR + 64];
    const size_t k = strlen(file);
    if (k + sizeof LONGSHOT_PROFILE_SETTINGS_DIR + 1 > sizeof name) return 0;
    memcpy(name, LONGSHOT_PROFILE_SETTINGS_DIR, sizeof LONGSHOT_PROFILE_SETTINGS_DIR - 1);
    name[sizeof LONGSHOT_PROFILE_SETTINGS_DIR - 1] = sep;
    memcpy(name + sizeof LONGSHOT_PROFILE_SETTINGS_DIR, file, k + 1);
    return longshot_profile_path(profile, sep, name, out, cap);
}
/* The profile's settings file, settings/settings.toml */
static inline int longshot_profile_settings(const char *profile, char sep, char *out, size_t cap) {
    return longshot_profile_in_settings(profile, sep, LONGSHOT_PROFILE_SETTINGS, out, cap);
}
/* An older Longshot's settings file in the settings/ folder, settings/settings.ini: read once by the game */
static inline int longshot_profile_settings_ini(const char *profile, char sep, char *out, size_t cap) {
    return longshot_profile_in_settings(profile, sep, LONGSHOT_PROFILE_SETTINGS_OLD, out, cap);
}
/* Where the settings file was before the settings/ folder: the profile's top (moved into settings/ once,
   host/options_path.c) */
static inline int longshot_profile_settings_old(const char *profile, char sep, char *out, size_t cap) {
    return longshot_profile_path(profile, sep, LONGSHOT_PROFILE_SETTINGS_OLD, out, cap);
}
/* The settings file's own folder (a profile's settings/, or the game folder's without one: host/options_path.c), the folder the
   sandbox grants so the file is written beside itself and moved over: file's parent into out when that is named
   LONGSHOT_PROFILE_SETTINGS_DIR, else 0 (no folder of its own: nothing granted, the file never written in place) */
static inline int longshot_settings_folder_of(const char *file, char *out, size_t cap) {
    if (!file || !*file) return 0;
    size_t n = strlen(file);
    while (n && file[n - 1] != '/' && file[n - 1] != '\\') n--;
    if (n < 2 || n > cap) return 0;
    n--;   /* (the separator) */
    size_t s = n;
    while (s && file[s - 1] != '/' && file[s - 1] != '\\') s--;
    const size_t k = sizeof LONGSHOT_PROFILE_SETTINGS_DIR - 1;
    if (n - s != k || memcmp(file + s, LONGSHOT_PROFILE_SETTINGS_DIR, k)) return 0;
    memcpy(out, file, n);
    out[n] = 0;
    return 1;
}
