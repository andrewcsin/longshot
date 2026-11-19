"""The GPU lock (scripts/gpu_idle.ps1: Enter-GpuLock, Set-GpuLockGame, Exit-GpuLock, Test-GpuLockStale), without a game: taking it, a second taker
refused while the first is alive, the holder's own shell taking it again, release (only the taker's), a lock whose recorded process is gone taken over,
one older than 30 minutes taken over, the game's process id recorded and then deciding staleness, an unreadable lock left alone for a minute, and the
default place in the temp folder. Needs PowerShell (pwsh or powershell); without it the check says so and passes.

    python -I -B tests/test_gpu_lock.py
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "gpu_idle.ps1"


def powershell():
    for name in ("pwsh", "powershell"):
        found = shutil.which(name)
        if found:
            return found
    return None


def run(ps, lock, body, env=None):
    """One shell: the script dot-sourced, then body. Returns (exit code, output)"""
    command = '. "%s"; $ErrorActionPreference = "Stop"; %s' % (SCRIPT, body.replace("@LOCK@", str(lock)))
    r = subprocess.run([ps, "-NoProfile", "-NonInteractive", "-Command", command], capture_output=True, text=True, env=env)
    return r.returncode, r.stdout + r.stderr


def fail(msg):
    raise SystemExit("FAIL: " + msg)


def main():
    ps = powershell()
    if not ps:
        print("SKIP: no PowerShell on this PC")
        return
    with tempfile.TemporaryDirectory(prefix="gpu-lock-") as tmp:
        lock = Path(tmp) / "locks" / "gpu.lock"
        # a process that is alive for the whole test, and one that is gone
        alive = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(120)"])
        gone = subprocess.Popen([sys.executable, "-c", "pass"])
        gone.wait()
        try:
            code, out = run(ps, lock, 'Enter-GpuLock "first" -Path "@LOCK@" -WaitSeconds 1')
            if code or not lock.is_file():
                fail("the lock was not taken: " + out)
            held = json.loads(lock.read_text())
            if held["who"] != "first" or not held["pid"] or held["game_pid"] is not None or not held["since"] or abs(held["since_unix"] - time.time()) > 120:
                fail("the lock does not say who, when and which process: %s" % held)
            # (another shell, the first's shell being gone: stale by its process: taken over)
            code, out = run(ps, lock, 'Enter-GpuLock "second" -Path "@LOCK@" -WaitSeconds 1')
            if code or "stale" not in out or json.loads(lock.read_text())["who"] != "second":
                fail("a lock whose shell is gone was not taken over: " + out)
            # a live holder: refused
            now = int(time.time())
            lock.write_text(json.dumps({"who": "holder", "since": "today", "since_unix": now, "pid": alive.pid, "game_pid": None}))
            code, out = run(ps, lock, 'Enter-GpuLock "third" -Path "@LOCK@" -WaitSeconds 1')
            if not code or "held by holder" not in out or json.loads(lock.read_text())["who"] != "holder":
                fail("a live holder's lock was taken or the refusal did not say who: %s" % out)
            # older than 30 minutes: stale though its process is alive
            lock.write_text(json.dumps({"who": "old", "since": "long ago", "since_unix": now - 31 * 60, "pid": alive.pid, "game_pid": None}))
            code, out = run(ps, lock, 'Enter-GpuLock "fourth" -Path "@LOCK@" -WaitSeconds 1')
            if code or json.loads(lock.read_text())["who"] != "fourth":
                fail("a lock older than 30 minutes was not taken over: " + out)
            # the game's process id decides staleness once recorded: the taker alive, the game gone: stale; the game alive: not
            code, out = run(ps, lock, 'Enter-GpuLock "fifth" -Path "@LOCK@" -WaitSeconds 1; Set-GpuLockGame %d -Path "@LOCK@"; '
                                      '"stale=" + (Test-GpuLockStale "@LOCK@")' % gone.pid)
            if code or json.loads(lock.read_text())["game_pid"] != gone.pid or "stale=True" not in out:
                fail("the game's process id was not recorded, or a gone game did not make the lock stale: " + out)
            code, out = run(ps, lock, 'Enter-GpuLock "sixth" -Path "@LOCK@" -WaitSeconds 1; Set-GpuLockGame %d -Path "@LOCK@"; '
                                      '"stale=" + (Test-GpuLockStale "@LOCK@")' % alive.pid)
            if code or "stale=False" not in out:
                fail("a live game's lock was called stale: " + out)
            if "stale=False" in out:
                lock.unlink()   # (the live game's lock holds others off, as it should: the next cases start without it)
            # (the taker's own shell takes it again; release removes only the taker's)
            code, out = run(ps, lock, 'Enter-GpuLock "a" -Path "@LOCK@" -WaitSeconds 1; Enter-GpuLock "b" -Path "@LOCK@" -WaitSeconds 1; Exit-GpuLock -Path "@LOCK@"')
            if code or lock.exists():
                fail("the taker's own re-entry or its release failed: " + out)
            lock.write_text(json.dumps({"who": "other", "since": "today", "since_unix": now, "pid": alive.pid, "game_pid": None}))
            code, out = run(ps, lock, 'Exit-GpuLock -Path "@LOCK@"')
            if code or not lock.exists():
                fail("another's lock was released by a shell that does not own it: " + out)
            # (an unreadable lock is left alone for a minute)
            lock.write_text("not json")
            code, out = run(ps, lock, 'Enter-GpuLock "late" -Path "@LOCK@" -WaitSeconds 1')
            if not code or lock.read_text() != "not json":
                fail("a fresh unreadable lock was taken at once: " + out)
            # (two takers at once: exactly one gets it)
            lock.unlink()
            procs = [subprocess.Popen([ps, "-NoProfile", "-NonInteractive", "-Command", '. "%s"; try { Enter-GpuLock "race%d" -Path "%s" -WaitSeconds 1 -PollSeconds 1; Start-Sleep 8; "got" } catch { "refused" }' % (SCRIPT, i, lock)],
                                      stdout=subprocess.PIPE, text=True) for i in range(4)]
            results = [p.communicate()[0] for p in procs]
            if sum("got" in r for r in results) != 1:
                fail("not exactly one of four takers at once got the lock: %s" % results)
            # (the default place: the temp folder, when the variable is unset)
            env = {k: v for k, v in os.environ.items() if k != "LONGSHOT_GPU_LOCK"}
            code, out = run(ps, lock, "Get-GpuLockPath", env)
            if code or Path(out.strip()).name != "longshot-gpu.lock":
                fail("the default place is not longshot-gpu.lock in the temp folder: " + out)
            env["LONGSHOT_GPU_LOCK"] = str(lock)
            code, out = run(ps, lock, "Get-GpuLockPath", env)
            if code or Path(out.strip()) != lock:
                fail("LONGSHOT_GPU_LOCK is not the lock's place: " + out)
        finally:
            alive.kill()
    # the idle rule on invented samples (no GPU read): the desktop's processes do not count, a game or anything else above 10 percent does
    cases = [
        ("@{dwm=3;remoteview=8;fanctl=5}", "dwm,csrss,remoteview,fanctl", False, 0),      # (a PC at rest)
        ("@{dwm=3;remoteview=8;fanctl=5}", None, True, 13),                                # (the default list: a remote view's and a fan controller's processes count)
        ("@{dwm=3;msedge=12}", "dwm,csrss", True, 12),                                      # (a video encode: one process over 10)
        ("@{dwm=3;a=4;b=4;c=4}", "dwm,csrss", True, 12),                                    # (none over 10, the rest over 10 together)
        ("@{dwm=40;csrss=5}", "dwm,csrss", False, 0),                                       # (the ignored ones may be as big as they like)
        ("@{longshot=60}", "dwm,csrss", True, 60),
        ("@{DWM=9;Remoteview=9}", "dwm,remoteview", False, 0),                                    # (case does not matter)
        ("@{}", None, False, 0),
    ]
    for table, ignore, busy, counted in cases:
        setting = '$env:LONGSHOT_GPU_IDLE_IGNORE = "%s"; ' % ignore if ignore else 'Remove-Item Env:LONGSHOT_GPU_IDLE_IGNORE -ErrorAction SilentlyContinue; '
        code, out = run(ps, lock, setting + '$v = Measure-GpuUse %s; "$($v.Busy) $($v.Counted)"' % table)
        want = "%s %d" % (busy, counted)
        if code or out.strip().splitlines()[-1] != want:
            fail("the idle rule on %s with ignore %s: wanted '%s', got '%s'" % (table, ignore, want, out.strip()))
    print("PASS: the GPU lock and the idle rule")


if __name__ == "__main__":
    main()
