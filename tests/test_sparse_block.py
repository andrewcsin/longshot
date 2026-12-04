"""The sparse VRAM mirrors' block (gpu/vk/vk_vma.cpp sparse_block_for): RX_VK_SPARSE_BLOCK_KB rounded up to a power of two,
at least the driver's alignment for sparse buffers (VMA takes it as an alignment), the driver's own with 0, never over 8 MB (the #1622 cut of an unbind); unset, 256 KB
on RADV and the driver's own on any other driver. RADV's
4 KB block gave ~240,000 blocks, each its own allocation and bind range, and an area change bound and unbound ~100,000 of them
in 10 s on a Steam Machine; 64 KB is 16 times fewer, and 256 KB cut the binds' time a minute from 320 to 38 ms there. Each case runs in a process of its own (the switch is read once).

python -I -B tests/test_sparse_block.py [--cxx c++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

PREFIX = r"""
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
namespace mkwvk {   // (the renderer's logf is mkwvk's, not the math library's)
static int logs;
static void logf(const char*, ...) { logs++; }
"""

MAIN = r"""
}  // namespace mkwvk
using namespace mkwvk;
int main(int argc, char** argv) {
    (void)argc;
    const uint64_t driver = strtoull(argv[1], nullptr, 10);
    const bool radv = argv[2][0] == '1';
    const uint64_t b = sparse_block_for(driver, radv);
    if (sparse_block_for(driver, radv) != b || logs != 1) return 2;   /* (the same block every time, logged once) */
    printf("%llu\n", (unsigned long long)b);
    return 0;
}
"""

CASES = [   # (RX_VK_SPARSE_BLOCK_KB or None, the driver's alignment, RADV, the block)
    (None, 4096, True, 262144),         # RADV: 256 KB
    (None, 65536, False, 65536),        # another driver: its own, as before
    (None, 4096, False, 4096),          # (whatever its alignment)
    ("0", 4096, True, 4096),            # the driver's own, as before
    ("64", 4096, True, 65536),          # 64 KB asked
    ("256", 65536, False, 262144),      # asked on another driver: as asked
    (None, 1048576, True, 1048576),     # one that asks more: never under the driver's
    ("100", 4096, True, 131072),        # 100 KB: the next power of two, 128 KB
    ("100", 65536, False, 131072),      # (on another driver's 64 KB too)
    ("300", 4096, True, 524288),        # 300 KB: 512 KB
    ("3", 65536, False, 65536),         # under the driver's alignment: the driver's
    ("65536", 4096, True, 8 << 20),     # 64 MB asked: 8 MB at most
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    body = block(source, "static uint64_t sparse_block_for(uint64_t driver_alignment, bool radv)")
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        (t / "block.cpp").write_text(PREFIX + body + MAIN, encoding="utf-8")
        exe = t / "block"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(t / "block.cpp"), "-o", str(exe)], check=True)
        for kb, driver, radv, want in CASES:
            env = {k: v for k, v in os.environ.items() if k != "RX_VK_SPARSE_BLOCK_KB"}
            if kb is not None:
                env["RX_VK_SPARSE_BLOCK_KB"] = kb
            r = subprocess.run([str(exe), str(driver), "1" if radv else "0"], capture_output=True, text=True, env=env)
            got = int(r.stdout) if r.returncode == 0 and r.stdout.strip() else None
            if got != want:
                raise SystemExit("FAIL: RX_VK_SPARSE_BLOCK_KB=%s, the driver's %d, RADV %s: the block %s, wanted %d (exit %d)"
                                 % (kb, driver, radv, got, want, r.returncode))
    print("PASS: the sparse block is 256 KB on RADV, the driver's own elsewhere, or the asked size; a power of two, at least the driver's alignment, 8 MB at most")


if __name__ == "__main__":
    main()
