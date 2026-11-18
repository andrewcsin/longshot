"""The live input's "!pos X Y Z" request crosses from the HID reader's thread to Link's update as ONE value (host/console.c's queue).

The reader (host/nn_hid.c) hands the line to the command registry on its thread and Link's update takes the request on another.
When the three numbers were three plain floats and a flag raised with a release store (#1351's first head), Link's update cleared
the flag first and copied the floats after, so a second line read meanwhile could overwrite them between two of the three copies: X
from the first request, Y and Z from the second (and a data race). #1351 fixed it with one lock around the numbers and the flag;
the registry's queue (a lock around every slot, a request copied whole under it) is the same fix for every command, and this check
keeps what the fix was tested for:
- the old protocol is modelled step by step and shown to tear: the scenario is real;
- the registry's queue, built as the host builds it, with a producer putting `pos k k k` as fast as it can while another thread takes
  (tests/console_host_test.c "threads", 200,000 requests): no tuple torn, none lost, none out of order (the old handoff kept only the
  newest of two requests; the queue keeps both, which is the deliberate change of "lines in one poll all run");
- the old pattern (a flag exchanged by Link's update, floats written by the reader) is gone from the sources, the reader hands the
  line to the registry, and Link's update copies the request whole (`typed`) before it makes its guest calls.

python -I -B tests/test_pos_handoff.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]

OLD = r'''
#include <stdio.h>
#include <stdlib.h>
/* #1351's first handoff: three plain floats and a flag; the consumer exchanges the flag, then copies the floats one by one */
static volatile float v[3];
static volatile int ask;
static void put(float a, float b, float c) { v[0] = a, v[1] = b, v[2] = c; __atomic_store_n(&ask, 1, __ATOMIC_RELEASE); }
int main(void) {
    float o[3];
    put(1, 1, 1);
    if (__atomic_exchange_n(&ask, 0, __ATOMIC_ACQUIRE) != 1) return 1;   /* (Link's update clears the flag first) */
    o[0] = v[0];
    put(2, 2, 2);                                                         /* (the reader's next line, read now) */
    o[1] = v[1], o[2] = v[2];
    if (o[0] != 1.0f || o[1] != 2.0f || o[2] != 2.0f) return 2;           /* a tuple nobody asked for */
    printf("old protocol: a torn tuple (%g %g %g) from the requests (1 1 1) and (2 2 2)\n", o[0], o[1], o[2]);
    return 0;
}
'''


def run(cmd, **kw):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    return subprocess.run(cmd, creationflags=flags, **kw)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    hos = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    for gone in ("hos_oot_pos_ask", "oot_pos_take", "hos_oot_pos[", "pos_ask.ask", "hos_oot_live_action"):
        if gone in hid or gone in hos:
            raise SystemExit("FAIL: %s is still in host/nn_hid.c or host/hos_main.c (the old handoff)" % gone)
    if "hos_console_live(line)" not in hid:
        raise SystemExit("FAIL: host/nn_hid.c does not hand the live line to the registry")
    if "hos_oot_console_action(&request, &typed)" not in hos or "typed.pos[i]" not in hos:
        raise SystemExit("FAIL: Link's update does not copy the request whole (typed) before its guest calls")
    console = (ROOT / "host/console.c").read_text(encoding="utf-8")
    if console.count("q_enter();") < 5 or console.count("q_leave();") < 5:
        raise SystemExit("FAIL: host/console.c's queue is not taken under its lock in each of its entry points")
    with tempfile.TemporaryDirectory(prefix="pos-handoff-") as tmp:
        tmp = Path(tmp)
        (tmp / "old.c").write_text(OLD, encoding="utf-8")
        run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(tmp / "old.c"), "-o", str(tmp / "old")], check=True)
        r = run([str(tmp / "old")], capture_output=True, text=True, timeout=60)
        sys.stdout.write(r.stdout)
        if r.returncode:
            raise SystemExit("FAIL: the old protocol did not tear in the model (%d): the scenario is not shown" % r.returncode)
        run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ROOT), "-c", str(ROOT / "host/oot_console.c"),
             "-Dhos_console_room=oot_room_stub", "-o", str(tmp / "oot.o")], check=True)
        run([a.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-pthread", "-I" + str(ROOT),
             str(ROOT / "tests/console_host_test.c"), str(ROOT / "host/console.c"), str(tmp / "oot.o"), "-o", str(tmp / "host")], check=True)
        r = run([str(tmp / "host"), "threads"], capture_output=True, text=True, timeout=600)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            raise SystemExit("FAIL: the registry's queue tore, lost or reordered a request")
    print("PASS: the !pos request is taken whole; the old protocol's tear is shown; the registry's queue has none")


if __name__ == "__main__":
    main()
