"""Tables filled at their first use, on whichever thread uses them first, without a game: host/png_decode.c's CRC table
(PNGs are decoded on the texture decoder's thread, the UI images' thread and the main thread) and host/bntx_write.c's
tables (its sRGB table and bc7enc's own, filled by bc7enc_compress_block_init). Each source is compiled into a harness
of its own, and two real threads take the first use at once, built with ThreadSanitizer: a table filled by one thread
while another reads it (or fills it too) is a data race, and a reader can see it half filled (a good PNG refused for a
"wrong CRC"). Without ThreadSanitizer the check is skipped, and says so.

    python -I -B tests/test_init_once_race.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the harness takes its threads from pthreads"}
ROOT = Path(__file__).resolve().parents[1]
MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO", "-DMINIZ_NO_TIME"]

PNG = r"""
#include "png_decode.c"
/* (the CRC of "IEND", the end chunk every PNG has: 0xAE426082) */
int first_use(void) {
    crc_init();
    return crc32_of((const uint8_t *)"IEND", 4) == 0xAE426082u;
}
"""
BNTX = r"""
#include "bntx_write.c"
int first_use(void) {
    tables();
    return srgb_to_linear[255] == 1.0f;
}
"""
MAIN = r"""
#include <pthread.h>
#include <stdio.h>
int first_use(void);
static int ok[2];
static void *run(void *p) { ok[(long)p] = first_use(); return NULL; }
int main(void) {
    pthread_t t[2];
    for (long i = 0; i < 2; i++) if (pthread_create(&t[i], NULL, run, (void *)i)) return 2;
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    printf("first use on two threads: %d %d\n", ok[0], ok[1]);
    return ok[0] && ok[1] ? 0 : 1;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: the harness takes its threads from pthreads")
        return
    failed = []
    with tempfile.TemporaryDirectory(prefix="init-once-") as tmp:
        tmp = Path(tmp)
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        base = [a.cc, "-std=gnu11", "-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer", "-I", str(ROOT / "host"),
                "-I", str(ROOT / "third_party/miniz")] + MINIZ_FLAGS
        for name, text, extra in (("png_decode", PNG, [str(ROOT / "third_party/miniz/miniz.c")]),
                                  ("bntx_write", BNTX, [str(ROOT / "third_party/bc7enc/bc7enc.c")])):
            (tmp / (name + "_use.c")).write_text(text, encoding="utf-8")
            exe = tmp / name
            r = subprocess.run(base + [str(tmp / (name + "_use.c")), str(tmp / "main.c")] + extra +
                               ["-o", str(exe), "-lpthread", "-lm"], capture_output=True, text=True)
            if r.returncode:
                if "sanitize" in r.stderr or "tsan" in r.stderr:
                    print("SKIP: %s under ThreadSanitizer: %s does not link it" % (name, a.cc))
                    continue
                raise SystemExit("FAIL: %s did not build:\n%s" % (name, r.stderr[-3000:]))
            env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1:exitcode=66")
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300, env=env)
            print(r.stdout, end="")
            if r.returncode:
                print(r.stderr[-3000:], end="")
                failed.append("%s: %s" % (name, "a data race on its tables (ThreadSanitizer)" if r.returncode == 66 else
                                          "a wrong answer, or it exited %d" % r.returncode))
    if failed:
        raise SystemExit("FAIL: " + "; ".join(failed))
    print("PASS: png_decode's CRC table and bntx_write's tables are filled once, whichever thread comes first")


if __name__ == "__main__":
    main()
