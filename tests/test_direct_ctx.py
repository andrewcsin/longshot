"""gpu/vk/vk_direct_ctx.h: the context a thread binds (DirectCtx), where vk_draw.cpp's TLS_OBJECTs live.

A thread's TLS_OBJECTs are slots of its context: its own (kind Thread), made on first use and deleted when the thread ends,
or the Direct context it bound with CtxBind (ctx_new, freed by ctx_free). A context's stream block (StreamCtx, whose slots
are STREAM_OBJECTs) is the replay's for every thread's own context and a Direct context's own otherwise. The grace epoch
(ctx_epoch_advance, ctx_all_past, CtxOp) says when no Direct context is still in an op begun before a retirement.
tests/direct_ctx_test.cpp, compiled with gpu/vk/vk_direct_ctx.cpp alone, one case a process:
- thread_contexts_apart: two threads with no binding have objects of their own and share the replay stream's;
- bind_nests: a binding gives its context's objects and stream, a nested one its own, each scope's end the one before;
- direct_free_deletes_once: ctx_free destroys a context's objects and its stream's once; a thread's end, its own, once;
- grace_waits_for_op: a retirement's epoch passes once every op begun before it ended (on any thread); an op begun after it,
  or in a thread's own context, never holds it;
- thread_exit_keeps_bound_direct_ctx: a thread that ends with a Direct context bound destroys its own objects, not that
  context's.

python -I -B tests/test_direct_ctx.py [--cxx clang++]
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
CASES = ("thread_contexts_apart", "bind_nests", "direct_free_deletes_once", "grace_waits_for_op",
         "thread_exit_keeps_bound_direct_ctx", "list_pin_blocks_until_completed_or_discard")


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
    with tempfile.TemporaryDirectory(prefix="longshot-direct-ctx-") as folder:
        exe = Path(folder) / ("direct_ctx.exe" if windows else "direct_ctx")
        made = subprocess.run([cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                               "-I" + str(ROOT / "gpu" / "vk"), str(ROOT / "tests" / "direct_ctx_test.cpp"),
                               str(ROOT / "gpu" / "vk" / "vk_direct_ctx.cpp"), "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=120, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: direct_ctx_test.cpp does not compile")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=60, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
