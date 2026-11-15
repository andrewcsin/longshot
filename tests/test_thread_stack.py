"""The renderer's threads and their stacks (gpu/vk/thread_stack.h). macOS starts a std::thread with 512 KiB of stack, where Linux
starts one with 8 MiB and Windows with longshot.exe's 8 MiB; on macOS MoltenVK converts every shader with SPIRV-Cross on the
thread that creates the pipeline, recursing once per block of a large program, and a preparation worker overran its 512 KiB
there (2026-11-14). So every thread the renderer starts is a thread_stack::thread: on macOS one with thread_stack::kBytes of
stack, elsewhere std::thread itself.

The source: no file under gpu/vk (its tests aside) starts a thread another way (std::thread, std::jthread, std::async,
pthread_create, CreateThread, _beginthread), the helper sets its stack size on macOS and is std::thread elsewhere, and the
renderer logs the size once per start on macOS. The fixture (tests/thread_stack_test.cpp): each kind of thread the renderer
starts (detached, a joined pool, a pool left running, named, with moved arguments, a member, warm_bounded::run's own pool)
runs a recursion 2 MiB deep through the real helper. On macOS the same kinds on std::thread must overflow, caught and said
without a crash report: the recursion is deeper than macOS's own stack, so the pass means something. No game or GPU.

python -I -B tests/test_thread_stack.py [--cxx clang++] [--arch arm64 --arch x86_64] [--source CHECKOUT]
"""
import argparse
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "a test executable's own threads get 1 MiB there; the renderer's get longshot.exe's 8 MiB (/stack)"}
ROOT = Path(__file__).resolve().parents[1]

KINDS = ("detached", "pool", "pool-left-running", "named", "arguments", "member", "warm_bounded")
DEEP = 2 << 20
# (a thread started without the helper; std::thread::hardware_concurrency and std::thread::id start nothing)
RAW = re.compile(r"\bstd::(?:thread|jthread)\b(?!::(?:hardware_concurrency|id)\b)|\bstd::async\s*\(|\bpthread_create\s*\("
                 r"|\bCreateThread\s*\(|\b_beginthread(?:ex)?\s*\(")


def raw_threads(source):
    """Every place under gpu/vk (its tests and the helper aside) that starts a thread without thread_stack::thread"""
    vk = source / "gpu/vk"
    found = []
    for path in sorted(vk.rglob("*")):
        rel = path.relative_to(vk)
        if not path.is_file() or path.suffix not in (".cpp", ".h", ".hpp", ".inc", ".c") or rel.parts[0] == "tests" \
                or rel.as_posix() == "thread_stack.h":
            continue
        for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if RAW.search(line.split("//")[0]):
                found.append("gpu/vk/%s:%d: %s" % (rel.as_posix(), n, line.strip()))
    return found


def check_source(source):
    problems = ["starts a thread without thread_stack::thread: " + f for f in raw_threads(source)]
    if not (source / "gpu/vk/thread_stack.h").is_file():
        return problems + ["there is no gpu/vk/thread_stack.h"]
    helper = (source / "gpu/vk/thread_stack.h").read_text(encoding="utf-8")
    space = helper[helper.find("namespace thread_stack {"):]
    if not space.startswith("namespace thread_stack {\n#if defined(__APPLE__)\n") or "#else\nusing thread = std::thread;\n#endif" not in space:
        return problems + ["thread_stack.h is not a macOS thread and std::thread itself elsewhere"]
    apple = space[:space.index("#else\nusing thread = std::thread;")]
    for need in ("pthread_attr_setstacksize(&attr, kBytes)", "pthread_create(&handle, &attr,"):
        if need not in apple:
            problems.append("thread_stack.h's macOS thread lacks " + need)
    main_cpp = (source / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    # (main moved mkwvk_init's work behind its catch into init_body; the log is in whichever holds it)
    logged = main_cpp.find("thread_stack::kBytes >> 20")
    if logged < 0 or main_cpp.rfind("#if defined(__APPLE__)", 0, logged) < main_cpp.rfind("#endif", 0, logged):
        problems.append("the renderer's init does not log the threads' stack size once per start on macOS")
    return problems


def run(cmd, timeout=180):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    a = p.parse_args()
    darwin = sys.platform == "darwin"
    if a.arch and not darwin:
        p.error("--arch is macOS-only")
    arches = a.arch or [None]
    problems = check_source(a.source)
    vk = str(a.source / "gpu/vk")
    with tempfile.TemporaryDirectory(prefix="thread-stack-") as tmp:
        for arch in arches:
            target = (["-arch", arch, "-mmacosx-version-min=14.4"] if arch else [])
            launch = (["/usr/bin/arch", "-" + arch] if arch else [])
            label = arch or platform.machine()
            for control in ([False, True] if darwin else [False]):
                exe = Path(tmp) / ("thread-stack-%s%s" % (label, "-control" if control else ""))
                code, out = run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", *target,
                                 *(["-DCONTROL"] if control else []), "-I" + vk, str(ROOT / "tests/thread_stack_test.cpp"),
                                 "-o", str(exe)])
                if code:
                    print(out, end="")
                    problems.append("%s: the fixture%s does not compile" % (label, " (control)" if control else ""))
                    continue
                if control:
                    # (macOS's own stack, each kind in a process of its own: the recursion must not fit, or a pass of the
                    # helper proves nothing. warm_bounded::run starts its pool with the helper itself, so it has no control)
                    for kind in KINDS[:-1]:
                        code, out = run(launch + [str(exe), kind])
                        print("--- %s, std::thread (control), %s: exit %d\n%s" % (label, kind, code, out), end="", flush=True)
                        if code != 3 or "OVERFLOW:" not in out:
                            problems.append("%s: 2 MiB of recursion did not overflow a %s std::thread (exit %d)" % (label, kind, code))
                    continue
                code, out = run(launch + [str(exe)])
                print("--- %s, thread_stack::thread: exit %d\n%s" % (label, code, out), end="", flush=True)
                seen = {m.group(1): (int(m.group(2)), int(m.group(3)), int(m.group(4)))
                        for m in re.finditer(r"kind=(\S+) threads=(\d+) deepest=(\d+) stack=(\d+)", out)}
                if code or "thread_stack: ok" not in out:
                    problems.append("%s: the fixture failed (exit %d)" % (label, code))
                for kind in KINDS:
                    if kind not in seen or seen[kind][0] < 1 or seen[kind][1] < DEEP:
                        problems.append("%s: the %s threads did not run 2 MiB deep" % (label, kind))
                if darwin:
                    size = re.search(r"thread_stack::kBytes=(\d+)", out)
                    if not size or int(size.group(1)) < 8 << 20:
                        problems.append("%s: thread_stack::kBytes is less than Linux's 8 MiB" % label)
                    elif any(s[2] < int(size.group(1)) for s in seen.values()):
                        problems.append("%s: a thread has less stack than thread_stack::kBytes" % label)
    if problems:
        for problem in problems:
            print("FAIL: " + problem)
        return 1
    print("PASS: every thread the renderer starts has thread_stack::thread's stack; each kind ran 2 MiB deep%s"
          % (" (and overflowed as a std::thread)" if darwin else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
