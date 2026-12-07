"""Concurrent occlusion query range reservation (gpu/vk/vk_replay.cpp):
multiple threads reserve non-overlapping query ranges from the kOccPool ring while another thread retires and resets
completed ranges via occ_freeing.

Cut unmodified out of gpu/vk/vk_replay.cpp (from kOccPool to occ_take, without occ_queries_on) and compiled against
tests/occ_room_threads_test.cpp:
- ranges_never_overlap: 6 threads reserve ranges of up to kOccBuffer queries, verify via an atomic occupancy bitmap
  over kOccPool that no two live ranges share a query index and no query is handed out before vkResetQueryPool
  completed, then release/retire them while a 7th thread advances the timeline and calls occ_collect().
- begin_end_buffer_threads: 6 threads concurrently run occ_begin_buffer / occ_take / occ_end_buffer / occ_collect on
  their own NvnState and ReplayStream, verifying zero query overlap and clean reset.
- Negative control: a mutated copy with occ_mu replaced by a no-op mutex must fail.

python -I -B tests/test_occ_room_threads.py [--cxx clang++] [--source path/to/vk_replay.cpp] [--no-neg]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
REPLAY = ROOT / "gpu" / "vk" / "vk_replay.cpp"
TEST_CPP = ROOT / "tests" / "occ_room_threads_test.cpp"


def ring_code(text):
    """vk_replay.cpp's occlusion ring from kOccPool through occ_take, without occ_queries_on."""
    code = between(text, "constexpr uint64_t kOccPool", "/// The next recording slot, begun")
    return code.replace(block(code, "bool occ_queries_on()"), "")


def compile_and_run(cxx, tmp, name, ring_inc, env, timeout=30):
    inc = tmp / (name + "_ring.inc")
    exe = tmp / (name + (".exe" if os.name == "nt" else ""))
    inc.write_text(ring_inc, encoding="utf-8")
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    cmd = [
        cxx, "-std=c++20", "-O2", *([] if windows else ["-pthread"]),
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Werror",
        "-I", str(tmp),
        "-DOCC_RING_INC=\"" + inc.name + "\"",
        str(TEST_CPP), "-o", str(exe),
    ]
    made = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=120, creationflags=creation)
    if made.returncode:
        return made, None
    try:
        run = subprocess.run([str(exe)], capture_output=True, text=True, env=env, timeout=timeout, creationflags=creation)
    except subprocess.TimeoutExpired as e:
        if e.stdout:
            print(e.stdout.decode("utf-8", "replace") if isinstance(e.stdout, bytes) else e.stdout, end="")
        if e.stderr:
            print(e.stderr.decode("utf-8", "replace") if isinstance(e.stderr, bytes) else e.stderr, end="")
        raise
    return made, run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--source", type=Path, default=REPLAY, help="vk_replay.cpp to cut from")
    parser.add_argument("--no-neg", action="store_true", help="skip the no-mutex negative control")
    args = parser.parse_args()

    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")

    replay = args.source.read_text(encoding="utf-8")
    ring = ring_code(replay)

    with tempfile.TemporaryDirectory(prefix="occ-room-threads-") as td:
        tmp = Path(td)
        made, run = compile_and_run(cxx, tmp, "real", ring, env)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: occ_room_threads_test.cpp did not compile against " + str(args.source))
        print(run.stdout, end="")
        if run.returncode:
            print(run.stderr, end="")
            sys.exit("FAIL: occ_room_threads_test failed (exit %d)" % run.returncode)

        if not args.no_neg:
            if "std::mutex occ_mu;" not in ring:
                sys.exit("FAIL: occ_mu missing in ring code for negative control")
            broken = ring.replace(
                "std::mutex occ_mu;",
                "struct NoopMutex { void lock() {} void unlock() {} } occ_mu;",
            )
            try:
                made_neg, run_neg = compile_and_run(cxx, tmp, "neg", broken, env, timeout=6)
                if made_neg.returncode:
                    print(made_neg.stdout + made_neg.stderr, end="")
                    sys.exit("FAIL: negative control did not compile")
                if run_neg.returncode == 0:
                    sys.exit("FAIL: negative control (without occ_mu) unexpectedly passed!")
                print("PASS: negative control (no occ_mu) caught failure (exit %d)" % run_neg.returncode)
            except subprocess.TimeoutExpired:
                print("PASS: negative control (no occ_mu) caught failure (hung/timed out)")


if __name__ == "__main__":
    main()
