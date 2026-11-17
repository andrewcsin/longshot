"""The live input's "!pos X Y Z" request crosses from the HID reader's thread to Link's update as ONE value (host/hos_main.c).

The reader (host/nn_hid.c) publishes three numbers and Link's update takes them on another thread. When the numbers were three plain
floats and a flag raised with a release store, Link's update cleared the flag first and copied the floats after, so a second line read
meanwhile could overwrite them between two of the three copies: X from the first request, Y and Z from the second (and a data race).
The fix is one lock around "write the numbers and raise the flag" and around "copy the numbers and clear the flag"; the guest call
runs from the local copy after the lock is released.

The code between the markers `!pos handoff: begin` and `!pos handoff: end` of host/hos_main.c is cut out of the source and compiled
alone with a driver, so what is tested is the real handoff:
- nothing waiting: the take says no and leaves its argument alone; a request is taken once and then cleared; of two requests the later
  one is taken whole, the earlier is gone;
- two threads (a producer publishing (k, k, k) as fast as it can, a consumer taking) never see a tuple whose three numbers differ,
  and what the consumer takes never goes backwards;
- the driver also models the OLD protocol (flag exchanged first, floats copied after, with the second request arriving between two of
  the copies) and shows that it yields X from one request and Y and Z from the other: the check that the scenario is real;
- the old pattern (an exchange of the flag by Link's update, the producer writing floats in nn_hid.c) is gone from the sources, and the
  reader calls the handoff.

python -I -B tests/test_pos_handoff.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
BEGIN, END = "/* !pos handoff: begin */", "/* !pos handoff: end */"

DRIVER = r'''
#define _CRT_SECURE_NO_WARNINGS   /* (before the first include, as the Windows-target check wants: memcpy is a deprecation there under -Werror) */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
@@CUT@@

#define CHECK(x) do { if (!(x)) { printf("FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static void put(float a, float b, float c) { const float v[3] = {a, b, c}; hos_oot_pos_ask(v); }

/* the OLD protocol, step by step: a flag and three plain floats; the consumer exchanges the flag, then copies the floats one by one */
static volatile float old_v[3];
static volatile int old_ask;
static void old_put(float a, float b, float c) { old_v[0] = a, old_v[1] = b, old_v[2] = c; __atomic_store_n(&old_ask, 1, __ATOMIC_RELEASE); }

static volatile int go;
static volatile long produced;
#define N 3000000
static void *producer(void *arg) {
    (void)arg;
    for (long k = 1; k <= N; k++) { put((float)k, (float)k, (float)k); __atomic_store_n(&produced, k, __ATOMIC_RELEASE); }
    __atomic_store_n(&go, 2, __ATOMIC_RELEASE);
    return NULL;
}

int main(void) {
    float v[3] = {-1.0f, -2.0f, -3.0f};
    CHECK(!oot_pos_take(v) && v[0] == -1.0f && v[1] == -2.0f && v[2] == -3.0f);           /* nothing waits: untouched */
    put(1.5f, 2.0f, -3.25f);
    CHECK(oot_pos_take(v) && v[0] == 1.5f && v[1] == 2.0f && v[2] == -3.25f);              /* taken whole */
    CHECK(!oot_pos_take(v) && v[0] == 1.5f);                                                /* and once */
    put(1, 1, 1);
    put(2, 3, 4);
    CHECK(oot_pos_take(v) && v[0] == 2.0f && v[1] == 3.0f && v[2] == 4.0f);                 /* the later one, whole; the earlier is gone */
    CHECK(!oot_pos_take(v));

    /* the old protocol with a second request between two of the copies: X from the first, Y and Z from the second */
    old_put(1, 1, 1);
    float o[3];
    CHECK(__atomic_exchange_n(&old_ask, 0, __ATOMIC_ACQUIRE) == 1);                         /* (the consumer clears the flag first) */
    o[0] = old_v[0];
    old_put(2, 2, 2);                                                                       /* (the reader's next line, read now) */
    o[1] = old_v[1], o[2] = old_v[2];
    CHECK(o[0] == 1.0f && o[1] == 2.0f && o[2] == 2.0f);                                    /* a tuple nobody asked for */
    printf("old protocol: a torn tuple (%g %g %g) from the requests (1 1 1) and (2 2 2)\n", o[0], o[1], o[2]);

    /* the real handoff under two threads */
    pthread_t t;
    pthread_create(&t, NULL, producer, NULL);
    unsigned long takes = 0, torn = 0, backwards = 0;
    float last = 0;
    for (;;) {
        const int done = __atomic_load_n(&go, __ATOMIC_ACQUIRE) == 2;
        if (oot_pos_take(v)) {
            takes++;
            if (v[0] != v[1] || v[1] != v[2]) torn++;
            else if (v[0] < last) backwards++;
            else last = v[0];
        } else if (done) break;
    }
    pthread_join(t, NULL);
    printf("handoff: %lu takes of %d requests, torn %lu, backwards %lu, last %g\n", takes, N, torn, backwards, last);
    CHECK(takes > 0 && torn == 0 && backwards == 0 && last == (float)N);
    puts("PASS: the !pos request is taken whole under the handoff lock; the old protocol's tear is shown");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hos = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    if BEGIN not in hos or END not in hos:
        raise SystemExit("FAIL: host/hos_main.c has no `!pos handoff` section (the request is not handed over under one lock)")
    cut = hos[hos.index(BEGIN):hos.index(END) + len(END)]
    for need in ("hos_oot_pos_ask(const float v[3])", "oot_pos_take(float v[3])"):
        if need not in cut:
            raise SystemExit("FAIL: the handoff section lacks " + need)
    if "__atomic_exchange_n(&hos_oot_pos_ask" in hos or "hos_oot_pos[i]" in hid or "hos_oot_pos_ask, 1" in hid:
        raise SystemExit("FAIL: the old flag-and-floats handoff is still in host/hos_main.c or host/nn_hid.c")
    if "hos_oot_pos_ask(pos)" not in hid:
        raise SystemExit("FAIL: host/nn_hid.c does not hand the request over through hos_oot_pos_ask")
    if "oot_pos_take(asked_xyz)" not in hos:
        raise SystemExit("FAIL: Link's update does not take the request through oot_pos_take into a local copy")
    with tempfile.TemporaryDirectory(prefix="pos-handoff-") as tmp:
        tmp = Path(tmp)
        (tmp / "t.c").write_text(DRIVER.replace("@@CUT@@", cut), encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        run = subprocess.run([str(tmp / "t")], text=True, capture_output=True, timeout=300)
        sys.stdout.write(run.stdout + run.stderr)
        if run.returncode != 0:
            raise SystemExit("FAIL: the handoff driver exited %d" % run.returncode)


if __name__ == "__main__":
    main()
