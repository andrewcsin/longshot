"""macOS prepares the shaders on every usable CPU (gpu/vk/prepare_workers.h kEveryCpu, vk_progcache.cpp prepare_cpus).

The preparation's first part (vk_draw.cpp prepare_run) runs on half the CPUs elsewhere, for reasons of Windows' heap and of
in-process driver compilers that froze PCs at High priority. On the Mac the driver's compiles run in Metal's compiler service,
out of the process, and with a pipeline cache per worker 16 threads compiled 35-61 % more pipelines a second than 8 in a
synthetic MoltenVK benchmark on an M4 Max. Checked here, with the real prepare_workers.h and prepare_cpus() cut from the source:
- prepare_cpus() as the source has it, on this compiler's target: 16 workers of 16 usable CPUs on macOS, 8 (half) elsewhere;
- count(..., every = true) is every usable CPU, at least half_cpus and 1, at most kMaxWorkers, whatever the heap or memory;
  without it the count is as before (half; the segment heap's rule);
- kEveryCpu is true where __APPLE__ is defined and false elsewhere (this compiler's own target is checked; the other side is
  read from the header's one #if);
- prepare_cpus() passes kEveryCpu: run with it true it gives every usable CPU (16 of 16 on the M4 Max, half 8), with it false
  half the CPUs (and the segment heap's rule), as before.

No Vulkan, GPU or game. python -I -B tests/test_prepare_every_cpu.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def block(text, marker):
    if text.count(marker) != 1:
        raise SystemExit("FAIL: expected one %r" % marker)
    at = text.index(marker)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


FIXTURE = r"""
#include <cstdint>
#include <cstdio>
#include "prepare_workers.h"
using prepare_workers::count;
using prepare_workers::kMaxWorkers;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static unsigned fake_half = 8, fake_usable = 16;
static bool fake_segment = false, fixture_every = false;
namespace mkwvk {
unsigned half_cpus() { return fake_half; }
unsigned usable_cpus() { return fake_usable; }
bool segment_heap() { return fake_segment; }
@@PREPARE_CPUS@@
}
int main() {
    // every: each usable CPU, whatever the heap and the memory
    CHECK(count(8, 16, 0, false, true) == 16);
    CHECK(count(8, 16, 1 << 30, true, true) == 16);
    CHECK(count(4, 8, 0, false, true) == 8);
    CHECK(count(1, 1, 0, false, true) == 1);
    CHECK(count(0, 0, 0, false, true) == 1);
    CHECK(count(40, 80, 0, false, true) == kMaxWorkers);
    CHECK(count(6, 4, 0, false, true) == 6);   // (never fewer than half_cpus, as given)
    // without it: as before
    CHECK(count(8, 16, 0, false) == 8 && count(8, 16, 0, false, false) == 8);
    CHECK(count(6, 12, 10 * 1024, true, false) == 12);
    CHECK(count(6, 12, 0, true) == 6);
    // this compiler's target
    CHECK(prepare_workers::kEveryCpu == EXPECT_EVERY);
    // prepare_cpus passes kEveryCpu (fixture_every stands in for it): the M4 Max, 16 usable, half 8
    fixture_every = true;
    CHECK(mkwvk::prepare_cpus() == 16);
    fake_half = 4, fake_usable = 6;
    CHECK(mkwvk::prepare_cpus() == 6);
    fixture_every = false;
    CHECK(mkwvk::prepare_cpus() == 4);
    fake_half = 8, fake_usable = 16;
    CHECK(mkwvk::prepare_cpus() == 8);
    if (failures) return std::printf("%d checks failed\n", failures), 1;
    std::printf("ok: every usable CPU with kEveryCpu (this target: %d), half the CPUs without it\n", (int)prepare_workers::kEveryCpu);
    return 0;
}
"""

# (prepare_cpus as the source has it, on this compiler's target: the M4 Max's 16 usable CPUs, half 8. Runs on any tree, so the
# code before kEveryCpu fails here by its count)
NATIVE = r"""
#include <cstdint>
#include <cstdio>
#include "prepare_workers.h"
namespace mkwvk {
unsigned half_cpus() { return 8; }
unsigned usable_cpus() { return 16; }
bool segment_heap() { return false; }
@@PREPARE_CPUS@@
}
int main() {
    const unsigned n = mkwvk::prepare_cpus(), want = EXPECT_EVERY ? 16 : 8;
    std::printf("%s: prepare_cpus() = %u workers of 16 usable CPUs (half 8); want %u\n", EXPECT_EVERY ? "macOS" : "not macOS", n, want);
    return n == want ? 0 : 1;
}
"""


def compile_run(cxx, text, defines, name, fails):
    with tempfile.TemporaryDirectory(prefix="prepare-every-cpu-") as tmp:
        src, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture.exe"
        src.write_text(text, encoding="utf-8")
        r = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror"] + defines + ["-I" + str(VK), str(src), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            print(r.stdout + r.stderr)
            fails.append("the %s did not compile" % name)
            return
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            fails.append("the %s failed" % name)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    fails = []
    header = (VK / "prepare_workers.h").read_text(encoding="utf-8")
    if "#if defined(__APPLE__)\nconstexpr bool kEveryCpu = true;\n#else\nconstexpr bool kEveryCpu = false;\n#endif" not in header:
        fails.append("prepare_workers.h: kEveryCpu is not true on __APPLE__ alone")
    cache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    native = block(cache, "unsigned prepare_cpus() {").replace("#ifdef _WIN32", "#if 0")
    body = block(cache, "unsigned prepare_cpus() {")
    if "prepare_workers::kEveryCpu" not in body:
        fails.append("prepare_cpus does not pass kEveryCpu")
    body = body.replace("prepare_workers::kEveryCpu", "fixture_every")
    # (Windows' free-memory read is for the segment heap's rule, tests/test_prepare_workers.py)
    body = body.replace("#ifdef _WIN32", "#if 0")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    run = block(draw, "bool prepare_run(void (*progress)(size_t done, size_t total), bool background, bool refresh_states) {")
    if "prepare_workers::kEveryCpu ?" not in run:
        fails.append("prepare_run's log line does not say macOS prepares on every CPU")
    # (__APPLE__: the compiler's own; on any other target the header's #else, read above)
    probe = subprocess.run([a.cxx, "-dM", "-E", "-x", "c++", "-"], input="", capture_output=True, text=True, timeout=60)
    expect = "-DEXPECT_EVERY=" + ("true" if "#define __APPLE__ " in probe.stdout else "false")
    compile_run(a.cxx, NATIVE.replace("@@PREPARE_CPUS@@", native), [expect], "count on this target", fails)
    compile_run(a.cxx, FIXTURE.replace("@@PREPARE_CPUS@@", body), [expect], "fixture", fails)
    for f in fails:
        print("FAIL: " + f)
    if fails:
        return 1
    print("PASS: the preparation runs on every usable CPU on macOS (%s), half the CPUs elsewhere as before" % platform.system())
    return 0


if __name__ == "__main__":
    sys.exit(main())
