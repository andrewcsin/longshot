"""Offline profile of a thread sampled with HOS_SAMPLE + HOS_SAMPLE_FILE (host/mkw_glue.c, mkw-recomp work/prof.py): each line is a stack of
module+offset frames, leaf first. Frames in longshot_vk.dll / longshot.exe are named from the linker maps beside them;
on Linux, frames in longshot_vk.so / longshot from the binaries' own symbols (nm). RX_MAPS=<folder>: another build's
maps or binaries (on Linux, the game folder).

    python -I scripts/prof.py work/runs/<run>/stacks.txt [top] [skip] [only]
    (skip: the first fraction of the samples, e.g. 0.5; only: samples with that function in their stack, e.g.
    bench_replay)

Prints the functions by inclusive share (in the stack at all) and by self share (the leaf), and the leaf modules.
"""
import bisect, collections, itertools, os, re, shutil, stat, subprocess, sys
from contextlib import ExitStack
from tempfile import TemporaryFile

BUILD = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "work", "sa", "build")


def load_map(path, base):
    syms = []
    pat = re.compile(r"^\s*0001:[0-9a-f]+\s+(\S+)\s+([0-9a-f]{16})\s", re.I)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = pat.match(line)
            if m:
                syms.append((int(m.group(2), 16) - base, m.group(1)))
    syms.sort()
    return [a for a, _ in syms], [n for _, n in syms]


# The modules whose frames are Longshot's own code (the game and the runtime, the renderer): Windows, then Linux
GAME_MODS = ("longshot.exe", "longshot")
VK_MODS = ("longshot_vk.dll", "longshot_vk.so")
RUN_MODS = GAME_MODS + VK_MODS
# A sample whose leaf is outside Longshot is a wait only when a wait is on its stack: libc's memcpy and the driver's own
# vkCmd* work are CPU time of the thread. These names (as the samples are named: Longshot's frames, leaf first) wait.
# (issue 1337, from a Windows HOS_PROFILE=1 run's 1.44 M samples in a system module: sleep_away (132,579), libc++'s condition
# variable waits (137,869), the hang watch's sleep (14,415) and the replay's ::wait were counted as running. What runs in the
# system under Longshot's frames (operator new, steady_clock::now, event_signal, discard_pages) is not in the list and stays
# running)
WAIT_FRAMES = ("SleepConditionVariableSRW", "WaitForSingleObject", "hos_cv_sleep", "condition_variable::wait",
               "hos_sleep_ns", "sleep_ns", "hos_thread_wait", "vc_acquire", "present_out", "vkWaitForFences",
               "vkWaitSemaphores", "wait_value", "vk_timeline_wait", "recording_wait", ":Sleep", ":SleepEx",
               "WaitForMultipleObjects", "WaitOnAddress", "sleep_away", "__libcpp_condvar_wait",
               "__libcpp_condvar_timedwait", "__libcpp_mutex_lock", "::wait", "gpu_hang_watch_start")


def base_name(n):
    """a frame's name without its parameter list (and a trailing const), as nm -C and llvm-cxxfilt write C++ names:
    "longshot_vk:mkwvk::(anonymous namespace)::wait(unsigned long long, unsigned long long)" ->
    "longshot_vk:mkwvk::(anonymous namespace)::wait". The parentheses of "(anonymous namespace)" and an operator()'s are
    kept: only the balanced group that ends the name goes. A lambda's body is named as the function it is written in
    (issue 1337: a thread's lambda, "mkwvk::gpu_hang_watch_start()::$_0::operator()() const" as llvm-cxxfilt writes clang's,
    "...::{lambda()#1}::operator()" as GCC's, is "mkwvk::gpu_hang_watch_start")"""
    n = n[:-6] if n.endswith(") const") else n
    if n.endswith(")"):
        depth = 0
        for i in range(len(n) - 1, -1, -1):
            depth += {")": 1, "(": -1}.get(n[i], 0)
            if depth == 0:
                n = n[:i] if i and not n[:i].endswith("operator") else n
                break
    m = LAMBDA.match(n)
    return base_name(m.group(1)) if m else n


# (a lambda's operator(), its parameters gone: clang's $_<n>, GCC's {lambda(...)#<n>})
LAMBDA = re.compile(r"^(.*)::(?:\$_\d+|\{lambda\(.*\)#\d+\})::operator\(\)$")


def waiting(leaf_module, names):
    """whether a sample (its leaf's module, its frames named) waits: outside Longshot, under a wait"""
    if leaf_module in RUN_MODS:
        return False
    for n in names:
        if n.startswith(("longshot:", "longshot_vk:", "longshot.exe:", "longshot_vk.dll:")):
            return base_name(n).endswith(WAIT_FRAMES)
    return True   # (no frame of Longshot's at all: a thread blocked outside it)


def load_elf(path):
    """An ELF's function symbols by their offset in the file's address space, which is the offset from the load address
    that a sample of a position-independent executable or a shared object gives (binutils' nm, demangled)"""
    out = subprocess.run(["nm", "--defined-only", "-C", path], capture_output=True, text=True, encoding="utf-8",
                         errors="replace").stdout
    syms = []
    for line in out.splitlines():
        parts = line.split(" ", 2)
        if len(parts) == 3 and parts[1] in ("t", "T", "w", "W") and len(parts[0]) >= 8:
            # Parentheses also occur in anonymous namespaces and operator names.
            # Keep the complete demangled symbol so distinct hot functions and
            # overloads do not collapse into one profile entry.
            syms.append((int(parts[0], 16), parts[2]))
    syms.sort()
    return [a for a, _ in syms], [n for _, n in syms]


def demangler():
    """llvm-cxxfilt (or c++filt) for the Itanium names of llvm-mingw's linker maps: the toolchain's (LONGSHOT_MINGW), else
    one on PATH; None without one"""
    mingw = os.environ.get("LONGSHOT_MINGW")
    for exe in ([os.path.join(mingw, "bin", "llvm-cxxfilt" + (".exe" if os.name == "nt" else ""))] if mingw else []):
        if os.path.isfile(exe):
            return exe
    return shutil.which("llvm-cxxfilt") or shutil.which("c++filt")


def demangle_all(names):
    """the Itanium names (_Z...) of a list demangled in place, in one run of the demangler (issue 1337: the Windows maps
    are llvm-mingw's, and demangle() below reads MSVC's ?name@ns@@ names only); left as they are without one"""
    idx = [i for i, n in enumerate(names) if n.startswith("_Z")]
    tool = demangler() if idx else None
    if not tool:
        return names
    try:
        out = subprocess.run([tool], input="\n".join(names[i] for i in idx), capture_output=True, text=True,
                             encoding="utf-8", errors="replace").stdout.split("\n")
    except OSError:
        return names
    for i, d in zip(idx, out):
        if d:
            names[i] = d
    return names


def load_symbols(folder=None):
    """{module: (addresses, names)} for the modules found in folder (RX_MAPS, else the build): the linker maps of the
    Windows build (their Itanium names demangled), the binaries of the Linux one"""
    folder = folder or os.environ.get("RX_MAPS", BUILD)
    maps = {}
    for mod in ("longshot_vk.dll", "longshot.exe"):
        mp = os.path.join(folder, mod[:-4] + ".map")
        if os.path.exists(mp):
            addrs, names = load_map(mp, 0x180000000 if mod.endswith(".dll") else 0x140000000)
            maps[mod] = (addrs, demangle_all(names))
    for mod in ("longshot_vk.so", "longshot"):
        b = os.path.join(folder, mod)
        if os.path.isfile(b):
            try:
                maps[mod] = load_elf(b)
            except OSError:   # (no nm: frames stay module+offset)
                pass
    return maps


def module_name(mod):
    """longshot_vk / longshot, whichever system the sample came from"""
    return mod.split(".")[0]


def demangle(n):
    # ?name@ns@@... -> ns::name (enough to read)
    m = re.match(r"\?([^@]+)@([^@]*)@", n)
    if m and not n.startswith("??"):
        return "%s::%s" % (m.group(2), m.group(1)) if m.group(2) else m.group(1)
    m = re.match(r"\?\?\$?([^@]+)@", n)
    return m.group(1) if m else n


def profile_lines(path, skip):
    """Keep the old line-based slice without holding the capture in memory."""
    with open(path, encoding="utf-8", errors="replace") as f, ExitStack() as files:
        start = 0
        if skip:
            # Windows can report a pipe as seekable, even though it cannot be replayed.
            if stat.S_ISREG(os.fstat(f.fileno()).st_mode) and f.seekable():
                count = sum(1 for _ in f)
            else:
                # A pipe can only be read once. Save its lines on disk to keep memory bounded.
                spool = files.enter_context(TemporaryFile(mode="w+t", encoding="utf-8", newline="\n"))
                count = 0
                for count, line in enumerate(f, 1):
                    spool.write(line)
                f = spool
            start = int(count * skip)
            if start < 0:
                start = max(0, count + start)
            else:
                start = min(start, count)
            f.seek(0)
        yield from itertools.islice(f, start, None)


def main():
    path = sys.argv[1]
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    skip = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    only = sys.argv[4] if len(sys.argv) > 4 else None
    maps = load_symbols()

    def name(frame):
        mod, _, off = frame.rpartition("+")
        if mod in maps:
            addrs, names = maps[mod]
            i = bisect.bisect_right(addrs, int(off, 16)) - 1
            if i >= 0:
                return module_name(mod) + ":" + demangle(names[i])
        return mod

    incl, self_, leafmod = collections.Counter(), collections.Counter(), collections.Counter()
    n = 0
    for line in profile_lines(path, skip):
        frames = line.strip().split(";")
        if not frames or not frames[0]:
            continue
        named = [name(f) for f in frames]
        if only and not any(only in f for f in named):
            continue
        n += 1
        self_[named[0]] += 1
        leafmod[frames[0].rpartition("+")[0]] += 1
        for f in set(named):
            incl[f] += 1
    print("%d samples" % n)
    print("-- leaf modules")
    for k, v in leafmod.most_common(10):
        print("%6.1f%%  %s" % (100.0 * v / n, k))
    print("-- inclusive")
    for k, v in incl.most_common(top):
        print("%6.1f%%  %s" % (100.0 * v / n, k))
    print("-- self")
    for k, v in self_.most_common(top):
        print("%6.1f%%  %s" % (100.0 * v / n, k))


if __name__ == "__main__":
    main()
