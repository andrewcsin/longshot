/* (longshot) The map editor's data for the renderer (HOS_MAP_EDITOR=1; docs/map-data.md, host/oot_banc.h): the placed objects of the
   map the game is in, as an immutable snapshot (host/map_editor_store.h) the renderer asks for (MkwVkHost.map_acquire).

   THREADS. The game's thread (host/hos_main.c oot_map_refresh, every 250 ms) only says the map's name: hos_oot_banc_refresh.
   A new name drops the current snapshot at once (the state is LOADING, the renderer gets none) and wakes ONE worker thread, made
   at the first name; the worker is the only caller of the reader (host/oot_banc.c keeps one table for one thread), reads the
   files (0.2 s from the disk cache, up to 6 s cold), copies the table into a snapshot of its own, then reads the models of the map's
   actors (a summary each) and the map's lighting and adds them (host/map_editor_light_snap.h: 0.2 s at the median over the 80 maps
   and 0.95 s at most, the snapshot 0.7 MB and 3.0 MB at most), lets the readers' tables go and publishes.
   All of that state (the store, the wanted name) is under one lock, held only for a few assignments: the file reads and the copy
   happen outside it. A map left while its table is read is dropped when the worker is done. The renderer holds a snapshot
   between map_acquire and map_release (any thread; a count under the same lock): a replaced snapshot is freed by whoever lets
   go of it last, so it is never freed under a reader. With the switch off nothing here runs: no thread, no allocation. */
#include "map_editor_light_snap.h"
#include "map_editor_mode.h"
#include <stdio.h>
#include <windows.h>

void hos_log(const char *fmt, ...);

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE wake = CONDITION_VARIABLE_INIT;
static MapStore store;   /* (the lock's) */
static MapWant want;     /* (the lock's) */
static int worker_made;  /* (the lock's) */

static DWORD WINAPI worker_main(LPVOID unused) {
    (void)unused;
    for (;;) {
        char scene[80];
        AcquireSRWLockExclusive(&lock);
        while (!mapstore_next(&want, scene)) SleepConditionVariableSRW(&wake, &lock, INFINITE, 0);
        ReleaseSRWLockExclusive(&lock);

        BancCounts c;
        char why[160] = "";
        MapSnap *fresh = NULL;
        const ULONGLONG t0 = GetTickCount64();
        ULONGLONG t_objects = 0, t_models = 0, t_light = 0;
        if (banc_load(scene, &c, why, sizeof why)) {
            fresh = mapsnap_build();
            t_objects = GetTickCount64() - t0;
            if (fresh) {
                /* (the models first: a rigged light hangs on a bone of its object's model) */
                if (!mapsnap_add_models(fresh)) mapsnap_free(fresh), fresh = NULL;
                t_models = GetTickCount64() - t0 - t_objects;
            }
            if (fresh) {
                SlCounts lc;
                char lwhy[160] = "";
                const int lit = sl_load(scene, &lc, lwhy, sizeof lwhy);
                if (!mapsnap_add_lighting(fresh, lit, lwhy, lit ? (uint32_t)lc.failures : 0)) mapsnap_free(fresh), fresh = NULL;
                else
                    hos_log("map editor: %s: lighting: %s%s: %u placed, %u rigged, baked %u points %u spots %u rectangles, %u palette slots, %u fog volumes, %u parts failed",
                            scene, lit ? "read" : "not read: ", lit ? "" : lwhy, fresh->pub.lighting->placed_count, fresh->pub.lighting->rig_count,
                            fresh->pub.lighting->baked_count[0], fresh->pub.lighting->baked_count[1], fresh->pub.lighting->baked_count[2],
                            fresh->pub.lighting->slot_count, fresh->pub.lighting->fog_count, fresh->pub.lighting->failures);
                sl_free();
                t_light = GetTickCount64() - t0 - t_objects - t_models;
            }
            if (fresh)
                hos_log("map editor: %s: %d static and %d dynamic entries, %d actors (%d with a model, %d of them with the file), %d failures; "
                        "%u models (%u not read); snapshot %zu bytes (%zu reserved); worker %llu ms (objects %llu, models %llu, lighting %llu)",
                        scene, c.entries[BANC_STATIC], c.entries[BANC_DYNAMIC], c.actors, c.models, c.model_files, c.failures,
                        fresh->pub.models->count, fresh->pub.models->failed, fresh->arena.bytes, fresh->arena.reserved,
                        (unsigned long long)(GetTickCount64() - t0), (unsigned long long)t_objects, (unsigned long long)t_models,
                        (unsigned long long)t_light);
            else
                snprintf(why, sizeof why, "out of memory");
        }
        if (!fresh) hos_log("map editor: %s: not loaded: %s", scene, why);
        banc_free();   /* (the snapshot has all of it) */
        model_cache_free();

        AcquireSRWLockExclusive(&lock);
        MapSnap *drop = mapstore_done(&store, &want, scene, fresh, why);
        ReleaseSRWLockExclusive(&lock);
        mapsnap_free(drop);
    }
    return 0;
}

/* The game's thread: the map's name as it read it (host/hos_main.c, only with HOS_MAP_EDITOR on) */
void hos_oot_banc_refresh(const char *scene) {
    if (!hos_map_editor_switch()) return;
    AcquireSRWLockExclusive(&lock);
    const int changed = strcmp(want.wanted, scene) != 0;
    MapSnap *drop = mapstore_want(&store, &want, scene);
    const int start = changed && !worker_made;
    if (start) worker_made = 1;
    ReleaseSRWLockExclusive(&lock);
    mapsnap_free(drop);
    if (!changed) return;   /* (the usual call, every 250 ms: the same map) */
    if (start) {
        HANDLE t = CreateThread(NULL, 4u << 20, worker_main, NULL, 0, NULL);   /* (the reader's parsers recurse: a stack of its own) */
        if (t) CloseHandle(t);
        else {
            hos_log("map editor: the loading thread did not start");
            AcquireSRWLockExclusive(&lock);
            drop = mapstore_fail(&store, "the loading thread did not start");
            ReleaseSRWLockExclusive(&lock);
            mapsnap_free(drop);
        }
    }
    WakeConditionVariable(&wake);
}

/* MkwVkHost.map_acquire, map_release (any thread) */
int hos_map_acquire(const MkwVkMapSnapshot **snapshot, char *reason, int cap) {
    if (!hos_map_editor_switch()) {
        *snapshot = NULL;
        if (reason && cap > 0) reason[0] = 0;
        return HOS_MAP_OFF;
    }
    AcquireSRWLockExclusive(&lock);
    const int state = mapstore_acquire(&store, snapshot, reason, cap);
    ReleaseSRWLockExclusive(&lock);
    return state;
}

void hos_map_release(const MkwVkMapSnapshot *snapshot) {
    if (!snapshot) return;
    AcquireSRWLockExclusive(&lock);
    MapSnap *drop = mapstore_release(&store, snapshot);
    ReleaseSRWLockExclusive(&lock);
    mapsnap_free(drop);
}

/* MkwVkHost.maps_dir: LONGSHOT_MAPS_DIR; else `maps` beside the NFC tags' folder (host/nn_nfp.c hos_nfc_dir): %LOCALAPPDATA%\Longshot\maps
   on Windows, $XDG_DATA_HOME/longshot/maps (~/.local/share by default) on Linux. The folder is not made here */
const char *hos_maps_dir(void) {
    static char dir[520];
    if (dir[0]) return dir;
    const char *e = getenv("LONGSHOT_MAPS_DIR");
    if (e && *e) {
        snprintf(dir, sizeof dir, "%s", e);
        return dir;
    }
#ifdef _WIN32
    wchar_t w[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, MAX_PATH);
    char base[400] = "";
    if (n && n < MAX_PATH) WideCharToMultiByte(CP_UTF8, 0, w, -1, base, sizeof base, NULL, NULL);
    snprintf(dir, sizeof dir, "%s\\Longshot\\maps", base[0] ? base : ".");
#else
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (xdg && *xdg) snprintf(dir, sizeof dir, "%s/longshot/maps", xdg);
    else snprintf(dir, sizeof dir, "%s/.local/share/longshot/maps", home && *home ? home : ".");
#endif
    return dir;
}
