"""RX_VK_NO_DMABUF=1 leaves the Linux guest window anonymous memory, so the renderer's host-pointer imports can take its
pools.

With the switch, the renderer makes no dma-bufs (gpu/vk/vk_memory.cpp import_dma_buf), so it hands the GPU host
pointers into the guest window. reserve_guest in host/hos_main.c made that window a memfd's shared mapping whenever
/dev/udmabuf opened, whatever the switch said. RADV refuses a shared mapping's pages as host-pointer imports
(VK_ERROR_INVALID_EXTERNAL_HANDLE): no pool was imported, every one was copied. HeyListen measured 2-5 fps for ~15 s
after a save loads, on an RX 9070 XT (https://github.com/Sacrappy/HeyListen/pull/75).

The check cuts the condition that chooses the memfd window out of reserve_guest by its text. It compiles that condition
with longshot_env.h's on/off rule, the rule the renderer reads the switch by, and runs it for each case:
- /dev/udmabuf opened or not;
- the Shared game memory setting (system/memory-settings:guest_memfd, HOS_GUEST_MEMFD) Auto, Off or On;
- RX_VK_NO_DMABUF unset, on, or set to a word that says off.

    python -I -B tests/test_no_dmabuf_window.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
/* argv[1]: whether /dev/udmabuf opened (reserve_guest's usable); argv[2]: the Shared game memory setting (asked: 0 Auto,
   1 Off, 2 On); RX_VK_NO_DMABUF comes from the environment */
int main(int argc, char **argv) {
    int usable = argc > 1 && atoi(argv[1]);
    int asked = argc > 2 ? atoi(argv[2]) : 0;
    printf("%d\n", (@@COND@@) ? 1 : 0);
    return 0;
}
'''

AUTO, OFF, ON = 0, 1, 2   # (the Shared game memory setting, as reserve_guest's asked)

# (udmabuf opened, Shared game memory, RX_VK_NO_DMABUF) -> the window is a memfd's
CASES = [
    # the bug: the switch asks for host pointers, so no memfd window
    ((True, AUTO, "1"), False),
    ((True, AUTO, "yes"), False),
    ((True, AUTO, "on"), False),
    # the default is unchanged: a memfd window wherever udmabuf opens
    ((True, AUTO, None), True),
    # a word that says off is off, by the renderer's rule (env_on), so dma-bufs and the memfd window stay
    ((True, AUTO, "0"), True),
    ((True, AUTO, "off"), True),
    ((True, AUTO, ""), True),
    # the setting decides when it is On or Off
    ((True, ON, "1"), True),
    ((True, OFF, None), False),
    ((True, OFF, "1"), False),
    ((False, ON, None), True),
    # no udmabuf: no memfd window, the switch or not
    ((False, AUTO, None), False),
    ((False, AUTO, "1"), False),
]


def memfd_condition(src):
    """The condition of the if in reserve_guest whose branch makes the memfd window"""
    body = block(src, "static int reserve_guest(void) {")
    at = body.index("syscall(SYS_memfd_create")
    head = body.rindex("if (", 0, at)
    end = body.rindex(") {", head, at)
    return body[head + len("if ("):end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    cond = memfd_condition((ROOT / "host/hos_main.c").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="no-dmabuf-window-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        c.write_text(FIXTURE.replace("@@COND@@", cond), encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-include", str(ROOT / "gpu/vk/compat/longshot_env.h"), str(c), "-o", str(exe)], check=True)
        failed = []
        for (opened, asked, no_dmabuf), want in CASES:
            env = {k: v for k, v in os.environ.items() if k != "RX_VK_NO_DMABUF"}
            if no_dmabuf is not None:
                env["RX_VK_NO_DMABUF"] = no_dmabuf
            out = subprocess.run([str(exe), "1" if opened else "0", str(asked)], capture_output=True, text=True, check=True,
                                 env=env)
            got = out.stdout.strip() == "1"
            if got != want:
                failed.append(f"udmabuf {'opened' if opened else 'not opened'}, "
                              f"Shared game memory {('Auto', 'Off', 'On')[asked]}, "
                              f"RX_VK_NO_DMABUF={no_dmabuf!r}: the window is {'a memfd' if got else 'anonymous'}, "
                              f"should be {'a memfd' if want else 'anonymous'}")
    if failed:
        print(f"FAIL: reserve_guest's memfd choice ({cond.strip()}):\n  " + "\n  ".join(failed))
        sys.exit(1)
    print(f"PASS: RX_VK_NO_DMABUF on -> anonymous window (host-pointer imports), off or unset -> as before; "
          f"the Shared game memory setting decides when On or Off ({len(CASES)} cases)")


if __name__ == "__main__":
    main()
