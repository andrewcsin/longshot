/* (longshot) The game's sounds classed for the controller speaker: the player's own archives read at the start, and the
   class of the asset a wave buffer plays (host/audio_source.h has the formats and the classes' rules).

   hos_audio_source_load reads the archives audio_source_wants names from <romfs>/Sound/Resource/*.bars.zs: each is one
   zstd frame made with the game's dictionary (zs.zsdic, a file of <romfs>/Pack/ZsDic.pack.zs, itself a plain zstd frame
   holding a SARC). Some 40 files, a few megabytes: read once, when the audio renderer opens, and only the checksums
   and classes of their assets are kept. A folder without them (another game, a dump that left them out) has no
   classes, and every sound stays on the game's output.

   HOS_AUDIO_SOURCE=0: nothing is read and no sound is classed. HOS_AUDIO_SOURCE_TRACE=1: each classed sound is logged
   when a voice starts it (checking the classes in the game). */
#include "hos.h"
#include "audio_source.h"
#include "zstd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

extern const char *hos_romfs_dir;   /* nn_fs.c: the game's RomFS folder */

enum { AS_MAX_FILE = 64 << 20 };   /* (an archive's size, packed or not: the largest wanted one is about 1 MB) */

static AudioSourceTable as_table;
static volatile int as_ready;   /* (set last: the table is only read after it) */

const char *hos_audio_source_name(int cls) {
    static const char *const names[AUDIO_SOURCE_CLASSES] = {"none", "Navi's voice", "Navi's sounds", "targeting", "ocarina", "pick-ups",
                                                            "items", "fairies", "interface", "Stone of Agony", "low health",
                                                            "fishing", "bottles"};
    return cls >= 0 && cls < AUDIO_SOURCE_CLASSES ? names[cls] : "?";
}

static uint8_t *as_read(const char *path, size_t *n) {
#ifdef _WIN32
    wchar_t wide[1024];
    FILE *f = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 1024) ? _wfopen(wide, L"rb") : NULL;
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) return NULL;
    uint8_t *b = NULL;
    long size = 0;
    if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) > 0 && size <= AS_MAX_FILE && !fseek(f, 0, SEEK_SET) && (b = (uint8_t *)malloc((size_t)size)) &&
        fread(b, 1, (size_t)size, f) != (size_t)size) {
        free(b);
        b = NULL;
    }
    fclose(f);
    if (b) *n = (size_t)size;
    return b;
}

/* One zstd frame, with the dictionary when there is one (NULL: none). The content (freed by the caller) or NULL. */
static uint8_t *as_unpack(const uint8_t *in, size_t n, const ZSTD_DDict *dict, size_t *out_n) {
    const unsigned long long size = ZSTD_getFrameContentSize(in, n);
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || !size || size > AS_MAX_FILE) return NULL;
    uint8_t *out = (uint8_t *)malloc((size_t)size);
    ZSTD_DCtx *z = out ? ZSTD_createDCtx() : NULL;
    const size_t got = !z ? 0 : dict ? ZSTD_decompress_usingDDict(z, out, (size_t)size, in, n, dict) : ZSTD_decompressDCtx(z, out, (size_t)size, in, n);
    ZSTD_freeDCtx(z);
    if (!z || ZSTD_isError(got) || got != size) {
        free(out);
        return NULL;
    }
    *out_n = (size_t)size;
    return out;
}

/* A file of a SARC by its name: its bytes inside the archive (*n of them), or NULL */
static const uint8_t *as_sarc_file(const uint8_t *b, size_t n, const char *name, size_t *out_n) {
    if (n < 0x28 || memcmp(b, "SARC", 4) || memcmp(b + 0x14, "SFAT", 4)) return NULL;
    const uint32_t data = audio_source_u32(b + 0x0c), count = audio_source_u16(b + 0x1a);
    const size_t names = 0x20 + 16 * (size_t)count + 8;
    if (names > n || data > n) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *node = b + 0x20 + 16 * (size_t)i;
        const size_t at = names + 4 * (size_t)(audio_source_u32(node + 4) & 0xffffff);
        const uint32_t start = audio_source_u32(node + 8), end = audio_source_u32(node + 12);
        if (at >= n || !memchr(b + at, 0, n - at) || strcmp((const char *)b + at, name)) continue;
        if (start > end || end > n - data) return NULL;
        *out_n = end - start;
        return b + data + start;
    }
    return NULL;
}

/* The game's dictionary for its .zs files (its own copy of the bytes), or NULL */
static ZSTD_DDict *as_dictionary(void) {
    char path[1024];
    size_t n = 0, sarc_n = 0, dict_n = 0;
    snprintf(path, sizeof path, "%s/Pack/ZsDic.pack.zs", hos_romfs_dir);
    uint8_t *packed = as_read(path, &n);
    uint8_t *sarc = packed ? as_unpack(packed, n, NULL, &sarc_n) : NULL;
    free(packed);
    const uint8_t *dict = sarc ? as_sarc_file(sarc, sarc_n, "zs.zsdic", &dict_n) : NULL;
    ZSTD_DDict *d = dict ? ZSTD_createDDict(dict, dict_n) : NULL;
    free(sarc);
    return d;
}

static int as_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("HOS_AUDIO_SOURCE") || env_on("HOS_AUDIO_SOURCE");   /* (unset: on; 0, false, off, no: off) */
    return on;
}

void hos_audio_source_load(void) {
    static volatile LONG started;
    if (!as_on() || !hos_romfs_dir || InterlockedExchange(&started, 1)) return;
    ZSTD_DDict *dict = as_dictionary();   /* (none: the archives are tried as plain frames) */
    char pattern[1024], path[1024], archive[MAX_PATH];
    snprintf(pattern, sizeof pattern, "%s/Sound/Resource/*.bars.zs", hos_romfs_dir);
#ifdef _WIN32
    wchar_t wide[1024];
    WIN32_FIND_DATAW fd;
    HANDLE find = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, wide, 1024) ? FindFirstFileW(wide, &fd) : INVALID_HANDLE_VALUE;
#else
    WIN32_FIND_DATAA fd;
    HANDLE find = FindFirstFileA(pattern, &fd);
#endif
    int files = 0, failed = 0, per[AUDIO_SOURCE_CLASSES] = {0};
    if (find != INVALID_HANDLE_VALUE) {
        do {
            char name[1024];
#ifdef _WIN32
            if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL)) continue;
#else
            snprintf(name, sizeof name, "%s", fd.cFileName);
#endif
            const size_t len = strlen(name);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || len <= 8 || len >= sizeof archive || strcmp(name + len - 8, ".bars.zs")) continue;
            memcpy(archive, name, len - 8);
            archive[len - 8] = 0;
            if (!audio_source_wants(archive)) continue;
            snprintf(path, sizeof path, "%s/Sound/Resource/%s", hos_romfs_dir, name);
            size_t n = 0, bars_n = 0;
            uint8_t *packed = as_read(path, &n);
            uint8_t *bars = packed ? as_unpack(packed, n, dict, &bars_n) : NULL;
            if (!bars && packed && dict) bars = as_unpack(packed, n, NULL, &bars_n);
            free(packed);
            if (!bars || audio_source_add_bars(&as_table, archive, bars, bars_n) < 0) {
                if (failed++ < 4) hos_log("audio: %s is not read as a sound archive (%s): its sounds stay on the game's output", name,
                                          bars ? "its table" : "not unpacked");
            } else {
                files++;
            }
            free(bars);
#ifdef _WIN32
        } while (FindNextFileW(find, &fd));
#else
        } while (FindNextFileA(find, &fd));
#endif
        FindClose(find);
    }
    ZSTD_freeDDict(dict);
    for (int i = 0; i < AUDIO_SOURCE_SLOTS; i++) per[as_table.cls[i]]++;
    char line[256];
    int at = 0;
    for (int cls = 1; cls < AUDIO_SOURCE_CLASSES; cls++)
        at += snprintf(line + at, sizeof line - (size_t)at, "%s%s %d", cls > 1 ? ", " : "", hos_audio_source_name(cls), per[cls]);
    hos_log("audio: %d sounds classed from %d archives (%s)%s", as_table.count, files, line,
            as_table.full ? "; the table is full, some are left out" : "");
    as_ready = 1;
}

int hos_audio_source_trace(void) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_AUDIO_SOURCE_TRACE");
    return on;
}

/* The class of the asset whose samples start at the guest address `data` (a wave buffer's), with its checksum in *crc.
   -1 when no asset's samples start there (the buffer continues a streamed sound, or is no archive's): the voice keeps
   the class it had. */
int hos_audio_source_of(uint64_t data, uint32_t *crc) {
    if (!as_ready || !data) return -1;
    size_t before = BWAV_MAX_BEFORE;   /* (as far as the game's memory is mapped before it) */
    while (before >= BWAV_ALIGN * 2 && (data < before || !hos_mem_region(data - before, before))) before >>= 1;
    if (before < BWAV_ALIGN * 2) return -1;
    if (!audio_source_find((const uint8_t *)GP(data), before, crc)) return -1;
    return audio_source_get(&as_table, *crc);
}
