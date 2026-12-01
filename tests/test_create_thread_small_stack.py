"""CreateThread with a small explicit stack: the wrapper must grow past glibc's static TLS block.

glibc refuses a thread stack smaller than the binary's static TLS block plus its minimal rest stack, with EINVAL. The shipped
host binary's PT_TLS MemSiz is 0x00f1f0 = 61,936 bytes, so the 64 KiB stack host/hos_ab.c asks for cannot start there although the same
size starts in a small program (HOS_AB logged "the A/B's thread did not start"). Windows takes any explicit stack size, so
CreateThread grows the request until glibc accepts it.

The real CreateThread is cut from host/posix/win32_posix.c over a 61,936-byte __thread block, so the refusal is reproduced
here exactly; thread_new, thread_entry and error_of are stubs. Run: python -I -B tests/test_create_thread_small_stack.py.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "cc"]
RUN_ALL_SKIP = {"windows": "tests the POSIX thread shim"}
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import between


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    posix = ROOT / "host" / "posix"
    source = (posix / "win32_posix.c").read_text()
    tls = between(source, "static int tls_of_main(", "HANDLE CreateThread(")
    create = between(source, "HANDLE CreateThread(", "HANDLE GetCurrentThread(")
    harness = r"""
#define _GNU_SOURCE
#include <windows.h>
#include <link.h>
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (the shipped host binary's PT_TLS MemSiz is 0x00f1f0 = 61,936 bytes: this fixture carries that block, so a 64 KiB request
   sits below glibc's static TLS plus minimal rest stack in the same way it does in the game) */
static __thread char tls_block[61936];

static __thread DWORD last_error;
static DWORD error_of(int e) { return (DWORD)e; }

typedef struct HThread {
    pthread_t th;
    pid_t tid;
    LPTHREAD_START_ROUTINE fn;
    void *arg;
    int refs;
} HThread;

static HThread *thread_new(void) { return (HThread *)calloc(1, sizeof(HThread)); }
static void *thread_entry(void *p) {
    HThread *t = (HThread *)p;
    t->tid = 1;
    t->fn(t->arg);
    return NULL;
}
"""
    cases = r"""
static volatile int body_ran;
static volatile size_t seen_stack;
static DWORD WINAPI body(void *arg) {
    /* (the whole block must be touched, or the compiler drops the TLS segment and the fixture proves nothing) */
    memset(tls_block, (int)(intptr_t)arg, sizeof tls_block);
    pthread_attr_t ga;
    size_t got = 0;
    if (!pthread_getattr_np(pthread_self(), &ga)) {
        pthread_attr_getstacksize(&ga, &got);
        pthread_attr_destroy(&ga);
    }
    seen_stack = got;
    body_ran = 1;
    return 0;
}
static void wait_for_body(void) {
    for (int i = 0; i < 200000 && !body_ran; i++) sched_yield();
    assert(body_ran);
    body_ran = 0;
}
int main(void) {
    assert(static_tls_size() >= sizeof tls_block);   /* (the fixture's own block is in the binary's phdrs) */
    /* the size host/hos_ab.c asks for: too small to hold this program's static TLS block and a rest stack, so the thread it
       starts must be given a bigger one (64 KiB of rest above the block) rather than 64 KiB */
    assert(CreateThread(NULL, 64u << 10, body, NULL, 0, NULL));
    wait_for_body();
    assert(seen_stack >= sizeof(tls_block) + (32u << 10));

    /* still under the block plus a rest stack, so still grown */
    assert(CreateThread(NULL, 128u << 10, body, NULL, 0, NULL));
    wait_for_body();
    assert(seen_stack >= sizeof(tls_block) + (32u << 10));

    /* no size asked: the executable's 8 MB, started as before */
    assert(CreateThread(NULL, 0, body, NULL, 0, NULL));
    wait_for_body();

    /* a large explicit stack (guest thread style) runs unchanged */
    assert(CreateThread(NULL, 64u << 20, body, NULL, 0, NULL));
    wait_for_body();

    /* a request that already holds the block and its rest is passed through untouched */
    assert(CreateThread(NULL, 1u << 20, body, NULL, 0, NULL));
    wait_for_body();
    assert(seen_stack == (1u << 20));
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as temp:
        fixture = Path(temp) / "create_thread.c"
        fixture.write_text(harness + tls + create + cases)
        exe = fixture.with_suffix("")
        subprocess.run([args.cc, "-std=gnu11", "-O2", "-pthread", "-I", str(posix), str(fixture), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
