"""The new lifter's own checks (lifter/, Rust): `cargo test` of its workspace, which includes the A64 decoder against
llvm-mc word for word (lifter/crates/a64/tests/llvm_mc.rs) and the unit tests. Game-free: every word is generated.

    python -I tests/test_lifter.py --cargo <cargo> --llvm-mc <llvm-mc> [--words N]

Offline and --locked, in cargo's own target folder, lifter/target/ (which .gitignore leaves out; CARGO_TARGET_DIR
overrides it). --words is the random words per encoding group (the check's default 40000, about 0.8 million words in
all).
"""
import argparse
import os
import subprocess
import sys

RUN_ALL_ARGS = ["--cargo", "{cargo}", "--llvm-mc", "{llvm_mc}"]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cargo", required=True)
    ap.add_argument("--llvm-mc", required=True)
    ap.add_argument("--words", type=int)
    a = ap.parse_args()
    env = dict(os.environ, LLVM_MC=a.llvm_mc)   # (named, it must run: the check fails rather than skips)
    if a.words:
        env["LIFTER_WORDS"] = str(a.words)
    cmd = [a.cargo, "test", "--offline", "--release", "--locked", "--workspace"]
    r = subprocess.run(cmd, cwd=os.path.join(ROOT, "lifter"), env=env)
    if r.returncode:
        print("test_lifter: cargo test failed (exit %d)" % r.returncode)
        return 1
    print("test_lifter: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
