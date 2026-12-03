"""The sparse VRAM mirrors' block (gpu/vk/vk_vma.cpp sparse_block_for): RX_VK_SPARSE_BLOCK_KB (64) rounded up to a multiple of
the driver's alignment for sparse buffers, the driver's own with 0, never over 8 MB (the #1622 cut of an unbind). RADV's
4 KB block gave ~240,000 blocks, each its own allocation and bind range, and an area change bound and unbound ~100,000 of them
in 10 s on a Steam Machine; 64 KB is 16 times fewer. Each case runs in a process of its own (the switch is read once).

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
    const uint64_t b = sparse_block_for(driver);
    if (sparse_block_for(driver) != b || logs != 1) return 2;   /* (the same block every time, logged once) */
    printf("%llu\n", (unsigned long long)b);
    return 0;
}
"""

CASES = [   # (RX_VK_SPARSE_BLOCK_KB or None, the driver's alignment, the block)
    (None, 4096, 65536),          # RADV: 64 KB
    ("0", 4096, 4096),            # the driver's own, as before
    (None, 65536, 65536),         # a driver that asks 64 KB already
    (None, 131072, 131072),       # one that asks more: never under the driver's
    ("100", 4096, 102400),        # 100 KB is 25 of RADV's 4 KB
    ("100", 65536, 131072),       # rounded up to the driver's multiple
    ("65536", 4096, 8 << 20),     # 64 MB asked: 8 MB at most
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    body = block(source, "static uint64_t sparse_block_for(uint64_t driver_alignment)")
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        (t / "block.cpp").write_text(PREFIX + body + MAIN, encoding="utf-8")
        exe = t / "block"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(t / "block.cpp"), "-o", str(exe)], check=True)
        for kb, driver, want in CASES:
            env = {k: v for k, v in os.environ.items() if k != "RX_VK_SPARSE_BLOCK_KB"}
            if kb is not None:
                env["RX_VK_SPARSE_BLOCK_KB"] = kb
            r = subprocess.run([str(exe), str(driver)], capture_output=True, text=True, env=env)
            got = int(r.stdout) if r.returncode == 0 and r.stdout.strip() else None
            if got != want:
                raise SystemExit("FAIL: RX_VK_SPARSE_BLOCK_KB=%s, the driver's %d: the block %s, wanted %d (exit %d)"
                                 % (kb, driver, got, want, r.returncode))
    print("PASS: the sparse block is 64 KB or the asked size, a multiple of the driver's alignment, 8 MB at most")


if __name__ == "__main__":
    main()
