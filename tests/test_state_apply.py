"""gpu/vk/vk_state_apply.cpp: the replay's pure state ops (the records that read only their payload and NvnState) as
functions, op_apply_<op> and op_apply for a record. replay()'s cases call them; the engine API and the differential harness
apply records with op_apply, so each must leave the state the replay's cases left.

tests/state_apply_test.cpp, compiled with gpu/vk/vk_state_apply.cpp alone, one case a process:
- each_op_as_replay: each state op alone, then mixed streams, applied by op_apply and by replay()'s cases as main had them
  before the extraction (tests/data/state_apply_before.inc, cut once from `git show 7a014436:gpu/vk/vk_replay.cpp`; the
  cases' logging is stubbed off): byte-equal NvnStates after every record, generations included (bind_gen, tex_gen,
  ssbo_gen, the uniform buffers' beside the state, rt_serial);
- generations_move_on_change: a rebind of the same values moves no generation, a change moves bind_gen and its stage's own;
- not_a_state_op: every other op, and a state op's number with high bits set, is refused and leaves the state as it was.

python -I -B tests/test_state_apply.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
CASES = ("each_op_as_replay", "generations_move_on_change", "not_a_state_op")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-state-apply-") as folder:
        exe = Path(folder) / ("state_apply.exe" if windows else "state_apply")
        made = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu" / "vk"),
                               "-I" + str(ROOT / "tests" / "data"), str(ROOT / "tests" / "state_apply_test.cpp"),
                               str(ROOT / "gpu" / "vk" / "vk_state_apply.cpp"), "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: state_apply_test.cpp does not compile")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=120, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
