"""The process sandbox (host/sandbox_plan.h's decisions, host/sandbox_linux.c applying them; docs/dev/reference/sandbox.md), with no
kernel call:

- HOS_SANDBOX's values (unset and 1: every run confined; 0 and its other words: off; strict) and when the game confines
  itself (every mode but off);
- what each Landlock ABI number lets the game restrict (the rights handled, TCP, signals from 6, abstract sockets from 9,
  TSYNC from 8) and what it says stays open: the session bus below 9, and on every ABI X11, PulseAudio, PipeWire;
- the rules for made-up folders: devices by class (never /dev/uinput or a tty), the user folder listed with only the game's
  folders in it written (never the launcher's launcher/), single files written in place, the player's .nup read alone,
  the renderer's shader store written, /dev/shm only under Steam, Mesa's shader cache the game's own unless one is named,
  every right masked to the ABI; a switch's folder never the root, the home or above it;
- the seccomp filter, run here by a BPF interpreter of this test's own on x86-64's and aarch64's call numbers: sockets but
  UNIX and netlink refused, io_uring and clone3 ENOSYS, clone and unshare with a namespace flag, setns, userfaultfd, the
  keyrings' calls, perf_event_open and bpf EPERM, a thread's and a process's clone allowed;
- host/sandbox_linux.c itself, built with HOS_SANDBOX_TEST over a made-up game folder, home and launcher layout: the kernel's
  calls are a stand-in that refuses what Landlock refuses (a folder's right on a file, a right the ruleset does not handle)
  and records the rules. Checked: it confines every run with no mod at all, and not with HOS_SANDBOX=0; the files the game
  writes under the launcher's --user and in an installed bin/ layout against the rules (the mods' stores' modstore/, the
  input recordings' recordings/; the settings, mods.json (the game folder's, as the loader finds it), the items' journal in
  the user folder and language.txt written in place, each made first; HOS_MODS_LIST's list in place of the game folder's;
  mods-trust.json beside the list, read alone); the user folder main() chose when started with nothing; the .nup the game
  files' index names; what it must not write or read (launcher/, longshot_env.txt, the executable, the stamp), TSYNC asked
  on ABI 8 and the fallback when refused, a refused socket rule skipped alone, a restart's broker meaning no second layer
  only when the kernel says the run before confined the process whole (else it confines itself again), and the folders made
  before their rules;
- host/hos_main.c tells the game side whether a player's script may start (game_set_confined: files and the network both
  confined, never one of the two, and on Linux Landlock ABI 9 or later, which closes the session bus; below it, held with
  the log saying why, a restart's too), and the game side's own reading of HOS_SANDBOX=0 (game/crates/longshot-game/src/runtime.rs) takes the
  words host/sandbox_plan.h's sbx_mode_of takes as off, and no other;
- in the source: the broker's main before the mod tool and the crash helper in main(), the user folder chosen and the
  sandbox started before SDL's first thread, HOS_SANDBOX refused from longshot_env.txt, its row in gpu/vk/switches.def.

    python -I -B tests/test_sandbox_linux.py [--cc gcc]
"""
import argparse
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the sandbox here is Linux's (Landlock, seccomp); Windows' is tests/test_sandbox_windows.py's"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

PLAN_DRIVER = r"""
#include "sandbox_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void rules(int abi, int nvidia, int steam) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.xdg_cache_home = "/home/p/.cache";
    in.xdg_data_home = "/home/p/.local/share";
    in.xdg_config_home = "/home/p/.config";
    in.xdg_runtime_dir = "/run/user/1000";
    in.game_dir = "/home/p/Games/Longshot";
    in.exe_dir = "/home/p/Games/Longshot/bin";
    in.user_dirs[0] = "/home/p/.local/share/longshot";
    in.writable_files[0] = "/home/p/.local/share/longshot/longshot_options.ini";
    in.writable_files[1] = "/home/p/Games/Longshot/language.txt";
    in.read_only[0] = "/home/p/Games/Longshot/romfs";
    in.read_only[1] = "relative/ignored";
    in.nup = "/home/p/Downloads/game.nup";
    in.shader_store = "/home/p/.cache/longshot/shaders";
    in.nvidia = nvidia;
    in.steam = steam;
    in.dev_nodes[0] = "/dev/nvidia0";
    in.dev_nodes[1] = "/dev/hidraw3";
    in.dev_nodes[2] = "/dev/uinput";
    in.dev_nodes[3] = "/dev/tty1";
    in.vk_paths = "/home/p/icd/a.json:/opt/vk";
    in.ld_preload = "/home/p/.local/share/Steam/ubuntu12_64/gameoverlayrenderer.so";
    in.lib_dirs[0] = "/home/p/.local/share/Steam/ubuntu12_64";
    in.wayland_display = "wayland-1";
    in.pulse_server = "unix:/run/pressure-vessel/pulse/native";
    in.dbus_proxy = "/run/user/1000/longshot-bus-42/bus";
    static const char *names[] = {"bus", "wayland-0", "wayland-0.lock", "wayland-1", "pipewire-0", "pipewire-0-manager", "pulse",
                                  "discord-ipc-0", "gamescope-0", NULL};
    for (int i = 0; names[i]; i++) in.runtime_entries[i] = names[i];
    static SbxRule out[256];
    int dropped = -1;
    const SbxAbiPlan p = sbx_abi_plan(abi);
    const int n = sbx_rules_build(&in, p.fs, out, 256, &dropped);
    printf("dropped %d\n", dropped);
    for (int i = 0; i < n; i++) printf("rule %llu %s\n", (unsigned long long)out[i].access, out[i].path);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "abi")) {
        for (int abi = -1; abi <= 11; abi++) {
            const SbxAbiPlan p = sbx_abi_plan(abi);
            printf("abi %d %d %llu %llu %llu %u\n", abi, p.abi, (unsigned long long)p.fs, (unsigned long long)p.net,
                   (unsigned long long)p.scoped, p.restrict_flags);
            for (int i = 0; sbx_abi_open(&p, i); i++) printf("open %d %s\n", abi, sbx_abi_open(&p, i));
        }
    } else if (!strcmp(argv[1], "rules")) {
        rules(atoi(argv[2]), atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 0);
    } else if (!strcmp(argv[1], "bpf")) {
        SbxBpf prog[64];
        const unsigned arch = (unsigned)strtoul(argv[2], NULL, 0);
        const int n = sbx_seccomp_build(arch, prog, 64);
        printf("n %d\n", n);
        for (int i = 0; i < n; i++) printf("insn %u %u %u %u\n", prog[i].code, prog[i].jt, prog[i].jf, prog[i].k);
        printf("small %d\n", sbx_seccomp_build(arch, prog, 4));
    } else if (!strcmp(argv[1], "mode")) {
        static const char *vals[] = {"", "1", "0", "off", "OFF", "false", "no", "strict", "STRICT", "yes", "on", "2",
                                     "a-very-long-value-indeed", NULL};
        printf("mode null %d\n", sbx_mode_of(NULL));
        for (int i = 0; vals[i]; i++) printf("mode [%s] %d\n", vals[i], sbx_mode_of(vals[i]));
        for (int m = 0; m < 4; m++) printf("confine %d %d\n", m, sbx_should_confine(m));
        static const char *dirs[] = {"/", "/home", "/home/p", "/home/p/", "/home/p/shots", "/usr", "/tmp", "/tmp/x", "/home/p/../x", "rel", NULL};
        for (int i = 0; dirs[i]; i++) printf("narrow %s %d\n", dirs[i], sbx_folder_narrow(dirs[i], "/home/p"));
    }
    return 0;
}
"""

# host/sandbox_linux.c over a stand-in kernel. The rules are recorded by the path their fd names, as the kernel takes them
APPLY_DRIVER = r"""
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <windows.h>   /* (host/posix's: DWORD, GetModuleFileNameA) */

int hos_sandbox_start(int argc, char **argv);
const char *hos_sandbox_said(void);
const char *hos_user_dir;   /* (host/nn_fs.c's: the user folder main() chose before the sandbox, T_USER_DIR here) */
/* (host/nn_fs.c's: HOS_SAVE_DIR's folder, chosen and made before the sandbox; T_SAVE_DIR here, made by the case) */
const char *hos_save_dir_chosen(void) { return getenv("T_SAVE_DIR") && *getenv("T_SAVE_DIR") ? getenv("T_SAVE_DIR") : NULL; }
int hos_sandbox_confined(void);
int hos_sandbox_network_closed(void);
int hos_sandbox_lets_scripts(void);

DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) {
    (void)m;
    return (DWORD)snprintf(out, cap, "%s", getenv("T_EXE"));
}
const char *hos_options_file(void) { return getenv("T_OPTIONS") ? getenv("T_OPTIONS") : ""; }
void hos_log(const char *fmt, ...) { (void)fmt; }
static int write_text(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}
int hos_atomic_write(const char *path, const void *data, size_t size) { return write_text(path, data, size); }
int hos_atomic_copy_file(const char *from, const char *to) {
    FILE *f = fopen(from, "rb");
    if (!f) return 0;
    char buf[65536];
    const size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return write_text(to, buf, n);
}
void hos_language_txt_ensure(void) {
    char path[4096];
    snprintf(path, sizeof path, "%s/language.txt", getenv("T_GAME"));
    if (access(path, F_OK)) write_text(path, "en-US\n", 6);
}
int hos_broker_launch(const char *game) { printf("broker %s\n", game); return 1; }
void hos_broker_trust_file(const char *path) { printf("trust %s\n", path); }
int hos_broker_adopted(void) { return getenv("T_ADOPTED") != NULL; }
int hos_broker_dbus_proxy(char *out, size_t cap) {   /* (T_DBUS: the filter's socket the stand-in broker names; made here) */
    const char *p = getenv("T_DBUS");
    if (!p) return 0;
    FILE *f = fopen(p, "w");
    if (f) fclose(f);
    snprintf(out, cap, "%s", p);
    return 1;
}
int sbx_test_prctl(int op, unsigned long arg) { (void)op, (void)arg; return 0; }
/* (a restart's look at the kernel: T_KERNEL_CONFINED, the run before confined this process whole, so a network socket and
   a write of the trust file are refused as seccomp and Landlock refuse them; else the real calls) */
int sbx_test_socket(int domain, int type, int protocol) {
    if (getenv("T_KERNEL_CONFINED") && (domain == 2 || domain == 10)) return errno = EACCES, -1;
    return socket(domain, type, protocol);
}
int sbx_test_open(const char *path, int flags) {
    if (getenv("T_KERNEL_CONFINED") && (flags & O_ACCMODE) != O_RDONLY) return errno = EACCES, -1;
    return open(path, flags);
}

struct attr { uint64_t fs, net, scoped; };
struct beneath { uint64_t access; int32_t fd; } __attribute__((packed));
static uint64_t handled;
#define FILE_RIGHTS ((1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 14) | (1ull << 15) | (1ull << 16))
long sbx_test_syscall(long nr, ...) {
    va_list ap;
    va_start(ap, nr);
    long r = 0;
    if (nr == 444) {
        struct attr *a = va_arg(ap, struct attr *);
        (void)va_arg(ap, size_t);
        const unsigned flags = va_arg(ap, unsigned);
        if (!a && flags == 1) r = atoi(getenv("T_ABI"));
        else handled = a->fs, r = 900, printf("ruleset %llu %llu %llu\n", (unsigned long long)a->fs, (unsigned long long)a->net,
                                              (unsigned long long)a->scoped);
    } else if (nr == 445) {
        (void)va_arg(ap, int);
        (void)va_arg(ap, int);
        struct beneath *b = va_arg(ap, struct beneath *);
        struct stat st;
        char link[64], path[4096];
        snprintf(link, sizeof link, "/proc/self/fd/%d", b->fd);
        const ssize_t k = readlink(link, path, sizeof path - 1);
        path[k > 0 ? k : 0] = 0;
        const int dir = fstat(b->fd, &st) == 0 && S_ISDIR(st.st_mode);
        if ((!dir && (b->access & ~FILE_RIGHTS)) || (b->access & ~handled) || !b->access) r = -1, errno = EINVAL;
        else if (getenv("T_REFUSE_RESOLVE_FILE") && !dir && (b->access & (1ull << 16))) r = -1, errno = EINVAL;
        else printf("rule %llu %s\n", (unsigned long long)b->access, path);
    } else if (nr == 446) {
        (void)va_arg(ap, int);
        const unsigned flags = va_arg(ap, unsigned);
        printf("restrict %u\n", flags);
        if (getenv("T_REFUSE_TSYNC") && (flags & 8)) r = -1, errno = EINVAL;
    } else {   /* (seccomp) */
        (void)va_arg(ap, unsigned);
        const unsigned flags = va_arg(ap, unsigned);
        printf("seccomp %u\n", flags);
        if (getenv("T_REFUSE_SECCOMP")) r = -1, errno = EINVAL;   /* (a container whose own filter refuses seccomp(2)) */
    }
    va_end(ap);
    return r;
}
int main(int argc, char **argv) {
    hos_user_dir = getenv("T_USER_DIR");
    const int r = hos_sandbox_start(argc, argv);
    printf("result %d confined %d net %d\n", r, hos_sandbox_confined(), hos_sandbox_network_closed());
    printf("scripts %d\n", hos_sandbox_lets_scripts());
    printf("mesa %s\n", getenv("MESA_SHADER_CACHE_DIR") ? getenv("MESA_SHADER_CACHE_DIR") : "-");
    printf("dbus %s\n", getenv("DBUS_SESSION_BUS_ADDRESS") ? getenv("DBUS_SESSION_BUS_ADDRESS") : "-");
    for (const char *s = hos_sandbox_said(); *s;) {
        const char *e = strchr(s, '\n');
        printf("said %.*s\n", e ? (int)(e - s) : (int)strlen(s), s);
        if (!e) break;
        s = e + 1;
    }
    return 0;
}
"""

FS_EXECUTE, FS_WRITE_FILE, FS_READ_FILE, FS_READ_DIR = 1 << 0, 1 << 1, 1 << 2, 1 << 3
FS_MAKE_REG, FS_MAKE_DIR, FS_REFER, FS_TRUNCATE, FS_IOCTL_DEV, FS_RESOLVE_UNIX = 1 << 8, 1 << 7, 1 << 13, 1 << 14, 1 << 15, 1 << 16
X86_64, AARCH64, I386 = 0xC000003E, 0xC00000B7, 0x40000003
SOCKET = {X86_64: 41, AARCH64: 198}
# (the kernel's numbers: arch/x86/entry/syscalls/syscall_64.tbl, include/uapi/asm-generic/unistd.h)
CALLS = {X86_64: {"clone": 56, "clone3": 435, "unshare": 272, "setns": 308, "userfaultfd": 323, "keyctl": 250, "add_key": 248,
                  "request_key": 249, "perf_event_open": 298, "bpf": 321},
         AARCH64: {"clone": 220, "clone3": 435, "unshare": 97, "setns": 268, "userfaultfd": 282, "keyctl": 219, "add_key": 217,
                   "request_key": 218, "perf_event_open": 241, "bpf": 280}}
ALLOW, ERRNO = 0x7FFF0000, 0x00050000
EPERM, EACCES, ENOSYS = 1, 13, 38
SIGCHLD, CLONE_VM, CLONE_FS, CLONE_FILES, CLONE_VFORK = 17, 0x100, 0x200, 0x400, 0x4000
PTHREAD_FLAGS = 0x3D0F00   # (glibc's clone for a thread: VM, FS, FILES, SIGHAND, THREAD, SYSVSEM, SETTLS, the TIDs)
CLONE_NEWTIME, CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS = 0x80, 0x20000, 0x2000000, 0x4000000
CLONE_NEWIPC, CLONE_NEWUSER, CLONE_NEWPID, CLONE_NEWNET = 0x8000000, 0x10000000, 0x20000000, 0x40000000
W = FS_WRITE_FILE


def run(exe, *args, env=None):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, check=True, timeout=60, env=env).stdout.splitlines()


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def bpf_run(prog, arch, nr, arg0=0):
    """Classic BPF as seccomp runs it: struct seccomp_data {int nr; u32 arch; u64 ip; u64 args[6]}, little-endian"""
    data = struct.pack("<iIQ6Q", nr, arch, 0, arg0, 0, 0, 0, 0, 0)
    a, pc, steps = 0, 0, 0
    while True:
        steps += 1
        check(steps < 1000 and 0 <= pc < len(prog), "the filter runs off its end or loops")
        code, jt, jf, k = prog[pc]
        if code == 0x20:
            check(k + 4 <= len(data) and k % 4 == 0, "a load outside seccomp_data")
            a = struct.unpack_from("<I", data, k)[0]
            pc += 1
        elif code == 0x54:
            a &= k
            pc += 1
        elif code == 0x15:
            pc += 1 + (jt if a == k else jf)
        elif code == 0x35:
            pc += 1 + (jt if a >= k else jf)
        elif code == 0x06:
            return k
        else:
            raise SystemExit("FAIL: an instruction this filter should not have: %#x" % code)


def allowed(rules, path):
    """The rights rules give path: a rule covers its path and, for a folder, what is under it"""
    have = 0
    for acc, p in rules:
        if path == p or path.startswith(p.rstrip("/") + "/"):
            have |= acc
    return have


def test_mode(exe):
    out = {}
    for line in run(exe, "mode"):
        key, value = line.rsplit(" ", 1)
        out[key] = int(value)
    AUTO, ON, OFF, STRICT = 3, 1, 0, 2
    want = {"mode null": AUTO, "mode []": AUTO, "mode [1]": ON, "mode [0]": OFF, "mode [off]": OFF, "mode [OFF]": OFF,
            "mode [false]": OFF, "mode [no]": OFF, "mode [strict]": STRICT, "mode [STRICT]": STRICT, "mode [yes]": ON,
            "mode [on]": ON, "mode [2]": AUTO, "mode [a-very-long-value-indeed]": AUTO}
    check(all(out[k] == v for k, v in want.items()), "HOS_SANDBOX's values: %s" % out)
    for m, c in ((OFF, 0), (ON, 1), (STRICT, 1), (AUTO, 1)):
        check(out["confine %d" % m] == c, "when to confine: mode %d (every mode but off)" % m)
    for d, ok in (("/", 0), ("/home", 0), ("/home/p", 0), ("/home/p/", 0), ("/home/p/shots", 1), ("/usr", 0), ("/tmp", 0),
                  ("/tmp/x", 1), ("/home/p/../x", 0), ("rel", 0)):
        check(out["narrow %s" % d] == ok, "a switch's folder %s" % d)


def test_abi(exe):
    plans, opened = {}, {}
    for line in run(exe, "abi"):
        word, rest = line.split(" ", 1)
        if word == "abi":
            abi, eff, fs, net, scoped, flags = map(int, rest.split())
            plans[abi] = (eff, fs, net, scoped, flags)
        else:
            abi, text = rest.split(" ", 1)
            opened.setdefault(int(abi), []).append(text)
    check(plans[-1] == (0, 0, 0, 0, 0) and plans[0] == (0, 0, 0, 0, 0), "no Landlock: nothing handled")
    check(plans[1][1] == (1 << 13) - 1, "ABI 1: EXECUTE to MAKE_SYM")
    for abi in range(1, 12):
        eff, fs, net, scoped, flags = plans[abi]
        check(eff == min(abi, 9), "ABI %d is capped at the newest known, 9" % abi)
        check(bool(fs & FS_REFER) == (abi >= 2), "REFER from ABI 2 (%d)" % abi)
        check(bool(fs & FS_TRUNCATE) == (abi >= 3), "TRUNCATE from ABI 3 (%d)" % abi)
        check((net == 3) == (abi >= 4) and (net == 0) == (abi < 4), "TCP bind and connect from ABI 4 (%d)" % abi)
        check(bool(fs & FS_IOCTL_DEV) == (abi >= 5), "IOCTL_DEV from ABI 5 (%d)" % abi)
        check(bool(scoped & 2) == (abi >= 6), "signals scoped from ABI 6 (%d)" % abi)
        check(bool(scoped & 1) == (abi >= 9), "abstract sockets scoped from ABI 9 only: obs-vkcapture below it (%d)" % abi)
        check((flags == 8) == (abi >= 8) and (flags == 0) == (abi < 8), "TSYNC from ABI 8 (%d)" % abi)
        check(bool(fs & FS_RESOLVE_UNIX) == (abi >= 9), "RESOLVE_UNIX from ABI 9 (%d)" % abi)
    for abi in range(0, 12):
        texts = " | ".join(opened.get(abi, []))
        check(("session bus" in texts) == (abi < 9), "the session bus said open below ABI 9 only (%d)" % abi)
        check(("ioctls" in texts) == (abi < 5), "device ioctls said open below ABI 5 only (%d)" % abi)
        check(("TCP" in texts) == (abi < 4), "inherited TCP said open below ABI 4 only (%d)" % abi)
        for always in ("XTEST", "PulseAudio", "PipeWire", "GPU"):
            check(always in texts, "%s said open on every ABI (%d)" % (always, abi))
    check(any("Landlock is not in this kernel" in t for t in opened[0]), "no Landlock is said")


def test_rules(exe):
    def rules_for(abi, nvidia=0, steam=0):
        out = run(exe, "rules", abi, nvidia, steam)
        check(out[0] == "dropped 0", "no rule dropped")
        return [(int(line.split(" ", 2)[1]), line.split(" ", 2)[2]) for line in out[1:]]
    r9 = rules_for(9)
    paths = [p for _, p in r9]
    check(len(paths) == len(set(paths)), "one rule a path (merged)")
    check(all(p.startswith("/") for p in paths) and "relative/ignored" not in paths, "whole paths only")
    game, user = "/home/p/Games/Longshot", "/home/p/.local/share/longshot"
    check(allowed(r9, game + "/image.bin") & FS_READ_FILE and allowed(r9, game + "/bin/longshot") & FS_EXECUTE, "the game folder read and run")
    for path in ("image.bin", "longshot_env.txt", "longshot_version.txt", "bin/longshot", "romfs/x", "mods/m/mod.json", "new"):
        check(not allowed(r9, game + "/" + path) & (W | FS_MAKE_REG), "the game folder's %s not written" % path)
    for sub in ("cache", "logs", "bug-reports", "modcache", "perf_pending", "perf_sent", "user"):
        check(allowed(r9, game + "/" + sub + "/f") & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the game folder's %s/ written" % sub)
    check(allowed(r9, game + "/language.txt") & W and not allowed(r9, game + "/language.txt") & FS_MAKE_REG, "language.txt written in place")
    for sub in ("save/0/x", "temp/x", "cache/0/x", "nfc/x"):
        check(allowed(r9, user + "/" + sub) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the user folder's %s written" % sub)
    check(allowed(r9, user + "/longshot_options.ini") & W, "the settings written in place")
    check(allowed(r9, user) & FS_READ_DIR and not allowed(r9, user + "/new.txt") & (W | FS_MAKE_REG), "the user folder listed, not written")
    for path in ("launcher/settings.json", "launcher/builds.json", "launcher/toolchains/x", "launcher/work/x"):
        check(not allowed(r9, user + "/" + path) & (W | FS_READ_FILE | FS_MAKE_REG), "the launcher's %s neither read nor written" % path)
    for secret in ("/home/p/.ssh/id_ed25519", "/home/p/Documents/a.txt", "/home/p/.bashrc", "/home/p/.config/discord/x",
                   "/home/p/.local/share/Steam/config/loginusers.vdf", "/home/p/.mozilla/x"):
        check(not allowed(r9, secret) & (FS_READ_FILE | W), "nothing of the home folder but what is named: %s" % secret)
    check("/home/p" not in paths and "/home" not in paths and "/" not in paths and user + "/launcher" not in paths, "no wide rule")
    check(allowed(r9, "/home/p/.cache/mesa_shader_cache_db/x") & W and allowed(r9, "/home/p/.cache/AMD/VkCache/x") & W, "the drivers' caches")
    check(not allowed(r9, "/home/p/.cache/nvidia/x") & W and allowed(rules_for(9, 1), "/home/p/.cache/nvidia/GLCache/x") & W, "NVIDIA's cache on NVIDIA only")
    # devices by class
    check(allowed(r9, "/dev/dri/renderD128") & FS_IOCTL_DEV and allowed(r9, "/dev/input/event3") & FS_IOCTL_DEV, "the GPU and evdev with ioctls")
    check(allowed(r9, "/dev/nvidia0") & FS_IOCTL_DEV and allowed(r9, "/dev/hidraw3") & FS_IOCTL_DEV, "NVIDIA's node and hidraw with ioctls")
    for dev in ("/dev/uinput", "/dev/tty1", "/dev/tty", "/dev/sda", "/dev/kvm", "/dev/hidraw9"):
        check(not allowed(r9, dev) & (W | FS_IOCTL_DEV | FS_READ_FILE), "%s not opened" % dev)
    check(allowed(r9, "/dev/null") & W and not allowed(r9, "/dev/null") & FS_IOCTL_DEV, "/dev/null written, no ioctl")
    # (/dev/shm only when Steam started the game, for its overlay: the Steam client's and JACK's shared memory is there too)
    check(not allowed(r9, "/dev/shm/u1000-Shm_x") & (W | FS_READ_FILE), "/dev/shm neither read nor written without Steam")
    check(allowed(rules_for(9, 0, 1), "/dev/shm/x") & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "/dev/shm written under Steam")
    check(allowed(r9, "/dev") & FS_READ_DIR and not allowed(r9, "/dev/x") & FS_READ_FILE, "/dev listed only")
    check(allowed(r9, "/usr/lib/libvulkan.so.1") & FS_EXECUTE and not allowed(r9, "/usr/lib/x") & W, "the system read and run")
    check(allowed(r9, "/home/p/.local/share/Steam/ubuntu12_64/steamoverlayvulkanlayer.so") & FS_READ_FILE, "a layer's library read")
    check(allowed(r9, "/home/p/.local/share/longshot/ngx/x.so") & FS_READ_FILE and not allowed(r9, user + "/ngx/x") & W, "DLSS's runtime read")
    nup = "/home/p/Downloads/game.nup"
    check(allowed(r9, nup) == FS_READ_FILE, "the .nup read alone, nothing else (%d)" % allowed(r9, nup))
    check(not allowed(r9, "/home/p/Downloads/other.txt") & FS_READ_FILE, "nothing beside the .nup read")
    check(allowed(r9, "/home/p/.cache/longshot/shaders/spirv.pack") & (W | FS_MAKE_REG) == W | FS_MAKE_REG and
          not allowed(r9, "/home/p/.cache/longshot/other") & W, "the shader store written, nothing else of ~/.cache/longshot")
    check(allowed(r9, user + "/recordings/a.lsrec") & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the input recordings written")
    rt = "/run/user/1000/"
    for sock in ("wayland-0", "wayland-1", "pipewire-0", "pulse/native", "gamescope-0"):
        check(allowed(r9, rt + sock) & FS_RESOLVE_UNIX, "the socket %s reachable on ABI 9" % sock)
    for sock in ("bus", "discord-ipc-0", "pipewire-0-manager", "wayland-0.lock", "systemd/private", "gnupg/S.gpg-agent"):
        check(not allowed(r9, rt + sock) & FS_RESOLVE_UNIX, "the socket %s not reachable" % sock)
    for sock in ("/tmp/.X11-unix/X0", "/run/pressure-vessel/pulse/native", "/dev/log", "/run/nvidia-persistenced/socket"):
        check(allowed(r9, sock) & FS_RESOLVE_UNIX, "%s reachable" % sock)
    check(not allowed(r9, "/run/dbus/system_bus_socket") & FS_RESOLVE_UNIX, "the system bus not reachable")
    check(allowed(r9, rt + "longshot-bus-42/bus") & FS_RESOLVE_UNIX and not allowed(r9, rt + "longshot-bus-42/other") & FS_RESOLVE_UNIX
          and not allowed(r9, rt + "longshot-bus-42/bus") & (W | FS_READ_FILE), "the broker's filter of the bus reachable, alone")
    check(not allowed(r9, "/tmp/x") & (FS_READ_FILE | W), "/tmp itself neither read nor written")
    abi1 = (1 << 13) - 1
    check(all(acc & ~abi1 == 0 for acc, _ in rules_for(1)), "ABI 1: no right it does not know")
    check(not any(acc & FS_RESOLVE_UNIX for acc, _ in rules_for(8)), "no RESOLVE_UNIX before ABI 9")
    check(not any(acc & FS_IOCTL_DEV for acc, _ in rules_for(4)), "no IOCTL_DEV before ABI 5")
    check(rt + "bus" not in [p for _, p in rules_for(7)] and rt + "wayland-0" not in [p for _, p in rules_for(7)], "no empty rule")


def test_bpf(exe):
    for arch in (X86_64, AARCH64):
        out = run(exe, "bpf", arch)
        n = int(out[0].split()[1])
        prog = [tuple(map(int, line.split()[1:])) for line in out[1:1 + n]]
        check(n == len(prog) and n > 6, "the filter for %#x" % arch)
        check(out[-1] == "small 0", "a filter that does not fit is not built")
        sock = SOCKET[arch]
        for family, want in ((1, ALLOW), (16, ALLOW), (2, ERRNO | EACCES), (10, ERRNO | EACCES), (17, ERRNO | EACCES),
                             (31, ERRNO | EACCES), (40, ERRNO | EACCES), (0, ERRNO | EACCES)):
            check(bpf_run(prog, arch, sock, family) == want, "socket(%d) on %#x" % (family, arch))
        check(bpf_run(prog, arch, sock, (1 << 32) | 2) == ERRNO | EACCES, "AF_INET with high bits set")
        check(bpf_run(prog, arch, 425) == ERRNO | ENOSYS, "io_uring_setup refused")
        for nr in (0, 1, 3, 42, 57, 60, 202):
            check(bpf_run(prog, arch, nr, 2) == ALLOW, "call %d allowed on %#x" % (nr, arch))
        # (no namespace, and none of the kernel's riskier corners: the user namespace is the way to nf_tables)
        nr = CALLS[arch]
        check(bpf_run(prog, arch, nr["clone3"], 0) == ERRNO | ENOSYS, "clone3 is ENOSYS (glibc falls back to clone) on %#x" % arch)
        for flags in (SIGCHLD, PTHREAD_FLAGS, CLONE_VM | CLONE_VFORK | SIGCHLD):
            check(bpf_run(prog, arch, nr["clone"], flags) == ALLOW, "clone(%#x) allowed on %#x" % (flags, arch))
        for flag in (CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS, CLONE_NEWIPC, CLONE_NEWUSER, CLONE_NEWPID, CLONE_NEWNET):
            check(bpf_run(prog, arch, nr["clone"], SIGCHLD | flag) == ERRNO | EPERM, "clone with %#x refused on %#x" % (flag, arch))
            check(bpf_run(prog, arch, nr["unshare"], flag) == ERRNO | EPERM, "unshare(%#x) refused on %#x" % (flag, arch))
        check(bpf_run(prog, arch, nr["unshare"], CLONE_NEWTIME) == ERRNO | EPERM, "unshare(CLONE_NEWTIME) refused")
        check(bpf_run(prog, arch, nr["unshare"], CLONE_FS | CLONE_FILES) == ALLOW, "unshare of the files or the cwd allowed")
        check(bpf_run(prog, arch, nr["clone"], (1 << 32) | SIGCHLD) == ALLOW, "clone's flags: the low 32 bits")
        for name in ("setns", "userfaultfd", "keyctl", "add_key", "request_key", "perf_event_open", "bpf"):
            check(bpf_run(prog, arch, nr[name], 0) == ERRNO | EPERM, "%s refused on %#x" % (name, arch))
        check(bpf_run(prog, I386, 102, 2) == ERRNO | ENOSYS and bpf_run(prog, I386, 359, 2) == ERRNO | ENOSYS,
              "another architecture's socketcall and socket refused")
        if arch == X86_64:
            check(bpf_run(prog, arch, 0x40000000 | 41, 2) == ERRNO | ENOSYS, "x32's socket refused")
    check(run(exe, "bpf", I386)[0] == "n 0", "no filter for an architecture the game is not built for")


def layout(tmp, trust=False, nup=False):
    """A launcher's layout: ~/.local/share/longshot (the launcher's launcher/ and the game's user folder), an installed game
    folder with bin/longshot and a mod (whatever mods are on, every run is confined). nup: the game's files read in place
    from a .nup in ~/Downloads, which the game folder's index names. trust: mods-trust.json there already, as the run before
    a restart made it (the game folder's, beside its mods.json)"""
    home = tmp / "home"
    user = home / ".local/share/longshot"
    (user / "launcher/work").mkdir(parents=True, exist_ok=True)
    (user / "launcher/settings.json").write_text("{}", encoding="utf-8")
    (user / "longshot_options.ini").write_text("fps_cap=60\n", encoding="utf-8")
    (home / ".cache").mkdir(parents=True, exist_ok=True)
    (home / ".ssh").mkdir(exist_ok=True)
    (home / ".ssh/id_ed25519").write_text("k", encoding="utf-8")
    game = tmp / "game"
    for sub in ("bin", "cache", "logs", "system_mods/discord", "mods/heart"):
        (game / sub).mkdir(parents=True, exist_ok=True)
    for f in ("image.bin", "bin/longshot", "longshot_env.txt", "longshot_version.txt"):
        (game / f).write_text("x", encoding="utf-8")
    (game / "mods/heart/mod.json").write_text(json.dumps({"id": "a/heart", "name": "Heart", "runtime": "js"}), encoding="utf-8")
    if nup:
        (home / "Downloads").mkdir(exist_ok=True)
        (home / "Downloads/game.nup").write_bytes(b"NUP\x01" + bytes(124))
        (home / "Downloads/other.txt").write_text("x", encoding="utf-8")
        path = str(home / "Downloads/game.nup").encode()
        head = bytearray(0x40)
        head[0:4] = b"LSRI"
        head[4:8] = struct.pack("<I", 1)
        head[0x38:0x3c] = struct.pack("<I", len(path))
        (game / "longshot_romfs.idx").write_bytes(bytes(head) + path)
    else:
        (game / "romfs").mkdir(exist_ok=True)
    run_dir = tmp / "run"
    run_dir.mkdir(exist_ok=True)
    (run_dir / "wayland-0").write_text("", encoding="utf-8")   # (a file standing in for the socket)
    (run_dir / "bus").write_text("", encoding="utf-8")
    if trust:
        (game / "mods-trust.json").write_text('{\n  "mods": []\n}\n', encoding="utf-8")
    return home, user, game, run_dir


def apply(exe, tmp, abi=9, sandbox=None, extra=None, no_user=False, **kw):
    home, user, game, run_dir = layout(tmp, **kw)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "RX_", "LONGSHOT_", "XDG_", "VK_", "LD_", "MESA_",
                                                                       "__GL_", "Steam", "STEAM_", "WAYLAND", "PULSE", "PIPEWIRE",
                                                                       "DBUS_", "T_"))}
    env.update(HOME=str(home), XDG_RUNTIME_DIR=str(run_dir), WAYLAND_DISPLAY="wayland-0", T_EXE=str(game / "bin/longshot"),
               T_GAME=str(game), T_OPTIONS=str(user / "longshot_options.ini"), T_ABI=str(abi))
    if sandbox is not None:
        env["HOS_SANDBOX"] = sandbox
    env.update(extra or {})
    out = run(exe, *(() if no_user else ("--user", str(user))), env=env)
    rules, said, info = [], [], {"restrict": [], "seccomp": [], "broker": [], "dbus": [], "trust": [], "scripts": [], "mesa": []}
    for line in out:
        word, _, rest = line.partition(" ")
        if word == "rule":
            acc, path = rest.split(" ", 1)
            rules.append((int(acc), path))
        elif word == "said":
            said.append(rest)
        elif word in info:
            info[word].append(rest)
        elif word == "result":
            info["result"] = rest
    return rules, said, info, (home, user, game, run_dir)


def test_apply(cc, tmp_root):
    # (in a folder of its own: sandbox_linux.c gives the folder /proc/self/exe is in read and run, and the cases' made-up
    # homes and launcher folders must not be under it)
    (tmp_root / "exe").mkdir()
    exe = tmp_root / "exe/apply"
    src = tmp_root / "apply.c"
    src.write_text(APPLY_DRIVER, encoding="utf-8")
    # (host/romfs_index.c: the .nup's path read from the game files' index's header; plain C, built alone as
    # tests/romfs_test.c builds it)
    subprocess.run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-DHOS_SANDBOX_TEST", "-O1", "-Wall", "-I", str(ROOT / "host/posix"),
                    "-I", str(ROOT / "host"), str(src), str(ROOT / "host/sandbox_linux.c"), str(ROOT / "host/romfs_index.c"),
                    "-o", str(exe)], check=True, timeout=120)
    n = [0]

    def fresh():
        n[0] += 1
        d = tmp_root / ("case%d" % n[0])
        d.mkdir()
        return d

    # when it confines: every run, mods or none; HOS_SANDBOX's off words alone turn it off
    rules, said, info, _ = apply(exe, fresh())
    check(rules and info["broker"] and info["result"] == "0 confined 1 net 1", "the default: confined (%s)" % info.get("result"))
    check(any("confining the game (the default)" in s for s in said), "the log says why it confines: %r" % said[:3])
    for off in ("0", "off", "NO"):
        rules, said, info, _ = apply(exe, fresh(), sandbox=off)
        check(not rules and not info["broker"] and info["result"] == "0 confined 0 net 0", "HOS_SANDBOX=%s: not confined" % off)
        check(any("sandbox: off" in s for s in said), "HOS_SANDBOX=%s: the log says it is off" % off)
    rules, said, info, _ = apply(exe, fresh(), sandbox="1")
    check(rules and info["broker"] and info["result"] == "0 confined 1 net 1", "HOS_SANDBOX=1 confines")

    # the launcher's --user layout, installed (bin/longshot), ABI 9
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh())
    check(info["broker"] == [str(game)], "the broker started with the game folder (bin/ layout: the folder above bin)")
    check(info["restrict"] == ["8"] and info["seccomp"] == ["1"], "ABI 9: Landlock and seccomp both with TSYNC")
    G, U = str(game), str(user)
    writes = [U + "/save/0100000000010000/x", U + "/temp/x", U + "/cache/0/x", U + "/nfc/x", U + "/recordings/a.lsrec",
              U + "/modstore/global/a~heart.json", G + "/cache/longshot_vk_pipelines.bin", G + "/cache/prompts/Common.bntx.zs",
              G + "/logs/longshot_log.txt", G + "/bug-reports/pending/r.txt", G + "/modcache/content/k/x",
              G + "/perf_pending/1.json", G + "/perf_sent/1.json", str(home / ".cache/longshot/mesa/mesa_shader_cache/x"),
              str(home / ".cache/longshot/shaders/spirv.pack")]
    for path in writes:
        check(allowed(rules, path) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the game writes %s" % path)
    for path in (U + "/longshot_options.ini", G + "/mods.json", U + "/longshot_mod_items.txt", G + "/language.txt"):
        check(allowed(rules, path) & W and not allowed(rules, path) & FS_MAKE_REG, "the game writes %s in place" % path)
    check((game / "language.txt").exists(), "language.txt made before its rule")
    # (mods.json is the game folder's (the loader's list_path: no HOS_MODS_LIST, no HOS_OPTIONS_FILE), made before its
    # rule an empty list; the items' journal is the user folder's (the mods' stores' parent), made before its rule)
    check(json.loads((game / "mods.json").read_text(encoding="utf-8")) == {"mods": []}, "mods.json made before its rule, a list")
    check((user / "longshot_mod_items.txt").exists(), "the items' journal made before its rule, in the user folder")
    check(not (user / "mods.json").exists(), "no mods.json made in the user folder")
    for sub in ("modstore", "recordings", "save", "save-work", "temp", "cache", "nfc"):
        check((user / sub).is_dir(), "the user folder's %s/ made before its rule" % sub)
    check((game / "modcache").is_dir() and (home / ".cache/longshot/shaders").is_dir(), "modcache/ and the shader store made first")
    # (mods-trust.json beside the list: the unsafe tier's grants, read and never written, made before its rule; the broker is
    # told it before the game is confined, and keeps a grant taken back there)
    trust = G + "/mods-trust.json"
    check(allowed(rules, trust) & FS_READ_FILE and not allowed(rules, trust) & (W | FS_MAKE_REG | FS_TRUNCATE) and
          json.loads((game / "mods-trust.json").read_text(encoding="utf-8")) == {"mods": []} and info["trust"] == [trust],
          "mods-trust.json is not read alone, made before its rule and named to the broker: %r" % info["trust"])
    for path in (U + "/launcher/settings.json", U + "/launcher/work/x", U + "/new.txt", G + "/longshot_env.txt",
                 G + "/bin/longshot", G + "/longshot_version.txt", G + "/image.bin", G + "/new.txt",
                 G + "/mods/heart/main.js", G + "/system_mods/discord/mod.json", str(home / ".ssh/id_ed25519")):
        check(not allowed(rules, path) & (W | FS_MAKE_REG), "the game does not write %s" % path)
    check(allowed(rules, G + "/mods/heart/mod.json") & FS_READ_FILE and allowed(rules, G + "/system_mods/discord/x") & FS_READ_FILE,
          "the mods and the system mods read")
    check(not allowed(rules, U + "/launcher/settings.json") & FS_READ_FILE and not allowed(rules, str(home / ".ssh/id_ed25519")) & FS_READ_FILE,
          "the launcher's files and the home's are not read")
    check(allowed(rules, G + "/bin/longshot") & FS_EXECUTE, "the executable run")
    check(allowed(rules, str(run_dir / "wayland-0")) & FS_RESOLVE_UNIX and not allowed(rules, str(run_dir / "bus")), "Wayland, not the bus")
    check(info["dbus"] == ["-"], "no filter of the bus: DBUS_SESSION_BUS_ADDRESS left as it was")
    # (Mesa's shader cache: the game's own, not the one the compositor and the browsers share; /dev/shm not without Steam)
    check(info["mesa"] == [str(home / ".cache/longshot/mesa")] and (home / ".cache/longshot/mesa").is_dir() and
          not allowed(rules, str(home / ".cache/mesa_shader_cache/x")) & W and
          not allowed(rules, str(home / ".cache/mesa_shader_cache_db/x")) & W,
          "Mesa's shader cache is the game's own, made and named (%r)" % info["mesa"])
    check(not allowed(rules, "/dev/shm/x") & W, "/dev/shm not written without Steam")
    case = fresh()
    mine = case / "mine"
    mine.mkdir()
    rules, said, info, _ = apply(exe, case, extra={"MESA_SHADER_CACHE_DIR": str(mine), "SteamAppId": "1"})
    check(info["mesa"] == [str(mine)] and allowed(rules, str(mine / "mesa_shader_cache/x")) & W and
          allowed(rules, "/dev/shm/x") & W and any("Steam" in s and "/dev/shm" in s for s in said),
          "a MESA_SHADER_CACHE_DIR set (Steam's, the player's) kept; /dev/shm written under Steam, the log says so")
    check(any("allowed" in s for s in said) and any(s.startswith("sandbox: stays open") for s in said), "the log says what was done")
    # the player's .nup, which the game files' index beside image.bin names: read alone
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh(), nup=True)
    nup = str(home / "Downloads/game.nup")
    check(allowed(rules, nup) & FS_READ_FILE and not allowed(rules, nup) & (W | FS_EXECUTE) and
          not allowed(rules, str(home / "Downloads/other.txt")) & FS_READ_FILE and
          not allowed(rules, str(home / "Downloads")) & FS_READ_DIR, "the .nup read alone, nothing beside it")
    # the broker's filter of the session bus: the game pointed at it, its socket the one bus socket reachable
    case = fresh()
    (case / "run").mkdir()
    (case / "run/longshot-bus-7").mkdir()
    proxy = case / "run/longshot-bus-7/bus"
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"T_DBUS": str(proxy), "DBUS_SESSION_BUS_ADDRESS": "unix:path=" + str(run_dir / "bus")})
    check(info["dbus"] == ["unix:path=" + str(proxy)] and allowed(rules, str(proxy)) & FS_RESOLVE_UNIX and
          not allowed(rules, str(run_dir / "bus")) & FS_RESOLVE_UNIX and any("broker's filter" in s for s in said),
          "the bus's filter: DBUS_SESSION_BUS_ADDRESS names it, its socket reachable, the real bus not (%r)" % info["dbus"])

    # TSYNC from ABI 8, and the fallback when it is refused
    rules, said, info, _ = apply(exe, fresh(), abi=8)
    check(info["restrict"] == ["8"], "ABI 8: TSYNC asked")
    rules, said, info, _ = apply(exe, fresh(), abi=7)
    check(info["restrict"] == ["0"] and info["result"] == "0 confined 1 net 1", "ABI 7 (SteamOS 3.8): no TSYNC asked")
    # (a player's script mod: only from ABI 9, where the session bus and the user's other services are closed too; below
    # it, files and the network confined, it is held and the log says why)
    check(info["scripts"] == ["0"] and any("script mod is held" in s and "session bus" in s for s in said),
          "ABI 7: a player's script held, the log says why (%r; %r)" % (info["scripts"], said[-2:]))
    rules, said, info, _ = apply(exe, fresh(), abi=9)
    check(info["scripts"] == ["1"] and not any("script mod is held" in s for s in said), "ABI 9: a player's script may start")
    rules, said, info, _ = apply(exe, fresh(), abi=11)
    check(info["scripts"] == ["1"], "a newer ABI than 9: a player's script may start")
    rules, said, info, _ = apply(exe, fresh(), abi=8, extra={"T_REFUSE_TSYNC": "1"})
    check(info["restrict"] == ["8", "0"] and info["result"] == "0 confined 1 net 1", "TSYNC refused: this thread, still confined")
    # seccomp refused (a container's own filter, an arch with none): files confined, the network open, and the log says a
    # player's script mod is held for it (Landlock alone never lets one start)
    rules, said, info, _ = apply(exe, fresh(), extra={"T_REFUSE_SECCOMP": "1"})
    check(rules and info["result"] == "0 confined 1 net 0" and any("script mod" in s and "held" in s for s in said) and
          info["scripts"] == ["0"],
          "seccomp refused: the network open, and the log says a script mod is held (%s; %r)" % (info.get("result"), said[-3:]))
    # a socket's rule refused alone: that socket skipped, the rest kept
    rules, said, info, _ = apply(exe, fresh(), extra={"T_REFUSE_RESOLVE_FILE": "1"})
    check(info["result"] == "0 confined 1 net 1" and rules and any("socket right" in s for s in said),
          "a refused socket rule skipped alone, Landlock kept")
    # no --user (started by itself, image.bin beside it): the user folder main() chose (hos_main.c user_dir_early, here
    # T_USER_DIR) is the one written in; the settings in the game folder, written in place; the folder itself not written
    case = fresh()
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, no_user=True, extra={
        "T_OPTIONS": str(case / "game/longshot_options.ini"), "T_USER_DIR": str(case / "home/.local/share/longshot")})
    check(allowed(rules, str(game / "longshot_options.ini")) & W and not allowed(rules, str(game / "new.txt")) & FS_MAKE_REG and
          not allowed(rules, str(game / "longshot_env.txt")) & W, "without --user: the settings file alone in the game folder")
    check(allowed(rules, str(user / "save/x")) & (W | FS_MAKE_REG) == W | FS_MAKE_REG and
          allowed(rules, str(user / "longshot_mod_items.txt")) & W and not allowed(rules, str(user / "new.txt")) & FS_MAKE_REG,
          "without --user: the user folder main() chose, its folders written, itself not")
    # (main() chose none: the game folder's user/, among the game's own folders)
    case = fresh()
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, no_user=True, extra={"T_OPTIONS": str(case / "game/longshot_options.ini")})
    check(allowed(rules, str(game / "user/save/x")) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "no folder chosen: the game folder's user/")
    # HOS_SAVE_DIR (a launcher profile's saves, host/save_dir.h): its save/ and save-work/ written as the user folder's,
    # the folder itself listed and not written, nothing beside it; the user folder's own rules kept
    case = fresh()
    profile = case / "home/.local/share/longshot/launcher/profiles/two/saves"
    for sub in ("save", "save-work", "modstore"):
        (profile / sub).mkdir(parents=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"T_SAVE_DIR": str(profile)})
    for path in (profile / "save/5a3c9e1f0b7d24680000000000000001/slot_00/progress.sav", profile / "save-work/x.journal",
                 profile / "modstore/save/5a3c9e1f0b7d24680000000000000001/slot_00/a~heart.json"):
        check(allowed(rules, str(path)) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "HOS_SAVE_DIR: the game writes %s" % path)
    check(allowed(rules, str(profile)) & FS_READ_DIR and not allowed(rules, str(profile / "new.txt")) & (W | FS_MAKE_REG),
          "HOS_SAVE_DIR: the folder listed, not written")
    check(not allowed(rules, str(profile.parent / "other/save/x")) & (W | FS_MAKE_REG) and
          not allowed(rules, str(profile.parent.parent / "one/saves/save/x")) & (W | FS_MAKE_REG),
          "HOS_SAVE_DIR: another profile's saves are not written")
    check(any("HOS_SAVE_DIR" in s for s in said), "HOS_SAVE_DIR: the log names its rules")
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh())
    check(not any("HOS_SAVE_DIR" in s for s in said), "HOS_SAVE_DIR unset: no rule of it")

    # HOS_MODS_LIST (the launcher's list for an instance): that file is the one read and written in place, not the game
    # folder's; made when it is not there
    case = fresh()
    named = case / "home/.local/share/longshot/launcher/instances/one/mods.json"
    named.parent.mkdir(parents=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"HOS_MODS_LIST": str(named)})
    check(allowed(rules, str(named)) & W and not allowed(rules, str(named.parent / "x")) & (W | FS_MAKE_REG) and
          json.loads(named.read_text(encoding="utf-8")) == {"mods": []}, "HOS_MODS_LIST: that file made and written in place")
    check(allowed(rules, str(named.parent / "mods-trust.json")) & FS_READ_FILE and
          not allowed(rules, str(named.parent / "mods-trust.json")) & W, "HOS_MODS_LIST: its mods-trust.json read alone")
    check(not (game / "mods.json").exists() and not allowed(rules, str(game / "mods.json")) & W,
          "HOS_MODS_LIST: the game folder's mods.json neither made nor written")
    # (a list in the game folder's user/: its trust file is the game folder's own, which the game does not write)
    case = fresh()
    named = case / "game/user/mods.json"
    named.parent.mkdir(parents=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"HOS_MODS_LIST": str(named)})
    check(info["trust"] == [str(game / "mods-trust.json")] and not allowed(rules, str(game / "mods-trust.json")) & W,
          "a list in the game folder's user/: the trust file is the game folder's, read alone (%r)" % info["trust"])
    # a restart's broker (adopted): the kernel says whether the run before confined this process whole (a network socket and
    # a write of the trust file refused). Then no second layer; else this run confines itself, and what it cannot confine
    # holds a player's script mod, as at any start (audit N1: adopting the broker alone never counts as confined)
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"T_ADOPTED": "1", "T_KERNEL_CONFINED": "1"})
    check(not rules and not info["restrict"] and info["result"] == "0 confined 1 net 1" and info["scripts"] == ["1"],
          "a restart over a run confined whole: no second layer (%s)" % info.get("result"))
    rules, said, info, _ = apply(exe, fresh(), abi=7, trust=True, extra={"T_ADOPTED": "1", "T_KERNEL_CONFINED": "1"})
    check(not rules and info["result"] == "0 confined 1 net 1" and info["scripts"] == ["0"],
          "a restart over a run confined whole on ABI 7: a player's script still held (%r)" % info["scripts"])
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"T_ADOPTED": "1"})
    check(rules and info["restrict"] == ["8"] and info["seccomp"] == ["1"] and info["result"] == "0 confined 1 net 1",
          "a restart over a run that was not confined: it confines itself again (%s, %d rules)" % (info.get("result"), len(rules)))
    rules, said, info, _ = apply(exe, fresh(), abi=0, trust=True, extra={"T_ADOPTED": "1"})
    check(not rules and info["result"].startswith("0 confined 0"),
          "a restart over a run that was not confined, no Landlock in this one either: not confined, a script mod held (%s)"
          % info.get("result"))
    # no Landlock, strict
    rules, said, info, _ = apply(exe, fresh(), abi=0, sandbox="strict")
    check(info["result"].startswith("-1"), "HOS_SANDBOX=strict without Landlock refuses to start")


def test_game_told():
    """host/hos_main.c tells the game side what the sandbox did, once its log is open: files and the network both confined
    (never one of the two). And the game side's own HOS_SANDBOX=0 (game/crates/longshot-game/src/runtime.rs confined) takes
    as off exactly the words host/sandbox_plan.h sbx_mode_of takes as off: a word the host confines for must never let a
    player's script start unconfined"""
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    told = "game_set_confined(hos_sandbox_lets_scripts());"
    check(told in main, "host/hos_main.c does not tell the game side whether a player's script may start: %s" % told)
    linux = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check("lets_scripts = sbx_lets_scripts(fs, net, plan.abi)" in linux, "Linux: files, the network and ABI 9's local services")
    windows = (ROOT / "host/sandbox_windows.c").read_text(encoding="utf-8")
    check("int hos_sandbox_lets_scripts(void) { return confined && network_closed; }" in windows,
          "Windows: the container and no capability, never one of the two")
    banner = between(main, '    hos_log("run_id: %s", hos_report_run_id());', "    removed_switch_notes();")
    check(banner.index("hos_sandbox_log();") < banner.index(told), "what the sandbox did, in the log's banner, then the game side told")
    check(main.index(told) < main.index("    game_init();"), "the game side told before game_init")
    plan = (ROOT / "host/sandbox_plan.h").read_text(encoding="utf-8")
    mode_of = block(plan, "static inline int sbx_mode_of(const char *v) {")
    off_line = next(line for line in mode_of.splitlines() if "return SBX_MODE_OFF" in line and "strcmp" in line)
    host_off = set(re.findall(r'!strcmp\(low, "([a-z0-9]+)"\)', off_line))
    runtime = (ROOT / "game/crates/longshot-game/src/runtime.rs").read_text(encoding="utf-8")
    confined = block(runtime, "fn confined() -> bool {")
    game_off = set(re.findall(r'"([a-z0-9]+)"', between(confined, "HOS_SANDBOX", "eq_ignore_ascii_case")))
    check(host_off == {"0", "off", "false", "no"} and game_off == host_off,
          "HOS_SANDBOX's off words: the host's %s, the game side's %s" % (sorted(host_off), sorted(game_off)))
    check("eq_ignore_ascii_case" in confined and "trim" not in confined, "the game side compares as the host does (any case, no trim)")


def test_source():
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    linux_main = main[main.rindex("int main(int argc, char **argv) {"):]
    check(linux_main.index("hos_broker_main(argc, argv)") < linux_main.index("game_mod_tool(argc, argv)"),
          "the broker's main is main()'s first call")
    start = linux_main.index("hos_sandbox_start(argc, argv) < 0")
    check(linux_main.index("user_dir_early(argc, argv);") < start, "the user folder chosen (its move done) before the sandbox")
    check(start < linux_main.index("hos_display_init();") and start < linux_main.index("CreateThread("),
          "the sandbox before SDL and the game's thread")
    check(linux_main.index("load_longshot_env();") < start and linux_main.index("hos_options_choose(argc, argv);") < start,
          "the sandbox after longshot_env.txt and the settings file are chosen")
    allowed_fn = block(main, "static int env_line_allowed(const char *name, const char *value) {")
    own = block(main, "static int env_sandbox_own(const char *name) {")
    for name in ("HOS_SANDBOX", "LONGSHOT_BROKER_FD", "LONGSHOT_BROKER_PIPE", "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER"):
        check('!strcmp(name, "%s")' % name in own, "%s is refused from longshot_env.txt and HOS_ENV_FILE's file" % name)
    check("if (env_sandbox_own(name)) return 0;" in allowed_fn and
          "if (other && *other && env_sandbox_own(s)) {" in block(main, "static void load_longshot_env(void) {"),
          "the sandbox's switches come from the real environment only, never longshot_env.txt or HOS_ENV_FILE's file")
    plan = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check(plan.index("hos_broker_launch(game)") < plan.index("apply_landlock(&plan, &in, threads)") < plan.index("apply_seccomp(threads)"),
          "the broker is started before the process is confined")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check("SW(HOS_SANDBOX, kill, enum," in table, "HOS_SANDBOX has its row")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "plan.c", tmp / "plan"
        src.write_text(PLAN_DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        test_mode(exe)
        test_abi(exe)
        test_rules(exe)
        test_bpf(exe)
        test_apply(args.cc, tmp)
        test_game_told()
    test_source()
    print("PASS: HOS_SANDBOX and when it confines (every run but with it off), the Landlock plan per ABI, the rules, the seccomp "
          "filter, sandbox_linux.c over a stand-in kernel, the game side told, the order in main()")


if __name__ == "__main__":
    main()
