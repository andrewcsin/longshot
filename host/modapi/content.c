/* (longshot) The content stage (Modding API spec 6.2, milestone M5 piece 6): a mod's content module (mod.json's "content"),
   run once while the game starts, before the game opens its first file, in a runtime of its own (context content: no
   game, no frames, no events; only longshot, longshot/log and longshot/content). Its calls declare what the mod adds
   (host/mod_content.h); the host makes typed patches, pack specs and the mod's own asset files of them, which host/mods.c
   serves through the RomFS layers as the mod's (host/romfs_merge.c builds the new packs). Cached by content in the game
   folder's modcache/content/:

     plans/<key>.json  the declarations (plan.json), by the content hash of the mod's script files and mod.json, and its
                       other files' paths, sizes and times of writing (its data, which a JSON module or longshot/files
                       reads): a start with the same files runs no script
     <key>/            the outputs, by the plan, the game's files they name and the mod's asset files (size, last write):
                       a start with the same ones writes nothing

   A new actor's skin (content.actor's "skin") is made in the merged-file step, once its pack is (host/romfs_merge.c, by the
   makers this stage gives it: host/mod_assets.h), from the copied actor's model as the player's game has it.

   With no mod that has a content module, nothing here runs (gate 5). assets/modding/docs/content.md is the author's guide;
   docs/dev/reference/content.md says what the game defines and what a game run has to confirm. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "modrt.h"
#include "modrt_internal.h"
#include "bntx_write.h"
#include "mod_assets.h"
#include "mod_content.h"
#include "mod_ainb_add.h"
#include "mod_manifest.h"
#include "modcache.h"
#include "png_decode.h"
#include "restbl.h"
#include "romfs_merge.h"
#include "game/ocarina.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (host/posix's on Linux: the folder walk, the folders made and moved) */

int modrt_content_ready(const char *id, char *root, size_t cap, const ModManifest **man, lsapi_perm_bits *grants, int again);   /* loader.c */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */

#define PLAN_FILES 512                 /* script files a mod's plan key reads */
#define SCRIPT_MAX ((size_t)8 << 20)   /* (MODRT_MODULE_MAX) */
#define ASSET_MAX ((size_t)64 << 20)   /* a model or texture file the stage copies */

/* ---- the running content module's declarations (one at a time: the stage runs on the start's thread) ---- */
static ModContent *running;
static char result[MOD_CONTENT_NAME];

static lsapi_status declare(lsapi_ctx *ctx, const char *kind, lsapi_json def, lsapi_str *out) {
    char why[300];
    if (!running) {
        modrt_message(ctx, "content.%s(): the content stage is over", kind);
        return LSAPI_E_CONTEXT;
    }
    if (!mod_content_declare(running, kind, def.ptr, def.len, result, sizeof result, why, sizeof why)) {
        modrt_message(ctx, "content.%s(): %s", kind, why);
        return LSAPI_E_ARGUMENT;
    }
    *out = (lsapi_str){result, strlen(result)};
    return LSAPI_OK;
}
lsapi_status lsapi_impl_content_item(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "item", def, out); }
lsapi_status lsapi_impl_content_actor(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "actor", def, out); }
lsapi_status lsapi_impl_content_model(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "model", def, out); }
lsapi_status lsapi_impl_content_place(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "place", def, out); }
lsapi_status lsapi_impl_content_text(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "text", def, out); }
lsapi_status lsapi_impl_content_flag(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "flag", def, out); }
lsapi_status lsapi_impl_content_change(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "change", def, out); }
lsapi_status lsapi_impl_content_tree(lsapi_ctx *ctx, lsapi_json def, lsapi_str *out) { return declare(ctx, "tree", def, out); }

/* ---- the names the runtime knows: every mod's declarations, for items.grant("owner/name:id") and actors.list ---- */
typedef struct { char *mod; ModContent *c; } Added;
static Added *added;
static int nadded;

/* the flags the mods' declarations bind (mod_content_bind), told to the game's side, which sets them as the game knows the
   fact (host/game/ocarina.h): every mod with content, once its stage ran; again at a dev rebuild */
static void publish_binds(void) {
    uint32_t h[GAME_OCARINA_BINDS];
    int n = 0;
    for (int a = 0; a < nadded; a++)
        for (int i = 0; i < mod_content_count(added[a].c) && n < GAME_OCARINA_BINDS; i++) {
            const char *bind = mod_content_bind(added[a].c, i), *name = NULL;
            if (bind && !strcmp(bind, MOD_CONTENT_BIND_SUNG) && mod_content_entry(added[a].c, i, NULL, NULL, &name))
                h[n++] = modrt_game_flag_hash(name, strlen(name));
        }
    game_ocarina_binds(h, n);
}

int modrt_content_resolve(const char *caller, const char *ref, size_t len, char *out, size_t cap) {
    const char *colon = memchr(ref, ':', len);
    if (!colon) return 0;
    char mod[160], id[MOD_CONTENT_ID + 1];
    const size_t ml = (size_t)(colon - ref), il = len - ml - 1;
    if (ml >= sizeof mod || !il || il > MOD_CONTENT_ID) return 0;
    memcpy(id, colon + 1, il), id[il] = 0;
    if (ml) memcpy(mod, ref, ml), mod[ml] = 0;
    else snprintf(mod, sizeof mod, "%s", caller ? caller : "");   /* (":id": the caller's own) */
    for (int a = 0; a < nadded; a++) {
        if (strcmp(added[a].mod, mod)) continue;
        for (int i = 0; i < mod_content_count(added[a].c); i++) {
            const char *kind, *did, *name;
            mod_content_entry(added[a].c, i, &kind, &did, &name);
            if ((!strcmp(kind, "item") || !strcmp(kind, "actor")) && !strcmp(did, id)) return snprintf(out, cap, "%s", name) < (int)cap;
        }
    }
    return 0;
}

int modrt_content_scripts(const char *mod, int i, const char **type, const char **script) {
    for (int a = 0; a < nadded && mod; a++) {
        if (strcmp(added[a].mod, mod)) continue;
        for (int d = 0; d < mod_content_count(added[a].c); d++) {
            const char *name = NULL;
            mod_content_entry(added[a].c, d, NULL, NULL, &name);
            for (int k = 0;; k++) {
                const char *s = mod_content_script(added[a].c, d, k);
                if (!s) break;
                if (!i--) return *type = name, *script = s, 1;
            }
        }
    }
    return 0;
}

/* ---- files ---- */
static uint64_t mix(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t mix_str(uint64_t h, const char *s) { return mix(h, s, strlen(s) + 1); }

static int make_dir(const char *p) { return CreateDirectoryA(p, NULL) || GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }
static int make_dirs(const char *path) {   /* every folder of path above its last part */
    char p[1024];
    if (snprintf(p, sizeof p, "%s", path) >= (int)sizeof p) return 0;
    int ok = 1;
    for (char *q = p + 1; *q; q++)
        if (*q == '/' || *q == '\\') {
            const char c = *q;
            *q = 0;
            /* (only the last folder must be there: under the sandbox's AppContainer an ancestor of the game folder, such
               as the user's own folders, is neither made nor read, so its check fails though it is there) */
            ok = make_dir(p);
            *q = c;
        }
    return ok;
}
static char *read_all(const char *path, size_t max, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        const long size = ftell(f);
        if (size >= 0 && (size_t)size <= max && !fseek(f, 0, SEEK_SET) && (b = (char *)malloc((size_t)size + 1)) != NULL) {
            if (fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
            else b[size] = 0, *n = (size_t)size;
        }
    }
    fclose(f);
    return b;
}
static int write_all(const char *path, const void *data, size_t n) {
    if (!make_dirs(path)) return 0;
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
static void remove_tree(const char *dir, int depth) {
    char pat[1100];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = depth < 8 ? FindFirstFileA(pat, &fd) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char sub[1100];
            snprintf(sub, sizeof sub, "%s/%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(sub, depth + 1);
            else DeleteFileA(sub);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

/* the mod's script files (.js, .mjs, and the TypeScript the game compiles: .ts, .tsx, .mts) and mod.json, by their paths in
   its folder, sorted: the plan's key; and every other file of it by its path, size and time of writing (others, a sum in
   any order): the data its content module may read (a JSON module, longshot/files), so a changed one runs it again */
typedef struct { char **v; int n; uint64_t others; } Names;
static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void walk(const char *root, const char *rel, int depth, Names *out) {
    char pat[1100];
    snprintf(pat, sizeof pat, "%s%s%s/*", root, *rel ? "/" : "", rel);
    WIN32_FIND_DATAA fd;
    HANDLE h = depth < 8 ? FindFirstFileA(pat, &fd) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.' || out->n >= PLAN_FILES) continue;
        if (!depth && (!strcmp(fd.cFileName, "node_modules") || !strcmp(fd.cFileName, "romfs") || !strcmp(fd.cFileName, "patches")))
            continue;
        char sub[600];
        if (snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof sub) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(root, sub, depth + 1, out);
            continue;
        }
        const size_t n = strlen(sub);
        if (!((n > 3 && !strcmp(sub + n - 3, ".js")) || (n > 4 && !strcmp(sub + n - 4, ".mjs")) || modrt_ts_is(sub) ||
              !strcmp(sub, "mod.json"))) {
            const uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
            const uint64_t at = (uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime;
            out->others += mix(mix(mix_str(0xcbf29ce484222325ull, sub), &size, sizeof size), &at, sizeof at);
        } else {
            char **g = (char **)realloc(out->v, sizeof *g * (size_t)(out->n + 1));
            if (!g) continue;
            out->v = g;
            if ((g[out->n] = strdup(sub)) != NULL) out->n++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

int modrt_setting_value(const char *mod, const char *setting, char **json);   /* settings.c */

/* the plan's key: the mod's script files and mod.json, and the values of its settings marked restart (the content
   module may read them: a change of one runs it again at the next start) */
static uint64_t plan_key(const char *id, const char *root, const ModManifest *man) {
    uint64_t h = mix_str(0xcbf29ce484222325ull, "longshot content plan 1");
    h = mix_str(mix_str(h, LSAPI_VERSION), "content " "1");
    for (int i = 0; man && i < man->nsettings; i++) {
        if (!man->settings[i].restart) continue;
        char *v = NULL;
        h = mix_str(h, man->settings[i].id);
        h = modrt_setting_value(id, man->settings[i].id, &v) > 0 && v ? mix_str(h, v) : mix_str(h, "(none)");
        free(v);
    }
    Names names = {NULL, 0, 0};
    walk(root, "", 0, &names);
    h = mix(h, &names.others, sizeof names.others);
    if (names.n) qsort(names.v, (size_t)names.n, sizeof *names.v, name_cmp);
    for (int i = 0; i < names.n; i++) {
        size_t n = 0;
        char why[160];
        char *b = modrt_read_file(root, names.v[i], SCRIPT_MAX, &n, why, sizeof why);
        h = mix_str(h, names.v[i]);
        h = b ? mix(h, b, n) : mix_str(h, "(unreadable)");
        free(b), free(names.v[i]);
    }
    free(names.v);
    return h;
}

/* ---- the game's files the outputs name ---- */
typedef struct { char mals[32][96]; const char *ptr[32]; int nmals; char tables[3][128], flags[128]; } Facts;
static int ends(const char *s, const char *t) {
    const size_t n = strlen(s), k = strlen(t);
    return n >= k && !strcmp(s + n - k, t);
}
static void facts_of(const char *romfs, Facts *f) {
    memset(f, 0, sizeof *f);
    char pat[1100];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/Mals/*", romfs);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do
            if (f->nmals < 32 && ends(fd.cFileName, ".sarc.zs") && strlen(fd.cFileName) < 80)
                snprintf(f->mals[f->nmals++], sizeof f->mals[0], "Mals/%s", fd.cFileName);
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    qsort(f->mals, (size_t)f->nmals, sizeof f->mals[0], (int (*)(const void *, const void *))strcmp);
    for (int i = 0; i < f->nmals; i++) f->ptr[i] = f->mals[i];
    static const char *const prefix[3] = {"ActorInfo.Product.", "GameActorInfo.Product.", "PouchActorInfo.Product."};
    snprintf(pat, sizeof pat, "%s/RSDB/*", romfs);
    if ((h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do
            for (int t = 0; t < 3; t++)
                if (!strncmp(fd.cFileName, prefix[t], strlen(prefix[t])) && ends(fd.cFileName, ".rstbl.byml.zs") &&
                    strlen(fd.cFileName) < 100 && (!f->tables[t][0] || strcmp(f->tables[t] + 5, fd.cFileName) < 0))
                    snprintf(f->tables[t], sizeof f->tables[0], "RSDB/%s", fd.cFileName);   /* (one a table: the last by name) */
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    snprintf(pat, sizeof pat, "%s/GameData/*", romfs);   /* (the flag list: the last by name, as a table) */
    if ((h = FindFirstFileA(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do
            if (!strncmp(fd.cFileName, "GameDataList.Product.", 21) && ends(fd.cFileName, ".byml.zs") && strlen(fd.cFileName) < 100 &&
                (!f->flags[0] || strcmp(f->flags + 9, fd.cFileName) < 0))
                snprintf(f->flags, sizeof f->flags, "GameData/%s", fd.cFileName);
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

/* ---- the game's behaviour-tree schema (host/mod_ainb_add.h), made the first time a mod's tree adds nodes ---- */
typedef struct { char rel[200]; uint64_t size, stamp; } RomFile;
typedef struct { RomFile *v; int n, cap; } RomFiles;
static int romfile_cmp(const void *a, const void *b) { return strcmp(((const RomFile *)a)->rel, ((const RomFile *)b)->rel); }
/* the RomFS's packs (Pack/, Pack/Actor/...) and its loose trees and NodeDefinition files (AI/, Logic/, Sequence/) */
static void rom_walk(const char *romfs, const char *rel, int depth, RomFiles *out) {
    char pat[1100];
    snprintf(pat, sizeof pat, "%s/%s/*", romfs, rel);
    WIN32_FIND_DATAA fd;
    HANDLE h = depth < 4 ? FindFirstFileA(pat, &fd) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[200];
        if (snprintf(sub, sizeof sub, "%s/%s", rel, fd.cFileName) >= (int)sizeof sub) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            rom_walk(romfs, sub, depth + 1, out);
            continue;
        }
        if (!ends(sub, ".pack.zs") && !ends(sub, ".ainb") && !ends(sub, ".aidefn.byml.zs")) continue;
        if (out->n == out->cap) {
            const int cap = out->cap ? out->cap * 2 : 1024;
            RomFile *g = (RomFile *)realloc(out->v, sizeof *g * (size_t)cap);
            if (!g) break;
            out->v = g, out->cap = cap;
        }
        RomFile *f = &out->v[out->n++];
        snprintf(f->rel, sizeof f->rel, "%s", sub);
        f->size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        memcpy(&f->stamp, &fd.ftLastWriteTime, sizeof f->stamp < sizeof fd.ftLastWriteTime ? sizeof f->stamp : sizeof fd.ftLastWriteTime);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
static void schema_member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    if (ends(name, ".ainb")) mod_ainb_schema_tree((ModAinbSchemaBuild *)ctx, name, data, size);
}
static int schema_checked;
/* modcache/ainb-schema.txt made from romfs when it is not there, or was made of other files (its key: every file it reads,
   by its path, size and last write) */
static void ainb_schema(const char *romfs) {
    if (schema_checked++ || !romfs || !*romfs) return;
    const int64_t t0 = hos_now_ns();
    RomFiles fs = {NULL, 0, 0};
    static const char *const tops[] = {"Pack", "AI", "Logic", "Sequence"};
    for (int t = 0; t < 4; t++) rom_walk(romfs, tops[t], 0, &fs);
    if (fs.n) qsort(fs.v, (size_t)fs.n, sizeof *fs.v, romfile_cmp);
    uint64_t key = mix_str(0xcbf29ce484222325ull, "longshot ainb schema 1");
    for (int i = 0; i < fs.n; i++) key = mix(mix(mix_str(key, fs.v[i].rel), &fs.v[i].size, 8), &fs.v[i].stamp, 8);
    char path[1100], keyline[40], tmp[1200];
    snprintf(keyline, sizeof keyline, "%016llx", (unsigned long long)key);
    if (!modcache_path(MOD_AINB_SCHEMA_FILE, path, sizeof path, 1)) {
        free(fs.v);
        return;
    }
    size_t on = 0;
    char *old = read_all(path, (size_t)64 << 20, &on), want[64];
    snprintf(want, sizeof want, "longshot ainb schema 1\nkey %s\n", keyline);
    const int fresh = old && on >= strlen(want) && !strncmp(old, want, strlen(want));
    free(old);
    if (fresh || !fs.n) {
        if (!fs.n) hos_log_at(MODRT_LOG_WARN, "mods: content: the RomFS has no behaviour trees to make the tree schema of: new nodes are refused");
        free(fs.v);
        return;
    }
    ModAinbSchemaBuild *b = mod_ainb_schema_begin();
    int defs = 0, packs = 0;
    char cat[32], last_def[3][200] = {"", "", ""};
    for (int i = 0; b && i < fs.n; i++) {   /* (each category's NodeDefinition: its last by name) */
        const char *r = fs.v[i].rel;
        for (int t = 1; t < 4; t++)
            if (!strncmp(r, tops[t], strlen(tops[t])) && !strncmp(r + strlen(tops[t]), "/NodeDefinition/", 16) && ends(r, ".aidefn.byml.zs"))
                snprintf(last_def[t - 1], sizeof last_def[0], "%s", r);
    }
    for (int t = 0; b && t < 3; t++) {
        if (!last_def[t][0]) continue;
        size_t n = 0;
        snprintf(tmp, sizeof tmp, "%s/%s", romfs, last_def[t]);
        uint8_t *d = hos_zs_read(tmp, &n, (size_t)64 << 20);
        snprintf(cat, sizeof cat, "%s", tops[t + 1]);
        defs += d && mod_ainb_schema_definitions(b, cat, d, n);
        free(d);
    }
    for (int i = 0; b && i < fs.n; i++) {
        const char *r = fs.v[i].rel;
        snprintf(tmp, sizeof tmp, "%s/%s", romfs, r);
        size_t n = 0;
        if (ends(r, ".ainb")) {
            char *d = read_all(tmp, (size_t)16 << 20, &n);
            if (d) mod_ainb_schema_tree(b, NULL, (const uint8_t *)d, n);
            free(d);
        } else if (ends(r, ".pack.zs")) {
            uint8_t *d = hos_zs_read(tmp, &n, (size_t)256 << 20);
            if (d && restbl_sarc_each(d, n, schema_member, b)) packs++;
            free(d);
        }
    }
    int trees = 0, unread = 0;
    if (b) mod_ainb_schema_counts(b, &trees, &unread);
    size_t sn = 0;
    char *text = b ? mod_ainb_schema_end(b, keyline, &sn) : NULL;
    snprintf(tmp, sizeof tmp, "%s.new", path);
    if (text && write_all(tmp, text, sn) && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING))
        hos_log_at(MODRT_LOG_INFO, "mods: content: the game's tree schema made (modcache/%s): %d NodeDefinition files, %d trees "
                   "(%d of %d packs; %d not read), %.1f ms", MOD_AINB_SCHEMA_FILE, defs, trees, packs, fs.n, unread,
                   (double)(hos_now_ns() - t0) / 1e6);
    else
        DeleteFileA(tmp), hos_log_at(MODRT_LOG_WARN, "mods: content: the game's tree schema cannot be made: new nodes are refused");
    free(text);
    free(fs.v);
}

/* ---- the outputs written ---- */
int hos_zs_write(const char *path, const uint8_t *data, size_t n);   /* zs.c */
/* a model's PNG texture made a BNTX (from: "bntx:<bc7|rgba8>-<srgb|unorm>:<file>", host/mod_content.c): its name the
   output's file name without .bntx.zs, written as a zstd frame at path. 1, or 0 with why */
static int make_bntx(const char *root, const char *rel, const char *from, const char *path, char *why, size_t cap) {
    const char *fmt = from + 5, *file = strchr(fmt, ':');
    if (!file) return snprintf(why, cap, "not a texture's recipe"), 0;
    file++;
    const int bc7 = !strncmp(fmt, "bc7-", 4), srgb = !strncmp(fmt + (bc7 ? 4 : 6), "srgb", 4);
    char name[300];
    const char *l = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
    snprintf(name, sizeof name, "%.*s", (int)(strlen(l) > 8 ? strlen(l) - 8 : 0), l);
    size_t pn = 0, bn = 0;
    char rwhy[160];
    char *png = modrt_read_file(root, file, ASSET_MAX, &pn, rwhy, sizeof rwhy);
    if (!png) return snprintf(why, cap, "%s cannot be read: %s", file, rwhy), 0;
    uint32_t pw = 0, ph = 0;
    uint8_t *rgba = png_decode_rgba((const uint8_t *)png, pn, MOD_ASSETS_SIDE, &pw, &ph, rwhy, sizeof rwhy), *bntx = NULL;
    free(png);
    if (!rgba) return snprintf(why, cap, "%s: %s", file, rwhy), 0;
    static const uint8_t comp[4] = {2, 3, 4, 5};
    const uint32_t format = bc7 ? (srgb ? BNTX_BC7_SRGB : BNTX_BC7_UNORM) : (srgb ? BNTX_RGBA8_SRGB : BNTX_RGBA8_UNORM);
    int ok = bntx_from_rgba(name, format, comp, rgba, pw, ph, &bntx, &bn, rwhy, sizeof rwhy);
    free(rgba);
    if (!ok) snprintf(why, cap, "%s: %s", file, rwhy);
    else if (!(ok = make_dirs(path) && hos_zs_write(path, bntx, bn))) snprintf(why, cap, "%s cannot be written", path);
    free(bntx);
    return ok;
}

typedef struct { const char *dir, *root; int failed, files; uint64_t *key; int keying; } Write;
static int put_out(const char *rel, const uint8_t *data, size_t n, const char *from, void *ctx) {
    Write *w = (Write *)ctx;
    char path[1100], why[160];
    if (from && !strncmp(from, "zs:", 3)) {   /* (a plain file of the mod's, an animation's: served as a zstd frame) */
        if (w->keying) {
            *w->key = mix_str(mix_str(*w->key, rel), from);
            snprintf(path, sizeof path, "%s/%s", w->root, from + 3);
            WIN32_FIND_DATAA a;
            HANDLE h = FindFirstFileA(path, &a);
            if (h != INVALID_HANDLE_VALUE) {
                *w->key = mix(mix(mix(*w->key, &a.nFileSizeLow, 4), &a.nFileSizeHigh, 4), &a.ftLastWriteTime, sizeof a.ftLastWriteTime);
                FindClose(h);
            }
            return 1;
        }
        size_t bn = 0;
        char *bytes = modrt_read_file(w->root, from + 3, ASSET_MAX, &bn, why, sizeof why);
        snprintf(path, sizeof path, "%s/%s", w->dir, rel);
        const int ok = bytes && make_dirs(path) && hos_zs_write(path, (const uint8_t *)bytes, bn);
        free(bytes);
        if (!ok) {
            hos_log_at(MODRT_LOG_WARN, "mods: content: %s cannot be served: %s", from + 3, bytes ? "it cannot be written" : why);
            w->failed = 1;
            return 1;
        }
        w->files++;
        return 1;
    }
    if (from && !strncmp(from, "bntx:", 5)) {   /* (a model's PNG texture: keyed by the recipe and the image, made a BNTX) */
        const char *file = strchr(from + 5, ':');
        if (w->keying) {
            *w->key = mix_str(mix_str(*w->key, rel), from);
            snprintf(path, sizeof path, "%s/%s", w->root, file ? file + 1 : "");
            WIN32_FIND_DATAA a;
            HANDLE h = FindFirstFileA(path, &a);
            if (h != INVALID_HANDLE_VALUE) {
                *w->key = mix(mix(mix(*w->key, &a.nFileSizeLow, 4), &a.nFileSizeHigh, 4), &a.ftLastWriteTime, sizeof a.ftLastWriteTime);
                FindClose(h);
            }
            return 1;
        }
        char mwhy[400];
        snprintf(path, sizeof path, "%s/%s", w->dir, rel);
        if (!make_bntx(w->root, rel, from, path, mwhy, sizeof mwhy)) {
            hos_log_at(MODRT_LOG_WARN, "mods: content: a model's texture is not made: %s", mwhy);
            w->failed = 1;
            return 1;   /* (the rest is still made: the model then names a texture that is not there) */
        }
        w->files++;
        return 1;
    }
    if (w->keying) {   /* (the key pass: the mod's files by their size and last write, the made ones by their bytes) */
        *w->key = mix_str(*w->key, rel);
        if (data) *w->key = mix(*w->key, data, n);
        else {
            snprintf(path, sizeof path, "%s/%s", w->root, from);
            WIN32_FIND_DATAA a;
            HANDLE h = FindFirstFileA(path, &a);   /* (one file: its size and last write, as a folder's listing gives them) */
            if (h != INVALID_HANDLE_VALUE) {
                *w->key = mix(mix(mix(*w->key, &a.nFileSizeLow, 4), &a.nFileSizeHigh, 4), &a.ftLastWriteTime, sizeof a.ftLastWriteTime);
                FindClose(h);
            }
        }
        return 1;
    }
    snprintf(path, sizeof path, "%s/%s", w->dir, rel);
    size_t bn = 0;
    char *bytes = NULL;
    if (!data && !(bytes = modrt_read_file(w->root, from, ASSET_MAX, &bn, why, sizeof why))) {
        hos_log_at(MODRT_LOG_WARN, "mods: content: %s cannot be read: %s", from, why);
        w->failed = 1;
        return 1;   /* (the rest is still made: a missing model leaves the actor with its own) */
    }
    const int ok = write_all(path, data ? (const void *)data : bytes, data ? n : bn);
    free(bytes);
    if (!ok) {
        hos_log_at(MODRT_LOG_WARN, "mods: content: cannot write %s", path);
        return 0;
    }
    w->files++;
    return 1;
}

/* The stage for one mod (host/mods.c, in the list's order, before it indexes the mods' files): 1 with the folder of its
   outputs in out (its patches/, packs/ and romfs/ are the mod's own: mods.c indexes them with the mod's files), 0 when it
   has no content module, may not run it, or the module failed (the log says why) */
static int content_stage(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap, int again) {
    char root[1024];
    const ModManifest *man = NULL;
    lsapi_perm_bits grants = 0;
    if (!modrt_content_ready(id, root, sizeof root, &man, &grants, again) || !cache_dir || !*cache_dir) return 0;
    const int64_t t0 = hos_now_ns();
    static const RomfsAssets makers = {mod_assets_skin, mod_assets_model_check, mod_assets_anim_check};   /* (the merged-file step's: host/mod_assets.h) */
    romfs_merge_assets(&makers);
    char base[1100], plan_path[1200], dir[1200], tmp[1300], why[320];
    const size_t cl = strlen(cache_dir);
    snprintf(base, sizeof base, "%.*s/content", (int)(cl && (cache_dir[cl - 1] == '/' || cache_dir[cl - 1] == '\\') ? cl - 1 : cl), cache_dir);
    const uint64_t pk = plan_key(id, root, man);
    snprintf(plan_path, sizeof plan_path, "%s/plans/%016llx.json", base, (unsigned long long)pk);
    /* the declarations: the plan made before of the same files, else the content module run now */
    ModContent *c = NULL;
    size_t pn = 0;
    char *plan = read_all(plan_path, (size_t)16 << 20, &pn);
    int ran = 0;
    if (plan) {
        c = mod_content_from_plan(id, man->default_language, plan, pn, why, sizeof why);
        if (!c) hos_log_at(MODRT_LOG_INFO, "mods: %s: content: the kept plan is not used (%s): its module runs again", id, why);
        free(plan), plan = NULL;
    }
    if (!c) {
        if (!(running = mod_content_new(id, man->default_language))) return 0;
        ModRt *m = modrt_create_content(id, root, grants, why, sizeof why);
        const int ok = m && modrt_run_entry(m, man->content, why, sizeof why) && !m->stopped;
        if (m && !ok && m->stopped) snprintf(why, sizeof why, "%s", m->stop_why);
        if (m) modrt_destroy(m);
        c = running, running = NULL;
        if (!ok) {
            hos_log_at(MODRT_LOG_WARN, "mods: %s: its content module (%s) failed: %s: nothing of its content is added", id,
                       man->content, why);
            mod_content_free(c);
            return 0;
        }
        ran = 1;
        if ((plan = mod_content_plan(c, &pn)) != NULL && make_dir(base)) {
            snprintf(tmp, sizeof tmp, "%s/plans", base);
            make_dir(tmp);
            snprintf(tmp, sizeof tmp, "%s.new", plan_path);
            if (!write_all(tmp, plan, pn) || !MoveFileExA(tmp, plan_path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp);
        }
        free(plan);
    }
    if (mod_content_adds_nodes(c)) ainb_schema(romfs_dir);   /* (its packs' trees are checked by it: romfs_merge.c) */
    /* the outputs: made before of the same plan, game files and asset files, else made now (into a folder of their own,
       moved into place whole) */
    Facts f;
    facts_of(romfs_dir, &f);
    const ModContentGame game = {f.ptr, f.nmals, f.tables[0][0] ? f.tables[0] : NULL, f.tables[1][0] ? f.tables[1] : NULL,
                                 f.tables[2][0] ? f.tables[2] : NULL, f.flags[0] ? f.flags : NULL};
    uint64_t key = mix_str(0xcbf29ce484222325ull, "longshot content outputs");
    key = mix(key, (const char[]){MOD_CONTENT_VERSION}, 1);
    Write kw = {NULL, root, 0, 0, &key, 1};
    int ok = mod_content_outputs(c, &game, put_out, &kw, why, sizeof why);
    snprintf(dir, sizeof dir, "%s/%016llx", base, (unsigned long long)key);
    char done[1300];
    snprintf(done, sizeof done, "%s/plan.json", dir);
    int made = 0, files = 0;
    if (ok && GetFileAttributesA(done) == INVALID_FILE_ATTRIBUTES) {
        snprintf(tmp, sizeof tmp, "%s.new", dir);
        remove_tree(tmp, 0);
        Write w = {tmp, root, 0, 0, NULL, 0};
        ok = make_dir(base) && make_dir(tmp) && mod_content_outputs(c, &game, put_out, &w, why, sizeof why);
        if (ok) {
            remove_tree(dir, 0);
            ok = MoveFileExA(tmp, dir, 0);
        }
        if (!ok) remove_tree(tmp, 0);
        made = 1, files = w.files;
    }
    if (!ok) {
        hos_log_at(MODRT_LOG_WARN, "mods: %s: its content cannot be made: %s", id, why[0] ? why : "a folder cannot be written");
        mod_content_free(c);
        return 0;
    }
    int counts[7] = {0};
    for (int i = 0; i < mod_content_count(c); i++) {
        const char *kind;
        mod_content_entry(c, i, &kind, NULL, NULL);
        counts[!strcmp(kind, "item") ? 0 : !strcmp(kind, "actor") ? 1 : !strcmp(kind, "model") ? 2 : !strcmp(kind, "place") ? 3
               : !strcmp(kind, "flag") ? 5 : !strcmp(kind, "change") ? 6 : 4]++;
    }
    if (counts[5] && !f.flags[0])
        hos_log_at(MODRT_LOG_WARN, "mods: %s: content: the game has no GameData/GameDataList file: its %d flags are not added", id,
                   counts[5]);
    hos_log_at(MODRT_LOG_INFO, "mods: %s: content: %d items, %d actors, %d models, %d placements, %d changed, %d texts, %d flags (%s%s), %.1f ms",
               id, counts[0], counts[1], counts[2], counts[3], counts[6], counts[4], counts[5], ran ? "its module run" : "the plan kept",
               made ? (files ? ", made now" : ", nothing to make") : ", made before", (double)(hos_now_ns() - t0) / 1e6);
    for (int a = 0; a < nadded; a++)   /* (dev mode's rebuild: the new declarations in the start's place) */
        if (!strcmp(added[a].mod, id)) {
            mod_content_free(added[a].c);
            added[a].c = c;
            publish_binds();
            return snprintf(out, cap, "%s", dir) < (int)cap;
        }
    Added *g = (Added *)realloc(added, sizeof *g * (size_t)(nadded + 1));
    if (g) {
        added = g;
        added[nadded].mod = strdup(id), added[nadded].c = c;
        if (added[nadded].mod) nadded++, c = NULL;
    }
    mod_content_free(c);
    publish_binds();
    return snprintf(out, cap, "%s", dir) < (int)cap;
}

int modrt_content(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap) {
    return content_stage(id, romfs_dir, cache_dir, out, cap, 0);
}
int modrt_content_again(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap) {
    return content_stage(id, romfs_dir, cache_dir, out, cap, 1);
}
