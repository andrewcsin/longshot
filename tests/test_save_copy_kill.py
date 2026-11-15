"""The copy of the save folder co-op makes before a room's progress reaches the save (host/nn_fs.c hos_save_copy), killed at every
point: a game killed (SIGKILL, a crash, power) during the copy or while it clears away an old copy leaves in coop-backup/ only
whole copies under the names a player is told to pick from (the documented restore: `first-<date-time>` or `<date-time>`),
and what an interrupted copy or removal left is named ".partial-..." (cleared by the next copy).

Linux only (the posix layer's file functions, as tests/test_save_copy.py, whose pieces of nn_fs.c are reused). The fixture
wraps each file-system call the copy and its pruning make (CopyFileA, CreateDirectoryA, MoveFileExA, DeleteFileA,
RemoveDirectoryA) with a kill point, before and after: KP_AT=n makes the process SIGKILL itself at its n-th point, and this
driver runs the whole copy (and the pruning of the oldest copy) once per point, for a numbered copy (the pruning removes the
oldest) and for a `first-` copy, on a copy of the same starting folder; after each kill it checks the folder, then starts
the copy again as the next start of the game would and checks it again.

    python -I -B tests/test_save_copy_kill.py [--cc gcc]
"""
import argparse
import os
import shutil
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the posix layer's file functions: Linux"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_save_copy as base   # noqa: E402  (its piece cutter and the list of nn_fs.c's pieces)

UID = "5a3c9e1f0b7d24680000000000000001"
KEEP = 3
FILES = ["account.sav", "option.sav", "slot_00/progress.sav", "slot_00/caption.sav", "slot_01/progress.sav", "slot_01/caption.sav"]
BYTES = 3000

HOOKS = r'''
/* a kill point before and after each file-system call of the copy: KP_AT=n kills this process at its n-th, KP_AT=0 counts */
static int kp_count, kp_at = -1;
static void kp(void) {
    kp_count++;
    if (kp_at > 0 && kp_count == kp_at) { kill(getpid(), SIGKILL); for (;;) pause(); }
}
#define CopyFileA(a, b, c) ({ kp(); BOOL r_ = CopyFileA(a, b, c); kp(); r_; })
#define CreateDirectoryA(a, b) ({ kp(); BOOL r_ = CreateDirectoryA(a, b); kp(); r_; })
#define MoveFileExA(a, b, c) ({ kp(); BOOL r_ = MoveFileExA(a, b, c); kp(); r_; })
#define DeleteFileA(a) ({ kp(); BOOL r_ = DeleteFileA(a); kp(); r_; })
#define RemoveDirectoryA(a) ({ kp(); BOOL r_ = RemoveDirectoryA(a); kp(); r_; })
'''

FIXTURE = r'''
/* argv: <root> seed | copy <prefix or -> ; a save of gen-filled files at <root>/user/save/<uid>; "copy" makes one copy and prints the
   number of kill points it passed */
static char user[PATH_MAX];
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    char save[PATH_MAX], mounted[PATH_MAX], out[PATH_MAX], cmd[3 * PATH_MAX];
    snprintf(user, sizeof user, "%s/user", argv[1]);
    snprintf(save, sizeof save, "%s/save/5a3c9e1f0b7d24680000000000000001", user);
    hos_user_dir = user;
    if (!strcmp(argv[2], "seed")) {
        for (int s = 0; s < 2; s++) {
            snprintf(cmd, sizeof cmd, "mkdir -p '%s/slot_%02d'", save, s);
            if (system(cmd)) return 3;
        }
        const char *names[] = {"account.sav", "option.sav", "slot_00/progress.sav", "slot_00/caption.sav", "slot_01/progress.sav", "slot_01/caption.sav"};
        for (int i = 0; i < 6; i++) {
            char p[PATH_MAX];
            snprintf(p, sizeof p, "%s/%s", save, names[i]);
            FILE *f = fopen(p, "wb");
            if (!f) return 4;
            for (int k = 0; k < 3000; k++) fputc('a' + i, f);
            fclose(f);
        }
        return 0;
    }
    snprintf(mounted, sizeof mounted, "%s", save);
    for (char *p = mounted; *p; p++) if (*p == '/') *p = '\\';
    save_mounted(mounted);
    if (getenv("KP_AT")) kp_at = atoi(getenv("KP_AT"));
    const int r = hos_save_copy("coop-backup", strcmp(argv[3], "-") ? argv[3] : NULL, 3, out, sizeof out);
    printf("%d %d\n", r, kp_count);
    return r == 1 ? 0 : 5;
}
'''


def build(cc, tmp):
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    fs = (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")
    piece = base.piece
    pieces = [
        piece(posix, "DWORD GetLastError(void) {"),
        piece(posix, "static DWORD error_of(int e) {"),
        "static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }",
        "enum { H_THREAD = 0x48540001, H_EVENT, H_SEMA, H_TIMER, H_FILE, H_FIND };",
        "typedef struct { int type; } HObj;",
        "static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && (uintptr_t)h > 0x10000 && ((HObj *)h)->type == type; }",
        piece(posix, "static void slashes(char *dst, size_t cap, const char *src) {"),
        piece(posix, "DWORD GetFileAttributesA(LPCSTR name) {"),
        piece(posix, "BOOL CreateDirectoryA(LPCSTR name, void *attr) {"),
        piece(posix, "BOOL RemoveDirectoryA(LPCSTR name) {"),
        piece(posix, "BOOL DeleteFileA(LPCSTR name) {"),
        piece(posix, "BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {"),
        piece(posix, "BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists) {"),
        "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;",
        piece(posix, "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {"),
        piece(posix, "HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {"),
        piece(posix, "BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {"),
        piece(posix, "BOOL FindClose(HANDLE h) {"),
        HOOKS,
    ] + [piece(fs, m) for m in base.FS_PIECES]
    head = r'''#define _GNU_SOURCE
#include <windows.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static __thread DWORD last_error;
#define HOS_FS_PATH 1024
static const char *hos_user_dir;
static const char *fs_user_dir(void) { return hos_user_dir; }
static int coop_profile_active(void) { return 0; }
static int coop_profile_path_safe(const char *p) { (void)p; return 1; }
static int hos_vcore_away(void) { return 0; }
static void hos_vcore_back(void) {}
static int64_t hos_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
'''
    src = tmp / "killpoints.c"
    src.write_text(head + "\n".join(pieces) + "\n" + FIXTURE, encoding="utf-8")
    exe = tmp / "killpoints"
    r = subprocess.run([cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-parameter",
                        "-Wno-format-truncation", "-I", str(ROOT / "host/posix"), str(src), "-o", str(exe), "-lpthread"],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        raise SystemExit("FAIL: the fixture does not compile")
    return exe


def whole(folder):
    """The copy holds exactly the save's six files, each complete."""
    have = sorted(str(p.relative_to(folder)) for p in folder.rglob("*") if p.is_file())
    if have != sorted(FILES):
        return "files %s, not %s" % (have, sorted(FILES))
    for i, name in enumerate(FILES):
        data = (folder / name).read_bytes()
        if data != bytes([ord("a") + i]) * BYTES:
            return "%s is %d bytes (or not the saved bytes)" % (name, len(data))
    return None


def audit(backup, label, failures):
    """Every folder not named .partial-... is a whole copy; returns the names of the .partial- ones."""
    partial = []
    for d in sorted(backup.iterdir()) if backup.exists() else []:
        if d.name.startswith(".partial-"):
            partial.append(d.name)
            continue
        why = whole(d)
        if why:
            failures.append("%s: %s is a named copy but %s" % (label, d.name, why))
    return partial


def run(exe, root, prefix, kp_at=None):
    env = dict(os.environ)
    if kp_at is not None:
        env["KP_AT"] = str(kp_at)
    r = subprocess.run([str(exe), str(root), "copy", prefix], env=env, capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default="gcc")
    a = ap.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the posix layer's checks run on Linux")
        return 0
    failures = []
    with tempfile.TemporaryDirectory(prefix="save-copy-kill-") as tmp:
        tmp = Path(tmp)
        exe = build(a.cc, tmp)
        start = tmp / "start"
        start.mkdir()
        if subprocess.run([str(exe), str(start), "seed"]).returncode:
            raise SystemExit("FAIL: the save was not made")
        # the folder a game has after a few copies: a first- copy and KEEP numbered ones (the next numbered copy prunes the oldest)
        rc, out = run(exe, start, "first-")
        assert rc == 0, out
        for _ in range(KEEP + 1):
            rc, out = run(exe, start, "-")
            assert rc == 0, out
        backup0 = start / "user" / "coop-backup"
        assert not audit(backup0, "start", failures) and not failures, failures
        trials = {}
        for kind, prefix in (("numbered copy", "-"), ("first copy", "first-")):
            probe = tmp / "probe"
            shutil.rmtree(probe, ignore_errors=True)
            shutil.copytree(start, probe, symlinks=True)
            rc, out = run(exe, probe, prefix, kp_at=0)
            points = int(out.split()[1])
            assert rc == 0 and points > 20, (rc, out)
            leftovers = 0
            for n in range(1, points + 1):
                trial = tmp / "trial"
                shutil.rmtree(trial, ignore_errors=True)
                shutil.copytree(start, trial, symlinks=True)
                rc, out = run(exe, trial, prefix, kp_at=n)
                label = "%s killed at point %d of %d" % (kind, n, points)
                if rc != -signal.SIGKILL:
                    failures.append("%s: the process was not killed (exit %s)" % (label, rc))
                    continue
                partial = audit(trial / "user" / "coop-backup", label, failures)
                leftovers += bool(partial)
                # the next start's copy: whole, and nothing interrupted left behind
                rc, out = run(exe, trial, "first-")
                if rc != 0:
                    failures.append("%s: the copy after it failed (%s)" % (label, out))
                again = audit(trial / "user" / "coop-backup", label + ", then the next copy", failures)
                if again:
                    failures.append("%s: the next copy left %s" % (label, again))
            trials[kind] = (points, leftovers)
        shutil.rmtree(tmp / "trial", ignore_errors=True)
    if failures:
        for f in failures[:12]:
            print("FAIL: " + f)
        print("FAIL: %d problems in all (first 12 shown)" % len(failures))
        return 1
    print("PASS: killed at each of %s kill points (numbered copy and first copy): only whole copies under named folders, "
          "interrupted work only as .partial-, and the next copy clears it" % " + ".join(str(v[0]) for v in trials.values()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
