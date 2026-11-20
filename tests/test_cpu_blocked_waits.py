"""scripts/perf.py cpu leaves a sample out of CPU time when its leaf is a system call that waits (profiling/cpu.py's
blocked(): the symbol matches cpu_categories.BLOCKING_SYSCALLS and the module SYSTEM_MODULES). Checked on the waits a
Windows and a Linux capture end in, among them the driver's wait on a GPU fence from the CPU
(NtGdiDdDDIWaitForSynchronizationObjectFromCpu in win32u.dll, under vkWaitSemaphores and vkWaitForFences), and on calls
that do work and stay CPU time. No game, no capture.

    python -I -B tests/test_cpu_blocked_waits.py
"""
import importlib.util
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CATS = ROOT / "scripts" / "profiling" / "cpu_categories.py"

# (module, leaf symbol): blocked, not on the CPU
WAITS = [
    ("ntdll.dll", "NtWaitForSingleObject"),
    ("ntdll.dll", "NtWaitForMultipleObjects"),
    ("ntdll.dll", "NtDelayExecution"),
    ("ntdll.dll", "NtRemoveIoCompletion"),
    ("win32u.dll", "NtUserMsgWaitForMultipleObjectsEx"),
    ("win32u.dll", "NtGdiDdDDIWaitForSynchronizationObjectFromCpu"),   # (the GPU fence wait)
    ("win32u.dll", "NtGdiDdDDIWaitForSynchronizationObject"),
    ("libc.so.6", "futex"),
    ("libc.so.6", "epoll_wait"),
]
# (module, leaf symbol): work, CPU time
WORK = [
    ("ntdll.dll", "RtlAllocateHeap"),
    ("win32u.dll", "NtGdiDdDDISubmitCommandToHwQueue"),
    ("win32u.dll", "NtGdiDdDDILock2"),
    ("ntdll.dll", "NtQuerySystemInformation"),
    ("longshot_vk.dll", "NtWaitForSingleObject"),   # (a name of ours, outside the system's modules)
]


def main():
    spec = importlib.util.spec_from_file_location("cpu_categories", CATS)
    cats = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cats)
    block, system = re.compile(cats.BLOCKING_SYSCALLS), re.compile(cats.SYSTEM_MODULES)

    def blocked(module, symbol):   # (as profiling/cpu.py's blocked() decides it)
        return bool(block.search(symbol)) and bool(system.search(module))

    failures = ["%s in %s should be blocked, not CPU time" % (s, m) for m, s in WAITS if not blocked(m, s)]
    failures += ["%s in %s should be CPU time, not blocked" % (s, m) for m, s in WORK if blocked(m, s)]
    for f in failures:
        print("FAIL", f)
    if failures:
        sys.exit(1)
    print("PASS perf.py cpu: %d waits blocked (the GPU fence wait among them), %d calls that work on the CPU" %
          (len(WAITS), len(WORK)))


if __name__ == "__main__":
    main()
