"""A sparse mirror's block span by shifts for a power-of-two block (gpu/vk/sparse_mirror.h block_span).

block_span (the blocks [off, off + size) reaches) made two 64-bit divisions a call, on the bindings' path; a Vulkan
block (the buffer's sparse alignment) is always a power of two, and it now shifts for one, dividing otherwise.

- The header is compiled and block_span run over 200,000 random spans (off + size up to 2^64), blocks of every power of
  two up to 2^39 and others, block counts and empty spans, and over edge cases at the top of the 64-bit space written
  out by hand, against an expected span from 128-bit arithmetic (no wrap, nothing shared with block_span).
- block_span, cut from the header, is compiled again with its uint64_t a type that counts divisions, and run with blocks
  given at run time: a power-of-two block takes no division for either end (main's code took two), and every block
  still gives the expected span.

python -I -B tests/test_block_span_shift.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "third_party" / "a64-kit" / "tools"))
from srccut import block  # noqa: E402
import toolchain  # noqa: E402

FIXTURE = r"""
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include "sparse_mirror.h"

static int bad;
static void fail(const char* what, uint64_t off, uint64_t size, uint64_t block, size_t nb, size_t a, size_t e, size_t wa,
                 size_t we) {
    if (bad++ < 10)
        std::printf("FAIL: %s: off %#llx size %#llx block %#llx of %zu: [%zu, %zu), expected [%zu, %zu)\n", what,
                    (unsigned long long)off, (unsigned long long)size, (unsigned long long)block, nb, a, e, wa, we);
}
// (the span from 128-bit arithmetic: off + size + block - 1 does not wrap, and nothing of block_span is used)
static void expect(uint64_t off, uint64_t size, uint64_t block, size_t nb, size_t* a, size_t* e) {
    const unsigned __int128 lo = off / block, hi = ((unsigned __int128)off + size + block - 1) / block;
    *a = (size_t)std::min<unsigned __int128>(lo, nb);
    *e = size ? (size_t)std::min<unsigned __int128>(hi, nb) : *a;
}

// block_span cut from the header, its uint64_t a type that counts the divisions it makes
namespace counted {
static int divisions;
struct U {
    unsigned long long v;
    U(unsigned long long x = 0) : v(x) {}
    operator unsigned long long() const { return v; }
};
template <class T> U operator/(U a, T b) { divisions++; return U(a.v / (unsigned long long)b); }
template <class T> U operator%(U a, T b) { divisions++; return U(a.v % (unsigned long long)b); }
template <class T> U operator+(U a, T b) { return U(a.v + (unsigned long long)b); }
template <class T> U operator-(U a, T b) { return U(a.v - (unsigned long long)b); }
template <class T> U operator&(U a, T b) { return U(a.v & (unsigned long long)b); }
template <class T> U operator>>(U a, T b) { return U(a.v >> (unsigned long long)b); }
template <class T> bool operator<(U a, T b) { return a.v < (unsigned long long)b; }
using uint64_t = U;
%(cut)s
}  // namespace counted

int main() {
    // (edge cases, their spans written out: the top of the 64-bit space, where off + size + block - 1 wraps)
    const uint64_t M = UINT64_MAX, K = 65536;
    struct Edge { uint64_t off, size, block; size_t nb, a, e; } edges[] = {
        {M - 1, 1, K, 8, 8, 8},        {M, 1, 1, 8, 8, 8},          {M - K + 1, K, K, 8, 8, 8},
        {M - 1, 2, K, 1ull << 50, (size_t)(M >> 16), (size_t)(M >> 16) + 1},
        {0, M, K, 8, 0, 8},            {M - 1, 1, 3, 8, 8, 8},      {K - 1, 2, K, 8, 0, 2},
        {3 * K, 0, K, 8, 3, 3},        {7 * K, 4 * K, K, 8, 7, 8},  {0, 1, 1ull << 39, 0, 0, 0},
    };
    for (const Edge& c : edges) {
        size_t a = 0, e = 0;
        sparse_mirror::block_span(c.off, c.size, c.block, c.nb, &a, &e);
        if (a != c.a || e != c.e) fail("edge", c.off, c.size, c.block, c.nb, a, e, c.a, c.e);
        size_t wa = 0, we = 0;
        expect(c.off, c.size, c.block, c.nb, &wa, &we);
        if (wa != c.a || we != c.e) fail("edge (the 128-bit expectation)", c.off, c.size, c.block, c.nb, wa, we, c.a, c.e);
    }
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    auto rnd = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed; };
    for (int round = 0; round < 200000; round++) {
        const uint64_t r = rnd();
        const uint64_t block = r % 3 ? 1ull << (r >> 2) % 40 : 1 + (r >> 8) % 100000;   // (powers of two, and others)
        const uint64_t off = rnd() >> (r % 40);
        uint64_t size = r % 7 ? rnd() >> (r % 5 ? 20 + r % 40 : 0) : 0;
        if (size && size - 1 > UINT64_MAX - off) size = UINT64_MAX - off + 1;   // (off + size up to 2^64)
        const size_t nb = r % 11 ? (size_t)(rnd() % 5000) : (size_t)(rnd() >> 8);
        size_t a, e, wa, we;
        sparse_mirror::block_span(off, size, block, nb, &a, &e);
        expect(off, size, block, nb, &wa, &we);
        if (a != wa || e != we) fail("random", off, size, block, nb, a, e, wa, we);
    }
    // (the cut, with blocks given at run time: no division for a power of two, either end)
    for (int round = 0; round < 20000; round++) {
        const uint64_t r = rnd();
        const bool pow2 = r % 4 != 0;
        const uint64_t block = pow2 ? 1ull << (r >> 2) % 40 : 3 + 2 * ((r >> 8) % 50000);
        const uint64_t off = rnd() >> (r % 50), size = r % 5 ? rnd() >> (16 + r % 48) : 0;
        const size_t nb = (size_t)(rnd() % 5000);
        size_t a = 0, e = 0, wa, we;
        counted::divisions = 0;
        counted::block_span(off, size, block, nb, &a, &e);
        if (pow2 && counted::divisions && bad++ < 10)
            std::printf("FAIL: %d division(s) for block %#llx (off %#llx, size %#llx): a power of two shifts, both ends\n",
                        counted::divisions, (unsigned long long)block, (unsigned long long)off, (unsigned long long)size);
        if (size && size - 1 > UINT64_MAX - off) continue;
        expect(off, size, block, nb, &wa, &we);
        if (a != wa || e != we) fail("the counted cut", off, size, block, nb, a, e, wa, we);
    }
    if (!bad) std::puts("ok");
    return bad != 0;
}
"""


def compiler(given):
    """The C++ compiler, found the same way for a direct run and the suite's (tests/run_all.py runs this check with no
    --cxx, so a compiler outside PATH does not make it skip): --cxx, else CXX, else the configured llvm-mingw's clang++
    (LONGSHOT_MINGW, which run_all.py sets to the clone's llvm-mingw folder), else clang++, g++ or c++ from PATH"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    if toolchain.mingw(host=True):
        c = toolchain.find("clang++", host=True)
        if os.path.isfile(c):
            return c
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("FAIL: no C++ compiler: give --cxx, or set CXX or LONGSHOT_MINGW")


def target_flags(cxx):
    """llvm-mingw's clang (LONGSHOT_MINGW): its target, lld and a static C++ runtime, so the fixture runs without the
    toolchain's DLLs on PATH"""
    if toolchain.mingw(host=True) and "clang" in os.path.basename(cxx).lower():
        return toolchain.native_target(host=True) + toolchain.native_link(host=True)
    return []


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then LONGSHOT_MINGW's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    cxx = compiler(a.cxx)
    header = (ROOT / "gpu" / "vk" / "sparse_mirror.h").read_text(encoding="utf-8")
    cut = block(header, "inline void block_span(").replace("inline void block_span(", "void block_span(", 1)
    with tempfile.TemporaryDirectory(prefix="block-span-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE.replace("%(cut)s", cut), encoding="utf-8")
        subprocess.run([cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", *target_flags(cxx),
                        "-I", str(ROOT / "gpu" / "vk"), str(c), "-o", str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("FAIL: block_span")
    print("PASS: block_span gives the expected blocks, up to 2^64, and shifts for a power-of-two block")


if __name__ == "__main__":
    main()
