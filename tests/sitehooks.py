"""Hook sites as the lift lowers them, for the site tests: `longshot-builder dev site-hooks` (builder/crates/longshot-builder
src/dev/site_hooks.rs) lifts each named site in a function of its own and wraps it in `int <name>(Ctx *c)`; clang
compiles that IR into an object the test links with its fixture. The hook a test runs is the game's (the flag test, the
call, a replaced call's X30 and callee, a rule inline), not a copy of it.

    sys.path.insert(0, str(ROOT / "tests"))
    import sitehooks

    obj = sitehooks.build(tmp, ["hook0=jitter.viewRows", "hook1=movie.frameCount@0x80a9ca98:0x80a9d1c0"], cargo=..., clang=...)
    stmt(x, "hook0", goto="goto L_1;")   # the C at the site's place in the fixture: control goes as the answer says

A spec is <name>=<site>[@<pc>[:<callee>]][/<ident>]: @pc puts the site's function at the game's address (a replaced call's
X30 is then its return address), :callee is the function the replaced bl calls, /ident names the flag and slot in place
of the site's own. The fixture defines what the hook refers to with external linkage: `uint8_t hos_site_on_<ident>`,
`int (*hos_site_fn_<ident>)(Ctx *)`, `_Thread_local uint64_t hos_site_callee` (a replaced call) and a rule's value; its
Ctx must have the lifted code's layout up to the fields the hook touches (builder/rt/a64.h: X30 at 240, the vector
registers at 272). Standard library only.
"""
import os
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   # (the supported dump's build: the one table)


def clang_program(clang=None):
    """clang, as given, else the checkout's tools/llvm one (tools.lock), else PATH's"""
    if clang:
        return clang
    own = ROOT / "tools" / "llvm" / "bin" / ("clang.exe" if os.name == "nt" else "clang")
    return str(own) if own.is_file() else shutil.which("clang") or shutil.which("clang-23")


def build(tmp, specs, cargo=None, clang=None, build_id=BUILD):
    """The object of these specs' wrappers, made in tmp (a folder): its path. Stops with SystemExit when the builder or
    clang does not make it"""
    tmp = Path(tmp)
    ll, obj = tmp / "site_hooks.ll", tmp / "site_hooks.o"
    cargo = cargo or shutil.which("cargo") or "cargo"
    made = subprocess.run([cargo, "run", "-q", "-p", "longshot-builder", "--", "dev", "site-hooks", "--tables",
                           str(ROOT / "host" / "game"), "--build", build_id, "--out", str(ll), *specs],
                          cwd=ROOT / "builder", capture_output=True, text=True)
    if made.returncode:
        raise SystemExit("FAIL: longshot-builder dev site-hooks: " + made.stderr)
    cc = clang_program(clang) or "clang"
    done = subprocess.run([cc, "-c", "-O1", "-Wno-override-module", str(ll), "-o", str(obj)], capture_output=True, text=True)
    if done.returncode:
        raise SystemExit("FAIL: clang on the hooks' IR: " + done.stderr)
    return str(obj)


def stmt(x, fn, goto=None, cond=None, then=None):
    """The C at site x's place in a fixture's function (the context is c), calling its wrapper fn: an entry that can
    return returns on the answer; a branch or a jump runs goto on it; an allow runs then when cond holds and the answer is
    yes; a replace opens `if (!fn(c)) {`, the instruction's own C after it, closed by `}`. Others call it."""
    if x.at in ("branch", "jump"):
        return "    if (%s(c)) { %s }" % (fn, goto)
    if x.at == "allow":
        return "    if ((%s) && %s(c)) %s" % (cond, fn, then)
    if x.at == "replace":
        return "    if (!%s(c)) {" % fn
    if x.at == "entry" and x.can_return:
        return "    if (%s(c)) return;" % fn
    return "    %s(c);" % fn


def decls(*fns):
    """The wrappers' declarations, for the fixture's C before their use"""
    return "".join("int %s(Ctx *);\n" % f for f in fns)
