/* (longshot, Windows) The process sandbox on Windows (docs/dev/reference/sandbox.md#windows, spec 12.2). The builder is the
   game's only start, its sandboxer and the starter of its broker (build_core::sandbox_windows). Every run (HOS_SANDBOX unset,
   1 or strict confine; 0 is off: the game never starts unconfined but by HOS_SANDBOX=0), the builder

   1. starts this program unconfined, in its job, as the broker (LONGSHOT_BROKER_SERVE: host/broker_windows.c
      hos_broker_win_main). It runs hos_main.c's start as the game would up to hos_sandbox_start, works out the plan here
      (hos_sandbox_broker_plan: the files the game writes at the top of folders made, the broker's roots opened, the plan
      said on stdout as `@@plan` lines), then serves the game;
   2. grants the ACLs the plan keeps (bin\, the shader store, the drivers' caches, DLSS's, the env and controller files),
      records them and takes back an older start's that the broker serves now, makes the "Longshot.Game" AppContainer
      profile (no capability: no network, spec 12.5), opens the .nup, and starts the game in it: STARTUPINFOEX with the
      container's SID and a handle list of exactly the pipes it needs, in the builder's job, its standard handles the
      builder's own pipes;
   3. takes the record's grants back at `longshot-builder sandbox-revoke`.

   Inside the container (the token says TokenIsAppContainer), hos_sandbox_start only connects to the broker (the pipe ends
   LONGSHOT_BROKER_HANDLES names), tells mods' network to use it, checks it can read what it needs
   (LONGSHOT_SANDBOX_NEEDS) and logs what the builder and the broker said (LONGSHOT_SANDBOX_NOTE). A process already in an
   AppContainer that is not ours (the Test Farm's) is confined and has no broker. Outside one, unless HOS_SANDBOX=0 or
   --prepare-shaders, the start ends: the builder did not confine it.

   Untried (docs/dev/reference/sandbox.md#windows has the list the Test Farm's sandbox check settles): Vulkan on each vendor's
   driver and D3D's, WASAPI output and capture, XInput and HID pads through SDL, the Steam overlay and other injected overlays,
   the drivers' shader caches' place inside a container. */
#ifdef _WIN32
#include "sandbox.h"
#include "hos_paths.h"   /* (first: windows.h; hos_game_path_w) */
#include <aclapi.h>
#include <sddl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker.h"
/* (mods' network: the engine's files come with it, game/DESIGN.md "The together step's network and IPC") */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#ifndef BROKER_HAS_NET
#define BROKER_HAS_NET 0
#endif
#include "hos_atomic_file.h"
#include "options_path.h"
#include "romfs_index.h"   /* (hos_romfs_index_nup_of: the player's .nup the RomFS is read from in place) */
#include "longshot_profile.h"   /* (LONGSHOT_PROFILE, LONGSHOT_DEV_MODS: the profile's list, trust file and mods) */
#include "save_dir.h"
#include "sandbox_win_plan.h"
#include "broker_files_windows.h"   /* (the broker's roots: the player's folders, opened for the game, no ACL changed) */
#include "hos_file_windows.h"      /* (inside: the game's file layer, which asks the broker) */
#define RECORD_NAME "sandbox_grants.txt"
#include "log_redact.h"


void hos_language_txt_ensure(void);   /* (host/nn_applet.c) */
#define LIST_MAX (1u << 20)                /* (a list's text at most: api::loader::list::LIST_MAX) */
const char *hos_nfc_dir(void);        /* (host/nn_nfp.c) */
extern const char *hos_user_dir;     /* (host/nn_fs.c: the saves' folder hos_main.c user_dir_early chose, before this) */

static int confined, network_closed, exit_code;
/* (the broker's plan: what the confined game must read, the drives with no ACLs) */
static char needs[SBXW_NEEDS_MAX], unprotected[64];
static char said[SBXW_NOTE_MAX + 1024];
static size_t said_n;

int hos_sandbox_confined(void) { return confined; }
int hos_sandbox_network_closed(void) { return network_closed; }
int hos_sandbox_lets_scripts(void) { return confined && network_closed; }   /* (a container reaches no other process's service) */
const char *hos_sandbox_held_why(void) {
    return confined && network_closed ? ""
                                      : "a player's script mod is held (the game plays without it): it runs only in the "
                                        "AppContainer, which this run is not in (the log's sandbox lines say why)";
}
int hos_sandbox_exit_code(void) { return exit_code; }
/* (the Mods tab's first line: hos_sandbox_note) */
static char note_text[640];
const char *hos_sandbox_note(void) { return note_text; }

static void say(const char *fmt, ...) {
    if (said_n + 2 >= sizeof said) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(said + said_n, sizeof said - said_n - 1, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    said_n += (size_t)n < sizeof said - said_n - 1 ? (size_t)n : sizeof said - said_n - 2;
    said[said_n++] = '\n';
    said[said_n] = 0;
}
void hos_sandbox_log(void) {
    void hos_log(const char *fmt, ...);
    for (char *line = said; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (*line) hos_log("%s", line);
        if (!end) break;
        *end = '\n';
        line = end + 1;
    }
}

/* ---- UTF-8 paths ---- */
static wchar_t *wide_of(const char *s) {
    if (!s) return NULL;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc((size_t)n * sizeof *w) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) free(w), w = NULL;
    return w;
}
static int utf8_into(const wchar_t *w, char *out, size_t cap) {
    return w && WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0;
}
static char pool[96][SBXW_PATH_MAX];   /* (the paths found: a few dozen; a full pool leaves a path out, which only denies more) */
static int pooled;
static const char *keep(const char *fmt, ...) {
    if (pooled >= (int)(sizeof pool / sizeof *pool)) return NULL;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(pool[pooled], SBXW_PATH_MAX, fmt, ap);
    va_end(ap);
    return n > 0 && n < SBXW_PATH_MAX ? pool[pooled++] : NULL;
}
static const char *env(const char *name) {
    wchar_t wn[64], w[SBXW_PATH_MAX];
    char v[SBXW_PATH_MAX];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wn, 64)) return NULL;
    const DWORD n = GetEnvironmentVariableW(wn, w, SBXW_PATH_MAX);
    if (!n || n >= SBXW_PATH_MAX || !utf8_into(w, v, sizeof v) || !*v) return NULL;
    return keep("%s", v);
}
static DWORD attrs(const char *p) {
    wchar_t *w = wide_of(p);
    const DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a;
}
static int exists(const char *p) { return p && attrs(p) != INVALID_FILE_ATTRIBUTES; }
static int is_dir(const char *p) {
    const DWORD a = p ? attrs(p) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
/* p made whole (against the working folder, as the game's own relative paths are) */
static const char *whole(const char *p) {
    if (!p || !*p) return NULL;
    wchar_t *w = wide_of(p), full[SBXW_PATH_MAX];
    const DWORD n = w ? GetFullPathNameW(w, SBXW_PATH_MAX, full, NULL) : 0;
    free(w);
    char out[SBXW_PATH_MAX];
    return n && n < SBXW_PATH_MAX && utf8_into(full, out, sizeof out) ? keep("%s", out) : NULL;
}
static void make_dirs(const char *p) {   /* (mkdir -p: a grant needs its folder there, as the game would make it later) */
    char path[SBXW_PATH_MAX];
    if (!sbxw_path_norm(p, path, sizeof path)) return;
    for (char *q = path + 3;; q++) {
        if (*q != '\\' && *q) continue;
        const char c = *q;
        *q = 0;
        wchar_t *w = wide_of(path);
        if (w) CreateDirectoryW(w, NULL);
        free(w);
        if (!c) break;
        *q = '\\';
    }
}
static char *read_small(const char *path, size_t cap, size_t *len) {
    wchar_t *w = wide_of(path);
    HANDLE f = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    char *t = (char *)malloc(cap + 1);
    DWORD n = 0;
    const BOOL ok = t && ReadFile(f, t, (DWORD)cap + 1, &n, NULL);
    CloseHandle(f);
    if (!ok || n > cap) return free(t), NULL;
    t[n] = 0;
    if (len) *len = n;
    return t;
}

/* ---- the files the game keeps its lists in ---- */
static int is_sep(char c) { return c == '\\' || c == '/'; }
/* a part of the profile (LONGSHOT_PROFILE, as the game side's loader reads it: game/crates/api/src/loader): its
   profile.json, the list of mods the game writes; its trust.json, read alone; its mods\, the manual mods. NULL without a
   profile: no player's mods, no list and no trust file */
static const char *profile_part(const char *name) {
    char p[SBXW_PATH_MAX];
    return longshot_profile_path(env(LONGSHOT_PROFILE), '\\', name, p, sizeof p) ? whole(p) : NULL;
}
/* the development mods' folders (LONGSHOT_DEV_MODS, joined by ';'), at most four, into out */
static void dev_mods_of(const char *out[4]) {
    const char *list = env(LONGSHOT_DEV_MODS);
    int k = 0;
    for (const char *p = list; p && *p && k < 4;) {
        const char *end = strchr(p, ';');
        const int n = end ? (int)(end - p) : (int)strlen(p);
        const char *d = n > 0 ? keep("%.*s", n, p) : NULL;
        if (d && is_dir(whole(d))) out[k++] = whole(d);
        p += n + (end ? 1 : 0);
    }
}
/* the player's .nup the RomFS is read from in place: named by the game files' index beside the image (the game folder's
   when started with nothing), read from its header now */
static const char *nup_of(const char *image, const char *game) {
    char dir[SBXW_PATH_MAX], nup[SBXW_PATH_MAX];
    snprintf(dir, sizeof dir, "%s", image ? image : game);
    if (image) {
        char *cut = NULL;
        for (char *q = dir; *q; q++)
            if (is_sep(*q)) cut = q;
        if (!cut) return NULL;
        *cut = 0;
    }
    const char *index = keep("%s\\longshot_romfs.idx", dir);
    if (index && !exists(index) && !image) index = keep("%s\\data\\longshot_romfs.idx", dir);   /* (an organized folder's, #2708) */
    return index && exists(index) && hos_romfs_index_nup_of(index, nup, sizeof nup) ? whole(nup) : NULL;
}

/* ---- the token ---- */
static int in_app_container(void) {
    HANDLE t = NULL;
    DWORD v = 0, len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return 0;
    const BOOL ok = GetTokenInformation(t, TokenIsAppContainer, &v, sizeof v, &len);
    CloseHandle(t);
    return ok && v;
}
int hos_sandbox_in_container(void) { return in_app_container(); }
/* how many capabilities the token holds: 0 is no network (internetClient and the private network's are capabilities); -1 not known */
static int token_capabilities(void) {
    HANDLE t = NULL;
    uint8_t buf[4096];
    DWORD len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return -1;
    const BOOL ok = GetTokenInformation(t, TokenCapabilities, buf, sizeof buf, &len);
    CloseHandle(t);
    return ok ? (int)((const TOKEN_GROUPS *)buf)->GroupCount : -1;
}
/* whether w's drive keeps permissions (NTFS: FILE_PERSISTENT_ACLS) */
static int on_acl_drive(const wchar_t *w) {
    wchar_t root[MAX_PATH + 1];
    DWORD flags = 0;
    return GetVolumePathNameW(w, root, MAX_PATH) && GetVolumeInformationW(root, NULL, 0, NULL, NULL, &flags, NULL, 0) &&
           (flags & FILE_PERSISTENT_ACLS);
}

/* ---- the folders, as the game will find them ---- */
typedef struct {
    const char *user, *romfs, *image;
    int user_chosen;   /* (the user folder is the one the game chooses itself, not --user's: the confined game is told it) */
} Found;
static void found_of(int argc, char **argv, const char *game, Found *f) {
    const char *user = NULL, *image = NULL, *romfs = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user = argv[++i];
        else if ((!strcmp(argv[i], "--compile-shaders") || !strcmp(argv[i], "--mod-tests")) && i + 1 < argc) i++;
        else if (argv[i][0] == '-' && argv[i][1] == '-') continue;
        else if (!image) image = argv[i];
    }
    memset(f, 0, sizeof *f);
    const int beside = !image && (exists(keep("%s\\image.bin", game)) || exists(keep("%s\\data\\image.bin", game)));   /* (data\\: an organized folder's, #2708) */
    /* (as hos_main.c's game_main: --user, else, started with nothing, the saves' own folder user_dir_early chose before this
       (saves_dir's: %APPDATA%\Longshot, or the game folder's user\ it kept), else user\ in the working folder) */
    f->user = user ? whole(user)
            : beside ? (hos_user_dir && *hos_user_dir ? whole(hos_user_dir) : keep("%s\\user", game))
                     : whole("user");
    f->user_chosen = !user && beside;
    f->romfs = romfs ? whole(romfs) : beside ? keep("%s\\romfs", game) : NULL;
    f->image = image ? whole(image) : NULL;
}
/* (as host/options_path.c has_settings: a key=value line other than compile_shaders=) */
static int has_settings(const char *text, size_t n) {
    (void)n;
    for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        const char *eq = strchr(line, '='), *end = strchr(line, '\n');
        if (eq && eq != line && (!end || eq < end) && strncmp(line, "compile_shaders=", 16)) return 1;
    }
    return 0;
}
/* A file the game writes at the top of a folder it may not write: made now when it is not there, as the game would make it
   (from its old place, carry, when that has what to carry), so its grant has a file to name; the game then writes it in place
   (host/hos_atomic_file.h does so where it cannot make the stand-in beside it) */
static void prepare_file(const char *path, const char *carry, int (*worth)(const char *text, size_t n), const char *empty_text) {
    if (!path || exists(path)) return;
    size_t n = 0;
    char *text = carry && strcmp(carry, path) ? read_small(carry, LIST_MAX, &n) : NULL;
    const int take = text && worth(text, n);
    free(text);
    if (take && hos_atomic_copy_file(carry, path)) return;
    hos_atomic_write(path, empty_text, strlen(empty_text));
}
static const char *if_there(const char *p) { return exists(p) ? p : NULL; }

/* ---- the record ---- */
/* the folders never granted, nor anything above them (the plan's and a record's never list): the player's own folders,
   Windows', Program Files, ProgramData, and the record's folder; NULL-ended in out (cap at least 10) */
static void never_of(const char *record_dir, const char **out, int cap) {
    static const char *const names[] = {"USERPROFILE", "APPDATA", "LOCALAPPDATA", "SystemRoot", "ProgramFiles", "ProgramFiles(x86)",
                                        "ProgramData", "PUBLIC"};
    int n = 0;
    for (size_t i = 0; i < sizeof names / sizeof *names && n + 2 < cap; i++)
        if (env(names[i])) out[n++] = env(names[i]);
    if (record_dir && n + 1 < cap) out[n++] = record_dir;
    out[n] = NULL;
}
/* the record's file in %LOCALAPPDATA%\Longshot\sandbox (sbxw_record_dir), its folder in *dir: NULL when there is none */
static const char *record_path(const char **dir) {
    char d[SBXW_PATH_MAX];
    *dir = NULL;
    if (!sbxw_record_dir(env("LOCALAPPDATA"), d, sizeof d)) return NULL;
    *dir = keep("%s", d);
    return *dir ? keep("%s\\" RECORD_NAME, d) : NULL;
}

/* ---- the plan, in the broker (host/broker_windows.c hos_broker_win_main) ----
   Said on stdout for the builder (build_core::sandbox_windows reads it, a line at a time, up to `@@plan end`):
     @@plan say<TAB><a line for the game's log>
     @@plan grant<TAB><access name><TAB><made: 0 or 1><TAB><path>    (an ACL the builder grants: host/sandbox_win_plan.h)
     @@plan nup<TAB><path>                                           (the .nup the builder opens and passes)
     @@plan needs<TAB><what the confined game must read, sbxw_needs_add's list>
     @@plan user<TAB><the user folder the game chose itself>          (LONGSHOT_SANDBOX_USER)
     @@plan temp<TAB><the user folder's temp\>                        (TMP and TEMP)
     @@plan record<TAB><the grants' record's file>
     @@plan fail<TAB><why the game cannot be confined>
     @@plan end
   No line holds a tab or a newline but those: a path with one is never planned (sbxw_path_norm refuses neither, so a
   path with one is dropped here) */
static void plan_line(const char *kind, const char *a, const char *b, const char *c) {
    for (const char *const *v = (const char *const[]){a, b, c, NULL}; *v; v++)
        if (strpbrk(*v, "\t\r\n")) return;
    printf("@@plan %s\t%s%s%s%s%s\n", kind, a, b ? "\t" : "", b ? b : "", c ? "\t" : "", c ? c : "");
}
static int plan_fail(const char *why) {
    plan_line("fail", why, NULL, NULL);
    printf("@@plan end\n");
    fflush(stdout);
    return 0;
}
static void plan_said(void) {
    for (char *line = said; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (*line) plan_line("say", line, NULL, NULL);
        if (!end) break;
        *end = '\n';
        line = end + 1;
    }
    said_n = 0, said[0] = 0;
}

int hos_sandbox_broker_plan(int argc, char **argv, char *game_out, size_t cap) {
    char game[SBXW_PATH_MAX];
    wchar_t wgame[MAX_PATH * 4];
    DWORD g = hos_game_path_w(wgame, MAX_PATH * 4);
    while (g && wgame[g - 1] != L'\\' && wgame[g - 1] != L'/') g--;
    if (g > 1) wgame[g - 1] = 0;
    if (g <= 1 || !utf8_into(wgame, game, sizeof game)) snprintf(game, sizeof game, ".");
    snprintf(game_out, cap, "%s", game);
    Found f;
    found_of(argc, argv, game, &f);
    /* the files the game writes at the top of folders it may not write, made first: the settings, the profile's
       profile.json, the items journal (the user folder's), language.txt; and the profile's trust.json, which it reads */
    const char *options = hos_options_file()[0] ? hos_options_file() : NULL;
    /* (settings.toml made empty: the game reads an empty one as none, and an older Longshot's file beside it into it, settings_file.rs
       OLD_FILES; never copied over, the old file's lines are not TOML) */
    prepare_file(options, NULL, has_settings, "");
    const char *mods_list = profile_part("profile.json");
    char items[SBXW_PATH_MAX];   /* (the mods' items journal, the user folder's: sbxw_plan grants it, once it is there) */
    static char trust[SBXW_PATH_MAX + 16];   /* (trust.json: read by the game alone; the builder keeps it, its `trust`) */
    const char *trust_at = profile_part("trust.json");
    snprintf(trust, sizeof trust, "%s", trust_at ? trust_at : "");
    make_dirs(f.user);   /* (the user folder first, for the journal: the game makes it at its start) */
    prepare_file(mods_list, NULL, NULL, "{\n  \"mods\": []\n}\n");
    if (trust[0]) prepare_file(trust, NULL, NULL, "{\n  \"mods\": []\n}\n");
    if (sbxw_items_file(f.user, items, sizeof items)) prepare_file(items, NULL, NULL, "");
    hos_language_txt_ensure();

    SbxwInput in;
    memset(&in, 0, sizeof in);
    in.game_dir = game, in.user_dir = f.user;
    in.organized = exists(keep("%s\\data\\image.bin", game));   /* (#2708's layout: sbxw_game_subdir) */
    {   /* (the exe's own folder: bin\, or the game folder for a development build) */
        static char program[SBXW_PATH_MAX];
        wchar_t wexe[MAX_PATH * 4];
        DWORD e = GetModuleFileNameW(NULL, wexe, MAX_PATH * 4);
        while (e && wexe[e - 1] != L'\\' && wexe[e - 1] != L'/') e--;
        if (e > 1 && e < MAX_PATH * 4) wexe[e - 1] = 0;
        if (e > 1 && utf8_into(wexe, program, sizeof program)) in.program_dir = program;
    }
    in.save_dir = hos_save_dir_chosen();   /* (the profile's saves/: chosen and made before this, hos_main.c main) */
    if (in.save_dir && hos_save_dir_share_root(in.save_dir))   /* (a container has no network: its saves would fail) */
        return plan_fail("the profile's saves folder is on a network share, which the AppContainer cannot reach (it has no network)");
    {   /* (the settings' own folder, a profile's settings\ or the game folder's without one: written whole beside the file, never
           the file alone in place) */
        static char settings_dir[SBXW_PATH_MAX];
        if (longshot_settings_folder_of(options, settings_dir, sizeof settings_dir) && is_dir(settings_dir))
            in.settings_dir = settings_dir;
    }
    in.mods_list = if_there(mods_list), in.mods_trust = trust[0] ? if_there(trust) : NULL;
    in.mods_dir = is_dir(profile_part("mods")) ? profile_part("mods") : NULL;
    dev_mods_of(in.dev_mods);
    {   /* (the builder's mod store, read: its blobs\ and versions\) */
        const char *store = whole(env("LONGSHOT_MOD_STORE"));
        const char *blobs = store ? keep("%s\\blobs", store) : NULL, *versions = store ? keep("%s\\versions", store) : NULL;
        in.mod_store[0] = blobs && is_dir(blobs) ? blobs : NULL;
        in.mod_store[1] = versions && is_dir(versions) ? versions : NULL;
    }
    in.romfs = is_dir(f.romfs) ? f.romfs : NULL;
    in.image = f.image && exists(f.image) ? f.image : NULL;
    in.nup = nup_of(f.image, game);
    in.local_appdata = env("LOCALAPPDATA");
    in.nfc_dir = whole(hos_nfc_dir());
    /* (the renderer's shader store, as gpu/vk/spirv_pack.h default_dir finds it; 0: none) */
    const char *store = env("LONGSHOT_SHADER_STORE");
    in.shader_store = store ? (strcmp(store, "0") ? whole(store) : NULL)
                            : env("LOCALAPPDATA") ? keep("%s\\Longshot\\shaders", env("LOCALAPPDATA")) : NULL;
    const char *ngx = env("LOCALAPPDATA") ? keep("%s\\Longshot\\ngx", env("LOCALAPPDATA")) : NULL;
    in.dlss_dirs[0] = is_dir(ngx) ? ngx : NULL;
    in.dlss_dirs[1] = is_dir(whole(env("RX_VK_DLSS_DIR"))) ? whole(env("RX_VK_DLSS_DIR")) : NULL;
    const char *record_dir = NULL, *record = record_path(&record_dir);
    const char *never[12];
    never_of(NULL, never, 12);
    for (int i = 0; i < 8 && never[i]; i++) in.never[i] = never[i];
    in.record_dir = record_dir;   /* (no grant at or above the record: the container never changes it) */
    in.extra_read[0] = if_there(whole(env("HOS_ENV_FILE")));
    in.extra_read[1] = if_there(whole(env("SDL_GAMECONTROLLERCONFIG_FILE")));
    static SbxwPlan plan;
    if (!sbxw_plan(&in, &plan))
        return plan_fail("the game folder is not on a drive this sandbox can grant (a share, or a path Windows takes otherwise)");
    for (int i = 0; i < plan.ndropped; i++) say("sandbox: not granted: %s (%s)", plan.dropped[i].path, plan.dropped[i].why);
    /* (what the confined game must read, probed at its start: the game folder, its user folder, the RomFS, an image from
       elsewhere; the .nup's handle is the builder's, and the builder adds the .nup itself when it cannot open it) */
    sbxw_needs_add(needs, sizeof needs, game);
    if (f.user && is_dir(f.user)) sbxw_needs_add(needs, sizeof needs, f.user);
    if (in.romfs) sbxw_needs_add(needs, sizeof needs, in.romfs);
    if (in.image) sbxw_needs_add(needs, sizeof needs, in.image);

    /* the broker's roots (the player's folders: no ACL changed), each folder made first */
    int rooted = 0;
    unprotected[0] = 0;
    bfw_roots_clear();
    for (int i = 0; i < plan.n; i++) {
        const SbxwGrant *gr = &plan.g[i];
        if (!gr->brokered) continue;
        if (gr->make) make_dirs(gr->path);
        if (!exists(gr->path) && !sbxw_access_is_file(gr->access)) continue;
        if (!bfw_root(gr->path, gr->access)) {
            say("sandbox: not served: %s (its folder could not be opened here)", gr->path);
            continue;
        }
        rooted++;
        wchar_t *w = wide_of(gr->path);
        if (w && !on_acl_drive(w)) sbxw_drive_note(unprotected, sizeof unprotected, gr->path);
        free(w);
        say("sandbox: allowed %s %s (%s), through the broker", sbxw_access_name(gr->access), gr->path, gr->why);
    }
    if (!rooted) return plan_said(), plan_fail("the broker could not open the game folder");
    if (unprotected[0])
        say("sandbox: WARNING: files on %s are not protected from mods (a drive with no permissions: FAT32 or exFAT); the "
            "game runs confined, a player's script mods with it. NTFS keeps them out", unprotected);
    plan_said();
    /* the grants that stay ACLs, for the builder (it makes the folders marked, grants, records and says each) */
    for (int i = 0; i < plan.n; i++) {
        const SbxwGrant *gr = &plan.g[i];
        if (!gr->brokered) plan_line("grant", sbxw_access_name(gr->access), gr->make ? "1" : "0", gr->path);
    }
    if (in.nup) plan_line("nup", in.nup, NULL, NULL);
    if (needs[0]) plan_line("needs", needs, NULL, NULL);
    if (f.user_chosen && f.user) plan_line("user", f.user, NULL, NULL);
    if (f.user) plan_line("temp", keep("%s\\temp", f.user), NULL, NULL);
    if (record) plan_line("record", record, NULL, NULL);
    printf("@@plan end\n");
    fflush(stdout);
    return 1;
}

/* (inside the container) connected to the broker, mods' network told to use it, the outer process's lines kept for the log */
static void inside(void) {
    char note[SBXW_NOTE_MAX * 3 + 1];
    static wchar_t w[SBXW_NOTE_MAX + 1];
    const DWORD n = GetEnvironmentVariableW(L"LONGSHOT_SANDBOX_NOTE", w, SBXW_NOTE_MAX + 1);
    if (n && n <= SBXW_NOTE_MAX && utf8_into(w, note, sizeof note))
        for (char *line = note; line && *line;) {
            char *end = strchr(line, '\n');
            const size_t len = end ? (size_t)(end - line) : strlen(line);
            if (sbxw_note_line_ok(line, len)) say("%.*s", (int)len, line);
            if (sbxw_note_line_ok(line, len) && len > 26 && !strncmp(line, "sandbox: WARNING: files on ", 27))
                snprintf(note_text, sizeof note_text, "Sandbox partial: files on %.*s", (int)(len - 27 < 500 ? len - 27 : 500), line + 27);
            line = end ? end + 1 : NULL;
        }
    confined = 1;
    const int caps = token_capabilities();
    network_closed = caps == 0;
    const int broker = hos_broker_launch(NULL);
    /* (the game's file layer: a file of the player's folders Windows refuses the container is asked of the broker. Before
       anything opens a file of the game's: the log is opened after this) */
    const int layer = broker && hos_file_hooks_install();
    /* (what it must read, through the layer: one it cannot ends it, and the start with it) */
    static char list[SBXW_NEEDS_MAX];
    const DWORD ln = GetEnvironmentVariableA(SBXW_NEEDS_ENV, list, sizeof list);
    size_t at = 0;
    char need[SBXW_PATH_MAX];
    while (ln && ln < sizeof list && sbxw_needs_next(list, &at, need, sizeof need)) {
        wchar_t *w = wide_of(need);
        HANDLE h = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, NULL)
                     : INVALID_HANDLE_VALUE;
        const DWORD e = GetLastError();
        free(w);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            continue;
        }
        fprintf(stderr, "sandbox: the confined game cannot read %s (error %lu): it does not start\n", need, (unsigned long)e);
        fflush(stderr);
        TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT);
    }
    SetEnvironmentVariableA(SBXW_NEEDS_ENV, NULL);

#if BROKER_HAS_NET
    int game_builder_net_running(void);   /* (game/game.h) */
    bnet_use_broker(game_builder_net_running, hos_broker_net_channel);   /* (the builder's engine; no builder: no link) */
#endif
    if (!broker && !getenv(BROKER_WIN_HANDLES_ENV))
        say("sandbox: in an AppContainer that is not Longshot's (no broker): no links or mods' network and local IPC");
    else if (!broker)
        say("sandbox: the broker could not be reached: no links or mods' network and local IPC");
    else
        say("sandbox: in the AppContainer, its broker reached (the player's files%s, links and folders, mods' network and local IPC)",
            layer ? "" : ": NOT reached, this Windows lacks a file function the layer replaces");
    if (caps != 0)   /* (host/hos_main.c game_set_confined: a container with no capability, or none of a player's scripts) */
        say("sandbox: the AppContainer holds %d capabilities (or they could not be read): the network may be open, and a "
            "player's script mod is held (the game plays without it)", caps);
}

// doc: docs/dev/reference/sandbox.md#windows
int hos_sandbox_start(int argc, char **argv) {
    const char *value = getenv("HOS_SANDBOX");
    const int mode = sbx_mode_of(value);
    int prepare = 0;
    for (int i = 1; i < argc; i++) prepare |= !strcmp(argv[i], "--prepare-shaders");
    if (getenv(BROKER_WIN_SERVE_ENV) && !in_app_container()) {   /* (the broker the builder started: its work, then its end) */
        exit_code = hos_broker_win_main(argc, argv);
        return 1;
    }
    switch (sbxw_decide(mode, in_app_container(), prepare)) {
    case SBXW_INSIDE: inside(); return 0;
    case SBXW_RUN:
        if (prepare) return 0;
        say("sandbox: off (HOS_SANDBOX=%s): the game runs with everything its user can do, and so do a player's script mods",
            value);
        snprintf(note_text, sizeof note_text, "Sandbox off (HOS_SANDBOX=%s): the game and a player's script mods run with "
                 "everything your account can do", value ? value : "");
        return 0;
    default: break;
    }
    /* (SBXW_REFUSE: to be confined, and not in the container: the builder starts the game in it, never the game itself) */
    fprintf(stderr, "sandbox: the game was not started in its AppContainer by the builder, and it never starts unconfined: "
                    "it does not start (start it with the builder; HOS_SANDBOX=0 runs it unconfined, for debugging)\n");
    return -1;
}
#else
typedef int sandbox_windows_unused;   /* (Linux: host/sandbox_linux.c) */
#endif
