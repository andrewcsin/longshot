/* Mods, in the layout emulators use, so RomFS mods made for them work as they are:
     <mods>/<name>/romfs/...          files that replace (or add to) the game's RomFS
     <mods>/<name>/exefs/*.ips        ExeFS patches (IPS, IPS32, IPSwitch .pchtxt) for the game's code
     <mods>/<name>/cheats/<id>.txt    Atmosphere cheats (host/cheats.c), <id> the first 8 bytes of the code's build id
   <mods> is the "mods" folder beside the executable, or HOS_MODS=<dir>. A mod may sit deeper, as emulators keep them
   (<mods>/contents/<title id>/<name>/romfs): any folder holding a romfs, exefs or cheats folder is a mod. Folders whose names
   start with '-' or '_' are left out (off).
   (hookshot) The order and the switches: the Insert menu's Mods tab, kept in mods.json beside the player's settings file (in
   the user folder, else in the game folder; HOS_MODS_LIST=<path> names the file instead, the launcher's for an instance:
   state_file; mods_list.h has the file's shape: "mods", an entry a mod with its id "local/<name>" and "enabled", in the
   list's order, and "cheats" for the cheats' switches). A mod the file does not name
   goes after the named ones, by name, and is on: with no file the order is the folders' names. When two mods have the same
   file, the one lower in the list wins (with no file: the one whose name sorts last, as before). A change in the menu
   applies at the next start (what the game reads is indexed at the start). longshot_mods.txt in the game folder, the
   file of builds before mods.json, is read once when there is no mods.json yet and then put aside (read_state); the
   game folder's mods.json is copied into the user folder once, as the settings are (carry_state).
   Every mod file is indexed once at the start (no disk lookups per open) as a layer of the RomFS (host/romfs_layers.h: the
   game's own RomFS is layer 0, each mod that is on a layer above it in the list's order, the last layer's copy of a path
   served); nn_fs.c asks hos_romfs_resolve for each rom: path and lists a folder's mod-only entries with the game's own
   (hos_romfs_dir_extras). HOS_FS_OVERLAY (nn_fs.c) is looked at after this, so a test overlay wins over mods.
   (hookshot) The resource size table (restbl.h): when the mods serve files, the game's table (the button prompts' font entry
   raised in it, host/prompts.c) is served with every enabled mod's own table merged in (an entry larger than the game's wins)
   and the entry of every file a mod serves raised to what its size needs: two mods that each grow files load together. Written to
   modcache/rsizetable.zs in the game folder, and kept there by what it was made of (the files' content hashes: host/modcache.h),
   so a start with the same files serves it as it is (fit_sizes). The members of a pack a mod serves
   (Pack/.../x.pack.zs) have entries of their own: those that grew are raised too (pack_members, restbl.h restbl_pack_raise).
   (longshot) An archive several mods have (a SARC archive in a .zs file that the game has too: an actor pack, a layout or a
   text archive): the lowest mod's whole file used to win it and the others' changes were lost, though they may be to other
   files inside it. At the start one archive is made of the copies, each file inside it from the mod that changed it (the
   lowest of them where several did: the log and the Mods tab say so), kept in modcache/archives in the game folder and made
   again only when one of the copies, the game's own or the mods' order changes (merge_archives, restbl.h restbl_sarc_merge).
   The mods' own files are only read. A copy that cannot be read as an archive: the lowest mod's whole file, as before; the
   same when the one archive would be larger than the copies it is made of together, or than 256 MiB (a mod's file cannot make
   Longshot write more than it read). An archive made before is served again only when the file has the hash its record
   gives.
   (longshot) A folder of a mod's romfs named as an archive (romfs/<archive>.zs/<member path>) puts members into archives by
   their path, and into every pack of the game's that carries them (index_members, host/romfs_merge.h): made in
   modcache/files after the archives above and before the size table, which sizes what they made.
   (longshot) A mod's patches/<path>.json files beside its romfs are typed patches of keys of a BYML file (index_patches,
   host/mod_patch.h), applied in the same step.
   (hookshot) ExeFS patches are applied when the game is built (nx2/exefs_patches.py: the code is compiled ahead of time from
   the patched instructions, their data writes are in image.bin). The build lists what it applied in exefs_patches.txt in the
   game folder; a patch file the list does not have with the same contents waits for the next build, and the menu says so.
   A code module in exefs (subsdk0..9) is built in by the same build (nx2/exefs_modules.py), which lists it in exefs_patches.txt
   too: built in ("module"), left out with why ("unsupported", "unaccepted"); the log and the Mods tab say which, or that it
   waits for a build, from that line, as for a patch file. The game's own main, rtld or sdk replaced whole cannot be loaded:
   the game's code is compiled ahead of time, and the build never takes one (exefs_module, exefs_status).
   (longshot) Manifest mods (the Modding API spec's 5.5): a folder holding mod.json, or a package (.lsmod, or a .zip with
   mod.json at its root), anywhere a mod may be. Each is one row under its manifest's id (a folder in a folder must sit at
   <owner>/<name> of that id, as the launcher installs mods/<owner>/<name>/: the loader refuses one that does not, under
   local/ and its path, and nothing of it is served; host/modapi/loader.c folder_matches), off when mods.json does not name it
   yet (the player has not seen what it asks for); the loader of host/modapi/ reads the manifests, resolves their
   dependencies, and starts the scripts (host/modapi/modrt.h). A manifest mod's romfs folder is served as an emulator mod's
   when the resolver loads it. With none, the loader is never called.
   (longshot) A manifest mod with "gfx.textures" and a textures/ folder is a texture pack: host/texture_packs.c reads which of
   the game's textures it replaces once the files are indexed here, and the renderer replaces them at upload.
   From Skybound's loader (NotRexed/SkyboundTotk a64-kit/hos/mods.c, MIT): its RomFS part. The list, its order and switches and
   the size table's merge after valentderah/totk-pc-recomp runtime/mods.c and romfs.c (MIT, Copyright (c) 2026 Valiantsin
   Dzerakh; the notice is in restbl.h). */
#include "hos.h"
#include "hos_paths.h"
#include "modapi/modrt.h"
#include "mod_watch.h"
#include "mod_archive.h"
#include "mods_list.h"
#include "broker.h"   /* (hos_broker_trust_set: a confined game's yes kept by the broker) */
#include "mods_trust.h"   /* (code acceptance and the unsafe tier's grants: mods-trust.json, which the confined game cannot write) */
#include "options_path.h"
#include "modcache.h"
#include "restbl.h"
#include "romfs_layers.h"
#include "romfs_merge.h"
#include "texture_packs.h"
#include "game/phases.h"   /* (the Mods tab's edits and snapshot: a step of the acquire phase of its own) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */
uint64_t hos_zs_content_size(const char *path);
int hos_zs_write(const char *path, const uint8_t *data, size_t n);
uint8_t *hos_zs_decode(const uint8_t *z, size_t zn, size_t *n, size_t limit);
size_t hos_zs_head(const char *path, uint8_t *out, size_t want);
extern const char *hos_romfs_dir;   /* nn_fs.c */

static uint64_t hash_str(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}
static void lower_slash(char *s) {
    for (; *s; s++) *s = *s == '\\' ? '/' : (char)tolower((unsigned char)*s);
}
static const char *last_sep(const char *s) {   /* (a host path: '\' on Windows, '/' from host/posix) */
    const char *b = strrchr(s, '\\'), *f = strrchr(s, '/');
    return b > f ? b : f;
}
/* ---- the mods: the folders under root, in the list's order (a mod: a folder holding romfs, exefs or cheats, or a patch
   set: atmosphere/exefs_patches/<name>/ with its patch files right in it) */
typedef struct {
    char path[MAX_PATH], name[MAX_PATH];
    int enabled, start_enabled;
    int start_index;                        /* (longshot) its place in the list at the start: dev mode's rebuild (hos_mods_hot)
                                               keeps the start's layers, so it runs only while the list is in that order */
    int hot_watch;                          /* (longshot) hot reload: its folder is watched, as the start serves files of it */
    int hot_module;                         /* (hot_watch) a content module's: any file of its folder may be its scripts' */
    /* (longshot) hot reload (host/modapi/watch.c), under edit_lock: what the mods folder's rescan found of it while the game
       runs. gone: its folder or package removed (stopped, its files no longer served; listed until the next start); later:
       found while the game runs, and what it brings waits for the next start; added: found while the game runs and
       applied (a script started, its files served); restart: what changed of it that a start makes ("" none) */
    int hot_gone, hot_later_added, hot_added;
    int hot_returning;                      /* (longshot) gone, and its folder or package is there again: the rescan looks
                                               at it as a mod not there before (known_path leaves it out), and its row is
                                               the one that mod takes back when it is the same (hot_rescan) */
    char hot_restart[200];
    uint64_t fp_kinds, fp_manifest, fp_code, fp_cheats, fp_package;   /* its fingerprint at the start (hot_fingerprint) */
    int hot_served, hot_held, hot_later;    /* (longshot) dev mode's last rebuild for it: paths served anew from their next
                                               load; paths held back (they outgrow the size table the game read); the list
                                               changed since the start, so it waits for the next one. Under edit_lock */
    int romfs, exefs, cheats;               /* what it has */
    int patch_set;                          /* its patch files are in the folder itself (exefs_patches/<name>), not in exefs */
    int files, replaced, added, overridden; /* its RomFS files; those the game has, those it has not; those a mod below takes */
    int merged, inner_lost;                 /* its archives served as one with other mods' copies; the files in them a mod below takes */
    int members;                            /* (longshot) its member files: romfs/<archive>.zs/<member> (romfs_merge.h) */
    int patch_files;                        /* (longshot) its typed patch files: patches/<path>.json (mod_patch.h), beside romfs */
    RomfsMergeCount parts;                  /* (longshot) what its member files and patches came to (romfs_merge.h), at the start */
    int exefs_files, exefs_built, exefs_waiting, exefs_other, exefs_bad;   /* its ExeFS patch files, by their state */
    int exefs_switched;                     /* those of exefs_built the game switches at a start (mod_switch.c) */
    int order_waits;                        /* (longshot) how many mods it and a switched mod write the same bytes with, in
                                               another order than at the build: the game keeps the build's (switch_order) */
#define ORDER_PAIRS 4                       /* (the ones said; one mod can meet several, a switched one and a built-in one) */
    char order_with[ORDER_PAIRS][96], order_winner[ORDER_PAIRS][96];   /* each other mod, and the one whose bytes are there */
    char exefs_note[160];
    char exefs_said[320];                   /* the note of a patch file built in: e.g. bytes another mod's file takes */
    /* its code modules (exefs/subsdk0..9: exefs_module 1), by the build's list as its patch files: built in, not in the game yet,
       left out by the build (module_note: the first one's why), not built in while the mod is off */
    int module_files, module_built, module_waiting, module_left, module_off;
    int exefs_old, module_old;              /* its files edited since the build that took them for good: the version built in stays
                                               in the game until it is built again (old_line) */
    char module_note[160];
    char module_names[96];                  /* their file names, ", " between, as many as fit (module_listed of them) */
    int module_listed;
    int game_modules, game_listed;          /* the game's own main, rtld or sdk replaced whole (exefs_module 2): never loaded */
    char game_names[32];
    int cheat_count;                        /* cheats.c: the cheats of its file */
    char detail[320], note[1024];           /* the Mods tab's lines (mod_text): a note can say many things at once */
    /* its code (code_hash): ExeFS patch files and code modules. A mod with code is off until the player accepts its warning
       (the Mods tab), and again when its code changes: accepted, the hash is kept in its entry in mods-trust.json ("accepted",
       host/mods_trust.h: never mods.json, which the confined game writes) */
    char code[80];                          /* "sha256:<64 hex>", "" for a mod without code */
    int code_patches, code_modules;         /* what its code is: patch files, code modules (exefs/subsdk*) */
    int asks;                               /* its code is not accepted (as it is now): off, and the tab shows the warning */
    int code_changed;                       /* (asks) it was accepted, and its code has changed since */
    int accepted_now;                       /* its code accepted in this run (the tab, or taken once): a build is still to come */
    /* (Modding API spec 8.4) on, with code the build did not take (new, edited, or accepted since the build): held back whole
       until it is built in, its RomFS files and cheats too (a mod with its files and without its code is a broken mod).
       hold_back sets it after exefs_status, before the files are indexed */
    int held;
    int hooked;                             /* a patch of it writes where Longshot hooks the game's code: the build refused the whole
                                               mod ("unsupported+hooked", spec 8.4), and it is held back whole (hold_back) */
    char hooked_note[200];                  /* the build's note: the place, its hook and the file that writes it */
    int switch_set;                         /* its switch's byte + 1 when exefs_status turned it on (0 none): off again if held */
    /* (longshot) built in for good, files of it that write bytes a switch writes differently: the switch's plan number, and
       whether this mod was lower in the build's list (its bytes win) or higher (exefs_patches.txt "+over<n>", "+under<n>":
       switch_order) */
    struct { int plan, over; } meets[8];
    int nmeets;
    const char *id;                         /* (longshot) a manifest mod's id, the loader's (modrt_found); NULL: an emulator mod */
    int package;                            /* (longshot) a manifest mod that is a .lsmod or .zip file */
    int system, required;                   /* (longshot) a system mod (system_mods/, host/modapi/system.c): first in the
                                               list, never moved; required: never off (assets/modding/docs/system-mods.md) */
    /* (longshot, the unsafe tier: nx2/mod_sites.py) a manifest mod folder with its own hook sites (sites.toml): its code, hashed
       and accepted as an ExeFS patch is, and built into the game; held back whole while the game is not built with it */
    int sites;
    int sites_waiting;                      /* on and accepted, and the game is not built with its sites as they are now */
    /* (longshot, the unsafe tier: nx2/native_mods.py, host/modapi/native.c) a manifest mod folder with a native/ folder: C or
       C++ the build compiles into a library of its own, hashed and accepted with its sites.toml as one code, held back whole
       while the game folder has no library built from it as it is now. A package (.lsmod, .zip) with native/ entries too: its
       code hashed from the archive's entries (package_code_hash), the same hash as the folder's */
    int native;
    int native_waiting;                     /* on and accepted, and its library is not built from its code as it is now */
} Mod;
static Mod *mods;
static int nmods, cap_mods;
static char root_dir[MAX_PATH], state_path[MAX_PATH], cache_dir[MAX_PATH];
#define MODS_KEY_NONE 0xcbf29ce484222325ull   /* (state_key with no mods: FNV-1a's offset basis) */
/* the order and the switches at the start: state_key. With no mods folder, or none in it, hos_mods_init returns before
   it takes it, so it starts as state_key's answer for no mods: else the menu counted "the mods" as changed at every
   close and asked to restart (found on Hookshot, their pull request 3007) */
static uint64_t start_key = MODS_KEY_NONE;

/* a file or folder of mod `mod`'s romfs folder, as a layer of the RomFS (romfs_layers.h): a mod's file that takes the place of
   a mod's above it in the list counts as taken from that one (the Mods tab says so) */
static void put(const char *key, const char *host, const char *rel, uint64_t size, uint64_t mtime, int is_dir, int mod) {
    const int taken = romfs_add(key, host, rel, size, mtime, is_dir, mod);
    if (taken >= 0 && taken != mod) mods[taken].overridden++;
}

/* (hookshot) the size tables the mods carry: those for this game version (the game's own name) are merged into it, those for
   another version give only their entries for the files their own mod serves */
typedef struct { char *host, *key; int mod, other; } Shipped;
static Shipped *shipped;
static int nshipped;
static char sizes_rel[MAX_PATH];   /* the game's table, its RomFS path ("System/Resource/ResourceSizeTable...zs"), "" none */
static char sizes_key[MAX_PATH];   /* the same, lower case */
static char sizes_served[MAX_PATH];   /* the table served in the game's place: the merged one, or a mod's as it is (merge_failed) */
static int sizes_merged;              /* sizes_served is the merged table */
static char sizes_fallback[MAX_PATH]; /* no merge: the last enabled mod's own table for this version, served as host/prompts.c makes it */
static int is_sizes(const char *key) {   /* (any version's: lower case) */
    const size_t n = strlen(key);
    return !strncmp(key, "system/resource/resourcesizetable.", 34) && n > 14 && !strcmp(key + n - 14, ".rsizetable.zs");
}

/* the game file a RomFS path names: 1 with its host path */
static int game_file(const char *rel, char *out, size_t cap) {
    if (!hos_romfs_dir) return 0;
    snprintf(out, cap, "%s/%s", hos_romfs_dir, rel);
    const DWORD at = GetFileAttributesA(out);
    return at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
}

/* a RomFS path in the game's own case: the size table's keys are CRC32s of the game's paths, and a mod may ship ui/... where
   the game has UI/... (Windows finds the game's file either way; elsewhere game_file does not: game_file_cased). Each part's
   name as the game's folder has it (FindFirstFileA ignores case on Windows, and host/posix's does too); the path as it is where
   the game has no such file */
static void game_case(const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s", rel);
    if (!hos_romfs_dir) return;
    char dir[MAX_PATH], pat[MAX_PATH];
    snprintf(dir, sizeof dir, "%s", hos_romfs_dir);
    for (size_t at = 0; out[at];) {
        size_t end = at;
        while (out[end] && out[end] != '/' && out[end] != '\\') end++;
        const char sep = out[end];
        out[end] = 0;
        snprintf(pat, sizeof pat, "%s/%s", dir, out + at);
        out[end] = sep;
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(pat, &fd);
        if (f == INVALID_HANDLE_VALUE) return;
        FindClose(f);
        if (strlen(fd.cFileName) == end - at) memcpy(out + at, fd.cFileName, end - at);
        const size_t dn = strlen(dir);
        snprintf(dir + dn, sizeof dir - dn, "/%s", fd.cFileName);
        if (!sep) break;
        at = end + 1;
    }
}

/* game_file for a mod's path in any case: a mod may ship pack/actor/x.pack.zs where the game has Pack/Actor/X.pack.zs, which
   Windows finds as it is and a case-sensitive file system (Linux) only in the game's own case */
static int game_file_cased(const char *rel, char *out, size_t cap) {
    if (game_file(rel, out, cap)) return 1;
    char cased[MAX_PATH];
    game_case(rel, cased, sizeof cased);
    return strcmp(cased, rel) && game_file(cased, out, cap);
}

/* (longshot) the file the merged-file step builds on where no mod has one: the game's, but for a text archive the build
   reworded for the PC (host/texts.c), which is what the game would be served: a texts patch keeps that wording */
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap);
static int merge_base_file(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    romfs_key(rel, key, sizeof key);
    return hos_texts_romfs(key, NULL, out, cap) || game_file_cased(rel, out, cap);
}

static int ends_ci(const char *s, const char *tail);

/* (longshot) a folder of a mod's romfs named as an archive (romfs/<path>.zs/): the members it puts into that archive by their
   path inside it (romfs_merge.h), recursively: member is the path inside the archive so far ("" at its root) */
static int index_members(const char *host_dir, const char *archive_rel, const char *member, int depth, int mod) {
    if (depth > 32) return 0;
    char pat[MAX_PATH], key[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", host_dir);
    snprintf(key, sizeof key, "%s", archive_rel);
    lower_slash(key);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char host[MAX_PATH], sub[MAX_PATH];
        if ((size_t)snprintf(host, sizeof host, "%s\\%s", host_dir, fd.cFileName) >= sizeof host ||
            (size_t)snprintf(sub, sizeof sub, "%s%s%s", member, *member ? "/" : "", fd.cFileName) >= sizeof sub)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) hos_log("mods: %s is a link to a folder: left out", host);
            else n += index_members(host, archive_rel, sub, depth + 1, mod);
            continue;
        }
        romfs_member(key, archive_rel, sub, host, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                     ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime, mod);
        n++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return n;
}

/* a mod's romfs folder, recursively: rel is the path inside the RomFS so far ("" at its root) */
static int index_romfs(const char *host_dir, const char *rel, int depth, int mod) {
    if (depth > 32) return 0;   /* (longshot: no RomFS is this deep) */
    if (!depth) {   /* (longshot) the romfs folder itself a link (to / in a mod's archive): the walk covered the whole disk */
        const DWORD at = GetFileAttributesA(host_dir);
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_REPARSE_POINT)) {
            hos_log("mods: %s is a link to a folder: left out", host_dir);
            return 0;
        }
    }
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", host_dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int files = 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char host[MAX_PATH], key[MAX_PATH], sub_rel[MAX_PATH];
        snprintf(host, sizeof host, "%s\\%s", host_dir, fd.cFileName);
        /* (longshot) a link to a folder is not followed (two links back up made the walk endless); links to files are
           (mod managers place files as links) */
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            hos_log("mods: %s is a link to a folder: left out", host);
            continue;
        }
        snprintf(sub_rel, sizeof sub_rel, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName);
        snprintf(key, sizeof key, "%s", sub_rel);
        lower_slash(key);
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir && ends_ci(fd.cFileName, ".zs")) {   /* (longshot) an archive's members by their path: romfs_merge.h */
            mods[mod].members += index_members(host, sub_rel, "", 0, mod);
            continue;
        }
        if (!is_dir && is_sizes(key)) {   /* (a size table: merged, never served as it is) */
            shipped = (Shipped *)realloc(shipped, sizeof *shipped * (size_t)(nshipped + 1));
            shipped[nshipped++] = (Shipped){_strdup(host), _strdup(key), mod, strcmp(key, sizes_key) != 0};
            for (char *p = shipped[nshipped - 1].host; *p; p++) if (*p == '\\') *p = '/';   /* (read with fopen: hos_zs_read) */
            continue;   /* (not one of its files: the merged table is served in the game's) */
        }
        put(key, host, sub_rel, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
            ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime, is_dir, mod);
        if (is_dir) {
            files += index_romfs(host, sub_rel, depth + 1, mod);
        } else {
            char game[MAX_PATH];
            if (game_file(sub_rel, game, sizeof game)) mods[mod].replaced++;
            else mods[mod].added++;
            files++;
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return files;
}

/* (longshot) a mod's patches folder (<mod>/patches, beside its romfs), recursively: its typed patch files (*.json,
   host/mod_patch.h), read in the merged-file step (romfs_merge.h). rel is the path in the mod's folder so far */
static int index_patches(const char *host_dir, const char *rel, int depth, int mod) {
    if (depth > 16) return 0;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", host_dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        char host[MAX_PATH], sub[MAX_PATH];
        if ((size_t)snprintf(host, sizeof host, "%s\\%s", host_dir, fd.cFileName) >= sizeof host ||
            (size_t)snprintf(sub, sizeof sub, "%s/%s", rel, fd.cFileName) >= sizeof sub)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) n += index_patches(host, sub, depth + 1, mod);
            continue;
        }
        if (!ends_ci(fd.cFileName, ".json")) continue;
        romfs_patch(sub, host, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                    ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime, mod);
        n++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return n;
}

/* (longshot) a mod's content stage's outputs (host/mod_content.h), as its own files: romfs/ is indexed as its romfs folder,
   patches/ as its patches, and each packs/<name>.txt is a new pack made in the merged-file step (romfs_merge.h) */
static int index_romfs(const char *host_dir, const char *rel, int depth, int mod);
static void index_content(const char *dir, int mod) {
    char sub[MAX_PATH], pat[MAX_PATH];
    snprintf(sub, sizeof sub, "%s\\romfs", dir);
    if (GetFileAttributesA(sub) != INVALID_FILE_ATTRIBUTES) mods[mod].files += index_romfs(sub, "", 0, mod);
    snprintf(sub, sizeof sub, "%s\\patches", dir);
    if (GetFileAttributesA(sub) != INVALID_FILE_ATTRIBUTES) mods[mod].patch_files += index_patches(sub, "content/patches", 0, mod);
    snprintf(pat, sizeof pat, "%s\\packs\\*.txt", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        snprintf(sub, sizeof sub, "%s\\packs\\%s", dir, fd.cFileName);
        romfs_content_pack(sub, dir, mod);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

static int dir_exists(const char *path) {
    const DWORD at = GetFileAttributesA(path);
    return at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
}

/* a folder in an "exefs_patches" folder (any case) that holds .ips or .pchtxt files: Atmosphere's
   atmosphere/exefs_patches/<name>/. A patch set too only without a romfs, exefs or cheats folder (find_mods): with one it is a
   mod of the usual layout, its code in its exefs folder (nx2/exefs_patches.py patch_set, the same rule: the same code hashed) */
static int patch_set(const char *dir) {
    const char *last = strrchr(dir, '\\'), *slash = strrchr(dir, '/');
    if (slash > last) last = slash;
    if (!last) return 0;
    const char *parent = last;
    while (parent > dir && parent[-1] != '\\' && parent[-1] != '/') parent--;
    if (last - parent != 13 || _strnicmp(parent, "exefs_patches", 13)) return 0;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        const size_t n = strlen(fd.cFileName);
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            && ((n > 4 && !_stricmp(fd.cFileName + n - 4, ".ips")) || (n > 7 && !_stricmp(fd.cFileName + n - 7, ".pchtxt"))))
            found = 1;
    } while (!found && FindNextFileA(f, &fd));
    FindClose(f);
    return found;
}

static int mods_frozen;   /* (longshot, hot reload) from the end of the start the array never moves: the Mods tab's thread
                             reads it (hos_mod_info hands out its strings); a mod found later takes a place kept (MODS_LATER) */
#define MODS_LATER 64
static int start_mods = 1 << 30;   /* (longshot, hot reload) how many mods the start found: those after came while it runs */
static int rescanning;    /* (longshot) find_mods walks the mods folder again while the game runs (hot_rescan) */
static int known_path(const char *path);
static Mod *new_mod(void) {
    if (nmods == cap_mods) {
        if (mods_frozen) return NULL;
        mods = (Mod *)realloc(mods, sizeof *mods * (size_t)(cap_mods = cap_mods ? cap_mods * 2 : 16));
    }
    Mod *m = &mods[nmods++];
    memset(m, 0, sizeof *m);
    return m;
}

/* (longshot) a file a manifest mod can be: a .lsmod, or a .zip (the loader says whether it holds mod.json) */
static int package_name(const char *name) {
    const size_t n = strlen(name);
    return (n > 6 && !_stricmp(name + n - 6, ".lsmod")) || (n > 4 && !_stricmp(name + n - 4, ".zip"));
}

/* (longshot) whether a package holds a native/ folder's files (a native source mod packed): its central directory read, once */
static int package_has_native(const char *path) {
    char why[MOD_ARCHIVE_WHY];
    ModArchive *a = mod_archive_open(path, NULL, why, sizeof why);
    int has = 0;
    for (int i = 0; a && i < mod_archive_count(a) && !has; i++)
        has = !mod_archive_is_folder(a, i) && !strncmp(mod_archive_name(a, i), "native/", 7);
    mod_archive_close(a);
    return has;
}

static void find_mods(const char *dir, const char *name, int depth) {
    char probe[MAX_PATH];
    if (rescanning && depth > 0 && known_path(dir)) return;   /* (a mod the list has: the rescan looks at it apart) */
    /* (longshot) a folder with mod.json: a manifest mod, under its manifest's id, off until mods.json names it */
    snprintf(probe, sizeof probe, "%s\\mod.json", dir);
    const DWORD manifest_at = depth > 0 ? GetFileAttributesA(probe) : INVALID_FILE_ATTRIBUTES;
    const int mod_json = manifest_at != INVALID_FILE_ATTRIBUTES && !(manifest_at & FILE_ATTRIBUTE_DIRECTORY);
    const char *manifest_id = mod_json ? modrt_found(dir, name, 0) : NULL;
    snprintf(probe, sizeof probe, "%s\\romfs", dir);
    const int has_romfs = dir_exists(probe);
    snprintf(probe, sizeof probe, "%s\\exefs", dir);
    const int has_exefs = dir_exists(probe);
    snprintf(probe, sizeof probe, "%s\\cheats", dir);
    const int has_cheats = dir_exists(probe);
    const int is_set = depth > 0 && !has_romfs && !has_exefs && !has_cheats && !mod_json && patch_set(dir);
    if ((has_romfs || has_exefs || has_cheats || is_set || manifest_id) && depth > 0) {
        /* (longshot) a folder with mod.json never brings code by the emulator path: its exefs patches and cheats are not
           applied (nx2/exefs_patches.py leaves the folder out the same way), as a manifest mod's code is the unsafe tier's,
           behind its own grant (assets/modding/docs/manifest.md). One whose mod.json cannot be read, with a romfs folder, keeps
           serving that as an emulator mod does */
        if (manifest_id && (has_exefs || has_cheats) && !rescanning)
            hos_log("mods: %s: its %s%s%s not applied: a folder with mod.json brings no code that way", name,
                    has_exefs ? "exefs patches" : "", has_exefs && has_cheats ? " and " : "", has_cheats ? "cheats are" : " are");
        if (manifest_id && modrt_broken(manifest_id) && has_romfs) {
            hos_log("mods: %s: its mod.json cannot be read: its romfs folder is served as an emulator mod's", name);
            manifest_id = NULL;
        }
        Mod *m = new_mod();
        if (!m) return;   /* (found while the game runs, and no place kept is left: rescan_said) */
        snprintf(m->path, MAX_PATH, "%s", dir);
        snprintf(m->name, MAX_PATH, "%s", manifest_id ? manifest_id : name);
        m->romfs = has_romfs, m->patch_set = is_set;
        m->exefs = (has_exefs && !mod_json) || is_set, m->cheats = has_cheats && !mod_json;
        m->id = manifest_id;
        m->enabled = !manifest_id;
        if (manifest_id) {   /* (longshot, the unsafe tier: its own sites, nx2/mod_sites.py) */
            snprintf(probe, sizeof probe, "%s\\sites.toml", dir);
            const DWORD at = GetFileAttributesA(probe);
            m->sites = at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
            snprintf(probe, sizeof probe, "%s\\native", dir);
            m->native = dir_exists(probe);
        }
        return;
    }
    if (depth >= 4) return;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!is_dir && !package_name(fd.cFileName)) continue;
        if (fd.cFileName[0] == '-' || fd.cFileName[0] == '_') {
            if (!rescanning) hos_log("mods: %s\\%s is off (its name starts with %c)", dir, fd.cFileName, fd.cFileName[0]);
            continue;
        }
        if (!depth && !modrt_tests_wants(fd.cFileName)) continue;   /* (a test run of one mod: its folder alone) */
        char sub[MAX_PATH], sub_name[MAX_PATH];
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        snprintf(sub_name, sizeof sub_name, "%s%s%s", name, *name ? "/" : "", fd.cFileName);
        if (is_dir) {
            find_mods(sub, sub_name, depth + 1);
            continue;
        }
        /* (longshot) a package: a manifest mod when the loader finds mod.json at its root */
        if (rescanning && (known_path(sub) || nmods == cap_mods)) continue;
        const char *id = modrt_found(sub, sub_name, 1);
        if (!id) continue;
        Mod *m = new_mod();
        if (!m) continue;
        snprintf(m->path, MAX_PATH, "%s", sub);
        snprintf(m->name, MAX_PATH, "%s", id);
        m->id = id, m->package = 1;
        m->native = package_has_native(sub);   /* (longshot, spec 8.6: a native mod may come packed; its native/ hashed from it) */
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

/* (longshot) one row per manifest id: a folder wins over a package of its id (its files are the ones served), else the first
   found stands for it. The loader keeps every version found for the resolver */
static void merge_ids(void) {
    int k = 0;
    for (int i = 0; i < nmods; i++) {
        int dup = -1;
        for (int j = 0; j < k && dup < 0 && mods[i].id; j++)
            if (mods[j].id && !strcmp(mods[j].id, mods[i].id)) dup = j;
        if (dup < 0) mods[k++] = mods[i];
        else if (mods[dup].package && !mods[i].package) mods[dup] = mods[i];
    }
    nmods = k;
}
static int mod_cmp(const void *a, const void *b) { return _stricmp(((const Mod *)a)->name, ((const Mod *)b)->name); }

/* ---- mods.json: the order and the switches (and the cheats', cheats.c). mods_list.h reads and writes its text */
static ModsList list;   /* the file as last read or written: every entry, those of mods that are not there too, and what else it holds */
/* (longshot) mods-trust.json beside it (host/mods_trust.h), as last read: the code the player accepted and the unsafe tier's
   grants. trust_bad: there and not a list (nothing of it counts, and no hash is taken once) */
static ModsList trust;
static int trust_bad;
typedef struct { char *key; int on; } CheatSwitch;
static CheatSwitch *cheat_switches;   /* the cheats switched in this run (the others' switches are the list's) */
static int ncheat_switches;
typedef struct { char *name; int enabled; } Synced;
static Synced *synced;   /* the Mods tab's order and switches when the list was last read or written: what differs is this run's change */
static int nsynced;
static int list_bad, unsaved;           /* mods.json is not a list; the last change could not be written: the Mods tab says so (mod_text) */
static int list_read_only;              /* (longshot) Safe start: mods.json is read for the system mods' switches, never written */
static char old_state_path[MAX_PATH];   /* longshot_mods.txt in the game folder: the list of builds before mods.json */
static char state_game_dir[MAX_PATH];   /* the game folder state_file was given: note_state_file's, after a write too */
static char state_note[MAX_PATH];       /* modcache/mods_json.txt: where the list is, for the build (note_state_file) */
static char note_game_dir[MAX_PATH];    /* the game folder note_state_file was given: write_state notes a list it makes */
static char built_path[MAX_PATH];       /* exefs_patches.txt in the game folder: what the last build applied (exefs_status) */

/* A file under limit bytes, a NUL after it, *len its length. NULL with *why: it cannot be opened or held (which may pass), or
   is too large (which does not) */
static const char cannot_open[] = "it cannot be opened", too_large[] = "it is too large";
static char *read_bytes(const char *path, long limit, size_t *len, const char **why) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        *why = cannot_open;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = n >= 0 && n < limit ? (char *)malloc((size_t)n + 1) : NULL;
    if (s) s[*len = fread(s, 1, (size_t)n, f)] = 0;
    else *why = n >= limit ? too_large : cannot_open;
    fclose(f);
    return s;
}
static char *read_text(const char *path) {
    size_t len;
    const char *why;
    return read_bytes(path, 16 << 20, &len, &why);
}
static int path_exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
static int same_path(const char *a, const char *b) {
#ifdef _WIN32
    return !_stricmp(a, b);
#else
    return !strcmp(a, b);
#endif
}
/* text as the file at path, whole or not at all: written beside it and moved over it. Another program that has the file open
   (a launcher reading it, a scanner) stops the move on Windows for a moment: tried again for about a tenth of a second.
   A folder that takes no new file while the file itself may be written has the file written in place, as the settings are
   there (host/hos_atomic_file.h): the game confined, whose sandbox gives mods.json alone (host/sandbox_linux.c, the game
   folder read only; host/sandbox_win_plan.h). Not whole if killed then, as the settings; a file that is not there is not
   made */
static int write_file(const char *path, const char *text, size_t len) {
    char tmp[MAX_PATH + 8];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        const int refused = errno == EACCES || errno == EPERM;
        if (!refused || !path_exists(path) || !(f = fopen(path, "wb"))) return 0;
        const int whole = fwrite(text, 1, len, f) == len, shut = fclose(f) == 0;
        if (!whole || !shut) return 0;
        static int told;
        if (!told++) hos_log("mods: %s written in place (its folder takes no new file: the game is confined)", path);
        return 1;
    }
    const int written = fwrite(text, 1, len, f) == len, closed = fclose(f) == 0;
    for (int i = 0; written && closed && i < 8; i++) {
        if (i) Sleep(15);
        if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return 1;
    }
    remove(tmp);
    return 0;
}

static char trust_path[MAX_PATH + 16], trust_game_dir[MAX_PATH];   /* (the game folder: state_file's) */
/* (longshot) A test run's (HOS_MOD_TESTS): the player's list, whose trust file the run reads, into out: the HOS_MODS_LIST
   the run was started with (testing.c keeps it as HOS_MOD_TESTS_PLAYER_LIST), else beside the settings file, else the game
   folder's. 0 outside a test run */
static int tests_player_list(char *out, size_t cap) {
    const char *tests = getenv("HOS_MOD_TESTS"), *named = getenv("HOS_MOD_TESTS_PLAYER_LIST");
    if (!tests || !tests[0]) return 0;
    const char *options = hos_options_file(), *sep = options[0] ? last_sep(options) : NULL;
    const int n = named && named[0] ? snprintf(out, cap, "%s", named)
                : sep ? snprintf(out, cap, "%.*smods.json", (int)(sep + 1 - options), options) : -1;
    if (n < 0 || (size_t)n >= cap) snprintf(out, cap, "%smods.json", trust_game_dir);
    return 1;
}

/* (longshot) the trust file, read again (at the start, and after a yes is kept): nothing of a file that is not a list */
static void read_trust(void) {
    mods_list_free(&trust);
    memset(&trust, 0, sizeof trust);
    trust_bad = 0;
    /* (the game's test mode, host/modapi/testing.c: its list is the run's own, but the trust file is the player's, read
       and never written: an unsafe permission is granted a tested mod only when the player granted it, audit L8) */
    char player[MAX_PATH];
    const char *list = tests_player_list(player, sizeof player) ? player : state_path;
    if (!mods_trust_path(list, trust_game_dir, trust_path, sizeof trust_path)) {
        trust_path[0] = 0;
        static int told;
        if (!told++)
            hos_log("mods: no trust file can be named beside %s: no mod's code is accepted and no unsafe permission "
                    "granted, and a yes is asked again at the next start", list[0] ? list : "(no list)");
    }
    if (!trust_path[0] || !path_exists(trust_path)) return;
    size_t len = 0;
    const char *why = "";
    char *text = read_bytes(trust_path, MODS_LIST_MAX, &len, &why);
    if (!text || !mods_list_parse(&trust, text, len, &why)) {
        memset(&trust, 0, sizeof trust);
        trust_bad = 1;
        hos_log("mods: %s is not a list (%s): no mod's code is accepted and no unsafe permission granted from it", trust_path, why);
    }
    free(text);
}
/* id's entry in the trust file, NULL none (an id twice: the first) */
static const ModsListMod *trusted(const char *id) {
    for (int e = 0; id && e < trust.nmods; e++)
        if (!strcmp(trust.mods[e].id, id)) return &trust.mods[e];
    return NULL;
}
/* the trust entry's key as mods.json's "granted" holds it (JSON text), NULL none */
static const char *trusted_raw(const char *id, const char *key) {
    const ModsListMod *m = trusted(id);
    for (int x = 0; m && x < m->nextra; x++)
        if (!strcmp(m->extra[x].key, key)) return m->extra[x].value;
    return NULL;
}
/* The player's yes kept in the trust file: id's key set to value (host/mods_trust.h). A confined game cannot write the file:
   it asks the broker to (hos_broker_trust_set), which keeps a grant taken back and nothing else (code accepted and an
   unsafe grant then last this run); an unconfined one, with no broker, writes it in place. 1 kept (and read again) */
static int trust_keep(const char *id, const char *key, const char *value) {
    char player[MAX_PATH];
    if (list_read_only || !trust_path[0] || tests_player_list(player, sizeof player)) return 0;   /* (a test run: never written) */
    int kept = hos_broker_trust_set(id, key, value);
    if (kept < 0) {   /* (no broker: the game is not confined, and writes it itself) */
        size_t len = 0, out_len = 0;
        const char *why = "";
        char *text = path_exists(trust_path) ? read_bytes(trust_path, MODS_LIST_MAX, &len, &why) : NULL;
        char *out = mods_trust_edit(text, len, id, key, value, &out_len, &why);
        kept = out && mods_trust_write_file(trust_path, out, out_len);
        if (!out) hos_log("mods: %s: %s not kept in %s (%s)", id, key, trust_path, why);
        free(text), free(out);
    }
    if (!kept) hos_log("mods: %s: %s could not be kept in %s: it is asked again at the next start (a confined game keeps a grant "
                       "taken back alone: code accepted and an unsafe grant are kept by the launcher, or by a start with no "
                       "script mod on)", id, key, trust_path);
    read_trust();
    return kept > 0;
}

/* Where mods.json is: HOS_MODS_LIST=<path> when it is set (the launcher keeps one list per instance and names it at every
   start: that file is read and written, nothing is carried into it and no note is left for the build, which the launcher
   tells with make_game.py --mods); else beside the player's settings file (host/options_path.c chose it: HOS_OPTIONS_FILE's
   folder, else the user folder --user names, the launcher's, the same for every build it starts), and in the game folder
   when the settings are there (a game started by itself) or nowhere. One rule for both files: an update into a new folder
   keeps the list */
static int named_list(void) {
    const char *named = getenv("HOS_MODS_LIST");
    return named && named[0] && strlen(named) < sizeof state_path;
}
static void state_file(const char *game_dir) {
    const char *options = hos_options_file(), *sep = options[0] ? last_sep(options) : NULL;
    const int n = named_list() ? snprintf(state_path, sizeof state_path, "%s", getenv("HOS_MODS_LIST"))
                : sep ? snprintf(state_path, sizeof state_path, "%.*smods.json", (int)(sep + 1 - options), options) : -1;
    if (n < 0 || n >= (int)sizeof state_path) snprintf(state_path, sizeof state_path, "%smods.json", game_dir);
    snprintf(old_state_path, sizeof old_state_path, "%slongshot_mods.txt", game_dir);
    snprintf(trust_game_dir, sizeof trust_game_dir, "%s", game_dir);
    snprintf(state_note, sizeof state_note, "%smodcache/mods_json.txt", game_dir);
    snprintf(state_game_dir, sizeof state_game_dir, "%s", game_dir);
    snprintf(built_path, sizeof built_path, "%sexefs_patches.txt", game_dir);
}

/* The game folder's list into the user folder, once: a player who started the game by itself and starts it through the
   launcher now keeps their order and switches, as they keep their settings (host/options_path.c hos_options_carry, and by its
   rules: when the user folder has no list, not with a settings file of the run's own, a copy that leaves the game folder's
   file as it is, which is the list again when the game is started by itself). Only a file that is a list is carried */
static void carry_state(const char *game_dir) {
    const char *own = getenv("HOS_OPTIONS_FILE"), *why = "";
    char beside[MAX_PATH];
    snprintf(beside, sizeof beside, "%smods.json", game_dir);
    if ((own && own[0]) || named_list() || same_path(beside, state_path) || path_exists(state_path) || !path_exists(beside)) return;
    size_t len = 0;
    char *text = read_bytes(beside, MODS_LIST_MAX, &len, &why);
    ModsList carried;
    if (!text || !mods_list_parse(&carried, text, len, &why)) {
        hos_log("mods: %s is not a list of mods (%s): not copied to %s", beside, why, state_path);
    } else {
        mods_list_free(&carried);
        if (write_file(state_path, text, len)) {
            hos_log("mods: the list in %s was copied to %s, where every build the launcher starts reads it now (the game "
                    "folder's copy is left as it is: it is the list when the game is started by itself)", beside, state_path);
        } else {   /* (a user folder that cannot be written: this run reads and keeps the game folder's, as the settings do) */
            hos_log("mods: %s could not be copied to %s: this run keeps the game folder's", beside, state_path);
            snprintf(state_path, sizeof state_path, "%s", beside);
        }
    }
    free(text);
}

/* A mod's id in mods.json: "local/" and its path under the mods folder, until mods have manifests. The game's file names
   are UTF-8 (on Windows by the exe's manifest: nx2/win_manifest.py), which is what the file holds. 0 (out "") for a name
   that is not (bytes of a Linux folder's name; a name outside ASCII on a Windows from before the manifest's code page):
   that mod is never named in the file, so it is on and after the named ones. An id is the folder's name exactly as the disk
   has it: compared byte for byte, here and in the build, on every system */
static int mod_id(const char *name, char *out, size_t cap) {
    if (mods_list_utf8(name) && snprintf(out, cap, "local/%s", name) < (int)cap) return 1;
    out[0] = 0;
    return 0;
}
/* (longshot) a row's id: a manifest mod's own (checked by its reader: "owner/name"), else local/ and its folder */
static int row_id(const Mod *m, char *out, size_t cap) {
    if (m->id && snprintf(out, cap, "%s", m->id) < (int)cap) return 1;
    return mod_id(m->name, out, cap);
}

/* The build (nx2/exefs_patches.py list_file) is given the game folder only, so a list that is not there is named there:
   modcache/mods_json.txt holds its path, and is taken away when the list is beside the game or not there at all. With or
   without mods, once the list exists: a build may come after mods are added. A run with a settings file of its own (HOS_OPTIONS_FILE: a test, a script) leaves the note
   as it is, as it leaves the player's settings. A list the launcher names (HOS_MODS_LIST) is told to its builds with
   make_game.py --mods, never by a note: a note an earlier start left is taken away, so a build without --mods does not take
   the acceptance of another list's mods (it reads the game folder's list then) */
static void note_state_file(const char *game_dir) {
    const char *own = getenv("HOS_OPTIONS_FILE");
    if (game_dir != note_game_dir) snprintf(note_game_dir, sizeof note_game_dir, "%s", game_dir);
    if (named_list()) {
        if (remove(state_note) == 0)
            hos_log("mods: %s is taken away: the list is %s (HOS_MODS_LIST), which a build is given with make_game.py --mods",
                    state_note, state_path);
        return;
    }
    if (own && own[0]) return;
    char beside[MAX_PATH], path[MAX_PATH + 2];
    snprintf(beside, sizeof beside, "%smods.json", game_dir);
    if (same_path(beside, state_path) || !mods_list_utf8(state_path)) {   /* (the note is UTF-8, as the game's paths are) */
        remove(state_note);
        return;
    }
    /* No list there yet (no mods, none switched): nothing to name. The build follows a note only to a file that is there,
       so it reads the game folder's list either way; this keeps a start with no mods from writing into the game folder */
    if (GetFileAttributesA(state_path) == INVALID_FILE_ATTRIBUTES) {
        remove(state_note);
        return;
    }
    snprintf(path, sizeof path, "%s\n", state_path);
    char *now = read_text(state_note);
    const int same = now && !strcmp(now, path);
    free(now);
    if (same) return;
    CreateDirectoryA(cache_dir, NULL);
    if (!write_file(state_note, path, strlen(path)))
        hos_log("mods: cannot write %s: a build of the game that is not told the user folder does not find %s", state_note, state_path);
}

/* longshot_mods.txt as a list: one line a mod, "on <name>" or "off <name>", and "cheat <key> on|off" */
static void read_old_state(char *text) {
    for (char *line = text; line && *line;) {
        char *end = strpbrk(line, "\r\n"), *next = end ? end + strspn(end, "\r\n") : NULL;
        if (end) *end = 0;
        const int on = !strncmp(line, "on ", 3), off = !strncmp(line, "off ", 4);
        char id[MAX_PATH + 8], key[64], sw[8];
        if ((on || off) && mod_id(line + (on ? 3 : 4), id, sizeof id)) {
            ModsListMod *grown = (ModsListMod *)realloc(list.mods, sizeof *grown * (size_t)(list.nmods + 1));
            if (grown) list.mods = grown, grown[list.nmods++] = (ModsListMod){_strdup(id), on, NULL, 0};
        } else if (!strncmp(line, "cheat ", 6) && sscanf(line + 6, "%63s %7s", key, sw) == 2 && mods_list_utf8(key)) {
            mods_list_cheat_set(&list, key, !strcmp(sw, "on"));
        }
        line = next;
    }
}

/* The Mods tab's order and switches as the list has them now: from here on, what differs is a change of this run */
static void sync_tab(void) {
    for (int i = 0; i < nsynced; i++) free(synced[i].name);
    Synced *grown = (Synced *)realloc(synced, sizeof *synced * (size_t)(nmods + 1));
    nsynced = 0;
    if (!grown) return;
    synced = grown;
    for (; nsynced < nmods; nsynced++) synced[nsynced] = (Synced){_strdup(mods[nsynced].name), mods[nsynced].enabled};
}
static int tab_moved(void) {   /* the tab's order is not the one last read or written */
    if (nsynced != nmods) return 1;
    for (int i = 0; i < nmods; i++)
        if (!synced[i].name || strcmp(synced[i].name, mods[i].name)) return 1;
    return 0;
}
static int tab_switched(const Mod *m) {   /* this mod's switch is not the one last read or written */
    for (int i = 0; i < nsynced; i++)
        if (synced[i].name && !strcmp(synced[i].name, m->name)) return synced[i].enabled != m->enabled;
    return 1;
}

/* What a mod's note on the Mods tab says first about the list itself, on every mod: the file is not a list (every mod is on,
   which the tab would not show otherwise); the last change is not saved */
static void list_note(Mod *m) {
    if (!list_bad && !unsaved) return;
    char own[sizeof m->note];
    snprintf(own, sizeof own, "%s", m->note);
    snprintf(m->note, sizeof m->note, "%s%s%s", list_bad ? "mods.json is not a list of mods, so every mod is on (the log says why). " : "",
             unsaved ? "The last change is not saved yet: mods.json could not be written. " : "", own);
    const size_t n = strlen(m->note);
    if (n && m->note[n - 1] == ' ') m->note[n - 1] = 0;
}

static int write_state(void);
/* (longshot, hot reload) the bytes of mods.json as this run last read or wrote them, as one number: a notice of the file
   that finds it so is this run's own write (hot_list) */
static uint64_t list_hash;
static int list_hash_set;
static uint64_t bytes_hash(const char *t, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)t[i]) * 0x100000001b3ull;
    return h;
}

/* ---- a mod's code, and the player's acceptance of it */
static uint32_t fnv32_file(const char *path, int *ok);
static int ends_ci(const char *s, const char *tail);
static int is_patch_file(const char *name) { return ends_ci(name, ".ips") || ends_ci(name, ".pchtxt"); }
static int is_code_module(const char *name) { return !_strnicmp(name, "subsdk", 6); }
static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
/* a code file larger than this is not hashed, so its mod is never accepted (nx2/exefs_patches.py CODE_FILE_MAX: the build does
   not read it either); a code module is a few hundred KB */
#define CODE_FILE_MAX (64ll << 20)
/* exefs_patches.txt's first line starts with this from the builds that ask before they take a mod's code (nx2/exefs_patches.py
   LIST_HEADER): the migration (built_before) reads only a list without it, one a build from before wrote */
#define LIST_HEADER "# exefs_patches.txt "

/* A name exefs_patches.txt can hold as it is (nx2/exefs_patches.py listable): no tab, carriage return or line feed in it (they
   would make fields or a line of their own there, which would be read as another mod's), and UTF-8 text. A mod with code
   whose name, or a code file's, is not is never accepted (its code is "unnamed"), and the build leaves its lines out */
static int listable(const char *name) { return !strpbrk(name, "\t\r\n") && mods_list_utf8(name); }
static int code_hashed(const Mod *m) { return !strncmp(m->code, "sha256:", 7); }

/* (longshot, the unsafe tier) A manifest mod's code files: its sites.toml (its own hook sites) and every file of its native/
   folder (native source mods: sources, headers, vendored code), as '/'-separated names under the mod's folder; names with a
   leading '.' left out at every depth (an editor's files), at most NATIVE_DEPTH folders deep and NATIVE_FILES files (more:
   no hash). nx2/mod_sites.py code_files is the same list */
#define NATIVE_DEPTH 8
#define NATIVE_FILES 1024
#define SITES_TABLE_MAX (1ll << 20)   /* (nx2/mod_sites.py TABLE_MAX) */
static int native_files(const char *root, const char *rel, int depth, char ***names, int *n, int *named) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\%s\\*", root, rel);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 1;
    int ok = 1;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[MAX_PATH];
        if (snprintf(sub, sizeof sub, "%s/%s", rel, fd.cFileName) >= (int)sizeof sub) { ok = 0; break; }
        *named &= listable(fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth + 1 >= NATIVE_DEPTH || !native_files(root, sub, depth + 1, names, n, named)) { ok = 0; break; }
            continue;
        }
        if (*n >= NATIVE_FILES) { ok = 0; break; }
        char **grown = (char **)realloc(*names, sizeof **names * (size_t)(*n + 1));
        if (!grown || !(grown[*n] = _strdup(sub))) { if (grown) *names = grown; ok = 0; break; }
        *names = grown, (*n)++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return ok;
}

/* (a mod's code hash: SHA-256 over its code files, each as its name's bytes, a 0 byte, its size (8 bytes, little-endian) and its
   bytes; "sha256:" and 64 lower-case hex digits) */
static void code_hash_size(ModSha256 *h, uint64_t size) {
    uint8_t le[8];
    for (int b = 0; b < 8; b++) le[b] = (uint8_t)(size >> (8 * b));
    mod_sha256_add(h, le, sizeof le);
}
static void code_hash_done(ModSha256 *h, char *out, size_t cap) {
    char hex[65];
    mod_sha256_hex(h, hex);
    snprintf(out, cap, "sha256:%s", hex);
}

static void manifest_code_hash(Mod *m) {
    char **names = NULL;
    int n = 0, named = 1, ok = 1;
    if (m->native) ok = native_files(m->path, "native", 0, &names, &n, &named);
    if (ok && m->sites) {
        char **grown = (char **)realloc(names, sizeof *names * (size_t)(n + 1));
        if (grown && (grown[n] = _strdup("sites.toml")) != NULL) names = grown, n++;
        else ok = 0, names = grown ? grown : names;
    }
    qsort(names, (size_t)n, sizeof *names, name_cmp);   /* ("native/..." before "sites.toml": the bytes' order) */
    ModSha256 h;
    mod_sha256_init(&h);
    for (int i = 0; i < n && ok && named; i++) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s/%s", m->path, names[i]);
        for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
        FILE *in = fopen(path, "rb");
        long long size = -1;
        if (in && !_fseeki64(in, 0, SEEK_END)) size = _ftelli64(in), _fseeki64(in, 0, SEEK_SET);
        const long long cap = strcmp(names[i], "sites.toml") ? CODE_FILE_MAX : SITES_TABLE_MAX - 1;
        if (size < 0 || size > cap) {
            if (in) fclose(in);
            ok = 0;
            break;
        }
        mod_sha256_add(&h, names[i], strlen(names[i]) + 1);   /* (its name and the 0 after it) */
        code_hash_size(&h, (uint64_t)size);
        uint8_t buf[1 << 14];
        size_t got;
        long long seen = 0;
        while ((got = fread(buf, 1, sizeof buf, in)) > 0) {
            mod_sha256_add(&h, buf, got);
            seen += (long long)got;
        }
        fclose(in);
        if (seen != size) ok = 0;
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    if (!named) snprintf(m->code, sizeof m->code, "unnamed");
    else if (ok && n) code_hash_done(&h, m->code, sizeof m->code);
    else snprintf(m->code, sizeof m->code, "unreadable");
}

/* (longshot) A packed native mod's code hash, from its archive's entries: what manifest_code_hash makes of the same files
   unpacked (nx2/native_mods.py extracts them so, and hashes the folder), so a mod accepted as a folder stays accepted packed
   and the other way. Its entries under native/ that are files, no part of whose name starts with '.', and a sites.toml at its
   root; at most NATIVE_FILES, NATIVE_DEPTH folders deep, each file at most CODE_FILE_MAX (sites.toml SITES_TABLE_MAX - 1):
   else "unreadable", as for a folder */
static void package_code_hash(Mod *m) {
    char why[MOD_ARCHIVE_WHY];
    ModArchive *a = mod_archive_open(m->path, NULL, why, sizeof why);
    int *at = NULL, n = 0, ok = a != NULL;
    for (int i = 0; ok && i < mod_archive_count(a); i++) {
        const char *name = mod_archive_name(a, i);
        const int folder = mod_archive_is_folder(a, i);
        if (strcmp(name, "sites.toml") && strncmp(name, "native/", 7)) continue;
        if (!strcmp(name, "sites.toml") && folder) continue;
        int dot = 0, parts = 0;
        for (const char *p = name; *p; p++)
            if (*p == '/') parts++, dot |= p[1] == '.';
        if (dot) continue;   /* (an editor's file, at any depth: not the mod's code, as manifest_code_hash leaves it out) */
        const int depth = folder ? parts : parts - 1;   /* (the folders under native/ it is in, or is) */
        if (depth >= NATIVE_DEPTH || (!folder && n >= NATIVE_FILES)) ok = 0;
        if (folder || !ok) continue;
        int *grown = (int *)realloc(at, sizeof *at * (size_t)(n + 1));
        if (!grown) ok = 0;
        else at = grown, at[n++] = i;
    }
    /* (the names' bytes' order: "native/..." before "sites.toml"; an insertion sort, as a package holds few code files) */
    for (int i = 1; ok && i < n; i++)
        for (int k = i; k > 0 && strcmp(mod_archive_name(a, at[k - 1]), mod_archive_name(a, at[k])) > 0; k--) {
            const int t = at[k];
            at[k] = at[k - 1], at[k - 1] = t;
        }
    ModSha256 h;
    mod_sha256_init(&h);
    for (int i = 0; i < n && ok; i++) {
        const char *name = mod_archive_name(a, at[i]);
        const uint64_t cap = strcmp(name, "sites.toml") ? (uint64_t)CODE_FILE_MAX : (uint64_t)SITES_TABLE_MAX - 1;
        const uint64_t size = mod_archive_size(a, at[i]);
        void *data = NULL;
        size_t got = 0;
        if (size > cap || !mod_archive_read(a, at[i], (size_t)cap, &data, &got, why, sizeof why) || got != size) {
            free(data);
            ok = 0;
            break;
        }
        mod_sha256_add(&h, name, strlen(name) + 1);   /* (its name and the 0 after it) */
        code_hash_size(&h, (uint64_t)size);
        mod_sha256_add(&h, data, got);
        free(data);
    }
    free(at);
    mod_archive_close(a);
    if (ok && n) code_hash_done(&h, m->code, sizeof m->code);
    else snprintf(m->code, sizeof m->code, "unreadable");
}

/* The hash of a mod's code, as mods-trust.json's "accepted" keeps it and nx2/exefs_patches.py code_hash makes it: SHA-256 over
   each code file of its exefs folder (a patch file, .ips or .pchtxt; a code module, subsdk*: any case), in the order of
   their names' bytes, each as its name's bytes, a 0 byte, its size (8 bytes, little-endian) and its bytes. "sha256:" and 64
   lower-case hex digits into m->code; "" with no code file; "unreadable" when one cannot be read or is over CODE_FILE_MAX;
   "unnamed" when a code file's name is not listable (no file is read). It says that the code is the one the player
   accepted: an author's update cannot be made to have the same hash (FNV-1a 64's, before, could be made to collide in
   about 2^32 tries), so a changed mod asks again. An "accepted" of FNV-1a's, an older build's or the launcher's, matches
   no hash now: that mod asks once more */
static void code_hash(Mod *m) {
    m->code[0] = 0, m->code_patches = m->code_modules = 0;
    if (m->package && m->native) {   /* (longshot) a packed native mod: the same hash, from the archive's entries */
        package_code_hash(m);
        return;
    }
    if (m->sites || m->native) {   /* (longshot) a manifest mod's own code: sites.toml and native/ (nx2/mod_sites.py code_hash) */
        manifest_code_hash(m);
        return;
    }
    if (!m->exefs) return;
    char pat[MAX_PATH], path[MAX_PATH];
    /* (a patch set, atmosphere/exefs_patches/<name>/: its patch files are in the folder itself, and it has no modules) */
    snprintf(pat, sizeof pat, m->patch_set ? "%s\\*" : "%s\\exefs\\*", m->path);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    char **names = NULL;
    int n = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !(is_patch_file(fd.cFileName) || (!m->patch_set && is_code_module(fd.cFileName)))) continue;
        char **grown = (char **)realloc(names, sizeof *names * (size_t)(n + 1));
        if (!grown) break;
        names = grown;
        if ((names[n] = _strdup(fd.cFileName)) != NULL) n++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    qsort(names, (size_t)n, sizeof *names, name_cmp);
    ModSha256 h;
    mod_sha256_init(&h);
    int ok = n > 0, named = 1;
    for (int i = 0; i < n; i++) {   /* (what its code is, all of it: the warning counts them) */
        is_patch_file(names[i]) ? m->code_patches++ : m->code_modules++;
        named &= listable(names[i]);
    }
    for (int i = 0; i < n && named; i++) {
        snprintf(path, sizeof path, m->patch_set ? "%s/%s" : "%s/exefs/%s", m->path, names[i]);
        for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
        FILE *in = fopen(path, "rb");
        long long size = -1;
        if (in && !_fseeki64(in, 0, SEEK_END)) size = _ftelli64(in), _fseeki64(in, 0, SEEK_SET);
        if (size < 0 || size > CODE_FILE_MAX) {   /* (a file that cannot be read, or too large: no hash, so nothing accepted matches it) */
            if (in) fclose(in);
            ok = 0;
            break;
        }
        mod_sha256_add(&h, names[i], strlen(names[i]) + 1);   /* (its name and the 0 after it) */
        code_hash_size(&h, (uint64_t)size);
        uint8_t buf[1 << 16];
        size_t got;
        long long seen = 0;
        while ((got = fread(buf, 1, sizeof buf, in)) > 0) {
            mod_sha256_add(&h, buf, got);
            seen += (long long)got;
        }
        fclose(in);
        if (seen != size) {   /* (it changed while it was read) */
            ok = 0;
            break;
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    if (n && !named) snprintf(m->code, sizeof m->code, "unnamed");
    else if (ok) code_hash_done(&h, m->code, sizeof m->code);
    else if (n) snprintf(m->code, sizeof m->code, "unreadable");
}

/* The line of exefs_patches.txt for one patch file: "<mod>\t<file>\t<fnv32>\t", at a line's start; NULL none */
static const char *built_line(const char *built, const char *want) {
    const char *line = built ? strstr(built, want) : NULL;
    while (line && line != built && line[-1] != '\n') line = strstr(line + 1, want);
    return line;
}
/* The migration from the builds before the warning: a mod whose every patch file (as it is now) the last build put into the
   game (exefs_patches.txt: code, data, or nothing to apply in this version), so the player had it on and runs its code
   already. Only for a mod the trust file has no "accepted" for, and only from a list a build before wrote: one that does not start with
   LIST_HEADER (a list of these builds is never a way to take a mod's code unasked, whatever names it holds);
   nx2/exefs_patches.py taken_before is the same rule for the build. A line's kind is exactly code, data or empty (what a
   build before wrote; never this branch's "code+switch<n>", which no list the migration reads has), then a tab or the line's
   end; a line that starts with '#' is a comment, so a mod whose name does, is never taken */
static int old_kind(const char *kind) {
    const size_t n = !strncmp(kind, "code", 4) || !strncmp(kind, "data", 4) ? 4 : !strncmp(kind, "empty", 5) ? 5 : 0;
    return n && (kind[n] == '\t' || kind[n] == '\n' || !kind[n] || (kind[n] == '\r' && (kind[n + 1] == '\n' || !kind[n + 1])));
}
/* a list of a build before with a line of more fields than mod, file, hash, kind and note (that build wrote a note's tabs as
   spaces, so a fifth tab is a name's): such a name may forge another mod's line, and the list is not migrated from */
static int list_forged(const char *built) {
    int tabs = 0;
    for (const char *p = built; *p; p++) {
        if (*p == '\n') tabs = 0;
        else if (*p == '\t' && ++tabs > 4) return 1;
    }
    return 0;
}
static int built_before(const Mod *m, const char *built) {
    if (!built || !strncmp(built, LIST_HEADER, strlen(LIST_HEADER)) || !m->code_patches || m->code_modules || !listable(m->name)
        || m->name[0] == '#' || list_forged(built))
        return 0;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, m->patch_set ? "%s\\*" : "%s\\exefs\\*", m->path);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int all = 1, seen = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !is_patch_file(fd.cFileName)) continue;
        char path[MAX_PATH], want[MAX_PATH + 64];
        snprintf(path, sizeof path, m->patch_set ? "%s/%s" : "%s/exefs/%s", m->path, fd.cFileName);
        for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
        int ok;
        const uint32_t h = fnv32_file(path, &ok);
        snprintf(want, sizeof want, "%s\t%s\t%08x\t", m->name, fd.cFileName, h);
        const char *line = ok ? built_line(built, want) : NULL;
        const char *kind = line ? line + strlen(want) : "";
        seen++;
        if (!line || !old_kind(kind)) all = 0;
    } while (all && FindNextFileA(f, &fd));
    FindClose(f);
    return all && seen == m->code_patches;
}

/* Each mod's code against what the trust file says the player accepted (read_state, after the list's switches): a mod with
   code whose trust entry's "accepted" is not its hash is off and asks (the Mods tab's warning), whatever its switch says;
   the switch in the file is left as it is. The number of hashes taken once (built_before), kept in the trust file */
static int check_code(char (*ids)[MAX_PATH + 8]) {
    char *built = read_text(built_path);
    int taken = 0;
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        code_hash(m);
        if (!m->code[0]) continue;
        /* (a name mods.json cannot hold (not UTF-8: mod_id) or exefs_patches.txt cannot (listable): its acceptance could not be
           kept, nor its files' lines told from another mod's. Never accepted, as a code file that cannot be read) */
        if (!listable(m->name) || !ids || !ids[i][0]) snprintf(m->code, sizeof m->code, "unnamed");
        /* (the trust file's "accepted" alone: one in mods.json, which the confined game writes, counts for nothing) */
        const ModsListMod *entry = ids && ids[i][0] ? trusted(ids[i]) : NULL;
        char accepted[96] = "";
        const int has = entry ? mods_list_mod_string(entry, "accepted", accepted, sizeof accepted) : -1;
        const int hashed = code_hashed(m);   /* (else a code file could not be read, or a name not kept: never accepted) */
        if (hashed && has == 1 && !strcmp(accepted, m->code)) continue;
        if (hashed && has < 0 && !list_bad && !trust_bad && built_before(m, built)) {
            taken++;
            hos_log("mods: %s: its code is in the game already (the last build applied these patch files, before mods asked "
                    "first): taken as accepted, and kept in %s", m->name, trust_path);
            m->accepted_now = trust_keep(ids[i], "accepted", m->code);
            continue;
        }
        m->asks = 1, m->code_changed = has >= 0;
        hos_log("mods: %s: off: it changes the game's code (%s%d patch file%s, %d code module%s) and %s: the Mods tab asks first",
                m->name, m->native ? "its native code, native/; " : m->sites ? "its own hook sites, sites.toml; " : "", m->code_patches, m->code_patches == 1 ? "" : "s",
                m->code_modules, m->code_modules == 1 ? "" : "s",
                !strcmp(m->code, "unnamed") ? "its folder's name or a code file's name is not UTF-8 text or holds a tab or a line "
                                              "break, so it cannot be accepted"
                : !hashed ? "a code file cannot be read or is over 64 MB, so it cannot be accepted"
                : has >= 0 ? "its code has changed since it was accepted" : "it has not been accepted");
        m->enabled = 0;
    }
    free(built);
    return taken;
}

/* the list in the file's order (the named first, the rest by name, on), the switches as it says */
static void read_state(void) {
    qsort(mods, (size_t)nmods, sizeof *mods, mod_cmp);
    const int there = path_exists(state_path);
    size_t len = 0;
    const char *why = "";
    char *text = there ? read_bytes(state_path, MODS_LIST_MAX, &len, &why) : NULL;
    /* (a run with a settings file of its own, or a list the launcher names, leaves the game folder's old list alone) */
    const int own = (getenv("HOS_OPTIONS_FILE") && getenv("HOS_OPTIONS_FILE")[0]) || named_list();
    int old = 0;
    if (text) list_hash = bytes_hash(text, len), list_hash_set = 1;
    if (text && mods_list_parse(&list, text, len, &why)) {
        hos_log("mods: the list (the order and the switches) is %s", state_path);
    } else if (there) {
        /* (not a list: nothing of it is used, and it is not written over here. write_state keeps it aside first) */
        list_bad = 1;
        hos_log("mods: %s is not a list of mods (%s): every mod is on, in the order of the folders' names, until the Mods tab "
                "changes something, which keeps this file as mods.json.bad and writes a new one", state_path, why);
    } else if (!own && (text = read_text(old_state_path)) != NULL) {   /* (the list of a build before mods.json, once) */
        read_old_state(text);
        old = 1;
    } else {
        hos_log("mods: no list yet (%s): every mod is on, in the order of the folders' names", state_path);
    }
    free(text);
    char (*ids)[MAX_PATH + 8] = malloc(sizeof *ids * (size_t)(nmods + 1));
    for (int i = 0; ids && i < nmods; i++)
        if (!row_id(&mods[i], ids[i], sizeof ids[i]))
            hos_log("mods: %s: mods.json cannot name this folder (its name is not UTF-8 text), so the mod is on, after the named "
                    "ones, at every start", mods[i].name);
    int placed = 0;
    for (int e = 0; ids && e < list.nmods; e++)   /* (an id twice: its first entry counts, the mod is placed by then) */
        for (int i = placed; i < nmods; i++) {
            if (!ids[i][0] || strcmp(ids[i], list.mods[e].id)) continue;
            Mod m = mods[i];
            char id[MAX_PATH + 8];
            memcpy(id, ids[i], sizeof id);
            memmove(&mods[placed + 1], &mods[placed], sizeof *mods * (size_t)(i - placed));
            memmove(&ids[placed + 1], &ids[placed], sizeof *ids * (size_t)(i - placed));
            m.enabled = list.mods[e].enabled;
            memcpy(ids[placed], id, sizeof id);
            mods[placed++] = m;
            break;
        }
    read_trust();
    check_code(ids);   /* (before sync_tab: a mod that asks is off without that being this run's change) */
    free(ids);
    sync_tab();
    if (old && write_state()) {   /* (read once: the old file is put aside, so nothing brings its list back) */
        char aside[MAX_PATH + 16];
        snprintf(aside, sizeof aside, "%s.imported", old_state_path);
        const int moved = MoveFileExA(old_state_path, aside, MOVEFILE_REPLACE_EXISTING);
        hos_log("mods: the order and the switches of %s are in %s now, where they are kept from here on; the old file %s", old_state_path,
                state_path, moved ? "is kept as longshot_mods.txt.imported and never read again"
                                  : "could not be renamed, and is read again only if mods.json goes missing");
    }
}

/* One mod's entry as it is written: its entry in the file with what else that holds, or a new one; the switch the tab's
   when this run changed it (or the file does not name the mod), else the file's */
static ModsListMod written_entry(int i, int entry, const char *id) {
    ModsListMod m = entry >= 0 ? list.mods[entry] : (ModsListMod){_strdup(id), 1, NULL, 0};
    if (entry < 0 || tab_switched(&mods[i])) m.enabled = mods[i].enabled;
    return m;
}

/* mods.json written again: the file as it is now (the launcher may have written it since the start) with what the Mods tab
   changed in this run, and nothing else of the tab's: a switch the tab changed is the tab's, the others stay the file's; the
   order is the tab's when the tab moved a mod, else the file's (so a mod both changed takes the tab's, and a move in the tab
   takes the whole order). An entry of a mod that is not there stays in its place, with what else it holds; an entry of a mod
   that is there goes with its mod; a mod the file did not name gets an entry, after the others. A file that is not a list
   is kept aside as mods.json.bad first, never written over. 1 when the file is written; 0 with the change kept for the next
   write (unsaved) */
/* (longshot) the "granted" lists the player's answers and switches gave in this run (host/modapi/perms.c, through
   modrt_grants_hook): each written into its mod's entry at every write, over what the file has */
typedef struct { char *id, *json; } Granted;
static Granted *granted_now;
static int ngranted_now;

static void put_granted(ModsListMod *m) {
    for (int g = 0; g < ngranted_now; g++) {
        if (strcmp(granted_now[g].id, m->id)) continue;
        int x = 0;
        while (x < m->nextra && strcmp(m->extra[x].key, "granted")) x++;
        if (x == m->nextra) {
            ModsListExtra *grown = (ModsListExtra *)realloc(m->extra, sizeof *grown * (size_t)(m->nextra + 1));
            if (!grown) return;
            m->extra = grown;
            m->extra[x].key = _strdup("granted"), m->extra[x].value = NULL;
            if (!m->extra[x].key) return;
            m->nextra++;
        }
        char *v = _strdup(granted_now[g].json);
        if (!v) return;
        free(m->extra[x].value);
        m->extra[x].value = v;
    }
}

static int write_state(void) {
    if (!state_path[0] || list_read_only) return 0;
    const DWORD at = GetFileAttributesA(state_path);
    if (at != INVALID_FILE_ATTRIBUTES) {
        size_t len = 0;
        const char *why = "";
        char *text = read_bytes(state_path, MODS_LIST_MAX, &len, &why);
        ModsList now;
        if (text && mods_list_parse(&now, text, len, &why)) {
            mods_list_free(&list);
            list = now;
        } else if (!text && why == cannot_open && !(at & FILE_ATTRIBUTE_DIRECTORY)) {   /* (another program has it for itself, or
                                                                                       no memory: not a verdict on the file) */
            hos_log("mods: %s cannot be opened now: the change is kept and written at the next one", state_path);
            unsaved = 1;
            return 0;
        } else {
            char bad[MAX_PATH + 8];
            snprintf(bad, sizeof bad, "%s.bad", state_path);
            if (!MoveFileExA(state_path, bad, MOVEFILE_REPLACE_EXISTING)) {
                hos_log("mods: %s is not a list of mods (%s) and cannot be kept aside as %s: left as it is, the change is "
                        "not saved", state_path, why, bad);
                free(text);
                unsaved = 1;
                return 0;
            }
            hos_log("mods: %s was not a list of mods (%s): kept as %s, and a new list is written", state_path, why, bad);
        }
        free(text);
    }
    const int old = list.nmods, moved = tab_moved();
    char (*ids)[MAX_PATH + 8] = malloc(sizeof *ids * (size_t)(nmods + 1));
    int *entry = (int *)malloc(sizeof *entry * (size_t)(nmods + 1));   /* each mod's entry in the file, -1 none */
    int *owner = (int *)malloc(sizeof *owner * (size_t)(old + 1));     /* each entry's mod, -1 one that is not there */
    ModsListMod *out = (ModsListMod *)calloc((size_t)(old + nmods) + 1, sizeof *out);
    if (!ids || !entry || !owner || !out) {
        free(ids), free(entry), free(owner), free(out);
        hos_log("mods: cannot write %s (out of memory)", state_path);
        unsaved = 1;
        return 0;
    }
    for (int e = 0; e < old; e++) owner[e] = -1;
    for (int i = 0; i < nmods; i++) {
        entry[i] = -1;
        if (!row_id(&mods[i], ids[i], sizeof ids[i])) continue;
        for (int e = 0; e < old && entry[i] < 0; e++)
            if (owner[e] < 0 && !strcmp(list.mods[e].id, ids[i])) entry[i] = e, owner[e] = i;
        /* (longshot) a system mod gets an entry only once the player switched it: until then its manifest's default holds,
           and a later Longshot's default with it */
        if (mods[i].system && entry[i] < 0 && !tab_switched(&mods[i])) ids[i][0] = 0;
    }
    int n = 0, k = 0;
    for (int e = 0; e <= old; e++) {   /* (the entries' places, then what the file did not name) */
        if (e < old && owner[e] < 0) {
            out[n++] = list.mods[e];
        } else if (e < old && !moved) {   /* (the file's order stands) */
            out[n++] = written_entry(owner[e], e, ids[owner[e]]);
        } else {   /* (the tab's order: a mod's place is filled with the next mod of the tab's list; after the last place, the rest) */
            for (; k < nmods; k++) {
                if (!ids[k][0] || (!moved && entry[k] >= 0)) continue;   /* (a name the file cannot hold; a mod written in its place) */
                out[n++] = written_entry(k, entry[k], ids[k]);
                if (e < old) {
                    k++;
                    break;
                }
            }
        }
    }
    free(list.mods), free(ids), free(entry), free(owner);
    list.mods = out, list.nmods = n;
    for (int e = 0; e < n; e++) put_granted(&list.mods[e]);
    for (int i = 0; i < ncheat_switches; i++) mods_list_cheat_set(&list, cheat_switches[i].key, cheat_switches[i].on);
    size_t len = 0;
    char *text = mods_list_write(&list, &len);
    if (text && len >= MODS_LIST_MAX) {   /* (written a line a mod, a file near the limit grows past it: never a file nobody reads) */
        hos_log("mods: %s would be %zu bytes, too large to be read again: left as it is, the change is not saved", state_path, len);
        free(text);
        unsaved = 1;
        return 0;
    }
    const int ok = text && write_file(state_path, text, len);
    if (ok) list_hash = bytes_hash(text, len), list_hash_set = 1;
    free(text);
    if (ok) {
        /* (a list this write made, in the user folder: the build is told where it is now, not at the next start) */
        if (at == INVALID_FILE_ATTRIBUTES && note_game_dir[0]) note_state_file(note_game_dir);
        sync_tab();
        list_bad = unsaved = 0;
        note_state_file(state_game_dir);   /* (a list this write made first: the build is told now, not at the next start) */
        return 1;
    }
    hos_log("mods: cannot write %s: the change is kept and written at the next one", state_path);
    unsaved = 1;
    return 0;
}

/* the order and the switches as one number: what the menu compares with the start's. (longshot) A script mod whose switch
   takes effect at once (modrt_live) is not counted by its switch: a restart has nothing of it to apply */
static uint64_t state_key(void) {
    uint64_t h = MODS_KEY_NONE;
    for (int i = 0; i < nmods; i++) {
        for (const char *p = mods[i].name; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
        const int live = mods[i].id && modrt_live(mods[i].id);
        h = (h ^ (uint64_t)(live ? 0x102 : mods[i].enabled ? 0x101 : 0x100)) * 0x100000001b3ull;
    }
    return h;
}

/* ---- (longshot) the mods' patches the game switches at a start, without a build: the build translated the code they change
   both ways (nx2/exefs_switch.py), also for a mod that was off. Which file is of which switch is in the build's list, which
   every build writes again: a line's kind is "code+switch<n>" (or data), n the switch's number in the build's plan, and a mod
   that was off is listed when it is a switch. What the translated game made of each number is told by mod_switch.c before
   hos_mods_init: its byte of hos_patch_on[], or built in for good, or left out (where too many switches met in one
   function). A switch is on when a mod that is on has every file the list gives that switch under the mod's name, as built */
enum { SWITCH_MAX = 64, PLAN_BUILT_IN = 0xFE, PLAN_LEFT_OUT = 0xFD };
static const uint8_t *switch_plan;        /* by plan number: the switch's byte, PLAN_BUILT_IN or PLAN_LEFT_OUT */
static int switch_plans, switch_sets;
static uint8_t switch_on[SWITCH_MAX];
static char switch_mod[SWITCH_MAX][96];   /* the mod that has the switch (the log's name for it) */
static int switch_owner[SWITCH_MAX];      /* its index in mods[] (the list's order now), -1 none */
static uint32_t switch_writes;            /* the build's bytes (a64_switch.c): each place's writers in the build's list order */
static const uint32_t *switch_write_off;
static const uint8_t *switch_write_set;
void hos_mods_switches(int sets, int plans, const uint8_t *plan, uint32_t writes, const uint32_t *write_off,
                       const uint8_t *write_set) {
    switch_sets = sets < SWITCH_MAX ? sets : SWITCH_MAX, switch_plans = plans, switch_plan = plan;
    switch_writes = writes, switch_write_off = write_off, switch_write_set = write_set;
    for (int k = 0; k < SWITCH_MAX; k++) switch_owner[k] = -1;
}
int hos_mods_switch_on(int set) { return set >= 0 && set < switch_sets && switch_on[set]; }
const char *hos_mods_switch_mod(int set) { return set >= 0 && set < switch_sets ? switch_mod[set] : ""; }
/* the plan number in a list line's kind ("code+switch3\t<note>"), -1 none */
static int line_plan(const char *kind) {
    const char *end = kind + strcspn(kind, "\t\r\n"), *at = strstr(kind, "+switch");
    return at && at < end ? atoi(at + 7) : -1;
}
/* a list line's kind "unsupported+hooked": the build refused the whole mod, a patch of it writing where Longshot hooks */
static int kind_hooked(const char *kind) {
    const char *end = kind + strcspn(kind, "\t\r\n"), *at = strstr(kind, "+hooked");
    return at && at < end;
}
/* a built-in file's line: the switches it meets, "+over<n>" or "+under<n>" in its kind, onto m->meets (switch_order) */
static void line_meets(const char *kind, Mod *m) {
    const char *end = kind + strcspn(kind, "\t\r\n");
    for (const char *at = kind; (at = strchr(at, '+')) != NULL && at < end; at++) {
        const int over = !strncmp(at, "+over", 5), under = !strncmp(at, "+under", 6);
        if (!over && !under) continue;
        const int plan = atoi(at + (over ? 5 : 6));
        int known = 0;
        for (int k = 0; k < m->nmeets; k++) known |= m->meets[k].plan == plan && m->meets[k].over == over;
        if (!known && m->nmeets < (int)(sizeof m->meets / sizeof m->meets[0]))
            m->meets[m->nmeets].plan = plan, m->meets[m->nmeets].over = over, m->nmeets++;
    }
}
/* what the game made of a plan number: its switch's byte (0 on), -1 no switch (none, or built in for good), -2 left out */
static int plan_switch(int plan) {
    if (plan < 0 || plan >= switch_plans) return -1;
    const int s = switch_plan[plan];
    return s < switch_sets ? s : s == PLAN_LEFT_OUT ? -2 : -1;
}
/* the kind of a list line (after its third tab), NULL when the line has none */
static const char *line_kind(const char *line) {
    const char *end = line + strcspn(line, "\n"), *kind = line;
    for (int t = 0; t < 3; t++) {
        kind = memchr(kind, '\t', (size_t)(end - kind));
        if (!kind) return NULL;
        kind++;
    }
    return kind;
}
/* how many files the list gives this plan number under this mod's name */
static int plan_files(const char *built, const char *mod, size_t modlen, int plan) {
    int n = 0;
    for (const char *line = built; line && *line;) {
        const char *end = strchr(line, '\n');
        if (line[0] != '#' && !strncmp(line, mod, modlen) && line[modlen] == '\t') {
            const char *kind = line_kind(line);
            n += kind && line_plan(kind) == plan;
        }
        line = end ? end + 1 : NULL;
    }
    return n;
}

/* ---- ExeFS patches: what the build applied (exefs_patches.txt, nx2/exefs_patches.py) against the files there now */
static uint32_t fnv32_file(const char *path, int *ok) {
    FILE *f = fopen(path, "rb");
    uint32_t h = 0x811C9DC5u;
    *ok = f != NULL;
    if (!f) return h;
    int c;
    while ((c = getc(f)) != EOF) h = (h ^ (uint8_t)c) * 0x01000193u;
    fclose(f);
    return h;
}
/* the note after a list line's kind ("<kind>\t<note>\n", or "\r\n") into out, if out is empty */
static void kind_note(const char *kind, char *out, size_t size) {
    const char *tab = strchr(kind, '\t'), *end = tab ? strchr(tab + 1, '\n') : NULL;
    if (!tab || out[0]) return;
    long n = end ? (long)(end - tab - 1) : (long)strlen(tab + 1);
    if (n > 0 && tab[n] == '\r') n--;
    snprintf(out, size, "%.*s", (int)n, tab + 1);
}
static int ends_ci(const char *s, const char *tail) {
    const size_t n = strlen(s), t = strlen(tail);
    return n >= t && !_stricmp(s + n - t, tail);
}

/* a code module's file name in an ExeFS folder, as the console's loader takes them, any case and no extension (main.npdm, the
   program's description, is not code): 1 for subsdk0 to subsdk9, a mod's own (nx2/exefs_modules.py NAMES: the build takes
   such a module or says why not), 2 for rtld, main or sdk, the game's own replaced whole (REPLACED: never loaded); 0 none */
static int exefs_module(const char *name) {
    if (!_stricmp(name, "rtld") || !_stricmp(name, "main") || !_stricmp(name, "sdk")) return 2;
    return strlen(name) == 7 && !_strnicmp(name, "subsdk", 6) && name[6] >= '0' && name[6] <= '9';
}
/* name onto a ", "-separated list as long as it fits; *listed counts those in it (the tab says "and N more" for the rest) */
static void add_name(char *list, size_t size, int *listed, const char *name) {
    const size_t k = strlen(list);
    if (k + strlen(name) + 3 > size) return;
    snprintf(list + k, size - k, "%s%s", k ? ", " : "", name);
    (*listed)++;
}

/* the list's line that begins with want ("<mod>\t<file>\t<hash>\t"), NULL none */
static const char *list_line(const char *built, const char *want) {
    const char *line = built ? strstr(built, want) : NULL;
    while (line && line != built && line[-1] != '\n') line = strstr(line + 1, want);
    return line;
}

/* A line of the list for this mod's file whatever its hash, of a kind the game has built in for good: a patch file applied
   with no switch (or one the lift built in for good), or a code module. NULL none, else its kind: the file was edited since the
   build, which put the version it read into the game, where it stays until the game is built again */
static const char *old_line(const char *built, const char *mod, const char *file, int module) {
    char want[MAX_PATH + 64];
    snprintf(want, sizeof want, "%s\t%s\t", mod, file);
    const size_t n = strlen(want);
    for (const char *at = built ? strstr(built, want) : NULL; at; at = strstr(at + 1, want)) {
        if (at != built && at[-1] != '\n') continue;
        const char *h = at + n;
        int k = 0;
        while (k < 8 && isxdigit((unsigned char)h[k])) k++;
        if (k != 8 || h[8] != '\t') continue;
        const char *kind = h + 9;
        if (module ? !strncmp(kind, "module", 6)
                   : (!strncmp(kind, "code", 4) || !strncmp(kind, "data", 4)) && plan_switch(line_plan(kind)) == -1)
            return kind;
    }
    return NULL;
}

static int mod_named(const char *name, size_t len) {
    for (int i = 0; i < nmods; i++)
        if (strlen(mods[i].name) == len && !strncmp(mods[i].name, name, len)) return 1;
    return 0;
}

/* (longshot) a switched file's line under the name of a mod that is no longer there: its folder was renamed since the build,
   and the file's name and bytes are the ones the code was made from. NULL none; *kind the line's kind, *modlen its name's length */
static const char *renamed_line(const char *built, const char *file, uint32_t hash, const char **kind, size_t *modlen) {
    char want[MAX_PATH + 32];
    snprintf(want, sizeof want, "\t%s\t%08x\t", file, hash);
    for (const char *at = strstr(built, want); at; at = strstr(at + 1, want)) {
        const char *start = at;
        while (start > built && start[-1] != '\n') start--;
        if (*start == '#' || memchr(start, '\t', (size_t)(at - start))) continue;
        if (plan_switch(line_plan(at + strlen(want))) < 0 || mod_named(start, (size_t)(at - start))) continue;
        *kind = at + strlen(want), *modlen = (size_t)(at - start);
        return start;
    }
    return NULL;
}

/* each ExeFS patch file and code module of each mod against the build's list: applied or built in (code, data, module), another
   game version's, unusable or left out, or waiting for the next build; the game's own modules replaced, by name; and the files
   the build applied or built in that are no longer there as they were */
static void exefs_status(const char *game_dir) {
    char list_path[MAX_PATH];
    snprintf(list_path, sizeof list_path, "%sexefs_patches.txt", game_dir);
    char *built = read_text(list_path);
    int stale = 0;
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->exefs) continue;
        char pat[MAX_PATH];
        snprintf(pat, sizeof pat, m->patch_set ? "%s\\*" : "%s\\exefs\\*", m->path);   /* (a patch set: its files in it) */
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(pat, &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        int plan = -1, have = 0;   /* (its switch in the build's plan, and its files of that switch that are as built) */
        const char *owner = m->name;   /* (the name the list has it under) */
        size_t owner_len = strlen(m->name);
        do {
            /* (a patch set's folder is no exefs folder: a subsdk, main, rtld or sdk file there is no module, as its code is its
               patch files alone: code_hash, nx2/exefs_modules.py module_files) */
            const int module = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || m->patch_set ? 0 : exefs_module(fd.cFileName);
            if (module == 2) {   /* (the game's own module replaced: never loaded, by its name alone) */
                m->game_modules++;
                add_name(m->game_names, sizeof m->game_names, &m->game_listed, fd.cFileName);
                hos_log("mods: %s: ExeFS %s: replaces the game's own module: it cannot be loaded (Longshot compiles the game's code "
                        "ahead of time)", m->name, fd.cFileName);
                continue;
            }
            if (module == 1) {   /* (a mod's code module: by the build's line, as a patch file) */
                char path[MAX_PATH], want[MAX_PATH + 64];
                snprintf(path, sizeof path, "%s/exefs/%s", m->path, fd.cFileName);
                for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
                m->module_files++;
                add_name(m->module_names, sizeof m->module_names, &m->module_listed, fd.cFileName);
                int ok = 0;
                /* (a code file that could not be hashed, or is too large, is not read again: the mod asks, and the build left it out;
                   nor one of a mod whose names the list cannot hold: no line of the list is its) */
                const uint32_t h = code_hashed(m) ? fnv32_file(path, &ok) : 0;
                snprintf(want, sizeof want, "%s\t%s\t%08x\t", m->name, fd.cFileName, h);
                const char *line = ok ? built_line(built, want) : NULL;
                const char *kind = line ? line + strlen(want) : "";
                const char *said;
                if (line && !strncmp(kind, "module", 6)) {
                    m->module_built++;
                    if (!m->enabled) stale++;
                    said = m->enabled ? "built into the game" : "built into the game: it stays there while its mod is off, until the "
                                                                "game is built again";
                } else if (line && !strncmp(kind, "unsupported", 11)) {
                    m->module_left++;
                    kind_note(kind, m->module_note, sizeof m->module_note);
                    if (kind_hooked(kind)) m->hooked = 1, kind_note(kind, m->hooked_note, sizeof m->hooked_note);
                    said = "left out by the build: it cannot be built in";
                } else if (built && code_hashed(m) && old_line(built, m->name, fd.cFileName, 1)) {   /* (edited since the build) */
                    m->module_old++;
                    if (m->enabled && !m->asks) m->module_waiting++;
                    else stale++;
                    said = "edited since the build: the version built in before stays in the game until it is built again";
                } else if (m->asks) {
                    said = "not built in: its mod's warning is not accepted";
                } else if (!m->enabled) {
                    m->module_off++;
                    said = "not built in: its mod is off";
                } else {   /* (no line, or "unaccepted" when the build ran: accepted since) */
                    m->module_waiting++;
                    said = "not in the game yet: it is built in when the game is built again";
                }
                char why[160] = "";
                if (line) kind_note(kind, why, sizeof why);
                hos_log("mods: %s: ExeFS %s: a code module: %s%s%s", m->name, fd.cFileName, said, why[0] ? ": " : "", why);
                continue;
            }
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !(ends_ci(fd.cFileName, ".ips") || ends_ci(fd.cFileName, ".pchtxt")))
                continue;
            char path[MAX_PATH], want[MAX_PATH + 64];
            snprintf(path, sizeof path, m->patch_set ? "%s/%s" : "%s/exefs/%s", m->path, fd.cFileName);
            for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
            if (!code_hashed(m)) {   /* (its names the list cannot hold: no line of it is this mod's, none is looked for; or a code
                                        file of it cannot be read or is over 64 MB: none is read again, the build left them out) */
                m->exefs_files++, m->exefs_waiting++;
                hos_log("mods: %s: ExeFS %s: not applied, and not read: %s", m->name, fd.cFileName, !strcmp(m->code, "unnamed")
                        ? "its mod's name or a code file's name is not UTF-8 text or holds a tab or a line break"
                        : "a code file of its mod cannot be read or is over 64 MB");
                continue;
            }
            int ok;
            const uint32_t h = fnv32_file(path, &ok);
            if (!ok) continue;
            m->exefs_files++;
            snprintf(want, sizeof want, "%s\t%s\t%08x\t", m->name, fd.cFileName, h);
            const char *line = list_line(built, want);
            const char *kind = line ? line + strlen(want) : "";
            if (!line && built) {
                size_t n;
                const char *k, *other = renamed_line(built, fd.cFileName, h, &k, &n);
                if (other) line = other, kind = k, owner = other, owner_len = n;
            }
            const int p = line ? line_plan(kind) : -1, sw = plan_switch(p);
            if (sw != -1 && (plan < 0 || plan == p)) plan = p, have++;
            const int old = !line && built && old_line(built, m->name, fd.cFileName, 0) != NULL;
            if (old) {   /* (edited since the build that applied it for good: that version runs until the game is built again) */
                m->exefs_waiting++, m->exefs_old++;
                if (!m->enabled) stale++;
                hos_log("mods: %s: ExeFS %s: edited since the build: the version built in before stays in the game until it is built "
                        "again", m->name, fd.cFileName);
                continue;
            }
            if (!line) {
                m->exefs_waiting++;
            } else if (!strncmp(kind, "code", 4) || !strncmp(kind, "data", 4)) {
                m->exefs_built++;
                if (!m->enabled && sw == -1) stale++;
                if (sw == -1) line_meets(kind, m);
                kind_note(kind, m->exefs_said, sizeof m->exefs_said);
            } else if (!strncmp(kind, "unaccepted", 10)) {   /* (the build left it out: its code was not accepted then) */
                m->exefs_waiting++;
            } else if (!strncmp(kind, "other", 5)) {
                m->exefs_other++;
            } else if (!strncmp(kind, "empty", 5)) {
                m->exefs_built++;
            } else {
                m->exefs_bad++;
                kind_note(kind, m->exefs_note, sizeof m->exefs_note);
                if (kind_hooked(kind)) m->hooked = 1, kind_note(kind, m->hooked_note, sizeof m->hooked_note);
            }
            hos_log("mods: %s: ExeFS %s: %s", m->name, fd.cFileName, sw >= 0 ? "built into the game, switched with its mod"
                    : sw == -2 ? "left out of the game: its mod was off when the game was built"
                    : !line ? m->enabled ? "not in the game yet: it is applied when the game is built again" : "not applied: its mod is off"
                    : !strncmp(kind, "code", 4) || !strncmp(kind, "data", 4) ? "built into the game"
                    : !strncmp(kind, "unaccepted", 10) ? "left out by the build: it was not accepted then"
                    : !strncmp(kind, "other", 5) ? "for another game version: not used"
                    : !strncmp(kind, "empty", 5) ? "changes nothing in this version" : "cannot be applied");
        } while (FindNextFileA(f, &fd));
        FindClose(f);
        if (plan >= 0) {   /* (its switch: on with it when it has every file of the switch as built) */
            const int sw = plan_switch(plan), need = plan_files(built, owner, owner_len, plan);
            if (sw >= 0 && have == need) {
                m->exefs_switched += have;
                if (m->enabled || !switch_mod[sw][0]) {
                    snprintf(switch_mod[sw], sizeof switch_mod[sw], "%s", m->name);
                    switch_owner[sw] = i;
                }
                if (m->enabled) switch_on[sw] = 1, m->switch_set = sw + 1;
            } else {   /* (a file of it edited or gone since the build, or the mod left out: its code is not in the game as it is now) */
                m->exefs_built -= have, m->exefs_waiting += have;
                if (sw >= 0)
                    hos_log("mods: %s: %d of its %d ExeFS patch files are as built: its patches are off until the game is built again",
                            m->name, have, need);
            }
        }
    }
    if (built) {   /* (applied files whose mod is gone or off: their code stays in the game until it is built again. Not a
                      switched file's: its mod gone, its switch is off and its bytes are the game's again) */
        for (const char *line = built; *line;) {
            const char *end = strchr(line, '\n');
            const size_t len = end ? (size_t)(end - line) : strlen(line);
            const char *tab = memchr(line, '\t', len);
            if (tab && line[0] != '#') {
                const char *kind = line_kind(line);
                if (kind && (!strncmp(kind, "code", 4) || !strncmp(kind, "data", 4) || !strncmp(kind, "module", 6)) &&
                    plan_switch(line_plan(kind)) == -1 && !mod_named(line, (size_t)(tab - line)))
                    stale++;
            }
            line = end ? end + 1 : line + len;
        }
        if (stale)
            hos_log("mods: %d ExeFS files (patch files and code modules) built into the game belong to mods that are off or gone: "
                    "they stay in it until it is built again", stale);
    }
    free(built);
}

/* (longshot) Two switched mods that are on and write the same bytes: the build put their bytes there in its list's order, the
   later one's winning, in the memory hos_patch_switch_apply writes and in the versions of the code it translated. When the list
   has them the other way round now, the game cannot follow it without a build (the versions for that order were never made):
   it keeps the build's order, and the Mods tab and the log say so for both, "waits for a build" (Modding API spec 5.4), never a
   silent mismatch. The table has each place's writers together, in the build's order, after every place's game byte */
static int order_met(const Mod *m, const Mod *other) {
    for (int k = 0; k < m->order_waits && k < ORDER_PAIRS; k++)
        if (!strcmp(m->order_with[k], other->name)) return 1;
    return 0;
}

/* (both ways: each says the other, and whose bytes the game keeps; a mod can meet several, each said once) */
static void order_pair(Mod *a, Mod *b, const Mod *winner) {
    Mod *pair[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        Mod *m = pair[i], *other = pair[1 - i];
        if (order_met(m, other)) continue;
        if (m->order_waits < ORDER_PAIRS) {
            snprintf(m->order_with[m->order_waits], sizeof m->order_with[0], "%s", other->name);
            snprintf(m->order_winner[m->order_waits], sizeof m->order_winner[0], "%s", winner->name);
        }
        m->order_waits++;
    }
}

static void switch_order(void) {
    for (uint32_t i = 0; i < switch_writes;) {
        uint32_t j = i + 1;
        while (j < switch_writes && switch_write_off[j] == switch_write_off[i]) j++;
        for (uint32_t a = i; a < j; a++)
            for (uint32_t b = a + 1; b < j; b++) {
                const int sa = switch_write_set[a], sb = switch_write_set[b];   /* (sa before sb in the build's list) */
                if (sa >= switch_sets || sb >= switch_sets || sa == sb || !switch_on[sa] || !switch_on[sb]) continue;
                const int ma = switch_owner[sa], mb = switch_owner[sb];
                if (ma < 0 || mb < 0 || ma < mb) continue;
                Mod *first = &mods[ma], *later = &mods[mb];   /* (later in the build's list: its bytes are the ones there) */
                if (order_met(first, later)) continue;   /* (said for this pair already) */
                order_pair(first, later, later);
                hos_log("mods: %s and %s write the same bytes of the game's code or data (main+%X), and the list has them in "
                        "another order than when the game was built: the game keeps the build's order (%s's bytes) until it is "
                        "built again", later->name, first->name, (unsigned)switch_write_off[a], later->name);
            }
        i = j;
    }
    /* (a switched mod that is on and a mod built in for good that write the same bytes differently: the game writes them in the
       build's order too, the built-in one's where it was lower in the build's list, the switch's where it was higher. Both on
       and the other way round in the list now: the same "waits for a build". The built-in mod's code is in the game also when
       it is off; then the restart texts say it needs a build already) */
    for (int i = 0; i < nmods; i++) {
        Mod *b = &mods[i];
        for (int k = 0; k < b->nmeets && b->enabled; k++) {
            const int sw = plan_switch(b->meets[k].plan);
            if (sw < 0 || sw >= switch_sets || !switch_on[sw] || switch_owner[sw] < 0 || switch_owner[sw] == i) continue;
            const int s = switch_owner[sw];
            if (b->meets[k].over ? i > s : i < s) continue;   /* (in the build's order still) */
            Mod *other = &mods[s], *winner = b->meets[k].over ? b : other;
            if (order_met(b, other)) continue;   /* (said for this pair already) */
            order_pair(b, other, winner);
            hos_log("mods: %s (built into the game) and %s (switched) write the same bytes of the game's code or data, and the list "
                    "has them in another order than when the game was built: the game keeps the build's order (%s's bytes) until "
                    "it is built again", b->name, other->name, winner->name);
        }
    }
}

/* (Modding API spec 8.4) A mod that is on and whose code the build did not take (a patch file or a code module not in the
   game as it is now: new, edited since the build, or accepted since) is held back whole until the game is built again: its
   RomFS files, its size table and its cheats are not loaded, and its switched patches stay off, for a mod with its files and
   without its code, or the reverse, is a broken mod. The Mods tab says it waits for a build (mod_text), and the restart texts
   count it as needing one (hos_mod_build). A mod that is off is not loaded anyway; one whose code is in the game, switched
   or built in for good, loads as it is (two switched mods in another order than at the build: switch_order) */
static void hold_back(void) {
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->enabled || !(m->exefs_waiting || m->module_waiting || m->hooked)) continue;
        m->held = 1;
        if (m->switch_set) switch_on[m->switch_set - 1] = 0;
        if (m->hooked && !(m->exefs_waiting || m->module_waiting))
            hos_log("mods: %s: left out whole: %s (its RomFS files and cheats are not loaded either)", m->name, m->hooked_note);
        else hos_log("mods: %s: waits for a build: %d of its ExeFS files are not in the game as they are now, so none of it is loaded "
                "(its RomFS files and cheats neither) until the game is built again", m->name, m->exefs_waiting + m->module_waiting);
    }
}

/* ---- (longshot) an archive several mods have: one archive made of their copies (restbl.h restbl_sarc_merge) */
#define ARCHIVE_MAX (256u << 20)   /* (the largest archive read, and made, decompressed: the game's largest is 24 MiB) */
#define MERGE_RECORD "longshot archive merge 3"   /* (a record's first line: another number when what is made changes) */
#define MERGE_LINES 16   /* (the files several mods changed that the log names, an archive) */

static uint8_t *file_bytes(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size >= 0 && size < (1ll << 30) ? (uint8_t *)malloc((size_t)size + 1) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    if (b) *n = (size_t)size;
    return b;
}
static long long file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    fclose(f);
    return size;
}
/* the files inside an archive that a copy changed and another copy's change took the place of: for the log and the record.
   A name is any bytes up to a NUL, so it is kept without control characters (a line break in a name must not make a line of
   its own in the record or the log) and cut at MERGE_NAME bytes; the copies' numbers are kept as numbers, never read back out
   of text the names are in */
#define MERGE_NAME 160
typedef struct { int loser, winner; char name[MERGE_NAME]; } Clash;
typedef struct { Clash v[MERGE_LINES]; int n, count; } Clashes;
static void clash_add(const char *member, int loser, int winner, void *ctx) {
    Clashes *c = (Clashes *)ctx;
    if (c->count++ >= MERGE_LINES) return;
    Clash *k = &c->v[c->n++];
    k->loser = loser, k->winner = winner;
    snprintf(k->name, sizeof k->name, "%s", member);
    for (char *p = k->name; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f) *p = '?';
}

/* the record of a merge (<archive>.txt beside it): the key of what it was made of, the archive file's size and hash (size 0:
   none was made, the lowest mod's own file holds everything), its files, each copy's counts, the clashes. Written whole or not
   at all (through <record>.new): 1 when it is there */
static int record_write(const char *path, uint64_t key, long long bytes, uint64_t hash, int members, const RestblCopy *c, int nc,
                        const Clashes *cl) {
    char tmp[MAX_PATH + 16];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    fprintf(f, MERGE_RECORD "\nkey %016llx\nbytes %lld\nhash %016llx\nmembers %d\n", (unsigned long long)key, bytes,
            (unsigned long long)hash, members);
    for (int i = 0; i < nc; i++) fprintf(f, "copy %d %d %d\n", c[i].used, c[i].lost, c[i].dropped);
    fprintf(f, "clashes %d\n", cl->count);
    for (int i = 0; i < cl->n; i++) fprintf(f, "clash %d %d %s\n", cl->v[i].loser, cl->v[i].winner, cl->v[i].name);
    const int failed = ferror(f);
    if (fclose(f) || failed) return 0;
    return MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
}
/* 1 when the record at path is of this key and these nc copies: the archive's size and hash, its files, the counts, the
   clashes (those that name a copy there is: the record is a file anybody can have changed) */
static int record_read(const char *path, uint64_t key, long long *bytes, uint64_t *hash, int *members, RestblCopy *c, int nc,
                       Clashes *cl) {
    char *text = read_text(path);
    if (!text) return 0;
    unsigned long long k = 0, h = 0;
    int ok = 0, at = 0, copies = 0, total = 0;
    if (!strncmp(text, MERGE_RECORD "\n", sizeof MERGE_RECORD) &&
        sscanf(text + sizeof MERGE_RECORD, "key %llx\nbytes %lld\nhash %llx\nmembers %d\n%n", &k, bytes, &h, members, &at) == 4 && at &&
        k == key && *bytes >= 0) {
        ok = 1, *hash = h;
        for (const char *line = text + sizeof MERGE_RECORD + at; *line;) {
            const char *end = strchr(line, '\n');
            if (!end) break;
            if (!strncmp(line, "copy ", 5)) {
                if (copies == nc || sscanf(line, "copy %d %d %d", &c[copies].used, &c[copies].lost, &c[copies].dropped) != 3) ok = 0;
                else copies++;
            } else if (!strncmp(line, "clashes ", 8)) {
                total = atoi(line + 8);
            } else if (!strncmp(line, "clash ", 6)) {
                int loser = -1, winner = -1, name = 0;
                if (sscanf(line, "clash %d %d %n", &loser, &winner, &name) == 2 && name && name <= end - line && loser >= 0 &&
                    loser < nc && winner >= 0 && winner < nc) {
                    char member[MERGE_NAME];
                    snprintf(member, sizeof member, "%.*s", (int)(end - line - name), line + name);
                    clash_add(member, loser, winner, cl);
                }
            }
            line = end + 1;
        }
        ok = ok && copies == nc;
        if (total > cl->count) cl->count = total;
    }
    free(text);
    return ok;
}

/* 1 with the content hash of the file at path (modcache.h: read only when its size or last write changed); with
   want_bytes >= 0 only when it is that size */
static int file_hash(const char *path, long long want_bytes, long long *bytes, uint64_t *hash) {
    uint64_t n = 0;
    if (!modcache_hash_path(path, hash, &n) || (want_bytes >= 0 && (long long)n != want_bytes)) return 0;
    *bytes = (long long)n;
    return 1;
}

typedef struct { int merged, cached, kept, unreadable; } MergeCount;
static int hot_rebuild;   /* (longshot) hot reload's rebuild runs (hos_mods_hot): merge_one names what it makes anew by content */

/* the archive at e, which several mods have (its layers' copies, romfs_layers.h: those above the one served, in the list's
   order, then the served one): one archive of all the copies in modcache/archives, served for it (romfs_made). Left as it is (e's mod's whole file) when the game has no such
   archive, a copy cannot be read, nothing of the mods above would be in it, the archive would be over ARCHIVE_MAX or larger
   than the copies it is made of together, or it cannot be written.
   An archive made before is served again only when its record is of the same copies AND the file has the size and the hash
   the record gives: what is served is always an archive this code wrote whole, of ARCHIVE_MAX at most, so the size table's
   step can read it back (pack_members) */
static void merge_one(RomfsPath *e, MergeCount *count) {
    const RomfsCopy *u = e->copies;   /* (the copies of the mods above the one served) */
    const int nu = e->ncopies - 1, top = u[nu].layer;
    char game[MAX_PATH], path[MAX_PATH], record[MAX_PATH + 8];
    uint8_t magic[4];
    if (!ends_ci(e->rel, ".zs") || !game_file_cased(e->rel, game, sizeof game) || hos_zs_head(game, magic, 4) != 4 ||
        memcmp(magic, "SARC", 4))
        return;   /* (not an archive of the game's: a file two mods have, as before) */
    const int nc = nu + 1;   /* (the copies: u's, then e's own; the game's is number nc) */
    const char *name = strrchr(e->rel, '/') ? strrchr(e->rel, '/') + 1 : e->rel;
    /* (with room for ".txt.new": hos_zs_write writes through <path>.new in MAX_PATH, and a cut name would be path itself) */
    if (snprintf(path, sizeof path, "%sarchives/%016llx-%s", cache_dir, (unsigned long long)hash_str(e->key), name) >=
        (int)sizeof path - 8)
        return;
    snprintf(record, sizeof record, "%s.txt", path);
    uint8_t **z = (uint8_t **)calloc((size_t)nc + 1, sizeof *z);   /* (the copies as they are on disk) */
    uint8_t **plain = (uint8_t **)calloc((size_t)nc + 1, sizeof *plain);
    size_t *zn = (size_t *)calloc((size_t)nc + 1, sizeof *zn);
    int *who = (int *)calloc((size_t)nc, sizeof *who);
    RestblCopy *copies = (RestblCopy *)calloc((size_t)nc, sizeof *copies);
    Clashes *clashes = (Clashes *)calloc(1, sizeof *clashes);
    uint8_t *out = NULL;
    size_t out_n = 0, game_n = 0;
    int bad = -2, undecoded = 0, members = 0, made = 0, cached = 0;   /* (bad: the copy that cannot be read, nc the game's, -2 none) */
    long long bytes = 0, has_bytes = 0;
    uint64_t hash = 0, has_hash = 0;
    if (!z || !plain || !zn || !who || !copies || !clashes) goto done;
    /* (what the archive is made of: each copy's bytes, in the list's order, then the game's, by their content hashes: a start
       with the same files reads none of them, modcache.h) */
    uint64_t key = modcache_mix(modcache_mix(MODCACHE_HASH0, MERGE_RECORD, sizeof MERGE_RECORD), e->key, strlen(e->key) + 1);
    for (int i = 0; i <= nc; i++) {
        uint64_t h = 0, size = 0;
        if (i < nc) who[i] = u[i].layer, size = u[i].size;
        if (i < nc ? !modcache_hash(u[i].host, u[i].size, u[i].mtime, &h) : !modcache_hash_path(game, &h, &size)) {
            bad = i;
            break;
        }
        key = modcache_mix64(modcache_mix64(key, size), h);
    }
    /* (dev mode's rebuild, hos_mods_hot: an archive made again goes beside the start's, named by what it is made of, so a
       file the game has open keeps its bytes and the next open gets the new one; the start's is the next start's again) */
    if (bad == -2 && hot_rebuild && !(record_read(record, key, &bytes, &hash, &members, copies, nc, clashes) &&
                                      (!bytes || (file_hash(path, bytes, &has_bytes, &has_hash) && has_hash == hash)))) {
        clashes->n = 0, clashes->count = 0;
        if (snprintf(path, sizeof path, "%sarchives/%016llx-%016llx-%s", cache_dir, (unsigned long long)hash_str(e->key),
                     (unsigned long long)key, name) >= (int)sizeof path - 8)
            goto done;
        snprintf(record, sizeof record, "%s.txt", path);
    }
    if (bad == -2 && record_read(record, key, &bytes, &hash, &members, copies, nc, clashes) &&
        (!bytes || (file_hash(path, bytes, &has_bytes, &has_hash) && has_hash == hash))) {
        cached = 1, made = bytes > 0;
    } else if (bad == -2) {
        clashes->n = 0, clashes->count = 0;
        for (int i = 0; i <= nc; i++) {   /* (the copies read only now: something of them changed) */
            char host[MAX_PATH];
            snprintf(host, sizeof host, "%s", i < nc ? u[i].host : game);
            for (char *p = host; *p; p++) if (*p == '\\') *p = '/';
            if (!(z[i] = file_bytes(host, &zn[i]))) {
                bad = i;
                break;
            }
        }
        for (int i = 0; bad == -2 && i <= nc; i++) {
            size_t n = 0;
            plain[i] = hos_zs_decode(z[i], zn[i], &n, ARCHIVE_MAX);
            free(z[i]), z[i] = NULL;
            if (!plain[i]) {
                bad = i, undecoded = 1;
                break;
            }
            if (i < nc) copies[i].p = plain[i], copies[i].n = n;
            else game_n = n;
        }
        int which = -1;
        const int r = bad == -2 ? restbl_sarc_merge(plain[nc], game_n, copies, nc, ARCHIVE_MAX, &out, &out_n, &members, &which,
                                                    clash_add, clashes)
                                : RESTBL_UNREADABLE;
        if (r == RESTBL_UNREADABLE && bad == -2) bad = which < 0 ? nc : which;
        if (r == RESTBL_TOO_LARGE)
            hos_log("mods: %s: one archive of the mods' copies would be too large (over %u MiB, or larger than the copies "
                    "together) or hold too many files: %s's whole file is served", e->rel, ARCHIVE_MAX >> 20, mods[top].name);
        if (r == RESTBL_MERGED || r == RESTBL_NOTHING) {
            char dir[MAX_PATH];
            CreateDirectoryA(cache_dir, NULL);
            snprintf(dir, sizeof dir, "%sarchives", cache_dir);
            CreateDirectoryA(dir, NULL);
            /* (the archive, then its record with the hash of the file as it is on disk: a record never stands for another
               archive than the one beside it) */
            made = r == RESTBL_MERGED && hos_zs_write(path, out, out_n) && file_hash(path, -1, &has_bytes, &has_hash);
            if (r == RESTBL_MERGED && !made) {
                hos_log("mods: cannot write %s: %s's whole file is served", path, mods[top].name);
            } else {
                if (!made) clashes->n = 0, clashes->count = 0, has_bytes = 0, has_hash = 0;
                record_write(record, key, has_bytes, has_hash, members, copies, nc, clashes);   /* (not written: made again next time) */
            }
        }
    }
    if (bad != -2) {
        count->unreadable++;
        hos_log("mods: %s: %s's copy %s: the copies are not made one, %s's whole file is served", e->rel,
                bad == nc ? "the game" : mods[who[bad]].name,
                undecoded ? "cannot be decompressed (its frame gives no size, names a dictionary the game does not have, or holds too much)"
                          : "cannot be read as an archive", mods[top].name);
    } else if (made) {
        char list[512];
        size_t k = 0;
        for (int i = 0; i < nc; i++) {
            Mod *m = &mods[who[i]];
            m->merged++, m->inner_lost += copies[i].lost;
            if (i < nu) m->overridden--;   /* (its copy is in the archive served: not taken whole) */
            k += (size_t)snprintf(list + k, sizeof list - k, "%s%d of %s", i ? ", " : "", copies[i].used, m->name);
            k = k < sizeof list ? k : sizeof list - 1;
        }
        romfs_made(e, path);
        count->merged++, count->cached += cached;
        hos_log("mods: %s: %d mods' copies served as one archive, each file inside it from the mod that changed it (%s); %d files "
                "in it%s, %s", e->rel, nc, list, members, copies[nu].dropped ? ", some of the game's left out as the lowest mod has it" : "",
                cached ? "as made before" : "made now");
        for (int i = 0; i < clashes->n; i++) {
            const Clash *c = &clashes->v[i];
            if (c->loser < 0 || c->loser >= nc || c->winner < 0 || c->winner >= nc) continue;
            hos_log("mods: %s: %s is changed by both %s and %s: %s's is used (lower in the list)", e->rel, c->name,
                    mods[who[c->loser]].name, mods[who[c->winner]].name, mods[who[c->winner]].name);
        }
        if (clashes->count > MERGE_LINES)
            hos_log("mods: %s: and %d more files changed by several mods", e->rel, clashes->count - MERGE_LINES);
    } else {
        count->kept++;   /* (nothing of the mods above would be in it, or it could not be made: the lowest mod's own file) */
    }
done:
    for (int i = 0; z && plain && i <= nc; i++) free(z[i]), free(plain[i]);
    free(z), free(plain), free(zn), free(who), free(copies), free(clashes), free(out);
}

static int path_cmp(const void *a, const void *b) {
    return strcmp((*(RomfsPath *const *)a)->key, (*(RomfsPath *const *)b)->key);
}

/* every file several mods have (its layers' copies), in the paths' order */
static void merge_archives(void) {
    RomfsPath **several = NULL;
    size_t n = 0, cap = 0;
    for (size_t i = 0; i < romfs_slots(); i++) {
        RomfsPath *p = romfs_slot(i);
        if (!p || p->is_dir || p->ncopies < 2) continue;
        if (n == cap) {
            RomfsPath **grown = (RomfsPath **)realloc(several, sizeof *grown * (cap = cap ? cap * 2 : 64));
            if (!grown) break;   /* (no memory for more: those left are served as the lowest mod's whole file, as before) */
            several = grown;
        }
        several[n++] = p;
    }
    if (!n) {
        free(several);
        return;
    }
    const int64_t t0 = hos_now_ns();
    MergeCount count = {0};
    qsort(several, n, sizeof *several, path_cmp);
    for (size_t i = 0; i < n; i++) merge_one(several[i], &count);
    free(several);
    if (count.merged || count.kept || count.unreadable)
        hos_log("mods: archives several mods have: %d served as one archive of the mods' copies (%d as made before), %d as the "
                "lowest mod's own file (%d of them: a copy cannot be read), %.0f ms", count.merged, count.cached,
                count.kept + count.unreadable, count.unreadable, (hos_now_ns() - t0) / 1e6);
}

/* ---- the size table */

/* (the members of the packs mods serve: restbl_pack_raise) */
#define PACK_MAX (256u << 20)   /* (the largest pack read, decompressed; TOTK's largest is 24 MiB) */
typedef char merged_archive_fits_pack_max[ARCHIVE_MAX <= PACK_MAX ? 1 : -1];   /* (a merged pack is read back here: pack_members) */
typedef struct { const char *pack, *mod; int *lines; } PackNote;
static void pack_note(const char *key, uint32_t was, uint32_t now, void *ctx) {
    PackNote *pn = (PackNote *)ctx;
    if ((*pn->lines)++ < 16) hos_log("mods: resource size table: %s in %s (%s): entry %u -> %u", key, pn->pack, pn->mod, was, now);
}
/* the members of the pack e serves, raised in out against the game's table base and the game's copy of the pack: the number
   raised, -1 when it cannot be read as a pack (a frame without the game's dictionary, not a SARC archive), with *why which
   copy failed. A game's copy that is there but cannot be read is a failure too, not a pack the game lacks: that would
   estimate every member */
static int pack_members(const RomfsPath *e, const char *host, const Restbl *base, Restbl *out, int *lines, const char **why) {
    size_t n = 0, orig_n = 0;
    uint8_t *mod = hos_zs_read(host, &n, PACK_MAX), *orig = NULL;
    char game[MAX_PATH];
    if (!mod) {
        *why = "the mod's copy cannot be decompressed";
        return -1;
    }
    if (game_file_cased(e->rel, game, sizeof game) && !(orig = hos_zs_read(game, &orig_n, PACK_MAX))) {
        free(mod);
        *why = "the game's copy cannot be decompressed";
        return -1;
    }
    PackNote pn = {e->rel, e->made ? "merged" : romfs_top(e) ? mods[romfs_top(e)->layer].name : "", lines};
    const int r = restbl_pack_raise(out, base, mod, n, orig, orig_n, pack_note, &pn);   /* (orig NULL: each an estimate) */
    if (r < 0) *why = orig ? "the mod's or the game's copy is not a SARC archive" : "the mod's copy is not a SARC archive";
    free(mod);
    free(orig);
    return r;
}

/* (longshot) The table is made from the final files and kept with a record of what it was made of (modcache/rsizetable.txt):
   this code's version, the game's table, the game's font and the prompts' (whose sizes give the font's entry), each mod's
   own table, and each file the layers serve (its path, the mod it is from and its bytes' hash: modcache.h). A start whose
   files are the same serves the table made before and reads
   nothing (the hashes are kept by the files' size and last write); one file changed, added, taken away, or another order
   that serves another copy, and it is made again. A mod's file is in the key by its path, size and last write (nothing of
   it is read for the key); the first start after new files reads each served file's header and each pack (seconds). The
   code's own rules are in the key too (restbl.h RESTBL_RULES). */
#define SIZES_RECORD "longshot size table 1"
typedef struct { int tables, merged, raised, estimated, members, packs; } SizesCount;

/* the key of what the table would be made of; 0 when a file of it cannot be read (it is made, and not kept) */
static int sizes_content(const char *game_table, const char *game_font, const char *prompts_font, uint64_t *key) {
    uint64_t k = modcache_mix(MODCACHE_HASH0, SIZES_RECORD, sizeof SIZES_RECORD), h = 0, n = 0, set = 0;
    k = modcache_mix64(k, RESTBL_RULES);   /* (the estimates' and growth's code: another version sizes the same files otherwise) */
    if (!modcache_hash_path(game_table, &h, &n)) return 0;
    k = modcache_mix64(k, h);
    /* (the font's entry is raised by the prompts' font's size over the game's: hos_prompts_font_entry) */
    k = modcache_mix64(k, GetFileAttributesA(game_font) != INVALID_FILE_ATTRIBUTES && modcache_hash_path(game_font, &h, &n) ? h : 0);
    k = modcache_mix64(k, GetFileAttributesA(prompts_font) != INVALID_FILE_ATTRIBUTES && modcache_hash_path(prompts_font, &h, &n) ? h : 0);
    for (int s = 0; s < nshipped; s++) {   /* (merged whatever their order: the larger entry wins) */
        uint64_t e = modcache_mix(MODCACHE_HASH0, shipped[s].key, strlen(shipped[s].key) + 1);
        e = modcache_mix(e, mods[shipped[s].mod].name, strlen(mods[shipped[s].mod].name) + 1);
        e = modcache_mix64(e, (uint64_t)shipped[s].other << 1 | (uint64_t)(mods[shipped[s].mod].enabled != 0));
        set += modcache_mix64(e, modcache_hash_path(shipped[s].host, &h, &n) ? h : 0);
    }
    for (size_t i = 0; i < romfs_slots(); i++) {   /* (each served file, whatever the table's order) */
        const RomfsPath *p = romfs_slot(i);
        const RomfsCopy *top = p ? romfs_top(p) : NULL;
        if (!p || p->is_dir || (!top && !p->made)) continue;
        /* (a mod's file by its path, size and last write, as the walk gave them: nothing is read for the key, the table's step
           reads only what it sizes; a made file by its content, which its writing hashed) */
        if (p->made ? !modcache_hash_path(p->made, &h, &n)
                    : top->mtime ? (h = modcache_mix64(modcache_mix(modcache_mix64(MODCACHE_HASH0, top->size), top->host, strlen(top->host)),
                                                       top->mtime), 0)
                                 : !modcache_hash(top->host, top->size, top->mtime, &h))
            return 0;
        const char *from = p->made ? "" : mods[top->layer].name;
        uint64_t e = modcache_mix(MODCACHE_HASH0, p->key, strlen(p->key) + 1);
        e = modcache_mix(e, p->rel, strlen(p->rel) + 1);
        e = modcache_mix(e, from, strlen(from) + 1);
        set += modcache_mix64(e, h);
    }
    *key = modcache_mix64(modcache_mix64(k, set), (uint64_t)nshipped);
    return 1;
}

/* the record at path: 1 when it is of key, with the table's size and hash (size 0: the game's own fits, none was made) */
static int sizes_record_read(const char *path, uint64_t key, uint64_t *bytes, uint64_t *hash, SizesCount *c) {
    char *text = read_text(path);
    if (!text) return 0;
    unsigned long long k = 0, b = 0, h = 0;
    const int ok = !strncmp(text, SIZES_RECORD "\n", sizeof SIZES_RECORD) &&
                   sscanf(text + sizeof SIZES_RECORD, "key %llx\nbytes %llu\nhash %llx\ncounts %d %d %d %d %d %d", &k, &b, &h,
                          &c->tables, &c->merged, &c->raised, &c->estimated, &c->members, &c->packs) == 9 && k == key;
    free(text);
    if (ok) *bytes = b, *hash = h;
    return ok;
}
static void sizes_record_write(const char *path, uint64_t key, uint64_t bytes, uint64_t hash, const SizesCount *c) {
    char text[512];
    const int n = snprintf(text, sizeof text, SIZES_RECORD "\nkey %016llx\nbytes %llu\nhash %016llx\ncounts %d %d %d %d %d %d\n",
                           (unsigned long long)key, (unsigned long long)bytes, (unsigned long long)hash, c->tables, c->merged,
                           c->raised, c->estimated, c->members, c->packs);
    CreateDirectoryA(cache_dir, NULL);
    if (n > 0 && (size_t)n < sizeof text && !write_file(path, text, (size_t)n)) remove(path);
}

/* (one file the layers serve, e: the entries it needs raised in out, against the game's table base. 1 when its own entry was
   raised; its members' (a pack's) are counted in the tally. fit_sizes, and hos_mods_hot's check of a changed file) */
typedef struct { int *lines, *estimated, *members, *packs, *bad_packs; int64_t *pack_ns; } SizeTally;
static int size_entry(const RomfsPath *e, const Restbl *base, Restbl *out, SizeTally *t) {
    char key[MAX_PATH], game[MAX_PATH], host[MAX_PATH];
    restbl_key(e->rel, key, sizeof key);
    snprintf(host, sizeof host, "%s", e->made ? e->made : romfs_top(e)->host);   /* (what is served: a file made of the copies) */
    for (char *p = host; *p; p++) if (*p == '\\') *p = '/';
    const int zs = ends_ci(e->rel, ".zs");
    if (ends_ci(e->rel, ".pack.zs")) {   /* (a pack: its members' entries, then its own below) */
        const int64_t p0 = hos_now_ns();
        const char *why = "";
        const int r = pack_members(e, host, base, out, t->lines, &why);
        *t->pack_ns += hos_now_ns() - p0;
        if (r < 0 && (*t->bad_packs)++ < 4)
            hos_log("mods: %s (%s) cannot be read as a pack (%s): its members keep the game's entries", e->rel,
                    e->made ? "merged" : mods[romfs_top(e)->layer].name, why);
        *t->members += r > 0 ? r : 0;
        *t->packs += r > 0;
    }
    const uint64_t now = zs ? hos_zs_content_size(host) : e->made ? (uint64_t)file_size(host) : romfs_top(e)->size;
    uint32_t entry, want;
    if (game_file(e->rel, game, sizeof game)) {
        if (!restbl_get(base, key, &entry)) {   /* (the mod's path in another case than the game's, or no entry at all) */
            char cased[MAX_PATH];
            game_case(e->rel, cased, sizeof cased);
            if (!strcmp(cased, e->rel) || !restbl_get(base, restbl_key(cased, key, sizeof key), &entry))
                return 0;   /* (the game sizes it without the table: streamed) */
        }
        uint64_t was = 0;
        if (zs) was = hos_zs_content_size(game);
        else {
            FILE *g = fopen(game, "rb");
            if (g) fseek(g, 0, SEEK_END), was = (uint64_t)_ftelli64(g), fclose(g);
        }
        want = restbl_grow(key, entry, was, now);
    } else {   /* (a file the game has not: an estimate, unless a mod's own table gives it) */
        uint32_t have;
        if (restbl_get(out, key, &have)) return 0;
        want = restbl_estimate(key, now);
        *t->estimated += want != 0;
    }
    return want && restbl_raise(out, key, want);
}

static int fit_sizes(const char *game_dir) {
    if (!sizes_rel[0]) return 0;
    int any = nshipped > 0;
    for (size_t i = 0; i < romfs_slots() && !any; i++) any = romfs_slot(i) && !romfs_slot(i)->is_dir;
    if (!any) return 0;
    const int64_t t0 = hos_now_ns();
    char path[MAX_PATH];
    size_t n = 0;
    snprintf(path, sizeof path, "%s/%s", hos_romfs_dir, sizes_rel);
    /* (the game's own table; the button prompts' font entry raised in it as prompts.c raises it in the table it serves without
       mods (hos_prompts_font_entry, asked here, not through hos_prompts_romfs, as its first call chooses the controller's face,
       which is not known yet). Never a table the build made: another dump or game version may have made it, #1109) */
    char game_font[MAX_PATH], prompts_font[MAX_PATH], record[MAX_PATH + 8];
    snprintf(game_font, sizeof game_font, "%s/Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs", hos_romfs_dir);
    snprintf(prompts_font, sizeof prompts_font, "%sprompts/External.bfotf", game_dir);
    snprintf(record, sizeof record, "%srsizetable.txt", cache_dir);
    uint64_t content = 0, was_bytes = 0, was_hash = 0, has_hash = 0, has_bytes = 0;
    SizesCount was = {0};
    const int keyed = sizes_content(path, game_font, prompts_font, &content);
    if (keyed && sizes_record_read(record, content, &was_bytes, &was_hash, &was)) {
        char made[MAX_PATH];
        snprintf(made, sizeof made, "%srsizetable.zs", cache_dir);
        if (!was_bytes || (modcache_hash_path(made, &has_hash, &has_bytes) && has_hash == was_hash && has_bytes == was_bytes)) {
            if (was_bytes) snprintf(sizes_served, sizeof sizes_served, "%s", made), sizes_merged = 1;
            hos_log("mods: resource size table: as made before from the same files (%d tables of mods merged, %d entries raised "
                    "for mod files, %d for the members of %d packs)%s, %.0f ms", was.tables, was.raised, was.members, was.packs,
                    was_bytes ? ", served from modcache" : ": the game's fits", (hos_now_ns() - t0) / 1e6);
            return was_bytes > 0;
        }
    }
    uint8_t *raw = hos_zs_read(path, &n, 64u << 20);
    Restbl *base = raw ? restbl_parse(raw, n) : NULL;
    free(raw);
    Restbl *out = NULL;
    if ((raw = hos_zs_read(path, &n, 64u << 20))) {
        out = restbl_parse(raw, n);
        free(raw);
    }
    uint32_t hos_prompts_font_entry(uint32_t entry);   /* prompts.c */
    uint32_t font_entry = 0, font_need = 0;
    char font_key[MAX_PATH];
    restbl_key("Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs", font_key, sizeof font_key);
    if (base && out && restbl_get(base, font_key, &font_entry) && (font_need = hos_prompts_font_entry(font_entry)) > font_entry)
        restbl_raise(out, font_key, font_need);
    if (!base || !out) {   /* (as without the merge: the last enabled mod's own table, sizes_fallback) */
        hos_log("mods: cannot read the resource size table %s: %s", sizes_rel,
                sizes_fallback[0] ? "the last mod's own table is served" : "mod files larger than the game's may not load");
        restbl_free(base);
        restbl_free(out);
        return 0;
    }
    int tables = 0, merged = 0, raised = 0, estimated = 0, members = 0, packs = 0, bad_packs = 0, lines = 0;
    int64_t pack_ns = 0;   /* (the packs' part of the time) */
    for (int s = 0; s < nshipped; s++) {
        raw = hos_zs_read(shipped[s].host, &n, 64u << 20);
        Restbl *t = raw ? restbl_parse(raw, n) : NULL;
        free(raw);
        if (!t) {
            hos_log("mods: %s is not a resource size table: left out", shipped[s].host);
            continue;
        }
        tables++;
        if (!shipped[s].other && mods[shipped[s].mod].enabled) {
            merged += restbl_merge(out, base, t);
        } else if (mods[shipped[s].mod].enabled) {   /* (another version's: the entries of its own mod's files) */
            for (size_t i = 0; i < romfs_slots(); i++) {
                const RomfsPath *p = romfs_slot(i);
                char key[MAX_PATH];
                uint32_t size;
                if (p && !p->is_dir && romfs_top(p) && romfs_top(p)->layer == shipped[s].mod &&
                    restbl_get(t, restbl_key(p->rel, key, sizeof key), &size))
                    merged += restbl_raise(out, key, size);
            }
        }
        restbl_free(t);
    }
    const int64_t t_tables = hos_now_ns();   /* (the parts of the time, for the log: the tables read and merged; the files; the packs) */
    for (size_t i = 0; i < romfs_slots(); i++) {   /* (each file a mod serves: the entry its size needs) */
        const RomfsPath *e = romfs_slot(i);
        if (!e || e->is_dir || (!romfs_top(e) && !e->made)) continue;
        SizeTally st = {&lines, &estimated, &members, &packs, &bad_packs, &pack_ns};
        raised += size_entry(e, base, out, &st);
    }
    restbl_free(base);
    const int64_t t_files = hos_now_ns();
    int served = 0;
    if (merged || raised || members) {
        size_t rn = 0;
        uint8_t *bytes = restbl_write(out, &rn);
        CreateDirectoryA(cache_dir, NULL);
        snprintf(sizes_served, sizeof sizes_served, "%srsizetable.zs", cache_dir);
        served = sizes_merged = bytes && hos_zs_write(sizes_served, bytes, rn);
        free(bytes);
        if (!served) {
            hos_log("mods: cannot write %s: the last mod's own table is served, if one has it", sizes_served);
            sizes_served[0] = 0;
        }
    }
    restbl_free(out);
    if (keyed && (served || !(merged || raised || members))) {   /* (kept: the next start with the same files serves it as it is) */
        const SizesCount c = {tables, merged, raised, estimated, members, packs};
        if (!served) sizes_record_write(record, content, 0, 0, &c);
        else if (modcache_hash_path(sizes_served, &has_hash, &has_bytes)) sizes_record_write(record, content, has_bytes, has_hash, &c);
    }
    hos_log("mods: resource size table: %d tables of mods merged (%d entries), %d entries raised for mod files (%d added files "
            "estimated), %d for the members of %d packs%s, %.0f ms (tables %.0f, files %.0f of which packs %.0f, writing %.0f)", tables,
            merged, raised, estimated, members, packs, served ? ", served from modcache" : ": the game's fits", (hos_now_ns() - t0) / 1e6,
            (t_tables - t0) / 1e6, (t_files - t_tables) / 1e6, pack_ns / 1e6, (hos_now_ns() - t_files) / 1e6);
    return served;
}

/* the game's table: the one System/Resource/ResourceSizeTable.*.rsizetable.zs of the RomFS */
static void find_sizes(void) {
    if (!hos_romfs_dir) return;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\System\\Resource\\ResourceSizeTable.*", hos_romfs_dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (ends_ci(fd.cFileName, ".rsizetable.zs")) {
            snprintf(sizes_rel, sizeof sizes_rel, "System/Resource/%s", fd.cFileName);
            snprintf(sizes_key, sizeof sizes_key, "%s", sizes_rel);
            lower_slash(sizes_key);
            break;
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

static void mod_text(Mod *m);

/* (longshot, the unsafe tier: nx2/mod_sites.py, host/modapi/hooks.c) the game folder's mod_sites.txt read when a manifest mod has
   a sites.toml (nothing read otherwise: parity gate 5), and each such mod that is on and accepted, whose sites the game was
   not built with as they are now, held back whole (modrt_hold): a mod with its script and without its hooks is a broken mod,
   as one with its files and without its ExeFS patches is (spec 8.4). The Mods tab says why, and that a build takes it */
static void sites_status(const char *game_dir) {
    int any = 0;
    for (int i = 0; i < nmods; i++) any |= mods[i].sites && mods[i].id;
    if (!any) return;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%smod_sites.txt", game_dir);
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
    modrt_sites_read(path);
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->sites || !m->id || m->asks || !m->enabled) continue;
        char why[320];
        if (modrt_sites_built(m->id, m->code, why, sizeof why)) continue;
        m->sites_waiting = !strncmp(why, "waits", 5);
        modrt_hold(m->id, why);
    }
}

/* (longshot, the unsafe tier: nx2/native_mods.py, host/modapi/native.c) the game folder's native_mods.txt read when a manifest
   mod has a native/ folder (nothing read otherwise: parity gate 5), and each such mod that is on and accepted whose library
   the build did not make from its code as it is now held back whole: a mod with its script and without its native code is a
   broken mod. The Mods tab says why: a build takes it, or the compiler's first error lines */
static void native_status(const char *game_dir) {
    int any = 0;
    for (int i = 0; i < nmods; i++) any |= mods[i].native && mods[i].id;
    if (!any) return;
    modrt_native_read(game_dir);
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->native || !m->id || m->asks || !m->enabled) continue;
        char why[1200];
        if (modrt_native_built(m->id, m->code, why, sizeof why)) continue;
        m->native_waiting = !strncmp(why, "waits", 5);
        modrt_hold(m->id, why);
    }
}

/* (longshot) each native mod the resolver loads, on and accepted, opened and its entry called, before any script starts. A
   package's folder (its mod_dir) is the loader's unpacked copy: one the loader cannot unpack, or whose script waits for its
   grants, does not start its native code either */
static void native_start(void) {
    int any = 0;
    for (int i = 0; i < nmods; i++) {
        const Mod *m = &mods[i];
        if (!m->native || !m->id || !m->enabled || m->asks || !modrt_loads_copy(m->id, m->path)) continue;
        char root[1100];
        if (m->package && !modrt_content_root(m->id, "native", root, sizeof root)) {
            hos_log("mods: %s: its native code is not started: its package is not unpacked (see the lines above)", m->id);
            continue;
        }
        any |= modrt_native_load(m->id, m->package ? root : m->path);
    }
    if (any) modrt_native_begin();
}

/* (longshot) the manifest mods, in the list's order, with their entries' pinned version and grants, to the loader, which
   decides what loads and what starts (host/modapi/modrt.h). Nothing when there are none */
/* (longshot) The system mods (assets/modding/docs/system-mods.md): those the loader found in the game folder's system_mods/ and the
   build's table trusts or refused (host/modapi/system.c), kept here until the list is read, then put first in it. Their files
   are never named in mods.json; their switch is, once the player changes it (written_entry), else the manifest's default */
typedef struct { const char *id; char path[MAX_PATH]; int on, required; char legacy[72]; } SystemFound;
static SystemFound *systems;
static int nsystems;
static void system_add(const char *id, const char *path, int on, int required, const char *legacy_switch) {
    SystemFound *grown = (SystemFound *)realloc(systems, sizeof *grown * (size_t)(nsystems + 1));
    if (!grown) return;
    systems = grown;
    SystemFound *f = &systems[nsystems++];
    f->id = id, f->on = on, f->required = required;
    snprintf(f->path, sizeof f->path, "%s", path);
    snprintf(f->legacy, sizeof f->legacy, "%s", legacy_switch ? legacy_switch : "");
}

/* (longshot) A system mod's "system"."legacySwitch" (assets/modding/docs/system-mods.md#a-switch-that-was-an-options-line): the
   longshot_options.ini line "<key>=0|1|false|true" that was its switch before it was a mod: 0 or 1, or -1 when the file has
   no such line or it is not one of those */
static int legacy_switch(const char *key) {
    const char *path = hos_options_file();
    FILE *f = key[0] && path && path[0] ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    const size_t kl = strlen(key);
    char line[256];
    int got = -1;
    while (got < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            char *v = line + kl + 1;
            v[strcspn(v, "\r\n")] = 0;
            got = !strcmp(v, "0") || !strcmp(v, "false") ? 0 : !strcmp(v, "1") || !strcmp(v, "true") ? 1 : -2;
        }
    fclose(f);
    return got < 0 ? -1 : got;
}

/* (after read_state) the system mods first in the tab's list, each on as mods.json says; else, once, as its legacySwitch's
   line of longshot_options.ini says (an entry is written then, when that is not the default: from then on mods.json's entry
   is its switch); else as its manifest does */
static void put_systems(void) {
    if (!nsystems) return;
    /* (grown only when the places are short, never below them: systems_only kept MODS_LATER places for the mods hot
       reload finds before it got here, and a smaller array would leave the first of them no room, new_mod) */
    if (nmods + nsystems > cap_mods) {
        Mod *grown = (Mod *)realloc(mods, sizeof *mods * (size_t)(nmods + nsystems));
        if (!grown) return;
        mods = grown, cap_mods = nmods + nsystems;
    }
    memmove(&mods[nsystems], &mods[0], sizeof *mods * (size_t)nmods);
    int carried[64], ncarried = 0;
    for (int k = 0; k < nsystems; k++) {
        Mod *m = &mods[k];
        memset(m, 0, sizeof *m);
        snprintf(m->path, MAX_PATH, "%s", systems[k].path);
        snprintf(m->name, MAX_PATH, "%s", systems[k].id);
        m->id = systems[k].id, m->system = 1, m->required = systems[k].required;
        m->enabled = systems[k].on;
        int listed = 0;
        for (int e = 0; e < list.nmods && !m->required; e++)
            if (!strcmp(list.mods[e].id, m->id)) {
                m->enabled = list.mods[e].enabled;
                listed = 1;
                break;
            }
        if (!listed && !m->required && systems[k].legacy[0]) {
            const int was = legacy_switch(systems[k].legacy);
            if (was >= 0 && was != m->enabled) {
                m->enabled = was;
                if (ncarried < (int)(sizeof carried / sizeof *carried)) carried[ncarried++] = k;
                hos_log("mods: %s is %s: longshot_options.ini's %s=%d, its switch before it was a mod, carried over once%s",
                        m->name, was ? "on" : "off", systems[k].legacy, was,
                        list_read_only ? " (not written in Safe start: read again at the next start)" : "");
            }
        }
        if (m->required) m->enabled = 1;
    }
    nmods += nsystems;
    sync_tab();   /* (their switches as read: a change from here on is the player's, and only then written) */
    if (ncarried && !list_read_only) {
        for (int c = 0; c < ncarried; c++)   /* (a switch the line set counts as changed, so its entry is written now) */
            if (carried[c] < nsynced) synced[carried[c]].enabled = !mods[carried[c]].enabled;
        write_state();
    }
}

/* (longshot) mods.json read for the system mods' switches alone, with no mod of the player's (a game with none, or Safe
   start): nothing else of it is used, and nothing is carried or imported into it */
static void read_system_switches(void) {
    if (!state_path[0] || !path_exists(state_path)) return;
    size_t len = 0;
    const char *why = "";
    char *text = read_bytes(state_path, MODS_LIST_MAX, &len, &why);
    if (text && !mods_list_parse(&list, text, len, &why)) memset(&list, 0, sizeof list);
    free(text);
}

/* (longshot) longshot/mods setEnabled (a system mod's mods.control: host/modapi/inspect.c), as the Mods tab switches it */
static int control_set(const char *id, int on);

static void resolve_manifests(void) {
    int any = 0;
    for (int i = 0; i < nmods; i++) {
        if (!mods[i].id) continue;
        const char *version = NULL, *granted = NULL;
        for (int e = 0; e < list.nmods; e++) {
            if (strcmp(list.mods[e].id, mods[i].id)) continue;
            for (int x = 0; x < list.mods[e].nextra; x++) {
                if (!strcmp(list.mods[e].extra[x].key, "version")) version = list.mods[e].extra[x].value;
                if (!strcmp(list.mods[e].extra[x].key, "granted")) granted = list.mods[e].extra[x].value;
            }
            break;   /* (an id twice: its first entry counts) */
        }
        /* (the game's test mode: every mod tested is on, in a list of the run's own; host/modapi/testing.c) */
        const int tested = modrt_tests_on() && strncmp(mods[i].id, "system/", 7);
        /* (the unsafe tier's grants are the trust file's alone: one in mods.json, which the confined game writes, is none) */
        char *merged = mods_trust_granted(granted, trusted_raw(mods[i].id, "granted"));
        modrt_listed(mods[i].id, tested || mods[i].enabled, version, merged);
        free(merged);
        char patches[MAX_PATH];   /* (files the start serves: its switch waits for the next start, as an emulator mod's) */
        snprintf(patches, sizeof patches, "%s\\patches", mods[i].path);
        if (!mods[i].package && (mods[i].romfs || dir_exists(patches))) modrt_files(mods[i].id);
        any = 1;
    }
    if (any) modrt_resolve(cache_dir);
}

static void grants_save(const char *id, const char *json);   /* (the Mods tab's, below) */
static void grants_enable(const char *id);

/* every mod that is on at this start, in the list's order, as a layer of the RomFS: its content stage's outputs, its romfs
   folder, its typed patches; then the archives several mods have made one, and the members and patches put in. again: dev
   mode's rebuild while the game runs (hos_mods_hot), into the table romfs_build_begin made, with every count of the start
   counted afresh */
static void index_layers(int again) {
    if (again) {
        for (int i = 0; i < nmods; i++) {
            Mod *m = &mods[i];
            m->files = m->replaced = m->added = m->overridden = m->merged = m->inner_lost = m->members = m->patch_files = 0;
            memset(&m->parts, 0, sizeof m->parts);
        }
        for (int s = 0; s < nshipped; s++) free(shipped[s].host), free(shipped[s].key);
        free(shipped);
        shipped = NULL, nshipped = 0;
        romfs_merge_reset();
    }
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->start_enabled) {
            if (!again) hos_log("mods: %s: off (the Mods tab)", m->name);
            continue;
        }
        if (m->hot_gone) continue;   /* (removed while the game runs: its files are not there to serve) */
        if (m->held) continue;   /* (hold_back said why) */
        /* (longshot) its content module (host/modapi/content.c): run, or its plan kept, and its outputs served as its files */
        char content[MAX_PATH];
        const int has_content = m->id && modrt_loads_copy(m->id, m->path) && (again ? modrt_content_again : modrt_content)(m->id, hos_romfs_dir, cache_dir, content, sizeof content);
        if (has_content) index_content(content, i);
        if (!again && !m->package && has_content && modrt_watch_on()) m->hot_watch = 1, m->hot_module = 1;
        if (m->id && (!modrt_loads_copy(m->id, m->path) || !m->romfs)) continue;   /* (the loader logged what it does with it) */
        if (m->romfs) {
            char dir[MAX_PATH];
            snprintf(dir, sizeof dir, "%s\\romfs", m->path);
            m->files += index_romfs(dir, "", 0, i);   /* (+=: its content's files are counted already) */
        }
        {   /* (longshot) its typed patches, beside its romfs (a mod is still a folder with romfs, exefs or cheats) */
            char dir[MAX_PATH];
            snprintf(dir, sizeof dir, "%s\\patches", m->path);
            if (dir_exists(dir)) m->patch_files += index_patches(dir, "patches", 0, i);
            if (!again && !m->package && (m->romfs || dir_exists(dir)) && modrt_watch_on()) m->hot_watch = 1;
        }
        if (!again) hos_log("mods: %s: %d RomFS files (%d replace the game's, %d added)%s%s%s", m->name, m->files, m->replaced, m->added,
                m->exefs ? ", ExeFS patches" : "", m->cheats ? ", cheats" : "", m->patch_files ? ", typed patches" : "");
    }
    merge_archives();   /* (before the size table: the archives made are what it sizes) */
    {   /* (longshot) the members the mods put into archives by their path, into the archives the layers serve (romfs_merge.h) */
        const char **names = (const char **)malloc(sizeof *names * (size_t)nmods);
        for (int i = 0; names && i < nmods; i++) names[i] = mods[i].name;
        if (names) romfs_merge(hos_romfs_dir, names, nmods, merge_base_file);
        free(names);
        for (int i = 0; i < nmods; i++) mods[i].parts = *romfs_merge_count(i);   /* (kept with the mod: the tab moves it) */
    }
}

static char hot_game_dir[MAX_PATH];
static void hot_begin(int root_there);
static void hot_begin_empty(void);

/* (longshot) no mod of the player's, and only system mods that load without one ("always"). Their rows and their
   manifests, and nothing of the file layers, the size table, mods.json or modcache/: a system mod serves no file. Each
   starts when its own switch says so. Also Safe start's, with the same mods */
static void systems_only(void) {
    if (!mods_frozen) {   /* (as hot_begin: the array never moves once a runtime runs, for the first mods hot reload finds) */
        Mod *g = (Mod *)realloc(mods, sizeof *mods * (size_t)(nmods + MODS_LATER));
        if (g) mods = g, cap_mods = nmods + MODS_LATER;
        mods_frozen = 1;
    }
    modrt_grants_hook(grants_save, grants_enable);
    modrt_control_hook(control_set);
    read_system_switches();   /* (the player's switch of a system mod is mods.json's, with or without mods of theirs) */
    put_systems();
    resolve_manifests();
    for (int i = 0; i < nmods; i++) mods[i].start_enabled = mods[i].enabled, mods[i].start_index = i, mod_text(&mods[i]);
    start_key = state_key();
    modrt_start();   /* (nothing pending: no phase is hooked until one is switched on) */
}

/* the game's folder, with its separator, into out: 0 when it has none */
static int game_folder(char *out, size_t cap) {
    hos_game_path_a(out, (DWORD)cap);
    char *slash = (char *)last_sep(out);
    if (!slash) return 0;
    slash[1] = 0;
    return 1;
}

/* hos_main.c, once the image is loaded (image_path: unused; ExeFS patches are applied when the game is built) */
static void snap_publish(void);   /* (version 46: the Mods tab's snapshot, below) */
static void menu_phase(void *user, uint64_t frame);
void hos_mods_init(const char *image_path) {
    (void)image_path;
    /* (version 46: the Mods tab's edits are made and its snapshot built at a step of the acquire phase of host/mods.c's own,
       at every start: with only RomFS, ExeFS or cheat mods, and at a Safe start, the script runtime adds none of its steps) */
    if (!game_phase_add(GAME_PHASE_ACQUIRE, 120, menu_phase, NULL))
        hos_log("mods: no frame phase for the Mods tab: its changes are not made while the game runs");
    /* (the launcher's Safe start: no mod files and no cheats, and the list is not read or written. The ExeFS patches a build
       took are compiled into the game: they stay until it is built again) */
    const char *no_mods = getenv("HOS_NO_MODS");
    if (no_mods && no_mods[0] && strcmp(no_mods, "0")) {
        hos_log("mods: off for this start (HOS_NO_MODS): no mod files or cheats are loaded and the list is left as it is; "
                "ExeFS patches already built into the game stay in it");
        /* (longshot) but the system mods that load in a game with no mods ("always": Longshot's own),
           as in a game with none: no other system mod and none of the player's; mods.json is neither read nor
           written */
        char safe_dir[MAX_PATH];
        if (!game_folder(safe_dir, sizeof safe_dir)) return;
        snprintf(cache_dir, sizeof cache_dir, "%smodcache/", safe_dir);   /* (named for the resolver; nothing is made there) */
        modrt_system_scan_always(safe_dir, system_add);
        if (nsystems) state_file(safe_dir), list_read_only = 1;   /* (the system mods' switches read, never written) */
        if (nsystems) systems_only();
        snap_publish();   /* (the Mods tab's first snapshot: the system mods' rows, or none) */
        return;
    }
    char game_dir[MAX_PATH];
    if (!game_folder(game_dir, sizeof game_dir)) return;
    if (getenv("HOS_MODS")) snprintf(root_dir, sizeof root_dir, "%s", getenv("HOS_MODS"));
    else snprintf(root_dir, sizeof root_dir, "%smods", game_dir);
    state_file(game_dir);
    snprintf(cache_dir, sizeof cache_dir, "%smodcache/", game_dir);
    modcache_open(cache_dir);   /* (nothing is made there until a step asks) */
    carry_state(game_dir);
    note_state_file(game_dir);   /* (with or without mods: the build reads it) */
    const int root_there = GetFileAttributesA(root_dir) != INVALID_FILE_ATTRIBUTES;
    if (root_there) {
        find_mods(root_dir, "", 0);
        merge_ids();
    }
    /* (longshot) the system mods: with no mod of the player's, only one that loads in a game with no mods, and with none of
       those nothing is read here (gate 5: a game with no mods starts nothing of the mod system) */
    modrt_system_scan(game_dir, nmods, system_add);
    if (!nmods) {
        if (root_there)
            hos_log("mods: none in %s (a mod: <name>\\romfs, <name>\\exefs or <name>\\cheats, a folder with mod.json, or a "
                    ".lsmod package)", root_dir);
        snprintf(hot_game_dir, sizeof hot_game_dir, "%s", game_dir);
        if (nsystems) systems_only();   /* (the "always" system mods alone: no mod of the player's) */
        else if (modrt_tests_on()) modrt_start();   /* (a test run with nothing to test still ends, saying so) */
        hot_begin_empty();   /* (hot reload: the mods folder and mods.json watched, nothing else made until a mod comes) */
        snap_publish();   /* (the Mods tab's first snapshot, as at every start: the system mods' rows, or none) */
        return;
    }
    modrt_grants_hook(grants_save, grants_enable);   /* (longshot: the permission prompt's answers go to mods.json, and the
                                                        unsafe tier's to mods-trust.json) */
    modrt_control_hook(control_set);
    read_state();
    /* (the game's test mode, host/modapi/testing.c: every mod tested is on, its files and content stage too, in a list of
       the run's own) */
    for (int i = 0; modrt_tests_on() && i < nmods; i++)
        if (mods[i].id && strncmp(mods[i].id, "system/", 7)) mods[i].enabled = 1;
    put_systems();
    sites_status(game_dir);   /* (longshot, the unsafe tier: a mod whose sites are not what the game was built with is held back) */
    native_status(game_dir);  /* (the same for a native mod's library) */
    resolve_manifests();
    native_start();           /* (native code first: a script may call it from its entry) */
    find_sizes();
    for (int i = 0; i < nmods; i++) mods[i].start_enabled = mods[i].enabled, mods[i].start_index = i;
    start_key = state_key();
    exefs_status(game_dir);   /* (before the files: a mod whose code is not in the game is held back whole, hold_back) */
    hold_back();
    /* (hot reload: the layers may be rebuilt while the game runs, hos_mods_hot; readers count themselves in and out from
       here on. Off only with HOS_MODS_WATCH=0) */
    if (modrt_watch_on()) romfs_counted();
    index_layers(0);
    switch_order();   /* (after the switches are set: two that are on, in another order than the build's) */
    /* (the table served when no merged one is: the last enabled mod's own, host/prompts.c merging the prompts' entries into it.
       Without the game's RomFS to tell its name, the first table a mod has stands for it) */
    if (!sizes_key[0] && nshipped) {
        snprintf(sizes_key, sizeof sizes_key, "%s", shipped[0].key);
        for (int s = 0; s < nshipped; s++) shipped[s].other = strcmp(shipped[s].key, sizes_key) != 0;
    }
    for (int s = 0; s < nshipped; s++)
        if (!shipped[s].other && mods[shipped[s].mod].enabled) snprintf(sizes_fallback, sizeof sizes_fallback, "%s", shipped[s].host);
    /* (served in the game's table's place, whatever the layers have: the table made from the final files, else the last mod's
       own with the prompts' entries merged in) */
    if (fit_sizes(game_dir)) romfs_serve(sizes_key, sizes_served, 1);
    else if (sizes_fallback[0]) romfs_serve(sizes_key, sizes_fallback, 0);
    {   /* (longshot) texture packs: the manifest mods that load, in the list's order, once their files are indexed (the file a
           replaced texture's numbers are taken from is the one the game is served). With none, nothing is read */
        const char **ids = (const char **)malloc(sizeof *ids * (size_t)nmods);
        int n = 0;
        for (int i = 0; ids && i < nmods; i++)
            if (mods[i].id && mods[i].enabled && modrt_loads(mods[i].id)) ids[n++] = mods[i].id;
        if (n) modrt_recipes_start(ids, n);   /* (recipes, host/modapi/recipes.c: an upscale recipe's job is the texture packs') */
        if (n) hos_texture_packs_start(game_dir, cache_dir, ids, n);
        free(ids);
    }
    modcache_trim(MODCACHE_FILES_MAX);   /* (the made files no mod that is on uses now, oldest first, while there are too many) */
    modcache_save();   /* (the files hashed at this start, by their size and last write: the next start reads none of them again) */
    for (int i = 0; i < nmods; i++) mod_text(&mods[i]);
    hos_log("mods: %d mods from %s: %zu RomFS entries", nmods, root_dir, romfs_count());
    snprintf(hot_game_dir, sizeof hot_game_dir, "%s", game_dir);
    hot_begin(root_there);   /* (hot reload: the mods folder and mods.json watched while the game runs) */
    snap_publish();   /* (version 46: the Mods tab's first snapshot, the list whole, before the renderer starts) */
    modrt_start();   /* (the scripts of the manifest mods that start, at the next acquire phase; nothing with none) */
}

/* ---- the Mods tab (gpu/vk/vk_menu.cpp through host/rx_backend.c) and cheats.c */

/* the tab's two lines of a mod: what it has, and what of it is not used (and why) */
static void mod_text(Mod *m) {
    if (m->id) {   /* (longshot) a manifest mod: the loader's lines (what it is, and what keeps it off or what it does) */
        modrt_tab(m->id, m->detail, sizeof m->detail, m->note, sizeof m->note);
        if (m->romfs && m->start_enabled && modrt_loads(m->id)) {
            const size_t n = strlen(m->detail);
            snprintf(m->detail + n, sizeof m->detail - n, " RomFS: %d file%s.", m->files, m->files == 1 ? "" : "s");
        }
        if (m->native) {   /* (the unsafe tier's strongest step: its native code, in the same words everywhere) */
            char rest[sizeof m->detail];
            snprintf(rest, sizeof rest, "%s", m->detail);
            snprintf(m->detail, sizeof m->detail, "Unsafe, native code: runs as you, with full access to your PC, only for mods "
                     "whose source you trust. %s", strncmp(rest, "Unsafe", 6) ? rest : strchr(rest, '.') ? strchr(rest, '.') + 1 : "");
            const size_t n = strlen(m->note);
            if (m->asks)
                snprintf(m->note + n, sizeof m->note - n, "%s%s Off until you accept its warning: turn it on to read it.",
                         n ? " " : "", m->code_changed ? "Its native code has changed since you accepted it." :
                         "It brings C or C++ the build compiles for your PC.");
            else if (m->start_enabled && modrt_native_running(m->id)) {
                char sites[220];
                modrt_native_note(m->id, sites, sizeof sites);   /* (a named site where another answers: native.c) */
                snprintf(m->note + n, sizeof m->note - n, "%sIts native code runs.%s%s", n ? " " : "", sites[0] ? " " : "", sites);
            }
        }
        if (m->sites) {   /* (the unsafe tier: its own sites, in the same words everywhere) */
            size_t n = strlen(m->detail);
            if (strncmp(m->detail, "Unsafe", 6)) {   /* (the loader says it for a manifest with unsafe permissions) */
                char rest[sizeof m->detail];
                snprintf(rest, sizeof rest, "%s", m->detail);
                snprintf(m->detail, sizeof m->detail, "Unsafe: full access to the running game, only for mods you trust. %s", rest);
                n = strlen(m->detail);
            }
            snprintf(m->detail + n, sizeof m->detail - n, " Its own hook sites (sites.toml), built into the game.");
            n = strlen(m->note);
            if (m->asks)
                snprintf(m->note + n, sizeof m->note - n, "%s%s Off until you accept its warning: turn it on to read it.",
                         n ? " " : "", m->code_changed ? "Its sites have changed since you accepted them." : "It hooks the game's code.");
        }
        return;
    }
    size_t k = 0;
    char *d = m->detail;
    size_t dn = sizeof m->detail;
#define ADD(...) (k += (size_t)snprintf(d + k, k < dn ? dn - k : 0, __VA_ARGS__), k = k < dn ? k : dn - 1)
    if (m->romfs && m->start_enabled && !m->held) ADD("RomFS: %d file%s (%d replace%s the game's, %d added). ", m->files, m->files == 1 ? "" : "s",
                                         m->replaced, m->replaced == 1 ? "s" : "", m->added);
    const RomfsMergeCount *mc = &m->parts;
    if (m->members && m->start_enabled && !m->held)
        ADD("Pack members: %d file%s, put into %d pack%s. ", m->members, m->members == 1 ? "" : "s", mc->packs, mc->packs == 1 ? "" : "s");
    if (m->patch_files && m->start_enabled && !m->held)
        ADD("Typed patches: %d file%s, %d applied. ", m->patch_files, m->patch_files == 1 ? "" : "s", mc->patched);
    else if (m->romfs) ADD("RomFS files. ");
    if (m->exefs_files) ADD("ExeFS: %d patch file%s%s. ", m->exefs_files, m->exefs_files == 1 ? "" : "s",
                            m->exefs_built ? (m->exefs_built == m->exefs_files ? ", built into the game" : ", some built into the game") : "");
    else if (m->exefs && !m->module_files && !m->game_modules) ADD("ExeFS: no patch files (.ips, .pchtxt). ");
    char more[32] = "";
    if (m->module_files > m->module_listed) snprintf(more, sizeof more, " and %d more", m->module_files - m->module_listed);
    if (m->module_files)
        ADD("ExeFS: %d code module%s (%s%s)%s. ", m->module_files, m->module_files == 1 ? "" : "s", m->module_names, more,
            m->module_built ? (m->module_built == m->module_files ? ", built into the game" : ", some built into the game") : "");
    more[0] = 0;
    if (m->game_modules > m->game_listed) snprintf(more, sizeof more, " and %d more", m->game_modules - m->game_listed);
    if (m->game_modules) ADD("ExeFS: replaces the game's %s%s (cannot be loaded). ", m->game_names, more);
    if (m->cheat_count) ADD("Cheats: %d. ", m->cheat_count);
    else if (m->cheats) ADD("Cheats: no file for this game version. ");
    if (k && d[k - 1] == ' ') d[--k] = 0;
    if (!k) ADD("Nothing Longshot uses.");
    k = 0, d = m->note, dn = sizeof m->note;
    if (m->asks)
        ADD("%s Off until you accept its warning: turn it on to read it. ", m->code_changed ? "Its code has changed since you accepted it."
                                                                                        : "It changes the game's code.");
    if (m->overridden) ADD("%d of its files are taken by a mod lower in the list. ", m->overridden);
    if (m->merged) ADD("%d of its archives %s served as one with other mods' copies. ", m->merged, m->merged == 1 ? "is" : "are");
    if (m->inner_lost) ADD("%d file%s inside them %s taken by a mod lower in the list. ", m->inner_lost, m->inner_lost == 1 ? "" : "s",
                           m->inner_lost == 1 ? "is" : "are");
    if (mc->taken) ADD("%d of its pack members %s taken by a mod lower in the list. ", mc->taken, mc->taken == 1 ? "is" : "are");
    if (mc->unused) ADD("%d of its pack members %s not used. ", mc->unused, mc->unused == 1 ? "is" : "are");
    if ((mc->taken || mc->unused) && mc->note[0]) ADD("%s. ", mc->note);
    if (mc->conflict[0]) ADD("%s. ", mc->conflict);   /* (a key two mods set: named for both) */
    if (mc->patch_lost && mc->patch_lost > (mc->conflict[0] != 0))
        ADD("%d of its patch files set keys a mod lower in the list sets otherwise. ", mc->patch_lost);
    if (mc->patch_taken)
        ADD("%d of its patch file%s change%s a file a mod lower in the list serves whole: not applied. ", mc->patch_taken,
            mc->patch_taken == 1 ? "" : "s", mc->patch_taken == 1 ? "s" : "");
    if (mc->patch_bad || mc->patch_failed)
        ADD("%d of its patch files do not apply whole: %s. ", mc->patch_bad + mc->patch_failed, mc->patch_note[0] ? mc->patch_note : "see the log");
    if (m->held && m->enabled && m->hooked && !(m->exefs_waiting || m->module_waiting))   /* (refused by the build: spec 8.4) */
        ADD("Left out: %s, so none of this mod is used, its files and cheats neither. ",
            m->hooked_note[0] ? m->hooked_note : "it writes where Longshot hooks the game's code");
    else if (m->held && m->enabled)   /* (hold_back: on at the start, its code not in the game; none of it loaded) */
        ADD("Waits for a build: its code is not in the game yet, so none of this mod is used, its files and cheats neither, until "
            "the game is built again (Longshot Builder). ");
    else if (m->held)   /* (switched off since the start: nothing of it was loaded, nothing will be) */
        ADD("Its code was not in the game yet, so none of it was used. ");
    if (m->exefs_waiting > m->exefs_old && !m->enabled)   /* (the build leaves out the patches of a mod that is off) */
        ADD("Its ExeFS patches are not applied while it is off. ");
    else if (m->exefs_waiting)
        ADD("%d ExeFS patch file%s %s not in the game yet: build the game again (Longshot Builder) to apply %s. ", m->exefs_waiting,
            m->exefs_waiting == 1 ? "" : "s", m->exefs_waiting == 1 ? "is" : "are", m->exefs_waiting == 1 ? "it" : "them");
    if (m->module_waiting)
        ADD("%d code module%s %s not in the game yet: build the game again (Longshot Builder) to build %s in. ", m->module_waiting,
            m->module_waiting == 1 ? "" : "s", m->module_waiting == 1 ? "is" : "are", m->module_waiting == 1 ? "it" : "them");
    if (m->module_off) ADD("Its code module%s %s not built in while it is off. ", m->module_off == 1 ? "" : "s", m->module_off == 1 ? "is" : "are");
    if (m->exefs_old + m->module_old)   /* (edited since the build: the old version runs) */
        ADD("%d of its ExeFS files changed since the build: the version built in then stays in the game until it is built "
            "again. ", m->exefs_old + m->module_old);
    const int patches_in = m->exefs_built > m->exefs_switched || m->exefs_old, modules_in = m->module_built || m->module_old;
    if ((patches_in || modules_in) && !m->enabled)   /* (not the patches behind a switch: off with their mod) */
        ADD("Off: its files and cheats are not used, but its code (%s) stays in the game until the next build (Longshot Builder). ",
            !modules_in ? "ExeFS patches" : !patches_in ? "code modules" : "ExeFS patches and code modules");
    for (int o = 0; o < m->order_waits && o < ORDER_PAIRS; o++)
        ADD("It and %s write the same bytes, and their order changed since the game was built: the game keeps the build's order "
            "(%s's bytes) until it is built again (Longshot Builder). ", m->order_with[o], m->order_winner[o]);
    if (m->order_waits > ORDER_PAIRS)
        ADD("It and %d more mods write the same bytes in another order than at the build (the log names them). ",
            m->order_waits - ORDER_PAIRS);
    if (m->exefs_other) ADD("%d ExeFS patch file%s for another game version. ", m->exefs_other, m->exefs_other == 1 ? " is" : "s are");
    if (m->exefs_bad && !m->hooked) ADD("ExeFS: %s. ", m->exefs_note[0] ? m->exefs_note : "a patch file cannot be applied");
    if (m->exefs_said[0]) ADD("ExeFS: %s. ", m->exefs_said);
    if (m->module_left && !m->hooked)
        ADD("%d code module%s left out by the build: %s. ", m->module_left, m->module_left == 1 ? " is" : "s are",
            m->module_note[0] ? m->module_note : "it cannot be built in");
    if (m->game_modules)
        ADD("Its replacement of the game's own %s cannot be loaded: Longshot compiles the game's code ahead of time. ",
            m->game_modules == 1 ? "module" : "modules");
    if ((m->module_left && !m->hooked) || m->game_modules) {   /* (code the mod's patch files call into stays missing: they find nothing to call) */
        const int left = m->module_left + m->game_modules;
        if (m->exefs_files) ADD("Its patch files may do nothing without %s. ", left == 1 ? "it" : "them");
        else if (!m->romfs && !m->cheats && !m->module_built && !m->module_waiting && !m->module_off && !m->asks)
            ADD("This mod does nothing here. ");
    }
    if (k && d[k - 1] == ' ') d[--k] = 0;
#undef ADD
}

int hos_mods_count(void) { return nmods; }
const char *hos_mods_dir(void) { return root_dir; }

/* mod i (the list's order): its name, its two lines, whether it is on; 0 past the end */
static char edit_lock;   /* (longshot) the Mods tab's thread and longshot/mods setEnabled's (the main thread), and dev mode's
                            rebuild (the main thread), which counts the mods' files afresh while the tab may read them */
static void hot_note(Mod *m);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled) {
    if (i < 0 || i >= nmods) return 0;
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    if (i >= nmods) {   /* (the rescan of the mods folder changed the list meanwhile: hot_rescan) */
        __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
        return 0;
    }
    mods[i].note[0] = 0;   /* (mod_text leaves a note that has nothing to say any more as it was) */
    mod_text(&mods[i]);
    list_note(&mods[i]);
    hot_note(&mods[i]);
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
    *name = mods[i].name, *detail = mods[i].detail, *note = mods[i].note, *enabled = mods[i].enabled;
    return 1;
}

/* (longshot) a grant of the player's (the permission prompt's yes, a switch on the mod's page): its "granted" list kept for
   every write from now on, and written now: the unsafe tier's in the trust file (trust_keep), the rest in mods.json */
static void grants_save(const char *id, const char *all) {
    /* (the unsafe tier's grants into the trust file, when they changed; the rest into mods.json) */
    char *unsafe = mods_trust_granted(NULL, all), *had = mods_trust_granted(NULL, trusted_raw(id, "granted"));
    if (unsafe && strcmp(unsafe, had ? had : "[]")) trust_keep(id, "granted", unsafe);
    free(unsafe), free(had);
    char *json = mods_trust_granted(all, NULL);
    if (!json) return;
    int g = 0;
    while (g < ngranted_now && strcmp(granted_now[g].id, id)) g++;
    if (g == ngranted_now) {
        Granted *grown = (Granted *)realloc(granted_now, sizeof *grown * (size_t)(ngranted_now + 1));
        if (!grown) {
            free(json);
            return;
        }
        granted_now = grown;
        granted_now[g].id = _strdup(id), granted_now[g].json = NULL;
        if (!granted_now[g].id) {
            free(json);
            return;
        }
        ngranted_now++;
    }
    free(granted_now[g].json);
    granted_now[g].json = json;
    write_state();
}

/* (longshot) the yes to a mod's ENABLE prompt: it is turned on, as the switch asked (at once for a script mod whose switch
   takes effect at once: modrt_live) */
static void grants_enable(const char *id) {
    for (int i = 0; i < nmods; i++)
        if (mods[i].id && !strcmp(mods[i].id, id) && !mods[i].enabled) {
            mods[i].enabled = 1;
            const int live = modrt_live(id);
            hos_log("mods: %s switched on, its permissions granted (%s)", mods[i].name, live ? "at once" : "at the next start");
            write_state();
            if (live) modrt_switch(id, 1);
        }
}

/* the menu's change of mod i: op 0 off, 1 on, 2 up a place, 3 down a place, 4 accept its code's warning and on; kept in
   mods.json at once, applied at the next start. A mod that asks (its code not accepted) is not turned on by 1: only by 4,
   which keeps its code's hash in its trust entry ("accepted", mods-trust.json). (longshot) A script mod turned on that lacks a grant waits for the
   player's answer to the permission prompt (its "granted" list); a script mod brings no code, so never asks. A script mod
   whose switch takes effect at once (modrt_live: nothing of it is made at the start) is started or stopped at the next
   frame too (modrt_switch) */
static void edit_one(int i, int op);
void hos_mod_edit(int i, int op) {
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    edit_one(i, op);
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
}

static int control_set(const char *id, int on) {
    int done = 0;
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    for (int i = 0; i < nmods && !done; i++) {
        if (!mods[i].id || strcmp(mods[i].id, id)) continue;
        if ((!on && mods[i].required) || (on && mods[i].asks)) break;   /* (a code mod's warning is the
                                                                                                player's to accept) */
        edit_one(i, on != 0);
        done = 1;   /* (switched; or, a mod that lacks a grant, the prompt asks first, as for the tab's switch) */
    }
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
    return done;
}

static void edit_one(int i, int op) {
    if (i < 0 || i >= nmods) return;
    /* (longshot) a system mod stays first and in its place, and a required one stays on (assets/modding/docs/system-mods.md) */
    if ((op == 2 || op == 3) && (mods[i].system || (op == 2 ? i > 0 && mods[i - 1].system : i + 1 < nmods && mods[i + 1].system)))
        return;
    if (op == 0 && mods[i].required) {
        hos_log("mods: %s is required: it stays on", mods[i].name);
        return;
    }
    if (op == 1 && mods[i].asks) {
        hos_log("mods: %s: not switched on: its code's warning is not accepted", mods[i].name);
        return;
    }
    if (op == 1 && !mods[i].enabled && mods[i].id && modrt_prompt_on(mods[i].id)) {
        hos_log("mods: %s: the game asks for its permissions before it is switched on", mods[i].name);
        return;
    }
    if (op == 4) {
        if (!mods[i].asks || strncmp(mods[i].code, "sha256:", 7)) return;   /* (a code file that cannot be read: nothing to keep) */
        char id[MAX_PATH + 8];
        if (!row_id(&mods[i], id, sizeof id) || !trust_keep(id, "accepted", mods[i].code)) return;   /* (asked again) */
        mods[i].asks = 0, mods[i].enabled = 1, mods[i].accepted_now = 1;
        hos_log("mods: %s: its code's warning accepted (%s, kept in %s): on at the next start, and in the game after its next "
                "build", mods[i].name, mods[i].code, trust_path);
    } else if (op == 0 || op == 1) {
        if (mods[i].enabled == op) return;
        mods[i].enabled = op;
        const int live = mods[i].id && modrt_live(mods[i].id);
        hos_log("mods: %s switched %s (%s)", mods[i].name, op ? "on" : "off", live ? "at once" : "at the next start");
        write_state();
        if (live) modrt_switch(mods[i].id, op);
        /* (a native mod's callbacks stop, or are called again, now: its library stays loaded) */
        if (mods[i].native && mods[i].id) modrt_native_set_enabled(mods[i].id, op);
        return;
    } else {
        const int j = op == 2 ? i - 1 : i + 1;
        if (j < 0 || j >= nmods) return;
        const Mod t = mods[i];
        mods[i] = mods[j], mods[j] = t;
        romfs_swap(i, j);   /* (the layers' mod numbers follow: the size table and cheats name them) */
        for (int s = 0; s < nshipped; s++) shipped[s].mod = shipped[s].mod == i ? j : shipped[s].mod == j ? i : shipped[s].mod;
        hos_log("mods: %s moved %s (at the next start)", mods[j].name, op == 2 ? "up" : "down");
    }
    write_state();
}

/* the Mods tab's warning for mod i's code (spec 5.5): 1 with it in *warning while the mod asks (its code not accepted as it is
   now), 0 for a mod without code or whose code is accepted */
int hos_mod_code(int i, const char **warning) {
    static char text[1024];
    *warning = "";
    if (i < 0 || i >= nmods || !mods[i].asks) return 0;
    const Mod *m = &mods[i];
    char what[160];
    if (m->native) {   /* (longshot, the unsafe tier's strongest step: native code; spec 8.6) */
        snprintf(text, sizeof text,
                 "%sThis mod brings native code: C or C++ that the build compiles on this PC and the game runs. It runs as you, "
                 "with full access to your PC: your files, your network, your other programs, and the game. Longshot cannot "
                 "check, limit or stop it. Only a mod whose source you trust is safe: read its native folder, or trust its "
                 "author. Accept turns it on; its code is compiled at the next build (Rebuild for mods). You are asked again "
                 "if its code changes.", m->code_changed ? "Its native code has changed since you accepted it. " : "");
        if (strncmp(m->code, "sha256:", 7))
            snprintf(text, sizeof text, "This mod brings native code (its native folder%s), and a file of it cannot be read now, "
                     "is too large, has a name that is not UTF-8 text, or there are too many, so it cannot be accepted. Check "
                     "the files, then start the game again.", m->sites ? " and its sites.toml" : "");
        *warning = text;
        return 1;
    }
    if (m->sites) {   /* (longshot, the unsafe tier: its own hook sites) */
        snprintf(text, sizeof text,
                 "%sThis mod hooks the game's own code at places Longshot never named (its sites.toml), and its script runs "
                 "there. Longshot cannot check or limit what it does: it has full access to the running game. It can crash the "
                 "game or damage a save. Turn it on only if you trust where it came from. Accept turns it on; its sites go into "
                 "the game at the next build (Rebuild for mods), which takes a few minutes. You are asked again if its sites "
                 "change.", m->code_changed ? "Its sites have changed since you accepted them. " : "");
        if (strncmp(m->code, "sha256:", 7))
            snprintf(text, sizeof text, "This mod hooks the game's own code (its sites.toml), and that file cannot be read now, "
                     "or is over 1 MB, so it cannot be accepted. Check the file, then start the game again.");
        *warning = text;
        return 1;
    }
    if (m->code_patches && m->code_modules)
        snprintf(what, sizeof what, "%d patch file%s and %d code module%s", m->code_patches, m->code_patches == 1 ? "" : "s",
                 m->code_modules, m->code_modules == 1 ? "" : "s");
    else if (m->code_modules)
        snprintf(what, sizeof what, "%d code module%s", m->code_modules, m->code_modules == 1 ? "" : "s");
    else
        snprintf(what, sizeof what, "%d patch file%s", m->code_patches, m->code_patches == 1 ? "" : "s");
    if (!strcmp(m->code, "unnamed")) {
        snprintf(text, sizeof text, "This mod changes the game's code (%s in its exefs folder), and its folder's name or the name "
                 "of one of those files is not UTF-8 text or holds a tab or a line break, so it cannot be accepted: Longshot could "
                 "not keep that it was. Rename it, then start the game again.", what);
        *warning = text;
        return 1;
    }
    if (strncmp(m->code, "sha256:", 7)) {
        snprintf(text, sizeof text, "This mod changes the game's code (%s in its exefs folder), and one of those files cannot be "
                 "read now, or is over 64 MB, so it cannot be accepted. Check the files, then start the game again.", what);
        *warning = text;
        return 1;
    }
    snprintf(text, sizeof text,
             "%sThis mod changes the game's code (%s in its exefs folder). Longshot cannot check or limit what the changed code "
             "does: it runs with everything the game can do. It can crash the game or damage a save. Turn it on only if you "
             "trust where it came from. Accept turns it on; its code goes into the game at the next build, which takes a few "
             "minutes. You are asked again if its code changes.",
             m->code_changed ? "Its code has changed since you accepted it. " : "", what);
    *warning = text;
    return 1;
}

/* (longshot) whether mod i, as it is switched now, has code a restart does not switch (the menu's restart texts: "needs a
   build"): on, with ExeFS patches or code modules that are not in the game (not built yet, left out while it was off or not
   accepted, accepted since the start) or with a switched mod it writes the same bytes as in another order than at the build
   (order_waits); off, with ExeFS patches built in for good (not behind a switch) or code modules, which stay in the game until
   it is built again (as mod_text's note says). 0 for a mod whose switch a restart applies whole: RomFS, cheats, and the ExeFS
   patches the build made a switch (mod_switch.c) */
int hos_mod_build(int i) {
    if (i < 0 || i >= nmods) return 0;
    const Mod *m = &mods[i];
    if (m->enabled && (m->sites || m->native))   /* (longshot: its own sites or native code, accepted since) */
        return m->sites_waiting || m->native_waiting || m->accepted_now;
    if (m->enabled) return m->exefs_waiting > 0 || m->module_files > m->module_built + m->module_left || m->order_waits;
    return m->exefs_built > m->exefs_switched || m->module_built > 0 || m->exefs_old > 0 || m->module_old > 0;
}

/* (longshot, version 45) a script mod's page: its header, its declared settings and its permissions (host/modapi/modrt.h);
   0 for an emulator mod or past the end */
int hos_mod_page(int i, MkwVkModPage *out) { return i >= 0 && i < nmods && mods[i].id && modrt_page(mods[i].id, out); }
int hos_mod_setting(int i, int k, MkwVkModSetting *out) {
    return i >= 0 && i < nmods && mods[i].id && modrt_setting(mods[i].id, k, out);
}
int hos_mod_setting_set(int i, int k, const char *json) {
    return i >= 0 && i < nmods && mods[i].id && modrt_setting_set(mods[i].id, k, json);
}
int hos_mod_permission(int i, int k, MkwVkModPermission *out) {
    return i >= 0 && i < nmods && mods[i].id && modrt_permission(mods[i].id, k, out);
}
void hos_mod_permission_set(int i, int k, int on) {
    if (i >= 0 && i < nmods && mods[i].id) modrt_permission_set(mods[i].id, k, on);
}

/* (longshot, version 45) how mod i's switch applies: 1 at once (a script mod with nothing a start makes: modrt_live), 0 at
   the next start (files, texture packs, code; the Mods tab says so) */
int hos_mod_live(int i) { return i >= 0 && i < nmods && mods[i].id && modrt_live(mods[i].id); }
/* the running mods that turning mod i off stops too (they need it): how many, their names in *names (", " between; valid
   until the next call). The Mods tab's confirmation line */
int hos_mod_dependents(int i, const char **names) {
    static char text[512];
    text[0] = 0;
    *names = text;
    return i >= 0 && i < nmods && mods[i].id ? modrt_dependents(mods[i].id, text, sizeof text) : 0;
}
/* a script mod stopped by its faults, or whose entry failed, started again (its page's Start again): 1 when asked */
int hos_mod_restart(int i) { return i >= 0 && i < nmods && mods[i].id && modrt_restart(mods[i].id); }

/* 0 while the order and the switches are the start's, else a number for them (the menu's restart question) */
static int hot_restarts(void);
uint64_t hos_mods_changed(void) {
    const uint64_t k = state_key();
    const int r = hot_restarts();   /* (longshot, hot reload: what changed in the mods folder that a start makes) */
    return k == start_key && !r ? 0 : (k ^ (uint64_t)r * 0x9e3779b97f4a7c15ull) | 1;
}

/* ---- (longshot, MkwVkHost version 46) the Mods tab from one snapshot ----

   The rows above (hos_mod_info ... hos_mod_restart) are the live ones: mods[] and the loader's rows, which the game's
   thread rewrites on a reload of the mods folder or mods.json (hot_watch_changed, hos_mods_hot) and on every edit. A
   version 46 renderer reads none of them: the main thread copies the whole Mods page into one snapshot (each row's id,
   texts, switch, code warning, page, settings with their options, permissions; every string copied), with the restart
   question's answer (hos_mods_changed) and the permission prompt waiting (modrt_prompt), and publishes it with one atomic
   exchange: at the start, then at the acquire phase after an edit, a change of the list, of that answer or of the prompt,
   and every quarter second while the renderer reads its rows (the tab open: a script mod's state and frame time), never
   while it does not. The renderer takes the newest at the start of a frame (gpu/vk/mods_view.cpp) and gives the one it
   held back on a lock-free stack, freed here at the next build, so a snapshot lives until the frame that read it is over,
   as script mods' UI's (host/modapi/ui.c). An edit from the menu names its mod by its row's id (and a setting by its id, a
   permission by its name): queued by the menu's thread, resolved and made here, in order, each counted in the next
   snapshot's edits. All of it at host/mods.c's own step of the acquire phase (menu_phase, order 120), at every start: with
   no script mod the runtime adds none of its own. tests/test_mods_menu_race.py, tests/test_mods_tab_edits.py */
typedef struct ModsSnapBlock {
    MkwVkModsSnapshot s;
    struct ModsSnapBlock *next;   /* (on the retired stack) */
    void **owned;                 /* every allocation the snapshot points into */
    int nowned, capowned, failed;
} ModsSnapBlock;
static ModsSnapBlock *snap_latest;    /* published, not taken yet (atomic) */
static ModsSnapBlock *snap_held;      /* the renderer's (its thread only) */
static ModsSnapBlock *snap_retired;   /* given back by the renderer, to free here (a lock-free stack) */
static int snap_wanted;               /* (atomic) a renderer takes them */
static int64_t snap_read_ns = INT64_MIN;   /* (atomic) when the renderer last said it read rows of one (mods_snapshot's reading) */
static int snap_dirty = 1;            /* (main thread) the list or a row changed since the last build */
static uint64_t snap_serial, snap_edits;
static uint64_t snap_changed;         /* (main thread) hos_mods_changed's answer in the last one built */
static uint32_t snap_prompt;          /* (main thread) the prompt's serial in it, 0 none */
static int64_t snap_built_ns;
#define SNAP_EVERY_NS 250000000LL     /* (a script mod's state and frame time, while nothing else changes) */
#define SNAP_READ_NS 1000000000LL     /* (rows read within it: the tab is open, built every SNAP_EVERY_NS) */

typedef struct ModsEdit {
    struct ModsEdit *next;
    int kind, op;                     /* (kind: 0 a mod's switch or place, op as hos_mod_edit's; 1 a setting; 2 a permission,
                                         op on; 3 a restart; 4 a cheat's switch, id its key, op on) */
    char *id, *key, *json;
} ModsEdit;
static ModsEdit *edits_in;            /* (atomic) pushed by the menu's thread, newest first */
static uint64_t edits_lost;           /* (atomic) not queued (no memory): counted as taken */

static void snap_free(ModsSnapBlock *b) {
    if (!b) return;
    for (int i = 0; i < b->nowned; i++) free(b->owned[i]);
    free(b->owned);
    free(b);
}
static void *snap_own(ModsSnapBlock *b, void *p) {
    if (!p) return b->failed = 1, NULL;
    if (b->nowned == b->capowned) {
        const int cap = b->capowned ? b->capowned * 2 : 256;
        void **grown = (void **)realloc(b->owned, sizeof *grown * (size_t)cap);
        if (!grown) return free(p), b->failed = 1, NULL;
        b->owned = grown, b->capowned = cap;
    }
    return b->owned[b->nowned++] = p;
}
static const char *snap_str(ModsSnapBlock *b, const char *s) {
    if (!s) return NULL;
    const char *c = (const char *)snap_own(b, _strdup(s));
    return c ? c : "";
}
static void snap_setting(ModsSnapBlock *b, MkwVkModSetting *s) {   /* (its strings and options copied, in place) */
    s->id = snap_str(b, s->id), s->label = snap_str(b, s->label), s->help = snap_str(b, s->help);
    s->unit = snap_str(b, s->unit), s->text = snap_str(b, s->text), s->key = snap_str(b, s->key), s->pad = snap_str(b, s->pad);
    if (s->noptions > 0 && s->options) {
        const char **o = (const char **)snap_own(b, calloc((size_t)s->noptions, sizeof *o));
        for (int k = 0; o && k < s->noptions; k++) o[k] = snap_str(b, s->options[k]);
        s->options = o;
        if (!o) s->noptions = 0;
    } else {
        s->options = NULL, s->noptions = 0;
    }
}

/* The Mods page now, every string the snapshot's own (main thread): NULL when out of memory */
static ModsSnapBlock *snap_build(void) {
    ModsSnapBlock *b = (ModsSnapBlock *)calloc(1, sizeof *b);
    if (!b) return NULL;
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    const int n = nmods;
    MkwVkModRow *rows = n ? (MkwVkModRow *)snap_own(b, calloc((size_t)n, sizeof *rows)) : NULL;
    for (int i = 0; rows && i < n; i++) {
        Mod *m = &mods[i];
        MkwVkModRow *r = &rows[i];
        m->note[0] = 0;   /* (as hos_mod_info: the texts made now) */
        mod_text(m);
        list_note(m);
        hot_note(m);
        r->id = snap_str(b, m->name), r->detail = snap_str(b, m->detail), r->note = snap_str(b, m->note);
        r->enabled = m->enabled;
        const char *w = "";
        r->asks = hos_mod_code(i, &w);
        r->warning = snap_str(b, w);
        r->build = hos_mod_build(i), r->live = hos_mod_live(i);
        const char *names = "";
        r->dependents = hos_mod_dependents(i, &names);
        r->dependent_names = snap_str(b, names);
        if (!hos_mod_page(i, &r->page)) {
            memset(&r->page, 0, sizeof r->page);
            continue;
        }
        r->has_page = 1;
        MkwVkModPage *pg = &r->page;
        pg->id = snap_str(b, pg->id), pg->name = snap_str(b, pg->name), pg->version = snap_str(b, pg->version);
        pg->author = snap_str(b, pg->author), pg->state = snap_str(b, pg->state);
        if (pg->settings > 0) {
            MkwVkModSnapSetting *st = (MkwVkModSnapSetting *)snap_own(b, calloc((size_t)pg->settings, sizeof *st));
            for (int k = 0; st && k < pg->settings; k++)
                if ((st[k].ok = hos_mod_setting(i, k, &st[k].s)) != 0) snap_setting(b, &st[k].s);
                else memset(&st[k].s, 0, sizeof st[k].s);
            r->settings = st, r->nsettings = st ? pg->settings : 0;
        }
        if ((r->has_debug_key = hos_mod_setting(i, MKWVK_MOD_SETTING_DEBUG_KEY, &r->debug_key)) != 0) snap_setting(b, &r->debug_key);
        else memset(&r->debug_key, 0, sizeof r->debug_key);
        if (pg->permissions > 0) {
            MkwVkModSnapPermission *pm = (MkwVkModSnapPermission *)snap_own(b, calloc((size_t)pg->permissions, sizeof *pm));
            for (int k = 0; pm && k < pg->permissions; k++)
                if ((pm[k].ok = hos_mod_permission(i, k, &pm[k].p)) != 0)
                    pm[k].p.name = snap_str(b, pm[k].p.name), pm[k].p.told = snap_str(b, pm[k].p.told);
            r->permissions = pm, r->npermissions = pm ? pg->permissions : 0;
        }
    }
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
    /* (the menu's restart question and the permission prompt, as of now: the menu asks the snapshot, never the live rows) */
    const uint64_t changed = hos_mods_changed();
    MkwVkModPrompt pr;
    const int has_prompt = modrt_prompt(&pr);
    if (has_prompt) {
        MkwVkModPrompt *p = &b->s.prompt;
        *p = pr;
        p->mod_id = snap_str(b, pr.mod_id), p->mod_name = snap_str(b, pr.mod_name), p->version = snap_str(b, pr.version);
        const int k = pr.count > 0 ? pr.count : 0;
        const char **names = k ? (const char **)snap_own(b, calloc((size_t)k, sizeof *names)) : NULL;
        const char **told = k ? (const char **)snap_own(b, calloc((size_t)k, sizeof *told)) : NULL;
        int *risks = k ? (int *)snap_own(b, calloc((size_t)k, sizeof *risks)) : NULL;
        for (int j = 0; names && told && risks && j < k; j++)
            names[j] = snap_str(b, pr.names[j]), told[j] = snap_str(b, pr.told[j]), risks[j] = pr.risks[j];
        p->names = names, p->told = told, p->risks = risks, p->count = k;
    }
    if (b->failed || (n && !rows)) {
        snap_free(b);
        return NULL;
    }
    b->s.serial = ++snap_serial, b->s.edits = snap_edits + __atomic_load_n(&edits_lost, __ATOMIC_RELAXED);
    b->s.count = n, b->s.rows = rows;
    b->s.changed = changed, b->s.has_prompt = has_prompt;
    snap_changed = changed, snap_prompt = has_prompt ? pr.serial : 0;
    return b;
}

static void snap_publish(void) {
    ModsSnapBlock *r = __atomic_exchange_n(&snap_retired, NULL, __ATOMIC_ACQUIRE);   /* (given back: freed) */
    while (r) {
        ModsSnapBlock *next = r->next;
        snap_free(r);
        r = next;
    }
    ModsSnapBlock *b = snap_build();
    if (!b) return;   /* (out of memory: the one before stands, built again at the next frame) */
    snap_dirty = 0, snap_built_ns = hos_now_ns();
    snap_free(__atomic_exchange_n(&snap_latest, b, __ATOMIC_ACQ_REL));   /* (published and never taken: never seen) */
}

/* (the renderer's thread, MkwVkHost.mods_snapshot) the newest, the one held before given back; NULL when none is newer.
   reading: the tab read rows of the one it holds (it is open): snapshots are built every quarter second while it says so */
const MkwVkModsSnapshot *hos_mods_snapshot(int reading) {
    if (!__atomic_load_n(&snap_wanted, __ATOMIC_RELAXED)) __atomic_store_n(&snap_wanted, 1, __ATOMIC_RELAXED);
    if (reading) __atomic_store_n(&snap_read_ns, hos_now_ns(), __ATOMIC_RELAXED);
    if (!__atomic_load_n(&snap_latest, __ATOMIC_RELAXED)) return NULL;
    ModsSnapBlock *n = __atomic_exchange_n(&snap_latest, NULL, __ATOMIC_ACQUIRE);
    if (!n) return NULL;
    if (snap_held) {
        ModsSnapBlock *top = __atomic_load_n(&snap_retired, __ATOMIC_RELAXED);
        do snap_held->next = top;
        while (!__atomic_compare_exchange_n(&snap_retired, &top, snap_held, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    }
    snap_held = n;
    return &n->s;
}

/* (the renderer's thread) an edit queued for the main thread, its strings copied */
static void edit_push(int kind, const char *id, const char *key, const char *json, int op) {
    ModsEdit *e = (ModsEdit *)calloc(1, sizeof *e);
    if (e) e->kind = kind, e->op = op, e->id = _strdup(id ? id : ""), e->key = key ? _strdup(key) : NULL, e->json = json ? _strdup(json) : NULL;
    if (!e || !e->id || (key && !e->key) || (json && !e->json)) {
        if (e) free(e->id), free(e->key), free(e->json), free(e);
        __atomic_add_fetch(&edits_lost, 1, __ATOMIC_RELAXED);
        return;
    }
    ModsEdit *top = __atomic_load_n(&edits_in, __ATOMIC_RELAXED);
    do e->next = top;
    while (!__atomic_compare_exchange_n(&edits_in, &top, e, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}
void hos_mod_edit_id(const char *id, int op) { edit_push(0, id, NULL, NULL, op); }
void hos_mod_setting_set_id(const char *id, const char *setting, const char *json) { edit_push(1, id, setting, json, 0); }
void hos_mod_permission_set_id(const char *id, const char *permission, int on) { edit_push(2, id, permission, NULL, on); }
void hos_mod_restart_id(const char *id) { edit_push(3, id, NULL, NULL, 0); }

/* (main thread) the mod whose row's id is id now, or -1 */
static int row_of_id(const char *id) {
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i].name, id)) return i;
    return -1;
}
static void cheat_set_now(const char *key, int on);
/* (main thread) one edit made: its mod and its setting or permission found by id now, wherever the list has it */
static void edit_apply(const ModsEdit *e) {
    if (e->kind == 4) {
        cheat_set_now(e->id, e->op);
        return;
    }
    if (e->kind == 0) {
        while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
        const int i = row_of_id(e->id);
        if (i >= 0) edit_one(i, e->op);
        __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
        if (i < 0) hos_log("mods: the Mods tab's change of %s is dropped: no such mod now", e->id);
        return;
    }
    const int i = row_of_id(e->id);
    int k = -1;
    if (i >= 0 && e->kind == 1 && e->key) {
        if (!strcmp(e->key, "$debugKey")) k = MKWVK_MOD_SETTING_DEBUG_KEY;
        MkwVkModPage pg;
        MkwVkModSetting st;
        for (int j = 0; k < 0 && hos_mod_page(i, &pg) && j < pg.settings; j++)
            if (hos_mod_setting(i, j, &st) && st.id && !strcmp(st.id, e->key)) k = j;
        if (k >= 0 && !hos_mod_setting_set(i, k, e->json ? e->json : "null"))
            hos_log("mods: %s: the Mods tab's value of its setting %s is not one of its values: kept as it was", e->id, e->key);
    } else if (i >= 0 && e->kind == 2 && e->key) {
        MkwVkModPage pg;
        MkwVkModPermission pm;
        for (int j = 0; k < 0 && hos_mod_page(i, &pg) && j < pg.permissions; j++)
            if (hos_mod_permission(i, j, &pm) && pm.name && !strcmp(pm.name, e->key)) k = j;
        if (k >= 0) hos_mod_permission_set(i, k, e->op);
    } else if (i >= 0 && e->kind == 3) {
        k = hos_mod_restart(i) ? 0 : -1;
    }
    if (k < 0) hos_log("mods: the Mods tab's change of %s%s%s is dropped: not there now", e->id, e->key ? " " : "", e->key ? e->key : "");
}

/* (the main thread at the acquire phase, every frame: menu_phase, host/mods.c's own step, order 120) the menu's edits made,
   then the snapshot built again when something changed (an edit, the list, the restart question's answer, the prompt), or
   a quarter second went by while the renderer reads its rows. Two loads and back when no renderer ever took one and
   nothing was sent */
static void hos_mods_menu_frame(void) {
    ModsEdit *e = __atomic_load_n(&edits_in, __ATOMIC_RELAXED) ? __atomic_exchange_n(&edits_in, NULL, __ATOMIC_ACQUIRE) : NULL;
    ModsEdit *fifo = NULL;
    while (e) {   /* (pushed newest first: made in the order they were sent) */
        ModsEdit *next = e->next;
        e->next = fifo, fifo = e, e = next;
    }
    for (; fifo; fifo = e) {
        e = fifo->next;
        edit_apply(fifo);
        snap_edits++, snap_dirty = 1;
        free(fifo->id), free(fifo->key), free(fifo->json), free(fifo);
    }
    if (!__atomic_load_n(&snap_wanted, __ATOMIC_RELAXED)) return;
    if (!snap_dirty && (hos_mods_changed() != snap_changed || modrt_prompt_serial() != snap_prompt)) snap_dirty = 1;
    const int64_t now = hos_now_ns(), read = __atomic_load_n(&snap_read_ns, __ATOMIC_RELAXED);
    const int reading = read != INT64_MIN && now - read < SNAP_READ_NS;
    if (snap_dirty || (reading && now - snap_built_ns >= SNAP_EVERY_NS)) snap_publish();
}
static void menu_phase(void *user, uint64_t frame) {
    (void)user, (void)frame;
    hos_mods_menu_frame();
}

/* cheats.c: the cheats folder of each mod that was on at the start, in the list's order, and the cheats' switches */
int hos_mod_cheats_dir(int i, char *out, size_t cap, const char **name) {
    if (i < 0 || i >= nmods || !mods[i].start_enabled || mods[i].held || !mods[i].cheats) return 0;   /* (held: hold_back) */
    snprintf(out, cap, "%s/cheats", mods[i].path);
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
    *name = mods[i].name;
    return 1;
}
void hos_mod_cheat_count(const char *name, int n) {
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i].name, name)) mods[i].cheat_count = n;
}
int hos_mods_cheat_switch(const char *key, int otherwise) {
    for (int i = 0; i < ncheat_switches; i++)
        if (!strcmp(cheat_switches[i].key, key)) return cheat_switches[i].on;
    return mods_list_cheat(&list, key, otherwise);   /* (mods.json's "cheats") */
}
/* (host/cheats.c hos_cheat_set, on the menu's thread) a cheat's switch kept in mods.json: queued as the tab's edits are, and
   made at the main thread's acquire step (hos_mods_menu_frame), where every other write of the list is. The cheat itself
   is on or off at once (cheats.c); the switches here are read only at the cheats' load */
void hos_mods_cheat_set(const char *key, int on) { edit_push(4, key, NULL, NULL, on); }
static void cheat_set_now(const char *key, int on) {
    int i = 0;
    while (i < ncheat_switches && strcmp(cheat_switches[i].key, key)) i++;
    if (i == ncheat_switches) {
        CheatSwitch *grown = (CheatSwitch *)realloc(cheat_switches, sizeof *cheat_switches * (size_t)(ncheat_switches + 1));
        char *k = _strdup(key);
        if (!grown || !k) {
            if (grown) cheat_switches = grown;
            free(k);
            hos_log("mods: the cheat %s's switch is not kept (out of memory): as it was at the next start", key);
            return;
        }
        cheat_switches = grown;
        cheat_switches[ncheat_switches++] = (CheatSwitch){k, on};
    }
    cheat_switches[i].on = on;
    write_state();
}

/* ---- (longshot) hot reload: the files a start serves, rebuilt while the game runs (Modding API spec 7.6)

   host/modapi/watch.c watches the folder of each mod the start serves files of (its romfs, its patches, its content module:
   hot_watch) and, once one has changed and been quiet, hands it to hot_watch_changed at the acquire phase, on the main
   thread. The rebuild walks every mod's folders again (index_layers(1)) into a new table of the layers
   (romfs_build_begin): what is the same as before is found made in modcache/ and read for nothing (its key is its inputs'
   sizes, last writes and hashes), so only what a change touches is made again: the merged or patched file of that path,
   the pack its member goes into, a content module's outputs when its scripts changed. Each path whose served file differs
   is checked against the resource size table the game read at the start (it reads it once): one that needs a larger
   entry keeps its old bytes (romfs_build_keep) until the next start, which makes the table again; the others are served
   anew. The table is then published whole (romfs_build_publish): the next open of a changed path gets its new file, an
   open file keeps the old one (a made file is named by its content, so the old one is still there), and what the game has
   loaded stays loaded until it loads it again ("applies on next load"). With the list's order or a layer's switch changed
   since the start, nothing is rebuilt: the layers are the start's, and the change waits for the next start. With
   HOS_MODS_WATCH=0 nothing here runs: no folder is watched, and romfs_build_begin refuses */

static uint8_t *hot_served_raw;   /* the size table the game was served at the start, decompressed */
static size_t hot_served_n;
static Restbl *hot_base;          /* the game's own table */
static int hot_tables_read;

static void hot_tables(void) {
    if (hot_tables_read) return;
    hot_tables_read = 1;
    if (!sizes_rel[0] || !hos_romfs_dir) return;
    char game[MAX_PATH], prompts[MAX_PATH];
    snprintf(game, sizeof game, "%s/%s", hos_romfs_dir, sizes_rel);
    snprintf(prompts, sizeof prompts, "%sprompts/rsizetable.zs", hot_game_dir);
    size_t n = 0;
    uint8_t *raw = hos_zs_read(game, &n, 64u << 20);
    hot_base = raw ? restbl_parse(raw, n) : NULL;
    free(raw);
    /* (what the start served: the table made of the final files; else a mod's own (host/prompts.c merges the prompts' few
       entries into it); else the prompts' copy, or the game's) */
    const char *served = sizes_merged ? sizes_served : sizes_fallback[0] ? sizes_fallback
                       : GetFileAttributesA(prompts) != INVALID_FILE_ATTRIBUTES ? prompts : game;
    hot_served_raw = hos_zs_read(served, &hot_served_n, 64u << 20);
}

/* 1 when the table the game read at the start holds what e (a path of the new table) needs: its own entry, and a pack's
   members' */
static int hot_fits(const RomfsPath *e) {
    if (e->is_dir || (!romfs_top(e) && !e->made)) return 1;
    hot_tables();
    if (!hot_base || !hot_served_raw) return 1;   /* (no table read at the start: as fit_sizes, nothing to keep to) */
    Restbl *probe = restbl_parse(hot_served_raw, hot_served_n);
    if (!probe) return 1;
    int lines = 0, estimated = 0, members = 0, packs = 0, bad = 0;
    int64_t ns = 0;
    SizeTally st = {&lines, &estimated, &members, &packs, &bad, &ns};
    const int own = size_entry(e, hot_base, probe, &st);
    restbl_free(probe);
    return !own && !members;
}

typedef struct { char *key, *rel; int gone; } HotChange;
typedef struct { HotChange *v; int n, cap; } HotChanges;
static void hot_change(const char *key, const char *rel, const char *was, const char *now, int is_dir, void *ctx) {
    (void)was, (void)is_dir;
    HotChanges *c = (HotChanges *)ctx;
    if (c->n == c->cap) {
        const int cap = c->cap ? c->cap * 2 : 16;
        HotChange *grown = (HotChange *)realloc(c->v, sizeof *grown * (size_t)cap);
        if (!grown) return;
        c->v = grown, c->cap = cap;
    }
    c->v[c->n].key = _strdup(key), c->v[c->n].rel = _strdup(rel), c->v[c->n].gone = !now;
    if (c->v[c->n].key && c->v[c->n].rel) c->n++;
    else free(c->v[c->n].key), free(c->v[c->n].rel);
}

/* the layers are the start's: every mod in its place, and every one that is not a live script mod switched as then */
static int layers_as_started(void) {
    for (int i = 0; i < nmods; i++) {
        /* (found while the game runs and not serving files now: no layer, whatever its switch) */
        if (mods[i].hot_later_added || (mods[i].start_index >= start_mods && !mods[i].start_enabled)) continue;
        if (mods[i].start_index != i) return 0;
        if (mods[i].enabled != mods[i].start_enabled && !(mods[i].id && modrt_live(mods[i].id))) return 0;
    }
    return 1;
}

#define HOT_LINES 16
static int hot_same(const char *a, const char *b) {   /* (two host paths, '\' and '/' alike: host/modapi/watch.c hands them with '/') */
    for (;; a++, b++) {
        const char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
#ifdef _WIN32
        if (tolower((unsigned char)x) != tolower((unsigned char)y)) return 0;
#else
        if (x != y) return 0;
#endif
        if (!x) return 1;
    }
}
/* (under edit_lock) the layers rebuilt: trig marks the mods whose files changed (names: theirs, for the log); force, a
   mod added or removed while the game runs, rebuilds whatever trig holds */
static int hot_layers(uint8_t *trig, const char *names, int force) {
    int any = 0;
    for (int i = 0; trig && i < nmods; i++) any |= trig[i];
    int result = -1;
    if (!trig) {
    } else if (!any && !force) {
    } else if (!layers_as_started()) {
        for (int i = 0; i < nmods; i++)
            if (trig[i]) mods[i].hot_later = 1;
        hos_log("mods: hot reload: %s: files changed, but the Mods tab's order or switches changed since the start: they apply "
                "at the next start", names[0] ? names : "a mod");
    } else if (!romfs_build_begin()) {
        hos_log("mods: hot reload: %s: files changed, and the layers cannot be rebuilt now: they apply at the next start",
                names[0] ? names : "a mod");
    } else {
        const int64_t t0 = hos_now_ns();
        hot_rebuild = 1;
        index_layers(1);
        hot_rebuild = 0;
        HotChanges ch = {NULL, 0, 0};
        romfs_build_changes(hot_change, &ch);
        int served = 0, held = 0;
        for (int k = 0; k < ch.n; k++) {
            const RomfsPath *e = ch.v[k].gone ? NULL : romfs_find(ch.v[k].key);
            if (e && !hot_fits(e)) {
                romfs_build_keep(ch.v[k].key);
                if (held++ < HOT_LINES)
                    hos_log("mods: hot reload: %s changed, and needs a larger entry in the resource size table than the game "
                            "read at the start: its old bytes are served until the next start", ch.v[k].rel);
                continue;
            }
            if (served++ < HOT_LINES)
                hos_log("mods: hot reload: %s changed: %s from its next load", ch.v[k].rel,
                        e && !e->is_dir && (romfs_top(e) || e->made) ? "served anew" : "the game's own file");
        }
        if (served + held > HOT_LINES) hos_log("mods: hot reload: and %d more paths changed", served + held - HOT_LINES);
        romfs_build_publish();   /* (the old table freed once no open holds it) */
        modcache_save();
        for (int i = 0; i < nmods; i++)
            if (trig[i]) mods[i].hot_served = served, mods[i].hot_held = held, mods[i].hot_later = 0;
        hos_log("mods: hot reload: %s: rebuilt while the game runs, %d paths served anew from their next load, %d held to the "
                "next start, %.0f ms", names[0] ? names : "a mod", served, held, (hos_now_ns() - t0) / 1e6);
        for (int k = 0; k < ch.n; k++) free(ch.v[k].key), free(ch.v[k].rel);
        free(ch.v);
        result = served;
    }
    return result;
}

int hos_mods_hot(const char *const *roots, int n) {
    if (!modrt_watch_on()) return -1;
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    uint8_t *trig = (uint8_t *)calloc((size_t)nmods + 1, 1);
    char names[512] = "";
    size_t nk = 0;
    for (int i = 0; trig && i < nmods; i++)
        for (int r = 0; r < n && !trig[i]; r++)
            if (mods[i].hot_watch && hot_same(mods[i].path, roots[r])) {
                trig[i] = 1;
                nk += (size_t)snprintf(names + nk, nk < sizeof names ? sizeof names - nk : 0, "%s%s", nk ? ", " : "", mods[i].name);
                nk = nk < sizeof names ? nk : sizeof names - 1;
            }
    const int result = hot_layers(trig, names, 0);
    free(trig);
    snap_dirty = 1;   /* (version 46: the Mods tab's snapshot built again at the next frame) */
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
    return result;
}

int hos_mods_hot_folder(int i, const char **path) {
    for (int k = 0; k < nmods; k++)
        if (mods[k].hot_watch && !i--) {
            *path = mods[k].path;
            return 1;
        }
    return 0;
}

/* ---- (longshot) hot reload: the mods folder and mods.json, looked at again while the game runs ----

   What a start makes of a mod is told apart by its fingerprint, taken at the start (hot_begin) and at each rescan: which
   of its folders are there (romfs, exefs, cheats, patches, native), its mod.json's bytes, its code (exefs/, native/,
   sites.toml), its cheats, and a package's size and time. A rescan (hot_rescan, from watch.c's notices of the mods folder)
     - marks a mod whose folder or package is gone: its script stopped, its files no longer served (the layers rebuilt),
       listed until the next start; put back where it was (the launcher reinstalling it), it is looked at again as a mod
       not there before (below), and takes its own row back when it is the same mod;
     - says "restart needed" for a mod whose mod.json, code, cheats or folders changed (a package that changed: unpacked
       again and reloaded when it is a script mod whose switch takes effect at once and its mod.json is the same);
     - lists a mod that was not there (a place kept in the array: MODS_LATER), switched as mods.json says (a manifest mod it
       does not name is off; an emulator mod on): a script mod whose switch takes effect at once starts (the permission
       prompt asks for what it lacks), a mod of files alone (an emulator mod's romfs, a manifest mod with no script) is
       served from the next load (the layers rebuilt), anything else (code, cheats, a content module, a texture pack, native
       code) loads at the next start, and the tab says so.
   mods.json changed (hot_list: not by this run's own write) is read again, and each switch it changed is the mod's now:
   at once where it takes effect at once (modrt_switch), else at the next start (the menu's restart question). The order is
   the start's until then. */

static void plain_path(char *p) {   /* (host/mods.c joins with '\\' everywhere: the system's own calls want '/' off Windows) */
#ifndef _WIN32
    for (; *p; p++)
        if (*p == '\\') *p = '/';
#else
    (void)p;
#endif
}
static uint64_t text_hash(const char *path) {
    size_t n = 0;
    const char *why = "";
    char *t = read_bytes(path, 1 << 20, &n, &why);
    if (!t) return 0;
    const uint64_t h = bytes_hash(t, n) | 1;
    free(t);
    return h;
}
/* a mod's fingerprint: kinds, manifest, code, cheats, package (see above) */
static void fingerprint_of(const char *path, int package, uint64_t fp[5]) {
    char p[MAX_PATH + 32], q[MAX_PATH + 32];
    memset(fp, 0, sizeof *fp * 5);
    snprintf(p, sizeof p, "%s", path);
    plain_path(p);
    if (package) {
        fp[4] = mod_watch_file_sig(p);
        return;
    }
    static const char *const kinds[] = {"romfs", "exefs", "cheats", "patches", "native"};
    for (int k = 0; k < 5; k++) {
        snprintf(q, sizeof q, "%s/%s", p, kinds[k]);
        fp[0] = fp[0] << 1 | (uint64_t)dir_exists(q);
    }
    snprintf(q, sizeof q, "%s/mod.json", p);
    fp[1] = text_hash(q);
    fp[0] = fp[0] << 1 | (fp[1] != 0);
    snprintf(q, sizeof q, "%s/exefs", p);
    fp[2] = mod_watch_hash(q, NULL, 1 << 14);
    snprintf(q, sizeof q, "%s/native", p);
    fp[2] = fp[2] * 31 + mod_watch_hash(q, NULL, 1 << 14);
    snprintf(q, sizeof q, "%s/sites.toml", p);
    fp[2] = fp[2] * 31 + mod_watch_file_sig(q);
    snprintf(q, sizeof q, "%s/cheats", p);
    fp[3] = mod_watch_hash(q, NULL, 1 << 12);
}
static void fingerprint_keep(Mod *m) {
    uint64_t fp[5];
    fingerprint_of(m->path, m->package, fp);
    m->fp_kinds = fp[0], m->fp_manifest = fp[1], m->fp_code = fp[2], m->fp_cheats = fp[3], m->fp_package = fp[4];
}

static int known_path(const char *path) {
    for (int i = 0; i < nmods; i++)
        if (!mods[i].hot_returning && hot_same(mods[i].path, path)) return 1;
    return 0;
}

static int hot_restarts(void) {
    int n = 0;
    for (int i = 0; i < nmods; i++)   /* (and a script mod on that waits for a confined start: modrt_needs_restart) */
        n += (mods[i].hot_restart[0] != 0 || (mods[i].id && modrt_needs_restart(mods[i].id))) && !mods[i].hot_gone;
    return n;
}

/* (under edit_lock) a mod the rescan found, at mods[i], applied as a start would have where it can be now (its switch as
   mods.json says, its files served or its script started), else waiting for the next start. back: a mod removed while
   the game runs and put back where it was, on its own row (hot_rescan), its place in the start's order kept */
static void hot_found(Mod *m, int i, int *layers, int back) {
    if (!back) m->start_index = i;
    fingerprint_keep(m);
    char id[MAX_PATH + 8];
    const ModsListMod *e = NULL;
    if (row_id(m, id, sizeof id))
        for (int k = 0; k < list.nmods && !e; k++)
            if (!strcmp(list.mods[k].id, id)) e = &list.mods[k];
    m->enabled = e ? e->enabled : !m->id;
    const char *what = "it loads at the next start";
    int applied = 0;
    if (m->id) {
        const char *version = NULL, *granted = NULL;
        for (int x = 0; e && x < e->nextra; x++) {
            if (!strcmp(e->extra[x].key, "version")) version = e->extra[x].value;
            if (!strcmp(e->extra[x].key, "granted")) granted = e->extra[x].value;
        }
        char *merged = mods_trust_granted(granted, trusted_raw(m->id, "granted"));   /* (as resolve_manifests) */
        modrt_listed(m->id, m->enabled, version, merged);
        free(merged);
        char patches[MAX_PATH + 16];
        snprintf(patches, sizeof patches, "%s\\patches", m->path);
        if (!m->package && (m->romfs || dir_exists(patches))) modrt_files(m->id);
        const int r = m->native || m->sites ? 0 : modrt_added(m->id);
        if (r == 2) applied = 1, what = "its script starts at the next frame";
        else if (r == 1 && !m->package) {
            applied = 1, what = "its files are served from their next load";
            m->start_enabled = 1, m->hot_watch = 1, *layers = 1;
            modrt_watch_content(m->path, 0);
        } else if (r < 0) what = "it cannot load (its row says why)";
    } else if (!m->exefs && !m->cheats && !m->patch_set && m->romfs && m->enabled) {
        applied = 1, what = "its files are served from their next load";
        m->start_enabled = 1, m->hot_watch = 1, *layers = 1;
        modrt_watch_content(m->path, 0);
    }
    if (applied) m->hot_added = 1;
    else if (m->enabled) m->hot_later_added = 1;
    else applied = 1;   /* (off: nothing to apply until it is turned on, which is a switch as any other) */
    /* (a mod applied as the start would have, or off: no restart asked for it. The start's key goes on as state_key's. A
       row taken back is in the start's key already, so one that waits for the next start says so: hot_restart) */
    if (back && !applied) snprintf(m->hot_restart, sizeof m->hot_restart, "it was put back in the mods folder");
    if (applied && !back) {
        for (const char *c = m->name; *c; c++) start_key = (start_key ^ (uint8_t)*c) * 0x100000001b3ull;
        const int live = m->id && modrt_live(m->id);
        start_key = (start_key ^ (uint64_t)(live ? 0x102 : m->enabled ? 0x101 : 0x100)) * 0x100000001b3ull;
    }
    hos_log("mods: %s: %s in the mods folder while the game runs: %s%s", m->name, back ? "put back" : "found",
            m->enabled ? "" : "off (mods.json does not turn it on); ", m->enabled ? what : "turn it on in the Mods tab");
    mod_text(m);
}

/* (under edit_lock) the mods folder looked at again; *layers set when a mod that serves files came or went */
static void hot_rescan(int *layers) {
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (m->system || m->hot_gone) continue;
        if (!path_exists(m->path)) {
            m->hot_gone = 1, m->hot_restart[0] = 0;
            if (m->id) modrt_gone(m->id);
            if (m->start_enabled && (m->hot_watch || m->romfs)) *layers = 1;
            hos_log("mods: %s: removed from the mods folder while the game runs: %s; it leaves the list at the next start",
                    m->name, m->id ? "stopped, its files no longer served" : "its files are no longer served");
            continue;
        }
        if (m->hot_later_added) continue;   /* (what it brings is the next start's anyway) */
        uint64_t fp[5];
        fingerprint_of(m->path, m->package, fp);
        const char *why = "";
        if (fp[4] != m->fp_package) {
            if (m->id && modrt_package_changed(m->id)) m->fp_package = fp[4];
            else why = "its package changed";
        }
        if (fp[1] != m->fp_manifest) why = "its mod.json changed";
        else if (fp[2] != m->fp_code)
            why = m->native || m->sites ? "its native code or sites changed (a build and a restart apply them)"
                                        : "its ExeFS code changed (a build and a restart apply it)";
        else if (fp[3] != m->fp_cheats) why = "its cheats changed";
        else if (fp[0] != m->fp_kinds) why = "its folders changed (a romfs, exefs, cheats, patches or native folder made or removed)";
        if (strcmp(why, m->hot_restart)) {
            snprintf(m->hot_restart, sizeof m->hot_restart, "%s", why);
            if (*why) hos_log("mods: %s: %s while the game runs: it applies at the next start", m->name, why);
        }
    }
    /* (a mod removed and put back where it was: the launcher reinstalling it. Looked at as a mod not there before, its
       manifest, grants and package read again; the loader takes it back first: modrt_can_return, its old runtime gone) */
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        m->hot_returning = m->hot_gone && !m->system && nmods < cap_mods && path_exists(m->path) &&
                           (!m->id || modrt_can_return(m->id));
    }
    const int before = nmods;
    rescanning = 1;
    find_mods(root_dir, "", 0);
    rescanning = 0;
    static int full_said;
    if (nmods == cap_mods && !full_said++)
        hos_log("mods: %d mods were found while the game runs: one more is listed at the next start", MODS_LATER);
    int back = 0;
    for (int i = before; i < nmods; i++) {   /* (a mod put back: its own row again, when it is the same mod) */
        int j = 0;
        while (j < before && !(mods[j].hot_returning && hot_same(mods[j].path, mods[i].path))) j++;
        if (j == before) continue;
        Mod *g = &mods[j];
        const Mod *n = &mods[i];
        if ((g->id == NULL) != (n->id == NULL) || (g->id && strcmp(g->id, n->id))) continue;   /* (another mod there now: a row of its own) */
        if (g->id && !modrt_returned(g->id)) continue;
        g->romfs = n->romfs, g->exefs = n->exefs, g->cheats = n->cheats, g->patch_set = n->patch_set;
        g->package = n->package, g->native = n->native, g->sites = n->sites;
        if (n->id) g->id = n->id;   /* (the same id, as the copy found now names it) */
        g->hot_gone = g->hot_later_added = g->hot_added = 0, g->hot_restart[0] = 0;
        g->hot_served = g->hot_held = g->hot_later = 0;
        g->start_enabled = 0, g->hot_watch = 0, g->hot_module = 0;   /* (what it serves is what hot_found applies now) */
        memmove(&mods[i], &mods[i + 1], sizeof *mods * (size_t)(nmods - i - 1));
        nmods--, i--;
        hot_found(g, j, layers, 1);
        back = 1;
    }
    for (int i = 0; i < nmods; i++) mods[i].hot_returning = 0;
    for (int i = before; i < nmods; i++) {   /* (a manifest id the list has already: the first counts, as at the start) */
        int dup = 0;
        for (int j = 0; j < i && !dup && mods[i].id; j++) dup = mods[j].id && !strcmp(mods[j].id, mods[i].id);
        if (!dup) continue;
        hos_log("mods: %s: found twice while the game runs (%s): the first counts", mods[i].name, mods[i].path);
        memmove(&mods[i], &mods[i + 1], sizeof *mods * (size_t)(nmods - i - 1));
        nmods--, i--;
    }
    for (int i = before; i < nmods; i++) hot_found(&mods[i], i, layers, 0);
    if (nmods != before || back) sync_tab();
}

/* (under edit_lock) mods.json read again: 1 when it changed since this run read or wrote it, and is a list */
static int hot_list(void) {
    size_t len = 0;
    const char *why = "";
    char *text = read_bytes(state_path, MODS_LIST_MAX, &len, &why);
    if (!text) return 0;
    const uint64_t h = bytes_hash(text, len);
    if (list_hash_set && h == list_hash) {   /* (this run's own write) */
        free(text);
        return 0;
    }
    list_hash = h, list_hash_set = 1;
    ModsList now;
    if (!mods_list_parse(&now, text, len, &why)) {
        hos_log("mods: %s changed while the game runs and is not a list of mods (%s): the switches stay as they are", state_path, why);
        free(text);
        return 0;
    }
    free(text);
    mods_list_free(&list);
    list = now;
    list_bad = 0;
    return 1;
}

/* (under edit_lock) the list's switches onto the mods, where they changed */
static void hot_list_apply(void) {
    int at_once = 0, later = 0;
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        char id[MAX_PATH + 8];
        if (m->hot_gone || !row_id(m, id, sizeof id)) continue;
        const ModsListMod *e = NULL;
        for (int k = 0; k < list.nmods && !e; k++)
            if (!strcmp(list.mods[k].id, id)) e = &list.mods[k];
        if (!e || e->enabled == m->enabled) continue;
        if (!e->enabled && m->required) continue;
        if (e->enabled && m->asks) {
            hos_log("mods: %s: switched on in mods.json, but its code's warning is not accepted: it stays off", m->name);
            continue;
        }
        m->enabled = e->enabled;
        const int live = m->id && modrt_live(m->id);
        if (live) modrt_switch(m->id, m->enabled), at_once++;
        else later++;
        if (m->native && m->id) modrt_native_set_enabled(m->id, m->enabled);
        hos_log("mods: %s switched %s in mods.json while the game runs (%s)", m->name, m->enabled ? "on" : "off",
                live ? "at once" : "at the next start");
    }
    sync_tab();
    if (at_once || later) hos_log("mods: mods.json changed: %d switches applied at once, %d at the next start", at_once, later);
}

/* (watch.c, the main thread at the acquire phase) what changed, once quiet */
static int hot_empty;   /* (hot_begin_empty) the start found no mod: what a start makes is made at the first one found */
static void hot_first_mods(void);
static void hot_watch_changed(int list_changed, int root, const char *const *roots, int n) {
    while (__atomic_test_and_set(&edit_lock, __ATOMIC_ACQUIRE)) {}
    if (hot_empty && root) hot_first_mods();
    const int list_new = list_changed && hot_list();
    snap_dirty = 1;   /* (version 46: the Mods tab's snapshot built again at this frame) */
    int layers = 0;
    if (root) hot_rescan(&layers);   /* (after the list: a mod the launcher named before it moved it in is switched so) */
    if (list_new) hot_list_apply();
    uint8_t *trig = (n || layers) ? (uint8_t *)calloc((size_t)nmods + 1, 1) : NULL;
    char names[512] = "";
    size_t nk = 0;
    for (int i = 0; trig && i < nmods; i++) {
        int hit = 0;
        for (int r = 0; r < n && !hit; r++) hit = mods[i].hot_watch && hot_same(mods[i].path, roots[r]);
        if (!hit) continue;
        trig[i] = 1;
        nk += (size_t)snprintf(names + nk, nk < sizeof names ? sizeof names - nk : 0, "%s%s", nk ? ", " : "", mods[i].name);
        nk = nk < sizeof names ? nk : sizeof names - 1;
    }
    if (trig) hot_layers(trig, names[0] ? names : "the mods folder's mods", layers);
    free(trig);
    __atomic_clear(&edit_lock, __ATOMIC_RELEASE);
}

/* (watch.c's thread, where no notices can be had) the mods folder's shape: as find_mods walks it, each mod's fingerprint
   and every other file's name, size and time. Only the disk is read */
static void shape_walk(const char *dir, const char *name, int depth, uint64_t *h) {
    char probe[MAX_PATH + 16];
    static const char *const marks[] = {"mod.json", "romfs", "exefs", "cheats"};
    int mod = 0;
    for (int k = 0; k < 4 && depth > 0 && !mod; k++) {
        snprintf(probe, sizeof probe, "%s\\%s", dir, marks[k]);
        mod = path_exists(probe);
    }
    if (mod) {
        uint64_t fp[5];
        fingerprint_of(dir, 0, fp);
        uint64_t e = hash_str(name);
        for (int k = 0; k < 5; k++) e = (e ^ fp[k]) * 0x100000001b3ull;
        *h += e;
        return;
    }
    if (depth >= 4) return;
    char pat[MAX_PATH + 8];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[MAX_PATH], sub_name[MAX_PATH];
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        snprintf(sub_name, sizeof sub_name, "%s%s%s", name, *name ? "/" : "", fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            *h += hash_str(sub_name) * 3;
            shape_walk(sub, sub_name, depth + 1, h);
            continue;
        }
        uint64_t e = hash_str(sub_name);
        e = (e ^ fd.nFileSizeLow) * 0x100000001b3ull;
        e = (e ^ ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime)) * 0x100000001b3ull;
        *h += e;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}
static unsigned long long hot_shape(const char *root) {
    uint64_t h = 0;
    shape_walk(root, "", 0, &h);
    return h;
}

/* (hos_mods_init with no mod: gate 5) only the watch of the mods folder and mods.json: one thread asleep in the system's
   call (a watch on the mods folder, or on the game folder for the mods folder to be made), and one load a frame at the
   acquire phase. No runtime, no table, no reader's count, nothing written, until a mod comes (hot_first_mods) */
static void hot_begin_empty(void) {
    if (!modrt_watch_on() || modrt_tests_on()) return;
    hot_empty = 1;
    modrt_watch_start(root_dir, state_path, hot_watch_changed, hot_shape);
}

/* (under edit_lock, the first rescan after an empty start) what the start would have made for mods, ready for the rescan
   to list the first ones: the arrays with their places kept, the loader's cache folder and hooks, the size table's name,
   the readers counting (romfs_counted_late: the start's table is empty), mods.json read. Once */
static void hot_first_mods(void) {
    hot_empty = 0;
    if (!mods) {
        mods = (Mod *)calloc(MODS_LATER, sizeof *mods);
        cap_mods = mods ? MODS_LATER : 0;
    }
    mods_frozen = 1;
    start_mods = nmods;   /* (0, or the system mods a start with none of the player's ran: systems_only) */
    modrt_reserve();
    modrt_cache_root(cache_dir);
    modrt_grants_hook(grants_save, grants_enable);
    modrt_control_hook(control_set);
    find_sizes();
    if (!romfs_counted_late()) hos_log("mods: the file layers cannot be rebuilt while the game runs: a mod's files wait for the next start");
    hot_list();
    read_trust();   /* (as read_state at a start with mods: the code accepted and the unsafe grants of the mods found now) */
    hos_log("mods: the mods folder changed: the first mods of this run are looked at");
}

/* (the end of hos_mods_init) the arrays kept from moving, each mod's fingerprint taken, and the watch started */
static void hot_begin(int root_there) {
    if (!mods_frozen) {
        Mod *g = (Mod *)realloc(mods, sizeof *mods * (size_t)(nmods + MODS_LATER));
        if (g) mods = g, cap_mods = nmods + MODS_LATER;
        mods_frozen = 1;
    }
    modrt_reserve();
    start_mods = nmods;
    /* (the game's test mode runs the files it started with: nothing it tests reloads under it) */
    if (!modrt_watch_on() || modrt_tests_on() || !root_there) return;
    for (int i = 0; i < nmods; i++) {
        if (!mods[i].system) fingerprint_keep(&mods[i]);
        if (mods[i].hot_watch) modrt_watch_content(mods[i].path, mods[i].hot_module);
    }
    modrt_watch_start(root_dir, state_path, hot_watch_changed, hot_shape);
}

/* (under edit_lock) the Mods tab's lines of what hot reload did for m */
static void hot_note(Mod *m) {
    size_t k = strlen(m->note);
    char *d = m->note;
    const size_t dn = sizeof m->note;
#define ADD(...) (k += (size_t)snprintf(d + k, k < dn ? dn - k : 0, __VA_ARGS__), k = k < dn ? k : dn - 1)
    if (m->hot_gone) {
        ADD("%sRemoved from the mods folder while the game runs: %s; it leaves the list at the next start.", k ? " " : "",
            m->id ? "stopped, its files no longer served" : "its files are no longer served");
        return;
    }
    if (m->hot_later_added) ADD("%sFound while the game runs: it loads at the next start.", k ? " " : "");
    else if (m->hot_added) ADD("%sFound while the game runs, and loaded.", k ? " " : "");
    if (m->hot_restart[0]) ADD("%sChanged while the game runs: %s. Restart the game to apply it.", k ? " " : "", m->hot_restart);
    if (m->hot_later) ADD("%sIts files changed: the list changed since the start, so they apply at the next start.", k ? " " : "");
    if (m->hot_served)
        ADD("%sIts files changed: %d changed path%s, applies on next load (re-enter the area; what the game has loaded keeps "
            "its old bytes until it loads it again).", k ? " " : "", m->hot_served, m->hot_served == 1 ? "" : "s");
    if (m->hot_held)
        ADD("%s%d changed path%s need%s a larger resource size table entry than the game read at the start: the old bytes stay "
            "until a restart.", k ? " " : "", m->hot_held, m->hot_held == 1 ? "" : "s", m->hot_held == 1 ? "s" : "");
#undef ADD
}
