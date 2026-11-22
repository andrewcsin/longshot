/* The default display's vsync event table (host/nn_vi.c, GetDisplayVsyncEvent), cut out of the source by
   tests/test_vsync_events.py and built with `cut.c` beside it: vsync_events, nvsync and vsync_thread as the file declares
   them, and the HLE itself. No display, no ticker and no game: CreateThread here counts the ticker starts and holds its
   caller inside itself, which is where the first caller is when a second one looks at vsync_thread.

   Three cases: two callers at once (each must see the other's start, one ticker), the table filled (the 9th registration
   must come back a Result, not 0 with an event nothing ever signals), and a ticker that cannot start (CreateThread returns
   NULL: the event must not stay registered without a ticker). pthreads: the check is Linux's. */
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- host/nn_vi.c's surroundings of the cut ---- */
typedef int32_t LONG;   /* (Windows' 32 bits, not the host's long) */
typedef void *HANDLE;
typedef uint32_t DWORD;
#define WINAPI
typedef struct { uint64_t x[8]; } Ctx;   /* (the HLE's arguments: x[0] is the SystemEvent key, then the result) */
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define HLE(sym) static void hle_##sym(Ctx *c)
#if defined(__GNUC__)
#define UNUSED __attribute__((unused))
#else
#define UNUSED
#endif
/* (host/posix/windows.h): an SRW lock is a POSIX rwlock, zero-initialised is valid */
typedef pthread_rwlock_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
static void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_wrlock(l); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_unlock(l); }
static LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedDecrement(volatile LONG *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static DWORD WINAPI vsync_main(void *p) { (void)p; return 0; }   /* (never started: CreateThread below only counts) */
static void hos_system_event_init(uint64_t key, int autoclear) { (void)key; (void)autoclear; }
static UNUSED void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("log: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ---- the ticker's start: counted, and held inside until the test lets go ---- */
static pthread_mutex_t start_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t start_cv = PTHREAD_COND_INITIALIZER;
static int starts, released, create_fails;
static HANDLE CreateThread(void *attr, size_t stack, DWORD(WINAPI *fn)(void *), void *arg, DWORD flags, DWORD *id) {
    (void)attr, (void)stack, (void)fn, (void)arg, (void)flags, (void)id;
    pthread_mutex_lock(&start_mu);
    starts++;
    pthread_cond_broadcast(&start_cv);
    if (create_fails) {   /* (the host's thread limit or memory: no ticker) */
        pthread_mutex_unlock(&start_mu);
        return NULL;
    }
    while (!released) pthread_cond_wait(&start_cv, &start_mu);   /* (where the first caller waits: vsync_thread unset) */
    pthread_mutex_unlock(&start_mu);
    return (HANDLE)&starts;
}
static int wait_starts(int n, int ms) {   /* 1 when n callers have reached CreateThread within ms */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    ts.tv_sec += ms / 1000 + ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&start_mu);
    while (starts < n && pthread_cond_timedwait(&start_cv, &start_mu, &ts) == 0) {}
    const int got = starts >= n;
    pthread_mutex_unlock(&start_mu);
    return got;
}
static void starts_reset(void) {
    pthread_mutex_lock(&start_mu);
    starts = 0, released = 0, create_fails = 0;
    pthread_mutex_unlock(&start_mu);
}
static void starts_release(void) {
    pthread_mutex_lock(&start_mu);
    released = 1;
    pthread_cond_broadcast(&start_cv);
    pthread_mutex_unlock(&start_mu);
}

#include "cut.c"   /* vsync_events, nvsync, vsync_thread, hle_...GetDisplayVsyncEvent, get_vsync_event */

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct { uint64_t event, result; } Call;
static void *call_vsync(void *p) {
    Call *c = p;
    c->result = get_vsync_event(c->event);
    return NULL;
}
static void table_reset(void) {   /* (as at boot: no event, no ticker) */
    nvsync = 0;
    vsync_thread = NULL;
    memset(vsync_events, 0, sizeof vsync_events);
}

/* two callers at once: the second must find the first's start (or wait for it), not start a ticker of its own */
static void second_caller(void) {
    table_reset();
    starts_reset();
    Call a = {0x1001, 0}, b = {0x1002, 0};
    pthread_t ta, tb;
    CHECK(pthread_create(&ta, NULL, call_vsync, &a) == 0);
    CHECK(wait_starts(1, 5000));   /* (the first caller is inside CreateThread, vsync_thread still unset) */
    CHECK(pthread_create(&tb, NULL, call_vsync, &b) == 0);
    /* (the second reaches CreateThread only when the start is outside the lock: 200 ms, which is long for one call and
       short for a lock held by a thread the test itself keeps inside CreateThread) */
    const int doubled = wait_starts(2, 200);
    starts_release();
    CHECK(pthread_join(ta, NULL) == 0 && pthread_join(tb, NULL) == 0);
    printf("two callers at once: %d ticker start%s, %d event%s registered\n", starts, starts == 1 ? "" : "s", (int)nvsync,
           nvsync == 1 ? "" : "s");
    CHECK(!doubled);   /* (main: the second started a second ticker: every event signaled twice a period) */
    CHECK(starts == 1);
    CHECK(nvsync == 2);   /* (both events registered, in the order they came) */
    CHECK(vsync_events[0] == a.event && vsync_events[1] == b.event);
    CHECK(a.result == 0 && b.result == 0);
}

/* the table filled: the 9th registration must be a Result, and must leave the table whole */
static void full_table(void) {
    table_reset();
    starts_reset();
    starts_release();   /* (the ticker the first registration starts returns at once) */
    const int n = (int)(sizeof vsync_events / sizeof vsync_events[0]);
    for (int i = 0; i < n; i++) CHECK(get_vsync_event(0x2000 + (uint64_t)i) == 0);
    CHECK(nvsync == n);
    CHECK(starts == 1);
    const uint64_t ninth = get_vsync_event(0x3000);
    printf("the table of %d, a %dth event: result %#llx\n", n, n + 1, (unsigned long long)ninth);
    CHECK(ninth == 0x2C01);   /* os::ResultOutOfResource (main: 0, and the event was never signaled) */
    CHECK(nvsync == n);       /* (nothing written past the table) */
    CHECK(vsync_events[0] == 0x2000 && vsync_events[n - 1] == 0x2000 + (uint64_t)(n - 1));
    CHECK(starts == 1);       /* (a full table never starts a ticker of its own) */
}

/* CreateThread returns NULL: the registration must be taken back, the result a failure, no waiter left registered */
static void ticker_failure(void) {
    table_reset();
    starts_reset();
    create_fails = 1;
    const uint64_t result = get_vsync_event(0x4000);
    printf("a ticker that cannot start: result %#llx, %d event%s registered\n", (unsigned long long)result, (int)nvsync,
           nvsync == 1 ? "" : "s");
    CHECK(result == 0x2C01);   /* (main: 0, and the event stayed registered with no ticker) */
    CHECK(nvsync == 0);
    CHECK(vsync_events[0] == 0);
    CHECK(vsync_thread == NULL);
    CHECK(starts == 1);
    create_fails = 0;
}

int main(void) {
    second_caller();
    full_table();
    ticker_failure();
    puts("PASS");
    return 0;
}
