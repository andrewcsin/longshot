/* Two threads, every way one may cut into the other once, for the checks of lock-free hand-overs (tests/test_*_race.py).

   A check includes this, then the source under test with INTERLEAVE_ATOMICS defined first: each __atomic builtin the
   source calls becomes a step of the schedule (il_step, then the builtin itself), so the threads take turns only at the
   source's own atomic operations, never in the middle of a plain access. Plain accesses between two steps run as one
   piece, as a race that is not on an atomic is not the schedule's to show (ThreadSanitizer's is).

   il_each(a, b, check) runs a and b on two threads for every (k, j): a runs to its k-th step and stops before it; b runs
   to its j-th step (or its end) and stops before it; a runs to its end; b runs to its end. k from 1 until a ends before
   its k-th step (that schedule is a then b, run once), j likewise. A thread that has waited many steps for the other
   (a spin on a lock the other holds) gives its turn back, so a schedule never deadlocks on the code's own waits. Each
   schedule is set up by the check's reset() and checked by check(k, j) after both end: 1 holds, 0 a failure.

   POSIX threads; the threads are real, only one runs at a time. No game, no game data. */
#ifndef LONGSHOT_TESTS_INTERLEAVE_H
#define LONGSHOT_TESTS_INTERLEAVE_H
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t il_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t il_cv = PTHREAD_COND_INITIALIZER;
static int il_turn, il_done[2], il_ops[2], il_stop[2], il_since[2], il_on;
static __thread int il_me = -1;   /* (this thread's side, 0 a and 1 b; -1 outside a schedule: no steps) */

enum { IL_PATIENCE = 200 };   /* (steps a thread takes while the other waits, before it gives the turn back) */

static void il_give_locked(int to) {
    il_turn = to;
    pthread_cond_broadcast(&il_cv);
    while (il_turn != il_me && !il_done[!il_me]) pthread_cond_wait(&il_cv, &il_mu);
    il_since[il_me] = 0;
}

static void il_step(void) {
    if (il_me < 0 || !il_on) return;
    pthread_mutex_lock(&il_mu);
    const int me = il_me, other = !me;
    il_ops[me]++, il_since[me]++;
    if (!il_done[other]) {
        if (il_stop[me] && il_ops[me] == il_stop[me]) il_stop[me] = 0, il_give_locked(other);
        else if (!il_stop[me] && il_since[me] > IL_PATIENCE && (me == 1 || !il_stop[1])) il_give_locked(other);
    }
    pthread_mutex_unlock(&il_mu);
}

typedef struct {
    int side;
    void (*fn)(void);
} IlThread;

static void *il_thread(void *p) {
    const IlThread *t = (const IlThread *)p;
    il_me = t->side;
    pthread_mutex_lock(&il_mu);
    while (il_turn != il_me) pthread_cond_wait(&il_cv, &il_mu);
    il_since[il_me] = 0;
    pthread_mutex_unlock(&il_mu);
    t->fn();
    pthread_mutex_lock(&il_mu);
    il_done[il_me] = 1;
    il_turn = !il_me;
    pthread_cond_broadcast(&il_cv);
    pthread_mutex_unlock(&il_mu);
    return NULL;
}

/* one schedule: a stops before its step k, b before its step j (0: never) */
static void il_run(void (*a)(void), void (*b)(void), int k, int j, int *a_ops, int *b_ops) {
    il_turn = 0, il_done[0] = il_done[1] = 0, il_ops[0] = il_ops[1] = 0, il_since[0] = il_since[1] = 0;
    il_stop[0] = k, il_stop[1] = j, il_on = 1;
    IlThread ta = {0, a}, tb = {1, b};
    pthread_t pa, pb;
    if (pthread_create(&pa, NULL, il_thread, &ta) || pthread_create(&pb, NULL, il_thread, &tb)) {
        fprintf(stderr, "interleave: no threads\n");
        exit(2);
    }
    pthread_join(pa, NULL), pthread_join(pb, NULL);
    il_on = 0;
    *a_ops = il_ops[0], *b_ops = il_ops[1];
}

/* every schedule of a and b: how many failed (each named on stderr with its k and j) */
static int il_each(const char *what, void (*reset)(void), void (*a)(void), void (*b)(void), int (*check)(int k, int j)) {
    int failed = 0, runs = 0;
    for (int k = 1;; k++) {
        int a_ops = 0, b_ops = 0, a_ended = 0;
        for (int j = 1;; j++) {
            reset();
            il_run(a, b, k, j, &a_ops, &b_ops);
            runs++;
            if (!check(k, j)) {
                fprintf(stderr, "FAIL: %s: a cut in before its step %d, b before its step %d\n", what, k, j);
                failed++;
            }
            a_ended = a_ops < k;   /* (a ended before step k: b ran after it, whole) */
            if (a_ended || b_ops < j || j > 2 * IL_PATIENCE) break;
        }
        if (a_ended || k > 2 * IL_PATIENCE) break;
    }
    printf("%s: %d schedules, %d failed\n", what, runs, failed);
    return failed;
}

#ifdef INTERLEAVE_ATOMICS
/* (the source's atomics, each a step first: a macro does not expand itself again, so the builtin runs after it) */
#define __atomic_load_n(...) (il_step(), __atomic_load_n(__VA_ARGS__))
#define __atomic_store_n(...) (il_step(), __atomic_store_n(__VA_ARGS__))
#define __atomic_exchange_n(...) (il_step(), __atomic_exchange_n(__VA_ARGS__))
#define __atomic_compare_exchange_n(...) (il_step(), __atomic_compare_exchange_n(__VA_ARGS__))
#define __atomic_add_fetch(...) (il_step(), __atomic_add_fetch(__VA_ARGS__))
#define __atomic_fetch_add(...) (il_step(), __atomic_fetch_add(__VA_ARGS__))
#define __atomic_sub_fetch(...) (il_step(), __atomic_sub_fetch(__VA_ARGS__))
#define __atomic_fetch_sub(...) (il_step(), __atomic_fetch_sub(__VA_ARGS__))
#define __atomic_fetch_or(...) (il_step(), __atomic_fetch_or(__VA_ARGS__))
#define __atomic_thread_fence(...) (il_step(), __atomic_thread_fence(__VA_ARGS__))
#endif
#endif
