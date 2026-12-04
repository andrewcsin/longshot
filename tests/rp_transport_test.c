/* The renderer process split's transport (gpu/proc/rp_transport.c), game-free: a driver process stands in for the
   builder (makes the arena and the wake-ups, starts two workers, marks a dead one gone), and the workers stand in for
   the game (side 0) and the renderer (side 1) with a few generic ops. Linux and Windows (llvm-mingw, run under Wine).

     rp_transport_test all                 every scenario, one line each ("ok ..." / "FAIL ..."), then "checks N"
     rp_transport_test <scenario>          one of them
     rp_transport_test bench [calls]       round trips: spin and futex/events, back to back and with gaps
     rp_transport_test fuzz [iters] [seed] random hostile slot contents against one endpoint, in one process
   (tests/test_rp_transport.py builds and runs it) */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "rp_transport.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#endif

#define LD(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define ST(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)

/* ---- the platform ---- */

static int64_t now_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000l};
    while (nanosleep(&t, &t) && errno == EINTR) {}
#endif
}

static void die_now(int code) {
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
#endif
    _exit(code);
}

static uint64_t thread_id(void) {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return (uint64_t)syscall(SYS_gettid);
#endif
}

#ifdef _WIN32
typedef HANDLE thr;
typedef struct { void (*fn)(void *); void *a; } tramp_arg;
static DWORD WINAPI tramp(LPVOID p) { tramp_arg t = *(tramp_arg *)p; free(p); t.fn(t.a); return 0; }
static thr thr_start(void (*fn)(void *), void *a) {
    tramp_arg *t = malloc(sizeof *t);
    t->fn = fn, t->a = a;
    return CreateThread(NULL, 0, tramp, t, 0, NULL);
}
static void thr_join(thr t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
typedef pthread_t thr;
typedef struct { void (*fn)(void *); void *a; } tramp_arg;
static void *tramp(void *p) { tramp_arg t = *(tramp_arg *)p; free(p); t.fn(t.a); return NULL; }
static thr thr_start(void (*fn)(void *), void *a) {
    tramp_arg *t = malloc(sizeof *t);
    t->fn = fn, t->a = a;
    pthread_t th;
    if (pthread_create(&th, NULL, tramp, t)) abort();
    return th;
}
static void thr_join(thr t) { pthread_join(t, NULL); }
#endif

/* ---- what the driver gives each worker (the builder's start message) ---- */

typedef struct start_block {
    uint32_t ready;
    uint32_t done[2];      /* each worker's own calls are over */
    uint32_t closed[2];
    int64_t pid[2];
    uint64_t peer_handle[2];   /* Windows: the peer's process, duplicated into each worker */
    uint32_t builder_marks;    /* the driver marks a dead worker gone (else only the peer process tells) */
    uint32_t spin_off;
    rp_wake wake;
    char note[2][256];
} start_block;

static start_block *g_start;
static void *g_arena;
static int g_side;
static rp_endpoint *g_ep;
static int g_failed;

#define WFAIL(...) do { fprintf(stdout, "side %d: ", g_side); fprintf(stdout, __VA_ARGS__); fputc('\n', stdout); \
                        fflush(stdout); g_failed = 1; } while (0)
#define WCHECK(cond, ...) do { if (!(cond)) WFAIL(__VA_ARGS__); } while (0)

/* ---- the ops both sides serve (generic numbers) ---- */

enum { OP_ECHO, OP_NEST, OP_SLEEP, OP_EXIT, OP_DIE_IN_NEST, OP_EXIT_LATER, OP_CHECKED, OP_HASH_TWICE, OP_THREAD, N_OPS };

static uint32_t checksum(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* echo: each argument + 1, the payload reversed, status = its length */
static int op_echo(void *u, const rp_msg *in, rp_msg *out) {
    (void)u;
    for (int i = 0; i < RP_ARGS; i++) out->arg[i] = in->arg[i] + 1;
    const uint8_t *s = in->data;
    uint8_t *d = out->data;
    for (uint32_t i = 0; i < in->len; i++) d[i] = s[in->len - 1 - i];
    out->len = in->len;
    return (int)in->len;
}

/* nest: arg0 levels left, arg1 the caller's thread mark, arg2 the mark this side sent with the call that led here
   (0: none). Calls back the peer with arg0 - 1 and returns its result + 1. Every level on a side must run on the
   thread of the level above it there: the mark it sent comes back to the same thread. */
static _Thread_local uint64_t t_mark;
static int op_nest(void *u, const rp_msg *in, rp_msg *out) {
    (void)u;
    const uint64_t n = in->arg[0];
    if (in->arg[2] && in->arg[2] != t_mark) return -1000;   /* not the thread that made the call two levels up */
    if (n == 0) return 0;
    const uint64_t saved = t_mark;
    t_mark = thread_id() * 2654435761u + n;
    rp_msg q = {.op = OP_NEST, .arg = {n - 1, t_mark, in->arg[1]}}, a;
    memset(&a, 0, sizeof a);
    const int r = rp_call(g_ep, &q, &a);
    t_mark = saved;
    out->arg[0] = a.arg[0] + 1;
    if (r) return r;
    return a.status < 0 ? a.status : a.status + 1;
}

static int op_sleep(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    sleep_ms((int)in->arg[0]);
    return 0;
}

static int op_exit(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    die_now((int)in->arg[0]);
    return 0;
}

static void exit_after(void *a) {
    sleep_ms((int)(intptr_t)a);
    die_now(7);
}

/* die while the peer runs the call back this handler made */
static int op_die_in_nest(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)in, (void)out;
    thr_start(exit_after, (void *)(intptr_t)100);
    rp_msg q = {.op = OP_SLEEP, .arg = {600}};
    rp_call(g_ep, &q, NULL);
    sleep_ms(5000);
    return 0;
}

/* answer, then die soon after */
static int op_exit_later(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    thr_start(exit_after, (void *)(intptr_t)in->arg[0]);
    return 0;
}

static int check_small(const rp_msg *in) { return in->arg[0] < 100 ? 0 : 1; }
static int op_checked(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    return in->arg[0] < 100 ? 1 : -2000;   /* (never reached past the check) */
}

/* hash the payload, wait, hash again: the copy must not move while the peer scribbles the slot */
static int op_hash_twice(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    const uint32_t a = checksum(in->data, in->len);
    sleep_ms(20);
    return checksum(in->data, in->len) == a ? 1 : -3000;
}

/* the slot this call ran on and the thread (nesting checks) */
static int op_thread(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)in;
    out->arg[0] = thread_id();
    out->arg[1] = (uint64_t)rp_thread_slot(g_ep);
    return 0;
}

static const rp_op g_ops[N_OPS] = {
    [OP_ECHO] = {op_echo, NULL, RP_SLOT_PAYLOAD},
    [OP_NEST] = {op_nest, NULL, 0},
    [OP_SLEEP] = {op_sleep, NULL, 0},
    [OP_EXIT] = {op_exit, NULL, 0},
    [OP_DIE_IN_NEST] = {op_die_in_nest, NULL, 0},
    [OP_EXIT_LATER] = {op_exit_later, NULL, 0},
    [OP_CHECKED] = {op_checked, check_small, 0},
    [OP_HASH_TWICE] = {op_hash_twice, NULL, RP_SLOT_PAYLOAD},
    [OP_THREAD] = {op_thread, NULL, 0},
};

/* ---- worker helpers ---- */

static int open_ep(uint64_t calls_hash) {
    rp_config c;
    memset(&c, 0, sizeof c);
    c.arena = g_arena;
    c.size = rp_arena_size();
    c.side = g_side;
    c.ops = g_ops;
    c.n_ops = N_OPS;
    c.calls_hash = calls_hash;
    c.spin_ns = g_start->spin_off == 1 ? 0 : -1;   /* (2: the default spin, the hot twins' spin on: the bench) */
    c.wake = &g_start->wake;
#ifdef _WIN32
    c.peer = (intptr_t)g_start->peer_handle[g_side];
#else
    c.peer = g_start->builder_marks ? -1 : (intptr_t)syscall(SYS_pidfd_open, (pid_t)g_start->pid[g_side ^ 1], 0);
#endif
    const int r = rp_endpoint_open(&c, &g_ep);
    if (!r && g_start->spin_off == 2) rp_endpoint_hot_spin(g_ep, 1000000);
    return r;
}

/* both sides' own calls over: close (the side that is told to close first does; the other sees it gone) */
static void finish(int closer) {
    ST(&g_start->done[g_side], 1);
    const int64_t t0 = now_ns();
    while (!LD(&g_start->done[g_side ^ 1]) && now_ns() - t0 < 20000000000ll) sleep_ms(1);
    if (g_side != closer) {
        while (!LD(&g_start->closed[closer]) && now_ns() - t0 < 20000000000ll) sleep_ms(1);
        const int64_t t1 = now_ns();
        while (!rp_peer_gone(g_ep) && now_ns() - t1 < 2000000000ll) sleep_ms(1);
        WCHECK(rp_peer_gone(g_ep), "the peer closed but is not seen gone");
        rp_msg q = {.op = OP_ECHO};
        WCHECK(rp_call(g_ep, &q, NULL) == RP_E_GONE, "a call after the peer closed is not 'gone'");
    }
    rp_endpoint_close(g_ep);
    g_ep = NULL;
    ST(&g_start->closed[g_side], 1);
}

static int echo_check(uint32_t len, uint32_t cap, int expect) {
    static _Thread_local uint8_t buf[RP_SLOT_PAYLOAD + 1], got[RP_SLOT_PAYLOAD + 1];
    for (uint32_t i = 0; i < len; i++) buf[i] = (uint8_t)(i * 7 + len);
    rp_msg q = {.op = OP_ECHO, .arg = {1, 2, 3, 4, 5, 6, 7, len}, .data = buf, .len = len};
    rp_msg a = {.data = got, .cap = cap};
    const int r = rp_call(g_ep, &q, &a);
    if (r != expect) {
        WFAIL("echo of %u bytes (cap %u): %s, wanted %s", len, cap, rp_error_name(r), rp_error_name(expect));
        return 0;
    }
    if (r) return 1;
    int ok = a.status == (int)len && a.len == len && a.arg[0] == 2 && a.arg[7] == (uint64_t)len + 1;
    for (uint32_t i = 0; ok && i < len; i++) ok = got[i] == buf[len - 1 - i];
    if (!ok) WFAIL("echo of %u bytes: wrong answer (status %d len %u)", len, a.status, a.len);
    return ok;
}

static int call_status(uint32_t op, uint64_t a0, int *status) {
    t_mark = thread_id() * 2654435761u + 999;
    rp_msg q = {.op = op, .arg = {a0, op == OP_NEST ? t_mark : 0}}, a;
    memset(&a, 0, sizeof a);
    const int r = rp_call(g_ep, &q, &a);
    *status = a.status;
    return r;
}

/* ---- the scenarios (each worker runs its side; the driver checks the exit codes) ---- */

static void w_roundtrip(void) {
    if (g_side == 0) {
        const uint32_t sizes[] = {0, 1, 7, 4096, 65535, RP_SLOT_PAYLOAD};
        for (int k = 0; k < 3; k++)
            for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) echo_check(sizes[i], RP_SLOT_PAYLOAD, RP_OK);
        echo_check(RP_SLOT_PAYLOAD + 1, RP_SLOT_PAYLOAD, RP_E_TOO_BIG);
        echo_check(4096, 100, RP_E_TOO_BIG);   /* an answer over the caller's buffer */
        echo_check(16, RP_SLOT_PAYLOAD, RP_OK);  /* (and the slot still works) */
        int st;
        WCHECK(call_status(999, 0, &st) == RP_OK && st == RP_E_OP, "an unknown op: status %d", st);
        WCHECK(call_status(OP_CHECKED, 5, &st) == RP_OK && st == 1, "a checked op, good args: status %d", st);
        WCHECK(call_status(OP_CHECKED, 500, &st) == RP_OK && st == RP_E_CHECK, "a checked op, bad args: %d", st);
        WCHECK(call_status(OP_NEST, 0, &st) == RP_OK && st == 0, "nest 0: %d", st);
        static uint8_t big[64];
        rp_msg q = {.op = OP_NEST, .data = big, .len = 64}, a;   /* a payload to an op that takes none */
        memset(&a, 0, sizeof a);
        WCHECK(rp_call(g_ep, &q, &a) == RP_OK && a.status == RP_E_CHECK, "a payload over the op's max: %d", a.status);
        rp_thread_end(g_ep);   /* the slot freed and claimed again */
        echo_check(100, RP_SLOT_PAYLOAD, RP_OK);
    } else {
        for (int i = 0; i < 200; i++) echo_check((uint32_t)(i * 331) % 9000, RP_SLOT_PAYLOAD, RP_OK);
    }
    finish(0);
}

static void w_nest(void) {
    for (int k = 0; k < 50; k++) {
        const uint64_t depth = k % 2 ? 4 : 8;
        int st;
        const int r = call_status(OP_NEST, depth, &st);
        if (r || st != (int)depth) {
            WFAIL("nest %d: %s status %d", (int)depth, rp_error_name(r), st);
            break;
        }
    }
    if (g_side == 0) {   /* deeper than RP_MAX_DEPTH: refused at the limit, not a crash */
        int st;
        const int r = call_status(OP_NEST, 40, &st);
        WCHECK(r == RP_OK && st == RP_E_DEPTH, "nest 40: %s status %d", rp_error_name(r), st);
        WCHECK(call_status(OP_NEST, 3, &st) == RP_OK && st == 3, "nest 3 after the refusal: %d", st);
    }
    finish(1);
}

typedef struct { int n, id; } thr_job;
static void thread_job(void *a) {
    thr_job *j = a;
    int seen_slot = -1;
    for (int i = 0; i < j->n && !g_failed; i++) {
        if (i % 50 == 7) {
            int st;
            const int r = call_status(OP_NEST, 2, &st);
            WCHECK(r == RP_OK && st == 2, "thread %d nest: %s %d", j->id, rp_error_name(r), st);
        } else {
            echo_check((uint32_t)((i * 13 + j->id) % 300), RP_SLOT_PAYLOAD, RP_OK);
        }
        const int s = rp_thread_slot(g_ep);
        if (seen_slot >= 0 && s != seen_slot) WFAIL("thread %d moved slots %d -> %d", j->id, seen_slot, s);
        seen_slot = s;
    }
    rp_thread_end(g_ep);
}

static void w_threads(void) {
    const int n = g_side == 0 ? 64 : 8;
    thr th[64];
    thr_job jobs[64];
    for (int i = 0; i < n; i++) jobs[i] = (thr_job){g_side == 0 ? 300 : 300, i}, th[i] = thr_start(thread_job, &jobs[i]);
    for (int i = 0; i < n; i++) thr_join(th[i]);
    finish(0);
}

/* the survivor's call ends with "gone" within `ms`, never hangs */
static void expect_gone(uint32_t op, uint64_t a0, int ms, const char *what) {
    const int64_t t0 = now_ns();
    int st;
    const int r = call_status(op, a0, &st);
    const int64_t took = (now_ns() - t0) / 1000000;
    WCHECK(r == RP_E_GONE, "%s: %s (status %d), wanted 'gone'", what, rp_error_name(r), st);
    WCHECK(took < ms, "%s: took %d ms", what, (int)took);
    WCHECK(rp_call(g_ep, &(rp_msg){.op = OP_ECHO}, NULL) == RP_E_GONE, "%s: a later call is not 'gone'", what);
}

static void w_die_before_read(void) {
    if (g_side == 0) {
        expect_gone(OP_ECHO, 0, 3000, "the peer died before reading the call");
        rp_endpoint_close(g_ep);
    } else {
        sleep_ms(300);
        die_now(5);
    }
}

static void w_die_in_handler(void) {
    if (g_side == 0) expect_gone(OP_EXIT, 3, 3000, "the peer died running the call");
    else sleep_ms(10000);
    rp_endpoint_close(g_ep);
}

static void w_die_in_nest(void) {
    if (g_side == 0) expect_gone(OP_DIE_IN_NEST, 0, 3000, "the peer died while this side ran its call back");
    else sleep_ms(10000);
    rp_endpoint_close(g_ep);
}

static void w_die_after_reply(void) {
    if (g_side == 0) {
        int st;
        WCHECK(call_status(OP_EXIT_LATER, 50, &st) == RP_OK && st == 0, "the call before the death: %d", st);
        sleep_ms(400);
        expect_gone(OP_ECHO, 0, 3000, "the peer died after answering");
    } else {
        sleep_ms(10000);
    }
    rp_endpoint_close(g_ep);
}

/* the game dies while the renderer's thread waits on it; and a twin of the renderer's in a handler sees it */
static void w_game_dies(void) {
    if (g_side == 1) {
        expect_gone(OP_EXIT, 4, 3000, "the game died running the renderer's call");
        rp_endpoint_close(g_ep);
    } else {
        sleep_ms(10000);
    }
}

static void w_twin_in_handler(void) {
    if (g_side == 0) {
        thr_start(exit_after, (void *)(intptr_t)100);
        int st;
        call_status(OP_SLEEP, 500, &st);
        sleep_ms(5000);
    } else {
        const int64_t t0 = now_ns();
        while (!rp_peer_gone(g_ep) && now_ns() - t0 < 3000000000ll) sleep_ms(5);
        WCHECK(rp_peer_gone(g_ep), "the game's death not seen");
        rp_endpoint_close(g_ep);   /* (joins the twin: it must end after its handler, answering nobody) */
    }
}

typedef struct { const char *name; void (*fn)(void); int survivor; } scenario;
static const scenario g_scen[] = {
    {"roundtrip", w_roundtrip, -1},
    {"nest", w_nest, -1},
    {"threads", w_threads, -1},
    {"die_before_read", w_die_before_read, 0},
    {"die_in_handler", w_die_in_handler, 0},
    {"die_in_nest", w_die_in_nest, 0},
    {"die_after_reply", w_die_after_reply, 0},
    {"game_dies", w_game_dies, 1},
    {"twin_in_handler", w_twin_in_handler, 1},
};
#define N_SCEN (int)(sizeof g_scen / sizeof g_scen[0])

static int worker(int scen) {
    const int64_t t0 = now_ns();
    while (!LD(&g_start->ready)) {
        if (now_ns() - t0 > 10000000000ll) return 90;
        sleep_ms(1);
    }
    if (strcmp(g_scen[scen].name, "die_before_read") == 0 && g_side == 1) {   /* never opens an endpoint */
        g_scen[scen].fn();
        return 0;
    }
    const int r = open_ep(0x1234);
    if (r) {
        printf("side %d: open: %s\n", g_side, rp_error_name(r));
        return 91;
    }
    g_scen[scen].fn();
    fflush(stdout);
    return g_failed ? 1 : 0;
}

/* ---- the driver (the builder's part) ---- */

#ifdef _WIN32
typedef HANDLE proc;
#else
typedef pid_t proc;
#endif

typedef struct { void *arena; start_block *start; intptr_t arena_h, start_h; } shm;

static void *map_shared(size_t size, intptr_t *h) {
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, (DWORD)((uint64_t)size >> 32),
                                  (DWORD)size, NULL);
    if (!m) abort();
    *h = (intptr_t)m;
    void *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, size);
#else
    int fd = memfd_create("rp-test", 0);   /* (no CLOEXEC: the workers get it) */
    if (fd < 0 || ftruncate(fd, (off_t)size)) abort();
    *h = fd;
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) p = NULL;
#endif
    if (!p) abort();
    return p;
}

static void *map_from(intptr_t h, size_t size) {
#ifdef _WIN32
    void *p = MapViewOfFile((HANDLE)h, FILE_MAP_ALL_ACCESS, 0, 0, size);
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, (int)h, 0);
    if (p == MAP_FAILED) p = NULL;
#endif
    if (!p) abort();
    return p;
}

static void unmap_shared(void *p, size_t size, intptr_t h) {
#ifdef _WIN32
    (void)size;
    UnmapViewOfFile(p);
    CloseHandle((HANDLE)h);
#else
    munmap(p, size);
    close((int)h);
#endif
}

static shm shm_new(void) {
    shm s;
    s.arena = map_shared(rp_arena_size(), &s.arena_h);
    s.start = map_shared(sizeof(start_block), &s.start_h);
    rp_arena_init(s.arena, rp_arena_size());
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    for (int side = 0; side < 2; side++) {
        for (uint32_t i = 0; i < RP_SLOTS; i++) s.start->wake.slot_ev[side][i] = CreateEventW(&sa, FALSE, FALSE, NULL);
        s.start->wake.door_ev[side] = CreateEventW(&sa, FALSE, FALSE, NULL);
    }
#endif
    return s;
}

static void shm_free(shm *s) {
#ifdef _WIN32
    for (int side = 0; side < 2; side++) {
        for (uint32_t i = 0; i < RP_SLOTS; i++) CloseHandle(s->start->wake.slot_ev[side][i]);
        CloseHandle(s->start->wake.door_ev[side]);
    }
#endif
    unmap_shared(s->arena, rp_arena_size(), s->arena_h);
    unmap_shared(s->start, sizeof(start_block), s->start_h);
}

#ifndef _WIN32
static char g_self[4096];
#endif

static proc spawn_worker(int scen, int side, const shm *s) {
#ifdef _WIN32
    wchar_t self[4096], cmd[8192];
    GetModuleFileNameW(NULL, self, 4096);
    swprintf(cmd, 8192, L"\"%ls\" worker %d %d %llu %llu", self, scen, side, (unsigned long long)s->arena_h,
             (unsigned long long)s->start_h);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(self, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) abort();
    CloseHandle(pi.hThread);   /* (resumed by the driver once the start block is filled: see resume_all) */
    s->start->pid[side] = (int64_t)pi.dwProcessId;
    return pi.hProcess;
#else
    const pid_t pid = fork();
    if (pid == 0) {
        char a[5][32];
        snprintf(a[0], 32, "%d", scen), snprintf(a[1], 32, "%d", side);
        snprintf(a[2], 32, "%lld", (long long)s->arena_h), snprintf(a[3], 32, "%lld", (long long)s->start_h);
        execl(g_self, g_self, "worker", a[0], a[1], a[2], a[3], (char *)NULL);
        _exit(127);
    }
    s->start->pid[side] = pid;
    return pid;
#endif
}

#ifdef _WIN32
static void resume_all(proc p) {
    /* every thread of the (suspended) process: just its first */
    typedef LONG(NTAPI * resume_fn)(HANDLE);
    static resume_fn nt_resume;
    if (!nt_resume) nt_resume = (resume_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtResumeProcess");
    nt_resume(p);
}
#endif

/* -1 still running, else the exit code */
static int proc_poll(proc p) {
#ifdef _WIN32
    DWORD code;
    if (WaitForSingleObject(p, 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(p, &code)) return -1;
    return (int)code;
#else
    int status;
    if (waitpid(p, &status, WNOHANG) != p) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

static void proc_kill(proc p) {
#ifdef _WIN32
    TerminateProcess(p, 99);
    WaitForSingleObject(p, INFINITE);
    CloseHandle(p);
#else
    kill(p, SIGKILL);
    waitpid(p, NULL, 0);
#endif
}

static void proc_close(proc p) {
#ifdef _WIN32
    CloseHandle(p);
#else
    (void)p;
#endif
}

static int run_scenario(int scen, int builder_marks) {
    shm s = shm_new();
    s.start->builder_marks = (uint32_t)builder_marks;
    proc p[2];
    for (int side = 0; side < 2; side++) p[side] = spawn_worker(scen, side, &s);
#ifdef _WIN32
    for (int side = 0; side < 2; side++) {
        HANDLE dup = NULL;
        if (!builder_marks)
            DuplicateHandle(GetCurrentProcess(), p[side ^ 1], p[side], &dup, SYNCHRONIZE, FALSE, 0);
        s.start->peer_handle[side] = (uint64_t)(uintptr_t)dup;
    }
    ST(&s.start->ready, 1);
    resume_all(p[0]), resume_all(p[1]);
#else
    ST(&s.start->ready, 1);
#endif
    int code[2] = {-1, -1};
    const int64_t t0 = now_ns();
    int hung = 0;
    while (code[0] < 0 || code[1] < 0) {
        for (int side = 0; side < 2; side++) {
            if (code[side] >= 0) continue;
            code[side] = proc_poll(p[side]);
            if (code[side] >= 0) {
                if (builder_marks) rp_arena_mark_gone(s.arena, side, &s.start->wake);
                proc_close(p[side]);
            }
        }
        const int surv = g_scen[scen].survivor;
        /* the dead side is never waited for past the survivor */
        if (surv >= 0 && code[surv] >= 0 && code[surv ^ 1] < 0) {
            proc_kill(p[surv ^ 1]);
            code[surv ^ 1] = 0;
        }
        if (now_ns() - t0 > 30000000000ll) {
            hung = 1;
            for (int side = 0; side < 2; side++)
                if (code[side] < 0) proc_kill(p[side]), code[side] = 124;
            break;
        }
        sleep_ms(1);
    }
    const int surv = g_scen[scen].survivor;
    int ok = !hung;
    for (int side = 0; side < 2; side++)
        if ((surv < 0 || surv == side) && code[side] != 0) ok = 0;
    printf("%s %s (%s) %d ms%s [exit %d %d]\n", ok ? "ok" : "FAIL", g_scen[scen].name,
           builder_marks ? "the builder marks the dead gone" : "the peer process handle", (int)((now_ns() - t0) / 1000000),
           hung ? " HUNG" : "", code[0], code[1]);
    fflush(stdout);
    shm_free(&s);
    return ok;
}

/* ---- one process: the layout checks, the hostile peer, the fuzzer ---- */

typedef struct {
    void *arena;
    rp_endpoint *ep;   /* the victim, side 0 */
    rp_header *h;
    rp_slot *slots;
    uint8_t *payload;
    rp_wake wake;
    intptr_t arena_h;
} local;

static int g_local_checks, g_local_failed;
#define LCHECK(name, cond) do { g_local_checks++; \
                                if (!(cond)) { printf("FAIL %s\n", name); g_local_failed = 1; } \
                                else { printf("ok %s\n", name); } \
                                fflush(stdout); } while (0)

static int64_t g_max_level_seen;
static _Thread_local int t_handler_depth;
static int vic_nest(void *u, const rp_msg *in, rp_msg *out) {   /* calls back, always: the peer decides the depth */
    (void)u, (void)in, (void)out;
    t_handler_depth++;
    if (t_handler_depth > __atomic_load_n(&g_max_level_seen, __ATOMIC_RELAXED))
        __atomic_store_n(&g_max_level_seen, t_handler_depth, __ATOMIC_RELAXED);
    rp_msg q = {.op = OP_NEST};
    const int r = rp_call(g_ep, &q, NULL);
    t_handler_depth--;
    return r;
}
static uint32_t g_vic_calls;
static int vic_echo(void *u, const rp_msg *in, rp_msg *out) {
    __atomic_fetch_add(&g_vic_calls, 1, __ATOMIC_RELAXED);
    if (in->len > RP_SLOT_PAYLOAD || in->cap != RP_SLOT_PAYLOAD || (in->len && !in->data)) abort();
    return op_echo(u, in, out);
}
static int vic_checked(void *u, const rp_msg *in, rp_msg *out) {
    (void)u, (void)out;
    if (in->arg[0] >= 100) abort();   /* the check let a refused call through */
    return 1;
}

static const rp_op g_vic_ops[N_OPS] = {
    [OP_ECHO] = {vic_echo, NULL, 4096},
    [OP_NEST] = {vic_nest, NULL, 0},
    [OP_CHECKED] = {vic_checked, check_small, 0},
    [OP_HASH_TWICE] = {op_hash_twice, NULL, RP_SLOT_PAYLOAD},
};

static local local_new(void) {
    local l;
    memset(&l, 0, sizeof l);
    l.arena = map_shared(rp_arena_size(), &l.arena_h);
    rp_arena_init(l.arena, rp_arena_size());
    l.h = l.arena;
    l.slots = (rp_slot *)((uint8_t *)l.arena + RP_SLOTS_OFF);
    l.payload = (uint8_t *)l.arena + RP_PAYLOAD_OFF;
#ifdef _WIN32
    for (int side = 0; side < 2; side++) {
        for (uint32_t i = 0; i < RP_SLOTS; i++) l.wake.slot_ev[side][i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        l.wake.door_ev[side] = CreateEventW(NULL, FALSE, FALSE, NULL);
    }
#endif
    return l;
}

static int local_open(local *l, int64_t spin) {
    rp_config c;
    memset(&c, 0, sizeof c);
    c.arena = l->arena;
    c.size = rp_arena_size();
    c.side = 0;
    c.ops = g_vic_ops;
    c.n_ops = N_OPS;
    c.spin_ns = spin;
    c.peer = (intptr_t)-1;
#ifdef _WIN32
    c.peer = 0;
#endif
    c.wake = &l->wake;
    const int r = rp_endpoint_open(&c, &l->ep);
    g_ep = l->ep;
    return r;
}

static void local_free(local *l) {
    if (l->ep) {
        rp_arena_mark_gone(l->arena, 1, &l->wake);
        rp_endpoint_close(l->ep);
    }
#ifdef _WIN32
    for (int side = 0; side < 2; side++) {
        for (uint32_t i = 0; i < RP_SLOTS; i++) CloseHandle(l->wake.slot_ev[side][i]);
        CloseHandle(l->wake.door_ev[side]);
    }
#endif
    unmap_shared(l->arena, rp_arena_size(), l->arena_h);
    g_ep = NULL;
}

/* the hostile side 1, by hand: wake side 0 on a slot / its listener */
static void h_wake(local *l, uint32_t slot) {
#ifdef _WIN32
    SetEvent(slot < RP_SLOTS ? l->wake.slot_ev[0][slot] : l->wake.door_ev[0]);
#else
    syscall(SYS_futex, slot < RP_SLOTS ? &l->slots[slot].state : &l->h->door[0], 1 /* FUTEX_WAKE */, 1 << 30, NULL,
            NULL, 0);
#endif
}

static void h_post(local *l, uint32_t slot, uint32_t dir, uint32_t kind) {
    const uint32_t cur = LD(&l->slots[slot].state);
    ST(&l->slots[slot].state, RP_STATE((cur >> RP_SEQ_SHIFT) + 1, dir, kind));
    h_wake(l, slot);
}

static void h_claim(local *l, uint32_t slot) {
    const uint32_t o = LD(&l->slots[slot].owner);
    ST(&l->slots[slot].owner, RP_OWNER((o >> 2) + 1, 1));
    __atomic_fetch_add(&l->h->door[0], 1, __ATOMIC_SEQ_CST);
    h_wake(l, RP_SLOTS);
}

static void h_msg(local *l, uint32_t slot, uint32_t op, uint64_t a0, uint32_t off, uint32_t len) {
    rp_slot *s = &l->slots[slot];
    ST(&s->op, op);
    ST(&s->arg[0], a0);
    ST(&s->off, off);
    ST(&s->len, len);
}

/* wait for side 0 to answer on the slot (state for side 1, kind DONE); 0 on a timeout */
static int h_await(local *l, uint32_t slot, int ms) {
    const int64_t t0 = now_ns();
    while (now_ns() - t0 < (int64_t)ms * 1000000) {
        const uint32_t st = LD(&l->slots[slot].state);
        if (RP_STATE_DIR(st) == 1 && RP_STATE_KIND(st) != RP_K_IDLE) return (int)RP_STATE_KIND(st);
        sleep_ms(0);
    }
    return 0;
}

static int victim_broken(local *l) { return rp_peer_gone(l->ep) && !LD(&l->h->gone[1]); }

typedef struct { local *l; int r; int done; } bg_call;
static void bg_call_fn(void *a) {
    bg_call *b = a;
    static _Thread_local uint8_t buf[256];
    rp_msg q = {.op = OP_ECHO}, rep = {.data = buf, .cap = sizeof buf};
    b->r = rp_call(b->l->ep, &q, &rep);
    ST(&b->done, 1);
    rp_thread_end(b->l->ep);
}

typedef struct { local *l; uint32_t slot; int stop; } scribbler;
static void scribble_fn(void *a) {
    scribbler *s = a;
    uint8_t *p = s->l->payload + (size_t)s->slot * RP_SLOT_PAYLOAD;
    for (uint32_t n = 0; !LD(&s->stop); n++) p[n % 4096] = (uint8_t)(n * 31);
}

static void hostile_cases(void) {
    /* the layout */
    {
        local l = local_new();
        LCHECK("layout: a good arena opens", local_open(&l, 0) == RP_OK);
        local_free(&l);
        l = local_new();
        l.h->layout_hash ^= 1;
        LCHECK("layout: a wrong layout hash is refused", local_open(&l, 0) == RP_E_LAYOUT && !l.ep);
        local_free(&l);
        l = local_new();
        l.h->magic = 0;
        LCHECK("layout: no magic is refused", local_open(&l, 0) == RP_E_LAYOUT);
        local_free(&l);
        l = local_new();
        l.h->size = 1;
        LCHECK("layout: a wrong size is refused", local_open(&l, 0) == RP_E_LAYOUT);
        local_free(&l);
        l = local_new();
        l.h->calls_hash[1] = 77;
        rp_config c;
        memset(&c, 0, sizeof c);
        c.arena = l.arena, c.size = rp_arena_size(), c.side = 0, c.calls_hash = 78, c.peer = (intptr_t)-1;
#ifdef _WIN32
        c.peer = 0;
#endif
        c.wake = &l.wake;
        LCHECK("layout: the peer's call table differs: refused, and this side marked gone",
               rp_endpoint_open(&c, &l.ep) == RP_E_LAYOUT && LD(&l.h->gone[0]) == 1);
        local_free(&l);
    }
    /* calls the victim refuses but answers */
    {
        local l = local_new();
        local_open(&l, 0);
        h_claim(&l, 5);
        h_msg(&l, 5, 12345, 0, 0, 0);
        h_post(&l, 5, 0, RP_K_CALL);
        LCHECK("hostile: an op past the table answered 'no such op'",
               h_await(&l, 5, 2000) == RP_K_DONE && (int)LD(&l.slots[5].status) == RP_E_OP);
        h_msg(&l, 5, OP_CHECKED, 1000, 0, 0);
        h_post(&l, 5, 0, RP_K_CALL);
        LCHECK("hostile: arguments the op's check refuses answered 'refused', its handler not run",
               h_await(&l, 5, 2000) == RP_K_DONE && (int)LD(&l.slots[5].status) == RP_E_CHECK);
        h_msg(&l, 5, OP_ECHO, 0, 0, 4097);
        h_post(&l, 5, 0, RP_K_CALL);
        LCHECK("hostile: a payload over the op's max answered 'refused'",
               h_await(&l, 5, 2000) == RP_K_DONE && (int)LD(&l.slots[5].status) == RP_E_CHECK);
        h_msg(&l, 5, OP_ECHO, 0, RP_SLOT_PAYLOAD - 10, 10);
        memcpy(l.payload + 5 * RP_SLOT_PAYLOAD + RP_SLOT_PAYLOAD - 10, "0123456789", 10);
        h_post(&l, 5, 0, RP_K_CALL);
        LCHECK("hostile: a payload at the slot's very end is taken",
               h_await(&l, 5, 2000) == RP_K_DONE && (int)LD(&l.slots[5].status) == 10 &&
               memcmp(l.payload + 5 * RP_SLOT_PAYLOAD, "9876543210", 10) == 0);
        /* the payload scribbled while the handler runs: the handler's copy holds still */
        scribbler sc = {&l, 5, 0};
        thr t = thr_start(scribble_fn, &sc);
        h_msg(&l, 5, OP_HASH_TWICE, 0, 0, 4096);
        h_post(&l, 5, 0, RP_K_CALL);
        const int k = h_await(&l, 5, 3000);
        ST(&sc.stop, 1);
        thr_join(t);
        LCHECK("hostile: the payload changed under the handler: its copy did not",
               k == RP_K_DONE && (int)LD(&l.slots[5].status) == 1);
        /* nesting as deep as the peer likes: refused at RP_MAX_DEPTH */
        g_max_level_seen = 0;
        h_msg(&l, 5, OP_NEST, 0, 0, 0);
        h_post(&l, 5, 0, RP_K_CALL);
        int depth_ok = 0;
        for (int n = 0; n < 200; n++) {
            const int kind = h_await(&l, 5, 2000);
            if (kind == RP_K_CALL) {   /* the victim called back: call it again, deeper */
                h_msg(&l, 5, OP_NEST, 0, 0, 0);
                h_post(&l, 5, 0, RP_K_CALL);
                continue;
            }
            if (kind == RP_K_DONE) {   /* the victim refused the deepest call */
                depth_ok = (int)LD(&l.slots[5].status) == RP_E_DEPTH;
                break;
            }
            break;
        }
        LCHECK("hostile: nesting without end stops at RP_MAX_DEPTH, no crash",
               depth_ok && LD(&g_max_level_seen) <= RP_MAX_DEPTH && !victim_broken(&l));
        local_free(&l);
    }
    /* contents that break the protocol: the victim stops trusting the peer, never reads out of bounds */
    struct { const char *name; uint32_t kind; uint32_t off, len; } bad[] = {
        {"hostile: a payload length over the slot breaks the protocol", RP_K_CALL, 0, RP_SLOT_PAYLOAD + 1},
        {"hostile: an offset that wraps with its length breaks the protocol", RP_K_CALL, 0xfffffff0u, 0x20},
        {"hostile: an offset past the slot's end breaks the protocol", RP_K_CALL, RP_SLOT_PAYLOAD - 100, 1000},
        {"hostile: an unknown kind breaks the protocol", 6, 0, 0},
        {"hostile: an answer to a twin that called nothing breaks the protocol", RP_K_DONE, 0, 0},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        local l = local_new();
        local_open(&l, 0);
        g_vic_calls = 0;
        h_claim(&l, 9);
        h_msg(&l, 9, OP_ECHO, 0, bad[i].off, bad[i].len);
        h_post(&l, 9, 0, bad[i].kind);
        const int64_t t0 = now_ns();
        while (!victim_broken(&l) && now_ns() - t0 < 2000000000ll) sleep_ms(1);
        LCHECK(bad[i].name, victim_broken(&l) && g_vic_calls == 0 &&
                            rp_call(l.ep, &(rp_msg){.op = OP_ECHO}, NULL) == RP_E_GONE);
        local_free(&l);
    }
    /* answers to the victim's own calls */
    {
        local l = local_new();
        local_open(&l, 0);
        bg_call b = {&l, 99, 0};
        thr t = thr_start(bg_call_fn, &b);
        int slot = -1;
        for (int n = 0; n < 2000 && slot < 0; n++) {
            for (uint32_t i = 0; i < RP_SLOTS; i++)
                if (RP_OWNER_SIDE(LD(&l.slots[i].owner)) == 0) slot = (int)i;
            sleep_ms(1);
        }
        uint32_t st = 0;
        for (int n = 0; slot >= 0 && n < 2000; n++) {
            st = LD(&l.slots[slot].state);
            if (RP_STATE_DIR(st) == 1 && RP_STATE_KIND(st) == RP_K_CALL) break;
            sleep_ms(1);
        }
        h_msg(&l, (uint32_t)slot, OP_ECHO, 0, 0, 1000);   /* the caller's buffer is 256 */
        h_post(&l, (uint32_t)slot, 0, RP_K_DONE);
        for (int n = 0; n < 3000 && !LD(&b.done); n++) sleep_ms(1);
        thr_join(t);
        LCHECK("hostile: an answer over the caller's buffer: 'too big', not copied", b.r == RP_E_TOO_BIG &&
                                                                                       !victim_broken(&l));
        local_free(&l);

        l = local_new();
        local_open(&l, 0);
        b = (bg_call){&l, 99, 0};
        t = thr_start(bg_call_fn, &b);
        slot = -1;
        for (int n = 0; n < 2000 && slot < 0; n++) {
            for (uint32_t i = 0; i < RP_SLOTS; i++)
                if (RP_OWNER_SIDE(LD(&l.slots[i].owner)) == 0) slot = (int)i;
            sleep_ms(1);
        }
        sleep_ms(20);
        ST(&l.slots[slot].owner, RP_OWNER(500, 1));   /* the peer takes the victim's slot */
        h_wake(&l, (uint32_t)slot);
        for (int n = 0; n < 3000 && !LD(&b.done); n++) sleep_ms(1);
        thr_join(t);
        LCHECK("hostile: the peer takes the caller's slot: the call fails, no hang",
               b.r == RP_E_PROTO && victim_broken(&l));
        local_free(&l);

        l = local_new();
        local_open(&l, 0);
        b = (bg_call){&l, 99, 0};
        t = thr_start(bg_call_fn, &b);
        sleep_ms(50);
        rp_arena_mark_gone(l.arena, 1, &l.wake);
        for (int n = 0; n < 3000 && !LD(&b.done); n++) sleep_ms(1);
        thr_join(t);
        LCHECK("death: the builder marks the peer gone: a waiting call ends 'gone'", b.r == RP_E_GONE);
        local_free(&l);
    }
}

static uint64_t g_rng;
static uint64_t rnd(void) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return g_rng;
}
static uint32_t rnd_len(void) {
    static const uint32_t edge[] = {0, 1, 255, 256, 4095, 4096, 4097, RP_SLOT_PAYLOAD - 1, RP_SLOT_PAYLOAD,
                                    RP_SLOT_PAYLOAD + 1, 0x7fffffffu, 0x80000000u, 0xffffffffu};
    return rnd() % 3 ? edge[rnd() % (sizeof edge / sizeof edge[0])] : (uint32_t)rnd();
}

/* random slot contents, kinds, owners and timing against one endpoint; the victim also calls out */
static int fuzz(int iters, uint64_t seed) {
    g_rng = seed ? seed : 0x9e3779b97f4a7c15ull;
    int answered = 0, broke = 0;
    for (int it = 0; it < iters; it++) {
        local l = local_new();
        if (local_open(&l, rnd() % 2 ? 0 : 2000)) return 1;
        bg_call b = {&l, 99, 0};
        thr t = 0;
        const int out_call = rnd() % 3 == 0;
        if (out_call) t = thr_start(bg_call_fn, &b);
        const uint32_t slot = (uint32_t)(rnd() % 4);
        h_claim(&l, slot);
        const int steps = 1 + (int)(rnd() % 8);
        for (int s = 0; s < steps; s++) {
            const uint32_t sl = rnd() % 8 ? slot : (uint32_t)(rnd() % RP_SLOTS);
            rp_slot *p = &l.slots[sl];
            ST(&p->op, rnd() % 4 ? (uint32_t)(rnd() % (N_OPS + 2)) : (uint32_t)rnd());
            for (int a = 0; a < RP_ARGS; a++) ST(&p->arg[a], rnd() % 2 ? rnd() % 200 : rnd());
            ST(&p->off, rnd() % 2 ? 0 : rnd_len());
            ST(&p->len, rnd_len());
            ST(&p->status, (int32_t)rnd());
            for (int b2 = 0; b2 < 64; b2++) l.payload[(size_t)sl * RP_SLOT_PAYLOAD + rnd() % RP_SLOT_PAYLOAD] = (uint8_t)rnd();
            if (rnd() % 10 == 0) ST(&p->owner, (uint32_t)rnd());
            if (rnd() % 12 == 0) ST(&l.h->door[0], (uint32_t)rnd());
            const uint32_t kind = rnd() % 5 ? (rnd() % 2 ? RP_K_CALL : RP_K_DONE) : (uint32_t)(rnd() % 8);
            const uint32_t dir = rnd() % 6 ? 0 : 1;
            if (rnd() % 7 == 0) ST(&p->state, (uint32_t)rnd());
            else h_post(&l, sl, dir, kind);
            h_wake(&l, RP_SLOTS);
            const int k = h_await(&l, sl, 2);
            if (k == RP_K_DONE) answered++;
        }
        if (victim_broken(&l)) broke++;
        rp_arena_mark_gone(l.arena, 1, &l.wake);
        if (out_call) {
            for (int n = 0; n < 3000 && !LD(&b.done); n++) sleep_ms(1);
            if (!LD(&b.done)) {
                printf("FAIL fuzz: iteration %d: the victim's own call never ended after the peer was gone\n", it);
                return 1;
            }
            thr_join(t);
        }
        local_free(&l);
    }
    printf("ok fuzz: %d iterations, seed %llu: %d answers, %d times the protocol broken, no crash, no hang\n", iters,
           (unsigned long long)seed, answered, broke);
    return 0;
}

/* ---- round trips ---- */

static int cmp64(const void *a, const void *b) {
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

static int bench_worker(int calls, int gap_us) {
    if (g_side == 1) {
        while (!LD(&g_start->done[0])) sleep_ms(5);
        rp_endpoint_close(g_ep);
        return 0;
    }
    int64_t *d = malloc(sizeof *d * (size_t)calls);
    for (int i = -200; i < calls; i++) {
        if (gap_us) {
            const int64_t t = now_ns();
            while (now_ns() - t < gap_us * 1000ll) {}
        }
        const int64_t t0 = now_ns();
        rp_msg q = {.op = OP_ECHO, .arg = {1}};
        if (rp_call(g_ep, &q, NULL)) {
            printf("bench: call failed\n");
            return 1;
        }
        if (i >= 0) d[i] = now_ns() - t0;
    }
    qsort(d, (size_t)calls, sizeof *d, cmp64);
    printf("round trip, %-18s gap %4d us: median %7.2f us  p90 %7.2f  p99 %8.2f  max %9.2f\n",
           g_start->spin_off == 1 ? "no spin" : g_start->spin_off == 2 ? "spin, hot twins 1 ms" : "spin (default)", gap_us, d[calls / 2] / 1e3, d[calls * 9 / 10] / 1e3,
           d[calls * 99 / 100] / 1e3, d[calls - 1] / 1e3);
    fflush(stdout);
    free(d);
    ST(&g_start->done[0], 1);
    sleep_ms(50);
    rp_endpoint_close(g_ep);
    return 0;
}

static int bench(int calls) {
    const int gaps[] = {0, 200, 2000};
    for (int spin_off = 0; spin_off < 3; spin_off++)
        for (int g = 0; g < 3; g++) {
            shm s = shm_new();
            s.start->spin_off = (uint32_t)spin_off;
            s.start->builder_marks = 1;
            const int c = gaps[g] >= 2000 ? calls / 10 : calls;
            proc p[2];
            for (int side = 0; side < 2; side++) p[side] = spawn_worker(-1000 - (c * 10 + g), side, &s);
            ST(&s.start->ready, 1);
#ifdef _WIN32
            resume_all(p[0]), resume_all(p[1]);
#endif
            for (int side = 0; side < 2; side++) {
                int code;
                const int64_t t0 = now_ns();
                while ((code = proc_poll(p[side])) < 0 && now_ns() - t0 < 60000000000ll) sleep_ms(2);
                if (code < 0) proc_kill(p[side]);
                else proc_close(p[side]);
            }
            shm_free(&s);
        }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifndef _WIN32
    ssize_t n = readlink("/proc/self/exe", g_self, sizeof g_self - 1);
    if (n <= 0) return 2;
    g_self[n] = 0;
#endif
    const char *mode = argc > 1 ? argv[1] : "all";
    if (strcmp(mode, "worker") == 0 && argc >= 6) {
        const int scen = atoi(argv[2]);
        g_side = atoi(argv[3]);
        g_arena = map_from((intptr_t)strtoll(argv[4], NULL, 10), rp_arena_size());
        g_start = map_from((intptr_t)strtoll(argv[5], NULL, 10), sizeof(start_block));
        if (scen <= -1000) {   /* the bench: -1000 - (calls * 10 + gap index) */
            const int code = -1000 - scen, gaps[] = {0, 200, 2000};
            const int64_t t0 = now_ns();
            while (!LD(&g_start->ready) && now_ns() - t0 < 10000000000ll) sleep_ms(1);
            if (open_ep(0)) return 91;
            return bench_worker(code / 10, gaps[code % 10]);
        }
        if (scen < 0 || scen >= N_SCEN) return 2;
        return worker(scen);
    }
    if (strcmp(mode, "bench") == 0) return bench(argc > 2 ? atoi(argv[2]) : 20000);
    if (strcmp(mode, "fuzz") == 0)
        return fuzz(argc > 2 ? atoi(argv[2]) : 1000, argc > 3 ? strtoull(argv[3], NULL, 10) : 1);
    if (strcmp(mode, "hostile") == 0) {
        hostile_cases();
        printf("checks %d\n", g_local_checks);
        return g_local_failed;
    }
    int all = strcmp(mode, "all") == 0, failed = 0, checks = 0, found = all;
    for (int i = 0; i < N_SCEN; i++) {
        if (!all && strcmp(mode, g_scen[i].name)) continue;
        found = 1;
        for (int marks = 0; marks < 2; marks++) {
            if (g_scen[i].survivor < 0 && marks) continue;   /* (no death: once is enough) */
            checks++;
            if (!run_scenario(i, marks)) failed = 1;
        }
    }
    if (all) {
        hostile_cases();
        checks += g_local_checks;
        failed |= g_local_failed;
    }
    if (!found) {
        fprintf(stderr, "no scenario %s\n", mode);
        return 2;
    }
    printf("checks %d\n", checks);
    return failed;
}
