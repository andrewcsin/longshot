"""Windows only, no game: the control bridge serves a game the sandbox confined, and its client reaches it. A process in an
AppContainer may make named pipes only in its own namespace (\\\\.\\pipe\\LOCAL\\<name>, which others open as
\\\\.\\pipe\\Sessions\\<n>\\AppContainerNamedObjects\\<the container's SID>\\<name>): the confined game's CreateNamedPipe of
\\\\.\\pipe\\<HOS_CONTROL> was refused (error 5, "control: off"), so dev.py game-tests never saw the game ready and said
"the game did not start" even of a run whose tests passed. #544 (host/control.c pipe_security) let the container
connect to the pipe; this is its making it, and the client finding it.

tests/control_test.c (host/control.c over a fake game, as tests/test_control.py builds it) is started serving
(quitserve <pipe>) inside the game's own AppContainer, Longshot.Game, with no capabilities, as host/sandbox_windows.c
starts the game, by a launcher built here; the folder it runs from is given to the container to read and run. Then
scripts/longshot_bridge.py's Bridge, outside the container, opens the pipe by the name HOS_CONTROL gives, asks status
and quits it:

- the confined bridge serves (it does not exit 3, "could not serve");
- the client reaches it by HOS_CONTROL's plain name and gets a status reply, then quits it, and the server exits 0.

    python -I -B tests/test_control_appcontainer.py [--cc clang]   (Windows, llvm-mingw's clang)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

RUN_ALL_SKIP = {"linux": "Windows' AppContainers: the control pipe a confined game serves"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

LAUNCH = r"""
#define _WIN32_WINNT 0x0A00   /* (AppContainers: Windows 8 and later; the attribute and userenv.h's calls) */
#include <windows.h>
#include <userenv.h>
#include <sddl.h>
#include <stdio.h>
#include <wchar.h>
/* launch sid: the Longshot.Game container's SID; launch <command line>: that command in the container, no capability,
   waited for (a minute at most); its exit code */
int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    PSID sid = NULL;
    HRESULT hr = CreateAppContainerProfile(L"Longshot.Game", L"Longshot", L"Longshot: the game", NULL, 0, &sid);
    if (FAILED(hr) && (hr != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) ||
                       FAILED(DeriveAppContainerSidFromAppContainerName(L"Longshot.Game", &sid))))
        return 10;
    if (!wcscmp(argv[1], L"sid")) {
        LPWSTR s = NULL;
        if (!ConvertSidToStringSidW(sid, &s)) return 12;
        wprintf(L"%ls\n", s);
        return 0;
    }
    SECURITY_CAPABILITIES sc;
    memset(&sc, 0, sizeof sc);
    sc.AppContainerSid = sid;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, size);
    if (!list || !InitializeProcThreadAttributeList(list, 1, 0, &size) ||
        !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &sc, sizeof sc, NULL, NULL))
        return 13;
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.lpAttributeList = list;
    /* (in a job that ends it with this launcher: a test that gives up and kills the launcher leaves no server behind) */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof lim);
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim)) return 14;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, argv[1], NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, NULL, NULL,
                        &si.StartupInfo, &pi))
        return 11;
    if (!AssignProcessToJobObject(job, pi.hProcess)) return TerminateProcess(pi.hProcess, 97), 15;
    ResumeThread(pi.hThread);
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 98);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    return (int)code;
}
"""


def check(cond, why):
    if not cond:
        sys.exit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=None)
    a = parser.parse_args()
    if os.name != "nt":
        print("SKIP: Windows only (AppContainers)")
        return
    mingw = os.environ.get("LONGSHOT_MINGW")
    cc = a.cc or (str(Path(mingw, "bin", "clang.exe")) if mingw else shutil.which("clang"))
    if not cc or not (Path(cc).exists() or shutil.which(cc)):
        print("SKIP: needs llvm-mingw's clang (LONGSHOT_MINGW, or clang on the PATH)")
        return
    import longshot_bridge   # noqa: E402 (the client under test)
    # (a server just killed may hold its exe a moment: the folder's removal does not decide the check)
    with tempfile.TemporaryDirectory(prefix="ctl-ac-", ignore_cleanup_errors=True) as tmp:
        tmp = Path(tmp)
        server, launch = tmp / "control_test.exe", tmp / "launch.exe"
        subprocess.run([cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-D_CRT_SECURE_NO_WARNINGS", "-DHOS_CONTROL_NO_GAME", "-I", str(ROOT / "host"),
                        str(ROOT / "tests" / "control_test.c"), str(ROOT / "host" / "control.c"), "-o", str(server),
                        "-ladvapi32"], check=True, timeout=300)
        (tmp / "launch.c").write_text(LAUNCH, encoding="utf-8")
        subprocess.run([cc, "-municode", "-O1", "-Wall", "-Werror", str(tmp / "launch.c"), "-o", str(launch), "-luserenv",
                        "-ladvapi32"], check=True, timeout=120)
        sid = subprocess.run([str(launch), "sid"], capture_output=True, text=True, timeout=60)
        check(sid.returncode == 0 and sid.stdout.strip().startswith("S-1-15-2-"),
              "the Longshot.Game container could not be made or named: %d %s" % (sid.returncode, sid.stdout))
        # (the folder read and run by the container, as the sandbox grants the program folder)
        subprocess.run(["icacls", str(tmp), "/grant", "*%s:(OI)(CI)RX" % sid.stdout.strip()], check=True,
                       capture_output=True, timeout=60)
        name = "longshot-control-test-" + uuid.uuid4().hex
        child = subprocess.Popen([str(launch), '"%s" "%s" quitserve %s' % (server, tmp, name)], stdin=subprocess.DEVNULL,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        bridge, deadline = None, time.monotonic() + 30
        try:
            while bridge is None:
                code = child.poll()
                check(code is None, "the confined bridge exited %s before serving (3: its pipe could not be made)" % code)
                try:
                    bridge = longshot_bridge.Bridge(name, 2.0)
                except longshot_bridge.Failed as e:
                    check(time.monotonic() < deadline, "no client reached the confined bridge in 30 s: %s" % e)
                    time.sleep(0.2)
            status = bridge.request("status")
            check(status.get("ok") is True, "status from the confined bridge: %s" % json.dumps(status)[:300])
            try:
                bridge.request("quit")   # (its reply flushed before the process ends; the end may come first)
            except (longshot_bridge.Failed, OSError):
                pass
            bridge.close()
            check(child.wait(timeout=60) == 0, "the confined bridge's quit exited %s" % child.returncode)
        finally:
            if child.poll() is None:
                child.kill()   # (and the server with it: the launcher's job)
                child.wait(timeout=30)
    print("ok: a game in the Longshot.Game AppContainer serves the control pipe, and longshot_bridge's client reaches it")


if __name__ == "__main__":
    main()
