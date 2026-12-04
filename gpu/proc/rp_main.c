/* longshot_render: the renderer role's entry (gpu/proc/rp_role.h). The builder's role maps the guest window and the
   render arena and loads this; here the renderer's own sandbox is finished (the seccomp filter: Landlock is the
   builder's, applied before the exec), the builder is greeted, and the memory import the renderer will need is tried
   on a real page of the guest window before the game exists: a 64 KB page written here, imported into Vulkan as a host
   pointer (VK_EXT_external_memory_host: NVIDIA) or as a dma-buf of the memfd (udmabuf: AMD, Intel), copied by the GPU
   into a buffer of its own and compared. The answer, ready or refuse, decides whether the builder starts the game split
   or in-process. Then rp_render_serve (the stub, phase 3) serves the game.

   Everything said goes to stderr as "render: ..." lines, which the builder tees into longshot_log.txt.

   Built as longshot_render.so (Linux). Windows (longshot_render.dll, phase 6's groundwork): the channel is two pipes
   (length-prefixed messages), the guest window a view of the builder's SEC_RESERVE section, and the self-test commits a
   64 KB page of that view and imports it as a host pointer (VK_EXT_external_memory_host: whether each vendor's Windows
   driver takes section-backed pages is the open question this answers on a real PC). No seccomp: the process's box is
   the builder's (low integrity, a restricted token, a job). Its `ready` says window=1 when the window module
   (rp_window_win.c) is linked in: the builder starts the game split only then. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "rp_role.h"
#include "rp_font_pack.h"
#include "rp_shared.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define RP_EXPORT __declspec(dllexport)
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "../../host/hos_crash_record.h"
#else
#define RP_EXPORT __attribute__((visibility("default")))
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "../../host/sandbox_plan.h"
#include "../../host/hos_crash_record.h"
#include <signal.h>
#include <ucontext.h>
#if defined(__x86_64__)
#define SBX_ARCH_NATIVE SBX_ARCH_X86_64
#elif defined(__aarch64__)
#define SBX_ARCH_NATIVE SBX_ARCH_AARCH64
#else
#define SBX_ARCH_NATIVE 0u
#endif
struct sbx_fprog { unsigned short len; SbxBpf *filter; };   /* (struct sock_fprog's layout, as host/sandbox_linux.c) */
#endif

static void say(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "render: %s\n", line);
    fflush(stderr);
}

/* ---- the control channel ---- */

static int said_end;   /* the builder said gone or quit, or the channel closed */

#ifdef _WIN32
/* two pipes (rp_role.h): a message is its length (u32, little-endian) then its bytes */
static HANDLE chan_rd, chan_wr;

static int write_all(const void *p, DWORD n) {
    DWORD done = 0;
    while (done < n) {
        DWORD w = 0;
        if (!WriteFile(chan_wr, (const char *)p + done, n - done, &w, NULL) || !w) return -1;
        done += w;
    }
    return 0;
}
static int read_all(void *p, DWORD n) {
    DWORD done = 0;
    while (done < n) {
        DWORD r = 0;
        if (!ReadFile(chan_rd, (char *)p + done, n - done, &r, NULL) || !r) return -1;
        done += r;
    }
    return 0;
}
static int send_raw(const char *m, int n) {
    const uint32_t len = (uint32_t)n;
    const unsigned char hdr[4] = {(unsigned char)len, (unsigned char)(len >> 8), (unsigned char)(len >> 16),
                                  (unsigned char)(len >> 24)};
    return write_all(hdr, 4) || write_all(m, (DWORD)n) ? -1 : 0;
}
/* bytes waiting in the pipe: >0 some, 0 none, -1 the pipe ended */
static int pending(void) {
    DWORD avail = 0;
    if (!PeekNamedPipe(chan_rd, NULL, 0, NULL, &avail, NULL)) return -1;
    return avail > 0;
}
/* One message into m (NUL-terminated). timeout_ms < 0: wait. Its length, 0 at the channel's end, -1 on a timeout. *fd is
   always -1 (a handle comes as text, handle=) */
static int recv_msg(char *m, size_t cap, int *fd, int timeout_ms) {
    if (fd) *fd = -1;
    const ULONGLONG until = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        const int p = pending();
        if (p < 0) return 0;
        if (p > 0 || timeout_ms < 0) break;
        if (GetTickCount64() >= until) return -1;
        Sleep(5);
    }
    unsigned char hdr[4];
    if (read_all(hdr, 4)) return 0;
    const uint32_t len = hdr[0] | (uint32_t)hdr[1] << 8 | (uint32_t)hdr[2] << 16 | (uint32_t)hdr[3] << 24;
    if (len >= cap || len > RP_MSG_MAX) return 0;   /* (the builder broke the framing: the channel is done) */
    if (len && read_all(m, len)) return 0;
    m[len] = 0;
    return (int)len;
}
static char *strndup_(const char *p, size_t n) {
    char *r = malloc(n + 1);
    if (r) memcpy(r, p, n), r[n] = 0;
    return r;
}
#define strndup strndup_
#define getpid() ((long)GetCurrentProcessId())
#else
static int chan = -1;
static int send_raw(const char *m, int n) { return send(chan, m, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -1; }
#endif

static int send_msg(const char *kind, const char *fmt, ...) {
    char m[RP_MSG_MAX];
    int n = snprintf(m, sizeof m, "%s\n", kind);
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        n += vsnprintf(m + n, sizeof m - (size_t)n, fmt, ap);
        va_end(ap);
    }
    if (n >= (int)sizeof m) n = (int)sizeof m - 1;
    return send_raw(m, n);
}

#ifndef _WIN32
/* One message into m (NUL-terminated), and a passed descriptor into *fd (-1 none). timeout_ms < 0: wait. Returns its
   length, 0 at the channel's end, -1 on a timeout or an error. */
static int recv_msg(char *m, size_t cap, int *fd, int timeout_ms) {
    if (fd) *fd = -1;
    struct pollfd p = {chan, POLLIN, 0};
    int r;
    do r = poll(&p, 1, timeout_ms);
    while (r < 0 && errno == EINTR);
    if (r <= 0) return -1;
    char ctl[CMSG_SPACE(sizeof(int))];
    struct iovec io = {m, cap - 1};
    struct msghdr mh = {0};
    mh.msg_iov = &io;
    mh.msg_iovlen = 1;
    mh.msg_control = ctl;
    mh.msg_controllen = sizeof ctl;
    ssize_t n;
    do n = recvmsg(chan, &mh, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n < 0) return -1;
    m[n] = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int got;
            memcpy(&got, CMSG_DATA(c), sizeof got);
            if (fd && *fd < 0) *fd = got;
            else close(got);
        }
    return (int)n;
}
#endif

/* The value of key in message m, copied (NULL: none). The caller frees. */
static char *value_of(const char *m, const char *key) {
    const size_t k = strlen(key);
    for (const char *l = strchr(m, '\n'); l && *++l;) {
        const char *e = strchr(l, '\n');
        const size_t len = e ? (size_t)(e - l) : strlen(l);
        if (len > k && !strncmp(l, key, k) && l[k] == '=') return strndup(l + k + 1, len - k - 1);
        l = e;
        if (!l) break;
    }
    return NULL;
}

static int is_kind(const char *m, const char *kind) {
    const size_t k = strlen(kind);
    return !strncmp(m, kind, k) && (m[k] == '\n' || !m[k]);
}

static int builder_said_end(void) {
    if (said_end) return 1;
    char m[RP_MSG_MAX];
    for (;;) {
        const int n = recv_msg(m, sizeof m, NULL, 0);
        if (n < 0) return said_end;
        if (n == 0 || is_kind(m, "gone") || is_kind(m, "quit")) return said_end = 1;
    }
}

static void fatal(const char *why, int code) {
    say("FATAL: %s", why);
    send_msg("fatal", "why=%s\n", why);
#ifdef _WIN32
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), (UINT)code);
#endif
    _exit(code);
}

#ifdef _WIN32
/* ---- Windows: no seccomp (the builder's token, integrity and job are the box); the crash record from the
   unhandled-exception filter ---- */

static void apply_seccomp(void) { say("sandbox: the builder's low-integrity restricted token and job (no seccomp on Windows)"); }

static LONG WINAPI on_crash(EXCEPTION_POINTERS *e) {
    HosCrashContext c = {0};
    c.reason = HOS_CRASH_REASON_EXCEPTION;
    c.thread = "render";
    c.code = e && e->ExceptionRecord ? (uint32_t)e->ExceptionRecord->ExceptionCode : 0;
    c.native_exception = e ? e->ExceptionRecord : NULL;
    c.native_context = e ? e->ContextRecord : NULL;
    c.exception_filter = 1;
#if defined(_M_X64) || defined(__x86_64__)
    if (e && e->ContextRecord) c.pc = (uintptr_t)e->ContextRecord->Rip, c.sp = (uintptr_t)e->ContextRecord->Rsp,
                               c.fp = (uintptr_t)e->ContextRecord->Rbp;
#endif
    if (e && e->ExceptionRecord && e->ExceptionRecord->NumberParameters >= 2)
        c.fault_address = (uintptr_t)e->ExceptionRecord->ExceptionInformation[1];
    fprintf(stderr, "render: crashed: exception 0x%08lx\n", (unsigned long)c.code);
    fflush(stderr);
    hos_crash_record_write(&c);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void crash_handlers(const char *version) {
    hos_crash_record_start(version);
    SetUnhandledExceptionFilter(on_crash);
}

#else

/* ---- the sandbox: the seccomp filter (Landlock is the builder's, before the exec) ---- */

static void apply_seccomp(void) {
    SbxBpf prog[64];
    const int n = SBX_ARCH_NATIVE ? sbx_seccomp_build_for(SBX_ARCH_NATIVE, prog, 64, 0, 0) : 0;
    if (!n) {
        say("sandbox: no seccomp filter for this architecture: the network stays open");
        return;
    }
    struct sbx_fprog f = {(unsigned short)n, prog};
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    long r = syscall(SYS_seccomp, 1 /* SECCOMP_SET_MODE_FILTER */, 1 /* TSYNC */ | 4 /* SPEC_ALLOW */, &f);
    if (r < 0 && errno == EINVAL) r = syscall(SYS_seccomp, 1, 1, &f);
    if (r != 0) {
        say("sandbox: the seccomp filter was refused (%s): the network stays open", strerror(errno));
        return;
    }
    say("sandbox: the network closed (seccomp, every thread): the game's deny list");
}

/* ---- the crash record: the builder's block (LONGSHOT_CRASH_BLOCK, host/hos_crash_record.c), filled by a crashing
   thread, read by the builder from outside while this process stops ---- */

static void on_crash(int sig, siginfo_t *si, void *ctx) {
    HosCrashContext c = {0};
    c.reason = HOS_CRASH_REASON_SIGNAL;
    c.thread = "render";
    c.signal_number = sig;
    c.signal_code = si ? si->si_code : 0;
    c.fault_address = si ? (uintptr_t)si->si_addr : 0;
#if defined(__x86_64__)
    const ucontext_t *u = ctx;
    if (u) c.pc = (uintptr_t)u->uc_mcontext.gregs[REG_RIP], c.sp = (uintptr_t)u->uc_mcontext.gregs[REG_RSP],
           c.fp = (uintptr_t)u->uc_mcontext.gregs[REG_RBP];
#elif defined(__aarch64__)
    const ucontext_t *u = ctx;
    if (u) c.pc = (uintptr_t)u->uc_mcontext.pc, c.sp = (uintptr_t)u->uc_mcontext.sp,
           c.fp = (uintptr_t)u->uc_mcontext.regs[29];
#else
    (void)ctx;
#endif
    {   /* (said first, on stderr, which the builder tees: async-signal-safe) */
        char line[64] = "render: crashed: signal ";
        size_t n = strlen(line);
        int v = sig, d = 1;
        while (v / d >= 10) d *= 10;
        for (; d; d /= 10) line[n++] = (char)('0' + v / d % 10);
        line[n++] = '\n';
        ssize_t w = write(2, line, n);
        (void)w;
    }
    hos_crash_record_write(&c);   /* (stops this process until the builder has read it) */
    signal(sig, SIG_DFL);
    raise(sig);
}

static void crash_handlers(const char *version) {
    hos_crash_record_start(version);
    static char alt[64 << 10];
    stack_t st = {alt, 0, sizeof alt};
    sigaltstack(&st, NULL);
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_crash;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
        sigemptyset(&sa.sa_mask);
        sigaction(sigs[i], &sa, NULL);
    }
}

#endif /* !_WIN32 */

/* ---- the import self-test ---- */

#define ST_SIZE (64u << 10)

typedef struct {
    void *lib;
    PFN_vkGetInstanceProcAddr gipa;
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    PFN_vkGetDeviceProcAddr gdpa;
    VkQueue queue;
    uint32_t family;
    VkPhysicalDeviceMemoryProperties mem;
    int has_host, has_dmabuf;
    VkDeviceSize host_align;
} st_vk;

#define IPROC(v, name) ((PFN_##name)(v)->gipa((v)->inst, #name))
#define DPROC(v, name) ((PFN_##name)(v)->gdpa((v)->dev, #name))

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

static int st_open(st_vk *v, char *dev_name, size_t dev_cap, char *why, size_t why_cap) {
#ifdef _WIN32
    v->lib = (void *)LoadLibraryW(L"vulkan-1.dll");
    if (!v->lib) return snprintf(why, why_cap, "no Vulkan loader (vulkan-1.dll: error %lu)", GetLastError()), -1;
    v->gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress((HMODULE)v->lib, "vkGetInstanceProcAddr");
#else
    v->lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!v->lib) return snprintf(why, why_cap, "no Vulkan loader (libvulkan.so.1: %s)", dlerror()), -1;
    v->gipa = (PFN_vkGetInstanceProcAddr)dlsym(v->lib, "vkGetInstanceProcAddr");
#endif
    if (!v->gipa) return snprintf(why, why_cap, "the Vulkan loader has no vkGetInstanceProcAddr"), -1;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)v->gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "longshot_render", 1, "longshot", 1,
                             VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    VkResult r = create(&ici, NULL, &v->inst);
    if (r != VK_SUCCESS) return snprintf(why, why_cap, "vkCreateInstance failed (%d)", r), -1;
    uint32_t n = 0;
    IPROC(v, vkEnumeratePhysicalDevices)(v->inst, &n, NULL);
    if (!n) return snprintf(why, why_cap, "no Vulkan device"), -1;
    VkPhysicalDevice list[16];
    if (n > 16) n = 16;
    IPROC(v, vkEnumeratePhysicalDevices)(v->inst, &n, list);
    /* (the device the renderer takes, as gpu/vk/vk_main.cpp pick_device: RX_VK_DEVICE=<n> (its index in the log) when it
       is a Vulkan 1.3 device, else the best scored: discrete, then integrated, then any, the newest driver among equals.
       The menu's GPU device row is in the options file, which this process does not read yet) */
    VkPhysicalDeviceProperties props;
    const char *chosen = getenv("RX_VK_DEVICE");
    const int target = chosen && *chosen ? atoi(chosen) : -1;
    int best = -1, best_score = -1;
    uint32_t best_driver = 0;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (uint32_t i = 0; i < n; i++) {
            IPROC(v, vkGetPhysicalDeviceProperties)(list[i], &props);
            if (props.apiVersion < VK_API_VERSION_1_3) continue;
            if (pass == 0 && target >= 0) {
                if ((int)i == target) best = (int)i;
                continue;
            }
            const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 2
                              : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                                           : 0;
            if (score > best_score || (score == best_score && props.driverVersion > best_driver))
                best = (int)i, best_score = score, best_driver = props.driverVersion;
        }
    if (best < 0) return snprintf(why, why_cap, "no Vulkan 1.3 device"), -1;
    v->phys = list[best];
    IPROC(v, vkGetPhysicalDeviceProperties)(v->phys, &props);
    snprintf(dev_name, dev_cap, "%s", props.deviceName);
    IPROC(v, vkGetPhysicalDeviceMemoryProperties)(v->phys, &v->mem);
    uint32_t ne = 0;
    IPROC(v, vkEnumerateDeviceExtensionProperties)(v->phys, NULL, &ne, NULL);
    VkExtensionProperties *ext = calloc(ne ? ne : 1, sizeof *ext);
    if (!ext) return snprintf(why, why_cap, "out of memory"), -1;
    IPROC(v, vkEnumerateDeviceExtensionProperties)(v->phys, NULL, &ne, ext);
    v->has_host = has_ext(ext, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    v->has_dmabuf = has_ext(ext, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                    has_ext(ext, ne, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    free(ext);
    if (v->has_host) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT, NULL, 0};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp, {0}};
        IPROC(v, vkGetPhysicalDeviceProperties2)(v->phys, &p2);
        v->host_align = hp.minImportedHostPointerAlignment;
    }
    uint32_t nq = 0;
    IPROC(v, vkGetPhysicalDeviceQueueFamilyProperties)(v->phys, &nq, NULL);
    VkQueueFamilyProperties qf[16];
    if (nq > 16) nq = 16;
    IPROC(v, vkGetPhysicalDeviceQueueFamilyProperties)(v->phys, &nq, qf);
    v->family = UINT32_MAX;
    for (uint32_t i = 0; i < nq && v->family == UINT32_MAX; i++)
        if (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) v->family = i;
    if (v->family == UINT32_MAX) return snprintf(why, why_cap, "no queue on %s", dev_name), -1;
    const char *want[3];
    uint32_t nw = 0;
    if (v->has_host) want[nw++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if (v->has_dmabuf) {
        want[nw++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        want[nw++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, v->family, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, nw, want, NULL};
    r = IPROC(v, vkCreateDevice)(v->phys, &dci, NULL, &v->dev);
    if (r != VK_SUCCESS) return snprintf(why, why_cap, "vkCreateDevice failed on %s (%d)", dev_name, r), -1;
    v->gdpa = IPROC(v, vkGetDeviceProcAddr);
    DPROC(v, vkGetDeviceQueue)(v->dev, v->family, 0, &v->queue);
    return 0;
}

static void st_close(st_vk *v) {
    if (v->dev) {
        DPROC(v, vkDeviceWaitIdle)(v->dev);
        DPROC(v, vkDestroyDevice)(v->dev, NULL);
    }
    if (v->inst) IPROC(v, vkDestroyInstance)(v->inst, NULL);
    /* (the loader stays loaded: the renderer will use it, and some drivers do not survive an unload) */
}

static uint32_t mem_type(const st_vk *v, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < v->mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (v->mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

/* A buffer of ST_SIZE bound to memory: imported (handle type ht, with `import` chained) or, with ht 0, host-visible
   memory of its own. */
static int st_buffer(st_vk *v, VkExternalMemoryHandleTypeFlagBits ht, const void *import, uint32_t bits, VkBuffer *buf,
                     VkDeviceMemory *mem, char *why, size_t why_cap) {
    VkExternalMemoryBufferCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                            (VkExternalMemoryHandleTypeFlags)ht};
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, ht ? &ext : NULL, 0, ST_SIZE,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkResult r = DPROC(v, vkCreateBuffer)(v->dev, &bci, NULL, buf);
    if (r != VK_SUCCESS) return snprintf(why, why_cap, "vkCreateBuffer failed (%d)", r), -1;
    VkMemoryRequirements req;
    DPROC(v, vkGetBufferMemoryRequirements)(v->dev, *buf, &req);
    const uint32_t type = ht ? mem_type(v, req.memoryTypeBits & bits, 0)
                             : mem_type(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type == UINT32_MAX) return snprintf(why, why_cap, "no memory type fits the buffer (bits %#x)", bits), -1;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, import, ht ? ST_SIZE : req.size, type};
    r = DPROC(v, vkAllocateMemory)(v->dev, &mai, NULL, mem);
    if (r != VK_SUCCESS) return snprintf(why, why_cap, "the memory could not be %s (%d)", ht ? "imported" : "made", r), -1;
    r = DPROC(v, vkBindBufferMemory)(v->dev, *buf, *mem, 0);
    if (r != VK_SUCCESS) return snprintf(why, why_cap, "vkBindBufferMemory failed (%d)", r), -1;
    return 0;
}

/* The GPU copies src to dst; 0 when done within 5 s. */
static int st_copy(st_vk *v, VkBuffer src, VkBuffer dst, char *why, size_t why_cap) {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb;
    VkFence fence = VK_NULL_HANDLE;
    int ok = -1;
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, v->family};
    if (DPROC(v, vkCreateCommandPool)(v->dev, &pci, NULL, &pool) != VK_SUCCESS) goto out;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (DPROC(v, vkAllocateCommandBuffers)(v->dev, &cai, &cb) != VK_SUCCESS) goto out;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    DPROC(v, vkBeginCommandBuffer)(cb, &bi);
    VkBufferCopy region = {0, 0, ST_SIZE};
    DPROC(v, vkCmdCopyBuffer)(cb, src, dst, 1, &region);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    DPROC(v, vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                                   NULL);
    DPROC(v, vkEndCommandBuffer)(cb);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
    if (DPROC(v, vkCreateFence)(v->dev, &fci, NULL, &fence) != VK_SUCCESS) goto out;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    VkResult r = DPROC(v, vkQueueSubmit)(v->queue, 1, &si, fence);
    if (r != VK_SUCCESS) {
        snprintf(why, why_cap, "the copy's submission failed (%d)", r);
        goto out;
    }
    r = DPROC(v, vkWaitForFences)(v->dev, 1, &fence, VK_TRUE, 5000000000ull);
    if (r != VK_SUCCESS) {
        snprintf(why, why_cap, "the GPU's copy did not finish (%d)", r);
        goto out;
    }
    ok = 0;
out:
    if (ok && !*why) snprintf(why, why_cap, "the copy could not be recorded");
    if (fence) DPROC(v, vkDestroyFence)(v->dev, fence, NULL);
    if (pool) DPROC(v, vkDestroyCommandPool)(v->dev, pool, NULL);
    return ok;
}

/* The import tried one way: the page imported, copied by the GPU into dst_mem's buffer, and compared. */
static int st_try(st_vk *v, const rp_role_handles *h, uint8_t *page, uint64_t off, int kind, char *why, size_t why_cap) {
    VkBuffer src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
    int dmabuf = -1, ok = -1;
    if (kind == RP_IMPORT_HOST) {
        if (v->host_align > ST_SIZE || (v->host_align && (uintptr_t)page % v->host_align)) {
            snprintf(why, why_cap, "host pointers need %llu-byte alignment", (unsigned long long)v->host_align);
            goto out;
        }
        VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT, NULL, 0};
        VkResult r = DPROC(v, vkGetMemoryHostPointerPropertiesEXT)(
            v->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, page, &hp);
        if (r != VK_SUCCESS || !hp.memoryTypeBits) {
            snprintf(why, why_cap, "the shared page is refused as a host pointer (%d)", r);
            goto out;
        }
        VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, NULL,
                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, page};
        if (st_buffer(v, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, &imp, hp.memoryTypeBits, &src, &src_mem,
                      why, why_cap))
            goto out;
    } else {
#ifdef _WIN32
        (void)h, (void)off;
        snprintf(why, why_cap, "no dma-bufs on Windows");
        goto out;
#else
        const int u = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
        if (u < 0) {
            snprintf(why, why_cap, "/dev/udmabuf cannot be opened (%s)", strerror(errno));
            goto out;
        }
        struct {
            uint32_t memfd, flags;
            uint64_t offset, size;
        } c = {(uint32_t)h->guest_fd, 0x01 /* UDMABUF_FLAGS_CLOEXEC */, off, ST_SIZE};
        dmabuf = ioctl(u, _IOW('u', 0x42, c) /* UDMABUF_CREATE */, &c);
        const int err = errno;
        close(u);
        if (dmabuf < 0) {
            snprintf(why, why_cap, "udmabuf refused the guest memfd (%s)", strerror(err));
            goto out;
        }
        VkMemoryFdPropertiesKHR fp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR, NULL, 0};
        VkResult r = DPROC(v, vkGetMemoryFdPropertiesKHR)(v->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dmabuf,
                                                          &fp);
        if (r != VK_SUCCESS || !fp.memoryTypeBits) {
            snprintf(why, why_cap, "the dma-buf is refused (%d)", r);
            goto out;
        }
        VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL,
                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dmabuf};
        if (st_buffer(v, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, &imp, fp.memoryTypeBits, &src, &src_mem, why,
                      why_cap))
            goto out;
        dmabuf = -1;   /* (the import owns it now) */
#endif
    }
    if (st_buffer(v, 0, NULL, 0, &dst, &dst_mem, why, why_cap)) goto out;
    void *mapped = NULL;
    if (DPROC(v, vkMapMemory)(v->dev, dst_mem, 0, ST_SIZE, 0, &mapped) != VK_SUCCESS) {
        snprintf(why, why_cap, "the copy's buffer cannot be mapped");
        goto out;
    }
    memset(mapped, 0, ST_SIZE);
    if (st_copy(v, src, dst, why, why_cap)) goto out;
    if (memcmp(mapped, page, ST_SIZE)) {
        snprintf(why, why_cap, "the GPU read other bytes than the page holds");
        goto out;
    }
    ok = 0;
out:
#ifndef _WIN32
    if (dmabuf >= 0) close(dmabuf);
#endif
    if (src) DPROC(v, vkDestroyBuffer)(v->dev, src, NULL);
    if (dst) DPROC(v, vkDestroyBuffer)(v->dev, dst, NULL);
    if (src_mem) DPROC(v, vkFreeMemory)(v->dev, src_mem, NULL);
    if (dst_mem) DPROC(v, vkFreeMemory)(v->dev, dst_mem, NULL);
    return ok;
}

/* RP_IMPORT_HOST or RP_IMPORT_DMABUF: the way the GPU reads the guest window's shared pages; RP_IMPORT_NONE and why. */
static int import_selftest(const rp_role_handles *h, char *dev, size_t dev_cap, char *why, size_t why_cap) {
    if (!h->guest || h->guest_size < 2 * ST_SIZE) return snprintf(why, why_cap, "no guest window"), RP_IMPORT_NONE;
    /* (the window's last 64 KB but one: nothing of the game's is there yet, the game is not started) */
    const uint64_t off = h->guest_size - 2 * ST_SIZE;
    uint8_t *page = (uint8_t *)h->guest + off;
#ifdef _WIN32
    /* (the view's pages are reserved: committed here as the game commits its own, the commit the section's) */
    if (!VirtualAlloc(page, ST_SIZE, MEM_COMMIT, PAGE_READWRITE))
        return snprintf(why, why_cap, "a page of the guest window's section could not be committed (error %lu)",
                        GetLastError()), RP_IMPORT_NONE;
#endif
    for (uint32_t i = 0; i < ST_SIZE; i++) page[i] = (uint8_t)(i * 131u + 7u + (i >> 8));
    st_vk v = {0};
    int kind = RP_IMPORT_NONE;
    if (st_open(&v, dev, dev_cap, why, why_cap) == 0) {
        char host_why[256] = "", dma_why[256] = "";
        const char *order = getenv("LONGSHOT_RP_IMPORT");   /* (host or dmabuf: that one alone, for the tests) */
        if (order && !*order) order = NULL;
        const int try_host = v.has_host && (!order || !strcmp(order, "host"));
        const int try_dma = v.has_dmabuf && (!order || !strcmp(order, "dmabuf"));
        if (try_host && st_try(&v, h, page, off, RP_IMPORT_HOST, host_why, sizeof host_why) == 0) kind = RP_IMPORT_HOST;
        else if (try_dma && st_try(&v, h, page, off, RP_IMPORT_DMABUF, dma_why, sizeof dma_why) == 0) kind = RP_IMPORT_DMABUF;
        else
            snprintf(why, why_cap, "%s: host pointer: %s; dma-buf: %s", dev, try_host ? host_why : "not offered",
                     try_dma ? dma_why : "not offered");
    }
    st_close(&v);
#ifdef _WIN32
    memset(page, 0, ST_SIZE);   /* (a section view's page cannot be decommitted: zero, as the game's frees are) */
#else
    madvise(page, ST_SIZE, MADV_REMOVE);   /* (the page given back: the game finds it zero) */
#endif
    return kind;
}

/* ---- the entry ---- */

static void test_act(const char *at);   /* (RP_TEST_HOOKS: the tests' deaths) */
static int test_import(char *dev, size_t cap);   /* (RP_TEST_HOOKS: the self-test's answer given, no GPU; else -1) */

static rp_role_start start;
static rp_role_handles hold;

/* The stand-in for the stub until phase 3: serves nothing, waits for the builder's end of the run. */
#ifdef _WIN32
/* (no weak symbols worth having in a DLL: RP_NO_STUB builds this stand-in, the tests' copy) */
#ifdef RP_NO_STUB
int rp_window_open(const rp_render_ctx *ctx);
void *rp_window_hwnd(void);
int rp_render_serve(const rp_render_ctx *ctx) {
    say("no renderer behind the process: the stand-in waits for the builder's end of the run");
    /* (the window module, when linked: its window made as at a start, for the tests) */
    if (rp_window_open(ctx) && getenv("RP_TEST_WINDOW")) say("test: the window %s", rp_window_hwnd() ? "made" : "NOT made");
    while (!ctx->builder_said_end()) Sleep(50);
    return 0;
}
#endif
/* whether the window module is in this library (gpu/proc/rp_window_win.c: the builder starts the game split only then).
   RP_NO_WINDOW (the tests' copy): stand-ins, no window */
#ifdef RP_NO_WINDOW
int rp_window_open(const rp_render_ctx *ctx) { return (void)ctx, 0; }
void *rp_window_hwnd(void) { return NULL; }
void rp_window_started(int ok, const void *vk) { (void)ok, (void)vk; }
void rp_window_host(void *h) { (void)h; }
static int window_built(void) { return 0; }
#else
static int window_built(void) { return 1; }
#endif
#else
__attribute__((weak)) int rp_render_serve(const rp_render_ctx *ctx) {
    say("no renderer behind the process yet: the game renders in-process (phase 3 brings the stub)");
    while (!ctx->builder_said_end()) {
        struct pollfd p = {chan, POLLIN, 0};
        poll(&p, 1, 500);
    }
    return 0;
}
#endif

RP_EXPORT int longshot_render_main(const rp_role_handles *h) {
    if (!h || h->size < sizeof *h || h->version != RP_ROLE_VERSION) {
        say("the role's handles are not this build's (version %u)", h ? h->version : 0);
        return 2;
    }
    hold = *h;
#ifdef _WIN32
    chan_rd = (HANDLE)(uintptr_t)((uint64_t)h->channel & 0xffffffffu);
    chan_wr = (HANDLE)(uintptr_t)((uint64_t)h->channel >> 32);
#else
    chan = (int)h->channel;
    /* (GNOME's libdecor-gtk aborts under the deny list: the window module will not ask for it, #3106) */
    setenv("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR", "0", 1);
#endif
    apply_seccomp();
    if (send_msg("hello", "pid=%ld\nrole=%u\nlayout=%llx\n", (long)getpid(), RP_ROLE_VERSION,
                 (unsigned long long)rp_layout_hash()))
        return say("the builder's channel is closed"), 2;
    char m[RP_MSG_MAX];
    int fonts_fd = -1;
    if (recv_msg(m, sizeof m, &fonts_fd, RP_READY_TIMEOUT_MS) <= 0 || !is_kind(m, "start"))
        return say("no start message from the builder"), 2;
#ifndef _WIN32   /* (Windows: no descriptor comes with a message, recv_msg's fd stays -1) */
    if (fonts_fd >= 0) {   /* (the menu's fonts, the builder's: a sealed memfd, read-only; rp_font_pack.h) */
        struct stat sb;
        if (!fstat(fonts_fd, &sb) && sb.st_size >= 16 && (uint64_t)sb.st_size <= RP_FONT_PACK_MAX) {
            void *p = mmap(NULL, (size_t)sb.st_size, PROT_READ, MAP_PRIVATE, fonts_fd, 0);
            if (p != MAP_FAILED) start.fonts = (const uint8_t *)p, start.fonts_size = (uint64_t)sb.st_size;
        }
        close(fonts_fd);
    }
#endif
    start.game_dir = value_of(m, "game_dir");
    start.cache_dir = value_of(m, "cache_dir");
    start.log_dir = value_of(m, "log_dir");
    start.version = value_of(m, "version");
    start.cpus = value_of(m, "cpus");
    start.language = value_of(m, "language");
    char *cb = value_of(m, "clock_base");
    start.clock_base = cb ? strtoull(cb, NULL, 10) : 0;
    free(cb);
    say("the renderer process %ld (%s)", (long)getpid(), start.version ? start.version : "?");
    crash_handlers(start.version ? start.version : "");
    test_act("start");
    char dev[256] = "", why[1024] = "";
    int kind = test_import(dev, sizeof dev);
    if (kind < 0) kind = import_selftest(h, dev, sizeof dev, why, sizeof why);
    test_act("selftest");
    if (kind == RP_IMPORT_NONE) {
        say("the import self-test failed: %s", why);
        send_msg("refuse", "why=the GPU cannot read the shared guest memory: %s\n", why);
        hos_crash_clean_end();
        return 3;
    }
    const char *name = kind == RP_IMPORT_HOST ? "host" : "dmabuf";
    say("the import self-test passed on %s: %s", dev, kind == RP_IMPORT_HOST ? "host pointers" : "dma-bufs (udmabuf)");
#ifdef _WIN32
    send_msg("ready", "import=%s\ndevice=%s\nwindow=%d\n", name, dev, window_built());
#else
    send_msg("ready", "import=%s\ndevice=%s\n", name, dev);
#endif
    test_act("ready");
    for (;;) {
        int fd = -1;
        const int n = recv_msg(m, sizeof m, &fd, -1);
        if (n <= 0 || is_kind(m, "quit") || is_kind(m, "gone")) {
#ifndef _WIN32
            if (fd >= 0) close(fd);
#endif
            hos_crash_clean_end();
            return 0;
        }
        if (is_kind(m, "game")) {
            char *pid = value_of(m, "pid");
#ifdef _WIN32
            char *hv = value_of(m, "handle");   /* (a SYNCHRONIZE handle of the game, the builder's duplicate) */
            const intptr_t game = hv ? (intptr_t)strtoull(hv, NULL, 16) : 0;
            free(hv);
#else
            const intptr_t game = fd;
#endif
            rp_render_ctx ctx = {&hold, &start, kind, pid ? strtoll(pid, NULL, 10) : 0, game, fatal, builder_said_end};
            free(pid);
            test_act("game");
            const int code = rp_render_serve(&ctx);
#ifdef _WIN32
            if (game) CloseHandle((HANDLE)game);
#else
            if (fd >= 0) close(fd);
#endif
            if (!code) hos_crash_clean_end();
            return code;
        }
#ifndef _WIN32
        if (fd >= 0) close(fd);
#endif
    }
}

#ifdef RP_TEST_HOOKS
/* RP_TEST_ACT=<at>:<what>: at the step `at` (start, selftest, ready, game), `what`: refuse (a refusal said), hang,
   crash (SIGSEGV), fatal (the death notice, then exit 70), exit (exit 0 unasked). Built only into the tests' copy. */
static void test_act(const char *at) {
    const char *a = getenv("RP_TEST_ACT");
    const size_t k = strlen(at);
    if (!a || strncmp(a, at, k) || a[k] != ':') return;
    const char *what = a + k + 1;
    say("test: %s at %s", what, at);
    if (!strcmp(what, "refuse")) {
        send_msg("refuse", "why=the test refused\n");
#ifdef _WIN32
        fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 3);
#endif
        _exit(3);
    } else if (!strcmp(what, "hang")) {
#ifdef _WIN32
        for (;;) Sleep(1000);
#else
        for (;;) pause();
#endif
    } else if (!strcmp(what, "crash")) {
        *(volatile int *)(uintptr_t)8 = 1;
    } else if (!strcmp(what, "fatal")) {
        fatal("the test's device lost", 70);
    } else if (!strcmp(what, "exit")) {
        _exit(0);
    }
}
/* RP_TEST_IMPORT=host|dmabuf|none: the self-test's answer, the GPU not asked (the tests run where there is none) */
static int test_import(char *dev, size_t cap) {
    const char *a = getenv("RP_TEST_IMPORT");
    if (!a) return -1;
    snprintf(dev, cap, "the test's GPU");
    return !strcmp(a, "host") ? RP_IMPORT_HOST : !strcmp(a, "dmabuf") ? RP_IMPORT_DMABUF : RP_IMPORT_NONE;
}
#else
static void test_act(const char *at) { (void)at; }
static int test_import(char *dev, size_t cap) { (void)dev, (void)cap; return -1; }
#endif
