"""The Windows sandbox's diagnosis of a confined game that could not be loaded (host/sandbox_diag_windows.c), run for real
under Wine: a program watched as its debugger whose DLL's initialisation says no (the report names that DLL), one whose
DLL faults in it, one whose DLL loads a second DLL from its initialisation before it says no (the first is named, not the
one loaded last), and one that reaches main. Wine has no AppContainer and no loader snaps: the confined start and the
loader's own lines are a Windows run's (docs/dev/reference/sandbox.md#windows).

Needs LONGSHOT_MINGW (llvm-mingw's folder) and wine.

    python -I -B tests/test_sandbox_diag_wine.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_SKIP = {"windows": "runs a Windows program under Wine on Linux"}

DLL = r"""
#include <windows.h>
BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) {
    (void)h, (void)r;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
#if defined(LOADS)
    if (!LoadLibraryW(L"second.dll")) return TRUE;
#endif
#if defined(FAULTS)
    *(volatile int *)0 = 1;
#endif
    return RESULT;
}
__declspec(dllexport) int marker(void) { return 1; }
"""
TARGET = r"""
#include "sandbox_win_diag.h"
__declspec(dllimport) int marker(void);
int main(void) { return marker() ? SBXW_PROBE_EXIT : 1; }
"""
HARNESS = r"""
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "sandbox_diag_windows.h"
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si), si.cb = sizeof si;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!CreateProcessA(argv[1], NULL, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &si, &pi)) return 3;
    static SbxwDiag d;
    static char out[SBXW_DIAG_REPORT];
    hos_sbx_diag_watch(pi.hProcess, pi.dwProcessId, 30000, &d);
    char win[MAX_PATH];
    GetWindowsDirectoryA(win, MAX_PATH);
    sbxw_diag_report(&d, win, "Z:\\nowhere", out, sizeof out);
    printf("reached %d exit 0x%08x\n%s", sbxw_diag_reached(&d), (unsigned)d.exit_code, out);
    return 0;
}
"""


def check(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def main():
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    wine = shutil.which("wine")
    if not clang or not clang.exists() or not wine:
        print("SKIP: needs LONGSHOT_MINGW and wine")
        return
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "dll.c").write_text(DLL, encoding="utf-8")
        (tmp / "target.c").write_text(TARGET, encoding="utf-8")
        (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")

        def cc(*args):
            subprocess.run([str(clang), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), *args],
                           cwd=tmp, check=True, timeout=120)

        cc("harness.c", str(ROOT / "host/sandbox_diag_windows.c"), "-o", "harness.exe")
        env = dict(os.environ, WINEDEBUG="-all", WINEPREFIX=str(tmp / "prefix"), WINEDLLOVERRIDES="mscoree,mshtml=")

        def run(name, **kinds):
            d = tmp / name
            d.mkdir()
            for dll, flags in kinds.items():
                cc("-shared", *flags, str(tmp / "dll.c"), "-o", str(d / (dll + ".dll")),
                   "-Wl,--out-implib," + str(d / (dll + ".lib")))
            cc("target.c", str(d / "first.lib"), "-o", str(d / "target.exe"))
            r = subprocess.run([wine, str(tmp / "harness.exe"), str(d / "target.exe")], cwd=d, env=env,
                               capture_output=True, text=True, errors="replace", timeout=180)
            check(r.returncode == 0, "%s: the harness ended with %d: %s" % (name, r.returncode, r.stderr[-500:]))
            return r.stdout.replace("\r", "")

        try:
            good = run("good", first=["-DRESULT=TRUE"])
            check("reached 1" in good and "reached the game's main" in good, "a program that loads reaches main:\n" + good)
            refused = run("refused", first=["-DRESULT=FALSE"])
            check("reached 0 exit 0xc0000142" in refused and "first.dll (another program's) failed to initialise" in refused,
                  "the DLL that said no is named:\n" + refused)
            faults = run("faults", first=["-DRESULT=TRUE", "-DFAULTS"])
            check("reached 0" in faults and "first.dll" in faults.split("loaded ")[0] and "exception 0xc0000005 at first.dll+" in faults,
                  "the DLL that faulted is named:\n" + faults)
            nested = run("nested", second=["-DRESULT=TRUE"], first=["-DRESULT=FALSE", "-DLOADS"])
            check("first.dll (another program's) failed to initialise" in nested,
                  "the DLL that said no is named, not the one it loaded:\n" + nested)
        finally:
            subprocess.run(["wineserver", "-k"], env=env, capture_output=True, timeout=60)
    print("PASS: the sandbox's diagnosis names the DLL whose initialisation failed, under Wine")


if __name__ == "__main__":
    main()
