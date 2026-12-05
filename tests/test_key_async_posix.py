"""On Linux the game's held keys (host/game_host.c hos_key_async, behind hos_key_down and hos_key_held) are the window's
keyboard as host/posix/win32_posix.c's GetAsyncKeyState reads it. 5470810334dd made it call itself: at -O2 an endless loop
on the game's thread at its first key read, so a windowed run hung at boot with no frame (a headless one reads no key
while nothing is in front). Game-free: game_host.c's Linux hos_key_async and hos_foreground_ours cut out and compiled
with a stand-in GetAsyncKeyState, run under a time limit: a held key reads 1, a free one 0, and the call returns.

    python -I -B tests/test_key_async_posix.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402
from compiler_command import compiler_command, parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "host/game_host.c's Linux branch; Windows' is host/display.c's"}

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include <stdint.h>
typedef int16_t SHORT;
static int asked;
static SHORT GetAsyncKeyState(int vk) { asked++; return vk == 'W' ? (SHORT)0x8000 : 0; }
@CUT@
int main(void) {
    if (hos_key_async('W') != 1 || hos_key_async('A') != 0 || asked != 2) { printf("FAIL keys %d\n", asked); return 1; }
    printf("ok\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", help="the C compiler (default: CC, else gcc or clang)")
    a = p.parse_args()
    cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang")
    if not cc or not cc[0]:
        raise SystemExit("FAIL: no C compiler (set CC or install gcc or clang)")
    src = (ROOT / "host/game_host.c").read_text(encoding="utf-8")
    cut = block(src, "int hos_key_async(int vk) {", where="host/game_host.c")
    with tempfile.TemporaryDirectory(prefix="key-async-") as tmp:
        c, exe = Path(tmp) / "t.c", Path(tmp) / "t"
        c.write_text(FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        built = subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Werror", str(c), "-o", str(exe)],
                               capture_output=True, text=True, timeout=120)
        if built.returncode:   # (GCC's -Winfinite-recursion says the hang at compile time)
            raise SystemExit("FAIL: host/game_host.c hos_key_async does not compile as a reader of GetAsyncKeyState:\n" +
                             built.stderr[-1500:])
        try:
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
        except subprocess.TimeoutExpired:
            raise SystemExit("FAIL: host/game_host.c hos_key_async never returns (it calls itself: the windowed boot hang)")
        if r.returncode or r.stdout.strip() != "ok":
            raise SystemExit("FAIL: hos_key_async: %s" % (r.stdout + r.stderr).strip())
    print("PASS: hos_key_async reads the window's keyboard (GetAsyncKeyState) and returns")
    return 0


if __name__ == "__main__":
    sys.exit(main())
