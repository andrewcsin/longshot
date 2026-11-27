/* The player's settings file, settings.toml (options_path.h; written by the game alone, which hands the host and the renderer
   its lines: game_options_value, game/game.h). Where it is:
   - the profile's settings/settings.toml (LONGSHOT_PROFILE, which longshot-builder's play sets: host/longshot_profile.h), the file
     every build the profile plays reads, so an update, a new build or another channel keeps the Insert menu's choices
     and the controls. The profile is the one place: no switch and no command line names another file (a developer's or a
     test's run plays a throwaway profile of its own, scripts/longshot_bridge.py);
   - without a profile (a developer's game folder, a test), beside the game (its longshot_options.ini from before read once by
     the game).
   Chosen with no side effect, before anything reads it. The build's own choice stays in the game folder's file: compile_shaders=,
   which longshot-builder writes there (gpu/vk/vk_draw.cpp compile_all). A game folder's file from before is copied once into the
   profile's settings/settings.ini when that has no settings (hos_options_carry), whole or not at all (host/hos_atomic_file.h): a
   kill in the copy leaves no file there, and the next start copies again; the game reads it into settings.toml. */
#include "hos_paths.h"   /* (first: windows.h, host/posix's on Linux) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "options_path.h"
#include "hos_atomic_file.h"
#include "longshot_profile.h"   /* (LONGSHOT_PROFILE: the profile's settings.ini) */

#ifdef _WIN32
#define SEP '\\'
#define SEP_S "\\"
#else
#define SEP '/'
#define SEP_S "/"
#endif

void hos_log(const char *fmt, ...);   /* (hos.h; declared here so a test builds this file alone) */

static const char options_name[] = "longshot_options.ini";   /* (the game folder's, from before; compile_shaders= there) */
static const char settings_name[] = "settings.toml";          /* (beside the game without a profile) */
static char old_file[HOS_PATH_CAP];   /* (the profile's settings/settings.ini: where hos_options_carry copies an old file) */
static char file[HOS_PATH_CAP];
static int chosen;

static int is_sep(char c) { return c == '/' || c == '\\'; }
static int absolute(const char *p) {
#ifdef _WIN32
    return is_sep(p[0]) || (p[0] && p[1] == ':');
#else
    return p[0] == '/';
#endif
}
/* the game folder, with its separator: 0 when not known */
static size_t game_folder(char *out, size_t cap) {
    DWORD n = hos_game_path_a(out, (DWORD)cap);
    if (!n || n >= cap) return 0;
    while (n && !is_sep(out[n - 1])) n--;
    out[n] = 0;
    return n;
}
/* folder/name (name NULL: folder itself) into file, made whole against base (with its separator; "" the working folder); file
   "" when too long */
static void put(const char *base, const char *folder, const char *name) {
    char whole[HOS_PATH_CAP];
    file[0] = 0;
    if (!absolute(folder)) {
        char cwd[HOS_PATH_CAP];
        if (!base[0]) {
            const DWORD n = GetCurrentDirectoryA(HOS_PATH_CAP, cwd);
            if (!n || n >= HOS_PATH_CAP - 1) return;
            if (!is_sep(cwd[n - 1])) cwd[n] = SEP, cwd[n + 1] = 0;
            base = cwd;
        }
        if (snprintf(whole, sizeof whole, "%s%s", base, folder) >= (int)sizeof whole) return;
        folder = whole;
    }
    const size_t n = strlen(folder);
    if (snprintf(file, sizeof file, "%s%s%s", folder, !name || (n && is_sep(folder[n - 1])) ? "" : SEP_S, name ? name : "") >=
        (int)sizeof file)
        file[0] = 0;
}

void hos_options_choose(void) {
    if (chosen) return;
    chosen = 1;
    file[0] = 0;
    char settings[HOS_PATH_CAP], game[HOS_PATH_CAP];
    if (longshot_profile_settings(getenv(LONGSHOT_PROFILE), SEP, settings, sizeof settings)) {
        /* (the profile's settings/ folder, its own: the confined game writes in it alone, the file beside itself then moved
           over, never left cut short. Made here, before the sandbox grants it; a settings.ini at the profile's top, from
           before the folder, moved in once) */
        char dir[HOS_PATH_CAP], old[HOS_PATH_CAP], ini[HOS_PATH_CAP];
        if (longshot_profile_settings_dir(getenv(LONGSHOT_PROFILE), SEP, dir, sizeof dir)) CreateDirectoryA(dir, NULL);
        if (!longshot_profile_settings_ini(getenv(LONGSHOT_PROFILE), SEP, ini, sizeof ini)) ini[0] = 0;
        if (ini[0] && longshot_profile_settings_old(getenv(LONGSHOT_PROFILE), SEP, old, sizeof old) &&
            GetFileAttributesA(settings) == INVALID_FILE_ATTRIBUTES && GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(old) != INVALID_FILE_ATTRIBUTES)
            (void)MoveFileExA(old, ini, 0);   /* (read into settings.toml by the game, settings_file::OLD_FILES) */
        snprintf(old_file, sizeof old_file, "%s", ini);
        put("", settings, NULL);   /* (absolute: the builder gives it so) */
        return;
    }
    if (game_folder(game, sizeof game)) put(game, settings_name, NULL);   /* (beside the game, its longshot_options.ini read once) */
}

const char *hos_options_file(void) { return file; }

/* Whether the file at path has a setting of the player's: a key=value line other than compile_shaders= (longshot-builder writes
   that one into a new folder before the game has started) */
static int has_settings(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int found = 0;
    while (!found && fgets(line, sizeof line, f)) {
        const char *eq = strchr(line, '=');
        found = eq && eq != line && strncmp(line, "compile_shaders=", 16);
    }
    fclose(f);
    return found;
}

/* Whether the file at path holds no settings: none there, or blanks alone (the sandbox makes the file empty before the game
   starts, host/sandbox_linux.c; the game reads it as none) */
static int no_settings(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 1;
    int c;
    while ((c = fgetc(f)) == ' ' || c == '\t' || c == '\r' || c == '\n') {}
    fclose(f);
    return c == EOF;
}

/* (a profile that cannot be written: this run's settings beside the game, its longshot_options.ini read by the game) */
static void keep_game_folder(void) {
    char game[HOS_PATH_CAP];
    if (game_folder(game, sizeof game)) put(game, settings_name, NULL);
}

void hos_options_carry(void) {
    static int done;
    if (done) return;
    done = 1;
    /* (where it is, for a report: longshot-builder share reads it from this line) */
    hos_log("options: the settings file is %s", file[0] ? file : "none (every setting at its default, nothing saved)");
    /* (only into a profile with no settings of either form; beside the game the game reads the old file itself) */
    if (!file[0] || !old_file[0] || !no_settings(file) || GetFileAttributesA(old_file) != INVALID_FILE_ATTRIBUTES) return;
    char from[HOS_PATH_CAP];
    const size_t g = game_folder(from, sizeof from);
    if (!g || snprintf(from + g, sizeof from - g, "%s", options_name) >= (int)(sizeof from - g)) return;
    if (!has_settings(from)) return;
    char folder[HOS_PATH_CAP];
    snprintf(folder, sizeof folder, "%s", file);
    char *slash = folder + strlen(folder);
    while (slash > folder && !is_sep(slash[-1])) slash--;
    if (slash > folder) {   /* (the builder made the profile: in case; its settings/ folder in it) */
        slash[-1] = 0;
        char up[HOS_PATH_CAP];
        snprintf(up, sizeof up, "%s", folder);
        char *s = up + strlen(up);
        while (s > up && !is_sep(s[-1])) s--;
        if (s > up) s[-1] = 0, CreateDirectoryA(up, NULL);
        if (!CreateDirectoryA(folder, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
            /* (a profile that takes no new folder: said by its own error, as a failed copy's) */
            hos_log("options: %s could not be copied to %s (error %lu): this run keeps the game folder's", from, old_file,
                    (unsigned long)GetLastError());
            keep_game_folder();
            return;
        }
    }
    if (hos_atomic_copy_file(from, old_file)) {
        hos_log("options: the settings in %s were copied to %s, which the game reads into %s, where every build the profile "
                "plays reads them now (the game folder's copy is no longer read, but for compile_shaders=)", from, old_file, file);
        return;
    }
    /* (a profile that cannot be written: this run reads and saves the game folder's, as before, and the next one tries again) */
    hos_log("options: %s could not be copied to %s (error %lu): this run keeps the game folder's", from, old_file,
            (unsigned long)GetLastError());
    keep_game_folder();
}
