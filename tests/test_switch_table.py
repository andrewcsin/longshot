"""The switch table (gpu/vk/switches.def, switches.h) against the source, and its report of what a run set.

Every name of the game's families the source reads from the environment has a row, every row is read somewhere, and a removed
name (GONE) is read nowhere: a switch added without a row, a row left behind by a deleted read and a removal that left a read
all fail here. The families are FAMILIES: RX_, HOS_ and LONGSHOT_, and the names that came with their code: the shader
translator's EDEN_ (Eden), the lifter runtime's A64_ and NVN_NO_POOL. A read is a whole string literal of a family in code
under gpu/, host/ or nx2/ (not in a comment, not part of a longer string), and in the third-party code the game is built with
(THIRD_PARTY_IN_GAME: suyu's texture decoders, the lifter's runtime): the reads go through getenv, env_on and helpers that are
handed the name, so the literal is what they share. A name nx2/build.py hands a C file as a macro (-DNAME="RX_...") is a read
too, and so is a getenv("...") in the C a build script writes into the game (nx2/*.py: nx2/fastfp.py's runtime test).
PREFIXES are the literals that are no switch themselves: the start of a family, matched against the names the environment
holds.

A name of no family that the game reads (a literal on a line that calls getenv or a helper with env in its name) fails too,
unless it is another program's (OUTSIDE: SDL's, the desktop's, the driver's) or never in the game (NOT_IN_GAME): without
that, the EDEN_ switches went unlisted.

Then switches.h itself, compiled alone: find() on the sorted table, and report() on made-up environments (a switch set,
a removed one, a name that is none, nothing set).

    python -I -B tests/test_switch_table.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
KINDS = ("diag", "tune", "kill", "attempt", "hw", "player")
TYPES = ("bool", "int", "float", "string", "enum")
# (literals that start a family of switches and are matched against the environment's names, not read themselves:
#  the program cache's stamp in gpu/vk/vk_shader.cpp hashes every set switch that begins with one)
PREFIXES = {
    "RX_VK_FOLLOW", "RX_VK_GP_", "RX_VK_MARKERS", "RX_VK_MESH", "RX_VK_MMA", "RX_VK_NAN", "RX_VK_NATIVE", "RX_VK_NETWORK",
}
SKIP_DIRS = {"third_party", "tests", "build-linux", "build-windows"}
# (the third-party code the game is built with that reads switches: suyu's texture decoders (nx2/build.py vk_sources: astc.cpp
#  and decoders.cpp, whose workers.h reads RX_ASTC_THREADS) and the lifter's runtime, linked into the game. Not suyu's
#  shader_recompiler: Eden's copy is the one compiled, its include folder first)
THIRD_PARTY_IN_GAME = ("gpu/third_party/suyu/video_core/textures", "third_party/a64-kit/rt")
FAMILY_NAMES = ("RX_", "HOS_", "LONGSHOT_", "EDEN_", "A64_", "NVN_")
FAMILIES = "(?:" + "|".join(f[:-1] for f in FAMILY_NAMES) + ")_"
# (names of no family the game reads that are another program's: SDL's, the desktop's and the driver's, read or set for them)
OUTSIDE_PREFIXES = ("SDL_", "XDG_", "RADV_", "MESA_")
OUTSIDE = {"WAYLAND_DISPLAY", "GAMESCOPE_WAYLAND_DISPLAY"}
# (names read in source the game is never built from)
NOT_IN_GAME = {
    "CRASH_TEST_CURL": "host/hos_crash_dialog.c reads it only under HOS_CRASH_DIALOG_TEST, tests/test_crash_dialog.py's build",
}

ROW = re.compile(r'^SW\((' + FAMILIES + r'[A-Z0-9_]+), (\w+), (\w+), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\)$')
GONE = re.compile(r'^GONE\((' + FAMILIES + r'[A-Z0-9_]+), "(\d{4}-\d{2}-\d{2})", "((?:[^"\\]|\\.)*)"\)$')
LITERAL = re.compile(r'"(' + FAMILIES + r'[A-Z0-9_]+)"')
BUILD_DEFINE = re.compile(r'-D[A-Z0-9_]+="(' + FAMILIES + r'[A-Z0-9_]+)"')
# (a getenv in C text a build script writes, not Python's own os.getenv)
EMITTED_GETENV = re.compile(r'(?<![\w.])getenv\("(' + FAMILIES + r'[A-Z0-9_]+)"\)')
# (a line that reads the environment: getenv, GetEnvironmentVariable, env_on and the helpers handed a name, key_listed)
ENV_CALL = re.compile(r'\b\w*(?:env|Env|ENV)\w*\s*\(|\bkey_listed\s*\(')
ANY_NAME = re.compile(r'L?"([A-Z][A-Z0-9]*_[A-Z0-9_]+)"')


def code_of(line):
    """The line up to a // comment that is not inside a string"""
    quoted, i = False, 0
    while i < len(line):
        c = line[i]
        if c == '"' and (i == 0 or line[i - 1] != "\\"):
            quoted = not quoted
        elif not quoted and line.startswith("//", i):
            return line[:i]
        i += 1
    return line


def table():
    rows, gone, bad = [], [], []
    for n, line in enumerate((VK / "switches.def").read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        m = ROW.match(line)
        if m:
            rows.append(m.groups())
            continue
        m = GONE.match(line)
        if m:
            gone.append(m.groups())
            continue
        bad.append("switches.def:%d is neither SW(name, kind, type, \"unset\", \"summary\") nor GONE(name, \"date\", \"became\")" % n)
    return rows, gone, bad


def code_files():
    """The C and C++ files the game is built from: gpu/, host/ and nx2/ but their third_party, tests and build folders, and
    THIRD_PARTY_IN_GAME"""
    for base in ("gpu", "host", "nx2"):
        for path in sorted((ROOT / base).rglob("*")):
            if path.suffix in (".c", ".cpp", ".h", ".inc") and not SKIP_DIRS & set(path.relative_to(ROOT).parts):
                yield path
    for base in THIRD_PARTY_IN_GAME:
        for path in sorted((ROOT / base).rglob("*")):
            if path.suffix in (".c", ".cpp", ".h", ".inc"):
                yield path


def literals():
    """({name: ["file:line", ...]} of the whole literals of the families in code, {name: [...]} of the names of no family
    read on a line that reads the environment)"""
    found, strangers = {}, {}
    for path in code_files():
        rel = path.relative_to(ROOT).as_posix()
        for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if '"' not in line or line.lstrip().startswith(("//", "*", "/*")):
                continue
            code = code_of(line)
            for m in LITERAL.finditer(code):
                found.setdefault(m.group(1), []).append("%s:%d" % (rel, n))
            if ENV_CALL.search(code):
                for m in ANY_NAME.finditer(code):
                    name = m.group(1)
                    if not re.match(FAMILIES, name) and name not in OUTSIDE and not name.startswith(OUTSIDE_PREFIXES):
                        strangers.setdefault(name, []).append("%s:%d" % (rel, n))
    # (a name the build hands a C file as a macro is read there: -DPGO_ENV="RX_VK_PGO_FILE" for the renderer's copy of
    #  host/pgo_rt.c, whose getenv(PGO_ENV) holds no literal of its own)
    for n, line in enumerate((ROOT / "nx2" / "build.py").read_text(encoding="utf-8").splitlines(), 1):
        for m in BUILD_DEFINE.finditer(line.split("#")[0]):
            found.setdefault(m.group(1), []).append("nx2/build.py:%d" % n)
    # (and the C a build script writes into the game reads the environment by getenv: nx2/fastfp.py's HOS_NO_FASTFP)
    for path in sorted((ROOT / "nx2").glob("*.py")):
        for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            for m in EMITTED_GETENV.finditer(line):
                found.setdefault(m.group(1), []).append("%s:%d" % (path.relative_to(ROOT).as_posix(), n))
    return found, strangers


FIXTURE = r"""
#include <cstdio>
#include <string>
#include <vector>
#include "switches.h"
using namespace mkwvk::switches;
static int bad;
static void need(bool ok, const char* what) { if (!ok) bad++, std::printf("FAIL: %s\n", what); }
static std::vector<std::string> run(std::vector<const char*> env, int* strangers) {
    env.push_back(nullptr);
    std::vector<std::string> lines;
    *strangers = report(env.data(), [&](const char* line) { lines.push_back(line); });
    return lines;
}
int main() {
    for (size_t i = 0; i < row_count; i++) need(find(rows[i].name) == &rows[i], rows[i].name);
    need(!find("RX_VK_NO_SUCH_SWITCH") && !find("") && !find("RX_"), "a name the table lacks is found");
    need(ours("RX_VK_X", 7) && !ours("RX_", 3) && ours("HOS_X", 5) && !ours("HOS_", 4) && !ours("LONGSHOT_X", 10) && !ours("PATH", 4), "ours()");
    need(ours("EDEN_X", 6) && !ours("EDEN_", 5) && ours("NVN_X", 5) && !ours("NVN_", 4) && !ours("A64_FASTFP", 10), "ours(): EDEN_, NVN_, A64_");
    need(listed_family("LONGSHOT_X", 10) && listed_family("HOS_X", 5) && !listed_family("PATH", 4), "listed_family()");
    need(listed_family("A64_X", 5) && !listed_family("A64_", 4) && listed_family("EDEN_X", 6), "listed_family(): A64_, EDEN_");
    int strangers = -1;
    auto lines = run({"PATH=/usr/bin", "LONGSHOT_NOT_THE_GAMES=1", "RXVK=1", "HOSTNAME=pc"}, &strangers);
    need(lines.size() == 1 && lines[0] == "vk: switches set: none" && strangers == 0, "nothing set");
    if (const Row* a64 = find("A64_SITE_PROFILE")) {   // (an A64_ switch is said; an A64_ name that is none is passed over)
        const std::string set = std::string(a64->name) + "=x";
        lines = run({set.c_str(), "A64_FASTFP=1"}, &strangers);
        need(strangers == 0 && lines.size() == 1 && lines[0] == "vk: switches set (1): A64_SITE_PROFILE=x (diag)", "an A64_ switch, and an A64_ name that is none");
    } else {
        need(false, "A64_SITE_PROFILE has a row");
    }
    lines = run({"EDEN_NO_SUCH=1"}, &strangers);
    need(strangers == 1 && lines.size() == 2 && lines[0] == "vk: EDEN_NO_SUCH is set, and is not a switch of this build: a misspelt name, or one "
                                                         "from another build", "an EDEN_ name that is no switch");
    const std::string first = rows[0].name, kind = kind_name(rows[0].kind);
    const std::string a = first + "=1", b = "RX_VK_NO_SUCH_SWITCH=1", c = first + "=" + std::string(60, 'x');
    lines = run({"PATH=/usr/bin", a.c_str(), b.c_str()}, &strangers);
    need(strangers == 1 && lines.size() == 2, "a switch and a stranger: two lines");
    need(lines.size() == 2 && lines[0] == "vk: RX_VK_NO_SUCH_SWITCH is set, and is not a switch of this build: a misspelt name, or one "
                                          "from another build", "the stranger's line");
    need(lines.size() == 2 && lines[1] == "vk: switches set (1): " + first + "=1 (" + kind + ")", "the set line");
    lines = run({c.c_str()}, &strangers);
    need(lines.size() == 1 && lines[0] == "vk: switches set (1): " + first + "=" + std::string(45, 'x') + "... (" + kind + ")",
         "a long value is cut at 48");
    const std::string d = first + "=/home/someone/out.csv", w = first + "=C:\\Users\\someone\\out.csv";
    lines = run({d.c_str()}, &strangers);
    need(lines.size() == 1 && lines[0] == "vk: switches set (1): " + first + "=<a path> (" + kind + ")", "a path is not said");
    lines = run({w.c_str()}, &strangers);
    need(lines.size() == 1 && lines[0] == "vk: switches set (1): " + first + "=<a path> (" + kind + ")", "a Windows path is not said");
    if (gone[0].name) {
        const std::string g = std::string(gone[0].name) + "=1";
        lines = run({g.c_str()}, &strangers);
        need(strangers == 1 && lines.size() == 2 && lines[0] == std::string("vk: ") + gone[0].name +
             " is set, and is no longer a switch (since " + gone[0].since + "): " + gone[0].became, "a removed switch's line");
        need(lines.size() == 2 && lines[1] == "vk: switches set: none", "a removed switch is not counted as set");
    }
    std::printf("%zu rows\n", row_count);
    return bad ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    rows, gone, bad = table()
    names = [r[0] for r in rows]
    if names != sorted(names):
        at = next(i for i in range(1, len(names)) if names[i - 1] > names[i])
        bad.append("switches.def is not sorted by name: %s comes after %s" % (names[at], names[at - 1]))
    for name in sorted(set(n for n in names if names.count(n) > 1)):
        bad.append("%s has two rows" % name)
    for name, kind, typ, unset, summary in rows:
        if kind not in KINDS:
            bad.append("%s: kind %s is none of %s" % (name, kind, ", ".join(KINDS)))
        if typ not in TYPES:
            bad.append("%s: type %s is none of %s" % (name, typ, ", ".join(TYPES)))
        if not unset.strip() or not summary.strip():
            bad.append("%s: what it does unset and what setting it does must both be said" % name)
    gone_names = [g[0] for g in gone]
    for name in gone_names:
        if name in names:
            bad.append("%s is both a switch and a removed one" % name)
    read, strangers = literals()
    for name in sorted(strangers):
        if name in NOT_IN_GAME:
            continue
        bad.append("%s is read (%s) and is of no family of the table (%s): name it as one and give it a row, or put it in the "
                   "test's OUTSIDE (another program's) or NOT_IN_GAME (never in the game)" % (
                       name, ", ".join(strangers[name][:4]), ", ".join(FAMILY_NAMES)))
    for name in sorted(NOT_IN_GAME):
        if name not in strangers:
            bad.append("the test's NOT_IN_GAME names %s, which the source no longer reads" % name)
    for name in sorted(read):
        if name in PREFIXES:
            continue
        if name in gone_names:
            bad.append("%s was removed (GONE) and is still read: %s" % (name, ", ".join(read[name][:4])))
        elif name not in names:
            bad.append("%s is read (%s) and has no row in gpu/vk/switches.def" % (name, ", ".join(read[name][:4])))
    for name in names:
        if name not in read:
            bad.append("%s has a row and nothing reads it: delete the row, or make it GONE(...) if players set it" % name)
    for name in sorted(PREFIXES):
        if name not in read:
            bad.append("the test's PREFIXES names %s, which the source no longer has" % name)
        if name in names:
            bad.append("%s is in the test's PREFIXES and has a row: it is one or the other" % name)
    main_cpp = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    if "switches::report(env," not in main_cpp[main_cpp.index("int start(void* hwnd) {"):]:
        bad.append("vk_main.cpp's start() does not say which switches the run has set (switches::report)")
    if bad:
        raise SystemExit("FAIL: the switch table and the source disagree:\n  " + "\n  ".join(bad))
    with tempfile.TemporaryDirectory(prefix="switch-table-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / ("fixture.exe" if sys.platform == "win32" else "fixture")
        cpp.write_text(FIXTURE, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Werror", "-I" + str(VK), str(cpp), "-o", str(exe)],
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: switches.h does not compile alone:\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: switches.h's find() or report()")
    kinds = {k: sum(1 for r in rows if r[1] == k) for k in KINDS}
    print("ok: %d switches (%s), %d removed, %d names read" % (len(rows), ", ".join("%s %d" % kv for kv in kinds.items()),
                                                                len(gone), len(read)))


if __name__ == "__main__":
    main()
