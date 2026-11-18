"""Compile the lifted-store filter and the mapper's first-use publication against a small guest window."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "tests")]
import rtgen
from srccut import block

PREAMBLE = """
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define A64_GPU_DIRTY_FILTER
#define A64_DIRTY_PAGES 128
"""
STATE = """
uint8_t a64_dirty[A64_DIRTY_PAGES];
uint8_t a64_skip_marks[A64_DIRTY_PAGES / A64_MARK_GROUP_PAGES];
static int filter_on, fail_fence, fences;
static int mark_fence(void) { ++fences; return !fail_fence; }
"""
CASES = """
static void check_endpoints(void) {
    const unsigned sizes[] = {1, 2, 4, 8, 16, 32, 96};
    const uint64_t bases[] = {0, (1ull << 32) + 65536, (1ull << 39) - 65536};
    for (unsigned b = 0; b < 3; ++b) {
        for (unsigned j = 0; j < sizeof sizes / sizeof *sizes; ++j) {
            for (unsigned off = 0; off < 65536; ++off) {
                const uint64_t address = bases[b] + off;
                const unsigned first = (address / 4096) % A64_DIRTY_PAGES;
                const unsigned last = ((address + sizes[j] - 1) / 4096) % A64_DIRTY_PAGES;
                const int visible = !(a64_skip_marks[first / 16] & 1) || !(a64_skip_marks[last / 16] & 1);
                A64_MARK(address, sizes[j]);
                assert(a64_dirty[first] == visible && a64_dirty[last] == visible);
                a64_dirty[first] = a64_dirty[last] = 0;
            }
        }
    }
}
int main(void) {
    check_endpoints();  /* default/startup fallback marks every store */
    filter_on = 1;
    memset(a64_skip_marks, 1, sizeof a64_skip_marks);
    check_endpoints();
    const uint64_t base = 65536;
    A64_MARK(base + 8, 4);  /* data written before the first pool mapping */
    assert(!a64_dirty[16]);
    assert(track_store_range(base + 40, 1024));
    assert(fences == 1);
    for (int i = 0; i < 128; ++i) assert(a64_dirty[i] == (i >= 16 && i < 32));
    memset(a64_dirty, 0, sizeof a64_dirty);
    assert(track_store_range(base + 16, 4096));  /* alias and remap */
    assert(fences == 1 && !a64_dirty[16]);
    check_endpoints();
    fail_fence = 1;
    assert(!track_store_range(2 * base, 1));
    assert(!a64_dirty[32]);
    A64_MARK(2 * base, 1);  /* pending writers publish normally */
    assert(a64_dirty[32]);
    fail_fence = 0;
    assert(track_store_range(2 * base, 1));
    assert(a64_dirty[47]);
    assert(track_store_range(8 * base - 1, UINT64_MAX));
    assert(a64_dirty[127]);
    const int done = fences;
    assert(track_store_range(0, 0) && track_store_range(UINT64_MAX, 1) && fences == done);
    memset(a64_dirty, 0, sizeof a64_dirty);
    check_endpoints();
    return 0;
}
"""


def main():
    nvdrv = (ROOT / "host/nvdrv.c").read_text()
    native = (ROOT / "host/nvn_native.c").read_text()
    enrollment = block(nvdrv, "static int track_store_range(uint64_t guest, uint64_t size) {\n    const", where="host/nvdrv.c")
    assert rtgen.MARK_NATIVE_64.index("__atomic_signal_fence") < rtgen.MARK_NATIVE_64.index("__atomic_load_n")
    initialize = block(native, "NV(nvnMemoryPoolInitialize)", where="host/nvn_native.c")
    assert initialize.index("if (!hos_gpu_track(b->mem") < initialize.index("o->mem = b->mem;")
    assert "if (!track_store_range(h->address + off, sz))" in nvdrv
    assert "if (h && !track_store_range(h->address + offset, length))" in nvdrv
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "filter.c"
        exe = src.with_suffix(".exe")
        src.write_text(PREAMBLE + rtgen.MARK_NATIVE_64 + STATE + enrollment + CASES)
        subprocess.run(["gcc", "-std=c11", "-O2", "-Wall", "-Werror", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("ok: default, mapped endpoints, first mapping, aliases, boundary, failed enrollment and retry")


if __name__ == "__main__":
    main()
