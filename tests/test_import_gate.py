"""One driver import at a time, the replay's own first (the map-change proposal 04's B2; gpu/vk/import_gate.h, RX_VK_IMPORT_GATE).

An import commits the guest pages, asks the driver what the pointer can be imported as and allocates over it: 5-45 ms alone, and
80-127 ms in the prefetch's notes when the background imports' thread imported beside the replay. import_pool now takes a turn
of one gate for that driver half: the replay's imports (the synchronous path, and the mirrors' trim) ask first, and the
background thread takes a turn only while none asks, so the replay waits at most for the one import under way.
tests/import_gate_test.cpp runs the gate on real threads; the rest checks the wiring in the source.

python -I -B tests/test_import_gate.py [--cxx clang++] [--source <tree>]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402


def in_order(where, text, needles):
    at = -1
    for needle in needles:
        i = text.find(needle, at + 1)
        if i < 0:
            raise SystemExit("FAIL: %s does not have, after the one before: %s" % (where, needle))
        at = i


def source_checks(src):
    memory = (src / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    # (the turn after the refusals that ask no driver (a held range, one past the limit), and before the commit: to the end)
    pool = block(memory, "bool import_pool(uint64_t lo, uint64_t hi, Pool& p) {")
    in_order("vk_memory.cpp: import_pool()", pool, [
        "if (import_on_hold(lo, hi)) return false;",
        "if (hi <= lo || hi - lo > max_import_size) {",
        "const import_gate::Turn turn(imports_gate, import_bg_thread, import_gate_on());",
        "VirtualAlloc(ptr, (SIZE_T)bytes, MEM_COMMIT, PAGE_READWRITE)",
        "vkGetMemoryHostPointerPropertiesEXT(",
        "vkAllocateMemory(dev.device, &ai, nullptr, &p.memory);",
    ])
    if pool.count("import_gate::Turn") != 1:
        raise SystemExit("FAIL: import_pool takes the gate's turn more than once")
    # (the background thread's imports are the ones that wait; every other caller of import_pool is the replay's)
    bg = block(memory, "void bg_main() {")
    in_order("vk_memory.cpp: bg_main()", bg, ["import_bg_thread = true;", "for (;;) {", "import_pool(r.first, r.second, p);"])
    if memory.count("import_bg_thread = true;") != 1:
        raise SystemExit("FAIL: a thread other than the background imports' marks itself as theirs")
    if "thread_local bool import_bg_thread = false;" not in memory:
        raise SystemExit("FAIL: import_bg_thread is not the thread's own")
    # (the gate's test hook is the tests' alone: nothing in the renderer sets it)
    if "after_background_look" in memory:
        raise SystemExit("FAIL: vk_memory.cpp sets the import gate's test hook")
    on = block(memory, "bool import_gate_on() {")
    if 'getenv("RX_VK_IMPORT_GATE")' not in on or "!e || atoi(e) != 0" not in on:
        raise SystemExit("FAIL: import_gate_on is not RX_VK_IMPORT_GATE, on unless set to 0")
    switches = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_IMPORT_GATE, kill, bool," not in switches:
        raise SystemExit("FAIL: switches.def has no RX_VK_IMPORT_GATE row")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--source", type=Path, default=ROOT)
    a = p.parse_args()
    source_checks(a.source)
    with tempfile.TemporaryDirectory(prefix="import-gate-") as temp:
        exe = Path(temp) / "import-gate"
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(a.source / "gpu/vk"),
                        str(ROOT / "tests/import_gate_test.cpp"), "-o", str(exe)], check=True)
        if subprocess.run([str(exe)], timeout=60).returncode:
            raise SystemExit("FAIL: tests/import_gate_test.cpp")
    print("the driver's imports one at a time, the replay's first: ok")


if __name__ == "__main__":
    main()
