/* (longshot) The process sandbox's decisions, as plain C with no system call (host/sandbox_linux.c applies them; docs/dev/reference/sandbox.md
   says what they mean for a player): whether the game confines itself, what a Landlock ABI lets it restrict, the rules it is given
   for the folders and files it uses, and the seccomp filter that takes the network from it. tests/test_sandbox_linux.py builds
   this header alone, with made-up folders and every ABI number, and runs the filter it makes through an interpreter of its own.

   The Landlock ABIs (the kernel's Documentation/userspace-api/landlock.rst):
     1 (5.13) files and folders            2 (5.19) REFER: a rename or link between folders
     3 (6.2)  TRUNCATE                      4 (6.7)  TCP bind and connect
     5 (6.10) IOCTL_DEV: ioctls on devices  6 (6.12) scopes: abstract UNIX sockets and signals
     7 (6.15) logging flags                  8 (7.0)  RESTRICT_SELF_TSYNC: every thread at once
     9 (7.1)  RESOLVE_UNIX: pathname UNIX sockets
   The constants are spelled here rather than taken from <linux/landlock.h>: a build machine's headers may be older than the
   kernel the game runs on, and the ABI number decides at run time what is asked for. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Landlock's rights ---- */
#define SBX_FS_EXECUTE (1ull << 0)
#define SBX_FS_WRITE_FILE (1ull << 1)
#define SBX_FS_READ_FILE (1ull << 2)
#define SBX_FS_READ_DIR (1ull << 3)
#define SBX_FS_REMOVE_DIR (1ull << 4)
#define SBX_FS_REMOVE_FILE (1ull << 5)
#define SBX_FS_MAKE_CHAR (1ull << 6)
#define SBX_FS_MAKE_DIR (1ull << 7)
#define SBX_FS_MAKE_REG (1ull << 8)
#define SBX_FS_MAKE_SOCK (1ull << 9)
#define SBX_FS_MAKE_FIFO (1ull << 10)
#define SBX_FS_MAKE_BLOCK (1ull << 11)
#define SBX_FS_MAKE_SYM (1ull << 12)
#define SBX_FS_REFER (1ull << 13)
#define SBX_FS_TRUNCATE (1ull << 14)
#define SBX_FS_IOCTL_DEV (1ull << 15)
#define SBX_FS_RESOLVE_UNIX (1ull << 16)
#define SBX_NET_BIND_TCP (1ull << 0)
#define SBX_NET_CONNECT_TCP (1ull << 1)
#define SBX_SCOPE_ABSTRACT_UNIX (1ull << 0)
#define SBX_SCOPE_SIGNAL (1ull << 1)
#define SBX_RESTRICT_TSYNC (1u << 3)
#define SBX_ABI_KNOWN 9   /* (the newest ABI this file knows: a newer kernel is asked for no more than this) */

/* the rights a rule on a file (not a folder) may carry: Landlock refuses a folder's rights on a file */
#define SBX_FS_FILE_RIGHTS (SBX_FS_EXECUTE | SBX_FS_WRITE_FILE | SBX_FS_READ_FILE | SBX_FS_TRUNCATE | SBX_FS_IOCTL_DEV | SBX_FS_RESOLVE_UNIX)

/* the sets the rules are made of */
#define SBX_RO (SBX_FS_READ_FILE | SBX_FS_READ_DIR)
#define SBX_RX (SBX_RO | SBX_FS_EXECUTE)
#define SBX_RW (SBX_RO | SBX_FS_WRITE_FILE | SBX_FS_TRUNCATE | SBX_FS_MAKE_REG | SBX_FS_MAKE_DIR | SBX_FS_REMOVE_FILE | \
                SBX_FS_REMOVE_DIR | SBX_FS_REFER)
#define SBX_FILE_RW (SBX_FS_READ_FILE | SBX_FS_WRITE_FILE | SBX_FS_TRUNCATE)   /* (one file written in place: no new file beside it) */
#define SBX_DEV (SBX_RO | SBX_FS_WRITE_FILE | SBX_FS_IOCTL_DEV)
#define SBX_PROC (SBX_RO | SBX_FS_WRITE_FILE)
#define SBX_SOCKDIR (SBX_RW | SBX_FS_MAKE_SOCK)
#define SBX_RESOLVE (SBX_FS_RESOLVE_UNIX)

/* ---- HOS_SANDBOX, and when the game confines itself ----
   Every run confines itself (through the builder) by default, mods or none, wherever the platform allows it: unset (or
   any word not below) and 1 are the same. A step the system refuses (no Landlock in the kernel, a rule refused, a drive
   with no ACLs) leaves the run unconfined with log lines saying why, and a player's script mod is then held
   (game/game.h game_set_confined). 0 turns it off (a player's script mods run unconfined then: for debugging), strict
   refuses to start unconfined. Read from the real environment only (host/hos_main.c's env_sandbox_own refuses it from
   longshot_env.txt and from HOS_ENV_FILE's file, either of which a confined run could write). The builder's --prepare-shaders run, which runs no game, is not
   confined */
enum { SBX_MODE_OFF = 0, SBX_MODE_ON = 1, SBX_MODE_STRICT = 2, SBX_MODE_AUTO = 3 };
static inline int sbx_mode_of(const char *v) {
    if (!v || !*v) return SBX_MODE_AUTO;
    char low[16];
    size_t n = 0;
    for (; v[n] && n + 1 < sizeof low; n++) low[n] = (char)(v[n] >= 'A' && v[n] <= 'Z' ? v[n] + 32 : v[n]);
    low[n] = 0;
    if (v[n]) return SBX_MODE_AUTO;   /* (longer than any word here: not one of them) */
    if (!strcmp(low, "0") || !strcmp(low, "off") || !strcmp(low, "false") || !strcmp(low, "no")) return SBX_MODE_OFF;
    if (!strcmp(low, "1") || !strcmp(low, "on") || !strcmp(low, "true") || !strcmp(low, "yes")) return SBX_MODE_ON;
    if (!strcmp(low, "strict")) return SBX_MODE_STRICT;
    return SBX_MODE_AUTO;
}
/* Whether this run sets out to confine itself: every mode but off */
static inline int sbx_should_confine(int mode) { return mode != SBX_MODE_OFF; }
/* What a run's mode is called in the log */
static inline const char *sbx_mode_name(int mode) {
    return mode == SBX_MODE_STRICT ? "HOS_SANDBOX=strict" : mode == SBX_MODE_ON ? "HOS_SANDBOX=1" : mode == SBX_MODE_OFF ? "HOS_SANDBOX=0"
                                                                                                        : "the default";
}

/* ---- what an ABI allows ---- */
typedef struct {
    int abi;                 /* (as the kernel said, 0: no Landlock; capped at SBX_ABI_KNOWN) */
    uint64_t fs;             /* the file rights handled (denied unless a rule allows them) */
    uint64_t net;            /* TCP: handled with no rule, so no TCP bind or connect at all */
    uint64_t scoped;         /* signals (from ABI 6) and abstract UNIX sockets (from ABI 9) kept inside the sandbox */
    uint32_t restrict_flags; /* SBX_RESTRICT_TSYNC from ABI 8 */
    int private_folders;     /* (below ABI 9) the private folders hide /run, /tmp and $XDG_RUNTIME_DIR: sbx_private_* below */
} SbxAbiPlan;

/* Abstract sockets are scoped from ABI 9, or from 6 when the private folders are in place: with pathname sockets open
   (below 9, no private folders) the scope would close little and break obs-vkcapture (its abstract socket) for nothing.
   Where the session bus and the user's other pathname sockets are out of reach (ABI 9's RESOLVE_UNIX, or the private
   folders), the abstract ones are closed too: an old session's bus may be an abstract socket. X11's abstract address is
   one of them: xcb falls back to /tmp/.X11-unix's socket only on ENOENT or ECONNREFUSED, not the scope's EPERM, so the
   game is given DISPLAY in its path form (sbx_x11_path_display): without an X server NVIDIA's Vulkan driver runs its EGL
   core, about 1.8x the recording thread's CPU */
/* X11's pathname socket for display (":N", ":N.0", "unix:N", "unix:N.0") into out: 1, or 0 (another form, a screen
   other than 0, too long) */
static inline int sbx_x11_path_display(const char *display, char *out, size_t cap) {
    if (!display) return 0;
    const char *n = !strncmp(display, "unix:", 5) ? display + 5 : display[0] == ':' ? display + 1 : NULL;
    if (!n) return 0;
    size_t k = 0;
    while (n[k] >= '0' && n[k] <= '9') k++;
    if (!k || k > 6 || (n[k] && strcmp(n + k, ".0"))) return 0;
    return snprintf(out, cap, "/tmp/.X11-unix/X%.*s", (int)k, n) < (int)cap;
}

static inline SbxAbiPlan sbx_abi_plan_for(int abi, int private_folders) {
    SbxAbiPlan p;
    memset(&p, 0, sizeof p);
    if (abi < 1) return p;
    if (abi > SBX_ABI_KNOWN) abi = SBX_ABI_KNOWN;
    p.abi = abi;
    p.private_folders = private_folders && abi < 9;
    p.fs = (1ull << 13) - 1;   /* (ABI 1: EXECUTE to MAKE_SYM) */
    if (abi >= 2) p.fs |= SBX_FS_REFER;
    if (abi >= 3) p.fs |= SBX_FS_TRUNCATE;
    if (abi >= 4) p.net = SBX_NET_BIND_TCP | SBX_NET_CONNECT_TCP;
    if (abi >= 5) p.fs |= SBX_FS_IOCTL_DEV;
    if (abi >= 6) p.scoped |= SBX_SCOPE_SIGNAL;
    if (abi >= 8) p.restrict_flags |= SBX_RESTRICT_TSYNC;
    if (abi >= 9) p.fs |= SBX_FS_RESOLVE_UNIX, p.scoped |= SBX_SCOPE_ABSTRACT_UNIX;
    if (abi >= 6 && p.private_folders) p.scoped |= SBX_SCOPE_ABSTRACT_UNIX;
    return p;
}
/* The plan with no private folders */
static inline SbxAbiPlan sbx_abi_plan(int abi) { return sbx_abi_plan_for(abi, 0); }

/* Whether a player's script mod may start: files and the network both confined (fs: Landlock held; net: the seccomp filter
   held) and the local services out of reach: from ABI 9 by Landlock (RESOLVE_UNIX), below it by the private folders
   (private_folders: the mount namespace in place and the session bus behind it, sbx_private_* below). With neither, every
   pathname socket is open: the session bus, and through it systemd --user's StartTransientUnit, would run a program
   unconfined for a script that took the game over, so a player's script waits (the log and hos_sandbox_held_why say why
   and how to let the namespace be made), or HOS_SANDBOX=0, the player's own choice (host/hos_main.c tells the game side,
   game/game.h game_set_confined). Mods of files alone and the system mods load either way */
#define SBX_ABI_SCRIPTS 9
static inline int sbx_lets_scripts(int fs, int net, int abi, int private_folders) {
    return fs && net && (abi >= SBX_ABI_SCRIPTS || (abi >= 1 && private_folders));
}

/* What stays open on this ABI, one item a call (i from 0; NULL past the last): first what an older Landlock leaves, then
   what no ABI closes. The seccomp filter is there whatever the ABI, so a new socket other than a UNIX or netlink one is
   refused on every kernel */
static inline const char *sbx_abi_open(const SbxAbiPlan *p, int i) {
    const char *open[16];
    int n = 0;
    if (p->abi < 1) open[n++] = "files and folders: Landlock is not in this kernel (or is turned off), so the game can read and "
                                "write whatever its user can";
    if (p->abi < 4) open[n++] = "TCP through a socket the game was handed already open (no TCP rights before ABI 4)";
    if (p->abi < 5) open[n++] = "ioctls on the devices the game may open (no IOCTL_DEV before ABI 5)";
    if (p->abi < 6) open[n++] = "signals to the user's other processes (no signal scope before ABI 6)";
    if (p->abi >= 1 && p->abi < 9 && p->private_folders) {
        open[n++] = "pathname UNIX sockets outside /run, /tmp and $XDG_RUNTIME_DIR, which the private folders do not hide (one "
                    "in the home folder: an ssh ControlMaster's, gpg-agent's when there is no runtime folder; no RESOLVE_UNIX "
                    "before ABI 9)";
        if (p->abi < 6) open[n++] = "abstract UNIX sockets (no scope before ABI 6): X11's, an old session's IBus";
    } else if (p->abi < 9) {
        open[n++] = "pathname UNIX sockets: the session bus, the system bus and any other local service of the user's "
                    "(ssh-agent, gpg-agent, a container engine), and abstract ones (no RESOLVE_UNIX before ABI 9): a "
                    "way out through a service that runs unconfined, so a player's script mods are held";
    }
    /* (open on every ABI: what the window and the sound need is a way into an unconfined server) */
    open[n++] = "the X11 server, when the game draws through X11: XTEST can type and click into the user's other windows, "
                "and another window's picture can be read";
    open[n++] = "PulseAudio's socket: a client can ask the server (not confined) to load a module, and some modules write "
                "files or listen on the network (PipeWire's pulse server refuses most)";
    open[n++] = "PipeWire's socket: a client sees the user's other streams and can record them (the microphone, a screen "
                "share)";
    open[n++] = "the kernel itself through the GPU's driver, /dev's devices the game may use, and /proc (other processes' "
                "command lines, and their oom_score_adj raised; their memory and environment are Landlock's to refuse)";
    return i >= 0 && i < n ? open[i] : NULL;
}

/* ---- the seccomp filter: no socket but UNIX and netlink ones, no namespace, none of the kernel's riskier corners ---- */
typedef struct { uint16_t code; uint8_t jt, jf; uint32_t k; } SbxBpf;   /* (struct sock_filter's layout) */
#define SBX_BPF_LD_ABS 0x20u   /* BPF_LD | BPF_W | BPF_ABS */
#define SBX_BPF_AND 0x54u      /* BPF_ALU | BPF_AND | BPF_K */
#define SBX_BPF_JEQ 0x15u      /* BPF_JMP | BPF_JEQ | BPF_K */
#define SBX_BPF_JGE 0x35u      /* BPF_JMP | BPF_JGE | BPF_K */
#define SBX_BPF_RET 0x06u      /* BPF_RET | BPF_K */
#define SBX_RET_ALLOW 0x7fff0000u
#define SBX_RET_ERRNO 0x00050000u
#define SBX_ARCH_X86_64 0xC000003Eu
#define SBX_ARCH_AARCH64 0xC00000B7u
#define SBX_X32_BIT 0x40000000u
#define SBX_EPERM 1
#define SBX_EACCES 13
#define SBX_ENOSYS 38
/* (struct seccomp_data: nr at 0, arch at 4, args[0] at 16; socket()'s family, clone()'s and unshare()'s flags are the low 32
   bits of the first argument on these little-endian machines) */
#define SBX_DATA_NR 0
#define SBX_DATA_ARCH 4
#define SBX_DATA_ARG0 16
/* the namespace flags (linux/sched.h): CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS, CLONE_NEWIPC, CLONE_NEWUSER,
   CLONE_NEWPID, CLONE_NEWNET; and CLONE_NEWTIME, which only unshare() takes (clone()'s low byte is its exit signal) */
#define SBX_CLONE_NS 0x7E020000u
#define SBX_UNSHARE_NS (SBX_CLONE_NS | 0x80u)

typedef struct { int family; const char *name; int allowed; const char *why; } SbxFamily;
/* Every family named: the allowed ones are the filter's whole list, every other family is refused with EACCES */
static const SbxFamily sbx_families[] = {
    {1, "AF_UNIX", 1, "the window (Wayland, X11), the sound (PipeWire, PulseAudio), the builder's pads and the control bridge"},
    {16, "AF_NETLINK", 1, "udev's events, for controllers plugged in while the game runs"},
    {2, "AF_INET", 0, "IPv4: TCP and UDP (Landlock has no UDP right yet)"},
    {10, "AF_INET6", 0, "IPv6: TCP and UDP"},
    {17, "AF_PACKET", 0, "raw packets"},
};
#define SBX_FAMILIES ((int)(sizeof sbx_families / sizeof sbx_families[0]))

/* What the filter does with a call it names */
enum {
    SBX_CALL_SOCKET = 1,    /* socket(): its family checked against sbx_families */
    SBX_CALL_CLONE = 2,     /* clone(): EPERM with a namespace flag (SBX_CLONE_NS), else allowed */
    SBX_CALL_UNSHARE = 3,   /* unshare(): EPERM with a namespace flag (SBX_UNSHARE_NS), else allowed */
    SBX_CALL_NOSYS = 4,     /* ENOSYS, as on a kernel without it: the caller falls back (glibc's clone3 to clone) */
    SBX_CALL_EPERM = 5,     /* EPERM */
};
typedef struct { uint32_t nr; int what; const char *name; } SbxCall;
#define SBX_CALLS_MAX 16
/* The calls the filter names on arch, into out (SBX_CALLS_MAX): their count, 0 when the architecture is not one the game is
   built for.
   - socket(): its family (the network: a UNIX or netlink socket only);
   - io_uring_setup: ENOSYS (its IORING_OP_SOCKET would make a socket past this filter);
   - clone3: ENOSYS (its flags are behind a pointer the filter cannot read; glibc and Rust fall back to clone, which is
     checked);
   - clone() and unshare() with a namespace flag, setns: EPERM. A user namespace would give the game CAP_NET_ADMIN over a
     network namespace of its own: netlink's nf_tables and the rest of the kernel's root-only code, the commonest way from a
     process to the kernel;
   - userfaultfd (stalls the kernel at a page fault of the caller's choosing, a race's best friend), keyctl, add_key and
     request_key (the user's keyrings: another process's secrets), perf_event_open (HOS_WATCH's breakpoints need
     HOS_SANDBOX=0), bpf and ptrace (Landlock scopes it to the game's own domain, but where Landlock is missing, with Yama's
     ptrace_scope 0, the game could attach to any process of the user's): EPERM. The game uses none of them. process_vm_readv
     stays: the crash recorder reads the game's own memory with it (Yama and the kernel's ptrace check still gate it);
   - execve and execveat: EPERM. The game, once started, runs no program: its restart, its browser's opens and its
     performance summaries are the builder's (over the channel), its clipboard its window's. A library loaded later
     (dlopen of a driver) is mmap, not execve. */
static inline int sbx_arch_calls(uint32_t arch, SbxCall *out) {
    /* x86-64's numbers, then aarch64's (the generic table) */
    static const SbxCall x86_64[] = {{41, SBX_CALL_SOCKET, "socket"}, {56, SBX_CALL_CLONE, "clone"}, {272, SBX_CALL_UNSHARE, "unshare"},
                                     {425, SBX_CALL_NOSYS, "io_uring_setup"}, {435, SBX_CALL_NOSYS, "clone3"},
                                     {308, SBX_CALL_EPERM, "setns"}, {323, SBX_CALL_EPERM, "userfaultfd"},
                                     {250, SBX_CALL_EPERM, "keyctl"}, {248, SBX_CALL_EPERM, "add_key"},
                                     {249, SBX_CALL_EPERM, "request_key"}, {298, SBX_CALL_EPERM, "perf_event_open"},
                                     {321, SBX_CALL_EPERM, "bpf"}, {101, SBX_CALL_EPERM, "ptrace"},
                                     {59, SBX_CALL_EPERM, "execve"}, {322, SBX_CALL_EPERM, "execveat"}};
    static const SbxCall aarch64[] = {{198, SBX_CALL_SOCKET, "socket"}, {220, SBX_CALL_CLONE, "clone"}, {97, SBX_CALL_UNSHARE, "unshare"},
                                      {425, SBX_CALL_NOSYS, "io_uring_setup"}, {435, SBX_CALL_NOSYS, "clone3"},
                                      {268, SBX_CALL_EPERM, "setns"}, {282, SBX_CALL_EPERM, "userfaultfd"},
                                      {219, SBX_CALL_EPERM, "keyctl"}, {217, SBX_CALL_EPERM, "add_key"},
                                      {218, SBX_CALL_EPERM, "request_key"}, {241, SBX_CALL_EPERM, "perf_event_open"},
                                      {280, SBX_CALL_EPERM, "bpf"}, {117, SBX_CALL_EPERM, "ptrace"},
                                      {221, SBX_CALL_EPERM, "execve"}, {281, SBX_CALL_EPERM, "execveat"}};
    const SbxCall *t = arch == SBX_ARCH_X86_64 ? x86_64 : arch == SBX_ARCH_AARCH64 ? aarch64 : NULL;
    if (!t) return 0;
    const int n = (int)(sizeof x86_64 / sizeof *x86_64);
    for (int i = 0; i < n; i++) out[i] = t[i];
    return n;
}

static inline SbxBpf sbx_insn(uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
    SbxBpf b = {code, jt, jf, k};
    return b;
}
/* The filter for arch, into out (cap instructions): its length, 0 when it does not fit or arch is unknown.
   - another architecture's call (i386's int 0x80 from this x86-64 process, which has socketcall): ENOSYS, every call;
   - x86-64's x32 calls (the X32 bit): ENOSYS;
   - socket() with a family that is not allowed: EACCES, so a library sees "not permitted" and gives up;
   - the calls sbx_arch_calls names, as it says;
   - anything else: allowed. */
static inline int sbx_seccomp_build(uint32_t arch, SbxBpf *out, int cap) {
    SbxCall calls[SBX_CALLS_MAX];
    const int ncalls = sbx_arch_calls(arch, calls);
    if (!ncalls) return 0;
    int allowed = 0;
    for (int i = 0; i < SBX_FAMILIES; i++) allowed += sbx_families[i].allowed;
    const int x32 = arch == SBX_ARCH_X86_64;
    /* the layout: ld arch, jeq arch, ld nr, [jge x32], a jeq a call, ret allow; then the labels:
       L_SOCK ld arg0, jeq family x allowed, ret eacces; L_CLONE and L_UNSHARE ld arg0, and flags, jeq 0;
       L_ALLOW ret allow; L_EPERM ret eperm; L_NOSYS ret enosys */
    const int table = 3 + x32;
    const int l_sock = table + ncalls + 1;
    const int l_clone = l_sock + 1 + allowed + 1;
    const int l_unshare = l_clone + 3;
    const int l_allow = l_unshare + 3;
    const int l_eperm = l_allow + 1;
    const int l_nosys = l_eperm + 1;
    const int n = l_nosys + 1;
    if (n > cap || l_nosys - 2 > 255) return 0;
    int at = 0;
#define SBX_TO(label) ((uint8_t)((label) - at - 1))
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARCH);
    out[at] = sbx_insn(SBX_BPF_JEQ, 0, SBX_TO(l_nosys), arch), at++;
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_NR);
    if (x32) out[at] = sbx_insn(SBX_BPF_JGE, SBX_TO(l_nosys), 0, SBX_X32_BIT), at++;
    for (int i = 0; i < ncalls; i++) {
        const int w = calls[i].what;
        const int to = w == SBX_CALL_SOCKET ? l_sock : w == SBX_CALL_CLONE ? l_clone : w == SBX_CALL_UNSHARE ? l_unshare
                     : w == SBX_CALL_NOSYS ? l_nosys : l_eperm;
        out[at] = sbx_insn(SBX_BPF_JEQ, SBX_TO(to), 0, calls[i].nr), at++;
    }
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ALLOW);
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARG0);   /* L_SOCK */
    for (int i = 0; i < SBX_FAMILIES; i++)
        if (sbx_families[i].allowed) out[at] = sbx_insn(SBX_BPF_JEQ, SBX_TO(l_allow), 0, (uint32_t)sbx_families[i].family), at++;
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ERRNO | SBX_EACCES);
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARG0);   /* L_CLONE */
    out[at++] = sbx_insn(SBX_BPF_AND, 0, 0, SBX_CLONE_NS);
    out[at] = sbx_insn(SBX_BPF_JEQ, SBX_TO(l_allow), SBX_TO(l_eperm), 0), at++;
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARG0);   /* L_UNSHARE */
    out[at++] = sbx_insn(SBX_BPF_AND, 0, 0, SBX_UNSHARE_NS);
    out[at] = sbx_insn(SBX_BPF_JEQ, SBX_TO(l_allow), SBX_TO(l_eperm), 0), at++;
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ALLOW);                 /* L_ALLOW */
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ERRNO | SBX_EPERM);     /* L_EPERM */
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ERRNO | SBX_ENOSYS);    /* L_NOSYS */
#undef SBX_TO
    return at == n ? n : 0;
}

/* ---- the rules ---- */
#define SBX_PATH_MAX 4096
#define SBX_LIST_MAX 32
/* What the game writes in a user folder, each made before the rules (host/sandbox_linux.c): its saves (host/nn_fs.c save\, the
   staged saves' work copies, locks and journals in save-work\, temp, cache\<n>), NFC tags' data (host/nn_nfp.c nfc\), the
   input recordings (host/input_movie.c recordings/) and the script mods' stores, their data and settings
   (game/crates/api/src/storage.rs modstore/). The folder itself is listed but not written: the launcher keeps its own files
   there (launcher/: settings.json, builds.json, toolchains/, work/); the game's files at its top (the settings, the profile's profile.json,
   the mods' items journal, mouse_sens.txt) are rules of their own (SbxInput.writable_files). A new folder the game writes
   in the user folder goes here */
static const char *const sbx_user_subdirs[] = {"save", "save-work", "temp", "cache", "nfc", "recordings", "modstore"};
#define SBX_USER_SUBDIRS ((int)(sizeof sbx_user_subdirs / sizeof *sbx_user_subdirs))
/* What the game writes in its own folder, each made before the rules: the shader and pipeline caches and the button prompts
   (cache/, game/crates/longshot-game/src/layout.rs), the logs (logs/), the crash records (bug-reports/), the mods' merged
   files and compiled scripts (modcache/), the performance summaries (perf_pending/, perf_sent/: gpu/vk/perf_report.cpp) and
   an old build's saves (user/). The rest of the game folder (bin/, image.bin, the RomFS index, system_mods/, mods/) is read
   and run, never written: a run taken over could otherwise rewrite longshot_env.txt, the executable or
   longshot_version.txt for the next run */
static const char *const sbx_game_subdirs[] = {"cache", "logs", "bug-reports", "modcache", "perf_pending", "perf_sent", "user"};
#define SBX_GAME_SUBDIRS ((int)(sizeof sbx_game_subdirs / sizeof *sbx_game_subdirs))
/* Where one of them is in the game folder: an organized folder's (#2708: its image in data/) diagnostics -- the logs and
   traces, the crash records and the performance summaries -- in diagnostics/ (gpu/vk/vk_paths.h log_path, host/hos_main.c,
   gpu/vk/perf_report.cpp); every other at the top, as in the flat layout */
static inline const char *sbx_game_subdir(const char *leaf, int organized) {
    static const char *const diag[][2] = {{"logs", "diagnostics/logs"}, {"bug-reports", "diagnostics/bug-reports"},
                                          {"perf_pending", "diagnostics/perf_pending"}, {"perf_sent", "diagnostics/perf_sent"}};
    for (size_t i = 0; organized && i < sizeof diag / sizeof *diag; i++)
        if (!strcmp(leaf, diag[i][0])) return diag[i][1];
    return leaf;
}
/* The files of /dev the game writes but never ioctls: no tty (TIOCSTI types into the terminal), never /dev/uinput (a
   keyboard of its own) */
static const char *const sbx_dev_files[] = {"/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom"};
/* The device classes the game uses, with their ioctls: the GPU, sound, DMA buffers; no /dev/input or /dev/bus/usb: the
   builder reads the pads (build_core::pads), and the game has no USB driver of its own on Linux. hidraw (Valve's alone: the Steam Deck's motion, host/deck_imu.c) and NVIDIA's nodes are
   files directly in /dev: SbxInput.dev_nodes, those there at the start */
static const char *const sbx_dev_dirs[] = {"/dev/dri", "/dev/snd", "/dev/dma_heap", "/dev/nvidia-caps"};

/* The folders and files the game uses, as host/sandbox_linux.c finds them (a test makes them up). NULL or "": not there */
typedef struct {
    const char *home, *xdg_cache_home, *xdg_data_home, *xdg_config_home, *xdg_runtime_dir;
    const char *game_dir;                     /* the game folder (hos_game_path_a's folder) */
    int organized;                            /* the game folder is organized (#2708: data/image.bin): its diagnostics in
                                                 diagnostics/, its language.txt in config/ (sbx_game_subdir) */
    const char *exe_dir;                      /* the executable's own folder (game/bin in the installed layout) */
    const char *user_dirs[4];                 /* the user folders: their sbx_user_subdirs written, themselves listed */
    const char *save_dir;                     /* the profile's saves/ (host/save_dir.h): its save/ and save-work/ written,
                                                 itself listed; NULL when the saves are the user folder's */
    const char *writable_files[SBX_LIST_MAX]; /* single files written in place: the settings, the profile's profile.json, the items journal, language.txt */
    const char *read_only[SBX_LIST_MAX];      /* --romfs, the image, HOS_ENV_FILE, the profile's mods/, the development mods, the DLSS folder, Steam's, ... */
    const char *nup;                          /* the player's .nup the RomFS is read from in place (the index's), read alone */
    const char *writable[SBX_LIST_MAX];       /* folders written: LONGSHOT_NFC_DIR, a private /tmp, diagnostics' folders */
    const char *control_dir;                  /* HOS_CONTROL's socket's folder: the socket is made there, and shots */
    const char *mesa_cache_dir;               /* MESA_SHADER_CACHE_DIR (else MESA_GLSL_CACHE_DIR): the player's, Steam's, or
                                                 the game's own (host/sandbox_linux.c sets it when neither is set) */
    const char *nv_cache_dir;                 /* __GL_SHADER_DISK_CACHE_PATH: the same */
    const char *shader_store;                 /* the renderer's shader store every game folder shares (gpu/vk/spirv_pack.h) */
    int nvidia;                               /* /dev/nvidiactl is there */
    const char *dev_nodes[SBX_LIST_MAX];      /* /dev/nvidia*, /dev/hidraw*, /dev/udmabuf: devices with their ioctls */
    const char *vk_paths;                     /* the Vulkan loader's variables' lists, joined with ':' */
    const char *ld_library_path, *ld_preload; /* (LD_PRELOAD: ':' or ' ' between them) */
    const char *lib_dirs[SBX_LIST_MAX];       /* the folders of the Vulkan drivers' and layers' libraries, from their JSON files */
    const char *xauthority;
    const char *wayland_display, *pipewire_remote, *pulse_server;
    const char *runtime_entries[64];          /* the names in XDG_RUNTIME_DIR, for the sockets the game may reach */
    int steam;                                /* Steam started the game: /dev/shm written (its overlay's shared memory) */
    /* the Headset row on (host/sandbox_linux.c openxr_runtime), else all NULL: the active OpenXR runtime's manifests (the
       one named, or the first folder's two names: a link's target), and for each its library's folder and its socket
       (sbx_openxr_socket) */
    const char *openxr_manifests[2], *openxr_lib_dirs[2], *openxr_sockets[2];
} SbxInput;

/* The socket an OpenXR runtime's library reaches its service through, by the library's file name: Monado's client
   (src/xrt/ipc/client/ipc_client_connection.c) connects to the pathname socket XRT_IPC_MSG_SOCK_FILENAME in
   $XDG_RUNTIME_DIR, monado_comp_ipc by default (its CMakeLists.txt); WiVRn builds Monado with wivrn/comp_ipc
   (server/CMakeLists.txt). Its shared memory comes as a file descriptor over that socket: nothing in /dev/shm. NULL: none
   known (SteamVR's client reads Steam's folders and /dev/shm: not given) */
static inline const char *sbx_openxr_socket(const char *library) {
    static const struct { const char *library, *socket; } known[] = {{"libopenxr_monado.so", "monado_comp_ipc"},
                                                                     {"libopenxr_wivrn.so", "wivrn/comp_ipc"}};
    const char *name = library ? strrchr(library, '/') : NULL;
    name = name ? name + 1 : library;
    for (size_t i = 0; name && i < sizeof known / sizeof *known; i++)
        if (!strncmp(name, known[i].library, strlen(known[i].library))) return known[i].socket;
    return NULL;
}

typedef struct {
    char path[SBX_PATH_MAX];
    uint64_t access;
    const char *why;
} SbxRule;

typedef struct {
    SbxRule *rules;
    int n, cap, dropped;   /* (dropped: did not fit, or a path too long: the applier refuses the whole set then) */
    uint64_t handled;
} SbxRules;

static inline void sbx_add(SbxRules *r, const char *path, uint64_t access, const char *why) {
    access &= r->handled;
    if (!path || !*path || !access) return;
    if (path[0] != '/') return;   /* (a relative path means nothing once the working folder moves: the caller made it whole) */
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    if (len >= SBX_PATH_MAX) {
        r->dropped++;
        return;
    }
    for (int i = 0; i < r->n; i++)
        if (strlen(r->rules[i].path) == len && !memcmp(r->rules[i].path, path, len)) {
            r->rules[i].access |= access;
            return;
        }
    if (r->n >= r->cap) {
        r->dropped++;
        return;
    }
    memcpy(r->rules[r->n].path, path, len);
    r->rules[r->n].path[len] = 0;
    r->rules[r->n].access = access;
    r->rules[r->n].why = why;
    r->n++;
}
static inline void sbx_add_in(SbxRules *r, const char *dir, const char *leaf, uint64_t access, const char *why) {
    if (!dir || !*dir) return;
    char p[SBX_PATH_MAX];
    const size_t n = strlen(dir);
    if (snprintf(p, sizeof p, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", leaf) >= (int)sizeof p) {
        r->dropped++;
        return;
    }
    sbx_add(r, p, access, why);
}
/* each entry of a list (sep between them) */
static inline void sbx_add_list(SbxRules *r, const char *list, const char *seps, uint64_t access, const char *why) {
    if (!list) return;
    char one[SBX_PATH_MAX];
    while (*list) {
        const size_t k = strcspn(list, seps);
        if (k && k < sizeof one) {
            memcpy(one, list, k);
            one[k] = 0;
            sbx_add(r, one, access, why);
        }
        list += k;
        if (*list) list++;
    }
}
static inline int sbx_starts(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }

/* Whether a folder may be given whole to a switch's value (RX_VK_DLSS_DIR, a diagnostic's output folder): never the root,
   the home folder, a folder above it, nor a system folder */
static inline int sbx_folder_narrow(const char *dir, const char *home) {
    if (!dir || dir[0] != '/' || strstr(dir, "/../") || strstr(dir, "/./")) return 0;
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') n--;
    if (n <= 1) return 0;
    if (home && *home) {
        size_t h = strlen(home);
        while (h > 1 && home[h - 1] == '/') h--;
        if (n <= h && !strncmp(home, dir, n) && (n == h || home[n] == '/')) return 0;   /* (the home or above it) */
    }
    static const char *const system[] = {"/usr", "/etc", "/bin", "/sbin", "/lib", "/lib64", "/boot", "/dev", "/proc", "/sys", "/run",
                                         "/var", "/opt", "/home", "/root", "/tmp", "/media", "/mnt", "/srv"};
    for (size_t i = 0; i < sizeof system / sizeof *system; i++)
        if (strlen(system[i]) == n && !strncmp(dir, system[i], n)) return 0;
    return 1;
}

/* The rules for in, masked to handled (an ABI's fs rights), into out (cap): their count. Nothing of the home folder is in
   them but what is named below; what is not in them is denied. The applier skips a path that is not there */
static inline int sbx_rules_build(const SbxInput *in, uint64_t handled, SbxRule *out, int cap, int *dropped) {
    SbxRules r = {out, 0, cap, 0, handled};
    /* the system, read and run: libraries, drivers, the Vulkan loader's ICD and layer files, locales, the dynamic loader */
    static const char *const system_rx[] = {"/usr", "/bin", "/sbin", "/lib", "/lib32", "/lib64", "/libx32", "/opt", "/nix/store",
                                            "/gnu/store", "/run/current-system", "/run/opengl-driver", "/run/opengl-driver-32",
                                            "/run/host", "/run/pressure-vessel", "/app", "/snap", "/var/lib/flatpak"};
    for (size_t i = 0; i < sizeof system_rx / sizeof *system_rx; i++) sbx_add(&r, system_rx[i], SBX_RX, "the system's programs and libraries");
    sbx_add(&r, "/etc", SBX_RO, "the system's settings (the Vulkan loader's /etc/vulkan, fonts, ld.so.cache)");
    sbx_add(&r, "/var/cache/fontconfig", SBX_RO, "the system's font cache");
    sbx_add(&r, "/sys", SBX_RO, "the devices' descriptions (GPUs, controllers)");
    sbx_add(&r, "/run/udev", SBX_RO, "udev's database of devices");
    sbx_add(&r, "/proc", SBX_PROC, "/proc: read; written where the kernel lets the user (its threads' names)");
    /* devices, by class */
    sbx_add(&r, "/dev", SBX_FS_READ_DIR, "/dev listed (no device opened by this rule)");
    for (size_t i = 0; i < sizeof sbx_dev_files / sizeof *sbx_dev_files; i++)
        sbx_add(&r, sbx_dev_files[i], SBX_FS_READ_FILE | SBX_FS_WRITE_FILE, "a device file of no ioctl");
    for (size_t i = 0; i < sizeof sbx_dev_dirs / sizeof *sbx_dev_dirs; i++)
        sbx_add(&r, sbx_dev_dirs[i], SBX_DEV, "devices of a class the game uses, with their ioctls");
    for (int i = 0; i < SBX_LIST_MAX; i++)
        if (in->dev_nodes[i] && sbx_starts(in->dev_nodes[i], "/dev/") && !strstr(in->dev_nodes[i], "uinput") && !strstr(in->dev_nodes[i], "tty"))
            sbx_add(&r, in->dev_nodes[i], SBX_DEV & SBX_FS_FILE_RIGHTS, "a device the game uses (NVIDIA's, hidraw, udmabuf)");
    /* (/dev/shm only under Steam, whose overlay needs it: it holds other programs' shared memory too, the Steam client's and
       JACK's among them, which a game taken over could change. Wayland's buffers and the sound's are memfds, not files there) */
    if (in->steam) sbx_add(&r, "/dev/shm", SBX_RW, "shared memory (the Steam overlay, Steam started the game)");
    /* the game */
    sbx_add(&r, in->game_dir, SBX_RX, "the game folder, read only");
    sbx_add(&r, in->nup, SBX_FS_READ_FILE, "the player's .nup, its files read in place");
    sbx_add(&r, in->exe_dir, SBX_RX, "the executable's folder");
    for (int i = 0; i < SBX_GAME_SUBDIRS; i++)
        sbx_add_in(&r, in->game_dir, sbx_game_subdir(sbx_game_subdirs[i], in->organized), SBX_RW, "the game folder's caches, logs, crash records and summaries");
    for (int i = 0; i < 4; i++) {
        if (!in->user_dirs[i] || !*in->user_dirs[i]) continue;
        sbx_add(&r, in->user_dirs[i], SBX_FS_READ_DIR, "the user folder, listed (the launcher's launcher/ in it is not read)");
        for (int k = 0; k < SBX_USER_SUBDIRS; k++) sbx_add_in(&r, in->user_dirs[i], sbx_user_subdirs[k], SBX_RW, "the saves and the game's data");
    }
    if (in->save_dir && *in->save_dir) {   /* (a launcher profile's saves: the same rights as the user folder's save tree) */
        sbx_add(&r, in->save_dir, SBX_FS_READ_DIR, "the save folder (the profile's saves/), listed");
        sbx_add_in(&r, in->save_dir, "save", SBX_RW, "the saves (the profile's saves/)");
        sbx_add_in(&r, in->save_dir, "save-work", SBX_RW, "the saves' work copies (the profile's saves/)");
        sbx_add_in(&r, in->save_dir, "modstore", SBX_RW, "the mods' per-save data (the profile's saves/)");
    }
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->writable_files[i], SBX_FILE_RW, "a file of the game's, written in place");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->read_only[i], SBX_RX, "a file or folder the game was pointed at");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->writable[i], SBX_RW, "a folder the game keeps its own data in");
    sbx_add(&r, in->control_dir, SBX_SOCKDIR | SBX_RESOLVE, "the control bridge's folder (HOS_CONTROL)");
    /* Longshot's data folder: its NFC tags written, DLSS's runtime read; not the folder itself, which is the launcher's too */
    sbx_add_in(&r, in->xdg_data_home, "longshot/nfc", SBX_RW, "NFC tags");
    sbx_add_in(&r, in->xdg_data_home, "longshot/ngx", SBX_RX, "DLSS's runtime");
    /* the drivers' shader caches */
    char base[SBX_PATH_MAX] = "";
    if (in->xdg_cache_home && *in->xdg_cache_home) snprintf(base, sizeof base, "%s", in->xdg_cache_home);
    else if (in->home && *in->home) snprintf(base, sizeof base, "%s/.cache", in->home);
    if (in->mesa_cache_dir && *in->mesa_cache_dir) sbx_add(&r, in->mesa_cache_dir, SBX_RW, "Mesa's shader cache (MESA_SHADER_CACHE_DIR)");
    else {
        static const char *const mesa[] = {"mesa_shader_cache", "mesa_shader_cache_sf", "mesa_shader_cache_db"};
        for (size_t i = 0; i < sizeof mesa / sizeof *mesa; i++) sbx_add_in(&r, base, mesa[i], SBX_RW, "Mesa's shader cache");
    }
    sbx_add_in(&r, base, "AMD/VkCache", SBX_RW, "AMDVLK's shader cache");
    sbx_add(&r, in->shader_store, SBX_RW, "the renderer's shader store (gpu/vk/spirv_pack.h, LONGSHOT_SHADER_STORE)");
    if (in->nv_cache_dir && *in->nv_cache_dir) sbx_add(&r, in->nv_cache_dir, SBX_RW, "NVIDIA's shader cache (__GL_SHADER_DISK_CACHE_PATH)");
    else if (in->nvidia) {
        sbx_add_in(&r, base, "nvidia", SBX_RW, "NVIDIA's shader cache");
        sbx_add_in(&r, in->home, ".nv", SBX_RW, "NVIDIA's older shader cache");
    }
    /* the Vulkan loader's per-user files, and what the environment points it and the loader at */
    sbx_add_in(&r, in->xdg_data_home, "vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_in(&r, in->xdg_config_home, "vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_in(&r, in->xdg_config_home, "MangoHud", SBX_RO, "MangoHud's settings");
    sbx_add_in(&r, in->xdg_config_home, "vkBasalt", SBX_RO, "vkBasalt's settings");
    sbx_add_list(&r, in->vk_paths, ":", SBX_RX, "a Vulkan driver or layer the environment names");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->lib_dirs[i], SBX_RX, "a Vulkan driver's or layer's library (Steam's overlay, MangoHud)");
    sbx_add_list(&r, in->ld_library_path, ":", SBX_RX, "LD_LIBRARY_PATH");
    sbx_add_list(&r, in->ld_preload, ": ", SBX_RX, "LD_PRELOAD");
    /* the desktop's per-user settings the window and the sound read */
    sbx_add(&r, in->xauthority, SBX_RO, "X11's cookie (XAUTHORITY)");
    sbx_add_in(&r, in->home, ".Xauthority", SBX_RO, "X11's cookie");
    sbx_add_in(&r, in->xdg_config_home, "pulse", SBX_RO, "PulseAudio's cookie");
    sbx_add_in(&r, in->xdg_config_home, "pipewire", SBX_RO, "PipeWire's client settings");
    sbx_add_in(&r, in->home, ".asoundrc", SBX_RO, "ALSA's settings");
    sbx_add_in(&r, in->home, ".drirc", SBX_RO, "Mesa's settings");
    /* the sockets the game may reach (only what RESOLVE_UNIX handles, ABI 9): the window's, the sound's, the system log and
       nvidia-persistenced, the builder's filter of the session bus; not the session bus itself, not
       another program's (mods' local IPC is the builder's) */
    sbx_add(&r, "/tmp/.X11-unix", SBX_RESOLVE, "X11's socket");
    sbx_add(&r, "/dev/log", SBX_RESOLVE, "the system log");
    sbx_add(&r, "/run/nvidia-persistenced/socket", SBX_RESOLVE, "nvidia-persistenced");
    if (in->wayland_display && in->wayland_display[0] == '/') sbx_add(&r, in->wayland_display, SBX_RESOLVE, "the Wayland socket");
    if (in->pipewire_remote && in->pipewire_remote[0] == '/') sbx_add(&r, in->pipewire_remote, SBX_RESOLVE, "PipeWire's socket");
    if (in->pulse_server && sbx_starts(in->pulse_server, "unix:/")) {   /* (pressure-vessel's unix:/run/pressure-vessel/pulse/native) */
        char p[SBX_PATH_MAX];
        snprintf(p, sizeof p, "%.*s", (int)strcspn(in->pulse_server + 5, " "), in->pulse_server + 5);
        sbx_add(&r, p, SBX_RESOLVE, "PulseAudio's socket (PULSE_SERVER)");
    }
    if (in->xdg_runtime_dir && *in->xdg_runtime_dir) {
        if (in->wayland_display && *in->wayland_display && !strchr(in->wayland_display, '/'))
            sbx_add_in(&r, in->xdg_runtime_dir, in->wayland_display, SBX_RESOLVE, "the Wayland socket");
        const char *pw = in->pipewire_remote && *in->pipewire_remote && !strchr(in->pipewire_remote, '/') ? in->pipewire_remote : "pipewire-0";
        for (int i = 0; i < 64 && in->runtime_entries[i]; i++) {
            const char *e = in->runtime_entries[i];
            if ((sbx_starts(e, "wayland-") && !strstr(e, ".lock")) || (sbx_starts(e, "gamescope-") && !strstr(e, ".lock")))
                sbx_add_in(&r, in->xdg_runtime_dir, e, SBX_RESOLVE, "a Wayland socket");
            else if (!strcmp(e, pw)) sbx_add_in(&r, in->xdg_runtime_dir, e, SBX_RESOLVE, "PipeWire's socket");
            else if (!strcmp(e, "pulse")) sbx_add_in(&r, in->xdg_runtime_dir, e, SBX_RO | SBX_RESOLVE, "PulseAudio's socket");
        }
    }
    /* the Headset row on: the active OpenXR runtime, its manifest read alone, its library's folder read and run, its one
       socket (docs/dev/reference/sandbox.md#a-headset). With the row off none of these is set */
    for (int i = 0; i < 2; i++) {
        sbx_add(&r, in->openxr_manifests[i], SBX_FS_READ_FILE, "the active OpenXR runtime's manifest (Headset)");
        sbx_add(&r, in->openxr_lib_dirs[i], SBX_RX, "the OpenXR runtime's library (Headset)");
        sbx_add(&r, in->openxr_sockets[i], SBX_RESOLVE, "the OpenXR runtime's socket (Headset)");
    }
    if (dropped) *dropped = r.dropped;
    return r.n;
}

/* Whether a rule list lets path be accessed so (a test's question: the folders a rule covers are its path and below) */
static inline int sbx_rules_allow(const SbxRule *rules, int n, const char *path, uint64_t access) {
    uint64_t have = 0;
    for (int i = 0; i < n; i++) {
        const size_t k = strlen(rules[i].path);
        if (!strncmp(path, rules[i].path, k) && (path[k] == 0 || path[k] == '/' || (k == 1 && rules[i].path[0] == '/')))
            have |= rules[i].access;
    }
    return (have & access) == access;
}

/* ---- the private folders: below Landlock ABI 9, the session bus and the user's other local services hidden ----
   Landlock has no right for a pathname socket before ABI 9 (RESOLVE_UNIX), so on an older kernel the game would reach
   every socket of the user's: the session bus, systemd --user, the system bus, tmux, ssh-agent, a container engine. As
   Flatpak and bubblewrap do, the game then makes a user and mount namespace of its own before Landlock and seccomp
   (host/sandbox_private.h applies it), and mounts a private tmpfs over the folders those sockets live in: /run (the user's
   /run/user/<uid>, the system bus, the system's services), /tmp (X11's folder, tmux's, ssh-agent's, an emacs server's) and
   $XDG_RUNTIME_DIR where it is under neither. Into them it binds back only what the rules name there: the Wayland, PipeWire
   and PulseAudio sockets, X11's folder, the builder's filter of the session bus, udev's database, the system log, the
   control bridge's folder, Steam's runtime, the game's own TMPDIR; the session bus itself is not among them. What the rules
   name is all Landlock lets the game read there anyway (from ABI 1), so the game sees no less of those folders than before,
   only no socket it was not given. A process with a thread already running cannot join a user namespace: then, and where
   the system refuses user namespaces (Ubuntu's AppArmor restriction, kernel.unprivileged_userns_clone=0,
   user.max_user_namespaces=0, a Flatpak), a player's script waits as before and sbx_private_why says why and what lets it */
#define SBX_HIDDEN_MAX 4
#define SBX_PRIVATE_SOURCE "longshot-private"   /* (the tmpfs's source in /proc/self/mountinfo: how a restart knows it) */

/* Whether path is dir or below it (whole paths, no trailing slash but the root's) */
static inline int sbx_under(const char *path, const char *dir) {
    if (!path || !dir || !*dir) return 0;
    size_t k = strlen(dir);
    while (k > 1 && dir[k - 1] == '/') k--;
    if (k == 1 && dir[0] == '/') return path[0] == '/';
    return !strncmp(path, dir, k) && (path[k] == 0 || path[k] == '/');
}

/* The folders hidden, into out (SBX_HIDDEN_MAX): /run and /tmp, and $XDG_RUNTIME_DIR when it is whole and under neither.
   Their count */
static inline int sbx_hidden_dirs(const char *runtime_dir, const char **out) {
    int n = 0;
    out[n++] = "/run";
    out[n++] = "/tmp";
    if (runtime_dir && runtime_dir[0] == '/' && runtime_dir[1] && !strstr(runtime_dir, "/../") && !sbx_under(runtime_dir, "/run") &&
        !sbx_under(runtime_dir, "/tmp"))
        out[n++] = runtime_dir;
    return n;
}

/* The paths bound back into the hidden folders, from paths (the rules' and the working folder; NULL ones skipped): each
   under a hidden folder and not the folder itself, sorted (so a folder comes before what is in it), none under another one
   kept (that folder's bind brings it), none twice. Into out (cap), their count; a list that does not fit is cut (the caller
   then refuses the whole: a socket left out could be the window's) and *cut set */
static inline int sbx_private_binds(const char *const *paths, int n, const char *const *hidden, int nh, const char **out, int cap,
                                    int *cut) {
    int k = 0;
    if (cut) *cut = 0;
    for (int i = 0; i < n; i++) {
        const char *p = paths[i];
        if (!p || p[0] != '/' || strstr(p, "/../") || strstr(p, "/./")) continue;
        int in = 0;
        for (int h = 0; h < nh; h++) in |= sbx_under(p, hidden[h]) && strcmp(p, hidden[h]);
        if (!in) continue;
        int dup = 0;
        for (int j = 0; j < k; j++) dup |= !strcmp(out[j], p);
        if (dup) continue;
        if (k >= cap) {
            if (cut) *cut = 1;
            continue;
        }
        int at = k++;   /* (insertion, sorted) */
        while (at > 0 && strcmp(out[at - 1], p) > 0) out[at] = out[at - 1], at--;
        out[at] = p;
    }
    int m = 0;   /* (what is under a path kept before it dropped) */
    for (int i = 0; i < k; i++) {
        int covered = 0;
        for (int j = 0; j < m; j++) covered |= sbx_under(out[i], out[j]);
        if (!covered) out[m++] = out[i];
    }
    return m;
}

/* Where the session bus's address (DBUS_SESSION_BUS_ADDRESS, as the session set it)
   leaves the bus once the folders are hidden: SBX_BUS_HIDDEN (no address, whose default is $XDG_RUNTIME_DIR/bus; a path in
   a hidden folder; TCP, which seccomp refuses), SBX_BUS_ABSTRACT (an abstract socket: closed only by Landlock's scope, ABI
   6), SBX_BUS_ELSEWHERE (a path outside them, or a way this does not know: still reachable) */
enum { SBX_BUS_HIDDEN = 0, SBX_BUS_ABSTRACT = 1, SBX_BUS_ELSEWHERE = 2 };
static inline int sbx_hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}
static inline int sbx_bus_reach(const char *address, const char *const *hidden, int nh) {
    if (!address || !*address) return SBX_BUS_HIDDEN;
    int worst = SBX_BUS_HIDDEN;
    for (const char *e = address; *e;) {   /* (each address of the list, ';' between them: the client tries each) */
        const size_t len = strcspn(e, ";");
        char one[1024];
        if (len >= sizeof one) return SBX_BUS_ELSEWHERE;
        memcpy(one, e, len);
        one[len] = 0;
        e += len + (e[len] == ';');
        if (!len) continue;
        int got = SBX_BUS_ELSEWHERE;
        if (!strncmp(one, "tcp:", 4) || !strncmp(one, "nonce-tcp:", 10)) got = SBX_BUS_HIDDEN;
        else if (!strncmp(one, "unix:", 5)) {
            for (const char *kv = one + 5; *kv;) {
                const size_t kl = strcspn(kv, ",");
                if (!strncmp(kv, "abstract=", 9)) got = SBX_BUS_ABSTRACT;
                else if (!strncmp(kv, "path=", 5)) {   /* (the value unescaped: %XX) */
                    char path[1024];
                    size_t o = 0;
                    for (size_t i = 5; i < kl && o + 1 < sizeof path; i++) {
                        const int hi = i + 2 < kl ? sbx_hex(kv[i + 1]) : -1, lo = i + 2 < kl ? sbx_hex(kv[i + 2]) : -1;
                        if (kv[i] == '%' && hi >= 0 && lo >= 0) path[o++] = (char)(hi * 16 + lo), i += 2;
                        else path[o++] = kv[i];
                    }
                    path[o] = 0;
                    int in = 0;
                    for (int h = 0; h < nh; h++) in |= sbx_under(path, hidden[h]) && strcmp(path, hidden[h]);
                    got = in && !strstr(path, "/../") ? SBX_BUS_HIDDEN : SBX_BUS_ELSEWHERE;
                }
                kv += kl + (kv[kl] == ',');
            }
        }
        if (got > worst) worst = got;
    }
    return worst;
}

/* Whether /proc/self/mountinfo's text has the private folders' tmpfs on top at dir: its last mount there (the one on top)
   a tmpfs whose source is SBX_PRIVATE_SOURCE. Only a process with CAP_SYS_ADMIN in its mount namespace's user namespace
   mounts, which a confined game never has (no namespace of its own, seccomp; its capabilities dropped): a restart reads
   from it that the run before made the private folders */
static inline int sbx_mountinfo_private(const char *text, const char *dir) {
    int top = 0;
    for (const char *line = text; line && *line;) {
        const char *end = strchr(line, '\n');
        const size_t len = end ? (size_t)(end - line) : strlen(line);
        /* id parent major:minor root mount-point options [optional...] - fstype source super-options */
        const char *f = line, *point = NULL;
        size_t point_n = 0;
        for (int field = 0; field < 5 && f < line + len; field++) {
            const char *sp = memchr(f, ' ', (size_t)(line + len - f));
            if (!sp) break;
            if (field == 4) point = f, point_n = (size_t)(sp - f);
            f = sp + 1;
        }
        char mp[SBX_PATH_MAX];
        size_t o = 0;
        for (size_t i = 0; point && i < point_n && o + 1 < sizeof mp; i++) {   /* (octal escapes: \040 a space) */
            if (point[i] == '\\' && i + 3 < point_n && point[i + 1] >= '0' && point[i + 1] <= '3')
                mp[o++] = (char)((point[i + 1] - '0') * 64 + (point[i + 2] - '0') * 8 + (point[i + 3] - '0')), i += 3;
            else mp[o++] = point[i];
        }
        mp[o] = 0;
        if (point && !strcmp(mp, dir)) {
            const char *dash = NULL;
            for (const char *q = f; q + 2 < line + len; q++)
                if (q[0] == '-' && q[1] == ' ' && q[-1] == ' ') {
                    dash = q;
                    break;
                }
            top = 0;
            if (dash) {
                const char *fs = dash + 2;
                const size_t sl = strlen(SBX_PRIVATE_SOURCE);
                top = (size_t)(line + len - fs) > 6 + sl && !strncmp(fs, "tmpfs ", 6) && !strncmp(fs + 6, SBX_PRIVATE_SOURCE, sl) &&
                      (fs[6 + sl] == ' ' || fs + 6 + sl == line + len);
            }
        }
        line = end ? end + 1 : NULL;
    }
    return top;
}

/* What became of the private folders */
enum {
    SBX_PRIVATE_OK = 0,           /* in place (made now, or by the run before a restart) */
    SBX_PRIVATE_NOT_NEEDED = 1,   /* ABI 9 or later (Landlock closes the sockets), or no Landlock (files open: held anyway) */
    SBX_PRIVATE_BUS_ELSEWHERE = 2,/* the session bus's address is a path outside the hidden folders */
    SBX_PRIVATE_BUS_ABSTRACT = 3, /* the session bus is an abstract socket, and no scope closes those below ABI 6 */
    SBX_PRIVATE_ROOT = 4,         /* the game runs as root */
    SBX_PRIVATE_THREADS = 5,      /* a thread was already running: a user namespace takes a process alone */
    SBX_PRIVATE_USERNS = 6,       /* unshare(CLONE_NEWUSER) refused (err) */
    SBX_PRIVATE_STEP = 7,         /* a step in the new namespace failed (step, err): the process left as it was */
    SBX_PRIVATE_JOIN = 8,         /* joining the namespace made failed (step, err) */
    SBX_PRIVATE_PLAN = 9,         /* too many paths to bind back, or one too long */
    SBX_PRIVATE_RESTART = 10,     /* a restart over a confined run that had none: a confined process cannot make them */
};
typedef struct {
    int status, err;            /* (err: an errno) */
    const char *step;           /* (STEP, JOIN: which) */
    int threads;                /* (THREADS) how many were running */
    int apparmor_restrict;      /* kernel.apparmor_restrict_unprivileged_userns: 1 Ubuntu's restriction on, 0 off, -1 none */
    int userns_clone;           /* kernel.unprivileged_userns_clone (Debian's, older kernels): 0 off, -1 none */
    long max_userns;            /* user.max_user_namespaces, -1 unread */
    int flatpak;                /* /.flatpak-info: the game runs in a Flatpak, whose own sandbox refuses user namespaces */
    const char *exe;            /* the executable, for an AppArmor profile */
} SbxPrivate;

/* Why a player's script mod is held for the private folders, and what lets it run, into out (cap): the log's line and the
   Mods tab's (hos_sandbox_held_why). Only for a status other than OK and NOT_NEEDED */
static inline void sbx_private_why(const SbxPrivate *p, int abi, char *out, size_t cap) {
    char what[640] = "";
    const int refused = p->status == SBX_PRIVATE_USERNS ||
                        (p->status == SBX_PRIVATE_STEP && (p->err == SBX_EPERM || p->err == SBX_EACCES));
    if (p->status == SBX_PRIVATE_BUS_ELSEWHERE)
        snprintf(what, sizeof what, "the session bus's address (DBUS_SESSION_BUS_ADDRESS) names a socket outside /run, /tmp and "
                 "$XDG_RUNTIME_DIR, which the private folders do not hide");
    else if (p->status == SBX_PRIVATE_BUS_ABSTRACT)
        snprintf(what, sizeof what, "the session bus is an abstract socket, which Landlock closes from ABI 6 only (kernel 6.12)");
    else if (p->status == SBX_PRIVATE_ROOT)
        snprintf(what, sizeof what, "the game runs as root: run it as your own user");
    else if (p->status == SBX_PRIVATE_THREADS)
        snprintf(what, sizeof what, "%d threads were already running when the sandbox started (a library in LD_PRELOAD started "
                 "them), and a user namespace takes a process alone", p->threads);
    else if (p->status == SBX_PRIVATE_RESTART)
        snprintf(what, sizeof what, "the run before this restart did not make them (its log says why), and a confined process "
                 "cannot make them any more: quit the game and start it again");
    else if (p->status == SBX_PRIVATE_PLAN)
        snprintf(what, sizeof what, "too many folders and sockets to bind back into them, or a path too long");
    else if (refused && p->flatpak)
        snprintf(what, sizeof what, "user namespaces are refused inside a Flatpak (its own sandbox): run Longshot outside it");
    else if (refused && p->apparmor_restrict == 1)
        snprintf(what, sizeof what, "user namespaces are refused by Ubuntu's AppArmor restriction "
                 "(kernel.apparmor_restrict_unprivileged_userns=1). To let Longshot make one, give %s an AppArmor profile "
                 "with \"userns,\" (docs/dev/reference/sandbox.md#the-private-folders), or turn the restriction off: "
                 "sudo sysctl kernel.apparmor_restrict_unprivileged_userns=0", p->exe && *p->exe ? p->exe : "the game's executable");
    else if (refused && p->userns_clone == 0)
        snprintf(what, sizeof what, "user namespaces are turned off (kernel.unprivileged_userns_clone=0). To turn them on: sudo "
                 "sysctl kernel.unprivileged_userns_clone=1 (and the same line in /etc/sysctl.d/ to keep it)");
    else if ((p->status == SBX_PRIVATE_USERNS || p->status == SBX_PRIVATE_STEP) && (p->max_userns == 0 || p->err == 28 /* ENOSPC */))
        snprintf(what, sizeof what, "user namespaces are turned off (user.max_user_namespaces=%ld). To turn them on: sudo sysctl "
                 "user.max_user_namespaces=10000 (and the same line in /etc/sysctl.d/ to keep it)", p->max_userns < 0 ? 0 : p->max_userns);
    else if (p->status == SBX_PRIVATE_USERNS)
        snprintf(what, sizeof what, "the system refused a user namespace (%s%d: a container or a security policy that blocks "
                 "them)", "errno ", p->err);
    else if (p->status == SBX_PRIVATE_STEP || p->status == SBX_PRIVATE_JOIN)
        snprintf(what, sizeof what, "a step of the private folders failed (%s: errno %d)%s", p->step ? p->step : "?", p->err,
                 p->status == SBX_PRIVATE_JOIN && p->step && !strcmp(p->step, "join the mount namespace")
                     ? "; the game is left in a user namespace of its own user alone, which reaches nothing more"
                     : "; the game is left as it was");
    else snprintf(what, sizeof what, "the private folders were not made");
    snprintf(out, cap, "a player's script mod is held (the game plays without it): Landlock ABI %d leaves the session bus and "
             "the user's other local services reachable, and the private folders that would hide them are not in place: %s. "
             "Landlock ABI %d (kernel 7.1) closes them without it; HOS_SANDBOX=0 runs script mods unconfined, the player's "
             "own choice", abi, what, SBX_ABI_SCRIPTS);
}
