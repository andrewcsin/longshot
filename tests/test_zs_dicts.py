"""Game-free: host/zs.c's dictionaries (the game's, Pack/ZsDic.pack.zs) made once for every thread. The texture packs' threads
and content.read's reader decode .zs files at once, and the first frame that names a dictionary makes the table of them:
a second thread that asks meanwhile waits for the table whole, never reads it half made (or empty) and fails its frame.
host/zs.c as it is, with zstd's decoder (third_party/zstd), over a dictionary and a frame the zstd command makes here from
made-up text (no game data). The making of a dictionary is slowed down (ZSTD_createDDict wrapped at the link) so the second
thread asks while the first is in it.

Also: a file under a folder whose name is not ASCII is read (UTF-8 paths: the W calls on Windows), and a .zs file that is
not a frame is no content.

    python -I -B tests/test_zs_dicts.py [--cc gcc]
"""
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the slowed-down dictionary is a stand-in at GNU ld's --wrap; zs.c is the same on both"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mods_archives as arch  # noqa: E402  (its made-up SARC archives and raw zstd frames)

ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]

HOS_H = "#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"

MAIN = r'''#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "zstd.h"
const char *hos_romfs_dir;
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
uint8_t *hos_zs_decode(const uint8_t *z, size_t zn, size_t *n, size_t limit);
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);

/* (a dictionary made slowly: the first thread is inside it while the second asks) */
static volatile int inside;
ZSTD_DDict *__real_ZSTD_createDDict(const void *d, size_t n);
ZSTD_DDict *__wrap_ZSTD_createDDict(const void *d, size_t n) {
    __atomic_store_n(&inside, 1, __ATOMIC_SEQ_CST);
    usleep(300000);
    return __real_ZSTD_createDDict(d, n);
}

static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}

static uint8_t *frame, *want;
static size_t frame_n, want_n;
static void *decode_one(void *arg) {
    size_t n = 0;
    uint8_t *d = hos_zs_decode(frame, frame_n, &n, 1 << 20);
    *(int *)arg = d && n == want_n && !memcmp(d, want, n);
    free(d);
    return NULL;
}

int main(int argc, char **argv) {   /* <romfs> <frame> <its content> <a file under a non-ASCII folder> <not a frame> */
    if (argc != 6) return 2;
    hos_romfs_dir = argv[1];
    frame = load(argv[2], &frame_n), want = load(argv[3], &want_n);
    if (!frame || !want) return 3;
    int first = 0, second = 0;
    pthread_t a, b;
    pthread_create(&a, NULL, decode_one, &first);
    while (!__atomic_load_n(&inside, __ATOMIC_SEQ_CST)) usleep(1000);
    pthread_create(&b, NULL, decode_one, &second);
    pthread_join(a, NULL), pthread_join(b, NULL);
    printf("first %d second %d\n", first, second);
    size_t n = 0;
    uint8_t *u = hos_zs_read(argv[4], &n, 1 << 20);
    printf("utf8 %d\n", u && n == want_n && !memcmp(u, want, n));
    free(u);
    u = hos_zs_read(argv[5], &n, 1 << 20);
    printf("notframe %d\n", u == NULL);
    free(u);
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: %s" % RUN_ALL_SKIP["windows"])
        return 0
    zstd = shutil.which("zstd")
    if not zstd:
        print("SKIP: no zstd command on the PATH: no dictionary to make the frames with")
        return 0
    with tempfile.TemporaryDirectory(prefix="zs-dicts-") as tmp:
        tmp = Path(tmp)
        # a dictionary trained on made-up words, and a frame made with it (its id in the frame's header)
        rnd = random.Random(11)
        words = ["".join(rnd.choice("abcdefghijklmnop") for _ in range(rnd.randint(3, 9))) for _ in range(80)]
        samples = tmp / "samples"
        samples.mkdir()
        for i in range(300):
            (samples / ("%d.txt" % i)).write_text(" ".join(rnd.choice(words) for _ in range(rnd.randint(40, 200))))
        subprocess.run([zstd, "-q", "--train", *sorted(str(f) for f in samples.iterdir()), "--maxdict=4096", "-o",
                        str(tmp / "dict")], check=True)
        content = (" ".join(rnd.choice(words) for _ in range(3000))).encode()
        (tmp / "content").write_bytes(content)
        subprocess.run([zstd, "-q", "-f", "-3", "-D", str(tmp / "dict"), str(tmp / "content"), "-o", str(tmp / "frame.zs")],
                       check=True)
        romfs = tmp / "romfs"
        (romfs / "Pack").mkdir(parents=True)
        (romfs / "Pack" / "ZsDic.pack.zs").write_bytes(arch.raw_frame(arch.sarc({"zs.zsdic": (tmp / "dict").read_bytes()})))
        odd = tmp / "Zélda ゲーム"
        odd.mkdir()
        (odd / "frame.zs").write_bytes((tmp / "frame.zs").read_bytes())
        (tmp / "plain.zs").write_bytes(content)
        src = tmp / "src"
        src.mkdir()
        (src / "zs.c").write_bytes((ROOT / "host/zs.c").read_bytes())
        (src / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        exe = tmp / "zs_dicts"
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-D_GNU_SOURCE", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0",
                        "-DZSTD_MULTITHREAD=0", "-Wno-comment", "-I", str(ROOT / "host/posix"), "-I", str(ROOT / "host"), "-I", str(ZSTD),
                        str(src / "zs.c"), str(tmp / "main.c"), str(ROOT / "host/posix/win32_posix.c"),
                        *[str(ZSTD / f) for f in ZSTD_SOURCES], "-Wl,--wrap=ZSTD_createDDict", "-lpthread", "-ldl", "-o",
                        str(exe)], check=True)
        r = subprocess.run([str(exe), str(romfs), str(tmp / "frame.zs"), str(tmp / "content"), str(odd / "frame.zs"),
                            str(tmp / "plain.zs")], capture_output=True, text=True, encoding="utf-8", timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_zs_dicts: the harness failed (exit %d)" % r.returncode)
        said = r.stdout.splitlines()
        failures = []
        if "first 1 second 1" not in said:
            failures.append("a second thread's frame that names a dictionary, asked while the first thread makes the "
                            "dictionaries, is not decoded: it read the table half made")
        if "utf8 1" not in said:
            failures.append("a .zs file under a folder whose name is not ASCII is not read")
        if "notframe 1" not in said:
            failures.append("a .zs file that is not a frame gave content")
        for f in failures:
            print("FAIL:", f)
        if failures:
            return 1
    print("PASS: zs.c's dictionaries made once for every thread; UTF-8 paths read")
    return 0


if __name__ == "__main__":
    sys.exit(main())
