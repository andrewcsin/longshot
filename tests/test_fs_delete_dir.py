"""DeleteDirectoryRecursively says what became of the folder (host/nn_fs.c).

Linux only (the posix layer's FindFirstFileA, DeleteFileA and RemoveDirectoryA stand in for Windows's, and mark a link
as a reparse point). Builds, from the sources as they are, nn_fs.c's mount table, guest_path_ok, host_path, delete_tree
and fs_delete_directory_recursively (the walk DeleteDirectoryRecursively takes for a mount used in place) over
host/posix/win32_posix.c's file functions, with DeleteFileA refusing one file the way Windows refuses a file another
process holds open (or a read-only one after a restore), then checks:

- a folder that is not there: fs::ResultPathNotFound (0x202), not 0;
- a folder holding a file that will not go: fs::ResultPermissionDenied (0x320002), and the folder and its file stay;
- a folder whose deepest file will not go: the same, and every folder on the way down stays;
- a folder that goes, links inside it included: 0, and nothing of it is left (a link goes itself, never its target).

Before the fix the first two answered 0, as if the folder had gone. A staged save mount keeps its own walk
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
        between(fs, "typedef struct { char name[32];", "static int mount_entry("),
        block(fs, "static int guest_path_ok(const char *rest) {"),
        block(fs, "static int host_path(const char *guest_mem,"),
        # (on main the tree's function is `static void` and this check asks for what became of the tree: its body is
        #  the same text, cut from its name, and the fixture gives it the result the fix gives it here)
        "static int " + block(fs, "delete_tree(const char *dir) {"),
        "static void " + block(fs, "fs_delete_directory_recursively(Ctx *c, const char *path, Save *save, const char *relative) {"),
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
#include <unistd.h>
static DWORD last_error;
#define HOS_FS_PATH 1024   /* (host/nn_fs.c's path buffers) */
#define FS_PATH_MAX 0x302
typedef struct { uint64_t x[8]; } Ctx;
#define RET(v) (c->x[0] = (uint64_t)(v))
static void hos_log(const char *f, ...) { (void)f; }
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
    printf("PASS: a folder that is missing, or that will not go, says so; a folder that goes is removed, links and all\n");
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
