"""The game the Insert menu's Restart now starts again comes to the front (Windows).

Restart now closes the game's window (host/display.c, `WM_APP + 9`) and the builder, a process with no window, starts
the game again once it has exited. Windows lets a process take the foreground only when the foreground process allows
it, so the new game's window opened behind (the log: `hid: game window not in front (foreground window: process 0)`)
and, with Controller in background off, the pad did nothing until a click. The old game is still the foreground
process when the restart is asked: it allows the next one (`AllowSetForegroundWindow`) before it hides its window. A
close by the player (`WM_CLOSE`) starts nothing, and hands the foreground to nobody.

The window procedure's restart and close cases are cut out of host/display.c and compiled with stand-ins that record
the calls they make.

python -I -B tests/test_restart_foreground.py [--cc gcc]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void *HWND;
typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef unsigned long long WPARAM;
typedef long long LPARAM, LRESULT;
typedef int BOOL;
#define WM_APP 0x8000
#define WM_CLOSE 0x0010
#define SW_HIDE 0
#define ASFW_ANY ((DWORD)-1)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static char calls[512];
static void call(const char *what) { strcat(calls, what); strcat(calls, " "); }
static void hos_restart_ask(void) { call("restart_ask"); }
static void mouse_capture(HWND w, int on) { (void)w; call(on ? "capture" : "release"); }
static BOOL ShowWindow(HWND w, int how) { (void)w; call(how == SW_HIDE ? "hide" : "show"); return 1; }
static void rx_close_asked(void) { call("close_asked"); }
static void hos_window_closed_exit(void) { call("exit"); }
static BOOL AllowSetForegroundWindow(DWORD pid) { call(pid == ASFW_ANY ? "allow_any" : "allow_pid"); return 1; }
static LRESULT proc(HWND w, UINT msg) {
    switch (msg) {
    @CASES@
    }
    return -1;
}
static const char *after(const char *what) { const char *at = strstr(calls, what); return at ? at : ""; }
int main(void) {
    HWND w = (HWND)1;
    (void)hos_restart_ask; (void)AllowSetForegroundWindow;
    CHECK(proc(w, WM_APP + 9) == 0);
    printf("Restart now: %s\n", calls);
    CHECK(strstr(calls, "allow_any") != NULL);              /* the next game may come to the front */
    CHECK(strstr(after("allow_any"), "hide") != NULL);      /* allowed while this window is still in front */
    CHECK(strstr(after("allow_any"), "exit") != NULL);
    calls[0] = 0;
    CHECK(proc(w, WM_CLOSE) == 0);
    printf("close: %s\n", calls);
    CHECK(strstr(calls, "allow") == NULL);                  /* the player's close starts nothing: nobody is allowed */
    CHECK(strstr(calls, "hide") != NULL && strstr(calls, "exit") != NULL);
    printf("PASS: Restart now lets the next game come to the front, a close does not\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    src = (ROOT / "host" / "display.c").read_text(encoding="utf-8")
    cases = between(src, "    case WM_APP + 9:", "\n    }\n    return DefWindowProcA(w, msg, wp, lp);")
    if "case WM_CLOSE:" not in cases:
        raise SystemExit("display.c: the restart case no longer falls through to WM_CLOSE: update this check")
    with tempfile.TemporaryDirectory(prefix="restart-foreground-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(FIXTURE.replace("@CASES@", cases), encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o",
                        str(exe)], check=True)
        r = subprocess.run([str(exe)])
        if r.returncode:
            raise SystemExit("FAIL: see above")


if __name__ == "__main__":
    main()
