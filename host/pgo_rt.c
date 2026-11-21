/* (longshot) Profile-guided builds (RX_PGO=gen, nx2/build.py): what clang's -fprofile-instr-generate needs, in place of compiler-rt's
   profile library, which this toolchain lacks. The counters sit in sections .lprfc/.lprfd/.lprfn; this writes them in LLVM's raw
   format for llvm-profdata.
   HOS_PGO=<path>: every 500 ms, if <path>.reset exists the counters are cleared, and if <path>.dump exists they are written to
   <path>; each marker is deleted when done, <path>.dump only once <path> is in place whole (written to <path>.tmp first). A
   failure is said on stderr once, and the marker stays, so the write is tried again. So a run can leave out the loading.
   The renderer module has a copy of its own (RX_VK_PGO=gen: the counters are each module's own), which reads RX_VK_PGO_FILE
   instead (-DPGO_ENV, below). After ProjectReLink (https://github.com/pixl27/ProjectReLink).
   On Linux the counters are in the ELF sections __llvm_prf_cnts/__llvm_prf_data/__llvm_prf_names, whose ends the linker names
   (__start_/__stop_), and the Win32 calls below are host/posix's. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int __llvm_profile_runtime = 0;

#ifdef _WIN32
#pragma section(".lprfc$A", read, write)
#pragma section(".lprfc$Z", read, write)
#pragma section(".lprfd$A", read, write)
#pragma section(".lprfd$Z", read, write)
#pragma section(".lprfn$A", read)
#pragma section(".lprfn$Z", read)
__declspec(allocate(".lprfc$A")) __attribute__((used, aligned(8))) char pgo_cnt_a[8] = {0};
__declspec(allocate(".lprfc$Z")) __attribute__((used, aligned(8))) char pgo_cnt_z[8] = {0};
__declspec(allocate(".lprfd$A")) __attribute__((used, aligned(8))) char pgo_dat_a[72] = {0};
__declspec(allocate(".lprfd$Z")) __attribute__((used, aligned(8))) char pgo_dat_z[72] = {0};
__declspec(allocate(".lprfn$A")) __attribute__((used)) const char pgo_nam_a[1] = {0};
__declspec(allocate(".lprfn$Z")) __attribute__((used)) const char pgo_nam_z[1] = {0};
#define PGO_CNT_BEGIN (pgo_cnt_a + 8)
#define PGO_CNT_END pgo_cnt_z
#define PGO_DAT_BEGIN (pgo_dat_a + sizeof pgo_dat_a)
#define PGO_DAT_END pgo_dat_z
#define PGO_NAM_BEGIN (pgo_nam_a + 1)
#define PGO_NAM_END pgo_nam_z
#else
/* (weak and hidden, as compiler-rt declares them: this module's own sections, and a module with nothing counted still links) */
extern char __start___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern const char __start___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
extern const char __stop___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
#define PGO_CNT_BEGIN __start___llvm_prf_cnts
#define PGO_CNT_END __stop___llvm_prf_cnts
#define PGO_DAT_BEGIN __start___llvm_prf_data
#define PGO_DAT_END __stop___llvm_prf_data
#define PGO_NAM_BEGIN __start___llvm_prf_names
#define PGO_NAM_END __stop___llvm_prf_names
#endif

/* (raw format 10 for clang 19 to 22, a Linux system's: 64-byte records, no uniform counter fields in the header; 11 after.
   An older clang's llvm-profdata reads neither: nx2/build.py pgo_writer_supported stops a counting build with one) */
#if defined(__clang_major__) && __clang_major__ <= 22
enum { DATA_SIZE = 64, RAW_VERSION = 10 };
#define RAW_VERSION_11_FIELDS 0
#else
enum { DATA_SIZE = 72, RAW_VERSION = 11 };
#define RAW_VERSION_11_FIELDS 1
#endif

/* The counters are 8-byte words that game threads add to at any time: RX_PGO_RT=gen's with atomic adds (nx2/build.py RT_GEN,
   -fprofile-update=atomic), RX_PGO=gen's and RX_VK_PGO=gen's with plain ones, as before. They are cleared and copied a word at
   a time with atomic stores and loads, so no word is torn; an add on another thread while the copy runs lands before or after
   its word is read, and the copy, not the live words, is written */
static void pgo_clear(void) {
    for (uint64_t *c = (uint64_t *)PGO_CNT_BEGIN; c < (uint64_t *)PGO_CNT_END; c++) __atomic_store_n(c, 0, __ATOMIC_RELAXED);
}

/* <path> written whole or not at all: to <tmp>, then moved over <path>. NULL, or what failed */
static const char *pgo_write(const char *path, const char *tmp) {
    const char *cb = PGO_CNT_BEGIN, *ce = PGO_CNT_END, *db = PGO_DAT_BEGIN, *de = PGO_DAT_END, *nb = PGO_NAM_BEGIN, *ne = PGO_NAM_END;
    const uint64_t ndata = (uint64_t)(de - db) / DATA_SIZE, ncnt = (uint64_t)(ce - cb) / 8, nnames = (uint64_t)(ne - nb);
    const size_t dsize = (size_t)(de - db), csize = (size_t)(ce - cb), pad = (size_t)(-(int64_t)nnames & 7);
    const uint64_t header[] = {
        0xff6c70726f667281ULL,        /* magic: \xfflprofr\x81 */
        RAW_VERSION,                  /* (11: the format llvm-profdata 24 reads; 10 for clang 22) */
        0,                            /* binary ids */
        ndata, 0, ncnt, 0,
        0, 0,                         /* bitmap */
#if RAW_VERSION_11_FIELDS
        0, 0, 0,                      /* uniform counters */
#endif
        nnames,
        (uint64_t)(uintptr_t)cb - (uint64_t)(uintptr_t)db,   /* CountersDelta */
        (uint64_t)0,                  /* BitmapDelta */
        (uint64_t)(uintptr_t)nb,      /* NamesDelta */
        0, 0,                         /* vtables */
        2,                            /* ValueKindLast (IPVK_Last) */
    };
    static const char zero[8];
    char *copy = malloc(dsize ? dsize : 1);
    uint64_t *counts = malloc(csize ? csize : 1);
    if (!copy || !counts) {
        free(copy);
        free(counts);
        return "out of memory for the copy";
    }
    memcpy(copy, db, dsize);
#ifdef _WIN32
    /* (the records' pointers to their counters are 32 bits in a COFF image, the rest zero, and the counters come first: negative.
       In an ELF image they are 64 bits already) */
    for (uint64_t i = 0; i < ndata; i++) {
        int32_t rel;
        memcpy(&rel, copy + i * DATA_SIZE + 16, 4);
        const int64_t wide = rel;
        memcpy(copy + i * DATA_SIZE + 16, &wide, 8);
    }
#endif
    for (uint64_t i = 0; i < ncnt; i++) counts[i] = __atomic_load_n((const uint64_t *)cb + i, __ATOMIC_RELAXED);
    const char *err = NULL;
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        err = "cannot create the file";
    } else {
        if (fwrite(header, sizeof header, 1, f) != 1 || fwrite(copy, 1, dsize, f) != dsize || fwrite(counts, 1, csize, f) != csize ||
            fwrite(nb, 1, (size_t)nnames, f) != (size_t)nnames || fwrite(zero, 1, pad, f) != pad)
            err = "cannot write the file";
        if (fclose(f) != 0 && !err) err = "cannot write the file";
        if (!err && !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) err = "cannot put the file in place";
        if (err) DeleteFileA(tmp);
    }
    free(copy);
    free(counts);
    return err;
}

struct pgo_files { char *path, *dump, *reset, *tmp; };

static char *pgo_name(const char *path, const char *suffix) {   /* (any length: no fixed buffer cuts a long path) */
    const size_t n = strlen(path), m = strlen(suffix);
    char *s = malloc(n + m + 1);
    if (s) {
        memcpy(s, path, n);
        memcpy(s + n, suffix, m + 1);
    }
    return s;
}

static void pgo_files_free(struct pgo_files *p) {
    if (!p) return;
    free(p->path);
    free(p->dump);
    free(p->reset);
    free(p->tmp);
    free(p);
}

/* Is the marker there. A failure other than "not there" (a name the system refuses, a folder it cannot read) is said once */
static int pgo_marker(const char *name, int *said) {
    if (GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES) return 1;
    const DWORD e = GetLastError();
    if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && !*said) {
        fprintf(stderr, "[pgo] %s: cannot look for it (error %lu)\n", name, (unsigned long)e);
        *said = 1;
    }
    return 0;
}

static DWORD WINAPI pgo_thread(void *arg) {
    struct pgo_files *p = arg;
    int said_reset = 0, said_dump = 0, failing = 0;
    for (;;) {
        Sleep(500);
        if (pgo_marker(p->reset, &said_reset)) {
            pgo_clear();
            if (!DeleteFileA(p->reset) && !said_reset) {
                fprintf(stderr, "[pgo] %s: cleared, but it cannot be deleted (error %lu): the counters are cleared again each time\n",
                        p->reset, (unsigned long)GetLastError());
                said_reset = 1;
            }
        }
        if (pgo_marker(p->dump, &said_dump)) {
            /* (the marker goes only once the profile is in place, whole: while it stays, the write is tried again) */
            const char *err = pgo_write(p->path, p->tmp);
            if (!err) {
                failing = 0;
                DeleteFileA(p->dump);
            } else if (!failing) {
                fprintf(stderr, "[pgo] %s: %s (error %lu): %s is kept, and the write is tried again every 500 ms\n", p->path, err,
                        (unsigned long)GetLastError(), p->dump);
                failing = 1;
            }
        }
    }
    return 0;
}

/* (the renderer's copy reads a variable of its own, nx2/build.py: -DPGO_ENV="RX_VK_PGO_FILE") */
#ifndef PGO_ENV
#define PGO_ENV "HOS_PGO"
#endif
__attribute__((constructor)) static void pgo_start(void) {
    const char *e = getenv(PGO_ENV);
    if (!e || !*e) return;
    struct pgo_files *p = calloc(1, sizeof *p);
    if (p) {
        p->path = pgo_name(e, "");
        p->dump = pgo_name(e, ".dump");
        p->reset = pgo_name(e, ".reset");
        p->tmp = pgo_name(e, ".tmp");
    }
    if (!p || !p->path || !p->dump || !p->reset || !p->tmp) {
        fprintf(stderr, "[pgo] %s=%s: out of memory: no counters will be written\n", PGO_ENV, e);
        pgo_files_free(p);
        return;
    }
    HANDLE t = CreateThread(NULL, 0, pgo_thread, p, 0, NULL);
    if (!t) {
        fprintf(stderr, "[pgo] %s=%s: the thread that writes the counters did not start (error %lu): none will be written\n",
                PGO_ENV, e, (unsigned long)GetLastError());
        pgo_files_free(p);
        return;
    }
    CloseHandle(t);   /* (it runs to the process's end; nothing waits for it) */
}
