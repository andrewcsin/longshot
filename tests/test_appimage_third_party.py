"""Game-free: the Linux AppImage carries every folder of third_party/ that nx2/build.py reads in a player's Linux build.

The list is derived from nx2/build.py itself (each os.path.join(kit.HERE, "..", "third_party", <name>) and
os.path.join(kit.ROOT, "third_party", <name>)), so a folder build.py starts reading is checked from that day on; the
folders it reads only for another platform or a build no player makes are NOT_LINUX, each with its reason. Then the real
tools-copy block of scripts/linux/appimage.sh is run into a temporary folder (as tests/test_appimage_player_build.py runs
it), and each folder must be there with files in it. 2026-11-22: bc7enc (the mods' images' BC7 encoder, host/bntx_write.c)
was read on every build and not carried, and every Linux player's build stopped at FileNotFoundError.

    python -I -B tests/test_appimage_third_party.py
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_SKIP = {"windows": "the AppImage's copy block uses POSIX Bash and cp"}

ROOT = Path(__file__).resolve().parents[1]
READ = re.compile(r'os\.path\.join\(kit\.(?:HERE, "\.\."|ROOT), "third_party", "([^"]+)"')
NOT_LINUX = {
    "sdl2": "SDL2.dll and SDL3.dll, beside a Windows game only",
    "xess": "Intel's XeSS headers, for Windows builds only (LINUX: no XeSS flags, no headers read)",
    "tracy": "Tracy's client, for a TRACY=1 profiling build, never a player's",
}


def reads():
    return sorted(set(READ.findall((ROOT / "nx2" / "build.py").read_text(encoding="utf-8"))))


def package(tools):
    script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
    start = script.index("# ---- the tools (the sources")
    end = script.index("# ---- what it starts with", start)
    subprocess.run(["bash", "-u", "-c", script[start:end]], cwd=ROOT, env=dict(os.environ, T=str(tools), VERSION="test"),
                   capture_output=True, text=True)


def main():
    if os.name == "nt":
        print("not run: %s" % RUN_ALL_SKIP["windows"])
        return 2
    names = reads()
    bad = []
    if "bc7enc" not in names or "miniz" not in names:
        bad.append("nx2/build.py: the folders it reads were not found (%s): the pattern wants updating" % names)
    for n in NOT_LINUX:
        if n not in names:
            bad.append("NOT_LINUX names %s, which nx2/build.py no longer reads: drop it" % n)
    with tempfile.TemporaryDirectory(prefix="longshot-appimage-tp-") as d:
        tools = Path(d) / "tools"
        tools.mkdir()
        package(tools)
        for n in names:
            if n in NOT_LINUX:
                continue
            folder = tools / "third_party" / n
            if not folder.is_dir() or not any(p.is_file() for p in folder.rglob("*")):
                bad.append("third_party/%s: nx2/build.py reads it and scripts/linux/appimage.sh does not carry it" % n)
    if bad:
        print("FAIL:\n  " + "\n  ".join(bad))
        return 1
    print("PASS: the AppImage carries every third_party/ folder nx2/build.py reads on Linux (%s; not on Linux: %s)"
          % (", ".join(n for n in names if n not in NOT_LINUX), ", ".join(sorted(NOT_LINUX))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
