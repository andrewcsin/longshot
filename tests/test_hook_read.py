"""Exercise native hook reads and the guest first-touch handler on real OS pages."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "{cc}"]


def write_touch_handler(directory):
    source = (ROOT / "host/mkw_glue.c").read_text(encoding="utf-8")
    functions = ("static int commit_wait(", "static void commit_refused(", "static LONG CALLBACK commit_on_touch(")
    (directory / "commit_on_touch.inc").write_text("\n".join(block(source, f) for f in functions), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    args = parser.parse_args()
    cc = parse_compiler(args.cc) if args.cc else compiler_command("CC", "clang", "gcc", "cc")
    with tempfile.TemporaryDirectory(prefix="hook-read-") as tmp:
        exe = Path(tmp) / ("hook-read.exe" if os.name == "nt" else "hook-read")
        command = [*cc, "-std=gnu11", "-O2", "-DA64_RUNTIME", "-Ihost", "-Ibuilder/rt"]
        if os.name == "nt":
            write_touch_handler(Path(tmp))
            command.append(f"-I{tmp}")
        else:
            command.extend(["-Ihost/posix", "-ffunction-sections", "-Wl,--gc-sections"])
        subprocess.run([*command, "tests/hook_read_test.c", "host/game_guest.c", "-o", str(exe)], check=True, cwd=ROOT)
        subprocess.run([str(exe)], check=True, timeout=30)
    print("PASS: hook reads check the window and observe first touch and decommit")


if __name__ == "__main__":
    main()
