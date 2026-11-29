"""Intel XeLL's row (gpu/vk/menu/framegen.cpp, the Direct3D 12 back end's: d3d_menu.cpp xell_available, xell_locked), game-free.

While XeSS Frame Generation runs it paces the frames through XeLL, which is on then whatever the row holds: the row is
locked (xell_locked's reason). It still read the stored value, so with intel_xell=0 it said Off while XeLL ran, and its line
was Off's ("The game as without it."). Now, as a locked row reads (menu/intel.cpp hn_intel_compiles: its line is the reason):

- locked, the row reads On for either stored value, and its line is xell_locked's reason;
- not locked, it reads the stored value, and its line is that value's own, as before (the Vulkan back end's xell_locked is
  always nullptr: nothing changes there);
- past its line (variant 1 and on) it has none, locked or not: measure_help's room for the row is the line alone.

tx_xell and hn_xell are cut from framegen.cpp and compiled with a stand-in xell_locked.

    python -I -B tests/test_d3d12_xell_row.py --cxx clang++
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
FRAMEGEN = ROOT / "gpu" / "vk" / "menu" / "framegen.cpp"
REASON = "On while XeSS Frame Generation runs, which paces the frames through it."   # (d3d_menu.cpp xell_locked's)

HARNESS = r"""
#include <cstdio>
#include <cstring>

const char* locked_why = nullptr;   // (d3d_menu.cpp xell_locked: the reason while XeSS-FG runs, else nullptr)
const char* xell_locked() { return locked_why; }

@tx_xell@
@hn_xell@

int bad = 0;
void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), bad++;
}
bool same(const char* a, const char* b) { return a && b && !std::strcmp(a, b); }

int main() {
    const char* off_line = hn_xell(0, 0);
    const char* on_line = hn_xell(1, 0);
    expect(off_line && on_line && !same(off_line, on_line), "not locked: Off and On have no lines of their own");
    expect(same(tx_xell(0), "Off") && same(tx_xell(1), "On"), "not locked: the row does not read its value");
    expect(same(hn_xell(0, -1), off_line) && same(hn_xell(1, -1), on_line), "not locked: the line is not the value's");
    expect(!hn_xell(0, 1) && !hn_xell(1, 1), "not locked: a line past the first");

    locked_why = "@reason@";
    expect(same(tx_xell(0), "On"), "locked, 0: the row reads Off, not On");
    expect(same(tx_xell(1), "On"), "locked, 1: the row does not read On");
    for (int v = 0; v <= 1; v++) {
        expect(same(hn_xell(v, -1), locked_why), "locked: the line shown is not xell_locked's reason");
        expect(same(hn_xell(v, 0), locked_why), "locked: the first variant is not xell_locked's reason");
        expect(!hn_xell(v, 1), "locked: a line past the first (measure_help's room)");
    }
    if (!bad) std::printf("ok: XeLL's row reads On with xell_locked's reason while locked, its value otherwise\n");
    return bad ? 1 : 0;
}
"""


def harness():
    src = FRAMEGEN.read_text(encoding="utf-8")
    code = HARNESS.replace("@tx_xell@", block(src, "const char* tx_xell(int v) {"))
    code = code.replace("@hn_xell@", block(src, "const char* hn_xell(int v, int variant) {"))
    return code.replace("@reason@", REASON)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="d3d12-xell-row-") as tmp:
        cpp = os.path.join(tmp, "xell_row.cpp")
        exe = os.path.join(tmp, "xell_row.exe" if os.name == "nt" else "xell_row")
        Path(cpp).write_text(harness(), encoding="utf-8")
        r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Werror", cpp, "-o", exe], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            print("FAIL: tx_xell and hn_xell did not compile")
            return 1
        r = subprocess.run([exe], capture_output=True, text=True)
        print(r.stdout, end="")
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
