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
  keyrings' calls, perf_event_open, bpf and ptrace EPERM, a thread's and a process's clone allowed;
- host/sandbox_linux.c itself, built with HOS_SANDBOX_TEST over a made-up game folder, home and launcher layout: the kernel's
  calls are a stand-in that refuses what Landlock refuses (a folder's right on a file, a right the ruleset does not handle)
  and records the rules. Checked: it confines every run with no mod at all, and not with HOS_SANDBOX=0; the files the game
  writes under the launcher's --user and in an installed bin/ layout against the rules (the mods' stores' modstore/, the
  input recordings' recordings/; the settings, the profile's profile.json (LONGSHOT_PROFILE's, as the loader reads it),
  the items' journal in the user folder and language.txt written in place, each made first; the profile's trust.json read
  alone, its mods/ and each LONGSHOT_DEV_MODS folder read; none of them with no profile); the user folder main() chose when
  started with nothing; the .nup the game
  files' index names; what it must not write or read (launcher/, longshot_env.txt, the executable, the stamp), TSYNC asked
  on ABI 8 and the fallback when refused, a refused socket rule skipped alone, a restart's broker meaning no second layer
  only when the kernel says the run before confined the process whole (else it confines itself again), and the folders made
  before their rules;
- the Headset row (headset= in the settings file): the active OpenXR runtime found as the OpenXR loader finds it
  (XR_RUNTIME_JSON alone, else the first openxr/1 of the config folders, both names there; a link's target), its manifest
  read alone, its library's folder read and run (a relative library_path against the manifest's folder; never the home
  itself), its one socket by the library's name (Monado's, WiVRn's) when it is there, bound back below ABI 9; nothing
  for a manifest, library or socket not there, nothing for the shader preparation, and with the row off today's rules
  and lines exactly;
- the private folders below ABI 9 (host/sandbox_plan.h sbx_private_*): which folders are hidden, which paths are bound back
  into them from a given environment (XDG_RUNTIME_DIR, WAYLAND_DISPLAY, PULSE_SERVER, PIPEWIRE_REMOTE, the runtime folder's
  names, missing ones), where the session bus's address leaves the bus, /proc/self/mountinfo read for a restart, the
  gate (sbx_lets_scripts) for every combination and the held reason's text (AppArmor, the sysctls, threads, a Flatpak);
  sandbox_linux.c's order (broker, private folders, Landlock, seccomp) and its fallbacks over a stand-in; and, when the
  system lets this test make a user namespace, host/sandbox_private.h for real in a child process over folders of the
  test's own (a socket bound back reachable, one not bound gone, a link made again, the capabilities dropped, a failing
  step leaving the process as it was; the test's own view untouched);
- host/hos_main.c tells the game side whether a player's script may start (game_set_confined: files and the network both
  confined, never one of the two, and on Linux the local services out of reach: Landlock ABI 9 or later, or the private
  folders below it; else held with the log saying why, a restart's too), and the game side's own reading of HOS_SANDBOX=0
  (game/crates/longshot-game/src/runtime.rs) takes the words host/sandbox_plan.h's sbx_mode_of takes as off, and no other;
- in the source: the broker's main before the mod tool in main(), the user folder chosen and the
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

static void rules(int abi, int nvidia, int steam, int headset, int organized) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.xdg_cache_home = "/home/p/.cache";
    in.xdg_data_home = "/home/p/.local/share";
    in.xdg_config_home = "/home/p/.config";
    in.xdg_runtime_dir = "/run/user/1000";
    in.game_dir = "/home/p/Games/Longshot";
    in.organized = organized;
    in.exe_dir = "/home/p/Games/Longshot/bin";
    in.user_dirs[0] = "/home/p/.local/share/longshot";
    in.writable_files[0] = "/home/p/.local/share/longshot/longshot_options.ini";
    in.writable_files[1] = organized ? "/home/p/Games/Longshot/config/language.txt" : "/home/p/Games/Longshot/language.txt";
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
    if (headset) {   /* (the Headset row on: what host/sandbox_linux.c openxr_runtime found) */
        in.openxr_manifests[0] = "/home/p/.config/openxr/1/active_runtime.json";
        in.openxr_lib_dirs[0] = "/home/p/xr/lib/wivrn";
        in.openxr_sockets[0] = "/run/user/1000/wivrn/comp_ipc";
    }
    static SbxRule out[256];
    int dropped = -1;
    const SbxAbiPlan p = sbx_abi_plan(abi);
    const int n = sbx_rules_build(&in, p.fs, out, 256, &dropped);
    printf("dropped %d\n", dropped);
    for (int i = 0; i < n; i++) printf("rule %llu %s\n", (unsigned long long)out[i].access, out[i].path);
}

static const char *envor(const char *name) { return getenv(name) && *getenv(name) ? getenv(name) : NULL; }

/* the private folders' binds for an environment: T_RT (XDG_RUNTIME_DIR), WAYLAND_DISPLAY, PULSE_SERVER, PIPEWIRE_REMOTE,
   XAUTHORITY, T_ENTRIES (the runtime folder's names, ','), T_PROXY (the broker's filter), T_CONTROL, T_CWD */
static void binds(void) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.xdg_config_home = "/home/p/.config";
    in.xdg_runtime_dir = envor("T_RT");
    in.game_dir = "/home/p/Games/Longshot";
    in.writable[0] = "/tmp/longshot-1000";
    in.read_only[0] = "/run/host";
    in.read_only[1] = "/run/pressure-vessel";
    in.wayland_display = envor("WAYLAND_DISPLAY");
    in.pulse_server = envor("PULSE_SERVER");
    in.pipewire_remote = envor("PIPEWIRE_REMOTE");
    in.xauthority = envor("XAUTHORITY");
    in.dbus_proxy = envor("T_PROXY");
    in.control_dir = envor("T_CONTROL");
    static char names[1024];
    snprintf(names, sizeof names, "%s", envor("T_ENTRIES") ? envor("T_ENTRIES") : "");
    int k = 0;
    for (char *t = strtok(names, ","); t && k < 63; t = strtok(NULL, ",")) in.runtime_entries[k++] = t;
    static SbxRule all[256];
    int dropped = 0, cut = 0;
    const int n = sbx_rules_build(&in, ~0ull, all, 256, &dropped);
    static const char *paths[257], *out[192];
    for (int i = 0; i < n; i++) paths[i] = all[i].path;
    paths[n] = envor("T_CWD");
    const char *hidden[SBX_HIDDEN_MAX];
    const int nh = sbx_hidden_dirs(in.xdg_runtime_dir, hidden);
    for (int h = 0; h < nh; h++) printf("hidden %s\n", hidden[h]);
    const int m = sbx_private_binds(paths, n + 1, hidden, nh, out, 192, &cut);
    printf("dropped %d cut %d\n", dropped, cut);
    for (int i = 0; i < m; i++) printf("bind %s\n", out[i]);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "abi")) {
        for (int abi = -1; abi <= 11; abi++) {
            const SbxAbiPlan p = sbx_abi_plan(abi);
            printf("abi %d %d %llu %llu %llu %u\n", abi, p.abi, (unsigned long long)p.fs, (unsigned long long)p.net,
                   (unsigned long long)p.scoped, p.restrict_flags);
            for (int i = 0; sbx_abi_open(&p, i); i++) printf("open %d %s\n", abi, sbx_abi_open(&p, i));
            const SbxAbiPlan q = sbx_abi_plan_for(abi, 1);
            printf("private %d %llu %llu %d\n", abi, (unsigned long long)q.fs, (unsigned long long)q.scoped, q.private_folders);
            for (int i = 0; sbx_abi_open(&q, i); i++) printf("popen %d %s\n", abi, sbx_abi_open(&q, i));
        }
    } else if (!strcmp(argv[1], "binds")) {
        binds();
    } else if (!strcmp(argv[1], "bus")) {
        const char *hidden[SBX_HIDDEN_MAX];
        const int nh = sbx_hidden_dirs(envor("T_RT"), hidden);
        for (int i = 2; i < argc; i++) printf("bus %d %s\n", sbx_bus_reach(*argv[i] == '-' ? NULL : argv[i], hidden, nh), argv[i]);
    } else if (!strcmp(argv[1], "gate")) {
        for (int fs = 0; fs < 2; fs++)
            for (int net = 0; net < 2; net++)
                for (int abi = -1; abi <= 11; abi++)
                    for (int pf = 0; pf < 2; pf++) printf("gate %d %d %d %d %d\n", fs, net, abi, pf, sbx_lets_scripts(fs, net, abi, pf));
    } else if (!strcmp(argv[1], "why")) {   /* why status err apparmor userns_clone max_userns flatpak threads */
        SbxPrivate p;
        memset(&p, 0, sizeof p);
        p.status = atoi(argv[2]), p.err = atoi(argv[3]), p.apparmor_restrict = atoi(argv[4]), p.userns_clone = atoi(argv[5]);
        p.max_userns = atol(argv[6]), p.flatpak = atoi(argv[7]), p.threads = atoi(argv[8]);
        p.step = "tmpfs on /run", p.exe = "/home/p/Games/Longshot/bin/longshot";
        char out[2048];
        sbx_private_why(&p, 7, out, sizeof out);
        printf("why %s\n", out);
    } else if (!strcmp(argv[1], "mountinfo")) {   /* mountinfo <file> <dir>... */
        FILE *f = fopen(argv[2], "rb");
        static char text[65536];
        const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f) fclose(f);
        text[n] = 0;
        for (int i = 3; i < argc; i++) printf("mounted %d %s\n", sbx_mountinfo_private(text, argv[i]), argv[i]);
    } else if (!strcmp(argv[1], "rules")) {
        rules(atoi(argv[2]), atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 0, argc > 5 ? atoi(argv[5]) : 0, argc > 6 ? atoi(argv[6]) : 0);
    } else if (!strcmp(argv[1], "x11")) {
        for (int i = 2; i < argc; i++) {
            char out[64];
            printf("x11 %s %s\n", argv[i], sbx_x11_path_display(argv[i], out, sizeof out) ? out : "-");
        }
    } else if (!strcmp(argv[1], "openxr")) {
        for (int i = 2; i < argc; i++) printf("openxr %s %s\n", argv[i], sbx_openxr_socket(argv[i]) ? sbx_openxr_socket(argv[i]) : "-");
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
#include "sandbox_plan.h"   /* (SbxPrivate, for the private folders' stand-in) */

int hos_sandbox_start(int argc, char **argv);
const char *hos_sandbox_held_why(void);
const char *hos_sandbox_said(void);
const char *hos_user_dir;   /* (host/nn_fs.c's: the user folder main() chose before the sandbox, T_USER_DIR here) */
/* (host/nn_fs.c's: the profile's saves/, chosen and made before the sandbox; T_SAVE_DIR here, made by the case) */
const char *hos_save_dir_chosen(void) { return getenv("T_SAVE_DIR") && *getenv("T_SAVE_DIR") ? getenv("T_SAVE_DIR") : NULL; }
int hos_sandbox_confined(void);
int hos_sandbox_network_closed(void);
int hos_sandbox_lets_scripts(void);

DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) {
    (void)m;
    return (DWORD)snprintf(out, cap, "%s", getenv("T_EXE"));
}
const char *hos_options_file(void) { return getenv("T_OPTIONS") ? getenv("T_OPTIONS") : ""; }
/* The game's settings interface, standing in for its TOML reader in this sandbox-only harness. */
int game_options_has(const char *key) { return strcmp(key, "headset") == 0; }
void game_options_value(const char *key, char *out, size_t cap) {
    int graphics = 0, on = 0;
    FILE *f = fopen(hos_options_file(), "r");
    char line[256];
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '[') graphics = strncmp(line, "[\"system/graphics\"]", 19) == 0;
            else if (graphics && strcmp(key, "headset") == 0 && strncmp(line, "headset = true", 14) == 0) on = 1;
        }
        fclose(f);
    }
    snprintf(out, cap, "%d", on);
}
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
    snprintf(path, sizeof path, "%s/data/image.bin", getenv("T_GAME"));   /* (host/nn_applet.c: config/ in an organized folder) */
    const int organized = access(path, F_OK) == 0;
    snprintf(path, sizeof path, "%s/%s", getenv("T_GAME"), organized ? "config/language.txt" : "language.txt");
    if (organized) {
        char dir[4096];
        snprintf(dir, sizeof dir, "%s/config", getenv("T_GAME"));
        mkdir(dir, 0755);
    }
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
    /* (T_BUILDER_CONFINED: the builder's Landlock in place, which lists no rule for the root folder) */
    if (getenv("T_BUILDER_CONFINED") && !strcmp(path, "/")) return errno = EACCES, -1;
    if (getenv("T_KERNEL_CONFINED") && (flags & O_ACCMODE) != O_RDONLY) return errno = EACCES, -1;
    return open(path, flags);
}

/* (the private folders, host/sandbox_private.h's sbxp_enter: T_PRIVATE ok made; step:<errno> a step failed; <errno> or
   unset, unshare refused (EPERM: a system that blocks user namespaces). Each call and the paths to bind back printed) */
void sbx_test_private(const char *const *hidden, int nh, const char *const *binds, int nb, SbxPrivate *out) {
    printf("private");
    for (int i = 0; i < nh; i++) printf(" %s", hidden[i]);
    printf("\n");
    for (int i = 0; i < nb; i++) printf("bind %s\n", binds[i]);
    const char *t = getenv("T_PRIVATE");
    out->status = SBX_PRIVATE_USERNS, out->err = t ? atoi(t) : 1, out->step = "unshare";
    if (t && !strcmp(t, "ok")) out->status = SBX_PRIVATE_OK, out->err = 0, out->step = "";
    else if (t && !strncmp(t, "step:", 5)) out->status = SBX_PRIVATE_STEP, out->err = atoi(t + 5), out->step = "tmpfs on /run";
}
int sbx_test_tasks(void) { return getenv("T_THREADS") ? atoi(getenv("T_THREADS")) : 1; }
unsigned sbx_test_euid(void) { return getenv("T_EUID") ? (unsigned)atoi(getenv("T_EUID")) : 1000u; }
/* (T_MOUNTINFO: the restart's /proc/self/mountinfo; T_PROC_SYS: a folder standing in for /proc/sys; else none there) */
const char *sbx_test_proc(const char *path) {
    static char p[4096];
    if (!strcmp(path, "/proc/self/mountinfo")) return getenv("T_MOUNTINFO") ? getenv("T_MOUNTINFO") : "/nonexistent/mountinfo";
    if (!strncmp(path, "/proc/sys/", 10) && getenv("T_PROC_SYS")) return snprintf(p, sizeof p, "%s/%s", getenv("T_PROC_SYS"), path + 10), p;
    return "/nonexistent/sys";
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
        if (getenv("T_NO_SPEC_ALLOW") && (flags & 4)) r = -1, errno = EINVAL;   /* (a kernel before 4.17) */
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
    printf("held %s\n", hos_sandbox_held_why());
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

# host/sandbox_private.h for real, in this driver's own process (a child of the test's): <root> holds h/ (the folder hidden)
# and out/ (outside it). Prints what the process sees after each step; the test's own view is never in the namespace
PRIVATE_DRIVER = r"""
#define _GNU_SOURCE
#define SBXP_TEST
#include "sandbox_private.h"
#include <sys/un.h>

static char root[2048];
static const char *at(const char *rel) {
    static char p[8][4096];
    static int k;
    k = (k + 1) % 8;
    snprintf(p[k], sizeof p[k], "%s/%s", root, rel);
    return p[k];
}
/* A socket's address by its folder's descriptor (/proc/self/fd/<n>/<name>), the folder opened anew in the view the call is
   made in: a test folder's path can pass sun_path's 108 bytes (a long TMPDIR), which cut it to another file. The folder's
   descriptor, to close after the call; -1 when it does not open */
static int sock_at(const char *path, struct sockaddr_un *a) {
    char dir[4096];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return -1;
    *slash = 0;
    const int fd = open(dir, O_PATH | O_DIRECTORY | O_CLOEXEC);
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (fd >= 0) snprintf(a->sun_path, sizeof a->sun_path, "/proc/self/fd/%d/%s", fd, slash + 1);
    return fd;
}
static int listener(const char *path) {
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a;
    const int dir = sock_at(path, &a);
    unlink(path);
    const int bad = s < 0 || dir < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4);
    if (dir >= 0) close(dir);
    return bad ? -1 : s;
}
static int reach(const char *path) {
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a;
    const int dir = sock_at(path, &a);
    const int ok = s >= 0 && dir >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0;
    if (dir >= 0) close(dir);
    if (s >= 0) close(s);
    return ok;
}
static void ns(char *out, size_t cap) {
    const ssize_t n = readlink("/proc/self/ns/user", out, cap - 1);
    out[n > 0 ? n : 0] = 0;
}
static int caps_zero(void) {
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    int zero = 0;
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "CapEff:", 7)) zero = strtoull(line + 7, NULL, 16) == 0;
    if (f) fclose(f);
    return zero;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(root, sizeof root, "%s", argv[1]);
    const int keep = listener(at("h/run/keep.sock")), drop = listener(at("h/run/drop.sock"));
    if (keep < 0 || drop < 0) return printf("setup socket\n"), 3;
    const char *hidden[] = {at("h")};
    const char *binds[] = {at("h/run/keep.sock"), at("h/sub/dir"), at("h/link/o.txt"), at("h/inner/dir/f.txt"), at("h/missing")};
    char before[128], after[128];
    ns(before, sizeof before);
    if (chdir(at("h/sub/dir"))) return printf("setup cwd\n"), 3;
    SbxPrivate r;
    /* a step that fails in the child: the process as it was */
    memset(&r, 0, sizeof r);
    sbxp_fail_at = "bind";
    sbxp_enter(hidden, 1, binds, 5, &r);
    ns(after, sizeof after);
    printf("failed %d %s\n", r.status, r.step ? r.step : "");
    if (r.status == SBX_PRIVATE_USERNS || (r.status == SBX_PRIVATE_STEP && (r.err == EPERM || r.err == EACCES)))
        return printf("skip %d %s errno %d\n", r.status, r.step ? r.step : "", r.err), 0;
    printf("same %d\n", !strcmp(before, after) && reach(at("h/run/drop.sock")));
    /* the namespace made and joined */
    memset(&r, 0, sizeof r);
    sbxp_fail_at = NULL;
    sbxp_enter(hidden, 1, binds, 5, &r);
    printf("status %d %s errno %d\n", r.status, r.step ? r.step : "", r.err);
    if (r.status != SBX_PRIVATE_OK) return 0;
    ns(after, sizeof after);
    char cwd[4096], text[4096] = "";
    printf("joined %d\n", strcmp(before, after) != 0);
    printf("keep %d\n", reach(at("h/run/keep.sock")));
    printf("drop %d\n", reach(at("h/run/drop.sock")) || access(at("h/run/drop.sock"), F_OK) == 0);
    printf("secret %d\n", access(at("h/secret.txt"), F_OK) == 0);
    printf("dir %d\n", access(at("h/sub/dir/f.txt"), R_OK) == 0 && access(at("h/sub/other.txt"), F_OK) != 0);
    const ssize_t t = readlink(at("h/link"), text, sizeof text - 1);
    text[t > 0 ? t : 0] = 0;
    printf("link %s %d\n", text, access(at("h/link/o.txt"), R_OK) == 0);
    printf("inner %d\n", access(at("h/inner/dir/f.txt"), R_OK) == 0);
    printf("cwd %d\n", getcwd(cwd, sizeof cwd) && !strcmp(cwd, at("h/sub/dir")));
    printf("uid %d\n", getuid() == (uid_t)atoi(argv[2]) && getgid() == (gid_t)atoi(argv[3]));
    printf("caps %d\n", caps_zero());
    printf("umount %d\n", umount2(at("h"), MNT_DETACH) != 0 && errno == EPERM);
    printf("mount %d\n", mount("x", at("h/sub"), "tmpfs", 0, NULL) != 0 && errno == EPERM);
    FILE *f = fopen("/proc/self/mountinfo", "r");
    static char mi[1 << 20];
    const size_t n = f ? fread(mi, 1, sizeof mi - 1, f) : 0;
    if (f) fclose(f);
    mi[n] = 0;
    printf("mountinfo %d\n", sbx_mountinfo_private(mi, at("h")));
    return 0;
}
"""

FS_EXECUTE, FS_WRITE_FILE, FS_READ_FILE, FS_READ_DIR = 1 << 0, 1 << 1, 1 << 2, 1 << 3
FS_MAKE_REG, FS_MAKE_DIR, FS_REFER, FS_TRUNCATE, FS_IOCTL_DEV, FS_RESOLVE_UNIX = 1 << 8, 1 << 7, 1 << 13, 1 << 14, 1 << 15, 1 << 16
FS_REMOVE_FILE = 1 << 5
X86_64, AARCH64, I386 = 0xC000003E, 0xC00000B7, 0x40000003
SOCKET = {X86_64: 41, AARCH64: 198}
# (the kernel's numbers: arch/x86/entry/syscalls/syscall_64.tbl, include/uapi/asm-generic/unistd.h)
CALLS = {X86_64: {"clone": 56, "clone3": 435, "unshare": 272, "setns": 308, "userfaultfd": 323, "keyctl": 250, "add_key": 248,
                  "request_key": 249, "perf_event_open": 298, "bpf": 321, "ptrace": 101},
         AARCH64: {"clone": 220, "clone3": 435, "unshare": 97, "setns": 268, "userfaultfd": 282, "keyctl": 219, "add_key": 217,
                   "request_key": 218, "perf_event_open": 241, "bpf": 280, "ptrace": 117}}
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
    # (the private folders: abstract sockets scoped from ABI 6 with them, as ABI 9 does without; nothing else changed; what
    # stays open said without the session bus)
    private, popened = {}, {}
    for line in run(exe, "abi"):
        word, rest = line.split(" ", 1)
        if word == "private":
            abi, fs, scoped, flag = map(int, rest.split())
            private[abi] = (fs, scoped, flag)
        elif word == "popen":
            abi, text = rest.split(" ", 1)
            popened.setdefault(int(abi), []).append(text)
    for abi in range(-1, 12):
        fs, scoped, flag = private[abi]
        check(fs == plans[abi][1], "the private folders change no file right (%d)" % abi)
        check(flag == (1 <= abi < 9), "the private folders are a plan's below ABI 9 only (%d)" % abi)
        check(bool(scoped & 1) == (abi >= 6), "with the private folders, abstract sockets scoped from ABI 6 (%d)" % abi)
        check(bool(scoped & 2) == (abi >= 6), "signals scoped from ABI 6 (%d)" % abi)
    for abi in range(1, 9):
        texts = " | ".join(popened.get(abi, []))
        check("session bus" not in texts and "private folders do not hide" in texts, "with them, the bus not said open (%d)" % abi)
        check(("abstract UNIX sockets" in texts) == (abi < 6), "abstract sockets said open below ABI 6 only (%d)" % abi)


def test_private_plan(exe, tmp):
    """The private folders' plan (host/sandbox_plan.h sbx_private_*): the folders hidden, the paths bound back into them for a
    given environment, the session bus's address, the gate, the held reason, a restart's reading of mountinfo"""
    def plan(**env):
        base = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE",
                                                                  "XAUTHORITY") and not k.startswith("T_")}
        base.update({k: v for k, v in env.items() if v is not None})
        out = run(exe, "binds", env=base)
        hidden = [line.split(" ", 1)[1] for line in out if line.startswith("hidden ")]
        binds = [line.split(" ", 1)[1] for line in out if line.startswith("bind ")]
        check("dropped 0 cut 0" in out, "no path dropped or cut: %r" % out)
        return hidden, binds
    rt = "/run/user/1000"
    desktop = dict(T_RT=rt, WAYLAND_DISPLAY="wayland-1", T_ENTRIES="bus,wayland-0,wayland-0.lock,wayland-1,wayland-1.lock,"
                   "pipewire-0,pipewire-0-manager,pulse,discord-ipc-0,systemd,gnupg,gamescope-0,gamescope-0.lock",
                   T_PROXY=rt + "/longshot-bus-42/bus", XAUTHORITY=rt + "/xauth_abc", T_CONTROL=rt + "/ctl", T_CWD="/home/p/Games/Longshot")
    hidden, binds = plan(**desktop)
    check(hidden == ["/run", "/tmp"], "/run and /tmp hidden, the runtime folder with /run (%r)" % hidden)
    for kept in ("wayland-0", "wayland-1", "pipewire-0", "pulse", "gamescope-0", "longshot-bus-42/bus", "xauth_abc", "ctl"):
        check(rt + "/" + kept in binds, "%s bound back (%r)" % (kept, binds))
    for gone in ("bus", "wayland-0.lock", "pipewire-0-manager", "discord-ipc-0", "systemd", "gnupg", "longshot-bus-42"):
        check(rt + "/" + gone not in binds, "%s not bound back" % gone)
    for kept in ("/tmp/.X11-unix", "/tmp/longshot-1000", "/run/udev", "/run/host", "/run/pressure-vessel",
                 "/run/nvidia-persistenced/socket"):
        check(kept in binds, "%s bound back" % kept)
    check(not any(b.startswith(("/home", "/usr", "/dev")) for b in binds), "nothing outside the hidden folders bound (%r)" % binds)
    check(not any(b in ("/run", "/tmp", rt) for b in binds), "a hidden folder itself never bound")
    check(binds == sorted(binds) and not any(b != a and b.startswith(a + "/") for a in binds for b in binds),
          "sorted, none under another one bound")
    # (PipeWire and PulseAudio named by the environment, as Steam's runtime names them; a socket elsewhere is not hidden)
    _, binds = plan(T_RT=rt, PIPEWIRE_REMOTE="pipewire-1", PULSE_SERVER="unix:/run/pressure-vessel/pulse/native",
                    T_ENTRIES="pipewire-0,pipewire-1,pulse")
    check(rt + "/pipewire-1" in binds and rt + "/pipewire-0" not in binds, "PIPEWIRE_REMOTE's name bound, not pipewire-0")
    check("/run/pressure-vessel" in binds and rt + "/pulse" in binds, "PULSE_SERVER's socket (under /run/pressure-vessel) bound")
    _, binds = plan(T_RT=rt, PIPEWIRE_REMOTE=rt + "/pw-abs", WAYLAND_DISPLAY=rt + "/wl-abs", T_ENTRIES="")
    check(rt + "/pw-abs" in binds and rt + "/wl-abs" in binds, "whole paths in PIPEWIRE_REMOTE and WAYLAND_DISPLAY bound")
    # (missing ones: no WAYLAND_DISPLAY, no runtime folder: X11's folder and what /run holds of the system, nothing else)
    hidden, binds = plan(T_ENTRIES="wayland-0")
    check(hidden == ["/run", "/tmp"] and not any(b.startswith("/run/user") for b in binds) and "/tmp/.X11-unix" in binds,
          "no XDG_RUNTIME_DIR: nothing of a runtime folder (%r)" % binds)
    hidden, binds = plan(T_RT="/var/run-elsewhere/1000", T_ENTRIES="wayland-0,bus")
    check(hidden == ["/run", "/tmp", "/var/run-elsewhere/1000"] and "/var/run-elsewhere/1000/wayland-0" in binds and
          "/var/run-elsewhere/1000/bus" not in binds, "a runtime folder outside /run and /tmp hidden too (%r)" % hidden)
    _, binds = plan(T_RT=rt, T_ENTRIES="wayland-0", T_CWD=rt + "/work")
    check(rt + "/work" in binds, "a working folder in a hidden folder bound back")

    # where the session bus's address leaves it (0 hidden, 1 abstract, 2 elsewhere)
    addrs = {"-": 0, "unix:path=/run/user/1000/bus": 0, "unix:path=%2frun%2fuser%2f1000%2fbus": 0,
             "unix:path=/run/user/1000/bus,guid=0123": 0, "unix:abstract=/tmp/dbus-AbC,guid=1": 1,
             "unix:path=/home/p/.dbus-bus": 2, "unix:path=/run/user/1000/bus;unix:path=/home/p/b": 2,
             "tcp:host=localhost,port=1": 0, "autolaunch:": 2, "unix:path=/run/../home/p/bus": 2, "unix:path=/run": 2,
             "unix:path=/tmp/dbus-x": 0, "unix:path=/runx/bus": 2}
    got = {line.split(" ", 2)[2]: int(line.split(" ", 2)[1]) for line in run(exe, "bus", *addrs, env={**os.environ, "T_RT": rt})}
    check(got == addrs, "the session bus's addresses: %r" % {k: v for k, v in got.items() if addrs[k] != v})

    # the gate: files and the network both, and ABI 9 or the private folders (with some Landlock); never either alone
    for line in run(exe, "gate"):
        fs, net, abi, pf, lets = map(int, line.split()[1:])
        want = fs and net and (abi >= 9 or (abi >= 1 and pf))
        check(lets == bool(want), "the gate for files %d, network %d, ABI %d, private folders %d: %d" % (fs, net, abi, pf, lets))

    # the held reason: why, and what lets it
    def why(status, err=1, apparmor=-1, clone=-1, maxns=-1, flatpak=0, threads=0):
        return run(exe, "why", status, err, apparmor, clone, maxns, flatpak, threads)[0].split(" ", 1)[1]
    USERNS, STEP, THREADS, BUS_ELSEWHERE, BUS_ABSTRACT, ROOT, RESTART = 6, 7, 5, 2, 3, 4, 10
    t = why(USERNS, apparmor=1)
    check("AppArmor" in t and "apparmor_restrict_unprivileged_userns" in t and "userns," in t and
          "/home/p/Games/Longshot/bin/longshot" in t, "Ubuntu's AppArmor restriction named, with its profile and the sysctl: %s" % t)
    t = why(STEP, err=1, apparmor=1)
    check("AppArmor" in t, "AppArmor's refusal at a mount (unshare allowed, no capability in it) named too: %s" % t)
    t = why(USERNS, clone=0)
    check("kernel.unprivileged_userns_clone=1" in t, "Debian's switch named: %s" % t)
    t = why(USERNS, err=28, maxns=0)
    check("user.max_user_namespaces" in t, "user.max_user_namespaces named: %s" % t)
    check("Flatpak" in why(USERNS, flatpak=1, apparmor=1), "a Flatpak named first")
    check("3 threads" in why(THREADS, threads=3), "threads already running named")
    check("DBUS_SESSION_BUS_ADDRESS" in why(BUS_ELSEWHERE) and "abstract" in why(BUS_ABSTRACT) and "root" in why(ROOT) and
          "restart" in why(RESTART), "the bus elsewhere, an abstract bus, root and a restart named")
    t = why(STEP, err=5)
    check("tmpfs on /run" in t and "left as it was" in t, "a failed step named, the game left as it was: %s" % t)
    for st in (USERNS, STEP, THREADS, BUS_ELSEWHERE):
        t = why(st, apparmor=1)
        check(t.startswith("a player's script mod is held") and "ABI 9 (kernel 7.1)" in t and "HOS_SANDBOX=0" in t,
              "every reason says ABI 9 and HOS_SANDBOX=0 too: %s" % t)

    # a restart's look at /proc/self/mountinfo: the private tmpfs on top of the folder, nothing else
    info = tmp / "mountinfo"
    info.write_text("22 1 0:21 / /run rw,nosuid,nodev shared:5 - tmpfs tmpfs rw,mode=755\n"
                    "23 1 0:22 / /tmp rw shared:6 - tmpfs tmpfs rw\n"
                    "90 22 0:50 / /run rw,nosuid,nodev - tmpfs longshot-private rw,mode=755,uid=1000\n"
                    "91 23 0:51 / /tmp rw - tmpfs longshot-private rw\n"
                    "92 91 0:52 / /tmp rw - tmpfs other rw\n"
                    "93 1 0:53 / /mnt/with\\040space rw - tmpfs longshot-private rw\n"
                    "94 1 0:54 / /srv rw - ext4 longshot-private rw\n", encoding="utf-8")
    got = {line.split(" ", 2)[2]: int(line.split(" ", 2)[1])
           for line in run(exe, "mountinfo", info, "/run", "/tmp", "/mnt/with space", "/srv", "/opt")}
    check(got == {"/run": 1, "/tmp": 0, "/mnt/with space": 1, "/srv": 0, "/opt": 0},
          "mountinfo: the private tmpfs on top only (another mount over it, another type, none): %r" % got)


def test_rules(exe):
    def rules_for(abi, nvidia=0, steam=0, headset=0, organized=0):
        out = run(exe, "rules", abi, nvidia, steam, headset, organized)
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
    # an organized game folder (#2708: data/image.bin): its diagnostics in diagnostics/, its language.txt in config/; the
    # rest as flat
    ro = rules_for(9, organized=1)
    for sub in ("logs", "bug-reports", "perf_pending", "perf_sent"):
        check(allowed(ro, game + "/diagnostics/" + sub + "/f") & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "organized: diagnostics/%s/ written" % sub)
        check(not allowed(ro, game + "/" + sub + "/f") & W, "organized: no %s/ at the top" % sub)
    for sub in ("cache", "modcache"):
        check(allowed(ro, game + "/" + sub + "/f") & W, "organized: %s/ at the top written, as flat" % sub)
    check(allowed(ro, game + "/config/language.txt") & W and not allowed(ro, game + "/config/new.txt") & (W | FS_MAKE_REG),
          "organized: config/language.txt written in place, nothing else of config/")
    check(not allowed(ro, game + "/data/image.bin") & W and allowed(ro, game + "/data/image.bin") & FS_READ_FILE,
          "organized: data/ read, never written")
    check(not allowed(r9, game + "/diagnostics/logs/f") & W, "flat: no diagnostics/ granted")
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
    # the Headset row on: the OpenXR runtime's manifest read alone, its library's folder read and run, its one socket;
    # nothing else of the runtime folder or the home, and with the row off not a rule more
    h9 = rules_for(9, headset=1)
    manifest, lib, sock = "/home/p/.config/openxr/1/active_runtime.json", "/home/p/xr/lib/wivrn", rt + "wivrn/comp_ipc"
    check(allowed(h9, manifest) == FS_READ_FILE, "Headset: the manifest read alone (%d)" % allowed(h9, manifest))
    check(allowed(h9, lib + "/libopenxr_wivrn.so") & (FS_READ_FILE | FS_EXECUTE) == FS_READ_FILE | FS_EXECUTE and
          not allowed(h9, lib + "/x") & (W | FS_MAKE_REG), "Headset: the library's folder read and run, not written")
    check(allowed(h9, sock) == FS_RESOLVE_UNIX, "Headset: the runtime's socket reachable, nothing more (%d)" % allowed(h9, sock))
    for other in (rt + "wivrn/other", rt + "monado_comp_ipc", rt + "bus", "/home/p/.config/openxr/1/other.json", "/home/p/xr/x"):
        check(not allowed(h9, other) & (FS_RESOLVE_UNIX | FS_READ_FILE), "Headset: %s neither read nor reached" % other)
    check(sorted(h9) == sorted(r9 + [(FS_READ_FILE, manifest), (FS_READ_FILE | FS_READ_DIR | FS_EXECUTE, lib), (FS_RESOLVE_UNIX, sock)]),
          "Headset: three rules more, the rest the same")
    check(not allowed(rules_for(8, headset=1), sock) & FS_RESOLVE_UNIX, "Headset: no RESOLVE_UNIX before ABI 9 (the private folders bind it)")
    table = dict(line.split(" ")[1:] for line in run(exe, "openxr", "libopenxr_wivrn.so", "/usr/lib/libopenxr_monado.so.25",
                                                     "libopenxr_monado.so", "vrclient.so", "libopenxr_wivrn_extra.txt", "lib"))
    check(table == {"libopenxr_wivrn.so": "wivrn/comp_ipc", "/usr/lib/libopenxr_monado.so.25": "monado_comp_ipc",
                    "libopenxr_monado.so": "monado_comp_ipc", "vrclient.so": "-", "libopenxr_wivrn_extra.txt": "-", "lib": "-"},
          "the runtimes' sockets by library: %r" % table)


def test_x11_path_display(exe):
    """With abstract sockets scoped xcb stops at the scope's EPERM (it falls back to the path only on ENOENT or
    ECONNREFUSED): the game gets DISPLAY as X11's socket path, or NVIDIA's Vulkan driver runs its slower EGL core"""
    table = dict(line.split(" ")[1:] for line in run(exe, "x11", ":0", ":12.0", "unix:1", ":0.1", "host:0", ":", ":0x",
                                                     "/tmp/.X11-unix/X0"))
    check(table == {":0": "/tmp/.X11-unix/X0", ":12.0": "/tmp/.X11-unix/X12", "unix:1": "/tmp/.X11-unix/X1", ":0.1": "-",
                    "host:0": "-", ":": "-", ":0x": "-", "/tmp/.X11-unix/X0": "-"}, "X11's displays as paths: %r" % table)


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
        for name in ("setns", "userfaultfd", "keyctl", "add_key", "request_key", "perf_event_open", "bpf", "ptrace"):
            check(bpf_run(prog, arch, nr[name], 0) == ERRNO | EPERM, "%s refused on %#x" % (name, arch))
        check(bpf_run(prog, I386, 102, 2) == ERRNO | ENOSYS and bpf_run(prog, I386, 359, 2) == ERRNO | ENOSYS,
              "another architecture's socketcall and socket refused")
        if arch == X86_64:
            check(bpf_run(prog, arch, 0x40000000 | 41, 2) == ERRNO | ENOSYS, "x32's socket refused")
    check(run(exe, "bpf", I386)[0] == "n 0", "no filter for an architecture the game is not built for")


def profile_of(home):
    """The layout's profile (LONGSHOT_PROFILE)"""
    return home / ".local/share/longshot-launcher/profiles/ana"


def layout(tmp, trust=False, nup=False, headset=None, organized=False):
    """A launcher's layout: ~/.local/share/longshot (the launcher's launcher/ and the game's user folder), an installed game
    folder with bin/longshot, and a profile with a mod (whatever mods are on, every run is confined). nup: the game's files
    read in place from a .nup in ~/Downloads, which the game folder's index names. trust: the profile's trust.json there
    already, as the run before a restart made it. headset: "1" for the Headset row on, "0" for off. organized: #2708's layout
    (the image in data/)"""
    home = tmp / "home"
    user = home / ".local/share/longshot"
    (user / "launcher/work").mkdir(parents=True, exist_ok=True)
    (user / "launcher/settings.json").write_text("{}", encoding="utf-8")
    (profile_of(home) / "settings").mkdir(parents=True, exist_ok=True)   # (the settings' own folder: host/options_path.c)
    (profile_of(home) / "settings/settings.toml").write_text(
        '["system/graphics"]\n' + ("headset = %s\n" % ("true" if headset == "1" else "false") if headset else ""), encoding="utf-8")
    (home / ".cache").mkdir(parents=True, exist_ok=True)
    (home / ".ssh").mkdir(exist_ok=True)
    (home / ".ssh/id_ed25519").write_text("k", encoding="utf-8")
    game = tmp / "game"
    for sub in ("bin", "cache", "logs", "system_mods/discord"):
        (game / sub).mkdir(parents=True, exist_ok=True)
    if organized:
        (game / "data").mkdir()
    for f in ("data/image.bin" if organized else "image.bin", "bin/longshot", "longshot_env.txt", "longshot_version.txt"):
        (game / f).write_text("x", encoding="utf-8")
    profile = profile_of(home)
    (profile / "mods/heart").mkdir(parents=True, exist_ok=True)
    (profile / "mods/heart/mod.json").write_text(json.dumps({"id": "a/heart", "name": "Heart", "runtime": "js"}), encoding="utf-8")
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
        (profile / "trust.json").write_text('{\n  "mods": []\n}\n', encoding="utf-8")
    return home, user, game, run_dir


def apply(exe, tmp, abi=9, sandbox=None, extra=None, no_user=False, no_profile=False, **kw):
    home, user, game, run_dir = layout(tmp, **kw)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "RX_", "LONGSHOT_", "XDG_", "VK_", "LD_", "MESA_",
                                                                       "__GL_", "Steam", "STEAM_", "WAYLAND", "PULSE", "PIPEWIRE",
                                                                       "DBUS_", "T_", "XR_"))}
    env.update(HOME=str(home), XDG_RUNTIME_DIR=str(run_dir), WAYLAND_DISPLAY="wayland-0", T_EXE=str(game / "bin/longshot"),
               T_GAME=str(game), T_OPTIONS=str(profile_of(home) / "settings/settings.toml"), T_ABI=str(abi))
    if not no_profile:
        env["LONGSHOT_PROFILE"] = str(profile_of(home))
    if sandbox is not None:
        env["HOS_SANDBOX"] = sandbox
    # (the builder names the drivers' caches of the game's own before it starts the game: build_core::driver_caches)
    (home / ".cache/longshot/mesa").mkdir(parents=True, exist_ok=True)
    env["MESA_SHADER_CACHE_DIR"] = str(home / ".cache/longshot/mesa")
    env.update(extra or {})
    out = run(exe, *(() if no_user else ("--user", str(user))), env=env)
    rules, said, info = [], [], {"restrict": [], "seccomp": [], "broker": [], "dbus": [], "trust": [], "scripts": [], "mesa": [],
                                 "ruleset": [], "private": [], "bind": [], "held": [], "order": []}
    for line in out:
        word, _, rest = line.partition(" ")
        info["order"].append(word)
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
    check(info["restrict"] == ["8"] and info["seccomp"] == ["5"], "ABI 9: Landlock and seccomp both with TSYNC (seccomp with SPEC_ALLOW too)")
    G, U, P = str(game), str(user), str(profile_of(home))
    writes = [U + "/save/0100000000010000/x", U + "/temp/x", U + "/cache/0/x", U + "/nfc/x", U + "/recordings/a.lsrec",
              U + "/modstore/global/a~heart.json", G + "/cache/longshot_vk_pipelines.bin", G + "/cache/prompts/Common.bntx.zs",
              G + "/logs/longshot_log.txt", G + "/bug-reports/pending/r.txt", G + "/modcache/content/k/x",
              G + "/perf_pending/1.json", G + "/perf_sent/1.json", str(home / ".cache/longshot/mesa/mesa_shader_cache/x"),
              str(home / ".cache/longshot/shaders/spirv.pack")]
    for path in writes:
        check(allowed(rules, path) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the game writes %s" % path)
    check(allowed(rules, P + "/settings/settings.toml.part") & (W | FS_MAKE_REG | FS_REMOVE_FILE) == W | FS_MAKE_REG | FS_REMOVE_FILE,
          "the profile's settings/ written: the file beside itself, then moved over")
    for path in (P + "/profile.json", U + "/longshot_mod_items.txt", G + "/language.txt"):
        check(allowed(rules, path) & W and not allowed(rules, path) & FS_MAKE_REG, "the game writes %s in place" % path)
    check((game / "language.txt").exists(), "language.txt made before its rule")

    # an organized game folder (#2708): the logs, crash records and summaries in diagnostics/, made first; language.txt in
    # config/ written in place; data/ read alone
    orules, _, _, (_, _, ogame, _) = apply(exe, fresh(), organized=True)
    OG = str(ogame)
    for path in (OG + "/diagnostics/logs/longshot_frames.csv", OG + "/diagnostics/bug-reports/pending/r.txt",
                 OG + "/diagnostics/perf_pending/1.json", OG + "/diagnostics/perf_sent/1.json", OG + "/cache/x"):
        check(allowed(orules, path) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "organized: the game writes %s" % path)
    check(all((ogame / "diagnostics" / d).is_dir() for d in ("logs", "bug-reports", "perf_pending", "perf_sent")),
          "organized: diagnostics/'s folders made before their rules")
    check(not (ogame / "logs" / "x").exists() and not allowed(orules, OG + "/perf_pending/1.json") & W, "organized: no flat diagnostics")
    check(allowed(orules, OG + "/config/language.txt") & W and not allowed(orules, OG + "/config/language.txt") & FS_MAKE_REG
          and (ogame / "config/language.txt").exists(), "organized: config/language.txt made, written in place")
    check(not allowed(orules, OG + "/data/image.bin") & W, "organized: data/ never written")
    G = str(game)
    # (the list is the profile's profile.json (the loader's), made before its rule an empty list when the profile has none;
    # the items' journal is the user folder's (the mods' stores' parent), made before its rule)
    check(json.loads((profile_of(home) / "profile.json").read_text(encoding="utf-8")) == {"mods": []},
          "the profile's profile.json made before its rule, a list")
    check((user / "longshot_mod_items.txt").exists(), "the items' journal made before its rule, in the user folder")
    check(not (user / "mods.json").exists() and not (game / "mods.json").exists(), "no mods.json made")
    for sub in ("modstore", "recordings", "save", "save-work", "temp", "cache", "nfc"):
        check((user / sub).is_dir(), "the user folder's %s/ made before its rule" % sub)
    check((game / "modcache").is_dir() and (home / ".cache/longshot/shaders").is_dir(), "modcache/ and the shader store made first")
    # (the profile's trust.json: the unsafe tier's grants, read and never written, made before its rule; the broker is told
    # it before the game is confined, and keeps a grant taken back there)
    trust = P + "/trust.json"
    check(allowed(rules, trust) & FS_READ_FILE and not allowed(rules, trust) & (W | FS_MAKE_REG | FS_TRUNCATE) and
          json.loads((profile_of(home) / "trust.json").read_text(encoding="utf-8")) == {"mods": []} and info["trust"] == [trust],
          "the profile's trust.json is not read alone, made before its rule and named to the broker: %r" % info["trust"])
    for path in (U + "/launcher/settings.json", U + "/launcher/work/x", U + "/new.txt", G + "/longshot_env.txt",
                 G + "/bin/longshot", G + "/longshot_version.txt", G + "/image.bin", G + "/new.txt",
                 P + "/mods/heart/main.js", P + "/new.txt", G + "/system_mods/discord/mod.json", str(home / ".ssh/id_ed25519")):
        check(not allowed(rules, path) & (W | FS_MAKE_REG), "the game does not write %s" % path)
    check(allowed(rules, P + "/mods/heart/mod.json") & FS_READ_FILE and allowed(rules, G + "/system_mods/discord/x") & FS_READ_FILE,
          "the profile's mods and the system mods read")
    check(not allowed(rules, U + "/launcher/settings.json") & FS_READ_FILE and not allowed(rules, str(home / ".ssh/id_ed25519")) & FS_READ_FILE,
          "the launcher's files and the home's are not read")
    check(allowed(rules, G + "/bin/longshot") & FS_EXECUTE, "the executable run")
    check(allowed(rules, str(run_dir / "wayland-0")) & FS_RESOLVE_UNIX and not allowed(rules, str(run_dir / "bus")), "Wayland, not the bus")
    check(info["dbus"] == ["-"], "no filter of the bus: DBUS_SESSION_BUS_ADDRESS left as it was")
    # (Mesa's shader cache: the game's own, not the one the compositor and the browsers share; /dev/shm not without Steam)
    check(info["mesa"] == [str(home / ".cache/longshot/mesa")] and (home / ".cache/longshot/mesa").is_dir() and
          not allowed(rules, str(home / ".cache/mesa_shader_cache/x")) & W and
          not allowed(rules, str(home / ".cache/mesa_shader_cache_db/x")) & W,
          "Mesa's shader cache is the game's own, the one the builder named (%r)" % info["mesa"])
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
    check(not info["private"] and info["held"] == [""], "ABI 9 and later: no private folders (Landlock closes the sockets)")

    # the private folders below ABI 9 (host/sandbox_private.h; here the stand-in): after the broker, before Landlock and
    # seccomp; the Wayland socket bound back, the real bus not; a player's script may start; abstract sockets scoped
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh(), abi=7, extra={"T_PRIVATE": "ok"})
    order = info["order"]
    check("private" in order and order.index("broker") < order.index("private") < order.index("ruleset") <
          order.index("restrict") < order.index("seccomp"), "the order: broker, private folders, Landlock, seccomp (%r)" % order[:12])
    check(info["private"][0].split()[:2] == ["/run", "/tmp"], "/run and /tmp hidden (%r)" % info["private"])
    check(str(run_dir / "wayland-0") in info["bind"] and str(run_dir / "bus") not in info["bind"],
          "the Wayland socket bound back, the session bus not (%r)" % info["bind"])
    check(info["scripts"] == ["1"] and info["held"] == [""] and info["result"] == "0 confined 1 net 1",
          "ABI 7 with the private folders: a player's script may start (%r %r)" % (info["scripts"], info["held"]))
    check(int(info["ruleset"][0].split()[2]) == 3, "ABI 7 with them: signals and abstract sockets scoped (%r)" % info["ruleset"])
    check(any("the private folders:" in s for s in said) and any(s.startswith("sandbox: bound back ") for s in said) and
          not any("script mod is held" in s for s in said), "the log names the private folders and what was bound back")
    # (DBUS_SESSION_BUS_ADDRESS: no filter of the broker's, so unset; with one, pointed at it and its socket bound back)
    case = fresh()   # (the bus in the case's runtime folder: hidden whether the test's folders are in /tmp or not)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, abi=7, extra={
        "T_PRIVATE": "ok", "DBUS_SESSION_BUS_ADDRESS": "unix:path=" + str(case / "run/bus")})
    check(info["dbus"] == ["-"] and info["scripts"] == ["1"], "private, no filter: the session bus's address unset (%r)" % info["dbus"])
    case = fresh()
    (case / "run/longshot-bus-9").mkdir(parents=True)
    proxy = case / "run/longshot-bus-9/bus"
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, abi=7, extra={
        "T_PRIVATE": "ok", "T_DBUS": str(proxy), "DBUS_SESSION_BUS_ADDRESS": "unix:path=" + str(case / "run/bus")})
    check(info["dbus"] == ["unix:path=" + str(proxy)] and str(proxy) in info["bind"] and info["scripts"] == ["1"],
          "private with the broker's filter: pointed at it, its socket bound back (%r)" % info["bind"])
    # (the system refuses: held, the log and the Mods tab's text say why; Landlock and seccomp as before, no abstract scope)
    rules, said, info, _ = apply(exe, fresh(), abi=7)
    check(info["private"] and info["scripts"] == ["0"] and info["result"] == "0 confined 1 net 1" and
          int(info["ruleset"][0].split()[2]) == 2 and info["held"][0].startswith("a player's script mod is held") and
          any(info["held"][0] in s for s in said), "refused: held, confined as before, the reason given (%r)" % info["held"])
    case = fresh()
    (case / "sys/kernel").mkdir(parents=True)
    (case / "sys/kernel/apparmor_restrict_unprivileged_userns").write_text("1\n", encoding="utf-8")
    rules, said, info, _ = apply(exe, case, abi=7, extra={"T_PROC_SYS": str(case / "sys"), "T_PRIVATE": "step:1"})
    check(info["scripts"] == ["0"] and "AppArmor" in info["held"][0] and "userns," in info["held"][0],
          "Ubuntu's AppArmor restriction: the reason and the profile named (%r)" % info["held"])
    rules, said, info, _ = apply(exe, fresh(), abi=7, extra={"T_THREADS": "3", "T_PRIVATE": "ok"})
    check(not info["private"] and info["scripts"] == ["0"] and "3 threads" in info["held"][0],
          "threads already running: no namespace tried, held, said (%r)" % info["held"])
    rules, said, info, _ = apply(exe, fresh(), abi=7, extra={"T_EUID": "0", "T_PRIVATE": "ok"})
    check(not info["private"] and info["scripts"] == ["0"] and "root" in info["held"][0], "root: no namespace, held")
    rules, said, info, _ = apply(exe, fresh(), abi=7, extra={"T_PRIVATE": "ok", "DBUS_SESSION_BUS_ADDRESS": "unix:path=/home/p/.bus"})
    check(not info["private"] and info["scripts"] == ["0"] and "DBUS_SESSION_BUS_ADDRESS" in info["held"][0],
          "a bus outside the hidden folders: no namespace, held (%r)" % info["held"])
    rules, said, info, _ = apply(exe, fresh(), abi=5, extra={"T_PRIVATE": "ok", "DBUS_SESSION_BUS_ADDRESS": "unix:abstract=/tmp/dbus-x"})
    check(not info["private"] and info["scripts"] == ["0"] and "abstract" in info["held"][0], "an abstract bus below ABI 6: held")
    rules, said, info, _ = apply(exe, fresh(), abi=6, extra={"T_PRIVATE": "ok", "DBUS_SESSION_BUS_ADDRESS": "unix:abstract=/tmp/dbus-x"})
    check(info["private"] and info["scripts"] == ["1"] and int(info["ruleset"][0].split()[2]) == 3 and info["dbus"] == ["-"],
          "an abstract bus from ABI 6: the private folders and the scope close it")
    rules, said, info, _ = apply(exe, fresh(), abi=0, extra={"T_PRIVATE": "ok"})
    check(not info["private"] and info["scripts"] == ["0"], "no Landlock: no private folders (files open: held anyway)")
    rules, said, info, _ = apply(exe, fresh(), abi=8, extra={"T_NO_SPEC_ALLOW": "1"})
    check(info["seccomp"] == ["5", "1"] and info["result"] == "0 confined 1 net 1",
          "SPEC_ALLOW unknown (before 4.17): asked again without it, the network closed (%r)" % info["seccomp"])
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
    (case / "game/settings").mkdir(parents=True, exist_ok=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, no_user=True, extra={
        "T_OPTIONS": str(case / "game/settings/settings.toml"), "T_USER_DIR": str(case / "home/.local/share/longshot")})
    check(allowed(rules, str(game / "settings/settings.toml")) & W and not allowed(rules, str(game / "new.txt")) & FS_MAKE_REG and
          not allowed(rules, str(game / "longshot_env.txt")) & W, "without --user: the settings' folder alone in the game folder")
    check(allowed(rules, str(user / "save/x")) & (W | FS_MAKE_REG) == W | FS_MAKE_REG and
          allowed(rules, str(user / "longshot_mod_items.txt")) & W and not allowed(rules, str(user / "new.txt")) & FS_MAKE_REG,
          "without --user: the user folder main() chose, its folders written, itself not")
    # no profile: the settings in the game folder's settings/ (host/options_path.c), that folder written, so the game's
    # settings.toml.part is made beside the file and moved over it (settings_now.rs write_whole); nothing else in the game folder
    case = fresh()
    (case / "game/settings").mkdir(parents=True, exist_ok=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"T_OPTIONS": str(case / "game/settings/settings.toml")})
    part = str(game / "settings/settings.toml.part")
    check(allowed(rules, str(game / "settings")) & FS_MAKE_REG and allowed(rules, part) & (W | FS_REMOVE_FILE) == W | FS_REMOVE_FILE
          and allowed(rules, str(game / "settings/settings.toml")) & W and not allowed(rules, str(game / "new.txt")) & FS_MAKE_REG,
          "no profile: the game folder's settings/ written (the file written beside itself, then moved over), the game folder not")
    # (main() chose none: the game folder's user/, among the game's own folders)
    case = fresh()
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, no_user=True, extra={"T_OPTIONS": str(case / "game/settings/settings.toml")})
    check(allowed(rules, str(game / "user/save/x")) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "no folder chosen: the game folder's user/")
    # A launcher profile's saves/ (host/save_dir.h): its save/ and save-work/ written as the user folder's,
    # the folder itself listed and not written, nothing beside it; the user folder's own rules kept
    case = fresh()
    profile = case / "home/.local/share/longshot/launcher/profiles/two/saves"
    for sub in ("save", "save-work", "modstore"):
        (profile / sub).mkdir(parents=True)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, extra={"T_SAVE_DIR": str(profile)})
    for path in (profile / "save/5a3c9e1f0b7d24680000000000000001/slot_00/progress.sav", profile / "save-work/x.journal",
                 profile / "modstore/save/5a3c9e1f0b7d24680000000000000001/slot_00/a~heart.json"):
        check(allowed(rules, str(path)) & (W | FS_MAKE_REG) == W | FS_MAKE_REG, "the profile's saves/: the game writes %s" % path)
    check(allowed(rules, str(profile)) & FS_READ_DIR and not allowed(rules, str(profile / "new.txt")) & (W | FS_MAKE_REG),
          "the profile's saves/: the folder listed, not written")
    check(not allowed(rules, str(profile.parent / "other/save/x")) & (W | FS_MAKE_REG) and
          not allowed(rules, str(profile.parent.parent / "one/saves/save/x")) & (W | FS_MAKE_REG),
          "the profile's saves/: another profile's saves are not written")
    check(any("the profile's saves/" in s for s in said), "the profile's saves/: the log names its rules")
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh())
    check(not any("the profile's saves/" in s for s in said), "no profile: no rule of its saves")

    # the Headset row in settings.toml: the active OpenXR runtime as the OpenXR loader finds it, its manifest
    # read alone, its library's folder read and run, its one socket. With the row off, today's rules exactly
    def runtime(case, manifest, library, socket=None):   # (a manifest naming library, the library made, the socket's stand-in)
        manifest.parent.mkdir(parents=True, exist_ok=True)
        manifest.write_text(json.dumps({"file_format_version": "1.0.0", "runtime": {"name": "R", "library_path": str(library)}}),
                            encoding="utf-8")
        lib = library if library.is_absolute() else manifest.parent / library
        lib.parent.mkdir(parents=True, exist_ok=True)
        lib.write_text("x", encoding="utf-8")
        if socket:
            (case / "run" / socket).parent.mkdir(parents=True, exist_ok=True)
            (case / "run" / socket).write_text("", encoding="utf-8")
        return lib.resolve().parent
    def headset_rules(rules):
        return [r for r in rules if "openxr" in r[1] or "/xr/" in r[1] or "/flatpak/" in r[1] or "comp_ipc" in r[1]]
    case = fresh()
    active = case / "home/.config/openxr/1/active_runtime.json"
    lib = runtime(case, active, case / "home/xr/wivrn/libopenxr_wivrn.so", "wivrn/comp_ipc")
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, headset="1")
    check(allowed(rules, str(active)) == FS_READ_FILE, "Headset: the manifest read alone (%d)" % allowed(rules, str(active)))
    check(allowed(rules, str(lib / "libopenxr_wivrn.so")) & (FS_READ_FILE | FS_EXECUTE) == FS_READ_FILE | FS_EXECUTE and
          not allowed(rules, str(lib / "x")) & (W | FS_MAKE_REG), "Headset: the library's folder read and run, not written")
    check(allowed(rules, str(run_dir / "wivrn/comp_ipc")) == FS_RESOLVE_UNIX and not allowed(rules, str(run_dir / "bus")) and
          not allowed(rules, str(run_dir / "wivrn/x")) and not allowed(rules, str(home / "xr/x")) & FS_READ_FILE and
          not allowed(rules, str(home / ".config/openxr/1/other.json")) & FS_READ_FILE, "Headset: the socket alone, nothing beside")
    check(len([s for s in said if s.startswith("sandbox: allowed") and s.endswith("(Headset))")]) == 3 and info["result"] == "0 confined 1 net 1",
          "Headset: one allowed line each, confined (%r)" % [s for s in said if "Headset" in s])
    # (the row off, a runtime there: the same rules and lines as with no runtime at all, the case's folder aside)
    def same(case):
        rules, said, info, _ = apply(exe, case)
        return sorted((a, p.replace(str(case), "@")) for a, p in rules), [s.replace(str(case), "@") for s in said]
    off = fresh()
    runtime(off, off / "home/.config/openxr/1/active_runtime.json", off / "home/xr/wivrn/libopenxr_wivrn.so", "wivrn/comp_ipc")
    check(same(off) == same(fresh()), "Headset off: today's rules and lines, byte for byte")
    check(not headset_rules(apply(exe, off)[0]) and not any("Headset" in s for s in apply(exe, off)[1]), "Headset off: nothing given")
    rules, said, _, _ = apply(exe, off, headset="0")
    check(not headset_rules(rules) and not any("Headset" in s for s in said), "Headset off (headset=0): nothing given")
    # (the Builder's shader preparation never starts the headset: nothing given)
    case = fresh()
    runtime(case, case / "home/.config/openxr/1/active_runtime.json", case / "home/xr/wivrn/libopenxr_wivrn.so", "wivrn/comp_ipc")
    check(not headset_rules(apply(exe, case, headset="1", extra={"LONGSHOT_PREPARE_ONLY": "1"})[0]), "the shader preparation: nothing given")
    # (a relative library_path, against the manifest's folder; Monado's socket)
    case = fresh()
    active = case / "home/.config/openxr/1/active_runtime.json"
    lib = runtime(case, active, Path("../../../xr/monado/libopenxr_monado.so"), "monado_comp_ipc")
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, headset="1")
    check(lib == home / "xr/monado" and allowed(rules, str(lib / "libopenxr_monado.so")) & FS_EXECUTE and
          allowed(rules, str(run_dir / "monado_comp_ipc")) == FS_RESOLVE_UNIX, "Headset: a relative library_path, Monado's socket")
    # (active_runtime.json a link, as WiVRn's Flatpak makes it: its target read, the library against the target's folder)
    case = fresh()
    target = case / "flatpak/files/share/openxr/1/openxr_wivrn.json"
    lib = runtime(case, target, Path("../../../lib/wivrn/libopenxr_wivrn.so"), "wivrn/comp_ipc")
    active = case / "home/.config/openxr/1/active_runtime.json"
    active.parent.mkdir(parents=True)
    active.symlink_to(target)
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, headset="1")
    check(lib == case / "flatpak/files/lib/wivrn" and allowed(rules, str(target)) == FS_READ_FILE and
          allowed(rules, str(lib / "libopenxr_wivrn.so")) & FS_EXECUTE and not allowed(rules, str(home / "lib/wivrn/x")) and
          not allowed(rules, str(active)) and allowed(rules, str(run_dir / "wivrn/comp_ipc")) & FS_RESOLVE_UNIX,
          "Headset: a linked manifest: the target read, its library beside it (%r)" % headset_rules(rules))
    # (XR_RUNTIME_JSON alone when set, as the loader; one not there: nothing given, no crash)
    case = fresh()
    runtime(case, case / "home/.config/openxr/1/active_runtime.json", case / "home/xr/wivrn/libopenxr_wivrn.so", "wivrn/comp_ipc")
    named = case / "dev/rt.json"
    lib = runtime(case, named, case / "dev/lib/libstandin.so")
    rules, said, info, _ = apply(exe, case, headset="1", extra={"XR_RUNTIME_JSON": str(named)})
    check(allowed(rules, str(named)) == FS_READ_FILE and allowed(rules, str(lib / "libstandin.so")) & FS_EXECUTE and
          not allowed(rules, str(case / "home/.config/openxr/1/active_runtime.json")) and not allowed(rules, str(case / "run/wivrn/comp_ipc")),
          "Headset: XR_RUNTIME_JSON alone (%r)" % headset_rules(rules))
    rules, said, info, _ = apply(exe, case, headset="1", extra={"XR_RUNTIME_JSON": str(case / "missing.json")})
    check(not headset_rules(rules) and info["result"] == "0 confined 1 net 1" and any("missing.json is not there" in s for s in said),
          "Headset: a manifest not there: nothing given, confined, said (%r)" % headset_rules(rules))
    # (the library in the home itself: not given; the socket not there: not given; both said)
    case = fresh()
    runtime(case, case / "home/.config/openxr/1/active_runtime.json", case / "home/libopenxr_wivrn.so")
    rules, said, info, (home, *_) = apply(exe, case, headset="1")
    check(not allowed(rules, str(home / "libopenxr_wivrn.so")) & FS_READ_FILE and not allowed(rules, str(home / ".ssh/id_ed25519")) and
          any("the home, the root or a system folder" in s for s in said) and any("comp_ipc is not there" in s for s in said),
          "Headset: a library in the home itself and a socket not there: not given, said (%r)" % [s for s in said if "Headset" in s])
    # (both names in the first folder: both read, newer loaders taking the architecture's)
    case = fresh()
    plain, arch = case / "home/.config/openxr/1/active_runtime.json", case / "home/.config/openxr/1/active_runtime.x86_64.json"
    runtime(case, plain, case / "home/xr/a/libopenxr_monado.so")
    runtime(case, arch, case / "home/xr/b/libopenxr_monado.so")
    rules, said, info, _ = apply(exe, case, headset="1")
    if os.uname().machine == "x86_64":
        check(allowed(rules, str(plain)) & FS_READ_FILE and allowed(rules, str(arch)) & FS_READ_FILE and
              allowed(rules, str(case / "home/xr/a/x.so")) & FS_EXECUTE and allowed(rules, str(case / "home/xr/b/x.so")) & FS_EXECUTE,
              "Headset: active_runtime.x86_64.json and active_runtime.json both read")
    # (a folder named as the manifest, by XR_RUNTIME_JSON or a link: never given whole; a manifest with no library_path:
    # nothing given; each said)
    case = fresh()
    rules, said, info, (home, *_) = apply(exe, case, headset="1", extra={"XR_RUNTIME_JSON": str(case / "home")})
    check(not headset_rules(rules) and not allowed(rules, str(home / ".ssh/id_ed25519")) & FS_READ_FILE and
          any("is not an OpenXR runtime's manifest" in s for s in said), "Headset: a folder as the manifest: nothing given (%r)" % rules[-3:])
    case = fresh()
    (case / "home/.config/openxr/1").mkdir(parents=True)
    (case / "home/.config/openxr/1/active_runtime.json").symlink_to(case / "home")
    rules, said, info, (home, *_) = apply(exe, case, headset="1")
    check(not allowed(rules, str(home / ".ssh/id_ed25519")) & FS_READ_FILE and any("is not an OpenXR runtime's manifest" in s for s in said),
          "Headset: active_runtime.json linked to the home: nothing given")
    case = fresh()
    broken = case / "home/.config/openxr/1/active_runtime.json"
    broken.parent.mkdir(parents=True)
    broken.write_text('{"file_format_version": "1.0.0", "runtime": {"name": "R"}}', encoding="utf-8")
    rules, said, info, _ = apply(exe, case, headset="1")
    check(not headset_rules(rules) and any("is not an OpenXR runtime's manifest" in s for s in said), "Headset: no library_path: nothing given")
    # (a bare library name: the system's search, no folder given, the socket by its name; a runtime found in XDG_CONFIG_DIRS
    # when the config home has none, a relative entry skipped)
    case = fresh()
    bare = case / "home/.config/openxr/1/active_runtime.json"
    bare.parent.mkdir(parents=True)
    bare.write_text('{"file_format_version": "1.0.0", "runtime": {"name": "R", "library_path": "libopenxr_wivrn.so"}}', encoding="utf-8")
    (case / "run/wivrn").mkdir(parents=True)
    (case / "run/wivrn/comp_ipc").write_text("", encoding="utf-8")
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, headset="1")
    check(sorted(p for _, p in headset_rules(rules)) == sorted([str(bare), str(run_dir / "wivrn/comp_ipc")]),
          "Headset: a bare library name: the manifest and the socket, no folder (%r)" % headset_rules(rules))
    case = fresh()
    system = case / "xdg/openxr/1/active_runtime.json"
    lib = runtime(case, system, case / "opt/xr/libopenxr_monado.so")
    rules, said, info, _ = apply(exe, case, headset="1", extra={"XDG_CONFIG_DIRS": "relative/x:" + str(case / "xdg")})
    check(allowed(rules, str(system)) == FS_READ_FILE and allowed(rules, str(lib / "libopenxr_monado.so")) & FS_EXECUTE,
          "Headset: found in XDG_CONFIG_DIRS (%r)" % headset_rules(rules))
    # (below ABI 9 the socket is bound back into the private runtime folder)
    case = fresh()
    runtime(case, case / "home/.config/openxr/1/active_runtime.json", case / "home/xr/wivrn/libopenxr_wivrn.so", "wivrn/comp_ipc")
    rules, said, info, (home, user, game, run_dir) = apply(exe, case, abi=7, headset="1", extra={"T_PRIVATE": "ok"})
    check(str(run_dir / "wivrn/comp_ipc") in info["bind"] and str(run_dir / "wivrn") not in info["bind"],
          "Headset, ABI 7: the runtime's socket alone bound back (%r)" % info["bind"])

    # no profile: no list, no trust file and no player's mods (the loader has none either); the game folder's mods.json and
    # mods-trust.json of before profiles neither made nor granted
    rules, said, info, (home, user, game, run_dir) = apply(exe, fresh(), no_profile=True)
    check(info["trust"] == [""] and not (game / "mods.json").exists() and not (game / "mods-trust.json").exists() and
          not allowed(rules, str(game / "mods.json")) & W and not (profile_of(home) / "profile.json").exists(),
          "no profile: no list or trust file made or granted (%r)" % info["trust"])
    check(not allowed(rules, str(profile_of(home) / "mods/heart/mod.json")) & FS_READ_FILE, "no profile: its mods not read")
    # LONGSHOT_DEV_MODS (mod run's, the test mode's): each folder read, never written
    case = fresh()
    one, two = case / "dev/hud", case / "dev/map"
    for d in (one, two):
        d.mkdir(parents=True)
    rules, said, info, _ = apply(exe, case, extra={"LONGSHOT_DEV_MODS": "%s:%s" % (one, two)})
    for d in (one, two):
        check(allowed(rules, str(d / "main.js")) & FS_READ_FILE and not allowed(rules, str(d / "main.js")) & (W | FS_MAKE_REG),
              "LONGSHOT_DEV_MODS: %s read alone" % d)
    check(not allowed(rules, str(case / "dev/other.txt")) & FS_READ_FILE, "LONGSHOT_DEV_MODS: nothing beside its folders")
    # ... never the home, the root, a folder above the home nor a system folder (sbx_folder_narrow; Windows' plan refuses
    # the same)
    case = fresh()
    rules, said, info, _ = apply(exe, case, extra={"LONGSHOT_DEV_MODS": "%s:/:/usr:%s" % (case / "home", case)})
    check(not allowed(rules, str(case / "home/.ssh/id_ed25519")) & FS_READ_FILE,
          "LONGSHOT_DEV_MODS: the home, the root, a system folder or one above the home not read")
    # a restart's broker (adopted): the kernel says whether the run before confined this process whole (a network socket and
    # a write of the trust file refused). Then no second layer; else this run confines itself, and what it cannot confine
    # holds a player's script mod, as at any start (audit N1: adopting the broker alone never counts as confined)
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"T_ADOPTED": "1", "T_KERNEL_CONFINED": "1"})
    check(not rules and not info["restrict"] and info["result"] == "0 confined 1 net 1" and info["scripts"] == ["1"],
          "a restart over a run confined whole: no second layer (%s)" % info.get("result"))
    rules, said, info, _ = apply(exe, fresh(), abi=7, trust=True, extra={"T_ADOPTED": "1", "T_KERNEL_CONFINED": "1"})
    check(not rules and info["result"] == "0 confined 1 net 1" and info["scripts"] == ["0"] and not info["private"] and
          "restart" in info["held"][0], "a restart over a run confined whole on ABI 7 with no private folders: held (%r)" % info["held"])
    def private_mounts(case):   # (the hidden folders with the private tmpfs on top: /run, /tmp, and the case's runtime folder)
        mounts = case / "mountinfo"
        mounts.write_text("".join("%d 1 0:%d / %s rw - tmpfs longshot-private rw\n" % (90 + i, 50 + i, d)
                                  for i, d in enumerate(("/run", "/tmp", str(case / "run")))), encoding="utf-8")
        return str(mounts)
    case = fresh()
    rules, said, info, _ = apply(exe, case, abi=7, trust=True, extra={"T_ADOPTED": "1", "T_KERNEL_CONFINED": "1",
                                                                     "T_MOUNTINFO": private_mounts(case)})
    check(not rules and not info["private"] and info["scripts"] == ["1"],
          "a restart over a run confined whole whose private folders are in place (mountinfo): a player's script may start")
    case = fresh()
    rules, said, info, _ = apply(exe, case, abi=7, trust=True, extra={"T_ADOPTED": "1", "T_MOUNTINFO": private_mounts(case)})
    check(rules and not info["private"] and info["scripts"] == ["1"] and int(info["ruleset"][0].split()[2]) == 3,
          "a restart that confines itself again over the private folders kept: none made again, scope kept")
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"T_ADOPTED": "1"})
    check(rules and info["restrict"] == ["8"] and info["seccomp"] == ["5"] and info["result"] == "0 confined 1 net 1",
          "a restart over a run that was not confined: it confines itself again (%s, %d rules)" % (info.get("result"), len(rules)))
    rules, said, info, _ = apply(exe, fresh(), abi=0, trust=True, extra={"T_ADOPTED": "1"})
    check(not rules and info["result"].startswith("0 confined 0"),
          "a restart over a run that was not confined, no Landlock in this one either: not confined, a script mod held (%s)"
          % info.get("result"))
    # confined by the builder (ABI 9: build_core::sandbox_linux, Landlock and no_new_privs between its fork and the exec):
    # the kernel asked (the root folder refused), then no Landlock of the game's own, the builder's broker adopted, seccomp
    # added; the builder's word alone, with the kernel saying otherwise, is not taken
    by = {"LONGSHOT_SANDBOX_BY_BUILDER": "9", "LONGSHOT_BROKER_FD": "9"}
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra=dict(by, T_BUILDER_CONFINED="1"))
    check(not rules and not info["ruleset"] and not info["restrict"] and info["seccomp"] == ["5"] and info["broker"] and
          info["result"] == "0 confined 1 net 1" and info["scripts"] == ["1"],
          "confined by the builder: seccomp alone, the broker adopted (%s, %r)" % (info.get("result"), info["order"][:6]))
    check(any("confined by the builder" in s for s in said), "the log says the builder confined it")
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra=dict(by, T_BUILDER_CONFINED="1", T_KERNEL_CONFINED="1"))
    check(not info["seccomp"] and info["result"] == "0 confined 1 net 1", "a restart confined by the builder: no second filter")
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"LONGSHOT_SANDBOX_BY_BUILDER": "9", "T_BUILDER_CONFINED": "1"})
    check(not info["broker"] and info["result"] == "0 confined 1 net 1" and any("no broker" in s for s in said),
          "confined by the builder, no broker handed: none started from inside the sandbox")
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra=by)
    check(rules and info["restrict"] == ["8"] and info["result"] == "0 confined 1 net 1",
          "the builder's word with the kernel saying it is not confined: the game confines itself")
    # no Landlock, strict
    rules, said, info, _ = apply(exe, fresh(), abi=0, sandbox="strict")
    check(info["result"].startswith("-1"), "HOS_SANDBOX=strict without Landlock refuses to start")


def test_private_real(cc, tmp):
    """host/sandbox_private.h for real when the system lets this test make a user namespace (else said and skipped): a child
    process (the driver) joins the private folders made over a folder of the test's own. A socket bound back is reachable,
    one not bound is gone; a folder bound back keeps its files; a link is made again; the working folder kept; the ids the
    same; no capability left (no mount, no unmount); a step failing in the helper leaves the process as it was. The test's
    own view of the folder is the same afterwards"""
    root = tmp / "private"
    for d in ("h/run", "h/sub/dir", "h/inner/dir", "out"):
        (root / d).mkdir(parents=True)
    (root / "h/secret.txt").write_text("s", encoding="utf-8")
    (root / "h/sub/dir/f.txt").write_text("f", encoding="utf-8")
    (root / "h/sub/other.txt").write_text("o", encoding="utf-8")
    (root / "h/inner/dir/f.txt").write_text("f", encoding="utf-8")
    (root / "out/o.txt").write_text("o", encoding="utf-8")
    (root / "h/link").symlink_to(root / "out")
    src, exe = tmp / "private_driver.c", tmp / "private_driver"
    src.write_text(PRIVATE_DRIVER, encoding="utf-8")
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                   check=True, timeout=120)
    out = run(exe, root, os.getuid(), os.getgid())
    got = dict(line.split(" ", 1) for line in out)
    if "skip" in got:
        print("test_sandbox_linux: the real private folders skipped: this system refuses a user namespace here (%s)" % got["skip"])
        return
    check(got.get("same") == "1" and got.get("failed", "").startswith("7 bind"),
          "a step failing in the helper: the process as it was (%r)" % out)
    check(got.get("status", "").startswith("0 "), "the private folders made: %r" % out)
    want = {"joined": "1", "keep": "1", "drop": "0", "secret": "0", "dir": "1", "inner": "1", "cwd": "1", "uid": "1",
            "caps": "1", "umount": "1", "mount": "1", "mountinfo": "1"}
    check(all(got.get(k) == v for k, v in want.items()), "inside them: %r" % {k: got.get(k) for k in want})
    check(got.get("link") == "%s 1" % (root / "out"), "the link made again, its target outside read (%r)" % got.get("link"))
    for path in ("h/secret.txt", "h/sub/other.txt", "h/run/drop.sock", "h/run/keep.sock", "h/link"):
        check(os.path.lexists(root / path), "the test's own view untouched: %s there" % path)


def test_game_told():
    """host/hos_main.c tells the game side what the sandbox did, once its log is open: files and the network both confined
    (never one of the two). And the game side's own HOS_SANDBOX=0 (game/crates/longshot-game/src/runtime.rs confined) takes
    as off exactly the words host/sandbox_plan.h sbx_mode_of takes as off: a word the host confines for must never let a
    player's script start unconfined"""
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    told = "game_set_confined(hos_sandbox_lets_scripts());"
    check(told in main, "host/hos_main.c does not tell the game side whether a player's script may start: %s" % told)
    check("game_set_held_why(hos_sandbox_held_why());" in main, "host/hos_main.c hands the game side the held reason")
    linux = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check("lets_scripts = sbx_lets_scripts(fs, net, plan.abi, hidden)" in linux,
          "Linux: files, the network and the local services (ABI 9, or the private folders)")
    windows = (ROOT / "host/sandbox_windows.c").read_text(encoding="utf-8")
    check("const char *hos_sandbox_held_why(void) { return lets_scripts ? \"\" : held_why; }" in linux and
          "const char *hos_sandbox_held_why(void) {" in windows, "the held reason given on both")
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
    check(linux_main.index("load_longshot_env();") < start and linux_main.index("hos_options_choose();") < start,
          "the sandbox after longshot_env.txt and the settings file are chosen")
    allowed_fn = block(main, "static int env_line_allowed(const char *name, const char *value) {")
    own = block(main, "static int env_sandbox_own(const char *name) {")
    for name in ("HOS_SANDBOX", "LONGSHOT_BROKER_FD", "LONGSHOT_BROKER_PIPE", "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER",
                 "LONGSHOT_SANDBOX_BY_BUILDER", "LONGSHOT_BUS_DIR"):
        check('!strcmp(name, "%s")' % name in own, "%s is refused from longshot_env.txt and HOS_ENV_FILE's file" % name)
    check("if (env_sandbox_own(name)) return 0;" in allowed_fn and
          "if (other && *other && env_sandbox_own(s)) {" in block(main, "static void load_longshot_env(void) {"),
          "the sandbox's switches come from the real environment only, never longshot_env.txt or HOS_ENV_FILE's file")
    plan = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check(plan.index("hos_broker_launch(game)") < plan.index("private_folders(plan.abi, &in, bus_before, 1);") <
          plan.index("apply_landlock(&confine, &in, threads)") < plan.index("apply_seccomp(threads)"),
          "the broker is started before the process is confined; the private folders before Landlock and seccomp")
    # (the OpenXR runtime's rules only with the Headset row on, its key read as the renderer reads it)
    check("    if (headset_on(options)) openxr_runtime(&in);" in plan and plan.count("openxr_runtime(&in)") == 1 and
          plan.index("if (headset_on(options))") < plan.index("private_folders(plan.abi, &in, bus_before, 1);"),
          "the OpenXR runtime found only with the Headset row on, before the private folders and the rules")
    headset = (ROOT / "gpu/vk/vk_headset.cpp").read_text(encoding="utf-8")
    check('options_line("headset"' in block(headset, "bool asked() {") and
          'game_options_value("headset"' in block(plan, "static int headset_on(const char *options) {") and
          all('env_on("LONGSHOT_PREPARE_ONLY")' in b for b in (block(headset, "bool asked() {"),
                                                              block(plan, "static int headset_on(const char *options) {"))),
          "the sandbox reads the Headset row as gpu/vk/vk_headset.cpp asked does")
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
        test_x11_path_display(exe)
        test_bpf(exe)
        test_private_plan(exe, tmp)
        test_apply(args.cc, tmp)
        test_private_real(args.cc, tmp)
        test_game_told()
    test_source()
    print("PASS: HOS_SANDBOX and when it confines (every run but with it off), the Landlock plan per ABI, the rules, the seccomp "
          "filter, the private folders' plan and gate, sandbox_linux.c over a stand-in kernel, the game side told, the order "
          "in main()")


if __name__ == "__main__":
    main()
