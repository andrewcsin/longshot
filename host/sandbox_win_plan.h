/* (longshot) The Windows process sandbox's decisions, as plain C with no system call (host/sandbox_windows.c applies them;
   docs/dev/reference/sandbox.md#windows says what they mean for a player): whether this start relaunches itself into the
   AppContainer, which folders and files the container's SID is granted and how, the record of those grants the launcher can
   have taken back, the broker pipe's name and security descriptor, and the environment the confined game is started with.
   tests/test_sandbox_windows.py builds this header alone on the host, with made-up folders.

   Paths here are UTF-8, as the game's are, with '\' as the separator ('/' is taken for one and made '\'). A path the plan
   takes is absolute: a drive's ("C:\...") or none at all. A UNC path (\\server\share) is refused: a capability-free
   AppContainer has no way to the network, and so none to a share; a game folder there cannot be confined. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sandbox_plan.h"   /* (sbx_mode_of, sbx_should_confine: the same rule as Linux) */

/* ---- whether this start relaunches ----
   in_container: this process already runs in an AppContainer (the token says so: TokenIsAppContainer); prepare_only: the
   builder's --prepare-shaders, which runs no game; revoke: the launcher's --sandbox-revoke */
enum {
    SBXW_RUN = 0,        /* go on here, unconfined (HOS_SANDBOX=0, the builder's preparation) */
    SBXW_RELAUNCH = 1,   /* start the game again inside the AppContainer and stay outside as its broker */
    SBXW_INSIDE = 2,     /* already confined: a relaunched game, its restart or its crash window, or the Test Farm's own container */
    SBXW_REVOKE = 3,     /* take back the grants the record lists, and end */
};
static inline int sbxw_decide(int mode, int in_container, int prepare_only, int revoke) {
    if (revoke) return SBXW_REVOKE;
    if (in_container) return SBXW_INSIDE;   /* (whatever HOS_SANDBOX says: a container cannot be left from inside) */
    if (prepare_only) return SBXW_RUN;
    return sbx_should_confine(mode) ? SBXW_RELAUNCH : SBXW_RUN;
}
/* After a step of the relaunch failed: 1 the start goes on unconfined, 0 it ends. Always 0, whatever the mode: on Windows
   the game never starts unconfined but by HOS_SANDBOX=0, the player's own choice (the error says what failed) */
static inline int sbxw_failure_goes_on(int mode) {
    (void)mode;
    return 0;
}

/* ---- paths ---- */
#define SBXW_PATH_MAX 1024
/* p made the plan's form into out: '/' made '\', a "\\?\" prefix dropped, no '\' at the end (but a drive's root "C:\"), the
   drive letter upper-cased. 1, or 0 when it is not a drive's absolute path, has a "." or ".." part, a ':' past the drive's
   (an alternate stream), a character Windows refuses in a name, or does not fit */
static inline int sbxw_path_norm(const char *p, char *out, size_t cap) {
    if (!p || !cap) return 0;
    if (!strncmp(p, "\\\\?\\", 4) || !strncmp(p, "//?/", 4)) p += 4;
    const size_t n = strlen(p);
    if (n < 3 || n >= cap || n >= SBXW_PATH_MAX) return 0;
    const char d = p[0];
    if (!((d >= 'A' && d <= 'Z') || (d >= 'a' && d <= 'z')) || p[1] != ':' || (p[2] != '\\' && p[2] != '/')) return 0;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        char c = p[i] == '/' ? '\\' : p[i];
        const unsigned char u = (unsigned char)c;
        if (u < 0x20 || c == '"' || c == '<' || c == '>' || c == '|' || c == '*' || c == '?' || (c == ':' && i != 1)) return 0;
        if (c == '\\' && k && out[k - 1] == '\\') continue;   /* (a doubled separator is one) */
        out[k++] = c;
    }
    out[k] = 0;
    out[0] = (char)(d >= 'a' && d <= 'z' ? d - 32 : d);
    while (k > 3 && out[k - 1] == '\\') out[--k] = 0;
    /* (no "." or ".." part: what the plan grants is what it names) */
    for (size_t i = 2; i < k; i++) {
        if (out[i] != '\\') continue;
        const char *part = out + i + 1;
        const size_t m = strcspn(part, "\\");
        if ((m == 1 && part[0] == '.') || (m == 2 && part[0] == '.' && part[1] == '.')) return 0;
        if (m && (part[m - 1] == '.' || part[m - 1] == ' ')) return 0;   /* (Windows drops these: "a." is "a") */
    }
    return 1;
}
static inline char sbxw_fold(char c) { return (char)(c >= 'a' && c <= 'z' ? c - 32 : c); }
/* whether a (normalised) is b or lies under it, by NTFS's ASCII case folding */
static inline int sbxw_under(const char *a, const char *b) {
    size_t i = 0;
    for (; b[i]; i++)
        if (sbxw_fold(a[i]) != sbxw_fold(b[i])) return 0;
    return a[i] == 0 || a[i] == '\\' || (i == 3 && b[2] == '\\');   /* ("C:\" holds "C:\x") */
}
static inline int sbxw_same(const char *a, const char *b) { return sbxw_under(a, b) && sbxw_under(b, a); }
/* ---- the grants ---- */
enum {
    SBXW_READ = 1,      /* a folder: read, list and run, inherited by what is in it */
    SBXW_WRITE = 2,     /* a folder: read, write, make and remove (modify), inherited by what is in it */
    SBXW_FILE_RW = 3,   /* one file: read and write in place, nothing beside it */
    SBXW_FILE_READ = 4, /* one file: read */
};
static inline const char *sbxw_access_name(int a) {
    return a == SBXW_READ ? "read" : a == SBXW_WRITE ? "write" : a == SBXW_FILE_RW ? "file-write" : a == SBXW_FILE_READ ? "file-read" : NULL;
}
static inline int sbxw_access_of(const char *name) {
    for (int a = SBXW_READ; a <= SBXW_FILE_READ; a++)
        if (!strcmp(name, sbxw_access_name(a))) return a;
    return 0;
}
static inline int sbxw_access_is_file(int a) { return a == SBXW_FILE_RW || a == SBXW_FILE_READ; }
/* The access mask the ACE carries (winnt.h's values, spelled here so the tests need no Windows header):
   read  FILE_GENERIC_READ | FILE_GENERIC_EXECUTE                                  0x1200a9
   write that, FILE_GENERIC_WRITE and DELETE (Explorer's "Modify")                  0x1301bf
   file-write FILE_GENERIC_READ | FILE_GENERIC_WRITE (no DELETE: written in place)  0x12019f
   file-read  FILE_GENERIC_READ                                                     0x120089 */
static inline uint32_t sbxw_access_mask(int a) {
    return a == SBXW_READ ? 0x1200a9u : a == SBXW_WRITE ? 0x1301bfu : a == SBXW_FILE_RW ? 0x12019fu : a == SBXW_FILE_READ ? 0x120089u : 0;
}
/* The ACE's inheritance: a folder's to everything below it (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE), a file's none */
static inline uint32_t sbxw_access_inherit(int a) { return sbxw_access_is_file(a) ? 0u : 0x3u; }

#define SBXW_GRANTS_MAX 48
#define SBXW_DROPPED_MAX 16
typedef struct {
    char path[SBXW_PATH_MAX];
    int access;
    int make;            /* (a folder the outer process makes before its grant, as the game would make it later) */
    int brokered;        /* (no ACL: a root of the broker's file service, host/broker_files.h, which opens it for the game as
                            the player; else an ACE of the container's on it, host/sandbox_windows.c grant) */
    const char *why;
} SbxwGrant;
typedef struct {
    SbxwGrant g[SBXW_GRANTS_MAX];
    int n;
    struct { char path[SBXW_PATH_MAX]; const char *why; } dropped[SBXW_DROPPED_MAX];
    int ndropped;
    int full;            /* (a grant did not fit: the plan is short of one, which only denies more) */
    int brokering;       /* (sbxw_add's: the grants added now are the broker's roots) */
} SbxwPlan;

/* What the plan is made from: what host/sandbox_windows.c found, each NULL when it has none */
typedef struct {
    const char *game_dir;        /* the game folder (bin\'s parent when the exe is in bin\: hos_game_path_w's) */
    int organized;               /* the game folder is organized (#2708: data\image.bin): its diagnostics in diagnostics\, its
                                    language.txt in config\ (sbxw_game_subdir) */
    const char *program_dir;     /* the folder of the exe and its DLLs (the game folder's bin\; the game folder itself for a
                                    development build): the one folder of the game's that keeps an ACL, read, as Windows'
                                    loader reads the exe and its DLLs as the container */
    const char *user_dir;        /* the user folder: --user, else the game folder's user\ */
    const char *save_dir;        /* the profile's saves folder (host/save_dir.h): its save\ and save-work\ written; NULL none */
    const char *settings_dir;    /* the settings' own folder, a profile's settings\ or the game folder's (host/options_path.c):
                                    written whole, beside the file */
    const char *mods_list;       /* the list of mods: the profile's profile.json (LONGSHOT_PROFILE; the game side's loader,
                                    game/crates/api/src/loader) */
    const char *mods_trust;      /* the profile's trust.json (game/crates/api/src/loader/trust.rs): read, never written (the
                                    broker keeps it) */
    const char *mods_dir;        /* the profile's mods\, its manual mods */
    const char *dev_mods[4];     /* the development mods' folders (LONGSHOT_DEV_MODS: mod run's, the test mode's), read */
    const char *mod_store[2];    /* the builder's mod store (LONGSHOT_MOD_STORE): its blobs\ and versions\, read (a profile's mods
                                    from sources, through their records: docs/dev/reference/mod-store.md) */
    const char *romfs;           /* --romfs, else the game folder's romfs\ */
    const char *image;           /* the image's file, when it is not the game folder's image.bin */
    const char *nup;             /* the player's .nup the RomFS is read from in place (the index's), read alone */
    const char *local_appdata;   /* %LOCALAPPDATA%: the drivers' shader caches, the NFC tags' folder */
    const char *nfc_dir;         /* LONGSHOT_NFC_DIR, else %LOCALAPPDATA%\Longshot\nfc */
    const char *shader_store;    /* the renderer's shader store (gpu/vk/spirv_pack.h): LONGSHOT_SHADER_STORE, else
                                    %LOCALAPPDATA%\Longshot\shaders */
    const char *dlss_dirs[2];    /* DLSS's runtime: %LOCALAPPDATA%\Longshot\ngx and RX_VK_DLSS_DIR, read */
    const char *never[8];        /* folders never granted, nor anything above them: the profile, %APPDATA%, %LOCALAPPDATA%,
                                    %USERPROFILE%, the Windows folder, Program Files... (NULL ends the list) */
    const char *record_dir;      /* the grants' record's folder (sbxw_record_dir): never granted, nor anything above it */
    const char *extra_read[4];   /* other files the game reads, given whole: HOS_ENV_FILE, SDL_GAMECONTROLLERCONFIG_FILE */
} SbxwInput;

/* The mods' items journal (game/crates/api/src/services/items.rs): the user folder's. 1 with its path in out */
#define SBXW_ITEMS_NAME "longshot_mod_items.txt"
static inline int sbxw_items_file(const char *user_dir, char *out, size_t cap) {
    if (!user_dir || !*user_dir) return 0;
    size_t n = strlen(user_dir);
    while (n > 3 && (user_dir[n - 1] == '\\' || user_dir[n - 1] == '/')) n--;
    return (size_t)snprintf(out, cap, "%.*s\\" SBXW_ITEMS_NAME, (int)n, user_dir) < cap;
}

static inline void sbxw_drop(SbxwPlan *p, const char *path, const char *why) {
    if (p->ndropped >= SBXW_DROPPED_MAX) return;
    snprintf(p->dropped[p->ndropped].path, SBXW_PATH_MAX, "%s", path ? path : "(none)");
    p->dropped[p->ndropped++].why = why;
}
/* A grant, checked: a path the plan's form takes, not a drive's root, not a folder on the never list nor one above it (a grant
   there would reach the player's other files), not a share; and only once: one under a grant with as much is dropped, and one
   above grants it replaces them */
static inline void sbxw_add(SbxwPlan *p, const SbxwInput *in, const char *path, int access, int make, const char *why) {
    char norm[SBXW_PATH_MAX];
    if (!path || !*path) return;
    if (!sbxw_path_norm(path, norm, sizeof norm)) {
        sbxw_drop(p, path, "not a drive's whole path (a share, a relative path, or a name Windows takes otherwise)");
        return;
    }
    if (strlen(norm) <= 3) {
        sbxw_drop(p, norm, "a drive's root");
        return;
    }
    for (int i = 0; i < 8 && in->never[i]; i++) {
        char nv[SBXW_PATH_MAX];
        if (sbxw_path_norm(in->never[i], nv, sizeof nv) && sbxw_under(nv, norm)) {
            sbxw_drop(p, norm, "the player's own folder, or one above it");
            return;
        }
    }
    char rec[SBXW_PATH_MAX];
    if (in->record_dir && sbxw_path_norm(in->record_dir, rec, sizeof rec) && sbxw_under(rec, norm)) {
        sbxw_drop(p, norm, "the grants' record's folder, or one above it (the container must never write the record)");
        return;
    }
    const int file = sbxw_access_is_file(access);
    for (int i = 0; i < p->n; i++) {
        SbxwGrant *g = &p->g[i];
        if (g->brokered != p->brokering) continue;   /* (a root of the broker's covers no ACL, nor an ACL a root) */
        const int covers = !sbxw_access_is_file(g->access) && sbxw_under(norm, g->path) &&
                           (g->access == SBXW_WRITE || access == SBXW_READ || access == SBXW_FILE_READ);
        if (covers || (sbxw_same(norm, g->path) && g->access == access)) return;
        /* (a folder granted as much from higher up: the one below goes) */
        if (!file && !sbxw_access_is_file(g->access) && sbxw_under(g->path, norm) &&
            (access == SBXW_WRITE || g->access == SBXW_READ)) {
            g->access = -1;
        }
    }
    int k = 0;
    for (int i = 0; i < p->n; i++)
        if (p->g[i].access > 0) p->g[k++] = p->g[i];
    p->n = k;
    if (p->n >= SBXW_GRANTS_MAX) {
        p->full = 1;
        return;
    }
    SbxwGrant *g = &p->g[p->n++];
    snprintf(g->path, sizeof g->path, "%s", norm);
    g->access = access, g->make = make && !file, g->why = why, g->brokered = p->brokering;
}
static inline void sbxw_add_in(SbxwPlan *p, const SbxwInput *in, const char *dir, const char *leaf, int access, int make,
                               const char *why) {
    char path[SBXW_PATH_MAX];
    if (!dir || !*dir) return;
    if (snprintf(path, sizeof path, "%s\\%s", dir, leaf) >= (int)sizeof path) return;
    sbxw_add(p, in, path, access, make, why);
}

/* The folders the game writes in the game folder and the user folder (the Linux sandbox's sbx_game_subdirs and
   sbx_user_subdirs, the script mods' stores' modstore\ with them, and the user folder's logs\ and modcache\ the launcher's
   --user layout has) */
static const char *const sbxw_game_subdirs[] = {"cache", "logs", "bug-reports", "modcache", "perf_pending", "perf_sent", "user"};
/* Where one of them is in the game folder: an organized folder's diagnostics (logs, crash records, performance summaries)
   in diagnostics\, every other at the top, as in the flat layout (the Linux sandbox's sbx_game_subdir) */
static inline const char *sbxw_game_subdir(const char *leaf, int organized) {
    static const char *const diag[][2] = {{"logs", "diagnostics\\logs"}, {"bug-reports", "diagnostics\\bug-reports"},
                                          {"perf_pending", "diagnostics\\perf_pending"}, {"perf_sent", "diagnostics\\perf_sent"}};
    for (size_t i = 0; organized && i < sizeof diag / sizeof *diag; i++)
        if (!strcmp(leaf, diag[i][0])) return diag[i][1];
    return leaf;
}
static const char *const sbxw_user_subdirs[] = {"save", "save-work", "temp", "cache", "nfc", "recordings", "logs", "modcache", "modstore"};
/* The drivers' shader caches under %LOCALAPPDATA%: NVIDIA's (D3D's and Vulkan's DXCache, OpenGL's GLCache), AMD's (Vulkan's
   VkCache, D3D's DxCache and DxcCache), Intel's ShaderCache and D3D's own D3DSCache. Made first, so a driver that would make
   its folder on its first start finds it there with its grant */
static const char *const sbxw_driver_caches[] = {"NVIDIA\\DXCache", "NVIDIA\\GLCache", "AMD\\VkCache", "AMD\\DxCache",
                                                  "AMD\\DxcCache", "Intel\\ShaderCache", "D3DSCache"};

/* The plan: the game folder read; its own folders, the user folder's and the drivers' caches written; the four files written in
   place (the settings, the profile's profile.json, the mods' items journal, language.txt); its trust.json read alone; what the
   game reads from elsewhere (an image, a RomFS folder, the player's .nup, the profile's mods, the development mods). The user folder itself is not written:
   the launcher keeps its own launcher\ there, which the game neither reads nor writes. 1 when it has
   the game folder's grant (without it there is nothing to confine the game to).
   Two kinds: the player's folders and files (the game folder and everything of the game's, the user folder, the profile's)
   are the broker's roots (brokered: no ACL is changed on them, the broker opens them for the game); what stays an ACL is
   what Windows itself opens as the container, or what lives in the player's own %LOCALAPPDATA% and is opened too often to
   ask for: the program folder (the exe and its DLLs, which the loader maps), the drivers' shader caches and the renderer's
   shader store, the NFC tags' folder, DLSS's runtime (DLLs), and the files SDL and the environment's reader open
   themselves */
static inline int sbxw_plan(const SbxwInput *in, SbxwPlan *p) {
    memset(p, 0, sizeof *p);
    char game[SBXW_PATH_MAX];
    if (!in->game_dir || !sbxw_path_norm(in->game_dir, game, sizeof game)) {
        sbxw_drop(p, in->game_dir, "the game folder is not a drive's whole path");
        return 0;
    }
    p->brokering = 1;
    sbxw_add(p, in, game, SBXW_READ, 0, "the game folder (never written)");
    if (!p->n || strcmp(p->g[0].path, game)) return 0;
    /* (made first, but user\: the game makes the game folder's user\ only when it is the user folder, as Linux's) */
    for (size_t i = 0; i < sizeof sbxw_game_subdirs / sizeof *sbxw_game_subdirs; i++)
        sbxw_add_in(p, in, game, sbxw_game_subdir(sbxw_game_subdirs[i], in->organized), SBXW_WRITE, strcmp(sbxw_game_subdirs[i], "user") != 0, "the game folder's own");
    char user[SBXW_PATH_MAX];
    if (in->user_dir && sbxw_path_norm(in->user_dir, user, sizeof user)) {
        /* (the user folder is listed, so the game finds its folders; written only in those) */
        if (!sbxw_under(user, game)) sbxw_add(p, in, user, SBXW_FILE_READ, 0, "the user folder (listed, not written)");
        for (size_t i = 0; i < sizeof sbxw_user_subdirs / sizeof *sbxw_user_subdirs; i++)
            sbxw_add_in(p, in, user, sbxw_user_subdirs[i], SBXW_WRITE, 1, "the user folder's");
    } else if (in->user_dir) {
        sbxw_drop(p, in->user_dir, "the user folder is not a drive's whole path");
    }
    char saves[SBXW_PATH_MAX];
    if (in->save_dir && *in->save_dir && sbxw_path_norm(in->save_dir, saves, sizeof saves)) {
        /* (a launcher profile's saves: listed, and written in its save tree alone, as the user folder's) */
        if (!sbxw_under(saves, game)) sbxw_add(p, in, saves, SBXW_FILE_READ, 0, "the save folder (the profile's saves, listed)");
        sbxw_add_in(p, in, saves, "save", SBXW_WRITE, 1, "the save folder's (the profile's saves)");
        sbxw_add_in(p, in, saves, "save-work", SBXW_WRITE, 1, "the save folder's (the profile's saves)");
        sbxw_add_in(p, in, saves, "modstore", SBXW_WRITE, 1, "the mods' per-save data (the profile's saves)");
    } else if (in->save_dir && *in->save_dir) {
        sbxw_drop(p, in->save_dir, "the save folder is not a drive's whole path");
    }
    sbxw_add(p, in, in->settings_dir, SBXW_WRITE, 0, "the settings' folder, its file written whole");
    sbxw_add(p, in, in->mods_list, SBXW_FILE_RW, 0, "the profile's profile.json, written in place");
    sbxw_add(p, in, in->mods_trust, SBXW_FILE_READ, 0, "the profile's trust.json, read (the broker writes it)");
    char items[SBXW_PATH_MAX];
    if (sbxw_items_file(in->user_dir, items, sizeof items))
        sbxw_add(p, in, items, SBXW_FILE_RW, 0, "the mods' items journal, written in place");
    sbxw_add_in(p, in, game, in->organized ? "config\\language.txt" : "language.txt", SBXW_FILE_RW, 0, "the game's language, written in place");
    sbxw_add(p, in, in->mods_dir, SBXW_READ, 0, "the mods");
    for (int i = 0; i < 4; i++) sbxw_add(p, in, in->dev_mods[i], SBXW_READ, 0, "a development mod");
    for (int i = 0; i < 2; i++) sbxw_add(p, in, in->mod_store[i], SBXW_READ, 0, "the mod store, read");
    sbxw_add(p, in, in->romfs, SBXW_READ, 0, "the RomFS");
    sbxw_add(p, in, in->image, SBXW_FILE_READ, 0, "the image");
    sbxw_add(p, in, in->nup, SBXW_FILE_READ, 0, "the player's .nup, its files read in place");
    p->brokering = 0;
    sbxw_add(p, in, in->program_dir ? in->program_dir : game, SBXW_READ, 0, "the program (the exe and its DLLs, which Windows loads as the container)");
    for (size_t i = 0; in->local_appdata && i < sizeof sbxw_driver_caches / sizeof *sbxw_driver_caches; i++)
        sbxw_add_in(p, in, in->local_appdata, sbxw_driver_caches[i], SBXW_WRITE, 1, "a driver's shader cache");
    sbxw_add(p, in, in->nfc_dir, SBXW_WRITE, 1, "the NFC tags");
    sbxw_add(p, in, in->shader_store, SBXW_WRITE, 1, "the renderer's shader store");
    for (int i = 0; i < 2; i++) sbxw_add(p, in, in->dlss_dirs[i], SBXW_READ, 0, "DLSS's runtime");
    for (int i = 0; i < 4; i++) sbxw_add(p, in, in->extra_read[i], SBXW_FILE_READ, 0, "a file the game reads");
    return 1;
}

/* ---- the record of the grants ----
   The outer process writes the grants it added (not the ones that were there already) to sandbox_grants.txt in
   %LOCALAPPDATA%\Longshot\sandbox (sbxw_record_dir): a folder of this PC's, as the ACLs are (not %APPDATA%, which may
   roam), that no plan grants, nor anything above it (SbxwInput.record_dir), so the container can neither change nor
   remove the record. One record serves every user folder and game folder of the player's. `longshot-game-process --sandbox-revoke`
   (the launcher's, at uninstall or when the player turns the sandbox off) takes each grant back and removes the file:
     # longshot sandbox grants 2
     grant<TAB><access name><TAB><path>
   It names no SID: the one taken back is the container's, derived from its name, so a record cannot name another (ALL
   APPLICATION PACKAGES', another app's). A line that is not one of these, a path the plan's form refuses, or more than
   SBXW_GRANTS_MAX * 4 grants makes the record unreadable: nothing is taken back from it. A path at or above a folder of the
   never list is dropped before anything is taken back (sbxw_record_keep), as the plan never grants one */
#define SBXW_RECORD_HEAD "# longshot sandbox grants 2\n"
#define SBXW_SID_MAX 192
#define SBXW_RECORD_MAX (SBXW_GRANTS_MAX * 4)
typedef struct {
    struct { char path[SBXW_PATH_MAX]; int access; } g[SBXW_RECORD_MAX];
    int n;
} SbxwRecord;
/* the record's folder, %LOCALAPPDATA%\Longshot\sandbox, in the plan's form: 1, or 0 when local_appdata is none or not a
   drive's whole path */
static inline int sbxw_record_dir(const char *local_appdata, char *out, size_t cap) {
    char base[SBXW_PATH_MAX], joined[SBXW_PATH_MAX];
    if (!local_appdata || !*local_appdata || !sbxw_path_norm(local_appdata, base, sizeof base)) return 0;
    const int n = snprintf(joined, sizeof joined, "%s%sLongshot\\sandbox", base, base[strlen(base) - 1] == '\\' ? "" : "\\");
    return n > 0 && (size_t)n < sizeof joined && sbxw_path_norm(joined, out, cap);
}
/* whether s is an AppContainer SID's text: S-1-15-2- and then numbers and dashes only */
static inline int sbxw_sid_ok(const char *s, size_t n) {
    if (n < 10 || n >= SBXW_SID_MAX || strncmp(s, "S-1-15-2-", 9)) return 0;
    for (size_t i = 9; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] == '-' && s[i - 1] != '-'))) return 0;
    return s[n - 1] != '-';
}
/* r into out: its length, 0 when it does not fit */
static inline size_t sbxw_record_write(const SbxwRecord *r, char *out, size_t cap) {
    size_t k = sizeof SBXW_RECORD_HEAD - 1;
    if (k >= cap) return 0;
    memcpy(out, SBXW_RECORD_HEAD, k + 1);
    for (int i = 0; i < r->n; i++) {
        const int w = snprintf(out + k, cap - k, "grant\t%s\t%s\n", sbxw_access_name(r->g[i].access), r->g[i].path);
        if (w < 0 || (size_t)w >= cap - k) return 0;
        k += (size_t)w;
    }
    return k;
}
/* text (n bytes) into r: 1, or 0 when it is not a record as above */
static inline int sbxw_record_read(const char *text, size_t n, SbxwRecord *r) {
    memset(r, 0, sizeof *r);
    const size_t head = sizeof SBXW_RECORD_HEAD - 1;
    if (n < head || memcmp(text, SBXW_RECORD_HEAD, head) || memchr(text, 0, n)) return 0;
    size_t at = head;
    while (at < n) {
        const char *line = text + at;
        const char *end = (const char *)memchr(line, '\n', n - at);
        if (!end) return 0;   /* (a record cut short: the last line ends with its newline) */
        const size_t len = (size_t)(end - line);
        at += len + 1;
        if (len && line[len - 1] == '\r') return 0;
        if (len < 7 || memcmp(line, "grant\t", 6) || r->n >= SBXW_RECORD_MAX) return 0;
        const char *name = line + 6, *tab = (const char *)memchr(name, '\t', len - 6);
        if (!tab) return 0;
        char an[16], raw[SBXW_PATH_MAX];
        const size_t an_n = (size_t)(tab - name), path_n = len - 6 - an_n - 1;
        if (an_n >= sizeof an || path_n >= sizeof raw || memchr(tab + 1, '\t', path_n)) return 0;
        memcpy(an, name, an_n), an[an_n] = 0;
        memcpy(raw, tab + 1, path_n), raw[path_n] = 0;
        const int access = sbxw_access_of(an);
        if (!access || !sbxw_path_norm(raw, r->g[r->n].path, SBXW_PATH_MAX) || strcmp(raw, r->g[r->n].path) ||
            strlen(raw) <= 3)
            return 0;
        r->g[r->n++].access = access;
    }
    return 1;
}
/* r's grants at or above a folder of never (NULL-ended: the profile, %APPDATA%, %LOCALAPPDATA%, the Windows folder, the
   record's own folder...) dropped, as sbxw_add never grants one: how many were */
static inline int sbxw_record_keep(SbxwRecord *r, const char *const *never) {
    int k = 0;
    for (int i = 0; i < r->n; i++) {
        int above = 0;
        for (int v = 0; never && never[v] && !above; v++) {
            char nv[SBXW_PATH_MAX];
            above = sbxw_path_norm(never[v], nv, sizeof nv) && sbxw_under(nv, r->g[i].path);
        }
        if (!above) r->g[k++] = r->g[i];
    }
    const int dropped = r->n - k;
    r->n = k;
    return dropped;
}

/* ---- the broker's pipe ----
   \\.\pipe\longshot-broker-<the broker's pid>-<16 hex digits of the system's random>: a name no other program guesses, made
   with FILE_FLAG_FIRST_PIPE_INSTANCE (so a pipe someone made first is not taken for it) and PIPE_REJECT_REMOTE_CLIENTS. The
   confined game finds it in LONGSHOT_BROKER_PIPE, which only the outer process sets (longshot_env.txt cannot) */
#define SBXW_PIPE_PREFIX "\\\\.\\pipe\\longshot-broker-"
#define SBXW_PIPE_MAX 96
static inline int sbxw_pipe_name(char *out, size_t cap, uint32_t pid, uint64_t nonce) {
    const int n = snprintf(out, cap, SBXW_PIPE_PREFIX "%lu-%016llx", (unsigned long)pid, (unsigned long long)nonce);
    return n > 0 && (size_t)n < cap;
}
/* whether a name is one sbxw_pipe_name makes (what the confined side takes from its environment) */
static inline int sbxw_pipe_name_ok(const char *s) {
    const size_t k = sizeof SBXW_PIPE_PREFIX - 1;
    if (!s || strncmp(s, SBXW_PIPE_PREFIX, k)) return 0;
    const char *p = s + k;
    size_t digits = 0;
    while (*p >= '0' && *p <= '9') p++, digits++;
    if (!digits || digits > 10 || *p++ != '-') return 0;
    for (int i = 0; i < 16; i++, p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return *p == 0;
}
/* The pipe's security descriptor, as SDDL: the user (owner) all; the container's SID only what a client needs, read and write
   its data and attributes, and not FILE_CREATE_PIPE_INSTANCE (FILE_APPEND_DATA's bit, which GENERIC_WRITE holds), so the
   confined game cannot make an instance of its own to stand in for the broker; a low mandatory label (an AppContainer runs at
   low integrity, and would be refused writing up to a medium one). DACL protected: nothing inherited, no one else */
#define SBXW_PIPE_CLIENT_ACCESS 0x120183u   /* FILE_READ_DATA|FILE_WRITE_DATA|FILE_READ_ATTRIBUTES|FILE_WRITE_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE */
static inline int sbxw_pipe_sddl(char *out, size_t cap, const char *user_sid, const char *container_sid) {
    if (!user_sid || strncmp(user_sid, "S-1-", 4) || !container_sid || !sbxw_sid_ok(container_sid, strlen(container_sid))) return 0;
    for (const char *s = user_sid + 4; *s; s++)
        if (!((*s >= '0' && *s <= '9') || *s == '-')) return 0;
    const int n = snprintf(out, cap, "D:P(A;;GA;;;%s)(A;;0x%x;;;%s)S:(ML;;NW;;;LW)", user_sid, SBXW_PIPE_CLIENT_ACCESS, container_sid);
    return n > 0 && (size_t)n < cap;
}

/* ---- the confined game's environment ----
   The outer process's, with LONGSHOT_BROKER_PIPE (the pipe), LONGSHOT_SANDBOX_NOTE (what the outer process did, for the
   confined game's log: lines joined by '\n'), LONGSHOT_SANDBOX_USER (the saves' folder the game chose and the outer process
   granted, when no --user names one) and TMP and TEMP (the user folder's temp\, which is granted: the player's own
   %TEMP% is not) set, and any of them the outer process had taken out first, as is LONGSHOT_SANDBOX_PROBE, which only a
   probe is given (host/sandbox_win_diag.h). entries: "NAME=value" strings (Windows's own
   "=C:=C:\..." lines kept as they are), NULL-ended; out gets pointers into entries and into sets (NULL-ended), at most cap.
   The count, -1 when it does not fit */
#define SBXW_NUP_HANDLE_ENV "LONGSHOT_NUP_HANDLE"       /* (the .nup's handle the outer process opened: sbxw_handle_text) */
#define SBXW_NEEDS_ENV "LONGSHOT_SANDBOX_NEEDS"         /* (what the confined game must read, probed first: sbxw_needs_add) */
static inline int sbxw_env_name_is(const char *entry, const char *name) {
    const size_t k = strlen(name);
    for (size_t i = 0; i < k; i++)
        if (!entry[i] || sbxw_fold(entry[i]) != sbxw_fold(name[i])) return 0;
    return entry[k] == '=';
}
static inline int sbxw_env_build(const char *const *entries, const char *const *sets, const char **out, int cap) {
    static const char *const ours[] = {"LONGSHOT_BROKER_PIPE", "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER",
                                       "LONGSHOT_SANDBOX_PROBE", SBXW_NUP_HANDLE_ENV, SBXW_NEEDS_ENV, "TMP", "TEMP"};
    int n = 0;
    for (int i = 0; entries && entries[i]; i++) {
        int drop = 0;
        for (size_t k = 0; k < sizeof ours / sizeof *ours && !drop; k++) drop = sbxw_env_name_is(entries[i], ours[k]);
        if (drop) continue;
        if (n + 1 >= cap) return -1;
        out[n++] = entries[i];
    }
    for (int i = 0; sets && sets[i]; i++) {
        if (n + 1 >= cap) return -1;
        out[n++] = sets[i];
    }
    out[n] = NULL;
    return n;
}

/* ---- what the confined side reads of LONGSHOT_SANDBOX_NOTE ----
   Lines of the log, each "sandbox: ...", at most SBXW_NOTE_MAX bytes: only lines that start so are logged (the variable
   is the outer process's, but the log is the player's to read) */
#define SBXW_NOTE_MAX 6144u
static inline int sbxw_note_line_ok(const char *line, size_t n) {
    if (n < 10 || memcmp(line, "sandbox: ", 9)) return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)line[i] < 0x20 || line[i] == 0x7f) return 0;
    return 1;
}


/* ---- the .nup's handle ----
   The outer process opens the player's .nup read-only (as host/romfs_index.c romfs_os_open does: overlapped, sharing read
   and write) and the confined game inherits that handle (PROC_THREAD_ATTRIBUTE_HANDLE_LIST), its value in
   LONGSHOT_NUP_HANDLE as "0x" and hex digits. So the .nup is read whatever its ACL lets this user change: a .nup the player
   may read but not re-permission (error 5 at its grant) still plays confined. The index's own checks (the .nup's size and
   its TOC's SHA-256) still say whether it is the one the game was built from. A value that is not a handle's (0, a low bit
   set, more than 8 hex digits) is refused, and the game opens the .nup by its path as before */
static inline int sbxw_handle_text(uint64_t h, char *out, size_t cap) {
    if (!h || (h & 3) || h >> 32) return 0;
    const int n = snprintf(out, cap, "0x%llx", (unsigned long long)h);
    return n > 0 && (size_t)n < cap;
}
static inline int sbxw_handle_parse(const char *s, uint64_t *h) {
    if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X') || !s[2]) return 0;
    uint64_t v = 0;
    int digits = 0;
    for (const char *p = s + 2; *p; p++, digits++) {
        const char c = *p;
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || digits >= 8) return 0;
        v = v << 4 | (uint64_t)d;
    }
    if (!v || (v & 3)) return 0;
    *h = v;
    return 1;
}

/* ---- a grant that failed ----
   What a failed grant does to the start: a folder's on a drive with no ACLs (FAT32, exFAT: ERROR_NOT_SUPPORTED) is skipped,
   the drive noted as not protected from mods, and the confined game probes that it can read what it needs (SBXW_NEEDS_ENV);
   a file's, or a folder's that is not there, is said and left (that setting is not kept; the .nup is read through its
   handle); any other folder's ends the confined start (the game would not run, or not save) */
#define SBXW_ERROR_NOT_SUPPORTED 50u
enum { SBXW_GF_SAY = 0, SBXW_GF_NO_ACLS = 1, SBXW_GF_FAIL = 2 };
static inline int sbxw_grant_failed(int access, int there, uint32_t err) {
    if (err == SBXW_ERROR_NOT_SUPPORTED) return SBXW_GF_NO_ACLS;
    if (sbxw_access_is_file(access) || !there) return SBXW_GF_SAY;
    return SBXW_GF_FAIL;
}
/* the path's drive ("X:") added to list ("E: F:"), once: 1, 0 when it does not fit or is no drive's path */
static inline int sbxw_drive_note(char *list, size_t cap, const char *path) {
    char norm[SBXW_PATH_MAX];
    if (!sbxw_path_norm(path, norm, sizeof norm)) return 0;
    for (const char *p = list; *p; p++)
        if (p[0] == norm[0] && p[1] == ':') return 1;
    const size_t n = strlen(list);
    if (n + (n ? 4 : 3) > cap) return 0;
    snprintf(list + n, cap - n, "%s%c:", n ? " " : "", norm[0]);
    return 1;
}

/* ---- what the confined game must read, probed at its start ----
   LONGSHOT_SANDBOX_NEEDS: paths joined by '|' (a character no Windows name has), each a folder (listed) or a file (read).
   The confined game opens each before anything else; one it cannot ends it with SBXW_NEED_EXIT, the path on its stderr,
   and the outer process then starts the game unconfined, a player's script mods held (HOS_SANDBOX=strict: not at all) */
#define SBXW_NEED_EXIT 72u
#define SBXW_NEEDS_MAX 8192u
static inline int sbxw_needs_add(char *list, size_t cap, const char *path) {
    if (!path || !*path || strchr(path, '|')) return 0;
    const size_t n = strlen(list), k = strlen(path);
    if (n + k + 2 > cap) return 0;
    if (n) list[n] = '|';
    memcpy(list + n + (n ? 1 : 0), path, k + 1);
    return 1;
}
/* the next path of list from *at into out: 1, 0 at the end (a path too long for out is skipped) */
static inline int sbxw_needs_next(const char *list, size_t *at, char *out, size_t cap) {
    while (list[*at]) {
        const char *p = list + *at;
        const size_t k = strcspn(p, "|");
        *at += k + (p[k] == '|');
        if (k && k < cap) {
            memcpy(out, p, k), out[k] = 0;
            return 1;
        }
    }
    return 0;
}
