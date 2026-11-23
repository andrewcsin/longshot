"""image.bin mapped into the guest window (host/hos_main.c map_image, Linux), game-free.

map_image and hos_posix_guest_private are cut out of host/hos_main.c and compiled against a guest window made as the
game makes it (a memfd's, shared) and a made-up image file:

- the image's bytes read back at IMAGE_BASE, the size is the file's, and the private range is the image's, page-rounded;
- a write to the image's pages changes the game's copy only: the file on disk keeps its bytes (copy-on-write);
- the window outside the image is still the memfd's (a write there is seen through the memfd);
- HOS_IMAGE_MAP=0 maps nothing (-1, no private range), so the caller reads the file as before;
- a missing file is -1.
Then, in the source: the caller logs the mapping and reads the file when map_image says -1, and the Vulkan back end makes
no dma-buf of the private range and reads no memfd holes there (gpu/vk/vk_memory.cpp, gpu/vk/vk_texture.cpp).

python -I -B tests/test_image_map.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the image is mapped on Linux only (Windows reads it)"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


HARNESS = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
static int env_on(const char *n) { const char *e = getenv(n); return e && *e && strcmp(e, "0"); }
static uint8_t *A64_MEM;
#define GUEST_SPACE (1ULL << 32)
#define IMAGE_BASE 0x80000000ULL
%(cut)s
#define CHECK(c) do { if (!(c)) { printf("FAIL line %%d: %%s\n", __LINE__, #c); return 1; } } while (0)
int main(int argc, char **argv) {
    const int fd = (int)syscall(SYS_memfd_create, "guest", 1u);
    CHECK(fd >= 0 && !ftruncate(fd, (off_t)GUEST_SPACE));
    A64_MEM = mmap(NULL, GUEST_SPACE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, fd, 0);
    CHECK(A64_MEM != MAP_FAILED);
    uint64_t lo = 1, hi = 1;
    if (!strcmp(argv[1], "off")) {
        CHECK(map_image(argv[2]) == -1);
        CHECK(!hos_posix_guest_private(&lo, &hi));
        printf("ok off\n");
        return 0;
    }
    if (!strcmp(argv[1], "missing")) {
        CHECK(map_image(argv[2]) == -1);
        printf("ok missing\n");
        return 0;
    }
    FILE *f = fopen(argv[2], "rb");
    static uint8_t want[20000];
    const size_t n = fread(want, 1, sizeof want, f);
    fclose(f);
    CHECK(map_image(argv[2]) == (long long)n);
    CHECK(hos_posix_guest_private(&lo, &hi) && lo == IMAGE_BASE && hi == IMAGE_BASE + ((n + 4095) & ~4095ULL));
    CHECK(!memcmp(A64_MEM + IMAGE_BASE, want, n));
    CHECK(A64_MEM[IMAGE_BASE + n] == 0);   /* (the rest of the last page reads as zero, as a read left it) */
    A64_MEM[IMAGE_BASE + 5] ^= 0xff;   /* (the game writes its data) */
    uint8_t disk[16];
    const int in = open(argv[2], O_RDONLY);
    CHECK(pread(in, disk, sizeof disk, 0) == (ssize_t)sizeof disk && disk[5] == want[5]);
    close(in);
    A64_MEM[IMAGE_BASE - 4096] = 0x5a;   /* (outside the image: still the memfd's page) */
    uint8_t m = 0;
    CHECK(pread(fd, &m, 1, (off_t)(IMAGE_BASE - 4096)) == 1 && m == 0x5a);
    printf("ok mapped %%zu\n", n);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="cc")
    a = p.parse_args()
    if os.name == "nt":
        print("skip: Windows reads the image")
        return
    src = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    cut = "\n".join([
        "static uint64_t hos_image_mapped_lo, hos_image_mapped_hi;",
        block(src, "int hos_posix_guest_private(uint64_t *lo, uint64_t *hi) {"),
        block(src, "static long long map_image(const char *image) {"),
    ])
    with tempfile.TemporaryDirectory(prefix="image-map-") as d:
        c, exe, img = Path(d, "t.c"), Path(d, "t"), Path(d, "image.bin")
        c.write_text(HARNESS % {"cut": cut}, encoding="utf-8")
        img.write_bytes(bytes((i * 7 + 3) & 255 for i in range(12345)))
        r = subprocess.run([a.cc, "-O1", "-o", str(exe), str(c)], capture_output=True, text=True)
        check(r.returncode == 0, "does not compile:\n" + r.stdout + r.stderr)
        env = dict(os.environ)
        env.pop("HOS_IMAGE_MAP", None)
        for case, path, extra in (("mapped", img, {}), ("off", img, {"HOS_IMAGE_MAP": "0"}),
                                  ("missing", Path(d, "none.bin"), {})):
            r = subprocess.run([str(exe), case, str(path)], capture_output=True, text=True, env=dict(env, **extra))
            check(r.returncode == 0 and r.stdout.startswith("ok"), "%s: %s%s" % (case, r.stdout, r.stderr))
    # (the caller reads the file when the image is not mapped; the back end keeps off the private range)
    check("FILE *f = mapped > 0 ? NULL : fopen(image, \"rb\");" in src, "hos_main.c does not read image.bin when it is not mapped")
    for rel in ("gpu/vk/vk_memory.cpp", "gpu/vk/vk_texture.cpp"):
        check("hos_posix_guest_private" in (ROOT / rel).read_text(encoding="utf-8"),
              "%s does not keep off image.bin's private mapping" % rel)
    print("ok: image.bin mapped copy-on-write, the memfd around it, HOS_IMAGE_MAP=0 reads it")


if __name__ == "__main__":
    main()
