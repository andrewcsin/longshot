/* Mods, in the layout emulators use, so RomFS mods made for them work as they are:
     <mods>/<name>/romfs/...          files that replace (or add to) the game's RomFS
     <mods>/<name>/exefs/*.ips        ExeFS patches (IPS, IPS32, IPSwitch .pchtxt) for the game's code
     <mods>/<name>/cheats/<id>.txt    Atmosphere cheats (the cheats system mod), <id> the first 8 bytes of the code's build id
   <mods> is the "mods" folder beside the executable, or HOS_MODS=<dir>. A mod may sit deeper, as emulators keep them
   (<mods>/contents/<title id>/<name>/romfs): any folder holding a romfs, exefs or cheats folder is a mod. Folders whose names
   start with '-' or '_' are left out (off).
   (hookshot) The order and the switches: the Insert menu's Mods tab, kept in mods.json beside the player's settings file (in
   the profile, else in the game folder: state_file; mods_list.h has the file's shape: "mods", an entry a mod with its
   id "local/<name>" and "enabled", in the list's order, and "cheats" for the cheats' switches). A mod the file does not name
   goes after the named ones, by name, and is on: with no file the order is the folders' names. When two mods have the same
   file, the one lower in the list wins (with no file: the one whose name sorts last, as before). A change in the menu
   applies at the next start (what the game reads is indexed at the start). The game folder's mods.json is copied into the
   profile once, as the settings are (carry_state).
   This file keeps the Insert menu's Mods page: the list, its order and its switches, and the ExeFS patches' state
   (game/game.h hos_mods_init, hos_mod_info, hos_mod_edit, hos_mods_changed). What the mods serve (the RomFS files, the
   resource size table, the button prompts' and the texts' own files) is the game side's Rust: content::layers, through
   longshot-game's hos_mods_romfs, hos_mods_file and hos_mods_dir_extras; their cheats are the cheats system mod's.
   (hookshot) ExeFS patches are applied when the game is built (builder/crates/game-files/src/patches.rs: the code is compiled ahead of time from
   the patched instructions, their data writes are in image.bin), and only a manifest mod's: the builder reads no mod in this
   layout (docs/dev/reference/mods.md, "One mod format": `Longshot.exe mod import` makes one a manifest mod). The build lists
   what it applied in exefs_patches.txt in the game folder; a patch file the list does not have with the same contents is not
   in the game, and the menu says so.
   From Skybound's loader (NotRexed/SkyboundTotk a64-kit/hos/mods.c, MIT). The list, its order and switches after
   valentderah/totk-pc-recomp runtime/mods.c (MIT, Copyright (c) 2026 Valiantsin Dzerakh; the notice is in restbl.h). */
#include "game_host.h"   /* (what the host gives the game: host/game_host.h) */
#include "mods_list.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const char *last_sep(const char *s) {   /* (a host path: '\' on Windows, '/' from host/posix) */
    const char *b = strrchr(s, '\\'), *f = strrchr(s, '/');
    return b > f ? b : f;
}
/* ---- the mods: the folders under root, in the list's order (a mod: a folder holding romfs, exefs or cheats) */
typedef struct {
    char path[HOS_PATH_CAP], name[HOS_PATH_CAP];
    int enabled, start_enabled;
    int romfs, exefs, cheats;               /* what it has */
    int exefs_files, exefs_built, exefs_waiting, exefs_other, exefs_bad;   /* its ExeFS patch files, by their state */
    char exefs_note[160];
    char detail[320], note[320];            /* the Mods tab's lines (mod_text) */
} Mod;
static Mod *mods;
static int nmods, cap_mods;
static char root_dir[HOS_PATH_CAP], state_path[HOS_PATH_CAP], cache_dir[HOS_PATH_CAP];
#define MODS_KEY_NONE 0xcbf29ce484222325ull   /* (state_key with no mods: FNV-1a's offset basis) */
/* the order and the switches at the start: state_key. With no mods folder, or none in it, hos_mods_init returns before
   it takes it, so it starts as state_key's answer for no mods: else the menu counted "the mods" as changed at every
   close and asked to restart (found on Hookshot, their pull request 3007) */
static uint64_t start_key = MODS_KEY_NONE;

static int dir_exists(const char *path) {
    const DWORD at = GetFileAttributesA(path);
    return at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
}

static void find_mods(const char *dir, const char *name, int depth) {
    char probe[HOS_PATH_CAP];
    snprintf(probe, sizeof probe, "%s\\romfs", dir);
    const int has_romfs = dir_exists(probe);
    snprintf(probe, sizeof probe, "%s\\exefs", dir);
    const int has_exefs = dir_exists(probe);
    snprintf(probe, sizeof probe, "%s\\cheats", dir);
    const int has_cheats = dir_exists(probe);
    if ((has_romfs || has_exefs || has_cheats) && depth > 0) {
        if (nmods == cap_mods) mods = (Mod *)realloc(mods, sizeof *mods * (size_t)(cap_mods = cap_mods ? cap_mods * 2 : 16));
        Mod *m = &mods[nmods++];
        memset(m, 0, sizeof *m);
        snprintf(m->path, sizeof m->path, "%s", dir);
        snprintf(m->name, sizeof m->name, "%s", name);
        m->romfs = has_romfs, m->exefs = has_exefs, m->cheats = has_cheats;
        m->enabled = 1;
        return;
    }
    if (depth >= 4) return;
    char pat[HOS_PATH_CAP];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        if (fd.cFileName[0] == '-' || fd.cFileName[0] == '_') {
            hos_log("mods: %s\\%s is off (its name starts with %c)", dir, fd.cFileName, fd.cFileName[0]);
            continue;
        }
        char sub[HOS_PATH_CAP], sub_name[HOS_PATH_CAP];
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        snprintf(sub_name, sizeof sub_name, "%s%s%s", name, *name ? "/" : "", fd.cFileName);
        find_mods(sub, sub_name, depth + 1);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}
static int mod_cmp(const void *a, const void *b) { return _stricmp(((const Mod *)a)->name, ((const Mod *)b)->name); }

/* ---- mods.json: the order and the switches (and the cheats', kept as the file has them). mods_list.h reads and writes its text */
static ModsList list;   /* the file as last read or written: every entry, those of mods that are not there too, and what else it holds */
typedef struct { char *name; int enabled; } Synced;
static Synced *synced;   /* the Mods tab's order and switches when the list was last read or written: what differs is this run's change */
static int nsynced;
static int list_bad, unsaved;           /* mods.json is not a list; the last change could not be written: the Mods tab says so (mod_text) */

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
   (a launcher reading it, a scanner) stops the move on Windows for a moment: tried again for about a tenth of a second */
static int write_file(const char *path, const char *text, size_t len) {
    char tmp[HOS_PATH_CAP + 8];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    const int written = fwrite(text, 1, len, f) == len, closed = fclose(f) == 0;
    for (int i = 0; written && closed && i < 8; i++) {
        if (i) Sleep(15);
        if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return 1;
    }
    remove(tmp);
    return 0;
}

/* Where mods.json is: beside the player's settings file (host/options_path.c chose it: the profile's, the same for every
   build it plays), and in the game folder when the settings are there (no profile) or nowhere. One rule for both files: an
   update into a new folder keeps the list */
static void state_file(const char *game_dir) {
    const char *options = hos_options_file(), *sep = options[0] ? last_sep(options) : NULL;
    const int n = sep ? snprintf(state_path, sizeof state_path, "%.*smods.json", (int)(sep + 1 - options), options) : -1;
    if (n < 0 || n >= (int)sizeof state_path) snprintf(state_path, sizeof state_path, "%smods.json", game_dir);
}

/* The game folder's list into the profile, once: a player who started the game by itself and plays a profile now keeps their order and switches, as they keep their settings (host/options_path.c hos_options_carry, and by its
   rules: when the profile has no list, a copy that leaves the game folder's file as it is, which is the list again when the
   game is started without a profile). Only a file that is a list is carried */
static void carry_state(const char *game_dir) {
    const char *why = "";
    char beside[HOS_PATH_CAP];
    snprintf(beside, sizeof beside, "%smods.json", game_dir);
    if (same_path(beside, state_path) || path_exists(state_path) || !path_exists(beside)) return;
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
        } else {   /* (a profile that cannot be written: this run reads and keeps the game folder's, as the settings do) */
            hos_log("mods: %s could not be copied to %s: this run keeps the game folder's", beside, state_path);
            snprintf(state_path, sizeof state_path, "%s", beside);
        }
    }
    free(text);
}

/* A mod's id in mods.json: "local/" and its path under the mods folder, until mods have manifests. The game's file names
   are UTF-8 (on Windows by the exe's manifest: builder/crates/build-compile/src/generated/res.rs), which is what the file holds. 0 (out "") for a name
   that is not (bytes of a Linux folder's name; a name outside ASCII on a Windows from before the manifest's code page):
   that mod is never named in the file, so it is on and after the named ones. An id is the folder's name exactly as the disk
   has it: compared byte for byte, here and in the build, on every system */
static int mod_id(const char *name, char *out, size_t cap) {
    if (mods_list_utf8(name) && snprintf(out, cap, "local/%s", name) < (int)cap) return 1;
    out[0] = 0;
    return 0;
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

/* the list in the file's order (the named first, the rest by name, on), the switches as it says */
static void read_state(void) {
    qsort(mods, (size_t)nmods, sizeof *mods, mod_cmp);
    const int there = path_exists(state_path);
    size_t len = 0;
    const char *why = "";
    char *text = there ? read_bytes(state_path, MODS_LIST_MAX, &len, &why) : NULL;
    if (text && mods_list_parse(&list, text, len, &why)) {
        hos_log("mods: the list (the order and the switches) is %s", state_path);
    } else if (there) {
        /* (not a list: nothing of it is used, and it is not written over here. write_state keeps it aside first) */
        list_bad = 1;
        hos_log("mods: %s is not a list of mods (%s): every mod is on, in the order of the folders' names, until the Mods tab "
                "changes something, which keeps this file as mods.json.bad and writes a new one", state_path, why);
    } else {
        hos_log("mods: no list yet (%s): every mod is on, in the order of the folders' names", state_path);
    }
    free(text);
    char (*ids)[HOS_PATH_CAP + 8] = malloc(sizeof *ids * (size_t)(nmods + 1));
    for (int i = 0; ids && i < nmods; i++)
        if (!mod_id(mods[i].name, ids[i], sizeof ids[i]))
            hos_log("mods: %s: mods.json cannot name this folder (its name is not UTF-8 text), so the mod is on, after the named "
                    "ones, at every start", mods[i].name);
    int placed = 0;
    for (int e = 0; ids && e < list.nmods; e++)   /* (an id twice: its first entry counts, the mod is placed by then) */
        for (int i = placed; i < nmods; i++) {
            if (!ids[i][0] || strcmp(ids[i], list.mods[e].id)) continue;
            Mod m = mods[i];
            char id[HOS_PATH_CAP + 8];
            memcpy(id, ids[i], sizeof id);
            memmove(&mods[placed + 1], &mods[placed], sizeof *mods * (size_t)(i - placed));
            memmove(&ids[placed + 1], &ids[placed], sizeof *ids * (size_t)(i - placed));
            m.enabled = list.mods[e].enabled;
            memcpy(ids[placed], id, sizeof id);
            mods[placed++] = m;
            break;
        }
    free(ids);
    sync_tab();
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
static int write_state(void) {
    if (!state_path[0]) return 0;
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
            char bad[HOS_PATH_CAP + 8];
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
    char (*ids)[HOS_PATH_CAP + 8] = malloc(sizeof *ids * (size_t)(nmods + 1));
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
        if (!mod_id(mods[i].name, ids[i], sizeof ids[i])) continue;
        for (int e = 0; e < old && entry[i] < 0; e++)
            if (owner[e] < 0 && !strcmp(list.mods[e].id, ids[i])) entry[i] = e, owner[e] = i;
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
    size_t len = 0;
    char *text = mods_list_write(&list, &len);
    if (text && len >= MODS_LIST_MAX) {   /* (written a line a mod, a file near the limit grows past it: never a file nobody reads) */
        hos_log("mods: %s would be %zu bytes, too large to be read again: left as it is, the change is not saved", state_path, len);
        free(text);
        unsaved = 1;
        return 0;
    }
    const int ok = text && write_file(state_path, text, len);
    free(text);
    if (ok) {
        sync_tab();
        list_bad = unsaved = 0;
        return 1;
    }
    hos_log("mods: cannot write %s: the change is kept and written at the next one", state_path);
    unsaved = 1;
    return 0;
}

/* the order and the switches as one number: what the menu compares with the start's */
static uint64_t state_key(void) {
    uint64_t h = MODS_KEY_NONE;
    for (int i = 0; i < nmods; i++) {
        for (const char *p = mods[i].name; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001b3ull;
        h = (h ^ (uint64_t)(mods[i].enabled ? 0x101 : 0x100)) * 0x100000001b3ull;
    }
    return h;
}

/* ---- ExeFS patches: what the build applied (exefs_patches.txt, builder/crates/game-files/src/patches.rs) against the files there now */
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
static int ends_ci(const char *s, const char *tail) {
    const size_t n = strlen(s), t = strlen(tail);
    return n >= t && !_stricmp(s + n - t, tail);
}

/* each ExeFS patch file of each mod against the build's list: applied (code, data), another game version's, unusable, or
   waiting for the next build; and the files the build applied that are no longer there as they were */
static void exefs_status(const char *game_dir) {
    char list_path[HOS_PATH_CAP];
    snprintf(list_path, sizeof list_path, "%sexefs_patches.txt", game_dir);
    char *built = read_text(list_path);
    int stale = 0;
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->exefs) continue;
        char pat[HOS_PATH_CAP];
        snprintf(pat, sizeof pat, "%s\\exefs\\*", m->path);
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(pat, &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !(ends_ci(fd.cFileName, ".ips") || ends_ci(fd.cFileName, ".pchtxt")))
                continue;
            char path[HOS_PATH_CAP], want[HOS_PATH_CAP + 64];
            snprintf(path, sizeof path, "%s/exefs/%s", m->path, fd.cFileName);
            for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
            int ok;
            const uint32_t h = fnv32_file(path, &ok);
            if (!ok) continue;
            m->exefs_files++;
            snprintf(want, sizeof want, "%s\t%s\t%08x\t", m->name, fd.cFileName, h);
            const char *line = built ? strstr(built, want) : NULL;
            while (line && line != built && line[-1] != '\n') line = strstr(line + 1, want);
            const char *kind = line ? line + strlen(want) : "";
            if (!line) {
                m->exefs_waiting++;
            } else if (!strncmp(kind, "code", 4) || !strncmp(kind, "data", 4)) {
                m->exefs_built++;
                if (!m->enabled) stale++;
            } else if (!strncmp(kind, "other", 5)) {
                m->exefs_other++;
            } else if (!strncmp(kind, "empty", 5)) {
                m->exefs_built++;
            } else {
                m->exefs_bad++;
                const char *tab = strchr(kind, '\t'), *end = tab ? strchr(tab + 1, '\n') : NULL;
                if (tab && !m->exefs_note[0])
                    snprintf(m->exefs_note, sizeof m->exefs_note, "%.*s", (int)(end ? end - tab - 1 : (long)strlen(tab + 1)), tab + 1);
            }
            hos_log("mods: %s: ExeFS %s: %s", m->name, fd.cFileName, !line ? m->enabled ? "not in the game yet: it is applied when the game is built again" : "not applied: its mod is off"
                    : !strncmp(kind, "code", 4) || !strncmp(kind, "data", 4) ? "built into the game"
                    : !strncmp(kind, "other", 5) ? "for another game version: not used"
                    : !strncmp(kind, "empty", 5) ? "changes nothing in this version" : "cannot be applied");
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    if (built) {   /* (applied files whose mod is gone or off: their code stays in the game until it is built again) */
        for (const char *line = built; *line;) {
            const char *end = strchr(line, '\n');
            const size_t len = end ? (size_t)(end - line) : strlen(line);
            const char *tab = memchr(line, '\t', len);
            if (tab && line[0] != '#') {
                const char *kind = line;
                for (int t = 0; t < 3 && kind; t++) kind = memchr(kind, '\t', len - (size_t)(kind - line)), kind = kind ? kind + 1 : NULL;
                int found = 0;
                for (int i = 0; i < nmods && !found; i++)
                    found = strlen(mods[i].name) == (size_t)(tab - line) && !strncmp(mods[i].name, line, (size_t)(tab - line));
                if (!found && kind && (!strncmp(kind, "code", 4) || !strncmp(kind, "data", 4))) stale++;
            }
            line = end ? end + 1 : line + len;
        }
        if (stale)
            hos_log("mods: %d ExeFS patch files built into the game belong to mods that are off or gone: they stay in it until it is "
                    "built again", stale);
    }
    free(built);
}

static void mod_text(Mod *m);

/* hos_main.c, once the image is loaded (image_path: unused; ExeFS patches are applied when the game is built) */
void hos_mods_init(const char *image_path) {
    (void)image_path;
    char game_dir[HOS_PATH_CAP];
    hos_game_path_a(game_dir, sizeof game_dir);
    char *slash = (char *)last_sep(game_dir);
    if (!slash) return;
    slash[1] = 0;
    if (getenv("HOS_MODS")) snprintf(root_dir, sizeof root_dir, "%s", getenv("HOS_MODS"));
    else snprintf(root_dir, sizeof root_dir, "%smods", game_dir);
    state_file(game_dir);
    snprintf(cache_dir, sizeof cache_dir, "%smodcache/", game_dir);
    carry_state(game_dir);
    if (GetFileAttributesA(root_dir) == INVALID_FILE_ATTRIBUTES) return;
    find_mods(root_dir, "", 0);
    if (!nmods) {
        hos_log("mods: none in %s (a mod: <name>\\romfs, <name>\\exefs or <name>\\cheats)", root_dir);
        return;
    }
    read_state();
    for (int i = 0; i < nmods; i++) mods[i].start_enabled = mods[i].enabled;
    start_key = state_key();
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        if (!m->enabled) {
            hos_log("mods: %s: off (the Mods tab)", m->name);
            continue;
        }
        hos_log("mods: %s: on%s%s%s", m->name, m->romfs ? ", RomFS files" : "", m->exefs ? ", ExeFS patches" : "",
                m->cheats ? ", cheats" : "");
    }
    exefs_status(game_dir);
    for (int i = 0; i < nmods; i++) mod_text(&mods[i]);
    hos_log("mods: %d mods from %s (what they serve: the game side's RomFS layers)", nmods, root_dir);
}

/* ---- the Mods tab (gpu/vk/vk_menu.cpp through host/rx_backend.c) */

/* the tab's two lines of a mod: what it has, and what of it is not used (and why) */
static void mod_text(Mod *m) {
    size_t k = 0;
    char *d = m->detail;
    const size_t dn = sizeof m->detail;
#define ADD(...) (k += (size_t)snprintf(d + k, k < dn ? dn - k : 0, __VA_ARGS__), k = k < dn ? k : dn - 1)
    if (m->romfs) ADD("RomFS files. ");
    if (m->exefs_files) ADD("ExeFS: %d patch file%s%s. ", m->exefs_files, m->exefs_files == 1 ? "" : "s",
                            m->exefs_built ? (m->exefs_built == m->exefs_files ? ", built into the game" : ", some built into the game") : "");
    else if (m->exefs) ADD("ExeFS: no patch files (.ips, .pchtxt). ");
    if (m->cheats) ADD("Cheats (the Cheats page). ");
    if (k && d[k - 1] == ' ') d[--k] = 0;
    if (!k) ADD("Nothing Longshot uses.");
    k = 0, d = m->note;
    if (m->exefs_waiting && !m->enabled)   /* (the build leaves out the patches of a mod that is off) */
        ADD("Its ExeFS patches are not applied while it is off. ");
    else if (m->exefs_waiting)
        ADD("%d ExeFS patch file%s %s not in the game yet: build the game again (Longshot Builder) to apply %s. ", m->exefs_waiting,
            m->exefs_waiting == 1 ? "" : "s", m->exefs_waiting == 1 ? "is" : "are", m->exefs_waiting == 1 ? "it" : "them");
    if (m->exefs_built && !m->enabled)
        ADD("Its ExeFS patches stay in the game until it is built again. ");
    if (m->exefs_other) ADD("%d ExeFS patch file%s for another game version. ", m->exefs_other, m->exefs_other == 1 ? " is" : "s are");
    if (m->exefs_bad) ADD("ExeFS: %s. ", m->exefs_note[0] ? m->exefs_note : "a patch file cannot be applied");
    if (k && d[k - 1] == ' ') d[--k] = 0;
#undef ADD
}

/* mod i (the list's order): its name, its two lines, whether it is on; 0 past the end */
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled) {
    if (i < 0 || i >= nmods) return 0;
    mods[i].note[0] = 0;   /* (mod_text leaves a note that has nothing to say any more as it was) */
    mod_text(&mods[i]);
    list_note(&mods[i]);
    *name = mods[i].name, *detail = mods[i].detail, *note = mods[i].note, *enabled = mods[i].enabled;
    return 1;
}

/* the menu's change of mod i: op 0 off, 1 on, 2 up a place, 3 down a place; kept in mods.json at once, applied at the next
   start */
void hos_mod_edit(int i, int op) {
    if (i < 0 || i >= nmods) return;
    if (op == 0 || op == 1) {
        if (mods[i].enabled == op) return;
        mods[i].enabled = op;
        hos_log("mods: %s switched %s (at the next start)", mods[i].name, op ? "on" : "off");
    } else {
        const int j = op == 2 ? i - 1 : i + 1;
        if (j < 0 || j >= nmods) return;
        const Mod t = mods[i];
        mods[i] = mods[j], mods[j] = t;
        hos_log("mods: %s moved %s (at the next start)", mods[j].name, op == 2 ? "up" : "down");
    }
    write_state();
}

/* 0 while the order and the switches are the start's, else a number for them (the menu's restart question) */
uint64_t hos_mods_changed(void) {
    const uint64_t k = state_key();
    return k == start_key ? 0 : k | 1;
}
