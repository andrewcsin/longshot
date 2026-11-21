"""DeleteDirectoryRecursively says what became of the folder (host/nn_fs.c).

Linux only (the posix layer's FindFirstFileA, DeleteFileA and RemoveDirectoryA stand in for Windows's, and mark a link
as a reparse point). Builds, from the sources as they are, nn_fs.c's mount table, guest_path_ok, host_path, delete_tree
and fs_delete_directory_recursively (the walk DeleteDirectoryRecursively takes for a mount used in place), and its
directory handle (OpenDirectory, ReadDirectory, GetDirectoryEntryCount, CloseDirectory) over host/posix/win32_posix.c's
file functions, with DeleteFileA refusing one file the way Windows refuses a file another process holds open (or a
read-only one after a restore), then checks:

- a folder that is not there: fs::ResultPathNotFound (0x202), not 0;
- a folder holding a file that will not go: fs::ResultPermissionDenied (0x320002), and the folder and its file stay;
- a folder whose deepest file will not go: the same, and every folder on the way down stays;
- a folder that goes, links inside it included: 0, and nothing of it is left (a link goes itself, never its target);
- folders at 1020 and 1021 bytes (a host path is 1023 at most, and a find pattern is the folder, a separator and the
  wildcard): OpenDirectory lists its two files, not the folder itself, GetDirectoryEntryCount says 2, and the folder
  goes;
- a folder at 1023 bytes: OpenDirectory still lists its two files, not the folder itself, but the walk says the folder
  did not go (0x320002) and both files are there: a child's path passes what this layer can hold, so it must not pretend
  the tree went.

Before the fix the last two were wrong: the pattern, built in a buffer the size of the path, lost its wildcard from
1022 bytes on, so FindFirstFileA was given the folder's own name. OpenDirectory then answered a listing whose one entry
was the folder (an existing folder at 1022 answered ResultPathNotFound), GetDirectoryEntryCount said 1, and the walk at
1023 built the child's path back onto the folder itself and never ended. A staged save mount keeps its own walk
(save_remove, in nn_fs.c): this check is the in-place path, and the fixture never takes its save branch.

python -I -B tests/test_fs_delete_dir.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the posix layer's checks run on Linux")
        return
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    fs = (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")
    delete_file = block(posix, "BOOL DeleteFileA(LPCSTR name) {").replace(
        "BOOL DeleteFileA(", "static BOOL real_DeleteFileA(", 1)
    pieces = [
        block(posix, "static DWORD error_of(int e) {"),
        "static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }",
        "enum { H_THREAD = 0x48540001, H_EVENT, H_SEMA, H_TIMER, H_FILE, H_FIND };",
        "typedef struct { int type; } HObj;",
        "static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && (uintptr_t)h > 0x10000 && ((HObj *)h)->type == type; }",
        block(posix, "static void slashes(char *dst, size_t cap, const char *src) {"),
        block(posix, "DWORD GetFileAttributesA(LPCSTR name) {"),
        block(posix, "BOOL RemoveDirectoryA(LPCSTR name) {"),
        delete_file,
        # (a file Windows would not delete: another process holds it, or it is read-only)
        "static const char *held;\n"
        "BOOL DeleteFileA(LPCSTR name) {\n"
        "    if (held && strstr(name, held)) { last_error = ERROR_ACCESS_DENIED; return FALSE; }\n"
        "    return real_DeleteFileA(name);\n"
        "}",
        "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;",
        block(posix, "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {"),
        block(posix, "HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {"),
        block(posix, "BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {"),
        block(posix, "BOOL FindClose(HANDLE h) {"),
        between(fs, "#define R_PATH_NOT_FOUND", "#define FS_PATH_MAX"),
        # (the handle table, as OpenDirectory and GetDirectoryEntryCount keep a folder's pattern in it)
        between(fs, "typedef struct { char name[HOS_FS_PATH]; int is_dir;", "static uint64_t new_handle(Handle *h) {"),
        block(fs, "static uint64_t new_handle(Handle *h) {"),
        block(fs, "static Handle *get_handle(Ctx *c, uint64_t id) {"),
        block(fs, "static void free_handle(uint64_t id) {"),
        between(fs, "typedef struct { char name[32];", "static int mount_entry("),
        block(fs, "static int guest_path_ok(const char *rest) {"),
        block(fs, "static int host_path(const char *guest_mem,"),
        # (on main the tree's function is `static void` and this check asks for what became of the tree: its body is
        #  the same text, cut from its name, and the fixture gives it the result the fix gives it here)
        "static int " + block(fs, "delete_tree(const char *dir) {"),
        "static void " + block(fs, "fs_delete_directory_recursively(Ctx *c, const char *path, Save *save, const char *relative) {"),
        block(fs, "static void add_extra(void *arg, const char *name, int is_dir, uint64_t size) {"),
        between(fs, "HLE(_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci) {",
                "HLE(_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE) {"),
        block(fs, "HLE(_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE) {"),
        block(fs, "HLE(_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE) {"),
    ]
    fixture = r'''#define _GNU_SOURCE
#include <windows.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static DWORD last_error;
#define HOS_FS_PATH 1024   /* (host/nn_fs.c's path buffers) */
#define HOS_FS_PATTERN (HOS_FS_PATH + 4)   /* (the folder, '\' and '*', and its end) */
#define FS_PATH_MAX 0x302
typedef struct { uint64_t x[8]; } Ctx;
#define RET(v) (c->x[0] = (uint64_t)(v))
#define ARG(n) (c->x[n])
#define HLE(sym) static void hle_##sym(Ctx *c)
#define GP(a) ((void *)(uintptr_t)(a))
#define G64(a) (*(uint64_t *)GP(a))
static void hos_log(const char *f, ...) { (void)f; }
static void hos_fatal(Ctx *c, const char *f, ...) { (void)c; (void)f; abort(); }
static const char *gstr(uint64_t a) { return (const char *)(uintptr_t)a; }
static int fs_trace(void) { return 0; }
static const char *rom_rel(const char *guest) { (void)guest; return NULL; }
static void hos_mods_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t),
                                void *arg) { (void)rel, (void)base_dir, (void)fn, (void)arg; }
static int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
/* (what the walk reaches for when the mount is a staged save, a branch this fixture never takes: the mount is in place) */
typedef struct SaveNote SaveNote;
typedef struct Save { char work[HOS_FS_PATH]; } Save;
static int save_guard(const char *root, const char *rel) { (void)root; (void)rel; return 1; }
static int save_busy(Save *s, const char *rel) { (void)s; (void)rel; return 0; }
static int save_remember_deleted(SaveNote **notes, const char *root, const char *rel) { (void)notes; (void)root; (void)rel; return 1; }
static int save_remove(const char *path) { (void)path; return 1; }
static void save_keep_deleted(Save *s, SaveNote *notes) { (void)s; (void)notes; }
static void save_changed(Save *s, const char *rel, char kind, const char *what) { (void)s; (void)rel; (void)kind; (void)what; }
static void save_free_notes(SaveNote **notes) { (void)notes; }
''' + "\n".join(pieces) + r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
static uint64_t del(const char *guest) {
    char path[HOS_FS_PATH];
    int writable = 0;
    Ctx c = {{0}};
    if (!host_path(guest, path, sizeof path, &writable) || !writable) return 0xFFFFFFFFu;   /* (as the HLE: refused) */
    fs_delete_directory_recursively(&c, path, NULL, NULL);
    return c.x[0];
}
/* (the walk in a child: at 1023 bytes a pattern that names the folder itself builds the child's path back onto the
   folder and never comes back. A walk that dies before saying what became of the tree is no success) */
static int del_alone(const char *guest) {
    int fds[2];
    if (pipe(fds)) return -1;
    fflush(NULL);
    const pid_t kid = fork();
    if (kid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (!kid) {
        close(fds[0]);
        const int got = (int)del(guest);
        const ssize_t put = write(fds[1], &got, sizeof got);
        _exit(put == (ssize_t)sizeof got ? 0 : 1);
    }
    close(fds[1]);
    int got = -1;
    const ssize_t n = read(fds[0], &got, sizeof got);
    int status = 0;
    waitpid(kid, &status, 0);
    close(fds[0]);
    return n == (ssize_t)sizeof got ? got : -1;
}
/* (a folder at exactly len bytes under base: a name is at most 255 bytes, so it takes a few of them) */
static int long_dir(char *out, size_t cap, const char *base, int len) {
    if (snprintf(out, cap, "%s", base) >= (int)cap) return 0;
    while ((int)strlen(out) < len) {
        const size_t have = strlen(out);
        size_t room = (size_t)len - have - 1;
        if (room < 1) return 0;
        if (room > 250) room = 250;
        if (have + 1 + room >= cap) return 0;
        out[have] = '/';
        memset(out + have + 1, 'a' + (char)(have % 26), room);
        out[have + 1 + room] = 0;
        if (mkdir(out, 0755)) return 0;
    }
    return 1;
}
static int make_file(const char *dir, const char *name) {
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path) return 0;
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    const int put = fputs("x\n", f) >= 0;
    return fclose(f) == 0 && put;
}
static int has(const char *dir, const char *name) {
    char path[PATH_MAX];
    struct stat st;
    if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path) return 0;
    return stat(path, &st) == 0;
}
/* 0 and the folder's entries and count when it opened; the HLE's result when it did not */
static int entries_of(const char *guest, char names[][0x301], int max, int64_t *count, int64_t *all) {
    uint64_t handle = 0;
    Ctx c = {{0}};
    c.x[0] = (uint64_t)(uintptr_t)&handle, c.x[1] = (uint64_t)(uintptr_t)guest, c.x[2] = 3;
    hle__ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci(&c);
    if (c.x[0]) return (int)c.x[0];
    char entries[16][0x310];   /* (DirectoryEntry: name[0x301], type at 0x304, size at 0x308) */
    int64_t n = 0;
    Ctx r = {{0}};
    r.x[0] = (uint64_t)(uintptr_t)&n, r.x[1] = (uint64_t)(uintptr_t)entries, r.x[2] = handle, r.x[3] = max;
    hle__ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl(&r);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) snprintf(names[i], 0x301, "%s", entries[i]);
    *count = n;
    *all = 0;
    Ctx g = {{0}};
    g.x[0] = (uint64_t)(uintptr_t)all, g.x[1] = handle;
    hle__ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE(&g);
    Ctx d = {{0}};
    d.x[0] = handle;
    hle__ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE(&d);
    return 0;
}
/* (the folder lists f and g, and nothing else: not the folder itself) */
static int lists_files(const char *guest) {
    char names[16][0x301];
    int64_t count = -1, all = -1;
    if (entries_of(guest, names, 16, &count, &all)) return 0;
    return count == 2 && all == 2 &&
           ((!strcmp(names[0], "f") && !strcmp(names[1], "g")) || (!strcmp(names[0], "g") && !strcmp(names[1], "f")));
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    char save[PATH_MAX], victim[PATH_MAX], keep[PATH_MAX], cmd[16 * PATH_MAX];
    snprintf(save, sizeof save, "%s/save", argv[1]);
    snprintf(victim, sizeof victim, "%s/victim", argv[1]);
    snprintf(keep, sizeof keep, "%s/victim/keep.txt", argv[1]);
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/held' '%s/outer/inner' '%s/plain/sub' '%s/linked' '%s' && "
             "echo x > '%s/held/held.txt' && echo x > '%s/outer/inner/locked.txt' && echo a > '%s/plain/a.txt' && "
             "echo b > '%s/plain/sub/b.txt' && echo k > '%s' && ln -s '%s' '%s/linked/link'",
             save, save, save, save, victim, save, save, save, save, keep, victim, save);
    CHECK(system(cmd) == 0);
    snprintf(mounts[0].name, sizeof mounts[0].name, "save");
    snprintf(mounts[0].root, sizeof mounts[0].root, "%s", save);
    mounts[0].writable = 1;
    nmounts = 1;
    char p[PATH_MAX];
    struct stat st;
    CHECK(del("save:/gone") == 0x202);          /* (fs::ResultPathNotFound) */
    CHECK(del("save:/gone/deeper") == 0x202);
    held = "held.txt";                          /* (DeleteFileA refuses it, as Windows refuses a held file) */
    CHECK(del("save:/held") == 0x320002);       /* (fs::ResultPermissionDenied) */
    snprintf(p, sizeof p, "%s/held/held.txt", save);
    CHECK(stat(p, &st) == 0);
    snprintf(p, sizeof p, "%s/held", save);
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode));
    held = "locked.txt";
    CHECK(del("save:/outer") == 0x320002);
    snprintf(p, sizeof p, "%s/outer/inner/locked.txt", save);
    CHECK(stat(p, &st) == 0);
    snprintf(p, sizeof p, "%s/outer", save);
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode));
    held = NULL;
    CHECK(del("save:/plain") == 0);             /* the success path is still 0, and the folder goes */
    snprintf(p, sizeof p, "%s/plain", save);
    CHECK(lstat(p, &st) != 0);
    CHECK(del("save:/linked") == 0);            /* links inside go themselves, never what they point to */
    snprintf(p, sizeof p, "%s/linked", save);
    CHECK(lstat(p, &st) != 0);
    CHECK(stat(keep, &st) == 0);

    /* (the edge of HOS_FS_PATH: a host path is 1023 bytes at most. 1021 is the last length where the folder plus a
       one-byte child fits, and 1020 the last the finding asked for: both must list and go) */
    char base[PATH_MAX], root[PATH_MAX], dir[PATH_MAX], guest[PATH_MAX];
    snprintf(base, sizeof base, "%s/long", argv[1]);
    CHECK(mkdir(base, 0755) == 0);
    CHECK(long_dir(root, sizeof root, base, 800));
    snprintf(mounts[0].root, sizeof mounts[0].root, "%s", root);
    for (int len = 1020; len <= 1021; len++) {
        char leaf[256];
        memset(leaf, 'b' + (char)(len - 1020), sizeof leaf);
        leaf[len - 800 - 1] = 0;
        CHECK((int)strlen(leaf) == len - 800 - 1);
        CHECK(snprintf(dir, sizeof dir, "%s/%s", root, leaf) < (int)sizeof dir);
        CHECK((int)strlen(dir) == len);
        CHECK(mkdir(dir, 0755) == 0);
        CHECK(make_file(dir, "f") && make_file(dir, "g"));
        snprintf(guest, sizeof guest, "save:/%s", leaf);
        CHECK(lists_files(guest));
        CHECK(del(guest) == 0);
        CHECK(!has(dir, "f") && !has(dir, "g"));
        CHECK(lstat(dir, &st) != 0);
    }
    /* (1023: the pattern has the room for its wildcard and lists the files, the child's path does not fit: the walk
       says the folder did not go, and both files stay) */
    {
        char leaf[256];
        memset(leaf, 'c', sizeof leaf);
        leaf[222] = 0;   /* (800 + 1 + 222 = 1023) */
        CHECK(snprintf(dir, sizeof dir, "%s/%s", root, leaf) < (int)sizeof dir);
        CHECK((int)strlen(dir) == 1023);
        CHECK(mkdir(dir, 0755) == 0);
        CHECK(make_file(dir, "f") && make_file(dir, "g"));
        snprintf(guest, sizeof guest, "save:/%s", leaf);
        CHECK(lists_files(guest));
        CHECK(del_alone(guest) == 0x320002);
        CHECK(has(dir, "f") && has(dir, "g"));
    }
    printf("PASS: a folder that is missing, or that will not go, says so; a folder that goes is removed, links and all; "
           "at the path buffer's edge the folder lists itself no more, and a tree that cannot go says so\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="fs-delete-dir-") as tmp:
        tmp = Path(tmp)
        src = tmp / "fixture.c"
        src.write_text(fixture, encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cc, "-std=gnu11", "-I", str(ROOT / "host/posix"), "-Wno-unused-function", str(src), "-o", str(exe)],
                       check=True)
        work = tmp / "work"
        work.mkdir()
        r = subprocess.run([str(exe), str(work)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_fs_delete_dir: failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
