/* (longshot) The process sandbox's decisions, as plain C with no system call (host/sandbox_linux.c applies them; docs/dev/reference/sandbox.md
   says what they mean for a player): what a Landlock ABI lets the game restrict, the rules it is given for the folders it uses,
   and the seccomp filter that takes the network from it. tests/test_sandbox_linux.py builds this header alone, with made-up
   folders and every ABI number, and runs the filter it makes through an interpreter of its own.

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
#define SBX_DEV (SBX_RO | SBX_FS_WRITE_FILE | SBX_FS_IOCTL_DEV)
#define SBX_PROC (SBX_RO | SBX_FS_WRITE_FILE)
#define SBX_SOCKDIR (SBX_RW | SBX_FS_MAKE_SOCK)
#define SBX_RESOLVE (SBX_FS_RESOLVE_UNIX)

/* ---- HOS_SANDBOX ---- */
enum { SBX_MODE_OFF = 0, SBX_MODE_ON = 1, SBX_MODE_STRICT = 2 };
/* unset or empty: on (confine where the kernel can); 0/off/false/no: off; strict: a start that cannot be confined stops.
   Anything else is on, as the switches' rule reads a value (gpu/vk/compat/longshot_env.h) */
static inline int sbx_mode_of(const char *v) {
    if (!v || !*v) return SBX_MODE_ON;
    char low[16];
    size_t n = 0;
    for (; v[n] && n + 1 < sizeof low; n++) low[n] = (char)(v[n] >= 'A' && v[n] <= 'Z' ? v[n] + 32 : v[n]);
    low[n] = 0;
    if (v[n]) return SBX_MODE_ON;   /* (longer than any word here) */
    if (!strcmp(low, "0") || !strcmp(low, "off") || !strcmp(low, "false") || !strcmp(low, "no")) return SBX_MODE_OFF;
    if (!strcmp(low, "strict")) return SBX_MODE_STRICT;
    return SBX_MODE_ON;
}

/* ---- what an ABI allows ---- */
typedef struct {
    int abi;                 /* (as the kernel said, 0: no Landlock; capped at SBX_ABI_KNOWN) */
    uint64_t fs;             /* the file rights handled (denied unless a rule allows them) */
    uint64_t net;            /* TCP: handled with no rule, so no TCP bind or connect at all */
    uint64_t scoped;         /* abstract UNIX sockets and signals kept inside the sandbox */
    uint32_t restrict_flags; /* SBX_RESTRICT_TSYNC from ABI 8 */
} SbxAbiPlan;

static inline SbxAbiPlan sbx_abi_plan(int abi) {
    SbxAbiPlan p;
    memset(&p, 0, sizeof p);
    if (abi < 1) return p;
    if (abi > SBX_ABI_KNOWN) abi = SBX_ABI_KNOWN;
    p.abi = abi;
    p.fs = (1ull << 13) - 1;   /* (ABI 1: EXECUTE to MAKE_SYM) */
    if (abi >= 2) p.fs |= SBX_FS_REFER;
    if (abi >= 3) p.fs |= SBX_FS_TRUNCATE;
    if (abi >= 4) p.net = SBX_NET_BIND_TCP | SBX_NET_CONNECT_TCP;
    if (abi >= 5) p.fs |= SBX_FS_IOCTL_DEV;
    if (abi >= 6) p.scoped = SBX_SCOPE_ABSTRACT_UNIX | SBX_SCOPE_SIGNAL;
    if (abi >= 8) p.restrict_flags |= SBX_RESTRICT_TSYNC;
    if (abi >= 9) p.fs |= SBX_FS_RESOLVE_UNIX;
    return p;
}

/* What stays open on this ABI, one item a call (i from 0; NULL past the last). The seccomp filter is there whatever the ABI,
   so new sockets other than UNIX and netlink ones are refused on every kernel; these are what Landlock alone would close */
static inline const char *sbx_abi_open(const SbxAbiPlan *p, int i) {
    const char *open[8];
    int n = 0;
    if (p->abi < 1) open[n++] = "files and folders: Landlock is not in this kernel (or is turned off), so the game can read and "
                                "write whatever its user can";
    if (p->abi >= 1 && p->abi < 2) open[n++] = "renames between folders the game may write are refused (no REFER before ABI 2)";
    if (p->abi >= 1 && p->abi < 3) open[n++] = "truncating a file that can be opened for writing (no TRUNCATE before ABI 3)";
    if (p->abi < 4) open[n++] = "TCP through a socket the game was handed already open (no TCP rights before ABI 4)";
    if (p->abi < 5) open[n++] = "ioctls on any device the game can open (no IOCTL_DEV before ABI 5)";
    if (p->abi < 6) open[n++] = "abstract UNIX sockets (X11's, some D-Bus ones) and signals to the user's other processes (no "
                                "scopes before ABI 6)";
    if (p->abi < 9) open[n++] = "pathname UNIX sockets: the session bus, X11's socket and any other local service of the user's "
                                "(no RESOLVE_UNIX before ABI 9): a way out through a service that runs unconfined";
    return i >= 0 && i < n ? open[i] : NULL;
}

/* ---- the seccomp filter: no socket but UNIX and netlink ones ---- */
typedef struct { uint16_t code; uint8_t jt, jf; uint32_t k; } SbxBpf;   /* (struct sock_filter's layout) */
#define SBX_BPF_LD_ABS 0x20u   /* BPF_LD | BPF_W | BPF_ABS */
#define SBX_BPF_JEQ 0x15u      /* BPF_JMP | BPF_JEQ | BPF_K */
#define SBX_BPF_JGE 0x35u      /* BPF_JMP | BPF_JGE | BPF_K */
#define SBX_BPF_RET 0x06u      /* BPF_RET | BPF_K */
#define SBX_RET_ALLOW 0x7fff0000u
#define SBX_RET_ERRNO 0x00050000u
#define SBX_ARCH_X86_64 0xC000003Eu
#define SBX_ARCH_AARCH64 0xC00000B7u
#define SBX_X32_BIT 0x40000000u
#define SBX_EACCES 13
#define SBX_ENOSYS 38
/* (struct seccomp_data: nr at 0, arch at 4, args[0] at 16; socket()'s family is an int, its low 32 bits on these little-endian
   machines) */
#define SBX_DATA_NR 0
#define SBX_DATA_ARCH 4
#define SBX_DATA_ARG0 16

typedef struct { int family; const char *name; int allowed; const char *why; } SbxFamily;
/* Every family named: the allowed ones are the filter's whole list, every other family is refused with EACCES */
static const SbxFamily sbx_families[] = {
    {1, "AF_UNIX", 1, "the window (Wayland, X11), the sound (PipeWire, PulseAudio), the broker and the control bridge"},
    {16, "AF_NETLINK", 1, "udev's events, for controllers plugged in while the game runs"},
    {2, "AF_INET", 0, "IPv4: TCP and UDP (Landlock has no UDP right yet)"},
    {10, "AF_INET6", 0, "IPv6: TCP and UDP"},
    {17, "AF_PACKET", 0, "raw packets"},
};
#define SBX_FAMILIES ((int)(sizeof sbx_families / sizeof sbx_families[0]))

/* the system call numbers the filter names, per architecture: 0 when the architecture is not one the game is built for */
static inline int sbx_arch_numbers(uint32_t arch, uint32_t *socket_nr, uint32_t *io_uring_setup_nr) {
    if (arch == SBX_ARCH_X86_64) return *socket_nr = 41, *io_uring_setup_nr = 425, 1;
    if (arch == SBX_ARCH_AARCH64) return *socket_nr = 198, *io_uring_setup_nr = 425, 1;
    return 0;
}

static inline SbxBpf sbx_insn(uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
    SbxBpf b = {code, jt, jf, k};
    return b;
}
/* The filter for arch, into out (cap instructions): its length, 0 when it does not fit or arch is unknown.
   - another architecture's call (i386's int 0x80 from this x86-64 process, which has socketcall): ENOSYS, every call;
   - x86-64's x32 calls (the X32 bit): ENOSYS;
   - socket() with a family that is not allowed: EACCES, so a library sees "not permitted" and gives up;
   - io_uring_setup: ENOSYS, as on a kernel without io_uring (its IORING_OP_SOCKET would make a socket past this filter);
   - anything else: allowed. */
static inline int sbx_seccomp_build(uint32_t arch, SbxBpf *out, int cap) {
    uint32_t socket_nr, uring_nr;
    if (!sbx_arch_numbers(arch, &socket_nr, &uring_nr)) return 0;
    int allowed = 0;
    for (int i = 0; i < SBX_FAMILIES; i++) allowed += sbx_families[i].allowed;
    const int x32 = arch == SBX_ARCH_X86_64;
    /* the layout: 0 ld arch, 1 jeq arch, 2 ld nr, [3 jge x32], jeq socket, jeq io_uring, ret allow,
       ld arg0, jeq family x allowed, ret eacces, ret allow (L_ALLOW), ret enosys (L_NOSYS) */
    const int s = 3 + x32;                       /* jeq socket */
    const int l_sock = s + 3;                    /* ld arg0 */
    const int l_allow = l_sock + 1 + allowed + 1;
    const int l_nosys = l_allow + 1;
    const int n = l_nosys + 1;
    if (n > cap || l_nosys - 2 > 255) return 0;
    int at = 0;
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARCH);
    out[at] = sbx_insn(SBX_BPF_JEQ, 0, (uint8_t)(l_nosys - at - 1), arch), at++;
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_NR);
    if (x32) out[at] = sbx_insn(SBX_BPF_JGE, (uint8_t)(l_nosys - at - 1), 0, SBX_X32_BIT), at++;
    out[at] = sbx_insn(SBX_BPF_JEQ, (uint8_t)(l_sock - at - 1), 0, socket_nr), at++;
    out[at] = sbx_insn(SBX_BPF_JEQ, (uint8_t)(l_nosys - at - 1), 0, uring_nr), at++;
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ALLOW);
    out[at++] = sbx_insn(SBX_BPF_LD_ABS, 0, 0, SBX_DATA_ARG0);
    for (int i = 0; i < SBX_FAMILIES; i++)
        if (sbx_families[i].allowed) out[at] = sbx_insn(SBX_BPF_JEQ, (uint8_t)(l_allow - at - 1), 0, (uint32_t)sbx_families[i].family), at++;
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ERRNO | SBX_EACCES);
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ALLOW);
    out[at++] = sbx_insn(SBX_BPF_RET, 0, 0, SBX_RET_ERRNO | SBX_ENOSYS);
    return at == n ? n : 0;
}

/* ---- the rules ---- */
#define SBX_PATH_MAX 4096
#define SBX_LIST_MAX 32
/* The folders and files the game uses, as host/sandbox_linux.c finds them (a test makes them up). NULL or "": not there */
typedef struct {
    const char *home, *xdg_cache_home, *xdg_data_home, *xdg_config_home, *xdg_runtime_dir;
    const char *game_dir;                     /* the game folder (hos_game_path_a's folder) */
    const char *exe_dir;                      /* the executable's own folder (game/bin in the installed layout) */
    const char *user_dirs[4];                 /* the user folders the game may write: saves, settings, logs of its own */
    const char *options_dir;                  /* HOS_OPTIONS_FILE's folder */
    int options_beside_game;                  /* the settings file is the game folder's (no --user): the game folder is written */
    const char *read_only[SBX_LIST_MAX];      /* --romfs, the image, HOS_ENV_FILE, HOS_MODS, RX_VK_DLSS_DIR, ... */
    const char *writable[SBX_LIST_MAX];       /* LONGSHOT_NFC_DIR, ... */
    const char *control_dir;                  /* HOS_CONTROL's socket's folder: the socket is made there, and shots */
    const char *mesa_cache_dir;               /* MESA_SHADER_CACHE_DIR (else MESA_GLSL_CACHE_DIR) */
    const char *nv_cache_dir;                 /* __GL_SHADER_DISK_CACHE_PATH */
    int nvidia;                               /* /dev/nvidiactl is there */
    const char *vk_paths;                     /* the Vulkan loader's variables' lists, joined with ':' */
    const char *ld_library_path, *ld_preload; /* (LD_PRELOAD: ':' or ' ' between them) */
    const char *layer_lib_dirs[SBX_LIST_MAX]; /* the folders of the Vulkan layers' library_path, from their JSON files */
    const char *xauthority;
    const char *wayland_display, *pipewire_remote;
    const char *runtime_entries[64];          /* the names in XDG_RUNTIME_DIR, for the sockets the game may reach */
} SbxInput;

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
    sbx_add(&r, "/proc", SBX_PROC, "the process's own files (its threads' names are written there)");
    sbx_add(&r, "/dev", SBX_DEV, "devices: the GPU (/dev/dri, /dev/nvidia*), /dev/udmabuf, controllers (hidraw, evdev) as they are plugged in");
    sbx_add(&r, "/dev/shm", SBX_RW, "shared memory (the Steam overlay)");
    /* the game */
    sbx_add(&r, in->game_dir, SBX_RX, "the game folder, read only");
    sbx_add(&r, in->exe_dir, SBX_RX, "the executable's folder");
    static const char *const game_rw[] = {"cache", "logs", "bug-reports", "modcache", "user", "ngx"};   /* (ngx: DLSS's own) */
    for (size_t i = 0; i < sizeof game_rw / sizeof *game_rw; i++)
        sbx_add_in(&r, in->game_dir, game_rw[i], SBX_RW, "the game folder's caches, logs, crash records and saves");
    if (in->options_beside_game) sbx_add(&r, in->game_dir, SBX_RW, "the game folder: the settings file is there (no --user)");
    for (int i = 0; i < 4; i++) sbx_add(&r, in->user_dirs[i], SBX_RW, "the user folder: saves, settings, mods' data");
    sbx_add(&r, in->options_dir, SBX_RW, "HOS_OPTIONS_FILE's folder");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->read_only[i], SBX_RX, "a file or folder the game was pointed at");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->writable[i], SBX_RW, "a folder the game keeps its own data in");
    sbx_add(&r, in->control_dir, SBX_SOCKDIR | SBX_RESOLVE, "the control bridge's folder (HOS_CONTROL)");
    sbx_add_in(&r, in->xdg_data_home, "longshot", SBX_RW, "Longshot's data folder (saves, NFC tags, DLSS)");
    /* the drivers' shader caches */
    if (in->mesa_cache_dir && *in->mesa_cache_dir) sbx_add(&r, in->mesa_cache_dir, SBX_RW, "Mesa's shader cache (MESA_SHADER_CACHE_DIR)");
    else {
        char base[SBX_PATH_MAX] = "";
        if (in->xdg_cache_home && *in->xdg_cache_home) snprintf(base, sizeof base, "%s", in->xdg_cache_home);
        else if (in->home && *in->home) snprintf(base, sizeof base, "%s/.cache", in->home);
        static const char *const mesa[] = {"mesa_shader_cache", "mesa_shader_cache_sf", "mesa_shader_cache_db"};
        for (size_t i = 0; i < sizeof mesa / sizeof *mesa; i++) sbx_add_in(&r, base, mesa[i], SBX_RW, "Mesa's shader cache");
    }
    if (in->nv_cache_dir && *in->nv_cache_dir) sbx_add(&r, in->nv_cache_dir, SBX_RW, "NVIDIA's shader cache (__GL_SHADER_DISK_CACHE_PATH)");
    else if (in->nvidia) {
        char base[SBX_PATH_MAX] = "";
        if (in->xdg_cache_home && *in->xdg_cache_home) snprintf(base, sizeof base, "%s", in->xdg_cache_home);
        else if (in->home && *in->home) snprintf(base, sizeof base, "%s/.cache", in->home);
        sbx_add_in(&r, base, "nvidia", SBX_RW, "NVIDIA's shader cache");
        sbx_add_in(&r, in->home, ".nv", SBX_RW, "NVIDIA's older shader cache");
    }
    /* the Vulkan loader's per-user files, and what the environment points it and the loader at */
    sbx_add_in(&r, in->xdg_data_home, "vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_in(&r, in->xdg_config_home, "vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_in(&r, in->home, ".local/share/vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_in(&r, in->home, ".config/vulkan", SBX_RO, "the user's Vulkan layers and drivers");
    sbx_add_list(&r, in->vk_paths, ":", SBX_RX, "a Vulkan driver or layer the environment names");
    for (int i = 0; i < SBX_LIST_MAX; i++) sbx_add(&r, in->layer_lib_dirs[i], SBX_RX, "a Vulkan layer's library (the Steam overlay's, MangoHud's)");
    sbx_add_list(&r, in->ld_library_path, ":", SBX_RX, "LD_LIBRARY_PATH");
    sbx_add_list(&r, in->ld_preload, ": ", SBX_RX, "LD_PRELOAD");
    /* the desktop's per-user settings the window and the sound read */
    sbx_add(&r, in->xauthority, SBX_RO, "X11's cookie (XAUTHORITY)");
    sbx_add_in(&r, in->home, ".Xauthority", SBX_RO, "X11's cookie");
    sbx_add_in(&r, in->xdg_config_home, "pulse", SBX_RO, "PulseAudio's cookie");
    sbx_add_in(&r, in->home, ".config/pulse", SBX_RO, "PulseAudio's cookie");
    sbx_add_in(&r, in->xdg_config_home, "pipewire", SBX_RO, "PipeWire's client settings");
    sbx_add_in(&r, in->home, ".asoundrc", SBX_RO, "ALSA's settings");
    sbx_add_in(&r, in->home, ".drirc", SBX_RO, "Mesa's settings");
    /* the sockets the game may reach (only what RESOLVE_UNIX handles, ABI 9): the window's and the sound's, not the session bus,
       not Discord's (the broker's) */
    sbx_add(&r, "/tmp/.X11-unix", SBX_RESOLVE, "X11's socket");
    if (in->xdg_runtime_dir && *in->xdg_runtime_dir) {
        if (in->wayland_display && in->wayland_display[0] == '/') sbx_add(&r, in->wayland_display, SBX_RESOLVE, "the Wayland socket");
        else if (in->wayland_display && *in->wayland_display && !strchr(in->wayland_display, '/'))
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
    if (dropped) *dropped = r.dropped;
    return r.n;
}

/* Whether a rule list lets path be written (a test's question: the folders a rule covers are its path and below) */
static inline int sbx_rules_allow(const SbxRule *rules, int n, const char *path, uint64_t access) {
    uint64_t have = 0;
    for (int i = 0; i < n; i++) {
        const size_t k = strlen(rules[i].path);
        if (!strncmp(path, rules[i].path, k) && (path[k] == 0 || path[k] == '/' || (k == 1 && rules[i].path[0] == '/')))
            have |= rules[i].access;
    }
    return (have & access) == access;
}
