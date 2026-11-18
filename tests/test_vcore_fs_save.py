"""A create, delete or rename makes its host file calls without the virtual core, on every writable mount (host/nn_fs.c).

CreateFile, DeleteFile, CreateDirectory, DeleteDirectoryRecursively (save_path_call) and RenameFile are what this is for.
A staged save's call gave its core up only after host_path, whose link checks (save_guard) are host file calls, and a
mount without a working copy (a save mounted in place, cache or temporary storage) did not give it up at all. A thread in
a host call reaches no checkpoint: while the call blocks, the better threads that ask for its core wait, and unless
another core they may use comes free, only vc_acquire's escape (2 s) ends that wait. The actual functions, host_path and
its checks included, are compiled with stand-ins that count the host file calls they make and how many of them ran while
the thread held its core:

- every host file call of the five runs without the core, and the core is held again when the function returns, taken
  once and with no lock held: on a staged save, on a save mounted in place and on cache storage, for a call that works
  and for one that fails;
- the answers are the ones from before: PathAlreadyExists for a file or folder that exists although taking the core
  again sets the last error (vc_acquire's timed wait: ERROR_TIMEOUT), PathNotFound for a failed delete or rename, a mount
  that is not writable, an unknown mount or a rename between a staged save and another mount;
- the calls that already gave it up stay that way: SetFileSize and CloseFile (save_handle_call), and Commit of a staged
  save (its publish). A size change is marked as a write in progress before its host calls; a close counts a file
  opened for writing out of writes_open, one opened for reading does not, and lets the handle go before the core is
  taken again (that wait can last up to the 2 s escape: the entry is not left naming a closed file meanwhile);
- Commit of a mount without a working copy makes no host file call and keeps the core;
- a thread that holds no core when it calls them takes none, also when the call is refused for its mount.

python -I -B tests/test_vcore_fs_save.py [--cxx clang++] [--source host/nn_fs.c]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (in the source's order of need: the path checks, the two wrappers, then the calls)
FUNCTIONS = (
    "static int guest_path_ok(const char *rest) {",
    "static int save_attr(const char *path, DWORD *at) {",
    "static int save_join(char *out, const char *root, const char *rel) {",
    "static int save_relative(const char *p) {",
    "static int save_path(char *out, const char *root, const char *rel) {",
    "static int save_guard(const char *root, const char *rel) {",
    "static int host_path(const char *guest_mem, char *out, size_t cap, int *writable) {",
    "static Save *save_for_path(const char *path, char *rel) {",
    "static void save_handle_call(Ctx *c, SaveHandleFn fn, int closing) {",
    "static void save_path_call(Ctx *c, SavePathFn fn) {",
    "static void fs_set_file_size(Ctx *c, Handle *fh) {",
    "HLE(_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl) {",
    "static void fs_close_file(Ctx *c, Handle *fh) {",
    "HLE(_ZN2nn2fs9CloseFileENS0_10FileHandleE) {",
    "static int save_busy(Save *s, const char *rel) {",
    "static int save_parents(Save *s, const char *rel) {",
    "static void save_changed(Save *s, const char *rel, char kind, const char *what) {",
    "static void fs_create_file(Ctx *c, const char *path, Save *save, const char *relative) {",
    "HLE(_ZN2nn2fs10CreateFileEPKcl) {",
    "static void fs_delete_file(Ctx *c, const char *path, Save *save, const char *relative) {",
    "HLE(_ZN2nn2fs10DeleteFileEPKc) {",
    "static void fs_create_directory(Ctx *c, const char *path, Save *save, const char *relative) {",
    "HLE(_ZN2nn2fs15CreateDirectoryEPKc) {",
    "static void fs_delete_directory_recursively(Ctx *c, const char *path, Save *save, const char *relative) {",
    "HLE(_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc) {",
    "static void fs_rename_file(Ctx *c, const char *a, const char *b, Save *sa, Save *sb, const char *ra, const char *rb) {",
    "HLE(_ZN2nn2fs10RenameFileEPKcS2_) {",
    "HLE(_ZN2nn2fs6CommitEPKc) {",
)


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#define _strnicmp strncasecmp
#endif
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef int BOOL;
typedef long long LONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define GENERIC_WRITE 0x40000000u
#define CREATE_NEW 1
#define FILE_BEGIN 0
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define MOVEFILE_REPLACE_EXISTING 1
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_FILE_EXISTS 80
#define ERROR_ALREADY_EXISTS 183
#define ERROR_TIMEOUT 1460
typedef struct { uint64_t x[32]; } Ctx;
#define HLE(sym) void imp_##sym(Ctx *c)
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define HOS_FS_PATH 1024
#define FS_PATH_MAX 0x302
#define R_PATH_NOT_FOUND 0x202
#define R_PATH_EXISTS 0x402
static const char *gstr(uint64_t a) { return (const char *)(uintptr_t)a; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static int fs_trace(void) { return 0; }

/* the locks: how many the thread holds */
typedef struct { int unused; } SRWLOCK;
static int locks;
static void AcquireSRWLockShared(SRWLOCK *l) { (void)l; locks++; }
static void ReleaseSRWLockShared(SRWLOCK *l) { (void)l; locks--; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; locks++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; locks--; }
static SRWLOCK mount_lock, save_lock, file_call_lock;

/* the thread's virtual core, as hos_vcore_away / hos_vcore_back keep it (host/hos_thread.c); taking it again waits in
   vc_acquire on a condition variable, whose 1 ms timeouts set the last error */
static DWORD last_error;
static DWORD GetLastError(void) { return last_error; }
static int held, takes, locks_at_take;
static int freed, freed_at_take;   /* (file handles let go, below: so far, and when the core was taken again) */
int hos_vcore_away(void) { if (!held) return 0; held = 0; return 1; }
void hos_vcore_back(void) {
    if (!held) held = 1, takes++, freed_at_take = freed, locks_at_take = locks, last_error = ERROR_TIMEOUT;
}

/* the host's file calls: each one counted, and counted again when the thread holds its core through it; with fail set
   the ones that can answer no fail with fail_error */
static int calls, with_core, fail;
static DWORD fail_error = ERROR_FILE_NOT_FOUND;
static void counted(void) { calls++; with_core += held; }
static BOOL host_call(void) {
    counted();
    if (fail) { last_error = fail_error; return FALSE; }
    return TRUE;
}
static void make_dirs(const char *path) { (void)path; host_call(); }
static HANDLE CreateFileA(const char *p, DWORD a, DWORD s, void *sa, DWORD d, DWORD f, HANDLE t) {
    (void)p, (void)a, (void)s, (void)sa, (void)d, (void)f, (void)t;
    return host_call() ? (HANDLE)(intptr_t)0x1234 : INVALID_HANDLE_VALUE;
}
static BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER d, LARGE_INTEGER *at, DWORD how) {
    (void)h, (void)d, (void)at, (void)how;
    return host_call();
}
static BOOL SetEndOfFile(HANDLE h) { (void)h; return host_call(); }
static BOOL CloseHandle(HANDLE h) { (void)h; return host_call(); }
static BOOL DeleteFileA(const char *p) { (void)p; return host_call(); }
static BOOL RemoveDirectoryA(const char *p) { (void)p; return host_call(); }
static BOOL CreateDirectoryA(const char *p, void *sa) { (void)p, (void)sa; return host_call(); }
static DWORD attributes = FILE_ATTRIBUTE_DIRECTORY;
static DWORD GetFileAttributesA(const char *p) { (void)p; counted(); return attributes; }
DWORD hos_posix_save_attributes(const char *p) { (void)p; counted(); return FILE_ATTRIBUTE_DIRECTORY; }
static BOOL MoveFileExA(const char *a, const char *b, DWORD how) { (void)a, (void)b, (void)how; return host_call(); }
static void delete_tree(const char *dir) { (void)dir; host_call(); }
static int hos_mods_romfs(const char *r, char *o, size_t n) { (void)r, (void)o, (void)n; return 0; }
typedef struct HosRomfsFile HosRomfsFile;   /* (host/romfs.h: a file of the RomFS; none is open here) */
static void hos_romfs_file_close(HosRomfsFile *f) { (void)f; }

/* the bookkeeping of a write in progress (host/nn_fs.c, read by fs_writing: closing the game waits for it,
   hos_fs_wait_writes): the files open for writing, and the first mark of a write (how many host file calls had run) */
static int writes_open;
static int marks, first_mark_at;
static void wrote_now(void) { if (!marks++) first_mark_at = calls; }

/* a staged save and its notes: what the actual code asks of them, the host file calls counted */
typedef struct SaveNote SaveNote;
typedef struct Save Save;
struct SaveNote { SaveNote *next; char path[HOS_FS_PATH]; char kind; int failed, writers; };
struct Save { Save *next; char work[HOS_FS_PATH]; SaveNote *notes; int handles, writers; };
static Save staged = {NULL, "user\\save-work\\1", NULL, 0, 0};
static Save *saves = &staged;
static SaveNote *save_note(Save *s, const char *rel, char kind) {
    static SaveNote note;
    (void)s, (void)rel, (void)kind;
    return &note;
}
static int save_restore(Save *s, SaveNote *n) { (void)s, (void)n; counted(); return 1; }
static int save_remove(const char *path) { (void)path; return host_call(); }
static int save_remember_deleted(SaveNote **notes, const char *root, const char *rel) {
    (void)notes, (void)root, (void)rel;
    counted();
    return 1;
}
static void save_keep_deleted(Save *s, SaveNote *notes) { (void)s, (void)notes; }
static void save_free_notes(SaveNote **notes) { (void)notes; }
static int publishes;
static int save_publish(Save *s) { (void)s; publishes++; counted(); return 1; }

/* the mounts: a staged save, a save mounted in place (no working copy, or its folder already mounted directly), cache
   storage, the RomFS */
typedef struct { char name[32]; char root[HOS_FS_PATH]; int writable; Save *save; } Mount;
static Mount mounts[] = {
    {"save", "user\\save-work\\1", 1, &staged},
    {"inplace", "user\\save\\1", 1, NULL},
    {"cache", "user\\cache\\0", 1, NULL},
    {"rom", "romfs", 0, NULL},
};
static int nmounts = 4;

/* the file handles: one, number 1 */
typedef struct {
    HANDLE h; int writable; char path[HOS_FS_PATH];
    Save *save; char relative[HOS_FS_PATH]; int written;
    HosRomfsFile *rom;
} Handle;
static Handle *table[2];
static Handle *get_handle(Ctx *c, uint64_t id) { (void)c; return table[id]; }
static void free_handle(uint64_t id) { table[id] = NULL; freed++; }
static uint64_t open_handle(int writable, Save *save) {
    free(table[1]);
    table[1] = (Handle *)calloc(1, sizeof *table[1]);
    table[1]->h = (HANDLE)(intptr_t)0x1234;
    table[1]->writable = writable;
    table[1]->save = save;
    snprintf(table[1]->relative, sizeof table[1]->relative, "slot_00/progress.sav");
    writes_open = writable;   /* (as OpenFile counts one opened for writing) */
    freed = 0;
    return 1;
}
typedef void (*SaveHandleFn)(Ctx *c, Handle *fh);
typedef void (*SavePathFn)(Ctx *c, const char *path, Save *save, const char *relative);

@FUNCTIONS@

static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }
typedef void (*Hle)(Ctx *);
/* one call by a thread that holds a core (or not); answers its result (x0) */
static uint64_t call(Hle f, int core, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = a0, c.x[1] = a1, c.x[2] = a2, c.x[3] = a3;
    held = core, takes = 0, calls = with_core = 0, last_error = 0, freed_at_take = -1, locks_at_take = -1;
    marks = 0, first_mark_at = -1;
    f(&c);
    return c.x[0];
}
/* the call made n host file calls (any number above 0 when n is -1: a staged save's depend on its path), none with the
   core, and holds the core again, taken once with no lock held */
static void without_core(const char *mount, const char *what, int n) {
    char m[360], expected[16];
    if (n < 0) snprintf(expected, sizeof expected, "some");
    else snprintf(expected, sizeof expected, "%d", n);
    snprintf(m, sizeof m, "%s, %s: %d host file calls (%s expected), %d of them with the core held (0 expected); "
             "the core held %d, taken %d times (1, 1), with %d locks held (0)", mount, what, calls, expected, with_core,
             held, takes, locks_at_take);
    check((n < 0 ? calls > 0 : calls == n) && with_core == 0 && held == 1 && takes == 1 && locks_at_take == 0, m);
}
static void answer(const char *mount, const char *what, int ok) {
    char m[200];
    snprintf(m, sizeof m, "%s, %s", mount, what);
    check(ok, m);
}
#define U(p) ((uint64_t)(uintptr_t)(p))
#define SET_SIZE imp__ZN2nn2fs11SetFileSizeENS0_10FileHandleEl
#define CLOSE imp__ZN2nn2fs9CloseFileENS0_10FileHandleE
#define CREATE imp__ZN2nn2fs10CreateFileEPKcl
#define DELETE imp__ZN2nn2fs10DeleteFileEPKc
#define MKDIR imp__ZN2nn2fs15CreateDirectoryEPKc
#define RMTREE imp__ZN2nn2fs26DeleteDirectoryRecursivelyEPKc
#define RENAME imp__ZN2nn2fs10RenameFileEPKcS2_
#define COMMIT imp__ZN2nn2fs6CommitEPKc

/* the five path calls on one writable mount */
static void path_calls(const char *m, int is_staged) {
    char file[64], other[64], dir[64];
    snprintf(file, sizeof file, "%s:/slot_00/progress.sav", m);
    snprintf(other, sizeof other, "%s:/slot_00/progress.tmp", m);
    snprintf(dir, sizeof dir, "%s:/slot_00", m);
    uint64_t r;
#define COUNT(n) (is_staged ? -1 : (n))

    r = call(CREATE, 1, U(file), 130716, 0, 0);
    answer(m, "CreateFile: made", r == 0);
    without_core(m, "CreateFile", COUNT(5));
    fail = 1, fail_error = ERROR_FILE_EXISTS;
    r = call(CREATE, 1, U(file), 130716, 0, 0);
    answer(m, "CreateFile of a file that exists: PathAlreadyExists (its error read before the core is taken again)",
           r == R_PATH_EXISTS);
    without_core(m, "CreateFile of a file that exists", COUNT(2));
    fail = 0;

    r = call(DELETE, 1, U(file), 0, 0, 0);
    answer(m, "DeleteFile: deleted", r == 0);
    without_core(m, "DeleteFile", COUNT(1));
    fail = 1, fail_error = ERROR_FILE_NOT_FOUND;
    r = call(DELETE, 1, U(file), 0, 0, 0);
    answer(m, "DeleteFile of a file that is not there: PathNotFound", r == R_PATH_NOT_FOUND);
    without_core(m, "DeleteFile of a file that is not there", COUNT(1));
    fail = 0;

    r = call(MKDIR, 1, U(dir), 0, 0, 0);
    answer(m, "CreateDirectory: made", r == 0);
    without_core(m, "CreateDirectory", COUNT(2));
    fail = 1, fail_error = ERROR_ALREADY_EXISTS;
    r = call(MKDIR, 1, U(dir), 0, 0, 0);
    answer(m, "CreateDirectory of a folder that exists: PathAlreadyExists (its error read before the core is taken again)",
           r == R_PATH_EXISTS);
    without_core(m, "CreateDirectory of a folder that exists", COUNT(2));
    fail = 0;

    attributes = FILE_ATTRIBUTE_DIRECTORY;
    r = call(RMTREE, 1, U(dir), 0, 0, 0);
    answer(m, "DeleteDirectoryRecursively: deleted", r == 0);
    without_core(m, "DeleteDirectoryRecursively", COUNT(2));
    if (!is_staged) {   /* (a staged save refuses a link in host_path) */
        attributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
        fail = 1;
        r = call(RMTREE, 1, U(dir), 0, 0, 0);
        answer(m, "DeleteDirectoryRecursively of a link: done", r == 0);
        without_core(m, "DeleteDirectoryRecursively of a link (DeleteFileA, then RemoveDirectoryA)", 3);
        fail = 0;
        attributes = FILE_ATTRIBUTE_DIRECTORY;
    }

    r = call(RENAME, 1, U(other), U(file), 0, 0);
    answer(m, "RenameFile: renamed", r == 0);
    without_core(m, "RenameFile", COUNT(1));
    fail = 1;
    r = call(RENAME, 1, U(other), U(file), 0, 0);
    answer(m, "RenameFile that fails: PathNotFound", r == R_PATH_NOT_FOUND);
    without_core(m, "RenameFile that fails", COUNT(1));
    fail = 0;
#undef COUNT
}

/* the calls on a handle, on one kind of mount: these gave the core up already */
static void handle_calls(const char *m, Save *save) {
    uint64_t r;
    open_handle(1, save);
    r = call(SET_SIZE, 1, 1, 130716, 0, 0);
    answer(m, "SetFileSize: done", r == 0);
    without_core(m, "SetFileSize", 2);
    answer(m, "SetFileSize: marked as a write in progress before its host calls (wrote_now)",
           marks >= 1 && first_mark_at == 0);

    r = call(CLOSE, 1, 1, 0, 0, 0);
    without_core(m, "CloseFile of a file opened for writing", 1);
    answer(m, "CloseFile: the handle is let go", freed == 1 && !table[1]);
    answer(m, "CloseFile of a file opened for writing: the handle let go before the core is taken again "
           "(not left naming a closed file through that wait)", freed_at_take == 1);
    answer(m, "CloseFile of a file opened for writing: counted out of the files open for writing", writes_open == 0);
    open_handle(0, save);
    writes_open = 1;   /* (another file open for writing) */
    r = call(CLOSE, 1, 1, 0, 0, 0);
    answer(m, "CloseFile of a file opened for reading: closed, the core held again",
           calls == 1 && held == 1 && freed == 1);
    answer(m, "CloseFile of a file opened for reading: the files open for writing as they were", writes_open == 1);
}

int main(void) {
    uint64_t r;
    path_calls("save", 1);
    path_calls("inplace", 0);
    path_calls("cache", 0);
    handle_calls("a staged save", &staged);
    handle_calls("a mount without a working copy", NULL);

    /* refused before any file call: the answer is PathNotFound and the thread holds its core again; a thread that held
       no core takes none, as for the calls that are not refused (below) */
    Hle refused[] = {CREATE, DELETE, MKDIR, RMTREE, RENAME};
    for (int i = 0; i < (int)(sizeof refused / sizeof *refused); i++) {
        char m[120];
        r = call(refused[i], 1, U("rom:/a.bin"), U("rom:/b.bin"), 0, 0);
        snprintf(m, sizeof m, "path call %d on a mount that is not writable: PathNotFound, the core held", i);
        check(r == R_PATH_NOT_FOUND && calls == 0 && held == 1, m);
        r = call(refused[i], 1, U("none:/a.bin"), U("none:/b.bin"), 0, 0);
        snprintf(m, sizeof m, "path call %d on an unknown mount: PathNotFound, the core held", i);
        check(r == R_PATH_NOT_FOUND && calls == 0 && held == 1, m);
        r = call(refused[i], 0, U("rom:/a.bin"), U("rom:/b.bin"), 0, 0);
        snprintf(m, sizeof m, "path call %d on a mount that is not writable, by a thread that held no core: "
                 "PathNotFound, took none (took %d)", i, takes);
        check(r == R_PATH_NOT_FOUND && calls == 0 && held == 0 && takes == 0, m);
        r = call(refused[i], 0, U("none:/a.bin"), U("none:/b.bin"), 0, 0);
        snprintf(m, sizeof m, "path call %d on an unknown mount, by a thread that held no core: PathNotFound, "
                 "took none (took %d)", i, takes);
        check(r == R_PATH_NOT_FOUND && calls == 0 && held == 0 && takes == 0, m);
    }
    r = call(RENAME, 1, U("cache:/a.bin"), U("rom:/b.bin"), 0, 0);
    check(r == R_PATH_NOT_FOUND && calls == 0 && held == 1,
          "RenameFile to a mount that is not writable: PathNotFound, the core held");
    r = call(RENAME, 0, U("cache:/a.bin"), U("rom:/b.bin"), 0, 0);
    check(r == R_PATH_NOT_FOUND && calls == 0 && held == 0 && takes == 0,
          "RenameFile to a mount that is not writable, by a thread that held no core: PathNotFound, took none");
    r = call(RENAME, 1, U("save:/slot_00/a.bin"), U("cache:/b.bin"), 0, 0);
    check(r == R_PATH_NOT_FOUND && held == 1 && locks == 0,
          "RenameFile between a staged save and another mount: PathNotFound, the core held, no lock left");

    publishes = 0;
    r = call(COMMIT, 1, U("save"), 0, 0, 0);
    check(r == 0 && publishes == 1, "Commit of a staged save: published");
    without_core("a staged save", "Commit (the publish)", 1);
    publishes = 0;
    r = call(COMMIT, 1, U("inplace"), 0, 0, 0);
    check(r == 0 && publishes == 0 && calls == 0 && held == 1 && takes == 0,
          "Commit of a save mounted in place: nothing to publish, no host file call, the core kept");
    r = call(COMMIT, 1, U("cache"), 0, 0, 0);
    check(r == 0 && publishes == 0 && calls == 0 && held == 1 && takes == 0,
          "Commit of cache storage: nothing to publish, no host file call, the core kept");

    /* a thread that holds no core takes none */
    Hle all[] = {SET_SIZE, CLOSE, CREATE, DELETE, MKDIR, RMTREE, RENAME, COMMIT};
    const char *const on[][3] = {{"save", "save:/slot_00/progress.sav", "save:/slot_00/progress.tmp"},
                                 {"cache", "cache:/slot_00/progress.sav", "cache:/slot_00/progress.tmp"}};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < (int)(sizeof all / sizeof *all); i++) {
            open_handle(1, k ? NULL : &staged);
            const uint64_t a0 = i < 2 ? 1 : i == 7 ? U(on[k][0]) : U(on[k][1]);
            call(all[i], 0, a0, i == 6 ? U(on[k][2]) : 0, 0, 16);
            char m[120];
            snprintf(m, sizeof m, "%s, function %d by a thread that held no core: took none (took %d)", on[k][0], i, takes);
            check(held == 0 && takes == 0, m);
        }
    check(locks == 0, "every lock taken was let go");
    if (!bad) puts("ok");
    return bad;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--source", type=Path, default=ROOT / "host/nn_fs.c")
    args = parser.parse_args()
    src = args.source.read_text(encoding="utf-8")
    fixture = HARNESS.replace("@FUNCTIONS@", "\n".join(block(src, marker) for marker in FUNCTIONS))
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    with tempfile.TemporaryDirectory(prefix="vcore-fs-save-") as temporary:
        folder = Path(temporary)
        (folder / "fixture.cpp").write_text(fixture, encoding="utf-8")
        exe = folder / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([compiler, "-std=c++17", "-O1", "-w", str(folder / "fixture.cpp"), "-o", str(exe)], check=True,
                       timeout=120)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        print(result.stdout, end="")
        if result.returncode or "ok" not in result.stdout.split():
            raise SystemExit("a create, delete or rename holds the virtual core through a host file call (host/nn_fs.c)")


if __name__ == "__main__":
    main()
