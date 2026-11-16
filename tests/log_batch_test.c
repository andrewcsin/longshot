/* The host's log writer (host/hos_thread.c's queue, log_main and log_flush, on Windows and on Linux through host/posix's
   shims) extracted unmodified, with the CRT stream calls as spies: what goes out, in how many writes, and when. Real
   threads, SRW locks and condition variables. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SRWLOCK spy_lock = SRWLOCK_INIT;
static char out[1 << 20];
static size_t out_len;
static volatile LONG writes;
static DWORD sink_ms;   /* (the "slow" case: each write takes this long, as a disk that is busy would) */

static void spy_append(const void *p, size_t n) {
    AcquireSRWLockExclusive(&spy_lock);
    if (out_len + n <= sizeof out) memcpy(out + out_len, p, n), out_len += n;
    ReleaseSRWLockExclusive(&spy_lock);
    InterlockedIncrement(&writes);
    if (sink_ms) Sleep(sink_ms);
}
__attribute__((unused)) static int spy_fputs(const char *s, FILE *f) {
    (void)f;
    spy_append(s, strlen(s));
    return 0;
}
__attribute__((unused)) static size_t spy_fwrite(const void *p, size_t size, size_t n, FILE *f) {
    (void)f;
    spy_append(p, size * n);
    return n;
}
__attribute__((unused)) static int spy_fflush(FILE *f) {
    (void)f;
    return 0;
}
static size_t out_size(void) {
    AcquireSRWLockExclusive(&spy_lock);
    const size_t n = out_len;
    ReleaseSRWLockExclusive(&spy_lock);
    return n;
}

#define fputs spy_fputs
#define fwrite spy_fwrite
#define fflush spy_fflush
/* (log_main is a thread that never returns: its for (;;) has no return after it. GCC's C front end warns for a static function
   with no return statement at all, whatever its loop; clang, which builds the game, does not) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
/* ACTUAL_LOG */
#pragma GCC diagnostic pop
#undef fflush
#undef fwrite
#undef fputs

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static char expect[1 << 20];
static size_t expect_len;
/* (hos_vlog's rule: a line the writer did not take (HOS_LOG_SYNC, or a full queue, which log_queue flushes first) is written
   by the thread that logs it, after the lines before it) */
static int queue(int i) {
    char line[64];
    const int n = snprintf(line, sizeof line, "[hos test] line %d\n", i);
    memcpy(expect + expect_len, line, (size_t)n);
    expect_len += (size_t)n;
    const int q = log_queue(line);
    if (!q) spy_fputs(line, stderr);
    return q;
}
static int wait_for(size_t n, DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (out_size() < n && GetTickCount64() < end) Sleep(1);
    return out_size() >= n;
}
static int same(void) {
    return out_size() == expect_len && memcmp(out, expect, expect_len) == 0;
}

/* "threads": each thread logs its own numbered lines at once, as the render, job and audio threads do */
enum { THREADS = 8, PER_THREAD = 300 };
/* "crash_locked": holds the queue lock for a while, as the writer does at each wake and each batch */
static DWORD WINAPI holder(void *p) {
    (void)p;
    AcquireSRWLockExclusive(&log_lock);
    Sleep(300);
    ReleaseSRWLockExclusive(&log_lock);
    return 0;
}
/* the crash report's filter as the game installs it (mkw_glue.c report_crash, which hos_commit_init sets after the log's
   own filter, replacing it): it ends by flushing the queue, as log_flush does, and lets the crash go on */
static LONG WINAPI report_like(EXCEPTION_POINTERS *info) {
    (void)info;
    log_flush();
    fwrite(out, 1, out_len, stderr);   /* (the spy stands in for the stream the flush writes: the lines to the real stderr) */
    return EXCEPTION_CONTINUE_SEARCH;
}
/* "inversion": a flush, started while the writer waits for the write lock with the queue lock held */
static DWORD WINAPI flusher(void *p) {
    (void)p;
    log_flush();
    return 0;
}
/* "inversion": a write in progress, as the writer holds the write lock while it writes */
static DWORD WINAPI write_in_progress(void *p) {
    (void)p;
    AcquireSRWLockExclusive(&log_write_lock);
    Sleep(300);
    ReleaseSRWLockExclusive(&log_write_lock);
    return 0;
}
static DWORD WINAPI producer(void *p) {
    const int id = (int)(intptr_t)p;
    for (int i = 0; i < PER_THREAD; i++) {
        char line[64];
        const int n = snprintf(line, sizeof line, "[hos test] t%d %d\n", id, i);
        (void)n;
        if (!log_queue(line)) spy_fputs(line, stderr);
    }
    return 0;
}
/* every line out exactly once, and each thread's lines in the order it logged them */
static int threads_in_order(void) {
    int next[THREADS];
    size_t total = 0;
    memset(next, 0, sizeof next);
    const char *p = out, *end = out + out_len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (!nl) return 0;
        int t = -1, i = -1, used = 0;
        if (sscanf(p, "[hos test] t%d %d\n%n", &t, &i, &used) != 2 || used != nl + 1 - p) return 0;
        if (t < 0 || t >= THREADS || i != next[t]) return 0;
        next[t]++;
        total++;
        p = nl + 1;
    }
    for (int t = 0; t < THREADS; t++)
        if (next[t] != PER_THREAD) return 0;
    return total == (size_t)THREADS * PER_THREAD;
}

/* "exit": the lines still queued when main returns go out from atexit (log_flush, registered by the first line, runs
   before dump_out, registered first); the process's stdout then holds exactly what went out */
static void dump_out(void) {
    fwrite(out, 1, out_len, stdout);
    fflush(stdout);
}

static int run(const char *name) {
    if (!strcmp(name, "batch")) {   /* (HOS_LOG_BATCH_MS=1000: the lines of that time in one write) */
        CHECK(queue(0));
        Sleep(20);
        for (int i = 1; i < 50; i++) CHECK(queue(i));
        Sleep(100);
        CHECK(out_size() == 0);   /* (still waiting for more) */
        CHECK(wait_for(expect_len, 4000) && same());
        CHECK(writes == 1);
        Sleep(400);
        CHECK(queue(50));   /* (the next batch: the writer back to waiting for a line) */
        CHECK(wait_for(expect_len, 4000) && same() && writes == 2);
    } else if (!strcmp(name, "default")) {   /* (no setting: a line waits its 250 ms, then goes out) */
        const ULONGLONG t0 = GetTickCount64();
        CHECK(queue(0));
        CHECK(wait_for(expect_len, 3000) && same());
        CHECK(GetTickCount64() - t0 >= 200);   /* (GetTickCount64 steps in 10-16 ms) */
    } else if (!strcmp(name, "off")) {   /* (HOS_LOG_BATCH_MS=0: each wake's lines at once, as before) */
        /* (the fastest of three deliveries: a loaded CI runner stalled one past 200 ms now and then, and the default's
           250 ms batch never delivers that fast, so the fastest still tells the two apart) */
        ULONGLONG best = ~0ULL;
        for (int i = 0; i < 3; i++) {
            const ULONGLONG t0 = GetTickCount64();
            CHECK(queue(i));
            CHECK(wait_for(expect_len, 3000) && same());
            const ULONGLONG took = GetTickCount64() - t0;
            if (took < best) best = took;
        }
        CHECK(best < 200);
    } else if (!strcmp(name, "burst")) {   /* (HOS_LOG_BATCH_MS=2000: a queue half full goes out without the wait) */
        size_t half = 0;
        for (int i = 0; i < 1500; i++) {
            CHECK(queue(i));   /* (every line queued: none written by this thread) */
            if (i == 1023) half = expect_len;
        }
        CHECK(wait_for(half, 1000));
        CHECK(wait_for(expect_len, 4000) && same());
    } else if (!strcmp(name, "flush")) {   /* (HOS_LOG_BATCH_MS=2000: a way out writes what waits, once) */
        for (int i = 0; i < 10; i++) CHECK(queue(i));
        Sleep(50);
        CHECK(out_size() == 0);
        log_flush();   /* (as atexit, hos_fatal and the window's close do) */
        CHECK(same());
        Sleep(2500);   /* (the writer's wait ends with nothing left to write) */
        CHECK(same());
    } else if (!strcmp(name, "threads")) {   /* (8 threads at once: every line out once, each thread's in its order) */
        HANDLE t[THREADS];
        for (int i = 0; i < THREADS; i++) CHECK((t[i] = CreateThread(NULL, 0, producer, (void *)(intptr_t)i, 0, NULL)) != NULL);
        for (int i = 0; i < THREADS; i++) {
            CHECK(WaitForSingleObject(t[i], 20000) == WAIT_OBJECT_0);
            CloseHandle(t[i]);
        }
        log_flush();   /* (the way out: what the writer has not taken yet) */
        CHECK(threads_in_order());
    } else if (!strcmp(name, "slow")) {   /* (a sink that takes 50 ms a write: the caller's lines still cost it microseconds) */
        sink_ms = 50;
        LARGE_INTEGER freq, t0, t1;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
        for (int i = 0; i < 100; i++) queue(i);   /* (not checked here: with HOS_LOG_SYNC=1 each one writes, and the time says so) */
        QueryPerformanceCounter(&t1);
        const double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
        fprintf(stderr, "slow: 100 lines in %.2f ms\n", ms);   /* (stderr: the run's own report, not compared) */
        /* (100 lines in under 200 ms: 2 ms each at most. Written by the calling thread, each line would wait for its
           50 ms write: 5 s) */
        CHECK(ms < 200.0);
        CHECK(wait_for(expect_len, 20000) && same());
    } else if (!strcmp(name, "sync")) {   /* (HOS_LOG_SYNC=1: no writer; each line written by the thread that logs it, one write each) */
        for (int i = 0; i < 50; i++) CHECK(!queue(i));
        CHECK(same() && writes == 50);
    } else if (!strcmp(name, "exit")) {   /* (lines queued, then main returns: see dump_out) */
        CHECK(atexit(dump_out) == 0);
        for (int i = 0; i < 20; i++) CHECK(queue(i));
        return 0;
    } else if (!strcmp(name, "inversion")) {   /* (a write in progress, another thread's, holds the write lock for 300 ms; a flush starts and
                                                  waits for that write; then a line makes the writer take its batch and wait for the write lock
                                                  with the queue lock held. The flush gets the write lock first when it is let go: a flush that
                                                  then waits for the queue lock deadlocks with the writer. Exit 3 on a deadlock, without atexit
                                                  (the flush would hang there too) */
        CHECK(queue(0));   /* (the writer is started: log_async is set by the first line) */
        CHECK(wait_for(expect_len, 3000) && same());
        HANDLE w = CreateThread(NULL, 0, write_in_progress, NULL, 0, NULL);
        CHECK(w != NULL);
        Sleep(30);
        HANDLE f = CreateThread(NULL, 0, flusher, NULL, 0, NULL);
        CHECK(f != NULL);
        Sleep(30);
        CHECK(queue(1));   /* (HOS_LOG_BATCH_MS=0: the writer wakes at once) */
        if (WaitForSingleObject(f, 5000) != WAIT_OBJECT_0) {
            fprintf(stderr, "DEADLOCK: the flush and the writer wait for each other\n");
            ExitProcess(3);
        }
        CHECK(WaitForSingleObject(w, 5000) == WAIT_OBJECT_0);
        CHECK(wait_for(expect_len, 3000) && same());
    } else if (!strcmp(name, "crash")) {   /* (lines queued, then abort, in the game's order: the crash report's filter, which replaces
                                              the writer's own, flushes the queue before the process dies) */
        for (int i = 0; i < 10; i++) CHECK(queue(i));
        SetUnhandledExceptionFilter(report_like);
        abort();
    } else if (!strcmp(name, "crash_locked")) {   /* (the same, with the writer holding the queue lock when the abort comes:
                                                     the flush waits for it, then writes the lines) */
        for (int i = 0; i < 10; i++) CHECK(queue(i));
        CHECK(CreateThread(NULL, 0, holder, NULL, 0, NULL) != NULL);
        Sleep(50);   /* (the holder has the lock now) */
        SetUnhandledExceptionFilter(report_like);
        abort();
    } else {
        CHECK(0);
    }
    printf("PASS: %s\n", name);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    return run(argv[1]);
}
