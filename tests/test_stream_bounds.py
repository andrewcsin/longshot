"""The replay's indexed binds (gpu/vk/vk_replay.cpp: NOP_VIEWPORTS, NOP_BIND_VBUF, NOP_BIND_TEX/SAMP/IMG) stay inside the
state's arrays and the record's payload whatever first and n a recording holds: a negative first wrote before the
viewports or vertex buffers, and a handle count over 32 copied past the payload. Cuts the cases and handles_unchanged
out of the renderer, compiles them with tests/stream_bounds_test.cpp and runs it. A step of the renderer's own
validation of the op stream (the renderer process plan's phase 0).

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
        for cmd, timeout in (([compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-array-bounds",
                               "-Wno-stringop-overflow", "-I" + str(ROOT), "-I" + str(tmp),
                               str(ROOT / "tests/stream_bounds_test.cpp"), "-o", str(exe)], 300), ([str(exe)], 60)):
            r = subprocess.run(cmd, env=env, creationflags=flags, capture_output=True, text=True, encoding="utf-8",
                               errors="replace", timeout=timeout)
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                raise SystemExit("FAIL: %s exited %d" % ("the check" if cmd[0] == str(exe) else "the compile",
                                                         r.returncode))
    print("PASS: the replay's indexed binds stay inside the state's arrays and the record")


if __name__ == "__main__":
    main()
