"""gpu/vk/vk_draw.cpp's pipeline map, shared by the threads that draw: each key's entry made once, and the jobs it queues read no
context.

The map (pipelines) is found under a shared lock and added to under the unique one (pipe_entry): the caller that made an entry
is the one that builds it, and every other gets the same PipeEntry*. A compute program's pipeline (Program::compute_pipeline)
is published by compare-exchange: the first made is the program's, a later one destroyed by its maker. A pipeline build pushed
from a draw runs on a worker whose context is not the drawing one's, so the job reads only what it captured.
tests/pipe_map_threads_test.cpp, with the real code cut from vk_draw.cpp and vk_direct_ctx.cpp compiled in, one case a process:
- one_build_per_key: 8 threads x 20,000 pipe_entry calls over 500 keys: 500 made, the same PipeEntry* per key on every thread;
  the precompile's pipe_entry_put adds a ready entry, or leaves one that is there;
- compute_publish_once: 8 threads publish a compute pipeline each: one is the program's, the 7 others destroyed;
- job_reads_no_context_state (M1 plan, Review Focus 4): graphics_pipeline's job, run on a thread whose bound context is a page
  nothing may read, with every context object of the translator's files standing in as one of that context's: it builds and
  publishes the entry without reading it;
- compute_job_reads_no_context_state: the dispatch's compute job (from the caches on the worker, and compiled), run the same
  way: it publishes the program's pipeline without reading the context;
- ready_without_job_wakes_waiter: an entry its maker readies with no job (pipe_ready: kept, cached, linked or synchronous)
  wakes a draw already waiting for it in vk_jobs.cpp's jobs_wait (cut with jobs_notify);
- poison_trips: a context object read on that thread ends the process (the instrument the case above relies on).

python -I -B tests/test_pipe_map_threads.py --headers <Vulkan headers> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
RUN_ALL_ALONE = True   # (it races threads)

ROOT = Path(__file__).resolve().parents[1]
CASES = ("one_build_per_key", "compute_publish_once", "job_reads_no_context_state", "compute_job_reads_no_context_state",
         "ready_without_job_wakes_waiter", "poison_trips")


def fixture():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    pipe_map = between(draw, "/// A graphics pipeline: built on a worker", "// (longshot) Pipelines made ahead of their first draw")
    gp = block(draw, "PipeEntry* graphics_pipeline(")
    job_struct = block(gp, "struct Job {")
    job_build = block(gp, "auto build = [job] {")
    dispatch = block(draw, "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect,")
    compute_build = block(dispatch, "auto build = [job, on_worker, made_how] {")
    jobs = (ROOT / "gpu/vk/vk_jobs.cpp").read_text(encoding="utf-8")
    jobs = block(jobs, "void jobs_notify() {") + "\n" + block(jobs, "bool jobs_wait(const std::atomic<bool>& flag) {")
    # (the context objects of every translator file: TLS_OBJECTs and STREAM_OBJECTs, by name)
    poison = []
    for f in sorted((ROOT / "gpu/vk").glob("*.cpp")):
        for kind, name in re.findall(r"^\s*(TLS_OBJECT|STREAM_OBJECT)\((\w+),", f.read_text(encoding="utf-8"), re.M):
            poison.append("%s(%s, Poisoned)" % (kind, name))
    if not any(p.startswith("TLS_OBJECT(dcx,") for p in poison):
        raise SystemExit("FAIL: vk_draw.cpp has no TLS_OBJECT(dcx, ...): this check needs another probe")
    text = (ROOT / "tests/pipe_map_threads_test.cpp").read_text(encoding="utf-8")
    text = text.replace("/* POISON */", "\n".join(sorted(set(poison))) + "\n#define POISON_PROBE dcx")
    text = text.replace("/* JOBS */", jobs).replace("/* COMPUTE_BUILD */", compute_build)
    return text.replace("/* PIPE_MAP */", pipe_map).replace("/* JOB_STRUCT */", job_struct).replace("/* JOB_BUILD */", job_build)


def vulkan_headers():
    """The folder holding vulkan/vulkan.h under LONGSHOT_VULKAN_HEADERS or LONGSHOT_HEADERS (the tools' headers), or None"""
    for var in ("LONGSHOT_VULKAN_HEADERS", "LONGSHOT_HEADERS"):
        base = os.environ.get(var)
        if base and Path(base).is_dir():
            for h in sorted(Path(base).rglob("vulkan.h")):
                if h.parent.name == "vulkan":
                    return h.parent.parent
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--headers", type=Path, help="the folder holding vulkan/vulkan.h (else found under LONGSHOT_HEADERS)")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    headers = args.headers or vulkan_headers()
    if not headers:
        sys.exit("the Vulkan headers were not found: --headers <folder holding vulkan/vulkan.h>, or LONGSHOT_HEADERS")
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW if windows else 0   # (normal priority: below it, a loaded runner starved the threads)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-pipe-map-") as folder:
        cpp = Path(folder) / "pipe_map_threads_test.cpp"
        cpp.write_text(fixture(), encoding="utf-8")
        exe = Path(folder) / ("pipe_map.exe" if windows else "pipe_map")
        made = subprocess.run([cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                               "-Wno-unused-parameter", "-I" + str(headers), "-I" + str(ROOT / "gpu" / "vk"), str(cpp),
                               str(ROOT / "gpu" / "vk" / "vk_direct_ctx.cpp"), "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=1200, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: pipe_map_threads_test.cpp does not compile with vk_draw.cpp's pipeline map and job")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            if case == "poison_trips":   # (the instrument: must end the process at the read)
                ok = r.returncode == 3 and "CONTEXT READ: poison_trips" in out
                print("PASS: poison_trips" if ok else "FAIL: poison_trips: a context read on the poisoned thread was not caught "
                      "(exit %d): %s" % (r.returncode, out))
            else:
                ok = r.returncode == 0 and out == "PASS: " + case
                print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
                if r.returncode == 3:
                    print("FAIL: %s: the job read its context" % case)
            failed += not ok
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
