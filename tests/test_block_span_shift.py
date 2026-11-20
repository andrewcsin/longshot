"""A sparse mirror's block span by shifts for a power-of-two block (gpu/vk/sparse_mirror.h block_span).

block_span (the blocks [off, off + size) reaches) made two 64-bit divisions a call, on the bindings' path; a Vulkan
block (the buffer's sparse alignment) is always a power of two, and it now shifts for one, dividing otherwise. The
header is compiled and block_span run over 200,000 random spans, blocks of every power of two up to 2^39 and others,
block counts and empty spans, against the two divisions it was. The source must still have the shift path.

python -I -B tests/test_block_span_shift.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include "sparse_mirror.h"
static int bad;
static void check(bool ok, const char* what) { if (!ok && bad++ < 10) std::printf("FAIL: %s\n", what); }
int main() {
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    auto rnd = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed; };
    for (int round = 0; round < 200000; round++) {
        const uint64_t r = rnd();
        const uint64_t block = r % 3 ? 1ull << (r >> 2) % 40 : 1 + (r >> 8) % 100000;   // (powers of two, and others)
        const uint64_t off = rnd() >> (r % 40), size = r % 7 ? rnd() >> (20 + r % 40) : 0;
        const size_t nb = (size_t)(rnd() % 5000);
        size_t a, e;
        sparse_mirror::block_span(off, size, block, nb, &a, &e);
        const size_t wa = (size_t)std::min<uint64_t>(off / block, nb);
        const size_t we = size ? (size_t)std::min<uint64_t>((off + size + block - 1) / block, nb) : wa;
        check(a == wa && e == we, "block_span: as the divisions");
    }
    if (!bad) std::puts("ok");
    return bad != 0;
}
"""


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    header = (ROOT / "gpu" / "vk" / "sparse_mirror.h").read_text(encoding="utf-8")
    span = block(header, "inline void block_span(")
    if "if (block && !(block & (block - 1))) {" not in span or ">> sh" not in span:
        raise SystemExit("FAIL: block_span divides for a power-of-two block")
    with tempfile.TemporaryDirectory(prefix="block-span-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"), str(c), "-o", str(exe)],
                       check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit("FAIL: block_span")
    print("PASS: block_span by shifts gives the blocks the divisions gave")


if __name__ == "__main__":
    main()
