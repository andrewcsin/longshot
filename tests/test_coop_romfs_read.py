"""The host's own read of the game's RomFS for co-op's list of story scenes (host/nn_fs.c hos_romfs_list and hos_romfs_read).

Linux only (it builds the functions, as they are in the source, over host/posix/win32_posix.c's file functions, as
tests/test_fs_links.py does; Windows builds the same functions over the wide-path wrappers of nn_fs.c, which
tests/test_fs_path_utf8.py covers). Over a real folder:

- hos_romfs_list gives each entry of a folder once (not . or ..), with whether it is a folder and its size; a folder that is a link
  is a folder (a game copy may keep one of its big folders elsewhere); answering 0 from the callback stops the listing; a folder that
  does not exist, a path with a .. part, a \\ or a : and a missing RomFS folder give 0;
- hos_romfs_read gives a file whole (empty ones, bytes that are not text, one of a few megabytes), 0 for a missing file, a folder,
  a path that leaves the RomFS, a missing RomFS folder, and a file past the bound (512 MiB: made sparse here); nothing is allocated
  for a refusal and a handle is never left open;
- both read the folder the game was given, not a mod's.

    python -I -B tests/test_coop_romfs_read.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"win32": "the posix layer's file functions", "darwin": "the posix layer's file functions"}

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    bound = re.search(r"ROMFS_READ_MAX = (\d+)u? << 20", (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")) if (ROOT / "host/nn_fs.c").exists() else None
    if not bound or int(bound.group(1)) != 512:
        print("FAIL: host/nn_fs.c's ROMFS_READ_MAX is not 512 MiB (the fixture's bound)")
        return 1
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the posix layer's checks run on Linux")
        return 0
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    fs = (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")
    pieces = [
        block(posix, "static DWORD error_of(int e) {"),
        "static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }",
        "enum { H_THREAD = 0x48540001, H_EVENT, H_SEMA, H_TIMER, H_FILE, H_FIND };",
        "typedef struct { int type; } HObj;",
        "static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && (uintptr_t)h > 0x10000 && ((HObj *)h)->type == type; }",
        block(posix, "static void slashes(char *dst, size_t cap, const char *src) {"),
        "typedef struct { HObj h; int fd; } HFile;",
        block(posix, "HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD share, void *attr, DWORD disposition, DWORD flags, HANDLE tmpl) {"),
        block(posix, "BOOL ReadFile(HANDLE h, void *buf, DWORD n, DWORD *got, OVERLAPPED *ov) {"),
        block(posix, "BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER *size) {"),
        block(posix, "DWORD GetFileSize(HANDLE h, DWORD *high) {"),
        "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;",
        block(posix, "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {"),
        block(posix, "HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {"),
        block(posix, "BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {"),
        block(posix, "BOOL FindClose(HANDLE h) {"),
        "static int open_handles;",
        "BOOL CloseHandle(HANDLE h) { if (!is(h, H_FILE)) return FALSE; close(((HFile *)h)->fd); ((HObj *)h)->type = 0; free(h); return TRUE; }",
        block(fs, "static int guest_path_ok(const char *rest) {"),
        block(fs, "static int romfs_host_path(const char *rel, char *out, size_t cap) {"),
        block(fs, "int hos_romfs_list(const char *rel, int (*each)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx) {"),
        block(fs, "int hos_romfs_read(const char *rel, uint8_t **data, size_t *size) {"),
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
#include <fcntl.h>
static DWORD last_error;
#define HOS_FS_PATH 1024   /* (host/nn_fs.c's path buffers) */
#define ROMFS_READ_MAX (512u << 20)   /* (host/nn_fs.c's bound: checked against the source below) */
static const char *hos_romfs_dir;
''' + "\n".join(pieces) + r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
typedef struct { char name[16][64]; int dir[16]; uint64_t size[16]; int n, stop_after; } Seen;
static int each(void *ctx, const char *name, int is_dir, uint64_t size) {
    Seen *s = ctx;
    snprintf(s->name[s->n], 64, "%s", name), s->dir[s->n] = is_dir, s->size[s->n] = size, s->n++;
    return !s->stop_after || s->n < s->stop_after;
}
static int index_of(const Seen *s, const char *name) {
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->name[i], name)) return i;
    return -1;
}
static int open_fds(void) {
    int n = 0;
    for (int fd = 3; fd < 64; fd++)
        if (fcntl(fd, F_GETFD) != -1) n++;
    return n;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    char cmd[4096], big[PATH_MAX], root[PATH_MAX];
    snprintf(root, sizeof root, "%s/romfs", argv[1]);
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/Banc/Area' '%s/Pack' '%s/elsewhere' && printf 'abc' > '%s/Banc/Area/a.bin' && : > '%s/Banc/empty.bin' && "
             "printf 'x\\0y\\0\\377\\376' > '%s/Banc/nul.bin' && printf 'one' > '%s/elsewhere/one.bin' && ln -s ../elsewhere '%s/Pack/linked' && "
             "ln -s ../Banc/Area/a.bin '%s/Pack/file-link.bin' && mkdir '%s/Empty'",
             root, root, root, root, root, root, root, root, root, root);
    CHECK(system(cmd) == 0);
    snprintf(big, sizeof big, "%s/Banc/big.bin", root);
    {   /* a few megabytes of bytes that are not text, and a file one byte past the bound (sparse) */
        FILE *f = fopen(big, "wb");
        for (unsigned i = 0; i < (3u << 20) + 17; i++) fputc((int)((i * 2654435761u) >> 24), f);
        fclose(f);
        snprintf(cmd, sizeof cmd, "truncate -s %llu '%s/Banc/over.bin'", (unsigned long long)ROMFS_READ_MAX + 1, root);
        CHECK(system(cmd) == 0);
        snprintf(cmd, sizeof cmd, "truncate -s %llu '%s/Banc/exact.bin'", 4096ull, root);
        CHECK(system(cmd) == 0);
    }
    uint8_t *data = NULL;
    size_t size = 0;
    Seen s = {0};

    hos_romfs_dir = NULL;
    CHECK(!hos_romfs_list("Banc", each, &s) && !hos_romfs_read("Banc/Area/a.bin", &data, &size) && !data);   /* (no RomFS folder given) */
    hos_romfs_dir = root;

    /* the root and a folder: each entry once, folders told from files, sizes from the folder */
    CHECK(hos_romfs_list("", each, &s) == 1);
    CHECK(s.n == 4 && index_of(&s, "Banc") >= 0 && index_of(&s, "Pack") >= 0 && index_of(&s, "Empty") >= 0 && index_of(&s, "elsewhere") >= 0);
    CHECK(s.dir[index_of(&s, "Banc")] == 1 && index_of(&s, ".") < 0 && index_of(&s, "..") < 0);
    memset(&s, 0, sizeof s);
    CHECK(hos_romfs_list("Banc", each, &s) == 1);
    CHECK(s.n == 6 && s.dir[index_of(&s, "Area")] == 1);
    CHECK(index_of(&s, "empty.bin") >= 0 && s.size[index_of(&s, "empty.bin")] == 0 && !s.dir[index_of(&s, "empty.bin")]);
    CHECK(s.size[index_of(&s, "big.bin")] == (3u << 20) + 17 && s.size[index_of(&s, "over.bin")] == ROMFS_READ_MAX + 1ull);
    CHECK(s.size[index_of(&s, "nul.bin")] == 6);
    memset(&s, 0, sizeof s);
    CHECK(hos_romfs_list("Pack", each, &s) == 1 && s.n == 2);
    CHECK(s.dir[index_of(&s, "linked")] == 1 && !s.dir[index_of(&s, "file-link.bin")] && s.size[index_of(&s, "file-link.bin")] == 3);   /* a folder link is a folder */
    memset(&s, 0, sizeof s);
    CHECK(hos_romfs_list("Pack/linked", each, &s) == 1 && s.n == 1 && !strcmp(s.name[0], "one.bin"));                                    /* and is listed through */
    memset(&s, 0, sizeof s);
    s.stop_after = 2;
    CHECK(hos_romfs_list("Banc", each, &s) == 1 && s.n == 2);   /* the callback answers 0: the listing stops */
    memset(&s, 0, sizeof s);
    CHECK(hos_romfs_list("Missing", each, &s) == 0 && hos_romfs_list("Banc/nul.bin", each, &s) == 0 && s.n == 0);   /* no such folder, a file */
    CHECK(hos_romfs_list("..", each, &s) == 0 && hos_romfs_list("Banc/../Pack", each, &s) == 0 && hos_romfs_list("Banc\\Area", each, &s) == 0);
    CHECK(hos_romfs_list("C:/x", each, &s) == 0 && hos_romfs_list("Banc/a:b", each, &s) == 0 && s.n == 0);
    CHECK(hos_romfs_list("Empty", each, &s) == 1 && s.n == 0);   /* an empty folder lists nothing */

    /* a file whole */
    const int fds = open_fds();
    CHECK(hos_romfs_read("Banc/Area/a.bin", &data, &size) == 1 && size == 3 && !memcmp(data, "abc", 3));
    free(data), data = NULL;
    CHECK(hos_romfs_read("Banc/empty.bin", &data, &size) == 1 && size == 0 && data);
    free(data), data = NULL;
    CHECK(hos_romfs_read("Banc/nul.bin", &data, &size) == 1 && size == 6 && !memcmp(data, "x\0y\0\377\376", 6));
    free(data), data = NULL;
    CHECK(hos_romfs_read("Banc/big.bin", &data, &size) == 1 && size == (3u << 20) + 17);
    for (unsigned i = 0; i < size; i++) CHECK(data[i] == (uint8_t)((i * 2654435761u) >> 24));
    free(data), data = NULL;
    CHECK(hos_romfs_read("Pack/file-link.bin", &data, &size) == 1 && size == 3 && !memcmp(data, "abc", 3));   /* a file link reads */
    free(data), data = NULL;
    CHECK(hos_romfs_read("Pack/linked/one.bin", &data, &size) == 1 && size == 3 && !memcmp(data, "one", 3));
    free(data), data = NULL;
    CHECK(hos_romfs_read("Banc/exact.bin", &data, &size) == 1 && size == 4096);
    free(data), data = NULL;
    /* refusals leave nothing allocated or open */
    CHECK(!hos_romfs_read("Banc/over.bin", &data, &size) && !data);          /* past the bound */
    CHECK(!hos_romfs_read("Banc/missing.bin", &data, &size) && !data);
    CHECK(!hos_romfs_read("Banc/Area", &data, &size) && !data);              /* a folder */
    CHECK(!hos_romfs_read("../x", &data, &size) && !hos_romfs_read("Banc/../Pack/file-link.bin", &data, &size) && !data);
    CHECK(!hos_romfs_read("Banc\\nul.bin", &data, &size) && !hos_romfs_read("C:/x", &data, &size) && !hos_romfs_read("", &data, &size) && !data);
    CHECK(open_fds() == fds);
    printf("PASS: the RomFS's folders and files read as the game's host paths read them\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="coop-romfs-read-") as tmp:
        tmp = Path(tmp)
        src = tmp / "fixture.c"
        src.write_text(fixture, encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([args.cc, "-std=gnu11", "-I", str(ROOT / "host/posix"), "-Wno-unused-function", "-Wno-unused-variable", str(src), "-o", str(exe)],
                       check=True)
        work = tmp / "work"
        work.mkdir()
        result = subprocess.run([str(exe), str(work)], capture_output=True, text=True, timeout=120)
        print(result.stdout, end="")
        if result.returncode:
            print(result.stderr, end="")
            print("FAIL: tests/test_coop_romfs_read.py exited %d" % result.returncode)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
