"""Game-free: host/byml.c reads documents on two threads at once. content.read's reader thread and the main thread (a hot
rebuild, romfs_merge) may both read BYML, and a dictionary that is not sorted in its file is sorted as it is read. On
made-up documents (tests/test_mod_patch.py's writer: no game data), checks that two threads, each reading its own
document of an unsorted dictionary again and again at the same time, each get every one of its keys, in order: the sort's
comparator read the node to sort from a global the other thread set, so a thread sorted its indices by the other's keys
(out of order, or past its own array). Built with ThreadSanitizer where the compiler links it, which also names the race
on the global.

    python -I -B tests/test_byml_threads.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the harness takes its threads from pthreads"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_patch as patch  # noqa: E402  (its BYML writer: byml(root, unsorted=True))

HARNESS = r"""
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "byml.h"
typedef struct { uint8_t *b; size_t n; int keys, rounds, bad; } Job;
static uint8_t *load(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc(*n);
    if (fread(b, 1, *n, f) != *n) return NULL;
    fclose(f);
    return b;
}
static void *run(void *arg) {
    Job *j = (Job *)arg;
    for (int r = 0; r < j->rounds; r++) {
        Byml doc;
        const char *why = NULL;
        if (!byml_read(j->b, j->n, &doc, &why)) { j->bad++; continue; }
        const BymlNode *d = doc.root;
        int ok = d && d->type == BYML_DICT && d->n == j->keys;
        for (int i = 1; ok && i < d->n; i++) ok = strcmp(d->keys[i - 1], d->keys[i]) < 0;
        if (!ok) j->bad++;
        byml_free(&doc);
    }
    return NULL;
}
int main(int argc, char **argv) {   /* <a.byml> <keys> <b.byml> <keys> <rounds>: "bad <a> <b>" */
    if (argc != 6) return 2;
    Job j[2] = {{0}};
    for (int i = 0; i < 2; i++) {
        j[i].b = load(argv[1 + 2 * i], &j[i].n);
        j[i].keys = atoi(argv[2 + 2 * i]);
        j[i].rounds = atoi(argv[5]);
        if (!j[i].b) return 3;
    }
    pthread_t t[2];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, run, &j[i]);
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    printf("bad %d %d\n", j[0].bad, j[1].bad);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: the harness takes its threads from pthreads")
        return
    with tempfile.TemporaryDirectory(prefix="byml-threads-") as t:
        tmp = Path(t)
        (tmp / "h.c").write_text(HARNESS, encoding="utf-8")
        exe = tmp / "h"
        base = [a.cc, "-std=gnu11", "-g", "-O1", "-Wall", "-I", str(ROOT / "host"), str(tmp / "h.c"), str(ROOT / "host/byml.c"),
                "-o", str(exe), "-lpthread"]
        tsan = subprocess.run(base[:1] + ["-fsanitize=thread"] + base[1:], capture_output=True).returncode == 0
        if not tsan:
            subprocess.run(base, check=True)
        # (two documents of different sizes and keys, each a dictionary written in reverse: sorted as it is read)
        sizes = (3000, 5000)
        for i, n in enumerate(sizes):
            doc = {("%s%05d" % ("ab"[i], k)): patch.I(k) for k in range(n)}
            (tmp / ("%d.byml" % i)).write_bytes(patch.byml(doc, unsorted=True))
        env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1:exitcode=66")
        r = subprocess.run([str(exe), str(tmp / "0.byml"), str(sizes[0]), str(tmp / "1.byml"), str(sizes[1]), "40"],
                           capture_output=True, text=True, timeout=600, env=env)
        if r.returncode or r.stdout.strip() != "bad 0 0":
            raise SystemExit("test_byml_threads: FAIL: two threads reading unsorted dictionaries at once: exit %d, %s%s" %
                             (r.returncode, r.stdout.strip(), (" (ThreadSanitizer)\n" + r.stderr[-1500:]) if tsan else ""))
    print("PASS: two threads read unsorted BYML dictionaries at once, each sorted by its own keys%s" %
          (" (ThreadSanitizer)" if tsan else ""))


if __name__ == "__main__":
    main()
