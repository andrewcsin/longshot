"""The replay's indexed binds (gpu/vk/vk_replay.cpp: NOP_VIEWPORTS, NOP_BIND_VBUF, NOP_BIND_TEX/SAMP/IMG) stay inside the
state's arrays and the record's payload whatever first and n a recording holds: a negative first wrote before the
viewports or vertex buffers, and a handle count over 32 copied past the payload. Cuts the cases and handles_unchanged
out of the renderer, compiles them with tests/stream_bounds_test.cpp and runs it. A step of the renderer's own
validation of the op stream (the renderer process plan's phase 0).

Also compiles tests/stream_check_test.cpp with gpu/vk/stream_check.h (a recording's length and every op's size checked
before any walk) and reads that the renderer's one submit entry, submit_q, checks the handles before anything else.

python -I -B tests/test_stream_bounds.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    cases = "\n".join([between(replay, "case NOP_VIEWPORTS: {", "case NOP_SCISSOR:"),
                       between(replay, "case NOP_BIND_VBUF: {", "case NOP_BIND_BUFS:"),
                       between(replay, "case NOP_BIND_TEX: case NOP_BIND_SAMP: case NOP_BIND_IMG: {", "case NOP_STENCIL:")])
    cut = block(replay, "bool handles_unchanged(")
    submit = block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {")
    first = submit.split("{", 1)[1].strip().splitlines()[:2]
    if not any("stream_checked(handles, n," in line for line in first):
        raise SystemExit("FAIL: submit_q does not check the submitted recordings first (stream_checked)")
    if "submit_q(handles, n, 0)" not in block(replay, "void submit(const uint64_t* handles, int n) {"):
        raise SystemExit("FAIL: submit no longer goes through submit_q, so its recordings are not checked")
    compiler = shutil.which(args.cxx)
    if not compiler:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH", "")
    with tempfile.TemporaryDirectory(prefix="stream-bounds-") as temporary:
        tmp = Path(temporary)
        (tmp / "stream_bounds_cases.inc").write_text(cases + "\n", encoding="utf-8")
        (tmp / "stream_bounds_cut.inc").write_text(cut + "\n", encoding="utf-8")
        exe = tmp / "stream_bounds.exe"
        exe2 = tmp / "stream_check.exe"
        for cmd, timeout in (([compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT),
                               str(ROOT / "tests/stream_check_test.cpp"), "-o", str(exe2)], 300), ([str(exe2)], 60),
                             ([compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-array-bounds",
                               "-Wno-stringop-overflow", "-I" + str(ROOT), "-I" + str(tmp),
                               str(ROOT / "tests/stream_bounds_test.cpp"), "-o", str(exe)], 300), ([str(exe)], 60)):
            r = subprocess.run(cmd, env=env, creationflags=flags, capture_output=True, text=True, encoding="utf-8",
                               errors="replace", timeout=timeout)
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                raise SystemExit("FAIL: %s exited %d" % ("the check" if cmd[0] in (str(exe), str(exe2)) else "the compile",
                                                         r.returncode))
    print("PASS: the replay's indexed binds stay inside the state's arrays and the record; recordings checked before a walk")


if __name__ == "__main__":
    main()
