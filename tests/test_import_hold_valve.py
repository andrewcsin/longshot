# SPDX-License-Identifier: GPL-3.0-or-later
"""The idle-import valve hears the RAM hold without a system heap's figure (gpu/vk/vk_memory.cpp imports_give_back).

Where the driver gives no system heap budget (no VK_EXT_memory_budget), imports_give_back returned before it read the RAM
hold's shortfall: with the valve on, the hold asked for nothing from the idle imports (BeanBot's review of #3456, L3). The valve
now asks the heap's watermarks only with the figure, and the hold's shortfall either way.

Cuts the valve from the heap's figure to the hold's want out of the source, compiles it with stand-ins (the heap's figure, the
hold's shortfall and its sequence) and the real retired_give_back.h and linux_pressure.h, and checks what each asks for.

python -I -B tests/test_import_hold_valve.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
START = "    uint64_t used = 0, budget = 0;\n    // (no system heap's figure"
END = "    const bool for_hold = hold_want > want;"

FIXTURE = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "gpu/vk/linux_pressure.h"
#include "gpu/vk/retired_give_back.h"

namespace fixture {
constexpr uint64_t MB = 1ull << 20;
bool heap_known_now = false;
uint64_t heap_used = 0, heap_budget = 0, over_now = 0, over_seq_now = 0, going_now = 0;
bool system_heap_usage(uint64_t* used, uint64_t* budget) {
    if (!heap_known_now) return false;
    *used = heap_used, *budget = heap_budget;
    return true;
}
uint64_t ram_pressure_shortfall(uint64_t* seq) {
    if (seq) *seq = over_seq_now;
    return over_now;
}
retired_give_back::Mode retired_mode() { return retired_give_back::Mode::AT_ONCE; }
void logf(const char*, ...) {}
bool import_heap_pressed = false;
uint64_t dead_import_bytes = 0, evicted_import_bytes = 0;
const bool watermark_given = false;
const int cap_mb = -1, high = 85, low = 70;

struct Wants { uint64_t want, hold_want; };
Wants valve() {
    const uint64_t evicted_going = going_now;
ACTUAL
    return {want, hold_want};
}

int fails = 0;
void check(bool ok, const char* what) {
    if (!ok) std::fprintf(stderr, "FAIL: %s\n", what), fails++;
}
}  // namespace fixture

int main() {
    using namespace fixture;
    Wants w = valve();
    check(!w.want && !w.hold_want, "no figure, no hold: nothing asked");
    over_now = 500 * MB, over_seq_now = 1;
    w = valve();
    check(!w.want && w.hold_want == 500 * MB, "no system heap figure, the RAM hold 500 MB short: the hold's want still asked");
    heap_known_now = true, heap_used = 900 * MB, heap_budget = 1000 * MB, over_now = 0;
    w = valve();
    check(w.want > 0 && !w.hold_want && import_heap_pressed, "a system heap past its watermark: the heap's want");
    going_now = 200 * MB;
    w = valve();
    check(!w.want, "past its watermark, but 200 MB on its way back already: settled under it, nothing more asked");
    going_now = 0, over_now = 300 * MB, over_seq_now = 2;
    w = valve();
    check(w.want > 0 && w.hold_want == 300 * MB, "the heap past its watermark and the RAM hold short at once: both asked");
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cxx", default="g++")
    args = ap.parse_args()
    memory = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    valve_at = memory.index("void imports_give_back() {")
    start, end = memory.find(START, valve_at), memory.find(END, valve_at)
    if start < 0 or end < start:
        print("FAIL source: imports_give_back no longer reads the heap's figure, then the hold's want, as this check cuts them")
        return 1
    cut = memory[start:end]
    with tempfile.TemporaryDirectory(prefix="import-hold-valve-") as tmp:
        src, exe = Path(tmp) / "valve.cpp", Path(tmp) / "valve.exe"
        src.write_bytes(FIXTURE.replace("ACTUAL", cut).encode("utf-8"))
        build = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), "-o", str(exe),
                                str(src)], capture_output=True, text=True, timeout=120)
        if build.returncode:
            print("FAIL build:\n" + build.stdout + build.stderr)
            return 1
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        sys.stdout.write(run.stdout + run.stderr)
        if run.returncode:
            return 1
    print("PASS: the idle-import valve asks for the RAM hold's shortfall with no system heap figure, and the heap's want with one")
    return 0


if __name__ == "__main__":
    sys.exit(main())
