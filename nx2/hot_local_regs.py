"""(longshot) A64_LOCAL_FUNCS=hot: guest registers as C locals only in the hot list's structurally simple functions.

nx2/guest_locals.py gives locals (registers and flags) to every function nx2/ran_funcs.txt names. This experiment
gives them instead to a function of the lift's hot list (A64_HOT_FUNCS, the one make_game.py hands the
lift), registers only (the flags stay in the context: guest_locals.local_flags answers off with A64_LOCAL_FUNCS=hot
and A64_LOCAL_FLAGS unset), and only where its control flow is plain enough that nothing outside the function can see
the context while its registers are locals:

  - configure(), after discovery and before chunks.write: every function joins Lifter.no_local (and is written as
    without locals) unless it is on the hot list, starts a function of the image's unwind metadata (no metadata: no
    function qualifies), is no setjmp owner, return or jump function, no PLT stub and has no entry hook, starts at its
    lowest address, has no C spliced after an instruction (Lifter.after) and no other entry inside it, holds only plain
    kinds of instruction (no indirect branch or call), and leaves itself only to functions that run plainly: every call,
    branch and fall out of its body (the untaken arm of a conditional branch, the code after a call at its end), taken as
    Lifter.transfer and the emitted BL take it, through PLT stubs (Lifter.callee), must reach a lifted function with
    unwind metadata that is no PLT stub, has no hook (Lifter.hooks) or entry hook (nx2/entry_hooks.py) and is not
    setjmp's. Only the standalone lift (the game's) reads the list; another lift gets no locals.
  - emit_function, as each function is written: one whose instructions call anything but the kit's plain value and
    memory helpers (a64_lift.MG_PLAIN), the translator could not translate, or touch the context as a whole joins
    no_local too. Flag writes are allowed: the flags stay in the context, where every function reads them.

The game's patches are asked as in every lift with locals: guest_locals.install(touched) keeps a function the patches
would change in the context. Unset, nothing here is installed and the lift is as without it. A lift-time switch: the
lift key holds A64_LOCAL_FUNCS and the hot list's contents (nx2/make_game.py lift_key).
"""
import os
import re

import a64_lift
import guest_locals

_installed = False
JUMP_NAMES = frozenset(a64_lift.Lifter.SETJMP_NAMES + ("longjmp", "_longjmp", "sigsetjmp", "siglongjmp"))
KINDS = frozenset(("op", "b", "bcond", "cbz", "tbz", "bl", "ret", "svc", "trap", "isb", "ic"))
ENDS = frozenset(("b", "ret", "trap"))   # (the kinds that do not fall to the next instruction, as emit_function has them)
# (the plain helpers that take the context as their first argument: guest loads and stores, the float helpers)
CONTEXT_ARG = re.compile(r"\b(?:recomp_(?:load|ldp|store|stp)(?:8|16|32|64)(?:_sp)?|"
                         r"a64_(?:v?fpx_\w+|fcmp32|fcmp64|vfcmp))\(\s*c\s*,")
OPAQUE_CONTEXT = re.compile(r"(?<![\w>.])c\b(?!\s*->)")


def check_flags():
    """the flags stay in the context with A64_LOCAL_FUNCS=hot: an A64_LOCAL_FLAGS that asks for them as locals stops the
    lift, whatever else is set (A64_PACKED_FLAGS turns guest_locals.local_flags off, not this request)"""
    if os.environ.get("A64_LOCAL_FLAGS", "").strip()[:1] not in ("", "0") or a64_lift.local_flags():
        raise SystemExit("A64_LOCAL_FUNCS=hot needs the flags in the context: leave A64_LOCAL_FLAGS unset or set it to 0")


def configure(lifter, *, native):
    """Every function but the hot, structurally plain ones into lifter.no_local; returns how many may have locals.
    native: the standalone lift (the game's), the only one whose hot list is read"""
    check_flags()
    if not a64_lift.local_regs():
        return 0
    hot = a64_lift.hot_functions() if native else set()
    owners = getattr(lifter, "setjmp_owner", {})
    sensitive = set(owners) | {pc for rets in owners.values() for pc in rets}
    sensitive |= {e for e, name in lifter.names.items() if name in JUMP_NAMES}
    canonical = set(getattr(lifter.img, "eh_starts", ()) or ())
    entry_hooked = set(getattr(lifter, "entry_hooks", None) or ())

    def runs_plainly(t):
        """the function a call or tail call of entry t runs (through PLT stubs: Lifter.callee) is a lifted one with unwind
        metadata, no stub, no hook or entry hook, not setjmp's"""
        t = lifter.callee(t)
        return (t in lifter.entries and t in lifter.funcs and t in canonical and t not in lifter.plt and t not in sensitive
                and t not in lifter.hooks and t not in entry_hooked)

    def leaves_plainly(e, body, t):
        """control from e's body to t, as Lifter.transfer writes it: a goto inside the body, else a tail call of entry t
        (anything else is a trap: not plain)"""
        if t in body and (t not in lifter.entries or t == e):
            return True
        return t in lifter.entries and runs_plainly(t)

    eligible = 0
    for e, (body, _) in lifter.funcs.items():
        # (nx2/lift_fixes.py's goto to an entry above the first block passes over the locals' loads; a setjmp return is
        # an entry walked inside its owner's body, without the dirty-register flow of a function of its own)
        unsafe = (lifter.fname(e) not in hot or e not in canonical or e in sensitive or e in lifter.plt
                  or e in entry_hooked or not body or min(body) != e
                  or any(pc in lifter.after or (pc != e and pc in lifter.entries) for pc in body))
        if not unsafe:
            pcs = sorted(body)
            for i, pc in enumerate(pcs):
                k = body[pc][0]
                if k[0] not in KINDS:
                    unsafe = True
                elif k[0] == "bl":
                    unsafe = not runs_plainly(k[1])
                elif k[0] in ("b", "bcond", "cbz", "tbz"):
                    unsafe = not leaves_plainly(e, body, k[1])
                # (a fall out of the body: emit_function writes it as a transfer to the next address)
                if not unsafe and k[0] not in ENDS and (i + 1 == len(pcs) or pcs[i + 1] != pc + 4):
                    unsafe = not leaves_plainly(e, body, pc + 4)
                if unsafe:
                    break
        if unsafe:
            lifter.no_local.add(e)
        elif e not in lifter.no_local:
            eligible += 1
    return eligible


def plain_ops(body, texts):
    """whether every instruction's C was translated, uses only the kit's plain helpers and names the context only
    through a register (c->x[n]) or as a plain helper's first argument. Flag writes (c->n, c->z, ...) are allowed: the
    flags stay in the context"""
    for pc, (k, word) in body.items():
        if k[0] != "op":
            continue
        # (status: the translator's UNHANDLED / TERMINATOR bits, an instruction written as a trap; not the guest's flags)
        text, status = texts[(word, pc) if a64_lift.pc_relative(word) else word]
        if status or "c->x" in a64_lift.REG_REF.sub("", text):
            return False
        if any(not a64_lift.MG_PLAIN.fullmatch(name) for name in a64_lift.MG_CALL.findall(text)):
            return False
        if OPAQUE_CONTEXT.search(CONTEXT_ARG.sub("", text)):
            return False
    return True


def install():
    """emit_function wrapped (once; nx2/lift.py, with A64_LOCAL_FUNCS=hot, after guest_locals' wrappers): a function
    whose instructions are not plain (plain_ops) keeps its registers in the context. With the switch, a lift asked for
    flag locals too stops here, before its image is made (check_flags)"""
    global _installed
    if guest_locals.hot_only():
        check_flags()
    if _installed:
        return
    _installed = True
    base = a64_lift.Lifter.emit_function

    def emit_function(self, e, texts):
        if not guest_locals.hot_only() or not a64_lift.local_regs() or e in self.no_local:
            return base(self, e, texts)
        if not plain_ops(self.funcs[e][0], texts):
            self.no_local.add(e)
            return base(self, e, texts)
        out = base(self, e, texts)
        if guest_locals.LOCAL_DECL.search(out[0]):   # (written with register locals: not kept for a patch, nor with none to keep)
            self.stats["hot_local_functions"] += 1
        return out

    a64_lift.Lifter.emit_function = emit_function
