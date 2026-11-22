"""A fresh swapchain asks for another image count than the one before had (#1482, gpu/vk/swapchain_fresh.h).

On AMD's Windows driver a swapchain made with the one before handed over at the same size and image count took over its
held image, and the picture stayed frozen until F11. create_swapchain_fresh lets the one before go first and asks for
another count: fresh_image_count. Checked, with the header compiled as it is:

- the count create_swapchain wants when it already differs from the one before's, or there was none;
- one more where the surface allows it (no most, or under it);
- one fewer at the surface's most, never under its least;
- the count wanted when the surface allows only one.

No GPU.

python -I -B tests/test_swapchain_fresh.py [--cxx clang++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

CHECK = r'''
#include "swapchain_fresh.h"
#include <cstdio>
int problems = 0;
void expect(uint32_t got, uint32_t want, const char* what) {
    if (got != want) ++problems, std::printf("FAIL: %s: %u, not %u\n", what, got, want);
}
int main() {
    expect(fresh_image_count(4, 0, 2, 16), 4, "no swapchain before: the count wanted");
    expect(fresh_image_count(6, 4, 2, 16), 6, "the count wanted already differs from the one before's");
    expect(fresh_image_count(6, 6, 2, 16), 7, "the same count as before, the surface allows more: one more");
    expect(fresh_image_count(6, 6, 2, 0), 7, "the same count as before, no most: one more");
    expect(fresh_image_count(8, 8, 2, 8), 7, "the same count as before at the surface's most: one fewer");
    expect(fresh_image_count(3, 3, 3, 3), 3, "a surface with one count only: the count wanted");
    expect(fresh_image_count(7, 7, 2, 16), 8, "after a fresh 7 (6 before): the next fresh one differs again");
    if (problems) return 1;
    std::printf("PASS: a fresh swapchain asks for another image count than the one before had, within the surface's\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="swapchain-fresh-") as temp:
        cpp, exe = Path(temp) / "check.cpp", Path(temp) / "check.exe"
        cpp.write_text(CHECK, encoding="utf-8")
        c = subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/vk"), str(cpp), "-o",
                            str(exe)])
        if c.returncode:
            print("FAIL: the check does not compile")
            raise SystemExit(1)
        raise SystemExit(subprocess.run([str(exe)], timeout=60).returncode)


if __name__ == "__main__":
    main()
