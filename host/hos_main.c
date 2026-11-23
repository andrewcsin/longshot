/* Horizon OS layer, native host: process start and boot.

   What rtld and nn::init::Start do on hardware (see ports/zelda-totk/PORT.md, "How the game starts"), done here:
   map the guest window, load the relocated image (nx_image.py already linked it), make this host thread the
   guest main thread, run every module's DT_INIT in rtld's order (the SDK crt's _init: TLS registration with musl,
   then the module's constructors), then nninitStartup and nnMain.

   Usage: <game>.exe [image.bin] [--romfs <dir>] [--user <dir>] [--trace] [--prepare-shaders] [--compile-shaders all|most]
   Environment: HOS_TRACE=1 (log HLE calls), HOS_MEMORY_MB (memory the game is told it has),
                HOS_NVN_CONTINUE=1 (go on past nvnBootstrapLoader). */
#include "hos.h"
#ifdef TRACY_ENABLE
#include "hos_tracy.h"
#endif
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "hos_paths.h"
#include "oot_heart_containers.h"   /* (the Discord status's pieces of heart) */
#include "game_layout.h"
#include "options_path.h"
#include "hos_wide_size.h"   /* (the widescreen picture's size, shared with the Insert menu) */
#include "ws_floor.h"        /* (the game's memory kept in RAM: HOS_WS_FLOOR_MB) */
#include "placeholders.h"   /* (the pure map guard of spawnat, ph_arg_map) */
#include "oot_actor_labels.h"   /* (the bridge's actors and labels: the prefix filter, the hash's text, nearest first) */
#include "oot_aim.h"   /* (the bridge's aim: the ray from the picture, the layers, the surface, the place events) */
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/oot_cheat_items.h"
#include "oot_teleport_check.h"   /* (the teleport's follow-up: a dropped request sent again) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
const char *hos_version(void);   /* (host/version.c: the one file nx2/build.py gives the version to) */
#ifndef LONGSHOT_VERSION   /* (a test that cuts a piece of this file out may give its own) */
#define LONGSHOT_VERSION hos_version()
#endif

#if defined(_WIN32) || defined(__EMSCRIPTEN__)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#else
#include <windows.h>   /* (linux: host/posix's) */
#include <sys/mman.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/sysinfo.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>
#endif
#include "hos_atomic_file.h"   /* (the files the saves' move copies, saves-moved.txt and the stand-ins' clean-up: whole or not at all) */
/* (linux) the separator of the paths the executable's folder is joined with */
#ifdef _WIN32
#define SEP 92
#define SEP_S "\\"
#else
#define SEP '/'
#define SEP_S "/"
#endif

/* (longshot) the map Link is in and his age, as the last map: line, for the performance summary (gpu/vk/perf_report.cpp
   through MkwVkHost perf_info): "" while no save is loaded (before one, and back at the title) */
static SRWLOCK map_lock = SRWLOCK_INIT;
static char map_now[100];
/* (Link's pose for the same summary's one-second samples: oot_perf_pose sets it from his update, at most every
   PERF_POSE_EVERY_NS, and clears it while an event plays; one not set for PERF_POSE_STALE_NS is no pose, since Link isn't
   updating: the title, the file select, a reset, a load. hos_perf_info gives none while there is no map either, and
   oot_inventory_refresh clears it where the map line changes: a pose is for the map the sample names) */
#define PERF_POSE_EVERY_NS 250000000LL
#define PERF_POSE_STALE_NS 1000000000LL
static SRWLOCK perf_pose_lock = SRWLOCK_INIT;
static float perf_pose_now[5];
static int perf_pose_valid;
static int64_t perf_pose_ns;
static volatile LONG perf_pose_enabled;
static void perf_pose_clear(void) {
    AcquireSRWLockExclusive(&perf_pose_lock);
    perf_pose_valid = 0;
    ReleaseSRWLockExclusive(&perf_pose_lock);
}
void hos_movie_stats(int64_t out[5]);   /* nn_video.c */
const char *hos_perf_info(char *map, int cap, int64_t movie[5], float pose[5], int *has_pose) {
    AcquireSRWLockShared(&map_lock);
    snprintf(map, (size_t)cap, "%s", map_now);
    ReleaseSRWLockShared(&map_lock);
    hos_movie_stats(movie);
    const int64_t now = hos_now_ns();
    AcquireSRWLockShared(&perf_pose_lock);
    *has_pose = cap > 0 && map[0] && perf_pose_valid && now - perf_pose_ns < PERF_POSE_STALE_NS;
    if (*has_pose) memcpy(pose, perf_pose_now, sizeof perf_pose_now);
    ReleaseSRWLockShared(&perf_pose_lock);
    return LONGSHOT_VERSION;
}

void hos_perf_tracking(int enabled) {
    InterlockedExchange(&perf_pose_enabled, enabled != 0);
    if (!enabled) perf_pose_clear();
}

#ifdef A64_MEM_ZERO
/* web: guest address = wasm address; the guest window is wasm memory below the host's data (-sGLOBAL_BASE) */
extern char __global_base;
uint64_t hos_space_end;
#define GUEST_SPACE (hos_space_end)
#else
#define GUEST_SPACE HOS_GUEST_SPACE
#endif
#define IMAGE_BASE hos_image_base   /* (the lift's: Eden's layout) */

#ifdef _WIN32
static void no_power_throttling(void) {
    if (env_on("HOS_POWER_THROTTLING")) return;
    typedef BOOL(WINAPI * SetInfo)(HANDLE, int, LPVOID, DWORD);
    SetInfo set = (SetInfo)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    if (!set) return;
    struct { ULONG version, control, state; } s = {1, 0x1 | 0x4, 0};
    if (!set(GetCurrentProcess(), 4, &s, sizeof s)) {
        s.control = 0x1;
        set(GetCurrentProcess(), 4, &s, sizeof s);
    }
}
#endif

#ifdef _WIN32
/* (longshot) The game's memory kept in RAM under memory pressure: a soft working-set minimum (host/ws_floor.h, HOS_WS_FLOOR_MB) */
static void ws_floor(void) {
    uint64_t mb, ram_mb;
    unsigned long err;
    const int r = ws_floor_apply(getenv("HOS_WS_FLOOR_MB"), &mb, &ram_mb, &err);
    if (r > 0)
        hos_log("mem: the working set's minimum is %llu MB of the PC's %llu MB: Windows keeps that much of the game in RAM before "
                "it trims below it (HOS_WS_FLOOR_MB=0: Windows' own)", (unsigned long long)mb, (unsigned long long)ram_mb);
    else if (!r)
        hos_log("mem: the working set's minimum is Windows' own (HOS_WS_FLOOR_MB=0)");
    else
        hos_log("mem: a working set minimum of %llu MB was refused (error %lu): Windows' own stays", (unsigned long long)mb, err);
}
#endif

int hos_game_is_mkw(void) { return !strcmp(hos_main_build_id, "d00e4f399e411d0613aa8d26b1c02fef"); }

/* gen/hos_image.c (build.py lift) */
extern const uint64_t hos_main_stack_size;
extern const int hos_main_priority, hos_main_core, hos_module_count;
extern const uint64_t hos_module_init[];
extern const char *const hos_module_name[];
extern const uint64_t hos_entry_nninitStartup, hos_entry_nnMain;
extern const uint64_t hos_entry_init_libc0, hos_entry_init_libc1, hos_entry_init_libc2, hos_entry_nnosInitialize,
    hos_entry_nninitInitializeSdkModule;
/* nn_fs.c */
extern const char *hos_romfs_dir, *hos_user_dir;

/* HOS_LARGE_PAGES=1 (experiment): the guest window in 2 MB pages, for fewer TLB misses (the game touches hundreds of MB
   of scattered heap; 4 KB pages cover only ~12 MB of it in the CPU's TLB). The whole window is then physical memory at
   once (4 GB, locked), and Windows needs the account to hold "Lock pages in memory" (SeLockMemoryPrivilege, Local
   Security Policy > User Rights Assignment; log off and on after): without it this logs why and uses normal pages. */
int hos_large_pages;   /* (hos_mem.c: freed pages are not discarded then) */
#if defined(_WIN32) && !defined(A64_MEM_ZERO)
#pragma comment(lib, "advapi32.lib")   /* (the token privilege calls) */
static void *reserve_large(SIZE_T size) {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return NULL;
    TOKEN_PRIVILEGES tp = {0};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const BOOL looked = LookupPrivilegeValueA(NULL, "SeLockMemoryPrivilege", &tp.Privileges[0].Luid);
    const BOOL adjusted = looked && AdjustTokenPrivileges(token, FALSE, &tp, 0, NULL, NULL);
    const DWORD err = GetLastError();
    CloseHandle(token);
    if (!adjusted || err == ERROR_NOT_ALL_ASSIGNED) {
        hos_log("mem: HOS_LARGE_PAGES: this account does not hold SeLockMemoryPrivilege (\"Lock pages in memory\"): "
                "normal pages");
        return NULL;
    }
    const SIZE_T large = GetLargePageMinimum();
    if (!large || size % large) return NULL;
    void *p = VirtualAlloc((void *)A64_HOST_BASE, size, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
    if (!p) hos_log("mem: HOS_LARGE_PAGES: %llu MB of large pages not available (error %lu): normal pages",
                    (unsigned long long)(size >> 20), GetLastError());
    return p;
}
#endif

#if !defined(_WIN32) && !defined(A64_MEM_ZERO)
extern int hos_guest_memfd;   /* (below) */
static int startup_stderr = -1;   /* (keep startup warnings visible if stderr becomes longshot_log.txt) */
#endif
/* The guest window lives at the constant A64_HOST_BASE (rt/a64.h), so lifted code never loads its base. */
static int reserve_guest(void) {
#if defined(A64_MEM_ZERO)
    hos_space_end = (uint64_t)(uintptr_t)&__global_base & ~0xFFFFULL;
    return hos_space_end >= (1ULL << 30);
#elif defined(_WIN32)
    /* Committed but untouched pages cost no physical memory. Not write-watched: lifted stores and host writes mark
       their pages themselves (the soft write watch, rt/a64.h A64_MARK), and the renderer reads those marks. */
    if (env_on("HOS_LARGE_PAGES") && reserve_large(GUEST_SPACE) == (void *)A64_HOST_BASE) {
        hos_large_pages = 1;
        hos_log("mem: the guest window is in large pages (%llu MB)", (unsigned long long)(GUEST_SPACE >> 20));
        return 1;
    }
    /* mkw-recomp: 512 GB reserved, committed as the runtime hands memory out (hos_commit) or on first touch */
    void hos_commit_init(void);
    hos_commit_init();
    return VirtualAlloc((void *)A64_HOST_BASE, GUEST_SPACE, MEM_RESERVE, PAGE_NOACCESS) == (void *)A64_HOST_BASE;
#else
    /* (linux) the whole window readable and writable at once, its pages made as they are first touched (no commit
       step: MAP_NORESERVE). Decommitting is madvise (host/posix/win32_posix.c VirtualFree): the pages read as zero. */
    void hos_commit_init(void);
    hos_commit_init();   /* (the crash report) */
    /* The window is a memfd's, shared, so the Vulkan back end can hand the GPU the game's own pages as a dma-buf
       (udmabuf, gpu/vk/vk_memory.cpp import_dma_buf) instead of a host pointer: amdgpu checks every page of a host-pointer
       import again at each command submission, 15-45 ms a submission in Kokiri Forest. Pages of a shared mapping are freed
       with MADV_REMOVE, not MADV_DONTNEED (hos_posix_guest_discard). HOS_GUEST_MEMFD=0: anonymous memory, as before */
    {
        /* (only where /dev/udmabuf can be opened: a shared mapping's pages cannot be host-pointer imports (RADV:
           VK_ERROR_INVALID_EXTERNAL_HANDLE), so a pool udmabuf refused would be no import at all. A pool larger than udmabuf's
           size_limit_mb (64 MB unless raised) is imported as several dma-bufs bound into one sparse buffer, so no setting is
           needed. HOS_GUEST_MEMFD=1: the memfd all the same) */
        const char *e = getenv("HOS_GUEST_MEMFD");
        int usable = 0;
        {
            const int u = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
            if (u < 0 && (errno == EACCES || errno == EPERM)) {
                const int err = errno;
                static int warned;
                if (!warned) {
                    warned = 1;
                    const char *warning = "WARNING: /dev/udmabuf permission denied; GPU imports may be slower, especially on AMD/RADV. "
                        "Ask your administrator for access via its device group or a device-specific udev rule "
                        "(see https://longshot.magicbean.dev/settings/advanced/, udmabuf). Do not run the game as root.";
                    if (startup_stderr >= 0) dprintf(startup_stderr, "%s (%s)\n", warning, strerror(err));
                    hos_log("%s (%s)", warning, strerror(err));
                }
            }
            if (startup_stderr >= 0) close(startup_stderr), startup_stderr = -1;
            if (u >= 0) {
                close(u);
                /* usable whatever size_limit_mb says: the renderer reads the limit itself and takes udmabuf's
                   default, 64 MB, when it can't (gpu/vk/vk_memory.cpp import_dma_buf), and a limit too small only makes more
                   dma-bufs. A Flatpak's or Steam's container shows /dev/udmabuf but not /sys/module */
                FILE *f = fopen("/sys/module/udmabuf/parameters/size_limit_mb", "r");
                if (f)
                    fclose(f);
                else
                    hos_log("mem: udmabuf's size_limit_mb cannot be read (in a container?): its default, 64 MB, assumed");
                usable = 1;
            }
            if (!usable && !e)
                hos_log("mem: guest memory stays host-pointer imports for the GPU (slow submissions on AMD): "
                        "/dev/udmabuf cannot be opened");
        }
        if (e ? !env_value_off(e) : usable) {
            const int fd = (int)syscall(SYS_memfd_create, "longshot-guest", 1u /* MFD_CLOEXEC */ | 2u /* MFD_ALLOW_SEALING */);
            if (fd >= 0 && ftruncate(fd, (off_t)GUEST_SPACE) == 0) {
                fcntl(fd, 1033 /* F_ADD_SEALS */, 0x0002 /* F_SEAL_SHRINK */ | 0x0004 /* F_SEAL_GROW */);
                void *p = mmap((void *)A64_HOST_BASE, GUEST_SPACE, PROT_READ | PROT_WRITE,
                               MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, fd, 0);
                if (p == (void *)A64_HOST_BASE) {
                    hos_guest_memfd = fd;
                    hos_log("mem: the guest window is a memfd's (%d), shared with the GPU as dma-bufs", fd);
                    return 1;
                }
                if (p != MAP_FAILED) munmap(p, GUEST_SPACE);
            }
            if (fd >= 0) close(fd);
            hos_log("mem: no memfd for the guest window (errno %d): anonymous memory", errno);
        }
    }
    if (mmap((void *)A64_HOST_BASE, GUEST_SPACE, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0) != (void *)A64_HOST_BASE)
        return 0;
    /* no transparent huge pages in the guest window: the renderer imports its pools as userptr memory, and every
       collapse khugepaged makes in them changes their mappings, which the kernel answers by pinning the pages again at the
       next submission: ~250 ms a submit on RADV while the GPU sits idle. HOS_THP=1: allowed */
    if (!env_on("HOS_THP")) madvise((void *)A64_HOST_BASE, GUEST_SPACE, MADV_NOHUGEPAGE);
#ifdef __linux__
    /* (HOS_NO_THP=1, experiment: none outside the window either. With THP "always" 400-450 MB of the host heap's and the binary's bss are huge
       pages, each resident whole when any of its 2 MB is touched) */
    if (env_on("HOS_NO_THP")) prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0);
#endif
    return 1;
#endif
}

#if !defined(_WIN32) && !defined(A64_MEM_ZERO)
/* the guest window's memfd for the Vulkan back end (-1: anonymous memory), and freeing guest pages so that
   they read as zero again on either kind of mapping */
int hos_guest_memfd = -1;
int hos_posix_guest_memfd(void) { return hos_guest_memfd; }
int hos_posix_guest_discard(void *p, size_t n) {
    return madvise(p, n, hos_guest_memfd >= 0 ? MADV_REMOVE : MADV_DONTNEED);
}
#endif

/* The guest window, for the renderer (MkwVkHost.guest_base and guest_size, host/rx_backend.c). */
uint8_t *hos_guest_base(void) { return A64_MEM; }
uint64_t hos_guest_size(void) { return GUEST_SPACE; }

/* Call guest code at `addr` as a fresh call from the top of the main thread's stack, with whatever arguments the
   caller put in x0-x7 (call_guest clears x0 and x1 first; call_guest_args keeps them). */
static void call_guest_args(Ctx *c, uint64_t addr, uint64_t sp, const char *what) {
    A64Fn f = a64_lookup(addr);
    if (!addr || !f) hos_fatal(c, "%s: no function at %#llx", what, (unsigned long long)addr);
    hos_log("boot: %s (%#llx)", what, (unsigned long long)addr);
    c->x[30] = 0;
    c->x[31] = sp;
    void hos_mem_checkpoint(const char *what);
    hos_mem_checkpoint(what);
    f(c);
}
static void call_guest(Ctx *c, uint64_t addr, uint64_t sp, const char *what) {
    c->x[0] = c->x[1] = 0;
    call_guest_args(c, addr, sp, what);
}

#ifndef _WIN32
/* (linux) Saves live in $XDG_DATA_HOME/longshot (~/.local/share/longshot), so a rebuilt game folder still finds them.
   A user/ folder beside the executable from before is moved there the first time, entry by entry. Anything that
   cannot be moved keeps the old place. --user still wins.
   A symbolic link in it, to saves the player keeps elsewhere (a synced folder, another drive), is made again in the
   new place, to the same folder, and never entered. It was moved as it stood, and one written from where it stood
   ("../../saves") then named nothing; from another drive it was copied as the folder it names and delete_tree emptied
   that folder, which is not Longshot's: the next start found the link still here, kept the old place, and showed no
   saves. A user/ that is a link itself is the player's choice of place, and is used as it is. */
static int is_dir(const char *p) {
    const DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static int is_link(const char *p) {
    struct stat st;
    return lstat(p, &st) == 0 && S_ISLNK(st.st_mode);
}
static const char *move_old, *move_from, *move_new;   /* (the user folder on the move, as realpath names it and as given, and the new place) */
static int moved_to(char *target, const char *dir) {   /* (a target under dir: named where it will be) */
    char there[MAX_PATH];
    const size_t n = dir && dir[0] == SEP ? strlen(dir) : 0;
    if (!n || strncmp(target, dir, n) || target[n] != SEP) return 0;
    snprintf(there, sizeof there, "%s%s", move_new, target + n);
    snprintf(target, MAX_PATH, "%s", there);
    return 1;
}
static int copy_link(const char *from, const char *to) {   /* (to what it names, in full; one that names nothing: as written) */
    char target[MAX_PATH];
    if (!realpath(from, target)) {
        const ssize_t n = readlink(from, target, sizeof target - 1);
        if (n < 0) return 0;
        target[n] = 0;
    }
    /* (to an entry that moves too: where it will be. One whose entry went first names nothing by now, so its text is
       checked too: else it named the old place, and only when the folder listed it before the entry) */
    if (!moved_to(target, move_old)) moved_to(target, move_from);
    return symlink(target, to) == 0;
}
static int has_link(const char *p) {
    if (is_link(p)) return 1;
    if (!is_dir(p)) return 0;
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof pattern, "%s" SEP_S "*", p);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    int found = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char a[MAX_PATH];
            snprintf(a, sizeof a, "%s" SEP_S "%s", p, fd.cFileName);
            found = has_link(a);
        } while (!found && FindNextFileA(h, &fd));
        FindClose(h);
    }
    return found;
}
static int copy_tree(const char *from, const char *to) {
    if (is_link(from)) return copy_link(from, to);
    if (!is_dir(from)) {
        return hos_atomic_copy_file(from, to);   /* (each file whole under its name, or not there) */
    }
    if (!CreateDirectoryA(to, NULL) && !is_dir(to)) return 0;
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof pattern, "%s" SEP_S "*", from);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    int ok = 1;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char a[MAX_PATH], b[MAX_PATH];
            snprintf(a, sizeof a, "%s" SEP_S "%s", from, fd.cFileName);
            snprintf(b, sizeof b, "%s" SEP_S "%s", to, fd.cFileName);
            ok = copy_tree(a, b);
        } while (ok && FindNextFileA(h, &fd));
        FindClose(h);
    }
    return ok;
}
static void delete_tree(const char *p) {
    if (!is_dir(p) || is_link(p)) {   /* (a link goes; what it names stays) */
        DeleteFileA(p);
        return;
    }
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof pattern, "%s" SEP_S "*", p);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char a[MAX_PATH];
            snprintf(a, sizeof a, "%s" SEP_S "%s", p, fd.cFileName);
            delete_tree(a);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(p);
}
static int save_work_pending(const char *beside) {
    char pattern[MAX_PATH];
    if (snprintf(pattern, sizeof pattern, "%s" SEP_S "save-work" SEP_S "*.journal", beside) >= (int)sizeof pattern) return 1;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) { FindClose(h); return 1; }
    const DWORD e = GetLastError();
    return e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND;
}
static const char *saves_dir(const char *beside) {
    static char dir[MAX_PATH];
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (is_link(beside)) return beside;
    /* (a pending journal belongs with C; let the next save mount finish recovery before moving C) */
    if (save_work_pending(beside)) return beside;
    if (xdg && xdg[0] == '/') snprintf(dir, sizeof dir, "%s", xdg);
    else if (home && home[0] == '/') {
        snprintf(dir, sizeof dir, "%s/.local", home);
        CreateDirectoryA(dir, NULL);
        snprintf(dir, sizeof dir, "%s/.local/share", home);
    } else return beside;
    CreateDirectoryA(dir, NULL);
    snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "/longshot");
    CreateDirectoryA(dir, NULL);
    if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) return beside;
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof pattern, "%s" SEP_S "*", beside);
    int moved = 0, kept = 0;
    char real[MAX_PATH];
    move_old = realpath(beside, real), move_from = beside, move_new = dir;
    /* (looked at first, then moved: with an entry the new place has already, the old place is kept, and it keeps them all.
       The others used to go all the same, and the game then ran here without them. So does one that cannot go, a copy that
       fails (a full disk): the entries that went before it come back, and a copied one's old place goes only once all are
       there. They used to stay in the new place, and the next start found them there and kept the old place without them) */
    struct { char *name; int copied; } *went = NULL;
    size_t n_went = 0;
    for (int move = 0; move < 2 && !kept; move++) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) return dir;
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || !strcmp(fd.cFileName, "save-work") || (move && kept)) continue;
            char from[MAX_PATH], to[MAX_PATH];
            snprintf(from, sizeof from, "%s" SEP_S "%s", beside, fd.cFileName);
            snprintf(to, sizeof to, "%s" SEP_S "%s", dir, fd.cFileName);
            if (!move) {
                kept += GetFileAttributesA(to) != INVALID_FILE_ATTRIBUTES;
                continue;
            }
            void *more = realloc(went, (n_went + 1) * sizeof *went);
            char *name = more ? strdup(fd.cFileName) : NULL;
            if (more) went = more;
            if (!name) kept++;
            else if (!has_link(from) && MoveFileExA(from, to, 0)) went[n_went].name = name, went[n_went++].copied = 0;
            else if (copy_tree(from, to)) went[n_went].name = name, went[n_went++].copied = 1;
            else delete_tree(to), free(name), kept++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    for (size_t i = 0; i < n_went; i++) {
        char from[MAX_PATH], to[MAX_PATH];
        snprintf(from, sizeof from, "%s" SEP_S "%s", beside, went[i].name);
        snprintf(to, sizeof to, "%s" SEP_S "%s", dir, went[i].name);
        if (!kept) {
            moved++;
            if (went[i].copied) delete_tree(from);
        } else if (went[i].copied) delete_tree(to);
        else if (!MoveFileExA(to, from, 0)) hos_log("saves: %s could not come back to %s", to, from);
        free(went[i].name);
    }
    free(went);
    if (kept) {
        hos_log("saves: %d of %s's entries could not go to %s: the saves stay in %s", kept, beside, dir, beside);
        return beside;
    }
    RemoveDirectoryA(beside);
    if (moved) {
        char note[MAX_PATH];
        const char *sep = strrchr(beside, SEP);
        snprintf(note, sizeof note, "%.*s" SEP_S "saves-moved.txt", sep ? (int)(sep - beside) : 0, beside);
        char text[MAX_PATH + 160];
        const int n = snprintf(text, sizeof text, "Longshot's saves are now in\n%s\n\nThey moved there from the user folder that was here.\n", dir);
        if (n > 0 && (size_t)n < sizeof text) hos_atomic_write(note, text, (size_t)n);
        hos_log("saves: moved from %s to %s", beside, dir);
    }
    return dir;
}
#endif

/* (longshot) What a write of a setting that a kill cut left (host/hos_atomic_file.h), at the start, before the game reads any
   setting: a "<name>.hosnew" beside the setting. language.txt is the game folder's; mouse_sens.txt is the user folder's; the
   settings file is where options_path.c chose it (the user folder's with --user, HOS_OPTIONS_FILE's, else the game folder's):
   the options' one-time copy into the user folder leaves its stand-in there. */
static void recover_writes(void) {
    char path[MAX_PATH];
    const DWORD len = hos_game_path_a(path, MAX_PATH);
    char *slash = len ? strrchr(path, SEP) : NULL;
    if (slash) {
        snprintf(slash + 1, (size_t)(path + MAX_PATH - slash - 1), "language.txt");
        hos_atomic_remove_stale(path);
    }
    if (hos_options_file()[0]) hos_atomic_remove_stale(hos_options_file());
    snprintf(path, sizeof path, "%s" SEP_S "mouse_sens.txt", hos_user_dir);
    hos_atomic_remove_stale(path);
}

/* longshot_env.txt beside the game: NAME=VALUE lines set as environment variables before anything reads them, for the
   switches players are asked to test (RX_VK_NOOPT and the rest). Lines starting with # are notes. On Linux this runs
   before the window, so HOS_HEADLESS and HOS_WINDOW_SIZE are already set when the window is made.
   HOS_ENV_FILE=<path> reads that file instead: a scripted or A/B test run brings its own switches and leaves the
   player's longshot_env.txt as it is.
   (longshot) longshot_env.txt is a file players pass around, so it sets only the game's own switches (RX_, HOS_,
   LONGSHOT_, EDEN_, NVN_ and SDL_ names), never HOS_ENV_FILE, HOS_CONTROL_PEER_SID or SDL's library override, and no
   value that is a path but RX_VK_DLSS_DIR's: the system's variables (the Vulkan loader's layers, PATH and the like) can
   load code, and the dump switches write files where they name. The file HOS_ENV_FILE names sets anything. */
static int env_line_allowed(const char *name, const char *value) {
    static const char *const prefixes[] = {"RX_", "HOS_", "LONGSHOT_", "EDEN_", "NVN_", "SDL_"};
    int ok = 0;
    for (size_t i = 0; i < sizeof prefixes / sizeof *prefixes; i++) ok |= !strncmp(name, prefixes[i], strlen(prefixes[i]));
    if (!ok || !strcmp(name, "HOS_ENV_FILE") || !strcmp(name, "SDL_DYNAMIC_API")) return 0;
    /* (longshot) nor HOS_CONTROL_PEER_SID: it lets one more account into the control bridge's pipe (host/control.c), so a
       shared file would let another user of this PC steer the game and read its memory. The environment still sets it */
    if (!strcmp(name, "HOS_CONTROL_PEER_SID")) return 0;
    /* (longshot) nor the libraries SDL loads by name (SDL_VULKAN_LIBRARY, SDL_OPENGL_LIBRARY, SDL_VIDEO_GL_DRIVER,
       SDL_VIDEO_EGL_DRIVER...): a bare file name is looked for beside the game and in the current folder on Windows */
    if (!strncmp(name, "SDL_", 4) && (strstr(name, "_LIB") || strstr(name, "GL_DRIVER"))) return 0;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    /* (longshot) the switches that name a file to write or a folder take no value here, not even a bare name: one
       resolves in the game's folder (HOS_SAMPLE_FILE=longshot_vk.dll emptied the renderer) */
    const size_t nl = strlen(name);
    int names_file = (nl > 5 && (!strcmp(name + nl - 5, "_FILE") || !strcmp(name + nl - 4, "_DIR"))) ||
                     !strcmp(name, "RX_VK_FRAME_LOG") || !strcmp(name, "HOS_PRESENT_TRACE");
    /* (longshot) and the test switches whose value is a file or folder under another name (HOS_AUDIO_DUMP=image.bin
       overwrote the game's image), or that press buttons and menu keys on a timer (a shared file erased a save from
       the file select) */
    static const char *const by_name[] = {
        "HOS_AUDIO_DUMP", "HOS_AUDIO_WB_DUMP", "HOS_SHADER_DUMP", "HOS_FS_OVERLAY", "HOS_MODS", "HOS_INPUT_LIVE",
        "HOS_INPUT_SCRIPT", "HOS_SAMPLE_ALL", "HOS_SLOW_FRAMES", "HOS_CHAIN", "HOS_WATCH", "HOS_CRASH_TEST", "LONGSHOT_BUILDER_HOME", "RX_VK_SHOTS", "RX_VK_SHOT_GO",
        "RX_VK_FRAMELOG", "RX_VK_HANG_DUMP", "RX_VK_DUMP", "RX_VK_DUMP_SPV", "RX_VK_DUMP_MESH_SPV", "RX_VK_DUMP_STAGES",
        "RX_VK_DUMP_FAILED", "RX_VK_IR", "RX_VK_MENU_SCRIPT"};
    for (size_t i = 0; i < sizeof by_name / sizeof *by_name; i++) names_file |= !strcmp(name, by_name[i]);
    /* RX_VK_DLSS_DIR: a folder on this PC, not a share (\\server\x or //server/x) or a device path */
    if (!strcmp(name, "RX_VK_DLSS_DIR"))
        return !((value[0] == '\\' || value[0] == '/') && (value[1] == '\\' || value[1] == '/'));
    if (names_file) return 0;
    const int drive = ((value[0] | 0x20) >= 'a' && (value[0] | 0x20) <= 'z' && value[1] == ':');
    return !strpbrk(value, "/\\") && !drive && value[0] != '~' && strcmp(value, ".") && strcmp(value, "..");
}
static void load_longshot_env(void) {
    char path[MAX_PATH + 32];
    const char *other = getenv("HOS_ENV_FILE");
    if (other && *other) {
        snprintf(path, sizeof path, "%s", other);
    } else {
        DWORD n = hos_game_path_a(path, MAX_PATH);
        while (n && path[n - 1] != 92 && path[n - 1] != 47) n--;
        memcpy(path + n, "longshot_env.txt", 17);
    }
    FILE *f = fopen(path, "r");
    if (!f) return;
    /* The environment the game was started with wins over the file: a switch set for one launch (HOS_FULLSCREEN=0 in a
       shell, a script's RX_VK_PACE=1) beats the same name saved in the file. The file's own later lines still replace its
       earlier ones: the names it set are kept here (for the whole run: a second read sets them again), so they are not taken
       for the environment's */
    static char from_file[256][128];   /* (names of up to 127 characters; a file with more names than this has its later
                                          lines for the names past it taken as the environment's, logged as left out) */
    static int from_file_n;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;   /* (Notepad's BOM) */
        while (*s == ' ' || *s == 9) s++;
        size_t len = strlen(s);
        while (len && (s[len - 1] == 10 || s[len - 1] == 13 || s[len - 1] == ' ' || s[len - 1] == 9)) s[--len] = 0;
        if (!len || *s == '#' || !strchr(s, '=')) continue;
        char *eq = strchr(s, '=');
        *eq = 0;
        /* a note after the value ("HOS_AUDIO=0  # mute"): cut at a '#' that follows a space or a tab, and the spaces
           before it, so the note is not read as part of the value (where 0 once read as off, "0  # mute" would read
           as on) */
        for (char *v = eq + 1; *v; v++)
            if (*v == '#' && v > eq + 1 && (v[-1] == ' ' || v[-1] == 9)) {
                *v = 0;
                while (v > eq + 1 && (v[-1] == ' ' || v[-1] == 9)) *--v = 0;
                break;
            }
        if (!(other && *other) && !env_line_allowed(s, eq + 1)) {
            fprintf(stderr, "env: longshot_env.txt: %s left out (only the game's switches, and no paths, are taken from it)\n", s);
            continue;
        }
        int ours = 0;
        for (int i = 0; i < from_file_n && !ours; i++) ours = !strcmp(from_file[i], s);
        if (!ours && getenv(s)) {
            fprintf(stderr, "env: %s: %s left out (set in the environment, which goes first)\n",
                    other && *other ? "HOS_ENV_FILE" : "longshot_env.txt", s);
            continue;
        }
        if (!ours && from_file_n < (int)(sizeof from_file / sizeof *from_file) && strlen(s) < sizeof from_file[0])
            strcpy(from_file[from_file_n++], s);
#ifdef _WIN32
        *eq = '=';
        _putenv(s);
#else
        setenv(s, eq + 1, 1);
#endif
    }
    fclose(f);
}

/* Switches this build no longer reads, still set (in the environment or longshot_env.txt, as older issues told players):
   one log line each, naming what took its place, so a bug report shows the switch did nothing. Only the names of
   another family are left here: a removed RX_ or HOS_ switch is a GONE row of gpu/vk/switches.def, said by the
   renderer's start (switches.h) */
static void removed_switch_notes(void) {
    static const char *const gone[][2] = {
        {"TOTK_MINIMAL_LAYOUT", NULL},
    };
    for (size_t i = 0; i < sizeof gone / sizeof *gone; i++)
        if (getenv(gone[i][0])) {
            if (gone[i][1]) hos_log("env: %s is no longer read: use %s", gone[i][0], gone[i][1]);
            else hos_log("env: %s is no longer read: it does nothing", gone[i][0]);
        }
}

int hos_oot_protect_hearts;
/* (the bridge's save here) the last save requests the game made, as f_80bc72d0 took them: x0 to x7 and what asked, so a
   later request can be made again with the same arguments, at Link's place of the moment (oot_save_run) */
#define OOT_SAVE_RING 8
static struct {
    uint64_t x[8], caller;
    int transition;
    int64_t at_ns;
} oot_save_ring[OOT_SAVE_RING];
static unsigned oot_save_total;
static int oot_save_replaying;
/* Trace the request before the save manager queues it. */
int hos_oot_trace_save(Ctx *c) {
    int rx_option(int id, int otherwise);
    const uint64_t caller = c->x[30];
    const uint64_t parent = caller == 0x80bc7764ULL ? recomp_load64(c, c->x[31] + 24) : 0;
    if (!oot_save_replaying) {
        const unsigned slot = oot_save_total % OOT_SAVE_RING;
        for (unsigned i = 0; i < 8; i++) oot_save_ring[slot].x[i] = c->x[i];
        oot_save_ring[slot].caller = parent ? parent : caller;
        oot_save_ring[slot].transition = (parent == 0x80bc7710ULL && (uint32_t)c->x[1] == 6) || (parent == 0x80bc7864ULL && (uint32_t)c->x[1] == 2) ||
                                         (parent == 0x832a9764ULL && (uint32_t)c->x[1] == 1);
        oot_save_ring[slot].at_ns = hos_now_ns();
        __atomic_store_n(&oot_save_total, oot_save_total + 1, __ATOMIC_RELEASE);
    }
    if (env_on("HOS_OOT_TRACE_SAVES")) hos_log("save trace: reason=%u mode=%u caller=%#llx request_site=%#llx", (unsigned)c->x[1], (unsigned)c->x[2],
            (unsigned long long)caller, (unsigned long long)(parent ? parent : caller));
    const unsigned reason = (uint32_t)c->x[1];
    /* A crossing can queue both arrival requests in addition to the transition request. */
    const int transition = (parent == 0x80bc7710ULL && reason == 6) ||
        (parent == 0x80bc7864ULL && reason == 2) ||
        (parent == 0x832a9764ULL && reason == 1);
    if (caller == 0x80bc7764ULL && transition &&
        (uint32_t)c->x[2] == 0 && !rx_option(HOS_OPT_TRANSITION_AUTOSAVE, 1)) {
        if (env_on("HOS_OOT_TRACE_SAVES")) hos_log("save trace: transition autosave suppressed");
        c->x[0] = 0;
        return 1;
    }
    return 0;
}

volatile int hos_oot_live_action;   /* (test runs) the live input file's "!cheat <action>": host/nn_hid.c */

int hos_oot_hearts_enabled(void) {
    int rx_option(int id, int otherwise);
    const int menu = rx_option(HOS_OPT_CHEAT_HEARTS, -1);
    return menu < 0 ? hos_oot_protect_hearts : menu;
}

int hos_oot_is_player(Ctx *c, uint64_t actor) {
    if (recomp_load64(c, actor) != 0x84b6c460ULL) return 0;
    // Other actors share this vtable. The actor's resource record identifies Link.
    const uint64_t resource = recomp_load64(c, actor + 16);
    return resource && recomp_load32(c, resource + 88) == 0x79616c50 &&
           recomp_load16(c, resource + 92) == 0x7265 &&
           recomp_load8(c, resource + 94) == 0;
}

/* Movement speed (the Debug tab's row): Link's character controller and the row's percent, as oot_player_speed saw them on
   his last update (0: none, or 1x) */
static uint64_t oot_speed_controller;
static int oot_speed_percent = 100;

/* A character controller's forward speed being set (nx2/oot_patches.py patch_cct_speed: s0, in metres a second, or a frame when
   per_second is 0): Link's scaled by the row while it is above 1x and the player steers him (a scene's walk, as the one into a
   map, keeps its pace), the physics step moving him by it with its collisions. Only speeds up to 15 m/s (his run is 4.5): a ledge
   climb sets some 55 for a frame, and scaled it threw him past the ledge. Every other controller as it is. */
void hos_oot_cct_speed(Ctx *c, uint64_t controller, int per_second) {
    if (!controller || controller != __atomic_load_n(&oot_speed_controller, __ATOMIC_RELAXED)) return;
    const int percent = __atomic_load_n(&oot_speed_percent, __ATOMIC_RELAXED);
    int hos_move_stick_held(void);   /* host/nn_hid.c */
    if (percent <= 100 || percent > 400 || !hos_move_stick_held()) return;
    float speed;
    memcpy(&speed, &c->vreg[0][0], sizeof speed);
    if (!(fabsf(speed) * (per_second ? 1.0f : 60.0f) <= 15.0f)) return;   /* (and NaN) */
    speed *= percent / 100.0f;
    memcpy(&c->vreg[0][0], &speed, sizeof speed);
}

#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
/* OneShotAddOrRemovePouchContent (f_828d4a70) for one pouch content by actor name: delta > 0 adds, < 0 removes.
   Returns the event status (top bits of the result word), or -1 when the pouch is not ready. */
static int oot_pouch_change(Ctx *c, const char *name, int delta) {
    const uint64_t pouch_singleton = recomp_load64(c, 0x84c9e0d0ULL);
    const uint64_t state_singleton = recomp_load64(c, 0x84c9e2a8ULL);
    const uint64_t actor_db = recomp_load64(c, 0x84eb6888ULL);
    const uint64_t actor_info = recomp_load64(c, 0x84e8c060ULL);
    A64Fn edit = a64_lookup(0x828d4a70ULL);
    if (!edit || !pouch_singleton || !recomp_load64(c, pouch_singleton) ||
        !state_singleton || !recomp_load64(c, state_singleton) || !actor_db || !actor_info || !delta ||
        strlen(name) >= 0x60) return -1;

    // OneShotAddOrRemovePouchContent reads the event parameters through pointers.
    const Ctx saved = *c;
    const uint64_t event = (c->x[31] - 0xe0) & ~0xfULL;
    memset(A64_PTR(event), 0, 0xe0);
    memcpy(A64_PTR(event + 0x80), name, strlen(name) + 1);
    recomp_store64_sp(c, event + 0x20, event + 0x60);
    recomp_store64_sp(c, event + 0x30, event + 0x70);
    recomp_store64_sp(c, event + 0x38, event + 0x68);
    recomp_store64_sp(c, event + 0x48, event + 0x74);
    recomp_store64_sp(c, event + 0x50, event + 0x74);
    recomp_store64_sp(c, event + 0x60, event + 0x80);
    recomp_store64_sp(c, event + 0x68, 0x83f0a6d8ULL); // Script
    recomp_store32_sp(c, event + 0x70, (uint32_t)delta);
    c->x[31] = event;
    c->x[0] = event;
    edit(c);
    const int result = (int)(recomp_load32(c, event + 0x18) >> 30);
    *c = saved;
    return result;
}

/* QueryGetPouchContentNumByActorName (f_82a3c260): f_805b63e0(pouch manager, &name, 0, 0) counts one content. */
static int oot_pouch_count(Ctx *c, const char *name) {
    const uint64_t manager = recomp_load64(c, 0x84e98e28ULL);
    A64Fn count = a64_lookup(0x805b63e0ULL);
    if (!manager || !count || strlen(name) >= 0x60) return -1;
    const Ctx saved = *c;
    const uint64_t frame = (c->x[31] - 0x80) & ~0xfULL;
    memcpy(A64_PTR(frame + 0x10), name, strlen(name) + 1);
    recomp_store64_sp(c, frame, frame + 0x10);
    c->x[31] = frame;
    c->x[0] = manager, c->x[1] = frame, c->x[2] = 0, c->x[3] = 0;
    count(c);
    const int n = (int)(int32_t)c->x[0];
    *c = saved;
    return n;
}

static void oot_edit_pouch(Ctx *c, int action) {
    static const char *const items[] = {
        "Item_DekuSeed", "Item_DekuNut", "Item_DekuStick", "Item_Bomb", "Item_Arrow_Normal"
    };
    const unsigned item = (unsigned)(action - 200) / 32;
    const int delta = (action - 200) % 32 - 10;
    if (item >= sizeof items / sizeof items[0] || !delta || delta < -10 || delta > 10) return;
    const int result = oot_pouch_change(c, items[item], delta);
    if (result >= 0) hos_log("cheats: pouch %s %+d (event status %d)", items[item], delta, result);
}

/* The Inventory page (gpu/vk/oot_cheat_items.h): counts go to the menu twice a second, edits come back as actions. */
#define OOT_ITEM_NAME(label, name, kind) name,
#define OOT_ITEM_KIND(label, name, kind) kind,
#define OOT_NO_SECTION(name)
static const char *const oot_item_names[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_NAME)};
static const unsigned char oot_item_kinds[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_KIND)};
#define OOT_ITEM_LABEL(label, name, kind) label,
static const char *const oot_item_labels[] = {OOT_CHEAT_ITEMS(OOT_NO_SECTION, OOT_ITEM_LABEL)};
static volatile int oot_item_seen[sizeof oot_item_names / sizeof oot_item_names[0]];   /* (longshot) the last counts read + 1, for the bridge; 0 unknown */
#define OOT_ITEM_COUNT (sizeof oot_item_names / sizeof oot_item_names[0])

static int oot_item_count(Ctx *c, const char *name);
static int oot_gamedata_bool(Ctx *c, uint32_t hash, int *value);
static int oot_gamedata_set_bool(Ctx *c, uint32_t hash, int value);
static int oot_gamedata_string(Ctx *c, uint32_t hash, char *buf, size_t size);

static void oot_inventory_refresh(Ctx *c, int64_t now) {
    void rx_option_set(int id, int value);
    static int64_t next;
    static int probed;
    if (now < next) return;
    next = now + 500000000LL;
    int loaded = 0;   /* (a save's counts read: the first item's is not -1) */
    for (unsigned i = 0; i < OOT_ITEM_COUNT; i++) {
        const int count = oot_item_count(c, oot_item_names[i]);
        if (!i) loaded = count >= 0;
        rx_option_set(OOT_CHEAT_ITEM_BASE + (int)i, count);
        oot_item_seen[i] = count + 1;
    }
    {   /* Link's age for the Debug tab's Switch age row: 0 child, 1 adult, -1 no save loaded (Sequence_IsChildhood) */
        int child = 1;
        rx_option_set(OOT_CHEAT_AGE_ID, loaded && oot_gamedata_bool(c, 0xcea220d3u, &child) ? (child ? 0 : 1) : -1);
    }
    static char logged[100];
    if (!loaded && logged[0]) {   /* back to the title or the file select: the summary's time there is not the last map's */
        logged[0] = 0;
        AcquireSRWLockExclusive(&map_lock);
        map_now[0] = 0;
        ReleaseSRWLockExclusive(&map_lock);
        perf_pose_clear();   /* (nor is Link's last place in the field: the title's samples have no pose) */
    }
    if (loaded) {   /* the map Link is in and his age, logged when either changes: where a log's problem happened, the "Where in
                       the game" of the Insert menu's Bug report (gpu/vk/vk_bug_report.cpp reads the last of these lines) */
        char map[80], line[100];
        int child = 1;
        if (oot_gamedata_string(c, 0x1d6189dau, map, sizeof map) && map[0]) {   /* Sequence_CurrentBanc */
            snprintf(line, sizeof line, "%s (%s)", map,
                     oot_gamedata_bool(c, 0xcea220d3u, &child) ? (child ? "child" : "adult") : "age not known");
            if (strcmp(line, logged)) {
                hos_log("map: %s", line), snprintf(logged, sizeof logged, "%s", line);
                AcquireSRWLockExclusive(&map_lock);   /* (the performance summary's map: hos_perf_info) */
                snprintf(map_now, sizeof map_now, "%s", line);
                ReleaseSRWLockExclusive(&map_lock);
                perf_pose_clear();   /* (the pose is of the map before: the next update of Link's gives this one's) */
            }
        }
    }
    if (!probed && oot_pouch_count(c, "Item_DekuSeed") >= 0) {
        probed = 1;   /* (each editor value, plus the alternative pouch spellings) */
        static const char *const probes[] = {OOT_CHEAT_ITEM_PROBES};
        const unsigned total = (unsigned)(OOT_ITEM_COUNT + sizeof probes / sizeof probes[0]);
        char line[512];
        size_t used = 0;
        for (unsigned i = 0; i < total; i++) {   /* (several short lines: the log cuts long ones) */
            const char *name = i < OOT_ITEM_COUNT ? oot_item_names[i] : probes[i - OOT_ITEM_COUNT];
            const int count = i < OOT_ITEM_COUNT ? oot_item_count(c, name) : oot_pouch_count(c, name);
            used += (size_t)snprintf(line + used, sizeof line - used, " %s=%d", name, count);
            if (used > 300 || i + 1 == total) hos_log("cheats: inventory probe:%s", line), used = 0;
        }
    }
}

/* Learned songs use saved IsGet.<actor> Bool flags rather than pouch quantities.
   These are their MurmurHash3 x86-32 hashes with seed 0. */
static uint32_t oot_song_flag(const char *name) {
    static const struct { const char *name; uint32_t hash; } songs[] = {
        {"Item_Melody_ZeldaLullaby", 0x01c20002u},
        {"Item_Melody_EponaSong", 0xb492ac33u},
        {"Item_Melody_SariaSong", 0xd3f8bfccu},
        {"Item_Melody_SunSong", 0x165dd1adu},
        {"Item_Melody_TimeSong", 0x03b3450eu},
        {"Item_Melody_StormSong", 0x2b39dd4fu},
        {"Item_Melody_ForestMinuet", 0xdc0a0b54u},
        {"Item_Melody_FireBolero", 0x49041ab9u},
        {"Item_Melody_WaterSerenade", 0x3fa63986u},
        {"Item_Melody_ShadowNocturne", 0xc2fb95f4u},
        {"Item_Melody_SpiritRequiem", 0x802a36a8u},
        {"Item_Melody_LightPrelude", 0xd6320ba4u},
    };
    for (unsigned i = 0; i < sizeof songs / sizeof songs[0]; i++)
        if (!strcmp(name, songs[i].name)) return songs[i].hash;
    return 0;
}

/* Masks share one slot (the Happy Mask Shop lends one at a time). The game takes "Item_Mask_X" when adding one and
   may keep it as "Armor_Child_Mask_X", so both spellings count and a new mask first returns the one held. */
static int oot_mask_alias(const char *name, char *alias, size_t size) {
    if (!strncmp(name, "Armor_Child_Mask_", 17)) return snprintf(alias, size, "Item_Mask_%s", name + 17), 1;
    return 0;
}

static int oot_item_count(Ctx *c, const char *name) {
    const uint32_t song = oot_song_flag(name);
    if (song) {
        int learned = 0;
        return oot_gamedata_bool(c, song, &learned) ? learned : -1;
    }
    char alias[64];
    const int n = oot_pouch_count(c, name);
    if (!oot_mask_alias(name, alias, sizeof alias)) return n;
    const int m = oot_pouch_count(c, alias);
    return n > m ? n : m;
}

static void oot_inventory_edit(Ctx *c, int action) {
    const unsigned item = (unsigned)(action - OOT_CHEAT_ITEM_ACTION) / 256, op = (unsigned)(action - OOT_CHEAT_ITEM_ACTION) % 256;
    if (item >= OOT_ITEM_COUNT) return;
    const char *name = oot_item_names[item];
    const int have = oot_item_count(c, name);
    const uint32_t song = oot_song_flag(name);
    if (song) {
        if (op != 200 || have < 0) return;   /* songs have no editable quantity */
        if (!oot_gamedata_set_bool(c, song, !have)) {
            hos_log("cheats: song %s: learned flag unavailable", name);
            return;
        }
        hos_log("cheats: song %s %s (had %d, now %d)", name, have ? "relocked" : "unlocked", have, oot_item_count(c, name));
        return;
    }
    char alias[64];
    const int is_mask = oot_mask_alias(name, alias, sizeof alias);
    int delta = 0;
    if (op == 200) delta = have > 0 ? -have : 1;   /* unlock / relock */
    else if (op < 128) delta = (int)op - 64;
    if (!delta || have < 0) return;
    if (is_mask && delta > 0) {   /* return whichever mask is in the slot first */
        for (unsigned i = 0; i < OOT_ITEM_COUNT; i++) {
            char other_alias[64];
            if (i == item || !oot_mask_alias(oot_item_names[i], other_alias, sizeof other_alias)) continue;
            const char *spellings[2] = {oot_item_names[i], other_alias};
            for (unsigned k = 0; k < 2; k++) {
                const int held = oot_pouch_count(c, spellings[k]);
                if (held > 0) hos_log("cheats: inventory returned %s (status %d)", spellings[k], oot_pouch_change(c, spellings[k], -held));
            }
        }
        delta = 1;
    }
    int result = -1;
    if (is_mask && delta < 0) {   /* remove under whichever spelling holds it */
        const char *spellings[2] = {name, alias};
        for (unsigned k = 0; k < 2; k++) {
            const int held = oot_pouch_count(c, spellings[k]);
            if (held > 0) result = oot_pouch_change(c, spellings[k], -held);
        }
    } else {
        result = oot_pouch_change(c, is_mask ? alias : name, delta);   /* (masks are added as Item_Mask_X, as the shop does) */
    }
    hos_log("cheats: inventory %s %+d (had %d, now %d, event status %d)", name, delta, have, oot_item_count(c, name), result);
}

/* (longshot) The bridge's extra edits (give Magic, bottles, bags, rupees, health, hearts): GameDataMgr's Int values by name, and
   the pouch call the Inventory page uses, run on the player's update. GameDataMgr's Int container: count +0xd0, entries
   +0xd8 (40 bytes, the value at +0x1c), the {hash, entry} table +0xe0 with its size at +0xec (host/oot_state_tap.c) */
#define OOT_GAMEDATA_SLOT 0x84c9e180ULL
static uint64_t oot_singleton(Ctx *c, uint64_t slot);
static uint32_t oot_murmur(const char *s) {
    const size_t n = strlen(s);
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)(unsigned char)s[i] | (uint32_t)(unsigned char)s[i + 1] << 8 | (uint32_t)(unsigned char)s[i + 2] << 16 | (uint32_t)(unsigned char)s[i + 3] << 24;
        k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)(unsigned char)s[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)(unsigned char)s[i + 1] << 8; /* fall through */
    case 1: k ^= (uint32_t)(unsigned char)s[i]; k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u, h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}
/* A GameData container (one a kind, 0x60 bytes apart from GameDataMgr+8: the bools' at +8, the ints' at +0xc8, the Enums' at
   +0x248): count +8, entries +0x10, the {hash, index} table +0x18 with its size at +0x24, the change ring +0x40. The entry of a
   hash, 0 when there is none. */
#define OOT_GD_BOOLS 0x8
#define OOT_GD_INTS 0xc8
#define OOT_GD_ENUMS 0x248
static uint64_t oot_gd_entry(Ctx *c, uint64_t box, uint32_t hash, uint64_t stride) {
    const uint64_t entries = recomp_load64(c, box + 16), table = recomp_load64(c, box + 24);
    const uint32_t count = recomp_load32(c, box + 8), size = recomp_load32(c, box + 36);
    if (!entries || !table || !size || size > (1u << 22)) return 0;
    for (uint32_t probe = 0, slot = hash % size; probe < size; probe++, slot = (slot + 1) % size) {
        const uint32_t key = recomp_load32(c, table + slot * 8ULL);
        if (!key) return 0;
        if (key != hash) continue;
        const uint32_t index = recomp_load32(c, table + slot * 8ULL + 4);
        return index < count ? entries + index * stride : 0;
    }
    return 0;
}
/* A write as the game's own setter makes it (f_83765a40 for a bool; the apply of its write commands, f_80bc26c0, the same for
   an int, f_80bc2bb0, and an Enum, f_80bc307c): the value (a bool's byte at +0x16, else +0x1c); unless bit 31 of the entry's
   +0x10 is set, the saved copy beside it (+0x17, +0x20) too and +0x14 cleared; +0xc set; the hash queued in the container's
   change ring (+0x40 the ring, +0x48 its size, +0x4c its start, +0x50 its count; skipped when full, as the game does). The save
   writes the saved copy: the bridge's writes before 22 Nov set the value alone, which a tester saw in memory but never on disk. */
static int oot_gd_commit(Ctx *c, uint64_t box_at, uint64_t stride, uint32_t hash, uint32_t value, int is_byte) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    if (!mgr) return 0;
    const uint64_t box = mgr + box_at, e = oot_gd_entry(c, box, hash, stride);
    if (!e) return 0;
    if (is_byte) recomp_store8(c, e + 0x16, (uint8_t)value);
    else recomp_store32(c, e + 0x1c, value);
    if (!(recomp_load32(c, e + 0x10) & 0x80000000u)) {
        if (is_byte) recomp_store8(c, e + 0x17, (uint8_t)value);
        else recomp_store32(c, e + 0x20, value);
        recomp_store8(c, e + 0x14, 0);
    }
    recomp_store8(c, e + 0xc, 1);
    const uint64_t ring = recomp_load64(c, box + 0x40);
    const int cap = (int)recomp_load32(c, box + 0x48), n = (int)recomp_load32(c, box + 0x50);
    if (ring >= HOS_HEAP_BASE && n >= 0 && n < cap) {
        recomp_store32(c, box + 0x50, (uint32_t)(n + 1));
        int at = (int)recomp_load32(c, box + 0x4c) + n;
        if (at >= cap) at -= cap;
        if (at >= 0 && hos_guest_range(ring + (uint64_t)at * 4, 4)) recomp_store32(c, ring + (uint64_t)at * 4, hash);
    }
    return 1;
}
/* 1 when an entry's saved copy differs from its value (a write the save will not see, as the bridge's before 22 Nov) */
static int oot_gd_unsaved(Ctx *c, uint64_t box_at, uint64_t stride, uint32_t hash, int is_byte) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    const uint64_t e = mgr ? oot_gd_entry(c, mgr + box_at, hash, stride) : 0;
    if (!e || (recomp_load32(c, e + 0x10) & 0x80000000u)) return 0;
    return is_byte ? recomp_load8(c, e + 0x16) != recomp_load8(c, e + 0x17) : recomp_load32(c, e + 0x1c) != recomp_load32(c, e + 0x20);
}
static uint64_t oot_gamedata_kind_addr(Ctx *c, uint32_t hash, uint64_t at, uint64_t stride) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    if (!mgr) return 0;
    const uint64_t e = oot_gd_entry(c, mgr + at, hash, stride);
    return e ? e + 0x1c : 0;
}
static uint64_t oot_gamedata_int_addr(Ctx *c, uint32_t hash) { return oot_gamedata_kind_addr(c, hash, OOT_GD_INTS, 40); }
/* (an Enum flag: its container at +0x248, 56-byte entries, the value at +0x1c the MurMur3 of the value's name: oot_state_tap.c) */
static uint64_t oot_gamedata_enum_addr(Ctx *c, uint32_t hash) { return oot_gamedata_kind_addr(c, hash, OOT_GD_ENUMS, 56); }
/* whether an Enum takes a value: its entry lists them (+0x28 the count, +0x30 the hashes), as the game's apply checks; -1 unknown */
static int oot_enum_takes(Ctx *c, uint32_t hash, uint32_t value) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    const uint64_t e = mgr ? oot_gd_entry(c, mgr + OOT_GD_ENUMS, hash, 56) : 0;
    if (!e) return -1;
    const int n = (int)recomp_load32(c, e + 0x28);
    const uint64_t list = recomp_load64(c, e + 0x30);
    if (n < 1 || n > 4096 || list < HOS_HEAP_BASE || !hos_guest_range(list, (uint64_t)n * 4)) return -1;
    for (int i = 0; i < n; i++)
        if (recomp_load32(c, list + (uint64_t)i * 4) == value) return 1;
    return 0;
}
static int oot_enum_set(Ctx *c, uint32_t hash, uint32_t value) { return oot_gd_commit(c, OOT_GD_ENUMS, 56, hash, value, 0); }
static int oot_int_get(Ctx *c, uint32_t hash, int *value) {
    const uint64_t a = oot_gamedata_int_addr(c, hash);
    if (!a) return 0;
    *value = (int32_t)recomp_load32(c, a);
    return 1;
}
static int oot_int_set(Ctx *c, uint32_t hash, int value) { return oot_gd_commit(c, OOT_GD_INTS, 40, hash, (uint32_t)value, 0); }
/* The value names of two Enums of the game's data list (GameData/GameDataList.Product.110, RawValues, each value the MurMur3 of its
   name, checked against the romfs): PlayerStatus.AssignableItem.Child/.Adult (the X slot) and ...BottleInfo.BottleA..E.BottleItem */
static const char *const oot_assign_names[] = {
    "Empty", "DekuStick", "DekuNut", "Bomb", "Boomerang", "SlingShot", "Hookshot", "Longshot", "Hammer", "GlassTruth", "Bombchu", "DinFire",
    "FaroreWind", "NayruLove", "MagicBean", "BottleA", "BottleB", "BottleC", "BottleD", "FishingRod", "Lure", "KeatonMask", "SkullMask",
    "SpookyMask", "BunnyMask", "TruthMask", "GoronMask", "ZoraMask", "GerudoMask", "HeavyBoot", "HoverBoot", "Bow", "WeirdEgg", "AlarmCucco",
    "ZeldaLetter", "PocketEgg", "PocketCucco", "CojiroCucco", "OddMushroom", "OddPowder", "PoacherSaw", "BrokenSword", "Prescription",
    "EyeballFrog", "EyeDrop", "ClaimCheck", "SheikahWarp", "FireArrow", "IceArrow", "LightArrow", "ScrubBusinessSeed", "BottleE", "Amiibo",
    "SinkLure", "NormalLure"};
static const char *const oot_bottle_names[] = {"Empty", "RedPotion", "GreenPotion", "BluePotion", "BlueFire", "Fish", "Letter", "BigPoe", "Poe", "Bug", "Fairy", "MaxMilk", "HalfMilk"};
static int oot_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}
/* a value by its name (any case) or #hash (8 hex digits, taken as it is) */
static int oot_enum_value(const char *s, const char *const *names, size_t n, uint32_t *out) {
    if (s[0] == '#') {
        char *end = NULL;
        const unsigned long v = strtoul(s + 1, &end, 16);
        if (strlen(s) != 9 || !end || *end) return 0;
        return *out = (uint32_t)v, 1;
    }
    for (size_t i = 0; i < n; i++)
        if (oot_ieq(s, names[i])) return *out = oot_murmur(names[i]), 1;
    return 0;
}
static const char *oot_enum_name(uint32_t h, const char *const *names, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (oot_murmur(names[i]) == h) return names[i];
    return NULL;
}
/* the BottleItem value of a filled bottle's pouch name (Item_Bottle_Milk is MaxMilk); NULL for anything else */
static const char *oot_bottle_content(const char *pouch) {
    if (strncmp(pouch, "Item_Bottle_", 12)) return NULL;
    const char *rest = pouch + 12;
    if (!strcmp(rest, "Milk")) return "MaxMilk";
    for (size_t i = 1; i < sizeof oot_bottle_names / sizeof *oot_bottle_names; i++)
        if (!strcmp(rest, oot_bottle_names[i])) return oot_bottle_names[i];
    return NULL;
}
/* the bottles held (BottleInfo.BottleX.IsValid) and the first of them holding Empty: its slot (0 = A) and its BottleItem's address */
static void oot_bottle_scan(Ctx *c, int *slot, uint64_t *at, int *held, int *empties) {
    const uint32_t empty = oot_murmur("Empty");
    *slot = -1, *at = 0, *held = 0, *empties = 0;
    for (int i = 0; i < 5; i++) {
        char nm[96];
        int valid = 0;
        snprintf(nm, sizeof nm, "PlayerStatus.AssignableItem.BottleInfo.Bottle%c.IsValid", 'A' + i);
        if (!oot_gamedata_bool(c, oot_murmur(nm), &valid) || !valid) continue;
        (*held)++;
        snprintf(nm, sizeof nm, "PlayerStatus.AssignableItem.BottleInfo.Bottle%c.BottleItem", 'A' + i);
        const uint64_t a = oot_gamedata_enum_addr(c, oot_murmur(nm));
        if (!a || recomp_load32(c, a) != empty) continue;
        (*empties)++;
        if (*slot < 0) *slot = i, *at = a;
    }
}
static int oot_int_named_get(Ctx *c, const char *name, int *value) { return oot_int_get(c, oot_murmur(name), value); }
static int oot_int_named_set(Ctx *c, const char *name, int value) { return oot_int_set(c, oot_murmur(name), value); }

static void oot_set_time(Ctx *c, unsigned hour);
static int oot_set_time_secs(Ctx *c, unsigned secs, char *msg, size_t cap);
#define OOT_EXTRA_ACTION 1048576
static struct {
    char verb[16], arg[1400], msg[200];
    int n, ok;
    volatile int phase;   /* 0 idle, 1 asked, 2 done, 3 being filled */
} oot_extra;

/* Counted items: the capacity Int (the game's own, as the randomizer's starting items set it), the bag that raises it, the
   first bag's size */
static const struct { const char *ammo, *bag; uint32_t max; int cap; } oot_ammo[] = {
    {"Item_DekuStick", "Item_StickBag_Small", 0x457616b0u, 10},
    {"Item_DekuNut", "Item_NutBag_Small", 0x735b00f7u, 20},
    {"Item_Bomb", "Item_BombBag_Small", 0xe753508bu, 20},
    {"Item_Arrow_Normal", "Item_Quiver_Small", 0x418db791u, 30},
    {"Item_DekuSeed", "Item_BulletBag_Small", 0xae8cc742u, 30},
};

static void oot_extra_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void oot_extra_say(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(oot_extra.msg, sizeof oot_extra.msg, fmt, a);
    va_end(a);
}
static void oot_spawn_run(Ctx *c, uint64_t actor, uint64_t player, const char *verb, const char *name, int n);
static void oot_enemies_run(Ctx *c, uint64_t link_actor, uint64_t player, int rescan);
static void oot_actors_run(Ctx *c, uint64_t link_actor, const char *arg, int limit);
static void oot_ph_run(Ctx *c, uint64_t link_actor, const char *arg);
static void oot_props_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *filter);
static void oot_actor_edit_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *verb, const char *arg);
static void oot_flag_run(Ctx *c, const char *verb, const char *arg, int n);
static void oot_flags_run(Ctx *c, const char *arg, int n);
static void oot_flag64_run(Ctx *c, const char *verb, const char *arg, int n);
static void oot_save_run(Ctx *c, const char *verb, const char *arg);
static void oot_take_run(Ctx *c, const char *verb, const char *arg, int n);
static void oot_foe_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *verb, const char *arg, int n);
static void oot_cam_run(Ctx *c, uint64_t link_actor, const char *arg);
static void oot_aim_run(Ctx *c, uint64_t link_actor, const char *arg);
static void oot_event_run(Ctx *c);
static void oot_extra_run(Ctx *c, uint64_t player, uint64_t link_actor) {
    const char *v = oot_extra.verb, *arg = oot_extra.arg;
    const int n = oot_extra.n;
    oot_extra.ok = 0;
    if (!strcmp(v, "pouch")) {   /* a pouch content by name (n > 0 adds, n < 0 removes) */
        const int before = oot_pouch_count(c, arg);
        const int r = oot_pouch_change(c, arg, n);
        oot_extra_say("%s %+d (had %d, now %d, event status %d)", arg, n, before, oot_pouch_count(c, arg), r);
        oot_extra.ok = r >= 0;
    } else if (!strcmp(v, "bottlefill")) {   /* arg: the filled bottle's pouch name: the first held empty bottle is filled with it (else a new filled bottle is given) */
        const char *content = oot_bottle_content(arg);
        if (!content) return oot_extra_say("%s: not a bottle content (Item_Bottle_RedPotion, ..._Fairy, ..._Milk ...)", arg);
        int slot = -1, held = 0, empties = 0;
        uint64_t at = 0;
        oot_bottle_scan(c, &slot, &at, &held, &empties);
        if (slot >= 0) {
            const uint32_t before = recomp_load32(c, at);
            char nm[96];
            snprintf(nm, sizeof nm, "PlayerStatus.AssignableItem.BottleInfo.Bottle%c.BottleItem", 'A' + slot);
            oot_enum_set(c, oot_murmur(nm), oot_murmur(content));
            const uint32_t after = recomp_load32(c, at);
            oot_extra.ok = after == oot_murmur(content);
            return oot_extra_say("filled Bottle%c: #%08x (Empty) -> #%08x (%s); %d bottle(s) held, %d empty before; the Items screen shows it after a pause open/close", 'A' + slot,
                                 before, after, content, held, empties);
        }
        const int r = oot_pouch_change(c, arg, 1);
        int held2 = 0, empties2 = 0;
        oot_bottle_scan(c, &slot, &at, &held2, &empties2);
        oot_extra_say("no empty bottle among %d held: a new %s bottle was given (event status %d); bottles now %d", held, content, r, held2);
        oot_extra.ok = r >= 0;
    } else if (!strcmp(v, "equipset") || !strcmp(v, "equipget")) {   /* the assigned item of an age: arg "child"/"adult" (else the current age), then for equipset ":Name" (an Enum value of PlayerStatus.AssignableItem: SlingShot, DekuNut ...; or #hash) */
        char age[16] = "", item[96] = "";
        const char *colon = strchr(arg, ':');
        snprintf(age, sizeof age, "%.*s", colon ? (int)(colon - arg) : (int)strlen(arg), arg);
        if (colon) snprintf(item, sizeof item, "%s", colon + 1);
        int child = 0;
        if (!strcmp(age, "child")) child = 1;
        else if (strcmp(age, "adult")) oot_gamedata_bool(c, 0xcea220d3u, &child);
        const char *slot_name = child ? "PlayerStatus.AssignableItem.Child" : "PlayerStatus.AssignableItem.Adult";
        const uint64_t a = oot_gamedata_enum_addr(c, oot_murmur(slot_name));
        if (!a) return oot_extra_say("%s: not found as an Enum of the game's data", slot_name);
        const uint32_t before = recomp_load32(c, a);
        if (!strcmp(v, "equipset")) {
            uint32_t want = 0;
            if (!item[0]) return oot_extra_say("equipset: age:Name, for example adult:DekuNut (names: SlingShot DekuNut DekuStick Bomb Boomerang Bow ...)");
            if (!oot_enum_value(item, oot_assign_names, sizeof oot_assign_names / sizeof *oot_assign_names, &want))
                return oot_extra_say("equipset: %s is not a value of %s (SlingShot DekuNut DekuStick Bomb Bombchu Boomerang Bow Hookshot Longshot Hammer DinFire FaroreWind NayruLove MagicBean BottleA..BottleE ...; or #hash)", item, slot_name);
            if (oot_enum_takes(c, oot_murmur(slot_name), want) == 0) return oot_extra_say("equipset: the game's list of %s does not hold #%08x", slot_name, want);
            oot_enum_set(c, oot_murmur(slot_name), want);
        }
        const uint32_t after = recomp_load32(c, a);
        const char *b4 = oot_enum_name(before, oot_assign_names, sizeof oot_assign_names / sizeof *oot_assign_names);
        const char *now = oot_enum_name(after, oot_assign_names, sizeof oot_assign_names / sizeof *oot_assign_names);
        oot_extra.ok = 1;
        oot_extra_say("%s #%08x (%s) -> #%08x (%s)%s", slot_name, before, b4 ? b4 : "?", after, now ? now : "not a value of the Enum",
                      strcmp(v, "equipset") ? "" : "; the HUD's X icon shows it after a pause open/close");
    } else if (!strcmp(v, "prepare")) {   /* the capacity of a counted item: its bag, when it is 0 */
        for (unsigned i = 0; i < sizeof oot_ammo / sizeof *oot_ammo; i++) {
            if (strcmp(oot_ammo[i].ammo, arg)) continue;
            int cap = -1;
            if (!oot_int_get(c, oot_ammo[i].max, &cap)) return oot_extra_say("capacity of %s not found", arg);
            oot_extra.ok = 1;
            if (cap > 0) return oot_extra_say("capacity %d already", cap);
            const int r = oot_pouch_change(c, oot_ammo[i].bag, 1);
            int after = -1;
            oot_int_get(c, oot_ammo[i].max, &after);
            if (after <= 0) oot_int_set(c, oot_ammo[i].max, oot_ammo[i].cap);
            oot_extra_say("bag %s added (status %d), capacity was %d after the bag", oot_ammo[i].bag, r, after);
            return;
        }
        oot_extra_say("%s has no bag", arg);
    } else if (!strcmp(v, "magic")) {
        int mx = 0, mp = 0;
        oot_int_named_get(c, "PlayerStatus.MPMax", &mx);
        oot_int_named_get(c, "PlayerStatus.MP", &mp);
        if (!strcmp(arg, "full") && mx > 0) {   /* (no meter yet: the plain case below makes one, as the panel's refill button needs) */
            oot_int_named_set(c, "PlayerStatus.MP", mx);
            oot_extra_say("magic %d -> %d", mp, mx);
        } else if (!strcmp(arg, "set")) {
            if (mx <= 0) return oot_extra_say("no magic meter yet: give Magic first");
            const int to = n < 0 ? 0 : n > mx ? mx : n;
            oot_int_named_set(c, "PlayerStatus.MP", to);
            oot_extra_say("magic %d -> %d (of %d)", mp, to, mx);
        } else {
            const int dbl = !strcmp(arg, "double");
            if (oot_pouch_count(c, "Item_FairyBless_MP") <= 0) oot_pouch_change(c, "Item_FairyBless_MP", 1);
            if (dbl && oot_pouch_count(c, "Item_FairyBless_MPDouble") <= 0) oot_pouch_change(c, "Item_FairyBless_MPDouble", 1);
            const int want = dbl ? 480 : 240;
            if (mx < want) oot_int_named_set(c, "PlayerStatus.MPMax", want), mx = want;
            oot_int_named_set(c, "PlayerStatus.MP", mx);
            oot_extra_say("magic meter %d, magic filled", mx);
        }
        oot_extra.ok = 1;
    } else if (!strcmp(v, "rupees")) {
        int had = 0;
        if (!oot_int_named_get(c, "PlayerStatus.CurrentRupee", &had)) return oot_extra_say("rupees not found");
        oot_int_named_set(c, "PlayerStatus.CurrentRupee", n);
        oot_extra_say("rupees %d -> %d", had, n);
        oot_extra.ok = 1;
    } else if (!strcmp(v, "health") || !strcmp(v, "hearts")) {   /* n in quarter hearts */
        const int max_set = !strcmp(v, "hearts");
        if (max_set) return oot_extra_say("not possible: the player actor owns the maximum and puts it back (a write was seen reverted)");
        int life = 0, mx = 0;
        oot_int_named_get(c, "PlayerStatus.Life", &life);
        oot_int_named_get(c, "PlayerStatus.MaxLife", &mx);
        const int was_max = mx;
        if (max_set) oot_int_named_set(c, "PlayerStatus.MaxLife", n), mx = n;
        const int to = max_set ? n : n > mx ? mx : n;
        oot_int_named_set(c, "PlayerStatus.Life", to);
        const uint64_t holder = player ? recomp_load64(c, player + 7184) : 0;
        if (holder) recomp_store32(c, holder + 8, (uint32_t)to);
        oot_extra_say("life %d/%d -> %d/%d (quarter hearts)", life, was_max, to, mx);
        oot_extra.ok = 1;
    } else if (!strcmp(v, "time")) {
        if (n < 0 || n > 23) return oot_extra_say("hour: 0 to 23");
        oot_extra.ok = oot_set_time_secs(c, (unsigned)n * 3600, oot_extra.msg, sizeof oot_extra.msg);
    } else if (!strcmp(v, "timesecs")) {   /* n: seconds since midnight, 0 to 86399 */
        if (n < 0 || n > 86399) return oot_extra_say("seconds: 0 to 86399");
        oot_extra.ok = oot_set_time_secs(c, (unsigned)n, oot_extra.msg, sizeof oot_extra.msg);
    } else if (!strcmp(v, "spawn") || !strcmp(v, "spawnat") || !strcmp(v, "spawncheck")) oot_spawn_run(c, link_actor, player, v, arg, n);
    else if (!strcmp(v, "enemies")) oot_enemies_run(c, link_actor, player, n);
    else if (!strcmp(v, "actors")) oot_actors_run(c, link_actor, arg, n);
    else if (!strcmp(v, "phsync")) oot_ph_run(c, link_actor, arg);
    else if (!strcmp(v, "props")) oot_props_run(c, link_actor, player, arg);
    else if (!strcmp(v, "linkpose") || !strcmp(v, "actorkill")) oot_actor_edit_run(c, link_actor, player, v, arg);
    else if (!strcmp(v, "flagget") || !strcmp(v, "flagset")) oot_flag_run(c, v, arg, n);
    else if (!strcmp(v, "flaglist")) oot_flags_run(c, arg, n);
    else if (!strcmp(v, "flag64get") || !strcmp(v, "flag64set")) oot_flag64_run(c, v, arg, n);
    else if (!strcmp(v, "savehere") || !strcmp(v, "saveinfo")) oot_save_run(c, v, arg);
    else if (!strcmp(v, "take") || !strcmp(v, "pouchset")) oot_take_run(c, v, arg, n);
    else if (!strcmp(v, "foehurt") || !strcmp(v, "foehp")) oot_foe_run(c, link_actor, player, v, arg, n);
    else if (!strcmp(v, "camera")) oot_cam_run(c, link_actor, arg);
    else if (!strcmp(v, "aim")) oot_aim_run(c, link_actor, arg);
    else if (!strcmp(v, "eventinfo")) oot_event_run(c);
    else oot_extra_say("unknown edit %s", v);
}
/* (one edit at a time: a caller waits up to OOT_EXTRA_QUEUE_MS for the one before it, as the marks worker's polls and a client's
   edits otherwise refused each other) */
#define OOT_EXTRA_QUEUE_MS 4000
int hos_oot_extra(const char *verb, const char *arg, int n, char *msg, size_t cap) {
    const int64_t t0 = hos_now_ns();
    int waited = 0;
    while (!__sync_bool_compare_and_swap(&oot_extra.phase, 0, 3)) {
        waited = (int)((hos_now_ns() - t0) / 1000000);
        if (waited >= OOT_EXTRA_QUEUE_MS) return snprintf(msg, cap, "another edit is waiting (for %d ms)", waited), 0;
        Sleep(1);
    }
    snprintf(oot_extra.verb, sizeof oot_extra.verb, "%s", verb);
    snprintf(oot_extra.arg, sizeof oot_extra.arg, "%s", arg ? arg : "");
    oot_extra.n = n, oot_extra.msg[0] = 0;
    __atomic_store_n(&oot_extra.phase, 1, __ATOMIC_RELEASE);
    for (int expected = 0; !__atomic_compare_exchange_n(&hos_oot_live_action, &expected, OOT_EXTRA_ACTION, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); expected = 0) {
        waited = (int)((hos_now_ns() - t0) / 1000000);
        if (waited >= OOT_EXTRA_QUEUE_MS) {
            __atomic_store_n(&oot_extra.phase, 0, __ATOMIC_RELEASE);
            return snprintf(msg, cap, "another edit is waiting to be taken (for %d ms)", waited), 0;
        }
        Sleep(1);
    }
    for (int i = 0; i < 150; i++) {
        if (__atomic_load_n(&oot_extra.phase, __ATOMIC_ACQUIRE) == 2) {
            const int ok = oot_extra.ok;
            snprintf(msg, cap, "%s", oot_extra.msg);
            __atomic_store_n(&oot_extra.phase, 0, __ATOMIC_RELEASE);
            return ok;
        }
        Sleep(20);
    }
    int ours = OOT_EXTRA_ACTION;
    if (__atomic_compare_exchange_n(&hos_oot_live_action, &ours, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        __atomic_store_n(&oot_extra.phase, 0, __ATOMIC_RELEASE);
        return snprintf(msg, cap, "not taken: it is done at Link's next update, in play"), 0;
    }
    for (int i = 0; i < 100 && __atomic_load_n(&oot_extra.phase, __ATOMIC_ACQUIRE) != 2; i++) Sleep(20);
    snprintf(msg, cap, "%s", oot_extra.msg);
    const int ok = oot_extra.ok;
    __atomic_store_n(&oot_extra.phase, 0, __ATOMIC_RELEASE);
    return ok;
}

/* The world clock's set (the game's own, as the AI node ExecuteWmSetTime makes it). The setter f_834722d0 (main+0x34522d0) is three
   instructions: it loads the time object T = [WorldMgr + 0x510] and tail-calls the game's time change f_80f0e640 (main+0xeee640)
   with (T, seconds, mode 1, days -1). That function only STORES the request: the asked seconds and days at T+0x48 / T+0x4c and
   request bits 0x6 in the flag word at T+8 (read from the code, 23 Nov). The clock itself changes when the time object's own calc
   (main+0x345c020) takes the request, which is why a `time N` reply cannot show the new clock: the reply here says what was stored,
   and `clock` shows what became of it. That calc is the one that also stops the clock (speed 0, pinned) behind the gate in
   docs/dev/reference/control-bridge.md "clock", so with the gate shut a stored request may never be taken (not run: to be calibrated). A set also
   makes the area again and adds a day (seen in a game, 9 Nov). Bounds-checked; nothing is written by us but the call. */
static int oot_set_time_secs(Ctx *c, unsigned secs, char *msg, size_t cap) {
    if (secs >= 86400) return snprintf(msg, cap, "seconds: 0 to 86399"), 0;
    const uint64_t singleton = recomp_load64(c, 0x84c9e898ULL);
    const uint64_t world = singleton >= 0x100000 && hos_guest_range(singleton, 8) ? recomp_load64(c, singleton) : 0;
    const uint64_t t = world >= 0x100000 && hos_guest_range(world + 0x510, 8) ? recomp_load64(c, world + 0x510) : 0;
    A64Fn set_time = a64_lookup(0x834722d0ULL);
    if (!set_time || !t || !hos_guest_range(t, 0x60)) {
        hos_log("cheats: world clock unavailable");
        return snprintf(msg, cap, "the world clock is not there (no save loaded, or a load)"), 0;
    }
    const uint32_t flags0 = recomp_load32(c, t + 8), alt = (flags0 & 0x200) ? 0x50 : 0x20, was = recomp_load32(c, t + alt + 8);
    const Ctx saved = *c;
    c->x[0] = world;
    c->x[1] = secs;
    set_time(c);
    *c = saved;
    const uint32_t flags1 = recomp_load32(c, t + 8), req = recomp_load32(c, t + 0x48), req_days = recomp_load32(c, t + 0x4c);
    hos_log("cheats: requested %02u:%02u:%02u (clock was %02u:%02u:%02u; T+8 0x%x -> 0x%x, request stored %u days %d)", secs / 3600, secs / 60 % 60, secs % 60,
            was / 3600 % 100, was / 60 % 60, was % 60, flags0, flags1, req, (int)req_days);
    return snprintf(msg, cap, "time %02u:%02u:%02u requested (clock was %02u:%02u:%02u; request stored %u, flags 0x%x -> 0x%x): the game applies it at its next clock step, read `clock`",
                    secs / 3600, secs / 60 % 60, secs % 60, was / 3600 % 100, was / 60 % 60, was % 60, req, flags0, flags1), 1;
}
static void oot_set_time(Ctx *c, unsigned hour) {
    char msg[256];
    oot_set_time_secs(c, hour * 3600, msg, sizeof msg);
}

/* Cross-map teleport (build e0f3ccfa). Map changes in this game only run through an event: an entrance actor
   requests the Dm_SY_BancChangeGo event with NextBanc / NextStartPos / BootEventName arguments, the event calls
   GameSystemActor's ReserveBancChange, and the sequence's ChangeBancOnEvent loads the map when the event ends.
   This builds the same event request (see work/oot-teleport-research.md). The menu labels in gpu/vk/vk_menu.cpp
   (teleport_names) follow this table's order. */
typedef struct {
    const char *child_banc, *child_start, *child_boot;
    const char *adult_banc, *adult_start, *adult_boot;
} OotDestination;
static const OotDestination oot_destinations[] = {   /* (generated: work/oot-teleport-tools/write_destinations.py) */
    {"KokiriForest_Child", "LostWoodBridge_FrontOfHyruleField", "Dm_SY_BancChangeArrive",
     "KokiriForest_Adult", "LostWoodBridge_FrontOfHyruleField", "Dm_SY_BancChangeArrive"},   /* Kokiri Forest */
    {"HyruleField_Child", "HyruleField_FrontOfLostWoodBridge", "Dm_SY_BancChangeArrive",
     "HyruleField_Adult", "HyruleField_FrontOfLostWoodBridge", "Dm_SY_BancChangeArrive"},   /* Hyrule Field */
    {"KakarikoVillage_Child", "KakarikoVillage_Entrance", "Dm_SY_BancChangeArrive_KakarikoVillage_01",
     "KakarikoVillage_Adult", "KakarikoVillage_Entrance", "Dm_SY_BancChangeArrive_KakarikoVillage_01"},   /* Kakariko Village */
    {"Market_Child", "Market_Entrance", "Dm_SY_BancChangeArrive_Market_02",
     "Market_Adult", "Market_Entrance", "Dm_SY_BancChangeArrive_Market_02"},   /* Market */
    {"HyruleCastle", "HyruleCastle_Entrance", "Dm_SY_BancChangeArrive_HyruleCastle_01",
     "GanonCastle", "GanonCastleEntrance", "Dm_SY_BancChangeArrive_GanonCastle_01"},   /* Hyrule Castle */
    {"LostWood_Child", "LostWood_FrontOfSacredForestMeadow", "Dm_SY_BancChangeArrive_LostWood",
     "LostWood_Adult", "LostWood_FrontOfSacredForestMeadow", "Dm_SY_BancChangeArrive_LostWood"},   /* Lost Woods */
    {"SacredForestMeadow_Child", "OutsideOfForestTemple", "Dm_SY_BancChangeArrive_SacredForestMeadow_01",
     "SacredForestMeadow_Adult", "OutsideOfForestTemple", "Dm_SY_BancChangeArrive_SacredForestMeadow_01"},   /* Sacred Forest Meadow */
    {"HyruleField_Child", "LakeHylia_FromGerudoValley", "Dm_SY_BancChangeArrive_LakeHylia_02",
     "HyruleField_Adult", "LakeHylia_FromGerudoValley", "Dm_SY_BancChangeArrive_LakeHylia_02"},   /* Lake Hylia */
    {"Graveyard_Child", "GraveYard_KakarikoSide", "Dm_SY_BancChangeArrive_Graveyard_01",
     "Graveyard_Adult", "GraveYard_KakarikoSide", "Dm_SY_BancChangeArrive_Graveyard_01"},   /* Graveyard */
    {"DeathMountainTrail_Child", "MountainTrail_KakarikoSide", "Dm_SY_BancChangeArrive_DeathMountainTrail_01",
     "DeathMountainTrail_Adult", "MountainTrail_KakarikoSide", "Dm_SY_BancChangeArrive_DeathMountainTrail_01"},   /* Death Mountain Trail */
    {"DeathMountainCrater_Child", "Crater_GoronCitySide", "DeathMountainCrater_Arrive",
     "DeathMountainCrater_Adult", "Crater_GoronCitySide", "DeathMountainCrater_Arrive"},   /* Death Mountain Crater */
    {"GoronCity_Child", "GoronCity_MountainTrailSide", "Dm_SY_BancChangeArrive_GoronCity_01",
     "GoronCity_Adult", "GoronCity_MountainTrailSide", "Dm_SY_BancChangeArrive_GoronCity_01"},   /* Goron City */
    {"ZoraRiver_Child", "ZoraRiver_Entrance", "Dm_SY_BancChangeArrive",
     "ZoraRiver_Adult", "ZoraRiver_Entrance", "Dm_SY_BancChangeArrive"},   /* Zora's River */
    {"ZoraDomain_Child", "ZoraDomain_FromZoraRiver", "Dm_SY_BancChangeArrive",
     "ZoraDomain_Adult", "ZoraDomain_FromZoraRiver", "Dm_SY_BancChangeArrive"},   /* Zora's Domain */
    {"ZoraFountain_Child", "ZoraFountain_FromZoraDomain", "Dm_SY_BancChangeArrive",
     "ZoraFountain_Adult", "ZoraFountain_FromZoraDomain", "Dm_SY_BancChangeArrive"},   /* Zora's Fountain */
    {"GerudoValley_Child", "GerudoValley_Entrance", "FromHyruleField_ArriveGerudoValley",
     "GerudoValley_Adult", "GerudoValley_Entrance", "FromHyruleField_ArriveGerudoValley"},   /* Gerudo Valley */
    {NULL, NULL, NULL,
     "GerudoFortress_Adult", "GerudoFortress_FromHountedWasteland", "Dm_SY_BancChangeArrive_GerudoFortress_02"},   /* Gerudo Fortress */
    {"HountedWasteland_Child", "HountedWasteland_FromGerudoFortress", "FromGerudoFortress_ArriveWateland",
     "HountedWasteland_Adult", "HountedWasteland_FromGerudoFortress", "FromGerudoFortress_ArriveWateland"},   /* Haunted Wasteland */
    {"DesertColossus_Child", "DesertColossus_FromHountedWasteland", "Dm_SY_BancChangeArrive_DesertColossus_01",
     "DesertColossus_Adult", "DesertColossus_FromHountedWasteland", "Dm_SY_BancChangeArrive_DesertColossus_01"},   /* Desert Colossus */
    {"InsideTheDekuTree", "Entrance", "Dm_SY_BancChangeArrive_InsideTheDekuTree_01",
     "InsideTheDekuTree", "Entrance", "Dm_SY_BancChangeArrive_InsideTheDekuTree_01"},   /* Inside the Deku Tree */
    {"DodongoCavern", "DodongoCavern_MountainTrailSide", "Dm_SY_BancChangeArrive",
     "DodongoCavern", "DodongoCavern_MountainTrailSide", "Dm_SY_BancChangeArrive"},   /* Dodongo's Cavern */
    {"InsideJabuJabuBelly", "InsideJabuJabuBelly_FromZoraFountain", "Dm_SY_BancChangeArrive",
     "InsideJabuJabuBelly", "InsideJabuJabuBelly_FromZoraFountain", "Dm_SY_BancChangeArrive"},   /* Jabu-Jabu's Belly */
    {"ForestTemple", "ForestTemple", "Dm_SY_BancChangeArrive",
     "ForestTemple", "ForestTemple", "Dm_SY_BancChangeArrive"},   /* Forest Temple */
    {"FireTemple", "FireTemple", "Dm_SY_BancChangeArrive",
     "FireTemple", "FireTemple", "Dm_SY_BancChangeArrive"},   /* Fire Temple */
    {"WaterTemple", "WaterTemple_FromLakeHylia", "SageOfWater_Arrival_WaterTemple",
     "WaterTemple", "WaterTemple_FromLakeHylia", "SageOfWater_Arrival_WaterTemple"},   /* Water Temple */
    {"ShadowTemple", "Entrance", "ShadowTemple_Arrive",
     "ShadowTemple", "Entrance", "ShadowTemple_Arrive"},   /* Shadow Temple */
    {"SpiritTemple", "SpiritTemple_FromRightHand", "Dm_SY_BancChangeArrive",
     "SpiritTemple", "SpiritTemple_FromRightHand", "Dm_SY_BancChangeArrive"},   /* Spirit Temple */
    {"BottomOfTheWell", "Well_KakarikoSide", "Dm_SY_BancChangeArrive",
     "BottomOfTheWell", "Well_KakarikoSide", "Dm_SY_BancChangeArrive"},   /* Bottom of the Well */
    {"IceCavern", "IceCavern_FromZoraFountain", "SageOfWater_Arrival_IceCavern",
     "IceCavern", "IceCavern_FromZoraFountain", "SageOfWater_Arrival_IceCavern"},   /* Ice Cavern */
    {"GerudoTrainingGround", "GerudoTrainingGround_FromGerudoFortress", "FromGerudoFortress_ArriveTrainingGround",
     "GerudoTrainingGround", "GerudoTrainingGround_FromGerudoFortress", "FromGerudoFortress_ArriveTrainingGround"},   /* Gerudo Training Ground */
    {"InsideGanonCastle", "Entrance", "Dm_SY_BancChangeArrive_InsideGanonCastle_01",
     "InsideGanonCastle", "Entrance", "Dm_SY_BancChangeArrive_InsideGanonCastle_01"},   /* Ganon's Castle */
};
#define OOT_AGE_ACTION 999   /* (the Cheats page's Age row) */
#define OOT_TELEPORT_ACTION 1000   /* (pouch edits use 200 to 348) */
#define OOT_GAMEDATA_SLOT 0x84c9e180ULL   /* GameDataMgr, as ReserveBancChange's readers load it */
#define OOT_EVENTMGR_SLOT 0x84c9e090ULL   /* EventMgr, as SeqOneShotRequestEvent loads it */
#define OOT_EVENT_ARG_SIZE 0x1b20ULL      /* EventRequestArg: SeqOneShotRequestEvent reserves this much stack */

static uint64_t oot_singleton(Ctx *c, uint64_t slot) {
    const uint64_t holder = recomp_load64(c, slot);
    return holder ? recomp_load64(c, holder) : 0;
}

/* GameDataMgr getters by MurMur3 name hash: f_8022d9c0 (bool) and f_80cd0ea0 (String64). 1 when found. */
static int oot_gamedata_bool(Ctx *c, uint32_t hash, int *value) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    A64Fn get = a64_lookup(0x8022d9c0ULL);
    if (!mgr || !get) return 0;
    const Ctx saved = *c;
    const uint64_t out = (c->x[31] - 0x40) & ~0xfULL;
    recomp_store64_sp(c, out, 0);
    c->x[31] = out;
    c->x[0] = mgr, c->x[1] = out, c->x[2] = hash;
    get(c);
    const int found = (int)(c->x[0] & 1);
    *value = recomp_load8(c, out) & 1;
    *c = saved;
    return found;
}

static int oot_gamedata_string(Ctx *c, uint32_t hash, char *buf, size_t size) {
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    A64Fn get = a64_lookup(0x80cd0ea0ULL);
    buf[0] = 0;
    if (!mgr || !get) return 0;
    const Ctx saved = *c;
    const uint64_t out = (c->x[31] - 0x40) & ~0xfULL;
    recomp_store64_sp(c, out, 0);
    c->x[31] = out;
    c->x[0] = mgr, c->x[1] = out, c->x[2] = hash;
    get(c);
    const int found = (int)(c->x[0] & 1);
    const uint64_t text = recomp_load64(c, out);
    *c = saved;
    if (!found || !text) return 0;
    for (size_t i = 0; i + 1 < size; i++) {
        buf[i] = (char)recomp_load8(c, text + i);
        buf[i + 1] = 0;
        if (!buf[i]) break;
    }
    return 1;
}

/* One argument of an EventRequestArg: the array of 200-byte entries at arg+8, capacity arg+0, count arg+16.
   Entry: +0 type (1 string pointer, 4 bool), +8 name buffer, +16 its capacity, +152 the value. As
   QueryBancChangeEventRequestArg (f_829df380) fills them. A string value is a pointer the request does not copy. */
static int oot_event_arg(Ctx *c, uint64_t arg, const char *name, uint32_t type, uint64_t value) {
    const uint32_t capacity = recomp_load32(c, arg), count = recomp_load32(c, arg + 16);
    if (count >= capacity) return 0;
    const uint64_t entry = recomp_load64(c, arg + 8) + (uint64_t)count * 200;
    const uint64_t name_buf = recomp_load64(c, entry + 8);
    const uint32_t name_cap = recomp_load32(c, entry + 16);
    const size_t length = strlen(name);
    void *to = name_buf && length + 1 <= name_cap ? hos_guest_range(name_buf, length + 1) : NULL;   /* (longshot) */
    if (!to) return 0;
    memcpy(to, name, length + 1);
    if (type == 4) recomp_store8(c, entry + 152, value & 1);
    else recomp_store64(c, entry + 152, value);
    recomp_store32(c, entry, type);
    recomp_store32(c, arg + 16, count + 1);
    return 1;
}

/* (the Main sequence's "Event" test: an event is playing) */
static int oot_event_playing(Ctx *c) {
    const uint64_t events = oot_singleton(c, OOT_EVENTMGR_SLOT);
    return events && recomp_load64(c, events + 104);
}

static struct {
    int64_t requested_at, check_at;
    unsigned destination;
    const char *why, *banc;   /* (the last call's: why it was not sent, the map it was sent to; the control bridge's reply) */
    uint64_t result;          /* (and the event manager's answer to the request: 0 seen when the map did not change) */
    int resent;               /* (the follow-up sent this request again: not a third time) */
    const char *pending;      /* (the map of the last request sent, which the follow-up checks: a later call that is
                                 refused clears banc, the bridge's reply, and must not cancel this one's retry) */
} teleport;

static int oot_teleport(Ctx *c, uint64_t actor, unsigned index) {
    teleport.why = "no such destination", teleport.banc = NULL;
    if (index >= sizeof oot_destinations / sizeof oot_destinations[0]) return 0;
    const int64_t now = hos_now_ns();
    if (teleport.requested_at && now - teleport.requested_at < 8000000000LL) {
        hos_log("cheats: teleport ignored, a request is still in progress");
        teleport.why = "another teleport is still in progress (one every 8 s)";
        return 0;
    }
    const uint64_t events = oot_singleton(c, OOT_EVENTMGR_SLOT);
    A64Fn make_arg = a64_lookup(0x80d99f10ULL), request = a64_lookup(0x80d9a820ULL);
    A64Fn set_link = a64_lookup(0x802dc440ULL), release_link = a64_lookup(0x8022b6f0ULL);
    if (!events || !make_arg || !request || !set_link || !release_link) {
        hos_log("cheats: teleport unavailable (event manager %#llx)", (unsigned long long)events);
        teleport.why = "the game's event manager is not there yet";
        return 0;
    }
    if (recomp_load64(c, events + 104)) {   /* (the Main sequence's "Event" test: an event is playing) */
        hos_log("cheats: teleport waits until the current event ends");
        teleport.why = "an event is playing (a cutscene, a map change's)";
        return 0;
    }
    int loading = 0, child = 1;
    if (oot_gamedata_bool(c, 0xef2b60c2u, &loading) && loading) {   /* Sequence_IsLoadingBanc */
        hos_log("cheats: teleport ignored while a map loads");
        teleport.why = "a map is loading";
        return 0;
    }
    if (!oot_gamedata_bool(c, 0xcea220d3u, &child)) hos_log("cheats: Sequence_IsChildhood not found, using child maps");
    const OotDestination *d = &oot_destinations[index];
    const char *banc = child ? d->child_banc : d->adult_banc;
    const char *start = child ? d->child_start : d->adult_start;
    const char *boot = child ? d->child_boot : d->adult_boot;
    if (!banc) {
        hos_log("cheats: teleport %u has no %s map", index, child ? "child" : "adult");
        teleport.why = child ? "this destination has no map for the child" : "this destination has no map for the adult";
        return 0;
    }

    /* The event reads its string arguments after this request returns, so they live in memory that stays. */
    static uint64_t strings;
    if (!strings) strings = hos_sys_alloc(512, 16);
    if (!strings) return teleport.why = "out of memory", 0;
    memset(A64_PTR(strings), 0, 512);
    memcpy(A64_PTR(strings), banc, strlen(banc) + 1);
    memcpy(A64_PTR(strings + 128), start, strlen(start) + 1);
    memcpy(A64_PTR(strings + 256), boot, strlen(boot) + 1);

    const char *event_env = getenv("HOS_OOT_TELEPORT_EVENT");
    const char *event = event_env && *event_env ? event_env : "Dm_SY_BancChangeGo";
    const char *starter_env = getenv("HOS_OOT_TELEPORT_STARTER");
    const int with_starter = !(starter_env && !strcmp(starter_env, "0"));

    const Ctx saved = *c;
    const uint64_t arg = (c->x[31] - OOT_EVENT_ARG_SIZE - 0x100) & ~0xfULL;
    c->x[31] = arg;
    c->x[0] = arg;
    make_arg(c);
    int ok = 1;
    {   /* the event's name: arg+6800 points at its buffer, arg+6808 the capacity */
        const uint64_t buf = recomp_load64(c, arg + 6800);
        const uint32_t cap = recomp_load32(c, arg + 6808);
        void *to = buf && strlen(event) + 1 <= cap ? hos_guest_range(buf, strlen(event) + 1) : NULL;   /* (longshot) */
        if (!to) ok = 0;
        else memcpy(to, event, strlen(event) + 1);
    }
    ok = ok && oot_event_arg(c, arg, "NextBanc", 1, strings);
    ok = ok && oot_event_arg(c, arg, "NextStartPos", 1, strings + 128);
    ok = ok && oot_event_arg(c, arg, "BootEventName", 1, strings + 256);
    ok = ok && oot_event_arg(c, arg, "IsCheckAir", 4, 0);
    if (ok && with_starter) {   /* the starter actor (arg+0x1950), as OneShotEventMemberRequestEventByEventName sets it */
        c->x[31] = arg;
        c->x[0] = arg + 0x1950, c->x[1] = actor, c->x[2] = 0;
        set_link(c);
    }
    uint64_t result = 0;
    if (ok) {
        c->x[31] = arg;
        c->x[0] = events, c->x[1] = arg;
        request(c);
        result = c->x[0];
    }
    /* SeqOneShotRequestEvent's cleanup of the arg's two actor links */
    for (unsigned i = 0; i < 2; i++) {
        const uint64_t link = arg + (i ? 0x1950 : 0x1968);
        recomp_store64(c, link, 0x84994b20ULL);
        c->x[31] = arg;
        c->x[0] = link;
        release_link(c);
    }
    *c = saved;
    /* A map-hiding area can leave this saved flag set when a debug teleport skips its exit.
       Only clear it once the event manager takes the request; the destination may hide its own minimap.
       Use the game's Bool setter (mgr, value, hash): it queues the change for the live value AND the save's copy.
       Writing only the live byte restores the HUD until the next load, but saves keep the old hidden value. */
    int hidden = 0;
    if (ok && result && oot_gamedata_bool(c, 0x9a4dd779u, &hidden) && hidden) {
        A64Fn set_bool = a64_lookup(0x806a2b20ULL);
        const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
        if (set_bool && mgr) {
            c->x[0] = mgr, c->x[1] = 0, c->x[2] = 0x9a4dd779u;   /* MapIconDeactivateByAreaActor */
            set_bool(c);
            *c = saved;
            hos_log("cheats: teleport: the area left had hidden the minimap (MapIconDeactivateByAreaActor): restore queued");
        } else {   /* (another game build: say so, a report's log then shows why the minimap stayed away) */
            hos_log("cheats: teleport: the area left had hidden the minimap (MapIconDeactivateByAreaActor): %s not found, left hidden",
                    set_bool ? "the game data manager" : "the game's Bool setter");
        }
    }
    teleport.requested_at = now;
    teleport.check_at = now + 1500000000LL;
    teleport.resent = 0;   /* (a new request: the follow-up may send it once more) */
    teleport.destination = index;
    teleport.pending = ok ? banc : NULL;
    hos_log("cheats: teleport %s to %s at %s (boot %s, event %s, starter %d): request %s, result %#llx",
            child ? "child" : "adult", banc, start, boot, event, with_starter, ok ? "sent" : "not built",
            (unsigned long long)result);
    teleport.result = result;
    if (ok) teleport.banc = banc;
    else teleport.why = "the game's event request could not be built";
    return ok;   /* (sent; the request's own result is only logged) */
}

/* Writes a GameData bool as the game's setter does (oot_gd_commit): GameDataMgr+32 is the (hash, index) table (+44 its size), the
   bools are 24-byte entries at GameDataMgr+24 (+16 their count) with the value at +22 (the saved copy at +23), as f_8022d9c0 reads
   them. 1 when found. */
static int oot_gamedata_set_bool(Ctx *c, uint32_t hash, int value) {
    return oot_gd_commit(c, OOT_GD_BOOLS, 24, hash, value ? 1 : 0, 1);
}

/* Age toggle: flips Sequence_IsChildhood (what the Temple of Time event sets) and reloads the current map, or the
   Market when this map is not in oot_destinations, through the teleport so the other age's map and Link load. 1: the map
   change was sent (teleport.banc its map); 0: not, teleport.why says why (the control bridge's reply) */
static int oot_toggle_age(Ctx *c, uint64_t actor) {
    int child = 1;
    if (!oot_gamedata_bool(c, 0xcea220d3u, &child)) {
        hos_log("cheats: age toggle: Sequence_IsChildhood not found");
        teleport.why = "Link's age is not in the game's data (Sequence_IsChildhood not found)", teleport.banc = NULL;
        return 0;
    }
    char current[80];
    oot_gamedata_string(c, 0x1d6189dau, current, sizeof current);   /* Sequence_CurrentBanc */
    unsigned target = 3;   /* Market (the Temple of Time is in it) */
    for (unsigned i = 0; i < sizeof oot_destinations / sizeof oot_destinations[0]; i++) {
        const OotDestination *d = &oot_destinations[i];
        const char *other = child ? d->adult_banc : d->child_banc;
        if (other && ((d->child_banc && !strcmp(d->child_banc, current)) || (d->adult_banc && !strcmp(d->adult_banc, current)))) {
            target = i;
            break;
        }
    }
    if (!oot_gamedata_set_bool(c, 0xcea220d3u, !child)) {
        hos_log("cheats: age toggle: could not write Sequence_IsChildhood");
        teleport.why = "Link's age could not be written (Sequence_IsChildhood)", teleport.banc = NULL;
        return 0;
    }
    hos_log("cheats: age toggle: %s -> %s, reloading via destination %u (current map \"%s\")",
            child ? "child" : "adult", child ? "adult" : "child", target, current);
    if (!oot_teleport(c, actor, target)) {
        oot_gamedata_set_bool(c, 0xcea220d3u, child);
        hos_log("cheats: age toggle undone, the map change was not requested");
        return 0;
    }
    return 1;
}

static void oot_teleport_followup(Ctx *c, uint64_t actor) {
    if (!teleport.check_at || hos_now_ns() < teleport.check_at) return;
    teleport.check_at = 0;
    char next[80] = "", current[80] = "";
    oot_gamedata_string(c, 0xee27bf71u, next, sizeof next);     /* Sequence_ReservedNextBanc */
    oot_gamedata_string(c, 0x1d6189dau, current, sizeof current);   /* Sequence_CurrentBanc */
    const uint64_t events = oot_singleton(c, OOT_EVENTMGR_SLOT);
    const int playing = events && recomp_load64(c, events + 104) ? 1 : 0;
    int loading = 0;
    oot_gamedata_bool(c, 0xef2b60c2u, &loading);   /* Sequence_IsLoadingBanc */
    hos_log("cheats: teleport check: reserved \"%s\", current \"%s\", event playing %d", next, current, playing);
    /* (dropped by the game, as a request a few frames after a save has loaded is: sent once more, the 8 s guard aside, so
       the control bridge's wait for the map sees it arrive. oot_teleport_check.h) */
    if (oot_teleport_dropped(next, current, teleport.pending, playing, loading, teleport.result, teleport.resent)) {
        hos_log("cheats: teleport to %s dropped by the game (answered 0, nothing reserved, no event): sending it again",
                teleport.pending);
        teleport.requested_at = 0;
        const int sent = oot_teleport(c, actor, teleport.destination);
        teleport.resent = 1;   /* (oot_teleport set it for a new request: this one is the same) */
        if (!sent) hos_log("cheats: teleport to %s: not sent again: %s", teleport.pending, teleport.why);
    }
}

/* (longshot) the control bridge (host/control.c): the map the game is in (Sequence_CurrentBanc), read on the game's thread
   with the player's update every 250 ms and kept for the bridge's thread; the last one known (it stays through loads and
   menus, where Link is not updated). And the debug teleport by destination, as the Cheats page asks for it: taken at the
   next update of the player, in play, and what came of it (sent, or refused and why) kept for the bridge's reply */
static SRWLOCK oot_map_lock = SRWLOCK_INIT;
static char oot_map[80];
static int oot_flags = -1;   /* (1 an event playing, 2 a map loading, 4 the child; -1 not read yet) */
/* (with the map, for the Discord status: Link's life and its most in quarter hearts, his rupees, his Gold Skulltula
   tokens, his pieces of heart; -1 not known) */
static int oot_stats[5] = {-1, -1, -1, -1, -1};
int hos_oot_gamedata_int(uint32_t hash, int64_t *v);   /* (host/oot_state_tap.c) */
static void oot_map_refresh(Ctx *c, int64_t now) {
    static int64_t next;
    if (now < next) return;
    next = now + 250000000LL;
    char map[80];
    if (!oot_gamedata_string(c, 0x1d6189dau, map, sizeof map) || !map[0]) return;   /* Sequence_CurrentBanc */
    int loading = 0, child = 1;
    oot_gamedata_bool(c, 0xef2b60c2u, &loading);   /* Sequence_IsLoadingBanc */
    oot_gamedata_bool(c, 0xcea220d3u, &child);     /* Sequence_IsChildhood */
    const uint64_t events = oot_singleton(c, OOT_EVENTMGR_SLOT);
    const int flags = (events && recomp_load64(c, events + 104) ? 1 : 0) | (loading ? 2 : 0) | (child ? 4 : 0);
    int stats[5] = {-1, -1, -1, -1, -1};
    static const uint32_t hashes[3] = {0x31ab5580u, 0xfbe01da1u, 0xa77921d7u};   /* PlayerStatus.Life, .MaxLife, .CurrentRupee */
    for (int i = 0; i < 3; i++) {
        int64_t v;
        if (hos_oot_gamedata_int(hashes[i], &v) && v >= 0 && v < 100000) stats[i] = (int)v;
    }
    /* (the Gold Skulltula tokens, as the Cheats page counts them, -1 none: a call into the game, so every 2 s, not 250 ms; the
       Discord status changes at most every 15 s) */
    static int tokens = -1, pieces = -1;
    static unsigned refreshes;
    if (refreshes++ % 8 == 0) {
        tokens = oot_pouch_count(c, "Item_Token_Gold");
        /* (the pieces of heart he found: from those he holds, 0-3, Pouch_Heart_Piece's pouch content by its actor name,
           his most life and the boss containers he took; -1 until host/oot_heart_containers.c has their ids) */
        pieces = heart_pieces_total(stats[1], hos_oot_heart_containers_taken(), oot_pouch_count(c, "Obj_Heart_Piece"));
    }
    stats[3] = tokens, stats[4] = pieces;
    AcquireSRWLockExclusive(&oot_map_lock);
    memcpy(oot_map, map, sizeof oot_map);
    oot_flags = flags;
    memcpy(oot_stats, stats, sizeof oot_stats);
    ReleaseSRWLockExclusive(&oot_map_lock);
}
/* (with the map, host/discord_rpc.c) Link's life and its most in quarter hearts, his rupees, Gold Skulltula tokens and pieces
   of heart, each -1 when not known; 0 before any */
int hos_oot_stats(int *life, int *max_life, int *rupees, int *tokens, int *pieces) {
    AcquireSRWLockShared(&oot_map_lock);
    const int have = oot_flags >= 0;
    *life = oot_stats[0], *max_life = oot_stats[1], *rupees = oot_stats[2], *tokens = oot_stats[3], *pieces = oot_stats[4];
    ReleaseSRWLockShared(&oot_map_lock);
    return have;
}
/* (with the map) whether an event (a cutscene, a map change's) is playing, a map is loading, Link is the child: 0 before any */
int hos_oot_state(int *event, int *loading, int *child) {
    AcquireSRWLockShared(&oot_map_lock);
    const int f = oot_flags;
    ReleaseSRWLockShared(&oot_map_lock);
    if (f < 0) return 0;
    *event = f & 1, *loading = (f >> 1) & 1, *child = (f >> 2) & 1;
    return 1;
}
int hos_oot_current_map(char *out, size_t cap) {
    AcquireSRWLockShared(&oot_map_lock);
    const int have = oot_map[0] != 0;
    if (have) snprintf(out, cap, "%s", oot_map);
    ReleaseSRWLockShared(&oot_map_lock);
    return have;
}
int hos_oot_destination(int index, const char **child, const char **adult) {
    if (index < 0 || index >= (int)(sizeof oot_destinations / sizeof oot_destinations[0])) return 0;
    *child = oot_destinations[index].child_banc, *adult = oot_destinations[index].adult_banc;
    return 1;
}
/* The bridge's teleport: asked on its thread, taken at the player's next update (oot_bridge_teleport_take), and what came
   of it kept for the bridge, by ticket. A later ask replaces one not taken yet. (oot_map_lock) */
#define OOT_BRIDGE_AGE 0x10000   /* (oot_bridge_tp.asked: the age switch to the child, | 1 to the adult; not a destination) */
#define OOT_BRIDGE_WARP 0x20000   /* (oot_bridge_tp.asked: a warp to oot_bridge_tp.warp) */
static struct {
    float warp[3];   /* the warp asked for, in metres */
    int asked;    /* the destination + 1 waiting to be taken, OOT_BRIDGE_AGE | adult the age switch; 0 none */
    int ticket;   /* the last ask's */
    int taking;   /* the ticket taken by the player's update and not done yet (it is not replaced meanwhile) */
    int done_ticket, result, accepted;   /* the last one taken: 1 sent, -1 refused, 2 (the age switch) Link was that age
                                            already; accepted: the event manager's answer */
    char why[96], map[80];
} oot_bridge_tp;
int hos_oot_teleport_ask(int index) {
    if (index < 0 || index >= (int)(sizeof oot_destinations / sizeof oot_destinations[0])) return 0;
    AcquireSRWLockExclusive(&oot_map_lock);
    const int ticket = ++oot_bridge_tp.ticket;
    __atomic_store_n(&oot_bridge_tp.asked, index + 1, __ATOMIC_RELAXED);   /* (read without the lock first: take) */
    ReleaseSRWLockExclusive(&oot_map_lock);
    return ticket;
}
#define OOT_BRIDGE_TPAGE 0x40000   /* (| index + 1 | 0x80000 for the adult: a teleport to a destination's map of that age, the age flipped first) */
int hos_oot_teleport_age_ask(int index, int adult) {
    if (index < 0 || index >= (int)(sizeof oot_destinations / sizeof oot_destinations[0])) return 0;
    AcquireSRWLockExclusive(&oot_map_lock);
    const int ticket = ++oot_bridge_tp.ticket;
    __atomic_store_n(&oot_bridge_tp.asked, (index + 1) | OOT_BRIDGE_TPAGE | (adult ? 0x80000 : 0), __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&oot_map_lock);
    return ticket;
}
/* The bridge's age switch to the adult (1) or the child (0): the Debug tab's Switch age (oot_toggle_age), asked and taken as
   a teleport is, with the same tickets, result and cancel. The age wanted goes with it and is checked when it is taken (the
   bridge's sample of Link's age can be old): already that age, nothing is done (result 2) */
int hos_oot_age_ask(int adult) {
    AcquireSRWLockExclusive(&oot_map_lock);
    const int ticket = ++oot_bridge_tp.ticket;
    __atomic_store_n(&oot_bridge_tp.asked, OOT_BRIDGE_AGE | (adult ? 1 : 0), __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&oot_map_lock);
    return ticket;
}
/* The bridge's warp to x y z: asked and taken as a teleport is (same tickets, result and cancel); done with the same call as
   the cheat's return to the mark, at the player's next update, unless an event plays or a map loads */
int hos_oot_warp_ask(float x, float y, float z) {
    AcquireSRWLockExclusive(&oot_map_lock);
    const int ticket = ++oot_bridge_tp.ticket;
    oot_bridge_tp.warp[0] = x, oot_bridge_tp.warp[1] = y, oot_bridge_tp.warp[2] = z;
    __atomic_store_n(&oot_bridge_tp.asked, OOT_BRIDGE_WARP, __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&oot_map_lock);
    return ticket;
}
/* (longshot) The bridge's items and give: the Inventory page's own edit actions (oot_inventory_edit) put in the live action
   slot, taken at the player's next update. List: label, content name, kind (1 a quantity), and the count last read (-1 not
   known: no save loaded). Give: 1 sent, 2 a thing Link has already (nothing done), 0 refused (why) */
int hos_oot_item_list(int index, const char **label, const char **name, int *kind, int *have) {
    if (index < 0 || (unsigned)index >= OOT_ITEM_COUNT) return 0;
    *label = oot_item_labels[index], *name = oot_item_names[index], *kind = oot_item_kinds[index];
    *have = oot_item_seen[index] - 1;
    return 1;
}
int hos_oot_give(int index, int count, char *why, size_t cap) {
    if (index < 0 || (unsigned)index >= OOT_ITEM_COUNT) return snprintf(why, cap, "no such item"), 0;
    const int have = oot_item_seen[index] - 1;
    if (have < 0) return snprintf(why, cap, "the inventory is not read: no save is loaded (not in play)"), 0;
    int op = 200;
    if (oot_item_kinds[index]) {
        if (count < 1 || count > 63) return snprintf(why, cap, "count: 1 to 63"), 0;
        op = 64 + count;
    } else if (have > 0) return 2;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&hos_oot_live_action, &expected, OOT_CHEAT_ITEM_ACTION + index * 256 + op, 0,
                                     __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return snprintf(why, cap, "another edit is waiting to be taken"), 0;
    return 1;
}
/* 1 sent (map: the map it goes to; accepted: whether the game's event manager took the request), -1 refused (why: the
   reason), 2 (the age switch) Link was that age already, nothing done, 0 not taken yet (or being taken), -2 replaced by a
   later ask or cancelled */
int hos_oot_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted) {
    AcquireSRWLockShared(&oot_map_lock);
    int r = -2;
    if (oot_bridge_tp.done_ticket == ticket) {
        r = oot_bridge_tp.result, *accepted = oot_bridge_tp.accepted;
        snprintf(why, why_cap, "%s", oot_bridge_tp.why);
        snprintf(map, map_cap, "%s", oot_bridge_tp.map);
    } else if (oot_bridge_tp.taking == ticket || (oot_bridge_tp.ticket == ticket && oot_bridge_tp.asked)) r = 0;
    ReleaseSRWLockShared(&oot_map_lock);
    return r;
}
void hos_oot_teleport_cancel(int ticket) {   /* (the bridge gave up waiting: not taken later behind its back) */
    AcquireSRWLockExclusive(&oot_map_lock);
    if (oot_bridge_tp.ticket == ticket) __atomic_store_n(&oot_bridge_tp.asked, 0, __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&oot_map_lock);
}
static int oot_bridge_teleport_take(int *ticket, float warp[3]) {   /* (the player's update) the destination + 1 asked for, or 0 */
    if (!__atomic_load_n(&oot_bridge_tp.asked, __ATOMIC_RELAXED)) return 0;
    AcquireSRWLockExclusive(&oot_map_lock);
    const int asked = oot_bridge_tp.asked;
    memcpy(warp, oot_bridge_tp.warp, sizeof oot_bridge_tp.warp);
    *ticket = oot_bridge_tp.ticket;
    if (asked) oot_bridge_tp.taking = *ticket;   /* (still "not taken yet" to the bridge until done) */
    __atomic_store_n(&oot_bridge_tp.asked, 0, __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&oot_map_lock);
    return asked;
}
static void oot_bridge_teleport_done(int ticket, int sent) {   /* sent: 1, 0 refused (teleport.why), 2 already that age */
    AcquireSRWLockExclusive(&oot_map_lock);
    if (sent == 2) {
        oot_bridge_tp.done_ticket = ticket, oot_bridge_tp.result = 2, oot_bridge_tp.taking = 0, oot_bridge_tp.accepted = 0;
        oot_bridge_tp.why[0] = oot_bridge_tp.map[0] = 0;
        ReleaseSRWLockExclusive(&oot_map_lock);
        return;
    }
    oot_bridge_tp.done_ticket = ticket, oot_bridge_tp.result = sent ? 1 : -1, oot_bridge_tp.taking = 0;
    oot_bridge_tp.accepted = sent && teleport.result != 0;
    snprintf(oot_bridge_tp.why, sizeof oot_bridge_tp.why, "%s", sent || !teleport.why ? "" : teleport.why);
    snprintf(oot_bridge_tp.map, sizeof oot_bridge_tp.map, "%s", sent && teleport.banc ? teleport.banc : "");
    ReleaseSRWLockExclusive(&oot_map_lock);
}

static uint64_t oot_gameplay_camera(Ctx *c) {
    const uint64_t singleton = recomp_load64(c, 0x84ca6bc0ULL);
    const uint64_t manager = singleton ? recomp_load64(c, singleton) : 0;
    const uint64_t cameras = manager && recomp_load32(c, manager + 32) ? recomp_load64(c, manager + 40) : 0;
    return cameras ? recomp_load64(c, cameras) : 0;
}

static uint64_t oot_gameplay_view(Ctx *c) {
    const uint64_t camera = oot_gameplay_camera(c);
    return camera ? recomp_load64(c, camera + 120) : 0;
}

static float oot_load_float(Ctx *c, uint64_t addr) {
    const uint32_t bits = recomp_load32(c, addr);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static double oot_load_double(Ctx *c, uint64_t addr) {
    const uint64_t bits = recomp_load64(c, addr);
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

/* The nearest float that is no further from 0 than the double (the float nearest to pi is above it, and the relay refuses
   an angle above pi) */
static float oot_float_within(double v) {
    const float f = (float)v;
    return fabs((double)f) > fabs(v) ? nextafterf(f, 0.0f) : f;
}

/* The gameplay camera's yaw and pitch in radians, from its view's eye (+96) and target (+120) as the control bridge's camera
   is (oot_state_tap.c state_camera): yaw 0 toward +z and pi/2 toward +x, in [-pi, pi]; pitch 0 level, positive looking up,
   in [-pi/2, pi/2]: the range the relay takes (one sample outside it and it refuses the whole summary). Not the fields at
   +0x1a4 and +0x18c of this view: they read 0.0 all through a game (the angles the mouse turns are on the player's own
   camera object, another one, whose address changes). 0 when the view has no direction (looking straight up or down, the
   eye on the target) or a value no place has (a stray read) */
static int oot_camera_angles(Ctx *c, uint64_t view, float *yaw, float *pitch) {
    double eye[3], target[3];
    for (int i = 0; i < 3; i++)
        eye[i] = oot_load_double(c, view + 96 + (uint64_t)i * 8), target[i] = oot_load_double(c, view + 120 + (uint64_t)i * 8);
    const double x = target[0] - eye[0], y = target[1] - eye[1], z = target[2] - eye[2];
    if (!isfinite(x) || !isfinite(y) || !isfinite(z) || !(x * x + z * z > 1e-9)) return 0;
    *yaw = oot_float_within(atan2(x, z)), *pitch = oot_float_within(atan2(y, hypot(x, z)));
    return 1;
}

/* The opt-in performance sample's latest Link position and gameplay camera angles. No game memory is read while unticked,
   and at most every PERF_POSE_EVERY_NS while ticked (the samples take it once a second: not a lock and the camera's
   pointers at every update). Camera zero's view is the gameplay one only while it is that type, as the flight and the free
   camera check: in a cutscene it can be another object, whose floats mean nothing; and while an event plays there is no
   pose at all (the flight and the field of view stop for one as well: the event's camera keeps its authored angle, and
   Link is updated all through it). A value no place or view has (a stray read) is no pose either */
static void oot_perf_pose(Ctx *c, uint64_t actor) {
    if (!InterlockedCompareExchange(&perf_pose_enabled, 0, 0)) return;
    static int64_t last;   /* (Link's update's, which holds cheats_lock) */
    const int64_t now = hos_now_ns();
    if (now - last < PERF_POSE_EVERY_NS) return;
    last = now;
    const uint64_t view = oot_gameplay_view(c);
    float pose[5];
    if (oot_event_playing(c) || !view || recomp_load64(c, view) != 0x84c18a88ULL || !oot_camera_angles(c, view, &pose[3], &pose[4])) {
        perf_pose_clear();
        return;
    }
    for (int i = 0; i < 3; i++) {
        pose[i] = oot_load_float(c, actor + 796 + (uint64_t)i * 4);
        if (!isfinite(pose[i]) || fabsf(pose[i]) > 1e6f) {
            perf_pose_clear();
            return;
        }
    }
    AcquireSRWLockExclusive(&perf_pose_lock);
    memcpy(perf_pose_now, pose, sizeof pose);
    perf_pose_valid = 1, perf_pose_ns = now;
    ReleaseSRWLockExclusive(&perf_pose_lock);
}

static _Thread_local uint64_t flight_transform_controller;
static _Thread_local uint64_t flight_pose_actor;
static _Thread_local float flight_transform_yaw;
static int64_t flight_player_seen;

/* Link's controller (vtable 0x84c54f10, the one OneShotPhysicsCctChangePosition moves) from his components, 0 when the chain
   is not there */
static uint64_t oot_player_controller(Ctx *c, uint64_t components) {
    const unsigned offsets[] = {80, 32, 16, 8};
    uint64_t controller = components;
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        controller = recomp_load64(c, controller + offsets[i]);
        if (!controller) return 0;
    }
    return recomp_load64(c, controller) == 0x84c54f10ULL ? controller : 0;
}

/* Movement speed (the Debug tab's row, HOS_OPT_CHEAT_SPEED in percent): Link's controller and the percent for
   hos_oot_cct_speed, which scales the forward speed the game sets on it. (The controller's speed rate beside it, +476, is no
   use: the game sets it again before each step.) */
static void oot_player_speed(Ctx *c, uint64_t components) {
    int rx_option(int id, int otherwise);
    static int logged = 100;
    int percent = rx_option(HOS_OPT_CHEAT_SPEED, 100);
    if (percent < 100 || percent > 400) percent = 100;
    __atomic_store_n(&oot_speed_controller, percent > 100 ? oot_player_controller(c, components) : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&oot_speed_percent, percent, __ATOMIC_RELAXED);
    if (percent != logged) hos_log("cheats: movement speed %d%%", percent);
    logged = percent;
}

/* Whether the game moved Link since the flight last placed him: he is more than 2 units (the flight moves him 4 a second)
   from where it holds him. A respawn after a fall or a warp keeps his actor, so the flight took him straight back to
   where it had him, over the same drop: he fell, respawned and fell again until the flight was switched off. It starts
   again from where the game put him instead. */
static int oot_flight_moved_away(Ctx *c, uint64_t actor, const float held[3]) {
    float apart = 0;
    for (unsigned i = 0; i < 3; i++) {
        const float d = oot_load_float(c, actor + 796 + i * 4) - held[i];
        apart += d * d;
    }
    return apart > 2.0f * 2.0f;
}

/* (longshot) The debug overlay (bridge command `debug on`, host/control.c): Link's map, position and life, magic and rupees, and
   the enemies within 25 metres, nearest first, with their distance. Read-only. An actor's logic object (vtable 0x84b6c460, its
   resource record's name at +88, as hos_oot_is_player reads it) points at the actor with the position (+0x18, vtable 0x84b45e18,
   the position at +0x31c). The logic objects are found by looking for that vtable in the heap round Link's own (rescanned every
   two seconds, each one looked at again four times a second). That object is the actor's life component: the AI node
   QueryLifeGetLifeByActor (name string 0x83e2ec66, its update f_82a687a0) takes the actor's component table (+0x270), its life
   component (+0x2b8, f_82c4f660), casts it to the class of vtable 0x84b6c460 (f_82d2c210; the vtable's first function f_82e680d0
   accepts its own type as it is) and reads the life through the pointer at +0x1c10 and the maximum through the one at +0x1c18,
   each at +8 (f_82d2bcc0, f_82d2bcf0), as the player's own life write does (nx2/oot_patches.py patch_life). */
extern volatile int hos_control_debug_enabled;
void hos_control_debug_set(const char *text);
/* (the debug radar, host/control_radar.inc: Link's map, place and heading (actor +816, +840, as linkpose reads them) on each of his
   updates while the overlay is on, and the live enemies within OOT_RADAR_REACH of him (not those whose life reads 0) at each refresh) */
void hos_control_radar_live(const char *map, const float link[3], float fx, float fz, const float (*foe)[3], int nfoe);
#define OOT_RADAR_LIVE 64
#define OOT_RADAR_REACH 80.0f

#define OOT_DBG_VTABLE 0x84b6c460ULL
#define OOT_DBG_MAX 64
static int oot_dbg_name(Ctx *c, uint64_t obj, char *out, size_t cap) {
    const uint64_t res = recomp_load64(c, obj + 16);
    if (res < HOS_HEAP_BASE) return 0;
    const void *p = hos_guest_range(res + 88, 40);
    if (!p) return 0;
    size_t n = 0;
    for (; n + 1 < cap && n < 40; n++) {
        const char ch = ((const char *)p)[n];
        if (!ch) break;
        if ((unsigned char)ch < 32 || (unsigned char)ch > 126) return 0;
        out[n] = ch;
    }
    out[n] = 0;
    return n > 0;
}
static int oot_dbg_life_field(Ctx *c, uint64_t obj, unsigned at, int *out) {
    const uint64_t rec = recomp_load64(c, obj + at);
    if (rec < HOS_HEAP_BASE || !hos_guest_range(rec, 16)) return 0;
    *out = (int)recomp_load32(c, rec + 8);
    return 1;
}
static int oot_dbg_life(Ctx *c, uint64_t obj, int *cur, int *max) {
    if (!hos_guest_range(obj, 0x1c20) || recomp_load64(c, obj) != OOT_DBG_VTABLE) return 0;
    if (!oot_dbg_life_field(c, obj, 0x1c10, cur) || !oot_dbg_life_field(c, obj, 0x1c18, max)) return 0;
    return *max > 0 && *max < 1000000 && *cur >= 0 && *cur <= *max;
}
static void oot_debug_overlay(Ctx *c, uint64_t link_actor, uint64_t player, int64_t now) {
    static int64_t next, next_scan;
    static uint64_t found[OOT_DBG_MAX * 4];
    static int nfound;
    static int was_on;
    const int on = __atomic_load_n(&hos_control_debug_enabled, __ATOMIC_RELAXED);
    if (!on) {
        if (was_on) hos_control_debug_set("");
        was_on = 0;
        return;
    }
    was_on = 1;
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    static char radar_map[80];   /* (the debug radar, host/control_radar.inc: Link each update, the map and the enemies at each refresh) */
    if (now < next) return hos_control_radar_live(radar_map, lp, oot_load_float(c, link_actor + 816), oot_load_float(c, link_actor + 840), NULL, -1);
    next = now + 250000000LL;
    float radar_foe[OOT_RADAR_LIVE][3];
    int radar_n = 0;
    int rescanned = 0;
    {   /* (the heap round Link's: 64 MB below to 192 MB above, in slices of 32 MB, one a refresh; the enemies of a map lie far above him) */
        static uint64_t cursor, lo, stage[OOT_DBG_MAX * 4];
        static int nstage;
        if (player >= HOS_HEAP_BASE) {
            if (!cursor) lo = player > HOS_HEAP_BASE + 0x4000000 ? player - 0x4000000 : HOS_HEAP_BASE, nstage = 0;
            const uint64_t from = lo + cursor, len = 0x2000000;
            for (uint64_t off = 0; off < len; off += 0x100000) {
                const uint64_t *p = (const uint64_t *)hos_guest_range(from + off, 0x100000);
                if (!p) continue;
                for (size_t k = 0; k < 0x100000 / 8 && nstage < OOT_DBG_MAX * 4; k++)
                    if (p[k] == OOT_DBG_VTABLE) stage[nstage++] = from + off + k * 8;
            }
            cursor += len;
            if (cursor >= 0x10000000) {
                cursor = 0;
                memcpy(found, stage, sizeof(uint64_t) * (size_t)nstage);
                nfound = nstage;
                rescanned = 1;
            }
        }
    }
    (void)next_scan;
    struct { float d; int cur, max, ok; char name[48]; } foe[OOT_DBG_MAX * 4];
    int nn = 0, nenemy = 0;
    const int log_all = rescanned;
    for (int i = 0; i < nfound; i++) {
        const uint64_t obj = found[i];
        char name[48];
        if (recomp_load64(c, obj) != OOT_DBG_VTABLE || !oot_dbg_name(c, obj, name, sizeof name)) continue;
        if (log_all) {
            const uint64_t la = recomp_load64(c, obj + 24);
            if (la >= HOS_HEAP_BASE && recomp_load64(c, la) == 0x84b45e18ULL) {
                float q2 = 0;
                for (unsigned k = 0; k < 3; k++) {
                    const float v = oot_load_float(c, la + 796 + k * 4);
                    q2 += (v - lp[k]) * (v - lp[k]);
                }
                if (q2 <= 1600.0f) {
                    int cur = -1, max = -1;
                    const int ok = oot_dbg_life(c, obj, &cur, &max);
                    const uint64_t table = recomp_load64(c, la + 0x270);
                    const int linked = table >= HOS_HEAP_BASE && recomp_load64(c, table + 0x2b8) == obj;
                    hos_log("debug: actor %s at %.1f m (obj %#llx) life %d/%d%s%s", name, sqrtf(q2), (unsigned long long)obj, cur, max,
                            ok ? "" : " (not read)", linked ? "" : " (not the actor's life component)");
                }
            }
        }
        if (strncmp(name, "Enemy_", 6)) continue;
        nenemy++;
        const uint64_t actor = recomp_load64(c, obj + 24);
        if (actor < HOS_HEAP_BASE || recomp_load64(c, actor) != 0x84b45e18ULL) continue;
        float d2 = 0;
        int ok = 1;
        for (unsigned k = 0; k < 3; k++) {
            const float v = oot_load_float(c, actor + 796 + k * 4);
            if (!isfinite(v)) ok = 0;
            d2 += (v - lp[k]) * (v - lp[k]);
        }
        if (!ok || d2 > OOT_RADAR_REACH * OOT_RADAR_REACH) continue;
        int rcur = -1, rmax = -1;
        const int rok = oot_dbg_life(c, obj, &rcur, &rmax);
        if (radar_n < OOT_RADAR_LIVE && (!rok || rcur > 0)) {
            for (unsigned k = 0; k < 3; k++) radar_foe[radar_n][k] = oot_load_float(c, actor + 796 + k * 4);
            radar_n++;
        }
        if (d2 > 625.0f) continue;
        foe[nn].d = sqrtf(d2);
        foe[nn].ok = rok, foe[nn].cur = rcur, foe[nn].max = rmax;
        snprintf(foe[nn].name, sizeof foe[nn].name, "%s", name + 6);
        nn++;
    }
    for (int i = 1; i < nn; i++)
        for (int j = i; j > 0 && foe[j].d < foe[j - 1].d; j--) {
            const typeof(foe[0]) t = foe[j];
            foe[j] = foe[j - 1];
            foe[j - 1] = t;
        }
    char map[80] = "?", text[640];
    oot_gamedata_string(c, 0x1d6189dau, map, sizeof map);
    snprintf(radar_map, sizeof radar_map, "%s", strcmp(map, "?") ? map : "");
    hos_control_radar_live(radar_map, lp, oot_load_float(c, link_actor + 816), oot_load_float(c, link_actor + 840), (const float (*)[3])radar_foe, radar_n);
    int life = -1, mlife = -1, mp = -1, mmp = -1, rup = -1;
    oot_int_named_get(c, "PlayerStatus.Life", &life);
    oot_int_named_get(c, "PlayerStatus.MaxLife", &mlife);
    oot_int_named_get(c, "PlayerStatus.MP", &mp);
    oot_int_named_get(c, "PlayerStatus.MPMax", &mmp);
    oot_int_named_get(c, "PlayerStatus.CurrentRupee", &rup);
    size_t used = (size_t)snprintf(text, sizeof text, "DEBUG  %s  pos %.1f %.1f %.1f\nLink  life %d/%d  magic %d/%d  rupees %d", map, lp[0], lp[1], lp[2],
                                   life, mlife, mp, mmp, rup);
    if (!nn) used += (size_t)snprintf(text + used, sizeof text - used, "\nno enemies within 25 units (%d actors seen, %d enemies in the map)", nfound, nenemy);
    for (int i = 0; i < nn && i < 5 && used < sizeof text - 80; i++) {
        if (foe[i].ok) used += (size_t)snprintf(text + used, sizeof text - used, "\n%s  %.1f  hp %d / %d", foe[i].name, foe[i].d, foe[i].cur, foe[i].max);
        else used += (size_t)snprintf(text + used, sizeof text - used, "\n%s  %.1f  hp ?", foe[i].name, foe[i].d);
    }
    hos_control_debug_set(text);
}

/* (longshot) The bridge's spawn (`spawn NAME`, the F4 and F3 keys, host/control.c): the game's own create-actor request, as
   the AI node ExecuteGenericRequestCreateActor makes it (its enter function, f_827062b0, found from its name string at 0x83cd1eb1 and
   its vtable at 0x849c08b0): f_80392a70(ActorMgr, &name pointer, request, handle, 1, 0, 0, 0, stack: 0, error out, 0), the
   manager being the object the GOT slot 0x84c9f3e0 points at. The request, as the node and the generic caller at f_80c36a80 build
   it: +0 the position (3 floats), +12 the rotation (3 x 3 floats), +48 the scale (copied from the object GOT 0x84c9e0b8 points at,
   1 1 1), +64 the "none" pointer GOT 0x84c9dad0 holds, the rest zero (no parent, no handle), +152 a byte 3 (the node's). The name is
   the actor pack's ("Pack/Actor/<name>.pack", built inside f_80392a70). The request is queued by the actor manager, so the actor
   appears a frame or more later, if its pack can be had; spawncheck looks for it by name and place (the heap round Link's, as the
   debug overlay does), seen as new when the object is not among those found when the request was sent. */
#define OOT_SPAWN_MGR_SLOT 0x84c9f3e0ULL
#define OOT_SPAWN_SCALE_SLOT 0x84c9e0b8ULL
#define OOT_SPAWN_NONE_SLOT 0x84c9dad0ULL
#define OOT_SPAWN_SEEN 64
static struct {
    char name[48];
    float at[3];
    uint64_t seen[OOT_SPAWN_SEEN];
    int nseen;
    uint64_t pseen[OOT_SPAWN_SEEN];
    int npseen;
    uint64_t wseen[OOT_SPAWN_SEEN];   /* (the actors of the game's list within 3 m of the place when the request was sent: an actor with no life component is found in the list, not the heap scan) */
    int nwseen;
} oot_spawned;
static int oot_spawn_walk_find(Ctx *c, uint64_t link_actor, uint64_t *id, char *how, size_t cap);
static int oot_walk_near(Ctx *c, uint64_t link_actor, const float at[3], float radius, uint64_t *out, int cap);
static int oot_ban_actor(Ctx *c, uint64_t link_actor, uint64_t a, int lasting);
static int oot_ban_forget(uint64_t a);
static void oot_ph_run(Ctx *c, uint64_t link_actor, const char *arg);
static int oot_ph_going(Ctx *c, uint64_t a);
static int oot_ph_hidden(Ctx *c, uint64_t actor);
static int oot_ph_request_kill(Ctx *c, uint64_t actor);
static void oot_ph_hide(Ctx *c, uint64_t actor);
static int oot_actor_listed(Ctx *c, uint64_t link_actor, uint64_t a);
static int oot_prop_scan(Ctx *c, uint64_t player, uint64_t skip, const float at[3], float radius, uint64_t *out, int cap);

static int oot_spawn_scan(Ctx *c, uint64_t player, const char *name, const float at[3], float radius, uint64_t *out, int cap) {
    int n = 0;
    if (player < HOS_HEAP_BASE) return 0;
    const uint64_t lo = HOS_HEAP_BASE;
    for (uint64_t off = 0; off < 0x80000000ULL && n < cap; off += 0x100000) {
        const uint64_t *p = (const uint64_t *)hos_guest_range(lo + off, 0x100000);
        if (!p) continue;
        for (size_t k = 0; k < 0x100000 / 8 && n < cap; k++) {
            if (p[k] != OOT_DBG_VTABLE) continue;
            const uint64_t obj = lo + off + k * 8;
            char found[48];
            if (!oot_dbg_name(c, obj, found, sizeof found) || strcmp(found, name)) continue;
            const uint64_t la = recomp_load64(c, obj + 24);
            if (la < HOS_HEAP_BASE || recomp_load64(c, la) != 0x84b45e18ULL) continue;
            float d2 = 0;
            for (unsigned i = 0; i < 3; i++) {
                const float v = oot_load_float(c, la + 796 + i * 4), dv = v - at[i];
                d2 += dv * dv;
            }
            if (!(d2 <= radius * radius)) continue;
            out[n++] = obj;
        }
    }
    return n;
}

/* (longshot) The bridge's enemies (host/control.c cmd_enemies): every live enemy actor the debug overlay finds (the life
   components with vtable OOT_DBG_VTABLE whose pack name starts with Enemy_), read now, at Link's update: name, id (the
   actor's address, stable while it lives), position (actor +796), the life component's hp and max (as the overlay reads
   them; -1 when unreadable), Link's position and life, and the host clock in ms. The heap round Link's is scanned when
   rescan is not 0 or no scan has been made; otherwise the objects of the last scan are read again (fast; an enemy that
   appeared since is missed, one that went is dropped). Written as the inside of a JSON object to oot_en_json. */
#define OOT_EN_MAX 512
static uint64_t oot_en_objs[OOT_EN_MAX];
static int oot_en_n, oot_en_via_list;
static char oot_en_json[OOT_EN_MAX * 620 + 512];

static int oot_actor_walk(Ctx *c, uint64_t link_actor, uint64_t *out, int cap, int *closed);
#define OOT_WALK_MAX 4096
static uint64_t oot_walk_buf[OOT_WALK_MAX];

/* (longshot) An enemy's attack ids, for counting its attacks (`enemies` atk/atk_b, `watch-enemy` in scripts/longshot_ctl.py).
   Read from the code, not yet seen in play. The AI node ExecuteAttackIdIncrement (name string 0x83db5699, its getter f_8264ab80
   at slot 19 of the vtable at 0x8499d188, its update at slot 30, f_8264aa40) takes the node's actor (node +8, +8, +0x1f0:
   f_80994b10), the actor's SensorHit component (the component table at actor +0x270, its +0x3b8: f_808f6320) and calls
   f_82ec6650(sensor, slot): the attack slot is the pointer at sensor +0x80 + slot * 8 (slot 0..2, else 0), and f_82ec6680 on
   slot +0x30 gives it a new attack id from the game's one counter (the word GOT 0x84ca2838 points at, an atomic add that skips
   0) at slot +0x198 (+0x19c set to 2), and a second new one at +0x190 when +0x190 and +0x194 are set. The same counter's ids are
   written to +0x190 and +0x198 by f_82ec53d0, the setup of an attack slot (from f_808f29c8, which ExecuteSensorHitSetupAttack's
   enter, f_808f2480, reaches with the same SensorHit component). Only these five functions call f_82ec6650 or take the counter's
   ids into a slot, and ExecuteSensorHitAttackIdIncrementEachFrame (f_8285d420) renews it every frame while it runs. So the id
   in a slot changes when the enemy's AI arms a new attack (a hit by the same swing does not), and ids are unique across actors.
   -1 when the actor has no SensorHit component or the slot is empty. */
static void oot_en_attack_ids(Ctx *c, uint64_t actor, long long a[3], long long b[3]) {
    for (unsigned i = 0; i < 3; i++) a[i] = b[i] = -1;
    const uint64_t table = recomp_load64(c, actor + 0x270);
    if (table < HOS_HEAP_BASE || !hos_guest_range(table, 0x3c0)) return;
    const uint64_t sensor = recomp_load64(c, table + 0x3b8);
    if (sensor < HOS_HEAP_BASE || !hos_guest_range(sensor, 0x98)) return;
    for (unsigned i = 0; i < 3; i++) {
        const uint64_t slot = recomp_load64(c, sensor + 0x80 + i * 8);
        if (slot < HOS_HEAP_BASE || !hos_guest_range(slot + 0x190, 16)) continue;
        b[i] = (long long)recomp_load32(c, slot + 0x190);
        a[i] = (long long)recomp_load32(c, slot + 0x198);
    }
}

/* (longshot) The game frame for the bridge's AI readings: the game's presents (host/display.c), the `frame` of every reply */
extern volatile int64_t hos_present_count;
static long long oot_game_frame(void) { return (long long)__atomic_load_n(&hos_present_count, __ATOMIC_RELAXED); }

/* (longshot) A guest C string into out as JSON-safe text (printable, no quote or backslash, 1..cap-1 bytes); 0 when it is not one */
static int oot_guest_name(Ctx *c, uint64_t at, char *out, size_t cap) {
    (void)c;
    if (at < 0x80000000ULL) return 0;
    const unsigned char *p = (const unsigned char *)hos_guest_range(at, 1);
    if (!p) return 0;
    size_t n = 0;
    for (; n + 1 < cap; n++) {
        if (!hos_guest_range(at + n, 1)) return 0;
        const unsigned char ch = ((const unsigned char *)hos_guest_range(at + n, 1))[0];
        if (!ch) break;
        if (ch < 32 || ch > 126 || ch == '"' || ch == '\\') return 0;
        out[n] = (char)ch;
    }
    if (n + 1 >= cap) return 0;
    out[n] = 0;
    return 1;
}

/* (longshot) An enemy's animation and AI state for `enemies` (offsets read in the lifted code of this build; the AS walk: f_83adebc0
   goes actor +0x270, +0x40, +0x18, +0x18 to the AS controller, refuses a slot index that is negative or not below the s32 at
   controller +0x18, and takes the slot from the array pointer at controller +0x20, entries 0x48 apart, as f_837d5d70 does).
   anim: slot 0's AS command name, the char* at slot +0x10 (empty: nothing plays); anim_frame: f32 at slot +0x10c (seen in a
   game: +0xe8, which f_83adebc0 returns, is not the playing frame); anim_rate: f32 at slot +0xd4. brain: s32 at
   BSA +0x28, the BSA component at table +0x188. state: s32 at actor +0x2c (4 alive, 7 to 11 going). hash: the u64 at
   [actor +0x3d8] +0x88 (all ones for actors made at run time). Each piece is -1, NaN or empty when its pointer is not readable. */
typedef struct { char anim[72]; float frame, rate; int brain, state, have_anim; unsigned long long hash; int have_hash; } OotEnAi;
static void oot_en_ai(Ctx *c, uint64_t actor, OotEnAi *o) {
    memset(o, 0, sizeof *o);
    o->frame = o->rate = NAN;
    o->brain = o->state = -1;
    if (hos_guest_range(actor + 0x2c, 4)) o->state = (int)recomp_load32(c, actor + 0x2c);
    if (hos_guest_range(actor + 0x3d8, 8)) {
        const uint64_t place = recomp_load64(c, actor + 0x3d8);
        if (place >= HOS_HEAP_BASE && hos_guest_range(place + 0x88, 8)) o->hash = recomp_load64(c, place + 0x88), o->have_hash = 1;
    }
    const uint64_t table = recomp_load64(c, actor + 0x270);
    if (table < HOS_HEAP_BASE || !hos_guest_range(table, 0x3c0)) return;
    const uint64_t bsa = recomp_load64(c, table + 0x188);
    if (bsa >= HOS_HEAP_BASE && hos_guest_range(bsa + 0x28, 4)) o->brain = (int)recomp_load32(c, bsa + 0x28);
    uint64_t ctl = recomp_load64(c, table + 0x40);
    for (unsigned hop = 0; hop < 2; hop++) {
        if (ctl < HOS_HEAP_BASE || !hos_guest_range(ctl + 0x18, 8)) return;
        ctl = recomp_load64(c, ctl + 0x18);
    }
    if (ctl < HOS_HEAP_BASE || !hos_guest_range(ctl + 0x18, 16)) return;
    const int count = (int)recomp_load32(c, ctl + 0x18);
    const uint64_t arr = recomp_load64(c, ctl + 0x20);
    if (count <= 0 || count > 64 || arr < HOS_HEAP_BASE || !hos_guest_range(arr, 8)) return;
    const uint64_t slot = recomp_load64(c, arr);
    if (slot < HOS_HEAP_BASE || !hos_guest_range(slot, 0x110)) return;
    o->rate = oot_load_float(c, slot + 0xd4);
    o->frame = oot_load_float(c, slot + 0x10c);
    o->have_anim = oot_guest_name(c, recomp_load64(c, slot + 0x10), o->anim, sizeof o->anim);
}

/* (longshot) `serial`: the game frame at which `enemies` first listed an actor (address and life component together), so a later
   actor at a reused address is told apart. An actor missing from one listing counts as new when it comes back. */
static struct { uint64_t actor, obj; long long serial; unsigned gen; } oot_en_ser[OOT_EN_MAX];
static unsigned oot_en_gen;
static long long oot_en_serial(uint64_t actor, uint64_t obj, long long frame) {
    int free_at = -1;
    for (int i = 0; i < OOT_EN_MAX; i++) {
        if (oot_en_ser[i].actor == actor && oot_en_ser[i].obj == obj && oot_en_ser[i].gen + 1 >= oot_en_gen) {
            oot_en_ser[i].gen = oot_en_gen;
            return oot_en_ser[i].serial;
        }
        if (free_at < 0 && (!oot_en_ser[i].actor || oot_en_ser[i].gen + 1 < oot_en_gen)) free_at = i;
    }
    if (free_at < 0) return frame;
    oot_en_ser[free_at].actor = actor, oot_en_ser[free_at].obj = obj, oot_en_ser[free_at].serial = frame, oot_en_ser[free_at].gen = oot_en_gen;
    return frame;
}

static int oot_actor_name(Ctx *c, uint64_t actor, char *out, size_t cap);
size_t hos_oot_enemies_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "%s", oot_en_json);
}
static void oot_enemies_run(Ctx *c, uint64_t link_actor, uint64_t player, int rescan) {
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    if (rescan || !oot_en_n) {
        int n = 0, closed = 0;
        const int walked = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
        if (closed && walked > 1) {   /* (the actor list: each actor's life component, table +0x2b8, the logic object the scan finds) */
            for (int i = 0; i < walked && n < OOT_EN_MAX; i++) {
                const uint64_t table = recomp_load64(c, oot_walk_buf[i] + 0x270);
                if (table < HOS_HEAP_BASE || !hos_guest_range(table, 0x2c0)) continue;
                const uint64_t obj = recomp_load64(c, table + 0x2b8);
                char name[48];
                if (obj < HOS_HEAP_BASE || !hos_guest_range(obj, 32) || recomp_load64(c, obj) != OOT_DBG_VTABLE || recomp_load64(c, obj + 24) != oot_walk_buf[i] ||
                    !oot_dbg_name(c, obj, name, sizeof name) || strncmp(name, "Enemy_", 6)) continue;
                oot_en_objs[n++] = obj;
            }
            oot_en_via_list = 1;
        } else if (player >= HOS_HEAP_BASE) {
            oot_en_via_list = 0;
            const uint64_t lo = HOS_HEAP_BASE;
            for (uint64_t off = 0; off < 0x80000000ULL && n < OOT_EN_MAX; off += 0x100000) {
                const uint64_t *p = (const uint64_t *)hos_guest_range(lo + off, 0x100000);
                if (!p) continue;
                for (size_t k = 0; k < 0x100000 / 8 && n < OOT_EN_MAX; k++) {
                    if (p[k] != OOT_DBG_VTABLE) continue;
                    const uint64_t obj = lo + off + k * 8;
                    char name[48];
                    if (!oot_dbg_name(c, obj, name, sizeof name) || strncmp(name, "Enemy_", 6)) continue;
                    oot_en_objs[n++] = obj;
                }
            }
        }
        oot_en_n = n;
    }
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    int life = -1, mlife = -1;
    oot_int_named_get(c, "PlayerStatus.Life", &life);
    oot_int_named_get(c, "PlayerStatus.MaxLife", &mlife);
    const long long frame = oot_game_frame();
    oot_en_gen++;
    size_t used = (size_t)snprintf(oot_en_json, sizeof oot_en_json, "\"t_ms\":%.3f,\"game_frame\":%lld,\"link\":[%.3f,%.3f,%.3f],\"life\":%d,\"max_life\":%d,\"enemies\":[",
                                   hos_now_ns() / 1e6, frame, lp[0], lp[1], lp[2], life, mlife);
    int kept = 0, listed = 0;
    for (int i = 0; i < oot_en_n; i++) {
        const uint64_t obj = oot_en_objs[i];
        char name[48];
        if (!hos_guest_range(obj, 32) || recomp_load64(c, obj) != OOT_DBG_VTABLE || !oot_dbg_name(c, obj, name, sizeof name) || strncmp(name, "Enemy_", 6)) continue;
        oot_en_objs[kept++] = obj;
        const uint64_t actor = recomp_load64(c, obj + 24);
        if (actor < HOS_HEAP_BASE || recomp_load64(c, actor) != 0x84b45e18ULL) continue;
        float pos[3];
        int ok = 1;
        for (unsigned k = 0; k < 3; k++) {
            pos[k] = oot_load_float(c, actor + 796 + k * 4);
            if (!isfinite(pos[k])) ok = 0;
        }
        if (!ok || used + 620 >= sizeof oot_en_json) continue;
        int cur = -1, max = -1;
        if (!oot_dbg_life(c, obj, &cur, &max)) cur = max = -1;
        long long atk[3], atkb[3];
        oot_en_attack_ids(c, actor, atk, atkb);
        OotEnAi ai;
        oot_en_ai(c, actor, &ai);
        char anim[96], fnum[24], rnum[24], hash[24], yawtext[24], yawctext[24];
        /* (the facing and the distance to Link: yaw is atan2(row 2 x, row 2 z) of the actor's 3x3 at +0x328 (rows of 3, as the
           create request's rotation is written), yaw_c the same from column 2, in radians, 0 toward +z and + toward +x (a guess,
           like which of the two is the facing: the plan's calibration spawns an enemy with a --yaw and compares) */
        snprintf(yawtext, sizeof yawtext, "null"), snprintf(yawctext, sizeof yawctext, "null");
        if (hos_guest_range(actor + 0x328, 36)) {
            float rot[9];
            for (unsigned k = 0; k < 9; k++) rot[k] = oot_load_float(c, actor + 0x328 + k * 4);
            if (isfinite(rot[6]) && isfinite(rot[8])) snprintf(yawtext, sizeof yawtext, "%.3f", atan2(rot[6], rot[8]));
            if (isfinite(rot[2]) && isfinite(rot[8])) snprintf(yawctext, sizeof yawctext, "%.3f", atan2(rot[2], rot[8]));
        }
        const double ddx = pos[0] - lp[0], ddy = pos[1] - lp[1], ddz = pos[2] - lp[2];
        if (ai.have_anim) snprintf(anim, sizeof anim, "\"%s\"", ai.anim); else snprintf(anim, sizeof anim, "null");
        if (isfinite(ai.frame)) snprintf(fnum, sizeof fnum, "%.3f", ai.frame); else snprintf(fnum, sizeof fnum, "null");
        if (isfinite(ai.rate)) snprintf(rnum, sizeof rnum, "%.3f", ai.rate); else snprintf(rnum, sizeof rnum, "null");
        if (ai.have_hash) snprintf(hash, sizeof hash, "\"%#llx\"", ai.hash); else snprintf(hash, sizeof hash, "null");
        used += (size_t)snprintf(oot_en_json + used, sizeof oot_en_json - used,
                                 "%s{\"name\":\"%s\",\"id\":\"%#llx\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,\"hp\":%d,\"max_hp\":%d,"
                                 "\"atk\":[%lld,%lld,%lld],\"atk_b\":[%lld,%lld,%lld],\"anim\":%s,\"anim_frame\":%s,\"anim_rate\":%s,"
                                 "\"brain\":%d,\"state\":%d,\"serial\":%lld,\"hash\":%s,\"yaw\":%s,\"yaw_c\":%s,\"dist\":%.3f,\"dist_xz\":%.3f}", listed ? "," : "", name,
                                 (unsigned long long)actor, pos[0], pos[1], pos[2], cur, max, atk[0], atk[1], atk[2], atkb[0], atkb[1], atkb[2],
                                 anim, fnum, rnum, ai.brain, ai.state, oot_en_serial(actor, obj, frame), hash, yawtext, yawctext,
                                 sqrt(ddx * ddx + ddy * ddy + ddz * ddz), sqrt(ddx * ddx + ddz * ddz));
        listed++;
    }
    oot_en_n = kept;
    snprintf(oot_en_json + used, sizeof oot_en_json - used, "],\"count\":%d,\"via\":\"%s\"", listed, oot_en_via_list ? "list" : "scan");
    oot_extra.ok = 1;
    oot_extra_say("%d enemies", listed);
}

/* (longshot) The bridge's props: every actor the debug overlay's logic objects find (any pack name, not only Enemy_) whose name holds
   the filter (case ignored; none: all), up to OOT_PROPS_MAX, with its id and position, as the inside of a JSON object in oot_props_json */
#define OOT_PROPS_MAX 400
static char oot_props_json[OOT_PROPS_MAX * 110 + 512];
size_t hos_oot_props_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "%s", oot_props_json);
}
/* (longshot) The game's own list of every actor (read in the lifted code and walked in a game, this build: one
   circular doubly linked list, each node {next +0, prev +8, owner +0x10}, an actor's own node at actor +0x538; a few other
   objects share the list with their node elsewhere: a node whose owner's +0x538 is not the node is skipped). Walked from Link's
   own node at his update, so it costs a few thousand reads instead of a heap scan (the heap scans of props and enemies stalled
   the game: 37 to 48 fps with 195 ms spikes while a tester polled). The list changes on other threads, so the walk stops at
   OOT_WALK_STEPS nodes or at a node it cannot read; *closed says it came back to Link. Not yet run. */
#define OOT_WALK_STEPS 8192
static int oot_actor_walk(Ctx *c, uint64_t link_actor, uint64_t *out, int cap, int *closed) {
    *closed = 0;
    const uint64_t start = link_actor + 0x538;
    if (!hos_guest_range(start, 0x18) || recomp_load64(c, start + 0x10) != link_actor) return 0;
    int n = 0;
    out[n++] = link_actor;
    uint64_t node = recomp_load64(c, start);
    for (int steps = 0; steps < OOT_WALK_STEPS && node != start; steps++) {
        if (node < HOS_HEAP_BASE || !hos_guest_range(node, 0x18)) return n;
        const uint64_t owner = recomp_load64(c, node + 0x10);
        if (owner >= HOS_HEAP_BASE && owner + 0x538 == node && hos_guest_range(owner, 0x540) && n < cap) out[n++] = owner;
        node = recomp_load64(c, node);
    }
    *closed = node == start;
    return n;
}
static int oot_actor_name(Ctx *c, uint64_t actor, char *out, size_t cap) {
    return oot_guest_name(c, recomp_load64(c, actor + 0x260), out, cap) && out[0];
}
/* (longshot, display placeholders) How the game removes an actor, read from the code with nx2/disasm.py and nx2/xref.py (24 Nov; not
   yet run in a game). The game's own kill paths (main+0xa65c8 and main+0xae294) do two things, and the first try (23 Nov) did only the
   first: (1) an atomic `ldset` of bit 0x10000 into the actor's flags word at +0x30, and (2) when the bit was not set before, a call to
   main+0xb3db0 (f_800d3db0) with the actor system and the actor: it takes the system's mutex at +0x3c8 and puts the actor on the
   system's request list (the two lists of 0x18 bytes at +0x3e8, the one +0x430 picks; actor +0x34 bits 2/4 say which list it is on,
   and the function moves it from the others itself, so a second call is harmless). They then call the actor's virtual +0xe0 (a defeat,
   kept in a placement record): not wanted for a display model, not done here. The actor system is the object whose holder is at
   0x84c9dc40 (both kill paths and main+0x1a5524 load it `adrp 0x84c9d000; ldr [#0xc40]; ldr [x]`).
   The request list is worked by main+0x1a6020 (f_801c6020): for each actor on it, main+0x1a6450 (f_801c6450, its only caller), which
   tests the bit at its start (`tbnz w22, #0x10` -> main+0x1a67c4): state not 0, nothing pending at [+0x1b0]+0x50 & 0x1ff, the
   reference word at +0x1b8 claimed from 0 to -1; then main+0x1a54f0: the actor's virtual +0xd8, out of the active lists, state 7, onto
   the destroy list, and the bits above 0xffff cleared. When it cannot yet (a reference held), main+0x1a726c keeps the bit and
   main+0x1a611c puts the actor on the retry list (+0x418): the game tries again itself. So a set bit with no list entry is never seen
   by anything: that is why the 23 Nov models stayed in state 4 for minutes, and very likely why a map change with them in the scene
   hung (the unload finds actors marked for a destroy that never runs).
   A request is also hidden at once (the model's hidden bit, as libfpv's Kokiri guide hides one: seen working in a game). */
#define OOT_ACTOR_SYS_SLOT 0x84c9dc40ULL
#define OOT_ACTOR_QUEUE_FN 0x800d3db0ULL
static int oot_ph_valid(Ctx *c, uint64_t a) {
    return a >= HOS_HEAP_BASE && hos_guest_range(a, 0x540) && recomp_load64(c, a) == 0x84b45e18ULL;
}
static uint64_t oot_ph_model(Ctx *c, uint64_t actor) {
    const uint64_t table = recomp_load64(c, actor + 0x270);
    const uint64_t model = table >= HOS_HEAP_BASE && hos_guest_range(table + 0x260, 8) ? recomp_load64(c, table + 0x260) : 0;
    return model >= HOS_HEAP_BASE && hos_guest_range(model, 0x130) ? model : 0;
}
/* 1 the model's hidden bit is set, 0 it is not, -1 the actor has no model */
static int oot_ph_hidden(Ctx *c, uint64_t actor) {
    const uint64_t model = oot_ph_model(c, actor);
    return model ? (recomp_load8(c, model + 0xe4) & 4) != 0 : -1;
}
static void oot_ph_hide(Ctx *c, uint64_t actor) {
    const uint64_t model = oot_ph_model(c, actor);
    if (!model) return;
    recomp_store8(c, model + 0xe4, (uint8_t)(recomp_load8(c, model + 0xe4) | 4));
    recomp_store32(c, model + 0x120, recomp_load32(c, model + 0x120) | 1);
}
/* 1 when the game is destroying the actor: state 7 to 11 (the destroy bit alone is a request, oot_ph_asked) */
static int oot_ph_going(Ctx *c, uint64_t a) {
    const int state = (int)recomp_load32(c, a + 0x2c);
    return state >= 7 && state <= 11;
}
static int oot_ph_asked(Ctx *c, uint64_t a) {
    return (recomp_load32(c, a + 0x30) & 0x10000u) != 0;
}
/* the game's delete request, as its kill paths make it (above): the bit, then the request list. 1 sent (the bit is set and the actor is on
   the list), 0 not (no actor system yet, or the actor is already being destroyed). Run on the game thread at Link's update only. */
static int oot_ph_request_kill(Ctx *c, uint64_t actor) {
    uint32_t *flags = (uint32_t *)hos_guest_range(actor + 0x30, 4);
    const uint64_t sys = oot_singleton(c, OOT_ACTOR_SYS_SLOT);
    A64Fn queue = a64_lookup(OOT_ACTOR_QUEUE_FN);
    if (!flags || !queue || sys < HOS_HEAP_BASE || !hos_guest_range(sys, 0x440) || oot_ph_going(c, actor)) return 0;
    __atomic_fetch_or(flags, 0x10000u, __ATOMIC_ACQ_REL);
    const Ctx saved = *c;
    c->x[31] = (c->x[31] - 0x100) & ~0xfULL;
    c->x[0] = sys, c->x[1] = actor;
    queue(c);
    *c = saved;
    return 1;
}
/* the request taken back (the fallback when a model did not go in time): the bit cleared, so nothing in the game is left waiting on a
   destroy; on the request or retry list with no bit it is passed over (main+0x1a611c re-lists only an actor with bits above 0xffff) */
static void oot_ph_unask(Ctx *c, uint64_t actor) {
    uint32_t *flags = (uint32_t *)hos_guest_range(actor + 0x30, 4);
    if (flags && !oot_ph_going(c, actor)) __atomic_fetch_and(flags, ~0x10000u, __ATOMIC_ACQ_REL);
}
/* (longshot, display placeholders) The actors of the list (not Link) within radius of a point, up to cap, by the position at actor
   +796 (read from the list's own walk: a few thousand reads, no heap scan). Read from the code, to be seen in a game. */
static int oot_walk_near(Ctx *c, uint64_t link_actor, const float at[3], float radius, uint64_t *out, int cap) {
    int closed = 0, k = 0;
    const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
    for (int i = 0; i < n && k < cap; i++) {
        const uint64_t a = oot_walk_buf[i];
        if (a == link_actor || !hos_guest_range(a, 0x340)) continue;
        float d2 = 0;
        for (unsigned j = 0; j < 3; j++) {
            const float dv = oot_load_float(c, a + 796 + j * 4) - at[j];
            d2 += dv * dv;
        }
        if (d2 <= radius * radius) out[k++] = a;
    }
    return k;
}
/* 1 when a is an actor of the game's list now (one walk: the list changes on other threads, so this is one look, not a promise) */
static int oot_actor_listed(Ctx *c, uint64_t link_actor, uint64_t a) {
    int closed = 0;
    const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
    for (int i = 0; i < n; i++)
        if (oot_walk_buf[i] == a) return 1;
    return 0;
}
/* spawncheck's second look, for an actor with no life component (a display model: the heap scan only finds actors with one): a
   new actor in the list within 1.5 m of the spawn place with the spawned name; else one within 0.5 m whatever its name (how says
   which). 1 found (its address in *id) */
static int oot_spawn_walk_find(Ctx *c, uint64_t link_actor, uint64_t *id, char *how, size_t cap) {
    uint64_t cand[16];
    int n = oot_walk_near(c, link_actor, oot_spawned.at, 1.5f, cand, 16);
    char name[72];
    for (int i = 0; i < n; i++) {
        int old = 0;
        for (int j = 0; j < oot_spawned.nwseen; j++) old |= oot_spawned.wseen[j] == cand[i];
        if (old || !oot_actor_name(c, cand[i], name, sizeof name) || strcmp(name, oot_spawned.name)) continue;
        *id = cand[i];
        /* (a new actor in a slot that a banish still names is not the banished one: that one is gone. The ban is dropped before its next
           update would put the new one below the world) */
        if (oot_ban_forget(cand[i])) hos_log("placeholders: %#llx is a new %s: the old banish of that slot dropped", (unsigned long long)cand[i], name);
        snprintf(how, cap, "found in the actor list (no life component needed)");
        return 1;
    }
    n = oot_walk_near(c, link_actor, oot_spawned.at, 0.5f, cand, 16);
    for (int i = 0; i < n; i++) {
        int old = 0;
        for (int j = 0; j < oot_spawned.nwseen; j++) old |= oot_spawned.wseen[j] == cand[i];
        if (old) continue;
        *id = cand[i];
        oot_ban_forget(cand[i]);
        snprintf(how, cap, "found in the actor list by its place, named %s", oot_actor_name(c, cand[i], name, sizeof name) ? name : "?");
        return 1;
    }
    return 0;
}

/* (longshot) The bridge's actors: the actor list's actors (oot_actor_walk) whose name (actor +0x260) holds the filter (case ignored)
   and starts with one of the prefixes (none: any), within R of X Y Z when given, nearest Link first, up to the limit: id, name,
   x y z, dist (to Link), state, hash and hash_id (the placement hash, host/oot_actor_labels.h), anim (as enemies reads them). arg
   "NAME|X Y Z R|ALL|PREFIXES": ALL 1 keeps actors in state 7 to 11 (going); PREFIXES comma separated. The rows are sorted before
   the limit, so a limit keeps the nearest. Written as the inside of a JSON object to oot_actors_json */
#define OOT_ACTORS_MAX 800
#define OOT_ACTORS_ROW 540   /* (a row's most: two 71-character names, the numbers and both hashes) */
static char oot_actors_json[OOT_ACTORS_MAX * OOT_ACTORS_ROW + 512];
static OotAlNear oot_actors_near[OOT_WALK_MAX];
size_t hos_oot_actors_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "%s", oot_actors_json);
}
static void oot_actors_run(Ctx *c, uint64_t link_actor, const char *arg, int limit) {
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    char want[64] = "", within[160] = "", pfx[OOT_AL_PREFIXES * OOT_AL_PREFIX_LEN + 16] = "";
    int all = 0;
    {
        const char *bar = strchr(arg, '|');
        size_t wl = bar ? (size_t)(bar - arg) : strlen(arg);
        if (wl >= sizeof want) wl = sizeof want - 1;
        for (size_t i = 0; i < wl; i++) want[i] = (char)tolower((unsigned char)arg[i]);
        want[wl] = 0;
        if (bar) {
            const char *bar2 = strchr(bar + 1, '|');
            snprintf(within, sizeof within, "%.*s", (int)(bar2 ? bar2 - bar - 1 : (long)strlen(bar + 1)), bar + 1);
            if (bar2) {
                all = atoi(bar2 + 1);
                const char *bar3 = strchr(bar2 + 1, '|');
                if (bar3) snprintf(pfx, sizeof pfx, "%s", bar3 + 1);
            }
        }
    }
    OotAlPrefixes prefixes;
    if (!oot_al_prefixes_parse(pfx, &prefixes)) return oot_extra_say("actors: prefixes: at most %d, letters digits and _", OOT_AL_PREFIXES);
    float at[3] = {0}, radius = -1;
    if (within[0] && sscanf(within, "%f %f %f %f", &at[0], &at[1], &at[2], &radius) != 4) return oot_extra_say("actors: near is X Y Z R");
    if (limit <= 0 || limit > OOT_ACTORS_MAX) limit = OOT_ACTORS_MAX;
    int closed = 0;
    const int64_t t0 = hos_now_ns();
    const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    char ptext[OOT_AL_PREFIXES * OOT_AL_PREFIX_LEN + 16];
    oot_al_prefixes_text(&prefixes, ptext, sizeof ptext);
    size_t used = (size_t)snprintf(oot_actors_json, sizeof oot_actors_json, "\"game_frame\":%lld,\"link\":[%.3f,%.3f,%.3f],\"prefixes\":\"%s\",\"actors\":[",
                                   oot_game_frame(), lp[0], lp[1], lp[2], ptext);
    int listed = 0, found = 0;
    for (int i = 0; i < n; i++) {   /* (first the matches, with their distance to Link; the rows below, nearest first) */
        const uint64_t a = oot_walk_buf[i];
        char name[72], low[72];
        if (!oot_actor_name(c, a, name, sizeof name)) snprintf(name, sizeof name, "?");
        if (!oot_al_prefix_match(&prefixes, name)) continue;
        size_t k = 0;
        for (; name[k]; k++) low[k] = (char)tolower((unsigned char)name[k]);
        low[k] = 0;
        if (want[0] && !strstr(low, want)) continue;
        float pos[3];
        int ok = 1;
        for (unsigned q = 0; q < 3; q++) {
            pos[q] = oot_load_float(c, a + 796 + q * 4);
            if (!isfinite(pos[q])) ok = 0;
        }
        if (!ok) continue;
        if (radius >= 0) {
            float d2 = 0;
            for (unsigned q = 0; q < 3; q++) d2 += (pos[q] - at[q]) * (pos[q] - at[q]);
            if (d2 > radius * radius) continue;
        }
        const int state = hos_guest_range(a + 0x2c, 4) ? (int)recomp_load32(c, a + 0x2c) : -1;
        if (!all && state >= 7 && state <= 11) continue;
        float d2 = 0;
        for (unsigned q = 0; q < 3; q++) d2 += (pos[q] - lp[q]) * (pos[q] - lp[q]);
        oot_actors_near[found].d2 = isfinite(d2) ? d2 : 1e30f, oot_actors_near[found].i = i;
        found++;
    }
    oot_al_sort(oot_actors_near, found);
    for (int j = 0; j < found && listed < limit && used + OOT_ACTORS_ROW < sizeof oot_actors_json; j++) {
        const uint64_t a = oot_walk_buf[oot_actors_near[j].i];
        char name[72];
        if (!oot_actor_name(c, a, name, sizeof name)) snprintf(name, sizeof name, "?");
        float pos[3];
        for (unsigned q = 0; q < 3; q++) pos[q] = oot_load_float(c, a + 796 + q * 4);
        OotEnAi ai;
        oot_en_ai(c, a, &ai);
        char anim[96], hash[24], hash_id[24];
        if (ai.have_anim) snprintf(anim, sizeof anim, "\"%s\"", ai.anim); else snprintf(anim, sizeof anim, "null");
        oot_al_hash_json(ai.have_hash, ai.hash, hash, hash_id);
        const int going = oot_ph_going(c, a), hidden = oot_ph_hidden(c, a);
        const int drawn = !going && hidden != 1 && pos[1] > -1000.0f;   /* (alive, its model not hidden, not banished below the world) */
        const uint32_t flags = recomp_load32(c, a + 0x30);   /* (the raw flags word: 0x10000 the destroy request, see oot_ph_request_kill) */
        used += (size_t)snprintf(oot_actors_json + used, sizeof oot_actors_json - used,
                                 "%s{\"name\":\"%s\",\"id\":\"%#llx\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,\"dist\":%.2f,\"state\":%d,\"hash\":%s,"
                                 "\"hash_id\":%s,\"anim\":%s,\"drawn\":%s,\"hidden\":%d,\"going\":%s,\"flags\":\"%#x\",\"delete_asked\":%s,\"raw_state\":%u}",
                                 listed ? "," : "", name, (unsigned long long)a, pos[0], pos[1], pos[2], sqrtf(oot_actors_near[j].d2), ai.state, hash,
                                 hash_id, anim, drawn ? "true" : "false", hidden, going ? "true" : "false", flags, (flags & 0x10000u) ? "true" : "false",
                                 recomp_load32(c, a + 0x2c));
        listed++;
    }
    snprintf(oot_actors_json + used, sizeof oot_actors_json - used, "],\"count\":%d,\"found\":%d,\"walked\":%d,\"closed\":%s,\"walk_us\":%.1f",
             listed, found, n, closed ? "true" : "false", (hos_now_ns() - t0) / 1e3);
    oot_extra.ok = n > 0;
    if (!n) return oot_extra_say("actors: Link's list node (actor +0x538) did not point back at him");
    oot_extra_say("%d actors (%d walked%s)", listed, n, closed ? "" : ", the walk did not come back to Link");
}

/* (longshot) The bridge's actor labels (host/control_radar.inc `labels`): four times a second while they are on,
   the actor list (oot_actor_walk: a few thousand reads, no heap scan) filtered by the labels' prefixes, Link and the actors going
   away (state 7 to 11) left out, with placed (the default) only actors with a placement hash and the run-time ones whose name
   starts with a `spawned` prefix, those within range of Link kept, nearest first, up to their most, each with its name (actor
   +0x260), place (+0x31c) and placement hash ([actor +0x3d8] +0x88, host/oot_actor_labels.h); handed to the bridge with the walk's
   cost (hos_control_labels_live). Off: one atomic load a Link update. Read from the code, not yet run */
/* whether an actor has a placement hash ([actor +0x3d8] +0x88, not all ones, not 0) */
static int oot_al_placed_actor(Ctx *c, uint64_t a) {
    if (!hos_guest_range(a + 0x3d8, 8)) return 0;
    const uint64_t place = recomp_load64(c, a + 0x3d8);
    return place >= HOS_HEAP_BASE && hos_guest_range(place + 0x88, 8) && oot_al_placed(1, recomp_load64(c, place + 0x88));
}
int hos_control_labels_want(OotAlPrefixes *pf, float *range, int *max, int *placed, OotAlPrefixes *spawned, int *named_only);
int hos_control_labels_named(unsigned long long hash);
void hos_control_labels_live(const OotAlRow *row, int n, int found, int walked, float walk_us, long long game_frame);
extern volatile int hos_control_labels_enabled;
static void oot_labels_tick(Ctx *c, uint64_t link_actor, int64_t now) {
    static int64_t next;
    if (!__atomic_load_n(&hos_control_labels_enabled, __ATOMIC_RELAXED) || now < next) return;
    next = now + 250000000LL;
    OotAlPrefixes pf, spawned;
    float range = 0;
    int most = 0, placed = 1, named_only = 0;
    if (!hos_control_labels_want(&pf, &range, &most, &placed, &spawned, &named_only)) return;
    if (most > MKWVK_LABELS_MAX) most = MKWVK_LABELS_MAX;
    const int64_t t0 = hos_now_ns();
    int closed = 0;
    const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    static OotAlNear cand[OOT_WALK_MAX];
    int found = 0;
    for (int i = 0; i < n; i++) {
        const uint64_t a = oot_walk_buf[i];
        char name[64];
        if (a == link_actor || !oot_actor_name(c, a, name, sizeof name) || !oot_al_prefix_match(&pf, name)) continue;
        const int state = hos_guest_range(a + 0x2c, 4) ? (int)recomp_load32(c, a + 0x2c) : -1;
        if (state >= 7 && state <= 11) continue;
        if (named_only) {   /* (only placed actors whose hash is in the names table; before the nearest-first cut, so unnamed ones do not crowd the named out) */
            const uint64_t place = hos_guest_range(a + 0x3d8, 8) ? recomp_load64(c, a + 0x3d8) : 0;
            if (place < HOS_HEAP_BASE || !hos_guest_range(place + 0x88, 8) || !hos_control_labels_named(recomp_load64(c, place + 0x88))) continue;
        } else if (placed && !oot_al_placed_actor(c, a) && !(spawned.n && oot_al_prefix_match(&spawned, name))) continue;
        float d2 = 0;
        int ok = 1;
        for (unsigned q = 0; q < 3; q++) {
            const float p = oot_load_float(c, a + 796 + q * 4);
            if (!isfinite(p)) ok = 0;
            d2 += (p - lp[q]) * (p - lp[q]);
        }
        if (!ok || !(d2 <= range * range)) continue;
        cand[found].d2 = d2, cand[found].i = i;
        found++;
    }
    oot_al_sort(cand, found);
    OotAlRow rows[MKWVK_LABELS_MAX];
    int m = 0;
    for (int j = 0; j < found && m < most; j++) {
        const uint64_t a = oot_walk_buf[cand[j].i];
        OotAlRow *r = &rows[m];
        memset(r, 0, sizeof *r);
        if (!oot_actor_name(c, a, r->name, sizeof r->name)) continue;
        r->x = oot_load_float(c, a + 796), r->y = oot_load_float(c, a + 800), r->z = oot_load_float(c, a + 804);
        r->dist = sqrtf(cand[j].d2);
        if (hos_guest_range(a + 0x3d8, 8)) {
            const uint64_t place = recomp_load64(c, a + 0x3d8);
            if (place >= HOS_HEAP_BASE && hos_guest_range(place + 0x88, 8)) r->hash = recomp_load64(c, place + 0x88), r->have = 1;
        }
        m++;
    }
    hos_control_labels_live(rows, m, found, n, (float)((hos_now_ns() - t0) / 1e3), oot_game_frame());
}

/* (longshot) The bridge's aim (host/control_aim.inc `aim`): a ray cast into the game's own collision with the game's own query.
   How it was found (nx2/disasm.py on the image, 23 Nov): the AI node QueryPhysicsRayCastEntity (its name's string 0x83d920e3, loaded
   by its getName f_82adf770; its run f_82adf790) and the generic CastRay node (QueryPhysicsCastRayEntity, getName f_82ac58c0, ports
   f_82ac5630: IsHit HitPos HitNormal HitMaterial HitSubMaterial, run f_82ac5240) both build a 0x1c0-byte ray query on their stack and
   cast it with f_80e86730 (535 callers): the query's vtable's +0x68 (prepare), the physics system ([[0x84c9df00]] +0xc0) gives the
   world (its +0x30 by the query's +0x20), the world's +0x18 (lock), the query's +0x70 (cast) and +0x78 (finish), the world's +0x20
   (unlock); it returns the hit bit (query +0x20). The query, as both nodes fill it: +0 vtable 0x8499fb90+0x10 (the GOT slot
   0x84c9e370 holds it), +8 start and +0x14 end (3 floats each), +0x20 hit, +0x24 the hit's place, +0x30 its normal, +0x3c -1.0f,
   +0x40 a float the RayCastEntity node hands out (as its distance, by its port's type; not run), +0x48 and +0x4c the material numbers
   (CastRay's HitMaterial, HitSubMaterial), +0x60 a pointer to the filter at +0x128, +0x90 1, +0x114 1, +0x118 flags 0 (bit 3 set:
   f_80e86730 casts nothing). The filter: +0 vtable 0x84c51460+0x10 (GOT 0x84cd7580), +8 the ray's own layer (low 6 bits; CastRay casts
   in 14) and sublayer (<< 6), +0x10 the layers it hits (a bit a layer, host/oot_aim.h; the nodes start at 0x3fffff), +0x18 the
   sublayers (0x07ffffffeeffffff), +0x20 and +0x28 the same two again, +0x30 1. Everything else 0. The query and its filter are built
   in guest-stack scratch below the caller's sp, the context saved and put back, as the GameData getters' calls are. Refused when the
   game's build differs (the two GOT slots do not hold those vtables) or the cast function is not lifted. Read from the code, not run */
#define OOT_AIM_CAST_FN 0x80e86730ULL
#define OOT_AIM_QUERY_VT 0x8499fb90ULL
#define OOT_AIM_FILTER_VT 0x84c51460ULL
#define OOT_AIM_SUBLAYERS 0x07ffffffeeffffffULL
static int oot_aim_cast(Ctx *c, const float start[3], const float end[3], uint64_t layers, int ray_layer, OotAimHit *h, const char **why) {
    A64Fn cast = a64_lookup(OOT_AIM_CAST_FN);
    *why = NULL;
    if (!cast) return *why = "the game's ray cast (f_80e86730) is not in this build's lifted code", 0;
    if (recomp_load64(c, 0x84c9e370ULL) != OOT_AIM_QUERY_VT || recomp_load64(c, 0x84cd7580ULL) != OOT_AIM_FILTER_VT)
        return *why = "this game build's ray query differs (GOT 0x84c9e370 / 0x84cd7580 do not hold the known vtables)", 0;
    const uint64_t phys = recomp_load64(c, 0x84c9df00ULL);
    const uint64_t sys = phys && hos_guest_range(phys, 8) ? recomp_load64(c, phys) : 0;
    if (!sys || !hos_guest_range(sys + 0xc0, 8) || !recomp_load64(c, sys + 0xc0)) return *why = "the physics system is not up", 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(start[i]) || !isfinite(end[i]) || fabsf(start[i]) > 1e6f || fabsf(end[i]) > 1e6f) return *why = "a ray end is not a place", 0;
    const uint64_t q = (c->x[31] - 0x240) & ~0xfULL, f = q + 0x128;
    if (!hos_guest_range(q, 0x240)) return *why = "no guest stack below the caller", 0;
    const Ctx saved = *c;
    for (uint64_t o = 0; o < 0x1c0; o += 8) recomp_store64_sp(c, q + o, 0);
    recomp_store64_sp(c, q, OOT_AIM_QUERY_VT + 0x10);
    for (int i = 0; i < 3; i++) {
        uint32_t a, b;
        memcpy(&a, &start[i], 4), memcpy(&b, &end[i], 4);
        recomp_store32_sp(c, q + 8 + (uint64_t)i * 4, a), recomp_store32_sp(c, q + 0x14 + (uint64_t)i * 4, b);
    }
    recomp_store32_sp(c, q + 0x3c, 0xbf800000u);
    recomp_store64_sp(c, q + 0x60, f);
    recomp_store32_sp(c, q + 0x90, 1);
    recomp_store32_sp(c, q + 0x114, 1);
    recomp_store64_sp(c, f, OOT_AIM_FILTER_VT + 0x10);
    recomp_store32_sp(c, f + 8, (uint32_t)(ray_layer & 0x3f));
    recomp_store64_sp(c, f + 0x10, layers & 0x3fffffULL);
    recomp_store64_sp(c, f + 0x18, OOT_AIM_SUBLAYERS);
    recomp_store64_sp(c, f + 0x20, 0x3fffffULL);
    recomp_store64_sp(c, f + 0x28, OOT_AIM_SUBLAYERS);
    recomp_store64_sp(c, f + 0x30, 1);
    const int64_t t0 = hos_now_ns();
    c->x[31] = q;
    c->x[0] = q, c->x[1] = 0, c->x[30] = 0;
    cast(c);
    h->cast_us = (float)((hos_now_ns() - t0) / 1e3);
    h->hit = (int)(recomp_load8(c, q + 0x20) & 1);
    for (int i = 0; i < 3; i++) h->pos[i] = oot_load_float(c, q + 0x24 + (uint64_t)i * 4), h->normal[i] = oot_load_float(c, q + 0x30 + (uint64_t)i * 4);
    h->game_float = oot_load_float(c, q + 0x40);
    h->material = (unsigned)recomp_load32(c, q + 0x48), h->sub_material = (unsigned)recomp_load32(c, q + 0x4c);
    *c = saved;
    h->ok = 1;
    h->layers = layers & 0x3fffffULL, h->ray_layer = ray_layer;
    memcpy(h->start, start, sizeof h->start);
    float d2 = 0;
    for (int i = 0; i < 3; i++) d2 += (end[i] - start[i]) * (end[i] - start[i]);
    h->range = sqrtf(d2);
    for (int i = 0; i < 3; i++) h->dir[i] = h->range > 0 ? (end[i] - start[i]) / h->range : 0;
    if (h->hit) {
        float e2 = 0;
        for (int i = 0; i < 3; i++) e2 += (h->pos[i] - start[i]) * (h->pos[i] - start[i]);
        h->dist = sqrtf(e2);
        if (!isfinite(h->dist) || !isfinite(h->normal[0]) || !isfinite(h->normal[1]) || !isfinite(h->normal[2])) h->hit = 0;
    }
    h->game_frame = oot_game_frame();
    AcquireSRWLockShared(&oot_map_lock);
    snprintf(h->map, sizeof h->map, "%s", oot_map);
    ReleaseSRWLockShared(&oot_map_lock);
    return 1;
}
/* the gameplay view's matrix (at +8 of camera zero's view, as the picture was last drawn: the game's, or the free or the bridge's
   camera's) and the vertical angle the labels take (camera +0x13c, the Insert menu's Field of view applied outside events; 50
   degrees when it does not read as one), and the picture's aspect. 0 when there is no gameplay view */
static int oot_aim_view(Ctx *c, float m[12], float *fov, float *aspect) {
    extern volatile float hos_wide_ratio;
    int rx_option(int id, int otherwise);
    const uint64_t view = oot_gameplay_view(c);
    if (!view || !hos_guest_range(view, 0x40) || recomp_load64(c, view) != 0x84c18a88ULL) return 0;
    for (unsigned i = 0; i < 12; i++) {
        m[i] = oot_load_float(c, view + 8 + i * 4);
        if (!isfinite(m[i]) || fabsf(m[i]) > 1e7f) return 0;
    }
    const uint64_t camera = oot_gameplay_camera(c);
    float a = camera ? oot_load_float(c, camera + 0x13c) : 0.0f;
    if (!isfinite(a) || a < 0.087f || a > 2.5f) a = 50.0f * 0.017453293f;
    else {
        const int percent = rx_option(HOS_OPT_FOV, 100);
        if (percent != 100 && percent >= 50 && percent <= 150 && !oot_event_playing(c)) a = fminf(2.443460953f, fmaxf(0.087266463f, a * ((float)percent / 100.0f)));
    }
    *fov = a, *aspect = hos_wide_ratio > 0.0f ? hos_wide_ratio : 16.0f / 9.0f;
    return 1;
}
/* the cast from the picture: through (u, w) of it, from the eye, range metres */
static int oot_aim_from_view(Ctx *c, float u, float w, float range, uint64_t layers, int ray_layer, OotAimHit *h, const char **why) {
    float m[12], fov = 0, aspect = 0, eye[3], dir[3];
    if (!oot_aim_view(c, m, &fov, &aspect)) return *why = "no gameplay view (a cutscene's camera, or not in play)", 0;
    if (!oot_aim_view_ray(m, fov, aspect, u, w, eye, dir)) return *why = "the view gives no ray", 0;
    float end[3];
    for (int i = 0; i < 3; i++) end[i] = eye[i] + dir[i] * range;
    return oot_aim_cast(c, eye, end, layers, ray_layer, h, why);
}
static int oot_aim_refused(Ctx *c, const char **why) {
    int loading = 0;
    if (oot_gamedata_bool(c, 0xef2b60c2u, &loading) && loading) return *why = "a map is loading", 1;   /* Sequence_IsLoadingBanc */
    return 0;
}
/* (edit aim, the bridge's `aim`): arg "MODE|U W|SX SY SZ EX EY EZ|RANGE|LAYERS|RAYLAYER|ACTOR", MODE view (through U W of the
   picture, RANGE metres) or line (from S to E); ACTOR 1: the nearest actor to the hit within 2 m (the actor list, oot_actor_walk; Link
   left out) is named, as the query gives no body. The reply's JSON (the inside of an object) to oot_aim_json */
static char oot_aim_json[2048];
size_t hos_oot_aim_json(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "%s", oot_aim_json);
}
void hos_control_aim_live(const OotAimHit *h, const char *place_via, const char *remove_via);
int hos_control_aim_want(uint64_t *layers, float *range, int *ray_layer, char *place_via, char *remove_via, size_t cap);
static void oot_aim_run(Ctx *c, uint64_t link_actor, const char *arg) {
    oot_aim_json[0] = 0;
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    const char *why = NULL;
    if (oot_aim_refused(c, &why)) return oot_extra_say("aim refused: %s", why);
    char part[7][96];
    memset(part, 0, sizeof part);
    {
        const char *p = arg;
        for (int k = 0; k < 7 && p; k++) {
            const char *bar = strchr(p, '|');
            const size_t n = bar ? (size_t)(bar - p) : strlen(p);
            snprintf(part[k], sizeof part[k], "%.*s", (int)(n < sizeof part[k] ? n : sizeof part[k] - 1), p);
            p = bar ? bar + 1 : NULL;
        }
    }
    const int line = !strcmp(part[0], "line");
    uint64_t layers = 0;
    if (!oot_aim_layers_parse(part[4], &layers)) return oot_extra_say("aim: layers: solid, all, or names (GroundObject, Character ...) or bits 0 to 21");
    const int ray_layer = part[5][0] ? atoi(part[5]) : OOT_AIM_RAY_LAYER;
    if (ray_layer < 0 || ray_layer > 21) return oot_extra_say("aim: ray_layer 0 to 21");
    const float range = part[3][0] ? (float)atof(part[3]) : 100.0f;
    if (!(range >= 0.5f && range <= 2000.0f)) return oot_extra_say("aim: range 0.5 to 2000 metres");
    OotAimHit h;
    memset(&h, 0, sizeof h);
    int done = 0;
    if (line) {
        float v[6];
        if (sscanf(part[2], "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return oot_extra_say("aim: line needs start and end");
        done = oot_aim_cast(c, v, v + 3, layers, ray_layer, &h, &why);
    } else {
        float u = 0.5f, w = 0.5f;
        if (part[1][0] && sscanf(part[1], "%f %f", &u, &w) != 2) return oot_extra_say("aim: u v: shares of the picture");
        done = oot_aim_from_view(c, u, w, range, layers, ray_layer, &h, &why);
    }
    if (!done) return oot_extra_say("aim refused: %s", why ? why : "?");
    char lt[400], actor[200] = "null", yaw_text[24] = "null";
    oot_aim_layers_text(h.layers, lt, sizeof lt);
    float walk_us = 0;
    if (h.hit && atoi(part[6])) {
        const int64_t t0 = hos_now_ns();
        int closed = 0;
        const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
        float best = 4.0f;   /* (2 m, squared) */
        uint64_t at = 0;
        for (int i = 0; i < n; i++) {
            const uint64_t a = oot_walk_buf[i];
            if (a == link_actor || !hos_guest_range(a + 796, 12)) continue;
            const int state = hos_guest_range(a + 0x2c, 4) ? (int)recomp_load32(c, a + 0x2c) : -1;
            if (state >= 7 && state <= 11) continue;
            float d2 = 0;
            for (unsigned q = 0; q < 3; q++) {
                const float p = oot_load_float(c, a + 796 + q * 4);
                d2 += (p - h.pos[q]) * (p - h.pos[q]);
            }
            if (isfinite(d2) && d2 < best) best = d2, at = a;
        }
        char name[72];
        if (at && oot_actor_name(c, at, name, sizeof name))
            snprintf(actor, sizeof actor, "{\"name\":\"%s\",\"id\":\"%#llx\",\"dist\":%.2f}", name, (unsigned long long)at, sqrtf(best));
        walk_us = (float)((hos_now_ns() - t0) / 1e3);
    }
    int yaw_ok = 0;
    const float yaw = h.hit ? oot_aim_yaw_out(h.normal, &yaw_ok) : 0.0f;
    if (yaw_ok) snprintf(yaw_text, sizeof yaw_text, "%.4f", yaw);
    size_t used = (size_t)snprintf(oot_aim_json, sizeof oot_aim_json,
        "\"game_frame\":%lld,\"map\":\"%s\",\"from\":\"%s\",\"start\":[%.3f,%.3f,%.3f],\"dir\":[%.4f,%.4f,%.4f],\"range\":%.2f,\"layers\":\"%s\","
        "\"layer_mask\":\"%#llx\",\"ray_layer\":%d,\"hit\":%s",
        h.game_frame, h.map, line ? "line" : "view", h.start[0], h.start[1], h.start[2], h.dir[0], h.dir[1], h.dir[2], h.range, lt,
        h.layers, h.ray_layer, h.hit ? "true" : "false");
    if (used < sizeof oot_aim_json && h.hit)
        used += (size_t)snprintf(oot_aim_json + used, sizeof oot_aim_json - used,
            ",\"pos\":[%.3f,%.3f,%.3f],\"normal\":[%.4f,%.4f,%.4f],\"dist\":%.3f,\"surface\":\"%s\",\"yaw_out\":%s,\"material\":%u,"
            "\"sub_material\":%u,\"game_float\":%.4f,\"actor\":%s",
            h.pos[0], h.pos[1], h.pos[2], h.normal[0], h.normal[1], h.normal[2], h.dist, oot_aim_surface(h.normal), yaw_text,
            h.material, h.sub_material, h.game_float, actor);
    if (used < sizeof oot_aim_json) snprintf(oot_aim_json + used, sizeof oot_aim_json - used, ",\"cast_us\":%.1f,\"walk_us\":%.1f", h.cast_us, walk_us);
    oot_extra.ok = 1;
    hos_log("aim: cast hit=%d pos=%.3f %.3f %.3f normal=%.3f %.3f %.3f dist=%.2f surface=%s layers=%#llx cast_us=%.1f", h.hit, h.pos[0], h.pos[1],
            h.pos[2], h.normal[0], h.normal[1], h.normal[2], h.dist, h.hit ? oot_aim_surface(h.normal) : "none", h.layers, h.cast_us);
    if (h.hit) oot_extra_say("hit %s at %.2f m", oot_aim_surface(h.normal), h.dist);
    else oot_extra_say("no hit within %.0f m", h.range);
}
/* (the aim marker and the pad's place requests, host/control_aim.inc) while the marker is on: a cast from the picture's centre each
   50 ms on Link's update, handed to the bridge (hos_control_aim_live) for the overlay's crosshair; a place request (the pad's
   ZL+ZR+A, F2, or the bridge's aim place) takes a cast at once, recorded as an event. Off and none asked: one call a Link update */
extern volatile int hos_control_aim_enabled;
static void oot_aim_tick(Ctx *c, uint64_t link_actor, int64_t now) {
    static int64_t next;
    uint64_t layers = 0;
    float range = 0;
    int ray_layer = OOT_AIM_RAY_LAYER;
    char via[8] = "", rvia[8] = "";
    if (!hos_control_aim_want(&layers, &range, &ray_layer, via, rvia, sizeof via) || (!via[0] && !rvia[0] && now < next)) return;
    next = now + 50000000LL;
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return;
    OotAimHit h;
    memset(&h, 0, sizeof h);
    const char *why = NULL;
    if (oot_aim_refused(c, &why) || !oot_aim_from_view(c, 0.5f, 0.5f, range, layers, ray_layer, &h, &why)) {
        if (via[0] || rvia[0]) hos_log("aim: %s via %s refused: %s", via[0] ? "place" : "remove", via[0] ? via : rvia, why ? why : "?");
        memset(&h, 0, sizeof h);
        hos_control_aim_live(&h, NULL, NULL);
        return;
    }
    h.link_ok = hos_guest_range(link_actor + 796, 12);
    for (unsigned q = 0; h.link_ok && q < 3; q++) h.link[q] = oot_load_float(c, link_actor + 796 + q * 4);
    hos_control_aim_live(&h, via[0] ? via : NULL, !via[0] && rvia[0] ? rvia : NULL);
}

static void oot_props_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *filter) {
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    char want[48];
    size_t wl = 0;
    for (; filter && filter[wl] && wl + 1 < sizeof want; wl++) want[wl] = (char)tolower((unsigned char)filter[wl]);
    want[wl] = 0;
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    size_t used = (size_t)snprintf(oot_props_json, sizeof oot_props_json, "\"link\":[%.3f,%.3f,%.3f],\"props\":[", lp[0], lp[1], lp[2]);
    int listed = 0, found = 0;
    {   /* (the actor list first: no heap scan, when its walk comes back to Link; else the scan below, as before) */
        int closed = 0;
        const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
        if (closed && n > 1) {
            for (int i = 0; i < n; i++) {
                const uint64_t actor = oot_walk_buf[i];
                char name[48], low[48];
                if (actor == link_actor || !oot_actor_name(c, actor, name, sizeof name)) continue;
                size_t k = 0;
                for (; name[k]; k++) low[k] = (char)tolower((unsigned char)name[k]);
                low[k] = 0;
                if (wl && !strstr(low, want)) continue;
                float pos[3];
                int ok = 1;
                for (unsigned q = 0; q < 3; q++) {
                    pos[q] = oot_load_float(c, actor + 796 + q * 4);
                    if (!isfinite(pos[q])) ok = 0;
                }
                if (!ok) continue;
                found++;
                if (listed >= OOT_PROPS_MAX || used + 160 >= sizeof oot_props_json) continue;
                used += (size_t)snprintf(oot_props_json + used, sizeof oot_props_json - used,
                                         "%s{\"name\":\"%s\",\"id\":\"%#llx\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f}", listed ? "," : "", name,
                                         (unsigned long long)actor, pos[0], pos[1], pos[2]);
                listed++;
            }
            snprintf(oot_props_json + used, sizeof oot_props_json - used, "],\"count\":%d,\"found\":%d,\"via\":\"list\"", listed, found);
            oot_extra.ok = 1;
            return oot_extra_say("%d actors", listed);
        }
    }
    if (player >= HOS_HEAP_BASE) {
        for (uint64_t off = 0; off < 0x80000000ULL; off += 0x100000) {
            const uint64_t *p = (const uint64_t *)hos_guest_range(HOS_HEAP_BASE + off, 0x100000);
            if (!p) continue;
            for (size_t k = 0; k < 0x100000 / 8; k++) {
                if (p[k] != OOT_DBG_VTABLE) continue;
                const uint64_t obj = HOS_HEAP_BASE + off + k * 8;
                char name[48], low[48];
                if (!oot_dbg_name(c, obj, name, sizeof name)) continue;
                size_t i = 0;
                for (; name[i]; i++) low[i] = (char)tolower((unsigned char)name[i]);
                low[i] = 0;
                if (wl && !strstr(low, want)) continue;
                const uint64_t actor = recomp_load64(c, obj + 24);
                if (actor < HOS_HEAP_BASE || !hos_guest_range(actor, 0x340) || recomp_load64(c, actor) != 0x84b45e18ULL) continue;
                float pos[3];
                int ok = 1;
                for (unsigned q = 0; q < 3; q++) {
                    pos[q] = oot_load_float(c, actor + 796 + q * 4);
                    if (!isfinite(pos[q])) ok = 0;
                }
                if (!ok) continue;
                found++;
                if (listed >= OOT_PROPS_MAX || used + 160 >= sizeof oot_props_json) continue;
                used += (size_t)snprintf(oot_props_json + used, sizeof oot_props_json - used,
                                         "%s{\"name\":\"%s\",\"id\":\"%#llx\",\"x\":%.3f,\"y\":%.3f,\"z\":%.3f}", listed ? "," : "", name,
                                         (unsigned long long)actor, pos[0], pos[1], pos[2]);
                listed++;
            }
        }
    }
    snprintf(oot_props_json + used, sizeof oot_props_json - used, "],\"count\":%d,\"found\":%d,\"via\":\"scan\"", listed, found);
    oot_extra.ok = 1;
    oot_extra_say("%d actors", listed);
}

static void oot_spawn_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *verb, const char *name, int n) {
    if (!strcmp(verb, "spawncheck")) {
        if (!oot_spawned.name[0]) return oot_extra_say("nothing was spawned");
        uint64_t now[16];
        const int total = oot_spawn_scan(c, player, oot_spawned.name, oot_spawned.at, 8.0f, now, 16);
        if (!total && !strncmp(oot_spawned.name, "Obj_", 4)) {
            uint64_t props[16];
            const int np = oot_prop_scan(c, player, link_actor, oot_spawned.at, 0.5f, props, 16);
            for (int i = 0; i < np; i++) {
                int old = 0;
                for (int j = 0; j < oot_spawned.npseen; j++) old |= oot_spawned.pseen[j] == props[i];
                if (old) continue;
                oot_extra.ok = 1;
                return oot_extra_say("%s is in the map id=%#llx (a prop, found by its place)", oot_spawned.name, (unsigned long long)props[i]);
            }
            uint64_t wid = 0;
            char how[120];
            if (oot_spawn_walk_find(c, link_actor, &wid, how, sizeof how)) {
                oot_extra.ok = 1;
                return oot_extra_say("%s is in the map id=%#llx (%s)", oot_spawned.name, (unsigned long long)wid, how);
            }
            return oot_extra_say("%s not seen yet", oot_spawned.name);
        }
        int fresh = 0;
        for (int i = 0; i < total; i++) {
            int old = 0;
            for (int j = 0; j < oot_spawned.nseen; j++) old |= oot_spawned.seen[j] == now[i];
            fresh += !old;
        }
        oot_extra.ok = fresh > 0;
        uint64_t first = 0;
        for (int i = 0; i < total && !first; i++) {
            int old = 0;
            for (int j = 0; j < oot_spawned.nseen; j++) old |= oot_spawned.seen[j] == now[i];
            if (!old) first = recomp_load64(c, now[i] + 24);
        }
        if (fresh) return oot_extra_say("%s is in the map id=%#llx", oot_spawned.name, (unsigned long long)first);
        uint64_t wid = 0;
        char how[120];
        if (oot_spawn_walk_find(c, link_actor, &wid, how, sizeof how)) {
            oot_extra.ok = 1;
            return oot_extra_say("%s is in the map id=%#llx (%s)", oot_spawned.name, (unsigned long long)wid, how);
        }
        return oot_extra_say("%s not seen yet", oot_spawned.name);
    }
    char at_name[48] = "";
    float at_xyz[3] = {0}, at_yaw = 0;
    int req98 = 3;
    const int explicit_at = !strcmp(verb, "spawnat");
    char want_map[PH_MAP] = "", name_buf[160];
    if (explicit_at) {   /* (a trailing " map=NAME": refused below when the game is in another map) */
        snprintf(name_buf, sizeof name_buf, "%s", name);
        if (ph_arg_map(name_buf, want_map, sizeof want_map) < 0) return oot_extra_say("spawnat: map=NAME is too long");
        name = name_buf;
    }
    if (explicit_at) {   /* (longshot) arg: NAME x y z yaw, the yaw in radians, forward = (sin, cos) */
        const int got_at = sscanf(name, "%47s %f %f %f %f %d", at_name, &at_xyz[0], &at_xyz[1], &at_xyz[2], &at_yaw, &req98);
        if (got_at != 5 && got_at != 6) return oot_extra_say("spawnat: NAME x y z yaw [REQ98]");
        name = at_name;
    }
    const size_t len = strlen(name);
    if (!len || len > 46) return oot_extra_say("name: an actor name, 1 to 46 characters");
    for (size_t i = 0; i < len; i++) {
        const char ch = name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'))
            return oot_extra_say("name: letters, digits and _ only");
    }
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    const uint64_t mgr = oot_singleton(c, OOT_SPAWN_MGR_SLOT);
    A64Fn create = a64_lookup(0x80392a70ULL);
    if (!mgr || !create) return oot_extra_say("the game's actor manager is not there yet");
    int loading = 0;
    if (oot_gamedata_bool(c, 0xef2b60c2u, &loading) && loading) return oot_extra_say("a map is loading");
    if (want_map[0]) {   /* (read here, on the game's thread, in the call that spawns: no map change can come between) */
        char cur[80] = "?", why[120];
        oot_gamedata_string(c, 0x1d6189dau, cur, sizeof cur);   /* Sequence_CurrentBanc */
        if (!ph_spawn_guard(want_map, cur, 0, why, sizeof why)) {
            hos_log("placeholders: spawn refused: %s", why);
            return oot_extra_say("%s", why);
        }
    }
    const float dist = n > 0 && n <= 400 ? n / 10.0f : 4.0f;
    float lp[3];
    for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
    float fx = oot_load_float(c, link_actor + 816), fz = oot_load_float(c, link_actor + 840);
    const float fl = sqrtf(fx * fx + fz * fz);
    if (!isfinite(fl) || fl < 0.0001f) fx = 0.0f, fz = 1.0f;
    else fx /= fl, fz /= fl;
    float at[3] = {lp[0] + fx * dist, lp[1] + 0.1f, lp[2] + fz * dist};
    float s = -fx, co = -fz;   /* (turned to face Link: his heading + 180 degrees) */
    if (explicit_at) memcpy(at, at_xyz, sizeof at), s = sinf(at_yaw), co = cosf(at_yaw);
    const float rot[9] = {co, 0, s, 0, 1, 0, -s, 0, co};
    if (explicit_at && len > 11 && !strcmp(name + len - 11, "_Dictionary")) {   /* (display placeholders: never a second model at a spot that has one, a banished one is far below it) */
        uint64_t have[4];
        const int nh = oot_walk_near(c, link_actor, at, 0.5f, have, 4);
        char hn[72];
        for (int i = 0; i < nh; i++)
            if (oot_actor_name(c, have[i], hn, sizeof hn) && !strcmp(hn, name) && !oot_ph_going(c, have[i]) && !oot_ph_asked(c, have[i])) {   /* (one being deleted is not "there") */
                oot_extra.ok = 1;
                oot_spawned.name[0] = 0;
                return oot_extra_say("%s is already there id=%#llx (no second one made)", name, (unsigned long long)have[i]);
            }
    }

    oot_spawned.name[0] = 0;
    oot_spawned.nseen = oot_spawn_scan(c, player, name, at, 8.0f, oot_spawned.seen, OOT_SPAWN_SEEN);
    oot_spawned.npseen = !strncmp(name, "Obj_", 4) ? oot_prop_scan(c, player, link_actor, at, 0.5f, oot_spawned.pseen, OOT_SPAWN_SEEN) : 0;
    oot_spawned.nwseen = oot_walk_near(c, link_actor, at, 3.0f, oot_spawned.wseen, OOT_SPAWN_SEEN);
    snprintf(oot_spawned.name, sizeof oot_spawned.name, "%s", name);
    memcpy(oot_spawned.at, at, sizeof at);

    static uint64_t ring;
    static unsigned slot;
    if (!ring) ring = hos_sys_alloc(8 * 128, 16);
    if (!ring) return oot_extra_say("out of memory");
    const uint64_t cell = ring + (slot++ % 8) * 128;
    hos_guest_fill(cell, 0, 128);
    hos_guest_copy(cell + 16, name, len + 1);
    recomp_store64(c, cell, cell + 16);

    unsigned char req[0xa0] = {0};
    memcpy(req, at, sizeof at);
    memcpy(req + 12, rot, sizeof rot);
    const uint64_t scale = recomp_load64(c, OOT_SPAWN_SCALE_SLOT);
    if (scale) {
        const uint64_t lo = recomp_load64(c, scale);
        const uint32_t hi = recomp_load32(c, scale + 8);
        memcpy(req + 0x30, &lo, 8);
        memcpy(req + 0x38, &hi, 4);
    }
    const uint64_t none = recomp_load64(c, OOT_SPAWN_NONE_SLOT);
    memcpy(req + 0x40, &none, 8);
    req[0x98] = (unsigned char)req98;

    const Ctx saved = *c;
    const uint64_t frame = (c->x[31] - 0x200) & ~0xfULL;
    hos_guest_fill(frame, 0, 0x200);
    hos_guest_copy(frame + 0x40, req, sizeof req);
    recomp_store64_sp(c, frame + 8, frame + 0x170);
    c->x[31] = frame;
    c->x[0] = mgr, c->x[1] = cell, c->x[2] = frame + 0x40, c->x[3] = 0, c->x[4] = 1;
    c->x[5] = 0, c->x[6] = 0, c->x[7] = 0;
    create(c);
    const int accepted = (int)(c->x[0] & 1);
    const uint32_t error = recomp_load32(c, frame + 0x170);
    *c = saved;
    hos_log("spawn: %s at %.2f %.2f %.2f (Link %.2f %.2f %.2f, %.1f in front): %s, error code %u", name, at[0], at[1], at[2], lp[0], lp[1], lp[2],
            dist, accepted ? "accepted" : "refused", error);
    if (!accepted) {
        oot_spawned.name[0] = 0;
        return oot_extra_say("refused by the game (error code %u; 3 and 4: no such actor, or its pack could not be had)", error);
    }
    oot_extra.ok = 1;
    oot_extra_say("%s requested at %.1f %.1f %.1f, %.1f in front of Link: accepted", name, at[0], at[1], at[2], dist);
}

/* (longshot) linkpose: "MAP x y z fx fz" (Link's position and heading vector, actor +796 and +816/+840). actorkill ADDR: the life of
   the actor at ADDR (an id spawncheck or enemies gave) set to 0, which skips the game's own death path (no hit, no drop): it is
   refused for an address that is not the actor of a logic object (vtable OOT_DBG_VTABLE) found in the heap round Link's; the objects
   found are remembered (64). */
static uint64_t oot_find_life_of(Ctx *c, uint64_t player, uint64_t actor) {
    static struct { uint64_t actor, obj; } cache[64];
    static unsigned next;
    for (unsigned i = 0; i < 64; i++)
        if (cache[i].actor == actor && cache[i].obj && hos_guest_range(cache[i].obj, 32) && recomp_load64(c, cache[i].obj) == OOT_DBG_VTABLE &&
            recomp_load64(c, cache[i].obj + 24) == actor)
            return cache[i].obj;
    for (int i = 0; i < oot_en_n; i++) {
        const uint64_t obj = oot_en_objs[i];
        if (hos_guest_range(obj, 32) && recomp_load64(c, obj) == OOT_DBG_VTABLE && recomp_load64(c, obj + 24) == actor) {
            cache[next % 64].actor = actor, cache[next % 64].obj = obj, next++;
            return obj;
        }
    }
    if (player < HOS_HEAP_BASE) return 0;
    const uint64_t lo = HOS_HEAP_BASE;
    for (uint64_t off = 0; off < 0x80000000ULL; off += 0x100000) {
        const uint64_t *p = (const uint64_t *)hos_guest_range(lo + off, 0x100000);
        if (!p) continue;
        for (size_t k = 0; k < 0x100000 / 8; k++) {
            if (p[k] != OOT_DBG_VTABLE) continue;
            const uint64_t obj = lo + off + k * 8;
            if (hos_guest_range(obj, 32) && recomp_load64(c, obj + 24) == actor) {
                cache[next % 64].actor = actor, cache[next % 64].obj = obj, next++;
                return obj;
            }
        }
    }
    return 0;
}
static void oot_actor_edit_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *verb, const char *arg) {
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    if (!strcmp(verb, "linkpose")) {
        char map[80] = "?";
        oot_gamedata_string(c, 0x1d6189dau, map, sizeof map);
        for (char *q = map; *q; q++)
            if (*q == ' ') *q = '_';
        float lp[3];
        for (unsigned i = 0; i < 3; i++) lp[i] = oot_load_float(c, link_actor + 796 + i * 4);
        oot_extra.ok = 1;
        return oot_extra_say("%s %.3f %.3f %.3f %.5f %.5f", map, lp[0], lp[1], lp[2], oot_load_float(c, link_actor + 816), oot_load_float(c, link_actor + 840));
    }
    unsigned long long addr = 0;
    if (sscanf(arg, "%llx", &addr) != 1 || addr < HOS_HEAP_BASE) return oot_extra_say("%s: bad arguments", verb);
    const int is_actor = hos_guest_range(addr, 0x340) && recomp_load64(c, addr) == 0x84b45e18ULL && addr != link_actor;
    if (!strcmp(verb, "actorkill")) {
        /* (longshot, display placeholders) actorkill ADDR [NAME x y z]: with a guard the actor must still be that one (listed, that name,
           within 3 m), else it is refused ("no longer": a recycled slot is another actor). An actor with no life component (the table at
           actor +0x270, its +0x2b8, is empty: a display model) cannot die: the game's own delete request is sent for it instead and its
           model hidden (oot_ph_request_kill, oot_ph_hide). Read from the code; to be seen. */
        char want_name[72] = "";
        float want_at[3] = {0};
        const int guarded = sscanf(arg, "%*s %71s %f %f %f", want_name, &want_at[0], &want_at[1], &want_at[2]) == 4;
        if (!is_actor || !oot_actor_listed(c, link_actor, addr)) return oot_extra_say("no longer an actor of the list (not loaded now?): %#llx", addr);
        if (guarded) {
            char have[72] = "";
            const int same = oot_actor_name(c, addr, have, sizeof have) && !strcmp(have, want_name);
            float d2 = 0;
            for (unsigned i = 0; i < 3; i += 2) {   /* (the height is not compared: a held model may be below the world) */
                const float dv = oot_load_float(c, addr + 796 + i * 4) - want_at[i];
                d2 += dv * dv;
            }
            if (!same || !(d2 <= 9.0f)) return oot_extra_say("no longer the same actor: %#llx is %s now", addr, have[0] ? have : "?");
        }
        const uint64_t table = recomp_load64(c, addr + 0x270);
        const uint64_t comp = table >= HOS_HEAP_BASE && hos_guest_range(table, 0x3c0) ? recomp_load64(c, table + 0x2b8) : 0;
        if (comp < HOS_HEAP_BASE) {
            const int asked = oot_ph_request_kill(c, addr);
            oot_ph_hide(c, addr);
            hos_log("placeholders: delete %s %#llx (state %u, flags %#x)", asked ? "requested" : "not requested (no actor system, or already going) for", addr,
                    recomp_load32(c, addr + 0x2c), recomp_load32(c, addr + 0x30));
            oot_extra.ok = 1;
            return oot_extra_say("%#llx has no life component: the game's own delete request %s (flag 0x10000 at +0x30 and the actor system's request list), model hidden; "
                                 "it goes through state 7 to 11 and leaves the list", addr, asked ? "sent" : "not sent (already going, or no actor system)");
        }
    }
    const uint64_t obj = oot_find_life_of(c, player, addr);
    if (!obj) return oot_extra_say("no life component belongs to %#llx", addr);
    const uint64_t rec = recomp_load64(c, obj + 0x1c10);
    if (rec < HOS_HEAP_BASE || !hos_guest_range(rec, 16)) return oot_extra_say("the life of %#llx is not readable", addr);
    recomp_store32(c, rec + 8, 0);
    oot_extra.ok = 1;
    oot_extra_say("life of %#llx set to 0", addr);
}

/* (longshot, the bridge's edit verbs: flagget flagset take pouchset foehurt foehp camera eventinfo yawscan linkpeek linkpoke) Every one is run by the game at
   Link's next update (oot_extra_run), every pointer is checked with hos_guest_range before it is read or written. */
static int oot_flag_hash(const char *s, uint32_t *h) {
    if (!strncmp(s, "0x", 2)) {
        char *end = NULL;
        const unsigned long v = strtoul(s + 2, &end, 16);
        if (end == s + 2 || *end || strlen(s) != 10) return 0;
        return *h = (uint32_t)v, 1;
    }
    if (!*s || strlen(s) > 120) return 0;
    for (const char *q = s; *q; q++)
        if (!isalnum((unsigned char)*q) && *q != '_' && *q != '.' && *q != '-') return 0;
    return *h = oot_murmur(s), 1;
}
#define OOT_FLAG_GAP_MS 4
static int64_t oot_flag_last_write_ns;
/* 1 when a flag write may be made now: none was made in the last OOT_FLAG_GAP_MS (the game's own queue of flag writes
   overflowed, error 2162-0001, under a burst of them from another tool); it also stamps the write */
static int oot_flag_write_gate(void) {
    const int64_t now = hos_now_ns();
    if (oot_flag_last_write_ns && now >= oot_flag_last_write_ns && now - oot_flag_last_write_ns < (int64_t)OOT_FLAG_GAP_MS * 1000000LL) return 0;
    oot_flag_last_write_ns = now;
    return 1;
}
static void oot_flag_run(Ctx *c, const char *verb, const char *full, int n) {
    uint32_t h = 0;
    char arg[128] = "";
    const char *eq = strchr(full, '=');   /* (flagset NAME=VALUE: an Enum's value by its name or #hash) */
    snprintf(arg, sizeof arg, "%.*s", eq ? (int)(eq - full) : (int)strlen(full), full);
    if (!oot_flag_hash(arg, &h)) return oot_extra_say("flag: a name (letters, digits, _ . -) or 0x and 8 hex digits");
    const int set = !strcmp(verb, "flagset");
    int b = 0, iv = 0;
    const int is_bool = oot_gamedata_bool(c, h, &b);
    const int is_int = !is_bool && oot_int_get(c, h, &iv);
    const uint64_t en = !is_bool && !is_int ? oot_gamedata_enum_addr(c, h) : 0;
    if (en) {   /* (an Enum's value is the MurMur3 of its value's name, read as #hash) */
        const uint32_t before = recomp_load32(c, en);
        if (!set) {
            oot_extra.ok = 1;
            return oot_extra_say("%s (enum) = #%08x", arg, before);
        }
        if (!eq || !eq[1]) return oot_extra_say("flag %s is an Enum: set it as NAME=VALUE (the value's name, or #hash)", arg);
        uint32_t want = 0;
        if (eq[1] == '#') {
            if (!oot_enum_value(eq + 1, NULL, 0, &want)) return oot_extra_say("flag %s: #hash is # and 8 hex digits", arg);
        } else {
            for (const char *q = eq + 1; *q; q++)
                if (!isalnum((unsigned char)*q) && *q != '_') return oot_extra_say("flag %s: a value name is letters, digits and _", arg);
            want = oot_murmur(eq + 1);
        }
        if (want == before && !oot_gd_unsaved(c, OOT_GD_ENUMS, 56, h, 0)) {
            oot_extra.ok = 1;
            return oot_extra_say("%s (enum) #%08x -> #%08x (already that: not written)", arg, before, before);
        }
        if (!oot_flag_write_gate()) return oot_extra_say("flag %s: rate-limited (a write was made less than %d ms ago): try again", arg, OOT_FLAG_GAP_MS);
        if (oot_enum_takes(c, h, want) == 0) return oot_extra_say("flag %s: #%08x is not one of this Enum's values (the game's list)", arg, want);
        oot_enum_set(c, h, want);
        oot_extra.ok = 1;
        return oot_extra_say("%s (enum) #%08x -> #%08x", arg, before, recomp_load32(c, en));
    }
    if (eq) return oot_extra_say("flag %s: NAME=VALUE is for an Enum; this one is %s", arg, is_bool ? "a bool" : is_int ? "an int" : "not found");
    if (!is_bool && !is_int) return oot_extra_say("flag %s: not found (neither a bool nor an int in the game's data)", arg);
    if (set) {
        const int before = is_bool ? b : iv;
        if (before == (is_bool ? (n != 0) : n) && !oot_gd_unsaved(c, is_bool ? OOT_GD_BOOLS : OOT_GD_INTS, is_bool ? 24 : 40, h, is_bool)) {
            oot_extra.ok = 1;
            return oot_extra_say("%s (%s) %d -> %d (already that: not written)", arg, is_bool ? "bool" : "int", before, before);
        }
        if (!oot_flag_write_gate()) return oot_extra_say("flag %s: rate-limited (a write was made less than %d ms ago): try again", arg, OOT_FLAG_GAP_MS);
        if (is_bool ? !oot_gamedata_set_bool(c, h, n != 0) : !oot_int_set(c, h, n)) return oot_extra_say("flag %s: could not be written", arg);
        int after = -1;
        if (is_bool) oot_gamedata_bool(c, h, &after);
        else oot_int_get(c, h, &after);
        oot_extra.ok = 1;
        return oot_extra_say("%s (%s) %d -> %d", arg, is_bool ? "bool" : "int", before, after);
    }
    oot_extra.ok = 1;
    oot_extra_say("%s (%s) = %d%s", arg, is_bool ? "bool" : "int", is_bool ? b : iv,
                  oot_gd_unsaved(c, is_bool ? OOT_GD_BOOLS : OOT_GD_INTS, is_bool ? 24 : 40, h, is_bool) ? " (its saved copy differs: the save will not write this value)" : "");
}
/* Bool64bitKey flags (pots, Gold Skulltulas, placed objects: the key is the placement's 64-bit hash). GameDataMgr+0xc58: the
   count (u32) at +0, the entries' pointer at +8, 16 bytes each: the key (u64) at +0, the value (a byte) at +12 (as
   host/oot_state_tap.c hos_oot_gamedata_bool64 reads it). A key not in the table is not added: only a record the game made
   (or a seed appended) can be set. arg: the key as decimal or 0x and hex. */
#define OOT_BOOL64 0xc58ULL
static int oot_flag64_parse(const char *s, uint64_t *key) {
    if (!*s || strlen(s) > 20) return 0;
    char *end = NULL;
    const int hex = !strncmp(s, "0x", 2) || !strncmp(s, "0X", 2);
    for (const char *q = hex ? s + 2 : s; *q; q++)
        if (!(hex ? isxdigit((unsigned char)*q) : isdigit((unsigned char)*q))) return 0;
    if (hex && !s[2]) return 0;
    const unsigned long long v = strtoull(s, &end, hex ? 16 : 10);
    if (!end || *end || !v) return 0;
    return *key = v, 1;
}
static uint64_t oot_bool64_find(Ctx *c, uint64_t mgr, uint64_t key, uint32_t *index, uint32_t *count) {
    *count = recomp_load32(c, mgr + OOT_BOOL64);
    const uint64_t entries = recomp_load64(c, mgr + OOT_BOOL64 + 8);
    if (!*count || *count > (1u << 20) || entries < HOS_HEAP_BASE || !hos_guest_range(entries, (uint64_t)*count * 16)) return 0;
    for (uint32_t i = 0; i < *count; i++)
        if (recomp_load64(c, entries + (uint64_t)i * 16) == key) return *index = i, entries + (uint64_t)i * 16;
    return 0;
}
static void oot_flag64_run(Ctx *c, const char *verb, const char *arg, int n) {
    uint64_t key = 0;
    if (!oot_flag64_parse(arg, &key)) return oot_extra_say("flag64: the 64-bit key, decimal or 0x and hex");
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    if (!mgr) return oot_extra_say("the game's data is not there yet (no save loaded)");
    uint32_t index = 0, count = 0;
    const uint64_t rec = oot_bool64_find(c, mgr, key, &index, &count);
    if (!rec) return oot_extra_say("flag64 %#llx: not found (%u keys in the table)", (unsigned long long)key, count);
    const int before = recomp_load8(c, rec + 12) != 0;
    if (!strcmp(verb, "flag64set")) {
        const int want = n != 0;
        if (before == want && ((int8_t)recomp_load8(c, rec + 13) < 0 || ((recomp_load8(c, rec + 14) & 2) != 0) == want)) {
            oot_extra.ok = 1;
            return oot_extra_say("%#llx (bool64) %d -> %d (already that: not written)", (unsigned long long)key, before, before);
        }
        if (!oot_flag_write_gate()) return oot_extra_say("flag64 %#llx: rate-limited (a write was made less than %d ms ago): try again", (unsigned long long)key, OOT_FLAG_GAP_MS);
        recomp_store8(c, rec + 12, (uint8_t)want);   /* (as the game's apply of a 64-bit flag, f_80bc5a70: the value at +12; when the save */
        if ((int8_t)recomp_load8(c, rec + 13) >= 0)    /* index at +13 is not -1, bits 0-1 of +14 (2 for a set flag), which the save reads; */
            recomp_store8(c, rec + 14, (uint8_t)((recomp_load8(c, rec + 14) & 0xfc) | (want ? 2 : 0)));
        recomp_store32(c, mgr + OOT_BOOL64 + 0x50, recomp_load32(c, mgr + OOT_BOOL64 + 0x50) | recomp_load32(c, rec + 8));   /* the container's mask) */
        oot_extra.ok = 1;
        return oot_extra_say("%#llx (bool64) %d -> %d", (unsigned long long)key, before, recomp_load8(c, rec + 12) != 0);
    }
    oot_extra.ok = 1;
    oot_extra_say("%#llx (bool64) = %d", (unsigned long long)key, before);
}
/* savehere / saveinfo: the game's save request f_80bc72d0 (the one the transitions, the System menu's Save and the
   start-up make) made again with the arguments of one it made before (oot_save_ring, noted by hos_oot_trace_save), on the
   game's own thread at Link's update: the save manager queues it and writes progress.sav as it does for any of them, from the
   state of this moment (Link's place and the flags). It takes the newest request that was not a map transition, else the
   newest. arg "REASON MODE" changes the two numbers (x1, x2) of the request it copies, "transition" copies the newest transition
   request, "#K" the K-th newest one saveinfo lists. Nothing is made up: with no request noted yet (no save since the start) there
   is nothing to copy and it says so. A tester run (22 Nov) saw the start-up's request (reason 4 mode 1) taken (result 1) but
   progress.sav not rewritten in 20 s: that request is not a progress save, so the client tries the others in turn. */
static void oot_save_run(Ctx *c, const char *verb, const char *arg) {
    const unsigned total = __atomic_load_n(&oot_save_total, __ATOMIC_ACQUIRE);
    if (!strcmp(verb, "saveinfo")) {
        char line[190] = "";
        for (unsigned k = 0; k < OOT_SAVE_RING && k < total && strlen(line) < 120; k++) {
            const unsigned i = (total - 1 - k) % OOT_SAVE_RING;
            const size_t len = strlen(line);
            snprintf(line + len, sizeof line - len, "%s[#%u reason %u mode %u %s %llx]", k ? " " : "", k + 1, (unsigned)oot_save_ring[i].x[1], (unsigned)oot_save_ring[i].x[2],
                     oot_save_ring[i].transition ? "transition" : "other", (unsigned long long)oot_save_ring[i].caller);
        }
        oot_extra.ok = 1;
        return oot_extra_say("%u save requests noted since the start, newest first: %s", total, total ? line : "none");
    }
    if (!total) return oot_extra_say("no save request of the game's own has been noted since the start, so there is nothing to copy (a transition or the System menu's Save makes one)");
    A64Fn request = a64_lookup(0x80bc72d0ULL);
    if (!request) return oot_extra_say("the game's save request (f_80bc72d0) is not in this build");
    unsigned pick = (total - 1) % OOT_SAVE_RING, nth = 0;
    const int want_transition = !strcmp(arg, "transition");
    for (unsigned k = 0; k < OOT_SAVE_RING && k < total; k++) {
        const unsigned i = (total - 1 - k) % OOT_SAVE_RING;
        if (oot_save_ring[i].transition == want_transition) {
            pick = i;
            break;
        }
    }
    unsigned reason = 0, mode = 0;
    if (arg[0] == '#') {   /* (#K: the K-th newest request saveinfo lists) */
        if (sscanf(arg + 1, "%u", &nth) != 1 || !nth || nth > OOT_SAVE_RING || nth > total) return oot_extra_say("savehere #K: K from 1 to %u (saveinfo lists them)", total < OOT_SAVE_RING ? total : OOT_SAVE_RING);
        pick = (total - nth) % OOT_SAVE_RING;
    }
    uint64_t x[8];
    memcpy(x, oot_save_ring[pick].x, sizeof x);
    if (arg[0] && arg[0] != '#' && !want_transition) {
        if (sscanf(arg, "%u %u", &reason, &mode) != 2 || reason > 64 || mode > 64) return oot_extra_say("savehere: none, transition, #K, or REASON MODE (whole numbers, as saveinfo lists them)");
        x[1] = reason, x[2] = mode;
    }
    const Ctx saved = *c;
    c->x[31] = (c->x[31] - 0x200) & ~0xfULL;
    for (unsigned i = 0; i < 8; i++) c->x[i] = x[i];
    c->x[30] = 0;
    oot_save_replaying = 1;
    request(c);
    oot_save_replaying = 0;
    const uint64_t result = c->x[0];
    *c = saved;
    hos_log("bridge: save here: request reason %u mode %u made again (copied from one noted %.1f s ago), result %#llx", (unsigned)x[1], (unsigned)x[2],
            (double)(hos_now_ns() - oot_save_ring[pick].at_ns) / 1e9, (unsigned long long)result);
    oot_extra.ok = 1;
    oot_extra_say("save requested: reason %u mode %u (a %s request copied), result %#llx; whether it reaches the disk is seen in the save folder (the client's save here watches it)", (unsigned)x[1],
                  (unsigned)x[2], oot_save_ring[pick].transition ? "transition" : "non-transition", (unsigned long long)result);
}
/* flaglist: every bool and every int of GameDataMgr, by walking its (hash, index) tables as oot_gamedata_set_bool and
   oot_gamedata_int_addr look one up: the bools' at +32 (size +44, entries +24, count +16, 24 bytes, value at +22), the ints'
   in the box at +0xc8 (table +24, size +36, entries +16, count +8, 40 bytes, value at +0x1c). Written to oot_fl_json as the
   inside of a JSON object: for each kind its count, the hashes as one string of 8 hex digits each, and the values in the
   same order (bools a string of 0 and 1, ints an array). arg "bool" or "int" lists one kind only. Names are not in the
   game's data, only their MurMur3 hashes: a client matches names it knows by hashing them (scripts/longshot_bridge.py). */
#define OOT_FL_MAX 65536
static char oot_fl_json[OOT_FL_MAX * 21 + 256];
const char *hos_oot_flags_json(void) { return oot_fl_json; }
static size_t oot_fl_kind(Ctx *c, size_t used, const char *kind, uint64_t table, uint32_t size, uint64_t entries, uint32_t count, unsigned stride, unsigned at, int is_bool) {
    const size_t cap = sizeof oot_fl_json;
    if (!table || !entries || !size || size > (1u << 22)) return used + (size_t)snprintf(oot_fl_json + used, cap - used, "%s\"%s\":null", used ? "," : "", kind);
    used += (size_t)snprintf(oot_fl_json + used, cap - used, "%s\"%s\":{\"hashes\":\"", used ? "," : "", kind);
    unsigned listed = 0;
    for (uint32_t slot = 0; slot < size && listed < OOT_FL_MAX && used + 40 < cap; slot++) {
        const uint32_t key = recomp_load32(c, table + slot * 8ULL), index = recomp_load32(c, table + slot * 8ULL + 4);
        if (!key || index >= count) continue;
        used += (size_t)snprintf(oot_fl_json + used, cap - used, "%08x", key);
        listed++;
    }
    used += (size_t)snprintf(oot_fl_json + used, cap - used, "\",\"values\":%s", is_bool ? "\"" : "[");
    unsigned k = 0;
    for (uint32_t slot = 0; slot < size && k < listed && used + 16 < cap; slot++) {
        const uint32_t key = recomp_load32(c, table + slot * 8ULL), index = recomp_load32(c, table + slot * 8ULL + 4);
        if (!key || index >= count) continue;
        const uint64_t a = entries + index * (uint64_t)stride + at;
        if (is_bool) oot_fl_json[used++] = (recomp_load8(c, a) & 1) ? '1' : '0';
        else used += (size_t)snprintf(oot_fl_json + used, cap - used, "%s%d", k ? "," : "", (int32_t)recomp_load32(c, a));
        k++;
    }
    return used + (size_t)snprintf(oot_fl_json + used, cap - used, "%s,\"count\":%u}", is_bool ? "\"" : "]", listed);
}
/* the Bool64bitKey records as "bool64":{"keys":16 hex digits each,"values":"0" and "1","count":N} in the same order */
static size_t oot_fl_keys(Ctx *c, uint64_t mgr, size_t used) {
    const size_t cap = sizeof oot_fl_json;
    const uint32_t count = recomp_load32(c, mgr + OOT_BOOL64);
    const uint64_t entries = recomp_load64(c, mgr + OOT_BOOL64 + 8);
    if (!count || count > (1u << 20) || entries < HOS_HEAP_BASE || !hos_guest_range(entries, (uint64_t)count * 16))
        return used + (size_t)snprintf(oot_fl_json + used, cap - used, "%s\"bool64\":null", used ? "," : "");
    used += (size_t)snprintf(oot_fl_json + used, cap - used, "%s\"bool64\":{\"keys\":\"", used ? "," : "");
    uint32_t listed = 0;
    for (uint32_t i = 0; i < count && used + 40 < cap; i++, listed++)
        used += (size_t)snprintf(oot_fl_json + used, cap - used, "%016llx", (unsigned long long)recomp_load64(c, entries + (uint64_t)i * 16));
    used += (size_t)snprintf(oot_fl_json + used, cap - used, "\",\"values\":\"");
    for (uint32_t i = 0; i < listed && used + 16 < cap; i++) oot_fl_json[used++] = recomp_load8(c, entries + (uint64_t)i * 16 + 12) ? '1' : '0';
    return used + (size_t)snprintf(oot_fl_json + used, cap - used, "\",\"count\":%u}", listed);
}
static void oot_flags_run(Ctx *c, const char *arg, int n) {
    (void)n;
    const uint64_t mgr = oot_singleton(c, OOT_GAMEDATA_SLOT);
    oot_fl_json[0] = 0;
    if (!mgr) return oot_extra_say("the game's data is not there yet (no save loaded)");
    const int only = !strcmp(arg, "bool") || !strcmp(arg, "int") || !strcmp(arg, "bool64");
    const int bools = !only || !strcmp(arg, "bool"), ints = !only || !strcmp(arg, "int"), keys = !only || !strcmp(arg, "bool64");
    size_t used = 0;
    if (bools)
        used = oot_fl_kind(c, used, "bools", recomp_load64(c, mgr + 32), recomp_load32(c, mgr + 44), recomp_load64(c, mgr + 24),
                           recomp_load32(c, mgr + 16), 24, 22, 1);
    if (ints) {
        const uint64_t box = mgr + 0xc8;
        used = oot_fl_kind(c, used, "ints", recomp_load64(c, box + 24), recomp_load32(c, box + 36), recomp_load64(c, box + 16),
                           recomp_load32(c, box + 8), 40, 0x1c, 0);
    }
    if (keys) used = oot_fl_keys(c, mgr, used);
    oot_extra.ok = 1;
    oot_extra_say("%zu bytes", used);
}
static void oot_take_run(Ctx *c, const char *verb, const char *arg, int n) {
    const uint32_t song = oot_song_flag(arg);
    if (!strcmp(verb, "take") && song) {
        if (!oot_gamedata_set_bool(c, song, 0)) return oot_extra_say("song %s: flag unavailable", arg);
        oot_extra.ok = 1;
        return oot_extra_say("%s unlearned", arg);
    }
    char alias[64] = "";
    const char *spellings[2] = {arg, oot_mask_alias(arg, alias, sizeof alias) ? alias : NULL};
    int total = 0, status = 0;
    for (unsigned k = 0; k < 2; k++) {
        if (!spellings[k]) continue;
        const int have = oot_pouch_count(c, spellings[k]);
        if (have < 0) return oot_extra_say("the pouch is not ready (no save loaded)");
        if (have == 0) continue;
        total += have;
        int delta = -have;
        if (!strcmp(verb, "pouchset")) delta = n - have;
        else if (n > 0 && n < have) delta = -n;
        if (delta) status = oot_pouch_change(c, spellings[k], delta);
        if (!strcmp(verb, "pouchset")) break;
    }
    if (!strcmp(verb, "pouchset") && total == 0 && n > 0) status = oot_pouch_change(c, arg, n);
    int now = 0;
    for (unsigned k = 0; k < 2; k++) {
        const int held = spellings[k] ? oot_pouch_count(c, spellings[k]) : 0;
        if (held > 0) now += held;
    }
    oot_extra.ok = 1;
    oot_extra_say("%s: had %d, now %d (event status %d)", arg, total, now, status);
}
static int oot_foe_life(Ctx *c, uint64_t player, uint64_t actor, uint64_t *rec, uint64_t *max_rec) {
    const uint64_t obj = oot_find_life_of(c, player, actor);
    if (!obj) return 0;
    *rec = recomp_load64(c, obj + 0x1c10), *max_rec = recomp_load64(c, obj + 0x1c18);
    return *rec >= HOS_HEAP_BASE && hos_guest_range(*rec, 16) && *max_rec >= HOS_HEAP_BASE && hos_guest_range(*max_rec, 16);
}
static void oot_foe_run(Ctx *c, uint64_t link_actor, uint64_t player, const char *verb, const char *arg, int n) {
    unsigned long long addr = 0;
    if (sscanf(arg, "%llx", &addr) != 1 || addr < HOS_HEAP_BASE || addr == link_actor) return oot_extra_say("%s: an actor address (the id of enemies)", verb);
    uint64_t rec, max_rec;
    if (!oot_foe_life(c, player, addr, &rec, &max_rec)) return oot_extra_say("no readable life component belongs to %#llx", addr);
    const int cur = (int32_t)recomp_load32(c, rec + 8), max = (int32_t)recomp_load32(c, max_rec + 8);
    if (cur < 0 || cur > 100000 || max < 0 || max > 100000) return oot_extra_say("the life of %#llx reads %d/%d: not plausible, left alone", addr, cur, max);
    int to = cur - n;
    if (!strcmp(verb, "foehp")) to = n;
    if (to < 0) to = 0;
    recomp_store32(c, rec + 8, (uint32_t)to);
    oot_extra.ok = 1;
    oot_extra_say("%#llx life %d/%d -> %d/%d", addr, cur, max, to, max);
}

static struct {
    int mode;   /* 0 off, 1 keep the game's eye and turn (yaw, pitch), 2 keep the eye and look at a point, 3 eye and target given,
                   4 keep the eye and follow an actor */
    double eye[3], target[3], yaw, pitch;
    uint64_t actor;
} oot_cam;
static SRWLOCK oot_view_lock = SRWLOCK_INIT;
static int oot_actor_ok(Ctx *c, uint64_t a);
static void oot_cam_run(Ctx *c, uint64_t link_actor, const char *arg) {
    char word[16] = "";
    double v[6] = {0};
    unsigned long long addr = 0;
    if (sscanf(arg, "%15s", word) != 1) return oot_extra_say("camera: off | aim YAW PITCH | look X Y Z | at EX EY EZ TX TY TZ | follow ADDR (radians; yaw 0 toward +z, pi/2 toward +x, pitch up positive)");
    const char *rest = arg + strlen(word);
    AcquireSRWLockExclusive(&oot_view_lock);
    int ok = 1;
    if (!strcmp(word, "off")) oot_cam.mode = 0;
    else if (!strcmp(word, "aim") && sscanf(rest, "%lf %lf", &v[0], &v[1]) == 2 && isfinite(v[0]) && isfinite(v[1])) {
        oot_cam.mode = 1, oot_cam.yaw = v[0] + 3.14159265358979323846, oot_cam.pitch = -fmax(-1.55, fmin(1.55, v[1]));
    } else if (!strcmp(word, "look") && sscanf(rest, "%lf %lf %lf", &v[0], &v[1], &v[2]) == 3 && isfinite(v[0] + v[1] + v[2])) {
        oot_cam.mode = 2, memcpy(oot_cam.target, v, 3 * sizeof v[0]);
    } else if (!strcmp(word, "at") && sscanf(rest, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 && isfinite(v[0] + v[1] + v[2] + v[3] + v[4] + v[5])) {
        oot_cam.mode = 3, memcpy(oot_cam.eye, v, 3 * sizeof v[0]), memcpy(oot_cam.target, v + 3, 3 * sizeof v[0]);
    } else if (!strcmp(word, "follow") && sscanf(rest, "%llx", &addr) == 1 && oot_actor_ok(c, addr) && addr != link_actor) {
        oot_cam.mode = 4, oot_cam.actor = addr;
    } else ok = 0;
    ReleaseSRWLockExclusive(&oot_view_lock);
    if (!ok) return oot_extra_say("camera: bad arguments (or not an actor): off | aim YAW PITCH | look X Y Z | at EX EY EZ TX TY TZ | follow ADDR");
    oot_extra.ok = 1;
    oot_extra_say("camera %s (the picture only: the game's own camera and Link are not touched)", word);
}

static char oot_ev_request[64], oot_ev_timeline[64];
static volatile int64_t oot_ev_request_at, oot_ev_timeline_at;
static volatile unsigned oot_ev_count;
static void oot_ev_note(Ctx *c, uint64_t p, int timeline) {
    char *to = timeline ? oot_ev_timeline : oot_ev_request;
    if (p < HOS_HEAP_BASE || !hos_guest_range(p, 2)) return;
    size_t i = 0;
    for (; i + 1 < sizeof oot_ev_request; i++) {
        if (!hos_guest_range(p + i, 1)) break;
        to[i] = (char)recomp_load8(c, p + i);
        if ((unsigned char)to[i] < 32 || to[i] == '"' || to[i] == '\\') break;
    }
    to[i] = 0;
    if (timeline) oot_ev_timeline_at = hos_now_ns();
    else oot_ev_request_at = hos_now_ns(), oot_ev_count++;
}
static void oot_event_run(Ctx *c) {
    const int64_t now = hos_now_ns();
    const int playing = oot_event_playing(c) ? 1 : 0;
    oot_extra.ok = 1;
    oot_extra_say("{\"playing\":%d,\"request\":\"%s\",\"request_ms_ago\":%lld,\"timeline\":\"%s\",\"timeline_ms_ago\":%lld,\"requests\":%u}", playing,
                  oot_ev_request, oot_ev_request_at ? (long long)((now - oot_ev_request_at) / 1000000) : -1, oot_ev_timeline,
                  oot_ev_timeline_at ? (long long)((now - oot_ev_timeline_at) / 1000000) : -1, oot_ev_count);
}

static int oot_actor_pos(Ctx *c, uint64_t a, float p[3]) {
    if (!oot_actor_ok(c, a)) return 0;
    for (unsigned i = 0; i < 3; i++)
        if (!isfinite(p[i] = oot_load_float(c, a + 796 + i * 4))) return 0;
    return 1;
}
#define OOT_ACTOR_VT 0x84b45e18ULL   /* (an actor's vtable: Link's, any actor's of the list) */
#define OOT_BAN_MAX 96
static struct {
    uint64_t actor;
    int left;
    char name[48]; /* (a lasting ban, display placeholders: the name the actor had; it is let go when the slot holds another name) */
} oot_ban[OOT_BAN_MAX];
static int oot_actor_ok(Ctx *c, uint64_t a);
static int oot_prop_scan(Ctx *c, uint64_t player, uint64_t skip, const float at[3], float radius, uint64_t *out, int cap) {
    int n = 0;
    if (player < HOS_HEAP_BASE) return 0;
    const uint64_t lo = HOS_HEAP_BASE;
    for (uint64_t off = 0; off < 0x80000000ULL && n < cap; off += 0x100000) {
        const uint64_t *p = (const uint64_t *)hos_guest_range(lo + off, 0x100000);
        if (!p) continue;
        for (size_t k = 0; k < 0x100000 / 8 && n < cap; k++) {
            if (p[k] != OOT_ACTOR_VT) continue;
            const uint64_t a = lo + off + k * 8;
            if (a == skip || !hos_guest_range(a, 0x340)) continue;
            float d2 = 0;
            for (unsigned i = 0; i < 3; i++) {
                const float v = oot_load_float(c, a + 796 + i * 4), dv = v - at[i];
                d2 += dv * dv;
            }
            if (!(d2 <= radius * radius)) continue;
            out[n++] = a;
        }
    }
    return n;
}
static void oot_actor_put_pos(Ctx *c, uint64_t a, const float p[3], int with_yaw, float yaw) {
    for (unsigned i = 0; i < 3; i++) {
        uint32_t bits;
        memcpy(&bits, &p[i], 4);
        recomp_store32(c, a + 796 + i * 4, bits);
    }
    if (!with_yaw) return;
    const float sn = sinf(yaw), cs = cosf(yaw), m[9] = {cs, 0, sn, 0, 1, 0, -sn, 0, cs};
    for (unsigned i = 0; i < 9; i++) {
        uint32_t bits;
        memcpy(&bits, &m[i], 4);
        recomp_store32(c, a + 808 + i * 4, bits);
    }
}
static int oot_actor_ok(Ctx *c, uint64_t a) { return a >= HOS_HEAP_BASE && hos_guest_range(a, 0x340) && recomp_load64(c, a) == OOT_ACTOR_VT; }
/* an actor onto the banish list: every update its height is written -5000 for 400 updates (oot_ban_tick; 0 when the list is full or a is
   not an actor or is Link) */
static int oot_ban_actor(Ctx *c, uint64_t link_actor, uint64_t a, int lasting) {
    if (!oot_actor_ok(c, a) || a == link_actor) return 0;
    int at = -1;
    for (int i = 0; i < OOT_BAN_MAX && at < 0; i++)
        if (oot_ban[i].left > 0 && oot_ban[i].actor == a) at = i;
    for (int i = 0; i < OOT_BAN_MAX && at < 0; i++)
        if (oot_ban[i].left <= 0) at = i;
    if (at < 0) return 0;
    oot_ban[at].actor = a, oot_ban[at].left = lasting ? 0x3fffffff : 400;   /* (lasting: every update until the map changes, which clears the table: a 400-update ban ran out and the model snapped back) */
    oot_ban[at].name[0] = 0;
    if (lasting) oot_actor_name(c, a, oot_ban[at].name, sizeof oot_ban[at].name);
    const float below[3] = {oot_load_float(c, a + 796), -5000.0f, oot_load_float(c, a + 804)};
    oot_actor_put_pos(c, a, below, 0, 0);
    return 1;
}
/* every ban of a dropped (the slot holds a new actor now, or the worker has confirmed the old one gone); 1 when one was there */
static int oot_ban_forget(uint64_t a) {
    int had = 0;
    for (int i = 0; i < OOT_BAN_MAX; i++)
        if (oot_ban[i].left > 0 && oot_ban[i].actor == a) oot_ban[i].left = 0, had = 1;
    return had;
}
/* (longshot, display placeholders) phsync: one look at the game's actor list for the placeholder worker (host/control_placeholders.inc), and its
   requests. arg: requests joined with ';', each "OP ADDR NAME X Z" (the address, the name it had when made, the place it was made at; at most
   16). OP p: probe; k: send the game's delete request (oot_ph_request_kill: the bit and the request list; sent again on every k, which the
   game's queue function allows) and hide it; h: the fallback when a delete did not take in time: the request taken back (oot_ph_unask), hidden
   and held below the world (the banish, keyed by address and name, dropped when the slot holds a new actor or the game destroys it after
   all); g: forget a hold. A request is refused ("other") when the address is not an actor, has another name or is more than 3 m from X Z in
   the ground plane (not the height); "gone" when it is not an actor. The answer, to a side buffer (hos_oot_ph_text):
   "E ID ST STATE Y HIDDEN FLAGS" per p, k and h request in order (ST: listed, going = state 7 to 11, unlisted = an actor in memory but not in
   the list, gone, other, killed = the request sent now, held, refused; FLAGS the raw word at +0x30), "O ID NAME STATE X Y Z HIDDEN FLAGS" for
   each other `*_Dictionary` actor of the list, "T total drawn walked
   walk_us". One list walk (a few thousand reads) whatever the number of requests. Read from the code; the walk itself was timed in a game
   (0.3 to 0.6 ms). */
static char oot_ph_text[8192];
size_t hos_oot_ph_text(char *out, size_t cap) {
    return (size_t)snprintf(out, cap, "%s", oot_ph_text);
}
static void oot_ph_run(Ctx *c, uint64_t link_actor, const char *arg) {
    oot_ph_text[0] = 0;
    if (!link_actor || recomp_load64(c, link_actor) != 0x84b45e18ULL) return oot_extra_say("Link is not there");
    struct { char op; uint64_t addr; char name[72]; float x, z; } rq[16];
    int nr = 0;
    for (const char *p = arg; *p && nr < 16;) {
        const char *e = strchr(p, ';');
        char one[200];
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        snprintf(one, sizeof one, "%.*s", (int)(len < sizeof one - 1 ? len : sizeof one - 1), p);
        p += len + (e ? 1 : 0);
        char op = 0;
        unsigned long long addr = 0;
        if (sscanf(one, " %c %llx %71s %f %f", &op, &addr, rq[nr].name, &rq[nr].x, &rq[nr].z) != 5 || !strchr("pkhg", op)) return oot_extra_say("phsync: OP ADDR NAME X Z;...");
        rq[nr].op = op, rq[nr].addr = addr;
        nr++;
    }
    int closed = 0;
    const int64_t t0 = hos_now_ns();
    const int n = oot_actor_walk(c, link_actor, oot_walk_buf, OOT_WALK_MAX, &closed);
    if (!n) return oot_extra_say("phsync: Link's list node did not point back at him");
    size_t used = 0;
#define PH_OUT(...) (used += used < sizeof oot_ph_text ? (size_t)snprintf(oot_ph_text + used, sizeof oot_ph_text - used, __VA_ARGS__) : 0)
    int asked = 0, held = 0;
    for (int i = 0; i < nr; i++) {
        if (rq[i].op == 'g') {   /* (forget a hold: the slot may be another actor's, even a new model of ours, by now) */
            for (int b = 0; b < OOT_BAN_MAX; b++)
                if (oot_ban[b].left > 0 && oot_ban[b].actor == rq[i].addr) oot_ban[b].left = 0;
            PH_OUT("G %#llx\n", (unsigned long long)rq[i].addr);
            continue;
        }
        const uint64_t a = rq[i].addr;
        const char *st = "gone";
        int state = 0, hidden = -1;
        float y = 0;
        if (oot_ph_valid(c, a) && a != link_actor) {
            char have[72] = "";
            const float dx = oot_load_float(c, a + 796) - rq[i].x, dz = oot_load_float(c, a + 804) - rq[i].z;
            int listed = 0;
            for (int k = 0; k < n && !listed; k++) listed = oot_walk_buf[k] == a;
            state = (int)recomp_load32(c, a + 0x2c), y = oot_load_float(c, a + 800), hidden = oot_ph_hidden(c, a);
            if (!oot_actor_name(c, a, have, sizeof have) || strcmp(have, rq[i].name) || !(dx * dx + dz * dz <= 9.0f)) st = "other";
            else if (rq[i].op == 'k') {
                if (oot_ph_going(c, a)) st = "going";
                else if (oot_ph_request_kill(c, a)) {
                    st = "killed", asked++;
                    hos_log("placeholders: delete requested %s %#llx (state %d, flags now %#x)", rq[i].name, (unsigned long long)a, state, recomp_load32(c, a + 0x30));
                } else st = "refused";
                oot_ph_hide(c, a);
                hidden = oot_ph_hidden(c, a);
            } else if (rq[i].op == 'h') {   /* (the fallback: the request taken back, so no half-made destroy is left for the map's unload, then hide and banish) */
                if (oot_ph_going(c, a)) st = "going";
                else {
                    oot_ph_unask(c, a);
                    oot_ph_hide(c, a);
                    if (oot_ban_actor(c, link_actor, a, 1)) st = "held", held++;
                    else st = "refused";
                    hos_log("placeholders: %s %#llx did not go (state %d, flags now %#x): request taken back, %s", rq[i].name, (unsigned long long)a, state,
                            recomp_load32(c, a + 0x30), !strcmp(st, "held") ? "held hidden below the world" : "the banish list is full: hidden only");
                }
                hidden = oot_ph_hidden(c, a);
                y = oot_load_float(c, a + 800);
            } else st = oot_ph_going(c, a) ? "going" : listed ? "listed" : "unlisted";
        }
        PH_OUT("E %#llx %s %d %.3f %d %#x\n", (unsigned long long)a, st, state, (double)y, hidden, oot_ph_valid(c, a) ? recomp_load32(c, a + 0x30) : 0u);
    }
    int total = 0, drawn = 0, others = 0;
    for (int k = 0; k < n; k++) {
        const uint64_t a = oot_walk_buf[k];
        char name[72];
        if (a == link_actor || !hos_guest_range(a, 0x540) || !oot_actor_name(c, a, name, sizeof name)) continue;
        const size_t len = strlen(name);
        if (len < 11 || strcmp(name + len - 11, "_Dictionary")) continue;
        float pos[3];
        for (unsigned q = 0; q < 3; q++) pos[q] = oot_load_float(c, a + 796 + q * 4);
        const int hidden = oot_ph_hidden(c, a), going = oot_ph_going(c, a);
        const int is_drawn = !going && hidden != 1 && pos[1] > -1000.0f;
        total++, drawn += is_drawn;
        int asked_for = 0;
        for (int i = 0; i < nr; i++) asked_for |= rq[i].op != 'g' && rq[i].addr == a;
        if (asked_for || others >= 16) continue;
        others++;
        PH_OUT("O %#llx %s %d %.3f %.3f %.3f %d %#x\n", (unsigned long long)a, name, (int)recomp_load32(c, a + 0x2c), (double)pos[0], (double)pos[1], (double)pos[2], hidden,
               recomp_load32(c, a + 0x30));
    }
    PH_OUT("T %d %d %d %.1f\n", total, drawn, n, (hos_now_ns() - t0) / 1e3);
#undef PH_OUT
    oot_extra.ok = 1;
    oot_extra_say("%d request(s): %d delete(s) asked, %d held; %d display actor(s) in the list, %d drawn", nr, asked, held, total, drawn);
}
/* (longshot, display placeholders) The banish list's tick, at every update of Link: an actor on it is held below the world (its height
   written -5000) while its slot still holds the same name and the game is not destroying it; a change of map (Link's actor or the map
   name changes) empties the list, since its addresses are another map's actors by then. Nothing is read or written while the list is empty */
static void oot_ban_tick(Ctx *c, uint64_t link_actor) {
    static uint64_t last_link;
    static char last_map[80];
    static unsigned ticks;
    int any = 0;
    for (int i = 0; i < OOT_BAN_MAX; i++) any |= oot_ban[i].left > 0;
    if (!any) {
        last_link = 0;
        return;
    }
    int moved = last_link && link_actor != last_link;
    last_link = link_actor;
    if (ticks++ % 15 == 0) {
        char m[80] = "";
        oot_gamedata_string(c, 0x1d6189dau, m, sizeof m);
        if (last_map[0] && strcmp(m, last_map)) moved = 1;
        snprintf(last_map, sizeof last_map, "%s", m);
    }
    if (moved) {
        memset(oot_ban, 0, sizeof oot_ban);
        hos_log("placeholders: the map changed, the banish list cleared");
        return;
    }
    for (int i = 0; i < OOT_BAN_MAX; i++) {
        if (oot_ban[i].left <= 0) continue;
        oot_ban[i].left--;
        if (!oot_actor_ok(c, oot_ban[i].actor)) continue;
        if (oot_ban[i].name[0]) {
            char have[48] = "";
            if (!oot_actor_name(c, oot_ban[i].actor, have, sizeof have) || strcmp(have, oot_ban[i].name)) {
                oot_ban[i].left = 0;
                hos_log("placeholders: ban of %#llx let go: the slot holds %s now", (unsigned long long)oot_ban[i].actor, have[0] ? have : "?");
                continue;
            }
            if (oot_ph_going(c, oot_ban[i].actor)) {   /* (the game is destroying it after all: its memory is not ours to write any more) */
                oot_ban[i].left = 0;
                hos_log("placeholders: ban of %#llx let go: the game is destroying it (state %u)", (unsigned long long)oot_ban[i].actor,
                        recomp_load32(c, oot_ban[i].actor + 0x2c));
                continue;
            }
        }
        const float below[3] = {oot_load_float(c, oot_ban[i].actor + 796), -5000.0f, oot_load_float(c, oot_ban[i].actor + 804)};
        oot_actor_put_pos(c, oot_ban[i].actor, below, 0, 0);
    }
}

static void oot_update_player_cheats(Ctx *c, uint64_t actor, uint64_t components) {
    int rx_option(int id, int otherwise);
    static uint64_t flying_actor, marked_actor, marked_controller;
    static int64_t last_tick, last_player_tick;
    static float target[3], velocity[3], mark[3], yaw;
    oot_perf_pose(c, actor);
    int flying = rx_option(HOS_OPT_CHEAT_FLIGHT, 0) > 0;
    /* An event that takes Link (a map change he flew into, the age toggle's, a cutscene) waits for him to stand, and the
       flight holds him in the air: the screen the event had faded stayed black until the flight was switched off, and a
       second request met "waits until the current event ends". While an event plays he is let go and lands; the flight
       takes him again, from where he then stands, when it has ended. */
    if (flying && oot_event_playing(c)) flying = 0;
    if (!flying) flying_actor = 0;
    const int64_t now = hos_now_ns();
    __atomic_store_n(&flight_player_seen, now, __ATOMIC_RELAXED);
    if (marked_actor != actor || now - last_player_tick > 2000000000LL) marked_controller = 0;
    last_player_tick = now;
    int action = rx_option(HOS_OPT_CHEAT_ACTION, 0);
    if (!action) action = __atomic_exchange_n(&hos_oot_live_action, 0, __ATOMIC_RELAXED);
    int bridge_ticket = 0;   /* (the control bridge's teleport or age switch, host/control.c: what came of it is kept for its reply) */
    int bridge_adult = -1;   /* (the bridge's age switch: the age wanted, 1 the adult) */
    int bridge_warp = 0;   /* (the bridge's warp: the return to the mark, to bridge_pos) */
    float bridge_pos[3] = {0};
    if (!action) {
        const int asked = oot_bridge_teleport_take(&bridge_ticket, bridge_pos);
        if (asked & OOT_BRIDGE_WARP) {
            int loading = 0;
            teleport.why = NULL;
            if (oot_event_playing(c)) teleport.why = "an event is playing (a cutscene, a map change's)";
            else if (oot_gamedata_bool(c, 0xef2b60c2u, &loading) && loading) teleport.why = "a map is loading";
            if (teleport.why) {
                hos_log("cheats: warp refused: %s", teleport.why);
                oot_bridge_teleport_done(bridge_ticket, 0);
            } else action = 3, bridge_warp = 1;
        } else if (asked & OOT_BRIDGE_AGE) action = OOT_AGE_ACTION, bridge_adult = asked & 1;
        else if (asked & OOT_BRIDGE_TPAGE) action = OOT_TELEPORT_ACTION + (asked & 0xffff) - 1, bridge_adult = (asked >> 19) & 1;
        else if (asked) action = OOT_TELEPORT_ACTION + asked - 1;
    }
    {   /* (longshot, issue 1113) an input recording's playback gives the recording's actions at their frame and takes none
           of the player's (the menu's, HOS_INPUT_LIVE's, the bridge's, which is told so): host/input_movie.c */
        int hos_input_movie_action(int live, int *dropped);
        int dropped;
        const int live = action;
        action = hos_input_movie_action(live, &dropped);
        if (dropped && bridge_ticket) {
            teleport.why = "an input recording is playing: its own teleports and age switches are taken";
            oot_bridge_teleport_done(bridge_ticket, 0);
            bridge_ticket = 0;
        }
        if (action != live) bridge_adult = -1;   /* (the recording's age switch: a switch, as it was taken) */
    }
    int taken = action;   /* (what the game took, for an input recording: not an age switch to the age Link has) */
    oot_teleport_followup(c, actor);
    oot_inventory_refresh(c, now);
    {
        const uint64_t movement = components ? recomp_load64(c, components + 800) : 0;
        oot_debug_overlay(c, actor, movement >= HOS_HEAP_BASE + 0x1d50 ? movement - 0x1d50 : 0, now);
    }
    oot_labels_tick(c, actor, now);   /* (the bridge's actor labels) */
    oot_aim_tick(c, actor, now);   /* (the bridge's aim marker and the pad's place requests) */
    oot_player_speed(c, components);
    oot_map_refresh(c, now);
    oot_ban_tick(c, actor);   /* (display placeholders: the models held below the world) */
    if (action == OOT_EXTRA_ACTION) {
        const uint64_t movement = components ? recomp_load64(c, components + 800) : 0;
        oot_extra_run(c, movement >= HOS_HEAP_BASE + 0x1d50 ? movement - 0x1d50 : 0, actor);
        __atomic_store_n(&oot_extra.phase, 2, __ATOMIC_RELEASE);
    } else if (action >= OOT_CHEAT_ITEM_ACTION && action < OOT_CHEAT_ITEM_ACTION + 256 * (int)OOT_ITEM_COUNT) {
        oot_inventory_edit(c, action);
    } else if (action == OOT_AGE_ACTION) {
        int child = 1;   /* (the bridge's: Link's age now, not its sample's; already the age wanted, nothing to flip) */
        if (bridge_adult >= 0 && oot_gamedata_bool(c, 0xcea220d3u, &child) && !child == bridge_adult) {
            hos_log("cheats: age toggle: Link is the %s already", child ? "child" : "adult");
            oot_bridge_teleport_done(bridge_ticket, 2);
            taken = 0;
        } else {
            const int sent = oot_toggle_age(c, actor);
            if (bridge_ticket) oot_bridge_teleport_done(bridge_ticket, sent);
        }
    } else if (action >= OOT_TELEPORT_ACTION) {
        int was_child = 1;
        const int flip = bridge_adult >= 0 && oot_gamedata_bool(c, 0xcea220d3u, &was_child) && !was_child != bridge_adult;
        if (flip) oot_gamedata_set_bool(c, 0xcea220d3u, !was_child);
        const int sent = oot_teleport(c, actor, (unsigned)(action - OOT_TELEPORT_ACTION));
        if (flip && !sent) oot_gamedata_set_bool(c, 0xcea220d3u, was_child);
        if (bridge_ticket) oot_bridge_teleport_done(bridge_ticket, sent);
    } else if (action >= 200) {
        oot_edit_pouch(c, action);
    } else if (action >= 100 && action < 124) {
        oot_set_time(c, action - 100);
    }
    void hos_input_movie_action_taken(int a);
    hos_input_movie_action_taken(taken);   /* (recording: the action at its frame) */
    if (!flying && action != 2 && action != 3) return;

    // Follow OneShotPhysicsCctChangePosition to Link's controller.
    const uint64_t controller = oot_player_controller(c, components);
    A64Fn change_position = controller && recomp_load64(c, 0x84c54f10ULL + 0xe8) == 0x806d2530ULL ? a64_lookup(0x806d2530ULL) : NULL;
    if (!change_position) {
        if (bridge_warp) {
            teleport.why = "Link's controller was not found";
            oot_bridge_teleport_done(bridge_ticket, 0);
        }
        return;
    }
    if (bridge_warp) {
        memcpy(mark, bridge_pos, sizeof mark);
        marked_actor = actor;
        marked_controller = controller;
    }

    if (action == 2) {
        for (unsigned i = 0; i < 3; i++) {
            const uint32_t bits = recomp_load32(c, actor + 796 + i * 4);
            memcpy(&mark[i], &bits, sizeof bits);
        }
        marked_actor = actor;
        marked_controller = controller;
        hos_log("cheats: marked position %.2f %.2f %.2f", mark[0], mark[1], mark[2]);
    }
    const int returning = action == 3 && marked_controller == controller;
    if (action == 3 && !returning) hos_log("cheats: no mark for this player controller");
    if (!flying && !returning) return;
    const int64_t elapsed = now - last_tick;
    if (flying_actor != actor)
        yaw = atan2f(oot_load_float(c, actor + 816), oot_load_float(c, actor + 840));
    if (returning) {
        memcpy(target, mark, sizeof target);
        memset(velocity, 0, sizeof velocity);
        flying_actor = flying ? actor : 0;
    } else if (flying_actor != actor || elapsed < 0 || elapsed > 250000000 || oot_flight_moved_away(c, actor, target)) {
        for (unsigned i = 0; i < 3; i++) target[i] = oot_load_float(c, actor + 796 + i * 4);
        memset(velocity, 0, sizeof velocity);
        flying_actor = actor;
        last_tick = now;
        return;
    } else if (elapsed == 0) {
        return;
    }
    last_tick = now;

    DWORD foreground = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    if (!returning) {
        const float dt = fminf((float)elapsed * 1e-9f, 0.05f);
        float desired[3] = {0};
        if (foreground == GetCurrentProcessId() && !rx_option(1, 0) && !rx_option(HOS_OPT_CHEAT_CAMERA, 0)) {
            uint64_t hos_flight_input(void);
            const uint64_t axes = hos_flight_input();
            const float right = (int16_t)axes / 32767.0f, forward = (int16_t)(axes >> 16) / 32767.0f;
            const int vertical = (GetAsyncKeyState(VK_PRIOR) < 0) - (GetAsyncKeyState(VK_NEXT) < 0);
            const uint64_t view = oot_gameplay_view(c);
            float rx = 1, rz = 0;
            if (view && recomp_load64(c, view) == 0x84c18a88ULL) {
                const float x = oot_load_float(c, view + 8), z = oot_load_float(c, view + 16);
                const float length = hypotf(x, z);
                if (length > 0.01f) rx = x / length, rz = z / length;
            }
            desired[0] = rx * right + rz * forward;
            desired[1] = vertical ? vertical : (int16_t)(axes >> 32);
            desired[2] = rz * right - rx * forward;
        }
        const float length = sqrtf(desired[0] * desired[0] + desired[1] * desired[1] + desired[2] * desired[2]);
        const float speed = 4.0f / fmaxf(1.0f, length);
        const float blend = 1.0f - expf(-12.0f * dt);
        for (unsigned i = 0; i < 3; i++) {
            velocity[i] += (desired[i] * speed - velocity[i]) * blend;
            target[i] += velocity[i] * dt;
        }
        if (hypotf(desired[0], desired[2]) > 0.08f) {
            const float delta = remainderf(atan2f(desired[0], desired[2]) - yaw, 6.28318531f);
            yaw += fmaxf(-8.0f * dt, fminf(delta, 8.0f * dt));
        }
    }

    const Ctx saved = *c;
    const uint64_t arg = c->x[31] - 16;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t bits;
        memcpy(&bits, &target[i], sizeof bits);
        recomp_store32_sp(c, arg + i * 4, bits);
    }
    recomp_store32_sp(c, arg + 12, 0);
    c->x[31] = arg;
    c->x[0] = controller;
    c->x[1] = arg;
    flight_transform_yaw = yaw;
    flight_pose_actor = flying && !returning ? actor : 0;
    flight_transform_controller = flying && !returning ? controller : 0;
    change_position(c);
    flight_transform_controller = 0;
    *c = saved;
    if (returning) hos_log("cheats: returned to %.2f %.2f %.2f", mark[0], mark[1], mark[2]);
    if (bridge_warp) {
        teleport.banc = NULL;
        oot_bridge_teleport_done(bridge_ticket, 1);
    }
}
#else
#endif

/* (host/discord_rpc.c) when Link's update last ran (hos_now_ns), 0 never: the place in the Discord status is his map's while
   he has been seen lately */
int64_t hos_oot_player_seen_ns(void) {
#if defined(_WIN32) || defined(__linux__)
    return __atomic_load_n(&flight_player_seen, __ATOMIC_RELAXED);
#else
    return 0;
#endif
}

int hos_oot_player_seen(void) {
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
    const int64_t seen = __atomic_load_n(&flight_player_seen, __ATOMIC_RELAXED);
    return seen && hos_now_ns() - seen < 250000000;
#else
    return 0;
#endif
}

int hos_oot_flight_shortcut_ready(void) {
    return hos_oot_player_seen();
}

#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
static void oot_write_flight_rotation(Ctx *c, uint64_t matrix) {
    const float s = sinf(flight_transform_yaw), co = cosf(flight_transform_yaw);
    const float rotation[3][3] = {{co, 0, s}, {0, 1, 0}, {-s, 0, co}};
    for (unsigned row = 0; row < 3; row++) {
        for (unsigned col = 0; col < 3; col++) {
            uint32_t bits;
            memcpy(&bits, &rotation[row][col], sizeof bits);
            recomp_store32(c, matrix + row * 16 + col * 4, bits);
        }
    }
}
#endif

void hos_oot_flight_rotation(Ctx *c, uint64_t controller, uint64_t matrix) {
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
    if (flight_transform_controller == controller) oot_write_flight_rotation(c, matrix);
#else
    (void)c;
    (void)controller;
    (void)matrix;
#endif
}

void hos_oot_flight_pose(Ctx *c, uint64_t actor, uint64_t matrix) {
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
    if (flight_pose_actor == actor) {
        flight_pose_actor = 0;
        oot_write_flight_rotation(c, matrix);
    }
#else
    (void)c;
    (void)actor;
    (void)matrix;
#endif
}

/* The new-game opening, build e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348. Sequence/Opening.module.ainb requests
   Opening_Introduction and Opening_LoadingKokiriForest (SeqOneShotRequestEvent, f_80d9a820; the event name is the
   pointer at the request arg + 6800, which that function reads). Opening_Introduction's flowchart writes the state
   on both paths: the clock at 6:00, Meet_DekuTree's challenge Step01, the forest terrain pin, then
   EventTransition of the timeline Dm_Kokiri_0030. Its own skip query (IsEventSkipedMostRecent, f_80de6cb0) then
   takes the short edge: Navi warped to the position that edge names, the in-game music, Navi's talked flag, the
   camera handed back, and an autosave. Opening_LoadingKokiriForest's flowchart plays the timeline Dm_Kokiri_0000
   and then waits until the forest banc has loaded. Neither timeline writes save data. Meet_DekuTree is a later
   flow and is not one of these names.

   With Skip opening on, the request is still sent, so the flowchart applies that edge. The two timelines are not
   started: f_83b5bfb0 is their only starter (EventTransition at 0x80eaba00). Leaving bit 0 of the timeline player
   + 0xf25 clear makes that caller take its own exit at 0x80eac5e0, which finishes the action node, instead of the
   exit at 0x80eac640 that leaves the timeline running. The skip query is answered yes only while one of these two
   requests is the current one, so the short edge runs and a title demo that uses the same query does not. The
   cutscene frame counter is not moved. mode 0 observes a request, 1 a timeline start (return 1: do not start it),
   2 the skip query (return 1: x0 is 1), 3 Link is updating and no event is playing (the opening has let him go). */
int hos_oot_opening(Ctx *c, int mode) {
    int rx_option(int id, int otherwise);
    static int armed;
    static char logged[64];
    char name[80];
    uint64_t p = 0;
    if (c && mode == 0 && c->x[1]) oot_ev_note(c, recomp_load64(c, c->x[1] + 6800), 0);
    if (c && mode == 1 && c->x[1]) oot_ev_note(c, recomp_load64(c, c->x[1]), 1);
    if (mode == 3) {
        armed = 0;
        logged[0] = 0;
        return 0;
    }
    if (!c || rx_option(HOS_OPT_SKIP_OPENING, 0) <= 0) {
        armed = 0;
        return 0;
    }
    name[0] = 0;
    if (mode == 0) {
        const uint64_t arg = c->x[1];
        p = arg ? recomp_load64(c, arg + 6800) : 0;
    } else if (mode == 1 && c->x[1]) {
        p = recomp_load64(c, c->x[1]);   /* EventTransition passes a pointer to the timeline's name */
    }
    if (p) {
        size_t i = 0;
        for (; i + 1 < sizeof name; i++) {
            name[i] = (char)recomp_load8(c, p + i);
            name[i + 1] = 0;
            if (!name[i]) break;
        }
    }
    if (mode == 0) {
        if (!strcmp(name, "Opening_Introduction") || !strcmp(name, "Opening_LoadingKokiriForest")) {
            armed = 1;
            if (strcmp(logged, name)) {
                size_t i = 0;
                for (; name[i] && i + 1 < sizeof logged; i++) logged[i] = name[i];
                logged[i] = 0;
                hos_log("opening skip: %s request sent", name);
            }
        } else if (name[0]) {
            /* a different event (Meet_DekuTree included) is not skipped and drops the arm */
            armed = 0;
            logged[0] = 0;
        }
        return 0;   /* the request is still sent */
    }
    if (!armed) return 0;
    if (mode == 2) {
        c->x[0] = 1;
        return 1;
    }
    if (mode == 1 && (!strcmp(name, "Dm_Kokiri_0000") || !strcmp(name, "Dm_Kokiri_0030"))) {
        const uint64_t player = c->x[0];
        if (player) recomp_store8(c, player + 0xf25, recomp_load8(c, player + 0xf25) & ~(uint64_t)1);
        return 1;
    }
    return 0;
}

/* (longshot, issue 1113) HOS_INPUT_SYNC: Link put at a position through the game's own move of his character controller
   (OneShotPhysicsCctChangePosition, as the Mark / Return cheats do: oot_update_player_cheats), so his physics body moves
   with him; 0 when the controller or the move is not there */
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
static int oot_put_link(Ctx *c, uint64_t components, const float pos[3]) {
    const uint64_t controller = oot_player_controller(c, components);
    if (!controller || recomp_load64(c, 0x84c54f10ULL + 0xe8) != 0x806d2530ULL) return 0;
    A64Fn change_position = a64_lookup(0x806d2530ULL);
    if (!change_position) return 0;
    const Ctx saved = *c;
    const uint64_t arg = c->x[31] - 16;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t bits;
        memcpy(&bits, &pos[i], sizeof bits);
        recomp_store32_sp(c, arg + i * 4, bits);
    }
    recomp_store32_sp(c, arg + 12, 0);
    c->x[31] = arg;
    c->x[0] = controller;
    c->x[1] = arg;
    flight_pose_actor = 0;
    flight_transform_controller = 0;
    change_position(c);
    *c = saved;
    return 1;
}
#endif

void hos_oot_lift_player(Ctx *c, uint64_t actor) {
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
    flight_pose_actor = 0;
    if (recomp_load64(c, actor) != 0x84b45e18ULL) return;
    const uint64_t components = recomp_load64(c, actor + 624);
    const uint64_t movement = components ? recomp_load64(c, components + 800) : 0;
    if (movement < HOS_HEAP_BASE + 0x1d50 || recomp_load64(c, movement + 24) != actor ||
        !hos_oot_is_player(c, movement - 0x1d50)) return;
    if (!oot_event_playing(c)) hos_oot_opening(c, 3);   /* the opening has let Link go: later events keep their own skip */
    void hos_oot_note_link(uint64_t components);   /* host/oot_high_fps.c: his driven body's target above 60 fps (here, in the
                                                     debug tools' block, as the player's other hooks: built on both) */
    hos_oot_note_link(components);

    // Link can be updated by different guest workers on successive frames.
    static SRWLOCK cheats_lock = SRWLOCK_INIT;
    if (!TryAcquireSRWLockExclusive(&cheats_lock)) return;
    oot_update_player_cheats(c, actor, components);
    void hos_oot_state_tap(uint64_t actor);   /* the control bridge's copied snapshot and per-connection samples */
    hos_oot_state_tap(actor);
    /* (longshot, issue 1113) an input recording's marks and anchors, and a replay held to them: Link's position (+0x31c, as
       the state tap reads it) after each update (host/input_movie.c); nothing read with nothing recorded or played */
    int hos_input_movie_active(void);
    if (hos_input_movie_active()) {
        int hos_input_movie_link(const float pos[3], float to[3]);
        float pos[3], to[3];
        for (int i = 0; i < 3; i++) {
            const uint32_t bits = (uint32_t)recomp_load32(c, actor + 0x31c + 4 * (uint64_t)i);
            memcpy(&pos[i], &bits, 4);
        }
        if (hos_input_movie_link(pos, to) && !oot_put_link(c, components, to)) {   /* (HOS_INPUT_SYNC: put back) */
            static int said;
            if (!said++) hos_log("input: HOS_INPUT_SYNC: Link's character controller was not found: he is not put back");
        }
    }
    ReleaseSRWLockExclusive(&cheats_lock);
#else
    (void)c;
    (void)actor;
#endif
}

#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
static void oot_store_axes(Ctx *c, uint64_t out, const double axes[3][3], const double eye[3]) {
    for (int row = 0; row < 3; row++) {
        const double *axis = axes[row];
        const float values[4] = {(float)axis[0], (float)axis[1], (float)axis[2],
            (float)-(axis[0] * eye[0] + axis[1] * eye[1] + axis[2] * eye[2])};
        for (int col = 0; col < 4; col++) {
            uint32_t bits;
            memcpy(&bits, &values[col], sizeof bits);
            recomp_store32(c, out + (row * 4 + col) * 4, bits);
        }
    }
}
static void oot_build_free_view(Ctx *c, uint64_t view, uint64_t out) {
    int rx_option(int id, int otherwise);
    static uint64_t active_view;
    static int64_t last_tick;
    static double eye[3], yaw, pitch;
    const int64_t now = hos_now_ns();
    const int64_t elapsed = now - last_tick;

    if (!view) {
        active_view = 0;
        return;
    }
    if (active_view != view || elapsed > 500000000) {
        double target[3];
        memcpy(eye, A64_PTR(view + 96), sizeof eye);
        memcpy(target, A64_PTR(view + 120), sizeof target);
        const double x = eye[0] - target[0], y = eye[1] - target[1], z = eye[2] - target[2];
        yaw = atan2(x, z);
        pitch = atan2(y, hypot(x, z));
        active_view = view;
        hos_log("cheats: free camera at %.2f %.2f %.2f", eye[0], eye[1], eye[2]);
    }
    last_tick = now;
    DWORD foreground = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    const double dt = elapsed > 0 && elapsed < 100000000 ? (double)elapsed * 1e-9 : 0;
    const int control = foreground == GetCurrentProcessId() && !rx_option(1, 0);
    int height = 0;
    uint64_t hos_free_camera_input(int *height);
    const uint64_t input = control ? hos_free_camera_input(&height) : 0;
    if (control) {
        yaw -= 1.6 * dt * (int16_t)(input >> 32) / 32767.0;
        pitch -= 1.2 * dt * (int16_t)(input >> 48) / 32767.0;
        pitch = fmax(-1.55, fmin(1.55, pitch));
    }
    const double sy = sin(yaw), cy = cos(yaw), sp = sin(pitch), cp = cos(pitch);
    const double axes[3][3] = {{cy, 0, -sy}, {-sp * sy, cp, -sp * cy}, {cp * sy, sp, cp * cy}};
    if (control) {
        const double step = dt * (GetAsyncKeyState(VK_CONTROL) < 0 ? 30.0 : 8.0);
        const double right = (int16_t)input / 32767.0;
        const double forward = (int16_t)(input >> 16) / 32767.0;
        const int key_height = (GetAsyncKeyState(VK_PRIOR) < 0) - (GetAsyncKeyState(VK_NEXT) < 0);
        eye[1] += step * (key_height ? key_height : height);
        for (int i = 0; i < 3; i++)
            eye[i] += step * (right * axes[0][i] - forward * axes[2][i]);
    }
    oot_store_axes(c, out, axes, eye);
}

/* (longshot) The debug radar's floating labels (host/control_radar.inc): the gameplay view's matrix as it now stands (the game's,
   or the free or the bridge's camera's, written just before), 3x4 at +8, rows right, up and back with their translations, and
   the camera's vertical angle: camera zero's +0x13c, the float nx2/oot_fov.py's hook loads (as the Insert menu's Field of view
   scales it, outside an event); 0 when it does not read as an angle */
static void oot_radar_view(Ctx *c, uint64_t view) {
    void hos_control_radar_view(const float m[12], float fov);
    int rx_option(int id, int otherwise);
    float m[12];
    int ok = 1;
    for (unsigned i = 0; i < 12; i++) {
        m[i] = oot_load_float(c, view + 8 + i * 4);
        if (!isfinite(m[i]) || fabsf(m[i]) > 1e7f) ok = 0;
    }
    for (unsigned row = 0; ok && row < 3; row++) {
        const float n = m[row * 4] * m[row * 4] + m[row * 4 + 1] * m[row * 4 + 1] + m[row * 4 + 2] * m[row * 4 + 2];
        if (!(n > 0.9f && n < 1.1f)) ok = 0;
    }
    const uint64_t camera = oot_gameplay_camera(c);
    float fov = camera ? oot_load_float(c, camera + 0x13c) : 0.0f;
    if (!isfinite(fov) || fov < 0.087f || fov > 2.5f) fov = 0.0f;
    const int percent = rx_option(HOS_OPT_FOV, 100);
    if (fov > 0.0f && percent != 100 && percent >= 50 && percent <= 150 && !oot_event_playing(c))
        fov = fminf(2.443460953f, fmaxf(0.087266463f, fov * ((float)percent / 100.0f)));
    hos_control_radar_view(ok ? m : NULL, fov);
}

/* (longshot) The bridge's camera: the picture's view looks where the verb says, the game's own camera untouched */
static void oot_override_view(Ctx *c, uint64_t view, uint64_t out) {
    double eye[3], target[3], yaw = oot_cam.yaw, pitch = oot_cam.pitch;
    for (int i = 0; i < 3; i++) eye[i] = oot_cam.mode == 3 ? oot_cam.eye[i] : oot_load_double(c, view + 96 + (uint64_t)i * 8);
    if (oot_cam.mode != 1) {
        if (oot_cam.mode == 4) {
            float p[3];
            if (!oot_actor_pos(c, oot_cam.actor, p)) return (void)(oot_cam.mode = 0);
            target[0] = p[0], target[1] = p[1] + 0.9, target[2] = p[2];
        } else memcpy(target, oot_cam.target, sizeof target);
        const double x = target[0] - eye[0], y = target[1] - eye[1], z = target[2] - eye[2], h = hypot(x, z);
        if (!isfinite(x + y + z) || h < 1e-6) return;
        yaw = atan2(-x, -z), pitch = atan2(-y, h);
    }
    if (!isfinite(eye[0] + eye[1] + eye[2])) return;
    const double sy = sin(yaw), cy = cos(yaw), sp = sin(pitch), cp = cos(pitch);
    const double axes[3][3] = {{cy, 0, -sy}, {-sp * sy, cp, -sp * cy}, {cp * sy, sp, cp * cy}};
    oot_store_axes(c, out, axes, eye);
}
#endif

void hos_oot_free_view(Ctx *c, uint64_t view) {
#if defined(_WIN32) || defined(__linux__)   /* (the debug tools: host/posix has what they call) */
    int rx_option(int id, int otherwise);
    if (!view || recomp_load64(c, view) != 0x84c18a88ULL) return;

    // Camera zero supplies the gameplay view. The same matrix routine also serves other cameras.
    if (oot_gameplay_view(c) != view) return;

    AcquireSRWLockExclusive(&oot_view_lock);
    const int enabled = rx_option(HOS_OPT_CHEAT_CAMERA, 0);
    if (oot_cam.mode) {
        oot_build_free_view(c, 0, view + 8);
        oot_override_view(c, view, view + 8);
    } else oot_build_free_view(c, enabled ? view : 0, view + 8);
    ReleaseSRWLockExclusive(&oot_view_lock);
    if (__atomic_load_n(&hos_control_debug_enabled, __ATOMIC_RELAXED) || __atomic_load_n(&hos_control_labels_enabled, __ATOMIC_RELAXED) ||
        __atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED))
        oot_radar_view(c, view);   /* (the radar's floating labels, the actor labels and the aim marker) */
#else
    (void)c;
    (void)view;
#endif
}

float hos_aspect_ratio = 0;   /* (the window's default shape: host/display.c) */
/* (nx2/oot_wide.py) read by the widescreen patches in the game's code; 0: the game's own 16:9 */
volatile uint64_t hos_wide_out, hos_wide_scene;
volatile float hos_wide_ratio, hos_wide_squeeze, hos_wide_margin;
int hos_camera_trace_enabled(void) {
    FILE *marker = fopen("camera-clearance.trace", "rb");
    if (!marker) return 0;
    fclose(marker);
    return 1;
}
volatile uint32_t hos_wide_keep_mask = 0x1f;   /* (nx2/oot_wide.py KEEP_VTABLES and KEEP_ALSO: the screens that keep the whole picture, a bit each; MkwVkHost.wide_menus) */
/* Swap can keep a small Linux PC from running out of backing storage without keeping it responsive.
   Warn below the existing 10 GiB floor in physical RAM there too; this is not a promise that 10 GiB is enough.
   The game starts anyway, and headless runs only log the warning. Windows keeps its commit-limit check. */
#define HOS_MEMORY_NEEDED_MB 10240ull
static int memory_notice_text(unsigned long long ram_mb, unsigned long long swap_mb, char *out, size_t cap) {
#if defined(__linux__) && !defined(_WIN32)
    if (ram_mb < HOS_MEMORY_NEEDED_MB) {
        snprintf(out, cap,
                 "This PC has %.1f GiB of RAM and %.1f GiB of swap. Longshot recommends 16 GB of RAM or more; "
                 "the game alone can use more than 13 GiB.\n\n"
                 "Swap can prevent an out-of-memory exit, but heavy swapping can make the game and desktop unresponsive. "
                 "Close other programs before playing. More swap is not a replacement for RAM. The game starts anyway.",
                 ram_mb / 1024.0, swap_mb / 1024.0);
        return 1;
    }
#endif
    if (ram_mb + swap_mb >= HOS_MEMORY_NEEDED_MB) return 0;
    snprintf(out, cap,
             "This PC has %.1f GB of memory and %.1f GB of swap (the page file on Windows). The game needs about %llu GB of the "
             "two together; with less it can close by itself while it loads.\n\nClose other programs, or add swap (on Windows: "
             "let it manage the page file's size), then start the game again. It starts now anyway.",
             ram_mb / 1024.0, swap_mb / 1024.0, HOS_MEMORY_NEEDED_MB / 1024);
    return 1;
}
#ifndef A64_MEM_ZERO
static void memory_notice(void) {
    unsigned long long ram = 0, swap = 0;   /* (MB) */
#ifdef _WIN32
    MEMORYSTATUSEX m = {sizeof m};
    if (!GlobalMemoryStatusEx(&m)) return;
    ram = m.ullTotalPhys >> 20;
    swap = m.ullTotalPageFile > m.ullTotalPhys ? (m.ullTotalPageFile - m.ullTotalPhys) >> 20 : 0;   /* (the commit limit: RAM and page file) */
#elif defined(__linux__)
    struct sysinfo si;
    if (sysinfo(&si)) return;
    ram = ((unsigned long long)si.totalram * si.mem_unit) >> 20, swap = ((unsigned long long)si.totalswap * si.mem_unit) >> 20;
#else
    return;
#endif
    char text[512];
    if (!memory_notice_text(ram, swap, text, sizeof text)) {
        hos_log("boot: %llu MB of memory, %llu MB of swap", ram, swap);
        return;
    }
#if defined(__linux__) && !defined(_WIN32)
    hos_log("boot: LOW MEMORY: %llu MB of memory, %llu MB of swap; below %llu MB of physical RAM: heavy swapping can make "
            "the game and desktop unresponsive (16 GB RAM or more recommended)", ram, swap, HOS_MEMORY_NEEDED_MB);
#else
    hos_log("boot: LOW MEMORY: %llu MB of memory, %llu MB of swap, below the ~%llu MB the game needs", ram, swap, HOS_MEMORY_NEEDED_MB);
#endif
    if (env_on("HOS_HEADLESS")) return;
#ifndef _WIN32
    int hos_sdl_load(void);
    hos_sdl_load();   /* (host/posix MessageBoxA shows it through the SDL already loaded) */
#endif
    MessageBoxA(NULL, text, "Longshot", MB_OK | MB_ICONWARNING);
}
#endif
/* (longshot, linux) What driver_env_choose did with the driver's environment, said again in the game's own log once it is open
   (it runs before, when stderr is still the launcher's) */
static char driver_env_said[1024];
static void driver_env_log(void) {
    if (driver_env_said[0]) hos_log("%s", driver_env_said);
}
#ifdef _WIN32
/* (longshot) On laptops with two GPUs, the drivers run a program on the dedicated one when it exports these (NVIDIA Optimus, AMD
   PowerXpress): without them a laptop could put the game on its integrated GPU, 5 fps */
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

/* (longshot) The game's paths are UTF-8 char strings through Windows' A functions and fopen: its manifest (nx2/win_manifest.py)
   makes the process's code page UTF-8, from Windows 10 1903 on. Before that, or with the manifest missing, those take the system's
   ANSI code page, and a folder name it cannot spell (Japanese on a Western Windows, an emoji) comes back as "?": nothing opens and
   the game closed with no window and no log. The exe's own path through GetModuleFileNameA must name the exe (a name past MAX_PATH
   bytes fails the same way); when it does not, a message says why (none for the builder's --prepare-shaders run: its log has it). */
static int narrow_paths_ok(int argc, char **argv) {
    char a[MAX_PATH];
    const DWORD n = GetModuleFileNameA(NULL, a, MAX_PATH);
    if (n && n < MAX_PATH && GetFileAttributesA(a) != INVALID_FILE_ATTRIBUTES) return 1;
    wchar_t w[MAX_PATH * 2] = L"";
    GetModuleFileNameW(NULL, w, MAX_PATH * 2);
    fprintf(stderr, "longshot: this folder's path cannot be opened (code page %u, %s): move the game to a folder with a plain name\n",
            GetACP(), n >= MAX_PATH ? "too long" : "has characters the code page lacks");
    int quiet = env_on("HOS_HEADLESS");
    for (int i = 1; i < argc; i++) quiet |= !strcmp(argv[i], "--prepare-shaders");
    if (!quiet) {
        wchar_t text[MAX_PATH * 2 + 640];
        _snwprintf(text, sizeof text / sizeof text[0],
                   L"Longshot can't open its files in this folder:\n\n%ls\n\n"
                   L"%ls\n\nMove the game folder somewhere with a shorter name of plain letters and digits (for example C:\\Games\\Longshot), "
                   L"or update Windows.",
                   w, GetACP() == CP_UTF8 ? L"The path is too long."
                                          : L"Its name has characters this Windows can only give the game from Windows 10 version 1903 on.");
        text[sizeof text / sizeof text[0] - 1] = 0;
        MessageBoxW(NULL, text, L"Longshot", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
    return 0;
}

int main(int argc, char **argv) {
#else
static int game_main(int argc, char **argv) {
#endif
#ifdef _WIN32
    {   /* (longshot) the crash window's helper of this run (host/hos_crash_dialog.c): first, so it starts nothing of the game */
        int hos_crash_helper_main(int argc, char **argv);
        const int helper = hos_crash_helper_main(argc, argv);
        if (helper >= 0) return helper;
    }
#ifdef TRACY_ENABLE
    hos_tracy_start();   /* (LONGSHOT_TRACY: the profiler's client, in the game alone: host/hos_tracy.h) */
#endif
    if (!narrow_paths_ok(argc, argv)) return 1;
    hos_game_layout();   /* (the game folder's cache/ and logs/, before anything writes there: host/game_layout.c) */
    {
        void hos_relaunch_keep_env(void);   /* (host/hos_relaunch.c: the environment before the file's lines, for a restart) */
        hos_relaunch_keep_env();
    }
    load_longshot_env();
    hos_profiling_env();   /* (HOS_PROFILE=1, host/profiling.c: after the file, which may set it) */
#endif
    /* (the settings file, in the user folder: chosen before the crash window's helper, the Discord status and the renderer read
       it, and after longshot_env.txt, which may set HOS_OPTIONS_FILE; Linux's main chose it already: host/options_path.c) */
    hos_options_choose(argc, argv);
    {
        const char *protect_hearts = getenv("HOS_OOT_PROTECT_HEARTS");
        hos_oot_protect_hearts = protect_hearts && !strcmp(protect_hearts, "1");
    }
#ifdef _WIN32
    {   // (the whole process, not only the window's thread: the renderer asks the window's size from its own, and on a 4K screen at 150%
        // Windows answered such a thread 2560 x 1440: the picture was that size, in the corner of the window. Longshot issues 15, 18, 20)
        typedef BOOL(WINAPI * SetAware)(void *);
        SetAware set = (SetAware)(void *)GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext");
        if (set && !env_on("HOS_DPI_UNAWARE")) set((void *)(intptr_t)-4);
    }
#endif
    void hos_crash_record_prepare(const char *log_path);
    int hos_log_redact_file(const char *path, const char *run_id);   /* (host/log_redact.h) */
    {   // (started from its icon the game has nowhere to log to: longshot_log.txt in the game folder's logs/ (host/game_layout.c), for players to send in)
#ifdef _WIN32
        {   /* (started again by the Insert menu's Restart now (host/hos_relaunch.c): the run before still has its log open until
               it exits, so wait for it (up to 10 s) before the log moves to .1, or the move fails and its log is overwritten) */
            const char *of = getenv("HOS_RESTART_OF");
            if (of && *of) {
                HANDLE before = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)strtoul(of, NULL, 10));
                if (before) WaitForSingleObject(before, 10000), CloseHandle(before);
                SetEnvironmentVariableA("HOS_RESTART_OF", NULL);   /* (not passed on: a later restart sets its own) */
                _putenv("HOS_RESTART_OF=");
            }
        }
#endif
        HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        const DWORD err_kind = (!err || err == INVALID_HANDLE_VALUE) ? FILE_TYPE_UNKNOWN : GetFileType(err);
        /* Steam markers say the process came from Steam, not that its stderr is Steam's log pipe: the launcher's build
           steps (nx2/make_game.py's run: stdout=PIPE, stderr merged into it, its lines read for @@progress and its
           silence accounted) keep Steam's markers through game_env's filter, and their stderr is a pipe the builder
           reads. A --prepare-shaders run is that builder subprocess, never a played game: its pipe stays the
           builder's, the log gate does not fire for it. (An icon start under UNKNOWN still writes its log as always;
           only the new PIPE arm steps aside for the build step.) */
        int prepare_only = 0;
        for (int i = 1; i < argc; i++)
            if (!strcmp(argv[i], "--prepare-shaders")) prepare_only = 1;
        /* (Steam's Gaming mode hands the game its own log pipe on stderr — measured on Deck hardware 2026-11-17: fd/2 is an
           anonymous FIFO shared with Steam, drained into Steam's console-linux.txt. The player cannot see that sink, and a
           Gaming-mode crash report came with no game log (#1259): the game saw "external stderr" and wrote no file, while
           the report collector read the game folder's logs/ and found nothing. Steam's own pipe counts as
           nowhere-to-log-to like /dev/null does: the game writes its own log, and the crash report's readlink of fd/2
           then finds a regular file, exactly as in Desktop mode. Two things say this pipe is STEAM's rather than a
           pipe the player chose or a developer's live stream: Steam's marker variables (SteamGameId/SteamAppId, set in
           everything Steam starts, non-Steam games and the launcher's routed Play included), and stdin — Steam gives
           the programs it starts /dev/null there (measured), while a developer's own terminal session has a tty and
           keeps its live stream even with Steam's markers in the environment. A player's `game | tee` carries neither
           marker; a terminal stderr streams; a redirect to a real file (DISK) is honored as it was) */
        if (err_kind == FILE_TYPE_UNKNOWN
#ifndef _WIN32
            || (!prepare_only && err_kind == FILE_TYPE_PIPE &&
                (getenv("SteamGameId") || getenv("SteamAppId")) && !isatty(STDIN_FILENO))
#endif
            ) {
            char path[MAX_PATH + 32];
            DWORD n = hos_game_path_a(path, MAX_PATH);
            while (n && path[n - 1] != 92 && path[n - 1] != 47) n--;
            if (n && n + 5 < MAX_PATH) {   /* (its logs/, which hos_game_layout made; else beside the game, as before) */
                memcpy(path + n, "logs", 5);
                if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) path[n + 4] = path[n - 1], n += 5;
            }
            memcpy(path + n, "longshot_log.txt", 17);
            hos_crash_record_prepare(path);   /* recovery before rotation; keep this run's actual destination */
            /* (the four runs before stay as longshot_log.1.txt (the last) to .4.txt: a player who started the game again after a
               crash sent in the new run's log, and the crash was gone) */
            char from[MAX_PATH + 32], to[MAX_PATH + 32];
            for (int k = 4; k >= 1; k--) {
                if (k == 1) memcpy(from + n, "longshot_log.txt", 17), memcpy(from, path, n);
                else memcpy(from, path, n), snprintf(from + n, 32, "longshot_log.%d.txt", k - 1);
                memcpy(to, path, n), snprintf(to + n, 32, "longshot_log.%d.txt", k);
                MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING);
            }
            /* (longshot) the run before's log without the player's user name: its own lines were written so, and what wrote to
               stderr itself (the Vulkan loader, SDL) is redacted here when its crash watch did not (host/log_redact.h) */
            hos_log_redact_file(to, NULL);
#if !defined(_WIN32) && !defined(A64_MEM_ZERO)
            startup_stderr = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 0);
#endif
            /* (opened first: freopen closes stderr when it cannot open the file, and the next file opened would take its
               descriptor. A log that cannot be written leaves the stderr the game was started with) */
            FILE *log = fopen(path, "w");
            if (log) {
                fclose(log);
                if (freopen(path, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
            }
        } else hos_crash_record_prepare(NULL);   /* an externally supplied stderr, not the game's log */
    }
    hos_log("longshot %s", LONGSHOT_VERSION);   /* (the log's first line: which build a report comes from) */
    const char *hos_report_run_id(void);
    hos_log("run_id: %s", hos_report_run_id());
    hos_log_flush();   /* (the run's own boundary, on disk before anything written straight to stderr: on Windows
                          hos_log batches up to 250 ms, and a fast start that fails right after (no image, a guest
                          window that can't be reserved, an image that can't be opened) writes its line direct —
                          physically before the queued banner, so the crash dialog's reader gated at the run's
                          run_id would never see the failure it is there to explain. The flush costs one write at
                          start, and the report keeps both the version and the startup-failure line (issue #1374,
                          review round three)) */
    hos_game_layout_log();
    driver_env_log();
    void hos_crash_record_log_notes(void);
    hos_crash_record_log_notes();
    removed_switch_notes();
    void hos_control_start(const char *version);
    hos_control_start(LONGSHOT_VERSION);   /* (HOS_CONTROL=<socket>: the control bridge, host/control.c) */
    /* (longshot) the window after a crash: a helper that waits for this run to end (host/hos_crash_dialog.c), started before
       the guest, the renderer, the sound and the input; none for --prepare-shaders, HOS_HEADLESS or HOS_CRASH_WATCH=0 */
    void hos_crash_watch_start(int argc, char **argv);
    hos_crash_watch_start(argc, argv);
    const char *image = NULL;
    /* (longshot) --compile-shaders all or most: what a preparation of this run builds (gpu/vk/vk_draw.cpp compile_all), over
       compile_shaders= in longshot_options.ini; as RX_VK_COMPILE_SHADERS, set before --prepare-shaders runs, wherever it stands */
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--compile-shaders")) {
#ifdef _WIN32
            char set[64];
            snprintf(set, sizeof set, "RX_VK_COMPILE_SHADERS=%s", argv[i + 1]);
            _putenv(set);
#else
            setenv("RX_VK_COMPILE_SHADERS", argv[i + 1], 1);
#endif
        }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--romfs") && i + 1 < argc) hos_romfs_dir = argv[++i];
        else if (!strcmp(argv[i], "--compile-shaders") && i + 1 < argc) i++;   /* (taken above) */
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) hos_user_dir = argv[++i];
        else if (!strcmp(argv[i], "--trace")) hos_trace = 1;
        else if (!strcmp(argv[i], "--prepare-shaders")) {   /* (longshot) a build's last step: no game */
#ifdef _WIN32
            _putenv("LONGSHOT_PREPARE_ONLY=1");
#else
            setenv("LONGSHOT_PREPARE_ONLY", "1", 1);
#endif
            int rx_prepare_shaders(void);
            if (rx_prepare_shaders()) {
                printf("@@done shaders\n");
                return 0;
            }
            printf("@@error no usable Vulkan here: the game prepares its shaders at its first start\n");
            return 3;
        }
        else if (!image) image = argv[i];
    }
#ifdef _WIN32
    {   /* (longshot) the Discord status (discord_rpc.c), a game run only (a --prepare-shaders run returned above). Linux starts
           it in its own main, below; on Windows it was never started: no status and no "discord:" line in any log */
        void hos_discord_start(void);
        hos_discord_start();
    }
#endif
    static char beside_image[MAX_PATH], beside_romfs[MAX_PATH], beside_user[MAX_PATH];
    if (!image) {   /* (longshot) started with nothing, as a game is: everything beside the executable (the builder's folder) */
        char dir[MAX_PATH];
        const DWORD len = hos_game_path_a(dir, MAX_PATH);
        char *slash = len ? strrchr(dir, SEP) : NULL;
        if (slash) {
            *slash = 0;
            SetCurrentDirectoryA(dir);
            snprintf(beside_image, MAX_PATH, "%s" SEP_S "image.bin", dir);
            snprintf(beside_romfs, MAX_PATH, "%s" SEP_S "romfs", dir);
            snprintf(beside_user, MAX_PATH, "%s" SEP_S "user", dir);
            if (GetFileAttributesA(beside_image) != INVALID_FILE_ATTRIBUTES) {
                image = beside_image;
                if (!hos_romfs_dir) hos_romfs_dir = beside_romfs;
#ifndef _WIN32
                if (!hos_user_dir) hos_user_dir = saves_dir(beside_user);
#else
                if (!hos_user_dir) hos_user_dir = beside_user;
#endif
            }
        }
    }
    if (!image) {
        fprintf(stderr, "usage: %s [image.bin] [--romfs <dir>] [--user <dir>] [--trace] [--prepare-shaders] [--compile-shaders all|most]\n",
                argv[0]);
        return 2;
    }
    if (env_on("HOS_TRACE")) hos_trace = 1;
    if (env_on("HOS_HLE_STATS")) {
        void hos_hle_stats_start(void);
        hos_hle_stats_start();
    }
    if (!hos_user_dir) hos_user_dir = "user";
    recover_writes();   /* (what a write of a setting that a kill cut left: before anything reads the settings) */
    CreateDirectoryA(hos_user_dir, NULL);
    hos_options_carry();   /* (a game folder's settings from before into the user folder, once: host/options_path.c) */
    if (!reserve_guest()) {
        fprintf(stderr, "cannot reserve the guest window\n");
        return 1;
    }
    void hos_crash_test_arm(void);
    hos_crash_test_arm();   /* (HOS_CRASH_TEST: a crash on purpose, once the crash handlers are set up: host/hos_crash_dialog.c) */
#ifdef A64_MEM_ZERO
    web_fs_init(NULL, hos_romfs_dir);
    /* (the whole file, no range: the server sends it brotli-compressed, 85 -> 26 MB) */
    const int got = web_fetch_all(image, A64_MEM + IMAGE_BASE, GUEST_SPACE - IMAGE_BASE);
    if (got < 0) {
        fprintf(stderr, "cannot fetch %s\n", image);
        return 1;
    }
    size_t n = (size_t)got;
#else
    FILE *f = fopen(image, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", image);
        return 1;
    }
    /* exactly the file's size: a read into "the rest of the guest window" (~4 GB) made Windows commit physical memory
       for ~2 GB of it before the game ran (the whole heap was resident from the start, ~1.3 GB of it never used) */
    fseek(f, 0, SEEK_END);
    const long long file_size = _ftelli64(f);
    fseek(f, 0, SEEK_SET);
    if (file_size > 0) hos_commit(IMAGE_BASE, (uint64_t)file_size);
    size_t n = file_size > 0 && (uint64_t)file_size <= GUEST_SPACE - IMAGE_BASE
                   ? fread(A64_MEM + IMAGE_BASE, 1, (size_t)file_size, f) : 0;
    fclose(f);
#endif
    if (IMAGE_BASE + n != hos_image_end) {
        fprintf(stderr, "%s: %zu bytes, the lifted code expects %#llx: lift and image do not match\n", image, n,
                (unsigned long long)(hos_image_end - IMAGE_BASE));
        return 1;
    }
    hos_mem_init(hos_image_end);
    {   /* (longshot) Widescreen and ultrawide (nx2/oot_wide.py): HOS_ASPECT=<ratio> (2.3889 for 3440x1440), else the Insert menu's
           Aspect ratio (on unless it says 0) takes the main monitor's shape. The game's picture takes that shape at its own height (the
           world wider at the sides on an ultrawide screen, narrower on a 16:10 or 4:3 one), its 16:9 cameras the picture's ratio.
           An output that is not 16:9 takes precedence over both HOS_ASPECT and the Aspect ratio, matching the menu's picture. Wider
           than 16:9 the HUD, menus and movies keep the middle 16:9; narrower they fill the picture's width. Until now the one 16:9
           constant in the game's data was changed and the 16:9 picture stretched to the window. */
        const char *e = getenv("HOS_ASPECT");
        float want = e ? (float)atof(e) : 0.0f;
        if (!e) {
            int saved = -1, version = 0;   /* (the Aspect ratio's ultrawide= and options_version=, -1 / 0 without them) */
            FILE *o = fopen(hos_options_file(), "r");
            if (o) {
                char line[80];
                while (fgets(line, sizeof line, o)) {
                    if (!strncmp(line, "ultrawide=", 10)) saved = atoi(line + 10) != 0;
                    if (!strncmp(line, "options_version=", 16)) version = atoi(line + 16);
                }
                fclose(o);
            }
            void hos_monitor_prepare(void);
            int hos_monitor_screen_size(int *,int *);
            hos_monitor_prepare();
            int sw=0,sh=0;
            if (!hos_monitor_screen_size(&sw,&sh)) {
                sw=GetSystemMetrics(SM_CXSCREEN); sh=GetSystemMetrics(SM_CYSCREEN);
            }
            /* (no line: the monitor's shape; an older file's 16:9 on a screen narrower than 16:9 too: hos_aspect_on) */
            const int on = hos_aspect_on(saved, version, sw, sh);
            if (on && sh > 0) want = (float)sw / (float)sh;
        }
        extern volatile uint64_t hos_wide_out, hos_wide_scene;
        extern volatile float hos_wide_ratio, hos_wide_squeeze, hos_wide_margin;
        uint32_t hos_output_size(int height);
        const uint32_t output_w = hos_output_size(0), output_h = hos_output_size(1);
        /* An output of a shape of its own (the Insert menu's Aspect ratio: 21:9, 16:10, 4:3, a 32:9 surround...) asks for that
           shape, over HOS_ASPECT and Ultrawide, even if the OS reports one monitor (host/hos_wide_size.h) */
        if (hos_output_own_shape(output_w, output_h)) want = (float)output_w / (float)output_h;
        const double game = 16.0 / 9.0;
        /* (a screen narrower than 16:9 too, 16:10 to 5:4: the picture keeps the game's height and is narrower, the
           cameras take its ratio, and the HUD fills its width instead of a middle 16:9 wider than the screen. A 4:3 CRT
           at the 1440 output: picture 1920 x 1440, scene 1440 x 1080, HUD 100%) */
        if (want > game * 1.01 || (want > 1.0f && want < game * 0.99)) {
            const double r = hos_wide_clamp(want);
            /* (the height kept, the width at the screen's ratio, at most hos_wide_max_px() pixels (5120 x 2160's, a 21:9 screen's
               native at the 4K output) with the shape kept: host/hos_wide_size.h, which the Insert menu's Output and Render
               resolution rows share) */
            unsigned ow, oh;
            hos_wide_size(output_h, r, hos_wide_max_px(), &ow, &oh);
            const unsigned sh = oh * 3 / 4, sw = (unsigned)(ow * 0.75 / 8 + 0.5) * 8;   /* (the scene, 3/4 of the picture as shipped) */
            hos_wide_out = (uint64_t)oh << 32 | ow;
            hos_wide_scene = (uint64_t)sh << 32 | sw;
            hos_wide_ratio = (float)ow / (float)oh;
            hos_wide_squeeze = (float)fmin(1.0, game / ((double)ow / oh));   /* (a narrower screen: the whole width) */
            hos_wide_margin = (1.0f - hos_wide_squeeze) / 2.0f;
            hos_aspect_ratio = hos_wide_ratio;
            hos_log("boot: widescreen: picture %ux%u, scene %ux%u, camera ratio %.4f, HUD and movies in the middle %.1f%%", ow, oh, sw, sh,
                    (double)hos_wide_ratio, hos_wide_squeeze * 100.0);
        } else if (want > 1.0f) {
            hos_log("boot: widescreen: a %.4f screen is 16:9: the game's own picture", (double)want);
        }
    }
    hos_log("boot: image %zu MB at %#llx, %llu MB of memory for the game", n >> 20, IMAGE_BASE,
            (unsigned long long)(hos_total_memory >> 20));
#ifndef A64_MEM_ZERO
    memory_notice();
#endif
    void hos_mods_init(const char *image_path);
    hos_mods_init(image);   /* mods.c: <exe folder>\mods (RomFS files) */
    void hos_cheats_init(void);
    hos_cheats_init();   /* (hookshot) cheats.c: the cheats of the mods that are on */

    Ctx *c = hos_boot_main_thread(hos_main_stack_size);
    uint64_t sp = c->x[31];
    void hos_prof_start(void);
    hos_prof_start();   /* HOS_PROFILE_EVERY=<seconds>, the samplers, HOS_PROFILE=1 */
    void hos_chain_start(void);
    hos_chain_start();  /* HOS_CHAIN=<path> */
    hos_ab_start();     /* (longshot) HOS_AB=<switch>=<value>: an A/B within the run (host/hos_ab.c), before the game's threads */
#ifdef _WIN32
    timeBeginPeriod(1);   /* 1 ms timer resolution: the 60 Hz vsync and the game's frame pacing sleep in short steps */
    no_power_throttling();
    ws_floor();   /* (the game's memory kept in RAM under memory pressure: host/ws_floor.h) */
#endif
    void hos_display_start(void);
    hos_display_start();  /* the game's window; HOS_HEADLESS=1 for none */
    /* nn::init::Start's order (sdk+0xfa060), with rtld's three callbacks done here: f1 only marks rtld initialized,
       f2 is every module's DT_INIT, f3 the DT_FINIs (not needed: we never return from nnMain to unload). */
    call_guest(c, hos_entry_init_libc0, sp, "_init_libc0");
    c->x[0] = hos_thread_handle(hos_self());   /* the main thread's handle */
    c->x[1] = 0;                               /* program arguments: none (an unmapped address) */
    call_guest_args(c, hos_entry_nnosInitialize, sp, "nnosInitialize");
    void hos_thread_adopt_guest(HosThread *t);
    hos_thread_adopt_guest(hos_self());
    call_guest(c, hos_entry_init_libc1, sp, "_init_libc1");
    /* nninitInitializeSdkModule (sdk+0xfa000) only opens the SDK's service clients (sm:, diag, oe, aoc, err, fs,
       pctl) over IPC; the HLE stands in for every one of them, so it is not run. */
    call_guest(c, hos_entry_nninitStartup, sp, "nninitStartup");
    call_guest(c, hos_entry_init_libc2, sp, "_init_libc2");
    for (int i = 0; i < hos_module_count; i++) {
        char what[64];
        snprintf(what, sizeof what, "%s DT_INIT", hos_module_name[i]);
        call_guest(c, hos_module_init[i], sp, what);
    }
    call_guest(c, hos_entry_nnMain, sp, "nnMain");
    /* (longshot) the game is over: RenHDrum's backends stop and let go of the pads (host/rumble_renhdrum.c) */
    void hos_sdl_vibration_shutdown(void);
    hos_sdl_vibration_shutdown();
    hos_log("nnMain returned");
    void hos_pad_speaker_shutdown(void);   /* (longshot) host/pad_speaker.c */
    hos_pad_speaker_shutdown();
    void hos_crash_clean_end(void);
    hos_crash_clean_end();
    return 0;
}

#ifndef _WIN32
/* (linux) The window belongs on the process's main thread (SDL), so the game runs on a thread of its own, with the
   stack the guest main thread's lifted code needs (the main thread has the system's 8 MB): host/posix/display_sdl.c */
static int game_argc;
static char **game_argv;
static DWORD WINAPI game_thread(void *p) {
    (void)p;
    const UINT result = (UINT)game_main(game_argc, game_argv);
    void hos_crash_clean_end(void);
    hos_crash_clean_end();
    ExitProcess(result);
}
/* (longshot, linux) Room in the drivers' own shader caches for what the preparation builds. The pipelines the notes predict (~43,000
   in OoT, vk_draw.cpp predict_run) are built into the driver's disk cache alone, not into longshot_vk_pipelines.bin, which is read in whole
   at every start. NVIDIA's cache holds 1 GiB by default and cleans itself down to that as it is written: a full preparation filled
   it to the limit (1026 MB) and the pipelines it dropped were compiled again in play. Mesa's (RADV, ANV) has the same 1 GiB default.
   Raised for this process only, before anything loads Vulkan; a value the player set (or longshot_env.txt) is kept. Windows: the
   NVIDIA driver takes its size from the control panel's Shader Cache Size alone (no environment variable), for every program;
   the launcher raises it through NVIDIA's driver settings (LongshotLauncher's DriverSettings.RaiseShaderCache), and the game
   reads it for the log and the pipeline cache file's rule (gpu/vk/nvidia_cache_limit.h) */
static void driver_cache_room(void) {
    setenv("__GL_SHADER_DISK_CACHE_SIZE", "10737418240", 0);   /* (10 GiB, bytes) */
    setenv("MESA_SHADER_CACHE_MAX_SIZE", "10G", 0);
}
#include <errno.h>
#include <sys/stat.h>
/* (longshot, linux) NVIDIA's driver keeps no shader cache at all when __GL_SHADER_DISK_CACHE_PATH names a folder that does not exist:
   it neither creates it nor falls back to ~/.cache/nvidia, and every start compiles every pipeline again (a test of 300 pipelines:
   7.9 ms each at the first start and at the second, against 0.06 ms from the cache; driver 620.70). The folder a player or a
   launcher named is made here, before anything loads Vulkan. Mesa makes its own (MESA_SHADER_CACHE_DIR, parents too). Not needed:
   NVIDIA files the cache by the program's file name alone (bin/longshot), not its folder, bytes or date, nor VkApplicationInfo, so
   an update in place, a folder moved or copied and every Longshot folder on the PC share one cache (a cache of another driver or
   GPU is the driver's to drop) */
static void driver_cache_folder(void) {
    const char *dir = getenv("__GL_SHADER_DISK_CACHE_PATH");
    if (!dir || !*dir || strlen(dir) >= 4096) return;
    char path[4096];
    strcpy(path, dir);
    for (char *p = path + 1;; p++) {   /* (each parent, then the folder itself: mkdir -p) */
        const char c = *p;
        if (c != '/' && c) continue;
        *p = 0;
        if (mkdir(path, 0700) != 0 && errno != EEXIST) {
            fprintf(stderr, "vk: __GL_SHADER_DISK_CACHE_PATH %s: cannot make %s (%s): NVIDIA's driver keeps no shader cache\n", dir,
                    path, strerror(errno));
            return;
        }
        if (!c) {   /* (a file already at that name counts as made for mkdir, but the driver can't use it) */
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
                fprintf(stderr, "vk: __GL_SHADER_DISK_CACHE_PATH %s: cannot make it, a file has that name: NVIDIA's driver keeps no shader cache\n", dir);
            return;
        }
        *p = '/';
    }
}
/* (longshot, linux) RADV_FORCE_VRS_CONFIG_FILE dropped before anything loads Vulkan. The Steam Deck's Game Mode sets it for
   Steam and everything it starts, naming a file it writes the Half Rate Shading rate to (/tmp/radv_vrs.<random>, "1x1" when
   off). When that file exists, RADV forces VRS for the device and puts that into every graphics pipeline's key, so nothing
   built without it is found, in the driver's cache or in ours: measured on a Steam Deck OLED (RADV, Mesa 26.2.0-devel), the
   same install compiled its 32,438 noted pipelines at about 20 a second (25-30 minutes) with the variable naming a file, empty
   or "1x1", and loaded them in 22 s without it or with it naming no file. The preparation (the Builder, a first start from the
   desktop) runs without it, so every start from Game Mode compiled again what it built. Dropped only when it names a file that
   exists, which is when RADV reads it; no other driver reads it. RX_VK_HALF_RATE_SHADING=1 keeps it: Steam's Half Rate Shading
   works for Longshot then (little: RADV leaves a fragment program that reads its position at full rate, and nearly all of
   ours do), and the starts in Game Mode compile their own pipelines. RADV_FORCE_VRS, a rate someone set by hand, is kept.
   The variable is named in LONGSHOT_DRIVER_ENV_SET for the renderer's driver cache line. A restart (hos_relaunch.c) starts
   again from the first environment and drops it again */
static void driver_env_choose(void) {
    const char *file = getenv("RADV_FORCE_VRS_CONFIG_FILE");
    struct stat st;
    if (!file || !*file || stat(file, &st) != 0) return;
    const char *keep = getenv("RX_VK_HALF_RATE_SHADING");
    if (keep && !strcmp(keep, "1")) {
        snprintf(driver_env_said, sizeof driver_env_said,
                 "vk: RADV_FORCE_VRS_CONFIG_FILE kept (RX_VK_HALF_RATE_SHADING=1): Steam's Half Rate Shading reaches the game, "
                 "and RADV gives every graphics pipeline another key than the preparation's, so they are compiled again");
    } else {
        snprintf(driver_env_said, sizeof driver_env_said,
                 "vk: RADV_FORCE_VRS_CONFIG_FILE=%.300s dropped: with it RADV gives every graphics pipeline another key than the "
                 "preparation's and compiles them all again; Steam's Half Rate Shading has no effect on Longshot "
                 "(RX_VK_HALF_RATE_SHADING=1 keeps it)", file);
        unsetenv("RADV_FORCE_VRS_CONFIG_FILE");
        setenv("LONGSHOT_DRIVER_ENV_SET", "RADV_FORCE_VRS_CONFIG_FILE", 1);
    }
    fprintf(stderr, "%s\n", driver_env_said);
}
int main(int argc, char **argv) {
    {   /* (longshot) the crash window's helper of this run (host/hos_crash_dialog.c): first, so it starts nothing of the game */
        int hos_crash_helper_main(int argc, char **argv);
        const int helper = hos_crash_helper_main(argc, argv);
        if (helper >= 0) return helper;
    }
#ifdef TRACY_ENABLE
    hos_tracy_start();   /* (LONGSHOT_TRACY: the profiler's client, in the game alone: host/hos_tracy.h) */
#endif
    int hos_display_init(void);
    void hos_display_loop(void);
    hos_game_layout();   /* (the game folder's cache/ and logs/, before anything writes there, --prepare-shaders too: host/game_layout.c) */
    {
        void hos_relaunch_keep_env(void);   /* (host/hos_relaunch.c: whether the game was given a stderr, for a restart) */
        hos_relaunch_keep_env();
    }
    load_longshot_env();
    hos_profiling_env();   /* (HOS_PROFILE=1, host/profiling.c: after the file, which may set it) */
    hos_options_choose(argc, argv);   /* (before the Discord status reads it, below: host/options_path.c) */
    driver_cache_room();
    driver_cache_folder();
    driver_env_choose();
    game_argc = argc, game_argv = argv;
    int prepare_shaders = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--prepare-shaders")) prepare_shaders = 1;
        else if (!strcmp(argv[i], "--romfs") || !strcmp(argv[i], "--user") || !strcmp(argv[i], "--compile-shaders")) i++;
    }
    /* The builder's preparation worker needs Vulkan, but no SDL display. */
    const int window = prepare_shaders ? 0 : hos_display_init();
    if (window < 0) {
        hos_log_flush();
        return 1;
    }
    if (!prepare_shaders) {   /* (longshot) the Discord status (discord_rpc.c): only a game run */
        void hos_discord_start(void);
        hos_discord_start();
    }
    HANDLE t = CreateThread(NULL, 64u << 20, game_thread, NULL, 0, NULL);
    if (!t) {
        fprintf(stderr, "cannot start the game's thread\n");
        return 1;
    }
    SetThreadDescription(t, L"Game");
    if (window) hos_display_loop();   /* (does not return: the window's events until the process ends) */
    WaitForSingleObject(t, INFINITE);
    return 0;
}
#endif
