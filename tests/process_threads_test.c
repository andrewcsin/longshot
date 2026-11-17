/* The host's process_threads() (host/hos_thread.c), extracted unmodified: the processors this process may run on. Built with
   the host's own flags (-D_GNU_SOURCE, as nx2/build.py does on Linux); the affinity mask is set by the caller. */
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The posix shim's process mask (host/posix/win32_posix.c): captured by a constructor, before main narrows the calling
   thread, so GetProcessAffinityMask in the fixture reports the PROCESS's mask, as it does in the host. */
typedef unsigned long long DWORD_PTR;
typedef void *HANDLE;
typedef int BOOL;
static HANDLE GetCurrentProcess(void) { return 0; }
static DWORD_PTR process_affinity;
__attribute__((constructor)) static void init_process_affinity(void) {
    cpu_set_t s;
    CPU_ZERO(&s);
    if (sched_getaffinity(0, sizeof s, &s) == 0)
        for (int i = 0; i < 64; i++) if (CPU_ISSET(i, &s)) process_affinity |= (DWORD_PTR)1 << i;
}
static BOOL GetProcessAffinityMask(HANDLE p, DWORD_PTR *proc, DWORD_PTR *sys) {
    (void)p; *proc = process_affinity; *sys = ~0ULL; return 1;
}

/* ACTUAL_PROCESS_THREADS */

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "narrow")) {
        cpu_set_t cur, one;
        if (sched_getaffinity(0, sizeof cur, &cur) == 0) {
            for (int i = 0; i < 64; i++) {
                if (CPU_ISSET(i, &cur)) {
                    CPU_ZERO(&one);
                    CPU_SET(i, &one);
                    sched_setaffinity(0, sizeof one, &one);
                    break;
                }
            }
        }
    }
    printf("%d\n", process_threads());
    return 0;
}
