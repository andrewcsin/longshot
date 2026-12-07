"""The render target pool's default bound (gpu/vk/target_pool.h): a twelfth of the driver's allowance, from 256 to 768 MB.

Compiles the header with a small fixture and checks the bound at the allowances it is meant for: unknown (0) and small cards stay
at the old 256 MB, an 8 GB card's allowance gets about a twelfth, a 12 GB card's and anything larger 768 MB.

python tests/test_target_pool_cap.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "clang++"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <cstdio>
#include "target_pool.h"
using mkwvk::target_pool::default_mb;
static int fails;
static void expect(unsigned long long allowed_mb, unsigned long long want) {
    const unsigned long long got = default_mb(allowed_mb << 20);
    if (got != want) { std::printf("FAIL: allowance %llu MB: %llu MB, expected %llu\n", allowed_mb, got, want); fails++; }
}
int main() {
    if (default_mb(0) != 256) { std::printf("FAIL: an unknown allowance: %llu MB\n", (unsigned long long)default_mb(0)); fails++; }
    expect(2048, 256);    // (a 4 GB laptop card's allowance and less: the old bound)
    expect(3300, 275);
    expect(7000, 583);    // (an 8 GB card)
    expect(9500, 768);    // (a 12 GB card with other programs open)
    expect(11229, 768);
    expect(23000, 768);   // (a 24 GB card: no more than 768)
    // (RX_VK_TARGET_POOL_HOLD_USE unset, 1 or X,Y,p,R,B: the hold by use and size with its defaults or those; =0 the fixed hold)
    using mkwvk::target_pool::use_mode;
    using mkwvk::target_pool::use_params;
    const auto check = [](bool v, const char* what) { if (!v) { std::printf("FAIL: %s\n", what); fails++; } };
    check(use_mode(nullptr) && use_mode("") && use_mode("1") && use_mode("500,100") && !use_mode("0"),
          "the hold by use and size by default; RX_VK_TARGET_POOL_HOLD_USE=0 the fixed hold");
    const auto d = use_params(nullptr);
    check(d.x == 500 && d.y == 100 && d.p == 2.0 && d.r == 16ull << 20 && d.b == 10.0, "its defaults: 500, 100, 2, 16 MB, 10");
    const auto one = use_params("1");
    check(one.x == 500 && one.y == 100 && one.p == 2.0 && one.r == 16ull << 20 && one.b == 10.0, "=1: its defaults, not a window of 1");
    const auto some = use_params("1000,300");
    check(some.x == 1000 && some.y == 300 && some.p == 2.0 && some.r == 16ull << 20, "values left out keep their defaults");
    const auto all = use_params("250,50,1.5,4,2");
    check(all.x == 250 && all.y == 50 && all.p == 1.5 && all.r == 4ull << 20 && all.b == 2.0, "all five read");
    const auto odd = use_params("0,-5,2,0,0.5");
    check(odd.x == 1 && odd.y == 100 && odd.r == 0 && odd.b == 1.0, "X at least 1, a negative value ignored, R 0 no boost, B at least 1");
    if (!fails) std::puts("PASS: the render target pool's default bound is a twelfth of the allowance, 256 to 768 MB; the hold by "
                          "use and size's switches");
    return fails ? 1 : 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++", help="C++ compiler")
    a = p.parse_args()
    cxx = shutil.which(a.cxx)
    if not cxx:
        raise SystemExit("test_target_pool_cap: no C++ compiler %r (pass --cxx)" % a.cxx)
    with tempfile.TemporaryDirectory(prefix="target-pool-cap-") as temp:
        d = Path(temp)
        src, exe = d / "fixture.cpp", d / "fixture.exe"
        src.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([cxx, "-std=c++17", "-O2", "-I", str(ROOT / "gpu" / "vk"), str(src), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        print(result.stdout, end="")
        if result.returncode:
            raise SystemExit("test_target_pool_cap: failed")


if __name__ == "__main__":
    main()
