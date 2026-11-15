"""Temporary profile storage and actual nn::fs mount/path routing, without game data.
Run with --mutation links|hardlinks|ticket|mount|notes to remove one guard; the same test must fail.
"""
import argparse
import hashlib
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


FIXTURE = r'''
#include "coop_profile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include <strings.h>
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
#define AcquireSRWLockExclusive(x) ((void)(x))
#define ReleaseSRWLockExclusive(x) ((void)(x))
#define AcquireSRWLockShared(x) ((void)(x))
#define ReleaseSRWLockShared(x) ((void)(x))
static int CreateDirectoryA(const char *p, void *unused) {
    (void)unused; char b[1024]; snprintf(b, sizeof b, "%s", p);
    for (char *c = b; *c; c++) if (*c == '\\') *c = '/';
    return mkdir(b, 0700) == 0;
}
#define INVALID_FILE_ATTRIBUTES 0xffffffffUL
static unsigned long GetFileAttributesA(const char *p) {
    char b[1024]; snprintf(b, sizeof b, "%s", p);
    for (char *c = b; *c; c++) if (*c == '\\') *c = '/';
    struct stat s;
    return stat(b, &s) ? INVALID_FILE_ATTRIBUTES : S_ISDIR(s.st_mode) ? 16 : 128;
}
#endif
#define HOS_FS_PATH 1024
#define FS_PATH_MAX 0x302
static const char *hos_user_dir;
static void hos_log(const char *fmt, ...) { (void)fmt; }
static int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
typedef struct { char name[32]; char root[HOS_FS_PATH]; int writable; } Mount;
static Mount mounts[16];
static int nmounts;
static SRWLOCK mount_lock = SRWLOCK_INIT;
static uint64_t args[8], result;
#define HLE(name) static void name(void)
#define ARG(n) args[n]
#define GP(a) ((void *)(uintptr_t)(a))
#define G64(a) (*(uint64_t *)GP(a))
#define G32(a) (*(uint32_t *)GP(a))
#define RET(v) (result = (uint64_t)(v))
#define R_NOT_MOUNTED 1
#define R_PATH_NOT_FOUND 0x202
static const char *gstr(uint64_t a) { return (const char *)(uintptr_t)a; }
static void save_mounted(const char *p) { if (!strstr(p, "coop-sessions")) exit(13); }
static int cache_list_pos;
/* ACTUAL */
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_user_dir = argv[1];
    if (!coop_profile_init(argv[1], argc > 3 ? argv[3] : NULL)) return 3;
    if (!strcmp(argv[2], "prepare")) {
        if (!coop_profile_prepare()) return 4;
        puts(coop_profile_restart_token());
    } else if (!strcmp(argv[2], "failed")) {
        if (!coop_profile_prepare()) return 4;
        puts(coop_profile_restart_token()); coop_profile_restart_failed();
    } else if (!strcmp(argv[2], "mount")) {
        char out[1024]; int writable;
        if (!coop_profile_active() || !user_mount("save", "save/profile") ||
            !host_path("save:/slot_00/progress.sav", out, sizeof out, &writable) || !writable) return 5;
        for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
        puts(out);
        if (!user_mount("temp", "temp") || !user_mount("cache", "cache\\0")) return 6;
        if (!host_path("temp:/new", out, sizeof out, &writable) || !strstr(out, "coop-sessions")) return 7;
        if (!host_path("cache:/new", out, sizeof out, &writable) || !strstr(out, "coop-sessions")) return 8;
        if (host_path("save:/../outside", out, sizeof out, &writable)) return 9;
        uint64_t uid[2] = {1, 0};
        args[0] = (uintptr_t)"native"; args[1] = (uintptr_t)uid;
        _ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE(); if (result) return 14;
        _ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE(); if (!result) return 15;
        args[0] = (uintptr_t)"readonly"; args[2] = (uintptr_t)uid;
        _ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE(); if (result) return 16;
        args[0] = (uintptr_t)"scratch";
        _ZN2nn2fs21MountTemporaryStorageEPKc(); if (result) return 17;
        args[0] = (uintptr_t)"cached"; args[1] = 7;
        _ZN2nn2fs17MountCacheStorageEPKci(); if (result) return 18;
        args[0] = 7; _ZN2nn2fs18CreateCacheStorageEill(); if (result) return 19;
        uint32_t listed[128] = {0}, count = 0;
        args[0] = (uintptr_t)&count; args[1] = (uintptr_t)listed; args[3] = 16;
        _ZN2nn2fs20ReadCacheStorageListEPiPNS0_16CacheStorageInfoENS0_22CacheStorageListHandleEi();
        if (count != 2) return 20;
        if (!coop_profile_return() || strcmp(coop_profile_restart_token(), "normal")) return 10;
    } else if (!strcmp(argv[2], "normal")) {
        if (coop_profile_active() || strcmp(coop_profile_root(), argv[1])) return 11;
        puts(coop_profile_root());
    } else if (!strcmp(argv[2], "safe")) {
        return coop_profile_path_safe(argv[4]) ? 0 : 12;
    } else if (!strcmp(argv[2], "note")) {   /* what a refused (or accepted) copy tells the player: the Co-op tab's save note */
        const int ok = coop_profile_prepare();
        printf("%d|%s\n", ok, coop_profile_note());
    } else return 2;
    return 0;
}
'''


def hashes(root):
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=["links", "hardlinks", "ticket", "mount", "notes"])
    a = p.parse_args()
    root = a.source_root
    fs = (root / "host/nn_fs.c").read_text()
    actual = "\n".join(block(fs, x) for x in ["static const char *fs_user_dir(", "static int mount(",
                         "static int guest_path_ok(", "static int host_path(", "static void make_dirs(", "static int user_mount("])
    for name in ("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", "_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE",
                 "_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE", "_ZN2nn2fs21MountTemporaryStorageEPKc",
                 "_ZN2nn2fs17MountCacheStorageEPKci", "_ZN2nn2fs18CreateCacheStorageEill",
                 "_ZN2nn2fs20ReadCacheStorageListEPiPNS0_16CacheStorageInfoENS0_22CacheStorageListHandleEi"):
        actual += "\n" + block(fs, "HLE(" + name + ")")
    start = fs.index("static const wchar_t *fs_wide(")
    end = fs.index("\n#endif\n\nconst char *hos_romfs_dir", start)
    actual = "#ifdef _WIN32\n" + fs[start:end] + "\n#endif\n" + actual
    source = (root / "host/coop_profile.c").read_text()
    if a.mutation == "links":
        source = source.replace("if (lstat(p, &s))", "if (stat(p, &s))").replace("if (a & FILE_ATTRIBUTE_REPARSE_POINT) return -1;", "")
    elif a.mutation == "hardlinks":   # every check of a file's link count, in the path check and after an open, on both systems
        source = re.sub(r"\b(?:s|st|info)\.(?:st_nlink|nNumberOfLinks) == 1", "1", source)
        assert source != (root / "host/coop_profile.c").read_text()
    elif a.mutation == "ticket":
        source = source.replace(" || memcmp(want, got, 32)", "")
    elif a.mutation == "mount":
        actual = actual.replace("return p[0] ? p : hos_user_dir;", "(void)p; return hos_user_dir;")
    elif a.mutation == "notes":   # a refused copy tells the player nothing
        source = source.replace('snprintf(note, sizeof note, "Copy refused: %s.", why);', "(void)why;")
        assert source != (root / "host/coop_profile.c").read_text()
    with tempfile.TemporaryDirectory(prefix="coop-profile-") as t:
        tmp = Path(t)
        c = tmp / "profile.c"
        c.write_text(source)
        fixture = tmp / "fixture.c"
        fixture.write_text(FIXTURE.replace("/* ACTUAL */", actual))
        exe = tmp / "profile.exe"
        libs = ["-lws2_32", "-lbcrypt", "-liphlpapi"] if os.name == "nt" else ["-pthread"]
        subprocess.run([a.cc, "-std=c11", "-D_GNU_SOURCE", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-I" + str(root / "host"), str(fixture), str(c), str(root / "host/coop_net.c"),
                        str(root / "host/coop_proto.c"), str(root / "third_party/monocypher/monocypher.c"),
                        "-o", str(exe)] + libs, check=True)
        user = tmp / "user"  # ASCII argv works even without a Windows UTF-8 process manifest.
        slot = user / "save/profile/slot_00"
        slot.mkdir(parents=True)
        (slot / "progress.sav").write_bytes(bytes(range(256)) * 720)
        (slot / "caption.sav").write_bytes(b"authored caption")
        (user / "save/profile/account.sav").write_bytes(b"local account")
        (user / "save/profile/unicode-é.sav").write_bytes(b"UTF-8 filename")
        (user / "coop-keys").mkdir()
        (user / "coop-keys/private").write_bytes(b"must not copy")
        before = hashes(user / "save")

        def run(action, token=None, expect=0, extra=()):
            cmd = [str(exe), str(user), action]
            if token is not None: cmd.append(token)
            r = subprocess.run(cmd + list(extra), capture_output=True, text=True)
            assert (r.returncode == 0) == (expect == 0), (action, r.returncode, r.stdout, r.stderr)
            return r.stdout.strip()

        failed = run("failed")
        assert not (user / "coop-sessions" / failed / "restart.ticket").exists()
        run("normal")
        token = run("prepare")
        session = user / "coop-sessions" / token
        assert not (session / "user/coop-keys").exists()
        copied = Path(run("mount", token))
        assert copied != slot / "progress.sav" and copied.read_bytes() == (slot / "progress.sav").read_bytes()
        copied.write_bytes(b"temporary autosave")
        run("normal")
        run("mount", token, expect=1)  # one-use ticket cannot resume after an ordinary restart/crash
        token = run("prepare")
        (user / "coop-sessions" / token / "user/save/profile/slot_00/progress.sav").write_bytes(b"altered")
        run("mount", token, expect=1)
        run("normal")
        run("mount", "../outside", expect=1)
        outside = tmp / "outside"
        outside.mkdir()
        if os.name != "nt":
            (slot / "escape").symlink_to(outside, target_is_directory=True)
            run("prepare", expect=1)
            run("safe", "", expect=1, extra=[str(slot / "escape/new")])
            (slot / "escape").unlink()
        else:
            # Windows: a junction (made without any privilege) is the link that leaves the profile (docs/coop.md, "Links, junctions,
            # reparse points and multiply-linked files")
            junction = slot / "escape"
            subprocess.run(["cmd", "/c", "mklink", "/J", str(junction), str(outside)], check=True, capture_output=True)
            run("prepare", expect=1)
            run("safe", "", expect=1, extra=[str(junction / "new")])
            os.rmdir(junction)
        # A second name of a file (a hard link) is the multiply-linked file of the same section, on both systems: the copy refuses it and
        # so does the path check (that is what the game's writes in a temporary copy are held to, host/nn_fs.c host_path), for both names
        # and for an empty file too, which a copy never opens to read; with the extra names gone the profile copies again.
        second = slot / "second-name.sav"
        os.link(slot / "progress.sav", second)
        run("prepare", expect=1)
        run("safe", "", expect=1, extra=[str(second)])
        run("safe", "", expect=1, extra=[str(slot / "progress.sav")])
        second.unlink()
        run("safe", "", extra=[str(slot / "progress.sav")])
        (slot / "empty.sav").write_bytes(b"")
        os.link(slot / "empty.sav", slot / "empty-two.sav")
        run("prepare", expect=1)
        run("safe", "", expect=1, extra=[str(slot / "empty-two.sav")])
        (slot / "empty-two.sav").unlink()
        (slot / "empty.sav").unlink()
        run("prepare")
        assert hashes(user / "save") == before
        assert not (user / "cache").exists() and not (user / "temp").exists()

        # What the player is told. A refused copy says why on the Co-op tab's own line (coop_profile_note, host/coop_menu.c save_note), so the
        # two presses never end in silence: a link or junction, a file with two names, the 16-copy limit, a save too big for the kept copies, too
        # many files, a coop-sessions that is not a folder. Each case is a fresh user folder with its own copy of the save.
        def fresh(name):
            u = tmp / name
            shutil.copytree(user / "save", u / "save")
            return u

        def note(u):
            r = subprocess.run([str(exe), str(u), "note"], capture_output=True, text=True)
            assert r.returncode == 0, (u, r.returncode, r.stdout, r.stderr)
            ok, _, text = r.stdout.strip().partition("|")
            return int(ok), text

        def refused(u, *words):
            ok, text = note(u)
            assert ok == 0 and text.startswith("Copy refused: ") and all(w in text for w in words), (u.name, ok, text, words)
            assert len(text) <= 72, (u.name, len(text), text)   # the tab's note line shows about 73 characters, then "..." (a window picture of the Windows game)
            assert not any((u / "coop-sessions").glob("*/*")) if (u / "coop-sessions").is_dir() else True   # nothing was copied

        ok, text = note(fresh("note-good"))
        assert ok == 1 and text.startswith("Copy ready"), (ok, text)
        u = fresh("note-link")
        if os.name != "nt":
            (u / "save/profile/slot_00/escape").symlink_to(outside, target_is_directory=True)
        else:
            subprocess.run(["cmd", "/c", "mklink", "/J", str(u / "save/profile/slot_00/escape"), str(outside)], check=True, capture_output=True)
        refused(u, "link", "junction")
        u = fresh("note-two-names")
        os.link(u / "save/profile/slot_00/progress.sav", u / "save/profile/slot_00/second-name.sav")
        refused(u, "two names")
        for kept, expect in ((15, 1), (16, 0)):
            u = fresh("note-kept-%d" % kept)
            for i in range(kept):
                (u / "coop-sessions" / ("%032x" % i)).mkdir(parents=True)
            if expect:
                ok, text = note(u)
                assert ok == 1 and text.startswith("Copy ready"), (kept, ok, text)
            else:
                refused(u, "16")
        u = fresh("note-big-copies")   # 33 MiB: the original and the working copy together are over the kept copies' 64 MiB
        (u / "save/profile/big.sav").write_bytes(bytes(33 * 1024 * 1024))
        refused(u, "64 MiB")
        u = fresh("note-big-file")
        (u / "save/profile/big.sav").write_bytes(bytes(65 * 1024 * 1024))
        refused(u, "64 MiB")
        u = fresh("note-many")
        for i in range(4097):
            (u / "save/profile/slot_00" / ("f%04d.sav" % i)).write_bytes(b"")
        refused(u, "4096")
        u = fresh("note-store")
        (u / "coop-sessions").write_bytes(b"not a folder")
        refused(u, "coop-sessions")
        print("PASS: copy/restart/return, original byte hashes, private keys excluded, tampered/one-use/crash tickets, all user mounts, links and traversal, and a reason on the Co-op tab for every refused copy")


if __name__ == "__main__":
    main()
