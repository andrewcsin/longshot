"""The replay reads through a pointer a record holds only when it lies where such a pointer must (the renderer process
plan's section 9, row 2): NOP_BIND_PROGRAM's program wholly in the guest window, every texture copy of NOP_SET_RT, the
copies (NOP_COPY_B2T, NOP_COPY_T2B, NOP_COPY_T2T) and NOP_CLEAR_TEX wholly in the render arena (gpu/render/render_arena.h),
aligned. Any other is taken as none, and a copy or a clear naming one is not made. In-process the host wrote them; with the
renderer in its own process a hijacked game could write any address into a record.

Cuts those cases out of gpu/vk/vk_replay.cpp into tests/record_pointers_test.cpp, which maps the guest window and an arena
at their real addresses and runs each case in its own process (a pointer read through crashes it). Linux.

python -I -B tests/test_record_pointers.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
CASES = ["rt", "program", "copies", "clear"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    cases = "\n".join([between(replay, "case NOP_COPY_B2T:", "case NOP_UPDATE_UB:"),
                       between(replay, "case NOP_SET_RT:", "case NOP_VIEWPORTS:"),
                       between(replay, "case NOP_BIND_PROGRAM: {", "case NOP_BIND_STATE:")])
    fixture = (ROOT / "tests/record_pointers_test.cpp").read_text(encoding="utf-8")
    assert fixture.count("/* CASES */") == 1
    fixture = fixture.replace("/* CASES */", cases)
    failed = []
    with tempfile.TemporaryDirectory(prefix="record-pointers-") as temp:
        src, exe = Path(temp) / "record_pointers.cpp", Path(temp) / "record_pointers"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-variable",
                        "-I" + str(ROOT), str(src), "-o", str(exe)], check=True)
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, timeout=60)
            if r.returncode:
                failed.append(case)
                print(f"FAIL {case}: exit {r.returncode} {r.stderr.strip()}")
    if failed:
        raise SystemExit(f"FAIL: {len(failed)} of {len(CASES)} cases: a pointer from a record was used unchecked")
    print(f"PASS: {len(CASES)} cases: the replay uses only programs in the guest window and texture copies in the arena")


if __name__ == "__main__":
    main()
