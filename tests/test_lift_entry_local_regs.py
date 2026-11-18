"""(longshot) With local registers, a function with code below its entry loads its registers before it goes to its entry.

nx2/lift_fixes.py starts a function whose code lies below its entry with `goto L_<entry>;` right after the function's head
(fix 4 there). With A64_LOCAL_REGS (or A64_LOCAL_FLAGS) the kit's localize_regs declares the function's register locals
right after the head too, each loaded from the context: `uint64_t x0_ = c->x[0], ...;`. When the goto came first, it
jumped over those declarations: C allows that, but the locals are then never loaded, and the function ran on whatever the
stack held. Off by default, so main's game was not affected; on a build with local registers (pull request #1469 turns them
on by default), each such function (26 in a lift of OoT) ran on garbage registers.

This checks, game-free and without a compiler, on a made-up function entered at 0x2000 with code below it, emitted the way
the lift does (nx2/lift_fixes.py installed):
  - with A64_LOCAL_REGS=6, with A64_LOCAL_FLAGS=1, and with both, every declaration that loads a local from the context
    comes before the goto to the entry, so control reaches the entry with them loaded;
  - with neither, the function still starts with the goto right after its head.

    python -I -B tests/test_lift_entry_local_regs.py
"""
import collections
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
sys.path.insert(0, os.path.join(KIT, "lift"))
sys.path.insert(0, os.path.join(KIT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
for name in ("A64_FASTFP", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_KEEP_FLAGS", "A64_MARK_FRAME", "A64_HOT_FUNCS"):
    os.environ.pop(name, None)
import a64_lift  # noqa: E402
import lift_fixes  # noqa: E402

E = 0x2000
GOTO = "goto L_%08x;" % E


def fail(msg):
    raise SystemExit("lift entry with local registers: " + msg)


def emit(env):
    """The made-up function's C with env set: code below the entry (0x1ff8, a block the function branches back to), an add
    at the entry that reads and writes x0, a loop on x1, and a flag-setting compare so A64_LOCAL_FLAGS has flags to keep"""
    for name in ("A64_LOCAL_REGS", "A64_LOCAL_FLAGS"):
        os.environ.pop(name, None)
    os.environ.update(env)
    L = object.__new__(a64_lift.Lifter)
    L.names, L.plt, L.no_local, L.after, L.jt, L.devirt = {}, {}, set(), {}, {}, {}
    L.entries, L.comments, L.setjmp_owner = {E}, False, {}
    L.stats, L.unhandled, L.ijump = collections.Counter(), collections.Counter(), collections.Counter()
    body = {0x1ff8: (("op",), 0x91000421), 0x1ffc: (("ret",), 0xd65f03c0),
            E: (("op",), 0x91000400), E + 4: (("op",), 0xeb01001f), E + 8: (("cbz", E, 1, 1, 1), 0xb5ffffc1),
            E + 12: (("b", 0x1ff8), 0x17fffffb)}
    texts = {0x91000421: ("c->x[1] = c->x[1] + 1;", 0), 0x91000400: ("c->x[0] = c->x[0] + 1;", 0),
             0xeb01001f: ("{ uint64_t _r = c->x[0] - c->x[1]; c->n = _r >> 63; c->z = _r == 0; "
                          "c->c = c->x[0] >= c->x[1]; c->v = 0; }", 0)}
    L.funcs = {E: (body, {0x1ff8})}
    text, _ = a64_lift.Lifter.emit_function(L, E, texts)
    return text


def check_locals_loaded_first():
    os.environ["A64_KEEP_FLAGS"] = "1"   # (no flag liveness over the made-up words: the compare's flags stay)
    for env in ({"A64_LOCAL_REGS": "6"}, {"A64_LOCAL_FLAGS": "1"}, {"A64_LOCAL_REGS": "6", "A64_LOCAL_FLAGS": "1"}):
        lines = [l.strip() for l in emit(env).split("\n")]
        loads = [i for i, l in enumerate(lines) if (l.startswith("uint64_t x") and "= c->x[" in l) or
                 (l.startswith("uint8_t f") and "= c->" in l)]
        if not loads:
            fail("%s: no declaration loads a local from the context: the made-up function no longer has locals" % env)
        if GOTO not in lines:
            fail("%s: no goto to the entry: the function no longer has code below its entry" % env)
        goto = lines.index(GOTO)
        if goto < max(loads):
            fail("%s: the goto to the entry (line %d) jumps over the locals' declarations (line %s), so they are never "
                 "loaded:\n%s" % (env, goto, ", ".join(str(i) for i in loads), "\n".join(lines[:goto + 3])))
    print("ok   with local registers, flags or both, the locals are loaded before the goto to the entry")


def check_plain():
    lines = [l.strip() for l in emit({}).split("\n")]
    if lines[1] != GOTO:
        fail("without local registers the function does not start with its goto right after the head:\n" +
             "\n".join(lines[:4]))
    print("ok   without them, the function starts with the goto right after its head")


def main():
    lift_fixes.install()
    check_locals_loaded_first()
    check_plain()
    print("lift entry with local registers: ok")


if __name__ == "__main__":
    main()
