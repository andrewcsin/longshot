"""tests/check_env.py (the machine, {cxx}, requirements, known failures) and how both runners use it: tests/run_all.py and
pytest (tests/pytest_longshot.py) give a check that cannot run here a skip with its reason, never a pass; a known failure
is known, and passing it fails the run until its line goes; a pytest module run by run_all is run by pytest.

The first pytest module of the checks: it is collected by pytest, and tests/run_all.py runs it with `python -m pytest`.

    python -I -B -m pytest tests/test_check_env.py
"""
import os
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import pytest

import check_env
from check_env import Machine, parse_known, parse_requires, unmet

ROOT = Path(check_env.ROOT)
V3 = {f: True for f in check_env.FEATURES}


def fake(**kw):
    kw.setdefault("os_name", "linux")
    kw.setdefault("arch_name", "x86_64")
    kw.setdefault("features", dict(V3))
    return Machine(**kw)


# ------------------------------------------------------------------------------------------------- requirements

def test_requires_normalised():
    assert parse_requires({"os": "linux", "cpu": ["x86-64-v3"], "cxx": ["clang>=17", "gcc"]}) == \
        {"os": ["linux"], "cpu": ["x86-64-v3"], "cxx": ["clang>=17", "gcc"]}


@pytest.mark.parametrize("bad, words", [
    ({"gpu": "nvidia"}, "unknown requirement 'gpu'"),
    ({"os": "macos"}, "'macos'"),
    ({"arch": "x86"}, "'x86'"),
    ({"cpu": ["avx3"]}, "'avx3'"),
    ({"cxx": ["clang 17"]}, "clang>=17"),
    ({"cxx": []}, "non-empty list"),
    ({"cxx_flags": ["march=native"]}, "compiler flags"),
    (["os", "linux"], "must be a dict"),
])
def test_requires_refused(bad, words):
    with pytest.raises(ValueError, match=None) as e:
        parse_requires(bad)
    assert words in str(e.value)


def test_met():
    req = parse_requires({"os": "linux", "arch": "x86_64", "cpu": "x86-64-v3", "cxx": "clang>=17", "cxx_flags": "-mavx2"})
    m = fake(cxx="clang++", compiler={"family": "clang", "version": (19, 1)}, accepts_flags=lambda f: True)
    assert unmet(req, m) is None


@pytest.mark.parametrize("req, machine, kind, words", [
    ({"os": "windows"}, {}, "machine", "runs on windows only"),
    ({"arch": "arm64"}, {}, "machine", "needs an arm64 CPU (this one is x86_64)"),
    ({"cpu": "avx2"}, {"arch_name": "arm64"}, "machine", "this CPU is arm64"),
    ({"cpu": "x86-64-v3"}, {"features": dict(V3, bmi2=False, fma=False)}, "machine", "lacks bmi2, fma (x86-64-v3)"),
    ({"cpu": "x86-64-v3"}, {"features": {"avx": True, "avx2": True}}, "tool", "cannot tell whether this CPU has sse3"),
    ({"cxx": "clang"}, {}, "tool", "no C++ compiler"),
    ({"cxx": "clang>=17"}, {"cxx": "g++", "compiler": {"family": "gcc", "version": (14, 2)}}, "tool",
     "needs clang>=17 (found gcc 14.2 at g++)"),
    ({"cxx": ["clang>=17", "gcc>=13"]}, {"cxx": "c++", "compiler": {"family": "clang", "version": (16, 0)}}, "tool",
     "needs clang>=17 or gcc>=13"),
    ({"cxx_flags": "-march=x86-64-v3"}, {"cxx": "g++", "compiler": {"family": "gcc", "version": (9, 0)},
                                         "accepts_flags": lambda f: False}, "tool", "refuses -march=x86-64-v3"),
])
def test_unmet(req, machine, kind, words):
    got = unmet(parse_requires(req), fake(**machine))
    assert got is not None and got[0] == kind and words in got[1], got


def test_version_is_a_minimum():
    m = fake(cxx="c++", compiler={"family": "gcc", "version": (13, 0)})
    assert unmet(parse_requires({"cxx": "gcc>=13"}), m) is None
    assert unmet(parse_requires({"cxx": "gcc>=13.1"}), m)[0] == "tool"


# ------------------------------------------------------------------------------------------------- reading the machine

def test_cpuinfo():
    got = check_env.features_from_cpuinfo("processor\t: 0\nflags\t\t: fpu sse2 pni ssse3 sse4_1 sse4_2 popcnt avx bmi1\n")
    assert got["sse3"] and got["sse4.1"] and got["bmi"] and not got["avx2"] and not got["bmi2"]


def test_compiler_macros():
    clang = check_env.parse_macros("#define __clang__ 1\n#define __clang_major__ 21\n#define __clang_minor__ 1\n"
                                   "#define __GNUC__ 4\n#define __x86_64__ 1\n#define __MINGW64__ 1\n")
    assert check_env.compiler_from_macros(clang) == {"family": "clang", "version": (21, 1), "arch": "x86_64", "mingw": True}
    gcc = check_env.parse_macros("#define __GNUC__ 14\n#define __GNUC_MINOR__ 2\n#define __aarch64__ 1\n")
    assert check_env.compiler_from_macros(gcc) == {"family": "gcc", "version": (14, 2), "arch": "arm64", "mingw": False}


def test_arch_names():
    assert [check_env.arch(m) for m in ("AMD64", "x86_64", "aarch64", "ARM64")] == ["x86_64", "x86_64", "arm64", "arm64"]


def test_this_machine(machine, cxx, tmp_path):
    """The real one: the compiler runs, its target is this CPU's, and the CPU it reports runs what the compiler built"""
    assert machine.compiler.get("family") in ("clang", "gcc"), machine.describe()
    assert machine.compiler["arch"] == machine.arch
    if machine.arch == "x86_64":
        assert machine.features.get("sse3") is True, machine.features   # (every x86-64 CPU still in use)
        # (the compiled probe builds and runs with this compiler: it is what tells the features on Windows)
        assert set(check_env.features_from_compiler(cxx, str(tmp_path))) == set(check_env.FEATURES)
    if check_env.WINDOWS and machine.arch == "x86_64":
        # (the compiled CPUID probe against what Windows says, for the features Windows can tell)
        windows = check_env.features_from_windows()
        assert windows and {f: machine.features.get(f) for f in windows} == windows, (machine.features, windows)


@pytest.mark.requires(arch="x86_64", cpu=["sse4.2"], cxx_flags=["-msse4.2"])
def test_requires_marker_guards_a_real_build(compile_cxx):
    """The marker on a test of its own: the SSE4.2 CRC of a known string, built with -msse4.2 and run"""
    exe = compile_cxx('#include <nmmintrin.h>\n#include <cstdio>\nint main() { unsigned c = ~0u;\n'
                      '  for (const char* p = "123456789"; *p; ++p) c = _mm_crc32_u8(c, (unsigned char)*p);\n'
                      '  std::printf("%08x\\n", ~c); return 0; }\n', "-msse4.2", "-O1")
    out = subprocess.run([str(exe)], stdout=subprocess.PIPE, timeout=30, check=True).stdout.decode().strip()
    assert out == "e3069283"   # (CRC-32C's check value)


def test_repo_import_is_for_the_test_alone(tmp_path):
    """repo_import's module, and what its import adds to sys.path, are gone after the test: the next check in the same
    pytest process imports its own"""
    import pytest_longshot
    (tmp_path / "pkg").mkdir()
    (tmp_path / "pkg" / "longshot_probe_a.py").write_text("import sys\nsys.path.append('added-by-the-import')\nVALUE = 7\n")
    (tmp_path / "pkg" / "longshot_probe_b.py").write_text("import longshot_probe_a\nVALUE = longshot_probe_a.VALUE + 1\n")
    path = list(sys.path)
    mp = pytest.MonkeyPatch()
    imports = pytest_longshot.RepoImports(mp, root=tmp_path)
    try:
        a, b = imports("pkg", "longshot_probe_a", "longshot_probe_b")
        assert (a.VALUE, b.VALUE) == (7, 8)
        assert imports("pkg", "longshot_probe_b") is b
        assert "added-by-the-import" in sys.path
    finally:
        imports.close()
        mp.undo()
    assert "longshot_probe_a" not in sys.modules and "longshot_probe_b" not in sys.modules
    assert sys.path == path


def test_cc_is_a_command(cc):
    """{cc} as the fixture gives it: a list, its first word a program found here (CC=\"ccache gcc\" is two words)"""
    assert isinstance(cc, list) and cc and check_env.which(cc[0])


# ------------------------------------------------------------------------------------------------- known failures

def test_known_parsed():
    text = ("# comment\n\ntests/test_a.py windows fails since #1412 (CircleCI)\n"
            "tests/test_b.py linux,windows no Vulkan headers\ntests/test_c.py linux Linux only\n")
    assert parse_known(text, "windows") == {"tests/test_a.py": "fails since #1412 (CircleCI)",
                                            "tests/test_b.py": "no Vulkan headers"}
    assert set(parse_known(text, "linux")) == {"tests/test_b.py", "tests/test_c.py"}


@pytest.mark.parametrize("text, words", [
    ("tests/test_a.py windows\n", ":1: a line is"),
    ("\ntests/test_a.py macos why\n", ":2: unknown OS macos"),
    ("tests/test_a.py windows why\ntests/test_a.py linux,windows why\n", ":2: tests/test_a.py is listed twice for windows"),
])
def test_known_refused(text, words):
    with pytest.raises(ValueError) as e:
        parse_known(text, "windows")
    assert words in str(e.value)


def test_known_file_parses():
    for o in check_env.OSES:
        for check in check_env.load_known(os_name=o):
            assert (ROOT / check.split("::")[0]).exists(), "tests/known_failures.txt names %s, which is gone" % check


def test_skip_reason():
    assert check_env.skip_reason("building\nskipped: this CPU is not x86-64-v3\n") == "this CPU is not x86-64-v3"
    assert check_env.skip_reason("") == "skipped (no reason given)"


# ------------------------------------------------------------------------------------------------- both runners, end to end

OTHER_ARCH = "arm64" if check_env.arch() == "x86_64" else "x86_64"
OTHER_OS = "linux" if check_env.OS == "windows" else "windows"
CHECKS = {
    # (a script check that finds it cannot run here)
    "tests/test_skips_itself.py": 'import sys\nsys.path.insert(0, "tests")\nimport check_env\n'
                                  'check_env.skip("this CPU is not x86-64-v9")\n',
    # (a requirement this machine does not meet: skipped without running)
    "tests/test_needs_other_arch.py": 'RUN_ALL_REQUIRES = {"arch": "%s"}\nraise SystemExit(1)\n' % OTHER_ARCH,
    "tests/test_known_fails.py": "raise SystemExit('still broken')\n",
    "tests/test_known_passes.py": "pass\n",
    "tests/test_plain_pass.py": "print('ok')\n",
    "tests/test_native.py": "import pytest\n\ndef test_one():\n    assert 1 + 1 == 2\n",
    # (a pytest module that is a known failure: known to both runners, not FIXED to run_all)
    "tests/test_native_known.py": "import pytest\n\ndef test_broken():\n    assert 1 + 1 == 3\n",
    "tests/test_native_skipped.py": "import pytest\n\n@pytest.mark.requires(os=%r)\ndef test_other_os():\n"
                                    "    assert False\n" % OTHER_OS,
}
KNOWN = ("tests/test_known_fails.py linux,windows broken on purpose (#0)\n"
         "tests/test_known_passes.py linux,windows was broken (#0)\n"
         "tests/test_native_known.py linux,windows broken on purpose too (#0)\n")


@pytest.fixture
def scratch(tmp_path):
    """A repository with the runners and the checks above"""
    (tmp_path / "tests").mkdir()
    (tmp_path / "nx2").mkdir()
    for f in ("tests/run_all.py", "tests/check_env.py", "tests/compiler_command.py", "tests/pytest_longshot.py", "conftest.py",
              "pytest.ini"):
        shutil.copy(ROOT / f, tmp_path / f)
    for rel, text in CHECKS.items():
        (tmp_path / rel).write_text(text, encoding="utf-8")
    (tmp_path / "tests" / "known_failures.txt").write_text(KNOWN, encoding="utf-8")
    git = ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "core.autocrlf=false"]
    for cmd in (["init", "-q"], ["add", "-A"], ["commit", "-qm", "t"]):
        subprocess.run(git + cmd, cwd=tmp_path, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return tmp_path


def clean_env():
    return {k: v for k, v in os.environ.items() if not k.startswith(("PYTHON", "GITHUB_", "PYTEST_"))}


def test_run_all_end_to_end(scratch):
    r = subprocess.run([sys.executable, "-I", "-B", "tests/run_all.py", "--jobs", "2", "tests/test_"], cwd=scratch,
                       env=clean_env(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    out = r.stdout.decode("utf-8", "replace")
    lines = out.splitlines()
    table = lines[next(i for i, l in enumerate(lines) if l.startswith("result ")) + 1:]   # (the table after the run)
    row = {next(w for w in l.split() if w.startswith("tests/")): l for l in table if "tests/" in l}
    assert r.returncode == 1, out   # (only the known failure that passes fails the run)
    for check, status in (("test_known_passes", "FIXED"), ("test_known_fails", "known"), ("test_native_known", "known"),
                          ("test_plain_pass", "pass"),
                          ("test_native", "pass"), ("test_skips_itself", "skip"), ("test_needs_other_arch", "skip"),
                          ("test_native_skipped", "skip")):
        assert row["tests/%s.py" % check].split()[0] == status, out
    assert "remove its line from tests/known_failures.txt" in out
    assert "(this CPU is not x86-64-v9)" in row["tests/test_skips_itself.py"]
    assert "needs an %s CPU" % OTHER_ARCH in row["tests/test_needs_other_arch.py"]
    assert "runs on %s only" % OTHER_OS in row["tests/test_native_skipped.py"]
    assert "2 known, " in out and "\nhere: " in out


def test_pytest_end_to_end(scratch):
    junit = scratch / "junit.xml"
    r = subprocess.run([sys.executable, "-I", "-B", "-m", "pytest", "-p", "no:xdist", "-rA", "--junitxml", str(junit),
                        *sorted(CHECKS)], cwd=scratch, env=clean_env(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=600)
    out = r.stdout.decode("utf-8", "replace")
    assert r.returncode == 1, out
    got = {}
    for case in ET.parse(junit).iter("testcase"):   # (classname: the module, "tests.test_native"; name: "check" or the test)
        kids = [k.tag for k in case if k.tag in ("failure", "error", "skipped")]
        got[case.get("classname").split(".")[-1]] = kids[0] if kids else "pass"
    assert got == {"test_plain_pass": "pass", "test_native": "pass", "test_skips_itself": "skipped",
                   "test_needs_other_arch": "skipped", "test_native_skipped": "skipped",
                   "test_known_fails": "skipped",     # (an xfail: JUnit has no other word for it)
                   "test_native_known": "skipped",
                   "test_known_passes": "failure"}, out   # (XPASS(strict): its line must go)
    assert "this CPU is not x86-64-v9" in out and "XPASS" in out
