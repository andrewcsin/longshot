/* The host's HOS_AWAY_LOG_MS helpers (host/hos_thread.c), extracted unmodified by tests/test_away_log.py. Built with the
   host's own flags (-D_GNU_SOURCE) and -ldl; each case runs in its own process so env_on's cached load starts fresh. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct HosThread {
    int64_t aw_t0, aw_cpu0;
    void *aw_site;
} HosThread;

static int64_t hos_now_ns(void) {
    struct timespec ts;
    return clock_gettime(CLOCK_MONOTONIC, &ts) ? 0 : (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
static const char *hos_thread_name(const HosThread *t) { (void)t; return "sead::MainThread"; }
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}
static void call_site(void) {}

/* ACTUAL_AWAY_LOG */

static void busy_ms(int ms) {
    const int64_t end = hos_now_ns() + (int64_t)ms * 1000000LL;
    volatile int64_t spin = 0;
    while (hos_now_ns() < end) ++spin;
}
static void nap_ms(int ms) {
    struct timespec req = { 0, (long)ms * 1000000L };
    nanosleep(&req, NULL);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "ms";
    if (!strcmp(mode, "ms")) {   /* (a): the switch's cached load, with the env unset */
        printf("%d\n", away_log_ms());
        return 0;
    }
    HosThread t;
    memset(&t, 0, sizeof t);
    t.aw_site = (void *)(uintptr_t)&call_site;
    if (!strcmp(mode, "busy")) {          /* (b): 20 ms on a CPU */
        t.aw_t0 = hos_now_ns(), t.aw_cpu0 = away_cpu_ns();
        busy_ms(20);
    } else if (!strcmp(mode, "nap")) {    /* (c): 20 ms off a CPU */
        t.aw_t0 = hos_now_ns(), t.aw_cpu0 = away_cpu_ns();
        nap_ms(20);
    } else if (!strcmp(mode, "short")) {  /* (d): 10 ms, below the 50 ms threshold */
        t.aw_t0 = hos_now_ns(), t.aw_cpu0 = away_cpu_ns();
        busy_ms(10);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    away_log(&t);
    printf("t0=%lld\n", (long long)t.aw_t0);   /* (e): cleared on every call, logged or not */
    return 0;
}
