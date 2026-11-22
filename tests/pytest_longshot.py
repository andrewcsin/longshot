"""pytest for Longshot's game-free checks: every check tests/run_all.py runs, run by pytest, and what pytest tests need on
top (the requires marker, the fixtures below, the known failures).

    python -I -B -m pytest                      every check (pytest.ini: tests/, nx2/, and the tests/ of gpu/ and host/)
    python -I -B -m pytest -n auto              in parallel (pytest-xdist; tests/requirements.txt)
    python -I -B -m pytest tests/test_x.py      one check; -k WORD by name, --strict-tools as run_all's --strict

**Two kinds of test file, told apart by whether it imports pytest:**
- A *script check* (every check written before this): run as tests/run_all.py runs it, in its own process with its
  RUN_ALL_ARGS, skipped by its RUN_ALL_SKIP and RUN_ALL_REQUIRES, one test item `<file>::check`. It is never imported.
- A *pytest module*: collected as pytest collects any module. Its tests take the fixtures below and declare what they
  need with `@pytest.mark.requires(os=..., arch=..., cpu=[...], cxx=[...], cxx_flags=[...])` (tests/check_env.py has the
  keys; `pytestmark = pytest.mark.requires(...)` for a whole file). New checks are written this way.
The C++ unit tests under gpu/vk/tests and the byte-compile of every tracked .py are items of tests/run_all.py itself.

**Results:** a check that cannot run here is skipped with why (never passed); with --strict-tools a missing compiler or
tool fails it instead. A check in tests/known_failures.txt for this OS is an xfail(strict): its failure is reported as
known, and its pass fails the run until its line is removed.

Fixtures: repo (the checkout's root, a Path), machine (check_env.Machine: OS, arch, CPU features, compiler), tools
(run_all.find_tools()), cxx (the C++ compiler's path; skips without one), cc (the C compiler as a command, a list),
compile_cxx (builds a program and returns its path), read_source (a file of the checkout as text), repo_import (a module of
the checkout, nx2/'s for one, imported for one test and let go after it). Temporary files go where pytest's tmp_path puts
them: under TEMP.
"""
import importlib
import os
import subprocess
import sys
from pathlib import Path

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import check_env  # noqa: E402
import run_all  # noqa: E402

ROOT = Path(check_env.ROOT)


class State:
    """What one pytest process finds once: the tools, the machine, the known failures, the times"""

    def __init__(self, config):
        self.config = config
        self.strict = config.getoption("strict_tools")
        self.no_skip = config.getoption("no_skip")
        self.timeout = config.getoption("check_timeout")
        self._tools = self._machine = None
        try:
            self.known = check_env.load_known()
        except ValueError as e:
            raise pytest.UsageError(str(e)) from None
        self.times = run_all.load_times()
        self.counts = {"passed": 0, "failed": 0, "skipped": 0, "known": 0}
        self.skip_reasons = []

    @property
    def tools(self):
        if self._tools is None:
            self._tools = run_all.find_tools()
        return self._tools

    @property
    def machine(self):
        if self._machine is None:
            self._machine = check_env.Machine(self.tools["cxx"])
        return self._machine

    def missing(self, why):
        """A tool this PC lacks: skip, or fail with --strict-tools"""
        if self.strict:
            pytest.fail("not found: %s (--strict-tools)" % why, pytrace=False)
        pytest.skip("not found here: %s" % why)


def state(config):
    return config.stash[STATE]


STATE = pytest.StashKey()


def pytest_addoption(parser):
    g = parser.getgroup("longshot")
    g.addoption("--strict-tools", action="store_true",
                help="a check that needs a tool or compiler this PC lacks fails instead of being skipped (run_all's --strict)")
    g.addoption("--no-skip", action="store_true", help="also run the checks a test skips on this OS or machine")
    g.addoption("--check-timeout", type=int, default=600, help="seconds per script check (default 600)")
    g.addoption("--skip-exit", action="store_true",
                help="exit 77 when every test was skipped (how tests/run_all.py runs a pytest module)")
    g.addoption("--known-exit", action="store_true",
                help="exit 78 when nothing failed but a known failure (how tests/run_all.py runs a pytest module: it "
                     "shows the module as known)")


def pytest_configure(config):
    config.addinivalue_line("markers", "requires(os=, arch=, cpu=, cxx=, cxx_flags=): what the machine and the C++ compiler "
                                       "must be or have (tests/check_env.py); unmet, the test is skipped")
    config.stash[STATE] = State(config)


def pytest_report_header(config):
    return "longshot: %s" % state(config).machine.describe()


# -------------------------------------------------------------------------------------------------------- collection

def rel_of(path):
    return Path(path).resolve().relative_to(ROOT).as_posix()


def is_pytest_module(path):
    import ast
    source = Path(path).read_bytes()
    if b"pytest" not in source:
        return False
    try:
        tree = ast.parse(source, str(path))
    except (SyntaxError, ValueError):
        return False   # (a script check that does not parse fails as one: run_all's "unparsed")
    return run_all.imports_pytest(tree, source)


@pytest.hookimpl(tryfirst=True)
def pytest_pycollect_makemodule(module_path, parent):
    if is_pytest_module(module_path):
        return None
    return ScriptFile.from_parent(parent, path=module_path)


def pytest_collect_file(file_path, parent):
    if file_path.resolve() == (ROOT / "tests" / "run_all.py"):
        return RunAllFile.from_parent(parent, path=file_path)
    return None


class CheckFailed(Exception):
    def __init__(self, status, output):
        super().__init__(status)
        self.status, self.output = status, output


class CheckItem(pytest.Item):
    """One check run as run_all runs it: run() returns its exit code and output"""

    def __init__(self, *, check, run, unparsed=None, machine_skip=None, missing=(), **kw):
        super().__init__(**kw)
        self.check, self.run, self.unparsed, self.machine_skip, self.missing_tools = check, run, unparsed, machine_skip, missing

    def setup(self):
        st = state(self.config)
        if self.unparsed:   # (as run_all: the same failure on every OS, not run)
            pytest.fail(self.unparsed, pytrace=False)
        if self.machine_skip and not st.no_skip:
            pytest.skip(self.machine_skip)
        if self.missing_tools:
            st.missing(", ".join(self.missing_tools))

    def runtest(self):
        try:
            r = self.run()
        except subprocess.TimeoutExpired as e:
            out = (e.stdout or b"").decode("utf-8", "replace")
            raise CheckFailed("TIMEOUT", out + "\n(stopped after %d s)\n" % e.timeout) from None
        out = r.stdout.decode("utf-8", "replace") if isinstance(r.stdout, bytes) else (r.stdout or "")
        if r.returncode == check_env.SKIP_EXIT:
            pytest.skip(check_env.skip_reason(out))
        self.add_report_section("call", "output", out)
        if r.returncode:
            raise CheckFailed("FAIL (exit %d)" % r.returncode, out)

    def repr_failure(self, excinfo, style=None):
        if isinstance(excinfo.value, CheckFailed):
            return "%s %s\n%s" % (excinfo.value.status, self.check, excinfo.value.output.rstrip())
        return super().repr_failure(excinfo, style)

    def reportinfo(self):
        return self.path, None, self.check


class ScriptFile(pytest.File):
    """A script check: one item, run in its own process with its declarations"""

    def collect(self):
        st = state(self.config)
        rel = rel_of(self.path)
        try:
            decl = run_all.read_declarations(str(self.path), rel, st.tools)
        except run_all.DeclarationError as e:
            raise self.CollectError(str(e)) from None
        if decl["unparsed"]:
            yield CheckItem.from_parent(self, name="check", check=rel, run=None, unparsed=decl["unparsed"])
            return
        run, missing = run_all.python_check(rel, decl, st.tools, st.timeout, st.strict)
        machine_skip = decl["skip"].get(check_env.OS)
        need = check_env.unmet(decl["requires"], st.machine) if decl["requires"] else None
        if need and need[0] == "machine":
            machine_skip = machine_skip or need[1]
        elif need:
            missing = missing + [need[1]]
        yield CheckItem.from_parent(self, name="check", check=rel, run=run, machine_skip=machine_skip, missing=missing)


class RunAllFile(pytest.File):
    """tests/run_all.py's own checks: the C++ unit tests under gpu/vk/tests and the byte-compile of every tracked .py"""

    def collect(self):
        st = state(self.config)
        cpp, missing = run_all.cpp_checks(st.tools, st.timeout)
        for name, run in cpp:
            yield CheckItem.from_parent(self, name=name, check=name, run=run, missing=missing)
        yield CheckItem.from_parent(self, name=run_all.BYTE_COMPILE_ATOM, check=run_all.BYTE_COMPILE_ATOM,
                                    run=run_all.compile_all)


def check_name(item):
    """The name run_all and tests/known_failures.txt give an item: the file of a script check, else its node id"""
    return item.check if isinstance(item, CheckItem) else item.nodeid


def pytest_collection_modifyitems(config, items):
    st = state(config)
    for item in items:
        # (a script check by its file; a pytest test by its node id, or by its file for every test of the module)
        why = st.known.get(check_name(item)) or st.known.get(item.nodeid.split("::")[0])
        if why:
            item.add_marker(pytest.mark.xfail(strict=True, reason="known failure (tests/known_failures.txt): " + why))
    # (slowest first, by the times run_all keeps, so a long check does not start last; a stable sort, so a module's tests
    # stay together and in order)
    items.sort(key=lambda it: -st.times.get(check_name(it).split("::")[0], run_all.DEFAULT_SECS))


# -------------------------------------------------------------------------------------------------------- requires

def pytest_runtest_setup(item):
    st = state(item.config)
    for mark in item.iter_markers("requires"):
        if mark.args:
            pytest.fail("requires(...) takes keywords only: os=, arch=, cpu=, cxx=, cxx_flags=", pytrace=False)
        try:
            req = check_env.parse_requires(dict(mark.kwargs))
        except ValueError as e:
            pytest.fail("requires: %s" % e, pytrace=False)
        need = check_env.unmet(req, st.machine)
        if need and need[0] == "machine" and not st.no_skip:
            pytest.skip(need[1])
        elif need and need[0] == "tool":
            st.missing(need[1])


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    rep = outcome.get_result()
    st = state(item.config)
    if rep.when == "call" or (rep.when == "setup" and not rep.passed):
        if rep.passed and not hasattr(rep, "wasxfail"):
            st.counts["passed"] += 1
        elif rep.skipped and hasattr(rep, "wasxfail"):
            st.counts["known"] += 1
        elif rep.skipped:
            st.counts["skipped"] += 1
            if isinstance(rep.longrepr, tuple):
                st.skip_reasons.append(str(rep.longrepr[2]))
        else:
            st.counts["failed"] += 1


def pytest_sessionfinish(session, exitstatus):
    st = state(session.config)
    if session.config.getoption("known_exit") and exitstatus == 0 and st.counts["known"]:
        session.exitstatus = check_env.KNOWN_EXIT
    elif session.config.getoption("skip_exit") and exitstatus == 0 and st.counts["skipped"] \
            and not st.counts["passed"] and not st.counts["failed"]:
        # (tests/run_all.py runs a pytest module so: every test skipped is the module skipped, with the first reason)
        reason = st.skip_reasons[0] if st.skip_reasons else "every test skipped"
        print("\nskipped: %s" % reason.replace("Skipped: ", "", 1), flush=True)
        session.exitstatus = check_env.SKIP_EXIT


# -------------------------------------------------------------------------------------------------------- fixtures

@pytest.fixture(scope="session")
def repo():
    return ROOT


@pytest.fixture(scope="session")
def tools(request):
    return state(request.config).tools


@pytest.fixture(scope="session")
def machine(request):
    return state(request.config).machine


@pytest.fixture(scope="session")
def cxx(request):
    st = state(request.config)
    if not st.tools["cxx"]:
        st.missing("a C++ compiler")
    return st.tools["cxx"]


@pytest.fixture
def compile_cxx(cxx, tmp_path):
    """compile_cxx(sources, *flags, name="t") -> the built program's path. A source is a path, or a str of C++ written to a
    file first. A compiler error fails the test with the compiler's output"""
    def build(sources, *flags, name="t"):
        files = []
        for i, s in enumerate([sources] if isinstance(sources, (str, Path)) else sources):
            if isinstance(s, str) and ("\n" in s or not os.path.exists(s)):
                p = tmp_path / ("%s_%d.cpp" % (name, i))
                p.write_text(s, encoding="utf-8")
                s = p
            files.append(str(s))
        exe = tmp_path / (name + ".exe")
        r = subprocess.run([cxx, "-std=c++20", *flags, *files, "-o", str(exe)], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=600)
        if r.returncode:
            pytest.fail("%s failed:\n%s" % (Path(cxx).name, r.stdout.decode("utf-8", "replace")), pytrace=False)
        return exe
    return build


@pytest.fixture(scope="session")
def cc(request):
    """The C compiler as a command, a list: CC may be a whole one ("ccache gcc", tests/compiler_command.py). Skips without
    one, or fails with --strict-tools"""
    st = state(request.config)
    command = run_all.parse_compiler(st.tools["cc"]) if st.tools.get("cc") else []
    if not command or not check_env.which(command[0]):
        st.missing("a C compiler")
    return command


@pytest.fixture(scope="session")
def read_source():
    def read(rel):
        return (ROOT / rel).read_text(encoding="utf-8")
    return read


class RepoImports:
    """repo_import's modules (below): imported from a folder of the checkout for one test, let go after it"""

    def __init__(self, monkeypatch, root=ROOT):
        self.monkeypatch, self.root, self.before = monkeypatch, Path(root), set(sys.modules)

    def __call__(self, folder, *names):
        self.monkeypatch.syspath_prepend(str(self.root / folder))
        mods = tuple(importlib.import_module(n) for n in names)
        return mods[0] if len(mods) == 1 else mods

    def close(self):
        for name in set(sys.modules) - self.before:
            sys.modules.pop(name, None)


@pytest.fixture
def repo_import(monkeypatch):
    """repo_import("nx2", "chunks") -> nx2/chunks.py, imported for this test alone (several names: a tuple of modules).
    pytest runs many checks in one process, where a script check had a process of its own: the folder is on sys.path only
    while the test runs (with whatever the import added to sys.path: monkeypatch puts the whole list back), and each module
    the import loaded is let go after it, so the next check imports its own"""
    imports = RepoImports(monkeypatch)
    yield imports
    imports.close()
