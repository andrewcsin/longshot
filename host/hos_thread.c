/* Guest threads: one host thread each, with its own Ctx, TLS block and thread-local region.

   TPIDR_EL0 (TLS): a 4 KB block per thread, TP in its middle. TOTK's main reads its one thread-local at TP+0x10
   (local-exec, after AArch64's 16-byte TCB); the area below TP is zeroed room for whatever the SDK's musl keeps
   there. TPIDRRO_EL0 (thread-local region): 0x200 bytes; the SDK's nn::os keeps the current ThreadType* at
   +0x1F8, so lifted SDK code that reads it inline finds the same thread the HLE knows. */
#include "hos.h"
#include "hos_crash_record.h"
#include "hos_report_prefixes.h"
#include "log_redact.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifdef TRACY_ENABLE
#define HT_WRAP_LOCKS   /* (LONGSHOT_TRACY: this file's locks that have to wait are zones) */
#include "hos_tracy.h"
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION   /* (older Windows SDKs lack it: Windows 10 1803 and later take it) */
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#include <emmintrin.h>
#ifdef __EMSCRIPTEN__
#include <sched.h>
#include <stdatomic.h>
#include <unistd.h>
#endif

struct HosThread {
    Ctx ctx;
    uint64_t guest_tt, entry, arg, stack, stack_size, id;
    uint64_t tls_block, tlr;
    int priority, ideal_core;
    uint64_t core_mask;
    uint64_t tls_slots[HOS_TLS_SLOTS];
    char name[48];
    HANDLE handle;
    int started;
    int serial;   /* one of the frame's serial threads (hos_thread_serial), set with the name */
    /* the kernel side (hos_svc.c): this thread's Horizon handle and the event it blocks on */
    uint32_t kernel_handle;
    HANDLE wake;
    /* virtual cores (HOS_VCORES): the core held + 1 (0: none), the last one, a better waiter's request, queued, and
       whether it has run without one since an escape (vc_acquire; until its next block, hos_vcore_away, or the next
       hos_vcore_back); vc_starved: waiting longer than HOS_VCORE_STARVE_US (it goes first at the next release) */
    int vc_held, vc_last, vc_queued, vc_escaped, vc_starved;
    volatile int vc_kick;
    int64_t vc_since;
    /* (the gate's slow path, vc_lock) the cores a queued waiter is counted on (vc_enqueue), and the wake-ups of it still to be
       made after vc_lock is let go: hos_thread_destroy waits for them */
    unsigned vc_wait_mask;
    volatile int vc_wakes;
    /* (longshot) a long wait's cause (HOS_VCORE_LOG_MS, vc_long_wait): when it took the core it holds and when a waiter asked
       for it; and, as a grant ends its wait, the thread that let the core go, its priority, how long it had held it and how
       long before it let go it was asked (-1: never) */
    int64_t vc_held_at, vc_kick_at;
    char vc_by[48];
    int vc_by_prio;
    int64_t vc_by_held, vc_by_asked;
    /* (longshot) the frame trace (RX_VK_FRAME_TRACE, MkwVkHost thread_times): time waiting for a core and time blocked (from
       hos_vcore_away to hos_vcore_back, the core's wait taken out), in ns, counted while hos_fps_timing is on */
    volatile int64_t vc_wait_total, blocked_total;
    int64_t away_at;
    CONDITION_VARIABLE vc_cv;
    /* (longshot) fibers: the context running now (NULL: ctx, the thread's own), the thread's host fiber once it
       switched to a guest fiber */
    Ctx *volatile run_ctx;
    void *host_fiber;
};

/* The SDK's own mutexes (InternalCriticalSection) tag a lock word with the owner's handle, read from
   ThreadType+0x1B0 through TLR+0x1F8 (sdk+0x13186c). Every thread gets a unique handle there. */
#define TT_HANDLE 0x1B0
static volatile LONG next_handle = 0x10000;
uint32_t hos_thread_handle(HosThread *t) { return t->kernel_handle; }

/* nnosInitialize gives the main thread the SDK's own ThreadType (it writes TLR+0x1F8): adopt it, so the HLE and the
   SDK agree on which object is the current thread. */
void hos_thread_adopt_guest(HosThread *t) {
    uint64_t tt = G64(t->tlr + 0x1F8);
    if (tt && tt != t->guest_tt) {
        t->guest_tt = tt;
        G32(tt + TT_HANDLE) = t->kernel_handle;
    }
}
int hos_thread_prio(HosThread *t) { return t->priority; }

int hos_trace;
extern const uint64_t hos_thread_start_hook, hos_thread_exit_hook;   /* gen/hos_image.c */
static _Thread_local HosThread *cur;
static SRWLOCK threads_lock = SRWLOCK_INIT;
static HosThread *threads[1024];
static int nthreads;
static volatile LONG64 next_id = 0x50;

HosThread *hos_self(void) { return cur; }
Ctx *hos_ctx(void) { return cur ? (cur->run_ctx ? cur->run_ctx : &cur->ctx) : NULL; }
uint64_t hos_thread_guest(HosThread *t) { return t->guest_tt; }
uint64_t hos_thread_id(HosThread *t) { return t->id; }
const char *hos_thread_name(HosThread *t) { return t->name; }
uint64_t *hos_tls_slots(HosThread *t) { return t->tls_slots; }
/* The core a thread runs on. Most of TOTK's threads have no ideal core (-2, "use default") and a one-core affinity
   mask, so the mask decides; the engine keys per-core resources (its command memory arenas, for one) on
   GetCurrentCoreNumber, so threads pinned to different cores must report different ones. */
/* HOS_PIN_BY_CORE=1 (experiment): every game thread runs on the host's logical core 2 x its core number (one per
   physical core on SMT machines), so threads the game puts on the same core never run at the same time, as on the
   Switch, where TOTK keeps per-core data without locks (both MacNativeGames and totk-pc-recomp found it relies on
   that); they are still time-sliced at any instruction, not scheduled by priority as Horizon does. */
static void pin_by_core(HosThread *t) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    static int on = -1;
    if (on < 0) on = env_on("HOS_PIN_BY_CORE");
    if (on && t->handle) SetThreadAffinityMask(t->handle, (DWORD_PTR)1 << (2 * hos_thread_core(t)));
#else
    (void)t;
#endif
}
#if !defined(__EMSCRIPTEN__)
static void vc_mask_changed(HosThread *t);
static void vc_before_free(HosThread *t);
#else
#define vc_mask_changed(t) ((void)(t))
#define vc_before_free(t) ((void)(t))
#endif
void hos_thread_affinity(HosThread *t, int ideal, uint64_t mask) {
    if (ideal >= 0) t->ideal_core = ideal;
    if (mask) t->core_mask = mask;
    pin_by_core(t);
    vc_mask_changed(t);
}
uint64_t hos_thread_mask(HosThread *t) { return t->core_mask; }
void hos_thread_boost(int level) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    static int off = -1;
    if (off < 0) off = env_on("HOS_NO_PRIORITIES");
    if (!off) SetThreadPriority(GetCurrentThread(), level >= 2 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL);
#else
    (void)level;
#endif
}

int hos_cores(void) {
    static int n;
    if (!n) {
        const char *e = getenv("HOS_CORES");
        n = e && atoi(e) >= 1 && atoi(e) <= 8 ? atoi(e) : 6;   /* (mkw-recomp: a Switch 2 application's six) */
        if (!e && hos_game_cores()) n = hos_game_cores();   /* (totk_cores.c: the game set up for more cores) */
    }
    return n;
}
int hos_thread_core(HosThread *t) {
    if (!t) return 0;
    if (t->vc_held) return t->vc_held - 1;   /* (virtual cores: the one it holds) */
    const int n = hos_cores();
    if (t->ideal_core >= 0) return t->ideal_core % n;
    /* the mask's lowest core, wrapped (a thread pinned past the cores there are shares a core number: the extra
       BaseProc executors, totk_cores.c) */
    return t->core_mask ? (int)(__builtin_ctzll(t->core_mask) % (unsigned)n) : 0;
}
void hos_thread_stack(HosThread *t, uint64_t *addr, uint64_t *size) { *addr = t->stack; *size = t->stack_size; }

int hos_thread_priority(HosThread *t, int set, int value) {
    int old = t->priority;
    if (set) t->priority = value;
    return old;
}

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
static SRWLOCK log_lock = SRWLOCK_INIT, log_write_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE log_cv = CONDITION_VARIABLE_INIT;
static char *log_q[2048];
static int log_head, log_count;
static volatile LONG log_async = -1;
static volatile DWORD log_writer;   /* log_main's thread */

static int log_take_locked(char **out) {
    int n = 0;
    while (log_count) {
        out[n++] = log_q[log_head];
        log_head = (log_head + 1) % 2048;
        log_count--;
    }
    return n;
}

/* (longshot) A batch goes out in one write. stderr is unbuffered (hos_main.c), so each line was a write of its own: 30-90 a
   second in play, every one extending the log file. With the game on a slow disk (a SATA SSD, 90% full) those writes kept
   the disk busy: its 4 KB reads took 10-200 ms where they take 0.4 ms, and what the game read from it meanwhile (a page of
   its own code, a file of the game's) waited as long: the long frames of a session. */
static void log_write(char **lines, int n) {
    size_t total = 0;
    for (int i = 0; i < n; i++) total += strlen(lines[i]);
    char *all = n > 1 ? (char *)malloc(total + 1) : NULL;
    if (all) {
        size_t at = 0;
        for (int i = 0; i < n; i++) {
            const size_t len = strlen(lines[i]);
            memcpy(all + at, lines[i], len);
            at += len;
            free(lines[i]);
        }
        fwrite(all, 1, total, stderr);
        free(all);
    } else {   /* (one line, or no memory for the batch: line by line) */
        for (int i = 0; i < n; i++) {
            fputs(lines[i], stderr);
            free(lines[i]);
        }
    }
    fflush(stderr);
}

/* (longshot) and the writer waits a little after the line it is woken for, so the lines of that time go out together: a few
   writes a second however many lines there are. A queue half full goes out at once, before a burst can fill it (a full
   queue has the thread that logs write the line itself). HOS_LOG_BATCH_MS=<ms> (default 250, at most 2000; 0: the lines
   there are at each wake, as before). Nothing waiting is lost: every way out writes the queue first (log_flush,
   log_crash_filter), and the writer holds no lock while it waits */
enum { LOG_BATCH_FULL = 1024 };
static DWORD log_batch_ms(void) {
    static int ms = -1;
    if (ms < 0) {
        const char *e = getenv("HOS_LOG_BATCH_MS");
        const int v = e && *e ? atoi(e) : 250;
        ms = v < 0 ? 0 : v > 2000 ? 2000 : v;
    }
    return (DWORD)ms;
}

static DWORD WINAPI log_main(void *p) {
    (void)p;
    static char *batch[2048];
    log_writer = GetCurrentThreadId();
    for (;;) {
        AcquireSRWLockExclusive(&log_lock);
        while (!log_count) SleepConditionVariableSRW(&log_cv, &log_lock, INFINITE, 0);
        /* (log_queue wakes it at each line: until the time is up or the queue half full) */
        const ULONGLONG until = GetTickCount64() + log_batch_ms();
        for (ULONGLONG now; log_count < LOG_BATCH_FULL && (now = GetTickCount64()) < until;)
            SleepConditionVariableSRW(&log_cv, &log_lock, (DWORD)(until - now), 0);
        const int n = log_take_locked(batch);
        AcquireSRWLockExclusive(&log_write_lock);
        ReleaseSRWLockExclusive(&log_lock);
        log_write(batch, n);
        ReleaseSRWLockExclusive(&log_write_lock);
    }
}

/* the queued lines straight to the handle (crash paths: no CRT stream, no write lock) */
static void log_drain_raw(void) {
    if (!TryAcquireSRWLockExclusive(&log_lock)) return;
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    while (log_count) {
        const char *line = log_q[log_head];
        DWORD written;
        WriteFile(err, line, (DWORD)strlen(line), &written, NULL);
        log_head = (log_head + 1) % 2048;
        log_count--;
    }
    ReleaseSRWLockExclusive(&log_lock);
}

static void log_flush(void) {
    if (log_async <= 0) return;
    /* (a crash report on the writer itself, in its own write: it holds log_write_lock) */
    if (GetCurrentThreadId() == log_writer) { log_drain_raw(); return; }
    static char *batch[2048];
    AcquireSRWLockExclusive(&log_write_lock);
    AcquireSRWLockExclusive(&log_lock);
    const int n = log_take_locked(batch);
    ReleaseSRWLockExclusive(&log_lock);
    log_write(batch, n);
    ReleaseSRWLockExclusive(&log_write_lock);
}

static LPTOP_LEVEL_EXCEPTION_FILTER log_prev_filter;

static LONG WINAPI log_crash_filter(EXCEPTION_POINTERS *e) {
    if (GetCurrentThreadId() == log_writer) log_drain_raw();
    else {
        /* the writer may be in the middle of a batch: it finishes first (at most 2 s: a write stuck on the disk), then the
           rest of the queue goes out (before: the queue was left unwritten whenever the writer was busy) */
        int got = 0;
        for (int i = 0; i < 2000 && !(got = TryAcquireSRWLockExclusive(&log_write_lock)); i++) Sleep(1);
        log_drain_raw();
        if (got) ReleaseSRWLockExclusive(&log_write_lock);
    }
    return log_prev_filter ? log_prev_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}

/* Lines are written by log_main, not by the thread that logs: a write that blocks (a console; the log file while the
   disk is busy: the render thread was seen held 140-310 ms in one line's write) holds no game thread. Nothing queued is
   lost when the game ends or crashes: hos_fatal, report_crash/report_fatal (mkw_glue.c), log_crash_filter,
   svcExitProcess, the window's close and the process's exit (atexit) write the queue first. HOS_LOG_SYNC=1: each line
   written by the thread that logs it, as files and pipes were before */
static int log_queue(const char *line) {
    if (log_async < 0) {
        AcquireSRWLockExclusive(&log_lock);
        if (log_async < 0) {
            int on = !env_on("HOS_LOG_SYNC");
            if (on && !CreateThread(NULL, 0, log_main, NULL, 0, NULL)) on = 0;
            if (on) log_prev_filter = SetUnhandledExceptionFilter(log_crash_filter);
            if (on) atexit(log_flush);
            log_async = on;
        }
        ReleaseSRWLockExclusive(&log_lock);
    }
    if (!log_async) return 0;
    char *s = _strdup(line);
    if (!s) return 0;
    AcquireSRWLockExclusive(&log_lock);
    if (log_count < 2048) {
        log_q[(log_head + log_count) % 2048] = s;
        log_count++;
        ReleaseSRWLockExclusive(&log_lock);
        WakeConditionVariable(&log_cv);
        return 1;
    }
    ReleaseSRWLockExclusive(&log_lock);
    free(s);
    log_flush();
    return 0;
}
#else
static int log_queue(const char *line) { (void)line; return 0; }
static void log_flush(void) {}
#endif

void hos_log_flush(void) { log_flush(); }

/* (longshot) A line's level as the log writes it: none for info, so the lines most of the log is stay as they were; "[trace] "
   after the thread's tag for the rest, which the launcher's log reads to show info and above unless asked for more */
static const char *log_level_tag(int level) {
    switch (level) {
    case HOS_LOG_ERROR: return "[error] ";
    case HOS_LOG_WARN: return "[warn] ";
    case HOS_LOG_DEBUG: return "[debug] ";
    case HOS_LOG_TRACE: return "[trace] ";
    default: return "";
    }
}

static void hos_vlog(int level, const char *fmt, va_list ap) {
    char buf[1024], raw[1100], line[2200];
    vsnprintf(buf, sizeof buf, fmt, ap);
    if (!strncmp(buf, HOS_REPORT_DEVICE_LOST_PREFIX, sizeof HOS_REPORT_DEVICE_LOST_PREFIX - 1))
        hos_crash_record_fatal(NULL, "device lost");
    else if (!strncmp(buf, HOS_REPORT_FATAL_PREFIX, sizeof HOS_REPORT_FATAL_PREFIX - 1))
        hos_crash_record_fatal(NULL, strstr(buf, "VK_ERROR_DEVICE_LOST") ? "device lost" : "Vulkan fatal");
    snprintf(raw, sizeof raw, "[hos %s] %s%s\n", cur ? cur->name : "host", log_level_tag(level), buf);
    /* (longshot) the player's user name out before anything has the line: players send their log in (host/log_redact.h) */
    hos_log_redact(line, sizeof line, raw);
    extern volatile int hos_control_on;   /* (control.c: log lines for its subscribers) */
    if (hos_control_on) {
        void hos_control_log(const char *line);
        hos_control_log(line);
    }
    if (log_queue(line)) return;
    fputs(line, stderr);
    fflush(stderr);
}

void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    hos_vlog(HOS_LOG_INFO, fmt, ap);
    va_end(ap);
}

void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    hos_vlog(level, fmt, ap);
    va_end(ap);
}

void hos_fatal(Ctx *c, const char *fmt, ...) {
    if (!c) c = hos_ctx();
    hos_crash_record_fatal(c ? c->x : NULL, "hos_fatal");
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log_flush();
    char clean[2200];   /* (longshot) without the player's user name, as every other line (host/log_redact.h) */
    hos_log_redact(clean, sizeof clean, buf);
    fprintf(stderr, "[hos %s] FATAL: %s", cur ? cur->name : "host", clean);
    if (c) fprintf(stderr, " (lr %#llx sp %#llx)", (unsigned long long)c->x[30], (unsigned long long)c->x[31]);
    fprintf(stderr, "\n");
    fflush(stderr);
    void hos_backtrace(void), hos_hostcall_stats(void);
    hos_backtrace();
    hos_hostcall_stats();
    ExitProcess(3);
}

/* Traps from the lifted code (rt/a64_rt.c): name the thread, then stop. */
void a64_on_trap(Ctx *c, uint64_t pc, uint32_t insn, const char *why) {
    hos_fatal(c, "%s at %#llx (insn %08x)", why, (unsigned long long)pc, insn);
}

static void setup_guest(HosThread *t) {
    t->tls_block = hos_sys_alloc(0x1000, 0x1000);
    t->tlr = hos_sys_alloc(0x200, 0x200);
    G64(t->tlr + 0x1F8) = t->guest_tt;
    t->kernel_handle = (uint32_t)InterlockedIncrement(&next_handle);
    G32(t->guest_tt + TT_HANDLE) = t->kernel_handle;
    /* (longshot) SDK 22's InternalCriticalSection::IsLockedByCurrentThread reads the owner handle from TLR+0x110
       directly (SDK 21: ThreadType+0x1B0 through TLR+0x1F8). Left 0, every free mutex looked held by the caller
       and the first heap lock aborted in pthread_mutex_lock. */
    G32(t->tlr + 0x110) = t->kernel_handle;
    t->wake = CreateEventA(NULL, FALSE, FALSE, NULL);   /* auto-reset: one signal, one wake-up */
    Ctx *c = &t->ctx;
    memset(c, 0, sizeof *c);
    c->tpidr_el0 = t->tls_block + 0x800;
    c->tpidrro_el0 = t->tlr;
    c->thread = t;
}

static void track(HosThread *t) {
    AcquireSRWLockExclusive(&threads_lock);
    if (nthreads < 1024) threads[nthreads++] = t;
    ReleaseSRWLockExclusive(&threads_lock);
}

/* Host handles of every running guest thread, for the profiler (hos_prof.c). */
int hos_thread_handles(HANDLE *out, const char **names, int max) {
    int n = 0;
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads && n < max; i++)
        if (threads[i]->handle) { out[n] = threads[i]->handle; names[n] = threads[i]->name; n++; }
    ReleaseSRWLockShared(&threads_lock);
    return n;
}

/* (mkw-recomp) Every guest thread's name and guest registers as of its last call out of lifted code, with its
   frame chain from x29: what each thread of a stalled game waits in (mkw_glue.c, HOS_STATS_AFTER). */
void hos_thread_dump(void) {
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads; i++) {
        const Ctx *c = &threads[i]->ctx;
        char bt[400];
        int n = 0;
        uint64_t fp = c->x[29];
        for (int k = 0; k < 12 && fp && !(fp & 15) && fp < HOS_GUEST_SPACE && n < (int)sizeof bt - 24; k++) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(GP(fp), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
            n += snprintf(bt + n, sizeof bt - n, " %#llx", (unsigned long long)G64(fp + 8));
            const uint64_t next = G64(fp);
            if (next <= fp) break;
            fp = next;
        }
        bt[n] = 0;
        hos_log("thread %-24s lr %#llx sp %#llx x0 %#llx; frames%s", threads[i]->name, (unsigned long long)c->x[30],
                (unsigned long long)c->x[31], (unsigned long long)c->x[0], bt);
        if (hos_game_is_mkw() && c->x[30] == 0x825c6844ULL) continue;   /* (MKW's idle thread loop) */
        /* registers (current at the call out), with the text a register (or the word it points to) leads to */
        for (int r = 0; r < 29; r++) {
            uint64_t v = c->x[r], s = 0;
            MEMORY_BASIC_INFORMATION mbi;
            for (int hop = 0; hop < 2 && v > 0x100000 && v < HOS_GUEST_SPACE - 64; hop++) {
                if (!VirtualQuery(GP(v), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
                const uint8_t *p = (const uint8_t *)GP(v);
                int k = 0;
                while (k < 48 && p[k] >= 0x20 && p[k] < 0x7f) k++;
                if (k >= 6 && (p[k] == 0 || k == 48)) { s = v; break; }
                v = G64(v);
            }
            if (s) hos_log("thread %s:   x%d %#llx -> \"%.48s\"", threads[i]->name, r, (unsigned long long)c->x[r],
                           (const char *)GP(s));
        }
    }
    ReleaseSRWLockShared(&threads_lock);
}

/* HOS_FP_REPORT=1 (debugging): the FPCR / FPSR of the busiest game threads, with the thread stats */
int hos_thread_fp_report(char *out, int cap) {
    int len = 0;
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads && len < cap - 64; i++) {
        const char *nm = threads[i]->name;
        if (strstr(nm, "Main") || strstr(nm, "Worker") || strstr(nm, "Executor"))
            len += snprintf(out + len, cap - len, " %s fpcr %llx fpsr %llx;", nm,
                            (unsigned long long)threads[i]->ctx.fpcr, (unsigned long long)threads[i]->ctx.fpsr);
    }
    ReleaseSRWLockShared(&threads_lock);
    return len;
}

HosThread *hos_thread_by_handle(uint32_t h) {
    HosThread *r = NULL;
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads; i++)
        if (threads[i]->kernel_handle == h) { r = threads[i]; break; }
    ReleaseSRWLockShared(&threads_lock);
    return r;
}

/* Block on the thread's wake event (the kernel layer's lock must not be held). */
/* (HOS_CHAIN: the kernel's waits, svc mutexes, condition variables and the address arbiter, end in a wake of the
   thread itself: one key per thread, bit 62: never a guest address) */
static uint64_t wake_chain_key(HosThread *t) { return 1ULL << 62 | (uint64_t)(uintptr_t)t; }
void hos_thread_wait(HosThread *t, int64_t timeout_ns, int *timed_out) {
    DWORD ms = timeout_ns < 0 ? INFINITE : (DWORD)((timeout_ns + 999999) / 1000000);
    HOS_CHAIN(HOS_CHAIN_WAIT, wake_chain_key(t));
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "kernel wait");   /* (svc mutexes, condition variables, the address arbiter: host/hos_svc.c) */
    HT_ZONE_TEXTF(tz, "lr %#llx", (unsigned long long)(hos_ctx() ? hos_ctx()->x[30] : 0));
#endif
    const int away = hos_vcore_away();
    *timed_out = WaitForSingleObject(t->wake, ms) == WAIT_TIMEOUT;
    if (away) hos_vcore_back();
    HOS_CHAIN(HOS_CHAIN_WOKE, wake_chain_key(t));
}
void hos_thread_wake(HosThread *t) {
    HOS_CHAIN(HOS_CHAIN_SIGNAL, wake_chain_key(t));
    SetEvent(t->wake);
}

HosThread *hos_thread_of(uint64_t guest_tt) {
    HosThread *r = NULL;
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads; i++)
        if (threads[i]->guest_tt == guest_tt) { r = threads[i]; break; }
    ReleaseSRWLockShared(&threads_lock);
    return r;
}

Ctx *hos_boot_main_thread(uint64_t stack_size) {
    HosThread *t = (HosThread *)calloc(1, sizeof *t);
    t->guest_tt = hos_sys_alloc(0x400, 0x10);      /* a ThreadType for the main thread; the SDK never made one */
    t->stack_size = stack_size;
    t->stack = hos_sys_alloc(stack_size, 0x1000);
    t->id = InterlockedIncrement64(&next_id);
    t->priority = 44;                              /* main thread priority in TOTK's NPDM range */
    t->ideal_core = 0;
    t->started = 1;
    snprintf(t->name, sizeof t->name, "MainThread");
    __atomic_store_n(&t->serial, 1, __ATOMIC_RELAXED);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->handle, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);   /* a real handle, for the profiler */
    SetThreadDescription(GetCurrentThread(), L"MainThread");   /* (HOS_SAMPLE finds threads by it) */
#ifdef TRACY_ENABLE
    HT_THREAD_NAME("MainThread");
#endif
    hos_thread_pin(t->handle, t->name);
    setup_guest(t);
    t->ctx.x[31] = (t->stack + stack_size) & ~15ULL;
    cur = t;
    track(t);
    hos_vcore_back();   /* (virtual cores: before any guest code) */
    return &t->ctx;
}

static DWORD WINAPI thread_main(void *p) {
    HosThread *t = (HosThread *)p;
    cur = t;
#ifdef TRACY_ENABLE
    HT_THREAD_NAME(t->name);   /* (the guest thread's whole name: the system's keeps 15 characters on Linux) */
#endif
    Ctx *c = &t->ctx;
    c->x[0] = t->arg;
    c->x[30] = 0;
    c->x[31] = (t->stack + t->stack_size) & ~15ULL;
    A64Fn f = a64_lookup(t->entry);
    if (!f) hos_fatal(c, "thread %s: entry %#llx is not a function", t->name, (unsigned long long)t->entry);
    hos_vcore_back();   /* (virtual cores: before any guest code) */
    if (hos_trace) hos_log("thread start: entry %#llx arg %#llx", (unsigned long long)t->entry, (unsigned long long)t->arg);
    /* What the SDK's own thread entry does before the thread function (see build.py thread_hooks): nnmusl's start
       hook gives the thread its TLS (thread pointer with the DTV at TP+8, every module's TLS block) and leaves the
       thread pointer at TLR+0x1F0. Without it every thread would share one DTV, and so every thread_local. */
    uint64_t hook = hos_thread_start_hook ? G64(hos_thread_start_hook) : 0;
    if (hook) {
        c->x[0] = t->guest_tt;
        a64_icall(c, hook);
        if (G64(t->tlr + 0x1F0)) c->tpidr_el0 = G64(t->tlr + 0x1F0);
        if (hos_trace || env_on("HOS_TLS_TRACE"))
            hos_log("thread %s: TLS hook gave TP %#llx, DTV %#llx; ideal core %d mask %#llx priority %d", t->name,
                    (unsigned long long)c->tpidr_el0, (unsigned long long)G64(c->tpidr_el0 + 8), t->ideal_core,
                    (unsigned long long)t->core_mask, t->priority);
        c->x[31] = (t->stack + t->stack_size) & ~15ULL;
    }
    c->x[0] = t->arg;
    c->x[30] = 0;
    f(c);
    hook = hos_thread_exit_hook ? G64(hos_thread_exit_hook) : 0;
    if (hook) {
        c->x[0] = t->guest_tt;
        a64_icall(c, hook);
    }
    if (hos_trace) hos_log("thread exit");
    hos_vcore_away();
    return 0;
}

HosThread *hos_thread_create(uint64_t guest_tt, uint64_t entry, uint64_t arg, uint64_t stack, uint64_t stack_size,
                             int priority, int core) {
    HosThread *t = (HosThread *)calloc(1, sizeof *t);
    t->guest_tt = guest_tt;
    t->entry = entry;
    t->arg = arg;
    t->stack = stack;
    t->stack_size = stack_size;
    t->priority = priority;
    t->ideal_core = core;
    t->id = InterlockedIncrement64(&next_id);
    snprintf(t->name, sizeof t->name, "Thread_%llx", (unsigned long long)entry);
    setup_guest(t);   /* FPCR starts at 0, as the kernel does it; TOTK sets FZ itself (nnMain+0x474, thread entries) */
    track(t);
    return t;
}

void hos_thread_start(HosThread *t) {
    if (t->started) return;
    t->started = 1;
    /* Host stack: lifted code nests a C call per guest call, so give it plenty. */
    t->handle = CreateThread(NULL, 64 << 20, thread_main, t, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t->handle) hos_fatal(NULL, "CreateThread failed for %s", t->name);
    if (t->name[0]) {   /* (named before it started: the OS name too, for profilers and HOS_SAMPLE) */
        wchar_t w[48];
        MultiByteToWideChar(CP_UTF8, 0, t->name, -1, w, 48);
        SetThreadDescription(t->handle, w);
    }
    hos_thread_pin(t->handle, t->name);
    pin_by_core(t);
#ifdef __EMSCRIPTEN__
    { void web_thread_named(HANDLE t, const char *name); web_thread_named(t->handle, t->name); }
#endif
}

void hos_thread_join(HosThread *t) {
    if (!t->handle) return;
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "thread join");
    HT_ZONE_TEXTF(tz, "%s", t->name);
#endif
    const int away = hos_vcore_away();
    /* (EvilOOT, 11-07: a freeze after Load, one thread joining another for good: a join of over 10 s says who joins whom, once) */
    if (WaitForSingleObject(t->handle, 10000) == WAIT_TIMEOUT) {
        HosThread *self = hos_self();
        hos_log("thread %s: joining %s for 10 s", self ? hos_thread_name(self) : "?", t->name);
        WaitForSingleObject(t->handle, INFINITE);
    }
    if (away) hos_vcore_back();
}

/* (longshot) The frame trace's main-thread columns (RX_VK_FRAME_TRACE, through MkwVkHost thread_times): the thread named name's
   time so far, in ns: [0] waiting for a virtual core, [1] blocked (in a wait, a sleep or a join, the core given up), both counted
   only while hos_fps_timing is on, and [2] its CPU time (the system's, GetThreadTimes). 0 when no thread has that name */
int hos_thread_times_of(const char *name, int64_t out[3]) {
    int found = 0;
    out[0] = out[1] = out[2] = 0;
    AcquireSRWLockShared(&threads_lock);
    for (int i = 0; i < nthreads && !found; i++) {
        HosThread *t = threads[i];
        if (strcmp(t->name, name)) continue;
        found = 1;
        out[0] = t->vc_wait_total, out[1] = t->blocked_total;
        FILETIME c, e, k, u;
        if (t->handle && GetThreadTimes(t->handle, &c, &e, &k, &u))
            out[2] = (int64_t)(((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) * 100;
    }
    ReleaseSRWLockShared(&threads_lock);
    return found;
}

void hos_thread_destroy(HosThread *t) {
    AcquireSRWLockExclusive(&threads_lock);
    for (int i = 0; i < nthreads; i++)
        if (threads[i] == t) { threads[i] = threads[--nthreads]; break; }
    ReleaseSRWLockExclusive(&threads_lock);
    if (t->handle) CloseHandle(t->handle);
    if (t->wake) CloseHandle(t->wake);
    vc_before_free(t);   /* (the gate: nobody is looking at t under vc_lock or about to wake it) */
    free(t);
}

/* The frame's serial threads: OoT's game thread (sead::MainThread, the boot thread's MainThread before the game names
   it) and its Presentation Thread. A frame waits on each in turn, so a wait of theirs that ends late ends the frame late;
   the host keeps their short waits short (sleep_ns's pollers, the spin before a wait sleeps: hos_spin_ns). By name, as
   the game names them: kept in the thread's record when it is named, not read from the name while it may change. */
static int serial_name(const char *name) { return strstr(name, "MainThread") || !strcmp(name, "Presentation Thread"); }
int hos_thread_serial(const HosThread *t) { return t && __atomic_load_n(&t->serial, __ATOMIC_RELAXED); }

/* The processors this process may run on (its affinity mask, as the game starts with it): Windows with one processor
   group; 0 = not known (more than one group, or elsewhere). Up to SHORT_SLEEP_TIMER_THREADS of them, the host keeps the
   behaviour measured best there (sleep_ns's timer, hos_spin_ns's one spin). */
enum { SHORT_SLEEP_TIMER_THREADS = 6 };
static int process_threads(void) {
    int threads = 0;
#if defined(_WIN32)   /* (measured on Windows only) */
    /* (with more than one processor group the mask is one group's, not the process's: not known then) */
    DWORD_PTR proc = 0, sys = 0;
    if (GetActiveProcessorGroupCount() == 1 && GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys))
        threads = __builtin_popcountll((uint64_t)proc);
#endif
    return threads;
}

/* How long a wait spins before it sleeps (nn_os_sync.c's events, queues and mutexes; hos_svc.c's mutexes), in ns, for the
   calling thread: HOS_SPIN_US (20 us) on the frame's serial threads, HOS_SPIN_OTHER_US (5 us, never more than HOS_SPIN_US)
   on the others, where there are more than SHORT_SLEEP_TIMER_THREADS processors. With 6 or fewer (or not known), every
   thread keeps HOS_SPIN_US unless HOS_SPIN_OTHER_US is set: there the short spin saved no CPU and cost 1.6 % fps (6 pairs,
   Hyrule, 6 of 16 processors), as a 24-thread run with only 2 pollers did (1.7 %). A sleeper runs again 6.6-8.4 us after its signal (HOS_WAKE_LAT, Hyrule), so a spin much longer than that
   mostly burns its thread's time: 90 % of the spin's 15 % of a core in Hyrule was on the job workers and the actor
   executors. 5 us for every thread cut the process's CPU a frame 3.3 % at the same fps (6 pairs, Hyrule, 16 threads); the
   serial threads keep 20 us, as their wait ends are on the frame's path. HOS_SPIN_OTHER_US=20: as before, one spin for all;
   HOS_SPIN_US=0: no spin. */
int64_t hos_spin_ns(void) {
    static int64_t both = -1;   /* (the serial threads' ns << 32 | the others': one atomic word, chosen once) */
    int64_t b = __atomic_load_n(&both, __ATOMIC_RELAXED);
    if (b < 0) {
        const char *e = getenv("HOS_SPIN_US"), *o = getenv("HOS_SPIN_OTHER_US");
        int64_t s = e ? atoll(e) : 20, other = o ? atoll(o) : process_threads() > SHORT_SLEEP_TIMER_THREADS ? 5 : s;   /* (us, clamped before they become ns) */
        s = (s < 0 ? 0 : s > 1000000 ? 1000000 : s) * 1000;
        other = (other < 0 ? 0 : other > 1000000 ? 1000000 : other) * 1000;
        other = other > s ? s : other;
        b = s << 32 | other;
        __atomic_store_n(&both, b, __ATOMIC_RELAXED);
    }
    return hos_thread_serial(hos_self()) ? b >> 32 : b & 0xFFFFFFFF;
}

void hos_thread_set_name(HosThread *t, const char *name) {
    snprintf(t->name, sizeof t->name, "%s", name);
    __atomic_store_n(&t->serial, serial_name(t->name), __ATOMIC_RELAXED);   /* (atomic: SetThreadName may name another thread) */
#ifdef TRACY_ENABLE
    if (t == cur) HT_THREAD_NAME(t->name);   /* (another thread's: Tracy shows the system's name, set below) */
#endif
    if (t->handle) {
        wchar_t w[48];
        MultiByteToWideChar(CP_UTF8, 0, t->name, -1, w, 48);
        SetThreadDescription(t->handle, w);
        hos_thread_pin(t->handle, t->name);
    }
}

/* HOS_PIN=<name part>=<hex mask>,...[,*=<hex mask>] (experiment): host CPU affinity by thread name (game threads as
   they are named or started, host threads as they register); "*" for every other named thread. The first matching
   entry wins. (2026-10-20: the castle's MainThread and ModuleSystem workers each on a physical core of their own, the
   rest elsewhere, was slower than Windows' own scheduling: 63-68 against 69-71 fps.) */
/* HOS_PRIO=<name part>=<level>,... (experiment, same matching): host thread priority, -2 (lowest) to 2 (highest).
   (10-20: MainThread, ModuleSystem workers and BaseProc executors above normal: no change at the castle) */
typedef struct { char pat[40]; long long value; } NameSpec;
static int parse_name_specs(const char *e, NameSpec *out, int max, int base) {
    int n = 0;
    while (e && *e && n < max) {
        const char *eq = strchr(e, '='), *end = strchr(e, ',');
        if (!end) end = e + strlen(e);
        if (!eq || eq > end) break;
        snprintf(out[n].pat, sizeof out[n].pat, "%.*s", (int)(eq - e), e);
        out[n++].value = strtoll(eq + 1, NULL, base);
        e = *end ? end + 1 : end;
    }
    return n;
}
static const NameSpec *match_name_spec(const NameSpec *s, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (strcmp(s[i].pat, "*") ? strstr(name, s[i].pat) != NULL : 1) return &s[i];
    return NULL;
}
/* The last physical core (its logical processors' mask), kept for the Vulkan back end's replay thread (gpu/vk
   vk_replay.cpp pins it there): the game's threads run on the others. The replay is on the frame's critical path
   (MKW waits for the last frame's GPU work before it submits the next), and on a core shared with game threads
   it ran ~1.7x slower than alone. Only on machines with 8+ logical processors; HOS_RESERVE_CORE=0: none.
   (longshot) On a CPU with cores of more than one kind, the last core of the fastest kind: the last core of all is an
   efficiency core on Intel's hybrid CPUs (an i7-12700K's logical processors 16-19), the slowest place for the replay
   (an i7-13700K's Kokiri Forest: 48.7 fps with it there, 60 on a performance core). EfficiencyClass is higher the faster
   the core, and the same for every core of a CPU of one kind (the last core, as before). Only with 4+ cores of the
   fastest kind (8+ logical processors always have them on a CPU of one kind): a laptop's 2 performance cores and 8
   efficiency ones (i5-1235U) would keep one of the two from the game; then none is kept. The calling thread's
   processor group's cores: the masks the affinity calls take are its group's. On Linux the same choice from
   /sys/devices/cpu_core/cpus (Intel's hybrid CPUs; last_fastest_core below); without that file, the last core, as before. */
/* (longshot) The cores that share the largest L3, on a CPU whose cores do not all share one of the same size: AMD's X3D CPUs
   with two CCDs (7900X3D, 7950X3D, 9900X3D, 9950X3D) have the 3D V-Cache on one CCD only (96 MB against 32 MB). Windows
   moves a game there only when its Game Bar knows the program as a game; this one it does not know, so its threads ran on
   both, and the replay's reserved core (the last one) is on the CCD without the cache. On a 9950X3D (SMT off), Castle Town's
   market (2,300 draws): the replay 11.5-12.3 ms a frame and 57-58 fps as it was (the slowest two seconds 54), 10.1-10.5 ms and
   59.9 fps (58.7) with the game's threads kept to the first CCD. So they are kept to those cores. 0 for none: one L3 for all, L3s
   of one size (a 7950X, both CCDs alike), L3s that do not all share as many logical processors (a hybrid CPU's two kinds of
   core: a Ryzen AI 9 HX 370 has 4 Zen 5 cores on a 16 MB L3 and 8 Zen 5c on an 8 MB one, and the game is not squeezed onto the 4;
   an X3D's CCDs are alike but for the cache), or fewer than 8 cores on the largest (the 12-core 7900X3D and 9900X3D have 6 there:
   not measured, left as they were). Measured with SMT off only: with it the 8 cores are 16 logical processors.
   HOS_CACHE_CORES=0: none. Windows only, as the reserved core's choice above: Linux keeps the last core, which on these CPUs is
   on the CCD without the cache.
   (the choice: each L3's logical processor mask and size, n of them, and each core's mask, ncores of them.
   tests/test_reserved_core.py) */
static uint64_t pick_cache_cores(const uint64_t *masks, const uint64_t *sizes, int n, const uint64_t *cores, int ncores) {
    uint64_t best = 0, most = 0, least = ~0ull;
    int width = 0, alike = 1;   /* (how many logical processors an L3 is shared by, and whether all are shared by as many) */
    for (int i = 0; i < n; i++) {
        if (!masks[i] || !sizes[i]) continue;
        if (!width) width = __builtin_popcountll(masks[i]);
        else if (__builtin_popcountll(masks[i]) != width) alike = 0;
        if (sizes[i] > most) most = sizes[i], best = masks[i];
        else if (sizes[i] == most) best |= masks[i];   /* (several of the largest size: all of them) */
        if (sizes[i] < least) least = sizes[i];
    }
    if (!best || least == most || !alike) return 0;
    int physical = 0;
    for (int i = 0; i < ncores; i++) physical += (cores[i] & best) != 0;
    if (physical < 8) return 0;
    return best;
}
/* (the choice: the cores' logical processor masks and EfficiencyClass, n of them; 0 for none. tests/test_reserved_core.py) */
static uint64_t pick_reserved_core(const uint64_t *masks, const unsigned char *classes, int n) {
    uint64_t last = 0;
    int best = -1, fast = 0, logical = 0;
    for (int i = 0; i < n; i++) {
        if (!masks[i]) continue;
        logical += __builtin_popcountll(masks[i]);
        if ((int)classes[i] > best) {
            best = classes[i], last = masks[i], fast = 1;
        } else if ((int)classes[i] == best) {
            fast++;
            if (masks[i] > last) last = masks[i];
        }
    }
    if (logical < 8 || fast < 4) return 0;

    // One-time debug logging
    static bool logged = false;
    if (!logged) {
        logged = true;
        hos_log("vk: reserved core selection: %d cores, %d logical, best class=%d, fast cores=%d, selected=%#llx",
                n, logical, best, fast, (unsigned long long)last);
        for (int i = 0; i < n; i++) {
            if (masks[i]) {
                hos_log("vk:   core %d: mask=%#llx, class=%d, popcount=%d",
                        i, (unsigned long long)masks[i], classes[i], __builtin_popcountll(masks[i]));
            }
        }
    }
    return last;
}
#if defined(_WIN32)
/* (pick_cache_cores over the calling thread's group's L3 caches; 0: no such split, or HOS_CACHE_CORES=0) */
uint64_t hos_cache_cpus(void) {
    static uint64_t mask = ~0ull;
    if (mask != ~0ull) return mask;
    mask = 0;
    if (!env_on_or("HOS_CACHE_CORES", 1)) return mask;
    static uint64_t masks[64], sizes[64], cores[256];
    DWORD len = 0;
    int n = 0, ncores = 0;
    GROUP_AFFINITY ga;
    const WORD group = GetThreadGroupAffinity(GetCurrentThread(), &ga) ? ga.Group : 0;
    if (GetLogicalProcessorInformationEx(RelationCache, NULL, &len) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return mask;
    char *buf = (char *)malloc(len);
    if (buf && GetLogicalProcessorInformationEx(RelationCache, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)buf, &len))
        for (DWORD at = 0; at < len && n < 64;) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + at);
            if (!e->Size) break;
            if (e->Relationship == RelationCache && e->Cache.Level == 3 && e->Cache.GroupMask.Group == group) {
                masks[n] = (uint64_t)e->Cache.GroupMask.Mask;
                sizes[n] = e->Cache.CacheSize;
                n++;
            }
            at += e->Size;
        }
    free(buf);
    len = 0;   /* (and the group's cores: how many of them the largest L3 has) */
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return mask;
    buf = (char *)malloc(len);
    if (buf && GetLogicalProcessorInformationEx(RelationProcessorCore, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)buf, &len))
        for (DWORD at = 0; at < len && ncores < 256;) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + at);
            if (!e->Size) break;
            if (e->Relationship == RelationProcessorCore && e->Processor.GroupCount && e->Processor.GroupMask[0].Group == group)
                cores[ncores++] = (uint64_t)e->Processor.GroupMask[0].Mask;
            at += e->Size;
        }
    free(buf);
    mask = pick_cache_cores(masks, sizes, n, cores, ncores);
    if (mask) {
        uint64_t most = 0, least = ~0ull;
        for (int i = 0; i < n; i++) {
            if (sizes[i] > most) most = sizes[i];
            if (sizes[i] && sizes[i] < least) least = sizes[i];
        }
        hos_log("threads: the game's on logical processors %#llx, the cores that share the largest L3 (%llu MB; the others' is "
                "%llu MB). HOS_CACHE_CORES=0: every core", (unsigned long long)mask, (unsigned long long)(most >> 20),
                (unsigned long long)(least >> 20));
    }
    return mask;
}
/* (pick_reserved_core over the calling thread's group's cores; *cores: how many, 0 when they could not be read) */
static uint64_t last_fastest_core_legacy(int *cores) {
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION info[256];
    DWORD len = sizeof info;
    if (!GetLogicalProcessorInformation(info, &len)) {
        hos_log("vk: GetLogicalProcessorInformation failed: %lu", GetLastError());
        return 0;
    }

    int logical = 0;
    int current_core = 0;
    uint64_t masks[256];
    unsigned char classes[256];

    int pcore_candidates = 0;
    int ecore_candidates = 0;

    for (DWORD i = 0; i < len / sizeof info[0] && current_core < 256; i++) {
        if (info[i].Relationship == RelationProcessorCore) {
            uint64_t mask = (uint64_t)info[i].ProcessorMask;
            int popcount = __builtin_popcountll(mask);
            logical += popcount;

            // Heuristic: cores with 2+ logical processors = P-cores (with HT)
            // cores with 1 logical processor = E-cores (no HT)
            if (popcount >= 2) {
                classes[current_core] = 1;  // P-core
                pcore_candidates++;
            } else {
                classes[current_core] = 0;  // E-core
                ecore_candidates++;
            }
            masks[current_core] = mask;
            current_core++;
        }
    }

    *cores = current_core;

    hos_log("vk: legacy API fallback: %d cores, %d logical, P-candidates=%d, E-candidates=%d",
            current_core, logical, pcore_candidates, ecore_candidates);

    // If mixed core types detected, use enhanced picker
    if (pcore_candidates > 0 && ecore_candidates > 0) {
        hos_log("vk: Intel hybrid CPU detected via legacy API heuristic");
        return pick_reserved_core(masks, classes, current_core);
    }

    // Single CPU type - use original logic (last core)
    uint64_t last = 0;
    for (int i = 0; i < current_core; i++) {
        if ((uint64_t)masks[i] > last) last = (uint64_t)masks[i];
    }
    if (logical >= 8) return last;
    return 0;
}

/* (pick_reserved_core over the calling thread's group's cores; *cores: how many, 0 when they could not be read) */
static uint64_t last_fastest_core(int *cores) {
    static uint64_t masks[256];
    static unsigned char classes[256];
    DWORD len = 0;
    int n = 0;
    *cores = 0;
    GROUP_AFFINITY ga;
    const WORD group = GetThreadGroupAffinity(GetCurrentThread(), &ga) ? ga.Group : 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        hos_log("vk: GetLogicalProcessorInformationEx failed: %lu", GetLastError());
        return last_fastest_core_legacy(cores);
    }
    char *buf = (char *)malloc(len);
    if (!buf) {
        hos_log("vk: failed to allocate buffer for processor info");
        return last_fastest_core_legacy(cores);
    }

    bool success = false;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)buf, &len)) {
        for (DWORD at = 0; at < len && n < 256;) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + at);
            if (!e->Size) break;
            if (e->Relationship == RelationProcessorCore && e->Processor.GroupCount && e->Processor.GroupMask[0].Group == group) {
                masks[n] = (uint64_t)e->Processor.GroupMask[0].Mask;
                classes[n] = e->Processor.EfficiencyClass;
                n++;
            }
            at += e->Size;
        }
        success = true;
    }

    free(buf);

    if (!success || n == 0) {
        hos_log("vk: extended API failed or no cores found, trying legacy API with Intel hybrid detection");
        return last_fastest_core_legacy(cores);
    }

    *cores = n;
    return pick_reserved_core(masks, classes, n);
}
#endif
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
/* (longshot) A Linux cpulist ("0-7", "0-11,16-19") as a mask of logical processors 0-63; 0 when it does not parse.
   (tests/test_reserved_core.py) */
static uint64_t parse_cpu_list(const char *s) {
    uint64_t mask = 0;
    while (*s && *s != '\n') {
        char *end;
        long a = strtol(s, &end, 10), b = a;
        if (end == s || a < 0) return 0;
        s = end;
        if (*s == '-') {
            b = strtol(++s, &end, 10);
            if (end == s || b < a) return 0;
            s = end;
        }
        for (long i = a; i <= b && i < 64; i++) mask |= 1ull << i;
        if (*s == ',') s++;
        else if (*s && *s != '\n') return 0;
    }
    return mask;
}
/* (longshot) Linux: Windows' EfficiencyClass has no file of its own, but on Intel's hybrid CPUs the kernel lists the
   performance cores' logical processors in /sys/devices/cpu_core/cpus (the hybrid PMU; the efficiency cores are in
   cpu_atom). Without it the last core was kept, and on those CPUs that is an efficiency core: a Core Ultra 7 265KF's
   logical processor 19 (P-cores 0-7, E-cores 8-19). Those cores are class 1, the others 0, and pick_reserved_core
   chooses as on Windows. *cores: 0 when the file is not there (a CPU of one kind, AMD, an older kernel): as before. */
static uint64_t last_fastest_core(int *cores) {
    *cores = 0;
    char line[256] = {0};
    FILE *f = fopen("/sys/devices/cpu_core/cpus", "r");
    if (!f) return 0;
    const bool read = fgets(line, sizeof line, f) != NULL;
    fclose(f);
    const uint64_t fast = read ? parse_cpu_list(line) : 0;
    if (!fast) return 0;
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION info[64];
    DWORD len = sizeof info;
    if (!GetLogicalProcessorInformation(info, &len)) return 0;
    uint64_t masks[64];
    unsigned char classes[64];
    int n = 0;
    for (DWORD i = 0; i < len / sizeof info[0] && n < 64; i++)
        if (info[i].Relationship == RelationProcessorCore) {
            masks[n] = (uint64_t)info[i].ProcessorMask;
            classes[n] = (masks[n] & fast) != 0;
            n++;
        }
    *cores = n;
    return pick_reserved_core(masks, classes, n);
}
#endif
uint64_t hos_reserved_cpus(void) {
    static uint64_t mask = ~0ull;
    if (mask != ~0ull) return mask;
    mask = 0;

    // Allow explicit hex mask override for testing
    const char* override = getenv("HOS_RESERVE_CORE_MASK");
    if (override) {
        char* endptr;
        mask = strtoull(override, &endptr, 16);
        if (*endptr != '\0') {
            hos_log("vk: HOS_RESERVE_CORE_MASK '%s' is not a valid hex value, ignoring", override);
            mask = 0;
        } else {
            hos_log("vk: HOS_RESERVE_CORE_MASK override: %#llx", (unsigned long long)mask);
        }
        return mask;
    }

    if (!env_on_or("HOS_RESERVE_CORE", 1)) {
        hos_log("vk: HOS_RESERVE_CORE=0, no core reserved");
        return mask;
    }
#if defined(_WIN32)
    /* (longshot) none where the game is kept to the cores of the largest L3 (hos_cache_cpus): they are 8 cores on the CPUs
       measured (a 9950X3D, SMT off), and with one of them kept for the replay the game's threads had 7. In the market the replay
       then took 9.8-10.0 ms a frame but the frame rate stayed at 56.9-57.4; with the 8 shared, 10.1-10.5 ms and 59.9 fps.
       HOS_RESERVE_CORE=1: the last core of the fastest kind is kept all the same, as on other CPUs. That is normally a core of
       the other CCD, not the cache core of the 9.8-10.0 ms above, and the game's threads then have all of the cache cores */
    if (hos_cache_cpus() && !env_on("HOS_RESERVE_CORE")) return mask;
    {
        int cores = 0;
        const uint64_t fast = last_fastest_core(&cores);
        if (cores) {
            mask = fast;
            hos_log("vk: reserved core mask (enhanced): %#llx (%d cores)", (unsigned long long)mask, cores);
            return mask;
        }
    }
#elif !defined(__EMSCRIPTEN__)
    {
        int cores = 0;
        const uint64_t fast = last_fastest_core(&cores);
        if (cores) {
            mask = fast;
            hos_log("vk: reserved core mask (hybrid, /sys/devices/cpu_core): %#llx (%d cores)", (unsigned long long)mask, cores);
            return mask;
        }
    }
#endif
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION info[256];
    DWORD len = sizeof info;
    if (!GetLogicalProcessorInformation(info, &len)) return mask;
    /* (longshot) of the processors this process may run on. A process kept to some of them (taskset, a launcher's
       affinity) had the PC's last core kept all the same, outside its set, and a thread may leave the set: the replay ran
       there, beside whatever else did. A timed session kept to one CCD of a 7900X (CPUs 0-5,12-17) replayed on CPUs 11 and
       23 of the other, with the builds: frames of 2-8 s whenever one ran, and a 13th core when none did. A core counts
       when all its logical processors are allowed; with every processor allowed, the last core as before */
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) || !proc) proc = ~(DWORD_PTR)0;
    int logical = 0;
    uint64_t last = 0;
    for (DWORD i = 0; i < len / sizeof info[0]; i++)
        if (info[i].Relationship == RelationProcessorCore && !((uint64_t)info[i].ProcessorMask & ~(uint64_t)proc)) {
            logical += __builtin_popcountll((uint64_t)info[i].ProcessorMask);
            if ((uint64_t)info[i].ProcessorMask > last) last = (uint64_t)info[i].ProcessorMask;
        }
    if (logical >= 8) mask = last;
    hos_log("vk: reserved core mask (fallback): %#llx", (unsigned long long)mask);
    return mask;
}

void hos_thread_pin(void *h, const char *name) {
    const uint64_t reserved = hos_reserved_cpus();
#if defined(_WIN32)
    const uint64_t cache = hos_cache_cpus();   /* (longshot: the cores of the largest L3, when the CPU's differ) */
#else
    const uint64_t cache = 0;
#endif
    if (reserved || cache) {
        DWORD_PTR proc = 0, sys = 0;
        GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys);
        uint64_t may = (uint64_t)proc;
        if (cache && (may & cache)) may &= cache;
        if (may & ~reserved) SetThreadAffinityMask(h, (DWORD_PTR)(may & ~reserved));
    }
    static NameSpec pins[24], prios[24];
    static int npins = -1, nprios;
    static SRWLOCK lk = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lk);
    if (npins < 0) {
        npins = parse_name_specs(getenv("HOS_PIN"), pins, 24, 16);
        nprios = parse_name_specs(getenv("HOS_PRIO"), prios, 24, 10);
    }
    ReleaseSRWLockExclusive(&lk);
    const NameSpec *p = match_name_spec(pins, npins, name);
    if (p && p->value) SetThreadAffinityMask(h, (DWORD_PTR)p->value);
    static const int levels[5] = {THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_BELOW_NORMAL, THREAD_PRIORITY_NORMAL,
                                  THREAD_PRIORITY_ABOVE_NORMAL, THREAD_PRIORITY_HIGHEST};
    if ((p = match_name_spec(prios, nprios, name)) && p->value >= -2 && p->value <= 2)
        SetThreadPriority(h, levels[p->value + 2]);
    else if (strstr(name, "OptimizeChange") && !env_on("HOS_OCB_NORMAL")) {
        /* (OoT's OptimizeChangeBank (guest priority 27, a background thread) walks every placed object of the
           area by name, again and again (Kokiri: ~344 names, ~250k lookups a second). On the console it only gets the
           time nothing more important wants; at the host's normal priority it took the renderer's and the driver's
           cores and the frame waited (Kokiri, RX 6600 + 5600G: 17-20 fps; lowest: 21-28). HOS_OCB_NORMAL=1: as before) */
        SetThreadPriority(h, THREAD_PRIORITY_LOWEST);
    }
}

/* ---- time ------------------------------------------------------------------------------------------------ */
uint64_t hos_ticks(void) { return recomp_cntpct(NULL); }

int64_t hos_now_ns(void) {
    static LARGE_INTEGER freq;
    static int64_t ns_per_tick;
    LARGE_INTEGER now;
    if (!freq.QuadPart) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        ns_per_tick = 1000000000LL % f.QuadPart == 0 ? 1000000000LL / f.QuadPart : 0;
        freq = f;
    }
    QueryPerformanceCounter(&now);
    if (ns_per_tick) return (int64_t)now.QuadPart * ns_per_tick;
    return (int64_t)((now.QuadPart / freq.QuadPart) * 1000000000LL + (now.QuadPart % freq.QuadPart) * 1000000000LL / freq.QuadPart);
}

static void sleep_ns(int64_t ns, int guest);
/* How sleeps under a millisecond wait: 0, all yield until their time; 1, the game's own (SleepThread) wait on the timer,
   which wakes about 0.5 ms late, and the host's (the frame limiter, the audio renderer) yield; 2, all wait on the timer.
   asked: the value of HOS_SHORT_SLEEP_TIMER, NULL when it is not set; set, it is read by env_on's rule (on: the timer for
   all, 2; off: yielding for all, 0). threads: the logical processors this process may run on, 0 when not known. Not set:
   1 with SHORT_SLEEP_TIMER_THREADS of them or fewer, which is no more than the game's six cores, else 0.
   OoT's idle job workers sleep 20 us and look again, about 7,600 times a second, and a yielding loop keeps a processor
   busy for each: with so few processors that is time the frame's threads need. Measured with the game held to part of a
   5700X3D: on 4 threads Hyrule Field went from 47 to 51 fps and lost its long frames (over 250 ms in 2 of 4 runs
   yielding, in none with the timer), Kokiri's worst frame went from 53-422 ms to 30 ms; on 6 the frame rate stayed and a
   frame's CPU time fell 9 %. On 8 threads and more yielding stays: with the timer for all sleeps there were no long
   frames either way and Kokiri lost 0.2 fps under its cap, and the timer made TOTK's 20 us waits for its job workers 25x
   longer, ~2000 a second on the frame's critical path. */
static int hos_short_sleep_timer(const char *asked, int threads) {
    if (asked) return env_value_off(asked) ? 0 : 2;
    return threads > 0 && threads <= SHORT_SLEEP_TIMER_THREADS ? 1 : 0;
}
/* Where the game's short sleeps yield (more than SHORT_SLEEP_TIMER_THREADS processors), at most this many of its
   threads yield through one at the same time; the game's next short sleep then waits on the timer until one is back.
   OoT's idle job workers all poll their queues in 20 us steps: the first few notice new work within ~20 us, the rest
   stop keeping a processor busy each (as Go's scheduler keeps at most half of its idle threads looking for work, and
   RPCS3 yields below its host quantum only on CPUs with few threads). The frame's serial threads (hos_thread_serial:
   the game thread's wait for its own batch of jobs) and the host's sleeps always yield and are not counted.
   asked: HOS_SHORT_SLEEP_POLLERS, NULL when not set: a number, 0 = no limit (every short sleep yields, as before); not
   a number = not set. Not set: a quarter of the processors (4 of 16), none where they are not known. */
static volatile LONG short_pollers;   /* (the game's threads in the yield loop now) */
static int hos_short_sleep_pollers(const char *asked, int threads) {
    char *end = NULL;
    const long n = asked && *asked ? strtol(asked, &end, 10) : 0;
    if (end && end != asked && *end == 0) return n > 0 ? (int)(n < 1024 ? n : 1024) : 0;
    return threads > SHORT_SLEEP_TIMER_THREADS ? threads / 4 : 0;
}
/* (virtual cores: a sleep gives the core up, SleepThread(0) offers it to a waiter as good) guest: the game's own sleep */
static void sleep_away(int64_t ns, int guest) {
    if (ns <= 0) {
#ifdef TRACY_ENABLE
        HT_WAIT(yz, "sleep 0 (yield)");
#endif
        hos_vcore_yield();
        SwitchToThread();
        return;
    }
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "sleep");
    HT_ZONE_TEXTF(tz, "%s %.3f ms, lr %#llx", guest ? "guest" : "host", ns / 1e6,
                  (unsigned long long)(guest && hos_ctx() ? hos_ctx()->x[30] : 0));
#endif
    HOS_CHAIN(HOS_CHAIN_SLEEP, (uint64_t)ns);
    const int away = hos_vcore_away();
    sleep_ns(ns, guest);
    if (away) hos_vcore_back();
    HOS_CHAIN(HOS_CHAIN_AWAKE, (uint64_t)ns);
}
void hos_sleep_ns(int64_t ns) { sleep_away(ns, 0); }
static void sleep_ns(int64_t ns, int guest) {
    /* A high-resolution waitable timer (one per thread) sleeps to within ~0.5 ms without spinning; Sleep() rounds to
       the timer resolution, so without one the last millisecond is spun (threads that sleep in short steps, the
       vibration thread for one, used 15% of a core spinning). */
    static _Thread_local HANDLE timer;
    static _Thread_local int tried;
    int64_t until = hos_now_ns() + ns;
#ifdef __EMSCRIPTEN__
    /* The web has no high-resolution timer, and its clock is a call into JavaScript: spinning to the deadline below
       burned ~0.8 of a core across TOTK's sleeping threads (cores its game, render and WebGPU threads needed). A
       timed wait (a futex: Atomics.wait) to `slack` before the time, then the rest spun; slack follows how late the
       waits wake (HOS_WEB_SPIN_SLEEP=1: spun, as before). */
    static int web_spin = -1;
    if (web_spin < 0) web_spin = env_on("HOS_WEB_SPIN_SLEEP");
    static _Atomic int64_t slack = 300000;
    const int64_t s = atomic_load_explicit(&slack, memory_order_relaxed);
    if (!web_spin && ns > s + 50000) {
        const int64_t want = until - s;
        usleep((useconds_t)((want - hos_now_ns()) / 1000));
        const int64_t late = hos_now_ns() - want;
        int64_t next = s + (late + 25000 - s) / 8;
        next = next < 50000 ? 50000 : next > 2000000 ? 2000000 : next;
        atomic_store_explicit(&slack, next, memory_order_relaxed);
    }
    while (hos_now_ns() < until) sched_yield();
    return;
#endif
    /* Under a millisecond: yielded away until the time, or the timer for the game's own sleeps where the processors
       are few (hos_short_sleep_timer). HOS_SHORT_SLEEP_TIMER=1: the timer always, 0: never, not set: by the processors */
    /* (the choice, how | the cap << 2: one atomic word, so a thread sees both or neither) */
    static int choice = -1;
    int chosen = __atomic_load_n(&choice, __ATOMIC_RELAXED);
    if (chosen < 0) {
        const int threads = process_threads();   /* (0 elsewhere than Windows: the timer when asked for) */
        int how = hos_short_sleep_timer(getenv("HOS_SHORT_SLEEP_TIMER"), threads);
#if !defined(_WIN32)
        /* (longshot) Linux: the game's own sleeps wait on the timer whatever the processors, the host's still yield (1).
           Yielding, OoT's five idle job workers and sead::MainThread take 3.3-3.6 ms a frame each in Hyrule Field,
           ~9 ms of CPU a frame in all, while one of them waits on a GPU readback. With the timer for all sleeps the
           frame's CPU falls 44.8 -> 35.4 ms at the same median frame.
           The job workers are not on the frame's critical path there (HOS_CHAIN), so their ~0.5 ms later wake costs
           nothing measured; on 4-8 thread CPUs (the Steam Deck: 8) those yields took processors the frame needs.
           HOS_SHORT_SLEEP_TIMER=0: all yield; =1: all on the timer */
        if (!getenv("HOS_SHORT_SLEEP_TIMER")) how = 1;
#endif
        /* (the line says what was chosen, before any thread has made its timer: where the high-resolution timer cannot
           be made, Windows before 10 1803, a short sleep falls through to the yield loop at the end and nothing changes) */
        static volatile LONG told;
        if (how && !InterlockedExchange(&told, 1))
            hos_log("sleep: %s sleeps under a millisecond wait on the timer where the high-resolution one can be made "
                    "(%d logical processors, 0: not counted; HOS_SHORT_SLEEP_TIMER=0: all yield)",
                    how == 2 ? "all" : "the game's", threads);
        /* (HOS_SHORT_SLEEP_TIMER set says how all short sleeps wait: no limit then) */
        const int cap = how || getenv("HOS_SHORT_SLEEP_TIMER") ? 0 : hos_short_sleep_pollers(getenv("HOS_SHORT_SLEEP_POLLERS"), threads);
        if (cap && !InterlockedExchange(&told, 1))
            hos_log("sleep: at most %d of the game's threads yield through a short sleep at a time, the others wait on the "
                    "timer (%d logical processors; HOS_SHORT_SLEEP_POLLERS=0: all yield)", cap, threads);
        chosen = how | cap << 2;
        __atomic_store_n(&choice, chosen, __ATOMIC_RELAXED);
    }
    const int short_timer = chosen & 3, poll_cap = chosen >> 2;
    if (ns < 1000000 && short_timer < (guest ? 1 : 2)) {
        const int counted = guest && poll_cap && !hos_thread_serial(hos_self());
        if (!counted || InterlockedIncrement(&short_pollers) <= poll_cap) {
            while (hos_now_ns() < until)
                if (!SwitchToThread()) YieldProcessor();
            if (counted) InterlockedDecrement(&short_pollers);
            return;
        }
        InterlockedDecrement(&short_pollers);   /* (enough of them poll already: the timer, below) */
    }
    if (!tried) {
        tried = 1;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(ns / 100 > 0 ? ns / 100 : 1);   /* relative, 100 ns units */
        if (SetWaitableTimerEx(timer, &due, 0, NULL, NULL, NULL, 0)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    if (ns > 2000000) Sleep((DWORD)((ns - 1000000) / 1000000));
    while (hos_now_ns() < until) SwitchToThread();
}

/* ---- nn::os threads -------------------------------------------------------------------------------------- */
static HosThread *thread_arg(Ctx *c, uint64_t tt) {
    /* (the calling thread's own ThreadType, the usual case: GetThreadPriority(GetCurrentThread()) ~2,400 times a frame in
       Hyrule from the navigation workers: its record, without the scan of every thread under threads_lock; the SDK reads
       the priority from the ThreadType itself) */
    if (cur && cur->guest_tt == tt) return cur;
    HosThread *t = hos_thread_of(tt);
    if (!t) hos_fatal(c, "unknown nn::os::ThreadType %#llx", (unsigned long long)tt);
    return t;
}

/* nn::os::CreateThread(ThreadType*, void (*)(void*), void* arg, void* stack, unsigned long size, int prio) */
HLE(_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi) {
    HOS_TRACE_CALL("CreateThread");
    hos_thread_create(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), (int)ARG(5), -2);
    RET(0);
}

/* nn::os::CreateThread(ThreadType*, void (*)(void*), void* arg, void* stack, unsigned long size, int prio,
   int idealCore) (longshot: OoT's Porter thread pool uses this overload; left to the guest SDK it reached
   ThreadManagerImplByHorizon::MapAliasStack, which needs svcMapMemory, and aborted) */
HLE(_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mii) {
    HOS_TRACE_CALL("CreateThread");
    hos_thread_create(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), (int)ARG(5), (int)ARG(6));
    RET(0);
}

HLE(_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE) {
    HOS_TRACE_CALL("StartThread");
    hos_thread_start(thread_arg(c, ARG(0)));
}

HLE(_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE) {
    HOS_TRACE_CALL("WaitThread");
    hos_thread_join(thread_arg(c, ARG(0)));
}

HLE(_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE) {
    HOS_TRACE_CALL("DestroyThread");
    HosThread *t = thread_arg(c, ARG(0));
    hos_thread_join(t);
    hos_thread_destroy(t);
}

HLE(_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc) {
    HosThread *t = thread_arg(c, ARG(0));
    hos_thread_set_name(t, ARG(1) ? (const char *)GP(ARG(1)) : "");
    if (hos_trace) hos_log("SetThreadName %s", t->name);
}

HLE(_ZN2nn2os16GetCurrentThreadEv) { RET(cur->guest_tt); }
HLE(_ZN2nn2os11GetThreadIdEPKNS0_10ThreadTypeE) { RET(thread_arg(c, ARG(0))->id); }
HLE(_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE) { RET((uint32_t)hos_thread_priority(thread_arg(c, ARG(0)), 0, 0)); }
HLE(_ZN2nn2os20ChangeThreadPriorityEPNS0_10ThreadTypeEi) {
    RET((uint32_t)hos_thread_priority(thread_arg(c, ARG(0)), 1, (int)ARG(1)));
}

/* nn::os::SetThreadCoreMask(ThreadType*, int idealCore, unsigned long mask) */
HLE(_ZN2nn2os17SetThreadCoreMaskEPNS0_10ThreadTypeEim) {
    HosThread *t = thread_arg(c, ARG(0));
    hos_thread_affinity(t, (int)ARG(1), ARG(2));
}

HLE(_ZN2nn2os20GetCurrentCoreNumberEv) { RET((uint32_t)hos_thread_core(cur)); }
HLE(_ZN2nn2os26GetThreadAvailableCoreMaskEv) { RET((1u << hos_cores()) - 1); }   /* cores 0-2: what an application gets */

HLE(_ZN2nn2os19GetCurrentStackInfoEPmS1_) {
    if (ARG(0)) G64(ARG(0)) = cur->stack;
    if (ARG(1)) G64(ARG(1)) = cur->stack_size;
}

/* (longshot) nn::os::YieldThread gives up the virtual core only, not the processor (HOS_OS_YIELD=1: SwitchToThread as
   well, as before; HOS_AB may flip it, each yield deciding alone). OoT yields after every job and actor callback. On a
   PC of 4 cores in Castle Town's market the job threads' CPU time was about their running time plus their time inside
   SwitchToThread (the six BaseProc executors 107 % of a core measured, 45.5 % of it running, 51.6 % in SwitchToThread):
   kernel time handing the processor to another thread and taking it back, about 0.75 of the four processors over the
   job threads. hos_vcore_yield already hands the virtual core to a waiting game thread of better or equal priority, which
   is what the game's yield asks for; the OS still moves threads between processors at the end of their time slices. */
static int os_yield(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("HOS_OS_YIELD");
        v = e && !env_value_off(e);
    }
    return hos_ab_value("HOS_OS_YIELD", v);
}
HLE(_ZN2nn2os11YieldThreadEv) {
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "YieldThread");
    HT_ZONE_TEXTF(tz, "lr %#llx", (unsigned long long)c->x[30]);
#endif
    hos_vcore_yield();
    if (os_yield()) SwitchToThread();
}
/* ---- HOS_SLEEP_LOG's census of short sleeps (#1506, step 0) ----------------------------------------------------
   OoT's job threads wait by sleeping 20 us and looking again, thousands of times a second, and the host cannot tell a
   poll that finds nothing from one that ends a wait. The census counts the game's sleeps (nn::os::SleepThread and the
   kernel's) of under CENSUS_SHORT_NS by the class of the sleeping thread's name (the name without its trailing digits,
   spaces and underscores: the six BaseProcExecutors are one class) and by their place in a run. A run is the short sleeps
   one thread makes in a row with no other nn::os call between: any other HLE function of nn::os and any SVC but
   SleepThread end it, and so does a sleep of 0 or of CENSUS_SHORT_NS or more. A sleep after the first of its run is a
   repeat: its thread looked after the sleep before, found nothing, did nothing else and slept again. Repeats are what the
   census calls idle polls; it cannot say whether a poll was on the frame's critical path (HOS_CHAIN does). Every 5 s one
   line gives the rates and one line for each class gives its sleeps by place in the run (1, 2-3, 4-7, ... powers of two:
   the sleeps a rule that waits for N polls would act on are those past place N) and the calls that ended its runs, by
   name. It only counts: while it is on every HLE call and SVC reaches hos_census_hle / hos_census_svc (hos.h's HLE tap)
   and every sleep takes one lock, as the table below does, so a run with it on is slower and is no timing. Off (the
   default) nothing of it runs but one flag test in each SVC. */
enum { CENSUS_SHORT_NS = 100000, CENSUS_CLASSES = 24, CENSUS_PLACES = 11, CENSUS_ENDERS = 8, CENSUS_LONG_SLEEP = 0x101 };
int hos_sleep_census;
/* calls: the nn::os calls this thread has made (HLE and SVC, but not its sleeps); mark: calls at its last sleep; run: the short
   sleeps in its run so far; first: what the first call since that sleep was (an SVC's number + 1, or an HLE function's
   name) */
static _Thread_local struct { uint32_t calls, mark, run; uintptr_t first; } census_thread;
/* hos_main.c, before the game starts, with HOS_SLEEP_LOG on */
void hos_sleep_census_start(void) {
    hos_sleep_census = hos_hle_tap = 1;
    hos_log("sleep: census of sleeps under %d us by thread class and run length (HOS_SLEEP_LOG): a run is one thread's short "
            "sleeps in a row with no other nn::os call between; slower than a plain run", CENSUS_SHORT_NS / 1000);
}
/* an HLE function ran on this thread (hos_hle_counted): an nn::os one but SleepThread, which is the sleep itself, is a call */
void hos_census_hle(const char *name) {
    if (strncmp(name, "_ZN2nn2os", 9) || !strcmp(name, "_ZN2nn2os11SleepThreadENS_8TimeSpanE")) return;
    if (!census_thread.first) census_thread.first = (uintptr_t)name;
    census_thread.calls++;
}
/* an SVC ran on this thread (a64_svc) */
void hos_census_svc(unsigned imm) {
    if (imm == 0x0B) return;   /* (svcSleepThread: the sleep itself) */
    if (!census_thread.first) census_thread.first = (uintptr_t)(imm & 0xFF) + 1;
    census_thread.calls++;
}
typedef struct { uintptr_t what; int64_t n; } CensusEnd;   /* (what ended runs, and how many: an SVC, a name, or a sleep) */
typedef struct {
    char name[40];
    int serial;   /* (the main or the Presentation thread) */
    int64_t sleeps, slept_ns, longest, ended;
    int64_t place[CENSUS_PLACES];   /* (short sleeps by their place in their run: 1, 2-3, 4-7, ... the last all from 1024) */
    CensusEnd end[CENSUS_ENDERS];
} CensusClass;
static CensusClass census_k[CENSUS_CLASSES + 1];   /* (the last holds the classes past the table's end) */
static int census_n;
static int64_t census_since;
static CensusClass *census_class(const char *name, int serial) {
    char c[40];
    size_t n = (size_t)snprintf(c, sizeof c, "%s", name);
    if (n >= sizeof c) n = sizeof c - 1;
    while (n && ((c[n - 1] >= '0' && c[n - 1] <= '9') || c[n - 1] == ' ' || c[n - 1] == '_')) n--;
    c[n] = 0;
    if (!n) snprintf(c, sizeof c, "%s", name[0] ? "(a number)" : "(no name)");
    for (int i = 0; i < census_n; i++)
        if (!strcmp(census_k[i].name, c)) return &census_k[i];
    CensusClass *k = &census_k[CENSUS_CLASSES];
    if (census_n < CENSUS_CLASSES) k = &census_k[census_n++];
    snprintf(k->name, sizeof k->name, "%s", k == &census_k[CENSUS_CLASSES] ? "(other classes)" : c);
    k->serial = serial;
    return k;
}
static void census_ended(CensusClass *k, uintptr_t what) {
    k->ended++;
    int i = 0;
    while (i < CENSUS_ENDERS && k->end[i].what && k->end[i].what != what) i++;
    if (i < CENSUS_ENDERS) k->end[i].what = what, k->end[i].n++;
}
/* what ended a run, in words: an SVC, a sleep, or an HLE function's mangled name (_ZN2nn2os<n><name>...) as nn::os::<name> */
static void census_what(uintptr_t what, char *out, size_t cap) {
    if (what == CENSUS_LONG_SLEEP) {
        snprintf(out, cap, "a sleep of 0 or %d us or more", CENSUS_SHORT_NS / 1000);
        return;
    }
    if (what <= 0x100) {
        snprintf(out, cap, "svc %#x", (unsigned)(what - 1));
        return;
    }
    size_t n = 0;
    for (const char *p = (const char *)what + 3; *p >= '0' && *p <= '9' && n < cap;) {
        size_t len = 0, have = 0;
        while (*p >= '0' && *p <= '9') len = len * 10 + (size_t)(*p++ - '0');
        while (have < len && p[have]) have++;
        n += (size_t)snprintf(out + n, cap - n, "%s%.*s", n ? "::" : "", (int)have, p);
        p += have;
    }
    if (!n) snprintf(out, cap, "%s", (const char *)what);
}
static void sleep_census_report(int64_t now) {
    static const char *const label[CENSUS_PLACES] = {"1", "2-3", "4-7", "8-15", "16-31", "32-63", "64-127", "128-255", "256-511", "512-1023", "1024+"};
    const double secs = (double)(now - census_since) / 1e9;
    int64_t all = 0, repeats = 0, others = 0, other_repeats = 0;
    for (int i = 0; i <= CENSUS_CLASSES; i++) {
        const CensusClass *k = &census_k[i];
        all += k->sleeps, repeats += k->sleeps - k->place[0];
        if (!k->serial) others += k->sleeps, other_repeats += k->sleeps - k->place[0];
    }
    hos_log("sleep: census over %.2f s: %.0f short sleeps (under %d us) a second, %.0f a second of them repeats (no nn::os call since "
            "the thread's last sleep); threads other than the main and Presentation threads: %.0f a second, %.0f repeats",
            secs, all / secs, CENSUS_SHORT_NS / 1000, repeats / secs, others / secs, other_repeats / secs);
    for (int i = 0; i <= CENSUS_CLASSES; i++) {
        CensusClass *k = &census_k[i];
        if (!k->sleeps) continue;
        char places[200] = "", ends[480] = "", what[96];
        size_t pn = 0, en = 0;
        for (int p = 0; p < CENSUS_PLACES; p++)
            if (k->place[p] && pn < sizeof places)
                pn += (size_t)snprintf(places + pn, sizeof places - pn, "%s%s: %lld", pn ? ", " : "", label[p], (long long)k->place[p]);
        for (int e = 0; e < CENSUS_ENDERS && k->end[e].what; e++) {   /* (the commonest first) */
            for (int j = e + 1; j < CENSUS_ENDERS && k->end[j].what; j++)
                if (k->end[j].n > k->end[e].n) {
                    const CensusEnd t = k->end[e];
                    k->end[e] = k->end[j], k->end[j] = t;
                }
            census_what(k->end[e].what, what, sizeof what);
            if (en < sizeof ends)
                en += (size_t)snprintf(ends + en, sizeof ends - en, "%s%s: %lld", en ? ", " : "", what, (long long)k->end[e].n);
        }
        hos_log("sleep: census %s%s: %lld short sleeps (%.0f a second, %.1f us each), %lld runs begun, %lld repeats, %lld runs ended, "
                "longest run %lld; sleeps by place in the run: %s; runs ended by: %s",
                k->name, k->serial ? " (serial thread)" : "", (long long)k->sleeps, k->sleeps / secs, k->slept_ns / 1e3 / k->sleeps,
                (long long)k->place[0], (long long)(k->sleeps - k->place[0]), (long long)k->ended, (long long)k->longest, places,
                ends[0] ? ends : "none");
    }
    memset(census_k, 0, sizeof census_k);
    census_n = 0;
    census_since = now;
}
/* one guest sleep of ns that took took ns, finished at now (hos_sleep_logged, under its lock) */
static void sleep_census(int64_t ns, int64_t took, int64_t now) {
    HosThread *const self = hos_self();
    const uint32_t between = census_thread.calls - census_thread.mark;   /* (the nn::os calls since its last sleep) */
    const uintptr_t first = census_thread.first;
    const int is_short = ns > 0 && ns < CENSUS_SHORT_NS;
    const int ends = census_thread.run && (between || !is_short);   /* (the run it was in ends here) */
    census_thread.mark = census_thread.calls;
    census_thread.first = 0;
    census_thread.run = is_short ? (ends ? 0 : census_thread.run) + 1 : 0;
    if (ends || is_short) {
        CensusClass *const k = census_class(self ? hos_thread_name(self) : "", hos_thread_serial(self));
        if (ends) census_ended(k, between ? first : CENSUS_LONG_SLEEP);
        if (is_short) {
            int b = 0;
            for (uint32_t r = census_thread.run; r > 1 && b < CENSUS_PLACES - 1; r >>= 1) b++;
            k->place[b]++;
            k->sleeps++;
            k->slept_ns += took;
            if (census_thread.run > k->longest) k->longest = census_thread.run;
        }
    }
    if (!census_since) census_since = now;
    else if (now - census_since >= 5000000000LL) sleep_census_report(now);
}
/* HOS_SLEEP_LOG=1 (diagnostic): guest sleeps by caller (LR) every 5 s: count, asked, slept; and the census of the short ones above */
void hos_sleep_logged(int64_t ns, uint64_t lr) {
    /* HOS_POLL_SLEEP_NS=<ns> (experiment): a guest sleep of up to 100 us lasts at most that long. TOTK's job system
       waits for its workers by sleeping 20 us and looking again (~90 times a frame at the castle, on MainThread and
       the workers): a shorter step notices the job's end sooner (the loop looks again; nothing else changes).
       Measured 2026-10-21 (castle, 2000 ns, 3 rounds): no change. */
    static int64_t poll_cap = -1;
    if (poll_cap < 0) {
        const char *e = getenv("HOS_POLL_SLEEP_NS");
        poll_cap = e ? atoll(e) : 0;
    }
    if (poll_cap && ns > poll_cap && ns <= 100000) ns = poll_cap;
    static int on = -1;
    if (on < 0) on = env_on("HOS_SLEEP_LOG");
    if (!on) { sleep_away(ns, 1); return; }
    const int64_t t0 = hos_now_ns();
    sleep_away(ns, 1);
    const int64_t took = hos_now_ns() - t0;
    static SRWLOCK lk = SRWLOCK_INIT;
    static struct { uint64_t lr; int64_t n, asked, slept; } tab[64];
    static int64_t last;
    AcquireSRWLockExclusive(&lk);
    int i = 0;
    while (i < 64 && tab[i].lr && tab[i].lr != lr) i++;
    if (i < 64) {
        tab[i].lr = lr;
        tab[i].n++;
        tab[i].asked += ns > 0 ? ns : 0;
        tab[i].slept += took;
    }
    const int64_t now = hos_now_ns();
    sleep_census(ns, took, now);
    if (now - last > 5000000000LL) {
        last = now;
        for (int k = 0; k < 64 && tab[k].lr; k++)
            if (tab[k].n)
                hos_log("sleep: lr %#llx: %lld calls, asked %.2f ms, slept %.2f ms (%.1f us each)",
                        (unsigned long long)tab[k].lr, (long long)tab[k].n, tab[k].asked / 1e6, tab[k].slept / 1e6,
                        tab[k].slept / 1e3 / tab[k].n);
        memset(tab, 0, sizeof tab);
    }
    ReleaseSRWLockExclusive(&lk);
}

/* (longshot) OoT's present waits for its frame's GPU work by polling an NVN event, sleeping ~1.6 ms between looks
   (0x80590500: `while (nvnEventGetValue(e) != 1) SleepThread(...)`, ~3.5 sleeps a frame, 2 ms each on Windows): the
   frame noticed the GPU's signal late, ~7 ms of the 25 ms frame asleep on its critical path. The GPU writes the event
   into guest memory itself, so the sleep looks at it between yields (its virtual core given up) and ends once it is
   1, at the latest when the asked time is up. Only where the poll is nvnEventGetValue. HOS_PRESENT_POLL=1 (an
   experiment: no fps change measured, and it keeps a core busy while it looks) */
static int present_poll(Ctx *c, int64_t ns) {
    static int on = -1;
    static uint64_t fn_ok, fn_bad;
    if (on < 0) on = env_on("HOS_PRESENT_POLL");
    if (!on || c->x[30] != 0x80590520 || ns <= 0 || ns > 20000000) return 0;
    const uint64_t fp = G64(c->x[24]);
    if (fp != fn_ok) {
        if (fp == fn_bad) return 0;
        const char *hos_hostcall_name(uint64_t addr);
        const char *n = hos_hostcall_name(fp);
        if (!n || strcmp(n, "nvnEventGetValue")) { fn_bad = fp; return 0; }
        fn_ok = fp;
        hos_log("sleep: OoT's present poll looks at its event between yields (HOS_PRESENT_POLL)");
    }
    int hos_nvn_event_value(uint64_t guest_event, uint32_t *v);
    const uint64_t ev = c->x[23] + (uint64_t)G32(c->x[22] + 0x164) * 64;
    uint32_t v = 0;
    if (!hos_nvn_event_value(ev, &v)) return 0;
    const int away = hos_vcore_away();
    const int64_t end = hos_now_ns() + ns;
    while (v != 1 && hos_now_ns() < end) {
        SwitchToThread();
        for (int i = 0; i < 64; i++) _mm_pause();
        hos_nvn_event_value(ev, &v);
    }
    if (away) hos_vcore_back();
    return 1;
}
/* (longshot) The FPS counter's Breakdown (gpu/vk/vk_fps.cpp, through MkwVkHost slept_ns): the time slept in OoT's present poll
   (0x80590520 above: waiting for its frame's GPU work) and in the window's acquire (host/nn_vi.c: the frame pacing), whichever
   thread they are on (OoT simulates on its main thread and records on its presentation thread, which waits for it), and each
   thread's other guest sleeps. A clock read before and after a sleep, only while the Breakdown shows (hos_fps_timing, set by the
   back end through MkwVkHost fps_timing): off, a load of that flag */
volatile int hos_fps_timing;
volatile int64_t hos_poll_slept_ns, hos_acquire_slept_ns;
_Thread_local int64_t hos_slept_ns[2];
static void slept_since(uint64_t lr, int64_t t0) {
    if (!t0) return;
    const int64_t d = hos_now_ns() - t0;
    if ((lr & ~1ull) == 0x80590520) InterlockedAdd64(&hos_poll_slept_ns, d);
    else hos_slept_ns[1] += d;
}
HLE(_ZN2nn2os11SleepThreadENS_8TimeSpanE) {
    const int64_t t0 = hos_fps_timing ? hos_now_ns() : 0;
    if (present_poll(c, (int64_t)ARG(0))) { slept_since(c->x[30], t0); return; }
    if (c->x[30] == 0x80590520 && env_on("HOS_SLEEP_LOG")) {   /* (longshot, diagnostic: OoT's present poll) */
        static int logged;
        if (logged++ < 3) {
            const char *hos_hostcall_name(uint64_t addr);
            const uint64_t fp = G64(c->x[24]), sync = c->x[23] + (uint64_t)G32(c->x[22] + 0x164) * 64;
            const char *n = hos_hostcall_name(fp);
            hos_log("sleep: OoT's present poll: fn %#llx (%s), arg %#llx, sleep %lld ns", (unsigned long long)fp,
                    n ? n : "guest code", (unsigned long long)sync, (long long)ARG(0));
        }
    }
    hos_sleep_logged((int64_t)ARG(0), c->x[30]);
    slept_since(c->x[30], t0);
}

/* ---- TLS slots --------------------------------------------------------------------------------------------- */
static volatile LONG slot_used[HOS_TLS_SLOTS];

/* nn::os::AllocateTlsSlot(TlsSlot*, void (*)(unsigned long)) -> Result */
HLE(_ZN2nn2os15AllocateTlsSlotEPNS0_7TlsSlotEPFvmE) {
    for (int i = 0; i < HOS_TLS_SLOTS; i++) {
        if (!InterlockedCompareExchange(&slot_used[i], 1, 0)) {
            G32(ARG(0)) = (uint32_t)i;
            RET(0);
            return;
        }
    }
    RET(0x2C01);   /* os::ResultOutOfResource */
}

HLE(_ZN2nn2os11FreeTlsSlotENS0_7TlsSlotE) { if ((uint32_t)ARG(0) < HOS_TLS_SLOTS) slot_used[(uint32_t)ARG(0)] = 0; }
HLE(_ZN2nn2os11GetTlsValueENS0_7TlsSlotE) { RET((uint32_t)ARG(0) < HOS_TLS_SLOTS ? cur->tls_slots[(uint32_t)ARG(0)] : 0); }
HLE(_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm) { if ((uint32_t)ARG(0) < HOS_TLS_SLOTS) cur->tls_slots[(uint32_t)ARG(0)] = ARG(1); }

/* ---- ticks ------------------------------------------------------------------------------------------------- */
volatile uint64_t hos_gfx_module;
/* HOS_TICK_LOG=1 (diagnostic): who reads the clock, by caller (LR), every 5 s */
static void tick_log(uint64_t lr) {
    static CRITICAL_SECTION cs; static volatile LONG once; static uint64_t lrs[512]; static uint32_t counts[512]; static int64_t next;
    if (!InterlockedExchange(&once, 1)) InitializeCriticalSection(&cs);
    EnterCriticalSection(&cs);
    for (int i = (int)((lr >> 2) * 2654435761u >> 8) & 511, n = 0; n < 512; n++, i = (i + 1) & 511)
        if (!lrs[i] || lrs[i] == lr) { lrs[i] = lr; counts[i]++; break; }
    const int64_t now = hos_now_ns();
    if (now > next) {
        next = now + 5000000000LL;
        char line[1500]; int n = 0;
        for (int k = 0; k < 40 && n < 1400; k++) {
            int best = -1;
            for (int i = 0; i < 512; i++) if (counts[i] && (best < 0 || counts[i] > counts[best])) best = i;
            if (best < 0) break;
            n += snprintf(line + n, sizeof line - n, " %llx:%u", (unsigned long long)lrs[best], counts[best]);
            counts[best] = 0;
        }
        memset(counts, 0, sizeof counts);
        hos_log("tick readers in 5 s:%s", line);
    }
    LeaveCriticalSection(&cs);
}
HLE(_ZN2nn2os13GetSystemTickEv) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_TICK_LOG");
    if (on) tick_log(c->x[30]);
    /* (longshot) The graphics module: x19 at its frame-end clock read (main+0x346c770 is after the bl), for nn_vi.c's
       real-time step */
    if (c->x[30] == 0x8348c770) hos_gfx_module = c->x[19];
    RET(hos_ticks());
}
HLE(_ZN2nn2os22GetSystemTickFrequencyEv) { RET(HOS_TICK_HZ); }
/* (longshot) At the counter's own rate, HOS_TICK_HZ (31.25 MHz: 32 ns a tick). These converted at the Switch 1's
   19.2 MHz (ticks = ns * 12 / 625) while GetSystemTick counts 31.25 MHz, so a tick span came out 1.63x too long: OoT's
   present slept 1.63 ms for its 1 ms poll step (0x80590500: SleepThread(ConvertToTimeSpan(frequency / 1000))), and
   any of its timing through these was off by as much. HOS_TICK_CONVERT_192=1: as before */
static int tick_convert_192(void) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_TICK_CONVERT_192");
    return on;
}
HLE(_ZN2nn2os13ConvertToTickENS_8TimeSpanE) {
    int64_t ns = (int64_t)ARG(0);
    if (tick_convert_192()) { RET((ns / 625) * 12 + (ns % 625) * 12 / 625); return; }
    RET(ns / (int64_t)(1000000000ULL / HOS_TICK_HZ));
}
HLE(_ZN2nn2os17ConvertToTimeSpanENS0_4TickE) {
    int64_t t = (int64_t)ARG(0);
    if (tick_convert_192()) { RET((t / 12) * 625 + (t % 12) * 625 / 12); return; }
    RET(t * (int64_t)(1000000000ULL / HOS_TICK_HZ));
}

/* ---- fibers (longshot: nn::async's FiberTaskCoordinator, on OoT's nn.npln threads) ----------------------------
   A guest fiber is a Win32 fiber with its own guest context: the lifted frames on its host stack keep using that
   context wherever it runs, so a fiber may resume on another thread. Switching in, it takes the running thread's
   identity (TLS registers, host thread object); the thread's own context stays in HosThread.ctx. The fiber function
   returns the FiberType to switch to next (nn::os semantics). */
typedef struct HosFiber {
    Ctx ctx;   /* (first: a context's fiber is found from its address) */
    uint64_t ft, fn, arg, stack, size;
    void *host;
    int started, done;
    struct HosFiber *next;
#ifdef TRACY_ENABLE
    char tracy_name[32];   /* (LONGSHOT_TRACY: the fiber's row in a capture; Tracy keeps the pointer) */
#endif
} HosFiber;
static SRWLOCK fibers_lock = SRWLOCK_INIT;
static HosFiber *fibers;

static HosFiber *fiber_of_ft(uint64_t ft) {
    AcquireSRWLockShared(&fibers_lock);
    HosFiber *f = fibers;
    while (f && f->ft != ft) f = f->next;
    ReleaseSRWLockShared(&fibers_lock);
    return f;
}
static HosFiber *fiber_of_ctx(Ctx *c) {
    AcquireSRWLockShared(&fibers_lock);
    HosFiber *f = fibers;
    while (f && &f->ctx != c) f = f->next;
    ReleaseSRWLockShared(&fibers_lock);
    return f;
}
static void fiber_switch(Ctx *from, HosFiber *to);

static void WINAPI fiber_main(void *p) {
    HosFiber *f = (HosFiber *)p;
    Ctx *c = &f->ctx;
    c->x[0] = f->arg;
    c->x[30] = 0;
    c->x[31] = (f->stack + f->size) & ~15ULL;
    a64_icall(c, f->fn);   /* FiberType* (*)(void*) */
    const uint64_t next = c->x[0];
    f->done = 1;
    HosFiber *to = next ? fiber_of_ft(next) : NULL;   /* (NULL: back to the thread's own context, as nn::os does) */
    if (next && !to) hos_fatal(c, "fiber %#llx returned %#llx: not an initialized fiber", (unsigned long long)f->ft,
                               (unsigned long long)next);
    fiber_switch(c, to);
    hos_fatal(c, "fiber %#llx: switched to after it returned", (unsigned long long)f->ft);
}

/* from: the context calling (the thread's own or a fiber's); to: NULL for the thread's own context */
static void fiber_switch(Ctx *from, HosFiber *to) {
    HosThread *t = cur;
    if (!t->host_fiber) {
        t->host_fiber = ConvertThreadToFiberEx(NULL, FIBER_FLAG_FLOAT_SWITCH);
        if (!t->host_fiber) hos_fatal(from, "ConvertThreadToFiber failed (%lu)", GetLastError());
    }
    Ctx *dst = to ? &to->ctx : &t->ctx;
    if (dst == from) return;
    if (to) {
        if (to->done) hos_fatal(from, "SwitchToFiber(%#llx): that fiber has returned", (unsigned long long)to->ft);
        if (!to->started) {   /* the thread's state it inherits: FPCR, then the identity below */
            to->started = 1;
            to->ctx.fpcr = from->fpcr;
            to->ctx.fpsr = from->fpsr;
        }
    }
    /* the running thread's identity, whoever ran this context last */
    dst->tpidr_el0 = t->ctx.tpidr_el0;
    dst->tpidrro_el0 = t->ctx.tpidrro_el0;
    dst->thread = t->ctx.thread;
    if (from->poll) dst->poll = 1;   /* (a pending virtual-core request follows the thread) */
    t->run_ctx = to ? &to->ctx : NULL;
#ifdef TRACY_ENABLE
    /* (the zones from here on are the fiber's, or the thread's own again: a fiber's open zones follow it to the thread
       that runs it next, and Tracy checks each one's begins and ends by itself) */
    {
        extern _Thread_local int hos_tracy_calls_open;
        static volatile LONG told;
        if (hos_tracy_calls_open && InterlockedIncrement(&told) <= 5)
            hos_log("tracy: a fiber switch (to %s) with %d game call zones open on %s", to ? to->tracy_name : "the thread's own",
                    hos_tracy_calls_open, t->name);
    }
    if (to) HT_FIBER_ENTER(to->tracy_name);
    else HT_FIBER_LEAVE();
#endif
    SwitchToFiber(to ? to->host : t->host_fiber);
    /* back in `from`, maybe on another thread: take that one's identity (fiber_switch's caller set it already) */
}

/* InitializeFiber(FiberType*, FiberType* (*)(void*), void* arg, void* stack, unsigned long size, int flags) */
HLE(_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi) {
    HosFiber *f = fiber_of_ft(ARG(0));
    if (!f) {
        f = (HosFiber *)calloc(1, sizeof *f);
        f->ft = ARG(0);
#ifdef TRACY_ENABLE
        snprintf(f->tracy_name, sizeof f->tracy_name, "fiber %llx", (unsigned long long)ARG(0));
#endif
        AcquireSRWLockExclusive(&fibers_lock);
        f->next = fibers, fibers = f;
        ReleaseSRWLockExclusive(&fibers_lock);
    } else if (f->host) {
        DeleteFiber(f->host);
    }
    memset(&f->ctx, 0, sizeof f->ctx);
    f->fn = ARG(1), f->arg = ARG(2), f->stack = ARG(3), f->size = ARG(4);
    f->started = f->done = 0;
    f->host = CreateFiberEx(64 << 10, 64 << 20, FIBER_FLAG_FLOAT_SWITCH, fiber_main, f);
    if (!f->host) hos_fatal(c, "CreateFiberEx failed (%lu)", GetLastError());
    static volatile LONG logged;
    if (InterlockedIncrement(&logged) <= 8 || hos_trace)
        hos_log("fiber %#llx: function %#llx arg %#llx stack %#llx+%#llx flags %d", (unsigned long long)f->ft,
                (unsigned long long)f->fn, (unsigned long long)f->arg, (unsigned long long)f->stack,
                (unsigned long long)f->size, (int)ARG(5));
}

HLE(_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE) {
    HosFiber *f = fiber_of_ft(ARG(0));
    if (f && f->host && &f->ctx != c) { DeleteFiber(f->host); f->host = NULL; f->done = 1; }
}

HLE(_ZN2nn2os15GetCurrentFiberEv) {
    HosFiber *f = c == &cur->ctx ? NULL : fiber_of_ctx(c);
    RET(f ? f->ft : 0);
}

/* SwitchToFiber(FiberType*): NULL goes back to the thread's own context */
HLE(_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE) {
    HosFiber *to = NULL;
    if (ARG(0) && !(to = fiber_of_ft(ARG(0))))
        hos_fatal(c, "SwitchToFiber(%#llx): not an initialized fiber", (unsigned long long)ARG(0));
    fiber_switch(c, to);
}

/* Every thread's kernel handle (the tag its SDK mutexes hold), for hos_kernel_dump. */
void hos_thread_log_handles(void) {
    AcquireSRWLockShared(&threads_lock);
    /* (lr: the return address of the thread's last call, x0 its first argument: in a wait, which game code waits on
       what; the web has no stack walk) */
    for (int i = 0; i < nthreads; i++)
        hos_log("kernel:   handle %#x = %s: lr %#llx x0 %#llx x19 %#llx x20 %#llx x21 %#llx x22 %#llx",
                threads[i]->kernel_handle, threads[i]->name, (unsigned long long)threads[i]->ctx.x[30],
                (unsigned long long)threads[i]->ctx.x[0], (unsigned long long)threads[i]->ctx.x[19],
                (unsigned long long)threads[i]->ctx.x[20], (unsigned long long)threads[i]->ctx.x[21],
                (unsigned long long)threads[i]->ctx.x[22]);
    ReleaseSRWLockShared(&threads_lock);
}

/* ---- virtual cores (on unless HOS_VCORES=0) -------------------------------------------------------------------
   Horizon runs at most one thread per core, and TOTK keys per-core data (allocators, job queues) by the current core
   number without locks; both MacNativeGames (threads.c) and totk-pc-recomp (runtime/kernel.c, MIT) schedule the game's
   threads on three virtual cores for it. Here a guest thread holds one of hos_cores() cores while it runs guest code
   and gives it up where Horizon would switch threads: in every block (hos_cv_sleep, hos_thread_wait, hos_sleep_ns,
   the NVN waits), at a yield, at exit. A free core goes to the best waiter allowed on it (lower priority value first,
   then the one waiting longest). A waiter better than a holder asks it to give the core up (vc_kick), which it does at
   its next checkpoint (every nn::os call and SVC: hos_vcore_checkpoint), as Horizon would run the better thread at
   once. Guest code with no checkpoint (a spin loop) keeps its core, so a waiter that has waited too long runs anyway
   without one (an "escape", logged with the holders): HOS_VCORE_ESCAPE_US for a better waiter, HOS_VCORE_ESCAPE_EQ_US
   otherwise (both 2000000: 2 s). An escape runs a thread with no core while the holder still runs on it, so two threads
   share per-core state; it is kept only as a deadlock breaker. 2 s, not less: at 250 ms waits that end by themselves
   within 1.2 s escape several times a run (none at 2 s, frame times the same or better). A thread that waits only because better threads keep winning its core (they take it in turns at every
   block, or one of them runs on) is starved, not deadlocked, and an escape runs it beside the holder for nothing: once
   it has waited HOS_VCORE_STARVE_US (1000000: 1 s; 0: never) it goes before every other waiter at the next release of a
   core it may use, and asks the worst holder of those cores to give the core up, whatever its priority. It runs a turn,
   the holders ask for the core back as for any worse thread, and a wait that long ends in a grant, not an escape (the
   5 s line counts these grants). Every 5 s the log has a "vcores:" line. GetCurrentCoreNumber answers the
   core a thread holds. */
#if !defined(__EMSCRIPTEN__)
static SRWLOCK vc_lock = SRWLOCK_INIT;   /* the slow path: the queue of waiters, and a core handed to one of them */
/* (the kick request and the stamps of a hold are written by a waiter, under vc_lock, and by the holder, without it, on
   purpose: each read and write of them is a relaxed atomic one) */
#define VC_GET(f) __atomic_load_n(&(f), __ATOMIC_RELAXED)
#define VC_SET(f, v) __atomic_store_n(&(f), (v), __ATOMIC_RELAXED)
/* (the owner word is published by a compare-and-swap or a swap that is sequentially consistent: a read of it for what the thread it
   names holds (its priority, its name) is an acquire one, so what the thread wrote before it took the core is seen) */
#define VC_OWNER(k) __atomic_load_n(&vc_core[k].owner, __ATOMIC_ACQUIRE)
/* (a seam for tests/test_vcore_gate.py, which defines VC_SEAM to stop a thread at a named point of the lock-free paths until
   the test lets it go: an interleaving the game meets once in a million is made to happen on purpose. Nothing in the game's
   build: the macro is empty) */
#ifndef VC_SEAM
#define VC_SEAM(where) ((void)0)
#endif
/* One cache line a core. A thread takes a free core with a compare-and-swap on its owner word and gives it up with an
   exchange, no lock; `waiting` counts the queued waiters that may run on it, and a thread that gives the core up reads
   it: 0 and there is nobody to hand the core to. takes: how often it was taken since the last 5 s line. */
typedef struct {
    HosThread *volatile owner;
    volatile int waiting;
    volatile int64_t takes;
} __attribute__((aligned(64))) VcCore;
static VcCore vc_core[8];
static HosThread *vc_queue[1024];
static int vc_nq;
static struct { int64_t waits, wait_ns, max_ns, escapes, kicks, yields, boosts, long_waits, max_queue, since; } vc_st;

int hos_vcores_on(void) {
    static int on = -1;
    if (on < 0) {
        on = env_on_or("HOS_VCORES", 1);   /* (mkw-recomp: on unless HOS_VCORES=0; the game's job queues need it) */
    }
    return on;
}
static int vc_cores(void) { return hos_cores() > 8 ? 8 : hos_cores(); }
static unsigned vc_allowed(HosThread *t) {
    const unsigned all = (1u << vc_cores()) - 1;
    unsigned m = (unsigned)(t->core_mask & all);
    if (!m) m = 1u << hos_thread_core(t);
    return m;
}
/* a runs before b: a starved waiter first (the one waiting longest first among them), then by priority */
static int vc_better(HosThread *a, HosThread *b) {
    if (a->vc_starved != b->vc_starved) return a->vc_starved;
    if (!a->vc_starved && a->priority != b->priority) return a->priority < b->priority;
    return a->vc_since < b->vc_since;
}
/* HOS_VCORE_LOCKED=1: every take, give-up and yield goes through vc_lock (the waits and the hand-over after the lock stay as
   they are), to tell a fault of the lock-free paths from the rest */
static int vc_gate_locked(void) {
    static int v = -1;   /* (atomic: the first takes of several threads read it at once) */
    int on = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (on < 0) __atomic_store_n(&v, on = env_on("HOS_VCORE_LOCKED"), __ATOMIC_RELAXED);
    return on;
}
static int vc_claim(HosThread *t, int c) {
    HosThread *none = NULL;
    if (__atomic_load_n(&vc_core[c].owner, __ATOMIC_RELAXED) ||
        !__atomic_compare_exchange_n(&vc_core[c].owner, &none, t, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
        return 0;
    t->vc_held = c + 1;
    t->vc_last = c + 1;
    t->vc_starved = 0;
    __atomic_add_fetch(&vc_core[c].takes, 1, __ATOMIC_RELAXED);
    return 1;
}
/* Takes a free core t may run on (its last one, its ideal one, then the lowest): 1 when it did. No lock. What a waiter
   reads of the holder (its kick request, its stamps) is set before the swap that makes t the holder, so a request made
   right after it is not wiped. */
static int vc_try_take(HosThread *t) {
    const unsigned m = vc_allowed(t);
    VC_SET(t->vc_kick, 0), VC_SET(t->vc_kick_at, 0), VC_SET(t->vc_held_at, hos_now_ns());
    if (t->vc_last > 0 && (m >> (t->vc_last - 1) & 1) && vc_claim(t, t->vc_last - 1)) return 1;
    const int ideal = hos_thread_core(t);
    if ((m >> ideal & 1) && vc_claim(t, ideal)) return 1;
    for (int c = 0; c < vc_cores(); c++)
        if ((m >> c & 1) && vc_claim(t, c)) return 1;
    return 0;
}
static void vc_count_waiting(unsigned mask, int delta) {
    for (int c = 0; c < vc_cores(); c++)
        if (mask >> c & 1) __atomic_add_fetch(&vc_core[c].waiting, delta, __ATOMIC_SEQ_CST);
}
/* t waits for a core: in the queue, and counted on every core it may use; holding vc_lock. The count is raised before t
   looks once more for a free core (vc_try_take), both sequentially consistent: a thread that gave its core up after reading
   0 either reads the count when it reads again (then it hands the core on) or swapped the core free before that look. 0
   when the queue is full: that thread looks every ms instead. */
static int vc_enqueue(HosThread *t) {
    if (vc_nq >= 1024) return 0;
    vc_queue[vc_nq++] = t;
    if (vc_nq > vc_st.max_queue) vc_st.max_queue = vc_nq;
    t->vc_queued = 1;
    t->vc_wait_mask = vc_allowed(t);
    vc_count_waiting(t->vc_wait_mask, 1);
    return 1;
}
static void vc_dequeue(HosThread *t) {
    for (int i = 0; i < vc_nq; i++)
        if (vc_queue[i] == t) {
            vc_queue[i] = vc_queue[--vc_nq];
            break;
        }
    if (t->vc_queued) vc_count_waiting(t->vc_wait_mask, -1);
    t->vc_queued = 0;
}
/* (HOS_CHAIN: a thread's wait for a core, and the grant that ends it; bit 63: never a guest address) */
static uint64_t vc_chain_key(HosThread *t) { return 1ULL << 63 | (uint64_t)(uintptr_t)t; }
/* the waiter that goes first on core c, or NULL; holding vc_lock */
static HosThread *vc_pick(int c) {
    HosThread *best = NULL;
    for (int i = 0; i < vc_nq; i++)
        if ((vc_queue[i]->vc_wait_mask >> c & 1) && (!best || vc_better(vc_queue[i], best))) best = vc_queue[i];
    return best;
}
static struct { int64_t esc_better, esc_eq, slice, starve; int ready; } vc_lim;   /* (vc_limits: set by the first wait) */
static int64_t vc_env_ns(const char *name, int64_t us) {
    const char *e = getenv(name);
    return (e ? atoll(e) : us) * 1000;
}
/* The limits: the escape (HOS_VCORE_ESCAPE_US for a better waiter, _EQ_US otherwise: 2 s), the slice (HOS_VCORE_SLICE_US:
   2 ms) and the starve time (HOS_VCORE_STARVE_US: 1 s). Holding vc_lock. */
static void vc_limits(void) {
    if (vc_lim.ready) return;
    vc_lim.esc_eq = vc_env_ns("HOS_VCORE_ESCAPE_EQ_US", 2000000);
    vc_lim.esc_better = vc_env_ns("HOS_VCORE_ESCAPE_US", 2000000);
    vc_lim.slice = vc_env_ns("HOS_VCORE_SLICE_US", 2000);
    vc_lim.starve = vc_env_ns("HOS_VCORE_STARVE_US", 1000000);
    vc_lim.ready = 1;
}
/* t asks for a core now (holding vc_lock): the worst holder worse than t on a core t may use gives it up at its next
   checkpoint; after HOS_VCORE_SLICE_US of waiting, a holder as good as t does too (a time slice: Horizon would leave it
   running, but its threads never run two at once on one core, which the game's per-core data needs); once t is starved
   (HOS_VCORE_STARVE_US), the worst holder there is, whatever its priority. The holder sees the request at its next nn::os
   call or SVC, or at a loop header (the interrupt polls). Returns that holder (asked now or before), NULL for none. */
static HosThread *vc_ask(HosThread *t, int64_t now) {
    const unsigned m = vc_allowed(t);
    HosThread *worst = NULL;
    for (int k = 0; k < vc_cores(); k++) {
        HosThread *h = VC_OWNER(k);
        if ((m >> k & 1) && h && h->priority > t->priority && (!worst || h->priority > worst->priority)) worst = h;
    }
    if (!worst && now - t->vc_since > vc_lim.slice)
        for (int k = 0; k < vc_cores() && !worst; k++) {
            HosThread *h = VC_OWNER(k);
            if ((m >> k & 1) && h && h->priority == t->priority) worst = h;
        }
    if (!worst && t->vc_starved)
        for (int k = 0; k < vc_cores(); k++) {
            HosThread *h = VC_OWNER(k);
            if ((m >> k & 1) && h && (!worst || h->priority > worst->priority)) worst = h;
        }
    if (worst && !VC_GET(worst->vc_kick)) {
        VC_SET(worst->vc_kick, worst->priority > t->priority ? 1 : 2);
        VC_SET(worst->vc_kick_at, now);
        Ctx *rc = worst->run_ctx;   /* (a fiber's context while it runs one) */
        __atomic_store_n(rc ? &rc->poll : &worst->ctx.poll, 1, __ATOMIC_RELAXED);
        vc_st.kicks++;
    }
    return worst;
}
/* a wake-up made after vc_lock is let go: the thread was counted in (vc_wakes) under it, and is not freed before this
   has been made (hos_thread_destroy) */
static void vc_wake(HosThread *w) {
    WakeConditionVariable(&w->vc_cv);
    __atomic_sub_fetch(&w->vc_wakes, 1, __ATOMIC_RELEASE);
}
/* Core c is given up by `by`: it still holds it (from == by), or it showed it free (from == NULL) because nobody waited
   and a waiter came since. The core goes to the best waiter allowed on it, in one swap that never shows it free, so the
   best goes first. Takes vc_lock; the waiter is woken after it is let go (the waiter needs it first). When another thread
   took the free core before the swap, the waiters ask it for the core as for any holder. */
static void vc_hand_over(int c, HosThread *from, HosThread *by) {
    HosThread *woken = NULL;
    AcquireSRWLockExclusive(&vc_lock);
    HosThread *best = vc_pick(c);
    if (best) {
        const int64_t now = hos_now_ns();
        HosThread *seen = from;
        if (__atomic_compare_exchange_n(&vc_core[c].owner, &seen, best, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            vc_st.boosts += best->vc_starved;
            vc_dequeue(best);
            memcpy(best->vc_by, by->name, sizeof best->vc_by);   /* (the long-wait line's cause: vc_long_wait) */
            best->vc_by_prio = by->priority;
            best->vc_by_held = VC_GET(by->vc_held_at) ? now - VC_GET(by->vc_held_at) : -1;
            best->vc_by_asked = VC_GET(by->vc_kick_at) ? now - VC_GET(by->vc_kick_at) : -1;
            best->vc_held = c + 1;
            best->vc_last = c + 1;
            VC_SET(best->vc_kick, 0);
            best->vc_starved = 0;
            VC_SET(best->vc_held_at, now), VC_SET(best->vc_kick_at, 0);
            __atomic_add_fetch(&vc_core[c].takes, 1, __ATOMIC_RELAXED);
            HOS_CHAIN(HOS_CHAIN_SIGNAL, vc_chain_key(best));
            __atomic_add_fetch(&best->vc_wakes, 1, __ATOMIC_RELAXED);
            woken = best;
        }
        /* (the new holder, whoever it is, is asked for the core by the waiters left that may ask) */
        for (int i = 0; i < vc_nq; i++)
            if (vc_queue[i]->vc_wait_mask >> c & 1) vc_ask(vc_queue[i], now);
    } else if (from) {
        __atomic_exchange_n(&vc_core[c].owner, (HosThread *)NULL, __ATOMIC_SEQ_CST);
    }
    ReleaseSRWLockExclusive(&vc_lock);
    if (woken) vc_wake(woken);
}
static void vc_stats_locked(int64_t now) {
    if (!vc_st.since) vc_st.since = now;
    if (now - vc_st.since < 5000000000LL) return;
    int64_t takes = 0;
    for (int c = 0; c < 8; c++) takes += __atomic_exchange_n(&vc_core[c].takes, 0, __ATOMIC_RELAXED);
    hos_log("vcores: %lld takes, %lld waits (mean %.0f us, longest %.1f ms, %lld over HOS_VCORE_LOG_MS), %lld kicks, %lld yields, "
            "%lld starved grants, %lld escapes, longest queue %lld in %.0f s",
            (long long)takes, (long long)vc_st.waits, vc_st.waits ? vc_st.wait_ns / 1e3 / vc_st.waits : 0.0,
            vc_st.max_ns / 1e6, (long long)vc_st.long_waits, (long long)vc_st.kicks, (long long)vc_st.yields,
            (long long)vc_st.boosts, (long long)vc_st.escapes, (long long)vc_st.max_queue, (now - vc_st.since) / 1e9);
    memset(&vc_st, 0, sizeof vc_st);
    vc_st.since = now;
}
/* (longshot) HOS_VCORE_LOG_MS=<ms> (50 by default; 0: none): a wait for a core that long is logged with its cause, the thread
   whose release ended it (its priority, how long it had held the core, how long before it let go it was asked to) or how it
   ended otherwise, and the holders of the cores the thread may use as it ends (how long each has held its core, and whether it
   was asked). The first 200 a run; the 5 s "vcores:" line counts them all. Holding vc_lock */
static int64_t vc_log_ns(void) {
    static int64_t v = -1;
    if (v < 0) {
        const char *e = getenv("HOS_VCORE_LOG_MS");
        v = (e && *e ? atoll(e) : 50) * 1000000;
        if (v < 0) v = 0;
    }
    return v;
}
static void vc_long_wait(HosThread *t, int64_t waited, int how, unsigned m) {
    vc_st.long_waits++;
    static int logged;
    if (logged >= 200 && !hos_profiling_dir()) return;   /* (the profiling mode's events.txt takes them all) */
    const int log = logged < 200;
    logged += log;
    const int64_t now = hos_now_ns();
    char by[160] = "", who[320] = "";
    if (how == 0 && t->vc_by[0])
        snprintf(by, sizeof by, "given by %.47s (priority %d), which held it %.1f ms and %s", t->vc_by, t->vc_by_prio,
                 t->vc_by_held / 1e6, t->vc_by_asked < 0 ? "was never asked" : "");
    if (how == 0 && t->vc_by[0] && t->vc_by_asked >= 0) {
        const size_t l = strlen(by);
        snprintf(by + l, sizeof by - l, "let it go %.1f ms after it was asked", t->vc_by_asked / 1e6);
    }
    if (!by[0]) snprintf(by, sizeof by, "%s", how == 0 ? "given at a release" : how == 1 ? "found free" : "ran without one");
    int len = 0;
    for (int k = 0; k < vc_cores() && len < (int)sizeof who - 90; k++)
        if (m >> k & 1) {
            HosThread *h = VC_OWNER(k);
            len += h && h != t ? snprintf(who + len, sizeof who - len, " core %d: %.40s (%d), %.1f ms%s;", k, h->name, h->priority,
                                          VC_GET(h->vc_held_at) ? (now - VC_GET(h->vc_held_at)) / 1e6 : 0.0, VC_GET(h->vc_kick) ? ", asked" : "")
                 : snprintf(who + len, sizeof who - len, " core %d: %s;", k, h ? "it" : "-");
        }
    if (log)
        hos_log("vcores: %s (priority %d) waited %.1f ms for a core: %s; the cores it may use now:%s", t->name, t->priority,
                waited / 1e6, by, who);
    /* (HOS_PROFILE=1: at its time, and when the wait began, for scripts/perf.py report to put it in its frame) */
    hos_profiling_event("vcore_wait %.1f ms from %lld: %s (priority %d) waited for a core: %s; the cores it may use now:%s",
                        waited / 1e6, (long long)(now - waited), t->name, t->priority, by, who);
}
static void vc_acquire(HosThread *t) {
    if (!vc_gate_locked() && vc_try_take(t)) return;
    VC_SEAM(acquire_before_queueing);
    AcquireSRWLockExclusive(&vc_lock);
    vc_limits();
    const int64_t t0 = hos_now_ns();
    t->vc_since = t0;
    t->vc_by[0] = 0;
    vc_enqueue(t);
    if (vc_try_take(t)) {   /* (a core came free since: with the count up, a give-up that missed it is ours to see now) */
        vc_dequeue(t);
        ReleaseSRWLockExclusive(&vc_lock);
        return;
    }
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "vcore wait");   /* (a guest thread ready to run, waiting for one of the game's cores) */
#endif
    HOS_CHAIN(HOS_CHAIN_WAIT, vc_chain_key(t));
    int how = 1;   /* (vc_long_wait: 0 a grant, 1 found free, 2 an escape) */
    vc_st.waits++;
    for (;;) {
        const int64_t now = hos_now_ns();
        HosThread *worst = vc_ask(t, now);
        const int64_t esc = worst ? vc_lim.esc_better : vc_lim.esc_eq;
        /* it sleeps until the first time anything is due: its slice's end (a holder as good is asked then), its starve time,
           its escape; a grant, or a change of its core mask, wakes it earlier */
        int64_t until = t0 + esc + 1000;
        if (vc_lim.slice > 0 && now - t0 <= vc_lim.slice && t0 + vc_lim.slice + 1000 < until) until = t0 + vc_lim.slice + 1000;
        if (vc_lim.starve > 0 && !t->vc_starved && t0 + vc_lim.starve + 1000 < until) until = t0 + vc_lim.starve + 1000;
        if (!t->vc_queued && now + 1000000 < until) until = now + 1000000;   /* (not in the queue: a look every ms) */
        const int64_t left = until - now;
        SleepConditionVariableSRW(&t->vc_cv, &vc_lock, left <= 1000000 ? 1 : (DWORD)((left + 999999) / 1000000), 0);
        VC_SEAM(waiter_woken);
        if (t->vc_held) {   /* granted by a release */
            how = 0;
            break;
        }
        if (t->vc_queued && vc_allowed(t) != t->vc_wait_mask) {   /* (its mask changed: the cores it is counted on) */
            vc_count_waiting(t->vc_wait_mask, -1);
            t->vc_wait_mask = vc_allowed(t);
            vc_count_waiting(t->vc_wait_mask, 1);
        }
        if (vc_try_take(t)) {
            vc_dequeue(t);
            break;
        }
        const int64_t waited = hos_now_ns() - t0;
        if (vc_lim.starve > 0 && waited > vc_lim.starve) t->vc_starved = 1;
        if (waited > esc) {
            const unsigned m = vc_allowed(t);
            vc_dequeue(t);
            t->vc_starved = 0;
            t->vc_escaped = 1;
            how = 2;
            vc_st.escapes++;
            static int logged;
            if (logged < 40) {
                logged++;
                char who[256] = "";
                int len = 0;
                for (int k = 0; k < vc_cores() && len < 200; k++)
                    if (m >> k & 1) {
                        HosThread *o = VC_OWNER(k);
                        len += snprintf(who + len, sizeof who - len, " core %d: %s (%d)%s;", k, o ? o->name : "-", o ? o->priority : 0,
                                        o && VC_GET(o->vc_kick) ? " asked" : "");
                    }
                hos_log("vcores: %s (priority %d) ran without a core after %.1f ms:%s", t->name, t->priority, waited / 1e6, who);
            }
            break;
        }
    }
    const int64_t waited = hos_now_ns() - t0;
#ifdef TRACY_ENABLE
    HT_ZONE_TEXTF(tz, "%s%.47s, priority %d", how == 0 ? "given by " : how == 1 ? "found free" : "ran without one",
                  how == 0 ? t->vc_by : "", t->priority);
    HT_ZONE_END(tz);
#endif
    HOS_CHAIN(HOS_CHAIN_WOKE, vc_chain_key(t));
    vc_st.wait_ns += waited;
    if (waited > vc_st.max_ns) vc_st.max_ns = waited;
    if (vc_log_ns() && waited >= vc_log_ns()) vc_long_wait(t, waited, how, vc_allowed(t));
    if (hos_fps_timing) t->vc_wait_total += waited;
    vc_stats_locked(hos_now_ns());
    ReleaseSRWLockExclusive(&vc_lock);
}
/* A core given up: with nobody queued for it, one exchange and a second look at the count (a waiter that raised it between
   the two is handed the core, which the exchange showed free); with a waiter, a hand-over that never shows it free. */
static void vc_release(HosThread *t) {
    if (!t->vc_held) return;
    const int c = t->vc_held - 1;
    t->vc_held = 0;
    VC_SET(t->vc_kick, 0);
    if (!vc_gate_locked() && !__atomic_load_n(&vc_core[c].waiting, __ATOMIC_SEQ_CST)) {
        VC_SEAM(release_before_swap);
        __atomic_exchange_n(&vc_core[c].owner, (HosThread *)NULL, __ATOMIC_SEQ_CST);
        VC_SEAM(release_after_swap);
        if (!__atomic_load_n(&vc_core[c].waiting, __ATOMIC_SEQ_CST)) return;
        vc_hand_over(c, NULL, t);
        return;
    }
    vc_hand_over(c, t, t);
}
/* gives the core to a waiter allowed on it that is better than t (strict) or as good (a yield), or starved. With nobody
   queued for the core and no kick request set there is nothing to look at, and no lock to take: that path only reads. A kick
   that is set (before or after those reads) is cleared under vc_lock, by the scan below, with the hand-over it asks for, so a
   request a waiter makes after the count was read is not lost. */
static void vc_yield(HosThread *t, int strict) {
    if (!t->vc_held) return;
    if (!vc_gate_locked() && !VC_GET(t->vc_kick) && !__atomic_load_n(&vc_core[t->vc_held - 1].waiting, __ATOMIC_SEQ_CST)) {
        VC_SEAM(yield_after_idle_read);
        return;
    }
    AcquireSRWLockExclusive(&vc_lock);
    const int c = t->vc_held - 1;
    int any = 0;
    for (int i = 0; i < vc_nq && !any; i++) {
        HosThread *w = vc_queue[i];
        any = (w->vc_wait_mask >> c & 1) && (w->vc_starved || (strict ? w->priority < t->priority : w->priority <= t->priority));
    }
    VC_SET(t->vc_kick, 0);
    if (any) vc_st.yields++;
    ReleaseSRWLockExclusive(&vc_lock);
    if (any) {
        vc_release(t);
#ifdef TRACY_ENABLE
        HT_SCOPE("vcore yield");
#endif
        vc_acquire(t);
    }
}
/* t's core mask changed (hos_thread_affinity): a thread waiting for a core is counted and picked on the cores it may use now, at once, under
   vc_lock: a core the change excluded must not be granted to it by a release that comes before the woken thread has run (vc_pick reads
   the mask kept with it). The cores of the new mask are counted first and those of the old one after, so a core in both never reads 0
   waiters in between. No look at vc_queued before the lock: a thread that queues reads its mask under the lock, and this reads the
   queue under it, so one of the two sees the other. The woken thread looks again at the cores it may use. */
static void vc_mask_changed(HosThread *t) {
    AcquireSRWLockExclusive(&vc_lock);
    const int queued = t->vc_queued;
    if (queued) {
        const unsigned old = t->vc_wait_mask, now = vc_allowed(t);
        if (now != old) {
            vc_count_waiting(now, 1);
            vc_count_waiting(old, -1);
            t->vc_wait_mask = now;
        }
        __atomic_add_fetch(&t->vc_wakes, 1, __ATOMIC_RELAXED);
    }
    ReleaseSRWLockExclusive(&vc_lock);
    if (queued) vc_wake(t);
}
/* hos_thread_destroy, before the thread's memory goes: it has given its core up (it exited), so no owner word names it; a
   waiter that read it there holds vc_lock until it is done with it, and a wake-up of it that was made after the lock was
   let go (vc_wake) is made before this returns */
static void vc_before_free(HosThread *t) {
    AcquireSRWLockExclusive(&vc_lock);
    ReleaseSRWLockExclusive(&vc_lock);
    while (__atomic_load_n(&t->vc_wakes, __ATOMIC_ACQUIRE)) SwitchToThread();
}
/* 1 when the caller is to take a core again after its block (hos_vcore_back): it gave its core up, or it has run without
   one since an escape. An escape lasts until the thread's next block, as every other thread waits for a core after one;
   taking none again, an escaped thread would run with no core, and the core number of a core another thread held,
   for the rest of its life */
int hos_vcore_away(void) {
    HosThread *t = cur;
    if (!hos_vcores_on() || !t) return 0;
    if (!t->vc_held) {
        const int escaped = t->vc_escaped;   /* (only the outermost block of nested ones takes the core again) */
        t->vc_escaped = 0;
        return escaped;
    }
    if (hos_fps_timing) t->away_at = hos_now_ns();   /* (the frame trace's blocked time: to hos_vcore_back) */
    vc_release(t);
    return 1;
}
void hos_vcore_back(void) {
    HosThread *t = cur;
    if (!hos_vcores_on() || !t) return;
    /* after it the thread holds a core or has escaped again (vc_acquire sets the flag again): the escape the flag stood
       for has ended, also at a back without its away (a thread's start). A flag left up while a core is held would make
       a later inner block's away answer 1 and take a core in the middle of the outer block */
    t->vc_escaped = 0;
    if (t->away_at) t->blocked_total += hos_now_ns() - t->away_at, t->away_at = 0;
    if (!t->vc_held) vc_acquire(t);
}
/* Lifted code calls this from its interrupt polls with the loop's guest registers still in host registers (a64_poll_cur,
   mkw_glue.c: the poll hands over no context, so the compiler need not spill them). It, and everything it calls, must never
   read or write the thread's guest context (Ctx) or run guest code: what it would see there may be older than the loop. A
   stall dump of a thread spinning in a polled loop shows such older registers for the same reason. */
void hos_vcore_checkpoint(void) {
    HosThread *t = cur;
    const int kick = t ? VC_GET(t->vc_kick) : 0;   /* (read once: a request is only ever set from 0, but this says what is meant) */
    if (kick) vc_yield(t, kick == 1);
}
void hos_vcore_yield(void) {
    HosThread *t = cur;
    if (hos_vcores_on() && t) vc_yield(t, 0);
}
/* SleepConditionVariableSRW for guest threads: the core given up for the wait; after it the lock is let go while a
   core is taken again (waiting for a core while holding it could stall the thread that will wake the next waiter),
   so callers see a spurious wake-up and look at their condition again, as they do anyway */
int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "asleep");   /* (inside a wait's zone: the part of it slept, after its spin; then the core taken again) */
#endif
    const int away = hos_vcore_away();
    const BOOL r = SleepConditionVariableSRW((PCONDITION_VARIABLE)cv, (PSRWLOCK)lk, ms, 0);
#ifdef TRACY_ENABLE
    HT_ZONE_END(tz);
#endif
    if (away) {
        ReleaseSRWLockExclusive((PSRWLOCK)lk);
        hos_vcore_back();
        AcquireSRWLockExclusive((PSRWLOCK)lk);
    }
    return r;
}
#else
int hos_vcores_on(void) { return 0; }
int hos_vcore_away(void) { return 0; }
void hos_vcore_back(void) {}
void hos_vcore_checkpoint(void) {}
void hos_vcore_yield(void) {}
int hos_cv_sleep(void *cv, void *lk, unsigned ms) {
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)cv, (PSRWLOCK)lk, ms, 0);
}
#endif
