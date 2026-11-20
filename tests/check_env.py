"""What a game-free check needs from the PC it runs on, and what this PC has. Shared by tests/run_all.py and the pytest
plugin (tests/pytest_longshot.py); standard library only, as the runner is.

- **The machine:** the CPU's architecture (x86_64, arm64) and, on x86-64, its instruction set features (avx2, bmi2, ...;
  the levels x86-64-v2, -v3 and -v4 stand for their features). Read from /proc/cpuinfo on Linux, else from a small
  program the C++ compiler builds (__builtin_cpu_supports), else, on Windows, from IsProcessorFeaturePresent (which knows
  only some of them: a feature it cannot tell is unknown, not absent).
- **The C++ compiler** the checks get as {cxx}: $CXX when set, else LONGSHOT_MINGW's clang++, else (Windows) the Builder's
  own llvm-mingw (scripts/devtools/build.py's builder folder, once scripts/dev.py has unpacked it), else clang++, g++, c++ on PATH. The
  Builder's comes before PATH because PATH often holds an old gcc first (C:\\TDM-GCC-64: no -march=x86-64-v3, no SRW
  locks), which failed about 30 checks that pass with the compiler that builds the game. Its family, version and
  target are read from its predefined macros, and whether it takes a flag by compiling an empty program with it.
- **Requirements** a check declares: RUN_ALL_REQUIRES in a script check, the requires marker on a pytest test. A dict
  with any of
      "os":        "linux" | "windows" (or a list)        the OS it runs on
      "arch":      "x86_64" | "arm64" (or a list)         the CPU architecture
      "cpu":       ["avx2", "x86-64-v3", ...]             instruction set features the CPU must have
      "cxx":       ["clang>=17", "gcc>=13", "clang"]      the compilers {cxx} may be (any one; a version is a minimum)
      "cxx_flags": ["-march=x86-64-v3", ...]              flags {cxx} must take
  An OS, an architecture or a CPU feature the machine lacks skips the check, always (--strict cannot install a CPU). A
  compiler that is missing, too old, of another family or refusing a flag skips it too, or fails it with --strict, as a
  missing tool does. A feature that cannot be told (no compiler to probe it on Windows) counts as a missing tool.
- **Skipping from inside a check:** a script check that finds it cannot run here calls skip(reason): it prints the reason
  and exits with SKIP_EXIT (77, the automake convention). The runners show it as skipped with that reason. Before, a check
  printed "skipped" and exited 0, and the table counted it as passed.
- **Known failures:** tests/known_failures.txt names the checks that fail on main today, per OS, with why. A listed check
  that fails is "known" (not a failure of the run); one that passes fails the run until its line is removed, so a fix
  says so and a new failure is never hidden behind an old list.
"""
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOWS = os.name == "nt"
OS = "windows" if WINDOWS else "linux"
OSES = ("linux", "windows")
ARCHES = ("x86_64", "arm64")
SKIP_EXIT = 77
KNOWN_EXIT = 78   # (a pytest module run by tests/run_all.py: nothing failed but known failures)
KNOWN_FAILURES = os.path.join(ROOT, "tests", "known_failures.txt")


def skip(reason):
    """End a script check as skipped here, with the reason (the last line it prints)"""
    print("skipped: %s" % reason, flush=True)
    sys.exit(SKIP_EXIT)


def skip_reason(output):
    """The reason a check that exited with SKIP_EXIT gave: its last line that skip() wrote, else its last line"""
    lines = [l.strip() for l in (output or "").splitlines() if l.strip()]
    said = [l for l in lines if l.startswith("skipped: ")]
    last = said[-1] if said else lines[-1] if lines else "skipped (no reason given)"
    return last[len("skipped: "):] if last.startswith("skipped: ") else last


# ---------------------------------------------------------------------------------------------------------- the machine

def arch(machine=None):
    m = (machine if machine is not None else platform.machine()).lower()
    return {"amd64": "x86_64", "x64": "x86_64", "x86_64": "x86_64", "aarch64": "arm64", "arm64": "arm64"}.get(m, m)


FEATURES = ("sse3", "ssse3", "sse4.1", "sse4.2", "popcnt", "avx", "avx2", "bmi", "bmi2", "fma", "f16c",
            "avx512f", "avx512bw", "avx512cd", "avx512dq", "avx512vl")
_V2 = ("sse3", "ssse3", "sse4.1", "sse4.2", "popcnt")
_V3 = _V2 + ("avx", "avx2", "bmi", "bmi2", "fma", "f16c")
LEVELS = {"x86-64-v2": _V2, "x86-64-v3": _V3, "x86-64-v4": _V3 + ("avx512f", "avx512bw", "avx512cd", "avx512dq", "avx512vl")}
# (/proc/cpuinfo's names where they differ)
CPUINFO = {"sse3": "pni", "sse4.1": "sse4_1", "sse4.2": "sse4_2", "bmi": "bmi1"}
# (Windows' IsProcessorFeaturePresent: the features it can tell)
WINDOWS_PF = {"sse3": 13, "ssse3": 36, "sse4.1": 37, "sse4.2": 38, "avx": 39, "avx2": 40, "avx512f": 41}


def features_from_cpuinfo(text):
    """{feature: True/False} from /proc/cpuinfo's first flags line"""
    for line in text.splitlines():
        if line.split(":")[0].strip() == "flags":
            have = set(line.split(":", 1)[1].split())
            return {f: CPUINFO.get(f, f) in have for f in FEATURES}
    return {}


# (the features from CPUID, with the OS's saved register state from XGETBV for AVX and AVX-512, as the compilers' own
# __builtin_cpu_supports does; cpuid.h and the inline asm build on every gcc and clang, where older ones lack some of
# __builtin_cpu_supports' names)
PROBE = r"""#include <cpuid.h>
#include <cstdio>
static unsigned long long xcr0() { unsigned a, d; __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0)); return ((unsigned long long)d << 32) | a; }
int main() {
  unsigned a = 0, b = 0, c = 0, d = 0, b7 = 0;
  if (!__get_cpuid(1, &a, &b, &c, &d)) return 1;
  unsigned c1 = c;
  if (__get_cpuid_max(0, 0) >= 7) { __cpuid_count(7, 0, a, b, c, d); b7 = b; }
  unsigned long long x = (c1 >> 27 & 1) ? xcr0() : 0;
  int avx_os = (x & 6) == 6, avx512_os = (x & 0xe6) == 0xe6;
  struct { const char* n; unsigned on; } f[] = {
    {"sse3", c1 >> 0 & 1}, {"ssse3", c1 >> 9 & 1}, {"sse4.1", c1 >> 19 & 1}, {"sse4.2", c1 >> 20 & 1},
    {"popcnt", c1 >> 23 & 1}, {"avx", (c1 >> 28 & 1) && avx_os}, {"avx2", (b7 >> 5 & 1) && avx_os},
    {"bmi", b7 >> 3 & 1}, {"bmi2", b7 >> 8 & 1}, {"fma", (c1 >> 12 & 1) && avx_os}, {"f16c", (c1 >> 29 & 1) && avx_os},
    {"avx512f", (b7 >> 16 & 1) && avx512_os}, {"avx512bw", (b7 >> 30 & 1) && avx512_os},
    {"avx512cd", (b7 >> 28 & 1) && avx512_os}, {"avx512dq", (b7 >> 17 & 1) && avx512_os},
    {"avx512vl", (b7 >> 31 & 1) && avx512_os}};
  for (auto& e : f) std::printf("%s %d\n", e.n, e.on ? 1 : 0);
  return 0;
}
"""


def features_from_compiler(cxx, tmp):
    """{feature: True/False} from a program cxx builds (CPUID and XGETBV), or {} when it cannot build or run it"""
    src, exe = os.path.join(tmp, "cpu_probe.cpp"), os.path.join(tmp, "cpu_probe.exe")
    with open(src, "w", encoding="utf-8") as f:
        f.write(PROBE)
    static = ["-static"] if (compiler_info(cxx) or {}).get("mingw") else []   # (no DLL to find when it runs)
    try:
        if subprocess.run([cxx, "-O0", *static, src, "-o", exe], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                          stdin=subprocess.DEVNULL, timeout=120).returncode:
            return {}
        r = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return {}
    if r.returncode:
        return {}
    out = {}
    for line in r.stdout.decode("ascii", "replace").splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in FEATURES:
            out[parts[0]] = parts[1] == "1"
    return out if len(out) == len(FEATURES) else {}


def features_from_windows():
    """{feature: True/False} for the features Windows can tell (the others are left out: unknown)"""
    try:
        import ctypes
        present = ctypes.windll.kernel32.IsProcessorFeaturePresent
    except (ImportError, AttributeError, OSError):
        return {}
    return {f: bool(present(pf)) for f, pf in WINDOWS_PF.items()}


# ---------------------------------------------------------------------------------------------------------- the compiler

def which(*names):
    for n in names:
        p = n and shutil.which(n)
        if p:
            return p
    return None


def builder_mingw():
    """(Windows) the Builder's llvm-mingw folder, as scripts/dev.py unpacks it for this tools.lock, or None"""
    if not WINDOWS:
        return None
    scripts = os.path.join(ROOT, "scripts")
    if scripts not in sys.path:
        sys.path.insert(0, scripts)
    try:
        from devtools import build
        d = build.windows_tool_dirs().get("llvm-mingw")
    except Exception:   # (no tools.lock, no devtools, no dev home: there is just no Builder compiler here)
        return None
    return d if d and os.path.isdir(d) else None


def find_toolchain():
    """(the C++ compiler the checks get as {cxx}, the folder to put first on PATH or None): see the docstring for the
    order. An llvm-mingw's folder goes first on PATH: the programs its clang++ builds load its libc++ and libunwind DLLs
    from there, and a check's own `--cc clang` or `g++` default then finds the same toolchain, not an older one on PATH"""
    exe = ".exe" if WINDOWS else ""
    if os.environ.get("CXX"):
        found = which(os.environ["CXX"])
        if found:
            return found, None
    for mingw in (os.environ.get("LONGSHOT_MINGW"), builder_mingw()):
        if mingw:
            p = os.path.join(mingw, "bin", "clang++" + exe)
            if os.path.isfile(p):
                return p, os.path.join(mingw, "bin")
    return which("clang++", "g++", "c++"), None


def find_cxx():
    return find_toolchain()[0]


def use_toolchain():
    """find_toolchain's compiler, with its folder put first on this process's PATH (so every check it starts has it). The
    Builder's llvm-mingw is also given as LONGSHOT_MINGW when that is unset: the checks that build the a64-kit's C++
    extension find their compiler through it (third_party/a64-kit/tools/toolchain.py), and without it target MSVC and stop
    on "'algorithm' file not found\""""
    cxx, folder = find_toolchain()
    if folder:
        parts = os.environ.get("PATH", "").split(os.pathsep)
        if os.path.normcase(os.path.normpath(parts[0] or ".")) != os.path.normcase(os.path.normpath(folder)):
            os.environ["PATH"] = os.pathsep.join([folder] + parts)
        if not os.environ.get("LONGSHOT_MINGW"):
            os.environ["LONGSHOT_MINGW"] = os.path.dirname(folder)
    return cxx


def parse_macros(text):
    out = {}
    for line in text.splitlines():
        parts = line.split(None, 2)
        if len(parts) >= 2 and parts[0] == "#define":
            out[parts[1]] = parts[2].strip() if len(parts) == 3 else ""
    return out


def compiler_from_macros(macros):
    """{"family": "clang"|"gcc"|"unknown", "version": (major, minor), "arch": ..., "mingw": bool} from predefined macros"""
    def num(name):
        try:
            return int(macros.get(name, "0"))
        except ValueError:
            return 0
    if "__clang__" in macros:
        family, version = "clang", (num("__clang_major__"), num("__clang_minor__"))
    elif "__GNUC__" in macros:
        family, version = "gcc", (num("__GNUC__"), num("__GNUC_MINOR__"))
    else:
        family, version = "unknown", (0, 0)
    target = "x86_64" if "__x86_64__" in macros else "arm64" if "__aarch64__" in macros else "unknown"
    return {"family": family, "version": version, "arch": target, "mingw": "__MINGW64__" in macros}


_COMPILERS, _FLAGS = {}, {}


def compiler_info(cxx):
    """compiler_from_macros for cxx (cached), or None when it does not run"""
    if cxx not in _COMPILERS:
        try:
            r = subprocess.run([cxx, "-dM", "-E", "-x", "c++", "-"], input=b"", stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, timeout=60)
            _COMPILERS[cxx] = None if r.returncode else compiler_from_macros(parse_macros(r.stdout.decode("utf-8", "replace")))
        except (OSError, subprocess.TimeoutExpired):
            _COMPILERS[cxx] = None
    return _COMPILERS[cxx]


def accepts(cxx, flags):
    """Whether cxx compiles an empty program with these flags (cached)"""
    key = (cxx, tuple(flags))
    if key not in _FLAGS:
        info = compiler_info(cxx) or {}
        strict = ["-Werror=unused-command-line-argument"] if info.get("family") == "clang" else []
        with tempfile.TemporaryDirectory(prefix="longshot-flags-") as tmp:
            src = os.path.join(tmp, "f.cpp")
            with open(src, "w", encoding="utf-8") as f:
                f.write("int main() { return 0; }\n")
            try:
                r = subprocess.run([cxx, *strict, *flags, "-c", src, "-o", os.path.join(tmp, "f.o")],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL,
                                   timeout=60)
                _FLAGS[key] = r.returncode == 0
            except (OSError, subprocess.TimeoutExpired):
                _FLAGS[key] = False
    return _FLAGS[key]


# ---------------------------------------------------------------------------------------------------------- the PC

class Machine:
    """What this PC has, each part read the first time it is asked for. Tests make one with fixed values instead."""

    def __init__(self, cxx=None, os_name=None, arch_name=None, features=None, compiler=None, accepts_flags=None):
        self.cxx = cxx
        self.os = os_name or OS
        self.arch = arch_name or arch()
        self._features, self._compiler, self._accepts = features, compiler, accepts_flags

    @property
    def features(self):
        """{feature: True/False}; a feature not in it is unknown"""
        if self._features is None:
            self._features = {}
            if self.arch == "x86_64":
                if os.path.exists("/proc/cpuinfo"):
                    with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as f:
                        self._features = features_from_cpuinfo(f.read())
                if not self._features and self.cxx:
                    with tempfile.TemporaryDirectory(prefix="longshot-cpu-") as tmp:
                        self._features = features_from_compiler(self.cxx, tmp)
                if not self._features and WINDOWS:
                    self._features = features_from_windows()
        return self._features

    @property
    def compiler(self):
        if self._compiler is None and self.cxx:
            self._compiler = compiler_info(self.cxx) or {}
        return self._compiler or {}

    def accepts(self, flags):
        return self._accepts(flags) if self._accepts else bool(self.cxx) and accepts(self.cxx, flags)

    def describe(self):
        """One line for a run's header: OS, arch, the x86-64 level, the compiler"""
        level = ""
        if self.arch == "x86_64" and self.features:
            done = [n for n, fs in LEVELS.items() if all(self.features.get(f) for f in fs)]
            level = " " + (done[-1] if done else "x86-64")
        c = self.compiler
        comp = ("%s %d.%d%s" % (c["family"], c["version"][0], c["version"][1], " (mingw)" if c.get("mingw") else "")
                if c else "no C++ compiler")
        return "%s %s%s, %s%s" % (self.os, self.arch, level, comp, " at %s" % self.cxx if self.cxx else "")


# ---------------------------------------------------------------------------------------------------------- requirements

REQUIRE_KEYS = ("os", "arch", "cpu", "cxx", "cxx_flags")
CXX_SPEC = re.compile(r"^(clang|gcc)(?:>=(\d+)(?:\.(\d+))?)?$")


def parse_requires(value):
    """A requirements dict, checked and with every value a list; ValueError says what is wrong with it"""
    if not isinstance(value, dict):
        raise ValueError("requirements must be a dict (keys %s)" % ", ".join(REQUIRE_KEYS))
    out = {}
    for k, v in value.items():
        if k not in REQUIRE_KEYS:
            raise ValueError("unknown requirement %r (known: %s)" % (k, ", ".join(REQUIRE_KEYS)))
        vs = [v] if isinstance(v, str) else v
        if not isinstance(vs, (list, tuple)) or not vs or not all(isinstance(x, str) and x for x in vs):
            raise ValueError("requirement %r must be a string or a non-empty list of strings" % k)
        vs = list(vs)
        known = {"os": OSES, "arch": ARCHES, "cpu": FEATURES + tuple(LEVELS)}.get(k)
        if known:
            bad = [x for x in vs if x not in known]
            if bad:
                raise ValueError("requirement %r names %s (known: %s)" % (k, ", ".join(map(repr, bad)), ", ".join(known)))
        if k == "cxx":
            bad = [x for x in vs if not CXX_SPEC.match(x)]
            if bad:
                raise ValueError('requirement "cxx" names %s (a family, clang or gcc, and a minimum: "clang>=17")'
                                 % ", ".join(map(repr, bad)))
        if k == "cxx_flags" and not all(x.startswith("-") for x in vs):
            raise ValueError('requirement "cxx_flags" must be compiler flags ("-march=x86-64-v3")')
        out[k] = vs
    return out


def cpu_needs(names):
    need = []
    for n in names:
        for f in LEVELS.get(n, (n,)):
            if f not in need:
                need.append(f)
    return need


def unmet(req, machine):
    """None when the machine meets the (parsed) requirements, else (kind, why): kind "machine" (the OS, the CPU: always a
    skip) or "tool" (the compiler: a skip, or a failure with --strict)"""
    if "os" in req and machine.os not in req["os"]:
        return "machine", "runs on %s only" % " or ".join(req["os"])
    if "arch" in req and machine.arch not in req["arch"]:
        return "machine", "needs an %s CPU (this one is %s)" % (" or ".join(req["arch"]), machine.arch)
    if "cpu" in req:
        if machine.arch != "x86_64":
            return "machine", "needs x86-64 features %s (this CPU is %s)" % (", ".join(req["cpu"]), machine.arch)
        need = cpu_needs(req["cpu"])
        lacks = [f for f in need if machine.features.get(f) is False]
        if lacks:
            return "machine", "this CPU lacks %s (%s)" % (", ".join(lacks), ", ".join(req["cpu"]))
        unknown = [f for f in need if f not in machine.features]
        if unknown:
            return "tool", "cannot tell whether this CPU has %s (no C++ compiler to probe it)" % ", ".join(unknown)
    if "cxx" in req or "cxx_flags" in req:
        if not machine.cxx:
            return "tool", "no C++ compiler"
        c = machine.compiler
        if not c:
            return "tool", "the C++ compiler at %s does not run" % machine.cxx
    if "cxx" in req:
        def ok(spec):
            fam, major, minor = CXX_SPEC.match(spec).groups()
            return c["family"] == fam and c["version"] >= (int(major or 0), int(minor or 0))
        if not any(ok(s) for s in req["cxx"]):
            return "tool", "needs %s (found %s %d.%d at %s)" % (" or ".join(req["cxx"]), c["family"], c["version"][0],
                                                               c["version"][1], machine.cxx)
    if "cxx_flags" in req and not machine.accepts(req["cxx_flags"]):
        return "tool", "the C++ compiler at %s refuses %s" % (machine.cxx, " ".join(req["cxx_flags"]))
    return None


# ---------------------------------------------------------------------------------------------------------- known failures

def parse_known(text, os_name=OS, where="tests/known_failures.txt"):
    """{check: why} for os_name from the known failures' text. A line is `<check> <os>[,<os>] <why>`; a line that starts
    with # is a comment (a # later in a line is part of the why: "#1412"). ValueError names the line of a malformed one"""
    out, seen = {}, set()
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 2)
        if len(parts) < 3:
            raise ValueError("%s:%d: a line is `<check> <os>[,<os>] <why>`" % (where, n))
        check, oses, why = parts
        bad = [o for o in oses.split(",") if o not in OSES]
        if bad:
            raise ValueError("%s:%d: unknown OS %s (known: %s)" % (where, n, ", ".join(bad), ", ".join(OSES)))
        for o in oses.split(","):
            if (check, o) in seen:
                raise ValueError("%s:%d: %s is listed twice for %s" % (where, n, check, o))
            seen.add((check, o))
            if o == os_name:
                out[check] = why
    return out


def load_known(path=KNOWN_FAILURES, os_name=OS):
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except FileNotFoundError:
        return {}
    return parse_known(text, os_name, os.path.relpath(path, ROOT).replace(os.sep, "/"))


FIXED = "a known failure that passes now: remove its line from tests/known_failures.txt (it said: %s)"
